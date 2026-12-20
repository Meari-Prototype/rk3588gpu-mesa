/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-REG-AV1

/*
 * AV1 解码寄存器库的接口（VDPU981）：纯 C，只包含 C 标准头、<windows.h>、
 * <dxva.h> 与 rk3588gpu_wddm.h；不分配内存，不写日志，没有全局可写状态，
 * 可重入。出错时返回原因码，出参给出字段名与取值。
 *
 * 本头现有缓冲布局、CDF、表面表与跨帧推导、序列与帧头参数段、tile 段、分段与
 * 环路滤波段、CDEF 与环路恢复段、参考帧段、运动矢量投影段、全局运动段、胶片
 * 颗粒段、后处理器输出段与入口十三组：
 * 内部参考表面、后处理器输出、解码器级块、每作业块与码流长度；默认 CDF 的硬件
 * 布局与组装，每参考帧 CDF 的 prepare 与 finish；按纹理号的表面表、表面提交与
 * 五个跨帧取值；按寄存器号累积的写表值与本段写入的字段；tile 信息块、tile 的
 * 寄存器字段与码流起点；每段的参数与环路滤波的参数、段图读地址；CDEF 的开关与
 * 强度、环路恢复的方式与单位、五类行缓冲的地址；七个参考的地址、编码宽高与
 * 缩放、符号位、参考帧数与 skip 模式的两个参考；三组投影的参考、开关与偏移；
 * 七个参考的全局运动参数（缓冲保留 wmtype 与 wmmat，旋转缩放与仿射越界时四个 shear
 * 参数写 -32768 哨兵）、shear 的四个参数与运动方式；
 * 高斯序列、随机数、亮度
 * 与色度颗粒块、AR 滤波、scaling LUT、缓冲打包与颗粒寄存器；后处理器输出的
 * 格式、两个尺寸、行距、亮度与色度地址；入口的输入、出参、写表与地址标志。
 * 逐项算式的依据见
 * rk3588gpu-win/docs/video/decode-regs/av1/reference.md，许可见 av1/design.md 的“许可”一节。
 */

#ifndef VCODEC_AV1_H
#define VCODEC_AV1_H

#include <stdint.h>
#include <string.h>
#include <windows.h>
#include <dxva.h>

#include "rk3588gpu_wddm.h"
#include "vcodec_layout.h"
#include "vdpu981_regs.h"

/* 位深：8 位与 10 位。原生参考表面是 4×4 分块格式（8 位 NV12_4L4、10 位
 * NV15_4L4），10 位不是 P010。 */
#define VCODEC_AV1_BIT_DEPTH_8        8u
#define VCODEC_AV1_BIT_DEPTH_10       10u

/* 尺寸界：宽、高各不小于 64；宽不超过 7680、高不超过 4320。手册 5.4.6 节表 5-16
 * 给 VDPU981 的支持尺寸是 64x64 到 7680x4320、步长 16 像素，5.1.1 节也写最大
 * 7680x4320（4K 60fps 是 3840x2160 的帧率档）[参考:
 * ext-src/rk3588-trm/text/part1-ch05-vpu.txt:1230-1258、:55-57]。主线只开到
 * FMT_4K_WIDTH、FMT_4K_HEIGHT（4096x2304），那是 hantro 的通用 4K 尺寸常量、
 * V4L2 队列登记的上限，不是芯片上限 [参考:
 * ext-src/linux-mainline-video/drivers/media/platform/verisilicon/hantro_hw.h:35-36]。
 * 步长 16 是尺寸颗粒（内部参考表面按 16 对齐），宽高本身不要求是 16 的倍数。
 * 建解码器与 vcodec_av1_layout 的缓冲分配下界仍是 64；AV1 规范 5.9.8 与 MPP
 * 允许逐帧的最小宽高是 16，帧级核对用 VCODEC_AV1_FRAME_MIN_DIM。 */
#define VCODEC_AV1_MIN_DIM            64u
#define VCODEC_AV1_FRAME_MIN_DIM      16u
#define VCODEC_AV1_MAX_WIDTH          7680u
#define VCODEC_AV1_MAX_HEIGHT         4320u

/*
 * 帧类型：标准 DXVA 的 format.frame_type 取 0～3。KEY 与 INTRA_ONLY 是帧内
 * 帧；错误恢复的帧间帧（INTER 与 SWITCH）不是帧内帧，虽然它们的
 * primary_ref_frame 也是 7。
 */
#define VCODEC_AV1_FRAME_TYPE_KEY        0u
#define VCODEC_AV1_FRAME_TYPE_INTER      1u
#define VCODEC_AV1_FRAME_TYPE_INTRA_ONLY 2u
#define VCODEC_AV1_FRAME_TYPE_SWITCH     3u

/* primary_ref_frame 的 7 表示没有 primary reference（帧内帧与错误恢复帧必为
 * 7）。此时不用参考帧的 CDF，用默认表。 */
#define VCODEC_AV1_PRIMARY_REF_NONE   7u

/* 解码器配置的最大 tile 列数：1～64。行缓冲的大小按这个数算，每帧实际的 tile
 * 列数不超过它。 */
#define VCODEC_AV1_MAX_TILE_COLS      64u

/*
 * 内部参考表面（4×4 分块格式）：亮度在偏移 0，色度紧接亮度，mv 区从
 * align(亮度加色度, 64) 开始。整块按 4 KiB 对齐，供调用方按一块分配。
 *
 * 亮度按 16 对齐的宽高算：一行的字节数 = align(align(宽, 16) × 位深, 128) / 8，
 * 行数 = align(高, 16)，亮度 = 两者之积，色度 = 亮度的一半。主线按 V4L2 的尺寸
 * 步长 16 对齐宽高后算宽 × 高 × 位深 / 8，MPP 按 align(宽 × 位深, 128) / 8 与
 * align(高, 16) 算；本库取两者中较大的一式（10 位时两式不同，8 位时相同）。
 * 这样亮度总是 256 字节的倍数，色度起点与 mv 区起点都对齐。按原始宽高算时
 * 66×66 的色度起点在亮度之后 4356 字节，只按 4 字节对齐，比两份参考实现的
 * 亮度区小；硬件按对齐后的尺寸写分块行时会写进色度区。
 *
 * mv 区每个方向比超块数多算一个（MPP 的较大算式），每个超块 384 字节
 * （24 × 128 / 8），两个方向各一份（×2），按 16 字节对齐；另加 512 字节，
 * 与主线 mv 区的算式相同。
 */
#define VCODEC_AV1_REF_ALIGN          4096u
#define VCODEC_AV1_REF_DIM_ALIGN      16u
#define VCODEC_AV1_REF_ROW_BITS_ALIGN 128u
#define VCODEC_AV1_REF_MV_OFFSET_ALIGN 64u
#define VCODEC_AV1_REF_MV_BLOCK_SIZE  384u
#define VCODEC_AV1_REF_MV_ALIGN       16u
#define VCODEC_AV1_REF_MV_GUARD       512u

/*
 * 后处理器输出的格式：取值是硬件的 pp_out_format，P010 为 1、NV12 为 3。
 * 行距须是 16 的倍数且不小于亮度一行的字节宽（NV12 为宽、P010 为宽 × 2）；
 * 色度起点 = 行距 × 对齐高度。对齐高度须是 8 的倍数且不小于 align(高, 8)。
 */
#define VCODEC_AV1_PP_FORMAT_P010     1u
#define VCODEC_AV1_PP_FORMAT_NV12     3u
#define VCODEC_AV1_PP_STRIDE_ALIGN    16u
#define VCODEC_AV1_PP_HEIGHT_ALIGN    8u

/*
 * 解码器级块：五类行缓冲、全局运动、tile 信息、颗粒、MC 同步与全 0 段图区。各段
 * 按 4 KiB 对齐，偏移由本库自定。行缓冲的每个 tile 列一份，大小按高度与位深算；
 * 全 0 段图区与同一布局的内部参考表面的 mv 区一样大；其余各段是定长。
 *
 * 全局运动 7 × 32 = 224 字节，按 2048 取整；tile 信息 128 × 16 = 2048；
 * 颗粒缓冲 256 × 3 + 64 × 64 × 2 + 32 × 32 × 2 × 2 = 13,056 字节，按 2048
 * 取整为 14,336；MC 同步 4096（两块地址寄存器指向同一块）。
 *
 * 全 0 段图区：primary ref 的 MI 网格与本帧不同时，规范 6.8.2 的
 * load_previous_segment_ids 规定上一帧的段号全部按 0 处理。入口这时让段图读地址
 * （寄存器 81）指向这一区，并在这一帧把它清 0；硬件只读这一区、不写它。调用方按
 * Dec.Size 分配即可，不需要自己清 0。
 */
#define VCODEC_AV1_DEC_ALIGN          4096u
#define VCODEC_AV1_ROW_ALIGN          128u
#define VCODEC_AV1_GLOBAL_MODEL_SIZE  2048u
#define VCODEC_AV1_TILE_INFO_SIZE     2048u
#define VCODEC_AV1_FILM_GRAIN_SIZE    14336u
#define VCODEC_AV1_MC_SYNC_SIZE       4096u

/*
 * 每作业块：CDF 输入表与输出表各 12,288 字节（主表 12,256 字节，按 2048
 * 取整）。两段按 4 KiB 对齐。
 */
#define VCODEC_AV1_JOB_ALIGN          4096u
#define VCODEC_AV1_CDF_TABLE_SIZE     12288u

/* 布局的原因码：本层的参数检查，与内核的作业校验无关。 */
#define VCODEC_AV1_LAYOUT_OK              0u
#define VCODEC_AV1_LAYOUT_REJ_SIZE_MIN    1u   /* 宽或高小于 64 */
#define VCODEC_AV1_LAYOUT_REJ_SIZE_MAX    2u   /* 宽超过 7680 或高超过 4320 */
#define VCODEC_AV1_LAYOUT_REJ_BIT_DEPTH   3u   /* 位深不是 8 或 10 */
#define VCODEC_AV1_LAYOUT_REJ_TILE_COLS   4u   /* tile 列数不是 1～64 */
#define VCODEC_AV1_LAYOUT_REJ_PP_FORMAT   5u   /* 输出格式不是 NV12 或 P010 */
#define VCODEC_AV1_LAYOUT_REJ_STRIDE      6u   /* 行距不是 16 的倍数 */
#define VCODEC_AV1_LAYOUT_REJ_STRIDE_SMALL 7u  /* 行距小于亮度一行的字节宽 */
#define VCODEC_AV1_LAYOUT_REJ_HEIGHT_ALIGN 8u  /* 对齐高度不是 8 的倍数 */
#define VCODEC_AV1_LAYOUT_REJ_HEIGHT_SMALL 9u  /* 对齐高度小于 align(高, 8) */
#define VCODEC_AV1_LAYOUT_REJ_TOTAL       10u

/* 一块缓冲的偏移与大小（字节）。偏移相对所属块的起点。 */
typedef struct VCODEC_AV1_BLOCK {
   uint64_t     Offset;
   uint64_t     Size;
} VCODEC_AV1_BLOCK;

/*
 * 内部参考表面（4×4 分块）：亮度、色度的起点与大小，mv 区的起点与大小，整块
 * 按 4 KiB 对齐后的总长。宽、高、位深原样带回。色度是亮度的一半。
 */
typedef struct VCODEC_AV1_REF_SURFACE {
   uint32_t     Width;
   uint32_t     Height;
   uint32_t     BitDepth;
   uint64_t     LumaSize;
   uint64_t     ChromaOffset;
   uint64_t     ChromaSize;
   uint64_t     MvOffset;
   uint64_t     MvSize;
   uint64_t     Size;
} VCODEC_AV1_REF_SURFACE;

/*
 * 后处理器输出：格式、亮度一行的字节宽、行距、对齐高度、亮度与色度平面的大
 * 小与起点、整个表面的大小。色度起点 = 行距 × 对齐高度，色度是高的一半。
 */
typedef struct VCODEC_AV1_PP_OUT {
   uint32_t     Format;
   uint32_t     ByteWidth;
   uint32_t     Stride;
   uint32_t     HeightAligned;
   uint64_t     YSize;
   uint64_t     ChromaOffset;
   uint64_t     ChromaSize;
   uint64_t     Size;
} VCODEC_AV1_PP_OUT;

/*
 * 解码器级块：五类行缓冲（每个 tile 列一份）、全局运动、tile 信息、颗粒、
 * MC 同步、全 0 段图区，各段的块内偏移与大小，以及整块的大小（含全 0 段图区）。
 * 全 0 段图区排在 MC 同步之后；它的成员放在结构末尾。
 */
typedef struct VCODEC_AV1_DEC_BLOCK {
   VCODEC_AV1_BLOCK DbData;
   VCODEC_AV1_BLOCK DbCtrl;
   VCODEC_AV1_BLOCK Cdef;
   VCODEC_AV1_BLOCK Sr;
   VCODEC_AV1_BLOCK Lr;
   VCODEC_AV1_BLOCK GlobalModel;
   VCODEC_AV1_BLOCK TileInfo;
   VCODEC_AV1_BLOCK FilmGrain;
   VCODEC_AV1_BLOCK McSync;
   uint64_t     Size;
   VCODEC_AV1_BLOCK SegMapZero;
} VCODEC_AV1_DEC_BLOCK;

/* 每作业块：CDF 输入表与输出表的块内偏移与大小，以及整块的大小。 */
typedef struct VCODEC_AV1_JOB_BLOCK {
   VCODEC_AV1_BLOCK CdfIn;
   VCODEC_AV1_BLOCK CdfOut;
   uint64_t     Size;
} VCODEC_AV1_JOB_BLOCK;

/*
 * AV1 的一整份布局。TileCols 是解码器配置的最大 tile 列数，行缓冲按它放大。
 * StreamLength 是这一帧 tile 数据的字节数；StreamSize 是按 16 字节对齐后的
 * 缓冲长度，调用方按 StreamSize 分配并把 StreamLength 之后的字节清 0。
 */
typedef struct VCODEC_AV1_LAYOUT {
   uint32_t     Width;
   uint32_t     Height;
   uint32_t     BitDepth;
   uint32_t     TileCols;
   VCODEC_AV1_REF_SURFACE Ref;
   VCODEC_AV1_PP_OUT Pp;
   VCODEC_AV1_DEC_BLOCK Dec;
   VCODEC_AV1_JOB_BLOCK Job;
   uint32_t     StreamLength;
   uint64_t     StreamSize;
} VCODEC_AV1_LAYOUT;

/*
 * 算一份 AV1 布局。Width、Height 是图像的像素尺寸；BitDepth 取 8 或 10；
 * TileCols 是解码器配置的最大 tile 列数（1～64）；OutputFormat 取
 * VCODEC_AV1_PP_FORMAT_NV12 或 VCODEC_AV1_PP_FORMAT_P010；OutputStride 是
 * 后处理器输出的行距（字节）；OutputHeightAligned 是按 8 行对齐后的输出高度；
 * StreamLength 是这一帧 tile 数据的字节数。返回 VCODEC_AV1_LAYOUT_OK 或原因
 * 码，Err 可省（NULL）；Out 可省（NULL），省时只做参数核对。
 */
uint32_t
vcodec_av1_layout (uint32_t Width, uint32_t Height, uint32_t BitDepth,
                   uint32_t TileCols, uint32_t OutputFormat,
                   uint32_t OutputStride, uint32_t OutputHeightAligned,
                   uint32_t StreamLength, VCODEC_AV1_LAYOUT *Out,
                   VCODEC_LAYOUT_ERROR *Err);

/* 布局原因码的短名（SIZE_MIN、STRIDE_SMALL 等）；未知码返回 "?"。 */
const char *
vcodec_av1_layout_reason_name (uint32_t Code);

/*
 * 后处理器输出的布局：vcodec_av1_layout 的后处理器部分单独给出，供入口按每帧的
 * 输出尺寸核对。Width 是后处理器写出的宽（超分辨率时是放大后的宽，即 DXVA 的
 * width），Height 是图像的高；其余三项与 vcodec_av1_layout 的同名参数相同。核对
 * 输出格式、行距是 16 的倍数且不小于亮度一行的字节宽、对齐高度是 8 的倍数且不小于
 * align(Height, 8)。返回 VCODEC_AV1_LAYOUT_OK 或布局的原因码（PP_FORMAT、STRIDE、
 * STRIDE_SMALL、HEIGHT_ALIGN、HEIGHT_SMALL）；Out 可省（NULL），Err 可省（NULL）。
 */
uint32_t
vcodec_av1_pp_layout (uint32_t Width, uint32_t Height, uint32_t OutputFormat,
                      uint32_t OutputStride, uint32_t OutputHeightAligned,
                      VCODEC_AV1_PP_OUT *Out, VCODEC_LAYOUT_ERROR *Err);

/* 码流缓冲的长度：tile 数据的字节数按 16 字节向上对齐。 */
static inline uint64_t
vcodec_av1_stream_size (uint32_t StreamLength)
{
   return ((uint64_t)StreamLength + VCODEC_LAYOUT_STREAM_ALIGN - 1u) /
          VCODEC_LAYOUT_STREAM_ALIGN * VCODEC_LAYOUT_STREAM_ALIGN;
}

/*
 * 默认 CDF 的硬件布局（VDPU981）。结构体的字段次序与各字段的维数就是硬件在
 * 输入表、输出表里读写的布局：主表 12,256 字节（6,128 个 u16），MV 区在主表内
 * 偏移 2,192；MV 组另可单独存放，138 字节（69 个 u16）。每个 CDF 只存概率，
 * 不留 libaom 的末尾 0 与计数器。
 *
 * 字段名按 AV1 的概念自定，与源表（主线 BSD-2 的数据表）一一对应；结构体本身
 * 是照 MPP common/av1d_common.h（Apache-2.0 OR MIT）的字段大小与次序核对的
 * 硬件事实，没有复制它的代码。默认数据由 vcodec_av1_cdf_import.py 生成到
 * vcodec_av1_cdf_data.c。
 */
#define VCODEC_AV1_CDF_MAIN_SIZE    12256u  /* 主表的字节数，sizeof(MAIN) */
#define VCODEC_AV1_CDF_MV_SIZE      138u    /* 一组 MV CDF 的字节数 */
#define VCODEC_AV1_CDF_MV_OFFSET    2192u   /* Mv 字段在主表内偏移 */
#define VCODEC_AV1_CDF_COPY_SIZE    12544u  /* 主表加两组 MV，按 64 对齐 */

/*
 * 表面表里每份 CDF 副本的内部布局：主表在前，其后是普通 MV 组与 intrabc 组。
 * 有内容的字节是 12,532，副本按 64 字节对齐到 12,544（末尾 12 字节是填充，
 * 读写都跳过）。主表里的 MV 区与普通 MV 组在解码后保持一致，帧内帧的 intrabc
 * 组另存一份。副本的地址由调用方按 64 字节对齐分配。
 */
#define VCODEC_AV1_CDF_COPY_MV_OFFSET      12256u  /* 普通 MV 组在副本内偏移 */
#define VCODEC_AV1_CDF_COPY_INTRABC_OFFSET 12394u  /* intrabc 组在副本内偏移 */
#define VCODEC_AV1_CDF_COPY_DATA_SIZE      12532u  /* 有内容的字节数 */

#define VCODEC_AV1_CDF_Q_CTX_COUNT  4u      /* base_q_idx 的四个档 */

/* MV CDF 的一组：普通 MV 与 intrabc 各一组，两组默认值相同。 */
typedef struct VCODEC_AV1_MV_CDF {
   uint16_t     Joint[3];                  /* 关节，4 个符号 */
   uint16_t     Sign[2];
   uint16_t     Class[2][10];              /* 垂直、水平两个分量 */
   uint16_t     Class0Fp[2][2][3];
   uint16_t     Fp[2][3];
   uint16_t     Class0Hp[2];
   uint16_t     Hp[2];
   uint16_t     Class0[2];
   uint16_t     Bits[2][10];
} VCODEC_AV1_MV_CDF;

/*
 * 默认主表的硬件布局：字段按硬件读写的次序排列，维数的含义按字段名后的注释。
 * 保留区（Reserved）的取值是 0，调用方不要读。
 */
typedef struct VCODEC_AV1_CDF_MAIN {
   uint16_t     Partition[13][16];         /* 13 个上下文 × 16；第 0 行含 LR 3 张 */
   uint16_t     KfYMode[5][5][12];          /* 帧内帧亮度方式 */
   uint16_t     SegmentPred[3];
   uint16_t     SegmentTree[3][7];          /* 空间预测的段树 */
   uint16_t     Mbskip[3];
   uint16_t     DeltaQ[3];
   uint16_t     DeltaLfMulti[4][3];
   uint16_t     DeltaLf[3];
   uint16_t     SkipMode[3];
   uint16_t     VarTxPart[22][1];
   uint16_t     TxSize[4][3][2];
   uint16_t     IfYMode[4][12];             /* 帧间帧亮度方式 */
   uint16_t     UvMode[2][13][13];
   uint16_t     IntraInter[4];
   uint16_t     CompInter[5];
   uint16_t     SingleRef[3][6];
   uint16_t     CompRefType[5][1];
   uint16_t     UniCompRef[3][3][1];
   uint16_t     CompRef[3][3];
   uint16_t     CompBwdRef[3][2];
   uint16_t     NewMv[6];
   uint16_t     ZeroMv[2];
   uint16_t     RefMv[9];
   uint16_t     Drl[3];
   uint16_t     InterpFilter[16][2];
   VCODEC_AV1_MV_CDF Mv;                    /* 主表内的偏移 2,192 */
   uint16_t     Obmc[22];
   uint16_t     MotionMode[22][2];
   uint16_t     InterCompoundMode[15][7];
   uint16_t     CompoundType[22][1];
   uint16_t     InterIntra[4];
   uint16_t     InterIntraMode[4][3];
   uint16_t     WedgeInterIntra[22];
   uint16_t     WedgeIdx[22][15];
   uint16_t     PaletteYMode[7][3][1];
   uint16_t     PaletteUvMode[2][1];
   uint16_t     PaletteYSize[7][6];
   uint16_t     PaletteUvSize[7][6];
   uint16_t     CflSign[7];
   uint16_t     CflAlpha[6][15];
   uint16_t     IntraBc[1];
   uint16_t     AngleDelta[8][6];
   uint16_t     FilterIntraMode[4];
   uint16_t     FilterIntra[22];
   uint16_t     CompGroupIdx[7][1];
   uint16_t     CompoundIdx[6][1];
   uint16_t     Reserved0[14];
   uint16_t     PaletteYColorIndex[18][8];
   uint16_t     PaletteUvColorIndex[18][8];
   uint16_t     TxTypeIntra0[4][13][8];
   uint16_t     TxTypeIntra1[4][13][4];
   uint16_t     TxTypeInter[2][4][16];
   uint16_t     TxbSkip[5][13][1];
   uint16_t     EobExtra[5][2][9][1];
   uint16_t     Reserved1[5];
   uint16_t     EobFlag16[2][2][4];
   uint16_t     EobFlag32[2][2][8];
   uint16_t     EobFlag64[2][2][8];
   uint16_t     EobFlag128[2][2][8];
   uint16_t     EobFlag256[2][2][8];
   uint16_t     EobFlag512[2][2][16];
   uint16_t     EobFlag1024[2][2][16];
   uint16_t     CoeffBaseEob[5][2][4][2];
   uint16_t     CoeffBase[5][2][42][4];
   uint16_t     DcSign[2][3][1];
   uint16_t     Reserved2[2];
   uint16_t     CoeffBr[5][2][21][4];
   uint16_t     Reserved3[16];
} VCODEC_AV1_CDF_MAIN;

/*
 * base_q_idx 的档：不超过 20 取 0、不超过 60 取 1、不超过 120 取 2，其余取 3。
 * 四次比对的次序固定；返回 0～3。
 */
uint32_t
vcodec_av1_cdf_q_ctx (uint32_t BaseQIndex);

/*
 * 组装默认主表：清 0 整份结构，按 BaseQIndex 选档放入系数表，放入其余默认表
 * 与普通 MV 组。Out 不能为空。同一入参的结果逐字节相同。
 */
void
vcodec_av1_cdf_default_main (uint32_t BaseQIndex, VCODEC_AV1_CDF_MAIN *Out);

/*
 * 组装默认的普通 MV 组与 intrabc MV 组。两者的默认值相同（AOM 的默认表只有
 * 一组），但硬件把它们放在输入表里的不同位置，所以分开取用。Out 不能为空。
 * 同一入参的结果逐字节相同。
 */
void
vcodec_av1_cdf_default_mv (VCODEC_AV1_MV_CDF *Out);

void
vcodec_av1_cdf_default_intrabc (VCODEC_AV1_MV_CDF *Out);

/*
 * 组装本作业的 CDF 输入表：InTable 是 12,288 字节的缓冲，只写前 12,256 字节
 * 的主表，末尾 32 字节的填充不动。
 *
 * Pp 的 primary_ref_frame 为 7 或 SrcCdf 为空时，按 Pp 的
 * quantization.base_qindex 选档用默认表；否则 SrcCdf 是 primary ref 那一帧的
 * 副本，取它的主表。帧内帧（frame_type 为 KEY 或 INTRA_ONLY）把输入表的 MV 区
 * 换成源的 intrabc 组，其余帧用源的普通 MV 组；默认表的组取默认值。
 *
 * Pp 与 InTable 不能为空；SrcCdf 可省（NULL）。
 */
void
vcodec_av1_cdf_prepare (const DXVA_PicParams_AV1 *Pp, const uint8_t *SrcCdf,
                        uint8_t *InTable);

/*
 * 解码完成后把输出表取回到本帧表面的副本：OutTable 是 12,288 字节的缓冲，只读
 * 前 12,256 字节的主表；DstCdf 是 12,544 字节的副本，写前 12,532 字节，末尾的
 * 填充不动。
 *
 * Pp 的 coding.disable_frame_end_update_cdf 为 1 时本帧副本取源（SrcCdf 与
 * 源的判定同 prepare；源为默认表时按 base_qindex 组装）。为 0 时主表取输出表；
 * 帧内帧把输出表的 MV 区存为副本的 intrabc 组、主表的 MV 区与普通 MV 组取源，
 * 其余帧把输出表的 MV 区存为主表的 MV 区与普通 MV 组、intrabc 组取源。
 *
 * Pp 与 OutTable、DstCdf 不能为空；SrcCdf 可省（NULL）。
 */
void
vcodec_av1_cdf_finish (const DXVA_PicParams_AV1 *Pp, const uint8_t *SrcCdf,
                       const uint8_t *OutTable, uint8_t *DstCdf);

/*
 * 表面表与跨帧推导（vcodec_av1_state.c）：标准 DXVA 不给每个参考帧解码时的
 * order hint、OrderHints[8]、frame_type 与 mi 尺寸，也不给 ref_frame_sign_bias、
 * skip_mode_frame[2]、coded_lossless、last_active_seg 与 preskip_segid。前一组由
 * 调用方按纹理号跨帧保存，后一组由本层按规范从 DXVA 参数与表面表推导。
 *
 * 表面表由调用方按 128 个纹理号提供；库不分配、不写日志、没有全局可写状态，
 * 跨帧状态只在这张表与各表面的 CDF 副本里。算式与依据见
 * rk3588gpu-win/docs/video/decode-regs/av1/reference.md 第 4 节，小节与取值见
 * av1/design.md 的“表面表与跨帧推导”一节。
 */

/* 表面表的项数、纹理号的无效值、DPB 槽与每帧参考数、段与 feature 的上界。 */
#define VCODEC_AV1_SURFACE_COUNT      128u
#define VCODEC_AV1_INVALID_TEXTURE    0xFFu
#define VCODEC_AV1_NUM_REF_FRAMES     8u
#define VCODEC_AV1_REFS_PER_FRAME     7u
#define VCODEC_AV1_MAX_SEGMENTS       8u
#define VCODEC_AV1_SEG_LVL_MAX        8u

/*
 * 编码宽度：超分辨率时是水平下采样后的宽（规范 5.9.8 的 FrameWidth），不缩放时
 * 等于 DXVA 的 width。DXVA 的 width 在超分辨率时是放大后的宽（UpscaledWidth）。
 * 分母只收 9～16；coding.superres 为 0 或分母不在 9～16 时按不缩放处理（8 是规范
 * 里不启用超分辨率时的分母）。下界是 min(16, 放大宽度)。Pp 不能为空。
 */
static inline uint32_t
vcodec_av1_coded_width (const DXVA_PicParams_AV1 *Pp)
{
   uint32_t Up = Pp->width;
   uint32_t Denom = Pp->superres_denom;
   uint32_t Down;

   if (!Pp->coding.superres || Up == 0u || Denom < 9u || Denom > 16u)
      return Up;
   Down = (uint32_t)(((uint64_t)Up * 8u + Denom / 2u) / Denom);
   if (Down < 16u)
      Down = (Up < 16u) ? Up : 16u;
   return Down;
}

/*
 * 本帧的 MI 网格（规范 5.9.9 compute_image_size），单位是 4 个像素：
 * MiCols = 2 × ((编码宽 + 7) >> 3)，MiRows = 2 × ((高 + 7) >> 3)。宽用编码宽：
 * 超分辨率时是水平下采样后的宽。表面表的 MiCols、MiRows 与运动矢量投影、段图读取
 * 的尺寸比较都用这一口径。Pp 不能为空。
 */
static inline uint32_t
vcodec_av1_mi_cols (const DXVA_PicParams_AV1 *Pp)
{
   return (uint32_t)(2u * (((uint64_t)vcodec_av1_coded_width(Pp) + 7u) >> 3));
}

static inline uint32_t
vcodec_av1_mi_rows (const DXVA_PicParams_AV1 *Pp)
{
   return (uint32_t)(2u * (((uint64_t)Pp->height + 7u) >> 3));
}

/* 分段 feature 的编号，与 DXVA 的 feature_mask 位序相同：量化的差值、四个
 * 平面的滤波级差值、参考帧、跳过、全局运动。 */
#define VCODEC_AV1_SEG_LVL_ALT_Q      0u
#define VCODEC_AV1_SEG_LVL_ALT_LF_Y_V 1u
#define VCODEC_AV1_SEG_LVL_ALT_LF_Y_H 2u
#define VCODEC_AV1_SEG_LVL_ALT_LF_U   3u
#define VCODEC_AV1_SEG_LVL_ALT_LF_V   4u
#define VCODEC_AV1_SEG_LVL_REF_FRAME  5u
#define VCODEC_AV1_SEG_LVL_REF_SKIP   6u
#define VCODEC_AV1_SEG_LVL_REF_GLOBALMV 7u

/* order_hint_bits 的有效范围：0 表示不启用 order hint，最大 8。 */
#define VCODEC_AV1_ORDER_HINT_BITS_MAX 8u

/* 参考帧类型的编号：INTRA 为 0、LAST 为 1、ALTREF 为 7。 */
#define VCODEC_AV1_REF_INTRA   0u
#define VCODEC_AV1_REF_LAST    1u
#define VCODEC_AV1_REF_ALTREF  7u

/*
 * 表面表的一项，调用方按纹理号（CurrPicTextureIndex 与
 * RefFrameMapTextureIndex 的取值）记 128 项。地址与 CDF 副本由调用方分配并
 * 维护；Valid 由 vcodec_av1_surface_commit 在提交成功后置 1，调用方为该表面
 * 重新分配（尺寸变化）时须把它清 0。OrderHints[8] 按参考帧类型 0～7，[0]
 * 恒为 0。MiCols、MiRows 是规范 compute_image_size 的 MI 网格尺寸，单位是
 * 4 个像素：2 × ceil(宽 / 8) 与 2 × ceil(高 / 8)。
 *
 * Width、Height 是提交时写入的参考表面宽高：宽取 DXVA 的 width，超分辨率时
 * 是放大后的宽（VDPU981 写入 DPB 的是放大后的宽度），不是水平下采样后的编码宽；
 * MiCols、MiRows 仍按编码宽高算。下一帧作为参考时，REF_WIDTH / REF_HOR_SCALE 的
 * 缩放按这里的宽高算。
 */
typedef struct VCODEC_AV1_SURFACE {
   uint64_t     LumaAddr;       /* 内部参考亮度的 GPU 地址 */
   uint64_t     ChromaAddr;     /* 内部参考色度的 GPU 地址 */
   uint64_t     MvAddr;         /* 内部参考 mv 区的 GPU 地址 */
   uint32_t     Width;          /* 最近一次解码的宽（超分时是放大后的宽） */
   uint32_t     Height;         /* 最近一次解码的高 */
   uint32_t     BitDepth;       /* 最近一次解码的位深，8 或 10 */
   uint32_t     FrameType;      /* 最近一次解码的 frame_type，0～3 */
   uint32_t     OrderHint;      /* 该帧自己的 order hint */
   uint32_t     OrderHints[8];  /* 该帧解码时各参考帧的 order hint */
   uint32_t     MiCols;         /* MI 列数 */
   uint32_t     MiRows;         /* MI 行数 */
   uint32_t     Valid;          /* 最近一次解码已提交且尺寸相同 */
   uint8_t     *Cdf;            /* 12,544 字节 CDF 副本的 CPU 指针，可为 NULL */
} VCODEC_AV1_SURFACE;

/* 表面表本体：调用方给 128 项的一段内存，库只按纹理号读写其中一项。 */
typedef VCODEC_AV1_SURFACE VCODEC_AV1_SURFACE_TABLE[VCODEC_AV1_SURFACE_COUNT];

/*
 * 一个表面能否作为参考：纹理号有效、已提交、三个地址都不为 0。参考帧段与
 * 运动矢量投影段用同一个判定。纹理号越界时返回 0。
 */
static inline uint32_t
vcodec_av1_ref_usable (const VCODEC_AV1_SURFACE *Surfaces, uint32_t Tex)
{
   if (Tex >= VCODEC_AV1_SURFACE_COUNT)
      return 0u;
   if (!Surfaces[Tex].Valid)
      return 0u;
   if (Surfaces[Tex].LumaAddr == 0u || Surfaces[Tex].ChromaAddr == 0u ||
       Surfaces[Tex].MvAddr == 0u)
      return 0u;
   return 1u;
}

/*
 * primary ref 那一帧的纹理号，即本帧 CDF 的来源；用默认 CDF 时返回
 * VCODEC_AV1_INVALID_TEXTURE。primary_ref_frame 不小于 7（7 是 PRIMARY_REF_NONE）、
 * frame_refs[primary_ref_frame].Index 不在 0～7、该槽的纹理号不在 0～127、该表面
 * Valid 为 0（没有提交过或已作废）时都用默认 CDF。入口的出参 PrimaryRefTexture 与
 * DefaultCdf 按它给出；调用方取 CDF 副本时用同一个判定。Pp 与 Surfaces 不能为空。
 */
static inline uint32_t
vcodec_av1_primary_ref_texture (const DXVA_PicParams_AV1 *Pp,
                                const VCODEC_AV1_SURFACE *Surfaces)
{
   uint32_t Slot, Tex;

   if (Pp->primary_ref_frame >= VCODEC_AV1_REFS_PER_FRAME)
      return VCODEC_AV1_INVALID_TEXTURE;
   Slot = Pp->frame_refs[Pp->primary_ref_frame].Index;
   if (Slot >= VCODEC_AV1_NUM_REF_FRAMES)
      return VCODEC_AV1_INVALID_TEXTURE;
   Tex = Pp->RefFrameMapTextureIndex[Slot];
   if (Tex >= VCODEC_AV1_SURFACE_COUNT || !Surfaces[Tex].Valid)
      return VCODEC_AV1_INVALID_TEXTURE;
   return Tex;
}

/*
 * 一帧的跨帧推导结果，每次调用 vcodec_av1_state_derive 重写一次。
 * RefFrameSignBias 与 OrderHints 按参考帧类型 0～7：[0] 恒 0，[1～7] 是
 * LAST～ALTREF。RefOrderHints 按 DPB 槽 0～7 重建 RefOrderHint[]，无效槽为 0，
 * RefValidMask 的位 j 表示槽 j 是否指向一个已提交且有效的表面。
 * SkipModeFrame 是规范 5.9.22 的 refFrame 值（1～7），不允许时两个都是 0。
 */
typedef struct VCODEC_AV1_FRAME {
   uint32_t     RefFrameSignBias[8];
   uint32_t     OrderHints[8];
   uint32_t     RefOrderHints[8];
   uint32_t     RefValidMask;
   uint32_t     SkipModeAllowed;
   uint32_t     SkipModeFrame[2];
   uint32_t     CodedLossless;
   uint32_t     LastActiveSegId;
   uint32_t     SegIdPreSkip;
} VCODEC_AV1_FRAME;

/* 跨帧推导的原因码：本层的参数检查，与内核的作业校验无关。 */
#define VCODEC_AV1_STATE_OK           0u
#define VCODEC_AV1_STATE_REJ_POINTER 1u  /* Pp 或 Surfaces 为空 */
#define VCODEC_AV1_STATE_REJ_TOTAL   2u

/*
 * 规范 5.9.3 的 get_relative_dist：order_hint_bits 为 0 时返回 0；否则
 * m = 1 << (order_hint_bits − 1)，把 diff = A − B 按 2^32 取模后返回
 * (diff & (m − 1)) − (diff & m) 的有符号值，回绕自动落在 −m～m−1。
 * order_hint_bits 大于 8 时按 8 处理，避免位移越界。
 */
int32_t
vcodec_av1_relative_dist (uint32_t A, uint32_t B, uint32_t OrderHintBits);

/*
 * 每帧一次的跨帧推导（纯计算，不改表面表）：按 Pp 与调用方给的表面表重建
 * RefOrderHint[]，算出 ref_frame_sign_bias、OrderHints[8]、skip_mode_frame[2]、
 * coded_lossless、last_active_seg 与 preskip_segid。Pp 与 Surfaces 不能为空；
 * Out 可省（NULL），省时只做参数核对；Err 可省（NULL）。返回
 * VCODEC_AV1_STATE_OK 或原因码。
 */
uint32_t
vcodec_av1_state_derive (const DXVA_PicParams_AV1 *Pp,
                         const VCODEC_AV1_SURFACE *Surfaces,
                         VCODEC_AV1_FRAME *Out,
                         VCODEC_LAYOUT_ERROR *Err);

/*
 * 提交成功后把本帧的元数据写进表面表的 CurrPicTextureIndex 项：三个 GPU 地址、
 * 宽高（宽取 DXVA 的 width，超分时是放大后的宽）与位深、frame_type、order hint、
 * 本帧推导出的 OrderHints[8]、mi 尺寸、Valid 与 CDF 副本指针。Frame 给
 * OrderHints[8]；Cdf 可为 NULL。
 * CurrPicTextureIndex 无效（0xFF 或越出 128）时什么也不做；Pp、Surfaces、
 * Frame 任一为空时什么也不做。只在提交成功后调，失败路径不调。
 */
void
vcodec_av1_surface_commit (const DXVA_PicParams_AV1 *Pp,
                           VCODEC_AV1_SURFACE *Surfaces,
                           const VCODEC_AV1_FRAME *Frame,
                           uint64_t LumaAddr, uint64_t ChromaAddr,
                           uint64_t MvAddr, uint8_t *Cdf);

/* 跨帧推导原因码的短名（OK、POINTER）；未知码返回 "?"。 */
const char *
vcodec_av1_state_reason_name (uint32_t Code);

/*
 * 写表的寄存器值（vcodec_av1_frame.c 建立，后续各段填充，入口发条目）。
 *
 * 一帧的可写表有 218 条，按偏移升序、每个偏移一条；同一寄存器由几段共用的
 * 字段（例如寄存器 7 的差分量化和 CDEF、寄存器 13 的分段开关和无损、寄存器 9
 * 的符号与缩放分母）分属不同的段。因此各段不各发一条条目，而是把本段的字段
 * 拼进同一份寄存器值，入口最后按偏移升序一次发出。Value 的下标是寄存器号
 * （寄存器 3 在 Value[3]），值是该寄存器的整字；没写的段保持 0。
 *
 * 调用方先把整份值清 0，再按次序调用各段；各段只按位或，不清表、不写条目。
 */
#define VCODEC_AV1_REG_COUNT 512u

typedef struct VCODEC_AV1_REG_SET {
   uint32_t     Value[VCODEC_AV1_REG_COUNT];
} VCODEC_AV1_REG_SET;

/* 把一个字段的值拼进寄存器值：Reg 是 VDPU981_REG_x 的字节偏移，字段按
 * VDPU981_PACK 的移位与宽度取低位。只按位或，不清该字段原有的位。 */
static inline void
vcodec_av1_reg_field (VCODEC_AV1_REG_SET *Set, uint32_t Reg, uint32_t Shift,
                      uint32_t Width, uint32_t Value)
{
   Set->Value[(Reg >> 2) & (VCODEC_AV1_REG_COUNT - 1u)] |=
      VDPU981_PACK(Value, Shift, Width);
}

/*
 * 错误恢复的方式（error_resilient_mode）：标准 DXVA 不给这一位，按规范 5.9.2 能
 * 推出的约束依次取：
 *   1. SWITCH 帧与显示的 KEY 帧恒为 1（规范在这两种帧里不读这一位，直接置 1）。
 *   2. use_ref_frame_mvs 为 1 时为 0：规范在 error_resilient_mode 为 1 时令
 *      use_ref_frame_mvs = 0，反过来 use_ref_frame_mvs 为 1 的帧一定不是错误恢复帧。
 *   3. 其余帧规范上两种取值都可能，按推断取 [推断]：不显示的 KEY 帧与 INTRA_ONLY
 *      帧取 1；INTER 帧在 primary_ref_frame 为 7 时取 1，否则取 0（错误恢复帧的
 *      primary_ref_frame 必为 7，但 primary_ref_frame 为 7 的帧间帧不一定是错误恢复
 *      帧）。
 * 帧头段与分段段共用这一推导，两处的结果相同。第 3 条的帧间帧那一支与逐位读出的帧头
 * 不一致（Argon 的 test656、test219 这一位读出来是 0，本库对 primary_ref_frame 为 7 的
 * 帧间帧写 1）：这一位在板上 A/B 过，写 0 与写 1 两包两段的整段 MD5 与逐帧分面摘要
 * 完全相同，所以它不决定这两段的输出，取值留在推断的这一支。Pp 不能为空。
 */
static inline uint32_t
vcodec_av1_frame_error_resilient (const DXVA_PicParams_AV1 *Pp)
{
   uint32_t FrameType = Pp->format.frame_type;

   if (FrameType == VCODEC_AV1_FRAME_TYPE_SWITCH ||
       (FrameType == VCODEC_AV1_FRAME_TYPE_KEY && Pp->format.show_frame))
      return 1u;
   if (Pp->coding.use_ref_frame_mvs)
      return 0u;
   if (FrameType == VCODEC_AV1_FRAME_TYPE_KEY ||
       FrameType == VCODEC_AV1_FRAME_TYPE_INTRA_ONLY)
      return 1u;
   return (Pp->primary_ref_frame == VCODEC_AV1_PRIMARY_REF_NONE) ? 1u : 0u;
}

/* 序列与帧头参数段的原因码：本层的参数检查，与内核的作业校验无关。 */
#define VCODEC_AV1_FRAME_OK           0u
#define VCODEC_AV1_FRAME_REJ_POINTER  1u  /* Pp、Frame 或 Set 为空 */
#define VCODEC_AV1_FRAME_REJ_TOTAL    2u

/*
 * 序列与帧头参数段：把序列头与帧头里本段负责的字段拼进 Set。
 *
 * 写入：公共与模式的固定值（寄存器 2 的时钟门控，寄存器 3 的解码方式 17、
 * 输出不压缩、写运动矢量、按字节对齐、skip mode，寄存器 314 的对齐 64，
 * 寄存器 58 的 burst 16 与总线宽 2，寄存器 265 的两个未完成事务阈值 64，
 * 寄存器 266 的错误隐藏 0，寄存器 55 的自适应滤波阈值 8 与关闭位 0）；
 * 帧头标志（寄存器 5）；寄存器 50、56（最大宽高与 profile 一组）不写、保持 0；
 * 量化与量化矩阵（寄存器 7 的差分量化的开关与步长、8 的位深与基础量化指数与
 * 帧内标志、13 的无损与三个分量的直流或交流差值、28、29 的 V 差值、47～49 的
 * 量化矩阵级）；尺寸（寄存器 4 的以 8 像素为单位的宽高、寄存器 12 的宽高补零
 * 与最大最小块尺寸；超分辨率时宽按水平下采样后的编码宽度算，不用放大后的宽）；
 * 超分辨率的步长、初值与反向步长（寄存器 51、52、298）、
 * 放大后的宽度与缩放分母与是否缩放（寄存器 8、9、5）；插值滤波、高精度运动
 * 矢量、复合预测方式与变换方式（寄存器 11）。
 *
 * 不写由其它段负责的字段：参考帧数（寄存器 4 的低 4 位）、参考缩放与 CDEF 的
 * 开关、delta lf（寄存器 5 的其余位）、分段（寄存器 13 的低 3 位与各段参数）、
 * 环路滤波、CDEF 与胶片颗粒的参数、tile（含码流起始位与上下文更新的 tile 号）、
 * 参考的符号与运动矢量投影、全局运动、后处理器与地址寄存器、超时。
 *
 * Pp 与 Frame 不能为空；Frame 只用 CodedLossless 与 SegIdPreSkip 两项，其余由
 * 本段按 Pp 算。Set 不能为空，本函数只按位或，不先清 0。Err 可省（NULL）。
 * 返回 VCODEC_AV1_FRAME_OK 或原因码。
 */
uint32_t
vcodec_av1_frame_params (const DXVA_PicParams_AV1 *Pp,
                         const VCODEC_AV1_FRAME *Frame,
                         VCODEC_AV1_REG_SET *Set,
                         VCODEC_LAYOUT_ERROR *Err);

/* 序列与帧头参数段原因码的短名（OK、POINTER）；未知码返回 "?"。 */
const char *
vcodec_av1_frame_reason_name (uint32_t Code);

/*
 * tile 段（vcodec_av1_tile.c）：标准 DXVA 的 DXVA_Tile_AV1 数组给每个 tile 的
 * 数据在码流缓冲里的偏移与长度，不给宽高；宽高取 DXVA_PicParams_AV1 的
 * tiles.widths 与 tiles.heights。tile_size_bytes 与码流起点两处都不给。本段把
 * 数组换成 tile 信息块（128 项 × 16 字节），推导 tile_size_bytes（调用方可经
 * vcodec_av1_tile_params_ex 显式指定 1～4；0 表示未知，按码流投票推导，支持一帧
 * 多个 tile 组，规则见 vcodec_av1_tile.c 的文件头）与码流起点，并把 tile 的寄存器
 * 字段拼进 Set。算式与依据见
 * rk3588gpu-win/docs/video/decode-regs/av1/reference.md 第 6 节。
 */

/* tile 的上限：列、行各 64，合计 128 个；信息块每项 16 字节。128 的依据是两份
 * 参考实现的 tile 信息块都是 128 项（主线 AV1_MAX_TILES、MPP AV1_MAX_TILES 与
 * MaxTiles），手册没有 VDPU981 的 tile 上限 [参考:
 * ext-src/linux-mainline-video/drivers/media/platform/verisilicon/rockchip_vpu981_hw_av1_dec.c:17-18][参考:
 * ext-src/rockchip-mpp/mpp/common/av1d_common.h:12]。
 */
#define VCODEC_AV1_MAX_TILE_ROWS       64u
#define VCODEC_AV1_MAX_TILES           128u
#define VCODEC_AV1_TILE_INFO_ENTRY     16u

/* 不属于 tile list OBU 的 tile 的 anchor_frame 取值：DXVA 规定写 255，表示这一项
 * 没有 anchor 帧。 [参考: ext-src/ms-learn-dxva-legacy/ns-dxva-dxva_tile_av1.md:72] */
#define VCODEC_AV1_ANCHOR_NONE         0xFFu

/* 码流里没有大小字段可读（只有一个 tile，或每个 tile 组只有一个 tile）时
 * tile_size_bytes 写 4：与主线在 tile 数为 1 时写 dec_tile_size_mag = 3 相同。 */
#define VCODEC_AV1_TILE_SIZE_BYTES_ONE 4u

/*
 * tile 段的出参：列数、行数、tile 数、多 tile 开关、转置（恒 1）、转置后的
 * context_update_tile_id、推导出的 tile_size_bytes 与它的寄存器值、码流起点
 * （首 tile 偏移按 16 向下取整）、start_bit（余数 × 8），以及首 tile 到末 tile
 * 末尾的字节数（只作诊断；寄存器 6 用入参 StreamLength）。
 */
typedef struct VCODEC_AV1_TILE {
   uint32_t     Cols;
   uint32_t     Rows;
   uint32_t     Count;
   uint32_t     Enable;
   uint32_t     Transpose;
   uint32_t     ContextUpdateId;
   uint32_t     TileSizeBytes;
   uint32_t     TileSizeMag;
   uint32_t     StreamOffset;
   uint32_t     StartBit;
   uint32_t     StreamLength;
} VCODEC_AV1_TILE;

/* tile 段的原因码：本层的参数检查，与内核的作业校验无关。 */
#define VCODEC_AV1_TILE_OK              0u
#define VCODEC_AV1_TILE_REJ_POINTER     1u  /* Pp、Tiles、Stream、TileInfo 或 Set 为空 */
#define VCODEC_AV1_TILE_REJ_COUNT       2u  /* 列、行或 tile 数不在范围内 */
#define VCODEC_AV1_TILE_REJ_RANGE       3u  /* 起点越出码流，或长度为 0、越过末尾 */
#define VCODEC_AV1_TILE_REJ_ORDER       4u  /* 起点不按光栅次序递增 */
#define VCODEC_AV1_TILE_REJ_OVERLAP     5u  /* 与前一个 tile 的数据重叠 */
#define VCODEC_AV1_TILE_REJ_SIZE_FIELD  6u  /* 显式 tile_size_bytes 不在 1～4 */
#define VCODEC_AV1_TILE_REJ_CONTEXT_ID  7u  /* context_update_id 不小于 tile 数 */
#define VCODEC_AV1_TILE_REJ_ANCHOR      8u  /* anchor_frame 既不是 0 也不是 255 */
#define VCODEC_AV1_TILE_REJ_TOTAL       9u

/*
 * 每帧一次的 tile 段：核对 tile 的覆盖范围，把 Tiles 换成 TileInfo 里的 tile
 * 信息块，推导 tile_size_bytes 与码流起点，并把 tile 的寄存器字段拼进 Set。
 *
 * Tiles 按光栅次序（行 × 列数 + 列）；TileCount 须等于 tiles.cols × tiles.rows。
 * Stream 与 StreamLength 是码流缓冲的内容与长度（从偏移 0 算），每个 tile 的
 * DataOffset 与 DataSize 都须落在其中；tile_size_bytes 从每个 tile 前的大小字段
 * 读出（规则见 vcodec_av1_tile.c 文件头），只读不写。TileInfo 是解码器级块的
 * TileInfo 段，2048 字节，本函数清 0 后按列优先写入 Count 项。
 *
 * Pp、Tiles、Stream、TileInfo 与 Set 不能为空；Out 可省（NULL），省时只写块与
 * 寄存器；Err 可省（NULL）。返回 VCODEC_AV1_TILE_OK 或原因码；返回原因码时
 * Out 清 0、TileInfo 不动。
 */
uint32_t
vcodec_av1_tile_params (const DXVA_PicParams_AV1 *Pp,
                        const DXVA_Tile_AV1 *Tiles, uint32_t TileCount,
                        const uint8_t *Stream, uint32_t StreamLength,
                        uint8_t *TileInfo,
                        VCODEC_AV1_REG_SET *Set,
                        VCODEC_AV1_TILE *Out,
                        VCODEC_LAYOUT_ERROR *Err);

/*
 * 同 vcodec_av1_tile_params，另收调用方显式给的 tile 大小字段字节数
 * ExplicitTileSizeBytes：1～4 时直接用作 TileSizeBytes（不回退码流投票，例如
 * 每组只有单个 tile、码流里没有大小字段前缀的帧）；0 时按原规则从码流投票推导；
 * 大于 4 时以 VCODEC_AV1_TILE_REJ_SIZE_FIELD 拒绝（Field "tile_size_bytes"）。
 * vcodec_av1_tile_params 等价于 ExplicitTileSizeBytes = 0。
 */
uint32_t
vcodec_av1_tile_params_ex (const DXVA_PicParams_AV1 *Pp,
                           const DXVA_Tile_AV1 *Tiles, uint32_t TileCount,
                           const uint8_t *Stream, uint32_t StreamLength,
                           uint32_t ExplicitTileSizeBytes,
                           uint8_t *TileInfo,
                           VCODEC_AV1_REG_SET *Set,
                           VCODEC_AV1_TILE *Out,
                           VCODEC_LAYOUT_ERROR *Err);

/* tile 段原因码的短名（OK、COUNT 等）；未知码返回 "?"。 */
const char *
vcodec_av1_tile_reason_name (uint32_t Code);

/*
 * 分段与环路滤波段（vcodec_av1_filter.c）：分段把八个段的量化、滤波级差值、
 * 参考帧、跳过与全局运动换成每段的参数寄存器，另写分段开关、量化差值的符号位
 * 与当前帧最后使用的段号；环路滤波写四个基准级、锐度、参考与模式的调整、关闭
 * 位与 delta lf。段图的读地址是 primary ref 的 mv 区，由本段给出。算式与依据见
 * rk3588gpu-win/docs/video/decode-regs/av1/reference.md 第 7 节。
 */

/*
 * 本段的出参：段图读地址是否有效与它的 GPU 地址（primary ref 表面的 mv 区）、
 * 当前帧最后使用的段号、量化差值的符号位（bit s 对应段 s）、参考与模式的调整
 * 是否写了（delta 启用、不是无损、不允许帧内块复制）、环路滤波是否关闭（亮度
 * 两个基准级都为 0）。
 *
 * SegMapZero 为 1 表示 primary ref 的 MI 网格与本帧不同，上一帧的段号按规范 6.8.2
 * 的 load_previous_segment_ids 全部取 0：这时 SegMapUsed 为 1、SegMapAddr 为 0，
 * 段图读地址由入口改为解码器级块的全 0 段图区（本段拿不到解码器级块的地址）。
 */
typedef struct VCODEC_AV1_FILTER {
   uint32_t     SegMapUsed;
   uint64_t     SegMapAddr;
   uint32_t     LastActiveSegId;
   uint32_t     SegQuantSign;
   uint32_t     LfDeltaApplied;
   uint32_t     FilteringDisabled;
   uint32_t     SegMapZero;
} VCODEC_AV1_FILTER;

/* 分段与环路滤波段的原因码：本层的参数检查，与内核的作业校验无关。CDEF 与 LR
 * 段共用这组码。 */
#define VCODEC_AV1_FILTER_OK              0u
#define VCODEC_AV1_FILTER_REJ_POINTER     1u  /* Pp、Frame、Surfaces、Dec 或 Set 为空 */
#define VCODEC_AV1_FILTER_REJ_MISSING_REF 2u  /* 段图要读的 primary ref 表面无效 */
#define VCODEC_AV1_FILTER_REJ_LR_UNIT     3u  /* 使用环路恢复时某平面的单位 log2 不在 5～8 */
#define VCODEC_AV1_FILTER_REJ_TOTAL       4u

/*
 * 每帧一次的分段与环路滤波段：把分段与环路滤波的字段拼进 Set。
 *
 * 写入：分段的三个开关（寄存器 13 的 bit0～2）；每段的量化（段参数寄存器的
 * bit0～7）、参考帧（bit15～18）、跳过（bit14）、竖直方向的滤波级差值
 * （bit19～25）、其余三个平面的滤波级差值（段差值寄存器的 bit0～20）与全局运动
 * （bit21）；量化差值的符号位（寄存器 12 的 bit2～9）；当前帧最后使用的段号
 * （寄存器 9 的 bit17～19）；段图读地址对应的 use_temporal3_mvs（寄存器 11 的
 * bit0，primary ref 的 MI 网格与本帧不同时写 0）；环路滤波的关闭位（寄存器 3 的 bit14）、基准级是否大于 32（寄存器 5 的
 * bit1）、锐度（寄存器 30 的 bit28～30）、四个基准级（寄存器 14～17 的
 * bit26～31）、参考与模式的调整（寄存器 59、30 与 49 的下半）、delta lf 的三项
 * （寄存器 5 的 bit21～24）。
 *
 * 不写由其它段负责的字段：preskip_segid（寄存器 5 的 bit20，帧头段按跨帧推导
 * 的 SegIdPreSkip 写）、无损（寄存器 13 的 bit9）、差分量化的开关与步长、CDEF
 * 与颗粒的参数、各地址寄存器与超时。
 *
 * Pp、Frame、Surfaces 与 Set 不能为空；Frame 只用 CodedLossless 一项。分段启用
 * 且 primary_ref_frame 不是 7 时，段图在 primary ref 表面的 mv 区里，该表面必须
 * 已提交且 mv 地址非 0，否则按缺失参考拒绝；该表面的 MI 网格与本帧不同时不读它，
 * 出参 SegMapZero 置 1（见 VCODEC_AV1_FILTER）。Set 只按位或，不先清 0。Out 可省
 * （NULL），Err 可省（NULL）。返回 VCODEC_AV1_FILTER_OK 或原因码。
 */
uint32_t
vcodec_av1_filter_params (const DXVA_PicParams_AV1 *Pp,
                          const VCODEC_AV1_FRAME *Frame,
                          const VCODEC_AV1_SURFACE *Surfaces,
                          VCODEC_AV1_REG_SET *Set,
                          VCODEC_AV1_FILTER *Out,
                          VCODEC_LAYOUT_ERROR *Err);

/* 分段与环路滤波段原因码的短名（OK、POINTER、MISSING_REF）；未知码返回 "?"。 */
const char *
vcodec_av1_filter_reason_name (uint32_t Code);

/*
 * CDEF、环路恢复（LR）与五类行缓冲的地址（vcodec_av1_filter.c）：CDEF 把开关、
 * 阻尼、强度组数与四组强度换成寄存器值；LR 把三个平面的方式与单位换成寄存器值；
 * 五类行缓冲（去块数据、去块控制、CDEF、超分辨率、环路恢复）的地址取解码器级
 * 块的起点加块内偏移。超分辨率的三个寄存器（寄存器 5 的 bit17、寄存器 8、寄存器
 * 9）由序列与帧头参数段写，本段只给超分辨率列缓冲的地址。算式与依据见
 * rk3588gpu-win/docs/video/decode-regs/av1/reference.md 第 8 节。
 */

/*
 * 本段的出参：CDEF 是否启用、LR 的方式与单位（各三个平面，两位一组，按亮度、
 * U、V 的次序），以及五类行缓冲的 GPU 地址。地址由调用方给的解码器级块起点加
 * 各段的块内偏移算出。
 */
typedef struct VCODEC_AV1_CDEF_LR {
   uint32_t     CdefEnabled;
   uint32_t     LrType;
   uint32_t     LrUnit;
   uint64_t     DbDataAddr;
   uint64_t     DbCtrlAddr;
   uint64_t     CdefAddr;
   uint64_t     SrAddr;
   uint64_t     LrAddr;
} VCODEC_AV1_CDEF_LR;

/*
 * 每帧一次的 CDEF 与 LR 段：把 CDEF 与 LR 的字段拼进 Set，并给出五类行缓冲的
 * 地址。
 *
 * 写入：CDEF 的开关（寄存器 5 的 bit14）、阻尼（寄存器 7 的 bit3～4）、强度组数
 * （寄存器 7 的 bit5～6）、亮度的主强度（寄存器 263 的整字）与次级强度（寄存器
 * 53 的 bit16～31）、色度的主强度（寄存器 264 的整字）与次级强度（寄存器 53 的
 * bit0～15）；LR 的方式（寄存器 18 的 bit26～31）与单位（寄存器 19 的 bit26～31）。
 * LR 的单位：三个平面都不用恢复时都写 3；否则每个平面写 log2 − 5（32、64、128、
 * 256 像素写 0～3），log2 不在 5～8 时以 VCODEC_AV1_FILTER_REJ_LR_UNIT 拒绝。
 * 每组的强度按组号左移 4 位或 2 位，组数由 CDEF 的强度组数决定（1、2、4、8）。
 * 主强度是四位字段；次级强度是两位字段，DXVA 给的是规范编码后的取值（3 表示
 * 规范里的 4），原样写。
 *
 * 不写由其它段负责的字段：超分辨率的三个寄存器、颗粒的开关与种子（寄存器 7 的
 * bit7 以上）、差分量化的两位（寄存器 7 的 bit0～2）、段 4、5 的参数（寄存器 18、
 * 19 的 bit0～25）；地址寄存器由入口按第 3 节加地址标志，本段只给出地址。
 *
 * Pp、Dec 与 Set 不能为空。Set 只按位或，不先清 0。Out 可省（NULL），省时不给出
 * 地址；Err 可省（NULL）。返回 VCODEC_AV1_FILTER_OK 或原因码，原因码与分段段
 * 共用。
 */
uint32_t
vcodec_av1_filter_cdef_lr (const DXVA_PicParams_AV1 *Pp,
                           const VCODEC_AV1_DEC_BLOCK *Dec,
                           uint64_t DecAddr,
                           VCODEC_AV1_REG_SET *Set,
                           VCODEC_AV1_CDEF_LR *Out,
                           VCODEC_LAYOUT_ERROR *Err);

/*
 * 参考帧段（vcodec_av1_refs.c）：标准 DXVA 给七个参考的 DPB 槽号、八个槽到纹理
 * 号的映射与每个参考的宽高，不给参考表面的地址与缩放值。本段按表面表取七个参考
 * 的地址与编码宽高，算出缩放值、符号位、参考帧数与 skip 模式的两个参考；无效的
 * 参考填当前帧并记进缺失位图，帧内块复制时七个参考都是当前帧，帧内帧（KEY、
 * INTRA_ONLY）的七个参考按无效处理。算式与依据见
 * rk3588gpu-win/docs/video/decode-regs/av1/reference.md 第 9 节。
 */

/* 缩放的定点位数：1 倍是 16384，字段是 16 位，故缩放值最大 65535（约 4 倍）。 */
#define VCODEC_AV1_REF_SCALE_SHIFT    14u
#define VCODEC_AV1_REF_SCALE_ONE      16384u
#define VCODEC_AV1_REF_SCALE_MAX      65535u

/*
 * 本段的出参：参考帧数（寄存器 4 的低 4 位）、是否启用参考缩放（寄存器 5 的
 * bit0）、缺失参考的位图（位 i 对应参考 i）、是否帧内块复制，以及七个参考的
 * 亮度、色度、mv 区 GPU 地址。参考 i 的三个地址由入口写进地址寄存器 67 + 2i、
 * 101 + 2i、135 + 2i 的低半并标地址标志。
 */
typedef struct VCODEC_AV1_REFS {
   uint32_t     RefFrames;
   uint32_t     ScaleEnabled;
   uint32_t     MissingMask;
   uint32_t     Intrabc;
   uint64_t     LumaAddr[VCODEC_AV1_REFS_PER_FRAME];
   uint64_t     ChromaAddr[VCODEC_AV1_REFS_PER_FRAME];
   uint64_t     MvAddr[VCODEC_AV1_REFS_PER_FRAME];
} VCODEC_AV1_REFS;

/* 参考帧段的原因码：本层的参数检查，与内核的作业校验无关。 */
#define VCODEC_AV1_REFS_OK            0u
#define VCODEC_AV1_REFS_REJ_POINTER   1u  /* Pp、Frame、Surfaces 或 Set 为空 */
#define VCODEC_AV1_REFS_REJ_CUR_ADDR  2u  /* 当前帧的内部参考地址为 0，填不了缺失参考 */
#define VCODEC_AV1_REFS_REJ_SCALE     3u  /* 参考与当前帧的尺寸比超过 4 倍，缩放值装不下 */
#define VCODEC_AV1_REFS_REJ_TOTAL     4u

/*
 * 每帧一次的参考帧段：把七个参考的字段拼进 Set，并给出七个参考的地址。
 *
 * 写入：参考帧数（寄存器 4 的低 4 位）；参考缩放的开关（寄存器 5 的 bit0）；
 * 参考 i 的高与宽（寄存器 33～35、43～46，高在低半、宽在高半）与竖直、水平缩放
 * （寄存器 36～42，竖直在低半、水平在高半）；参考 0～3 的符号位（寄存器 59 的
 * bit28～31）与 4～6 的符号位（寄存器 9 的 bit2～4）；skip 模式的两个参考
 * （寄存器 31、32 的 bit26～29）。
 *
 * 参考 i 的地址与编码宽高取表面表：槽号是 frame_refs[i].Index，纹理号是
 * RefFrameMapTextureIndex[槽号]。槽号越界、纹理号无效、表面没有提交过或三个地址
 * 有一个为 0 时按无效参考处理：填当前帧（CurrPicTextureIndex 那一项的地址与
 * Pp 的编码宽高），缺失位图置位。帧内块复制（coding.intrabc 为 1）时七个参考都是
 * 当前帧，参考帧数为 1。其余帧的参考帧数是七个参考里表面可用者的不同纹理号
 * 个数：同一帧占几个 DPB 槽时只计一次。帧内帧（frame_type 为 KEY 或
 * INTRA_ONLY，且不是帧内块复制）不用参考：七个参考都按无效处理，参考帧数为 0、
 * 缺失位图为 0，DXVA 的
 * frame_refs 在这类帧没有意义，调用方填什么值都不影响结果。缩放按 14 位定点算，
 * 当前帧的宽用编码宽度；缩放值超过 65535（参考与当前帧的尺寸比超过 4 倍）时按
 * 原因拒绝，不静默截断。
 *
 * Pp、Frame、Surfaces 与 Set 不能为空；Frame 只用 RefFrameSignBias 与
 * SkipModeFrame、SkipModeAllowed。Set 只按位或，不先清 0。Out 可省（NULL），
 * 省时不给出地址；Err 可省（NULL）。返回 VCODEC_AV1_REFS_OK 或原因码，返回
 * 原因码时 Out 清 0。
 */
uint32_t
vcodec_av1_refs_params (const DXVA_PicParams_AV1 *Pp,
                        const VCODEC_AV1_FRAME *Frame,
                        const VCODEC_AV1_SURFACE *Surfaces,
                        VCODEC_AV1_REG_SET *Set,
                        VCODEC_AV1_REFS *Out,
                        VCODEC_LAYOUT_ERROR *Err);

/* 参考帧段原因码的短名（OK、POINTER、CUR_ADDR、SCALE）；未知码返回 "?"。 */
const char *
vcodec_av1_refs_reason_name (uint32_t Code);

/*
 * 运动矢量投影段（vcodec_av1_mfmv.c）：规范 7.9 的运动场投影，硬件按三组
 * 「投影参考帧」取运动矢量。本段挑出最多三个可用的参考帧，写三组投影的开关与
 * 参考类型、三组各七个偏移，以及当前帧与七个参考的双向距离。写在参考帧段之后。
 * 算式与依据见 rk3588gpu-win/docs/video/decode-regs/av1/reference.md 第 10 节。
 */

/* 三组投影的个数；距离的上限是规范的 MAX_FRAME_DISTANCE。 */
#define VCODEC_AV1_MF_GROUPS          3u
#define VCODEC_AV1_MF_DISTANCE_MAX    31

/*
 * 本段的出参：三组投影的开关（use_temporal0～2，0 或 1）、三组选中的参考
 * （参考帧类型 1～7，没选中为 0）、三组各七个偏移（第 g 组选中的参考帧到七个
 * 参考的距离），以及当前帧到七个参考的距离与反向距离。距离都是有符号的
 * order hint 差，单位是 order hint 的计数。
 */
typedef struct VCODEC_AV1_MFMV {
   uint32_t     UseTemporal[VCODEC_AV1_MF_GROUPS];
   uint32_t     MfKind[VCODEC_AV1_MF_GROUPS];
   int32_t      MfOffset[VCODEC_AV1_MF_GROUPS][VCODEC_AV1_REFS_PER_FRAME];
   int32_t      CurOffset[VCODEC_AV1_REFS_PER_FRAME];
   int32_t      CurROffset[VCODEC_AV1_REFS_PER_FRAME];
} VCODEC_AV1_MFMV;

/* 运动矢量投影段的原因码：本层的参数检查，与内核的作业校验无关。 */
#define VCODEC_AV1_MFMV_OK            0u
#define VCODEC_AV1_MFMV_REJ_POINTER   1u  /* Pp、Frame、Surfaces 或 Set 为空 */
#define VCODEC_AV1_MFMV_REJ_TOTAL     2u

/*
 * 每帧一次的运动矢量投影段：把三组投影的字段拼进 Set。
 *
 * 写入：三组投影的开关（寄存器 11 的 bit3、bit2、bit1，依次是 use_temporal0～
 * 2）；三组的参考类型（寄存器 9 的 bit5～7、bit8～10、bit11～13，值 0～6，
 * 没选中的组写 7）；三组各七个偏移（投影 1 在寄存器 20～26 的 bit22～30，投影 2
 * 在寄存器 27 的 bit22～30 与寄存器 47、48 的三段 9 位，投影 3 在寄存器
 * 184～188、257、262 的 bit18～26）；当前帧到七个参考的距离与反向距离（同一组
 * 寄存器的 bit9～17 与 bit0～8）。
 *
 * 选哪三帧：按 LAST、BWDREF、ALTREF2、ALTREF、LAST2 的次序挑，最多三帧；候选
 * 要可用（与参考帧段同一判定）、mi 尺寸与本帧相同、不是帧内帧，LAST 另要它的
 * ALTREF 参考的 order hint 不等于本帧 GOLDEN 的 order hint（否则它是 GOLDEN 的
 * 叠加帧），BWDREF、ALTREF2、ALTREF 另要在本帧之后。三组开关在
 * coding.use_ref_frame_mvs 为 1、选中了该组、且该组当前帧到参考的距离在 ±31
 * 之内时为 1；帧内帧一律为 0。use_temporal3（段图读 primary ref 的 mv 区）由
 * 分段段写，本段不写。
 *
 * 无效的参考：距离写 0，不参与挑选。Pp、Frame、Surfaces 与 Set 不能为空；
 * Frame 只用 RefOrderHints（按 DPB 槽的参考 order hint），参考的 mi 尺寸、帧类型
 * 与 OrderHints[8] 取表面表。Set 只按位或，不先清 0。Out 可省（NULL）；Err 可省
 * （NULL）。返回 VCODEC_AV1_MFMV_OK 或原因码。
 */
uint32_t
vcodec_av1_mfmv_params (const DXVA_PicParams_AV1 *Pp,
                        const VCODEC_AV1_FRAME *Frame,
                        const VCODEC_AV1_SURFACE *Surfaces,
                        VCODEC_AV1_REG_SET *Set,
                        VCODEC_AV1_MFMV *Out,
                        VCODEC_LAYOUT_ERROR *Err);

/* 运动矢量投影段原因码的短名（OK、POINTER）；未知码返回 "?"。 */
const char *
vcodec_av1_mfmv_reason_name (uint32_t Code);

/*
 * 全局运动段（vcodec_av1_gm.c）：标准 DXVA 把每个参考的全局运动参数放在
 * DXVA_PicEntry_AV1 的 wmmat[6] 与 wmtype 里。硬件从解码器级块的全局运动缓冲
 * 读七个参考各 32 字节，另从寄存器 184～188、257、262 的 bit27～28 读运动方式。
 * 本段把参数按硬件次序写进缓冲，按规范 7.11.3.6 算出 shear 的四个参数，并把
 * 运动方式拼进 Set。算式与依据见 rk3588gpu-win/docs/video/decode-regs/av1/reference.md 第 11 节。
 */

/* 每个参考在缓冲里占 32 字节：6 个 s32 参数与 4 个 s16 的 shear 参数。 */
#define VCODEC_AV1_GM_ENTRY_SIZE 32u

/* 规范 7.11.3.6 与 7.11.3.7 的精度常量：模型的定点位数、shear 参数的取整位数、
 * Div_Lut 的项数与它的两个精度。 */
#define VCODEC_AV1_GM_PREC_BITS          16u
#define VCODEC_AV1_GM_REDUCE_BITS        6u
#define VCODEC_AV1_GM_DIV_LUT_BITS       8u
#define VCODEC_AV1_GM_DIV_LUT_PREC_BITS  14u
#define VCODEC_AV1_GM_DIV_LUT_NUM        257u

/*
 * 规范 7.11.3.7 的 Div_Lut 第 Index 项，Index 为 0～256：按
 * round(2^14 × 256 / (256 + Index)) 生成，不复制表；结果与规范的表逐项相同。
 */
static inline uint32_t
vcodec_av1_gm_div_lut (uint32_t Index)
{
   uint32_t Den = 256u + Index;

   return ((1u << VCODEC_AV1_GM_DIV_LUT_PREC_BITS) * 256u + Den / 2u) / Den;
}

/*
 * 本段的出参：七个参考的寄存器运动方式（0 恒等、1 平移、2 旋转缩放、3 仿射，始终
 * 等于 wmtype，不降级）、按硬件次序（0、1、3、2、4、5）排的六个参数、shear 的四个
 * 参数，以及 shear 是否可用。旋转缩放与仿射在 wminvalid、参考被缩放或 shear 无效
 * 时保留 wmmat[0..5]，把四个 shear 参数写成 -32768（INT16_MIN，小端 0x8000）的禁
 * warp 哨兵，并把 ShearValid 置 0；合法未缩放的旋转缩放与仿射保留按规范算出的值。
 * Mat[2] <= 0 时不算 shear，旋转缩放与仿射同样写哨兵；平移（1）与恒等（0）不受
 * 影响，照原规则写。WmType 是写进寄存器与 Out->WmType 的方式；WmMat 与 GlobalModel
 * 缓冲保留原始 wmmat（wmtype 为 0 时是规范的单位矩阵）。
 */
typedef struct VCODEC_AV1_GM {
   uint32_t     WmType[VCODEC_AV1_REFS_PER_FRAME];
   int32_t      WmMat[VCODEC_AV1_REFS_PER_FRAME][6];
   int32_t      Alpha[VCODEC_AV1_REFS_PER_FRAME];
   int32_t      Beta[VCODEC_AV1_REFS_PER_FRAME];
   int32_t      Gamma[VCODEC_AV1_REFS_PER_FRAME];
   int32_t      Delta[VCODEC_AV1_REFS_PER_FRAME];
   uint32_t     ShearValid[VCODEC_AV1_REFS_PER_FRAME];
} VCODEC_AV1_GM;

/* 全局运动段的原因码：本层的参数检查，与内核的作业校验无关。 */
#define VCODEC_AV1_GM_OK            0u
#define VCODEC_AV1_GM_REJ_POINTER   1u  /* Pp、GlobalModel 或 Set 为空 */
#define VCODEC_AV1_GM_REJ_TOTAL     2u

/*
 * 每帧一次的全局运动段：把七个参考的全局运动参数写进解码器级块的 GlobalModel
 * 段（VCODEC_AV1_GLOBAL_MODEL_SIZE 字节，2048），并把运动方式拼进 Set。
 *
 * 缓冲：每个参考 32 字节，参考 0～6 依次是 LAST、LAST2、LAST3、GOLDEN、BWDREF、
 * ALTREF2、ALTREF；六个 s32 参数的次序是 wmmat[0]、wmmat[1]、wmmat[3]、
 * wmmat[2]、wmmat[4]、wmmat[5]，之后是 alpha、beta、gamma、delta 四个 s16。
 * 七项之后到 2048 字节清 0。wmtype 为 0（恒等）时六个参数写单位矩阵
 * {0, 0, 1 << 16, 0, 0, 1 << 16}，不读 wmmat：规范 5.9.24 把恒等方式的参数定义为
 * 单位矩阵，而前端在参考无效时可能把 wmmat 填 0。其余方式的 wmmat[0..5] 一律原样
 * 保留，不做任何恒等覆写。
 *
 * shear：按规范 7.11.3.6 从这六个参数算出 alpha、beta、gamma、delta，再按
 * WARP_PARAM_REDUCE_BITS 取整到 64 的倍数。旋转缩放与仿射（wmtype >= 2）在下列
 * 任一情形成立时保留 wmmat[0..5]、把四个 shear 参数全部写为 -32768
 * （INT16_MIN，小端 0x8000）作禁 warp 哨兵，并把 ShearValid 置 0：DXVA 的
 * wminvalid 为 1；参考被缩放（gm_ref_scaled，规范 5.9.8 的 is_scaled，DXVA 的
 * frame_refs[].width 对编码宽，宽高为 0 视为未填）；wmmat[2] 不大于 0 致 ShearValid
 * 为 0；四个 shear 参数越出规范 5.9.24 的 is_shear_params_valid 范围。VDPU981 的
 * GM_MODE 有双重语义（既决定 warp 滤波，也参与 is_global_mv_block() 判定），绝不
 * 降级为 0。平移（wmtype == 1）走规范 7.10.2.13 的 xy 互换独立平移分支，不置哨兵；
 * 恒等（0）不看 shear，照单位矩阵写。Div_Lut 的 257 项按算式生成。
 *
 * 运动方式：七个参考的运动方式写进寄存器 184～188、257、262 的 bit27～28。这些
 * 寄存器与运动矢量投影段共用，本段只按位或这两位，不清其它字段。方式取 wmtype
 * （0 恒等、1 平移、2 旋转缩放、3 仿射），寄存器方式与 Out->WmType 始终写原方式。
 *
 * Pp、GlobalModel 与 Set 不能为空；Set 只按位或，不先清 0。Out 可省（NULL），
 * 省时只写缓冲与寄存器；Err 可省（NULL）。返回 VCODEC_AV1_GM_OK 或原因码，返回
 * 原因码时 Out 清 0、缓冲不动。
 */
uint32_t
vcodec_av1_gm_params (const DXVA_PicParams_AV1 *Pp, uint8_t *GlobalModel,
                      VCODEC_AV1_REG_SET *Set, VCODEC_AV1_GM *Out,
                      VCODEC_LAYOUT_ERROR *Err);

/* 全局运动段原因码的短名（OK、POINTER）；未知码返回 "?"。 */
const char *
vcodec_av1_gm_reason_name (uint32_t Code);

/*
 * 胶片颗粒段（vcodec_av1_fg.c）：规范 7.18.3 的颗粒合成。本段生成颗粒块：亮度
 * 82 × 73、色度 44 × 38 的白噪声经自回归滤波，取中间的 64 × 64 与 32 × 32 两块
 * （裁剪偏移 9 与 6），这是硬件颗粒缓冲里的两块。高斯序列从 mesa 的
 * ac_vcn_av1_default.h（MIT）导入，见 vcodec_av1_fg_data.c。算式与依据见
 * rk3588gpu-win/docs/video/decode-regs/av1/reference.md 第 12 节。
 */

/* 颗粒块的尺寸：亮度 64 × 64，色度 32 × 32（Cb 与 Cr 各一块，打包时交错）。 */
#define VCODEC_AV1_FG_LUMA_SIZE        64u
#define VCODEC_AV1_FG_CHROMA_SIZE      32u

/* 规范 7.18.3.3 的裁剪偏移：亮度从整块的 (9, 9) 取 64 × 64，色度从 (6, 6) 取
 * 32 × 32。 */
#define VCODEC_AV1_FG_LUMA_CROP        9u
#define VCODEC_AV1_FG_CHROMA_CROP      6u

/* 高斯序列的项数与随机数的位数：规范 7.18.3.3 按 11 位取一项。 */
#define VCODEC_AV1_FG_GAUSSIAN_NUM     2048u
#define VCODEC_AV1_FG_GAUSS_BITS       11u

/* 规范 7.18.3.3 的色度随机种子：Cb 与 Cr 各把 grain_seed 与一个常数异或。 */
#define VCODEC_AV1_FG_SEED_CB          0xb524u
#define VCODEC_AV1_FG_SEED_CR          0x49d8u

/* chroma_scaling_from_luma 为 1 时寄存器 28、29 的亮度乘数：硬件照
 * ((平均亮度 × 亮度乘数 + 色度 × 色度乘数) >> 6) + 偏移 算 LUT 下标，色度乘数与
 * 偏移写 0、亮度乘数写 64 时下标等于平均亮度（规范 7.18.3.5）。 */
#define VCODEC_AV1_FG_CFL_LUMA_MULT    64

/*
 * 颗粒缓冲（VCODEC_AV1_FILM_GRAIN_SIZE 字节）里各段的偏移：三张 scaling LUT 各
 * 256 字节，之后是亮度块 64 × 64 个 16 位，再是色度块 32 行 × 32 列 × 2（Cb 与
 * Cr 交错）个 16 位。13056 之后到缓冲末尾清 0。依据见 reference.md 第 12 节。
 */
#define VCODEC_AV1_FG_LUT_Y_OFFSET     0u
#define VCODEC_AV1_FG_LUT_CB_OFFSET    256u
#define VCODEC_AV1_FG_LUT_CR_OFFSET    512u
#define VCODEC_AV1_FG_LUMA_OFFSET      768u
#define VCODEC_AV1_FG_CHROMA_OFFSET    8960u
#define VCODEC_AV1_FG_DATA_SIZE        13056u

/* 规范附加表的 Gaussian_Sequence 第 Index 项（0～2047）；越界返回 0。 */
int32_t
vcodec_av1_fg_gaussian (uint32_t Index);

/*
 * 规范 7.18.3.2 的 get_random_number：按 Register 的状态算一个 Bits 位的随机数，
 * 并把 Register 推进一格。Bits 取 1～16；Register 为空或 Bits 不在这个范围时返回
 * 0，Register 不动。
 */
uint32_t
vcodec_av1_fg_random (uint16_t *Register, uint32_t Bits);

/*
 * 颗粒块：亮度 64 × 64、Cb 与 Cr 各 32 × 32，都是有符号的 16 位，单位是像素值
 * （8 位时 -128～127，10 位时 -512～511）。硬件缓冲按 Cb、Cr 交错打包，由
 * vcodec_av1_fg_params 做。
 */
typedef struct VCODEC_AV1_FG_BLOCKS {
   int16_t      Luma[VCODEC_AV1_FG_LUMA_SIZE][VCODEC_AV1_FG_LUMA_SIZE];
   int16_t      Cb[VCODEC_AV1_FG_CHROMA_SIZE][VCODEC_AV1_FG_CHROMA_SIZE];
   int16_t      Cr[VCODEC_AV1_FG_CHROMA_SIZE][VCODEC_AV1_FG_CHROMA_SIZE];
} VCODEC_AV1_FG_BLOCKS;

/* 三个平面的点数上限，等于 DXVA 的 scaling_points_y[14][2]、scaling_points_cb[10][2]
 * 与 scaling_points_cr[10][2] 的第一维。 */
#define VCODEC_AV1_FG_MAX_Y_POINTS  14u
#define VCODEC_AV1_FG_MAX_CB_POINTS 10u
#define VCODEC_AV1_FG_MAX_CR_POINTS 10u

/* 胶片颗粒段的原因码：本层的参数检查，与内核的作业校验无关。 */
#define VCODEC_AV1_FG_OK            0u
#define VCODEC_AV1_FG_REJ_POINTER   1u  /* 入参指针为空 */
#define VCODEC_AV1_FG_REJ_POINTS    2u  /* 点数超过 scaling_points_* 的数组上限 */
#define VCODEC_AV1_FG_REJ_TOTAL     3u

/*
 * 每帧一次的颗粒块生成（规范 7.18.3.3）：按 Pp 的 film_grain 与 bitdepth 生成
 * 三块颗粒。
 *
 * 白噪声：亮度用 grain_seed，Cb 用 grain_seed ^ 0xb524，Cr 用 grain_seed ^ 0x49d8；
 * 每项按 11 位的随机数取高斯序列的一项，再按 Round2 右移 12 - bitdepth +
 * grain_scale_shift 位。num_y_points 为 0 时亮度块全 0；num_cb_points 为 0 且
 * chroma_scaling_from_luma 为 0 时 Cb 块全 0，Cr 同理（规范不读这两块）。
 *
 * 自回归滤波：亮度从 (3, 3) 到 (72, 78)、色度从 (3, 3) 到 (37, 40)，按
 * ar_coeff_lag 取左上方的邻点；色度另有一个亮度项，取对应位置 2 × 2 个亮度样本
 * 的平均。系数是 DXVA 的 ar_coeffs_* 减 128，和按 Round2 右移 ar_coeff_shift
 * （ar_coeff_shift_minus6 + 6）后加到中心样本，再裁剪到颗粒范围
 * （8 位 -128～127、10 位 -512～511）。
 *
 * 裁剪：亮度从整块的 (9, 9) 取 64 × 64，色度从 (6, 6) 取 32 × 32。
 *
 * 限制：整块与两张色度块在栈上，约 18 KiB。Pp 与 Out 不能为空；Err 可省（NULL）。
 * 返回 VCODEC_AV1_FG_OK 或原因码，返回原因码时 Out 清 0。
 */
uint32_t
vcodec_av1_fg_blocks (const DXVA_PicParams_AV1 *Pp, VCODEC_AV1_FG_BLOCKS *Out,
                      VCODEC_LAYOUT_ERROR *Err);

/*
 * 本段的出参：是否施加颗粒，以及颗粒缓冲的 GPU 地址。地址由调用方给的解码器级
 * 块起点加颗粒段的块内偏移算出；入口把它写进地址寄存器 95 的低半并标地址标志。
 * 不施加颗粒时地址为 0，入口按普通值写 0。
 */
typedef struct VCODEC_AV1_FG {
   uint32_t     ApplyGrain;
   uint64_t     FilmGrainAddr;
} VCODEC_AV1_FG;

/*
 * 每帧一次的胶片颗粒段（规范 7.18.3.4、7.18.3.5）：按 Pp 的 film_grain 生成三张
 * scaling LUT 与两块颗粒块，按硬件布局打包进颗粒缓冲，并把颗粒的字段拼进 Set。
 *
 * 缓冲布局：三张 256 字节的 scaling LUT（亮度、Cb、Cr），亮度块 64 × 64 个 16 位，
 * 色度块 32 行 × 32 列 × 2 个 16 位（Cb 与 Cr 交错）；偏移见 VCODEC_AV1_FG_*
 * _OFFSET，13056 之后清 0。
 *
 * scaling LUT 按规范 7.18.3.4 做分段线性插值：首点之前取首点的缩放值，相邻两点
 * 之间按斜率插值，末点之后取末点的缩放值；点数为 0 时整张表 0。
 * chroma_scaling_from_luma 为 1 时 Cb 与 Cr 的表直接复制亮度表。
 *
 * 写入：寄存器 7 的 bit7 是否施加颗粒、bit8～10 三个平面的点数是否非 0、bit11
 * 重叠、bit12 裁剪到受限范围、bit13 从亮度缩放、bit14～29 随机种子；寄存器 8 的
 * bit0～3 缩放移位数（scaling_shift_minus8 + 8）；寄存器 28、29 的色度偏移（减
 * 256）与两个乘数（各减 128）。位深由帧头段写，黑白颗粒恒为 0。
 *
 * 不施加颗粒（apply_grain 为 0）时：寄存器各字段写 0，颗粒缓冲一个字节也不写，
 * 出参的地址为 0。与主线相同。
 *
 * 施加颗粒时先核对三个点数：num_y_points 大于 14、num_cb_points 或 num_cr_points
 * 大于 10 时返回原因码（Err.Field 为对应的字段名，Err.Value 为取值），不读
 * scaling_points_*，避免越界。
 *
 * Pp、FilmGrain、Dec 与 Set 不能为空；Set 只按位或，不先清 0。Out 可省（NULL）。
 * Err 可省（NULL）。返回 VCODEC_AV1_FG_OK 或原因码，返回原因码时 Set 与缓冲不动。
 */
uint32_t
vcodec_av1_fg_params (const DXVA_PicParams_AV1 *Pp, uint8_t *FilmGrain,
                      const VCODEC_AV1_DEC_BLOCK *Dec, uint64_t DecAddr,
                      VCODEC_AV1_REG_SET *Set, VCODEC_AV1_FG *Out,
                      VCODEC_LAYOUT_ERROR *Err);

/* 胶片颗粒段原因码的短名（OK、POINTER、POINTS）；未知码返回 "?"。 */
const char *
vcodec_av1_fg_reason_name (uint32_t Code);

/*
 * 后处理器输出段（vcodec_av1_pp.c）：原生参考表面是 4×4 分块格式，线性 NV12 与
 * P010 只能由后处理器输出。本段按布局给出的格式、行距与对齐高度写后处理器的
 * 寄存器，并在出参给出亮度与色度平面的 GPU 地址。算式与依据见
 * rk3588gpu-win/docs/video/decode-regs/av1/reference.md 第 1.2 节。
 */

/* 后处理器输出段的原因码：本层的参数检查，与内核的作业校验无关。 */
#define VCODEC_AV1_PP_OK            0u
#define VCODEC_AV1_PP_REJ_POINTER   1u  /* 入参指针为空 */
#define VCODEC_AV1_PP_REJ_ADDR      2u  /* 输出表面的地址为 0 */
#define VCODEC_AV1_PP_REJ_FORMAT    3u  /* 输出格式不是 NV12 或 P010 */
#define VCODEC_AV1_PP_REJ_TOTAL     4u

/*
 * 后处理器输出段的出参：亮度与色度平面的 GPU 地址。色度起点 = 行距 × 对齐高度，
 * 即布局的 ChromaOffset。入口把两个地址写进地址寄存器 326、328 的低半并标地址
 * 标志。
 */
typedef struct VCODEC_AV1_PP {
   uint64_t     LumaAddr;
   uint64_t     ChromaAddr;
} VCODEC_AV1_PP;

/*
 * 每帧一次的后处理器输出段：按 Pp 的宽高与布局的格式、行距、对齐高度写后处理器
 * 的寄存器，并算出两个地址。
 *
 * 写入：寄存器 320 的输出开关（bit0 写 1）；寄存器 322 的输出格式（bit18～22，
 * P010 写 1、NV12 写 3）与输入格式（bit27～31 写 0，即 4×4 分块的参考表面）；
 * 寄存器 329 的亮度与色度行距（都写布局的 Stride）；寄存器 331 的输入宽高（Pp
 * 的宽、高各写一半，向上取整）；寄存器 332 的输出宽高（输入宽高的两倍，奇数的
 * 宽或高多出一列或一行，落在行距与对齐高度之内）；寄存器 394 的后处理器 0 的
 * 横向与纵向重复次数（各写 1）。
 *
 * 写 0 的字段：寄存器 260 的总开关、上下变换、裁剪、混合、抖动与 P010 格式位，
 * 寄存器 394 的后处理器 1 的两个重复次数。本库不做缩放、裁剪、混合与 RGB 输出；
 * P010 只由寄存器 322 的格式字段选择，寄存器 260 的 P010 位写 0，与主线相同。
 *
 * Pp、PpLayout 与 Set 不能为空；输出表面的地址不能为 0；PpLayout 的格式只能是
 * NV12 或 P010。Set 只按位或，不先清 0。Out 可省（NULL）。Err 可省（NULL）。
 * 返回 VCODEC_AV1_PP_OK 或原因码，返回原因码时 Set 不动、Out 清 0。
 */
uint32_t
vcodec_av1_pp_params (const DXVA_PicParams_AV1 *Pp,
                      const VCODEC_AV1_PP_OUT *PpLayout, uint64_t OutputAddr,
                      VCODEC_AV1_REG_SET *Set, VCODEC_AV1_PP *Out,
                      VCODEC_LAYOUT_ERROR *Err);

/* 后处理器输出段原因码的短名（OK、POINTER、ADDR、FORMAT）；未知码返回 "?"。 */
const char *
vcodec_av1_pp_reason_name (uint32_t Code);

/*
 * 入口（vcodec_av1.c）：每帧一次，把一帧的全部输入换成写表与辅助缓冲。写表是
 * 单元 2 的可写表，218 条，按偏移升序；带地址标志的只有本帧用到的低半地址
 * 寄存器，其余地址寄存器写普通值 0。算式与依据见
 * rk3588gpu-win/docs/video/decode-regs/av1/reference.md 第 13 节。
 */

/* 入口的原因码：本层的参数检查，与内核的作业校验无关。 */
#define VCODEC_AV1_BUILD_OK             0u
#define VCODEC_AV1_BUILD_REJ_POINTER    1u  /* 入参指针为空 */
#define VCODEC_AV1_BUILD_REJ_ADDR       2u  /* GPU 地址为 0 或超过 32 位 */
#define VCODEC_AV1_BUILD_REJ_PROFILE    3u  /* seq_profile 不是 0 */
#define VCODEC_AV1_BUILD_REJ_BIT_DEPTH  4u  /* bitdepth 不是 8 或 10 */
#define VCODEC_AV1_BUILD_REJ_CHROMA     5u  /* 单色或不是 4:2:0 */
#define VCODEC_AV1_BUILD_REJ_CUR_PIC    6u  /* CurrPicTextureIndex 无效 */
#define VCODEC_AV1_BUILD_REJ_SUPER_RES  7u  /* superres_denom 不在 8～16 */
#define VCODEC_AV1_BUILD_REJ_LAYOUT     8u  /* 布局或后处理器输出的核对拒绝 */
#define VCODEC_AV1_BUILD_REJ_STREAM_CAP 9u  /* 码流容量不足 */
#define VCODEC_AV1_BUILD_REJ_STATE      10u /* 跨帧推导拒绝 */
#define VCODEC_AV1_BUILD_REJ_FRAME      11u /* 序列与帧头段拒绝 */
#define VCODEC_AV1_BUILD_REJ_TILE       12u /* tile 段拒绝 */
#define VCODEC_AV1_BUILD_REJ_FILTER     13u /* 分段与环路滤波段拒绝 */
#define VCODEC_AV1_BUILD_REJ_CDEF_LR    14u /* CDEF 与 LR 段拒绝 */
#define VCODEC_AV1_BUILD_REJ_REFS       15u /* 参考帧段拒绝 */
#define VCODEC_AV1_BUILD_REJ_MFMV       16u /* 运动矢量投影段拒绝 */
#define VCODEC_AV1_BUILD_REJ_GM         17u /* 全局运动段拒绝 */
#define VCODEC_AV1_BUILD_REJ_FG         18u /* 胶片颗粒段拒绝 */
#define VCODEC_AV1_BUILD_REJ_PP         19u /* 后处理器输出段拒绝 */
#define VCODEC_AV1_BUILD_REJ_WTAB       20u /* 写表本地核对不通过 */
#define VCODEC_AV1_BUILD_REJ_DECODER    21u /* 本帧的尺寸、位深或 tile 列数超过解码器级布局 */
#define VCODEC_AV1_BUILD_REJ_TOTAL      22u

/*
 * 入口的输入，每帧一份。
 *
 * Pp 与 Tiles 是标准 DXVA 的图像参数与 tile 表；每次提交只放这一帧的全部 tile，
 * Tiles 按光栅次序，个数等于 tiles.cols × tiles.rows。码流缓冲由 StreamGpu、
 * StreamCpu、StreamLength 与 StreamCapacity 给出：StreamCpu 可写，入口把
 * StreamLength 到 align(StreamLength, 16) 之间的字节清 0；StreamGpu 是缓冲的
 * GPU 地址，硬件从首 tile 偏移按 16 向下取整处开始读。Surfaces 是 128 项的表面
 * 表，当前帧的三个地址由调用方在提交之前写进 CurrPicTextureIndex 项。
 * OutputAddr、OutputStride、OutputHeightAligned 与 OutputFormat 是后处理器输出
 * 的亮度地址与布局（与 vcodec_av1_layout 的同名参数相同）。DecGpu 与 DecCpu 是
 * 解码器级块的两处地址：全局运动、tile 信息与颗粒缓冲由入口写进 DecCpu 加布局
 * 给出的块内偏移，其余各段由硬件写。CdfInGpu 与 CdfOutGpu 是每作业块两张 CDF
 * 表的 GPU 地址；输入表的内容由调用方先用 vcodec_av1_cdf_prepare 组装。Priv 是
 * 调用方给的写表缓冲，入口填满它。TileSizeBytes 是调用方已知的 tile 大小字段
 * 字节数：1～4 时直接透传给 tile 段（0 = 未知，按码流投票推导；大于 4 时以
 * VCODEC_AV1_BUILD_REJ_TILE 拒绝）。ResvStart 与 ResvSize 是本进程的预留区，只
 * 用于本地核对。TimeoutThreshold 为 0 时两个超时寄存器写固定周期数 0xfffffff，
 * 非 0 时原样写（故障用例写 1）。
 *
 * DecoderLayout 是调用方建解码器时用 vcodec_av1_layout 算的布局，不能为空：内部参考
 * 表面、解码器级块都按它分配，表面表的色度与 mv 地址也按它的偏移填。入口核对本帧
 * 放大后的宽（DXVA 的 width）、高、位深与 tiles.cols 都不超过它的 Width、Height、
 * BitDepth 与 TileCols（编码宽不大于放大后的宽，随之满足），超出时以
 * VCODEC_AV1_BUILD_REJ_DECODER 拒绝，Field 写超出的字段、Value 写本帧的取值；解码器
 * 级块各段的偏移都取它。这一核对保证入口写进 DecCpu 的全局运动、tile 信息、颗粒
 * 缓冲三块与全 0 段图区的清 0，以及硬件写的去块（DbData、DbCtrl）、CDEF、超分辨率、
 * 环路恢复与 mc_sync 各段都落在调用方的分配之内。后处理器输出与码流长度按本帧的
 * 输入另行核对（vcodec_av1_pp_layout、vcodec_av1_stream_size），与 DecoderLayout
 * 无关。
 */
typedef struct VCODEC_AV1_BUILD_IN {
   const DXVA_PicParams_AV1   *Pp;
   const DXVA_Tile_AV1        *Tiles;
   uint32_t                    TileCount;
   uint32_t                    TileSizeBytes;
   uint32_t                    StreamGpu;
   uint8_t                    *StreamCpu;
   uint32_t                    StreamLength;
   uint32_t                    StreamCapacity;
   const VCODEC_AV1_SURFACE   *Surfaces;
   uint64_t                    OutputAddr;
   uint32_t                    OutputStride;
   uint32_t                    OutputHeightAligned;
   uint32_t                    OutputFormat;
   uint64_t                    DecGpu;
   uint8_t                    *DecCpu;
   uint64_t                    CdfInGpu;
   uint64_t                    CdfOutGpu;
   RKG_VID_SUB_PRIV           *Priv;
   uint64_t                    ResvStart;
   uint64_t                    ResvSize;
   uint32_t                    TimeoutThreshold;
   const VCODEC_AV1_LAYOUT    *DecoderLayout;
} VCODEC_AV1_BUILD_IN;

/*
 * 入口的出参。PrimaryRefTexture 是 primary ref 的纹理号，用默认 CDF 时为
 * VCODEC_AV1_INVALID_TEXTURE（0xFF）；DefaultCdf 为 1 表示本帧用默认 CDF
 * （判定见 vcodec_av1_primary_ref_texture）；MissingRefs 的位 i
 * 为 1 表示参考 i 缺失、已填当前帧；TileCount 是本帧的 tile 数；TileSizeBytes
 * 是推导出的 tile 大小字段的字节数；ApplyGrain 为 1 表示本帧施加胶片颗粒。
 */
typedef struct VCODEC_AV1_BUILD_OUT {
   uint32_t     PrimaryRefTexture;
   uint32_t     DefaultCdf;
   uint32_t     MissingRefs;
   uint32_t     TileCount;
   uint32_t     TileSizeBytes;
   uint32_t     ApplyGrain;
} VCODEC_AV1_BUILD_OUT;

/*
 * 入口的出错结果。Code 是原因码，Field 是出错的字段名，Value 是它的取值（与
 * VCODEC_LAYOUT_ERROR 的同名成员相同）。
 *
 * Reg 与 SubCode 只在 Code 为 VCODEC_AV1_BUILD_REJ_WTAB 时有效：Reg 是出错条目的
 * 寄存器偏移（头的字段出错时为 0），SubCode 是写表核对层的原因码（vcodec_wtab.h
 * 的 VCODEC_WTAB_REJ_*，例如地址落在预留区为 VCODEC_WTAB_REJ_IOVA_RESV）。Value
 * 仍是该条目写的值或核对层给出的取值。入口开始时把两者清 0，其它原因码不写这两项；
 * 与 H.264、HEVC、VP9 出错结构的同名成员约定相同。
 */
typedef struct VCODEC_AV1_ERROR {
   uint32_t     Code;
   const char  *Field;
   uint32_t     Value;
   uint32_t     Reg;
   uint32_t     SubCode;
} VCODEC_AV1_ERROR;

/*
 * 每帧一次的入口：核对不支持的取值，核对本帧装得下 DecoderLayout（为空时以
 * VCODEC_AV1_BUILD_REJ_POINTER 拒绝，Field 为 "decoder_layout"），按本帧核对后处理器
 * 输出，核对并补零码流，调跨帧推导与各段，写入口负责的寄存器（码流长度与缓冲长度、
 * 起始偏移、两档超时），按可写表逐条发出写表条目，出表前按内核的规则核对一遍。
 * 写表是单元 2、格式 17。当前帧的三个地址为 0 时以 VCODEC_AV1_BUILD_REJ_ADDR 拒绝。
 *
 * 写表覆盖单元 2 可写表的全部 218 个偏移（值可以为 0），按偏移升序、每个偏移
 * 一条。带地址标志的只有本帧用到的地址寄存器：当前帧的三个地址、全局运动、
 * CDEF、超分辨率与环路恢复的列缓冲、tile 信息、码流、两张 CDF 表、两块 MC
 * 同步、去块数据与控制、后处理器输出的两个地址，分段启用时加段图读地址，施加
 * 颗粒时加颗粒缓冲，帧间帧（含帧内块复制）加七个参考的三组地址；其余地址寄存器
 * 写普通值 0。帧内帧（KEY、INTRA_ONLY，且不是帧内块复制）不用参考，七个参考
 * 地址按普通值写。
 *
 * 不写 swreg0、swreg1 与 64 位地址的高半（内核在启动序列写），也不写 cache 与
 * afbc 段。In 不能为空；Out 可省（NULL）；Err 可省（NULL）。返回
 * VCODEC_AV1_BUILD_OK 或原因码，返回原因码时写表与辅助缓冲可能已部分写入，
 * 调用方不提交。出错结果另带写表出错的寄存器偏移与核对层的原因码（见
 * VCODEC_AV1_ERROR）。
 */
uint32_t
vcodec_av1_build_ex (const VCODEC_AV1_BUILD_IN *In, VCODEC_AV1_BUILD_OUT *Out,
                     VCODEC_AV1_ERROR *Err);

/* 入口原因码的短名（OK、POINTER、ADDR 等）；未知码返回 "?"。 */
const char *
vcodec_av1_build_reason_name (uint32_t Code);

#endif /* VCODEC_AV1_H */
