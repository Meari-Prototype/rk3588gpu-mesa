/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-VP9

/*
 * VP9 解码寄存器库的接口：纯 C，只包含 C 标准头、<windows.h>、<dxva.h> 与
 * rk3588gpu_wddm.h；不分配内存，不写日志，没有全局可写状态，可重入。出错时
 * 返回原因码，出参给出字段名与取值。
 *
 * 本头现有缓冲布局、概率表、压缩头、差分表、跨帧状态与写表入口几组。逐项
 * 算式的依据见 rk3588gpu-win/docs/video/decode-regs/vp9/reference.md，跨帧状态的规则见同
 * 目录 design.md 的"状态"一节。
 */

#ifndef VCODEC_VP9_H
#define VCODEC_VP9_H

#include <stdint.h>

#include <windows.h>
#include <dxva.h>

#include "rk3588gpu_wddm.h"
#include "vcodec_layout.h"

/* 位深：profile 0 为 8 位，profile 2 为 10 位；10 位是 RK 紧凑 10 位（每
 * 4 像素 5 字节），不是 P010。 */
#define VCODEC_VP9_BIT_DEPTH_8       8u
#define VCODEC_VP9_BIT_DEPTH_10      10u

/* 尺寸界：宽、高各不小于 64，宽不超过 8192、高不超过 4352（VP9 的 8K）。 */
#define VCODEC_VP9_MIN_DIM           64u
#define VCODEC_VP9_MAX_WIDTH         8192u
#define VCODEC_VP9_MAX_HEIGHT        4352u

/*
 * 概率内存的定长部分（字节）。缺省表与四个帧上下文各占一格，每格
 * VCODEC_VP9_PROB_SLOT_SIZE（4864 字节的表按 4 KiB 取整）；上下文块的前五格
 * 是缺省表（偏移 0）与依次在后的四个帧上下文。五格之后是一块全 0 段图区，
 * 大小按尺寸上限 8192×4352 的段图（每个 64×64 超块 32 字节，按 4 KiB 取整）
 * 算：与过去独立的帧（帧内帧、容错帧）与宽高变化的帧上，上一帧段图的读地址
 * reg168 指向这里，硬件读到的上一帧段号全为 0。硬件的写地址（reg160、
 * reg167、reg169、reg172）都不指向这一区，它由 vcodec_vp9_ctx_init 清 0 后
 * 保持为 0。每帧一块：差分表在偏移 0，计数区在 VCODEC_VP9_COUNT_OFFSET 起，
 * 由硬件写，CPU 不读。
 */
#define VCODEC_VP9_PROB_SLOT_SIZE    8192u
#define VCODEC_VP9_CTX_OFFSET(ctx)   (VCODEC_VP9_PROB_SLOT_SIZE * ((uint32_t)(ctx) + 1u))
#define VCODEC_VP9_ZERO_SEGMAP_OFFSET (VCODEC_VP9_PROB_SLOT_SIZE * 5u)  /* 40960 */
#define VCODEC_VP9_ZERO_SEGMAP_SIZE  /* 278528 */                              \
   (((VCODEC_VP9_MAX_WIDTH / 64u) * (VCODEC_VP9_MAX_HEIGHT / 64u) * 32u +    \
     4095u) / 4096u * 4096u)
#define VCODEC_VP9_CTX_SIZE          /* 319488 */                              \
   (VCODEC_VP9_ZERO_SEGMAP_OFFSET + VCODEC_VP9_ZERO_SEGMAP_SIZE)
#define VCODEC_VP9_DELTA_SIZE        8192u
#define VCODEC_VP9_COUNT_OFFSET      8192u
#define VCODEC_VP9_COUNT_SIZE        16384u
#define VCODEC_VP9_PERFRAME_SIZE     (VCODEC_VP9_DELTA_SIZE + VCODEC_VP9_COUNT_SIZE)  /* 24576 */

/* 段图两块轮换，每块是每个 64×64 超块 32 字节再按 4 KiB 向上取整。 */
#define VCODEC_VP9_SEGMAP_COUNT      2u

/*
 * 缺省表（vcodec_vp9_ctx.c 写，4864 字节）内各段的字节偏移。表以 128 位
 * （16 字节）为一行，各段的起点都在行界上，段长写在注释里；两段之间行内
 * 的空隙与表尾写 0。段的次序与行长取自 MPP 缺省表写函数的排布（语义对照，
 * 实现自写），偏移的推导与整表 CRC32 见
 * rk3588gpu-win/docs/video/decode-regs/vp9/reference.md 第 4 节。
 */
#define VCODEC_VP9_DEF_PROB_SIZE        4864u /* 整表长度（304 行） */
#define VCODEC_VP9_DEF_PART_OFFSET      0u    /* 分割概率 16×3，8×8 行在前 */
#define VCODEC_VP9_DEF_SEG_PRED_OFFSET  48u   /* 段预测概率槽 3 字节，写 0 */
#define VCODEC_VP9_DEF_SEG_TREE_OFFSET  51u   /* 段树概率槽 7 字节，写 0 */
#define VCODEC_VP9_DEF_SKIP_OFFSET      58u   /* skip 概率 3 字节 */
#define VCODEC_VP9_DEF_TX32_OFFSET      61u   /* 32×32 变换概率 2×3 */
#define VCODEC_VP9_DEF_TX16_OFFSET      67u   /* 16×16 变换概率 2×2 */
#define VCODEC_VP9_DEF_TX8_OFFSET       71u   /* 8×8 变换概率 2×1 */
#define VCODEC_VP9_DEF_INTRA_INTER_OFFSET 73u /* 帧内/帧间概率 4 字节 */
#define VCODEC_VP9_DEF_YMODE_OFFSET     80u   /* y 模式概率 4×9 */
#define VCODEC_VP9_DEF_COMP_INTER_OFFSET 116u /* 复合运动概率 5 字节 */
#define VCODEC_VP9_DEF_COMP_REF_OFFSET  121u  /* 复合参考概率 5 字节 */
#define VCODEC_VP9_DEF_SINGLE_REF_OFFSET 126u /* 单参考概率 5×2 */
#define VCODEC_VP9_DEF_INTER_MODE_OFFSET 136u /* 帧间模式概率 7×3 */
#define VCODEC_VP9_DEF_INTERP_OFFSET    157u  /* 插值滤波概率 4×2 */
#define VCODEC_VP9_DEF_COEF_OFFSET      176u  /* 系数帧内八块的起点 */
#define VCODEC_VP9_DEF_COEF_INTER_OFFSET 1200u /* 系数帧间八块的起点 */
#define VCODEC_VP9_DEF_COEF_BLOCK_DATA  108u  /* 一块系数的数据（6 频带×6 上下文×3 节点） */
#define VCODEC_VP9_DEF_COEF_CHUNK_DATA  27u   /* 一段系数的数据字节数（27 字节一段） */
#define VCODEC_VP9_DEF_COEF_CHUNK_SIZE  32u   /* 一段系数占两行（27 加补齐 5） */
#define VCODEC_VP9_DEF_COEF_BLOCK_SIZE  (VCODEC_VP9_DEF_COEF_CHUNK_SIZE * 4u) /* 128 */
#define VCODEC_VP9_DEF_UVMODE_OFFSET    2224u /* uv 模式概率十行，每三行一段 */
#define VCODEC_VP9_DEF_UVMODE_GROUP_SIZE 32u  /* 三行一段（27 字节加补齐 5） */
#define VCODEC_VP9_DEF_UVMODE_LAST_OFFSET 2320u /* 第 9 行（tm）单独一段 */
#define VCODEC_VP9_DEF_MV_OFFSET        2352u /* 运动矢量段 69 字节（联合加两分量） */
#define VCODEC_VP9_DEF_WRITTEN_SIZE     2448u /* 最后一段数据的结束偏移，其后全 0 */

/* 上下文块初始化（vcodec_vp9_ctx.c）的原因码。 */
#define VCODEC_VP9_CTX_OK          0u
#define VCODEC_VP9_CTX_REJ_POINTER 1u  /* Cpu 为空 */
#define VCODEC_VP9_CTX_REJ_SIZE    2u  /* Size 小于上下文块总长 VCODEC_VP9_CTX_SIZE */
#define VCODEC_VP9_CTX_REJ_TOTAL   3u

/* 布局的原因码：与本层其它原因码一样是本层的参数检查，与内核无关。 */
#define VCODEC_VP9_LAYOUT_OK              0u
#define VCODEC_VP9_LAYOUT_REJ_SIZE_MIN    1u  /* 宽或高小于 64 */
#define VCODEC_VP9_LAYOUT_REJ_SIZE_MAX    2u  /* 宽超过 8192 或高超过 4352 */
#define VCODEC_VP9_LAYOUT_REJ_BIT_DEPTH   3u  /* 位深不是 8 或 10 */
#define VCODEC_VP9_LAYOUT_REJ_STRIDE      4u  /* 行距不是 16 的倍数，或行距 / 16 超过 0xFFFF */
#define VCODEC_VP9_LAYOUT_REJ_STRIDE_SMALL 5u /* 行距小于 align(字节宽, 64) */
#define VCODEC_VP9_LAYOUT_REJ_HEIGHT_ALIGN 6u /* 对齐高度不是 64 的倍数，或亮度平面 / 16 不小于 2^28 */
#define VCODEC_VP9_LAYOUT_REJ_HEIGHT_SMALL 7u /* 对齐高度小于 align(高, 64) */
#define VCODEC_VP9_LAYOUT_REJ_TOTAL       8u

/*
 * VP9 的一整份布局。行距与对齐高度是调用方给的（来自表面或纹理自己的
 * 布局），本函数核对后随出参带回；其余各块是按尺寸算出的大小，调用方按
 * 这些数分配。行距与亮度平面大小的寄存器值以 16 字节为单位。
 */
typedef struct VCODEC_VP9_LAYOUT {
   uint32_t     ByteWidth;       /* 亮度一行的字节数（10 位为 ceil(宽 × 10 / 8)） */
   uint32_t     Stride;          /* 行距（字节），16 的倍数且不小于 align(字节宽, 64) */
   uint32_t     StrideUnits;     /* 行距 / 16，写 reg018、reg019 */
   uint32_t     HeightAligned;   /* 按 64 行对齐后的高度 */
   uint64_t     YSize;           /* 亮度平面大小（字节）= 行距 × 对齐高度 */
   uint32_t     YSizeUnits;      /* 亮度平面大小 / 16，写 reg020 */
   uint64_t     ChromaOffset;    /* 色度起点 = 亮度平面大小 */
   uint64_t     ChromaSize;      /* 色度平面大小（字节），4:2:0 为亮度的一半 */
   uint64_t     SurfaceSize;     /* 整个表面（亮度加色度） */
   uint64_t     ColmvSize;       /* 每帧一块 */
   uint32_t     CtxSize;         /* 上下文块：缺省表加四个帧上下文 */
   uint32_t     SegMapBlockSize; /* 一块段图按 4 KiB 对齐后的大小 */
   uint32_t     SegMapSize;      /* 段图块：两块的大小 */
   uint32_t     PerFrameSize;    /* 每帧块：差分表加计数区 */
   VCODEC_LAYOUT_RCB_ENTRY Rcb[VCODEC_RCB_COUNT];
   uint64_t     RcbSize;         /* 整块行缓冲的大小 */
   uint64_t     StreamSize;      /* 码流长度按 16 字节对齐再加 0x80 */
} VCODEC_VP9_LAYOUT;

/*
 * 算一份 VP9 布局。Width、Height 是图像的像素尺寸；BitDepth 是 8 或 10；
 * Stride 是调用方给的行距（字节）；HeightAligned 是调用方给的按 64 行对齐
 * 后的高度；StreamLength 是这一帧码流的字节数。返回 VCODEC_VP9_LAYOUT_OK
 * 或原因码，Err 可省（NULL）；Out 可省（NULL），省时只做参数核对。
 */
uint32_t
vcodec_vp9_layout (uint32_t Width, uint32_t Height, uint32_t BitDepth,
                   uint32_t Stride, uint32_t HeightAligned,
                   uint32_t StreamLength, VCODEC_VP9_LAYOUT *Out,
                   VCODEC_LAYOUT_ERROR *Err);

/* 布局原因码的短名（SIZE_MIN、STRIDE_SMALL 等）；未知码返回 "?"。 */
const char *
vcodec_vp9_layout_reason_name (uint32_t Code);

/*
 * 缺省概率表与关键帧三张表（vcodec_vp9_probs.c）：值逐字节取自 libvpx
 * （BSD-3，标签 v1.17.0）的 vp9_entropy.c、vp9_entropymode.c 与
 * vp9_entropymv.c；导入的版权与许可见 vcodec_vp9_probs.c 的文件头，逐表
 * 的来源与核对结论见 rk3588gpu-win/docs/video/decode-regs/vp9/reference.md。
 */

/* 运动矢量一个分量的概率：符号、类别树、类别 0、高位逐位、小数位与两个
 * 高精度位。 */
typedef struct VCODEC_VP9_MV_COMPONENT {
   uint8_t Sign;            /* 符号 */
   uint8_t Classes[10];     /* 类别树 */
   uint8_t Class0;          /* 类别 0 */
   uint8_t Bits[10];        /* 高位逐位 */
   uint8_t Class0Fp[2][3];  /* 类别 0 的小数位 */
   uint8_t Fp[3];           /* 小数位 */
   uint8_t Class0Hp;        /* 类别 0 的高精度位 */
   uint8_t Hp;              /* 高精度位 */
} VCODEC_VP9_MV_COMPONENT;

/* 运动矢量的整份缺省概率：联合树加垂直、水平两个分量。 */
typedef struct VCODEC_VP9_MV_PROBS {
   uint8_t Joint[3];                /* 联合树（零、只有水平、只有垂直、都有） */
   VCODEC_VP9_MV_COMPONENT Comp[2]; /* 垂直分量、水平分量 */
} VCODEC_VP9_MV_PROBS;

/* 系数缺省表，变换 4×4、8×8、16×16、32×32 各一张：平面（亮度、色度）×
 * 参考（帧内、帧间）× 频带 × 上下文，各 3 个系数概率；第 0 频带在码流里
 * 只有 3 个上下文，第 3～5 个上下文补 0。 */
extern const uint8_t vcodec_vp9_coef_probs_4x4[2][2][6][6][3];
extern const uint8_t vcodec_vp9_coef_probs_8x8[2][2][6][6][3];
extern const uint8_t vcodec_vp9_coef_probs_16x16[2][2][6][6][3];
extern const uint8_t vcodec_vp9_coef_probs_32x32[2][2][6][6][3];

/* 关键帧三张表：帧内帧写差分表时随固定段整表写入。 */
extern const uint8_t vcodec_vp9_kf_y_mode_probs[10][10][9];
extern const uint8_t vcodec_vp9_kf_uv_mode_probs[10][9];
extern const uint8_t vcodec_vp9_kf_partition_probs[16][3];

/* 模式与变换的缺省表；次序与 libvpx 的原表相同（uv_mode 的行按 y 模式
 * dc、v、h、d45、d135、d117、d153、d207、d63、tm，partition 按 8×8→4×4
 * 在前）。段概率没有缺省表：它是逐帧值，标准 DXVA 的
 * DXVA_segmentation_VP9 自带 tree_probs 与 pred_probs。 */
extern const uint8_t vcodec_vp9_y_mode_probs[4][9];
extern const uint8_t vcodec_vp9_uv_mode_probs[10][9];
extern const uint8_t vcodec_vp9_partition_probs[16][3];
extern const uint8_t vcodec_vp9_inter_mode_probs[7][3];
extern const uint8_t vcodec_vp9_intra_inter_probs[4];
extern const uint8_t vcodec_vp9_comp_inter_probs[5];
extern const uint8_t vcodec_vp9_comp_ref_probs[5];
extern const uint8_t vcodec_vp9_single_ref_probs[5][2];
extern const uint8_t vcodec_vp9_interp_filter_probs[4][2];
extern const uint8_t vcodec_vp9_skip_probs[3];
extern const uint8_t vcodec_vp9_tx_probs_32x32[2][3];
extern const uint8_t vcodec_vp9_tx_probs_16x16[2][2];
extern const uint8_t vcodec_vp9_tx_probs_8x8[2];
extern const VCODEC_VP9_MV_PROBS vcodec_vp9_mv_probs;

/*
 * 初始化上下文块（解码器级，第 1.3 节的布局）：把缺省概率表按上面的
 * VCODEC_VP9_DEF_* 偏移写进块的偏移 0，共 VCODEC_VP9_DEF_PROB_SIZE 字节，
 * 其后四个帧上下文（各占一格，见 VCODEC_VP9_CTX_OFFSET）与全 0 段图区清 0。
 * 解码器建立时与设备重建后各调一次；之后帧间帧的概率更新由硬件按差分表落
 * 在帧上下文里，缺省表与全 0 段图区不再变化。Cpu 是上下文块的 CPU 指针，Size 是块的容量
 * （字节），小于 VCODEC_VP9_CTX_SIZE 时写原因拒绝。返回
 * VCODEC_VP9_CTX_OK 或原因码，Err 可省（NULL）。
 */
uint32_t
vcodec_vp9_ctx_init (void *Cpu, uint32_t Size, VCODEC_LAYOUT_ERROR *Err);

/* 上下文块原因码的短名（POINTER、SIZE 等）；未知码返回 "?"。 */
const char *
vcodec_vp9_ctx_reason_name (uint32_t Code);

/*
 * 压缩头解析（vcodec_vp9_hdr.c）：布尔解码器、差分更新与压缩头本身。码流
 * 的这一段从帧的非压缩头之后起、长 first_partition_size，由布尔解码器
 * （算术解码）逐项读出；语义对照 libvpx 的 bitreader 与 decodeframe 的
 * read_compressed_header 自写，参照不抄。解析的结果是一份纯数据结构，逐项
 * 可单测；压缩头的后半（帧间各项）按接口分组在这里追加。
 */

/* 变换模式：压缩头读出的取值；无损帧固定 ONLY_4X4 且不读。 */
#define VCODEC_VP9_TX_ONLY_4X4       0u
#define VCODEC_VP9_TX_ALLOW_8X8      1u
#define VCODEC_VP9_TX_ALLOW_16X16    2u
#define VCODEC_VP9_TX_ALLOW_32X32    3u
#define VCODEC_VP9_TX_MODE_SELECT    4u

/* 参考方式：帧间帧从压缩头读出（复合参考不允许时固定单参考、不读），
 * 帧内帧没有这一项，固定单参考。 */
#define VCODEC_VP9_REF_SINGLE        0u
#define VCODEC_VP9_REF_COMPOUND      1u
#define VCODEC_VP9_REF_SELECT        2u

/* 插值滤波的非压缩头取值：SWITCHABLE（4）时压缩头才带插值滤波的概率
 * 差分。 */
#define VCODEC_VP9_INTERP_SWITCHABLE 4u

/* 差分更新的更新标志自身的概率，以及运动矢量概率更新的标志概率。 */
#define VCODEC_VP9_DIFF_UPDATE_PROB  252u
#define VCODEC_VP9_MV_UPDATE_PROB    252u

/*
 * 布尔解码器的状态。Value 是以位对齐的大端值窗口（64 位，与架构无关），
 * Range 是算术解码的区间（归一化后 128～255），Count 是窗口里尚未消费的
 * 位数（负数表示要再取字节）；码流耗尽后再读时 Count 带上
 * VCODEC_VP9_HDR_LOTS_OF_BITS，据此查出越界。
 */
#define VCODEC_VP9_HDR_LOTS_OF_BITS  0x40000000u

typedef struct VCODEC_VP9_HDR_READER {
   uint64_t       Value;   /* 值窗口，最高 8 位参与本步判别 */
   uint32_t       Range;   /* 当前区间长度 */
   int32_t        Count;   /* 窗口的有效位数，负数表示待取 */
   const uint8_t *Pos;     /* 下一个未消费的字节 */
   const uint8_t *End;     /* 压缩头末尾（越界的界） */
} VCODEC_VP9_HDR_READER;

/* 差分更新的一项结果。Update 是压缩头里读到的更新标志；Raw 是差分直接解
 * 出的原始值（映射之前，差分表要写的字节）；Prob 是按旧概率映射之后的概
 * 率（即当前帧上下文应有的值）。两种存法都留：系数与模式概率的差分表写
 * Raw（映射前），CPU 侧的对照与单测看 Prob；运动矢量概率不用映射，存解
 * 出的绝对值。未更新时 Update 为 0、Prob 等于旧概率、Raw 为 0。 */
typedef struct VCODEC_VP9_HDR_PROB {
   uint8_t Update;   /* 更新标志 */
   uint8_t Raw;      /* 差分解出的原始值（映射前），仅更新时有效 */
   uint8_t Prob;     /* 映射后的概率（未更新时等于基准值） */
} VCODEC_VP9_HDR_PROB;

/*
 * 差分更新的基准：当前帧上下文里这几组概率的现值（第一帧或复位后取缺省
 * 表，之后是硬件写回的值，调用方保存）。系数按变换四档排，第 0 频带在码
 * 流里只有 3 个上下文，第 3～5 个上下文只在基准里带着、码流不读。帧间各
 * 组只随帧间帧出现，帧内帧的基准带着不读；运动矢量的基准不走映射，就
 * 是当前上下文的绝对值。
 */
typedef struct VCODEC_VP9_HDR_BASE {
   uint8_t Tx8x8[2][1];              /* 变换概率，2 上下文 × 1 节点 */
   uint8_t Tx16x16[2][2];            /* 2 上下文 × 2 节点 */
   uint8_t Tx32x32[2][3];            /* 2 上下文 × 3 节点 */
   uint8_t Skip[3];                  /* skip 概率，3 上下文 */
   uint8_t Coef[4][2][2][6][6][3];   /* 系数概率，变换 × 平面 × 参考 × 频带 × 上下文 × 节点 */
   uint8_t InterMode[7][3];          /* 帧间模式概率，7 上下文 × 3 节点 */
   uint8_t InterpFilter[4][2];       /* 插值滤波概率，4 上下文 × 2 节点 */
   uint8_t IntraInter[4];            /* 帧内/帧间概率，4 上下文 */
   uint8_t CompInter[5];             /* 复合运动概率，5 上下文 */
   uint8_t SingleRef[5][2];          /* 单参考概率，5 上下文 × 2 位 */
   uint8_t CompRef[5];               /* 复合参考概率，5 上下文 */
   uint8_t YMode[4][9];              /* y 模式概率，4 块组 × 9 节点 */
   uint8_t Partition[16][3];         /* 分割概率，16 上下文 × 3 节点 */
   VCODEC_VP9_MV_PROBS Mv;           /* 运动矢量概率，联合加两个分量 */
} VCODEC_VP9_HDR_BASE;

/* 压缩头解析的入参。Data 是压缩头第一个字节（帧起点加
 * uncompressed_header_size_byte_aligned），Size 是压缩头的字节数
 * （first_partition_size）。Lossless 是整帧无损（量化与变换参数推出，非
 * 压缩头的判断），为 1 时 tx_mode 不读、固定 ONLY_4X4。IntraOnly 为 1
 * 表示关键帧或 intra_only 帧，压缩头没有帧间各项。InterpFilter、
 * AllowHighPrecisionMv 与 RefSignBias[3]（LAST、GOLDEN、ALTREF 各 0 或
 * 1）取自非压缩头，只在帧间帧使用：InterpFilter 为 SWITCHABLE 时读插值
 * 滤波概率，复合参考是否允许由三个符号偏置定（GOLDEN 或 ALTREF 与
 * LAST 不同即允许）。三个标志 IntraOnly、AllowHighPrecisionMv 与
 * RefSignBias 按"非 0 为真"核对，入参给 0、1 之外的值同样成立；
 * InterpFilter 不是标志，只收 0～4，大于 4（DXVA 3 位字段的保留值
 * 5～7）按原因拒绝。 */
typedef struct VCODEC_VP9_HDR_INPUT {
   const uint8_t *Data;
   uint32_t       Size;
   uint32_t       Lossless;
   uint32_t       IntraOnly;
   uint32_t       InterpFilter;
   uint32_t       AllowHighPrecisionMv;
   uint32_t       RefSignBias[3];
} VCODEC_VP9_HDR_INPUT;

/*
 * 运动矢量概率的解析结果：一项的 Update 是码流里的更新标志，Prob 是解出
 * 的绝对概率（(7 位 << 1) | 1；未更新时等于基准），Raw 恒 0。分量的字段
 * 次序与码流读出的次序相同，也就是差分表运动矢量段的次序。
 */
typedef struct VCODEC_VP9_HDR_MV_COMPONENT {
   VCODEC_VP9_HDR_PROB Sign;         /* 符号 */
   VCODEC_VP9_HDR_PROB Classes[10];  /* 类别树 */
   VCODEC_VP9_HDR_PROB Class0;       /* 类别 0 */
   VCODEC_VP9_HDR_PROB Bits[10];     /* 高位逐位 */
   VCODEC_VP9_HDR_PROB Class0Fp[2][3]; /* 类别 0 的小数位 */
   VCODEC_VP9_HDR_PROB Fp[3];        /* 小数位 */
   VCODEC_VP9_HDR_PROB Class0Hp;     /* 类别 0 的高精度位 */
   VCODEC_VP9_HDR_PROB Hp;           /* 高精度位 */
} VCODEC_VP9_HDR_MV_COMPONENT;

typedef struct VCODEC_VP9_HDR_MV {
   VCODEC_VP9_HDR_PROB Joint[3];         /* 联合树 */
   VCODEC_VP9_HDR_MV_COMPONENT Comp[2];  /* 垂直分量、水平分量 */
} VCODEC_VP9_HDR_MV;

/*
 * 压缩头的解析结果。前半：变换模式、变换概率、系数概率与 skip；后半是
 * 帧间各项（帧间模式、插值滤波、帧内/帧间、参考方式与参考概率、y 模式、
 * 分割、运动矢量），关键帧与 intra_only 帧不读，各组原样带着基准值（更
 * 新标志 0），ReferenceMode 固定单参考。各项的更新标志与差分值照码流次
 * 序存放；CoefUpdate 是各变换档自身的更新标志，只读不大于本帧最大档的
 * 各档，其余档为 0；InterpProbsRead 表示非压缩头给了可切换滤波、压缩头
 * 带了插值滤波概率。
 */
typedef struct VCODEC_VP9_HDR {
   uint32_t             TxMode;      /* VCODEC_VP9_TX_* */
   uint32_t             TxProbsRead; /* 压缩头里是否带了变换概率（仅 TX_MODE_SELECT 才读） */
   VCODEC_VP9_HDR_PROB  Tx8x8[2][1];
   VCODEC_VP9_HDR_PROB  Tx16x16[2][2];
   VCODEC_VP9_HDR_PROB  Tx32x32[2][3];
   uint32_t             CoefUpdate[4];
   VCODEC_VP9_HDR_PROB  Coef[4][2][2][6][6][3];
   VCODEC_VP9_HDR_PROB  Skip[3];
   uint32_t             InterpProbsRead; /* 压缩头里是否带了插值滤波概率 */
   uint32_t             ReferenceMode;   /* VCODEC_VP9_REF_* */
   VCODEC_VP9_HDR_PROB  InterMode[7][3];
   VCODEC_VP9_HDR_PROB  InterpFilter[4][2];
   VCODEC_VP9_HDR_PROB  IntraInter[4];
   VCODEC_VP9_HDR_PROB  CompInter[5];    /* 仅参考方式为 SELECT 时读 */
   VCODEC_VP9_HDR_PROB  SingleRef[5][2]; /* 参考方式非 COMPOUND 时读 */
   VCODEC_VP9_HDR_PROB  CompRef[5];      /* 参考方式非 SINGLE 时读 */
   VCODEC_VP9_HDR_PROB  YMode[4][9];
   VCODEC_VP9_HDR_PROB  Partition[16][3];
   VCODEC_VP9_HDR_MV    Mv;
} VCODEC_VP9_HDR;

/* 压缩头解析的原因码：本层的参数与码流核对，与内核无关。 */
#define VCODEC_VP9_HDR_OK           0u
#define VCODEC_VP9_HDR_REJ_POINTER  1u  /* In 或 In->Data 为空 */
#define VCODEC_VP9_HDR_REJ_SIZE     2u  /* Size 为 0 */
#define VCODEC_VP9_HDR_REJ_MARKER   3u  /* 首位标记位非 0 */
#define VCODEC_VP9_HDR_REJ_RANGE    4u  /* 读越过了压缩头末尾 */
#define VCODEC_VP9_HDR_REJ_FILTER   5u  /* InterpFilter 大于 4（DXVA 3 位字段的保留值 5～7） */
#define VCODEC_VP9_HDR_REJ_TOTAL    6u

/*
 * 初始化布尔解码器并取满值窗口。Data、Size 是压缩头的起点与字节数，Size
 * 为 0 或 Data 为空时拒绝。标记位不属于本函数：调用方（解析入口）读首位
 * 并核对为 0。
 */
uint32_t
vcodec_vp9_hdr_reader_init (VCODEC_VP9_HDR_READER *R, const uint8_t *Data,
                            uint32_t Size, VCODEC_LAYOUT_ERROR *Err);

/* 按概率 Prob 读一位。返回 0 或 1。 */
uint32_t
vcodec_vp9_hdr_read (VCODEC_VP9_HDR_READER *R, uint32_t Prob);

/* 读一位等概率位（概率 128）。 */
uint32_t
vcodec_vp9_hdr_read_bit (VCODEC_VP9_HDR_READER *R);

/* 读 Bits 位字面量，高位在前。 */
uint32_t
vcodec_vp9_hdr_read_literal (VCODEC_VP9_HDR_READER *R, uint32_t Bits);

/* 读 Bits 位带符号字面量：量值在前、符号位在后，符号位为 1 时取负。 */
int32_t
vcodec_vp9_hdr_read_signed (VCODEC_VP9_HDR_READER *R, uint32_t Bits);

/* 是否已经越过压缩头末尾（越界后再读过的位不再有意义）。 */
uint32_t
vcodec_vp9_hdr_reader_error (const VCODEC_VP9_HDR_READER *R);

/*
 * 差分更新一项：先读 VCODEC_VP9_DIFF_UPDATE_PROB 的更新标志，更新时按
 * term-subexp 读出原始差分值，按旧概率 Old 映射后返回；Raw 带映射前的原
 * 始值，Updated 带标志。未更新时返回 Old、Raw 为 0。
 */
uint32_t
vcodec_vp9_hdr_diff_update (VCODEC_VP9_HDR_READER *R, uint32_t Old,
                            uint32_t *Raw, uint32_t *Updated);

/*
 * 运动矢量概率的差分更新：先读 VCODEC_VP9_MV_UPDATE_PROB 的标志，更新时
 * 读 7 位并换算成 (位值 << 1) | 1 的绝对概率返回；不更新时返回 Old。
 * Updated 带标志。运动矢量概率不走映射表，存的直接是绝对值。
 */
uint32_t
vcodec_vp9_hdr_mv_update (VCODEC_VP9_HDR_READER *R, uint32_t Old,
                          uint32_t *Updated);

/* 用缺省概率表（vcodec_vp9_probs.c）填一份差分基准。Base 非 NULL。 */
void
vcodec_vp9_hdr_base_default (VCODEC_VP9_HDR_BASE *Base);

/*
 * 解析压缩头：变换模式（无损帧固定 ONLY_4X4 不读）、tx_mode 为
 * TX_MODE_SELECT 时的变换概率、系数概率（按本帧最大变换档逐档一个更新
 * 标志与差分）、skip 概率，帧间帧再有帧间各项（次序照 read_compressed_
 * header 的帧间分支）；关键帧与 intra_only 帧（IntraOnly = 1）没有帧间
 * 各项。Base 可省（NULL）：省时按缺省表；Out 可省（NULL）：省时只做核
 * 对，不写结果。返回 VCODEC_VP9_HDR_OK 或原因码，Err 可省（NULL），给
 * 出字段名与取值。
 */
uint32_t
vcodec_vp9_hdr_parse (const VCODEC_VP9_HDR_INPUT *In,
                      const VCODEC_VP9_HDR_BASE *Base, VCODEC_VP9_HDR *Out,
                      VCODEC_LAYOUT_ERROR *Err);

/* 压缩头原因码的短名（POINTER、SIZE、MARKER、RANGE 等）；未知码返回 "?"。 */
const char *
vcodec_vp9_hdr_reason_name (uint32_t Code);

/*
 * 差分表（vcodec_vp9_delta.c）：每帧一次，把压缩头解析结果与调用方给的段
 * 概率按硬件布局装配进本帧每帧块（第 1.5 节）偏移 0 的 8192 字节。表分两
 * 半，各自以 128 位（16 字节）为一行、行尾补 0：前半是每项 1 位的更新标
 * 志（位序按字节内从低位到高位装配），后半是每项 8 位的差分值（字节直
 * 写）。差分值取解析结果的 Raw（映射前，硬件按当前帧上下文自己换算）；
 * 未更新项标志 0、差分字节 0。
 *
 * 帧内与帧间布局不同：帧内布局（关键帧与 intra_only 帧）的常量带
 * VCODEC_VP9_DELTA_ 前缀，帧间布局的带 VCODEC_VP9_DELTA_INTER_ 前缀。段偏
 * 移的推导与依据见 rk3588gpu-win/docs/video/decode-regs/vp9/reference.md 第 5 节。
 */

/* 前半（更新标志）里各组的位偏移：分割 16×3（48 位）、段预测 3、段树 7、
 * skip 3、变换 32×32 的 2×3、16×16 的 2×2、8×8 的 2×1、帧内/帧间 4，
 * 其后 3 位保留；系数标志块紧跟头部（不对齐），每块 16 字节（108 位加补
 * 齐，段次序同差分块），先帧内参考八块后帧间参考八块。 */
#define VCODEC_VP9_DELTA_FLAG_PART_BIT        0u
#define VCODEC_VP9_DELTA_FLAG_SEGPRED_BIT     48u
#define VCODEC_VP9_DELTA_FLAG_SEGTREE_BIT     51u
#define VCODEC_VP9_DELTA_FLAG_SKIP_BIT        58u
#define VCODEC_VP9_DELTA_FLAG_TX32_BIT        61u
#define VCODEC_VP9_DELTA_FLAG_TX16_BIT        67u
#define VCODEC_VP9_DELTA_FLAG_TX8_BIT         71u
#define VCODEC_VP9_DELTA_FLAG_INTRA_INTER_BIT 73u
#define VCODEC_VP9_DELTA_FLAG_COEF_OFFSET     10u  /* 帧内参考八块起点 */
#define VCODEC_VP9_DELTA_FLAG_COEF_INTER_OFFSET 138u /* 帧间参考八块起点 */
#define VCODEC_VP9_DELTA_FLAG_END             272u /* 标志半区结束（17 行） */

/* 后半（差分值）里各段的字节偏移。关键帧分割概率直写 48 字节；段的两组
 * 是调用方给的逐帧值；skip、变换与帧内/帧间取解析结果的差分；其后系数差
 * 分块（每块 128 字节，段长同缺省表的 VCODEC_VP9_DEF_COEF_CHUNK_*）、关
 * 键帧 y/uv 模式十段、系数帧间差分块。 */
#define VCODEC_VP9_DELTA_PART_OFFSET        272u
#define VCODEC_VP9_DELTA_SEGPRED_OFFSET     320u
#define VCODEC_VP9_DELTA_SEGTREE_OFFSET     323u
#define VCODEC_VP9_DELTA_SKIP_OFFSET        330u
#define VCODEC_VP9_DELTA_TX32_OFFSET        333u
#define VCODEC_VP9_DELTA_TX16_OFFSET        339u
#define VCODEC_VP9_DELTA_TX8_OFFSET         343u
#define VCODEC_VP9_DELTA_INTRA_INTER_OFFSET 345u
#define VCODEC_VP9_DELTA_COEF_OFFSET        352u    /* 帧内参考八块起点 */
#define VCODEC_VP9_DELTA_YUVMODE_OFFSET     1376u   /* y/uv 模式十段起点 */
#define VCODEC_VP9_DELTA_COEF_INTER_OFFSET  2656u   /* 帧间参考八块起点 */
#define VCODEC_VP9_DELTA_WRITTEN_SIZE       3680u   /* 最后一段数据的结束偏移，其后全 0 */

/* y/uv 模式段：一段 128 字节 = y 模式一行 90 字节（27、27、27、9 四段）
 * 加 uv 模式切片；十行 uv 模式按展平次序切片分给前四段，每段 23 字节
 * （第四段 21 字节加 2 个 0），其余段写 0。 */
#define VCODEC_VP9_DELTA_YUV_SECTION_SIZE   128u
#define VCODEC_VP9_DELTA_UV_SLICE           23u

/*
 * 帧间布局（vcodec_vp9_delta.c 的 vcodec_vp9_delta_inter 写）：帧间帧（非
 * 关键帧、非 intra_only）的压缩头多出帧间各组的更新，布局随内容变化。
 *
 * 前半（更新标志）的头部 80 位与帧内同位（分割、段、skip、变换三档、帧内
 * /帧间、保留 3 位），其后是帧间各组，组名各段的位次与缺省表同名段的字节
 * 偏移相同（y 模式在 80、复合运动 116、复合参考 121、单参考 126、帧间模
 * 式 136、插值滤波 157）；系数标志块从字节 22 起（帧内参考八块）与字节
 * 150 起（帧间参考八块）；uv 模式标志 16 字节恒 0（压缩头不更新 uv 模
 * 率）、运动矢量标志 69 项在位 2352、补齐与保留补到 2560 位。帧间帧的分
 * 割与帧内/帧间两位组的标志取解析结果（帧内帧全 0）。
 *
 * 后半（差分值）从字节 320 起到 2768，各段与缺省表的布局同构（缺省表
 * VCODEC_VP9_DEF_* 的偏移加 320）：分割直写解析结果的差分（不是关键帧固
 * 定表），段的两组与 skip、变换、帧内/帧间同帧内的来源；其后 y 模式、复
 * 合运动、复合参考、单参考、帧间模式、插值滤波取解析结果的差分，系数两
 * 组相邻（帧内参考在 496、帧间参考在 1520，不再隔关键帧 y/uv 十段），uv
 * 模式差分 128 字节（前 105 字节写 0，尾部 23 个保留字节写 0xFF），运动矢量差分
 * 69 字节写解出的绝对值。关键帧三张
 * 表帧间不写。
 */
#define VCODEC_VP9_DELTA_INTER_FLAG_YMODE_BIT        80u
#define VCODEC_VP9_DELTA_INTER_FLAG_COMP_INTER_BIT   116u
#define VCODEC_VP9_DELTA_INTER_FLAG_COMP_REF_BIT     121u
#define VCODEC_VP9_DELTA_INTER_FLAG_SINGLE_REF_BIT   126u
#define VCODEC_VP9_DELTA_INTER_FLAG_INTER_MODE_BIT   136u
#define VCODEC_VP9_DELTA_INTER_FLAG_INTERP_BIT       157u
#define VCODEC_VP9_DELTA_INTER_FLAG_COEF_OFFSET      22u   /* 帧内参考八块起点（字节） */
#define VCODEC_VP9_DELTA_INTER_FLAG_COEF_INTER_OFFSET 150u /* 帧间参考八块起点（字节） */
#define VCODEC_VP9_DELTA_INTER_FLAG_UV_BIT           2224u
#define VCODEC_VP9_DELTA_INTER_FLAG_MV_BIT           2352u
#define VCODEC_VP9_DELTA_INTER_FLAG_END              320u  /* 标志半区结束（20 行），差分半区起点 */
#define VCODEC_VP9_DELTA_INTER_PART_OFFSET           320u  /* 分割差分 16×3 */
#define VCODEC_VP9_DELTA_INTER_SEGPRED_OFFSET        368u  /* 段预测概率槽 3 字节 */
#define VCODEC_VP9_DELTA_INTER_SEGTREE_OFFSET        371u  /* 段树概率槽 7 字节 */
#define VCODEC_VP9_DELTA_INTER_SKIP_OFFSET           378u  /* skip 概率 3 字节 */
#define VCODEC_VP9_DELTA_INTER_TX32_OFFSET           381u  /* 32×32 变换概率 2×3 */
#define VCODEC_VP9_DELTA_INTER_TX16_OFFSET           387u  /* 16×16 变换概率 2×2 */
#define VCODEC_VP9_DELTA_INTER_TX8_OFFSET            391u  /* 8×8 变换概率 2×1 */
#define VCODEC_VP9_DELTA_INTER_INTRA_INTER_OFFSET    393u  /* 帧内/帧间概率 4 字节 */
#define VCODEC_VP9_DELTA_INTER_YMODE_OFFSET          400u  /* y 模式概率 4×9 */
#define VCODEC_VP9_DELTA_INTER_COMP_INTER_OFFSET     436u  /* 复合运动概率 5 字节 */
#define VCODEC_VP9_DELTA_INTER_COMP_REF_OFFSET       441u  /* 复合参考概率 5 字节 */
#define VCODEC_VP9_DELTA_INTER_SINGLE_REF_OFFSET     446u  /* 单参考概率 5×2 */
#define VCODEC_VP9_DELTA_INTER_INTER_MODE_OFFSET     456u  /* 帧间模式概率 7×3 */
#define VCODEC_VP9_DELTA_INTER_INTERP_OFFSET         477u  /* 插值滤波概率 4×2 */
#define VCODEC_VP9_DELTA_INTER_COEF_OFFSET           496u    /* 系数帧内参考八块起点 */
#define VCODEC_VP9_DELTA_INTER_COEF_INTER_OFFSET     1520u   /* 系数帧间参考八块起点 */
#define VCODEC_VP9_DELTA_INTER_UV_OFFSET             2544u   /* uv 模式差分槽 128 字节（前 105 字节写 0，尾部 23 字节写 0xFF） */
#define VCODEC_VP9_DELTA_INTER_MV_OFFSET             2672u   /* 运动矢量差分 69 字节 */
#define VCODEC_VP9_DELTA_INTER_WRITTEN_SIZE          2768u   /* 最后一段数据的结束偏移，其后全 0 */

/* 差分表原因码。 */
#define VCODEC_VP9_DELTA_OK          0u
#define VCODEC_VP9_DELTA_REJ_POINTER 1u  /* Cpu、Hdr 或 Seg 为空 */
#define VCODEC_VP9_DELTA_REJ_SIZE    2u  /* Size 小于 VCODEC_VP9_DELTA_SIZE */
#define VCODEC_VP9_DELTA_REJ_TOTAL   3u

/* 段概率：标准 DXVA 的 DXVA_segmentation_VP9 自带（tree_probs、pred_probs），
 * 调用方逐帧给。 */
typedef struct VCODEC_VP9_DELTA_SEG {
   uint8_t Tree[7];  /* 段树概率 */
   uint8_t Pred[3];  /* 段预测概率 */
} VCODEC_VP9_DELTA_SEG;

/*
 * 写帧内差分表（关键帧与 intra_only 帧）：整块清 0 后按帧内布局装配。Cpu
 * 是本帧每帧块的 CPU 指针，Size 是块的容量（字节），小于
 * VCODEC_VP9_DELTA_SIZE 时写原因拒绝；Hdr 是压缩头解析结果；Seg 是段概率。
 * 只碰每帧块偏移 0 的 VCODEC_VP9_DELTA_SIZE 字节，计数区不动。返回
 * VCODEC_VP9_DELTA_OK 或原因码，Err 可省（NULL）。
 */
uint32_t
vcodec_vp9_delta_intra (void *Cpu, uint32_t Size, const VCODEC_VP9_HDR *Hdr,
                        const VCODEC_VP9_DELTA_SEG *Seg,
                        VCODEC_LAYOUT_ERROR *Err);

/*
 * 写帧间差分表（非关键帧、非 intra_only）：同参同因，整块清 0 后按帧间布
 * 局装配。分割、y 模式、参考三组、帧间模式、插值滤波、skip、变换与帧内/
 * 帧间的标志与差分取解析结果（差分写映射前的 Raw）；运动矢量差分写解出的
 * 绝对概率（更新项为 (7 位 << 1) | 1，未更新项写 0）；段的两组照调用方的
 * 逐帧值直写；uv 模式差分写 0，尾部 23 个保留字节写 0xFF，其余保留段写 0；
 * 关键帧三张表帧间不写。返回码与省略规
 * 则同帧内函数。
 */
uint32_t
vcodec_vp9_delta_inter (void *Cpu, uint32_t Size, const VCODEC_VP9_HDR *Hdr,
                        const VCODEC_VP9_DELTA_SEG *Seg,
                        VCODEC_LAYOUT_ERROR *Err);

/* 差分表原因码的短名（POINTER、SIZE 等）；未知码返回 "?"。 */
const char *
vcodec_vp9_delta_reason_name (uint32_t Code);

/*
 * 跨帧状态（vcodec_vp9_state.c）：四个帧上下文的有效位与帧号、上一帧信息、
 * 段图轮换、帧号与上一帧 colmv。调用方为每个解码器保存一份，库只在每帧提交
 * 成功后更新它，失败路径不变。每帧分两步：先 vcodec_vp9_state_frame 按当前
 * 状态算出本帧的全部跨帧取值（纯计算，不改状态），提交成功后调
 * vcodec_vp9_state_commit 用本帧值更新状态。规则与复位表见
 * rk3588gpu-win/docs/video/decode-regs/vp9/design.md 的"状态"一节。
 */

/* 表面表的一项，调用方按 Index7Bits 记 128 项。地址与布局由调用方维护；
 * 宽、高是该表面最近一次解码的图像尺寸，供调用方核对参考。 */
typedef struct VCODEC_VP9_SURFACE {
   uint64_t YAddress;       /* 亮度平面的 GPU 地址 */
   uint64_t ColmvAddress;   /* 本表面的 colmv 块 GPU 地址 */
   uint32_t Stride;         /* 行距（字节），写参考行距 reg079～084 */
   uint32_t HeightAligned;  /* 按 64 行对齐后的高度 */
   uint32_t BitDepth;       /* 8 或 10 */
   uint32_t Width;          /* 最近一次解码的宽 */
   uint32_t Height;         /* 最近一次解码的高 */
} VCODEC_VP9_SURFACE;

/* 帧号（reg065、reg095～100）在 1 到本值之间循环，与 MPP 解析器给帧号的范围
 * 相同：概率与段图的帧号字段是 16 位。 */
#define VCODEC_VP9_FRAME_NUM_MAX     0xffffu

/*
 * 跨帧状态本体。各字段的含义与寄存器的对应写在行尾；FrameNum 为 0 是初值
 * （还没有帧），ColFrameNum、SegIdFrameNum 为 0 同样表示还没有号。两套环路
 * 滤波偏移按规范缺省值起（ref 为 1、0、-1、-1，mode 为 0、0）。段 feature
 * 的掩码位 0～3 依次是量化、环路滤波、参考帧与跳过，与 DXVA 的
 * feature_mask 相同。
 */
typedef struct VCODEC_VP9_STATE {
   uint32_t CtxValid[4];          /* 四个帧上下文的有效位 */
   uint16_t CtxFrameNum[4];       /* 各上下文最近写回的帧号，reg099 的取值 */
   uint16_t FrameNum;             /* 帧号计数：上一帧用的号，1～0xffff 循环 */
   uint16_t SurfaceFrameNum[128]; /* 各表面最近解码的帧号，reg095～097 的取值 */
   uint8_t  SurfaceBitDepth[128]; /* 各表面最近一次解码的位深（8 或 10）；0 = 本状态里还没有解码过这一表面，不核对 */
   uint16_t ColFrameNum;         /* col 帧号，reg098 的取值 */
   uint16_t SegIdFrameNum;        /* 段图帧号，reg100 的取值 */
   uint32_t SegIdFlip;            /* 段图轮换标志，初值 1 */
   uint64_t PrevColmvAddr;        /* reg170 的参考 colmv 地址，初值 0 */
   uint64_t LastColmvAddr;        /* 最近一次解码输出的 colmv 地址，初值 0 */
   uint8_t  LastShowFrame;        /* 上一帧是否显示，reg075 */
   uint8_t  LastIntraOnly;        /* 上一帧是否帧内帧（KEY 或 intra_only），只用于 reg075 bit18 */
   uint8_t  LastKey;              /* 上一帧是否真 KEY 帧（frame_type == 0），用于 reg103 bit30 */
   uint8_t  LastSegEnabled;       /* 上一帧段使能，reg075：帧内帧按本帧值，之后置 1 保持到下一个帧内帧 */
   uint32_t LastWidth;            /* 上一帧的宽，尺寸相同标志由此算出 */
   uint32_t LastHeight;           /* 上一帧的高 */
   int8_t   LastRefDeltas[4];     /* 上一帧的参考偏移，reg094 的 4 × 7 位 */
   int8_t   LastModeDeltas[2];    /* 上一帧的模式偏移，reg075 的 2 × 7 位 */
   uint8_t  LastAbsDelta;         /* 上一帧的段绝对模式位，reg067 bit0 */
   uint8_t  LastFeatureMask[8];   /* 上一帧的段 feature 掩码，reg067～074 */
   int16_t  LastFeatureData[8][4]; /* 上一帧的段 feature 数据，reg067～074 */
} VCODEC_VP9_STATE;

/*
 * 每帧的跨帧决策结果：按当前状态与 DXVA 参数算出的、本帧要写的各寄存器取值
 * 与提交成功后的状态变化。reg162 用 CtxValid 选缺省表还是 Ctx 号上下文，
 * reg172 恒为 Ctx 号上下文，都由入口函数取地址装配。SegBlockLast、
 * SegBlockCur 是段图两块的块号（0 为首块、1 为第二块），入口函数乘块大小
 * 加段图基址得 reg168、reg169；SegLastZero 为 1 时 reg168 改取上下文块里的
 * 全 0 段图区（VCODEC_VP9_ZERO_SEGMAP_OFFSET），reg169 与轮换不变。ColmvSelf
 * 为 1 时 reg170 取本帧输出面的 colmv，PrevColmvAddr 仍按原规则交给 commit。
 * CtxValidNext 与 CtxFrameNumNext 是提交后的
 * 有效位与各上下文帧号，只供 commit 使用。
 */
typedef struct VCODEC_VP9_FRAME {
   uint16_t FrameNum;            /* 本帧的号，reg065 */
   uint16_t RefFrameNum[3];      /* 三个参考的帧号，reg095～097，缺失为 0 */
   uint16_t ColFrameNum;         /* col 帧号，reg098 */
   uint16_t ProbFrameNum;        /* 概率帧号，reg099，读缺省表时为 0 */
   uint16_t SegIdFrameNum;       /* 段图帧号，reg100，轮换帧为 0 */
   uint32_t Ctx;                 /* 本帧用的上下文号（0～3） */
   uint32_t CtxValid;            /* 1 = 读该上下文，0 = 读缺省表 */
   uint32_t RdProbIdx;           /* reg028 读下标：上下文号加 1，缺省表为 0 */
   uint32_t WrProbIdx;           /* reg028 写下标：恒为上下文号加 1 */
   uint32_t ProbSaveEn;          /* reg103 写回使能 = 刷新后的 refresh_frame_context */
   uint32_t RefreshEn;           /* reg103 刷新使能 = 非容错且非并行解码 */
   uint32_t RefWidth[3];         /* 三个参考的编码宽，缺失与越界参考填当前帧宽 */
   uint32_t RefHeight[3];        /* 三个参考的编码高，缺失与越界参考填当前帧高 */
   uint32_t ScaleHor[3];         /* (参考宽 << 14) / 本帧宽，reg088/090/092；帧内帧为 0 */
   uint32_t ScaleVer[3];         /* (参考高 << 14) / 本帧高，reg089/091/093；帧内帧为 0 */
   uint32_t MissingMask;         /* 位 0～2 = LAST、GOLDEN、ALTREF 缺失；帧内帧同样记，写表层按它回退地址 */
   uint32_t RefDimMask;          /* 位 0～2 = LAST、GOLDEN、ALTREF 越出尺寸界（只在帧间帧上判）；与缺失参考同样回退，写表层按 MissingMask | RefDimMask 回退 */
   uint8_t  LastFeatureMask[8];  /* 上一帧段 feature 掩码，reg067～074 */
   int16_t  LastFeatureData[8][4]; /* 上一帧段 feature 数据，reg067～074 */
   uint8_t  LastAbsDelta;        /* 上一帧段绝对模式位，reg067 bit0 */
   uint32_t SegEnLast;           /* reg075 上一帧段使能 */
   uint32_t ShowLast;            /* reg075 上一帧显示 */
   uint32_t IntraOnlyLast;       /* reg075 上一帧帧内 */
   uint32_t SizeEq;              /* reg075 上一帧与当前尺寸相同 */
   uint32_t ModeDeltas14;        /* reg075 低 14 位：2 × 7 位，帧内帧为 0 */
   uint32_t RefDeltas28;         /* reg094：4 × 7 位，帧内帧为 0 */
   uint32_t LastIntraOnlyFlag;   /* 保留字段：上一帧是否帧内帧（旧语义，不用于寄存器） */
   uint32_t LastKeyFlag;         /* reg103 bit30 上一帧是真 KEY 帧（frame_type == 0） */
   uint32_t SegUpdate;           /* reg075 段图轮换位 segment_id_update */
   uint32_t SegRotate;           /* 本帧是否轮换段图（提交时翻转标志） */
   uint32_t SegBlockLast;        /* reg168 用的段图块号（0/1） */
   uint32_t SegBlockCur;         /* reg169 用的段图块号（0/1） */
   uint32_t SegLastZero;         /* 1 = reg168 指上下文块里的全 0 段图区：帧内帧、容错帧或宽高与上一帧不同 */
   uint32_t ColmvSelf;           /* 1 = reg170 指本帧输出面自己的 colmv：帧内帧或容错帧 */
   uint64_t PrevColmvAddr;       /* reg170 的参考 colmv 地址 */
   uint32_t ColmvSwap;           /* 本帧是否把 reg170 换成最近输出的 colmv */
   uint32_t CtxValidNext[4];
   uint16_t CtxFrameNumNext[4];
} VCODEC_VP9_FRAME;

/* 跨帧状态的原因码：本层的参数检查，与内核无关。 */
#define VCODEC_VP9_STATE_OK          0u
#define VCODEC_VP9_STATE_REJ_POINTER 1u  /* In 或 State 为空 */
#define VCODEC_VP9_STATE_REJ_SIZE    2u  /* 当前帧宽或高为 0 */
#define VCODEC_VP9_STATE_REJ_REF_DIM 3u  /* 帧间帧上找到槽的参考全部越出尺寸界（规范第 7.2.5 节"至少一个在界内"不成立） */
#define VCODEC_VP9_STATE_REJ_REF_FORMAT 4u /* 帧间帧上参考的位深与本帧不同（规范第 5.16 节） */
#define VCODEC_VP9_STATE_REJ_TOTAL   5u

/*
 * 清成初值：四个上下文无效、帧号为 0、各表面的位深为 0（未解码过）、轮换标志
 * 1、参考 colmv 与最近输出 colmv 地址为 0、两套环路滤波偏移取规范缺省值。解码器
 * 建立与设备重建后各调一次。
 * State 非 NULL。返回 VCODEC_VP9_STATE_OK 或原因码。
 */
uint32_t
vcodec_vp9_state_init (VCODEC_VP9_STATE *State);

/*
 * 每帧一次的跨帧决策：按当前状态与 DXVA 图像参数算出 Out 的全部取值，不改
 * State。复位按规范的"与过去独立"规则：关键帧、容错帧或 reset_frame_context
 * 为 3 时四个上下文全无效，intra_only 帧为 2 时只把帧头的 frame_context_idx
 * 那一个置无效，为 0、1 时不动；帧间帧不复位；帧内帧与容错帧一律用第 0 个
 * 上下文；容错帧强制 refresh_frame_context = 0、frame_parallel_decoding_mode
 * = 1。参考按表面号在 ref_frame_map 里找编码宽高（同一表面占多槽取任一），
 * 无效参考（Index7Bits 为 127）填当前帧尺寸并记缺失位图，不拒绝。帧间帧上，
 * 找到槽的参考按规范第 7.2.5 节的四个条件（参考不大于本帧 2 倍、本帧不大于参
 * 考 16 倍，宽与高同时成立）判在界内，越界的记 RefDimMask 并与缺失参考同样回
 * 退；找到槽的参考至少一个、却没有一个在界内时拒绝（REF_DIM）；找到槽、状态
 * 里记有位深的参考与本帧位深不同时拒绝（REF_FORMAT，在尺寸之后判，次序照
 * libvpx 的 setup_frame_size_with_refs）。帧内帧不使
 * 用参考，照样查槽、记缺失位图（写表层回退地址用），不核尺寸界与位深、不算缩
 * 放。Out 可省（NULL），省时只做核对。返回
 * VCODEC_VP9_STATE_OK 或原因码，Err 可省；In 与 State 为空时字段名分别是
 * "in" 与 "state"。
 */
uint32_t
vcodec_vp9_state_frame (const DXVA_PicParams_VP9 *In,
                        const VCODEC_VP9_STATE *State, VCODEC_VP9_FRAME *Out,
                        VCODEC_LAYOUT_ERROR *Err);

/*
 * 提交成功后用本帧值更新状态：帧号计数、当前表面的解码帧号与位深、上下文有效位
 * 与帧号、col 与段图帧号、轮换标志、两份 colmv 地址与上一帧信息。colmv：
 * PrevColmvAddr 记本帧 reg170 用的参考地址（首帧为当前帧的 colmv），
 * LastColmvAddr 记本帧输出的 colmv，下一帧非帧内、非容错且本帧显示时由它
 * 换成参考。上一帧信息按本帧值覆盖，段使能除外（帧间帧置 1 后保持到下一个
 * 帧内帧）。只在提交成功后调，失败路径不调。Surfaces 是表面表，按 CurrPic
 * 取当前帧的 colmv 地址。
 */
void
vcodec_vp9_state_commit (const DXVA_PicParams_VP9 *In,
                         const VCODEC_VP9_SURFACE *Surfaces,
                         VCODEC_VP9_STATE *State,
                         const VCODEC_VP9_FRAME *Frame);

/* 跨帧状态原因码的短名（POINTER、SIZE、REF_DIM、REF_FORMAT）；未知码返回 "?"。 */
const char *
vcodec_vp9_state_reason_name (uint32_t Code);

/*
 * 写表入口（vcodec_vp9.c）：每帧一次，把 DXVA 图像参数、片控制与一帧码流换
 * 成 VDPU381 的五段写表，写差分表并清计数区。原因码是本层自己的参数检查，
 * 与内核的拒绝码无关；布局、压缩头、跨帧状态、差分表与写表核对各层的原因
 * 经 REJ_LAYOUT、REJ_HDR、REJ_STATE、REJ_DELTA、REJ_WTAB 透传，字段名与取
 * 值保留该层的。
 */
#define VCODEC_VP9_OK                0u
#define VCODEC_VP9_REJ_INPUT_NULL    1u  /* 入参结构 In 为空 */
#define VCODEC_VP9_REJ_PIC_NULL      2u  /* 图像参数结构为空 */
#define VCODEC_VP9_REJ_PRIV_NULL     3u  /* 写表结构为空 */
#define VCODEC_VP9_REJ_SLICE_NULL    4u  /* 片数组为空或片数为 0 */
#define VCODEC_VP9_REJ_SLICE_COUNT   5u  /* 片数不是 1 */
#define VCODEC_VP9_REJ_SLICE_LOCATION 6u /* BSNALunitDataLocation 不是 0 */
#define VCODEC_VP9_REJ_SLICE_CHOP    7u  /* wBadSliceChopping 不是 0 */
#define VCODEC_VP9_REJ_STREAM_NULL   8u  /* 码流的 CPU 指针为空 */
#define VCODEC_VP9_REJ_STREAM_CAPACITY 9u /* 帧长或补零后的长度超过码流缓冲容量 */
#define VCODEC_VP9_REJ_SURFACE_NULL  10u /* 表面表为空 */
#define VCODEC_VP9_REJ_PERFRAME_NULL 11u /* 每帧块的 CPU 指针为空 */
#define VCODEC_VP9_REJ_PROFILE       12u /* profile 不是 0 或 2，码流里的 profile 是 1、3，或码流与 DXVA 的 profile 不同 */
#define VCODEC_VP9_REJ_BIT_DEPTH     13u /* 位深不是 profile 对应的 0 或 2，或码流的位深与 DXVA 不同 */
#define VCODEC_VP9_REJ_SUBSAMPLING   14u /* subsampling_x、subsampling_y 不全为 1，或码流的色彩空间是 RGB（4:4:4） */
#define VCODEC_VP9_REJ_EXTRA_PLANE   15u /* extra_plane 是 1 */
#define VCODEC_VP9_REJ_CUR_PIC       16u /* CurrPic 无效（Index7Bits 为 127） */
#define VCODEC_VP9_REJ_STREAM_MARKER 17u /* 帧标记不是二进制 10 */
#define VCODEC_VP9_REJ_SHOW_EXISTING 18u /* 码流的 show_existing_frame 是 1 */
#define VCODEC_VP9_REJ_SUPERFRAME    19u /* 码流末尾是超帧索引 */
#define VCODEC_VP9_REJ_HEADER_SIZE   20u /* 两个头大小为 0、之和超出帧长，或非压缩头装不下要核对的字段 */
#define VCODEC_VP9_REJ_LAYOUT        21u /* 缓冲布局拒绝了宽、高或行距 */
#define VCODEC_VP9_REJ_HDR           22u /* 压缩头解析不通过（越界或标记位非 0） */
#define VCODEC_VP9_REJ_STATE         23u /* 跨帧决策不通过（参考全部越出尺寸界、参考位深与本帧不同等） */
#define VCODEC_VP9_REJ_DELTA         24u /* 差分表写入不通过 */
#define VCODEC_VP9_REJ_WTAB          25u /* 写表的本地核对不通过 */
#define VCODEC_VP9_REJ_STATE_NULL    26u /* 跨帧状态 State 为空 */
#define VCODEC_VP9_REJ_SYNC_CODE     27u /* 帧内帧的同步码不是 0x49 0x83 0x42 */
#define VCODEC_VP9_REJ_FRAME_SIZE    28u /* 码流的帧尺寸与 DXVA 的 width、height 不同 */
#define VCODEC_VP9_REJ_FRAME_TYPE    29u /* 码流的 frame_type 或 intra_only 与 DXVA 不同 */
#define VCODEC_VP9_REJ_TOTAL         30u

/*
 * 出错的结果。Code 与返回值相同，为 VCODEC_VP9_OK 或原因码。Field 是出错的
 * 字段名，静态字符串，调用方原样打印；本层透传的各层原因带该层的字段名（布
 * 层的 "width"、"stride"，核对层的 "entry.reg"、"entry.value" 等）。Value 是
 * 字段的取值，无取值的原因写 0。成功时 Code 为 OK、Field 为 NULL、Value 为 0。
 *
 * Reg 只在 Code 为 VCODEC_VP9_REJ_WTAB 时有效，是出错条目的寄存器偏移。
 * SubCode 是透传层自己的原因码：WTAB 时是写表核对层的 VCODEC_WTAB_REJ_*（例
 * 如重复写同一偏移为 VCODEC_WTAB_REJ_DUP），LAYOUT、HDR、STATE、DELTA 时依
 * 次是 VCODEC_VP9_LAYOUT_REJ_*、VCODEC_VP9_HDR_REJ_*、VCODEC_VP9_STATE_REJ_*、
 * VCODEC_VP9_DELTA_REJ_*（例如压缩头的 SIZE 与 RANGE 字段名都是 "size"，靠
 * SubCode 区分）；其它原因码为 0。Expected 只在码流与 DXVA 不一致的拒绝
 * （Field 以 "stream." 开头的 PROFILE、BIT_DEPTH、FRAME_SIZE、FRAME_TYPE，以及
 * 字段名为 "ref_frame_coded_width"、"ref_frame_coded_height" 的
 * FRAME_SIZE）里有效：Value 是码流一侧的取值，Expected 是 DXVA 一侧的取值；
 * 其它原因码为 0。写表入口开始时把这三项清 0。
 */
typedef struct VCODEC_VP9_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
   uint32_t     Reg;
   uint32_t     SubCode;
   uint32_t     Expected;
} VCODEC_VP9_ERROR;

/*
 * 库内部用：把写表层的出错结果（vcodec_wtab.h 的 VCODEC_WTAB_ERROR）转成
 * VCODEC_VP9_ERROR：Code 为 VCODEC_VP9_REJ_WTAB，Field、Value、Reg 原样带回，
 * SubCode 取写表层的原因码。返回 VCODEC_VP9_REJ_WTAB；Err 可省（NULL）。
 */
struct VCODEC_WTAB_ERROR;
uint32_t
vcodec_vp9_reject_wtab (VCODEC_VP9_ERROR *Err,
                      const struct VCODEC_WTAB_ERROR *W);

/*
 * vcodec_vp9_build 的输入。
 *
 * Pic 与 Slices 是 DXVA 的图像参数与片表，只收一项片控制：帧长取
 * SliceBytesInBuffer，BSNALunitDataLocation 与 wBadSliceChopping 都须为 0。
 * StreamGpu、StreamCpu 与 StreamCapacity 是这一帧的码流缓冲，按 DXVA 的约定
 * 只放当前帧（帧标记到压缩数据结尾，前后不带容器的头与超帧索引）。帧长超过
 * StreamCapacity 时在读任何码流字节之前拒绝；本函数把帧尾补零到
 * align(帧长, 16) + 0x80，容量装不下补零后的长度时同样拒绝。Surfaces 是
 * 128 项的表面表。OutputStride 与 OutputHeight 是输出行距与对齐高度。
 * CtxGpu、SegMapGpu、RcbGpu 是解码器级的上下文块、段图块（两块的起点）与行
 * 缓冲块的 GPU 地址；PerFrameGpu 与 PerFrameCpu 是本帧每帧块的两处地址，差
 * 分表与计数区由本函数写进去（缺省表由 vcodec_vp9_ctx_init 预先写一次）。
 * ResvStart 与 ResvSize 是本进程的预留区，只用于本地核对。TimeoutThreshold
 * 为 0 时 reg032 按像素数分档，非 0 时原样写该值（故障用例写 1）。
 */
typedef struct VCODEC_VP9_BUILD_IN {
   const DXVA_PicParams_VP9   *Pic;
   const DXVA_Slice_VPx_Short *Slices;
   uint32_t                     SliceCount;
   uint32_t                     StreamGpu;
   uint8_t                     *StreamCpu;
   uint32_t                     StreamCapacity;
   const VCODEC_VP9_SURFACE    *Surfaces;
   uint32_t                     OutputStride;
   uint32_t                     OutputHeight;
   uint32_t                     CtxGpu;
   uint32_t                     SegMapGpu;
   uint32_t                     RcbGpu;
   uint32_t                     PerFrameGpu;
   uint8_t                     *PerFrameCpu;
   uint64_t                     ResvStart;
   uint64_t                     ResvSize;
   uint32_t                     TimeoutThreshold;
} VCODEC_VP9_BUILD_IN;

/*
 * 成功时的出参。Ctx 是本帧用的上下文号；CtxValid 为 1 表示 reg162 读该上下
 * 文、为 0 表示读缺省表；SegRotate 为 1 表示本帧轮换了段图；MissingMask 的
 * 位 0～2 是帧间帧 LAST、GOLDEN、ALTREF 的缺失位图（无效参考的亮度与 colmv
 * 地址已填当前帧的，行距、平面大小与编码宽高寄存器写 0，不拒绝，调用方逐位
 * 写日志）；RefDimMask 的位 0～2 是帧间帧 LAST、GOLDEN、ALTREF 越出尺寸界
 * （规范第 7.2.5 节）的位图，这些参考按缺失参考同样回退，调用方同样逐位写日
 * 志；两个位图互不包含。帧内帧不使用参考，两者恒为 0。失败时不填。
 */
typedef struct VCODEC_VP9_BUILD_OUT {
   uint32_t     Ctx;
   uint32_t     CtxValid;
   uint32_t     SegRotate;
   uint32_t     MissingMask;
   uint32_t     RefDimMask;
} VCODEC_VP9_BUILD_OUT;

/*
 * 每帧一次的图像级寄存器与入口：核对输入与码流、解压缩头、取跨帧决策、写
 * 差分表与计数区、填公共、参数、地址、POC 高位与统计五段（每个可写偏移都
 * 写；不写 0x380、内核自管的 0x028、0x02C、0x41C、0x424～0x430 与 POC 高位
 * 段全零），按偏移升序输出到 Priv，出表前按内核的规则核对一遍。码流的非压缩
 * 头只读到帧尺寸为止：profile、位深与帧尺寸须与 DXVA 一致（硬件按码流自己
 * 解析，库按 DXVA 核对缓冲）。全部核对、压缩头、跨帧决策与写表都通过之后才
 * 写码流补零区、计数区与差分表，任何拒绝都不改这三处。只在成功时更新
 * State：出表核对通过后本函数调 vcodec_vp9_state_commit 落本帧状态；任何
 * 一步失败都不改 State，调用方把解码器当作"等关键帧"（提交在库之外，提交
 * 失败同样按等关键帧处理）。State 为空返回 VCODEC_VP9_REJ_STATE_NULL。Err
 * 可省（NULL），Out 可省（NULL）。
 */
uint32_t
vcodec_vp9_build (const VCODEC_VP9_BUILD_IN *In, VCODEC_VP9_STATE *State,
                  RKG_VID_SUB_PRIV *Priv, VCODEC_VP9_BUILD_OUT *Out,
                  VCODEC_VP9_ERROR *Err);

/* 原因码的短名（OK、SLICE_CHOP、WTAB 等）；未知码返回 "?"。 */
const char *
vcodec_vp9_reason_name (uint32_t Code);

#endif /* VCODEC_VP9_H */
