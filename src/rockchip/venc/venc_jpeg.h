/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-JPEG

/*
 * VEPU121 的 JPEG 编码：为四个核各生成一次基线 JPEG（SOF0、8 位、4:2:0）编码。
 *
 * 库的分工：venc_jpeg.h 声明常量、结构、函数与数值表；venc_jpeg_hdr.c 管质量
 * 换量化表与 JFIF 头；venc_jpeg.c 管配置核对、分段计划、每段的寄存器映像与结
 * 果判定；venc_wtab.c 把映像发成单元 6、格式 0x402 的写表。位域宏在
 * vepu121_regs.h，数值表的数据在 venc_jpeg_tables.c（由
 * venc_jpeg_tables_import.py 从 MPP 生成）。
 *
 * 本文件给出库的输入格式号、尺寸上下限、三组要上板核对的常量与数值表。
 *
 * 约束照 venc_wtab.h 的头注释：纯 C，只包含标准头、本目录的头与 driver/ 的共
 * 享头；不分配内存、不写日志、没有全局可写状态；入参超出范围时返回原因码，出
 * 参给出字段名与取值，由调用方写拒绝原因。
 */

#ifndef VENC_JPEG_H
#define VENC_JPEG_H

#include <stdint.h>

#include "rk3588gpu_wddm.h"
#include "venc_wtab.h"

/*
 * 输入尺寸的上下限与分段数上限。
 *
 * 下限照 MPP 的最小宏块图（一列宏块至少 96×32 才能起 4:2:0 的编码）；上限 8176
 * 是 0x19C 宏块数字段 9 位（掩码 0x1FF，上限 511 个宏块 × 16 像素）装得下的值，
 * 比主线标称的 8192 小一档。分段数上限 4 对应 VEPU121 的四个核。
 */
#define VENC_JPEG_MIN_WIDTH    96u
#define VENC_JPEG_MIN_HEIGHT   32u
#define VENC_JPEG_MAX_DIM      8176u   /* 0x19C 宏块数字段 9 位 */
#define VENC_JPEG_MAX_PARTS    4u

/*
 * 输入格式号。取值只在本库内用，与 0x128[7:4] 的硬件格式号无关，写寄存器时由
 * 库按格式表换算（NV12 1、I420 0、YUY2 2、UYVY 3、BGRA 与 RGBA 7）。
 */
#define VENC_JPEG_IN_NV12      0u   /* Y、CbCr 两平面 */
#define VENC_JPEG_IN_I420      1u   /* Y、Cb、Cr 三平面 */
#define VENC_JPEG_IN_YUY2      2u   /* 单平面，Y0 U Y1 V */
#define VENC_JPEG_IN_UYVY      3u   /* 单平面，U Y0 V Y1 */
#define VENC_JPEG_IN_BGRA      4u   /* 单平面，字节序 B、G、R、A */
#define VENC_JPEG_IN_RGBA      5u   /* 单平面，字节序 R、G、B、A */

/*
 * 标志位。
 */
#define VENC_JPEG_F_NO_APP0    0x1u   /* 不写 JFIF APP0 段 */

/*
 * 三组要上板核对的推断，各做成一处常量，改一处就切换。核对与改法写进
 * rk3588gpu-win/docs/video/encode/jpeg/design.md 的"要上板核对的推断"一节。
 *
 * 1. VENC_JPEG_HW_WRITES_EOI：末段的 EOI（FF D9）由硬件写。依据是两份参考都
 *    不写 EOI：MPP 的 hal_jpege_hdr.c 只有 EOI 的枚举、没有写它的代码，主线的
 *    rockchip_vpu2_jpeg_enc_done 只把长度交给用户。为 0 时
 *    venc_jpeg_trailer 写出 FF D9 两字节，由调用方接在拼好的码流之后。核对用
 *    探针 -jpege 与 -jpegemc 每个末段的段尾判定（失败行提示 hardware did not
 *    write EOI）与 INFO 行的末 8 字节；不符时改 0。
 * 2. VENC_JPEG_DONE_LAST、VENC_JPEG_DONE_PART：末段与非末段作业结束时 0x1B4
 *    里视为完成的位，与内核作业描述的 DoneBit = 0x06 相同。缺省两位都收，推断
 *    是末段报 bit1（帧完成）、非末段报 bit2（片完成）；上板核实后把对应常量收
 *    窄到那一位，内核的 DoneBit 由两类作业共用，保持 0x06 不改。核对用探针
 *    -jpege 每个用例与 -jpegemc 每段 0x1B4 原值的 INFO 行。
 * 3. VENC_JPEG_ROT_FIELD_90、VENC_JPEG_ROT_FIELD_270：0x128[3:2] 旋转字段的取
 *    值，照 MPP 的 hal_jpege_vepu2_gen_regs（MPP_ENC_ROT_90 写 1、
 *    MPP_ENC_ROT_270 写 2）。本库按"90° 是顺时针"写头与文档；开发板上若解出的方
 *    向相反（探针 -jpege 的两个旋转用例按顺时针与逆时针参照各算一次 PSNR），
 *    互换这两个常量。
 */
#define VENC_JPEG_HW_WRITES_EOI      1u
#define VENC_JPEG_DONE_LAST          0x06u   /* 帧完成位 bit1 加片完成位 bit2 */
#define VENC_JPEG_DONE_PART          0x06u
#define VENC_JPEG_ROT_FIELD_90       1u
#define VENC_JPEG_ROT_FIELD_270      2u

/*
 * 数值表（venc_jpeg_tables.c，由 venc_jpeg_tables_import.py 从 MPP 生成）。
 *
 * 两张基准量化表存光栅次序：写 DQT 时按 venc_jpeg_zigzag 换序（Z 字形序号 →
 * 光栅序号），写量化表寄存器时按 venc_jpeg_hw_reorder 换序（光栅序号 → 寄存
 * 器 4 项的装填序号）。四张霍夫曼表是 T.81 表 K.3（亮度 DC）、K.5（亮度 AC）、
 * K.4（色度 DC）、K.6（色度 AC）的 BITS 与 HUFFVAL。
 */
extern const uint8_t venc_jpeg_k1[64];
extern const uint8_t venc_jpeg_k2[64];
extern const uint8_t venc_jpeg_zigzag[64];
extern const uint8_t venc_jpeg_hw_reorder[64];
extern const uint8_t venc_jpeg_dc_l_bits[16];
extern const uint8_t venc_jpeg_dc_l_vals[12];
extern const uint8_t venc_jpeg_ac_l_bits[16];
extern const uint8_t venc_jpeg_ac_l_vals[162];
extern const uint8_t venc_jpeg_dc_c_bits[16];
extern const uint8_t venc_jpeg_dc_c_vals[12];
extern const uint8_t venc_jpeg_ac_c_bits[16];
extern const uint8_t venc_jpeg_ac_c_vals[162];

/* ---- 量化表与头 ---- */

/*
 * 一次 JPEG 编码的配置。配置的核对与分段计划由 venc_jpeg_plan 做（venc_jpeg.c）；
 * 头与寄存器映像都从计划取值，保证出自同一组配置。
 */
typedef struct VENC_JPEG_CFG {
   uint32_t Width;                      /* 可见宽；旋转之前的输入尺寸 */
   uint32_t Height;                     /* 可见高；旋转之前的输入尺寸 */
   uint32_t Input;                      /* 输入格式，VENC_JPEG_IN_* */
   uint32_t Stride;                     /* 输入行距（字节） */
   uint32_t Plane1Offset;               /* 色度平面相对亮度平面的字节偏移；单平面格式为 0 */
   uint32_t Plane2Offset;               /* 第二色度平面（I420 的 Cr）相对亮度平面的字节偏移；其余格式为 0 */
   uint32_t Rotation;                   /* 0、90、270 */
   uint32_t Quality;                    /* 质量 1～100；0 = 用下面两张表 */
   uint8_t  QtabY[64];                  /* 质量为 0 时的亮度量化表，光栅次序 */
   uint8_t  QtabC[64];                  /* 质量为 0 时的色度量化表，光栅次序 */
   uint32_t MaxParts;                   /* 调用方能并行的核数，1～VENC_JPEG_MAX_PARTS */
   uint32_t Flags;                      /* VENC_JPEG_F_* */
} VENC_JPEG_CFG;

/*
 * 一次编码的计划。各段一行宏块、每段一个核；头与每段的寄存器映像都按计划
 * 写，先由 venc_jpeg_plan 核过配置并填满。
 */
typedef struct VENC_JPEG_PLAN {
   uint32_t MbW;                        /* 编码方向的宏块宽（旋转后） */
   uint32_t MbH;                        /* 编码方向的宏块高（旋转后） */
   uint32_t Parts;                      /* 实际段数，1～MaxParts */
   uint32_t Rows[4];                    /* 每段的宏块行数 */
   uint32_t FirstRow[4];                /* 每段第一行的行号 */
   uint32_t Dri;                        /* DRI 段的 Ri 值；0 = 不写 DRI 段 */
   uint8_t  QtabY[64];                  /* 实际用的亮度量化表，光栅次序 */
   uint8_t  QtabC[64];                  /* 实际用的色度量化表，光栅次序 */
   uint32_t HdrSize;                    /* 头长，含 COM 补齐，8 的倍数 */
   uint32_t PartCap[4];                 /* 每段输出缓冲的建议大小（字节，4096 对齐） */
} VENC_JPEG_PLAN;

/*
 * 质量换量化表（IJG 公式，与主线 hantro_jpeg.c 的 jpeg_set_quality、MPP
 * hal_jpege_hdr.c 的 qfactor_to_qf_table 相同）：Scale = Quality < 50 时
 * 5000 / Quality、否则 200 - 2 × Quality（整数除），Out[i] =
 * clip((Base[i] × Scale + 50) / 100, 1, 255)。Base 与 Out 都按光栅次序。
 * Quality 小于 1 按 1、大于 100 按 100 算；配置的核对与拒绝在 venc_jpeg_plan
 * 里做，这里只防越界。
 */
void venc_jpeg_qtable (const uint8_t Base[64], uint32_t Quality, uint8_t Out[64]);

/*
 * 量化表的 16 个寄存器字：R[i] 装 Q 的 4 项、首项在高字节，项的装填次序按
 * venc_jpeg_hw_reorder（主线 rockchip_vpu2_hw_jpeg_enc.c 的
 * rockchip_vpu2_jpeg_enc_set_qtable 把重排后的表按大端 32 位字写入，并要求量
 * 化表寄存器成块连续写；写表按偏移升序发出，满足）。调用方把 R[i] 写到
 * 0x000 + 4i（亮度）与 0x040 + 4i（色度）。
 */
void venc_jpeg_qtab_regs (const uint8_t Q[64], uint32_t R[16]);

/*
 * 头长（含 COM 补齐，8 的倍数）：Flags 有 VENC_JPEG_F_NO_APP0 时不加 APP0 段
 * 的 18 字节，Dri 非 0 时加 DRI 段的 6 字节。四种取值：有 APP0 无 DRI 624（与
 * 主线 hantro_jpeg.h 的 JPEG_HEADER_SIZE 相同）、有 APP0 有 DRI 632、无 APP0
 * 无 DRI 608、无 APP0 有 DRI 616。
 */
uint32_t venc_jpeg_header_size (uint32_t Flags, uint32_t Dri);

/*
 * 写 JFIF 头进 Out，返回写出的字节数（等于 Plan->HdrSize）或 0。
 *
 * 次序照主线 hantro_jpeg.c 的头模板：SOI、APP0（JFIF 1.01、单位 0、密度 1:1、
 * 无缩略图；Flags 有 VENC_JPEG_F_NO_APP0 时不写）、一段 DQT 两张表（各 64 项
 * 按 venc_jpeg_zigzag 换成 Z 字形次序）、SOF0（高 2 字节、宽 2 字节按编码方
 * 向：旋转 90°/270° 时宽高互换，照 MPP mpp_enc_impl.c 的 proc_prep_cfg 与
 * hal_jpege_hdr.c 的 write_jpeg_SOFO_header；Y 采样 0x22 用表 0，Cb、Cr 采样
 * 0x11 用表 1）、DRI（Plan->Dri 非
 * 0 时，位置照 MPP hal_jpege_hdr.c 的 write_jpeg_RestartInterval：SOF0 之后、
 * DHT 之前）、四个 DHT 段（亮度 DC、亮度 AC、色度 DC、色度 AC）、COM 补齐、
 * SOS。COM 段补到 8 字节的倍数，熵编码段由硬件从紧接头的 8 字节对齐地址写
 * （主线 rockchip_vpu2_jpeg_enc_set_buffers 的输出地址 = 缓冲 + 头长，同一做
 * 法），因此 0x0CC、0x0D0 与 0x0F0 的起始位偏移都写 0。
 *
 * 先核 Plan->HdrSize 等于按 Flags 与 Plan->Dri 算出的头长、Cap 装得下头长，
 * 任一不符返回 0、一字节都不写：计划与头必须出自同一组参数，返回 0 让调用方
 * 不会把半个头交给硬件。量化表取 Plan->QtabY、Plan->QtabC。
 */
uint32_t venc_jpeg_header (const VENC_JPEG_CFG *Cfg, const VENC_JPEG_PLAN *Plan,
                           uint8_t *Out, uint32_t Cap);

/* ---- 配置核对与分段计划 ---- */

/*
 * 原因码：venc_jpeg_plan 的返回值，也是 VENC_JPEG_ERROR 的 Code。判定次序就
 * 是编号次序，同时违反两项时先判编号小的（判定次序表见 venc_jpeg_plan）。
 * 结果判定的原因码接着从 11 编号。
 */
#define VENC_JPEG_OK            0u   /* 通过 */
#define VENC_JPEG_REJ_INPUT     1u   /* Cfg 或 Plan 为空 */
#define VENC_JPEG_REJ_ROTATION  2u   /* Rotation 不是 0、90、270 */
#define VENC_JPEG_REJ_WIDTH     3u   /* 编码宽不在 96～8176 */
#define VENC_JPEG_REJ_HEIGHT    4u   /* 编码高不在 32～8176 */
#define VENC_JPEG_REJ_FORMAT    5u   /* Input 大于 5 */
#define VENC_JPEG_REJ_STRIDE    6u   /* 行距不满足输入格式的要求 */
#define VENC_JPEG_REJ_PLANE     7u   /* 平面偏移不满足输入格式的要求 */
#define VENC_JPEG_REJ_QUALITY   8u   /* Quality 大于 100，或为 0 且表里有 0 */
#define VENC_JPEG_REJ_PARTS     9u   /* MaxParts 为 0 或大于 4 */
#define VENC_JPEG_REJ_FLAGS     10u  /* Flags 有 VENC_JPEG_F_NO_APP0 以外的位 */

/*
 * 核对拒绝的出参。Code 与返回值相同；Field 是字段名（静态字符串，调用方写拒
 * 绝原因时用）；Value 是字段的取值；Reg 在原因落在量化表的某一项时放该项的
 * 下标；SubCode 是行距与平面偏移同一原因下的细分（行距 1 下限、2 对齐、3 上
 * 限；平面 1 多余偏移、2 对齐、3 下限，各码的含义见 venc_jpeg_plan 的注释）。
 * 不用的成员为 0。
 */
typedef struct VENC_JPEG_ERROR {
   uint32_t    Code;      /* 原因码 */
   const char *Field;     /* 字段名，如 "stride"、"plane1_offset" */
   uint32_t    Value;     /* 字段的取值 */
   uint32_t    Reg;       /* 量化表项的下标（VENC_JPEG_REJ_QUALITY） */
   uint32_t    SubCode;   /* 细分（VENC_JPEG_REJ_STRIDE、_PLANE） */
} VENC_JPEG_ERROR;

/*
 * 按编码方向核对配置，通过时填分段计划，返回 VENC_JPEG_OK 或原因码。
 *
 * 判定次序与各码的出参（同时违反两项时先判编号小的）：
 *
 * | 码 | 条件 | Field | Value | SubCode / Reg |
 * |---|---|---|---|---|
 * | 0 | 通过 | — | — | — |
 * | 1 | Cfg 或 Plan 为空 | "cfg" / "plan" | 0 | — |
 * | 2 | Rotation 不是 0、90、270 | "rotation" | 取值 | — |
 * | 3 | 编码宽不在 96～8176 | 编码宽来自哪个字段："width"（不旋转）或 "height"（旋转） | 取值 | — |
 * | 4 | 编码高不在 32～8176 | "height" 或 "width"（编码高来自哪个字段） | 取值 | — |
 * | 5 | Input 大于 5 | "input" | 取值 | — |
 * | 6 | 行距：1 低于 Width × Bpp；2 不是对齐要求的倍数；3 除以 Bpp 大于 16383 | "stride" | Stride | 1～3 |
 * | 7 | 平面：1 格式用不到的偏移非 0；2 不是 8 的倍数；3 小于下限 | "plane1_offset" / "plane2_offset"（先判 1 号平面再判 2 号） | 偏移 | 1～3 |
 * | 8 | Quality 大于 100；或 Quality 为 0 且表里有 0 | "quality"；"qtab_y" / "qtab_c" | 取值 | 表的下标放 Reg |
 * | 9 | MaxParts 为 0 或大于 4 | "max_parts" | 取值 | — |
 * | 10 | Flags 有 VENC_JPEG_F_NO_APP0 以外的位 | "flags" | 取值 | — |
 *
 * 六种输入的每像素字节数 Bpp 与行距的字节对齐照 MPP vepu_common.c 的
 * get_vepu_pixel_stride：NV12 1 字节、8 的倍数；I420 1 字节、16 的倍数；YUY2
 * 与 UYVY 2 字节、16 的倍数；BGRA 与 RGBA 4 字节、32 的倍数。行长寄存器
 * 0x0F4 的字段 14 位（VEPU121_INPUT_INFO_ROW_LEN_MASK），行距除以 Bpp 不得超
 * 过 16383。行距不满足时拒绝，不照 MPP 向上对齐后继续编：对齐后的行距与缓冲
 * 的实际行距不同，编出的图错位。
 *
 * 平面偏移须是 8 的倍数（0x0F4 的起始字节余数 3 位）；下限按输入方向的
 * align16(Height) 行算：硬件按 16 行的宏块读输入，底部填充行是否真的不读没
 * 有原文，本库要求分配盖住整个宏块行。NV12 的 Plane1Offset ≥ Stride ×
 * align16(Height)；I420 的 Plane1Offset 同式，Plane2Offset ≥ Plane1Offset +
 * (Stride / 2) × (align16(Height) / 2)（色度行距是亮度的一半，照 MPP
 * vepu_common.c 的 get_vepu_offset_cfg）。
 *
 * 分段规则：N = MaxParts。下列任一成立时不分段（一段，Dri = 0）：N < 2；
 * Rotation 不为 0（旋转时整张图一个作业，理由见 design.md）；编码方向
 * We × He ≤ 1280 × 720 且（He ≤ 720 或 We ≤ 720）（MPP hal_jpege_vepu2_get_task
 * 的小图条件）；MbW × ceil(MbH / N) > 0xFFFF（DRI 的 Ri 是 16 位，T.81
 * B.2.4.4，放不下时不分段）。否则每段 per = ceil(MbH / N) 行，末段取余数，
 * 行数为 0 的段不算；Dri = MbW × per。N = 4 时与 MPP 的 ALIGN(mb_h, 4) / 4
 * 相同。
 *
 * PartCap[k] = align(MbW × 16 × Rows[k] × 16 × 2, 4096)：按每像素 2 字节算，
 * 出处是主线 rockchip_vpu_hw.c 的 JPEG 编码格式 max_depth = 2（hantro_v4l2.c
 * 的缺省 sizeimage = header_size + 宽 × 高 × max_depth）。MPP
 * hal_jpege_vepu2_get_task 给每段 width × height / 2 字节，是同一尺寸的 1/4；
 * MPP 原始公式未核实，按 [推断] 记，本库按上面的每像素 2 字节取。
 *
 * HdrSize = venc_jpeg_header_size(Flags, Dri)；QtabY、QtabC 在质量 1～100 时
 * 由 venc_jpeg_qtable 从 K.1、K.2 算出，质量 0 时就是调用方的两张表。拒绝时
 * Plan 整个清 0；通过时 Parts 之后的段槽（Rows、FirstRow、PartCap）写 0。
 * Err 可省（NULL）。
 */
uint32_t venc_jpeg_plan (const VENC_JPEG_CFG *Cfg, VENC_JPEG_PLAN *Plan,
                         VENC_JPEG_ERROR *Err);

/*
 * 原因码的短名：OK、INPUT、ROTATION、WIDTH、HEIGHT、FORMAT、STRIDE、PLANE、
 * QUALITY、PARTS、FLAGS、PART、ADDRESS、OUT_CAP；未知值返回 "?"。
 */
const char *venc_jpeg_reason_name (uint32_t Code);

/* ---- 寄存器映像、尾与结果 ---- */

/*
 * 一次编码的每段寄存器映像。R[n] 是核窗口内偏移 n × 4 的寄存器（n = 0～183，
 * 即 0x000～0x2DC）；每段写全 184 个寄存器，未用到的写 0，不依赖上一作业留下
 * 的值。映像由 venc_jpeg_img 按计划与本步传入的地址写出，发成写表由
 * venc_wtab 做。
 */
typedef struct VENC_JPEG_IMG {
   uint32_t R[184];                     /* R[n] 是偏移 n × 4 的寄存器 */
} VENC_JPEG_IMG;

/*
 * 映像的拒绝码：venc_jpeg_img 的返回值，接上面的配置核对码从 11 编号，判定
 * 次序就是编号次序。
 */
#define VENC_JPEG_REJ_PART      11u   /* Part 不小于 Plan->Parts */
#define VENC_JPEG_REJ_ADDRESS   12u   /* InGpu 或 OutGpu 为 0、不是 8 的倍数，或输入地址加偏移超出 32 位 */
#define VENC_JPEG_REJ_OUT_CAP   13u   /* OutCap 小于 8 */

/*
 * 结果判定的原因码：venc_jpeg_result 的返回值，一套独立的码（与核对码不共编
 * 号），判定次序就是编号次序，同时违反两项时先判编号小的（判定次序表见
 * venc_jpeg_result）。
 */
#define VENC_JPEG_RES_OK            0u   /* 通过，*Bytes = BsBytes */
#define VENC_JPEG_RES_INPUT         1u   /* R 或 Bytes 为空；Size、Version 不对 */
#define VENC_JPEG_RES_READ          2u   /* ReadOk 为 0，结果环一项没有读到 */
#define VENC_JPEG_RES_VERDICT       3u   /* Verdict 不是 RKGPU_VID_ENC_RD_DONE */
#define VENC_JPEG_RES_STATUS        4u   /* Status 有 0x70（总线错、缓冲满、超时）之一 */
#define VENC_JPEG_RES_NOT_DONE      5u   /* Status 没有视为完成的位 */
#define VENC_JPEG_RES_LENGTH_ZERO   6u   /* BsBytes 为 0 */
#define VENC_JPEG_RES_LENGTH_MAX    7u   /* BsBytes 大于 OutCap */

/*
 * 第 Part 段的寄存器映像，返回 VENC_JPEG_OK 或映像的拒绝码。
 *
 * 判定次序与各码的出参（Cfg、Plan、Img 为空按 VENC_JPEG_REJ_INPUT，Field
 * "cfg" / "plan" / "img"；同时违反两项时先判编号小的）：
 *
 * | 码 | 条件 | Field | Value |
 * |---|---|---|---|
 * | 11 | Part 不小于 Plan->Parts | "part" | Part |
 * | 12 | InGpu 或 OutGpu 为 0 或不是 8 的倍数；或输入地址加平面偏移与本段偏移超出 0xFFFFFFFF | "in_gpu" / "out_gpu"（先 InGpu 后 OutGpu） | 取值 |
 * | 13 | OutCap 小于 8 | "out_cap" | OutCap |
 *
 * 拒绝时 Img 整个清 0；Err 可省（NULL）。
 *
 * 假定 Plan 来自同一个 Cfg 的 venc_jpeg_plan，不重核配置，只核本步新传入的
 * Part、两个地址与容量：同一组参数核两遍，两处次序不同时原因会互相矛盾。地
 * 址须是 8 的倍数（地址寄存器按 8 字节对齐核对，写表的地址条目同一要求）；
 * 输入地址的溢出指平面 0、1、2 三处"基址加平面偏移加本段偏移"里最大的一处
 * 超出 32 位——地址寄存器 32 位，超出即回卷，硬件按回卷后的地址读内存。InGpu
 * 或 OutGpu 为 0 也按 12 拒：0 是"没有给地址"，写到寄存器里硬件读不出输入。
 *
 * 映像先整个清 0，再写下面各项（写法照 MPP hal_jpege_vepu2_gen_regs 与
 * multi_core_start 的单核、分段两路；头由库写在输出缓冲开头，分段时第 0 段
 * 与第 k 段同一写法）：
 *
 * | 偏移 | 写入 |
 * |---|---|
 * | 0x000～0x07C | venc_jpeg_qtab_regs(Plan->QtabY) 在 0x000 起 16 个字、(Plan->QtabC) 在 0x040 起 16 个字 |
 * | 0x0C0 | InGpu + FirstRow × 16 × Stride |
 * | 0x0C4 | NV12：InGpu + Plane1Offset + FirstRow × 8 × Stride；I420：InGpu + Plane1Offset + FirstRow × 8 × Stride / 2；其余格式 0 |
 * | 0x0C8 | I420：InGpu + Plane2Offset + FirstRow × 8 × Stride / 2；其余格式 0。用不到的平面写 0（照主线 rockchip_vpu2_jpeg_enc_set_buffers 只写用到的平面；MPP 把三个平面都填同一块缓冲，不照） |
 * | 0x0CC、0x0D0 | 0（输出起点 8 字节对齐，没有头余字节） |
 * | 0x0D4 | OutCap，从 OutGpu 起可写的字节数 |
 * | 0x0D8 | 0x00001000（AXI burst 长度 16） |
 * | 0x0F0 | 裁剪填充：x_fill 在 [5:4]（列数以 4 像素为单位），末段的 y_fill 在 [3:0]，非末段写 0（底部填充行属于末段，照 MPP multi_core_start 不旋转的一支）；x_fill = (align16(Width) − Width) / 4、y_fill = align16(Height) − Height，均按旋转前的输入方向计算（MPP 的 syntax->width/height 为编码方向尺寸，hal_jpege_vepu2_gen_regs 在旋转时先交换回输入方向再计算填充）；起始位偏移 [21:16] 写 0 |
 * | 0x0F4 | Stride / Bpp（每像素字节数按输入格式 1、1、2、2、4、4） |
 * | 0x128 | 输入格式码在 [7:4]（I420 0、NV12 1、YUY2 2、UYVY 3、BGRA 与 RGBA 7），旋转字段在 [3:2]（不旋转 0，旋转取 VENC_JPEG_ROT_FIELD_*） |
 * | 0x134 | OutGpu，本段熵编码段的起点（第 0 段 = 输出缓冲 + HdrSize） |
 * | 0x17C～0x184 | BT.601 全范围的转换系数：0x17C 低半字 A 19589、高半字 B 38443；0x180 低半字 C 7504、高半字 E 37008；0x184 F 46740。六种输入都写（YUV 输入不再经这组系数，写了不影响） |
 * | 0x188 | RGB 分量的位掩码（最高有效位的位号）：R 在 [4:0]、G 在 [12:8]、B 在 [20:16]；BGRA 写 R 23、G 15、B 7（0x00070F17），RGBA 写 R 7、G 15、B 23（0x00170F07），其余格式 0。取值见函数注释的说明 |
 * | 0x19C | 不旋转时 Rows[Part] 在 [28:20]、MbW 在 [16:8]；旋转（不分段）时输入方向的宏块高 ceil(Height / 16) 在 [28:20]、宏块宽 ceil(Width / 16) 在 [16:8]（硬件按输入方向读宏块再在内部旋转输出）；帧内 1 在 [7:6]、JPEG 2 在 [5:4]；bit0 启动位写 0，由内核写 |
 * | 0x1A4 | 输入按 8、16、32 位交换（bit31、30、29）与输出交换恒写 7（[28:26]）：四种 YUV 输入三位全开（0xFC000000），BGRA、RGBA 只开 32 位（0x3C000000）；测试位必须为 0 |
 * | 0x1AC | 非末段写 bit24（段末以重启标记收尾）与标记低 16 位 0xFFD0 + Part，末段只写标记；[23:16]（段内重启的宏块行数）恒 0（本库一次交回整张图，不做段内重启） |
 * | 0x1B4 | 时钟门控 bit12 与超时中断使能 bit10（0x00001400）；非末段再写片完成中断使能 bit16（0x00011400），末段不写——片完成中断只出现在以 RST 收尾的作业里，与 0x1AC bit24 一致（作业校验的要求） |
 *
 * 末段指 Part 等于 Plan->Parts − 1；不分段时那一段就是末段。
 */
uint32_t venc_jpeg_img (const VENC_JPEG_CFG *Cfg, const VENC_JPEG_PLAN *Plan,
                        uint32_t Part, uint32_t InGpu, uint32_t OutGpu,
                        uint32_t OutCap, VENC_JPEG_IMG *Img, VENC_JPEG_ERROR *Err);

/*
 * 码流的尾：写出 EOI（FF D9）两字节，返回写出的字节数（2）或 0。
 *
 * VENC_JPEG_HW_WRITES_EOI 为 1（缺省）时末段的 EOI 由硬件写，本函数直接返回
 * 0、不写缓冲，调用方没有尾要接；为 0 时由本函数写出 FF D9，调用方把它接在
 * 拼好的码流之后。Out 为空或 Cap 小于 2 时返回 0、一字节不写。
 */
uint32_t venc_jpeg_trailer (uint8_t *Out, uint32_t Cap);

/*
 * 按结果环一项判定该段是否成功，返回 VENC_JPEG_RES_OK 或原因码；通过时
 * *Bytes 给出该段码流的字节数，不通过时 *Bytes 写 0（Bytes 非空时）。
 *
 * R 是内核结果环的一项（rkgpu_video_enc_result，rk3588gpu_wddm.h）：Status 是
 * 0x1B4 的原值（含控制位），BsBytes 是内核已除以 8 的码流字节数，Verdict 取
 * RKGPU_VID_ENC_RD_*，ReadOk 为 0 表示没有读到。Last 非 0 表示这一项是末段作
 * 业——末段与非末段视为完成的位可能不同（VENC_JPEG_DONE_LAST、_PART）。
 *
 * 判定次序与各码的出参（同时违反两项时先判编号小的）：
 *
 * | 码 | 条件 | Field | Value | SubCode / Reg |
 * |---|---|---|---|---|
 * | 0 | 通过，*Bytes = BsBytes | — | — | — |
 * | 1 | R 或 Bytes 为空；R->Size 不是 64（sizeof(rkgpu_video_enc_result)）；R->Version 不是 RKGPU_VIDEO_ENC_RESULT_VERSION | "result" / "bytes" / "result.size" / "result.version" | 取值 | — |
 * | 2 | ReadOk 为 0 | "result.read_ok" | 0 | — |
 * | 3 | Verdict 不是 RKGPU_VID_ENC_RD_DONE | "result.verdict" | Verdict | — |
 * | 4 | Status 与 VEPU121_INT_ERR_MASK（0x70）相与非 0 | "result.status" | Status | SubCode = Status 与 0x70 相与 |
 * | 5 | Status 与（Last 非 0 取 VENC_JPEG_DONE_LAST、否则 VENC_JPEG_DONE_PART）相与为 0 | "result.status" | Status | SubCode = 用到的掩码 |
 * | 6 | BsBytes 为 0 | "result.bs_bytes" | 0 | — |
 * | 7 | BsBytes 大于 OutCap | "result.bs_bytes" | BsBytes | Reg = OutCap |
 *
 * 等于 OutCap 可以：容量是余量，恰好写满不算溢出。Err 可省（NULL）。
 */
uint32_t venc_jpeg_result (const rkgpu_video_enc_result *R, uint32_t Last,
                           uint32_t OutCap, uint32_t *Bytes, VENC_JPEG_ERROR *Err);

/*
 * 结果原因码的短名：OK、INPUT、READ、VERDICT、STATUS、NOT_DONE、LENGTH_ZERO、
 * LENGTH_MAX；未知值返回 "?"。
 */
const char *venc_jpeg_result_reason_name (uint32_t Code);

/* ---- 写表 ---- */

/*
 * 把一段的寄存器映像发成单元 6、格式号 0x402 的写表，返回 VENC_WTAB_OK 或写表
 * 的原因码。
 *
 * 先按单元 6 初始化头（venc_wtab_init_unit），再按偏移升序发 184 条：偏移 0x000
 * 起每条一个寄存器，值取 Img->R[n]，值为 0 的条目照样发（一次作业写全 184 个寄
 * 存器，不依赖上一作业留下的值）。四个地址寄存器 0x0C0、0x0C4、0x0C8、0x134 在
 * 值非 0 时带地址标志，其余按普通值发——用不到的平面在映像里是 0，按普通值发，
 * 内核的地址一步对"在地址表里、没标地址而值为 0"的条目直接放行。最后按单元 6
 * 排序并核对（venc_wtab_finish_unit）：范围 0x000～0x2DC、可写表、重复、标志位、
 * 地址表与地址范围，以及 0x19C、0x1A4、0x1AC、0x1B4 四个控制寄存器的整表核对。
 *
 * ResvStart、ResvSize 是本进程的预留区（ResvSize 为 0 表示没有预留区），与
 * venc_wtab_check 的入参相同。WErr 可省（NULL）。Img 为空或 Priv 为空时按
 * VENC_WTAB_REJ_MAGIC 拒绝，字段名 "img" / "priv"：空指针没有别的原因码可用，只
 * 为不让函数解引用空指针。
 */
uint32_t
venc_jpeg_emit (const VENC_JPEG_IMG *Img, VENC_WTAB_PRIV *Priv,
                uint64_t ResvStart, uint64_t ResvSize,
                VENC_WTAB_ERROR *WErr);

#endif /* VENC_JPEG_H */
