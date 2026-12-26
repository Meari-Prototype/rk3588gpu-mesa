/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264

/*
 * H.264 编码的配置与缓冲布局。
 *
 * 本文件先给出布局的换算：按宽、高、profile 与输入行距算出 NV12 输入的亮度与
 * 色度行距、色度起点、重建帧的 FBC 头与体、缩略帧的大小与码流缓冲的最小容量。
 * 接着是参数集：按同样的宽、高与 profile 算出 SPS 与 PPS 的字段、写成 Annex B
 * 的字节流，并给出基础段两个语法寄存器（0x3B4、0x3B8）的取值。然后是每一帧的
 * 控制段与基础段、调优段：按配置、布局与序列状态算出写表的条目。再往后是每帧的
 * 入口与结果：入口把上面几层合成一张写满可写区段的表，IDR 帧另把参数集写进码流
 * 缓冲；结果按内核读回的状态寄存器判定成败并推进序列状态。最后是参考帧管理（中立
 * 入参）：参考标记与 L0 修改的规范化、L0 一致核对与长期参考的会话状态。声明都集中
 * 在本文件，实现在同目录的各 .c 文件里。
 *
 * 编码单元的输入是 NV12 的一块平面：亮度在前，色度按对齐高度接在后面；重建帧是
 * FBC 压缩帧，头与体各占一段，体紧接在头之后。
 *
 * 库不分配、不写日志、没有全局可写状态；入参超出范围时返回原因码，出参给出字段
 * 名与取值，由调用方写拒绝原因。
 */

#ifndef VENC_H264_H
#define VENC_H264_H

#include <stddef.h>
#include <stdint.h>

#include "venc_wtab.h"
#include "venc_rc.h"
#include "venc_roi.h"

/*
 * 与内核的原因码无关：这里的原因为本层自己的入参检查。
 *
 * 宽、高、奇偶与 profile 七项是布局与参数集共同的配置检查，码 1～7 只有这一套
 * （VENC_H264_CFG_REJ_*），两层都调 venc_h264_check_config；布局另有行距的三项
 * （8～10），参数集另有 BUFFER（8）。
 */
#define VENC_H264_CFG_OK                 0u
#define VENC_H264_CFG_REJ_WIDTH_MIN      1u   /* 宽小于 64 */
#define VENC_H264_CFG_REJ_WIDTH_MAX      2u   /* 宽大于 4096 */
#define VENC_H264_CFG_REJ_HEIGHT_MIN     3u   /* 高小于 64 */
#define VENC_H264_CFG_REJ_HEIGHT_MAX     4u   /* 高大于 2304 */
#define VENC_H264_CFG_REJ_WIDTH_ODD      5u   /* 宽不是偶数 */
#define VENC_H264_CFG_REJ_HEIGHT_ODD     6u   /* 高不是偶数 */
#define VENC_H264_CFG_REJ_PROFILE        7u   /* profile 不是 66、77、100 */
#define VENC_H264_CFG_REJ_TOTAL          8u

#define VENC_H264_LAYOUT_OK              VENC_H264_CFG_OK
#define VENC_H264_LAYOUT_REJ_STRIDE_MIN  8u   /* 行距小于宽 */
#define VENC_H264_LAYOUT_REJ_STRIDE_ALIGN 9u  /* 行距不是 16 的倍数 */
#define VENC_H264_LAYOUT_REJ_STRIDE_MAX  10u  /* 行距写不进 0x338 的 16 位 */
#define VENC_H264_LAYOUT_REJ_TOTAL       11u

/* profile 的取值就是 SPS 的 profile_idc。 */
#define VENC_H264_PROFILE_BASELINE      66u
#define VENC_H264_PROFILE_MAIN          77u
#define VENC_H264_PROFILE_HIGH          100u

/* 尺寸的上下限：最小 64×64，最大 4096×2304；宽、高都取偶数。 */
#define VENC_H264_MIN_DIM               64u
#define VENC_H264_MAX_WIDTH             4096u
#define VENC_H264_MAX_HEIGHT            2304u
#define VENC_H264_DIM_ALIGN             16u

/* 输入行距：不小于宽、是 16 的倍数，并装得进 0x338 的 16 位。色度行距取同一个值，
 * 因此上限由 16 位的 0x338 决定，16 的倍数里最大的是 65520。 */
#define VENC_H264_STRIDE_ALIGN          16u
#define VENC_H264_STRIDE_MAX            0xFFFFu

/* 重建帧与缩略帧的对齐：宽按 64、高按 16 对齐后再多 16 行给 FBC 硬件使用；
 * FBC 头与缩略帧的大小各按 8 KiB 向上对齐。 */
#define VENC_H264_FBC_W_ALIGN           64u
#define VENC_H264_FBC_H_EXTRA           16u
#define VENC_H264_FBC_HDR_ALIGN         8192u
#define VENC_H264_THUMB_ALIGN           8192u

/* 码流缓冲在"宽 × 高 × 3 / 2"之外另留的余量。 */
#define VENC_H264_STREAM_RESERVE        (64u * 1024u)

/*
 * 一份布局。像素数为配置值；AlignW、AlignH 是按硬件要求对齐后的宽与高；FbcH 是
 * 重建帧的行数（AlignH 加 16）；StrideY、StrideC 写 0x334、0x338；其余是字节数。
 */
typedef struct VENC_H264_LAYOUT {
   uint32_t     Width;           /* 配置的宽（像素），偶数 */
   uint32_t     Height;          /* 配置的高（像素），偶数 */
   uint32_t     Profile;         /* 66、77 或 100 */
   uint32_t     AlignW;          /* 宽按 64 向上对齐；只用于重建帧与缩略帧 */
   uint32_t     AlignH;          /* 高按 16 向上对齐，也是 0x310 的取整方式 */
   uint32_t     FbcH;            /* AlignH + 16：重建帧与缩略帧的行数 */
   uint32_t     StrideY;         /* 输入亮度行距（字节），写 0x334 */
   uint32_t     StrideC;         /* 输入色度行距 = StrideY，写 0x338 */
   uint64_t     ChromaStart;     /* 输入色度起点 = StrideY × AlignH */
   uint64_t     InputSize;       /* NV12 输入的最小大小（亮度加色度） */
   uint64_t     FbcHdrSize;      /* 一份重建帧的 FBC 头 */
   uint64_t     FbcBdySize;      /* 一份重建帧的 FBC 体 */
   uint64_t     RecnSize;        /* 一份重建帧 = FbcHdrSize + FbcBdySize */
   uint64_t     ThumbSize;       /* 一份缩略帧 */
   uint64_t     StreamMin;       /* 码流缓冲的最小容量 */
} VENC_H264_LAYOUT;

/* 布局的出参：Code 与返回值相同；Field 是字段名（"width"、"height"、
 * "profile"、"stride"），Value 是该字段的取值。 */
typedef struct VENC_H264_LAYOUT_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_H264_LAYOUT_ERROR;

/*
 * 算一份布局。Width、Height 是图像的像素尺寸（64～4096 × 64～2304，都是偶数）；
 * Profile 是 SPS 的 profile_idc（66、77、100）；StrideY 是调用方 NV12 输入亮度
 * 平面的行距（字节）。返回 VENC_H264_LAYOUT_OK 或原因码；Err 可省（NULL）。
 * Out 可省（NULL）时只做入参检查，不写布局。
 */
uint32_t
venc_h264_layout (uint32_t Width, uint32_t Height, uint32_t Profile,
                  uint32_t StrideY, VENC_H264_LAYOUT *Out,
                  VENC_H264_LAYOUT_ERROR *Err);

/* 布局原因码的短名（WIDTH_MAX、STRIDE_ALIGN 等）；未知码返回 "?"。 */
const char *
venc_h264_layout_reason_name (uint32_t Code);

/*
 * 布局与参数集共同的配置检查：宽、高的上下限，宽、高为偶数（4:2:0 的色度平面与
 * 2 像素的裁剪单位），profile 是 66、77、100 之一。按这个次序判，返回
 * VENC_H264_CFG_OK 或 VENC_H264_CFG_REJ_*；不通过时 Field 是字段名（"width"、
 * "height"、"profile"），Value 是该字段的取值。Field、Value 都不能省。
 */
uint32_t
venc_h264_check_config (uint32_t Width, uint32_t Height, uint32_t Profile,
                        const char **Field, uint32_t *Value);

/* 配置检查原因码（0～7）的短名；其它码返回 NULL，由各层自己的表接着查。 */
const char *
venc_h264_config_reason_name (uint32_t Code);

/*
 * 参数集的固定取值。只有一个 SPS 与一个 PPS、编号都是 0；序列只有一个参考帧，
 * 所以短参考、长参考各一，参考列表 0 与 1 的缺省数量都是 1（写进 0x3B8 的是
 * 减一后的 0）。
 */
#define VENC_H264_SPS_ID                    0u
#define VENC_H264_PPS_ID                    0u
#define VENC_H264_MAX_NUM_REF_FRAMES        1u
#define VENC_H264_REF_IDX_DEFAULT           1u
#define VENC_H264_PIC_INIT_QP               26u
#define VENC_H264_NAL_REF_IDC               3u
#define VENC_H264_NAL_TYPE_SPS              7u
#define VENC_H264_NAL_TYPE_PPS              8u
#define VENC_H264_NAL_TYPE_P                1u
#define VENC_H264_NAL_TYPE_IDR              5u

/*
 * 本帧是否作参考：IDR 必然作参考——7.4.1 规定 IDR 的 nal_ref_idc 不为 0，它也总是
 * 进 DPB 并把长期参考重置；其余帧（P 帧与非 IDR 的帧内帧）按 NonRef。0x3B0 的
 * nal_ref_idc、0x300 的当前帧作参考位与出参的片头字段都用这一个判断，免得三处各自
 * 判出不同的结果。
 */
#define VENC_H264_FRAME_IS_REF(Type, NonRef) \
   (((Type) == VENC_H264_FRAME_IDR || (NonRef) == 0u) ? 1u : 0u)

/*
 * 两个长度变量的位宽：log2_max_frame_num_minus4 与 log2_max_pic_order_cnt_lsb_minus4
 * 都取 12，即都在 65536 处回绕。规范允许 0 至 12；取上限是因为片头的 frame_num
 * （0x3BC 的 16 位）与 poc_lsb（0x3C0 的 16 位）正好装得下 65536 帧，一帧一段的
 * 长序列不会提前回绕。
 */
#define VENC_H264_LOG2_MAX_FRAME_NUM_MINUS4 12u
#define VENC_H264_LOG2_MAX_POC_LSB_MINUS4   12u

/* level 由宏块数选定时的帧率：按 30 帧/秒核 Table A-1 的 MaxMBPS。 */
#define VENC_H264_LEVEL_FPS                 30u

/* 调用方不给 level 下限（LevelMin 为 0）时只按尺寸取。MPP 的缺省下限是 3.1
 *（h264e_api_v2.c 的 h264->level = H264_LEVEL_3_1），调用方要照 MPP 时传这个值。 */
#define VENC_H264_LEVEL_NONE                0u
#define VENC_H264_LEVEL_MPP_DEFAULT         31u

/* 4:2:0 的色度采样：SubWidthC 与 SubHeightC 都是 2，裁剪的单位是 2 像素。 */
#define VENC_H264_CHROMA_FORMAT_IDC         1u
#define VENC_H264_SUB_WIDTH_C               2u
#define VENC_H264_SUB_HEIGHT_C              2u

/* 参数集的拒绝码：1～7 是配置检查的 VENC_H264_CFG_REJ_*，与布局同一套。 */
#define VENC_H264_PS_OK                     VENC_H264_CFG_OK
#define VENC_H264_PS_REJ_BUFFER             8u   /* 缓冲装不下写出的字节数 */
#define VENC_H264_PS_REJ_LEVEL              9u   /* level 下限不是 0 也不是 Table A-1 的档位 */
#define VENC_H264_PS_REJ_TOTAL              10u

/*
 * 一份参数集。字段名与规范同名，取值的单位与规范的语义一致；SpsLen 与 PpsLen 是
 * 各自写出的字节数，都含四字节起始码。CropLeft 等四项是规范里的偏移（4:2:0 时
 * 以 2 像素为单位），等于编码的宽高与配置的宽高之差除以 2。
 *
 * 末尾三项由外部参数集入口填：PpsId 是 PPS 的编号，写进 0x3BC 的 PPS 号；PocType
 * 是 SPS 的 pic_order_cnt_type，硬件不认它（0x3B4 没有这个字段），只留给调用方判
 * 要不要改写片头；ConstrainedIntra 是 PPS 的 constrained_intra_pred_flag，写进
 * 0x3B8。三项取 0 时与库自写参数集时逐字节相同：PPS 编号 0、POC 类型 0、帧内
 * 预测不受限。
 */
typedef struct VENC_H264_PS {
   uint32_t     Width;                    /* 配置的宽（像素） */
   uint32_t     Height;                   /* 配置的高（像素） */
   uint32_t     Profile;                  /* profile_idc：66、77 或 100 */
   uint32_t     LevelIdc;                 /* level_idc，Table A-1 的档位乘以 10 */
   uint32_t     PicWidthInMbs;            /* 宽按 16 向上对齐后除以 16 */
   uint32_t     PicHeightInMbs;           /* 高按 16 向上对齐后除以 16 */
   uint32_t     CropLeft;                 /* frame_crop_left_offset */
   uint32_t     CropRight;                /* frame_crop_right_offset */
   uint32_t     CropTop;                  /* frame_crop_top_offset */
   uint32_t     CropBottom;               /* frame_crop_bottom_offset */
   uint32_t     ChromaFormatIdc;          /* 只有 profile 100 写，其余按 1 处理 */
   uint32_t     Log2MaxFrameNumMinus4;    /* log2_max_frame_num_minus4 */
   uint32_t     Log2MaxPocLsbMinus4;      /* log2_max_pic_order_cnt_lsb_minus4 */
   uint32_t     MaxNumRefFrames;          /* max_num_ref_frames */
   uint32_t     NumRefIdxL0;              /* num_ref_idx_l0_default_active_minus1 加一 */
   uint32_t     NumRefIdxL1;              /* num_ref_idx_l1_default_active_minus1 加一 */
   uint32_t     Direct8x8;                /* direct_8x8_inference_flag */
   uint32_t     EntropyMode;              /* entropy_coding_mode_flag */
   uint32_t     Transform8x8;             /* transform_8x8_mode_flag，只有 100 写 */
   uint32_t     PicInitQp;                /* 起始 QP，写 pic_init_qp_minus26 时减 26 */
   uint32_t     ChromaQpOffset;           /* chroma_qp_index_offset */
   uint32_t     SecondChromaQpOffset;     /* second_chroma_qp_index_offset */
   uint32_t     WeightedPred;             /* weighted_pred_flag */
   uint32_t     DeblockPresent;           /* deblocking_filter_control_present_flag */
   uint32_t     SpsLen;                   /* SPS 的字节数，含四字节起始码 */
   uint32_t     PpsLen;                   /* PPS 的字节数，含四字节起始码 */
   uint32_t     PpsId;                    /* pic_parameter_set_id，写 0x3BC 的 PPS 号 */
   uint32_t     PocType;                  /* pic_order_cnt_type：0 或 2 */
   uint32_t     ConstrainedIntra;         /* constrained_intra_pred_flag，写 0x3B8 */
} VENC_H264_PS;

/*
 * 基础段的两个语法寄存器。硬件按它们与片头的语法字段写片头与片数据，SPS 与 PPS
 * 由本库写进码流开头，两边取自同一份 VENC_H264_PS，单测把字节解析回来与它们比。
 */
typedef struct VENC_H264_PS_REGS {
   uint32_t     Sps;                      /* 0x3B4：log2_max_frame_num_minus4、8x8、POC 位宽 */
   uint32_t     Pps;                      /* 0x3B8：熵编码、8x8 变换、QP、去块 */
} VENC_H264_PS_REGS;

/* 参数集的出参：Code 与返回值相同；Field 是字段名（"width"、"height"、
 * "profile"、"buffer"、"level"），Value 是该字段的取值或所需的字节数。 */
typedef struct VENC_H264_PS_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_H264_PS_ERROR;

/*
 * 按 Table A-1 取 level：MbsW、MbsH 是一帧宽、高方向的宏块数，帧率按 30 帧/秒，
 * 返回最小的、同时满足 MaxFS、MaxMBPS 与 A.3.1 的 f)、g)（宏块数不超过 MaxFS，
 * 宽、高方向的宏块数都不超过 Sqrt(MaxFS × 8)）的一档的 level_idc（Table A-1 的
 * 档位乘以 10）。1b 档与 1 档的上限相同，只在 constraint_set3_flag 为 1 时表示，
 * 本库不用，跳过。
 */
uint32_t
venc_h264_level_for_mbs (uint32_t MbsW, uint32_t MbsH);

/* level_idc 是不是 Table A-1 的一档（10、11、12、13、20、21、22、30、31、32、40、41、
 * 42、50、51、52、60、61、62）。1b 档不在内：它与 level_idc 11 同值，要靠
 * constraint_set3_flag 区分，本库不选。 */
int
venc_h264_level_valid (uint32_t LevelIdc);

/*
 * 参数集写的 level：调用方给下限，库只按尺寸上调（照 MPP h264e_sps.c 的
 * h264e_sps_update：配置的 level 为下限，帧尺寸要求更高时上调）。取 LevelMin 与
 * venc_h264_level_for_mbs 的较大者；LevelMin 为 VENC_H264_LEVEL_NONE 时就是后者。
 * level_idc 的大小次序与档位的高低一致。LevelMin 的合法性由调用方先用
 * venc_h264_level_valid 判。
 *
 * 尺寸的判法比 MPP 严：MPP 只拿一帧的宏块数比 Table A-1 的一列，本库另核 MaxMBPS
 * 与 A.3.1 的 f)、g)。码率相关的上限（MaxBR、MaxCPB、MinCR）固定 QP 时不由库控制，
 * 由调用方给的下限约束。
 */
uint32_t
venc_h264_level_select (uint32_t LevelMin, uint32_t MbsW, uint32_t MbsH);

/*
 * 写 SPS 与 PPS。Buf 是调用方的缓冲，SPS 写在前面、PPS 紧接在后面，两者各带
 * 四字节起始码与防竞争字节；Cap 是 Buf 的容量。LevelMin 是 level 的下限
 *（venc_h264_level_select；0 = 只按尺寸）。成功时 Ps 给出两份的字节数与全部
 * 字段（SpsLen 加 PpsLen 就是写出的总字节数）。
 *
 * profile 66（Constrained Baseline）置 constraint_set1_flag，77 与 100 的六个
 * constraint 位都置 0（7.4.2.1.1 要求 profile 100 的前三位为 0，且本库只编
 * I 片与 P 片）。熵编码按 profile 定：66 只许 CAVLC（A.2.1），77 与 100 用
 * CABAC；transform_8x8_mode_flag 只在 100 写 1。宽高不是 16 的倍数时写裁剪。
 * 不写 VUI。返回 VENC_H264_PS_OK 或原因码；Err 可省（NULL），Ps 也可省。
 */
uint32_t
venc_h264_write_headers (uint32_t Width, uint32_t Height, uint32_t Profile,
                         uint32_t LevelMin, uint8_t *Buf, size_t Cap,
                         VENC_H264_PS *Ps, VENC_H264_PS_ERROR *Err);

/* 由参数集的字段算出 0x3B4 与 0x3B8 的取值。Ps、Regs 都不能省。 */
void
venc_h264_ps_regs (const VENC_H264_PS *Ps, VENC_H264_PS_REGS *Regs);

/* 参数集原因码的短名（WIDTH_MAX、BUFFER 等）；未知码返回 "?"。 */
const char *
venc_h264_ps_reason_name (uint32_t Code);

/*
 * 每一帧的控制段与基础段。
 *
 * 一次编码作业就是一张寄存器写表，一帧写一遍：本层给出控制段（0x0030～0x005C）
 * 与基础段（0x0280～0x03F4）以及 OSD 的八个地址（不用，写 0）。启动位、中断、
 * 清除、状态与双核握手由内核写，本层不写；调优段（码率、参数、RDO、缩放、OSD
 * 的其余偏移）由另一份文件写。条目按偏移升序追加，不排序、不核对；调用方在出表
 * 前用 venc_wtab_finish 排序并按内核的规则核对一遍。
 *
 * 取值的来由：
 * - 输入是 NV12 的一块平面，亮度行距与色度行距取自布局；色度的两个分量交织在
 *   同一个平面上，所以码流的第二、三笔地址都是色度起点。
 * - 码率：In->Rc 为 NULL 时按固定 QP 写，码率控制与 AQ 都不开，QP 的上下限都写本帧
 *   的 QP；不为 NULL 时 0x0350～0x0358 取 In->Rc 的三项（venc_rc_hw_params 的出参），
 *   帧 QP 取 In->Rc->Qp，In->Qp 不看。
 * - 一帧一片：片切分的开关、方式、按块、刷出与片数上限都写 0。
 * - 重建帧写一份、参考帧读一份：P 帧读另一份；帧内帧（IDR 与 I）不读参考，参考读
 *   与缩略帧读都指向本帧，不写 0 地址。
 * - 看门狗按一帧 16 对齐后的像素数分四档时限（50、100、200、400 毫秒），每毫秒
 *   的计数由核心时钟给出。
 */

/* 帧类型，取值与含义见 venc_rc.h 的 VENC_FRAME_*：IDR 是刷新点，P 参考上一帧，I 是
 * 非 IDR 的帧内帧（nal_unit_type 1、片类型 I，7.4.1 表 7-1、7.4.3 表 7-6）。 */
#define VENC_H264_FRAME_IDR                 VENC_FRAME_IDR
#define VENC_H264_FRAME_P                   VENC_FRAME_P
#define VENC_H264_FRAME_I                   VENC_FRAME_I

/* 帧类型对应片头的两项（帧类型须已核过）：nal_unit_type 只有 IDR 帧取 5，P 帧与
 * 非 IDR 的帧内帧取 1；slice_type 帧内帧写 2（I）、P 帧写 0（P）。 */
static inline uint32_t
venc_h264_nal_type (uint32_t FrameType)
{
   return (FrameType == VENC_H264_FRAME_IDR) ? VENC_H264_NAL_TYPE_IDR :
                                               VENC_H264_NAL_TYPE_P;
}

static inline uint32_t
venc_h264_slice_type (uint32_t FrameType)
{
   return venc_frame_is_intra(FrameType) ? 2u : 0u;
}

/* 输入 NV12 的色度格式号，写 0x318 的 src_cfmt。 */
#define VENC_H264_SRC_CFMT_NV12             6u

/*
 * 序列状态，由调用方在两帧之间保存，初值全 0。FrameNum 写片头的 frame_num（IDR
 * 为 0；7.4.3 要求只有参考帧加一，非参考帧的 frame_num 等于前一个参考帧的，所以
 * 调用方要按本帧是否作参考来推进它），PocLsb 写 pic_order_cnt_lsb，两者按 SPS 的 MaxFrameNum 与
 * MaxPicOrderCntLsb 回绕（7.4.3、7.4.2.1.1），回绕后的 0 是合法的值；IdrPicId 只在
 * IDR 帧写进片头，每两个 IDR 帧在 0 与 1 之间交替；RecnIndex 是 0 或 1，指出本帧写
 * 哪一份重建帧，另一份由 P 帧读作参考。HaveIdr 由结果判定在 IDR 帧通过后置 1：
 * 为 0 时序列里还没有可参考的帧，P 帧与非 IDR 的帧内帧按原因拒绝（码流须从 IDR
 * 开始，7.4.1.2.2）。
 */
typedef struct VENC_H264_SEQ {
   uint32_t     FrameNum;        /* frame_num */
   uint32_t     PocLsb;          /* pic_order_cnt_lsb */
   uint32_t     IdrPicId;        /* idr_pic_id，只有 IDR 帧写 */
   uint32_t     RecnIndex;       /* 本帧写哪一份重建帧：0 或 1 */
   uint32_t     HaveIdr;         /* 1 = 序列里已有通过结果判定的 IDR 帧 */
} VENC_H264_SEQ;

/*
 * 一帧的输入。Layout、Ps、Seq 都不能省，指向调用方的结构；GPU 地址是 4 GiB 以下
 * 的 IOVA，写进 32 位的地址条目。
 *
 * DeblockIdc 是片头的 disable_deblocking_filter_idc：0 全开、1 全关、2 只在片边界
 * 关。DeblockBeta 与 DeblockAlpha 是去块的两个偏移，取值 -6～6，按四位补码写进
 * 0x3C4 的 6:3 与 10:7。Recn 与 Thumb 是两份重建帧与两份缩略帧的起点，本帧写哪一份
 * 由 Seq 给出。HeaderLen 是已经写在码流缓冲开头的字节数：IDR 帧是参数集的长度，
 * P 帧与 I 帧是 0。
 *
 * NonRef 为 1 时本帧不作参考：0x3B0 的 nal_ref_idc 与 0x300 的当前帧作参考位都写 0
 *（照厂商驱动的 setup_vepu580_codec，它按片头的 nal_reference_idc 取这一位）。IDR 帧
 * 例外：NonRef 为 1 也照样写 3 与 1（7.4.1 规定 IDR 的 nal_ref_idc 不为 0，见
 * VENC_H264_FRAME_IS_REF）。
 *
 * Roi 可省（NULL 表示不开 ROI）。给出时 0x02C8 与 0x02CC 写它的两块地址（带地址
 * 标志）、0x0300 的 roi_en 与 0x0390 的 roi_qp_en 写 1；另行核对两个地址非 0 且按
 * 8 字节对齐、两个上下限都不大于 51 且下限不大于上限。八个区的 QP 上下限由调优段
 * 写：Rc 给出时取码率出参，否则取 Roi 的两个值。
 */
/*
 * H.264 片头的参考列表修改（至多 1 条）与参考标记 / MMCO（至多 3 条）。
 *
 * VEPU580 片头寄存器 0x03C4（VEPU580_SYNT_SLI2_H264）装 1 条 L0 列表修改，
 * 0x03C8/0x03CC/0x03D0（VEPU580_SYNT_REFM0/1/2_H264）装 IDR 的两个标记或
 * 非 IDR 参考帧的至多 3 条 MMCO 操作（RK3588 TRM 第 1 卷第 5 章
 * part1-ch05-vpu.txt:19483-19703；MPP hal_h264e_vepu580.c:956-1123）。
 * 结构全 0（或指针为 NULL）表示不修改参考列表、按滑动窗口标记，与原写表逐位相同。
 */
#define VENC_H264_MAX_MMCO    3u
#define VENC_H264_MAX_L0_MODS 1u

typedef struct VENC_H264_MMCO {
   uint32_t Op;    /* 1～6（不含结束码 0） */
   uint32_t Param; /* op=1/3: difference_of_pic_nums_minus1; op=2: long_term_pic_num;
                    * op=4: max_long_term_frame_idx_plus1; op=5: 0; op=6: long_term_frame_idx */
   uint32_t LtIdx; /* op=3: long_term_frame_idx (0～15); 其余为 0 */
} VENC_H264_MMCO;

typedef struct VENC_H264_L0_MOD {
   uint32_t Flag;  /* ref_pic_list_modification_flag_l0：0 或 1 */
   uint32_t Idc;   /* modification_of_pic_nums_idc：0、1 或 2（Flag=1 时有效） */
   uint32_t Num;   /* idc=0/1: abs_diff_pic_num_minus1；idc=2: long_term_pic_num */
} VENC_H264_L0_MOD;

typedef struct VENC_H264_REFMARK {
   uint32_t         NoOutputOfPriorPics;   /* IDR: no_output_of_prior_pics_flag (0/1) */
   uint32_t         LongTermReferenceFlag; /* IDR: long_term_reference_flag (0/1) */
   uint32_t         Adaptive;              /* 非 IDR 参考帧: adaptive_ref_pic_marking_mode_flag (0/1) */
   uint32_t         MmcoCount;             /* 非 IDR 参考帧且 Adaptive=1 时有效：0～3 */
   VENC_H264_MMCO   Mmco[VENC_H264_MAX_MMCO];
   VENC_H264_L0_MOD L0Mod;                 /* P 片：参考列表 0 修改 */
} VENC_H264_REFMARK;

typedef struct VENC_H264_FRAME {
   uint32_t     FrameType;       /* VENC_H264_FRAME_IDR、_P 或 _I */
   uint32_t     Qp;              /* 0～51 */
   uint32_t     DeblockIdc;      /* 0～2 */
   int32_t      DeblockBeta;     /* -6～6：0x3C4 的 6:3 */
   int32_t      DeblockAlpha;    /* -6～6：0x3C4 的 10:7 */
   const VENC_H264_LAYOUT *Layout;   /* 宽、高、行距与各段的大小 */
   const VENC_H264_PS     *Ps;       /* 参数集的字段；0x3B4、0x3B8 由它算出 */
   const VENC_H264_SEQ    *Seq;      /* 序列状态 */
   uint32_t     SrcLuma;         /* NV12 亮度起点 */
   uint32_t     SrcChroma;       /* NV12 色度起点 */
   uint32_t     Recn[2];         /* 两份重建帧的起点 */
   uint32_t     Thumb[2];        /* 两份缩略帧的起点 */
   uint32_t     Stream;          /* 码流缓冲的起点 */
   uint32_t     StreamCap;       /* 码流缓冲的容量（字节） */
   uint32_t     HeaderLen;       /* 已写在码流开头的字节数 */
   const VENC_RC_HW *Rc;         /* 码率段的取值；NULL = 固定 QP */
   const VENC_ROI *Roi;          /* ROI 配置块的地址与八个区的 QP 上下限；NULL = 不开 */
   uint32_t     NonRef;          /* 1 = 本帧不作参考：两处参考位写 0（IDR 帧不看） */
   const VENC_H264_REFMARK *RefMark; /* 参考列表修改与参考标记；NULL = 不修改、滑动窗口 */
} VENC_H264_FRAME;

/* 每帧写表的原因码：本层检查入参，内核的核对另由 venc_wtab_check 给出。 */
#define VENC_H264_FRAME_OK                  0u
#define VENC_H264_FRAME_REJ_INPUT           1u   /* 入参的指针为空 */
#define VENC_H264_FRAME_REJ_TYPE            2u   /* 帧类型不是 IDR、P 或 I */
#define VENC_H264_FRAME_REJ_QP              3u   /* QP 大于 51，或码率出参的帧 QP 与本帧不同 */
#define VENC_H264_FRAME_REJ_DEBLOCK         4u   /* 去块号大于 2，或偏移不在 -6～6 */
#define VENC_H264_FRAME_REJ_RECN            5u   /* 重建帧的编号不是 0 或 1 */
#define VENC_H264_FRAME_REJ_SEQ             6u   /* frame_num、POC 或 idr_pic_id 超出 16 位 */
#define VENC_H264_FRAME_REJ_STREAM          7u   /* 码流容量为 0 或上界越过 4 GiB */
#define VENC_H264_FRAME_REJ_ADDRESS         8u   /* 地址加上一段长度越过 4 GiB */
#define VENC_H264_FRAME_REJ_BUFFER          9u   /* 写表已满 */
#define VENC_H264_FRAME_REJ_ROI             10u  /* ROI 的地址为 0、未按 8 字节对齐，或八个区的上下限越界 */
#define VENC_H264_FRAME_REJ_REFMARK         11u  /* 参考列表修改或 MMCO 字段超出硬件范围或与帧类型冲突 */
#define VENC_H264_FRAME_REJ_TOTAL           12u

/* 每帧写表的出参：Code 与返回值相同；Field 是字段名（"frame.type"、"qp"、
 * "rc.pic_qp"、"stream.cap" 等），Value 是该字段的取值或当时的条目数。 */
typedef struct VENC_H264_FRAME_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_H264_FRAME_ERROR;

/*
 * 按一帧的输入把控制段与基础段追加到 Priv。Priv 由调用方用 venc_wtab_init 初始化，
 * 表的当前条目数不限：本层从 Priv->Count 之后追加。成功返回
 * VENC_H264_FRAME_OK；Err 可省（NULL）。
 */
uint32_t
venc_h264_frame_wtab (const VENC_H264_FRAME *In, VENC_WTAB_PRIV *Priv,
                      VENC_H264_FRAME_ERROR *Err);

/* 每帧写表原因码的短名（TYPE、QP、BUFFER 等）；未知码返回 "?"。 */
const char *
venc_h264_frame_reason_name (uint32_t Code);

/*
 * 每一帧的调优段：码率与 λ（0x1000～0x10E0）、参数（0x1700～0x19CC）、RDO
 * （0x2000～0x21E4）、缩放（0x2200～0x2C98）与 OSD（0x3000～0x347C）五段。
 *
 * 取值的来由是厂商驱动的五个设置函数在固定 QP、不开 ROI 与 AQ、不开 OSD 时的
 * 取值（setup_vepu580_rdo_pred、rdo_cfg、rdo_bias_cfg、rc_base、l2），语义沿用、
 * 代码自写：
 * - 码率：没有码率出参（In->Rc 为 NULL）时码率控制不开，九个 QP 调整量与九个偏差
 *   阈值都写 0，八个 ROI 区的 QP 上下限都写本帧的 QP（开了 ROI 时取 In->Roi 的两
 *   个值）；有码率出参时这三组取它的值。QP 图的模式都写 1（厂商在固定 QP 时也写
 *   1）。模式判决的 SAD 阈值与活动度阈值按调优补丁两片都写 4、9、15。
 * - 每帧整段写一遍，因此 AQ 的十六档阈值与步长也写：阈值两片相同，步长按 I 片
 *   与 P 片各一张表（导入的缺省值）。
 * - 色度 KLUT 的偏移与权重按片类型分开：I 片偏移 0、权重取表的第 0 项起；P 片
 *   偏移 3、权重取第 4 项起。厂商的场景分析会在 P 片上按上一帧的运动与纹理再选
 *   一次权重，本库没有跨帧的统计，只用片类型这一条。
 * - 参数段：帧内代价的阈值与权重、量化偏置（I 片与 P 片各一个）、自适应变换的
 *   阈值与权重、运动搜索的 SQI 阈值与权重、帧内预测的逐 QP 权重（都写 0）与 λ
 *   表（五十二个字，第 q 个是 λ 表的第 q 加 6 项，与帧的 QP 无关）。
 * - RDO 段：只写厂商设了值的那些寄存器，其余写 0。
 * - 缩放段：前 576 个字整段取导入的缩放与量化表，其后 103 个偏移写 0（厂商也只填到
 *   表尾，直流值与时钟选择保持 0）。
 * - OSD：不叠加，反色、区域位置与调色板都写 0。八个区域的地址由控制段与基础段
 *   那份写（同为 0 值），这里不重复。
 *
 * 可写区段里保留的偏移不写（0x102C、0x1064～0x106C、0x1078～0x107C、0x172C、
 * 0x1734～0x173C、0x175C、0x1780～0x17FC、0x18D0～0x18FC、0x300C、0x3070～
 * 0x307C）。条目按偏移升序追加，不排序、不核对；调用方在出表前用
 * venc_wtab_finish 排序并核对。
 *
 * 入参只用 FrameType、Qp 与 Rc 三项，其余字段（Layout、Ps、Seq 与各块地址）不看，
 * 可以为空。
 */

/* 调优段写表的原因码：本层检查入参。 */
#define VENC_H264_TUNE_OK                   0u
#define VENC_H264_TUNE_REJ_INPUT            1u   /* 入参的指针为空 */
#define VENC_H264_TUNE_REJ_TYPE             2u   /* 帧类型不是 IDR、P 或 I */
#define VENC_H264_TUNE_REJ_QP               3u   /* QP 大于 51，或码率出参的帧 QP 与本帧不同 */
#define VENC_H264_TUNE_REJ_BUFFER           4u   /* 写表已满 */
#define VENC_H264_TUNE_REJ_TOTAL            5u

/* 调优段写表的出参：Code 与返回值相同；Field 是字段名（"frame"、"priv"、
 * "frame.type"、"qp"、"rc.pic_qp"、"table"），Value 是该字段的取值或当时的
 * 条目数。 */
typedef struct VENC_H264_TUNE_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_H264_TUNE_ERROR;

/*
 * 按一帧的片类型与 QP 把五段追加到 Priv。Priv 由调用方用 venc_wtab_init 初始化；
 * 本层从 Priv->Count 之后追加，不覆盖已有的条目。成功返回 VENC_H264_TUNE_OK；
 * Err 可省（NULL）。
 */
uint32_t
venc_h264_tune_wtab (const VENC_H264_FRAME *In, VENC_WTAB_PRIV *Priv,
                     VENC_H264_TUNE_ERROR *Err);

/* 调优段原因码的短名（INPUT、TYPE、QP、BUFFER 等）；未知码返回 "?"。 */
const char *
venc_h264_tune_reason_name (uint32_t Code);

/*
 * 数值表。数据在 venc_tables_data.c，由同目录的 venc_tables_import.py 从 MPP 的
 * Apache-2.0 文件生成，文件头保留其版权行与许可声明；本层只读，不分配、不写日志、
 * 没有全局可写状态。表的内容是硬件与变换的事实，规范只作旁证：
 *
 * - 缩放与量化表：576 个 32 位字，取 MPP 的 vepu580_540_h264_flat_scl_tab。前六组
 *   每组 64 个 16 位项是 8×8 变换的正向量化系数，对应 QP%6 = 0～5，首项依次 13107、
 *   11916、10082、9362、8192、7282；第 m 组第 (i, j) 项等于
 *   round(2^36 / (normAdjust8x8(m, i, j) × n(i) × n(j)))，normAdjust8x8 取规范的
 *   8-317 与 8-318，n 是 8×8 反变换（8-358～8-381）各基向量的平方和，384 项与规范
 *   推出的值逐项相同（venc_test.c 的 test_flat_scl_spec）。其后的十二组不是 4×4 的
 *   量化表：第 6～11 组是前六组各项的低 8 位，第 12～17 组是高 8 位（第 14、15 组
 *   另置 bit 8，含义无资料），按导入的原样写。16 位项按小端放在 32 位字里，偶数项
 *   在低半字。
 * - λ 表：58 项，第 QP + 6 项是 QP 的 λ；取值单调增。前 6 项本库不用。
 * - 色度 KLUT 的权重：30 个 32 位字，已按硬件的 18 位字段打包。I 片从第 0 项起、
 *   P 片从第 4 项起各取 24 个字整段写进码率段的 0x1084～0x10E0。
 * - AQ 的阈值与步长：各 16 档，取 MPP 的缺省值。
 */
#define VENC_H264_FLAT_SCL_WORDS   576u
#define VENC_H264_FLAT_SCL_CELLS   1152u
#define VENC_H264_LAMBDA_COUNT     58u
#define VENC_H264_AQ_COUNT         16u
#define VENC_H264_KLUT_TABLE_WORDS 30u
#define VENC_H264_KLUT_WORDS       24u
#define VENC_H264_KLUT_I_START     0u
#define VENC_H264_KLUT_P_START     4u

/* 缩放与量化表的 32 位字，共 VENC_H264_FLAT_SCL_WORDS 个。 */
const uint32_t *
venc_h264_flat_scl_words (void);

/* 第 Cell 个 16 位项（0～VENC_H264_FLAT_SCL_CELLS-1）；越界返回 0。 */
uint16_t
venc_h264_flat_scl_cell (uint32_t Cell);

/* λ 表，共 VENC_H264_LAMBDA_COUNT 项；QP 的 λ 在下标 QP + 6。 */
const uint32_t *
venc_h264_lambda_qp (void);

/*
 * 色度 KLUT 的权重：I 片（Intra 非 0）返回第 VENC_H264_KLUT_I_START 项起、P 片
 * 返回第 VENC_H264_KLUT_P_START 项起的 VENC_H264_KLUT_WORDS 个字。表已按 18 位
 * 字段打包，取到的字整段写进寄存器，不在这里拆位。
 */
const uint32_t *
venc_h264_klut_weight (uint32_t Intra);

/* AQ 的阈值，VENC_H264_AQ_COUNT 项。 */
const int32_t *
venc_h264_aq_threshold (void);

/* AQ 的步长：Intra 非 0 取 I 片的表，否则取 P 片的表；各 VENC_H264_AQ_COUNT 项。 */
const int32_t *
venc_h264_aq_step (uint32_t Intra);

/*
 * 每帧的入口与结果。
 *
 * 入口每帧调用一次：按配置算出布局与参数集，把控制段与基础段的 83 条、调优段的
 * 1258 条追加到同一张写表，排序后按内核的规则核对一遍，再核对可写区段的 1341 个
 * 偏移都在表里（缺一个就按 TABLE 拒绝，不补 0）。通过时写表恰好 1341 条，每个偏移
 * 一次。
 * IDR 帧另把 SPS 与 PPS 写在码流缓冲的开头，P 帧假定参数集已经在缓冲里。
 *
 * 结果在作业完成之后调用：拿内核读回的状态段判定成败。通过时给出本帧码流的总长度
 * 并推进序列状态；不通过时写原因，序列状态不动，调用方可以重试同一帧。
 *
 * 序列状态由调用方保存并传进传出，库本身没有跨帧状态。IDR 帧的 frame_num 与
 * pic_order_cnt_lsb 由库按规范写 0，入参的两项不看；P 帧与 I 帧要求 HaveIdr 为 1，
 * 两项小于 SPS 的 MaxFrameNum 与 MaxPicOrderCntLsb（回绕到 0 之后仍然可以编）。
 */

/* 一帧的片头字段，供探针把码流解析回来逐项比较。非 IDR 帧没有 idr_pic_id，这里写
 * 0xFFFF（厂商驱动写全 1）。SliceQpDelta 是片头的 slice_qp_delta，等于 Qp 减 PPS
 * 的 pic_init_qp（26）。 */
typedef struct VENC_H264_SLICE {
   uint32_t     NalRefIdc;       /* 3 */
   uint32_t     NalType;         /* 5 = IDR、1 = 非 IDR */
   uint32_t     SliceType;       /* 2 = I 片、0 = P 片 */
   uint32_t     FrameNum;        /* frame_num */
   uint32_t     IdrPicId;        /* idr_pic_id；非 IDR 帧为 0xFFFF */
   uint32_t     PocLsb;          /* pic_order_cnt_lsb */
   uint32_t     Qp;              /* 本帧的 QP（PPS 的 26 加偏移） */
   int32_t      SliceQpDelta;    /* Qp − 26 */
   uint32_t     DeblockIdc;      /* disable_deblocking_filter_idc */
   int32_t      DeblockBeta;     /* slice_beta_offset_div2 */
   int32_t      DeblockAlpha;    /* slice_alpha_c0_offset_div2 */
} VENC_H264_SLICE;

/*
 * 一帧的入口入参。宽度、高度、profile、level 下限、QP、帧类型、去块三项是配置；
 * LevelMin 为 0 时 level 只按尺寸取（venc_h264_level_select）；Seq 是调用方
 * 保存的序列状态；其余是各块的 GPU 地址与码流缓冲。
 *
 * SrcStride 是 NV12 输入亮度平面的行距（字节），布局要求它不小于宽、是 16 的倍数。
 * SrcChroma 由调用方给出（等于 SrcLuma 加布局的 ChromaStart）。StreamCpu 是码流
 * 缓冲可写的 CPU 指针，IDR 帧要写参数集，P 帧可以给 NULL。ResvStart 与 ResvSize
 * 是本进程的预留区，传给本地核对；没有预留区时 ResvSize 写 0。
 *
 * Layout、Ps、Priv 是库写出结果的存储，由调用方分配，都不能省：布局与参数集的字段
 * 留给调用方在结果判定与下一帧复用，写表就是提交私有数据本身。
 *
 * Rc 可省：不为 NULL 时帧 QP 取 Rc->Qp（Qp 不看），帧类型须与 FrameType
 * 相同，码率段按 venc_rc_hw_params 与参数集的宏块数写；为 NULL 时与不开码率控制
 * 的写法逐字节相同。
 */
typedef struct VENC_H264_ENCODE {
   uint32_t          Width;
   uint32_t          Height;
   uint32_t          Profile;
   uint32_t          LevelMin;    /* level_idc 的下限，0 或 Table A-1 的一档 */
   uint32_t          FrameType;   /* VENC_H264_FRAME_IDR、_P 或 _I */
   uint32_t          Qp;          /* 0～51 */
   uint32_t          DeblockIdc;  /* 0～2 */
   int32_t           DeblockBeta; /* -6～6 */
   int32_t           DeblockAlpha;/* -6～6 */
   VENC_H264_SEQ     Seq;
   uint32_t          SrcLuma;
   uint32_t          SrcChroma;
   uint32_t          SrcStride;
   uint32_t          Recn[2];
   uint32_t          Thumb[2];
   uint32_t          Stream;
   uint8_t          *StreamCpu;
   uint32_t          StreamCap;
   uint64_t          ResvStart;
   uint64_t          ResvSize;
   VENC_H264_LAYOUT *Layout;
   VENC_H264_PS     *Ps;
   VENC_WTAB_PRIV   *Priv;
   const VENC_RC_FRAME *Rc;      /* 码率控制的决定（venc_rc_frame_start 的出参）；NULL = 按 Qp 固定 */
} VENC_H264_ENCODE;

/* 一帧的出参：参数集长度、片头字段、写表的条数与两个回绕的模。HeaderLen 是 IDR
 * 帧写在码流开头的字节数（SPS 加 PPS），P 帧为 0；FrameBytes 只在结果判定通过之后
 * 有意义；MaxFrameNum 与 MaxPocLsb 由本帧的参数集算出，供结果判定推进序列状态。 */
typedef struct VENC_H264_OUT {
   uint32_t          HeaderLen;
   uint32_t          FrameBytes;
   uint32_t          EntryCount;    /* 写表条数，通过时为 1341 */
   uint32_t          AddressCount;  /* 带地址标志的条数 */
   uint32_t          MaxFrameNum;   /* 2^(log2_max_frame_num_minus4 + 4)，结果判定按它回绕 */
   uint32_t          MaxPocLsb;     /* 2^(log2_max_pic_order_cnt_lsb_minus4 + 4) */
   VENC_H264_SLICE   Slice;
} VENC_H264_OUT;

/* 每帧入口的原因码。Layout、Ps、Frame、Table 与 RC 五类另把内层的码放在 Inner 里（RC
 * 一类是 venc_rc.h 的原因码）。 */
#define VENC_H264_BUILD_OK                  0u
#define VENC_H264_BUILD_REJ_INPUT           1u   /* 入参的指针为空 */
#define VENC_H264_BUILD_REJ_LAYOUT          2u   /* 布局拒绝 */
#define VENC_H264_BUILD_REJ_PS              3u   /* 参数集拒绝 */
#define VENC_H264_BUILD_REJ_TYPE            4u   /* 帧类型不是 IDR、P 或 I */
#define VENC_H264_BUILD_REJ_QP              5u   /* QP 大于 51 */
#define VENC_H264_BUILD_REJ_DEBLOCK         6u   /* 去块号大于 2，或偏移不在 -6～6 */
#define VENC_H264_BUILD_REJ_SEQ             7u   /* 序列状态越界，或 P 帧、I 帧之前没有 IDR（HaveIdr 为 0） */
#define VENC_H264_BUILD_REJ_STREAM_MIN      8u   /* 码流容量小于布局的最小值 */
#define VENC_H264_BUILD_REJ_STREAM_HDR      9u   /* IDR 帧没有可写的 CPU 指针 */
#define VENC_H264_BUILD_REJ_FRAME           10u  /* 控制段与基础段的入参检查 */
#define VENC_H264_BUILD_REJ_TABLE           11u  /* 写表本地核对未通过，或有可写偏移没写 */
#define VENC_H264_BUILD_REJ_RC              12u  /* 码率出参与本帧不符，或码率段的取值被拒 */
#define VENC_H264_BUILD_REJ_EXT_PS          13u  /* 外部参数集的字段被拒（只有外部参数集入口产生） */
#define VENC_H264_BUILD_REJ_TOTAL           14u

/* 入口的出参：Code 与返回值相同；Field 是字段名（"width"、"stream.cap" 等），Value
 * 是该字段的取值或条目数；Inner 是 Layout、Ps、Frame、Table、RC 五类与外部参数集的
 * EXT_PS 一类的内层原因码，其余为 0；Detail 是写表核对失败时的寄存器偏移，其余为 0。
 * 写表缺可写偏移时由 venc_wtab_finish 的整表齐备一步拒绝：Field 是
 * "entry.full_table"、Inner 是 VENC_WTAB_REJ_FORMAT、Detail 是缺的第一个偏移。 */
typedef struct VENC_H264_BUILD_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
   uint32_t     Inner;
   uint32_t     Detail;
} VENC_H264_BUILD_ERROR;

/*
 * 按一帧的入参算出写表（写到 In->Priv），IDR 帧另写参数集。成功返回
 * VENC_H264_BUILD_OK，Out 给出条数与片头字段；Err 可省（NULL）。被拒时 In->Priv
 * 的内容不作数，码流缓冲不写。
 */
uint32_t
venc_h264_build (const VENC_H264_ENCODE *In, VENC_H264_OUT *Out,
                 VENC_H264_BUILD_ERROR *Err);

/* 入口原因码的短名（INPUT、LAYOUT、SEQ、TABLE 等）；未知码返回 "?"。 */
const char *
venc_h264_build_reason_name (uint32_t Code);

/*
 * 结果判定的入参：内核在作业完成或失败时读回的三个状态寄存器与本帧的码流容量。
 * Status 是 0x02C（bit0 完成、bit2 安全清除完成、bit4～bit9 是错误位）；StreamBytes
 * 是 0x4000（本次写出的字节数）；WritePtr 是 0x402C（bit0 是溢出位）；StreamCap 与
 * 入口的容量相同。
 */
typedef struct VENC_H264_STATUS {
   uint32_t     Status;
   uint32_t     StreamBytes;
   uint32_t     WritePtr;
   uint32_t     StreamCap;
} VENC_H264_STATUS;

/* 结果判定的原因码。判定次序就是下面的次序。 */
#define VENC_H264_FINISH_OK                 0u
#define VENC_H264_FINISH_REJ_INPUT          1u   /* 入参的指针为空，或 Out 不是入口通过后的出参 */
#define VENC_H264_FINISH_REJ_INCOMPLETE     2u   /* 0x02C 没有 bit0 */
#define VENC_H264_FINISH_REJ_ERROR          3u   /* 0x02C 有错误位 */
#define VENC_H264_FINISH_REJ_LENGTH_ZERO    4u   /* 0x4000 为 0 */
#define VENC_H264_FINISH_REJ_LENGTH_MAX     5u   /* 参数集长度加 0x4000 超过容量 */
#define VENC_H264_FINISH_REJ_OVERFLOW       6u   /* 0x402C 的 bit0 为 1 */
#define VENC_H264_FINISH_REJ_TOTAL          7u

/* 结果判定的出参：Code 与返回值相同；Field 是字段名（"status.reg"、
 * "status.length"、"status.writeptr"）；Value 是寄存器的读数或字节数；Bits 是
 * 0x02C 的错误位（其余原因为 0）；Limit 是判定用到的容量。 */
typedef struct VENC_H264_FINISH_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
   uint32_t     Bits;
   uint32_t     Limit;
} VENC_H264_FINISH_ERROR;

/*
 * 按状态读数判定本帧：0x02C 有 bit0 且没有错误位；0x4000 非 0 且参数集长度加它
 * 不超过容量；0x402C 没有溢出位。通过时 Out->FrameBytes 写本帧码流的总长度（参数集
 * 长度加 0x4000），并推进 Seq：frame_num 与 pic_order_cnt_lsb 各加一与加二（按 Out
 * 的 MaxFrameNum 与 MaxPocLsb 回绕），交换重建帧的编号；IDR 帧推进成 IDR 之后的第一
 * 帧（frame_num 1、POC 2），把 idr_pic_id 写为另一个值，并置 HaveIdr。不通过时写
 * 原因，Seq 不动。Err 可省（NULL）。
 */
uint32_t
venc_h264_finish (const VENC_H264_STATUS *Status, VENC_H264_OUT *Out,
                  VENC_H264_SEQ *Seq, VENC_H264_FINISH_ERROR *Err);

/*
 * 把一帧的结果换成码率控制 venc_rc_frame_end 的入参：实际位数是本帧码流的总长度
 * （Out->FrameBytes，IDR 帧含参数集）乘 8；QP 和是内核读回的 0x400C（各宏块
 * QP 之和），原样传入；块数是参数集的宏块数。Out 须是 venc_h264_finish 通过后
 * 的出参（FrameBytes 非 0）。成功返回 VENC_H264_FINISH_OK；Err 可省。
 */
uint32_t
venc_h264_rc_result (const VENC_H264_OUT *Out, const VENC_H264_PS *Ps,
                     uint32_t QpSum, VENC_RC_RESULT *Res,
                     VENC_H264_FINISH_ERROR *Err);

/* 结果判定原因码的短名（INPUT、INCOMPLETE、ERROR、LENGTH_ZERO 等）；未知码返回 "?"。 */
const char *
venc_h264_finish_reason_name (uint32_t Code);

/* ---- 外部参数集入口 ---- */

/*
 * 外部参数集入口：参数集由调用方（宿主）写在码流缓冲的开头，驱动只写片的 NAL。
 *
 * D3D12 视频编码规定宿主按 API 的载荷写出整条码流，包括 VUI、VPS、SPS、PPS 与片头
 * 之外的头；库因此不写参数集，片的 NAL 从调用方给的起点开始写，结果的字节数只是片
 * NAL 的字节数。调用方逐帧给出帧号、POC、idr_pic_id 与本帧读写哪几块重建帧，库不
 * 推进、不保存跨帧状态：同一组入参每次写出的写表相同。
 *
 * 与自写参数集的原入口相比，只有取值的来源不同：参数集的字段来自下面的
 * VENC_H264_EXT_PS，帧号、POC 与重建帧来自本帧的入参。写表的算法、两层写表函数与
 * 本地核对是同一份，所以同一帧同一组字段时两条路径的写表相同。
 *
 * 参数集的期望值由 D3D12 规范第 6.0.0 节给出（pic_init_qp_minus26 0、两个色度 QP
 * 偏移 0、weighted_pred_flag 0、deblocking_filter_control_present_flag 1、
 * constrained_intra_pred_flag 按配置标志、transform_8x8_mode_flag 只在 High）；
 * 本层只核范围，取值由调用方的换算给出。
 */

/* 调用方给出的参数集字段：字段名与 SPS、PPS 的语法元素同名，取值的单位与规范一致。 */
typedef struct VENC_H264_EXT_PS {
   uint32_t     Profile;               /* profile_idc：66、77、100 */
   uint32_t     PocType;               /* pic_order_cnt_type：0 或 2 */
   uint32_t     Log2MaxFrameNumMinus4; /* 0～12 */
   uint32_t     Log2MaxPocLsbMinus4;   /* 0～12；PocType 为 2 时只定硬件过渡片头里 POC 低位的位宽 */
   uint32_t     EntropyCabac;          /* entropy_coding_mode_flag */
   uint32_t     Transform8x8;          /* transform_8x8_mode_flag，只有 100 收 1 */
   uint32_t     ConstrainedIntra;      /* constrained_intra_pred_flag */
   uint32_t     Direct8x8;             /* direct_8x8_inference_flag */
   uint32_t     NumRefIdxL0;           /* num_ref_idx_l0_default_active_minus1 加一：只收 1 */
   uint32_t     NumRefIdxL1;           /* 同上，L1：只收 1 */
   uint32_t     PicInitQp;             /* pic_init_qp_minus26 加 26：0～51 */
   int32_t      ChromaQpOffset;        /* chroma_qp_index_offset：-12～12 */
   int32_t      SecondChromaQpOffset;  /* second_chroma_qp_index_offset：-12～12 */
   uint32_t     WeightedPred;          /* weighted_pred_flag：只收 0 */
   uint32_t     DeblockPresent;        /* deblocking_filter_control_present_flag */
   uint32_t     PpsId;                 /* pic_parameter_set_id：0～255 */
} VENC_H264_EXT_PS;

/* 外部参数集的原因码。1～7 是配置检查的 VENC_H264_CFG_REJ_*，与布局、参数集同一套；
 * 8 起是外部参数集自己的。判定的次序就是下表的次序。 */
#define VENC_H264_EXT_OK                   VENC_H264_CFG_OK
#define VENC_H264_EXT_REJ_POC_TYPE         8u   /* PocType 不是 0 或 2 */
#define VENC_H264_EXT_REJ_LOG2             9u   /* 两个长度位任一大于 12 */
#define VENC_H264_EXT_REJ_ENTROPY          10u  /* profile 66 而 EntropyCabac 为 1 */
#define VENC_H264_EXT_REJ_TRANSFORM        11u  /* Transform8x8 为 1 而 profile 不是 100 */
#define VENC_H264_EXT_REJ_REF_IDX          12u  /* 参考列表 0 或 1 的缺省数量不是 1 */
#define VENC_H264_EXT_REJ_QP               13u  /* 起始 QP 大于 51，或色度偏移不在 -12～12 */
#define VENC_H264_EXT_REJ_WEIGHTED         14u  /* WeightedPred 不是 0 */
#define VENC_H264_EXT_REJ_PPS_ID           15u  /* PpsId 大于 255 */
#define VENC_H264_EXT_REJ_FLAG             16u  /* 四个 0/1 字段任一大于 1 */
#define VENC_H264_EXT_REJ_TOTAL            17u

/* 外部参数集的出参：Code 与返回值相同；Field 是字段名（"poc_type"、
 * "pic_parameter_set_id" 等），Value 是该字段的取值。 */
typedef struct VENC_H264_EXT_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_H264_EXT_ERROR;

/*
 * 按调用方的字段核对并填出一份参数集。Ext 与 Ps 都不能省。宽、高、profile 先按
 * venc_h264_check_config 判（1～7），其余字段按次序判：POC 类型、两个长度位、熵编码
 * 与 profile 的搭配、8×8 变换与 profile 的搭配、两个参考列表的缺省数量、起始 QP 与
 * 两个色度偏移、加权预测、PPS 编号、四个 0/1 字段。
 *
 * 填出的 Ps 里 SpsLen 与 PpsLen 写 0：外部参数集入口不写参数集字节。宽高、宏块数、
 * 裁剪四项按本层自写参数集的算法从 Width、Height 算（与 venc_h264_write_headers
 * 相同）；LevelIdc 取 venc_h264_level_for_mbs 的结果，只供打印与水平方向运动搜索的
 * 上限用，不写进任何寄存器。
 *
 * 返回 VENC_H264_EXT_OK 或原因码；Err 可省（NULL）。被拒时 Ps 全为 0。
 */
uint32_t
venc_h264_ext_ps (const VENC_H264_EXT_PS *Ext, uint32_t Width, uint32_t Height,
                  VENC_H264_PS *Ps, VENC_H264_EXT_ERROR *Err);

/* 外部参数集原因码的短名（POC_TYPE、LOG2、FLAG 等）；未知码返回 "?"。 */
const char *
venc_h264_ext_reason_name (uint32_t Code);

/*
 * 外部参数集入口的一帧入参。Width、Height 与 SrcStride 是配置（布局与宏块数由它
 * 算）；Ps 是调用方给出的参数集字段，PsOut 是库按它填出的参数集（两者都不能省，
 * PsOut 留着给结果判定与下一帧复用）；Priv 是写表的存储。
 *
 * FrameNum 是片头要写的 frame_num，调用方已按 MaxFrameNum 回绕；Poc 是完整的 POC，
 * 库取低位写片头（不大于 MaxPocLsb 的值也收）。IdrPicId 只有 IDR 帧写进片头，非 IDR
 * 帧的片头没有这个字段（写 0xFFFF，7.3.3 只在 IdrPicFlag 为 1 时有 idr_pic_id）。
 * RecnWrite、ThumbWrite 是本帧写的重建帧与缩略帧，RecnRef、ThumbRef 是参考读的那
 * 两块；帧内帧（IDR 与 I）不读参考，后两项不看。
 *
 * NonRef 为 1 表示本帧不作参考（P 帧与 I 帧可以，nal_ref_idc 写 0）；FrameType 为
 * IDR 时这一位收下但不起作用：IDR 一律按作参考写片头（nal_ref_idc 3、当前帧作参考
 * 位 1，7.4.1），WebCodecs 的手动参考下关键帧可以不带 update。
 *
 * Stream 是缓冲地址加本帧的 FrameStartOffset：参数集由调用方写在它之前。因此本帧的
 * HeaderLen 恒为 0，StreamCap 只要求非 0 且上界不越过 4 GiB，不按布局的 StreamMin
 * 判：码流缓冲的大小由宿主定，容量不够由硬件的溢出位报出（结果判定按 OVERFLOW 与
 * LENGTH_MAX 拒绝）。Rc 与 VENC_H264_ENCODE.Rc 相同，可省。
 *
 * Roi 可省：给出时本帧开 ROI，写表把两块缓冲的地址写进 0x02C8 与 0x02CC（带地址
 * 标志），0x0300 的 roi_en 与 0x0390 的 roi_qp_en 置 1。码率控制开时八个区的 QP
 * 上下限仍取码率出参；不开时取 Roi 的两个值，把块 QP 的调整量放进来。
 */
typedef struct VENC_H264_ENCODE_EXT {
   uint32_t          Width;
   uint32_t          Height;
   const VENC_H264_EXT_PS *Ps;    /* 调用方给出的参数集字段 */
   uint32_t          FrameType;   /* VENC_H264_FRAME_IDR、_P 或 _I */
   uint32_t          NonRef;      /* 1 = 本帧不作参考（IDR 帧不看） */
   uint32_t          Qp;          /* 0～51 */
   uint32_t          DeblockIdc;  /* 0～2 */
   int32_t           DeblockBeta; /* -6～6 */
   int32_t           DeblockAlpha;/* -6～6 */
   uint32_t          FrameNum;    /* frame_num，已按 MaxFrameNum 回绕 */
   uint32_t          Poc;         /* 完整的 POC，写片头时取低位 */
   uint32_t          IdrPicId;    /* idr_pic_id，只有 IDR 帧写进片头 */
   uint32_t          SrcLuma;
   uint32_t          SrcChroma;
   uint32_t          SrcStride;
   uint32_t          RecnWrite;   /* 本帧写的重建帧 */
   uint32_t          ThumbWrite;  /* 本帧写的缩略帧 */
   uint32_t          RecnRef;     /* 参考读的重建帧（帧内帧不看） */
   uint32_t          ThumbRef;    /* 参考读的缩略帧（帧内帧不看） */
   uint32_t          Stream;      /* 码流缓冲的起点加本帧的 FrameStartOffset */
   uint32_t          StreamCap;
   uint64_t          ResvStart;
   uint64_t          ResvSize;
   VENC_H264_LAYOUT *Layout;
   VENC_H264_PS     *PsOut;       /* 库填出的参数集 */
   VENC_WTAB_PRIV   *Priv;
   const VENC_RC_FRAME *Rc;
   const VENC_ROI   *Roi;         /* ROI 配置块的地址与八个区的 QP 上下限；NULL = 不开 */
   const VENC_H264_REFMARK *RefMark; /* 参考列表修改与参考标记；NULL = 不修改、滑动窗口 */
} VENC_H264_ENCODE_EXT;

/*
 * 外部参数集入口：按一帧的入参算出写表（写到 In->Priv）与参数集（写到 In->PsOut），
 * 不写参数集字节。成功返回 VENC_H264_BUILD_OK，Out 给出条数、片头字段与两个模；
 * Err 可省（NULL）。被拒时 In->Priv 的内容不作数，码流缓冲不写。
 *
 * 判定的次序：入参的指针 → 布局 → 外部参数集（原因码是 VENC_H264_BUILD_REJ_EXT_PS，
 * 内层码在 Inner） → 帧类型与 NonRef → QP 与码率出参 → 去块三项 → 帧号与 POC（IDR
 * 帧的 frame_num 必须为 0，7.4.3） → 码率段的取值 → 两层写表、排序与本地核对、全覆盖
 * 判定。原因码与 venc_h264_build 共用一套；外部参数集的拒绝用它自己的 13 号。
 */
uint32_t
venc_h264_build_ext (const VENC_H264_ENCODE_EXT *In, VENC_H264_OUT *Out,
                     VENC_H264_BUILD_ERROR *Err);

/*
 * 外部参数集入口的结果判定：判定的次序、原因码与 venc_h264_finish 相同，通过时
 * Out->FrameBytes 是 0x4000 的读数（本入口的 HeaderLen 为 0，结果不含参数集长度）。
 *
 * 库不推进任何序列状态，也不接收序列状态：帧号、POC 与重建帧由调用方逐帧给。
 * 码率的结果换算照用 venc_h264_rc_result。Err 可省（NULL）。
 */
uint32_t
venc_h264_finish_ext (const VENC_H264_STATUS *Status, VENC_H264_OUT *Out,
                      VENC_H264_FINISH_ERROR *Err);

/* ---- 外部参数集：片头改写（POC 类型 2）在此之后 ---- */

/* ---- 片头改写（POC 类型 2） ---- */

/*
 * POC 类型 2 的片头改写：硬件按 POC 类型 0 写片头，宿主按 POC 类型 2 写 SPS 时，
 * 硬件写出的片 NAL 里多了一个 pic_order_cnt_lsb，解码端按宿主的 SPS 解析片头会
 * 错位。本层在作业完成之后把整片改写成 POC 类型 2 的片 NAL：读回硬件写出的片头、
 * 原样写回但不写 pic_order_cnt_lsb，片数据按去掉的位数移动。
 *
 * 硬件的片头只按 POC 类型 0 写：基础段的 0x3B4 只有 log2_max_frame_num_minus4、
 * direct_8x8_inference_flag 与 POC 低位位宽三个字段，没有 POC 类型；厂商驱动在
 * VEPU580 上固定按 POC 类型 0 配置硬件，用户要 POC 类型 2 时在作业完成后改写
 * （hal_h264e_stream_amend.c 的 h264e_vepu_stream_amend_proc）。
 *
 * 读与写都在去转义之后的 RBSP 上做（7.4.1）：读的时候跳过防竞争字节 0x03，写的时候
 * 整段重新转义。片头与片数据的接缝处因此也正确，改写后 NAL 可能变长（CAVLC 位移
 * 之后新出现 00 00 0x 要补防竞争字节，本库的单测里有一例多 1 字节）。
 *
 * 一个片 NAL 只有一个起始码：FULL_FRAME 一帧一片，本层不改写多片的码流。
 */

/* 片头改写的原因码。判定的次序就是下表的次序：入参、POC 类型、起始码、NAL 头、
 * 片头读不完、片头的取值、容量。NAL 头字节只要在（SrcLen 5 以上）就先判 NAL；
 * 连头字节都没有（SrcLen 4）才报片头读不完，Value 取 SrcLen。 */
#define VENC_H264_POC2_OK                   0u
#define VENC_H264_POC2_REJ_INPUT            1u   /* 指针为空，或 Src 与 Dst 重叠 */
#define VENC_H264_POC2_REJ_POC_TYPE         2u   /* Ps->PocType 不是 2 */
#define VENC_H264_POC2_REJ_START_CODE       3u   /* 开头不是四字节起始码，或之后还有起始码 */
#define VENC_H264_POC2_REJ_NAL              4u   /* forbidden_zero_bit 或 nal_unit_type、nal_ref_idc 不合规 */
#define VENC_H264_POC2_REJ_TRUNCATED        5u   /* 片头没读完就到了末尾，或没有 rbsp_stop_one_bit */
#define VENC_H264_POC2_REJ_FIELD            6u   /* 片头的取值本层不支持 */
#define VENC_H264_POC2_REJ_BUFFER           7u   /* DstCap 小于写出所需的字节数 */
#define VENC_H264_POC2_REJ_REFMARK          8u   /* 硬件写出的参考标记或列表修改与请求不符 */
#define VENC_H264_POC2_REJ_TOTAL            9u

/* 片头改写的出参：Code 与返回值相同；Field 是字段名（"src"、"dst"、"start_code"、
 * "nal_unit_type"、"num_ref_idx_active_override_flag" 等），Value 是该字段的取值或
 * 位置：INPUT 时空指针为 0、两段重叠时为重叠的字节数；START_CODE 时是出错的位置；
 * TRUNCATED 时是已读的位数（NAL 头字节都没有时是 SrcLen）；BUFFER 时是改写后所需
 * 的字节数；REFMARK 时 Value 为硬件实际写出值、Expected 为请求的期望值。 */
typedef struct VENC_H264_POC2_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
   uint32_t     Expected;
} VENC_H264_POC2_ERROR;

/*
 * 把一个按 POC 类型 0 写出的片 NAL 改写成 POC 类型 2 的片 NAL。
 *
 * Src 是硬件写出的一个片 NAL：四字节起始码、NAL 头、按 POC 类型 0 写的片头与片数据。
 * Dst 是写出的同一片的 NAL：四字节起始码、同一个 NAL 头、不含 pic_order_cnt_lsb 的
 * 片头与移动之后的片数据；*DstLen 是它的字节数。Ps 给出读片头要用的字段（两个长度位、
 * 熵编码、去块参数存在）与 PocType，PocType 必须是 2。Ps 里其余字段本层不用。
 *
 * 片头按 7.3.3 读：first_mb_in_slice、slice_type、pic_parameter_set_id、frame_num、
 * IDR 帧的 idr_pic_id、pic_order_cnt_lsb（读出来丢掉）、P 片的
 * num_ref_idx_active_override_flag 与 ref_pic_list_modification()（循环到 idc=3）、
 * nal_ref_idc 非 0 时的 dec_ref_pic_marking()（IDR 读两位标志；非 IDR 读
 * adaptive_ref_pic_marking_mode_flag 并在为 1 时循环读 MMCO 到 op=0）、CABAC 且非 I
 * 片的 cabac_init_idc、slice_qp_delta、去块参数存在时的 disable_deblocking_filter_idc
 * 与两个偏移。写回时按通用语法原样转写参考列表修改与 MMCO。
 *
 * Want 可省（NULL 表示只转写、不比对）：非空时逐项比对硬件写出的参考列表修改、IDR
 * 标志与 MMCO 是否与请求一致，不一致时按 REJ_REFMARK 拒绝，并在 Err 填出字段名、
 * Expected（期望）与 Value（实际）。
 *
 * 读到本层不支持的取值时按 FIELD 拒绝，不猜它的语义：first_mb_in_slice 不为 0、片
 * 类型不是 I 或 P、num_ref_idx_active_override_flag 不为 0、非法的 idc 或 MMCO 操作
 * 码、cabac_init_idc 大于 2、disable_deblocking_filter_idc 大于 2。
 *
 * Dst 与 Src 不能是同一块（改写可能变长），重叠时按 INPUT 拒绝；DstCap 不够时按
 * BUFFER 拒绝并在 Value 给出所需的字节数。返回 VENC_H264_POC2_OK 或原因码；被拒时
 * *DstLen 写 0。Err 可省（NULL）。
 */
uint32_t
venc_h264_slice_poc2 (const VENC_H264_PS *Ps, const uint8_t *Src, uint32_t SrcLen,
                      uint8_t *Dst, uint32_t DstCap, uint32_t *DstLen,
                      const VENC_H264_REFMARK *Want,
                      VENC_H264_POC2_ERROR *Err);

/* 片头改写原因码的短名（INPUT、POC_TYPE、START_CODE 等）；未知码返回 "?"。 */
const char *
venc_h264_poc2_reason_name (uint32_t Code);

/* ---- 参考帧管理（venc_h264_refs.c） ---- */

/*
 * 与 API 无关的参考帧管理：参考标记与 L0 修改的规范化、L0 参考与描述符表的一致
 * 核对、一次编码器会话里长期参考的状态。入参是本节的中立结构，前端各自把 API 的
 * 结构换过来（目前只有 D3D12 前端，换算在 src/panfrost/d3d12/d3d12_video_enc_map.c，
 * 它再把本节的原因码换回自己的原因码）。出参的 Field 沿用 D3D12 结构字段名的式样
 * （"pRefPicMarkingOperationsCommands"、"List0ReferenceFrame" 等），前端的日志、
 * 元数据与单测按这些字段名核对。
 */
#define VENC_H264_REFS_OK            0u
#define VENC_H264_REFS_REJ_INPUT     1u   /* 入参指针为空、计数非 0 而数组指针为空，或 MaxFrameNum 为 0 */
#define VENC_H264_REFS_REJ_REF       2u   /* L0 参考与描述符表不一致，或 L0 的下标落在表外 */
#define VENC_H264_REFS_REJ_MARKING   3u   /* 参考标记或列表修改语法非法，或超出硬件条数上限 */
#define VENC_H264_REFS_REJ_SESSION   4u   /* 本会话还没有 IDR，或长期帧索引本会话没有建立 */

/* 出参：Code 与返回值相同；Field 是字段名，Value 是该字段的取值或读到的计数。 */
typedef struct VENC_H264_REFS_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VENC_H264_REFS_ERROR;

/* 一条参考标记命令、一条 L0 修改命令、一个主机 DPB 描述符（H.264 语法元素一一对应）。
 * 成员的类型、次序与个数不要改：D3D12 前端把 DDI 的数组按指针直接当本结构读，布局由
 * d3d12_video_enc.c 的 _Static_assert 锁住。 */
typedef struct VENC_H264_MMCO_CMD {
   uint8_t      MemoryManagementControlOperation;
   uint32_t     DifferenceOfPicNumsMinus1;
   uint32_t     LongTermPicNum;
   uint32_t     LongTermFrameIdx;
   uint32_t     MaxLongTermFrameIdxPlus1;
} VENC_H264_MMCO_CMD;

typedef struct VENC_H264_MOD_CMD {
   uint8_t      ModificationOfPicNumsIdc;
   uint32_t     AbsDiffPicNumMinus1;
   uint32_t     LongTermPicNum;
} VENC_H264_MOD_CMD;

typedef struct VENC_H264_REF_DESC {
   uint32_t     ReconstructedPictureResourceIndex;
   int32_t      IsLongTermReference;
   uint32_t     LongTermPictureIdx;
   uint32_t     PictureOrderCountNumber;
   uint32_t     FrameDecodingOrderNumber;
   uint32_t     TemporalLayerIndex;
} VENC_H264_REF_DESC;

/*
 * 规范化与一致核对读的那几项（一帧图像控制的子集）。成员名沿用原来的写法，两个
 * 函数的函数体因此原样搬。List0ReferenceFrame 是 L0 的第一项，即参考帧在重建帧
 * 描述符表（Descs）里的下标。
 */
typedef struct VENC_H264_REFS_IN {
   uint32_t     UsedAsReference;            /* 本帧作参考：0 或 1 */
   uint32_t     PictureOrderCountNumber;    /* 完整的 POC */
   uint32_t     FrameDecodingOrderNumber;   /* 解码顺序的帧号 */
   uint32_t     ReferenceFramesReconPictureDescriptorsCount; /* 描述符表的条目数 */
   uint32_t     List0ReferenceFrame;        /* L0 的第一项：参考在描述符表里的下标 */
   uint32_t     AdaptiveRefPicMarkingModeFlag; /* adaptive_ref_pic_marking_mode_flag：0 或 1 */
   uint32_t     RefPicMarkingOperationsCommandsCount; /* Mmco 的条数（结束码 0 可有可无） */
   uint32_t     List0RefPicModificationsCount; /* L0Mods 的条数（结束码 3 可有可无） */
   uint32_t     List1RefPicModificationsCount; /* 只收 0 */
   const VENC_H264_MMCO_CMD *Mmco;          /* 参考标记命令（可为 NULL） */
   const VENC_H264_MOD_CMD  *L0Mods;        /* L0 修改命令（可为 NULL） */
   const VENC_H264_REF_DESC *Descs;         /* 主机 DPB 的描述符表（可为 NULL：不核一致） */
} VENC_H264_REFS_IN;

/*
 * 把 H.264 参考标记与列表修改按 VEPU580 的容量规范化为定长 VENC_H264_REFMARK
 * （D3D12 前端只在 VideoEncodeH264Ltr 打开时调）：
 * - IDR：adaptive=1 置 LongTermReferenceFlag=1，忽略操作列表、仅核对操作码在 0～6，
 *   L0 修改必须为 0（规约 D3D12_Video_Encoding_H264_HEVC.md:2934-2940；Chromium
 *   d3d12_video_encode_h264_delegate.cc:474-479, 534-540；mesa 前端占位 1 条）；
 * - 非参考帧（UsedAsReference=0）：片头无 dec_ref_pic_marking()，忽略 MMCO 不写也不拒
 *   （Chromium L1T2 T1 / L1T3 T2 仍带 adaptive=1 与 MMCO）；
 * - P/I 参考帧：adaptive=1 时收至多 3 条真实 MMCO（1～6），结束码 0 可有可无；
 * - P 帧 L0 修改：收至多 1 条真实修改（idc=0/1/2），结束码 3 可有可无；帧内帧必须为 0；
 * - L1 修改一律必须为 0。
 *
 * FrameType 是 VENC_H264_FRAME_IDR、_P 或 _I，IsIntra 是 venc_frame_is_intra 的结果。
 * Pic 或 Rm 为空按 INPUT 拒绝（字段 "pic"，取值 0）。返回 VENC_H264_REFS_OK 或原因码；
 * 被拒时 Rm 的内容不能用。Err 可省（NULL）。
 */
uint32_t
venc_h264_refmark_normalize (const VENC_H264_REFS_IN *Pic, uint32_t FrameType,
                             uint32_t IsIntra, VENC_H264_REFMARK *Rm,
                             VENC_H264_REFS_ERROR *Err);

/*
 * P 帧参考一致性核对（Descs 非空时），只对 P 帧调用：保证解码端构造出的
 * RefPicList0[0] 与硬件读的 L0[0] 重建帧是同一张图。Rm 是
 * venc_h264_refmark_normalize 的结果，CurrFrameNum 是本帧的 frame_num，MaxFrameNum
 * 是 2^(log2_max_frame_num_minus4 + 4)。
 * - idc=2：L0[0] 必须是长期参考且 LongTermPictureIdx == long_term_pic_num；
 * - idc=0/1：L0[0] 必须是短期参考且 frame_num 等于按 8.2.4.3.1 算出的目标 PicNum；
 * - 无修改：L0[0] 必须是 8.2.4.2.1 默认排序的第一项（短期按 PicNum 降序在前，长期
 *   按 LongTermPicNum 升序在后；跳过上游 HMFT 放在表里的当前帧条目）。
 *
 * Pic 或 Rm 为空按 INPUT 拒绝（字段 "pic"）；Descs 为空时不核对，返回 OK；MaxFrameNum
 * 为 0 按 INPUT 拒绝（字段 "MaxFrameNum"）；L0 的下标落在描述符表外按 REF 拒绝（字段
 * "List0ReferenceFrame"，取值是下标）。不一致时按 REF 拒绝；idc=0/1 的差值不小于
 * MaxFrameNum 时按 MARKING 拒绝。Err 可省（NULL）。
 */
uint32_t
venc_h264_ref_consistency_check (const VENC_H264_REFS_IN *Pic,
                                 const VENC_H264_REFMARK *Rm,
                                 uint32_t CurrFrameNum, uint32_t MaxFrameNum,
                                 VENC_H264_REFS_ERROR *Err);

/* 长期参考状态机读的那几项（一帧换算结果的子集）。 */
typedef struct VENC_H264_REF_PIC {
   uint32_t          FrameType;             /* VENC_H264_FRAME_IDR、_P 或 _I */
   uint32_t          NonRef;                /* 1 = 本帧不作参考 */
   uint32_t          FrameNum;              /* frame_num（按 MaxFrameNum 取模之后） */
   uint32_t          Poc;                   /* 完整的 POC */
   VENC_H264_REFMARK RefMark;               /* 规范化后的 L0 修改与参考标记 */
} VENC_H264_REF_PIC;

/*
 * 一次编码器会话里 H.264 长期参考的状态（8.2.5.4 的 MaxLongTermFrameIdx 与"哪些
 * 长期帧索引上有图"）。会话指一次建编码器到拆编码器：应用换分辨率重建编码器时是
 * 一次新会话，状态从全 0 起。
 *
 * 为什么要在驱动里记一份：长期参考的索引只由片头的 MMCO 建立，解码端按收到的片头
 * 推进同一份状态。应用（Chromium 的 D3D12VEA 委托）每帧按自己那份状态发 MMCO 4 与
 * MMCO 6；重建之后若第一帧不是 IDR、或 MMCO 引用了本会话还没建立的长期帧索引，解
 * 码端在 8.2.5.4 上找不到那张图，只能丢掉这一帧（实测 L1T2 换分辨率的爬坡期约 25%
 * 的帧就是这样丢的：编码侧 `fail=0 reject=0`，接收端 `framesdropped` 却一直涨）。
 * 记下状态就能在录制阶段拒掉这类请求，而不是把解码端必然丢掉的片写出去。
 *
 * 状态由调用方保存（D3D12 前端是 `d3d12_video_enc` 的 h264_ltr，按录制次序），初值
 * 全 0。Prev* 与 LastFrameNum/LastPoc 用来认出"同一帧被重录"（命令列表 Reset 之后
 * 重录）：重录时核对与推进都回到重录之前的那份状态上算，同一帧记两遍不会把状态推
 * 两格。
 */
typedef struct VENC_H264_LTR {
   uint32_t MaxLongTermFrameIdxPlus1;      /* MaxLongTermFrameIdx + 1：0 = 没有长期帧索引 */
   uint32_t Established;                   /* bit i = 长期帧索引 i 上有图（低 16 位） */
   uint32_t Frames;                        /* 本会话已记过的帧数：0 = 还没有 IDR */
   uint32_t PrevMaxLongTermFrameIdxPlus1;  /* 上一帧记过之前的状态（重录时用） */
   uint32_t PrevEstablished;
   uint32_t PrevFrames;
   uint32_t LastFrameNum;                  /* 上一次记过的帧：frame_num 与 POC */
   uint32_t LastPoc;
   uint32_t HasLast;                       /* 1 = LastFrameNum/LastPoc 有效 */
} VENC_H264_LTR;

/* 会话的开始：全 0（没有长期帧索引，还没有 IDR）。 */
void
venc_h264_ltr_reset (VENC_H264_LTR *Ltr);

/* 把一帧与这份状态核对，不改状态。通过返回 VENC_H264_REFS_OK；Ltr 或 Frame 为空按
 * INPUT 拒绝（字段 "ltr"）；不一致时按 SESSION 拒绝，字段写 "FrameType"（本会话还
 * 没有 IDR，却来了 P 帧）、"long_term_pic_num"（L0 修改或 MMCO 2 指向本会话没建立的
 * 长期帧索引）或 "long_term_frame_idx"（MMCO 3/6 的索引超出 MaxLongTermFrameIdx）。
 * Err 可省（NULL）。 */
uint32_t
venc_h264_ltr_check (const VENC_H264_LTR *Ltr, const VENC_H264_REF_PIC *Frame,
                     VENC_H264_REFS_ERROR *Err);

/* 一帧通过核对之后推进状态：IDR 按片头的 long_term_reference_flag 重设，非 IDR 的
 * 参考帧按 MMCO 2/3/4/5/6 改索引与 MaxLongTermFrameIdx（缩放窗口不动长期帧）。
 * 同一帧重录时先回到 Prev 再重算，结果与第一次相同。Ltr 或 Frame 为空时不做事。 */
void
venc_h264_ltr_next (VENC_H264_LTR *Ltr, const VENC_H264_REF_PIC *Frame);

#endif /* VENC_H264_H */
