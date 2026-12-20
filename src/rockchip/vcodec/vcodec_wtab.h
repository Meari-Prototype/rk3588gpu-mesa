/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-COM

/*
 * 写表的构建与本地核对。
 *
 * 写表就是 RKG_VID_SUB_PRIV（16 字节头加 384 条 8 字节条目），构建器直接在这个
 * 结构上工作：初始化头、追加普通值与地址值、按偏移升序排好，再按内核的规则核对
 * 一遍。核对通过后整份结构可以直接交给 D3DKMTSubmitCommand。
 *
 * 核对直接调用内核的共享头 driver/video_wtab.h 的 RkgVidValidSubmit：规则、顺序、
 * 可写表、地址表与原因码只有那一份，内核的提交入口用的也是它。这里先判一遍，是为了
 * 让调用方在提交之前就拿到字段名与取值，而不是等内核拒绝之后才从日志里找。
 */

#ifndef VCODEC_WTAB_H
#define VCODEC_WTAB_H

#include <stdint.h>

#include "rk3588gpu_wddm.h"

/* 核对通过。与 12 个原因码都不冲突。 */
#define VCODEC_WTAB_OK           0xFFFFFFFFu

/* 出参 Entry 的“原因不在某一条条目上”：头的字段用它。 */
#define VCODEC_WTAB_NO_ENTRY     0xFFFFFFFFu

/*
 * 单元号：与内核的 RKG_VID_SUB_UNIT_* 逐项相同。VDPU381 是 vdec0 的解码单元，
 * 接受 HEVC、H.264 与 VP9；VDPU981 是 AV1 的解码单元，只接受 AV1；VDPU121
 * 接受 MPEG-1/2、MPEG-4 Part 2、H.263 与 VP8；rkjpegd 只接受 JPEG。单元号决定
 * 核对用哪一套规则（寄存器范围、可写表、地址表与格式号）。取值与内核头的
 * 编译期断言在本头与 vcodec_wtab.c 里。
 */
#define VCODEC_WTAB_UNIT_VDPU381  1u
#define VCODEC_WTAB_UNIT_VDPU981  2u
#define VCODEC_WTAB_UNIT_VDPU121  4u
#define VCODEC_WTAB_UNIT_RKJPEGD  5u

RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_UNIT_VDPU381 == RKG_VID_SUB_UNIT_VDPU381,
                      "unit numbers must match the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_UNIT_VDPU121 == RKG_VID_SUB_UNIT_VDPU121 &&
                      VCODEC_WTAB_UNIT_RKJPEGD == RKG_VID_SUB_UNIT_RKJPEGD,
                      "unit numbers 4 and 5 must match the kernel header");
RKGPU_W_STATIC_ASSERT(RKG_VID_SUB_UNIT_VDPU121 != RKG_VID_SUB_UNIT_RKJPEGD &&
                      RKG_VID_SUB_UNIT_VDPU121 != RKG_VID_SUB_UNIT_VDPU381 &&
                      RKG_VID_SUB_UNIT_VDPU121 != RKG_VID_SUB_UNIT_VDPU981,
                      "unit 4 differs from units 1, 2 and 5");

/*
 * 格式号：与内核的 RKG_VID_SUB_FMT_* 逐项相同。HEVC 取 0，与 VDPU381 reg009 的
 * dec_mode、厂商内核的 RKVDEC_FMT_H265D 同号；AV1 取 17，与 VDPU981 reg003 的
 * dec_mode 同号。VDPU121 的五个格式号取 0x200 或 dec_mode，低 4 位等于寄存器
 * 53（0x0D4）的 dec_mode，作业校验据此核对写表里 0x0D4 的值；JPEG 取 0x300。
 * 取值与内核头的编译期断言在本头与 vcodec_wtab.c 里。
 */
#define VCODEC_WTAB_FMT_HEVC     0u
#define VCODEC_WTAB_FMT_H264     1u
#define VCODEC_WTAB_FMT_VP9      2u
#define VCODEC_WTAB_FMT_AV1      17u
#define VCODEC_WTAB_FMT_MPEG4    0x201u
#define VCODEC_WTAB_FMT_H263     0x202u
#define VCODEC_WTAB_FMT_MPEG2    0x205u
#define VCODEC_WTAB_FMT_MPEG1    0x206u
#define VCODEC_WTAB_FMT_VP8      0x20Au
#define VCODEC_WTAB_FMT_JPEG     0x300u

RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_FMT_H264 == RKG_VID_SUB_FMT_H264,
                      "format numbers must match the kernel header");
RKGPU_W_STATIC_ASSERT(VCODEC_WTAB_FMT_MPEG4 == RKG_VID_SUB_FMT_MPEG4 &&
                      VCODEC_WTAB_FMT_H263 == RKG_VID_SUB_FMT_H263 &&
                      VCODEC_WTAB_FMT_MPEG2 == RKG_VID_SUB_FMT_MPEG2 &&
                      VCODEC_WTAB_FMT_MPEG1 == RKG_VID_SUB_FMT_MPEG1 &&
                      VCODEC_WTAB_FMT_VP8 == RKG_VID_SUB_FMT_VP8 &&
                      VCODEC_WTAB_FMT_JPEG == RKG_VID_SUB_FMT_JPEG,
                      "legacy format numbers must match the kernel header");

/* 原因码：与内核的 RKG_VID_REJ_* 逐项相同（GPU_VIDEO 里 VidReject[12] 的下标）。 */
#define VCODEC_WTAB_REJ_MAGIC      0u   /* 头的 magic 不是 'WKGR' */
#define VCODEC_WTAB_REJ_VERSION    1u   /* 头的版本不是 1 */
#define VCODEC_WTAB_REJ_UNIT       2u   /* 单元号不是 1、2、4 或 5 */
#define VCODEC_WTAB_REJ_FORMAT     3u   /* 格式号与单元不符：单元 1 收 0、1、2，单元 2 收 17，
                                          单元 4 收 0x201、0x202、0x205、0x206、0x20A，
                                          单元 5 收 0x300；单元 4 还核 0x0D4 的格式 */
#define VCODEC_WTAB_REJ_COUNT      4u   /* 条目数大于 384 */
#define VCODEC_WTAB_REJ_ALIGN      5u   /* Reg 不是 4 的倍数 */
#define VCODEC_WTAB_REJ_RANGE      6u   /* Reg 越过单元的上界：单元 1 大于 0x458，单元 2 小于 0x008
                                          或大于 0x628，单元 4 在 0x0C8～0x278 之外，单元 5 在
                                          0x004～0x044 之外 */
#define VCODEC_WTAB_REJ_KERNEL     7u   /* Reg 不在本单元的可写表里（单元 1 的内核自管寄存器按种类命名），
                                          或标了地址却不在本格式的地址表里 */
#define VCODEC_WTAB_REJ_DUP        8u   /* 同一 Reg 出现两次 */
#define VCODEC_WTAB_REJ_FLAGS      9u   /* 条目的 bit1～bit15 非 0，或头的 Flags 非 0 */
#define VCODEC_WTAB_REJ_IOVA_HI    10u  /* 地址不小于 0xFFE00000：标了地址的条目，或在地址表里、没标地址而值非 0 的条目 */
#define VCODEC_WTAB_REJ_IOVA_RESV  11u  /* 地址落在本进程的预留区：判哪些条目同上 */
#define VCODEC_WTAB_REJ_IOVA_MAP   12u  /* 地址在本进程的影子页表里没有映射：只有内核的提交入口能判，
                                          vcodec_wtab_check 永不返回它，读回原因时用 */
#define VCODEC_WTAB_REJ_TOTAL      13u

/* REJ_KERNEL 的种类，与内核的 RKG_VID_KNOWN_* 逐项相同：0～5 是单元 1 里有名字的
 * 内核自管寄存器；6 是其余不在可写表里的偏移（单元 1 白名单外的偏移，单元 2 的地址
 * 高半寄存器与未具名的偏移）；7 是标了地址却不在本格式的地址表里。 */
#define VCODEC_WTAB_KIND_PRODUCT_ID   0u   /* 0x000 */
#define VCODEC_WTAB_KIND_START        1u   /* 0x028 */
#define VCODEC_WTAB_KIND_SOFT_RESET   2u   /* 0x02C */
#define VCODEC_WTAB_KIND_INTERRUPT    3u   /* 0x380 */
#define VCODEC_WTAB_KIND_WORK_COUNT   4u   /* 0x41C */
#define VCODEC_WTAB_KIND_PERF_SELECT  5u   /* 0x424～0x430 */
#define VCODEC_WTAB_KIND_NOT_WRITABLE 6u   /* 不在本单元的可写表里 */
#define VCODEC_WTAB_KIND_NOT_ADDRESS  7u   /* 标了地址但不在本格式的地址表里 */
#define VCODEC_WTAB_KIND_COUNT        8u

/* 地址字段的上限：最上面 2 MiB 留给以后的 SRAM 行缓冲。 */
#define VCODEC_WTAB_IOVA_LIMIT    0xFFE00000u

/*
 * 核对结果的出参。Code 与返回值相同；Field 是字段名（静态字符串，如
 * "header.flags"、"entry.reg"），改了什么就看它，值在 Value 里。原因落在某一条
 * 条目上时 Entry 是该条目下标；重复条目另有 Entry2（第二次出现的下标）。
 * 写表缺本单元必需的可写寄存器时（共享头第 8 步整表齐备）Code 是 FORMAT、Field
 * 是 "entry.full_table"、Reg 是按偏移升序第一个缺的偏移、Entry 是 NO_ENTRY、
 * Value 是 0xFFFFFFFF。
 */
typedef struct VCODEC_WTAB_ERROR {
   uint32_t     Code;
   uint32_t     Entry;
   uint32_t     Entry2;
   uint32_t     Reg;
   uint32_t     Value;
   uint32_t     Kind;
   const char  *Field;
} VCODEC_WTAB_ERROR;

/*
 * 初始化头：magic 'WKGR'、版本 1、单元与格式按 Format 取、条目数 0、标志 0，并把
 * 整个结构清 0。Format 到单元的映射：HEVC、H.264、VP9 → VDPU381（1）；
 * AV1 → VDPU981（2）；MPEG-4、H.263、MPEG-2、MPEG-1 与 VP8（0x201、0x202、
 * 0x205、0x206、0x20A）→ VDPU121（4）；JPEG（0x300）→ rkjpegd（5）；其余号
 * 取 VDPU381。单元号决定核对用哪一套规则，见 vcodec_wtab_check。
 */
void
vcodec_wtab_init (RKG_VID_SUB_PRIV *Priv, uint16_t Format);

/* 追加一条普通寄存器值（Flags 的 bit0 为 0）。表满时返回 COUNT，Err 给出
 * 字段名与条目数；Err 可省（NULL）。 */
uint32_t
vcodec_wtab_add (RKG_VID_SUB_PRIV *Priv, uint16_t Reg, uint32_t Value,
                 VCODEC_WTAB_ERROR *Err);

/* 追加一条地址寄存器值（Flags 的 bit0 为 1）。表满时的返回值与 Err 同上。 */
uint32_t
vcodec_wtab_add_addr (RKG_VID_SUB_PRIV *Priv, uint16_t Reg, uint32_t Iova,
                      VCODEC_WTAB_ERROR *Err);

/* 把 Count 条条目按 Reg 升序排好；Reg 相同的条目保持先后。 */
void
vcodec_wtab_sort (RKG_VID_SUB_PRIV *Priv);

/*
 * 按内核的规则核对整份写表：头的五个字段、条目数、对齐与范围、可写表、重复、
 * 标志位、地址表与地址范围（ResvStart / ResvSize 是本进程的预留区，ResvSize 为 0
 * 表示没有预留区）。规则按头的 Unit 选，取自共享头 video_wtab.h：单元 1（VDPU381）
 * 的范围到 0x458，可写表是白名单（7 段、166 个偏移），地址表按格式取（H.264 与 HEVC
 * 53 条，VP9 46 条）；单元 2（VDPU981）的范围是 0x008～0x628，可写表 218 条，地址表
 * 65 条；单元 4（VDPU121）的范围是 0x0C8～0x278，可写表 107 条（除 0x0DC、0x0E8），
 * 地址表按格式取（MPEG 系 8 条，VP8 15 条），另核 0x0D4 的格式与头里的格式号一致；
 * 单元 5（rkjpegd）的范围是 0x004～0x044，可写表 17 条，地址表 5 条。头里写别的
 * 单元号时报 UNIT。返回 VCODEC_WTAB_OK 或原因码，Err 可省（NULL）。
 */
uint32_t
vcodec_wtab_check (const RKG_VID_SUB_PRIV *Priv, uint64_t ResvStart,
                   uint64_t ResvSize, VCODEC_WTAB_ERROR *Err);

/*
 * Format、Reg 是共享头格式到单元映射下的一个寄存器偏移：Reg 在本格式的地址表里
 * 时返回 1，否则返回 0。地址表只有共享头一份（单元 4 按格式取 MPEG 系与 VP8 两张，
 * 单元 5 一张），库里不另存。真值只取决于两个入参。
 */
uint32_t
vcodec_wtab_is_addr (uint16_t Format, uint16_t Reg);

/*
 * 单元 2（VDPU981）的可写表：218 个寄存器偏移，按偏移升序，就是共享头 video_wtab.h
 * 里内核与 vcodec_wtab_check 判"可写"所用的同一张表。返回条数；Regs 不为 NULL 时
 * *Regs 指向表的首项（静态只读，进程内一直有效）。AV1 的入口按这张表逐个偏移发出
 * 写表条目，库里不另存一份。
 */
uint32_t
vcodec_wtab_vdpu981_writable (const uint16_t **Regs);

/* 排好序再核对：出表前的最后一步。 */
uint32_t
vcodec_wtab_finish (RKG_VID_SUB_PRIV *Priv, uint64_t ResvStart,
                    uint64_t ResvSize, VCODEC_WTAB_ERROR *Err);

/* 原因码的短名（MAGIC、VERSION 等）；未知码返回 "?"。 */
const char *
vcodec_wtab_reason_name (uint32_t Code);

/* 内核自管寄存器种类的短名（start、soft-reset 等）；未知种类返回 "?"。 */
const char *
vcodec_wtab_kind_name (uint32_t Kind);

#endif /* VCODEC_WTAB_H */
