/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264、VID-ENC-HEVC

/*
 * ROI 配置块：编码核按每 16×16 块一个值读的 QP 调整表。
 *
 * 硬件从两块缓冲读 ROI 配置。基础块给每个编码单元一组标志（是否按 QP 调整、是否
 * 强制分裂等），QP 块给每个编码单元一个 16 位的调整项。两种标准的排布不同：
 *
 * - H.264 按宏块排。基础项每宏块 8 字节，QP 项每宏块 2 字节；宏块列数与行数各
 *   向上取整到 4，下标是 y × 行距 + x，图以外的列与行留 0。
 * - HEVC 按 CTU 排。每 CTU 基础项 64 字节、QP 项 192 字节；CTU 内的 cu8、cu16、
 *   cu32、cu64 按 z 序排，QP 项按 QpStride（192 字节/CTU）连续排；QpBytes 按每
 *   CTU 256 字节计总量，多出的 64 字节/CTU 不写。
 *
 * 入参是一张与编码标准无关的图：每 16×16 块一个 int8_t。相对模式是加在帧 QP
 * （或码率控制给出的 QP）上的调整量，取值 -51～51；绝对模式是该块的最终 QP，
 * 取值 0～51。格式只在本模块写一次，D3D12 与 Vulkan 一侧只负责核对、分配与调用。
 *
 * 库不分配内存、不写日志、没有全局可写状态；入参超出范围时返回原因码，出参给出
 * 字段名与取值，由调用方写拒绝原因。
 */

#ifndef VENC_ROI_H
#define VENC_ROI_H

#include <stdint.h>

/* 编码标准。两个取值与硬件的语法号无关，只用于选择排布。 */
#define VENC_ROI_CODEC_H264        0u
#define VENC_ROI_CODEC_HEVC        1u

/* 原因码。 */
#define VENC_ROI_OK                0u
#define VENC_ROI_REJ_POINTER       1u   /* 必需指针为空 */
#define VENC_ROI_REJ_CODEC         2u   /* 编码标准不是 H.264 或 HEVC */
#define VENC_ROI_REJ_WIDTH_MIN     3u   /* 宽小于 64 */
#define VENC_ROI_REJ_WIDTH_MAX     4u   /* 宽大于 4096 */
#define VENC_ROI_REJ_HEIGHT_MIN    5u   /* 高小于 64 */
#define VENC_ROI_REJ_HEIGHT_MAX    6u   /* 高大于 2304 */
#define VENC_ROI_REJ_WIDTH_ODD     7u   /* 宽不是偶数 */
#define VENC_ROI_REJ_HEIGHT_ODD    8u   /* 高不是偶数 */
#define VENC_ROI_REJ_COUNT         9u   /* 项数不等于图块的列数乘行数 */
#define VENC_ROI_REJ_BASE_CAP      10u  /* 基础块的容量不足 */
#define VENC_ROI_REJ_QP_CAP        11u  /* QP 块的容量不足 */
#define VENC_ROI_REJ_ADJUST        12u  /* 某个图块的取值超出范围 */
#define VENC_ROI_REJ_TOTAL         13u

/* 尺寸的上下限与图像范围的检查与编码库的布局函数相同：最小 64×64，最大
 * 4096×2304，宽、高都取偶数。 */
#define VENC_ROI_MIN_DIM           64u
#define VENC_ROI_MAX_WIDTH         4096u
#define VENC_ROI_MAX_HEIGHT        2304u

/* 一块图的边长（像素）与两种模式的取值范围。 */
#define VENC_ROI_BLOCK_PIXELS      16u
#define VENC_ROI_RELATIVE_MIN      (-51)
#define VENC_ROI_RELATIVE_MAX      51
#define VENC_ROI_ABSOLUTE_MIN      0
#define VENC_ROI_ABSOLUTE_MAX      51

/*
 * 一份 ROI 配置的大小。MapW、MapH 是 16×16 图块的列数与行数；BaseBytes、QpBytes
 * 是两块缓冲各需的字节数；QpStride 是 QP 块的定位步长：H.264 是宏块行的字节数，
 * HEVC 是每 CTU 的字节数。
 */
typedef struct VENC_ROI_SIZE {
   uint32_t     MapW;
   uint32_t     MapH;
   uint32_t     BaseBytes;
   uint32_t     QpBytes;
   uint32_t     QpStride;
} VENC_ROI_SIZE;

/*
 * 一份 ROI 配置的地址与八个区的 QP 上下限，写表时按它写 ROI 段。BaseAddr、QpAddr
 * 是 venc_roi_build 写出的基础块与 QP 块的 GPU 地址，4 GiB 以下、8 字节对齐：地址
 * 寄存器的最低三位与码流写指针同样不可用；AreaQpMin、AreaQpMax 是八个区允许的 QP
 * 范围，0～51，下限不大于上限。两个上下限只在固定 QP 时起作用（常数 QP 与绝对 QP
 * 图）：每个块的 QP 由帧 QP 加配置块的调整量得出，区的上下限把它夹回范围内，因此
 * 要给足图示的取值范围，否则调整量被夹回帧 QP。
 */
typedef struct VENC_ROI {
   uint32_t     BaseAddr;
   uint32_t     QpAddr;
   uint32_t     AreaQpMin;
   uint32_t     AreaQpMax;
} VENC_ROI;

/* 出参里的原因：Code 与返回值相同；Field 是字段名（"codec"、"width"、"height"、
 * "map"、"count"、"base"、"qp"），Value 是该字段的取值；Index 是越界图块的下标
 * （y × MapW + x），只有 VENC_ROI_REJ_ADJUST 时非 0。 */
typedef struct VENC_ROI_ERROR {
   uint32_t     Code;
   const char  *Field;
   int32_t      Value;
   uint32_t     Index;
} VENC_ROI_ERROR;

/*
 * 算一份 ROI 配置的大小。Codec 是 VENC_ROI_CODEC_*；Width、Height 是编码的像素
 * 尺寸（64～4096 × 64～2304，都是偶数）。返回 VENC_ROI_OK 或原因码；Out 可省
 * （NULL）时只做入参检查，Err 可省（NULL）时不写出参。
 */
uint32_t
venc_roi_size (uint32_t Codec, uint32_t Width, uint32_t Height,
               VENC_ROI_SIZE *Out, VENC_ROI_ERROR *Err);

/*
 * 按图生成两块配置块。Map 是 MapW × MapH 个 int8_t，按行存（下标 y × MapW + x）；
 * MapCount 必须是 MapW × MapH；Absolute 不为 0 时取绝对值模式，否则取相对模式。
 * Base、Qp 是调用方分配的两块缓冲，BaseCap、QpCap 是它们的容量，两块都先清零，
 * 再按图写。返回 VENC_ROI_OK 或原因码；Err 可省（NULL）时不写出参。
 */
uint32_t
venc_roi_build (uint32_t Codec, uint32_t Width, uint32_t Height,
                const int8_t *Map, uint32_t MapCount, uint32_t Absolute,
                void *Base, uint32_t BaseCap, void *Qp, uint32_t QpCap,
                VENC_ROI_ERROR *Err);

/* 原因码的短名（WIDTH_MIN、COUNT 等）；未知码返回 "?"。 */
const char *
venc_roi_reason_name (uint32_t Code);

#endif /* VENC_ROI_H */
