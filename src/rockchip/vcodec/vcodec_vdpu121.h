/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-LEGCY

/*
 * VDPU121 三种旧格式共用的公共段：原生布局与辅助缓冲的大小、表面表项、
 * 寄存器映像。
 *
 * 纯 C，只包含 C 标准头与本目录的头；不分配内存，不写日志，没有全局可写
 * 状态，可重入；出错时返回原因码。
 *
 * VDPU121 没有行距与色度地址寄存器，输出与参考按"行距 = 宏块宽 × 16、
 * 色度紧接亮度"的隐含布局读写；解码写进按表面号的私有原生缓冲，再由调用
 * 方拷进应用表面。本头只算这种缓冲的大小与偏移。
 *
 * 算式的依据在 rk3588gpu-win/docs/video/decode-regs/legacy/reference.md。
 */

#ifndef VCODEC_VDPU121_H
#define VCODEC_VDPU121_H

#include <stdint.h>

#include "vdpu121_regs.h"
#include "vcodec_wtab.h"

#define VCODEC_VDPU121_MAX_SURFACES 128u   /* 表面表的项数，与 VP9 的 128 项同 */
#define VCODEC_VDPU121_MIN_DIM      48u
#define VCODEC_VDPU121_MAX_WIDTH    1920u
#define VCODEC_VDPU121_MAX_HEIGHT   1088u

/* 布局的原因码。 */
#define VCODEC_VDPU121_OK        0u
#define VCODEC_VDPU121_REJ_SIZE  1u   /* 宽或高小于 48，或宽大于 1920，或高大于 1088 */
#define VCODEC_VDPU121_REJ_TOTAL 2u

/* 原生布局与辅助缓冲大小（字节）。 */
typedef struct VCODEC_VDPU121_LAYOUT {
   uint32_t MbWidth, MbHeight;   /* 宏块数（帧） */
   uint32_t Pitch;               /* MbWidth × 16 */
   uint32_t ChromaOffset;        /* Pitch × MbHeight × 16 */
   uint32_t FrameSize;           /* align(Pitch × MbHeight × 24, 4096) */
   uint32_t SegmapSize;          /* VP8：round_up(ceil(MbWidth × MbHeight / 4), 64) */
   uint32_t DirectMvSize;        /* MPEG-4：align(MbWidth × MbHeight × 16, 64) */
} VCODEC_VDPU121_LAYOUT;

/* Width、Height 是图像的像素宽与帧高；越界返回 VCODEC_VDPU121_REJ_SIZE，
 * 否则返回 VCODEC_VDPU121_OK 并填 L。L 可以为 NULL，此时只核尺寸；L 不为
 * NULL 时先清 0，越界时保持全 0。 */
uint32_t
vcodec_vdpu121_layout (uint32_t Width, uint32_t Height, VCODEC_VDPU121_LAYOUT *L);

/* 原因码的短名（OK、SIZE）；未知码返回 "?"。 */
const char *
vcodec_vdpu121_reason_name (uint32_t Code);

/* 表面表的一项：DXVA 表面号对应的原生缓冲。 */
typedef struct VCODEC_VDPU121_SURFACE {
   uint32_t Luma;      /* 原生缓冲的 32 位 GPU 地址；0 = 这个号没有原生缓冲 */
   uint8_t  VopType;   /* MPEG-4：最近一次解进这块的 vop_coding_type（0 I、1 P、2 B）；其它格式不用 */
   uint8_t  Pad[3];
} VCODEC_VDPU121_SURFACE;

/* 寄存器 n 在映像里的下标：n − 50。 */
#define VCODEC_VDPU121_IMG_INDEX(n) ((uint32_t)(n) - VDPU121_REG_FIRST)

/* 寄存器映像：R[VCODEC_VDPU121_IMG_INDEX(n)] 是寄存器 n（50～158）的值。 */
typedef struct VCODEC_VDPU121_IMG {
   uint32_t R[VDPU121_REG_COUNT];
} VCODEC_VDPU121_IMG;

/* 整块清 0 后写四个公共固定值（寄存器 54 的六个端序位、56 的突发长度 16、
 * 57 的时钟门控与超时使能，bit0 启动位写 0）、寄存器 53 的格式号与寄存器
 * 120 的宏块数；DecMode 是 VDPU121_DEC_MODE_*，不核对取值，只取低 4 位；
 * VP8 另写宏块数的高位；L 为 NULL 时寄存器 120 留 0；Img 为 NULL 时什么
 * 也不做。 */
void
vcodec_vdpu121_img_init (VCODEC_VDPU121_IMG *Img, uint32_t DecMode, const VCODEC_VDPU121_LAYOUT *L);

/* Z 字形扫描表（公共）：第 i 项是 Z 字形次序第 i 个系数在光栅（8x8 行优先）
 * 里的位置。MPEG-1/2 与 MPEG-4 的量化矩阵都按 Z 字形次序给出，写量化表辅助
 * 缓冲前用它换成硬件要的光栅次序；两种格式共用这一张。与 MPP m2vd_parser.c
 * 的 scanOrder[0]、主线 hantro_mpeg2.c 的 zigzag 同一张表。交替扫描不改表的
 * 次序：硬件按寄存器 120 的 alt_scan 位自己选扫描方向。 */
extern const uint8_t vcodec_vdpu121_zigzag[64];

/* 内核自管的两个寄存器：55（中断与状态，中断里读、清源时写）与 58（软复位，
 * 作业前由内核写）。写表里不出这两条。 */
#define VCODEC_VDPU121_REG_INTERRUPT   55u
#define VCODEC_VDPU121_REG_SOFT_RESET  58u

/*
 * 把映像发成写表：头按 Format 初始化，寄存器 50～158 跳过 55、58，按偏移升序
 * 逐个追加一条（偏移 = 寄存器号 × 4，与内核的写表编码一致）；值非 0 且该偏移
 * 在本格式的地址表里时标地址标志（地址表取自内核共享头，见 vcodec_wtab_is_addr），
 * 否则写普通值。未用到的寄存器写 0，因此每帧都是完整的一份，不依赖上一帧留下
 * 的值。最后排序并按共享头核对，返回 VCODEC_WTAB_OK 或核对层的原因码。
 *
 * Img 或 Priv 为空时返回 VCODEC_WTAB_REJ_MAGIC（前者没有可发的映像，后者没有
 * 写表），WErr 给出空的参数名；WErr 可省（NULL）。ResvStart、ResvSize 是本进程
 * 的预留区，ResvSize 为 0 表示没有预留区。
 */
uint32_t
vcodec_vdpu121_emit (const VCODEC_VDPU121_IMG *Img, uint16_t Format,
                     RKG_VID_SUB_PRIV *Priv, uint64_t ResvStart,
                     uint64_t ResvSize, VCODEC_WTAB_ERROR *WErr);

#endif /* VCODEC_VDPU121_H */
