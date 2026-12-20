/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-H264

/*
 * H.264 的寄存器写表。
 *
 * 本模块把标准的 DXVA H.264 结构与表面表换成 VDPU381 的寄存器与三张内存表。
 * 输入是 SDK 的 DXVA_PicParams_H264、DXVA_Qmatrix_H264、DXVA_Slice_H264_Short
 * 与表面表；输出是 RKG_VID_SUB_PRIV 写表与每帧私有表的内容。库不分配内存、
 * 不写日志，出错时返回原因码，出参给出字段名与取值，由调用方写原因。
 *
 * 私有表按 vcodec_layout.h 给出的段偏移组织：CABAC 表在偏移 0，其后是错误信息
 * 段（大小 0）、SPS/PPS 格、RPS 与缩放表。CABAC 表从 MPP 的同名表按 MIT 导入，
 * 其余段由本模块按 DXVA 结构与码流填写。
 */

#ifndef VCODEC_H264_H
#define VCODEC_H264_H

#include <stdint.h>
#include <windows.h>
#include <dxva.h>

#include "rk3588gpu_wddm.h"
#include "vcodec_layout.h"

/* 原因码：本层自己的参数检查，与内核的拒绝码无关。 */
#define VCODEC_H264_OK               0u
#define VCODEC_H264_REJ_PRIV_SIZE    1u  /* 私有表或其中一段小于该段的大小 */
#define VCODEC_H264_REJ_PRIV_NULL    2u  /* 私有表、其中一段或参考表出参的指针为空 */
#define VCODEC_H264_REJ_PIC_NULL     3u  /* 图像参数结构为空 */
#define VCODEC_H264_REJ_CHROMA       4u  /* chroma_format_idc 不是 0（4:0:0）或 1（4:2:0） */
#define VCODEC_H264_REJ_LUMA_DEPTH   5u  /* bit_depth_luma_minus8 不是 0（8 位）或 2（10 位），或 4:0:0 而位深不是 8 */
#define VCODEC_H264_REJ_CHROMA_DEPTH 6u  /* bit_depth_chroma_minus8 与亮度位深不同 */
#define VCODEC_H264_REJ_SLICE_GROUPS 7u  /* num_slice_groups_minus1 不是 0（FMO） */
#define VCODEC_H264_REJ_CONTINUATION 8u  /* ContinuationFlag 是 0 */
#define VCODEC_H264_REJ_STREAM_NULL  9u  /* 码流的 CPU 指针为空 */
#define VCODEC_H264_REJ_STREAM_RANGE 10u /* 第一个片的位置或长度超出码流 */
#define VCODEC_H264_REJ_SLICE_NULL   11u /* 片数组为空或片数为 0 */
#define VCODEC_H264_REJ_SLICE_CHOP   12u /* wBadSliceChopping 不是 0（片被切开） */
#define VCODEC_H264_REJ_SURFACE_NULL 13u /* 表面表为空 */
#define VCODEC_H264_REJ_STRIDE       14u /* 输出行距为 0、不是 16 的倍数、小于 align(编码宽, 64) 或行距 / 16 超过 0xFFFF */
#define VCODEC_H264_REJ_HEIGHT       15u /* 对齐高度为 0、不是 16 的倍数、小于编码高度，或亮度平面 / 16 不小于 2^28 */
#define VCODEC_H264_REJ_LAYOUT       16u /* 缓冲布局拒绝了宽或高（行距与对齐高度先由 REJ_STRIDE、REJ_HEIGHT 核对） */
#define VCODEC_H264_REJ_WTAB         17u /* 写表的本地核对不通过 */
#define VCODEC_H264_REJ_INPUT_NULL   18u /* 输入结构为空 */
#define VCODEC_H264_REJ_STREAM_EXTRA 19u /* 码流里片表覆盖的范围之外还有片（别的图像的片） */
#define VCODEC_H264_REJ_FIELD_HEIGHT 20u /* frame_mbs_only_flag 为 0 而帧的宏块行数是奇数 */
#define VCODEC_H264_REJ_ADDR         21u /* 当前帧或有效参考的亮度地址为 0，或 colmv 地址为 0 而要用 */
#define VCODEC_H264_REJ_STREAM_CAP   22u /* StreamCapacity 小于 StreamLength 按 16 字节对齐后的长度 */
#define VCODEC_H264_REJ_STREAM_PAD   23u /* 码流按 16 字节对齐的填充段里有非 0 字节 */
#define VCODEC_H264_REJ_TOTAL        24u

/* CABAC 表的字数。表在私有表偏移 0，占 928 个 32 位字，共 3712 字节。 */
#define VCODEC_H264_CABAC_WORDS      928u

/* SPS/PPS 格：每格 48 字节，共 256 格，各格内容相同。段尾另有 128 字节保留。 */
#define VCODEC_H264_SPSPPS_CELL_SIZE  48u
#define VCODEC_H264_SPSPPS_CELLS      256u

/* 缩放表：4×4 的六张各 16 个字节，8×8 的两张各 64 个字节，段尾另有 128 字节
 * 保留。硬件按光栅次序读，DXVA 结构按之字形次序给。 */
#define VCODEC_H264_SCL_4X4_COUNT     6u
#define VCODEC_H264_SCL_4X4_SIZE      16u
#define VCODEC_H264_SCL_8X8_COUNT     2u
#define VCODEC_H264_SCL_8X8_SIZE      64u

/* 初始参考表：P、B0、B1 三张，每张 32 项；Index 为 VCODEC_H264_REF_INVALID 的
 * 项无效。 */
#define VCODEC_H264_REF_LIST_SIZE     32u
#define VCODEC_H264_REF_INVALID       0xFFu

typedef struct VCODEC_H264_REF {
   uint8_t     Index;             /* DPB 下标 0～15，或 VCODEC_H264_REF_INVALID */
   uint8_t     Bottom;            /* 1 表示底场；帧图与帧列表的项为 0 */
} VCODEC_H264_REF;

/*
 * 三张初始参考表。CountP、CountB0、CountB1 是有效项数；其后的项 Index 为
 * VCODEC_H264_REF_INVALID。三张表都按 32 项填满，不按片头的有效个数截断。
 */
typedef struct VCODEC_H264_RPS_LISTS {
   uint32_t          CountP;
   uint32_t          CountB0;
   uint32_t          CountB1;
   VCODEC_H264_REF   P[VCODEC_H264_REF_LIST_SIZE];
   VCODEC_H264_REF   B0[VCODEC_H264_REF_LIST_SIZE];
   VCODEC_H264_REF   B1[VCODEC_H264_REF_LIST_SIZE];
} VCODEC_H264_RPS_LISTS;

/* 四段按 4 KiB 对齐后的总大小，即私有表的最小大小（28672 字节）。 */
#define VCODEC_H264_ALIGN(v) \
   (((v) + VCODEC_LAYOUT_PRIV_ALIGN - 1u) & ~(VCODEC_LAYOUT_PRIV_ALIGN - 1u))
#define VCODEC_H264_PRIV_SIZE \
   (VCODEC_H264_ALIGN(VCODEC_LAYOUT_CABAC_SIZE) + \
    VCODEC_H264_ALIGN(VCODEC_LAYOUT_SPSPPS_SIZE) + \
    VCODEC_H264_ALIGN(VCODEC_LAYOUT_RPS_SIZE) + \
    VCODEC_H264_ALIGN(VCODEC_LAYOUT_SCALING_SIZE))

/*
 * 出参。Code 与返回值相同，为 VCODEC_H264_OK 或原因码。Field 是出错的字段名，
 * 是静态字符串，调用方原样打印；原因在段上时是段名加 ".cpu" 或 ".size"
 * （"priv.cpu"、"priv.size"、"spspps.cpu"、"spspps.size"、"scaling.cpu"、
 * "scaling.size"、"rps.cpu"、"rps.size"、"rps.lists"），原因在入参结构上时是
 * 字段名（"chroma_format_idc"、"wBadSliceChopping" 等），原因在布局层或写表核对
 * 层时是那一层给出的字段名。Value 是字段的取值；写表头或空指针等无取值的原因时
 * 为 0。成功时 Code 为 VCODEC_H264_OK、Field 为 NULL、Value 为 0。
 *
 * Reg 与 SubCode 只在 Code 为 VCODEC_H264_REJ_WTAB 时有效：Reg 是出错条目的寄存器偏移，SubCode
 * 是写表核对层的原因码（vcodec_wtab.h 的 VCODEC_WTAB_REJ_*，例如重复写同一
 * 偏移为 VCODEC_WTAB_REJ_DUP）。Value 仍是该条目写的值或核对层给出的取值。
 * 写表入口（*_build）开始时把两者清 0；其它原因码不写这两项。
 */
typedef struct VCODEC_H264_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
   uint32_t     Reg;
   uint32_t     SubCode;
} VCODEC_H264_ERROR;

/*
 * 库内部用：把写表层的出错结果（vcodec_wtab.h 的 VCODEC_WTAB_ERROR）转成
 * VCODEC_H264_ERROR：Code 为 VCODEC_H264_REJ_WTAB，Field、Value、Reg 原样带回，
 * SubCode 取写表层的原因码。返回 VCODEC_H264_REJ_WTAB；Err 可省（NULL）。
 */
struct VCODEC_WTAB_ERROR;
uint32_t
vcodec_h264_reject_wtab (VCODEC_H264_ERROR *Err,
                       const struct VCODEC_WTAB_ERROR *W);

/*
 * 写私有表的静态部分：CABAC 表写到偏移 0，其余字节清 0。调用方在分配之后调用
 * 一次。这一部分在作业执行期间不变，同一块缓冲可以给多个作业共用。
 * Cpu 是私有表的 CPU 指针；Size 是这块缓冲的字节数，须不小于
 * VCODEC_H264_PRIV_SIZE。返回 VCODEC_H264_OK 或原因码，Err 可省（NULL）。
 */
uint32_t
vcodec_h264_priv_init (void *Cpu, uint32_t Size, VCODEC_H264_ERROR *Err);

/*
 * 写 SPS/PPS 段：256 格写成同一份 48 字节的参数集，段尾 128 字节清 0。
 * Pic 是 DXVA 的图像参数；ScalingListGpu 是缩放表的 GPU 地址，写进 PPS 的
 * 末 32 位；ScalingEnable 非 0 时使能缩放表，取自 vcodec_h264_scaling_write 的
 * 出参。Cpu 是段的首字节，Size 是段的大小，须不小于 VCODEC_LAYOUT_SPSPPS_SIZE。
 * SPS 的高度字段写 PicHeightInMapUnits：frame_mbs_only_flag 为 1 时是
 * wFrameHeightInMbsMinus1 + 1，为 0（场编码或 MBAFF）时是它的一半。
 * 色度与位深原样写入（chroma_format_idc 与两个 bit_depth_*_minus8）：收 4:0:0 与
 * 4:2:0、8 位与 10 位，单色只在 8 位。
 * 不支持的取值返回原因码：色度是 4:2:2 或 4:4:4、位深不是 8 或 10、两个位深不同、
 * 单色而位深不是 8、FMO 打开、ContinuationFlag 为 0；frame_mbs_only_flag 为 0 而
 * wFrameHeightInMbsMinus1 + 1 是奇数时返回 VCODEC_H264_REJ_FIELD_HEIGHT，Field 为
 * "wFrameHeightInMbsMinus1"。
 */
uint32_t
vcodec_h264_spspps_write (const DXVA_PicParams_H264 *Pic, uint8_t *Cpu,
                          uint32_t Size, uint32_t ScalingListGpu,
                          uint32_t ScalingEnable, VCODEC_H264_ERROR *Err);

/*
 * 写缩放表段：源表是 DXVA 的之字形次序，本函数逐元素换回硬件要的光栅次序，
 * 依次写 4×4 的六张、8×8 的两张，段尾 128 字节清 0。
 * Qm 为空时按平坦 16，即八张表全写 16。EnableOut 给出 PPS 格的缩放表使能位：
 * 八张表全为 16 时写 0，否则写 1；可以为 NULL。Cpu 是段的首字节，Size 是段的
 * 大小，须不小于 VCODEC_LAYOUT_SCALING_SIZE。出错时返回原因码，Err 给出字段名
 * 与取值。
 */
uint32_t
vcodec_h264_scaling_write (const DXVA_Qmatrix_H264 *Qm, uint8_t *Cpu,
                           uint32_t Size, uint32_t *EnableOut,
                           VCODEC_H264_ERROR *Err);

/*
 * 写初始参考表：按 H.264 8.2.4.2 从 Pic 推出 P、B0、B1 三张表，场图按
 * 8.2.4.2.5 交替取场，B 的 L1 与 L0 相同时交换 L1 的前两项。Pic 的
 * field_pic_flag 决定用帧的规则还是场的规则。Out 是出参，调用方分配。
 * 表按 32 项填满，有效项数与无效项见 VCODEC_H264_RPS_LISTS。
 * 一项参与哪些场的参考只看 UsedForReferenceFlags 的两位，两位都为 0 的项不进表。
 * NonExistingFrameFlags 标出的帧进 P 表；只在 pic_order_cnt_type 为 0 时不进
 * B0、B1。RPS 段里它们的 frame_num 折算值写真实的 FrameNumWrap。
 */
uint32_t
vcodec_h264_rps_lists (const DXVA_PicParams_H264 *Pic,
                       VCODEC_H264_RPS_LISTS *Out, VCODEC_H264_ERROR *Err);

/*
 * 写 RPS 段：先按 vcodec_h264_rps_lists 算出三张表，再打包 16 个 frame_num
 * 折算值、16 位 0、16 位层号位图与三张表（每项 7 位），整段按 128 位对齐。
 * Cpu 是段首字节，Size 是段的大小，须不小于 VCODEC_LAYOUT_RPS_SIZE（384 字节，
 * 打包只用前 128 字节，其余清 0）。
 */
uint32_t
vcodec_h264_rps_write (const DXVA_PicParams_H264 *Pic, uint8_t *Cpu,
                       uint32_t Size, VCODEC_H264_ERROR *Err);

/* 表面表的项数：DXVA 的 Index7Bits 是 7 位，取 0～127。 */
#define VCODEC_H264_SURFACE_COUNT    128u

/*
 * 表面表的一项，按 Index7Bits 给出。LumaGpu 是亮度平面的 GPU 地址（表面起点），
 * ColmvGpu 是这一帧 colmv 的 GPU 地址。FieldCoded 为 1 表示该表面按场编码，
 * ColmvValid 为 1 表示 colmv 有效；这两项替代 MPP 扩展结构里的
 * RefPicFiledFlags 与 RefPicColmvUsedFlags。
 */
typedef struct VCODEC_H264_SURFACE {
   uint32_t     LumaGpu;
   uint32_t     ColmvGpu;
   uint8_t      FieldCoded;
   uint8_t      ColmvValid;
} VCODEC_H264_SURFACE;

/*
 * vcodec_h264_build 的输入。
 *
 * Pic 与 Slices 是 DXVA 的图像参数与片表。Qm 可为空，按平坦 16 处理。
 * StreamGpu、StreamCpu 与 StreamLength 是这一帧的码流缓冲，按 DXVA 的约定只放
 * 当前图像的片，每片以起始码开头：解码单元从 StreamGpu 起按起始码自己逐个解析，
 * 直到 StreamLength（按 16 字节向上对齐）为止，不读片表的位置，缓冲里别的图像的
 * 片也会被解析。StreamCpu 用来读第一个片的 NAL 头，并查片表覆盖的范围之前与之后
 * 两段里有没有别的片（NAL 类型 1 或 5）；不解析其余语法。StreamCpu 是只读指针：
 * 库不清填充段，而是核对它。StreamCapacity 是码流缓冲的字节数（StreamCpu 起可读
 * 的字节数）；非 0 时 align(StreamLength, 16) 不能超过它，否则返回
 * REJ_STREAM_CAP（Field "stream.capacity"，Value 是容量），并且
 * [StreamLength, align(StreamLength, 16)) 必须全为 0，否则返回 REJ_STREAM_PAD
 * （Field "stream.pad"，Value 是第一个非 0 字节的偏移）。为 0 时库不读
 * StreamLength 之后的字节，填充段为 0 由调用方保证。
 * Surfaces 是 128 项的表面表：CurrPic 的 LumaGpu 与 ColmvGpu、每个有效参考的
 * LumaGpu，以及 ColmvValid 为 1 的参考的 ColmvGpu 都不能为 0，否则返回 REJ_ADDR，
 * Field 为 "surfaces[].luma" 或 "surfaces[].colmv"，Value 是该表面的 Index7Bits。
 * OutputStride 是输出行距（字节），OutputHeight 是调用方分配的对齐高度（亮度
 * 行数）；两者经 vcodec_layout_surface 核对：行距是 16 的倍数且不小于
 * align(亮度一行字节数, 64)（8 位是编码宽，10 位是紧凑 10 位的 ceil(编码宽 × 10 /
 * 8)）；对齐高度是 16 的倍数且不小于编码高度，不超出 reg018～020
 * 的字段，否则返回 REJ_STRIDE 或 REJ_HEIGHT，Field 为 "output.stride" 或
 * "output.height"。reg018～020 取这次核对的结果（reg020 = 行距 × OutputHeight
 * / 16）。PrivGpu 与 PrivCpu 是这一帧私有表的两处地址，SPS/PPS 格、
 * RPS 与缩放表由本函数写进去；CABAC 表由 vcodec_h264_priv_init 预先写一次。
 * RcbGpu 是行缓冲块的起点，各类的偏移由 vcodec_layout 给出。ResvStart 与
 * ResvSize 是本进程的预留区，只用于本地核对。TimeoutThreshold 为 0 时 reg032
 * 按像素数分档，非 0 时原样写该值（故障用例写 1）。
 */
typedef struct VCODEC_H264_BUILD_IN {
   const DXVA_PicParams_H264   *Pic;
   const DXVA_Qmatrix_H264     *Qm;
   const DXVA_Slice_H264_Short *Slices;
   uint32_t                     SliceCount;
   uint32_t                     StreamGpu;
   const uint8_t               *StreamCpu;
   uint32_t                     StreamLength;
   const VCODEC_H264_SURFACE   *Surfaces;
   uint32_t                     OutputStride;
   uint32_t                     OutputHeight;
   uint32_t                     PrivGpu;
   uint8_t                     *PrivCpu;
   uint32_t                     RcbGpu;
   uint64_t                     ResvStart;
   uint64_t                     ResvSize;
   uint32_t                     TimeoutThreshold;
   uint32_t                     StreamCapacity;
   const VCODEC_H264_SURFACE   *GrayErrorSurface;
} VCODEC_H264_BUILD_IN;

/*
 * vcodec_h264_build 的出参，可省（NULL）。错误参考是哪一项由两个互斥的字段区分：
 * ErrorGray 为 1 表示它是调用方给的灰色表面（In 的 GrayErrorSurface）；ErrorGray
 * 为 0 而 ErrorIsCurrent 为 1 表示它是当前帧；两者都为 0 表示它是
 * pick_error_ref 选中的有效参考。调用方写进"参考缺失"那一行的日志。
 */
typedef struct VCODEC_H264_BUILD_OUT {
   uint32_t     ErrorIsCurrent;
   uint32_t     ErrorGray;
} VCODEC_H264_BUILD_OUT;

/* 片头核对的错误位（vcodec_h264_check_slices）。 */
#define VCODEC_H264_SLICE_ERR_RANGE    0x01u /* 片的位置不在码流内 */
#define VCODEC_H264_SLICE_ERR_START    0x02u /* 片不以起始码开头，或起始码之后没有 NAL */
#define VCODEC_H264_SLICE_ERR_NAL      0x04u /* forbidden_zero_bit 不是 0，或 NAL 类型不是 1、5 */
#define VCODEC_H264_SLICE_ERR_HEADER   0x08u /* 片头读不出，或 pic_parameter_set_id 大于 255 */
#define VCODEC_H264_SLICE_ERR_FIRST_MB 0x10u /* first_mb_in_slice 越过图像末尾 */
#define VCODEC_H264_SLICE_ERR_TYPE     0x20u /* slice_type 大于 9、是 SP 或 SI，或 IDR 图像里不是 I 片 */
#define VCODEC_H264_SLICE_ERR_MISSING  0x40u /* 第一片不从宏块 0 起：之前的宏块没有片数据 */
#define VCODEC_H264_SLICE_ERR_ORDER    0x80u /* 后一片的 first_mb_in_slice 不大于前一片 */
#define VCODEC_H264_SLICE_ERR_CUT      0x100u /* 片的终点越过码流末尾：片表报的字节数比交来的多 */

/* 较轻的错误：片头本身可用，图像缺的最多是一片的末尾，或两片重叠。其余各位都表示有
 * 整片解不出或有宏块没有片数据。 */
#define VCODEC_H264_SLICE_ERR_MINOR                                            \
   (VCODEC_H264_SLICE_ERR_ORDER | VCODEC_H264_SLICE_ERR_CUT)

/*
 * 片头核对的结果。Errors 是错误位的组合，0 表示没有查出错误。BadSlices 是出错的
 * 条数（一片可以占两条：终点越过码流末尾与片头出错）。Index、Field、Value 是第一条
 * 错误的片序号、字段与取值。MissingMbs 是第一片之前没有片数据的宏块数（只在带
 * MISSING 时非 0）。
 */
typedef struct VCODEC_H264_SLICE_CHECK {
   uint32_t     Errors;
   uint32_t     BadSlices;
   uint32_t     Index;
   const char  *Field;
   uint32_t     Value;
   uint32_t     MissingMbs;
} VCODEC_H264_SLICE_CHECK;

/*
 * 按应用交来的片表（改排之前）核对每一片的片头（核对的内容与依据见
 * vcodec_h264_slice.c）。只读 Stream 的 StreamLength 字节，不分配、不写日志。返回
 * Out->Errors；任一指针为空时返回 0（由 vcodec_h264_build 按空指针拒绝）。Out 可省。
 */
uint32_t
vcodec_h264_check_slices (const DXVA_PicParams_H264 *Pic,
                          const DXVA_Slice_H264_Short *Slices,
                          uint32_t SliceCount, const uint8_t *Stream,
                          uint32_t StreamLength, VCODEC_H264_SLICE_CHECK *Out);

/*
 * 图像级寄存器与入口：写 SPS/PPS 格、RPS 与缩放表，填公共、参数、地址、POC
 * 高位与统计五段，按偏移升序输出到 Priv，出表前按内核的规则核对一遍。
 * 无效的参考槽填最近的有效参考，没有有效参考时填当前帧。错误参考（reg132）取
 * FrameNumList 小于当前 frame_num 的有效参考中 FrameNumList 最大（且大于 0）的
 * 一个，不取 non-existing 帧；选中且 weighted_pred_flag 为 0 时 reg021 的
 * error_intra_mode 为 0，否则为 1，没有选中时错误参考是当前帧；没有选中而
 * In 的 GrayErrorSurface 给了亮度地址非 0 的灰色表面时，错误参考用它，
 * error_intra_mode 为 0。第一个片的 NAL 头
 * 低 5 位为 5 时 reg013 的 cur_pic_is_idr 置 1。片表覆盖的范围之外还有片时
 * 返回 VCODEC_H264_REJ_STREAM_EXTRA，Field 为 "stream.extra_slice"，Value 是
 * 那个片的起始码偏移。POC 高位的三十二个格子按场
 * 排：场图的顶场位写 0、底场位写 1，当前图写 CurrPic.AssociatedFlag；帧图与
 * MBAFF 的参考槽被替换成当前帧时写 3，当前图写 0。Out 给出错误参考的类别，
 * 可省（NULL）。Err 可省（NULL）。
 */
uint32_t
vcodec_h264_build (const VCODEC_H264_BUILD_IN *In, RKG_VID_SUB_PRIV *Priv,
                   VCODEC_H264_BUILD_OUT *Out, VCODEC_H264_ERROR *Err);

/* 原因码的短名（OK、PRIV_SIZE、PRIV_NULL 等）；未知码返回 "?"。 */
const char *
vcodec_h264_reason_name (uint32_t Code);

#endif /* VCODEC_H264_H */
