/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-JPEG

/*
 * VEPU121（RK3588 的四核 JPEG 编码）的寄存器：偏移与位域宏。
 *
 * 只列 JPEG 模式用到的寄存器；写表按"每段写全 184 个寄存器（0x000～0x2DC，未
 * 用到的写 0）"构造，宏给出的是用到的那些偏移与字段。
 *
 * 偏移与位域照两份参考逐个核对：主线寄存器头
 * drivers/media/platform/verisilicon/rockchip_vpu2_regs.h 的 VEPU_REG_* 宏，与
 * MPP mpp/hal/vpu/jpege/hal_jpege_vepu2_v2.c 的 hal_jpege_vepu2_gen_regs（寄存
 * 器号 = 字节偏移 / 4，例如 regs[109] 是 0x1B4）。两份对同一寄存器只有一处含义
 * 不同：0x1AC 主线定义为 H.264 的运动矢量罚分（VEPU_REG_ENC_CTRL4），JPEG 模式
 * 下只有 MPP 写（gen_regs 的 regs[107]），含义以 MPP 为准。
 *
 * 字段名按本库的用途自定，不沿用厂商或主线的拼写；每个字段给一对 *_SHIFT 与
 * *_MASK，取值 = (寄存器 >> 移位) & 掩码，写入 = 清掩码位再放值。
 */

#ifndef VENC_VEPU121_REGS_H
#define VENC_VEPU121_REGS_H

#include <stdint.h>

/* 寄存器号 n（0～183）在核窗口内的字节偏移；一张写表 184 条，最后一条偏移
 * 0x2DC。 */
#define VEPU121_REG(n)            ((n) * 4u)
#define VEPU121_REG_COUNT         184u
#define VEPU121_REG_LAST          0x2DCu

/*
 * 量化表（0x000～0x07C）：亮度、色度各 16 个寄存器，每个寄存器装 4 项，首项在
 * 高字节；项的次序是硬件重排表（venc_jpeg_hw_reorder）。写入前必须先按质量换
 * 算，寄存器必须成块连续写（主线 rockchip_vpu2_hw_jpeg_enc.c 的
 * rockchip_vpu2_jpeg_enc_set_qtable 注释）。
 */
#define VEPU121_QTAB_LUMA(i)      (0x000u + 4u * (i))
#define VEPU121_QTAB_CHROMA(i)    (0x040u + 4u * (i))

/* 0x0C0～0x0C8：输入平面 0、1、2 的地址。NV12 用平面 0、1，I420 用三个，单平面
 * 格式只用平面 0；用不到的写 0。 */
#define VEPU121_IN_PLANE0         0x0C0u
#define VEPU121_IN_PLANE1         0x0C4u
#define VEPU121_IN_PLANE2         0x0C8u

/* 0x0CC、0x0D0：输出起点之前的头余字节（高、低 32 位）。输出起点按 8 字节对齐
 * 时两处都写 0。 */
#define VEPU121_STRM_HDR_REM0     0x0CCu
#define VEPU121_STRM_HDR_REM1     0x0D0u

/* 0x0D4：写输出缓冲的余量字节数；作业完成后读回，值是从输出起点写出的位数，
 * 换字节数除以 8（MPP gen_regs 读回处的注释）。 */
#define VEPU121_STRM_BUF_LIMIT    0x0D4u

/* 0x0D8：AXI 总线配置。本库只写 burst 长度，写 16（0x1000，照 MPP gen_regs 的
 * regs[54]）。 */
#define VEPU121_AXI_CTRL                0x0D8u
#define VEPU121_AXI_CTRL_BURST_SHIFT    8u
#define VEPU121_AXI_CTRL_BURST_MASK     0x3Fu

/* 0x0F0：输出起始位偏移与输入的右侧填充列、底部填充行（均按旋转前的输入方
 * 向计算，列数以 4 像素为单位，行数按像素）。 */
#define VEPU121_OVER_FILL                    0x0F0u
#define VEPU121_OVER_FILL_STRM_START_BIT_SHIFT  16u
#define VEPU121_OVER_FILL_STRM_START_BIT_MASK   0x3Fu
#define VEPU121_OVER_FILL_FILL_RIGHT_SHIFT      4u
#define VEPU121_OVER_FILL_FILL_RIGHT_MASK       0x3u
#define VEPU121_OVER_FILL_FILL_BOTTOM_SHIFT     0u
#define VEPU121_OVER_FILL_FILL_BOTTOM_MASK      0xFu

/* 0x0F4：输入信息。行长按像素（NV12、I420 每像素 1 字节，YUY2、UYVY 按 2，32
 * 位 RGB 按 4）；两个字节余数是亮度、色度平面的起始不对齐部分，分配对齐时写
 * 0。 */
#define VEPU121_INPUT_INFO                  0x0F4u
#define VEPU121_INPUT_INFO_ROW_LEN_MASK     0x3FFFu
#define VEPU121_INPUT_INFO_LUMA_REM_SHIFT   16u
#define VEPU121_INPUT_INFO_LUMA_REM_MASK    0x7u
#define VEPU121_INPUT_INFO_CHROMA_REM_SHIFT 20u
#define VEPU121_INPUT_INFO_CHROMA_REM_MASK  0x7u

/* 0x128：输入控制。格式号 0x128[7:4]：0 I420、1 NV12、2 YUY2（YUYV）、3 UYVY、
 * 7 四字节 RGB（主线 rockchip_vpu2_regs.h 与 MPP vepu_common.c 一致）；旋转
 * 0x128[3:2]：0 不转、1 转 90°、2 转 270°，写值由 venc_jpeg.h 的
 * VENC_JPEG_ROT_FIELD_* 决定。 */
#define VEPU121_IN_CTRL               0x128u
#define VEPU121_IN_CTRL_FMT_SHIFT     4u
#define VEPU121_IN_CTRL_FMT_MASK      0xFu
#define VEPU121_IN_CTRL_ROT_SHIFT     2u
#define VEPU121_IN_CTRL_ROT_MASK      0x3u

/* 0x134：输出码流地址。地址条目，8 字节对齐。 */
#define VEPU121_OUT_STRM              0x134u

/* 0x17C～0x184：RGB 输入的 BT.601 全范围转换系数，16 位定点；A、B、C、E、F
 * 恒写 19589、38443、7504、37008、46740（MPP gen_regs 的 BT.601 一支）。 */
#define VEPU121_RGB_COEF_AB           0x17Cu   /* A 低半字、B 高半字 */
#define VEPU121_RGB_COEF_CE           0x180u   /* C 低半字、E 高半字 */
#define VEPU121_RGB_COEF_F            0x184u   /* F 低半字 */

/* 0x188：RGB 分量的位掩码（最高有效位的位号，各 5 位），只在 RGB 输入时非 0。 */
#define VEPU121_RGB_MASK              0x188u
#define VEPU121_RGB_MASK_R_SHIFT      0u
#define VEPU121_RGB_MASK_R_MASK       0x1Fu
#define VEPU121_RGB_MASK_G_SHIFT      8u
#define VEPU121_RGB_MASK_G_MASK       0x1Fu
#define VEPU121_RGB_MASK_B_SHIFT      16u
#define VEPU121_RGB_MASK_B_MASK       0x1Fu

/* 0x1A0：宏块计数（只读）。内核读回，本库不写。 */
#define VEPU121_ENC_STATE             0x1A0u

/* 0x19C：编码控制。宏块高、宏块宽各 9 位（上限 511，旋转与否均按输入图像的
 * 宏块高与宏块宽填写；分段不旋转时宏块高填本段行数）；帧类型 1 是帧内；编码
 * 格式 2 是 JPEG；bit0 是启动位，由内核写，本库写 0。 */
#define VEPU121_ENC_CTRL                    0x19Cu
#define VEPU121_ENC_CTRL_MB_H_SHIFT         20u
#define VEPU121_ENC_CTRL_MB_H_MASK          0x1FFu
#define VEPU121_ENC_CTRL_MB_W_SHIFT         8u
#define VEPU121_ENC_CTRL_MB_W_MASK          0x1FFu
#define VEPU121_ENC_CTRL_PIC_TYPE_SHIFT     6u
#define VEPU121_ENC_CTRL_PIC_TYPE_MASK      0x3u
#define VEPU121_ENC_CTRL_ENC_FMT_SHIFT      4u
#define VEPU121_ENC_CTRL_ENC_FMT_MASK       0x3u
#define VEPU121_ENC_CTRL_PIC_TYPE_INTRA     (1u << VEPU121_ENC_CTRL_PIC_TYPE_SHIFT)
#define VEPU121_ENC_CTRL_ENC_FMT_JPEG       (2u << VEPU121_ENC_CTRL_ENC_FMT_SHIFT)
#define VEPU121_ENC_CTRL_START              (1u << 0)

/* 0x1A4：字节交换与测试位。输入按 8、16、32 位交换各一位；输出交换三位恒写 7
 * （MPP gen_regs 写 7 << 26）；测试位必须为 0，出表前按掩码核对。 */
#define VEPU121_DATA_ENDIAN             0x1A4u
#define VEPU121_DATA_ENDIAN_IN_SWAP8    (1u << 31)
#define VEPU121_DATA_ENDIAN_IN_SWAP16   (1u << 30)
#define VEPU121_DATA_ENDIAN_IN_SWAP32   (1u << 29)
#define VEPU121_DATA_ENDIAN_OUT_SWAP_SHIFT  26u
#define VEPU121_DATA_ENDIAN_OUT_SWAP_MASK   0x7u
#define VEPU121_DATA_ENDIAN_TEST_MASK       0x03FFFFFFu

/* 0x1AC：分段（JPEG 模式，含义以 MPP 为准）。非末段写 bit24（段末以重启标记
 * 收尾而不写 EOI）；段内重启的宏块行数恒写 0（本库一次交回整张图，不做段内重
 * 启）；标记值是 RSTm 的低 16 位，0xFFD0 起按段号排。 */
#define VEPU121_JPEG_RST                  0x1ACu
#define VEPU121_JPEG_RST_SLICE_END_RST    (1u << 24)
#define VEPU121_JPEG_RST_ROWS_SHIFT       16u
#define VEPU121_JPEG_RST_ROWS_MASK        0xFFu
#define VEPU121_JPEG_RST_MARKER_MASK      0xFFFFu

/* 0x1B4：中断。状态位由硬件置：bit0 中断未认领、1 帧完成、2 片完成、3 熔丝、
 * 4 总线错、5 缓冲满、6 超时；错误掩码 0x70 是总线错、缓冲满与超时三位，任一
 * 置位作业即失败。控制位由用户写：bit8 关中断、bit9 清中断、bit10 超时中断使
 * 能、bit12 时钟门控、bit16 片完成中断使能（只在分段时的非末段写）。ISR 清 0
 * 由内核做。 */
#define VEPU121_INT                       0x1B4u
#define VEPU121_INT_STATUS                (1u << 0)
#define VEPU121_INT_FRAME_READY           (1u << 1)
#define VEPU121_INT_SLICE_READY           (1u << 2)
#define VEPU121_INT_FUSE                  (1u << 3)
#define VEPU121_INT_BUS_ERROR             (1u << 4)
#define VEPU121_INT_BUFFER_FULL           (1u << 5)
#define VEPU121_INT_TIMEOUT               (1u << 6)
#define VEPU121_INT_ERR_MASK              0x70u
#define VEPU121_INT_DISABLE               (1u << 8)
#define VEPU121_INT_CLEAR                 (1u << 9)
#define VEPU121_INT_TIMEOUT_EN            (1u << 10)
#define VEPU121_INT_CLK_GATING            (1u << 12)
#define VEPU121_INT_SLICE_READY_EN        (1u << 16)

#endif /* VENC_VEPU121_REGS_H */
