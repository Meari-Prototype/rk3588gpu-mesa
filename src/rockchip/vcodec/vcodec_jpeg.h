/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-JPEG

/*
 * rkjpegd（RK3588 的独立 JPEG 解码器）的寄存器写表：基线 JPEG。
 *
 * 输入是 SDK dxva.h 的 DXVA_PicParams_MJPEG、DXVA_QMatrix_MJPEG（可缺）、
 * DXVA_HuffmanTable_MJPEG（可缺）与码流；输出是 RKG_VID_SUB_PRIV 写表（单元 5、
 * 格式 0x300）与调用方给出的 1,280 字节表缓冲。DXVA 不给采样因子与各分量的
 * 霍夫曼表号（Td/Ta），库从码流的 SOS 段读 Td/Ta，能从 SOI 逐段走到 SOS 时另读
 * SOF 核对采样因子；采样格式由解码 profile 定（Sampling）。
 *
 * 纯 C，只包含 C 标准头、<windows.h>、<dxva.h>、rk3588gpu_wddm.h 与本目录的头；
 * 不分配内存，不写日志，没有全局可写状态，没有跨帧状态。出错时返回原因码，
 * 出错结构给出字段名与取值，由调用方写拒绝原因。rkjpegd 与 VDPU121 不共用任何
 * 寄存器写法，本头不包含 vcodec_vdpu121.h。
 *
 * 算式与表缓冲布局的依据在 rk3588gpu-win/docs/video/decode-regs/jpeg/reference.md。
 */

#ifndef VCODEC_JPEG_H
#define VCODEC_JPEG_H

#include <stdint.h>
#include <windows.h>
#include <dxva.h>

#include "rk3588gpu_wddm.h"

/* 采样格式，由 D3D11 解码 profile 定（MJPEG_VLD_420/422/444 与 JPEG 的同名三个）。 */
#define VCODEC_JPEG_SAMP_420 0u
#define VCODEC_JPEG_SAMP_422 1u
#define VCODEC_JPEG_SAMP_444 2u

/* 解码输出格式，取 DXGI_FORMAT 的值：103 = DXGI_FORMAT_NV12，107 = DXGI_FORMAT_YUY2。 */
#define VCODEC_JPEG_OUT_NV12 103u
#define VCODEC_JPEG_OUT_YUY2 107u

/* 表缓冲的字节数：量化区在偏移 0，min code 区在 384，值区在 704。 */
#define VCODEC_JPEG_TABLE_SIZE 1280u

/* 宽与高的界（像素）：下限取一个 MCU 的上界 16，上限是 rkjpegd 支持的 4096。 */
#define VCODEC_JPEG_MIN_DIM 16u
#define VCODEC_JPEG_MAX_DIM 4096u

/* 原因码。 */
#define VCODEC_JPEG_OK               0u
#define VCODEC_JPEG_REJ_POINTER      1u   /* 入参或其中必需的指针为空 */
#define VCODEC_JPEG_REJ_COMPONENTS   2u   /* numComponents 不是 1 或 3 */
#define VCODEC_JPEG_REJ_BIT_DEPTH    3u   /* bitDepth 不是 8 */
#define VCODEC_JPEG_REJ_SIZE         4u   /* 宽或高不在 16～4096 */
#define VCODEC_JPEG_REJ_SAMPLING     5u   /* Sampling 不是 VCODEC_JPEG_SAMP_* */
#define VCODEC_JPEG_REJ_OUTPUT       6u   /* 输出格式、地址、行距或色度偏移不合要求 */
#define VCODEC_JPEG_REJ_MULTI_SCAN   7u   /* scanSize[1..3] 有非 0：多扫描 */
#define VCODEC_JPEG_REJ_ALIGN        8u   /* 码流或表缓冲的 GPU 地址未按要求对齐 */
#define VCODEC_JPEG_REJ_SCAN         9u   /* scanOffset[0] 处读不出完整的 SOS 段 */
#define VCODEC_JPEG_REJ_SOS_PARAM    10u  /* SOS 的分量数、分量号、Ss/Se/Ah/Al 或表号不支持 */
#define VCODEC_JPEG_REJ_SOF          11u  /* 码流里的 SOF 不是基线 8 位，或分量数、采样因子与输入不符 */
#define VCODEC_JPEG_REJ_QTABLE       12u  /* 量化表选择子越界，或选中的量化表全为 0 */
#define VCODEC_JPEG_REJ_HUFFMAN      13u  /* 选中的霍夫曼表 BITS 全为 0 或码字数越界 */
#define VCODEC_JPEG_REJ_STREAM_TAIL  14u  /* 码流缺 EOI 且补不进去 */
#define VCODEC_JPEG_REJ_WTAB         15u  /* 写表的本地核对不通过 */
#define VCODEC_JPEG_REJ_TOTAL        16u

/*
 * SOS 段（T.81 B.2.3）解出的内容。Ls 是段长（不含 FF DA 两字节），Ns 是本扫描的
 * 分量数；Cs[j]、TdTa[j] 是第 j 个分量的分量号与 Td << 4 | Ta（DC、AC 霍夫曼
 * 表号）；Ss、Se、AhAl 是谱选择与逐次逼近参数，基线为 0、63、0。EntropyOffset
 * 是熵编码段在码流缓冲里的起点（SOS 标记位置 + 2 + Ls）。
 */
typedef struct VCODEC_JPEG_SOS {
   uint32_t Ls;
   uint8_t  Ns;
   uint8_t  Cs[4];
   uint8_t  TdTa[4];
   uint8_t  Ss;
   uint8_t  Se;
   uint8_t  AhAl;
   uint32_t EntropyOffset;
} VCODEC_JPEG_SOS;

/*
 * SOF 段（T.81 B.2.2）解出的内容。Marker 是标记的第二字节（基线为 0xC0），
 * Precision 是样本精度 P，Nf 是帧的分量数；C、H、V 是前 4 个分量的分量号与
 * 水平、垂直采样因子。
 */
typedef struct VCODEC_JPEG_SOF {
   uint8_t Marker;
   uint8_t Precision;
   uint8_t Nf;
   uint8_t C[4];
   uint8_t H[4];
   uint8_t V[4];
} VCODEC_JPEG_SOF;

/*
 * 入口的输入。
 *
 * Pp 是图像参数，不能为空。Qm 为 NULL 时量化表用 T.81 表 K.1、K.2；Huff 为 NULL
 * 时霍夫曼表用表 K.3～K.6（DXVA 说明页：主机不给这两个结构时，加速器用附录 K
 * 的缺省表）。Sampling 由解码 profile 定（VCODEC_JPEG_SAMP_*）。
 *
 * StreamGpu、StreamCpu 是码流缓冲的 32 位 GPU 地址与 CPU 指针，GPU 地址 16 字节
 * 对齐；StreamLength 是码流的字节数，StreamCapacity 是缓冲的容量。码流缺 EOI 时
 * 库在 StreamCpu 的余量里补 FF D9 并清 0 到 16 字节对齐，因此 StreamCpu 可写。
 *
 * TableGpu、TableCpu 是本帧的 1,280 字节表缓冲，GPU 地址 64 字节对齐，库每帧写满。
 *
 * OutputGpu 是输出亮度（YUY2 时为唯一平面）的 32 位地址，64 字节对齐；
 * OutputPitch 是行距（字节，16 的倍数）；OutputChromaOffset 是 NV12 色度平面相对
 * 亮度的字节偏移，YUY2 时为 0；OutputFormat 是 VCODEC_JPEG_OUT_*。
 *
 * ResvStart、ResvSize 是本进程的预留区，只用于写表的本地核对。
 */
typedef struct VCODEC_JPEG_BUILD_IN {
   const DXVA_PicParams_MJPEG    *Pp;
   const DXVA_QMatrix_MJPEG      *Qm;
   const DXVA_HuffmanTable_MJPEG *Huff;
   uint32_t                       Sampling;
   uint32_t                       StreamGpu;
   uint8_t                       *StreamCpu;
   uint32_t                       StreamLength;
   uint32_t                       StreamCapacity;
   uint32_t                       TableGpu;
   uint8_t                       *TableCpu;
   uint32_t                       OutputGpu;
   uint32_t                       OutputPitch;
   uint32_t                       OutputChromaOffset;
   uint32_t                       OutputFormat;
   uint64_t                       ResvStart;
   uint64_t                       ResvSize;
} VCODEC_JPEG_BUILD_IN;

/*
 * 入口的出参。Gray 为 1 表示单分量（4:0:0）图，硬件只写亮度，调用方把 NV12 的
 * 色度填成 0x80；EntropyOffset 是熵编码段在码流缓冲里的起点；EoiAppended 为 1
 * 表示码流缺 EOI，库已在余量里补了 FF D9。
 */
typedef struct VCODEC_JPEG_BUILD_OUT {
   uint32_t Gray;
   uint32_t EntropyOffset;
   uint32_t EoiAppended;
} VCODEC_JPEG_BUILD_OUT;

/*
 * 出错结果。Code 是原因码，Field 是出错的字段名，Value 是它的取值。Reg 与 SubCode
 * 只在 Code 为 VCODEC_JPEG_REJ_WTAB 时有效：Reg 是出错条目的寄存器偏移，SubCode
 * 是写表核对层的原因码（vcodec_wtab.h 的 VCODEC_WTAB_REJ_*）；其它原因码不写这两项。
 * 与 AV1、H.264、HEVC、VP9 出错结构的同名成员约定相同。
 */
typedef struct VCODEC_JPEG_ERROR {
   uint32_t    Code;
   const char *Field;
   uint32_t    Value;
   uint32_t    Reg;
   uint32_t    SubCode;
} VCODEC_JPEG_ERROR;

/*
 * 把 Z 字形次序的量化表换成光栅次序：Raster[zigzag[i]] = Zz[i]（T.81 图 A.6）。
 * DXVA 的量化表按 DQT 原样的 Z 字形次序给出，硬件按光栅次序读。
 */
void
vcodec_jpeg_qtbl_raster (const uint16_t Zz[64], uint16_t Raster[64]);

/*
 * 由霍夫曼表的 BITS（码长 1～16 的码字个数）算硬件要的派生表：MinCode[j] 是码长
 * j + 1 的第一个码字，Acc[j] 是码长不超过 j + 1 的码字累计个数；MinCode[0] 改写为
 * 码长 16 的最后一个码字（码长 1 的第一个码字总是 0，硬件不用这一格）。所有码字
 * 按 16 位计算。
 */
void
vcodec_jpeg_huff_derive (const uint8_t Bits[16], uint16_t MinCode[16], uint8_t Acc[16]);

/* 原因码的短名（OK、POINTER、COMPONENTS 等，即原因码名去掉前缀）；未知码返回 "?"。 */
const char *
vcodec_jpeg_reason_name (uint32_t Code);

/*
 * 读 Buf 偏移 Off 处的 SOS 段。成功时填 Sos、返回 VCODEC_JPEG_OK；读不出完整的
 * SOS 段时返回 VCODEC_JPEG_REJ_SCAN 并填 Err。
 */
uint32_t
vcodec_jpeg_sos_parse (const uint8_t *Buf, uint32_t Length, uint32_t Off,
                       VCODEC_JPEG_SOS *Sos, VCODEC_JPEG_ERROR *Err);

/*
 * 从 SOI 起按段长逐段走到 ScanOffset，记下最后一个 SOF。返回 1 表示找到 SOF 并
 * 填 Sof；返回 0 表示没有可核的 SOF（缓冲不从 SOI 起、段长对不上 ScanOffset、
 * 或其间没有 SOF）。
 */
uint32_t
vcodec_jpeg_sof_walk (const uint8_t *Buf, uint32_t ScanOffset, VCODEC_JPEG_SOF *Sof);

/*
 * 定码流的数据末尾：从末尾往前找最后一个 FF D9（不早于熵编码段起点 Entropy）；
 * 找不到时在 AppendAt 处补 FF D9 并清 0 到 16 字节对齐。DataEnd 是数据末尾，
 * Appended 为 1 表示补了 EOI。补不进去时返回 VCODEC_JPEG_REJ_STREAM_TAIL 并填 Err。
 */
uint32_t
vcodec_jpeg_tail (uint8_t *Buf, uint32_t Length, uint32_t Capacity, uint32_t Entropy,
                  uint32_t AppendAt, uint32_t *DataEnd, uint32_t *Appended,
                  VCODEC_JPEG_ERROR *Err);

/*
 * 写 1,280 字节表缓冲：量化区、min code 区与值区，按帧的分量次序各写一组。Qm、
 * Huff 为 NULL 时用表 K.1～K.6。输入假定已核对过。
 */
void
vcodec_jpeg_tbl_write (const DXVA_PicParams_MJPEG *Pp, const DXVA_QMatrix_MJPEG *Qm,
                       const DXVA_HuffmanTable_MJPEG *Huff, const VCODEC_JPEG_SOS *Sos,
                       uint8_t Out[1280]);

/*
 * 算寄存器 1～17：Regs[i] 是寄存器 i + 1（偏移 0x004 + 4i）。DataEnd 是码流的
 * 数据末尾。输入假定已核对过；寄存器 1 的启动位写 0，由内核最后写。
 */
void
vcodec_jpeg_regs (const VCODEC_JPEG_BUILD_IN *In, const VCODEC_JPEG_SOS *Sos,
                  uint32_t DataEnd, uint32_t Regs[17]);

/*
 * 每帧一次的入口：核对输入与码流，定码流尾，写表缓冲，算 17 个寄存器，发出单元 5、
 * 格式 0x300 的写表。返回 VCODEC_JPEG_OK 或原因码；返回原因码时调用方不提交。
 */
uint32_t
vcodec_jpeg_build (const VCODEC_JPEG_BUILD_IN *In, RKG_VID_SUB_PRIV *Priv,
                   VCODEC_JPEG_BUILD_OUT *Out, VCODEC_JPEG_ERROR *Err);

#endif /* VCODEC_JPEG_H */
