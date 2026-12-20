/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-COM

/*
 * 解码缓冲的布局。
 *
 * 调用方按这里的数分配四类缓冲：输出表面、每帧的运动矢量（colmv）、一块行缓冲
 * （RCB）、每帧的私有表。本层只做尺寸、偏移与对齐的换算，不分配内存；所有数都
 * 是字节或字节单位，寄存器值另列字段。
 *
 * 尺寸的上限取 SPS 格能装的 12 位宏块数（4095 个 16×16 宏块），下限是两份参照
 * 的交集 64×64。超出时返回原因码，出参给出字段名与取值，由调用方写拒绝原因。
 */

#ifndef VCODEC_LAYOUT_H
#define VCODEC_LAYOUT_H

#include <stdint.h>

/* 这些函数由 C 翻译单元定义；C++ 使用方（vcore_decode.cpp 经 VideoCaps.h 引入）必须按 C
 * 链接名引用，否则链接期找不到定义。 */
#ifdef __cplusplus
extern "C" {
#endif

/* 与内核的原因码无关：这里的原因为本层自己的参数检查。 */
#define VCODEC_LAYOUT_OK             0u
#define VCODEC_LAYOUT_REJ_SIZE_MIN   1u  /* 宽或高小于 64 */
#define VCODEC_LAYOUT_REJ_SIZE_MAX   2u  /* 宽或高的宏块数超过 12 位 */
#define VCODEC_LAYOUT_REJ_STRIDE     3u  /* 行距不是 16 的倍数，或行距 / 16 超过 0xFFFF */
#define VCODEC_LAYOUT_REJ_STRIDE_SMALL 4u /* 行距小于 align(字节宽, 64) */
#define VCODEC_LAYOUT_REJ_HEIGHT_ALIGN 5u /* 对齐高度不是对齐步长的倍数，或亮度平面 / 16 不小于 2^28 */
#define VCODEC_LAYOUT_REJ_HEIGHT_SMALL 6u /* 对齐高度小于 align(高, 对齐步长) */
#define VCODEC_LAYOUT_REJ_TOTAL      7u

/* 尺寸的上下限与对齐。宏块是 16×16。 */
#define VCODEC_LAYOUT_MIN_DIM        64u
#define VCODEC_LAYOUT_MAX_MBS        4095u
#define VCODEC_LAYOUT_MAX_DIM        (VCODEC_LAYOUT_MAX_MBS * 16u)  /* 65520 */
#define VCODEC_LAYOUT_DIM_ALIGN      16u
#define VCODEC_LAYOUT_STRIDE_ALIGN   16u
#define VCODEC_LAYOUT_STREAM_ALIGN   16u

/* 输出表面寄存器的上界：reg018、reg019 的行距字段 16 位，reg020 的亮度平面
 * 字段 28 位，两者都以 16 字节为单位（vdpu381_regs.h 的 REG018～020）。 */
#define VCODEC_LAYOUT_STRIDE_UNITS_MAX 0xFFFFu
#define VCODEC_LAYOUT_YSIZE_UNITS_LIMIT (1u << 28)

/* 私有表的四段大小（字节）。错误信息段大小为 0，不算一段。 */
#define VCODEC_LAYOUT_CABAC_SIZE     (928u * 4u + 128u)      /* 3840 */
#define VCODEC_LAYOUT_SPSPPS_SIZE    (256u * 48u + 128u)     /* 12416 */
#define VCODEC_LAYOUT_RPS_SIZE       (128u + 128u + 128u)    /* 384 */
#define VCODEC_LAYOUT_SCALING_SIZE   (6u * 16u + 2u * 64u + 128u)  /* 352 */
#define VCODEC_LAYOUT_PRIV_ALIGN     4096u

/* 行缓冲的分类：下标与 MPP 的 Vdpu34x_RCB_TYPE_E 同一次序，寄存器号是
 * VDPU381 的寄存器号。 */
typedef enum VCODEC_LAYOUT_RCB {
   VCODEC_RCB_DBLK_ROW = 0,      /* reg139：去块 */
   VCODEC_RCB_INTRA_ROW,         /* reg133：帧内 */
   VCODEC_RCB_TRANSD_ROW,        /* reg134：变换（行） */
   VCODEC_RCB_STRMD_ROW,         /* reg136：码流（行） */
   VCODEC_RCB_INTER_ROW,         /* reg137：帧间（行） */
   VCODEC_RCB_SAO_ROW,           /* reg140：SAO */
   VCODEC_RCB_FBC_ROW,           /* reg141：FBC */
   VCODEC_RCB_TRANSD_COL,        /* reg135：变换（列） */
   VCODEC_RCB_INTER_COL,         /* reg138：帧间（列） */
   VCODEC_RCB_FILT_COL,          /* reg142：滤波（列） */
   VCODEC_RCB_COUNT
} VCODEC_LAYOUT_RCB;

/* 一块行缓冲里的一类：寄存器号、块内偏移与大小。 */
typedef struct VCODEC_LAYOUT_RCB_ENTRY {
   uint32_t     Reg;
   uint32_t     Offset;
   uint32_t     Size;
} VCODEC_LAYOUT_RCB_ENTRY;

/* 输出表面：亮度在偏移 0，色度紧接亮度（4:2:0，色度行数是亮度的一半）。行距与
 * 平面大小的寄存器值按 16 字节为单位（reg018、reg019、reg020）。 */
typedef struct VCODEC_LAYOUT_SURFACE {
   uint32_t     Stride;          /* 行距（字节），必须是 16 的倍数 */
   uint32_t     StrideUnits;     /* 行距 / 16，写 reg018、reg019 */
   uint32_t     Height;          /* 对齐后的高度（亮度行数） */
   uint32_t     YSizeUnits;      /* 亮度平面大小 / 16，写 reg020 */
   uint64_t     YSize;           /* 亮度平面大小（字节） */
   uint64_t     ChromaOffset;    /* 色度起点 = 行距 × 对齐高度 */
   uint64_t     ChromaSize;      /* 色度平面大小（字节） */
   uint64_t     Size;            /* 整个表面（亮度加色度） */
} VCODEC_LAYOUT_SURFACE;

/* 私有表：CABAC 表、错误信息（大小 0）、SPS/PPS 格、RPS、缩放表，各段按 4 KiB
 * 对齐。Size 是整块的大小。 */
typedef struct VCODEC_LAYOUT_PRIV {
   uint32_t     CabacOffset;
   uint32_t     CabacSize;
   uint32_t     ErrorOffset;
   uint32_t     ErrorSize;
   uint32_t     SpsPpsOffset;
   uint32_t     SpsPpsSize;
   uint32_t     RpsOffset;
   uint32_t     RpsSize;
   uint32_t     ScalingOffset;
   uint32_t     ScalingSize;
   uint32_t     Size;
} VCODEC_LAYOUT_PRIV;

/* 一整份布局：四类缓冲与码流的长度。 */
typedef struct VCODEC_LAYOUT {
   VCODEC_LAYOUT_SURFACE       Surface;
   uint64_t                    ColmvSize;   /* 每帧一块，按 128 字节对齐 */
   VCODEC_LAYOUT_RCB_ENTRY     Rcb[VCODEC_RCB_COUNT];
   uint64_t                    RcbSize;     /* 整块行缓冲的大小 */
   VCODEC_LAYOUT_PRIV          Priv;
   uint64_t                    StreamSize;  /* 码流长度按 16 字节向上对齐 */
} VCODEC_LAYOUT;

/* 布局的出参：Code 与返回值相同；Field 是字段名（如 "width"、"height"、
 * "stride"、"aligned_height"），Value 是该字段的取值。H.264、VP9 与 HEVC 的
 * 布局函数共用这个结构。 */
typedef struct VCODEC_LAYOUT_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
} VCODEC_LAYOUT_ERROR;

/*
 * 输出表面的布局与核对，H.264、VP9 与 HEVC 共用。ByteWidth 是亮度一行的字节数
 * （8 位为宽，紧凑 10 位为 ceil(宽 × 10 / 8)）；Height 是编码高度；Stride 与
 * HeightAligned 是调用方给的行距（字节）与对齐高度（亮度行数）；HeightAlign
 * 是该格式要求的高度对齐步长（H.264 为 16，HEVC 为 8，VP9 为 64）。
 *
 * 依次核对：行距是 16 的倍数且行距 / 16 不超过 0xFFFF（STRIDE）；行距不小于
 * align(ByteWidth, 64)（STRIDE_SMALL）；对齐高度是 HeightAlign 的倍数
 * （HEIGHT_ALIGN）；对齐高度不小于 align(Height, HeightAlign)（HEIGHT_SMALL）；
 * 行距 × 对齐高度 / 16 小于 2^28（HEIGHT_ALIGN）。第一、第五两条的上界是寄存器字段的
 * 宽度：超出时硬件只取低位，实际行距与调用方分配的表面不一致。
 *
 * 出错时 Err 的 Field 为 "stride" 或 "aligned_height"，Value 为该字段的取值。
 * 返回 VCODEC_LAYOUT_OK 或原因码；Out 与 Err 可省（NULL）。
 */
uint32_t
vcodec_layout_surface (uint32_t ByteWidth, uint32_t Height, uint32_t Stride,
                       uint32_t HeightAligned, uint32_t HeightAlign,
                       VCODEC_LAYOUT_SURFACE *Out, VCODEC_LAYOUT_ERROR *Err);

/*
 * 算一份 H.264 布局。Width、Height 是图像的像素尺寸；Stride 是调用方给的行距
 * （字节）；FrameMbsOnly 为 1 表示帧编码、为 0 表示场或 MBAFF，只影响 colmv 的
 * 大小（见 vcodec_layout_colmv_size，Height 按帧高传入）；StreamLength 是码流
 * 字节数。返回 VCODEC_LAYOUT_OK 或原因码，Err 可省
 * （NULL）。
 *
 * 这里的 Surface 是按编码高度（16 行对齐）算的表面，供调用方分配。行距只核对
 * 16 的倍数与寄存器上界，不核对"不小于"：建解码器时调用方只有暂定行距（D3D11
 * 按 align(宽, 16) 传入），实际输出表面的行距与对齐高度由 vcodec_h264_build
 * 用 vcodec_layout_surface 完整核对。
 */
uint32_t
vcodec_layout (uint32_t Width, uint32_t Height, uint32_t Stride,
               uint32_t FrameMbsOnly, uint32_t StreamLength,
               VCODEC_LAYOUT *Out, VCODEC_LAYOUT_ERROR *Err);

/*
 * 每帧 colmv 的大小（字节），H.264 与 VP9 共用。Width、Height 是帧的宽、高。
 * Frame 非 0（帧编码）时宽、高各按 64 向上对齐，按压缩布局：段宽 64、段高
 * SegHeight（H.264 的宏块行 16，VP9 的超块 64），每段一段头与 64 × 16 字节
 * 载荷。Frame 为 0（场或 MBAFF，只有 H.264 用）时取场高：帧的宏块行数折半
 * 向上取整再乘 16，即 PicHeightInMapUnits × 16；宽与场高各按 64 向上对齐，按
 * 4×4 像素一块、每块 16 字节的块布局，按 128 字节向上对齐后再乘 2。算式与
 * MPP 的 vdpu34x_get_colmv_size、vdpu34x_h264d_setup_colmv_buf 相同；MPP 的
 * 高度取 pic_height_in_map_units_minus1，在场编码的码流里是场高。
 */
uint64_t
vcodec_layout_colmv_size (uint32_t Width, uint32_t Height, uint32_t SegHeight,
                          uint32_t Frame);

/*
 * 压缩布局的 colmv 大小（字节）：段宽 SegWidth、段高 SegHeight，段数宽 =
 * ⌈宽 / 段宽⌉、段数高 = ⌈高 / 段高⌉；段头 = align(段数宽, 16) × 段数高，
 * 载荷 = 段数宽 × 段数高 × 64 × 16 字节，两者之和按 128 字节向上对齐。
 * HEVC 的段宽随 CTB 变（16384 / CTB），段高等于 CTB；H.264 与 VP9 的
 * vcodec_layout_colmv_size 也走这个算式，只是先把宽、高各按 64 对齐。
 */
uint64_t
vcodec_layout_colmv_compressed (uint32_t Width, uint32_t Height,
                                uint32_t SegWidth, uint32_t SegHeight);

/*
 * 一块行缓冲的十类，H.264、VP9 与 HEVC 共用：宽、高先各按 64 向上对齐，每类
 * 按系数乘作用的维度再按 64 字节向上对齐，按 VCODEC_LAYOUT_RCB 的次序排进
 * 一块。Out 可省（NULL），给出每类的寄存器号、块内偏移与大小。返回整块的大小。
 */
uint64_t
vcodec_layout_rcb (uint32_t Width, uint32_t Height,
                   VCODEC_LAYOUT_RCB_ENTRY *Out);

/* 码流长度按 16 字节向上对齐。 */
uint64_t
vcodec_layout_stream_size (uint32_t Length);

/* 原因码的短名（SIZE_MIN、SIZE_MAX 等）；未知码返回 "?"。 */
const char *
vcodec_layout_reason_name (uint32_t Code);

#ifdef __cplusplus
}
#endif

#endif /* VCODEC_LAYOUT_H */
