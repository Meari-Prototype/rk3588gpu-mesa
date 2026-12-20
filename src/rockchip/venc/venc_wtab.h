/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264、VID-ENC-HEVC、VID-ENC-JPEG

/*
 * 编码写表的构建与本地核对：单元 3（VEPU580，H.264 与 HEVC）与单元 6
 * （VEPU121，JPEG）各一组。
 *
 * 编码单元没有命令处理器：一次作业就是一张寄存器写表。用户态把编码参数换成
 * "偏移 + 值"的条目，内核按作业校验的白名单核对后逐条写进单元，最后写启动位。
 * 构造器直接工作在提交私有数据结构上，出表前按内核的规则先核对一遍。
 *
 * 可写区段表、地址表与核对规则取自内核的共享头 driver/video_wtab.h，内核各单元的
 * 作业校验用的是同一份：八步——头五项、条目数（0 条也拒）、对齐与范围、可写区段、
 * 重复、标志位、地址表与地址范围、整表齐备。单元 3 的范围一步不会拒绝（偏移是 16
 * 位），段外的偏移一律按"不在可写区段里"拒绝；单元 6 有范围一步（0x000～0x2DC，
 * 越界按范围拒绝），并在逐条判定之后核四个控制寄存器的整表规则。两个单元的整表齐
 * 备要求本单元（单元 3 按格式号）必需的可写寄存器每条都在：只写一部分条目，单元会
 * 按上一个作业留下的寄存器执行。这里先判一遍，是为了让调用方在提交之前就拿到字段
 * 名与取值，而不是等内核拒绝之后才从日志里找。
 *
 * 库不分配、不写日志、没有全局可写状态；跨帧状态只在调用方给的序列状态里。
 */

#ifndef VENC_WTAB_H
#define VENC_WTAB_H

#include <stdint.h>

#include "rk3588gpu_wddm.h"

/* 核对通过。与 12 个原因码都不冲突。 */
#define VENC_WTAB_OK           0xFFFFFFFFu

/* 出参 Entry 的"原因不在某一条条目上"：头的字段用它。 */
#define VENC_WTAB_NO_ENTRY     0xFFFFFFFFu

/*
 * 单元号与格式号：与内核的 RKG_VID_SUB_UNIT_VEPU580、RKG_VID_SUB_FMT_H264E、
 * RKG_VID_SUB_FMT_H265E 取值相同。单元号 3 是编码核 0；格式号 0x100 是 H.264、
 * 0x101 是 HEVC（0x100 加语法号 enc_stnd 的取值），与解码的格式号不重叠。本节的
 * 常量（单元号、两个格式号、条目上限、私有数据长度、核心时钟）在本节末尾的编译期
 * 断言里逐项与 rk3588gpu_wddm.h 的取值核对。
 */
#define VENC_WTAB_UNIT_VEPU580 3u
#define VENC_WTAB_FMT_H264E    0x100u
#define VENC_WTAB_FMT_H265E    0x101u

/*
 * 条目上限与提交私有数据的长度：与内核的 RKG_VID_SUB_MAX_ENTRIES_VEPU580 和
 * RKG_VID_SUB_PRIV_VEPU580 相同。头的 16 字节与 RKG_VID_SUB_PRIV 逐字段相同，
 * 条目数组放大到 2048 条，共 16,400 字节。
 */
#define VENC_WTAB_MAX_ENTRIES  2048u
#define VENC_WTAB_PRIV_SIZE    16400u

/*
 * 编码核的核心时钟（kHz）。看门狗寄存器 0x038 的 [23:0] 按它算：时限毫秒数 ×
 * (核心时钟 Hz / 256000)，即每毫秒 2320 个单位。
 */
#define VENC_WTAB_CORE_KHZ     594000u

RKGPU_W_STATIC_ASSERT(VENC_WTAB_UNIT_VEPU580 == RKG_VID_SUB_UNIT_VEPU580,
                      "unit 3 matches the kernel header");
RKGPU_W_STATIC_ASSERT(VENC_WTAB_FMT_H264E == RKG_VID_SUB_FMT_H264E,
                      "format 0x100 matches the kernel header");
RKGPU_W_STATIC_ASSERT(VENC_WTAB_FMT_H265E == RKG_VID_SUB_FMT_H265E,
                      "format 0x101 matches the kernel header");
RKGPU_W_STATIC_ASSERT(VENC_WTAB_MAX_ENTRIES == RKG_VID_SUB_MAX_ENTRIES_VEPU580,
                      "2048 entries match the kernel header");
RKGPU_W_STATIC_ASSERT(VENC_WTAB_PRIV_SIZE == RKG_VID_SUB_PRIV_SIZE_VEPU580,
                      "the 16400-byte table matches the kernel header");
RKGPU_W_STATIC_ASSERT(VENC_WTAB_CORE_KHZ == RKG_VID_VENC_CORE_CLK_KHZ,
                      "the 594 MHz core clock matches the kernel header");

/*
 * 单元 6（VEPU121，JPEG 编码）的单元号、格式号与条目上限：与内核的
 * RKG_VID_SUB_UNIT_VEPU121、RKG_VID_SUB_FMT_JPEGE、RKG_VID_SUB_MAX_ENTRIES_VEPU121
 * 取值相同。单元 6 的范围是 0x000～0x2DC 的全部 184 个寄存器，范围内没有内核自管
 * 的偏移；条目上限 384 比单元 3 的 2048 小，提交私有数据仍是同一份
 * RKG_VID_SUB_ENC_PRIV，VENC_WTAB_PRIV 原样复用（条目数组够放 384 条）。
 */
#define VENC_WTAB_UNIT_VEPU121        6u
#define VENC_WTAB_FMT_JPEGE           0x402u
#define VENC_WTAB_MAX_ENTRIES_VEPU121 384u

RKGPU_W_STATIC_ASSERT(VENC_WTAB_UNIT_VEPU121 == RKG_VID_SUB_UNIT_VEPU121,
                      "unit 6 matches the kernel header");
RKGPU_W_STATIC_ASSERT(VENC_WTAB_FMT_JPEGE == RKG_VID_SUB_FMT_JPEGE,
                      "format 0x402 matches the kernel header");
RKGPU_W_STATIC_ASSERT(VENC_WTAB_MAX_ENTRIES_VEPU121 == RKG_VID_SUB_MAX_ENTRIES_VEPU121,
                      "384 entries match the kernel header");
RKGPU_W_STATIC_ASSERT(VENC_WTAB_MAX_ENTRIES_VEPU121 <= VENC_WTAB_MAX_ENTRIES,
                      "unit 6 fits the 2048-entry array of the priv table");

/* 地址字段的上限：最上面 2 MiB 留给以后的 SRAM 行缓冲。 */
#define VENC_WTAB_IOVA_LIMIT   0xFFE00000u

/* 提交私有数据的布局。内核的 RKG_VID_SUB_PRIV_VEPU580 与此逐字段相同。 */
typedef struct VENC_WTAB_PRIV {
   uint32_t          Magic;
   uint16_t          Version;
   uint16_t          Unit;
   uint16_t          Format;
   uint16_t          Count;
   uint32_t          Flags;
   RKG_VID_REG_ENTRY Entry[VENC_WTAB_MAX_ENTRIES];
} VENC_WTAB_PRIV;

RKGPU_W_STATIC_ASSERT(sizeof(VENC_WTAB_PRIV) == VENC_WTAB_PRIV_SIZE,
                      "venc priv must be 16 + 2048 * 8 = 16400 bytes");
RKGPU_W_STATIC_ASSERT(RKGPU_W_OFFSETOF(VENC_WTAB_PRIV, Magic) == 0,
                      "venc priv.Magic at 0");
RKGPU_W_STATIC_ASSERT(RKGPU_W_OFFSETOF(VENC_WTAB_PRIV, Version) == 4,
                      "venc priv.Version at 4");
RKGPU_W_STATIC_ASSERT(RKGPU_W_OFFSETOF(VENC_WTAB_PRIV, Unit) == 6,
                      "venc priv.Unit at 6");
RKGPU_W_STATIC_ASSERT(RKGPU_W_OFFSETOF(VENC_WTAB_PRIV, Format) == 8,
                      "venc priv.Format at 8");
RKGPU_W_STATIC_ASSERT(RKGPU_W_OFFSETOF(VENC_WTAB_PRIV, Count) == 10,
                      "venc priv.Count at 10");
RKGPU_W_STATIC_ASSERT(RKGPU_W_OFFSETOF(VENC_WTAB_PRIV, Flags) == 12,
                      "venc priv.Flags at 12");
RKGPU_W_STATIC_ASSERT(RKGPU_W_OFFSETOF(VENC_WTAB_PRIV, Entry) ==
                      RKG_VID_SUB_HDR_SIZE, "venc priv.Entry at 16");

/* 原因码：与内核的 RKG_VID_REJ_* 逐项相同（GPU_VIDEO 里 VidReject[12] 的下标）。 */
#define VENC_WTAB_REJ_MAGIC      0u   /* 头的 magic 不是 'WKGR' */
#define VENC_WTAB_REJ_VERSION    1u   /* 头的版本不是 1 */
#define VENC_WTAB_REJ_UNIT       2u   /* 单元号不是本单元（调用者给的期望单元号） */
#define VENC_WTAB_REJ_FORMAT     3u   /* 格式号不是本单元收的格式，或整表核对、整表齐备不通过 */
#define VENC_WTAB_REJ_COUNT      4u   /* 条目数为 0，或大于本单元的条目上限（单元 3 是 2048，单元 6 是 384） */
#define VENC_WTAB_REJ_ALIGN      5u   /* Reg 不是 4 的倍数 */
#define VENC_WTAB_REJ_RANGE      6u   /* Reg 越过本单元的范围：单元 1、2、4、5、6 有这一步，单元 3 没有 */
#define VENC_WTAB_REJ_KERNEL     7u   /* Reg 不在可写区段里（含内核自管的八个偏移），或标了地址却不在地址表里 */
#define VENC_WTAB_REJ_DUP        8u   /* 同一 Reg 出现两次 */
#define VENC_WTAB_REJ_FLAGS      9u   /* 条目的 bit1～bit15 非 0，或头的 Flags 非 0 */
#define VENC_WTAB_REJ_IOVA_HI    10u  /* 地址不小于 0xFFE00000：标了地址的条目，或在地址表里、没标地址而值非 0 的条目 */
#define VENC_WTAB_REJ_IOVA_RESV  11u  /* 地址落在本进程的预留区：判哪些条目同上 */
#define VENC_WTAB_REJ_IOVA_MAP   12u  /* 地址在本进程的影子页表里没有映射：只有内核的提交入口能判，
                                        本文件的检查永不返回它，读回原因时用 */
#define VENC_WTAB_REJ_TOTAL      13u

/* REJ_KERNEL 的种类：与内核 video_wtab.h 的 RKG_VID_KNOWN_NOT_WRITABLE、RKG_VID_KNOWN_NOT_ADDRESS
 * 同号。内核自管的八个偏移（产品号、启动、安全清除、中断使能、屏蔽、清除、状态与双核握手）
 * 不在可写区段里，与段外的保留偏移一样报 not-writable。其它原因的种类为 0。 */
#define VENC_WTAB_KIND_NOT_WRITABLE 6u   /* 不在可写区段里 */
#define VENC_WTAB_KIND_NOT_ADDRESS  7u   /* 标了地址但不在地址表里 */

/*
 * 核对结果的出参。Code 与返回值相同；Field 是字段名（静态字符串，如
 * "header.flags"、"entry.reg"），改了什么就看它，值在 Value 里。原因落在某一条
 * 条目上时 Entry 是该条目下标；重复条目另有 Entry2（第二次出现的下标）。
 */
typedef struct VENC_WTAB_ERROR {
   uint32_t     Code;
   uint32_t     Entry;
   uint32_t     Entry2;
   uint32_t     Reg;
   uint32_t     Value;
   uint32_t     Kind;
   const char  *Field;
} VENC_WTAB_ERROR;

/* 初始化头：magic 'WKGR'、版本 1、单元 3、格式 Format、条目数 0、标志 0，并把
 * 整个结构清 0。Format 收 VENC_WTAB_FMT_H264E 与 VENC_WTAB_FMT_H265E 两种，其它
 * 取值由 venc_wtab_check 按头的格式号一步拒绝。 */
void
venc_wtab_init (VENC_WTAB_PRIV *Priv, uint16_t Format);

/*
 * 按单元初始化头：magic 'WKGR'、版本 1、单元号 Unit、格式 Format、条目数 0、标
 * 志 0，并把整个结构清 0。Unit 收 VENC_WTAB_UNIT_VEPU580 与
 * VENC_WTAB_UNIT_VEPU121，Format 收该单元的格式号；两者都由核对按头的一步拒绝，
 * 这里不判。Priv 为空时直接返回。
 */
void
venc_wtab_init_unit (VENC_WTAB_PRIV *Priv, uint16_t Unit, uint16_t Format);

/* 追加一条普通寄存器值（Flags 的 bit0 为 0）。表满时返回 COUNT，Err 给出
 * 字段名与条目数；Err 可省（NULL）。 */
uint32_t
venc_wtab_add (VENC_WTAB_PRIV *Priv, uint16_t Reg, uint32_t Value,
               VENC_WTAB_ERROR *Err);

/* 追加一条地址寄存器值（Flags 的 bit0 为 1）。表满时的返回值与 Err 同上。 */
uint32_t
venc_wtab_add_addr (VENC_WTAB_PRIV *Priv, uint16_t Reg, uint32_t Iova,
                    VENC_WTAB_ERROR *Err);

/* 把 Count 条条目按 Reg 升序排好；Reg 相同的条目保持先后。 */
void
venc_wtab_sort (VENC_WTAB_PRIV *Priv);

/*
 * 按内核的规则核对整份写表：头的五个字段、条目数（0 条拒绝）、对齐、可写区段、
 * 重复、标志位、地址表与地址范围、整表齐备（ResvStart / ResvSize 是本进程的预留
 * 区，ResvSize 为 0 表示没有预留区）。返回 VENC_WTAB_OK 或原因码，Err 可省。
 */
uint32_t
venc_wtab_check (const VENC_WTAB_PRIV *Priv, uint64_t ResvStart,
                 uint64_t ResvSize, VENC_WTAB_ERROR *Err);

/*
 * 按单元核对整份写表：Unit 是这条提交所在单元的单元号，头里的单元号必须等于
 * 它，之后的范围、格式、可写表、地址表与整表核对一律按它选（共享头的
 * RkgVidValidUnits）。判定次序与出参见 venc_wtab_check 的注释；单元 6 另有范围
 * 一步（RANGE）与四个控制寄存器的整表核对（FORMAT，字段名取共享头给出的
 * "entry.enc_format"、"entry.mb_size"、"entry.data_endian.test"、
 * "entry.int_ctrl"、"entry.rst_ctrl"）。返回 VENC_WTAB_OK 或原因码，Err 可省。
 */
uint32_t
venc_wtab_check_unit (const VENC_WTAB_PRIV *Priv, uint32_t Unit,
                      uint64_t ResvStart, uint64_t ResvSize,
                      VENC_WTAB_ERROR *Err);

/* 排好序再核对：出表前的最后一步。 */
uint32_t
venc_wtab_finish (VENC_WTAB_PRIV *Priv, uint64_t ResvStart,
                  uint64_t ResvSize, VENC_WTAB_ERROR *Err);

/* 排好序再按单元核对：出表前的最后一步，Unit 与 venc_wtab_check_unit 相同。 */
uint32_t
venc_wtab_finish_unit (VENC_WTAB_PRIV *Priv, uint32_t Unit,
                       uint64_t ResvStart, uint64_t ResvSize,
                       VENC_WTAB_ERROR *Err);

/*
 * 写表是否覆盖了每一个可写偏移。前提是 Priv 已按 Reg 升序、每条都在可写区段里；
 * 此时条目数等于该格式一张的 writable_count 就等于每个偏移各一条。区段表按头里的
 * 格式号选（H.264 与 HEVC 各一张）。返回 1 = 全覆盖；0 = 有缺，Missing 给出按偏移
 * 升序的第一个缺的偏移（Missing 可省）。
 *
 * 内核的整表齐备一步（核对次序的第 8 步）已经要求必需的偏移每条都在，venc_wtab_
 * finish 通过的写表一定是全覆盖；本函数是构造期与单测用的查询，跳过核对时用它报出
 * 缺的偏移。
 */
uint32_t
venc_wtab_complete (const VENC_WTAB_PRIV *Priv, uint32_t *Missing);

/*
 * 可写区段表（共享头的 RkgVidValidVepu580Writable）：区段按偏移升序、互不重叠，区内每个
 * 4 字节偏移都可写。
 * venc_wtab_segment 的下标越界时返回 0，不写 First / Last。
 * 下面四个不带格式号的仍指 H.264 一张（编码探针直接调它们，签名不能改）；带 _fmt 的
 * 一组按格式号选表：0x101 选 HEVC 一张（共享头的 RkgVidValidVepu580H265Writable，31 段
 * 1419 个偏移），其余选 H.264 一张，与内核可写回调的选法相同。 */
uint32_t
venc_wtab_segment_count (void);

uint32_t
venc_wtab_segment (uint32_t Index, uint16_t *First, uint16_t *Last);

/* Reg 是否落在某个可写区段里。返回 1 = 可写，0 = 不可写。 */
uint32_t
venc_wtab_writable (uint32_t Reg);

/* 可写区段覆盖的偏移总数（按 4 字节一条计）。 */
uint32_t
venc_wtab_writable_count (void);

/* 同上四个的按格式号版本：H.264 一张 29 段 1341 个偏移，HEVC 一张 31 段 1419 个。 */
uint32_t
venc_wtab_segment_count_fmt (uint16_t Format);

uint32_t
venc_wtab_segment_fmt (uint16_t Format, uint32_t Index,
                       uint16_t *First, uint16_t *Last);

uint32_t
venc_wtab_writable_fmt (uint16_t Format, uint32_t Reg);

uint32_t
venc_wtab_writable_count_fmt (uint16_t Format);

/* 地址表（共享头的 RkgVidValidVepu580Address 两段展开成 32 个偏移）：按偏移升序。
 * 两种格式共用这一张。venc_wtab_address 的下标越界时返回 0。 */
uint32_t
venc_wtab_address_count (void);

uint32_t
venc_wtab_address (uint32_t Index);

/* Reg 是否在地址表里。返回 1 = 在表里，0 = 不在。 */
uint32_t
venc_wtab_is_address (uint32_t Reg);

/* 原因码与种类码的短名；未知值返回 "?"。 */
const char *
venc_wtab_reason_name (uint32_t Code);

const char *
venc_wtab_kind_name (uint32_t Kind);

#endif /* VENC_WTAB_H */
