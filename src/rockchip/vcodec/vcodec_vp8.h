/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-LEGCY

/*
 * VP8 解码寄存器库的接口（VDPU121）：纯 C，只包含 C 标准头、<windows.h>、
 * <dxva.h> 与 rk3588gpu_wddm.h 及本目录的头；不分配内存，不写日志，没有全局
 * 可写状态。出错时返回原因码，出参给出字段名与取值。
 *
 * 输入是 DXVA VPx 的结构（DXVA_PicParams_VP8、DXVA_Slice_VPx_Short）与整帧码
 * 流。硬件只给布尔解码器的续读位，第一分区的帧头（分段、滤波、量化、概率更
 * 新、DCT 分区表）由库在 CPU 上用布尔解码器走读：解出布尔解码器状态与控制分
 * 区位置，DCT 分区的个数与位置取码流解出值；概率、分段、滤波、量化一律取
 * DXVA 的值，不依赖跨帧状态。算式的依据在
 * rk3588gpu-win/docs/video/decode-regs/legacy/reference.md。
 */

#ifndef VCODEC_VP8_H
#define VCODEC_VP8_H

#include <stdint.h>
#include <windows.h>
#include <dxva.h>

#include "rk3588gpu_wddm.h"
#include "vcodec_vdpu121.h"

/*
 * 布尔解码器的状态（RFC 6386 第 7 节的算子，实现照 MPP vp8d_parser.c 的
 * vp8hwdBoolStart、vp8hwdDecodeBool）。Buf 是本帧第一分区，Len 是它的字节
 * 数；输入只有第一分区，越过的字节按 0 读，使结果只取决于第一分区。Value
 * 是 32 位窗口（高位在内），Range 是当前区间，Count 是窗口低位还剩的位数，
 * Pos 是下一个待并入窗口的字节下标，Shifts 是已从窗口移出的位数（帧头走读
 * 用它判是否越出第一分区）。
 */
typedef struct VCODEC_VP8_BOOL {
   const uint8_t *Buf;
   uint32_t       Len;
   uint32_t       Value;
   uint32_t       Range;
   uint32_t       Count;
   uint32_t       Shifts;
   uint32_t       Pos;
} VCODEC_VP8_BOOL;

/* 初值：Value 取 Buf 前 4 字节大端拼成的 32 位数（不足 4 字节的位按 0），
 * Range = 255、Count = 8、Shifts = 0、Pos = 4。Buf 为 NULL 时 Len 必须为 0，
 * 状态照"全部按 0 读"初始化。 */
void
vcodec_vp8_bool_init (VCODEC_VP8_BOOL *Bool, const uint8_t *Buf, uint32_t Len);

/* 解一位（概率 Prob，0～255；算法照 MPP 的 vp8hwdDecodeBool）：
 * split = 1 + (((Range − 1) × Prob) >> 8)，拆分区间后按 Value 与
 * split << 24 的比较出位，随后 Range、Value 各左移一位直到 Range 不小于
 * 0x80，每移一次 Shifts 加 1、Count 减 1，Count 到 0 时并入 Buf[Pos]（越过
 * Len 按 0）并重新计 8。 */
uint32_t
vcodec_vp8_bool_read (VCODEC_VP8_BOOL *Bool, uint32_t Prob);

/* 读 N 位字面量：N 位、高位在前，每位概率 128（N = 0 时返回 0）。 */
uint32_t
vcodec_vp8_bool_literal (VCODEC_VP8_BOOL *Bool, uint32_t N);

/* 读 N 位有符号数：先读 N 位的绝对值，再读一位符号（1 为负）。 */
int32_t
vcodec_vp8_bool_signed (VCODEC_VP8_BOOL *Bool, uint32_t N);

/* 概率表辅助缓冲的大小：七段概率与计数（[V] 4.5.1 的布局），关键帧与帧间
 * 帧同大小。 */
#define VCODEC_VP8_PROBS_SIZE 1208u

/*
 * 一帧的解析结果。帧标记与关键帧头由 vcodec_vp8_frame_tag 解（RFC 6386 第
 * 9.1 节），帧头走读的字段由 vcodec_vp8_hdr_parse 填（RFC 6386 第 19.2 节
 * 的次序）。Width、Height、HorizScale、VertScale 只有关键帧有（低 14 位是
 * 尺寸、高 2 位是缩放，小端两字节）；帧间帧为 0。HeaderBits（s）是走完帧头
 * 时已从窗口移出的位数，BoolValue、BoolRange 是走完帧头时的窗口高 8 位与
 * 区间，CtrlBit = FirstPartOffset × 8 + s + 8 是控制分区续读位的绝对位号
 * （自帧起点计）。PartOffset、PartSize 是各 DCT 分区自帧起点的字节偏移与
 * 长度（分区 0 之前是分区大小表，每项 3 字节小端）。FilterType、FilterLevel、
 * Sharpness、MbNoCoeffSkip、YAcQi 只作与 DXVA 的核对与诊断，寄存器一律取
 * DXVA 的值。
 */
typedef struct VCODEC_VP8_HDR {
   uint32_t KeyFrame, Version, ShowFrame, FirstPartSize;
   uint32_t Width, Height, HorizScale, VertScale;   /* 关键帧才有 */
   uint32_t FirstPartOffset;                        /* 关键帧 10、帧间帧 3 */
   uint32_t HeaderBits;                             /* s */
   uint32_t BoolValue, BoolRange;
   uint32_t CtrlBit;
   uint32_t Log2Parts, PartCount;
   uint32_t PartOffset[8], PartSize[8];
   uint32_t FilterType, FilterLevel, Sharpness, MbNoCoeffSkip, YAcQi;
} VCODEC_VP8_HDR;

/* 入口与解析的原因码。判定次序与各码的判定条件写在 vcodec_vp8_hdr.c 的注
 * 释与 rk3588gpu-win/docs/video/decode-regs/legacy/design.md；这里按次序连续编号，
 * REJ_TOTAL 是个数。 */
#define VCODEC_VP8_OK              0u
#define VCODEC_VP8_REJ_POINTER     1u  /* 入参指针为空 */
#define VCODEC_VP8_REJ_FRAME_SHORT 2u  /* 帧长不足以容纳帧标记或关键帧头 */
#define VCODEC_VP8_REJ_VERSION     3u  /* 帧标记的版本号大于 3（RFC 6386 只定义 0～3） */
#define VCODEC_VP8_REJ_START_CODE  4u  /* 关键帧起始码不是 9D 01 2A */
#define VCODEC_VP8_REJ_PART_SIZE   5u  /* 第一分区长度为 0 或越出帧 */
#define VCODEC_VP8_REJ_HDR_OVERRUN 6u  /* 帧头走读越出第一分区 */
#define VCODEC_VP8_REJ_PARTITION   7u  /* 分区大小表或分区越出帧 */
#define VCODEC_VP8_REJ_SLICE       8u  /* 片被切开或片长越出码流缓冲 */
#define VCODEC_VP8_REJ_SIZE        9u  /* 宽或高越出布局的上下限，或分段图太小 */
#define VCODEC_VP8_REJ_ALIGN       10u /* 码流不是 8 字节对齐或辅助表不是 64 字节对齐 */
#define VCODEC_VP8_REJ_TAG         11u /* 帧标记与 DXVA 的四项不符 */
#define VCODEC_VP8_REJ_DIMENSION   12u /* 关键帧尺寸与 DXVA 不符 */
#define VCODEC_VP8_REJ_SURFACE     13u /* 当前或用到的参考表面号越界或没有原生缓冲 */
#define VCODEC_VP8_REJ_WTAB        14u /* 写表的本地核对不通过 */
#define VCODEC_VP8_REJ_TOTAL       15u

/*
 * 入口的出错结果。Code 是原因码，Field 是出错的字段名，Value 是它的取值（与
 * VCODEC_AV1_ERROR 的同名成员相同）。
 *
 * Reg 与 SubCode 只在 Code 为 VCODEC_VP8_REJ_WTAB 时有效：Reg 是出错条目的
 * 寄存器偏移，SubCode 是写表核对层的原因码（vcodec_wtab.h 的
 * VCODEC_WTAB_REJ_*）。Value 仍是该条目写的值或核对层给出的取值。
 */
typedef struct VCODEC_VP8_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
   uint32_t     Reg;
   uint32_t     SubCode;
} VCODEC_VP8_ERROR;

/*
 * 每帧一次的入口输入。Pp、Slice 由调用方从 DXVA 解码器缓冲原样转交；码流是
 * 整帧（帧标记、关键帧头、第一分区、分区大小表、DCT 分区），帧可以在缓冲的
 * BSNALunitDataLocation 处而不在起点。StreamCpu 只读（库不补写码流）。
 * Surfaces 是按 DXVA 表面号索引的原生缓冲表（VCODEC_VDPU121_MAX_SURFACES
 * 项，由调用方按 vcodec_vdpu121_layout 的大小分配）。ProbGpu 与 ProbCpu 是
 * 本帧辅助块里的 1,208 字节概率表，CPU 侧由入口写、GPU 侧交寄存器 61。
 * SegmapGpu 与 SegmapCpu 是解码器级的分段图，跨帧持久，关键帧时入口整块清
 * 0（前提是调用方在关键帧之前 CPU 等本解码器上一个作业完成）；SegmapSize
 * 是调用方分到的字节数。ResvStart 与 ResvSize 是写表核对用的预留区（不设时
 * 两者都为 0）。
 */
typedef struct VCODEC_VP8_BUILD_IN {
   const DXVA_PicParams_VP8     *Pp;
   const DXVA_Slice_VPx_Short   *Slice;
   uint32_t                      StreamGpu;    /* 码流缓冲的 32 位地址，8 字节对齐 */
   const uint8_t                *StreamCpu;
   uint32_t                      StreamLength;
   const VCODEC_VDPU121_SURFACE *Surfaces;     /* VCODEC_VDPU121_MAX_SURFACES 项，按 DXVA 表面号 */
   uint32_t                      ProbGpu;      /* 本帧辅助块里的 1,208 字节，64 字节对齐 */
   uint8_t                      *ProbCpu;
   uint32_t                      SegmapGpu;    /* 解码器级一块，大小 VCODEC_VDPU121_LAYOUT.SegmapSize */
   uint8_t                      *SegmapCpu;
   uint32_t                      SegmapSize;
   uint64_t                      ResvStart, ResvSize;
} VCODEC_VP8_BUILD_IN;

/*
 * 入口的诊断出参。Hdr 是解析结果（帧标记、关键帧尺寸、布尔解码器状态与
 * DCT 分区表），寄存器映像在发出前都按它与 DXVA 的核对结果算。Mismatch 是
 * 第一个与 DXVA 不符而不拒绝的字段名（DXVA 与码流各有来源，只报告不拒绝）；MismatchHdr 是码流解出的值、MismatchDxva 是 DXVA 给的值；全
 * 部相符时 Mismatch 为 NULL。
 */
typedef struct VCODEC_VP8_BUILD_OUT {
   VCODEC_VP8_HDR Hdr;
   const char    *Mismatch;
   uint32_t       MismatchHdr, MismatchDxva;
} VCODEC_VP8_BUILD_OUT;

/* 解帧标记与关键帧头（RFC 6386 第 9.1 节，判定次序见 vcodec_vp8_hdr.c）：
 * Length < 3 拒绝；版本号大于 3 拒绝；关键帧再核起始码并取宽高与缩放，第一
 * 分区长度为 0 或越出帧拒绝。成功时 Hdr 填帧标记与尺寸字段（帧间帧的尺寸
 * 字段为 0）、FirstPartOffset，走读字段清 0；Err 可省（NULL）。返回
 * VCODEC_VP8_OK 或原因码。 */
uint32_t
vcodec_vp8_frame_tag (const uint8_t *Frame, uint32_t Length, VCODEC_VP8_HDR *Hdr,
                      VCODEC_VP8_ERROR *Err);

/* 帧头走读（RFC 6386 第 19.2 节的次序）：接在 vcodec_vp8_frame_tag 之后，
 * 用布尔解码器把第一分区的帧头走完，填 Hdr 的走读字段与 DCT 分区表；分区
 * 越出帧拒绝。Err 可省（NULL）。 */
uint32_t
vcodec_vp8_hdr_parse (const uint8_t *Frame, uint32_t Length, VCODEC_VP8_HDR *Hdr,
                      VCODEC_VP8_ERROR *Err);

/* 把 DXVA 给的概率与计数抄成 1,208 字节的概率表辅助缓冲（布局照 [V]
 * 4.5.1，空位写 0）。Pp 或 Out 为 NULL 时什么也不做。 */
void
vcodec_vp8_probs_pack (const DXVA_PicParams_VP8 *Pp, uint8_t Out[VCODEC_VP8_PROBS_SIZE]);

/* 在已初始化的映像上写滤波、量化、分段、模式与参考差值、版本相关位与六抽
 * 头系数（寄存器 50、121、129～133、151、152 与 version 0 的六抽头段）。
 * 假定输入已经入口核对过，不出错。 */
void
vcodec_vp8_img_lfq (const DXVA_PicParams_VP8 *Pp, VCODEC_VDPU121_IMG *Img);

/* 由 DXVA 输入与解析结果算寄存器映像：先调 vcodec_vdpu121_img_init，再调
 * vcodec_vp8_img_lfq，再写分区地址与起始位、控制分区、参考与符号偏置、分
 * 段图各位。假定输入已经入口核对过，不出错；一切码流偏移按 In->Slice 的
 * BSNALunitDataLocation 加帧内偏移算。 */
void
vcodec_vp8_img (const VCODEC_VP8_BUILD_IN *In, const VCODEC_VP8_HDR *Hdr,
                const VCODEC_VDPU121_LAYOUT *L, VCODEC_VDPU121_IMG *Img);

/*
 * 每帧一次的入口：按次序核对（指针、片表、尺寸与分段图、对齐、帧头解析、
 * 帧标记与关键帧尺寸、表面），通过后关键帧把分段图整块清 0、写概率表、算
 * 布局与映像、发出写表（格式 0x20A）、填 Out。返回 VCODEC_VP8_OK 或原因
 * 码；Err 可省（NULL）。
 */
uint32_t
vcodec_vp8_build (const VCODEC_VP8_BUILD_IN *In, RKG_VID_SUB_PRIV *Priv,
                  VCODEC_VP8_BUILD_OUT *Out, VCODEC_VP8_ERROR *Err);

/* 原因码的短名（OK、POINTER、FRAME_SHORT 等）；未知码返回 "?"。 */
const char *
vcodec_vp8_reason_name (uint32_t Code);

/*
 * 帧头走读用的两张常量更新概率表（RFC 6386 第 13.4、17.2 节的
 * coeff_update_probs 与 vp8_mv_update_probs，与 MPP vp8d_data.h 的
 * CoeffUpdateProbs、MvUpdateProbs 同一张）：hdr_parse 以 coeff_update_probs
 * 的对应项读 1,056 个系数概率更新标志、以 mv_update_probs 的对应项读 38 个
 * 运动矢量概率更新标志。定义在 vcodec_vp8_hdr.c；声明在头里供单测核对项数
 * 与抽样项。
 */
extern const uint8_t vcodec_vp8_coeff_update_probs[4][8][3][11];
extern const uint8_t vcodec_vp8_mv_update_probs[2][19];

#endif /* VCODEC_VP8_H */
