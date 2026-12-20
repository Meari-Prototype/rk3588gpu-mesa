/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-LEGCY

/*
 * MPEG-4 Part 2（含 H.263 短头）解码寄存器库的接口（VDPU121）：纯 C，只包含
 * C 标准头、<windows.h>、<dxva.h> 与 rk3588gpu_wddm.h 及本目录的头；不分配
 * 内存，不写日志，没有全局可写状态。出错时返回原因码，出参给出字段名与取
 * 值。
 *
 * 输入是 SDK dxva.h 的 DXVA_PicParams_MPEG4_PART2、DXVA_QmatrixData 与
 * DXVA_SliceInfo，输出是寄存器映像与 128 字节量化表辅助缓冲；写表的发出与
 * 核对归写表库（vcodec_wtab.h），本头只声明入口。库没有跨帧状态：MPEG-4 规
 * 范要求量化矩阵每帧显式下发以保证无状态运算，上一参考 VOP 的类型由调用方
 * 按表面号记在表面表里，本库只读。量化表一律光栅次序，写出 128 字节交寄存
 * 器 61 指向的辅助缓冲；B-VOP 的三个时间比值装寄存器 137～139 的 27 位字段。
 * 算式的依据在 rk3588gpu-win/docs/video/decode-regs/legacy/reference.md。
 */

#ifndef VCODEC_MPEG4_H
#define VCODEC_MPEG4_H

#include <stdint.h>
#include <windows.h>
#include <dxva.h>

#include "rk3588gpu_wddm.h"
#include "vcodec_vdpu121.h"

/* 量化表辅助缓冲的大小：帧内、帧间两张 8x8 表各 64 字节，光栅次序。H.263
 * 短头不用量化表，入口不写这块缓冲。 */
#define VCODEC_MPEG4_QTABLE_SIZE 128u

/* 入口的原因码。判定条件写在 vcodec_mpeg4.c 的入口注释与
 * rk3588gpu-win/docs/video/decode-regs/legacy/design.md；这里按编码次序连续编号，REJ_TOTAL
 * 是个数。 */
#define VCODEC_MPEG4_OK              0u
#define VCODEC_MPEG4_REJ_POINTER     1u  /* 入参指针为空（H.263 不要量化表缓冲，QtableCpu 为空不算） */
#define VCODEC_MPEG4_REJ_SIZE        2u  /* vop_width 或 vop_height 越出布局的上下限 */
#define VCODEC_MPEG4_REJ_VOP_TYPE    3u  /* vop_coding_type 为 3（S-VOP），或 H.263 短头时为 2（B） */
#define VCODEC_MPEG4_REJ_TOOL        4u  /* sprite_enable、data_partitioned、reversible_vlc、reduced_resolution_vop_enable 任一非 0（硬件没有对应的寄存器写法） */
#define VCODEC_MPEG4_REJ_QUANT       5u  /* vop_quant 不在 1～31 */
#define VCODEC_MPEG4_REJ_NOT_CODED   6u  /* vop_coded 为 0（N-VOP 不起作业，由调用方拷前向参考） */
#define VCODEC_MPEG4_REJ_QMATRIX     7u  /* quant_type = 1 而 Qm 为 NULL 或 bNewQmatrix[0]、[1] 有 0（MPEG-4 要求矩阵每帧显式交） */
#define VCODEC_MPEG4_REJ_SLICE_COUNT 8u  /* 片数为 0 */
#define VCODEC_MPEG4_REJ_SLICE_RANGE 9u  /* 宏块数据起点或片的末尾越出码流 */
#define VCODEC_MPEG4_REJ_SLICE_CHOP  10u /* wBadSliceChopping 不是 0（片被切开） */
#define VCODEC_MPEG4_REJ_TRB         11u /* B-VOP 的 TRD 为 0、TRB 为 0 或 TRB 不小于 TRD（比值装不进 27 位字段） */
#define VCODEC_MPEG4_REJ_ALIGN       12u /* 码流地址不是 8 字节对齐或量化表、直接模式缓冲地址不是 64 字节对齐 */
#define VCODEC_MPEG4_REJ_SURFACE     13u /* 当前或用到的参考表面号越界或没有原生缓冲 */
#define VCODEC_MPEG4_REJ_WTAB        14u /* 写表的本地核对不通过 */
#define VCODEC_MPEG4_REJ_TOTAL       15u

/*
 * 每帧一次的入口输入。Pp、Slices 由调用方从 DXVA 解码器缓冲原样转交；Qm 是
 * 本帧的量化矩阵缓冲，quant_type = 0 或本帧没交时为 NULL（quant_type = 1 时
 * 必须交，见 VCODEC_MPEG4_REJ_QMATRIX）。Surfaces 是按 DXVA 表面号索引的原生
 * 缓冲表（VCODEC_VDPU121_MAX_SURFACES 项，由调用方按 vcodec_vdpu121_layout 的
 * 大小分配），MPEG-4 另读参考表面的 VopType（上一参考是 P 时寄存器 136 写
 * 1）。QtableGpu 与 QtableCpu 是本帧辅助块里的 128 字节量化表，CPU 侧由入口
 * 写、GPU 侧交寄存器 61；DirectMvGpu 是解码器级一块的直接模式运动矢量缓冲
 * （大小 VCODEC_VDPU121_LAYOUT.DirectMvSize，P-VOP 硬件写、B-VOP 读）。H.263
 * 短头不要这三样（映像里寄存器 61、62 写 0），QtableCpu 为 NULL 不算指针错。
 * ResvStart 与 ResvSize 是写表核对用的预留区（不设时两者都为 0）。
 */
typedef struct VCODEC_MPEG4_BUILD_IN {
   const DXVA_PicParams_MPEG4_PART2 *Pp;
   const DXVA_QmatrixData           *Qm;      /* quant_type = 0 或本帧没交时为 NULL */
   const DXVA_SliceInfo             *Slices;
   uint32_t                          SliceCount;
   uint32_t                          StreamGpu;    /* 码流缓冲的 32 位地址，8 字节对齐 */
   uint32_t                          StreamLength;
   const VCODEC_VDPU121_SURFACE     *Surfaces;     /* VCODEC_VDPU121_MAX_SURFACES 项，按 DXVA 表面号 */
   uint32_t                          QtableGpu;    /* 本帧辅助块里的 128 字节，64 字节对齐 */
   uint8_t                          *QtableCpu;    /* H.263 短头不用 */
   uint32_t                          DirectMvGpu;  /* 解码器级一块，64 字节对齐；H.263 短头不用 */
   uint64_t                          ResvStart, ResvSize;
} VCODEC_MPEG4_BUILD_IN;

/*
 * 入口成功时的输出：Format 是写表的格式号（MPEG-4 为 0x201、H.263 短头为
 * 0x202），VopType 是本帧的 vop_coding_type——调用方在作业提交成功之后记到
 * 当前表面号（库不写表面表），供后续帧的寄存器 136 用。
 */
typedef struct VCODEC_MPEG4_BUILD_OUT {
   uint16_t Format;     /* 0x201 或 0x202 */
   uint8_t  VopType;    /* 本帧的 vop_coding_type，成功提交后由调用方记到当前表面号 */
} VCODEC_MPEG4_BUILD_OUT;

/*
 * 入口的出错结果。Code 是原因码，Field 是出错的字段名，Value 是它的取值（与
 * VCODEC_AV1_ERROR 的同名成员相同）。
 *
 * Reg 与 SubCode 只在 Code 为 VCODEC_MPEG4_REJ_WTAB 时有效：Reg 是出错条目的
 * 寄存器偏移，SubCode 是写表核对层的原因码（vcodec_wtab.h 的
 * VCODEC_WTAB_REJ_*）。Value 仍是该条目写的值或核对层给出的取值。入口开始时
 * 把两者清 0，其它原因码不写这两项；与 H.264、HEVC、VP9、AV1 出错结构的同名
 * 成员约定相同。
 */
typedef struct VCODEC_MPEG4_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
   uint32_t     Reg;
   uint32_t     SubCode;
} VCODEC_MPEG4_ERROR;

/* 写 128 字节的量化表辅助缓冲：前 64 字节帧内、后 64 字节帧间，一律光栅次
 * 序。Pp 的 quant_type 为 0 时写 MPEG-4 的缺省帧内、帧间矩阵；quant_type 为
 * 1 时用公共的 vcodec_vdpu121_zigzag 把 Qm->Qmatrix[0]、[1] 从 Z 字形次序换
 * 成光栅次序（矩阵的字只取低 8 位）。两种情形帧内第 0 项都强制写 8（MPP
 * mpg4d_parser.c 的 mpg4d_set_intra_matrix 同此）。矩阵是否合规（quant_type
 * = 1 时 Qm 非空且两张标志都为 1）由入口判，本函数不判：Qm 为 NULL 时取缺
 * 省表作为确定的结果，入口在 quant_type = 1 时已拒绝过 NULL，这个分支只为
 * 不解引用空指针。Pp 或 Out 为 NULL 时什么也不做。 */
void
vcodec_mpeg4_qtable (const DXVA_PicParams_MPEG4_PART2 *Pp, const DXVA_QmatrixData *Qm,
                     uint8_t Out[VCODEC_MPEG4_QTABLE_SIZE]);

/* B-VOP 的三个时间比值（寄存器 137、138、139 的 27 位字段）：TRB 是本 B 帧
 * 与后向参考的时间距离（DXVA 的 TRB[0]），TRD 是相邻两个参考的时间距离
 * （DXVA 的 TRD[0]）。算式照 MPP hal_m4vd_vdpu2.c 的
 * vdpu2_mpg4d_setup_regs_by_syntax，除法与 MPP_DIV 一样是截断除法（向上取
 * 整的效果来自分子里的 (TRD − 1) 等项），中间值用 64 位避免左移回绕。调用
 * 方保证 0 < Trb < Trd（入口对 TRB 为 0、TRD 为 0 或 TRB 不小于 TRD 拒绝），
 * 前提不成立时三个出参全写 0；单个出参为 NULL 时只跳过那一个。 */
void
vcodec_mpeg4_trb_ratios (uint32_t Trb, uint32_t Trd, uint32_t *D0, uint32_t *Dm1, uint32_t *D1);

/* 由 DXVA 输入算寄存器映像：先调 vcodec_vdpu121_img_init（MPEG-4 用
 * VDPU121_DEC_MODE_MPEG4、H.263 短头用 _H263），再写图像层、码流位置、参考
 * 与 B-VOP 比值各位。假定输入已经入口核对过，不出错；In 只为取表面表、片表
 * 与码流、量化表、直接模式缓冲地址。 */
void
vcodec_mpeg4_img (const VCODEC_MPEG4_BUILD_IN *In, const VCODEC_VDPU121_LAYOUT *L,
                  VCODEC_VDPU121_IMG *Img);

/*
 * 每帧一次的入口：按次序核对（指针、N-VOP、VOP 类型、工具、量化、尺寸、量
 * 化矩阵、片表、B-VOP 比值、对齐、表面），通过后算布局、写量化表与映像、发
 * 出写表（MPEG-4 格式 0x201、H.263 短头 0x202），成功时把格式号与本帧
 * VopType 写进 Out。返回 VCODEC_MPEG4_OK 或原因码；Err 可省（NULL）。
 */
uint32_t
vcodec_mpeg4_build (const VCODEC_MPEG4_BUILD_IN *In, RKG_VID_SUB_PRIV *Priv,
                    VCODEC_MPEG4_BUILD_OUT *Out, VCODEC_MPEG4_ERROR *Err);

/* 入口原因码的短名（OK、POINTER、SIZE 等）；未知码返回 "?"。 */
const char *
vcodec_mpeg4_reason_name (uint32_t Code);

#endif /* VCODEC_MPEG4_H */
