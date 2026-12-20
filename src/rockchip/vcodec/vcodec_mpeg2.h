/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-LEGCY

/*
 * MPEG-1/2 解码寄存器库的接口（VDPU121）：纯 C，只包含 C 标准头、<windows.h>、
 * <dxva.h> 与 rk3588gpu_wddm.h 及本目录的头；不分配内存，不写日志，没有全局
 * 可写状态；有状态的入口只在成功时更新状态。出错时返回原因码，出参给出字段
 * 名与取值。
 *
 * 输入是 DXVA 1.0 的 MPEG-2 三个结构（DXVA_PictureParameters、DXVA_QmatrixData、
 * DXVA_SliceInfo），输出是寄存器映像与量化表辅助缓冲；写表的发出与核对归写表
 * 库（vcodec_wtab.h），本头只声明入口。量化表按 DXVA 的 bNewQmatrix 规则跨帧
 * 持久，四张表都是光栅次序，写出 256 字节交寄存器 61 指向的辅助缓冲。
 * 算式的依据在 rk3588gpu-win/docs/video/decode-regs/legacy/reference.md。
 */

#ifndef VCODEC_MPEG2_H
#define VCODEC_MPEG2_H

#include <stdint.h>
#include <windows.h>
#include <dxva.h>

#include "rk3588gpu_wddm.h"
#include "vcodec_vdpu121.h"

/* 调用方按解码器 GUID 选的模式：MPEG2_VLD、MPEG1_VLD 与 MPEG2and1_VLD 各对
 * 应一个。BOTH 表示两种 GUID 共用一份代码路径，MPEG-1 还是 MPEG-2 由入口按
 * PCE 的 picture_structure 判（DXVA 说明页：PCE 对非 MPEG-2 码流不用且为 0）。 */
#define VCODEC_MPEG2_MODE_MPEG2  0u
#define VCODEC_MPEG2_MODE_MPEG1  1u
#define VCODEC_MPEG2_MODE_BOTH   2u

/* 量化表辅助缓冲的大小：帧内亮度、帧间亮度、帧内色度、帧间色度四张 8x8 表
 * 各 64 字节，光栅次序。 */
#define VCODEC_MPEG2_QTABLE_SIZE 256u

/* 入口的原因码。判定次序与各码的判定条件写在 vcodec_mpeg2.c 的入口注释与
 * rk3588gpu-win/docs/video/decode-regs/legacy/design.md；这里按次序连续编号，REJ_TOTAL 是
 * 个数。 */
#define VCODEC_MPEG2_OK              0u
#define VCODEC_MPEG2_REJ_POINTER     1u  /* 入参指针为空 */
#define VCODEC_MPEG2_REJ_MODE        2u  /* Mode 不是三个模式常量之一 */
#define VCODEC_MPEG2_REJ_CHROMA      3u  /* bChromaFormat 不是 1（4:2:0） */
#define VCODEC_MPEG2_REJ_STRUCTURE   4u  /* bPicStructure 不是 1～3 */
#define VCODEC_MPEG2_REJ_SIZE        5u  /* 宽或帧高越出布局的上下限 */
#define VCODEC_MPEG2_REJ_SLICE_COUNT 6u  /* 片数为 0 */
#define VCODEC_MPEG2_REJ_SLICE_RANGE 7u  /* 片的位长或位置超出码流，或位置不递增 */
#define VCODEC_MPEG2_REJ_SLICE_CHOP  8u  /* wBadSliceChopping 不是 0（片被切开） */
#define VCODEC_MPEG2_REJ_START_BIT   9u  /* bStartCodeBitOffset 不是 0 */
#define VCODEC_MPEG2_REJ_ALIGN       10u /* 码流地址不是 8 字节对齐或量化表地址不是 64 字节对齐 */
#define VCODEC_MPEG2_REJ_SURFACE     11u /* 当前或用到的参考表面号越界或没有原生缓冲 */
#define VCODEC_MPEG2_REJ_WTAB        12u /* 写表的本地核对不通过 */
#define VCODEC_MPEG2_REJ_TOTAL       13u

/*
 * 跨帧状态：四张光栅次序的量化表，次序是帧内亮度、帧间亮度、帧内色度、帧间
 * 色度。DXVA 只在矩阵变化时下发（bNewQmatrix[i] 为 1 才有新表），为 0 时沿用
 * 上一份；色度两张在亮度两张本帧更新时随亮度取值。状态初值放 MPEG-2 缺省表：
 * DXVA 规定加速器不得假设缺省值，这里的缺省表只是宿主从未交过矩阵时的确定
 * 结果。HaveQm 记是否收到过矩阵，诊断用；表的更新与写出不分支于它。
 */
typedef struct VCODEC_MPEG2_STATE {
   uint8_t Qm[4][64];   /* 光栅次序：帧内亮度、帧间亮度、帧内色度、帧间色度 */
   uint8_t HaveQm;      /* 1 = 收到过量化矩阵；0 = 用缺省表 */
} VCODEC_MPEG2_STATE;

/*
 * 每帧一次的入口输入。Pp、Slices 由调用方从 DXVA 解码器缓冲原样转交；Qm 是
 * 本帧的量化矩阵缓冲，DXVA 没交时为 NULL（矩阵跨帧持久，不交就沿用）。Surfaces
 * 是按 DXVA 表面号索引的原生缓冲表（VCODEC_VDPU121_MAX_SURFACES 项，由调用方
 * 按 vcodec_vdpu121_layout 的大小分配）。QtableGpu 与 QtableCpu 是本帧辅助块里
 * 的 256 字节量化表，CPU 侧由入口写、GPU 侧交寄存器 61。ResvStart 与 ResvSize
 * 是写表核对用的预留区（不设时两者都为 0）。
 */
typedef struct VCODEC_MPEG2_BUILD_IN {
   const DXVA_PictureParameters *Pp;
   const DXVA_QmatrixData       *Qm;         /* 本帧没交时为 NULL */
   const DXVA_SliceInfo         *Slices;
   uint32_t                      SliceCount;
   uint32_t                      Mode;        /* VCODEC_MPEG2_MODE_* */
   uint32_t                      StreamGpu;   /* 码流缓冲的 32 位地址，8 字节对齐 */
   uint32_t                      StreamLength;
   const VCODEC_VDPU121_SURFACE *Surfaces;    /* VCODEC_VDPU121_MAX_SURFACES 项，按 DXVA 表面号 */
   uint32_t                      QtableGpu;   /* 本帧辅助块里的 256 字节，64 字节对齐 */
   uint8_t                      *QtableCpu;
   uint64_t                      ResvStart, ResvSize;
} VCODEC_MPEG2_BUILD_IN;

/*
 * 入口的出错结果。Code 是原因码，Field 是出错的字段名，Value 是它的取值（与
 * VCODEC_AV1_ERROR 的同名成员相同）。
 *
 * Reg 与 SubCode 只在 Code 为 VCODEC_MPEG2_REJ_WTAB 时有效：Reg 是出错条目的
 * 寄存器偏移，SubCode 是写表核对层的原因码（vcodec_wtab.h 的 VCODEC_WTAB_REJ_*）。
 * Value 仍是该条目写的值或核对层给出的取值。入口开始时把两者清 0，其它原因码
 * 不写这两项；与 H.264、HEVC、VP9、AV1 出错结构的同名成员约定相同。
 */
typedef struct VCODEC_MPEG2_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
   uint32_t     Reg;
   uint32_t     SubCode;
} VCODEC_MPEG2_ERROR;

/* 状态初值：帧内两张放 MPEG-2 缺省帧内矩阵，帧间两张放全 16，HaveQm = 0。
 * State 为 NULL 时什么也不做。 */
void
vcodec_mpeg2_state_init (VCODEC_MPEG2_STATE *State);

/* 按 DXVA 的 bNewQmatrix 规则把本帧的量化矩阵并入状态：Qm 为 NULL（本帧没交）
 * 时不变；i = 0、1 中 bNewQmatrix[i] 非 0 的表按 Z 字形重排（第 i 项进光栅的
 * zigzag[i] 位，只取低 8 位）替换；i = 2、3 中 bNewQmatrix[i] 非 0 的替换，否
 * 则 bNewQmatrix[i - 2] 非 0 时取（刚更新的）i - 2 那张，否则不变；任一张被
 * 替换时 HaveQm 置 1。bNewQmatrix[0]、[1] 同为 0（DXVA 禁止）不拒绝，照规则
 * 处理。State 或 Qm 为 NULL 时不做任何事。 */
void
vcodec_mpeg2_qm_update (VCODEC_MPEG2_STATE *State, const DXVA_QmatrixData *Qm);

/* 把状态里的四张表抄成 256 字节的辅助缓冲，次序与状态相同，不分支于 HaveQm。
 * State 或 Out 为 NULL 时什么也不做。 */
void
vcodec_mpeg2_qm_write (const VCODEC_MPEG2_STATE *State, uint8_t Out[VCODEC_MPEG2_QTABLE_SIZE]);

/* 模式与图像层判成寄存器 53 的格式号：MPEG-2 返回 VDPU121_DEC_MODE_MPEG2（5）、
 * MPEG-1 返回 _MPEG1（6）；BOTH 按 PCE 的 picture_structure（bit13:12）判，为 0
 * 是 MPEG-1、非 0 是 MPEG-2。Pp 只在 Mode 为 BOTH 时读。 */
uint32_t
vcodec_mpeg2_dec_mode (uint32_t Mode, const DXVA_PictureParameters *Pp);

/* 由 DXVA 输入算寄存器映像：先调 vcodec_vdpu121_img_init，再写 MPEG-1/2 的图
 * 像层、码流位置与参考各位。假定输入已经入口核对过，不出错；In 只为取表面表
 * 与码流位置，DecMode 是本帧的格式号（vcodec_mpeg2_dec_mode 的结果）。 */
void
vcodec_mpeg2_img (const VCODEC_MPEG2_BUILD_IN *In, uint32_t DecMode,
                  const VCODEC_VDPU121_LAYOUT *L, VCODEC_VDPU121_IMG *Img);

/*
 * 每帧一次的入口：按次序核对（指针、模式、色度、图像结构、尺寸、片表、对齐、
 * 表面），通过后复制一份状态、按本帧的 Qm 更新副本、算布局与映像、把副本抄成
 * 量化表、发出写表（格式 0x205 或 0x206），只在全部成功时把副本写回 State，
 * 因此拒绝不留痕。返回 VCODEC_MPEG2_OK 或原因码；State 不能为空（跨帧状态由
 * 调用方按解码器上下文保存），Err 可省（NULL）。
 */
uint32_t
vcodec_mpeg2_build (const VCODEC_MPEG2_BUILD_IN *In, VCODEC_MPEG2_STATE *State,
                    RKG_VID_SUB_PRIV *Priv, VCODEC_MPEG2_ERROR *Err);

/* 入口原因码的短名（OK、POINTER、MODE 等）；未知码返回 "?"。 */
const char *
vcodec_mpeg2_reason_name (uint32_t Code);

#endif /* VCODEC_MPEG2_H */
