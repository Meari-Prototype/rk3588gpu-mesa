/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-ENC-H264、VID-ENC-HEVC、VID-ENC-JPEG

/*
 * VEPU580 编码核的寄存器：H.264 写表用到的八段。
 *
 * 写表里的 Reg 就是这里的字节偏移，寄存器号 = 偏移 / 4。每个字段给出所在寄存
 * 器的偏移、移位与掩码：值 = (寄存器 >> 移位) & 掩码。字段名按本库的用途自定，
 * 不沿用厂商的拼写；位与宽度照厂商的寄存器结构（hal_h264e_vepu580_reg.h、
 * vepu580_common.h）逐个核对数值。段的范围见 docs 的 h264-regs 目录。
 *
 * | 段 | 偏移 | 内容 |
 * |---|---|---|
 * | 控制 | 0x0000～0x005C | 产品号、启动、清除、中断、总线、看门狗、QoS、功能使能、核号 |
 * | 基础 | 0x0280～0x03F4 | 地址、尺寸与填充、输入格式、行距、码率开关、片切分、运动搜索、语法 |
 * | 码率 | 0x1000～0x10E0 | QP 调整、偏差阈值、ROI 的 QP 上下限、AQ 阈值与步进、色度的 KLUT 权重 |
 * | 参数 | 0x1700～0x19CC | 帧内代价的阈值与权重、量化偏置、自适应变换的阈值与权重、运动搜索的 SQI、帧内预测的权重、λ 表 |
 * | RDO | 0x2000～0x21E4 | 模式判决各档的代价阈值与权重、分割与涂抹的阈值、帧内预分析 |
 * | 缩放 | 0x2200～0x2C98 | 六个缩放列表、16x16 与 32x32 的正反量化表、直流系数、时钟选择 |
 * | OSD | 0x3000～0x347C | 反色与区域开关、八个区域的位置与地址、256 色调色板 |
 * | 状态 | 0x4000～0x4034 | 本帧码流长度、SSE、QP 和、编码状态、码流指针、总线状态、片数 |
 *
 * 不在本文件的偏移：
 * - 控制段 0x004 起的保留偏移。
 * - 基础段 0x2E0～0x2FC 保留；0x304 是双核握手，由内核写，本库不写；
 *   0x308、0x30C、0x33C～0x34C、0x35C、0x36C、0x37C、0x384～0x38C、0x394～
 *   0x39C、0x3A8～0x3AC、0x3E0～0x3EC 保留，不写。
 * - 码率段 0x102C、0x1064～0x106C、0x1078～0x107C 保留。
 * - 参数段 0x172C、0x1734～0x173C、0x175C、0x1780～0x17FC、0x18D0～0x18FC
 *   保留；0x19D0～0x1AFC 保留，0x1B00～0x1CD4 是 HEVC 的帧内预分析类，H.264
 *   不写。
 * - OSD 段 0x300C、0x3070～0x307C 保留。
 *
 * 0x0000、0x0010、0x0014、0x0020、0x0024、0x0028、0x002C 由内核自管，本库
 * 不写；这七个偏移的字段写在这里，是因为接口文档与探针按它们解读内核写下的
 * 值（产品号、启动命令、中断的十路状态）。
 */

#ifndef VENC_VEPU580_REGS_H
#define VENC_VEPU580_REGS_H

#include <stdint.h>

/* 取字段：寄存器右移、再按掩码截断。 */
static inline uint32_t
venc_reg_field_get (uint32_t Reg, uint32_t Shift, uint32_t Mask)
{
   return (Reg >> Shift) & Mask;
}

/* 写字段：清掉掩码覆盖的位，再放进去。Value 超出字段宽度时按掩码截断。 */
static inline uint32_t
venc_reg_field_set (uint32_t Reg, uint32_t Shift, uint32_t Mask,
                    uint32_t Value)
{
   return (Reg & ~(Mask << Shift)) | ((Value & Mask) << Shift);
}

/*
 * 控制段（0x0000～0x005C）。
 */

/* 0x0000（寄存器 0）：产品号。探测时读一次，用来核对窗口映射是否成功。 */
#define VENC_580_REG_ID               0x0000u
#define VENC_580_ID_SUB_VER_SHIFT     0u
#define VENC_580_ID_SUB_VER_MASK      0x000000FFu
#define VENC_580_ID_CAP_SHIFT         8u
#define VENC_580_ID_CAP_MASK          0x00000001u
#define VENC_580_ID_HEVC_CAP_SHIFT    9u
#define VENC_580_ID_HEVC_CAP_MASK     0x00000001u
#define VENC_580_ID_RES_CAP_SHIFT     12u
#define VENC_580_ID_RES_CAP_MASK      0x0000000Fu
#define VENC_580_ID_OSD_CAP_SHIFT     16u
#define VENC_580_ID_OSD_CAP_MASK      0x00000003u
#define VENC_580_ID_FILT_CAP_SHIFT    18u
#define VENC_580_ID_FILT_CAP_MASK     0x00000003u
#define VENC_580_ID_BFRM_CAP_SHIFT    20u
#define VENC_580_ID_BFRM_CAP_MASK     0x00000001u
#define VENC_580_ID_FBC_CAP_SHIFT     21u
#define VENC_580_ID_FBC_CAP_MASK      0x00000003u
#define VENC_580_ID_IP_ID_SHIFT       24u
#define VENC_580_ID_IP_ID_MASK        0x000000FFu

/* 0x0010：启动。内核在写完其余寄存器之后写这一笔。命令 1 表示按链表编码。 */
#define VENC_580_REG_START            0x0010u
#define VENC_580_START_LINK_NUM_SHIFT 0u
#define VENC_580_START_LINK_NUM_MASK  0x000000FFu
#define VENC_580_START_CMD_SHIFT      8u
#define VENC_580_START_CMD_MASK       0x00000003u

/* 0x0014：清除。安全清除让硬件等流水线停下再清中断。 */
#define VENC_580_REG_CLEAR            0x0014u
#define VENC_580_CLEAR_SAFE_SHIFT     0u
#define VENC_580_CLEAR_SAFE_MASK      0x00000001u
#define VENC_580_CLEAR_FORCE_SHIFT    1u
#define VENC_580_CLEAR_FORCE_MASK     0x00000001u

/*
 * 0x0020 中断使能、0x0024 中断屏蔽、0x0028 中断清除、0x002C 中断状态：四个
 * 寄存器同布局，每路一位，位号与含义相同。使能置 1 表示这一路报中断，屏蔽置 1
 * 表示不报，清除置 1 清掉这一路；状态由硬件置位，写回读到的值即认领。
 */
#define VENC_580_REG_IRQ_ENABLE       0x0020u
#define VENC_580_REG_IRQ_MASK         0x0024u
#define VENC_580_REG_IRQ_CLEAR        0x0028u
#define VENC_580_REG_IRQ_STATE        0x002Cu

#define VENC_580_IRQ_DONE_SHIFT           0u
#define VENC_580_IRQ_DONE_MASK            0x00000001u
#define VENC_580_IRQ_LINK_NODE_DONE_SHIFT 1u
#define VENC_580_IRQ_LINK_NODE_DONE_MASK  0x00000001u
#define VENC_580_IRQ_CLEAR_DONE_SHIFT     2u
#define VENC_580_IRQ_CLEAR_DONE_MASK      0x00000001u
#define VENC_580_IRQ_SLICE_DONE_SHIFT     3u
#define VENC_580_IRQ_SLICE_DONE_MASK      0x00000001u
#define VENC_580_IRQ_STREAM_OVFL_SHIFT    4u
#define VENC_580_IRQ_STREAM_OVFL_MASK     0x00000001u
#define VENC_580_IRQ_BUS_FULL_SHIFT       5u
#define VENC_580_IRQ_BUS_FULL_MASK        0x00000001u
#define VENC_580_IRQ_WBUS_ERR_SHIFT       6u
#define VENC_580_IRQ_WBUS_ERR_MASK        0x00000001u
#define VENC_580_IRQ_RBUS_ERR_SHIFT       7u
#define VENC_580_IRQ_RBUS_ERR_MASK        0x00000001u
#define VENC_580_IRQ_WATCHDOG_SHIFT       8u
#define VENC_580_IRQ_WATCHDOG_MASK        0x00000001u
#define VENC_580_IRQ_LINK_ERR_SHIFT       9u
#define VENC_580_IRQ_LINK_ERR_MASK        0x00000001u

/*
 * 0x0030：总线映射。前四位是四路写的顺序，接着是六路读写的大小端转换，末三位
 * 是压缩与行缓冲的参数。每一项的取值由后续的设置函数给出。
 */
#define VENC_580_REG_BUS_MAP             0x0030u
#define VENC_580_BUS_MAP_ORDER_LPF_W_SHIFT 0u
#define VENC_580_BUS_MAP_ORDER_LPF_W_MASK  0x00000001u
#define VENC_580_BUS_MAP_ORDER_CMV_W_SHIFT 1u
#define VENC_580_BUS_MAP_ORDER_CMV_W_MASK  0x00000001u
#define VENC_580_BUS_MAP_ORDER_DSP_W_SHIFT 2u
#define VENC_580_BUS_MAP_ORDER_DSP_W_MASK  0x00000001u
#define VENC_580_BUS_MAP_ORDER_RFP_W_SHIFT 3u
#define VENC_580_BUS_MAP_ORDER_RFP_W_MASK  0x00000001u
#define VENC_580_BUS_MAP_EDIN_SRC_SHIFT    4u
#define VENC_580_BUS_MAP_EDIN_SRC_MASK     0x0000000Fu
#define VENC_580_BUS_MAP_EDIN_MEI_W_SHIFT  8u
#define VENC_580_BUS_MAP_EDIN_MEI_W_MASK   0x0000000Fu
#define VENC_580_BUS_MAP_EDIN_BS_W_SHIFT   12u
#define VENC_580_BUS_MAP_EDIN_BS_W_MASK    0x00000007u
#define VENC_580_BUS_MAP_EDIN_LKT_R_SHIFT  15u
#define VENC_580_BUS_MAP_EDIN_LKT_R_MASK   0x0000000Fu
#define VENC_580_BUS_MAP_EDIN_ROI_R_SHIFT  19u
#define VENC_580_BUS_MAP_EDIN_ROI_R_MASK   0x0000000Fu
#define VENC_580_BUS_MAP_EDIN_LKT_W_SHIFT  23u
#define VENC_580_BUS_MAP_EDIN_LKT_W_MASK   0x0000000Fu
#define VENC_580_BUS_MAP_AFBC_BSIZE_SHIFT  27u
#define VENC_580_BUS_MAP_AFBC_BSIZE_MASK   0x00000001u
#define VENC_580_BUS_MAP_ORDER_EBUF_W_SHIFT 28u
#define VENC_580_BUS_MAP_ORDER_EBUF_W_MASK  0x00000001u
#define VENC_580_BUS_MAP_EDIN_REC_NFBC_SHIFT 29u
#define VENC_580_BUS_MAP_EDIN_REC_NFBC_MASK 0x00000007u

/* 0x0034：总线配置。bit7 是读通道未完成事务的判定位（厂商名 dspr_otsd），厂商
 * 每帧写 1。位 16 起的八位是总线应答的门控。 */
#define VENC_580_REG_BUS_CFG             0x0034u
#define VENC_580_BUS_CFG_DSP_R_PENDING_SHIFT 7u
#define VENC_580_BUS_CFG_DSP_R_PENDING_MASK 0x00000001u
#define VENC_580_BUS_CFG_AXI_RESP_CKE_SHIFT 16u
#define VENC_580_BUS_CFG_AXI_RESP_CKE_MASK  0x000000FFu

/*
 * 0x0038：看门狗。低 24 位是超时计数，每 256 个核心时钟减一，所以写
 * 时限毫秒数 × (核心时钟 Hz / 256000)；高 8 位是本库原样保留的负载阈值，硬件
 * 不参与超时判定。
 */
#define VENC_580_REG_WATCHDOG            0x0038u
#define VENC_580_WATCHDOG_LIMIT_SHIFT    0u
#define VENC_580_WATCHDOG_LIMIT_MASK     0x00FFFFFFu
#define VENC_580_WATCHDOG_KEEP_LOAD_SHIFT 24u
#define VENC_580_WATCHDOG_KEEP_LOAD_MASK 0x000000FFu

/* 0x003C：QoS。四档紧迫度，每档三位；本库不动，写 0。 */
#define VENC_580_REG_QOS                 0x003Cu
#define VENC_580_QOS_HURRY_EN_SHIFT      0u
#define VENC_580_QOS_HURRY_EN_MASK       0x00000001u
#define VENC_580_QOS_HURRY_LOW_SHIFT     1u
#define VENC_580_QOS_HURRY_LOW_MASK      0x00000007u
#define VENC_580_QOS_HURRY_MID_SHIFT     4u
#define VENC_580_QOS_HURRY_MID_MASK      0x00000007u
#define VENC_580_QOS_HURRY_HIGH_SHIFT    7u
#define VENC_580_QOS_HURRY_HIGH_MASK     0x00000007u

/* 0x0040：QoS 的统计周期。 */
#define VENC_580_REG_QOS_STAT_PERIOD     0x0040u
#define VENC_580_QOS_STAT_PERIOD_SHIFT   0u
#define VENC_580_QOS_STAT_PERIOD_MASK    0x0000FFFFu

/* 0x0044、0x0048、0x004C：低、中、高三档的紧迫度阈值，整寄存器宽。 */
#define VENC_580_REG_QOS_THD_LOW         0x0044u
#define VENC_580_REG_QOS_THD_MID         0x0048u
#define VENC_580_REG_QOS_THD_HIGH        0x004Cu
#define VENC_580_QOS_THRESHOLD_SHIFT     0u
#define VENC_580_QOS_THRESHOLD_MASK      0xFFFFFFFFu

/* 0x0050：空闲请求。核心、AXI 与 AHB 各一位。 */
#define VENC_580_REG_IDLE                0x0050u
#define VENC_580_IDLE_CORE_SHIFT         0u
#define VENC_580_IDLE_CORE_MASK          0x00000001u
#define VENC_580_IDLE_AXI_SHIFT          1u
#define VENC_580_IDLE_AXI_MASK           0x00000001u
#define VENC_580_IDLE_AHB_SHIFT          2u
#define VENC_580_IDLE_AHB_MASK           0x00000001u

/* 0x0054：功能使能。时钟、内部复位撤销、完成时更新运动矢量预测、SRAM 门控。 */
#define VENC_580_REG_FUNC                0x0054u
#define VENC_580_FUNC_CKE_SHIFT          0u
#define VENC_580_FUNC_CKE_MASK           0x00000001u
#define VENC_580_FUNC_RESETN_SHIFT       1u
#define VENC_580_FUNC_RESETN_MASK        0x00000001u
#define VENC_580_FUNC_DONE_TMVP_SHIFT    2u
#define VENC_580_FUNC_DONE_TMVP_MASK     0x00000001u
#define VENC_580_FUNC_SRAM_CKG_SHIFT     3u
#define VENC_580_FUNC_SRAM_CKG_MASK      0x00000001u

/* 0x0058：RDO 各子模块的时钟门控，每路一位；置 0 表示不关，本库全部写 0。 */
#define VENC_580_REG_RDO_CG              0x0058u
#define VENC_580_RDO_CG_TQ8_SHIFT        0u
#define VENC_580_RDO_CG_TQ8_MASK         0x00000001u
#define VENC_580_RDO_CG_TQ4_SHIFT        1u
#define VENC_580_RDO_CG_TQ4_MASK         0x00000001u
#define VENC_580_RDO_CG_BITS_8X8_SHIFT   2u
#define VENC_580_RDO_CG_BITS_8X8_MASK    0x00000001u
#define VENC_580_RDO_CG_BITS_4X4_1_SHIFT 3u
#define VENC_580_RDO_CG_BITS_4X4_1_MASK  0x00000001u
#define VENC_580_RDO_CG_BITS_4X4_0_SHIFT 4u
#define VENC_580_RDO_CG_BITS_4X4_0_MASK  0x00000001u
#define VENC_580_RDO_CG_INTER_MODE_SHIFT 5u
#define VENC_580_RDO_CG_INTER_MODE_MASK  0x00000001u
#define VENC_580_RDO_CG_INTER_CTRL_SHIFT 6u
#define VENC_580_RDO_CG_INTER_CTRL_MASK  0x00000001u
#define VENC_580_RDO_CG_INTER_PRED_SHIFT 7u
#define VENC_580_RDO_CG_INTER_PRED_MASK  0x00000001u
#define VENC_580_RDO_CG_INTRA8_SHIFT     8u
#define VENC_580_RDO_CG_INTRA8_MASK      0x00000001u
#define VENC_580_RDO_CG_INTRA4_SHIFT     9u
#define VENC_580_RDO_CG_INTRA4_MASK      0x00000001u

/* 0x005C：编码核号。单核与单路作业写 0。 */
#define VENC_580_REG_CORE                0x005Cu
#define VENC_580_CORE_INDEX_SHIFT        0u
#define VENC_580_CORE_INDEX_MASK         0x00000003u

/*
 * 基础段的地址（0x0280～0x02DC）：二十四笔 GPU 地址，都是整寄存器宽、4 字节
 * 对齐。NV12 输入时第二、三笔都写色度起点；重建写的体与参考读的体是头加上
 * FBC 头的长度；码流的四笔是起点、容量与已有长度算出的边界。带地址标志的条目
 * 只能落在这些偏移上。
 */
#define VENC_580_ADDR_SHIFT              0u
#define VENC_580_ADDR_MASK               0xFFFFFFFFu

#define VENC_580_REG_ADDR_SRC_LUMA       0x0280u  /* 输入：亮度起点 */
#define VENC_580_REG_ADDR_SRC_CHROMA     0x0284u  /* 输入：色度起点（NV12 的第二笔） */
#define VENC_580_REG_ADDR_SRC_CHROMA2    0x0288u  /* 输入：第三笔（NV12 同色度起点） */
#define VENC_580_REG_ADDR_REC_WRITE_HDR  0x028Cu  /* 重建写的 FBC 头 */
#define VENC_580_REG_ADDR_REC_WRITE_BODY 0x0290u  /* 重建写的体 */
#define VENC_580_REG_ADDR_REF_READ_HDR   0x0294u  /* 参考读的 FBC 头 */
#define VENC_580_REG_ADDR_REF_READ_BODY  0x0298u  /* 参考读的体 */
#define VENC_580_REG_ADDR_CMV_WRITE      0x029Cu  /* 运动矢量写，H.264 不用 */
#define VENC_580_REG_ADDR_CMV_READ       0x02A0u  /* 运动矢量读，H.264 不用 */
#define VENC_580_REG_ADDR_THUMB_WRITE    0x02A4u  /* 缩略帧写 */
#define VENC_580_REG_ADDR_THUMB_READ     0x02A8u  /* 缩略帧读 */
#define VENC_580_REG_ADDR_MEI_WRITE      0x02ACu  /* 运动搜索信息写，H.264 不用 */
#define VENC_580_REG_ADDR_STREAM_TOP     0x02B0u  /* 码流上界：起点 + 容量 − 1 */
#define VENC_580_REG_ADDR_STREAM_BOTTOM  0x02B4u  /* 码流下界：起点 */
#define VENC_580_REG_ADDR_STREAM_READ    0x02B8u  /* 码流读起点 */
#define VENC_580_REG_ADDR_STREAM_START   0x02BCu  /* 码流写起点：起点 + 已有长度 */
#define VENC_580_REG_ADDR_LPF_WRITE      0x02C0u  /* 环路滤波缓冲写，H.264 不用 */
#define VENC_580_REG_ADDR_LPF_READ       0x02C4u  /* 环路滤波缓冲读，H.264 不用 */
#define VENC_580_REG_ADDR_ROI            0x02C8u  /* ROI 基础块地址，不开 ROI 时不写 */
#define VENC_580_REG_ADDR_ROI_QP         0x02CCu  /* ROI 的 QP 表地址，不开 ROI 时不写 */
#define VENC_580_REG_ADDR_ROI_AMV        0x02D0u  /* ROI 的调整运动矢量，不用 */
#define VENC_580_REG_ADDR_ROI_MV         0x02D4u  /* ROI 的运动矢量，不用 */
#define VENC_580_REG_ADDR_EBUF_TOP       0x02D8u  /* 外部行缓冲上界，宽大于 4096 才用 */
#define VENC_580_REG_ADDR_EBUF_BOTTOM    0x02DCu  /* 外部行缓冲下界，宽大于 4096 才用 */

/*
 * 0x0300：语法与量化。语法号 0 是 H.264，QP 以六位放在 13:8，起始码与当前帧
 * 作参考各一位。
 */
#define VENC_580_REG_SYN                 0x0300u
#define VENC_580_SYN_STD_SHIFT           0u
#define VENC_580_SYN_STD_MASK            0x00000001u
#define VENC_580_SYN_ROI_EN_SHIFT        1u
#define VENC_580_SYN_ROI_EN_MASK         0x00000001u
#define VENC_580_SYN_CUR_REF_SHIFT       2u
#define VENC_580_SYN_CUR_REF_MASK        0x00000001u
#define VENC_580_SYN_MEI_STORE_SHIFT     3u
#define VENC_580_SYN_MEI_STORE_MASK      0x00000001u
#define VENC_580_SYN_SCP_SHIFT           4u
#define VENC_580_SYN_SCP_MASK            0x00000001u
#define VENC_580_SYN_QP_SHIFT            8u
#define VENC_580_SYN_QP_MASK             0x0000003Fu
#define VENC_580_SYN_PIC_TOTAL_SHIFT     14u
#define VENC_580_SYN_PIC_TOTAL_MASK      0x0000001Fu
#define VENC_580_SYN_CTU_LOG2_SHIFT      19u
#define VENC_580_SYN_CTU_LOG2_MASK       0x0000001Fu
#define VENC_580_SYN_SLICE_FIFO_SHIFT    30u
#define VENC_580_SYN_SLICE_FIFO_MASK     0x00000001u
#define VENC_580_SYN_NO_REC_FBC_SHIFT    31u
#define VENC_580_SYN_NO_REC_FBC_MASK     0x00000001u

/*
 * 0x0310：尺寸。宽高按 16 对齐后除以 8 再减 1；两者各 11 位，能表到 16384 像素。
 */
#define VENC_580_REG_SIZE                0x0310u
#define VENC_580_SIZE_WD8_M1_SHIFT       0u
#define VENC_580_SIZE_WD8_M1_MASK        0x000007FFu
#define VENC_580_SIZE_HD8_M1_SHIFT       16u
#define VENC_580_SIZE_HD8_M1_MASK        0x000007FFu

/* 0x0314：填充。宽高不是 16 的倍数时补到对齐值的像素数，各 6 位。 */
#define VENC_580_REG_FILL                0x0314u
#define VENC_580_FILL_WIDTH_SHIFT        0u
#define VENC_580_FILL_WIDTH_MASK         0x0000003Fu
#define VENC_580_FILL_HEIGHT_SHIFT       16u
#define VENC_580_FILL_HEIGHT_MASK        0x0000003Fu

/* 0x0318：输入格式。NV12 的色度格式号是 6；输出格式 1 表示带色度。 */
#define VENC_580_REG_SRC_FMT             0x0318u
#define VENC_580_SRC_FMT_ALPHA_SWAP_SHIFT 0u
#define VENC_580_SRC_FMT_ALPHA_SWAP_MASK 0x00000001u
#define VENC_580_SRC_FMT_RBUV_SWAP_SHIFT 1u
#define VENC_580_SRC_FMT_RBUV_SWAP_MASK  0x00000001u
#define VENC_580_SRC_FMT_CFMT_SHIFT      2u
#define VENC_580_SRC_FMT_CFMT_MASK       0x0000000Fu
#define VENC_580_SRC_FMT_RANGE_SHIFT     6u
#define VENC_580_SRC_FMT_RANGE_MASK      0x00000001u
#define VENC_580_SRC_FMT_OUT_SHIFT       7u
#define VENC_580_SRC_FMT_OUT_MASK        0x00000001u

/*
 * 0x031C、0x0320、0x0324：色彩转换的三组九个系数，每行三个九位系数。输入是
 * NV12 时这些系数不参与运算，但每个偏移都要写值。
 */
#define VENC_580_REG_CSC_Y               0x031Cu
#define VENC_580_CSC_Y_B2Y_SHIFT         0u
#define VENC_580_CSC_Y_B2Y_MASK          0x000001FFu
#define VENC_580_CSC_Y_G2Y_SHIFT         9u
#define VENC_580_CSC_Y_G2Y_MASK          0x000001FFu
#define VENC_580_CSC_Y_R2Y_SHIFT         18u
#define VENC_580_CSC_Y_R2Y_MASK          0x000001FFu

#define VENC_580_REG_CSC_U               0x0320u
#define VENC_580_CSC_U_B2U_SHIFT         0u
#define VENC_580_CSC_U_B2U_MASK          0x000001FFu
#define VENC_580_CSC_U_G2U_SHIFT         9u
#define VENC_580_CSC_U_G2U_MASK          0x000001FFu
#define VENC_580_CSC_U_R2U_SHIFT         18u
#define VENC_580_CSC_U_R2U_MASK          0x000001FFu

#define VENC_580_REG_CSC_V               0x0324u
#define VENC_580_CSC_V_B2V_SHIFT         0u
#define VENC_580_CSC_V_B2V_MASK          0x000001FFu
#define VENC_580_CSC_V_G2V_SHIFT         9u
#define VENC_580_CSC_V_G2V_MASK          0x000001FFu
#define VENC_580_CSC_V_R2V_SHIFT         18u
#define VENC_580_CSC_V_R2V_MASK          0x000001FFu

/* 0x0328：色彩转换的三个偏移。V、U 各八位，Y 五位且是带符号的补码。 */
#define VENC_580_REG_CSC_OFF              0x0328u
#define VENC_580_CSC_OFF_V_SHIFT          0u
#define VENC_580_CSC_OFF_V_MASK           0x000000FFu
#define VENC_580_CSC_OFF_U_SHIFT          8u
#define VENC_580_CSC_OFF_U_MASK           0x000000FFu
#define VENC_580_CSC_OFF_Y_SHIFT          16u
#define VENC_580_CSC_OFF_Y_MASK           0x0000001Fu

/*
 * 0x032C：输入处理。镜像一位、旋转两位；txa 是厂商的 txa_en，H.264 编码写 0；
 * afbcd 在输入本身是压缩帧时置 1，本库的输入是 NV12，写 0。
 */
#define VENC_580_REG_SRC_PROC            0x032Cu
#define VENC_580_SRC_PROC_MIRROR_SHIFT   26u
#define VENC_580_SRC_PROC_MIRROR_MASK    0x00000001u
#define VENC_580_SRC_PROC_ROTATE_SHIFT   27u
#define VENC_580_SRC_PROC_ROTATE_MASK    0x00000003u
#define VENC_580_SRC_PROC_TXA_SHIFT      29u
#define VENC_580_SRC_PROC_TXA_MASK       0x00000001u
#define VENC_580_SRC_PROC_AFBCD_SHIFT    30u
#define VENC_580_SRC_PROC_AFBCD_MASK     0x00000001u

/* 0x0330：输入图片在页面里的偏移，各 14 位。本库的两项都写 0。 */
#define VENC_580_REG_PIC_OFFSET          0x0330u
#define VENC_580_PIC_OFFSET_X_SHIFT      0u
#define VENC_580_PIC_OFFSET_X_MASK       0x00003FFFu
#define VENC_580_PIC_OFFSET_Y_SHIFT      16u
#define VENC_580_PIC_OFFSET_Y_MASK       0x00003FFFu

/* 0x0334、0x0338：输入的行距（字节）。亮度 17 位，色度 16 位。 */
#define VENC_580_REG_STRIDE_Y            0x0334u
#define VENC_580_STRIDE_Y_STRIDE_SHIFT   0u
#define VENC_580_STRIDE_Y_STRIDE_MASK    0x0001FFFFu

#define VENC_580_REG_STRIDE_C            0x0338u
#define VENC_580_STRIDE_C_STRIDE_SHIFT   0u
#define VENC_580_STRIDE_C_STRIDE_MASK    0x0000FFFFu

/*
 * 0x0350：码率开关。固定 QP 时不打开码率控制与 AQ，只留 0；后 20 位是码率控制
 * 每轮处理的块数，不开时也写值。0x0354 是 QP 每行的变化范围与上下限，0x0358
 * 是每个块的目标位数，三者同属基础段。
 */
#define VENC_580_REG_RC                  0x0350u
#define VENC_580_RATE_CTL_EN_SHIFT       0u
#define VENC_580_RATE_CTL_EN_MASK        0x00000001u
#define VENC_580_RC_AQ_EN_SHIFT          1u
#define VENC_580_RC_AQ_EN_MASK           0x00000001u
#define VENC_580_RC_AQ_MODE_SHIFT        2u
#define VENC_580_RC_AQ_MODE_MASK         0x00000001u
#define VENC_580_RATE_BLOCK_NUM_SHIFT    12u
#define VENC_580_RATE_BLOCK_NUM_MASK     0x000FFFFFu

#define VENC_580_REG_RC_QP               0x0354u
#define VENC_580_RATE_QP_SPAN_SHIFT      16u
#define VENC_580_RATE_QP_SPAN_MASK       0x0000000Fu
#define VENC_580_RC_QP_MAX_SHIFT         20u
#define VENC_580_RC_QP_MAX_MASK          0x0000003Fu
#define VENC_580_RC_QP_MIN_SHIFT         26u
#define VENC_580_RC_QP_MIN_MASK          0x0000003Fu

#define VENC_580_REG_RC_TARGET           0x0358u
#define VENC_580_RC_TARGET_CTU_BITS_SHIFT 0u
#define VENC_580_RC_TARGET_CTU_BITS_MASK 0x000FFFFFu

/*
 * 0x0360、0x0364、0x0368：片切分。开关、方式、按块还是按字节、写完一片是否
 * 刷出、片数上限，以及每片的字节数与块数。H.264 固定一帧一片：开关、方式、
 * 按块、刷出都写 0，片数上限也写 0。
 */
#define VENC_580_REG_SLICE_SPLIT         0x0360u
#define VENC_580_SLICE_SPLIT_EN_SHIFT    0u
#define VENC_580_SLICE_SPLIT_EN_MASK     0x00000001u
#define VENC_580_SLICE_SPLIT_MODE_SHIFT  1u
#define VENC_580_SLICE_SPLIT_MODE_MASK   0x00000001u
#define VENC_580_SLICE_SPLIT_CPST_SHIFT  2u
#define VENC_580_SLICE_SPLIT_CPST_MASK   0x00000001u
#define VENC_580_SLICE_SPLIT_FLUSH_SHIFT 15u
#define VENC_580_SLICE_SPLIT_FLUSH_MASK  0x00000001u
#define VENC_580_SLICE_SPLIT_MAX_M1_SHIFT 16u
#define VENC_580_SLICE_SPLIT_MAX_M1_MASK 0x00007FFFu

#define VENC_580_REG_SLICE_BYTES         0x0364u
#define VENC_580_SLICE_BYTES_BYTES_SHIFT 0u
#define VENC_580_SLICE_BYTES_BYTES_MASK  0x000FFFFFu

#define VENC_580_REG_SLICE_CTUS          0x0368u
#define VENC_580_SLICE_CTUS_CTU_M1_SHIFT 0u
#define VENC_580_SLICE_CTUS_CTU_M1_MASK  0x000FFFFFu

/* 0x0370：运动搜索范围。粗搜索的水平与垂直范围各四位，细搜索各三位。 */
#define VENC_580_REG_ME_RANGE            0x0370u
#define VENC_580_ME_RANGE_CME_H_SHIFT    0u
#define VENC_580_ME_RANGE_CME_H_MASK     0x0000000Fu
#define VENC_580_ME_RANGE_CME_V_SHIFT    4u
#define VENC_580_ME_RANGE_CME_V_MASK     0x0000000Fu
#define VENC_580_ME_RANGE_RME_H_SHIFT    8u
#define VENC_580_ME_RANGE_RME_H_MASK     0x00000007u
#define VENC_580_ME_RANGE_RME_V_SHIFT    11u
#define VENC_580_ME_RANGE_RME_V_MASK     0x00000007u
#define VENC_580_ME_RANGE_FRAME_DELTA_SHIFT 16u
#define VENC_580_ME_RANGE_FRAME_DELTA_MASK 0x0000FFFFu

/*
 * 0x0374：运动搜索配置。预测运动矢量的横纵范围（I 帧写 0、P 帧写 5）、矢量
 * 上限（按 level 取 0、1、2）、候选取 2、运动矢量的存放与加载位、粗搜索与细
 * 搜索的关闭位、厂商称 lvl4_ovrd_en 的覆盖开关（写 0）。
 */
#define VENC_580_REG_ME_CFG              0x0374u
#define VENC_580_ME_CFG_PMV_H_SHIFT      0u
#define VENC_580_ME_CFG_PMV_H_MASK       0x000000FFu
#define VENC_580_ME_CFG_PMV_V_SHIFT      8u
#define VENC_580_ME_CFG_PMV_V_MASK       0x000000FFu
#define VENC_580_ME_CFG_MV_LIMIT_SHIFT   16u
#define VENC_580_ME_CFG_MV_LIMIT_MASK    0x00000003u
#define VENC_580_ME_CFG_PMV_NUM_SHIFT    18u
#define VENC_580_ME_CFG_PMV_NUM_MASK     0x00000003u
#define VENC_580_ME_CFG_COLMV_STORE_SHIFT 20u
#define VENC_580_ME_CFG_COLMV_STORE_MASK 0x00000001u
#define VENC_580_ME_CFG_COLMV_LOAD_SHIFT 21u
#define VENC_580_ME_CFG_COLMV_LOAD_MASK  0x00000001u
#define VENC_580_ME_CFG_RME_DISABLE_SHIFT 22u
#define VENC_580_ME_CFG_RME_DISABLE_MASK 0x00000007u
#define VENC_580_ME_CFG_FME_DISABLE_SHIFT 27u
#define VENC_580_ME_CFG_FME_DISABLE_MASK 0x00000007u
#define VENC_580_ME_CFG_LVL4_OVERRIDE_SHIFT 31u
#define VENC_580_ME_CFG_LVL4_OVERRIDE_MASK 0x00000001u

/* 0x0378：运动搜索的缓存划分：容量、行数、L2 标签位宽与行缓冲宽度。 */
#define VENC_580_REG_ME_CACHE            0x0378u
#define VENC_580_ME_CACHE_RAMA_MAX_SHIFT 0u
#define VENC_580_ME_CACHE_RAMA_MAX_MASK  0x000007FFu
#define VENC_580_ME_CACHE_RAMA_H_SHIFT   11u
#define VENC_580_ME_CACHE_RAMA_H_MASK    0x0000001Fu
#define VENC_580_ME_CACHE_L2_TAG_SHIFT   16u
#define VENC_580_ME_CACHE_L2_TAG_MASK    0x00000003u
#define VENC_580_ME_CACHE_LINEBUF_W_SHIFT 18u
#define VENC_580_ME_CACHE_LINEBUF_W_MASK 0x000001FFu

/* 0x0380：全局运动矢量，水平与垂直各 13 位，都是带符号的补码。 */
#define VENC_580_REG_GMV                0x0380u
#define VENC_580_GLOBAL_MV_X_SHIFT      0u
#define VENC_580_GLOBAL_MV_X_MASK       0x00001FFFu
#define VENC_580_GLOBAL_MV_Y_SHIFT      16u
#define VENC_580_GLOBAL_MV_Y_MASK       0x00001FFFu

/* 0x0390：ROI 的三个使能。开 ROI 时 bit0（roi_qp_en）写 1；AMV 与 MV 两项本库不开，
 * 写 0。 */
#define VENC_580_REG_ROI_EN             0x0390u
#define VENC_580_ROI_EN_QP_SHIFT        0u
#define VENC_580_ROI_EN_QP_MASK         0x00000001u
#define VENC_580_ROI_EN_AMV_SHIFT       1u
#define VENC_580_ROI_EN_AMV_MASK        0x00000001u
#define VENC_580_ROI_EN_MV_SHIFT        2u
#define VENC_580_ROI_EN_MV_MASK         0x00000001u

/*
 * 0x03A0：模式判决的开关：矩形块、4x4 帧间、仲裁、VLC 限制、色度单独处理、
 * 八位判决掩码、上下文自适应、自适应变换、帧内自适应变换、缩放表选择。
 */
#define VENC_580_REG_RDO                0x03A0u
#define VENC_580_RDO_RECT_SIZE_SHIFT    0u
#define VENC_580_RDO_RECT_SIZE_MASK     0x00000001u
#define VENC_580_RDO_INTER_4X4_SHIFT    1u
#define VENC_580_RDO_INTER_4X4_MASK     0x00000001u
#define VENC_580_RDO_ARB_SHIFT          2u
#define VENC_580_RDO_ARB_MASK           0x00000001u
#define VENC_580_RDO_VLC_LIMIT_SHIFT    3u
#define VENC_580_RDO_VLC_LIMIT_MASK     0x00000001u
#define VENC_580_RDO_CHROMA_SPECIAL_SHIFT 4u
#define VENC_580_RDO_CHROMA_SPECIAL_MASK 0x00000001u
#define VENC_580_RDO_DECISION_MASK_SHIFT 5u
#define VENC_580_RDO_DECISION_MASK_MASK 0x000000FFu
#define VENC_580_RDO_CCWA_EN_SHIFT      13u
#define VENC_580_RDO_CCWA_EN_MASK       0x00000001u
#define VENC_580_RDO_ATR_EN_SHIFT       15u
#define VENC_580_RDO_ATR_EN_MASK        0x00000001u
#define VENC_580_RDO_ATF_INTRA_EN_SHIFT 19u
#define VENC_580_RDO_ATF_INTRA_EN_MASK  0x00000001u
#define VENC_580_RDO_SCALE_LIST_SHIFT   20u
#define VENC_580_RDO_SCALE_LIST_MASK    0x00000003u

/* 0x03A4：帧内代价的阈值，亮度与色度各 12 位。 */
#define VENC_580_REG_INTRA_COST         0x03A4u
#define VENC_580_INTRA_COST_Y_SHIFT     0u
#define VENC_580_INTRA_COST_Y_MASK      0x00000FFFu
#define VENC_580_INTRA_COST_C_SHIFT     16u
#define VENC_580_INTRA_COST_C_MASK      0x00000FFFu

/*
 * 0x03B0～0x03DC：NAL、SPS、PPS、片头与参考标记的语法字段。硬件按这些字段写
 * 片头；SPS 与 PPS 由软件写进码流开头，这里与之逐字段对应，单测把写出的字节
 * 解析回来与它们比较。
 */

/* 0x03B0：NAL 头。参考标志两位，类型五位。 */
#define VENC_580_REG_NAL                0x03B0u
#define VENC_580_NAL_REFERENCE_SHIFT    0u
#define VENC_580_NAL_REFERENCE_MASK     0x00000003u
#define VENC_580_NAL_TYPE_SHIFT         2u
#define VENC_580_NAL_TYPE_MASK          0x0000001Fu

/* 0x03B4：SPS 的三个字段。log2_max_frame_num_minus4（厂商名 max_fnum）、8x8
 * 变换、POC 低位位宽减 4。 */
#define VENC_580_REG_SPS                0x03B4u
#define VENC_580_SPS_LOG2_MAX_FRAME_NUM_MINUS4_SHIFT 0u
#define VENC_580_SPS_LOG2_MAX_FRAME_NUM_MINUS4_MASK 0x0000000Fu
#define VENC_580_SPS_DIRECT_8X8_SHIFT   4u
#define VENC_580_SPS_DIRECT_8X8_MASK    0x00000001u
#define VENC_580_SPS_POC_LSB_MINUS4_SHIFT 5u
#define VENC_580_SPS_POC_LSB_MINUS4_MASK 0x0000000Fu

/*
 * 0x03B8：PPS 的九个字段。熵编码方式、8x8 变换、帧内预测受限、参考 0 与 1 的
 * 数量减 1、起始 QP、色度的两个偏移、加权预测、去块滤波参数存在位。帧内预测
 * 受限这一位厂商称 csip_flag，本库按调用方给的 ConstrainedIntra 写。
 */
#define VENC_580_REG_PPS                0x03B8u
#define VENC_580_PPS_ENTROPY_MODE_SHIFT 0u
#define VENC_580_PPS_ENTROPY_MODE_MASK  0x00000001u
#define VENC_580_PPS_TRANSFORM_8X8_SHIFT 1u
#define VENC_580_PPS_TRANSFORM_8X8_MASK 0x00000001u
#define VENC_580_PPS_CONSTRAIN_INTRA_SHIFT 2u
#define VENC_580_PPS_CONSTRAIN_INTRA_MASK 0x00000001u
#define VENC_580_PPS_REF0_NUM_M1_SHIFT  3u
#define VENC_580_PPS_REF0_NUM_M1_MASK   0x00000003u
#define VENC_580_PPS_REF1_NUM_M1_SHIFT  5u
#define VENC_580_PPS_REF1_NUM_M1_MASK   0x00000003u
#define VENC_580_PPS_INIT_QP_SHIFT      7u
#define VENC_580_PPS_INIT_QP_MASK       0x0000003Fu
#define VENC_580_PPS_CB_OFFSET_SHIFT    13u
#define VENC_580_PPS_CB_OFFSET_MASK     0x0000001Fu
#define VENC_580_PPS_CR_OFFSET_SHIFT    18u
#define VENC_580_PPS_CR_OFFSET_MASK     0x0000001Fu
#define VENC_580_PPS_WEIGHTED_PRED_SHIFT 23u
#define VENC_580_PPS_WEIGHTED_PRED_MASK 0x00000001u
#define VENC_580_PPS_DEBLOCK_PRESENT_SHIFT 24u
#define VENC_580_PPS_DEBLOCK_PRESENT_MASK 0x00000001u

/* 0x03BC：片头的前半。片类型、PPS 号、直接预测、参考覆盖、CABAC 起始与帧号。 */
#define VENC_580_REG_SLICE              0x03BCu
#define VENC_580_SLICE_TYPE_SHIFT       0u
#define VENC_580_SLICE_TYPE_MASK        0x00000003u
#define VENC_580_SLICE_PPS_ID_SHIFT     2u
#define VENC_580_SLICE_PPS_ID_MASK      0x000000FFu
#define VENC_580_SLICE_DIRECT_SMVP_SHIFT 10u
#define VENC_580_SLICE_DIRECT_SMVP_MASK 0x00000001u
#define VENC_580_SLICE_REF_NUM_OVERRIDE_SHIFT 11u
#define VENC_580_SLICE_REF_NUM_OVERRIDE_MASK 0x00000001u
#define VENC_580_SLICE_CABAC_INIT_IDC_SHIFT 12u
#define VENC_580_SLICE_CABAC_INIT_IDC_MASK 0x00000003u
#define VENC_580_SLICE_FRAME_NUM_SHIFT  16u
#define VENC_580_SLICE_FRAME_NUM_MASK   0x0000FFFFu

/* 0x03C0：IDR 帧的标识与图像的 POC 低位，各 16 位。 */
#define VENC_580_REG_SLICE_ID           0x03C0u
#define VENC_580_SLICE_ID_IDR_PIC_SHIFT 0u
#define VENC_580_SLICE_ID_IDR_PIC_MASK  0x0000FFFFu
#define VENC_580_SLICE_ID_POC_LSB_SHIFT 16u
#define VENC_580_SLICE_ID_POC_LSB_MASK  0x0000FFFFu

/* 0x03C4：VEPU580_SYNT_SLI2_H264，参考列表 0 修改（1 条）与去块。
 * [1:0] rodr_pic_idx（modification_of_pic_nums_idc：0、1、2）、[2] ref_list0_rodr
 * （ref_pic_list_modification_flag_l0）、[6:3] sli_beta_ofst、[10:7] sli_alph_ofst、
 * [12:11] dis_dblk_idc、[31:16] rodr_pic_num（abs_diff_pic_num_minus1 或
 * long_term_pic_num）。字段位置对照 RK3588 TRM 第 1 卷第 5 章
 * VEPU580_SYNT_SLI2_H264（ext-src/rk3588-trm/text/part1-ch05-vpu.txt:19483-19513）
 * 与 MPP hal_h264e_vepu580.c:953-984。厂商在去块一段先放 beta [6:3] 再放 alpha
 * [10:7]，与 H.264 语法顺序相反，取位按 TRM 与 MPP。 */
#define VENC_580_REG_SLICE_REF          0x03C4u
#define VENC_580_SLICE_REF_RODR_PIC_IDX_SHIFT 0u
#define VENC_580_SLICE_REF_RODR_PIC_IDX_MASK  0x00000003u
#define VENC_580_SLICE_REF_LIST0_RODR_SHIFT   2u
#define VENC_580_SLICE_REF_LIST0_RODR_MASK    0x00000001u
#define VENC_580_SLICE_REF_BETA_OFFSET_SHIFT  3u
#define VENC_580_SLICE_REF_BETA_OFFSET_MASK   0x0000000Fu
#define VENC_580_SLICE_REF_ALPHA_OFFSET_SHIFT 7u
#define VENC_580_SLICE_REF_ALPHA_OFFSET_MASK  0x0000000Fu
#define VENC_580_SLICE_REF_DEBLOCK_IDC_SHIFT  11u
#define VENC_580_SLICE_REF_DEBLOCK_IDC_MASK   0x00000003u
#define VENC_580_SLICE_REF_RODR_PIC_NUM_SHIFT 16u
#define VENC_580_SLICE_REF_RODR_PIC_NUM_MASK  0x0000FFFFu

/*
 * 0x03C8、0x03CC、0x03D0：VEPU580_SYNT_REFM0/1/2_H264，参考标记与 MMCO（至多 3 条）。
 * 字段位置对照 RK3588 TRM 第 1 卷第 5 章（part1-ch05-vpu.txt:19528-19703）与
 * MPP hal_h264e_vepu580.c:986-1123：
 * - 0x03C8：[0] nopp_flg、[1] ltrf_flg、[2] arpm_flg、[3] mmco4_pre（本库恒写 0）、
 *   [6:4] mmco_type0、[22:7] mmco_parm0、[25:23] mmco_type1、[28:26] mmco_type2；
 * - 0x03CC：[15:0] mmco_parm1、[31:16] mmco_parm2（TRM 说明中把 MMCO 1 误写为 0，
 *   MPP hal_h264e_vepu580.c:1022-1039 核实 op=1/3 放 difference_of_pic_nums_minus1，
 *   op=2 放 long_term_pic_num，op=4 放 max_long_term_frame_idx_plus1，op=6 放
 *   long_term_frame_idx）；
 * - 0x03D0：[3:0]、[7:4]、[11:8] 依次为三条操作在 mmco=3 时的 long_term_frame_idx。
 * 不带参考标记时全部写 0。
 */
#define VENC_580_REG_MARK0              0x03C8u
#define VENC_580_MARK0_NO_OUTPUT_SHIFT  0u
#define VENC_580_MARK0_NO_OUTPUT_MASK   0x00000001u
#define VENC_580_MARK0_LONG_TERM_SHIFT  1u
#define VENC_580_MARK0_LONG_TERM_MASK   0x00000001u
#define VENC_580_MARK0_ADAPTIVE_SHIFT   2u
#define VENC_580_MARK0_ADAPTIVE_MASK    0x00000001u
#define VENC_580_MARK0_MMCO4_PRE_SHIFT  3u
#define VENC_580_MARK0_MMCO4_PRE_MASK   0x00000001u
#define VENC_580_MARK0_OP0_SHIFT        4u
#define VENC_580_MARK0_OP0_MASK         0x00000007u
#define VENC_580_MARK0_ARG0_SHIFT       7u
#define VENC_580_MARK0_ARG0_MASK        0x0000FFFFu
#define VENC_580_MARK0_OP1_SHIFT        23u
#define VENC_580_MARK0_OP1_MASK         0x00000007u
#define VENC_580_MARK0_OP2_SHIFT        26u
#define VENC_580_MARK0_OP2_MASK         0x00000007u

#define VENC_580_REG_MARK1              0x03CCu
#define VENC_580_MARK1_ARG1_SHIFT       0u
#define VENC_580_MARK1_ARG1_MASK        0x0000FFFFu
#define VENC_580_MARK1_ARG2_SHIFT       16u
#define VENC_580_MARK1_ARG2_MASK        0x0000FFFFu

#define VENC_580_REG_MARK2              0x03D0u
#define VENC_580_MARK2_LONG_IDX0_SHIFT  0u
#define VENC_580_MARK2_LONG_IDX0_MASK   0x0000000Fu
#define VENC_580_MARK2_LONG_IDX1_SHIFT  4u
#define VENC_580_MARK2_LONG_IDX1_MASK   0x0000000Fu
#define VENC_580_MARK2_LONG_IDX2_SHIFT  8u
#define VENC_580_MARK2_LONG_IDX2_MASK   0x0000000Fu

/* 0x03D4：HEVC 的 POC 增量，H.264 写 0。 */
#define VENC_580_REG_MARK_HEVC          0x03D4u
#define VENC_580_MARK_HEVC_POC0_M12_SHIFT 0u
#define VENC_580_MARK_HEVC_POC0_M12_MASK 0x0000FFFFu
#define VENC_580_MARK_HEVC_POC0_M13_SHIFT 16u
#define VENC_580_MARK_HEVC_POC0_M13_MASK 0x0000FFFFu

/* 0x03D8、0x03DC：长期参考的 POC 低位与它的高位周期，各 16 位。本库不用长期参考。 */
#define VENC_580_REG_LONG_REF0          0x03D8u
#define VENC_580_LONG_REF0_POC_LSB1_SHIFT 0u
#define VENC_580_LONG_REF0_POC_LSB1_MASK 0x0000FFFFu
#define VENC_580_LONG_REF0_POC_LSB2_SHIFT 16u
#define VENC_580_LONG_REF0_POC_LSB2_MASK 0x0000FFFFu

#define VENC_580_REG_LONG_REF1          0x03DCu
#define VENC_580_LONG_REF1_MSB_CYCLE1_SHIFT 0u
#define VENC_580_LONG_REF1_MSB_CYCLE1_MASK 0x0000FFFFu
#define VENC_580_LONG_REF1_MSB_CYCLE2_SHIFT 16u
#define VENC_580_LONG_REF1_MSB_CYCLE2_MASK 0x0000FFFFu

/* 0x03F0：片配置。运动矢量上限的阈值与开关，末尾一位厂商称 sli_crs_en，本库
 * 沿用厂商的写法置 1。 */
#define VENC_580_REG_SLICE_CFG          0x03F0u
#define VENC_580_SLICE_CFG_MV_LIMIT_SHIFT 0u
#define VENC_580_SLICE_CFG_MV_LIMIT_MASK 0x00003FFFu
#define VENC_580_SLICE_CFG_MV_LIMIT_EN_SHIFT 15u
#define VENC_580_SLICE_CFG_MV_LIMIT_EN_MASK 0x00000001u
#define VENC_580_SLICE_CFG_CRS_EN_SHIFT 31u
#define VENC_580_SLICE_CFG_CRS_EN_MASK  0x00000001u

/* 0x03F4：片在图像里的位置，横纵各八位。H.264 不用，写 0。 */
#define VENC_580_REG_TILE               0x03F4u
#define VENC_580_TILE_POS_X_SHIFT       0u
#define VENC_580_TILE_POS_X_MASK        0x000000FFu
#define VENC_580_TILE_POS_Y_SHIFT       16u
#define VENC_580_TILE_POS_Y_MASK        0x000000FFu

/*
 * 码率段（0x1000～0x10E0）：码率控制的 QP 调整量、偏差阈值、ROI 的 QP 上下限、
 * AQ 的阈值与步进、色度 KLUT 的权重。固定 QP 时不打开码率控制（0x0350 的
 * rate_ctl_en 为 0），这一段仍要写值：模式判决的代价用其中的阈值与权重。
 */

/* 0x1000、0x1004：九个 QP 调整量，每个五位，按补码存；前五个在 0x1000。 */

#define VENC_580_REG_RC_ADJ0       0x1000u
#define VENC_580_RC_ADJ_QP0_SHIFT  0u
#define VENC_580_RC_ADJ_QP0_MASK   0x0000001Fu
#define VENC_580_RC_ADJ_QP1_SHIFT  5u
#define VENC_580_RC_ADJ_QP1_MASK   0x0000001Fu
#define VENC_580_RC_ADJ_QP2_SHIFT  10u
#define VENC_580_RC_ADJ_QP2_MASK   0x0000001Fu
#define VENC_580_RC_ADJ_QP3_SHIFT  15u
#define VENC_580_RC_ADJ_QP3_MASK   0x0000001Fu
#define VENC_580_RC_ADJ_QP4_SHIFT  20u
#define VENC_580_RC_ADJ_QP4_MASK   0x0000001Fu

#define VENC_580_REG_RC_ADJ1       0x1004u
#define VENC_580_RC_ADJ_QP5_SHIFT  0u
#define VENC_580_RC_ADJ_QP5_MASK   0x0000001Fu
#define VENC_580_RC_ADJ_QP6_SHIFT  5u
#define VENC_580_RC_ADJ_QP6_MASK   0x0000001Fu
#define VENC_580_RC_ADJ_QP7_SHIFT  10u
#define VENC_580_RC_ADJ_QP7_MASK   0x0000001Fu
#define VENC_580_RC_ADJ_QP8_SHIFT  15u
#define VENC_580_RC_ADJ_QP8_MASK   0x0000001Fu

/* 0x1008～0x1028：九个偏差阈值，整寄存器宽。厂商的用法是前四个按每块的偏差给
 * 出、后五个写 0x7FFFFFFF。 */
#define VENC_580_RC_BIAS_SHIFT           0u
#define VENC_580_RC_BIAS_MASK            0xFFFFFFFFu
#define VENC_580_REG_RC_BIAS0            0x1008u
#define VENC_580_REG_RC_BIAS1            0x100Cu
#define VENC_580_REG_RC_BIAS2            0x1010u
#define VENC_580_REG_RC_BIAS3            0x1014u
#define VENC_580_REG_RC_BIAS4            0x1018u
#define VENC_580_REG_RC_BIAS5            0x101Cu
#define VENC_580_REG_RC_BIAS6            0x1020u
#define VENC_580_REG_RC_BIAS7            0x1024u
#define VENC_580_REG_RC_BIAS8            0x1028u

/*
 * 0x1030～0x103C：ROI 八个区的 QP 下限与上限，各六位，按顺序装进四个寄存器：
 * 0x1030 从区 0 的下限开始，0x103C 装区 7 的上限，其后两位是 QP 图的模式。
 * 码率控制开时取码率出参的上下限，开 ROI 时取 ROI 的上下限，都不开时八对都写
 * 本帧的 QP。
 */

#define VENC_580_REG_RC_ROI_QP0     0x1030u
#define VENC_580_RC_ROI_MIN0_SHIFT  0u
#define VENC_580_RC_ROI_MIN0_MASK   0x0000003Fu
#define VENC_580_RC_ROI_MAX0_SHIFT  6u
#define VENC_580_RC_ROI_MAX0_MASK   0x0000003Fu
#define VENC_580_RC_ROI_MIN1_SHIFT  12u
#define VENC_580_RC_ROI_MIN1_MASK   0x0000003Fu
#define VENC_580_RC_ROI_MAX1_SHIFT  18u
#define VENC_580_RC_ROI_MAX1_MASK   0x0000003Fu
#define VENC_580_RC_ROI_MIN2_SHIFT  24u
#define VENC_580_RC_ROI_MIN2_MASK   0x0000003Fu

#define VENC_580_REG_RC_ROI_QP1     0x1034u
#define VENC_580_RC_ROI_MAX2_SHIFT  0u
#define VENC_580_RC_ROI_MAX2_MASK   0x0000003Fu
#define VENC_580_RC_ROI_MIN3_SHIFT  6u
#define VENC_580_RC_ROI_MIN3_MASK   0x0000003Fu
#define VENC_580_RC_ROI_MAX3_SHIFT  12u
#define VENC_580_RC_ROI_MAX3_MASK   0x0000003Fu
#define VENC_580_RC_ROI_MIN4_SHIFT  18u
#define VENC_580_RC_ROI_MIN4_MASK   0x0000003Fu
#define VENC_580_RC_ROI_MAX4_SHIFT  24u
#define VENC_580_RC_ROI_MAX4_MASK   0x0000003Fu

#define VENC_580_REG_RC_ROI_QP2     0x1038u
#define VENC_580_RC_ROI_MIN5_SHIFT  0u
#define VENC_580_RC_ROI_MIN5_MASK   0x0000003Fu
#define VENC_580_RC_ROI_MAX5_SHIFT  6u
#define VENC_580_RC_ROI_MAX5_MASK   0x0000003Fu
#define VENC_580_RC_ROI_MIN6_SHIFT  12u
#define VENC_580_RC_ROI_MIN6_MASK   0x0000003Fu
#define VENC_580_RC_ROI_MAX6_SHIFT  18u
#define VENC_580_RC_ROI_MAX6_MASK   0x0000003Fu
#define VENC_580_RC_ROI_MIN7_SHIFT  24u
#define VENC_580_RC_ROI_MIN7_MASK   0x0000003Fu

#define VENC_580_REG_RC_ROI_QP3           0x103Cu
#define VENC_580_RC_ROI_MAX7_SHIFT        0u
#define VENC_580_RC_ROI_MAX7_MASK         0x0000003Fu
#define VENC_580_RC_ROI_QPMAP_MODE_SHIFT  30u
#define VENC_580_RC_ROI_QPMAP_MODE_MASK   0x00000003u

/* 0x1040：活动度的模式与阈值。厂商未写语义，本库按厂商的取值写 0 与 25。 */

#define VENC_580_REG_RC_MADI         0x1040u
#define VENC_580_RC_MADI_MODE_SHIFT  0u
#define VENC_580_RC_MADI_MODE_MASK   0x00000001u
#define VENC_580_RC_MADI_THD_SHIFT   16u
#define VENC_580_RC_MADI_THD_MASK    0x000000FFu

/*
 * 0x1044～0x1050：AQ 的十六档阈值，每档一个字节，第 k 档在 0x1044 + 4 × (k / 4)
 * 的第 (k % 4) 个字节。0x1054～0x1060 是十六档步进，同样装法，每档只有低六位
 * 有效。
 */

#define VENC_580_REG_RC_AQ_THD0       0x1044u
#define VENC_580_RC_AQ_THD0_B0_SHIFT  0u
#define VENC_580_RC_AQ_THD0_B0_MASK   0x000000FFu
#define VENC_580_RC_AQ_THD0_B1_SHIFT  8u
#define VENC_580_RC_AQ_THD0_B1_MASK   0x000000FFu
#define VENC_580_RC_AQ_THD0_B2_SHIFT  16u
#define VENC_580_RC_AQ_THD0_B2_MASK   0x000000FFu
#define VENC_580_RC_AQ_THD0_B3_SHIFT  24u
#define VENC_580_RC_AQ_THD0_B3_MASK   0x000000FFu

#define VENC_580_REG_RC_AQ_THD1       0x1048u
#define VENC_580_RC_AQ_THD1_B0_SHIFT  0u
#define VENC_580_RC_AQ_THD1_B0_MASK   0x000000FFu
#define VENC_580_RC_AQ_THD1_B1_SHIFT  8u
#define VENC_580_RC_AQ_THD1_B1_MASK   0x000000FFu
#define VENC_580_RC_AQ_THD1_B2_SHIFT  16u
#define VENC_580_RC_AQ_THD1_B2_MASK   0x000000FFu
#define VENC_580_RC_AQ_THD1_B3_SHIFT  24u
#define VENC_580_RC_AQ_THD1_B3_MASK   0x000000FFu

#define VENC_580_REG_RC_AQ_THD2       0x104Cu
#define VENC_580_RC_AQ_THD2_B0_SHIFT  0u
#define VENC_580_RC_AQ_THD2_B0_MASK   0x000000FFu
#define VENC_580_RC_AQ_THD2_B1_SHIFT  8u
#define VENC_580_RC_AQ_THD2_B1_MASK   0x000000FFu
#define VENC_580_RC_AQ_THD2_B2_SHIFT  16u
#define VENC_580_RC_AQ_THD2_B2_MASK   0x000000FFu
#define VENC_580_RC_AQ_THD2_B3_SHIFT  24u
#define VENC_580_RC_AQ_THD2_B3_MASK   0x000000FFu

#define VENC_580_REG_RC_AQ_THD3       0x1050u
#define VENC_580_RC_AQ_THD3_B0_SHIFT  0u
#define VENC_580_RC_AQ_THD3_B0_MASK   0x000000FFu
#define VENC_580_RC_AQ_THD3_B1_SHIFT  8u
#define VENC_580_RC_AQ_THD3_B1_MASK   0x000000FFu
#define VENC_580_RC_AQ_THD3_B2_SHIFT  16u
#define VENC_580_RC_AQ_THD3_B2_MASK   0x000000FFu
#define VENC_580_RC_AQ_THD3_B3_SHIFT  24u
#define VENC_580_RC_AQ_THD3_B3_MASK   0x000000FFu

#define VENC_580_REG_RC_AQ_STEP0       0x1054u
#define VENC_580_RC_AQ_STEP0_B0_SHIFT  0u
#define VENC_580_RC_AQ_STEP0_B0_MASK   0x0000003Fu
#define VENC_580_RC_AQ_STEP0_B1_SHIFT  8u
#define VENC_580_RC_AQ_STEP0_B1_MASK   0x0000003Fu
#define VENC_580_RC_AQ_STEP0_B2_SHIFT  16u
#define VENC_580_RC_AQ_STEP0_B2_MASK   0x0000003Fu
#define VENC_580_RC_AQ_STEP0_B3_SHIFT  24u
#define VENC_580_RC_AQ_STEP0_B3_MASK   0x0000003Fu

#define VENC_580_REG_RC_AQ_STEP1       0x1058u
#define VENC_580_RC_AQ_STEP1_B0_SHIFT  0u
#define VENC_580_RC_AQ_STEP1_B0_MASK   0x0000003Fu
#define VENC_580_RC_AQ_STEP1_B1_SHIFT  8u
#define VENC_580_RC_AQ_STEP1_B1_MASK   0x0000003Fu
#define VENC_580_RC_AQ_STEP1_B2_SHIFT  16u
#define VENC_580_RC_AQ_STEP1_B2_MASK   0x0000003Fu
#define VENC_580_RC_AQ_STEP1_B3_SHIFT  24u
#define VENC_580_RC_AQ_STEP1_B3_MASK   0x0000003Fu

#define VENC_580_REG_RC_AQ_STEP2       0x105Cu
#define VENC_580_RC_AQ_STEP2_B0_SHIFT  0u
#define VENC_580_RC_AQ_STEP2_B0_MASK   0x0000003Fu
#define VENC_580_RC_AQ_STEP2_B1_SHIFT  8u
#define VENC_580_RC_AQ_STEP2_B1_MASK   0x0000003Fu
#define VENC_580_RC_AQ_STEP2_B2_SHIFT  16u
#define VENC_580_RC_AQ_STEP2_B2_MASK   0x0000003Fu
#define VENC_580_RC_AQ_STEP2_B3_SHIFT  24u
#define VENC_580_RC_AQ_STEP2_B3_MASK   0x0000003Fu

#define VENC_580_REG_RC_AQ_STEP3       0x1060u
#define VENC_580_RC_AQ_STEP3_B0_SHIFT  0u
#define VENC_580_RC_AQ_STEP3_B0_MASK   0x0000003Fu
#define VENC_580_RC_AQ_STEP3_B1_SHIFT  8u
#define VENC_580_RC_AQ_STEP3_B1_MASK   0x0000003Fu
#define VENC_580_RC_AQ_STEP3_B2_SHIFT  16u
#define VENC_580_RC_AQ_STEP3_B2_MASK   0x0000003Fu
#define VENC_580_RC_AQ_STEP3_B3_SHIFT  24u
#define VENC_580_RC_AQ_STEP3_B3_MASK   0x0000003Fu

/* 0x1070、0x1074：模式判决的 SAD 与活动度阈值，各三档、每档八位。 */

#define VENC_580_REG_RC_MD_SAD         0x1070u
#define VENC_580_RC_MD_SAD_THD0_SHIFT  0u
#define VENC_580_RC_MD_SAD_THD0_MASK   0x000000FFu
#define VENC_580_RC_MD_SAD_THD1_SHIFT  8u
#define VENC_580_RC_MD_SAD_THD1_MASK   0x000000FFu
#define VENC_580_RC_MD_SAD_THD2_SHIFT  16u
#define VENC_580_RC_MD_SAD_THD2_MASK   0x000000FFu

#define VENC_580_REG_RC_MD_MADI_THD     0x1074u
#define VENC_580_RC_MD_MADI_THD0_SHIFT  0u
#define VENC_580_RC_MD_MADI_THD0_MASK   0x000000FFu
#define VENC_580_RC_MD_MADI_THD1_SHIFT  8u
#define VENC_580_RC_MD_MADI_THD1_MASK   0x000000FFu
#define VENC_580_RC_MD_MADI_THD2_SHIFT  16u
#define VENC_580_RC_MD_MADI_THD2_MASK   0x000000FFu

/* 0x1080：色度 KLUT 的偏移，三位。 */

#define VENC_580_REG_RC_KLUT_OFS    0x1080u
#define VENC_580_RC_KLUT_OFS_SHIFT  0u
#define VENC_580_RC_KLUT_OFS_MASK   0x00000007u

/*
 * 0x1084～0x10E0：色度 KLUT 的三十五个权重，每个十八位。每两个寄存器装三个权
 * 重：低 18 位放一个整权重，23 位起放下一个权重的低九位；下一个寄存器的低九位
 * 放它的高九位，14 位起放下下个整权重。寄存器名记它装哪两个权重（低九位那个
 * 用 LOW 与 HIGH 合起来）。
 */

#define VENC_580_REG_RC_KLUT_W0_1      0x1084u
#define VENC_580_RC_KLUT_W0_SHIFT      0u
#define VENC_580_RC_KLUT_W0_MASK       0x0003FFFFu
#define VENC_580_RC_KLUT_W1_LOW_SHIFT  23u
#define VENC_580_RC_KLUT_W1_LOW_MASK   0x000001FFu

#define VENC_580_REG_RC_KLUT_W1_2       0x1088u
#define VENC_580_RC_KLUT_W1_HIGH_SHIFT  0u
#define VENC_580_RC_KLUT_W1_HIGH_MASK   0x000001FFu
#define VENC_580_RC_KLUT_W2_SHIFT       14u
#define VENC_580_RC_KLUT_W2_MASK        0x0003FFFFu

#define VENC_580_REG_RC_KLUT_W3_4      0x108Cu
#define VENC_580_RC_KLUT_W3_SHIFT      0u
#define VENC_580_RC_KLUT_W3_MASK       0x0003FFFFu
#define VENC_580_RC_KLUT_W4_LOW_SHIFT  23u
#define VENC_580_RC_KLUT_W4_LOW_MASK   0x000001FFu

#define VENC_580_REG_RC_KLUT_W4_5       0x1090u
#define VENC_580_RC_KLUT_W4_HIGH_SHIFT  0u
#define VENC_580_RC_KLUT_W4_HIGH_MASK   0x000001FFu
#define VENC_580_RC_KLUT_W5_SHIFT       14u
#define VENC_580_RC_KLUT_W5_MASK        0x0003FFFFu

#define VENC_580_REG_RC_KLUT_W6_7      0x1094u
#define VENC_580_RC_KLUT_W6_SHIFT      0u
#define VENC_580_RC_KLUT_W6_MASK       0x0003FFFFu
#define VENC_580_RC_KLUT_W7_LOW_SHIFT  23u
#define VENC_580_RC_KLUT_W7_LOW_MASK   0x000001FFu

#define VENC_580_REG_RC_KLUT_W7_8       0x1098u
#define VENC_580_RC_KLUT_W7_HIGH_SHIFT  0u
#define VENC_580_RC_KLUT_W7_HIGH_MASK   0x000001FFu
#define VENC_580_RC_KLUT_W8_SHIFT       14u
#define VENC_580_RC_KLUT_W8_MASK        0x0003FFFFu

#define VENC_580_REG_RC_KLUT_W9_10      0x109Cu
#define VENC_580_RC_KLUT_W9_SHIFT       0u
#define VENC_580_RC_KLUT_W9_MASK        0x0003FFFFu
#define VENC_580_RC_KLUT_W10_LOW_SHIFT  23u
#define VENC_580_RC_KLUT_W10_LOW_MASK   0x000001FFu

#define VENC_580_REG_RC_KLUT_W10_11      0x10A0u
#define VENC_580_RC_KLUT_W10_HIGH_SHIFT  0u
#define VENC_580_RC_KLUT_W10_HIGH_MASK   0x000001FFu
#define VENC_580_RC_KLUT_W11_SHIFT       14u
#define VENC_580_RC_KLUT_W11_MASK        0x0003FFFFu

#define VENC_580_REG_RC_KLUT_W12_13     0x10A4u
#define VENC_580_RC_KLUT_W12_SHIFT      0u
#define VENC_580_RC_KLUT_W12_MASK       0x0003FFFFu
#define VENC_580_RC_KLUT_W13_LOW_SHIFT  23u
#define VENC_580_RC_KLUT_W13_LOW_MASK   0x000001FFu

#define VENC_580_REG_RC_KLUT_W13_14      0x10A8u
#define VENC_580_RC_KLUT_W13_HIGH_SHIFT  0u
#define VENC_580_RC_KLUT_W13_HIGH_MASK   0x000001FFu
#define VENC_580_RC_KLUT_W14_SHIFT       14u
#define VENC_580_RC_KLUT_W14_MASK        0x0003FFFFu

#define VENC_580_REG_RC_KLUT_W15_16     0x10ACu
#define VENC_580_RC_KLUT_W15_SHIFT      0u
#define VENC_580_RC_KLUT_W15_MASK       0x0003FFFFu
#define VENC_580_RC_KLUT_W16_LOW_SHIFT  23u
#define VENC_580_RC_KLUT_W16_LOW_MASK   0x000001FFu

#define VENC_580_REG_RC_KLUT_W16_17      0x10B0u
#define VENC_580_RC_KLUT_W16_HIGH_SHIFT  0u
#define VENC_580_RC_KLUT_W16_HIGH_MASK   0x000001FFu
#define VENC_580_RC_KLUT_W17_SHIFT       14u
#define VENC_580_RC_KLUT_W17_MASK        0x0003FFFFu

#define VENC_580_REG_RC_KLUT_W18_19     0x10B4u
#define VENC_580_RC_KLUT_W18_SHIFT      0u
#define VENC_580_RC_KLUT_W18_MASK       0x0003FFFFu
#define VENC_580_RC_KLUT_W19_LOW_SHIFT  23u
#define VENC_580_RC_KLUT_W19_LOW_MASK   0x000001FFu

#define VENC_580_REG_RC_KLUT_W19_20      0x10B8u
#define VENC_580_RC_KLUT_W19_HIGH_SHIFT  0u
#define VENC_580_RC_KLUT_W19_HIGH_MASK   0x000001FFu
#define VENC_580_RC_KLUT_W20_SHIFT       14u
#define VENC_580_RC_KLUT_W20_MASK        0x0003FFFFu

#define VENC_580_REG_RC_KLUT_W21_22     0x10BCu
#define VENC_580_RC_KLUT_W21_SHIFT      0u
#define VENC_580_RC_KLUT_W21_MASK       0x0003FFFFu
#define VENC_580_RC_KLUT_W22_LOW_SHIFT  23u
#define VENC_580_RC_KLUT_W22_LOW_MASK   0x000001FFu

#define VENC_580_REG_RC_KLUT_W22_23      0x10C0u
#define VENC_580_RC_KLUT_W22_HIGH_SHIFT  0u
#define VENC_580_RC_KLUT_W22_HIGH_MASK   0x000001FFu
#define VENC_580_RC_KLUT_W23_SHIFT       14u
#define VENC_580_RC_KLUT_W23_MASK        0x0003FFFFu

#define VENC_580_REG_RC_KLUT_W24_25     0x10C4u
#define VENC_580_RC_KLUT_W24_SHIFT      0u
#define VENC_580_RC_KLUT_W24_MASK       0x0003FFFFu
#define VENC_580_RC_KLUT_W25_LOW_SHIFT  23u
#define VENC_580_RC_KLUT_W25_LOW_MASK   0x000001FFu

#define VENC_580_REG_RC_KLUT_W25_26      0x10C8u
#define VENC_580_RC_KLUT_W25_HIGH_SHIFT  0u
#define VENC_580_RC_KLUT_W25_HIGH_MASK   0x000001FFu
#define VENC_580_RC_KLUT_W26_SHIFT       14u
#define VENC_580_RC_KLUT_W26_MASK        0x0003FFFFu

#define VENC_580_REG_RC_KLUT_W27_28     0x10CCu
#define VENC_580_RC_KLUT_W27_SHIFT      0u
#define VENC_580_RC_KLUT_W27_MASK       0x0003FFFFu
#define VENC_580_RC_KLUT_W28_LOW_SHIFT  23u
#define VENC_580_RC_KLUT_W28_LOW_MASK   0x000001FFu

#define VENC_580_REG_RC_KLUT_W28_29      0x10D0u
#define VENC_580_RC_KLUT_W28_HIGH_SHIFT  0u
#define VENC_580_RC_KLUT_W28_HIGH_MASK   0x000001FFu
#define VENC_580_RC_KLUT_W29_SHIFT       14u
#define VENC_580_RC_KLUT_W29_MASK        0x0003FFFFu

#define VENC_580_REG_RC_KLUT_W30_31     0x10D4u
#define VENC_580_RC_KLUT_W30_SHIFT      0u
#define VENC_580_RC_KLUT_W30_MASK       0x0003FFFFu
#define VENC_580_RC_KLUT_W31_LOW_SHIFT  23u
#define VENC_580_RC_KLUT_W31_LOW_MASK   0x000001FFu

#define VENC_580_REG_RC_KLUT_W31_32      0x10D8u
#define VENC_580_RC_KLUT_W31_HIGH_SHIFT  0u
#define VENC_580_RC_KLUT_W31_HIGH_MASK   0x000001FFu
#define VENC_580_RC_KLUT_W32_SHIFT       14u
#define VENC_580_RC_KLUT_W32_MASK        0x0003FFFFu

#define VENC_580_REG_RC_KLUT_W33_34     0x10DCu
#define VENC_580_RC_KLUT_W33_SHIFT      0u
#define VENC_580_RC_KLUT_W33_MASK       0x0003FFFFu
#define VENC_580_RC_KLUT_W34_LOW_SHIFT  23u
#define VENC_580_RC_KLUT_W34_LOW_MASK   0x000001FFu

#define VENC_580_REG_RC_KLUT_W34         0x10E0u
#define VENC_580_RC_KLUT_W34_HIGH_SHIFT  0u
#define VENC_580_RC_KLUT_W34_HIGH_MASK   0x000001FFu


/*
 * 参数段（0x1700～0x19CC）：帧内代价的阈值与权重、量化偏置、自适应变换的阈值
 * 与权重、运动搜索的 SQI 阈值与权重、帧内预测的逐 QP 权重（本库写 0）、λ 表。
 * 级号（4、8、16、32）照厂商字段名的级号，与成员名的级号不一致处按字段名。
 */

/* 0x1700～0x1714：帧内代价的阈值，每寄存器两个十二位的阈值，按 0、1、2、3 编
 * 号；4 与 8 是亮度的两档，0x1708 与 0x170C 是色度的两档。 */

#define VENC_580_REG_PARAM_INTRA4_COST_THD0    0x1700u
#define VENC_580_PARAM_INTRA4_COST_THD0_SHIFT  0u
#define VENC_580_PARAM_INTRA4_COST_THD0_MASK   0x00000FFFu
#define VENC_580_PARAM_INTRA4_COST_THD1_SHIFT  16u
#define VENC_580_PARAM_INTRA4_COST_THD1_MASK   0x00000FFFu

#define VENC_580_REG_PARAM_INTRA4_COST_THD2    0x1704u
#define VENC_580_PARAM_INTRA4_COST_THD2_SHIFT  0u
#define VENC_580_PARAM_INTRA4_COST_THD2_MASK   0x00000FFFu
#define VENC_580_PARAM_INTRA4_COST_THD3_SHIFT  16u
#define VENC_580_PARAM_INTRA4_COST_THD3_MASK   0x00000FFFu

#define VENC_580_REG_PARAM_CHROMA_COST_THD0    0x1708u
#define VENC_580_PARAM_CHROMA_COST_THD0_SHIFT  0u
#define VENC_580_PARAM_CHROMA_COST_THD0_MASK   0x00000FFFu
#define VENC_580_PARAM_CHROMA_COST_THD1_SHIFT  16u
#define VENC_580_PARAM_CHROMA_COST_THD1_MASK   0x00000FFFu

#define VENC_580_REG_PARAM_CHROMA_COST_THD2    0x170Cu
#define VENC_580_PARAM_CHROMA_COST_THD2_SHIFT  0u
#define VENC_580_PARAM_CHROMA_COST_THD2_MASK   0x00000FFFu
#define VENC_580_PARAM_CHROMA_COST_THD3_SHIFT  16u
#define VENC_580_PARAM_CHROMA_COST_THD3_MASK   0x00000FFFu

#define VENC_580_REG_PARAM_INTRA8_COST_THD0    0x1710u
#define VENC_580_PARAM_INTRA8_COST_THD0_SHIFT  0u
#define VENC_580_PARAM_INTRA8_COST_THD0_MASK   0x00000FFFu
#define VENC_580_PARAM_INTRA8_COST_THD1_SHIFT  16u
#define VENC_580_PARAM_INTRA8_COST_THD1_MASK   0x00000FFFu

#define VENC_580_REG_PARAM_INTRA8_COST_THD2    0x1714u
#define VENC_580_PARAM_INTRA8_COST_THD2_SHIFT  0u
#define VENC_580_PARAM_INTRA8_COST_THD2_MASK   0x00000FFFu
#define VENC_580_PARAM_INTRA8_COST_THD3_SHIFT  16u
#define VENC_580_PARAM_INTRA8_COST_THD3_MASK   0x00000FFFu

/* 0x1718：十六级块的上侧阈值，十二位。 */

#define VENC_580_REG_PARAM_INTRA16_UP_THD    0x1718u
#define VENC_580_PARAM_INTRA16_UP_THD_SHIFT  0u
#define VENC_580_PARAM_INTRA16_UP_THD_MASK   0x00000FFFu

/* 0x171C～0x1728：四组帧内代价的权重，每组四个八位的权重。 */

#define VENC_580_REG_PARAM_INTRA8_COST_WGT     0x171Cu
#define VENC_580_PARAM_INTRA8_COST_WGT0_SHIFT  0u
#define VENC_580_PARAM_INTRA8_COST_WGT0_MASK   0x000000FFu
#define VENC_580_PARAM_INTRA8_COST_WGT1_SHIFT  8u
#define VENC_580_PARAM_INTRA8_COST_WGT1_MASK   0x000000FFu
#define VENC_580_PARAM_INTRA8_COST_WGT2_SHIFT  16u
#define VENC_580_PARAM_INTRA8_COST_WGT2_MASK   0x000000FFu
#define VENC_580_PARAM_INTRA8_COST_WGT3_SHIFT  24u
#define VENC_580_PARAM_INTRA8_COST_WGT3_MASK   0x000000FFu

#define VENC_580_REG_PARAM_INTRA4_COST_WGT     0x1720u
#define VENC_580_PARAM_INTRA4_COST_WGT0_SHIFT  0u
#define VENC_580_PARAM_INTRA4_COST_WGT0_MASK   0x000000FFu
#define VENC_580_PARAM_INTRA4_COST_WGT1_SHIFT  8u
#define VENC_580_PARAM_INTRA4_COST_WGT1_MASK   0x000000FFu
#define VENC_580_PARAM_INTRA4_COST_WGT2_SHIFT  16u
#define VENC_580_PARAM_INTRA4_COST_WGT2_MASK   0x000000FFu
#define VENC_580_PARAM_INTRA4_COST_WGT3_SHIFT  24u
#define VENC_580_PARAM_INTRA4_COST_WGT3_MASK   0x000000FFu

#define VENC_580_REG_PARAM_INTRA16_COST_WGT     0x1724u
#define VENC_580_PARAM_INTRA16_COST_WGT0_SHIFT  0u
#define VENC_580_PARAM_INTRA16_COST_WGT0_MASK   0x000000FFu
#define VENC_580_PARAM_INTRA16_COST_WGT1_SHIFT  8u
#define VENC_580_PARAM_INTRA16_COST_WGT1_MASK   0x000000FFu
#define VENC_580_PARAM_INTRA16_COST_WGT2_SHIFT  16u
#define VENC_580_PARAM_INTRA16_COST_WGT2_MASK   0x000000FFu
#define VENC_580_PARAM_INTRA16_COST_WGT3_SHIFT  24u
#define VENC_580_PARAM_INTRA16_COST_WGT3_MASK   0x000000FFu

#define VENC_580_REG_PARAM_CHROMA_COST_WGT     0x1728u
#define VENC_580_PARAM_CHROMA_COST_WGT0_SHIFT  0u
#define VENC_580_PARAM_CHROMA_COST_WGT0_MASK   0x000000FFu
#define VENC_580_PARAM_CHROMA_COST_WGT1_SHIFT  8u
#define VENC_580_PARAM_CHROMA_COST_WGT1_MASK   0x000000FFu
#define VENC_580_PARAM_CHROMA_COST_WGT2_SHIFT  16u
#define VENC_580_PARAM_CHROMA_COST_WGT2_MASK   0x000000FFu
#define VENC_580_PARAM_CHROMA_COST_WGT3_SHIFT  24u
#define VENC_580_PARAM_CHROMA_COST_WGT3_MASK   0x000000FFu

/* 0x1730：量化偏置，I 帧与 P 帧各十位。 */

#define VENC_580_REG_PARAM_QUANT_BIAS      0x1730u
#define VENC_580_PARAM_QUANT_BIAS_I_SHIFT  0u
#define VENC_580_PARAM_QUANT_BIAS_I_MASK   0x000003FFu
#define VENC_580_PARAM_QUANT_BIAS_P_SHIFT  10u
#define VENC_580_PARAM_QUANT_BIAS_P_MASK   0x000003FFu

/*
 * 0x1740～0x174C：自适应变换的阈值，每个十二位；0x1744 的 16 位起是一个六位的
 * QP 阈值。0x1750～0x1758 是三档的权重，每档三个八位的权重。
 */

#define VENC_580_REG_PARAM_ATR_THD0    0x1740u
#define VENC_580_PARAM_ATR_THD0_SHIFT  0u
#define VENC_580_PARAM_ATR_THD0_MASK   0x00000FFFu
#define VENC_580_PARAM_ATR_THD1_SHIFT  16u
#define VENC_580_PARAM_ATR_THD1_MASK   0x00000FFFu

#define VENC_580_REG_PARAM_ATR_THD2      0x1744u
#define VENC_580_PARAM_ATR_THD2_SHIFT    0u
#define VENC_580_PARAM_ATR_THD2_MASK     0x00000FFFu
#define VENC_580_PARAM_ATR_THD_QP_SHIFT  16u
#define VENC_580_PARAM_ATR_THD_QP_MASK   0x0000003Fu

#define VENC_580_REG_PARAM_ATR1_THD0    0x1748u
#define VENC_580_PARAM_ATR1_THD0_SHIFT  0u
#define VENC_580_PARAM_ATR1_THD0_MASK   0x00000FFFu
#define VENC_580_PARAM_ATR1_THD1_SHIFT  16u
#define VENC_580_PARAM_ATR1_THD1_MASK   0x00000FFFu

#define VENC_580_REG_PARAM_ATR1_THD2    0x174Cu
#define VENC_580_PARAM_ATR1_THD2_SHIFT  0u
#define VENC_580_PARAM_ATR1_THD2_MASK   0x00000FFFu

#define VENC_580_REG_PARAM_ATR_WGT16      0x1750u
#define VENC_580_PARAM_ATR_WGT16_0_SHIFT  0u
#define VENC_580_PARAM_ATR_WGT16_0_MASK   0x000000FFu
#define VENC_580_PARAM_ATR_WGT16_1_SHIFT  8u
#define VENC_580_PARAM_ATR_WGT16_1_MASK   0x000000FFu
#define VENC_580_PARAM_ATR_WGT16_2_SHIFT  16u
#define VENC_580_PARAM_ATR_WGT16_2_MASK   0x000000FFu

#define VENC_580_REG_PARAM_ATR_WGT8      0x1754u
#define VENC_580_PARAM_ATR_WGT8_0_SHIFT  0u
#define VENC_580_PARAM_ATR_WGT8_0_MASK   0x000000FFu
#define VENC_580_PARAM_ATR_WGT8_1_SHIFT  8u
#define VENC_580_PARAM_ATR_WGT8_1_MASK   0x000000FFu
#define VENC_580_PARAM_ATR_WGT8_2_SHIFT  16u
#define VENC_580_PARAM_ATR_WGT8_2_MASK   0x000000FFu

#define VENC_580_REG_PARAM_ATR_WGT4      0x1758u
#define VENC_580_PARAM_ATR_WGT4_0_SHIFT  0u
#define VENC_580_PARAM_ATR_WGT4_0_MASK   0x000000FFu
#define VENC_580_PARAM_ATR_WGT4_1_SHIFT  8u
#define VENC_580_PARAM_ATR_WGT4_1_MASK   0x000000FFu
#define VENC_580_PARAM_ATR_WGT4_2_SHIFT  16u
#define VENC_580_PARAM_ATR_WGT4_2_MASK   0x000000FFu

/*
 * 0x1760～0x177C：运动搜索的 SQI 阈值与权重。PMV 的个数两位；粗搜索的三档
 * MVD 阈值各九位；四个 multi 各十位；细搜索的两个 MVD 阈值各四位；三种块大小
 * 的 SAD 阈值各十二位；末尾四位的移动 λ 是一位开关式的取值。
 */

#define VENC_580_REG_PARAM_MEI_CFG          0x1760u
#define VENC_580_PARAM_MEI_SAD_MODE_SHIFT   0u
#define VENC_580_PARAM_MEI_SAD_MODE_MASK    0x00000001u
#define VENC_580_PARAM_MEI_BIG_BLOCK_SHIFT  1u
#define VENC_580_PARAM_MEI_BIG_BLOCK_MASK   0x00000001u
#define VENC_580_PARAM_MEI_PMV_ZERO_SHIFT   2u
#define VENC_580_PARAM_MEI_PMV_ZERO_MASK    0x00000001u
#define VENC_580_PARAM_MEI_PMV_NUM_SHIFT    8u
#define VENC_580_PARAM_MEI_PMV_NUM_MASK     0x00000003u

#define VENC_580_REG_PARAM_MEI_MVD_THD     0x1764u
#define VENC_580_PARAM_MEI_MVD_THD0_SHIFT  0u
#define VENC_580_PARAM_MEI_MVD_THD0_MASK   0x000001FFu
#define VENC_580_PARAM_MEI_MVD_THD1_SHIFT  10u
#define VENC_580_PARAM_MEI_MVD_THD1_MASK   0x000001FFu
#define VENC_580_PARAM_MEI_MVD_THD2_SHIFT  20u
#define VENC_580_PARAM_MEI_MVD_THD2_MASK   0x000001FFu

#define VENC_580_REG_PARAM_MEI_MULTI0    0x1768u
#define VENC_580_PARAM_MEI_MULTI0_SHIFT  0u
#define VENC_580_PARAM_MEI_MULTI0_MASK   0x000003FFu
#define VENC_580_PARAM_MEI_MULTI1_SHIFT  16u
#define VENC_580_PARAM_MEI_MULTI1_MASK   0x000003FFu

#define VENC_580_REG_PARAM_MEI_MULTI1    0x176Cu
#define VENC_580_PARAM_MEI_MULTI2_SHIFT  0u
#define VENC_580_PARAM_MEI_MULTI2_MASK   0x000003FFu
#define VENC_580_PARAM_MEI_MULTI3_SHIFT  16u
#define VENC_580_PARAM_MEI_MULTI3_MASK   0x000003FFu

#define VENC_580_REG_PARAM_ME_SAD_THD       0x1770u
#define VENC_580_PARAM_ME_SAD_THD_SHIFT     0u
#define VENC_580_PARAM_ME_SAD_THD_MASK      0x00000FFFu
#define VENC_580_PARAM_RIME_MVD_THD0_SHIFT  16u
#define VENC_580_PARAM_RIME_MVD_THD0_MASK   0x0000000Fu
#define VENC_580_PARAM_RIME_MVD_THD1_SHIFT  24u
#define VENC_580_PARAM_RIME_MVD_THD1_MASK   0x0000000Fu

#define VENC_580_REG_PARAM_RIME_MULTI     0x1774u
#define VENC_580_PARAM_RIME_MULTI0_SHIFT  0u
#define VENC_580_PARAM_RIME_MULTI0_MASK   0x000003FFu
#define VENC_580_PARAM_RIME_MULTI1_SHIFT  10u
#define VENC_580_PARAM_RIME_MULTI1_MASK   0x000003FFu
#define VENC_580_PARAM_RIME_MULTI2_SHIFT  20u
#define VENC_580_PARAM_RIME_MULTI2_MASK   0x000003FFu

#define VENC_580_REG_PARAM_ME_SAD_PU16    0x1778u
#define VENC_580_PARAM_ME_SAD_PU16_SHIFT  0u
#define VENC_580_PARAM_ME_SAD_PU16_MASK   0x00000FFFu
#define VENC_580_PARAM_ME_SAD_PU32_SHIFT  16u
#define VENC_580_PARAM_ME_SAD_PU32_MASK   0x00000FFFu

#define VENC_580_REG_PARAM_ME_SAD_PU64       0x177Cu
#define VENC_580_PARAM_ME_SAD_PU64_SHIFT     0u
#define VENC_580_PARAM_ME_SAD_PU64_MASK      0x00000FFFu
#define VENC_580_PARAM_ME_MOVE_LAMBDA_SHIFT  16u
#define VENC_580_PARAM_ME_MOVE_LAMBDA_MASK   0x0000000Fu

/*
 * 0x1800～0x18CC：帧内预测的逐 QP 权重，五十二个字，QP 0 在 0x1800，每 +4 一
 * 个。0x1900～0x19CC 是 λ 表，同样五十二个，取 λ 表中 QP + 6 那一项。两处都是
 * 整寄存器宽，厂商不拆位域。
 */
#define VENC_580_REG_PARAM_IPRD_WGT      0x1800u
#define VENC_580_PARAM_IPRD_WGT_SHIFT    0u
#define VENC_580_PARAM_IPRD_WGT_MASK     0xFFFFFFFFu
#define VENC_580_REG_PARAM_RDO_LAMBDA    0x1900u
#define VENC_580_PARAM_RDO_LAMBDA_SHIFT  0u
#define VENC_580_PARAM_RDO_LAMBDA_MASK   0xFFFFFFFFu


/*
 * RDO 段（0x2000～0x21E4）：模式判决各档的代价阈值与权重。按块大小与预测方式
 * 分档：64、32、16、8 四种块；inter、intra、skip 三种预测方式；带 atf 前缀的是
 * 自适应变换打开时的另一套。每档有 CIME 的代价阈值、方差阈值、权重，skip 档多
 * 一组跳过的阈值与权重。末尾是分割与涂抹的阈值、帧内预分析。
 *
 * 每寄存器的两个十二位阈值按低、高排列；三个或四个权重按低到高每八位一个。
 * 本库的取值来自数值表，字段只用于与厂商的寄存器结构对照。
 */

/* 0x2000：自适应变换打开时按跳过块处理的目标。 */

#define VENC_580_REG_RDO_ATF_PSKIP    0x2000u
#define VENC_580_RDO_ATF_PSKIP_SHIFT  0u
#define VENC_580_RDO_ATF_PSKIP_MASK   0x00000001u

#define VENC_580_REG_RDO_BLK64_INTER_CIME_THD0    0x2004u
#define VENC_580_RDO_BLK64_INTER_CIME_THD0_SHIFT  0u
#define VENC_580_RDO_BLK64_INTER_CIME_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_BLK64_INTER_CIME_THD1_SHIFT  16u
#define VENC_580_RDO_BLK64_INTER_CIME_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK64_INTER_CIME_THD2    0x2008u
#define VENC_580_RDO_BLK64_INTER_CIME_THD2_SHIFT  0u
#define VENC_580_RDO_BLK64_INTER_CIME_THD2_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK64_INTER_VAR_THD0     0x200Cu
#define VENC_580_RDO_BLK64_INTER_VAR_THD00_SHIFT  0u
#define VENC_580_RDO_BLK64_INTER_VAR_THD00_MASK   0x00000FFFu
#define VENC_580_RDO_BLK64_INTER_VAR_THD01_SHIFT  16u
#define VENC_580_RDO_BLK64_INTER_VAR_THD01_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK64_INTER_VAR_THD1     0x2010u
#define VENC_580_RDO_BLK64_INTER_VAR_THD10_SHIFT  0u
#define VENC_580_RDO_BLK64_INTER_VAR_THD10_MASK   0x00000FFFu
#define VENC_580_RDO_BLK64_INTER_VAR_THD11_SHIFT  16u
#define VENC_580_RDO_BLK64_INTER_VAR_THD11_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK64_INTER_VAR_THD2     0x2014u
#define VENC_580_RDO_BLK64_INTER_VAR_THD20_SHIFT  0u
#define VENC_580_RDO_BLK64_INTER_VAR_THD20_MASK   0x00000FFFu
#define VENC_580_RDO_BLK64_INTER_VAR_THD21_SHIFT  16u
#define VENC_580_RDO_BLK64_INTER_VAR_THD21_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK64_INTER_VAR_THD3     0x2018u
#define VENC_580_RDO_BLK64_INTER_VAR_THD30_SHIFT  0u
#define VENC_580_RDO_BLK64_INTER_VAR_THD30_MASK   0x00000FFFu
#define VENC_580_RDO_BLK64_INTER_VAR_THD31_SHIFT  16u
#define VENC_580_RDO_BLK64_INTER_VAR_THD31_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK64_INTER_WGT0     0x201Cu
#define VENC_580_RDO_BLK64_INTER_WGT00_SHIFT  0u
#define VENC_580_RDO_BLK64_INTER_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_INTER_WGT01_SHIFT  8u
#define VENC_580_RDO_BLK64_INTER_WGT01_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_INTER_WGT02_SHIFT  16u
#define VENC_580_RDO_BLK64_INTER_WGT02_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK64_INTER_WGT1     0x2020u
#define VENC_580_RDO_BLK64_INTER_WGT10_SHIFT  0u
#define VENC_580_RDO_BLK64_INTER_WGT10_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_INTER_WGT11_SHIFT  8u
#define VENC_580_RDO_BLK64_INTER_WGT11_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_INTER_WGT12_SHIFT  16u
#define VENC_580_RDO_BLK64_INTER_WGT12_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK64_INTER_WGT2     0x2024u
#define VENC_580_RDO_BLK64_INTER_WGT20_SHIFT  0u
#define VENC_580_RDO_BLK64_INTER_WGT20_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_INTER_WGT21_SHIFT  8u
#define VENC_580_RDO_BLK64_INTER_WGT21_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_INTER_WGT22_SHIFT  16u
#define VENC_580_RDO_BLK64_INTER_WGT22_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK64_INTER_WGT3     0x2028u
#define VENC_580_RDO_BLK64_INTER_WGT30_SHIFT  0u
#define VENC_580_RDO_BLK64_INTER_WGT30_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_INTER_WGT31_SHIFT  8u
#define VENC_580_RDO_BLK64_INTER_WGT31_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_INTER_WGT32_SHIFT  16u
#define VENC_580_RDO_BLK64_INTER_WGT32_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK64_SKIP_CIME_THD0    0x202Cu
#define VENC_580_RDO_BLK64_SKIP_CIME_THD0_SHIFT  0u
#define VENC_580_RDO_BLK64_SKIP_CIME_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_BLK64_SKIP_CIME_THD1_SHIFT  16u
#define VENC_580_RDO_BLK64_SKIP_CIME_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK64_SKIP_CIME_THD2    0x2030u
#define VENC_580_RDO_BLK64_SKIP_CIME_THD2_SHIFT  0u
#define VENC_580_RDO_BLK64_SKIP_CIME_THD2_MASK   0x00000FFFu
#define VENC_580_RDO_BLK64_SKIP_CIME_THD3_SHIFT  16u
#define VENC_580_RDO_BLK64_SKIP_CIME_THD3_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK64_SKIP_VAR_THD0     0x2034u
#define VENC_580_RDO_BLK64_SKIP_VAR_THD10_SHIFT  0u
#define VENC_580_RDO_BLK64_SKIP_VAR_THD10_MASK   0x00000FFFu
#define VENC_580_RDO_BLK64_SKIP_VAR_THD11_SHIFT  16u
#define VENC_580_RDO_BLK64_SKIP_VAR_THD11_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK64_SKIP_VAR_THD1     0x2038u
#define VENC_580_RDO_BLK64_SKIP_VAR_THD20_SHIFT  0u
#define VENC_580_RDO_BLK64_SKIP_VAR_THD20_MASK   0x00000FFFu
#define VENC_580_RDO_BLK64_SKIP_VAR_THD21_SHIFT  16u
#define VENC_580_RDO_BLK64_SKIP_VAR_THD21_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK64_SKIP_VAR_THD2     0x203Cu
#define VENC_580_RDO_BLK64_SKIP_VAR_THD30_SHIFT  0u
#define VENC_580_RDO_BLK64_SKIP_VAR_THD30_MASK   0x00000FFFu
#define VENC_580_RDO_BLK64_SKIP_VAR_THD31_SHIFT  16u
#define VENC_580_RDO_BLK64_SKIP_VAR_THD31_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK64_SKIP_VAR_THD3     0x2040u
#define VENC_580_RDO_BLK64_SKIP_VAR_THD40_SHIFT  0u
#define VENC_580_RDO_BLK64_SKIP_VAR_THD40_MASK   0x00000FFFu
#define VENC_580_RDO_BLK64_SKIP_VAR_THD41_SHIFT  16u
#define VENC_580_RDO_BLK64_SKIP_VAR_THD41_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK64_SKIP_WGT0     0x2044u
#define VENC_580_RDO_BLK64_SKIP_WGT00_SHIFT  0u
#define VENC_580_RDO_BLK64_SKIP_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_SKIP_WGT01_SHIFT  8u
#define VENC_580_RDO_BLK64_SKIP_WGT01_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_SKIP_WGT02_SHIFT  16u
#define VENC_580_RDO_BLK64_SKIP_WGT02_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_SKIP_WGT03_SHIFT  24u
#define VENC_580_RDO_BLK64_SKIP_WGT03_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK64_SKIP_WGT1     0x2048u
#define VENC_580_RDO_BLK64_SKIP_WGT10_SHIFT  0u
#define VENC_580_RDO_BLK64_SKIP_WGT10_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_SKIP_WGT11_SHIFT  8u
#define VENC_580_RDO_BLK64_SKIP_WGT11_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_SKIP_WGT12_SHIFT  16u
#define VENC_580_RDO_BLK64_SKIP_WGT12_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK64_SKIP_WGT2     0x204Cu
#define VENC_580_RDO_BLK64_SKIP_WGT20_SHIFT  0u
#define VENC_580_RDO_BLK64_SKIP_WGT20_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_SKIP_WGT21_SHIFT  8u
#define VENC_580_RDO_BLK64_SKIP_WGT21_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_SKIP_WGT22_SHIFT  16u
#define VENC_580_RDO_BLK64_SKIP_WGT22_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK64_SKIP_WGT3     0x2050u
#define VENC_580_RDO_BLK64_SKIP_WGT30_SHIFT  0u
#define VENC_580_RDO_BLK64_SKIP_WGT30_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_SKIP_WGT31_SHIFT  8u
#define VENC_580_RDO_BLK64_SKIP_WGT31_MASK   0x000000FFu
#define VENC_580_RDO_BLK64_SKIP_WGT32_SHIFT  16u
#define VENC_580_RDO_BLK64_SKIP_WGT32_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK32_INTRA_CIME_THD0    0x2054u
#define VENC_580_RDO_BLK32_INTRA_CIME_THD0_SHIFT  0u
#define VENC_580_RDO_BLK32_INTRA_CIME_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_INTRA_CIME_THD1_SHIFT  16u
#define VENC_580_RDO_BLK32_INTRA_CIME_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_INTRA_CIME_THD2    0x2058u
#define VENC_580_RDO_BLK32_INTRA_CIME_THD2_SHIFT  0u
#define VENC_580_RDO_BLK32_INTRA_CIME_THD2_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_INTRA_VAR_THD0     0x205Cu
#define VENC_580_RDO_BLK32_INTRA_VAR_THD00_SHIFT  0u
#define VENC_580_RDO_BLK32_INTRA_VAR_THD00_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_INTRA_VAR_THD01_SHIFT  16u
#define VENC_580_RDO_BLK32_INTRA_VAR_THD01_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_INTRA_VAR_THD1     0x2060u
#define VENC_580_RDO_BLK32_INTRA_VAR_THD10_SHIFT  0u
#define VENC_580_RDO_BLK32_INTRA_VAR_THD10_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_INTRA_VAR_THD11_SHIFT  16u
#define VENC_580_RDO_BLK32_INTRA_VAR_THD11_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_INTRA_VAR_THD2     0x2064u
#define VENC_580_RDO_BLK32_INTRA_VAR_THD20_SHIFT  0u
#define VENC_580_RDO_BLK32_INTRA_VAR_THD20_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_INTRA_VAR_THD21_SHIFT  16u
#define VENC_580_RDO_BLK32_INTRA_VAR_THD21_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_INTRA_VAR_THD3     0x2068u
#define VENC_580_RDO_BLK32_INTRA_VAR_THD30_SHIFT  0u
#define VENC_580_RDO_BLK32_INTRA_VAR_THD30_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_INTRA_VAR_THD31_SHIFT  16u
#define VENC_580_RDO_BLK32_INTRA_VAR_THD31_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_INTRA_WGT0     0x206Cu
#define VENC_580_RDO_BLK32_INTRA_WGT00_SHIFT  0u
#define VENC_580_RDO_BLK32_INTRA_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTRA_WGT01_SHIFT  8u
#define VENC_580_RDO_BLK32_INTRA_WGT01_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTRA_WGT02_SHIFT  16u
#define VENC_580_RDO_BLK32_INTRA_WGT02_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK32_INTRA_WGT1     0x2070u
#define VENC_580_RDO_BLK32_INTRA_WGT10_SHIFT  0u
#define VENC_580_RDO_BLK32_INTRA_WGT10_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTRA_WGT11_SHIFT  8u
#define VENC_580_RDO_BLK32_INTRA_WGT11_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTRA_WGT12_SHIFT  16u
#define VENC_580_RDO_BLK32_INTRA_WGT12_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK32_INTRA_WGT2     0x2074u
#define VENC_580_RDO_BLK32_INTRA_WGT20_SHIFT  0u
#define VENC_580_RDO_BLK32_INTRA_WGT20_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTRA_WGT21_SHIFT  8u
#define VENC_580_RDO_BLK32_INTRA_WGT21_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTRA_WGT22_SHIFT  16u
#define VENC_580_RDO_BLK32_INTRA_WGT22_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK32_INTRA_WGT3     0x2078u
#define VENC_580_RDO_BLK32_INTRA_WGT30_SHIFT  0u
#define VENC_580_RDO_BLK32_INTRA_WGT30_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTRA_WGT31_SHIFT  8u
#define VENC_580_RDO_BLK32_INTRA_WGT31_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTRA_WGT32_SHIFT  16u
#define VENC_580_RDO_BLK32_INTRA_WGT32_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK32_INTER_CIME_THD0    0x207Cu
#define VENC_580_RDO_BLK32_INTER_CIME_THD0_SHIFT  0u
#define VENC_580_RDO_BLK32_INTER_CIME_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_INTER_CIME_THD1_SHIFT  16u
#define VENC_580_RDO_BLK32_INTER_CIME_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_INTER_CIME_THD2    0x2080u
#define VENC_580_RDO_BLK32_INTER_CIME_THD2_SHIFT  0u
#define VENC_580_RDO_BLK32_INTER_CIME_THD2_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_INTER_VAR_THD0     0x2084u
#define VENC_580_RDO_BLK32_INTER_VAR_THD00_SHIFT  0u
#define VENC_580_RDO_BLK32_INTER_VAR_THD00_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_INTER_VAR_THD01_SHIFT  16u
#define VENC_580_RDO_BLK32_INTER_VAR_THD01_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_INTER_VAR_THD1     0x2088u
#define VENC_580_RDO_BLK32_INTER_VAR_THD10_SHIFT  0u
#define VENC_580_RDO_BLK32_INTER_VAR_THD10_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_INTER_VAR_THD11_SHIFT  16u
#define VENC_580_RDO_BLK32_INTER_VAR_THD11_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_INTER_VAR_THD2     0x208Cu
#define VENC_580_RDO_BLK32_INTER_VAR_THD20_SHIFT  0u
#define VENC_580_RDO_BLK32_INTER_VAR_THD20_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_INTER_VAR_THD21_SHIFT  16u
#define VENC_580_RDO_BLK32_INTER_VAR_THD21_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_INTER_VAR_THD3     0x2090u
#define VENC_580_RDO_BLK32_INTER_VAR_THD30_SHIFT  0u
#define VENC_580_RDO_BLK32_INTER_VAR_THD30_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_INTER_VAR_THD31_SHIFT  16u
#define VENC_580_RDO_BLK32_INTER_VAR_THD31_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_INTER_WGT0     0x2094u
#define VENC_580_RDO_BLK32_INTER_WGT00_SHIFT  0u
#define VENC_580_RDO_BLK32_INTER_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTER_WGT01_SHIFT  8u
#define VENC_580_RDO_BLK32_INTER_WGT01_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTER_WGT02_SHIFT  16u
#define VENC_580_RDO_BLK32_INTER_WGT02_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK32_INTER_WGT1     0x2098u
#define VENC_580_RDO_BLK32_INTER_WGT10_SHIFT  0u
#define VENC_580_RDO_BLK32_INTER_WGT10_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTER_WGT11_SHIFT  8u
#define VENC_580_RDO_BLK32_INTER_WGT11_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTER_WGT12_SHIFT  16u
#define VENC_580_RDO_BLK32_INTER_WGT12_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK32_INTER_WGT2     0x209Cu
#define VENC_580_RDO_BLK32_INTER_WGT20_SHIFT  0u
#define VENC_580_RDO_BLK32_INTER_WGT20_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTER_WGT21_SHIFT  8u
#define VENC_580_RDO_BLK32_INTER_WGT21_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTER_WGT22_SHIFT  16u
#define VENC_580_RDO_BLK32_INTER_WGT22_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK32_INTER_WGT3     0x20A0u
#define VENC_580_RDO_BLK32_INTER_WGT30_SHIFT  0u
#define VENC_580_RDO_BLK32_INTER_WGT30_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTER_WGT31_SHIFT  8u
#define VENC_580_RDO_BLK32_INTER_WGT31_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_INTER_WGT32_SHIFT  16u
#define VENC_580_RDO_BLK32_INTER_WGT32_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK32_SKIP_CIME_THD0    0x20A4u
#define VENC_580_RDO_BLK32_SKIP_CIME_THD0_SHIFT  0u
#define VENC_580_RDO_BLK32_SKIP_CIME_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_SKIP_CIME_THD1_SHIFT  16u
#define VENC_580_RDO_BLK32_SKIP_CIME_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_SKIP_CIME_THD2    0x20A8u
#define VENC_580_RDO_BLK32_SKIP_CIME_THD2_SHIFT  0u
#define VENC_580_RDO_BLK32_SKIP_CIME_THD2_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_SKIP_CIME_THD3_SHIFT  16u
#define VENC_580_RDO_BLK32_SKIP_CIME_THD3_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_SKIP_VAR_THD0     0x20ACu
#define VENC_580_RDO_BLK32_SKIP_VAR_THD10_SHIFT  0u
#define VENC_580_RDO_BLK32_SKIP_VAR_THD10_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_SKIP_VAR_THD11_SHIFT  16u
#define VENC_580_RDO_BLK32_SKIP_VAR_THD11_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_SKIP_VAR_THD1     0x20B0u
#define VENC_580_RDO_BLK32_SKIP_VAR_THD20_SHIFT  0u
#define VENC_580_RDO_BLK32_SKIP_VAR_THD20_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_SKIP_VAR_THD21_SHIFT  16u
#define VENC_580_RDO_BLK32_SKIP_VAR_THD21_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_SKIP_VAR_THD2     0x20B4u
#define VENC_580_RDO_BLK32_SKIP_VAR_THD30_SHIFT  0u
#define VENC_580_RDO_BLK32_SKIP_VAR_THD30_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_SKIP_VAR_THD31_SHIFT  16u
#define VENC_580_RDO_BLK32_SKIP_VAR_THD31_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_SKIP_VAR_THD3     0x20B8u
#define VENC_580_RDO_BLK32_SKIP_VAR_THD40_SHIFT  0u
#define VENC_580_RDO_BLK32_SKIP_VAR_THD40_MASK   0x00000FFFu
#define VENC_580_RDO_BLK32_SKIP_VAR_THD41_SHIFT  16u
#define VENC_580_RDO_BLK32_SKIP_VAR_THD41_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK32_SKIP_WGT0     0x20BCu
#define VENC_580_RDO_BLK32_SKIP_WGT00_SHIFT  0u
#define VENC_580_RDO_BLK32_SKIP_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_SKIP_WGT01_SHIFT  8u
#define VENC_580_RDO_BLK32_SKIP_WGT01_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_SKIP_WGT02_SHIFT  16u
#define VENC_580_RDO_BLK32_SKIP_WGT02_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_SKIP_WGT03_SHIFT  24u
#define VENC_580_RDO_BLK32_SKIP_WGT03_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK32_SKIP_WGT1     0x20C0u
#define VENC_580_RDO_BLK32_SKIP_WGT10_SHIFT  0u
#define VENC_580_RDO_BLK32_SKIP_WGT10_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_SKIP_WGT11_SHIFT  8u
#define VENC_580_RDO_BLK32_SKIP_WGT11_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_SKIP_WGT12_SHIFT  16u
#define VENC_580_RDO_BLK32_SKIP_WGT12_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK32_SKIP_WGT2     0x20C4u
#define VENC_580_RDO_BLK32_SKIP_WGT20_SHIFT  0u
#define VENC_580_RDO_BLK32_SKIP_WGT20_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_SKIP_WGT21_SHIFT  8u
#define VENC_580_RDO_BLK32_SKIP_WGT21_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_SKIP_WGT22_SHIFT  16u
#define VENC_580_RDO_BLK32_SKIP_WGT22_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK32_SKIP_WGT3     0x20C8u
#define VENC_580_RDO_BLK32_SKIP_WGT30_SHIFT  0u
#define VENC_580_RDO_BLK32_SKIP_WGT30_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_SKIP_WGT31_SHIFT  8u
#define VENC_580_RDO_BLK32_SKIP_WGT31_MASK   0x000000FFu
#define VENC_580_RDO_BLK32_SKIP_WGT32_SHIFT  16u
#define VENC_580_RDO_BLK32_SKIP_WGT32_MASK   0x000000FFu

#define VENC_580_REG_RDO_ATF_INTRA_CIME_THD0    0x20CCu
#define VENC_580_RDO_ATF_INTRA_CIME_THD0_SHIFT  0u
#define VENC_580_RDO_ATF_INTRA_CIME_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_ATF_INTRA_CIME_THD1_SHIFT  16u
#define VENC_580_RDO_ATF_INTRA_CIME_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_ATF_INTRA_CIME_THD2    0x20D0u
#define VENC_580_RDO_ATF_INTRA_CIME_THD2_SHIFT  0u
#define VENC_580_RDO_ATF_INTRA_CIME_THD2_MASK   0x00000FFFu

#define VENC_580_REG_RDO_ATF_INTRA_VAR_THD0     0x20D4u
#define VENC_580_RDO_ATF_INTRA_VAR_THD00_SHIFT  0u
#define VENC_580_RDO_ATF_INTRA_VAR_THD00_MASK   0x00000FFFu
#define VENC_580_RDO_ATF_INTRA_VAR_THD01_SHIFT  16u
#define VENC_580_RDO_ATF_INTRA_VAR_THD01_MASK   0x00000FFFu

#define VENC_580_REG_RDO_ATF_INTRA_VAR_THD1     0x20D8u
#define VENC_580_RDO_ATF_INTRA_VAR_THD10_SHIFT  0u
#define VENC_580_RDO_ATF_INTRA_VAR_THD10_MASK   0x00000FFFu
#define VENC_580_RDO_ATF_INTRA_VAR_THD11_SHIFT  16u
#define VENC_580_RDO_ATF_INTRA_VAR_THD11_MASK   0x00000FFFu

#define VENC_580_REG_RDO_ATF_INTRA_VAR_THD2     0x20DCu
#define VENC_580_RDO_ATF_INTRA_VAR_THD20_SHIFT  0u
#define VENC_580_RDO_ATF_INTRA_VAR_THD20_MASK   0x00000FFFu
#define VENC_580_RDO_ATF_INTRA_VAR_THD21_SHIFT  16u
#define VENC_580_RDO_ATF_INTRA_VAR_THD21_MASK   0x00000FFFu

#define VENC_580_REG_RDO_ATF_INTRA_VAR_THD3     0x20E0u
#define VENC_580_RDO_ATF_INTRA_VAR_THD30_SHIFT  0u
#define VENC_580_RDO_ATF_INTRA_VAR_THD30_MASK   0x00000FFFu
#define VENC_580_RDO_ATF_INTRA_VAR_THD31_SHIFT  16u
#define VENC_580_RDO_ATF_INTRA_VAR_THD31_MASK   0x00000FFFu

#define VENC_580_REG_RDO_ATF_INTRA_WGT0     0x20E4u
#define VENC_580_RDO_ATF_INTRA_WGT00_SHIFT  0u
#define VENC_580_RDO_ATF_INTRA_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_ATF_INTRA_WGT01_SHIFT  8u
#define VENC_580_RDO_ATF_INTRA_WGT01_MASK   0x000000FFu
#define VENC_580_RDO_ATF_INTRA_WGT02_SHIFT  16u
#define VENC_580_RDO_ATF_INTRA_WGT02_MASK   0x000000FFu

#define VENC_580_REG_RDO_ATF_INTRA_WGT1     0x20E8u
#define VENC_580_RDO_ATF_INTRA_WGT10_SHIFT  0u
#define VENC_580_RDO_ATF_INTRA_WGT10_MASK   0x000000FFu
#define VENC_580_RDO_ATF_INTRA_WGT11_SHIFT  8u
#define VENC_580_RDO_ATF_INTRA_WGT11_MASK   0x000000FFu
#define VENC_580_RDO_ATF_INTRA_WGT12_SHIFT  16u
#define VENC_580_RDO_ATF_INTRA_WGT12_MASK   0x000000FFu

#define VENC_580_REG_RDO_ATF_INTRA_WGT2     0x20ECu
#define VENC_580_RDO_ATF_INTRA_WGT20_SHIFT  0u
#define VENC_580_RDO_ATF_INTRA_WGT20_MASK   0x000000FFu
#define VENC_580_RDO_ATF_INTRA_WGT21_SHIFT  8u
#define VENC_580_RDO_ATF_INTRA_WGT21_MASK   0x000000FFu
#define VENC_580_RDO_ATF_INTRA_WGT22_SHIFT  16u
#define VENC_580_RDO_ATF_INTRA_WGT22_MASK   0x000000FFu

#define VENC_580_REG_RDO_ATF_INTRA_WGT3     0x20F0u
#define VENC_580_RDO_ATF_INTRA_WGT30_SHIFT  0u
#define VENC_580_RDO_ATF_INTRA_WGT30_MASK   0x000000FFu
#define VENC_580_RDO_ATF_INTRA_WGT31_SHIFT  8u
#define VENC_580_RDO_ATF_INTRA_WGT31_MASK   0x000000FFu
#define VENC_580_RDO_ATF_INTRA_WGT32_SHIFT  16u
#define VENC_580_RDO_ATF_INTRA_WGT32_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK16_INTER_CIME_THD0    0x20F4u
#define VENC_580_RDO_BLK16_INTER_CIME_THD0_SHIFT  0u
#define VENC_580_RDO_BLK16_INTER_CIME_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_BLK16_INTER_CIME_THD1_SHIFT  16u
#define VENC_580_RDO_BLK16_INTER_CIME_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK16_INTER_CIME_THD2    0x20F8u
#define VENC_580_RDO_BLK16_INTER_CIME_THD2_SHIFT  0u
#define VENC_580_RDO_BLK16_INTER_CIME_THD2_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK16_INTER_VAR_THD0     0x20FCu
#define VENC_580_RDO_BLK16_INTER_VAR_THD00_SHIFT  0u
#define VENC_580_RDO_BLK16_INTER_VAR_THD00_MASK   0x00000FFFu
#define VENC_580_RDO_BLK16_INTER_VAR_THD01_SHIFT  16u
#define VENC_580_RDO_BLK16_INTER_VAR_THD01_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK16_INTER_VAR_THD1     0x2100u
#define VENC_580_RDO_BLK16_INTER_VAR_THD10_SHIFT  0u
#define VENC_580_RDO_BLK16_INTER_VAR_THD10_MASK   0x00000FFFu
#define VENC_580_RDO_BLK16_INTER_VAR_THD11_SHIFT  16u
#define VENC_580_RDO_BLK16_INTER_VAR_THD11_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK16_INTER_VAR_THD2     0x2104u
#define VENC_580_RDO_BLK16_INTER_VAR_THD20_SHIFT  0u
#define VENC_580_RDO_BLK16_INTER_VAR_THD20_MASK   0x00000FFFu
#define VENC_580_RDO_BLK16_INTER_VAR_THD21_SHIFT  16u
#define VENC_580_RDO_BLK16_INTER_VAR_THD21_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK16_INTER_VAR_THD3     0x2108u
#define VENC_580_RDO_BLK16_INTER_VAR_THD30_SHIFT  0u
#define VENC_580_RDO_BLK16_INTER_VAR_THD30_MASK   0x00000FFFu
#define VENC_580_RDO_BLK16_INTER_VAR_THD31_SHIFT  16u
#define VENC_580_RDO_BLK16_INTER_VAR_THD31_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK16_INTER_WGT0     0x210Cu
#define VENC_580_RDO_BLK16_INTER_WGT00_SHIFT  0u
#define VENC_580_RDO_BLK16_INTER_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_BLK16_INTER_WGT01_SHIFT  8u
#define VENC_580_RDO_BLK16_INTER_WGT01_MASK   0x000000FFu
#define VENC_580_RDO_BLK16_INTER_WGT02_SHIFT  16u
#define VENC_580_RDO_BLK16_INTER_WGT02_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK16_INTER_WGT1     0x2110u
#define VENC_580_RDO_BLK16_INTER_WGT10_SHIFT  0u
#define VENC_580_RDO_BLK16_INTER_WGT10_MASK   0x000000FFu
#define VENC_580_RDO_BLK16_INTER_WGT11_SHIFT  8u
#define VENC_580_RDO_BLK16_INTER_WGT11_MASK   0x000000FFu
#define VENC_580_RDO_BLK16_INTER_WGT12_SHIFT  16u
#define VENC_580_RDO_BLK16_INTER_WGT12_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK16_INTER_WGT2     0x2114u
#define VENC_580_RDO_BLK16_INTER_WGT20_SHIFT  0u
#define VENC_580_RDO_BLK16_INTER_WGT20_MASK   0x000000FFu
#define VENC_580_RDO_BLK16_INTER_WGT21_SHIFT  8u
#define VENC_580_RDO_BLK16_INTER_WGT21_MASK   0x000000FFu
#define VENC_580_RDO_BLK16_INTER_WGT22_SHIFT  16u
#define VENC_580_RDO_BLK16_INTER_WGT22_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK16_INTER_WGT3     0x2118u
#define VENC_580_RDO_BLK16_INTER_WGT30_SHIFT  0u
#define VENC_580_RDO_BLK16_INTER_WGT30_MASK   0x000000FFu
#define VENC_580_RDO_BLK16_INTER_WGT31_SHIFT  8u
#define VENC_580_RDO_BLK16_INTER_WGT31_MASK   0x000000FFu
#define VENC_580_RDO_BLK16_INTER_WGT32_SHIFT  16u
#define VENC_580_RDO_BLK16_INTER_WGT32_MASK   0x000000FFu

#define VENC_580_REG_RDO_ATF_SKIP_CIME_THD0    0x211Cu
#define VENC_580_RDO_ATF_SKIP_CIME_THD0_SHIFT  0u
#define VENC_580_RDO_ATF_SKIP_CIME_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_ATF_SKIP_CIME_THD1_SHIFT  16u
#define VENC_580_RDO_ATF_SKIP_CIME_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_ATF_SKIP_CIME_THD2    0x2120u
#define VENC_580_RDO_ATF_SKIP_CIME_THD2_SHIFT  0u
#define VENC_580_RDO_ATF_SKIP_CIME_THD2_MASK   0x00000FFFu
#define VENC_580_RDO_ATF_SKIP_CIME_THD3_SHIFT  16u
#define VENC_580_RDO_ATF_SKIP_CIME_THD3_MASK   0x00000FFFu

#define VENC_580_REG_RDO_ATF_SKIP_VAR_THD0     0x2124u
#define VENC_580_RDO_ATF_SKIP_VAR_THD10_SHIFT  0u
#define VENC_580_RDO_ATF_SKIP_VAR_THD10_MASK   0x00000FFFu
#define VENC_580_RDO_ATF_SKIP_VAR_THD11_SHIFT  16u
#define VENC_580_RDO_ATF_SKIP_VAR_THD11_MASK   0x00000FFFu

#define VENC_580_REG_RDO_ATF_SKIP_VAR_THD1     0x2128u
#define VENC_580_RDO_ATF_SKIP_VAR_THD20_SHIFT  0u
#define VENC_580_RDO_ATF_SKIP_VAR_THD20_MASK   0x00000FFFu
#define VENC_580_RDO_ATF_SKIP_VAR_THD21_SHIFT  16u
#define VENC_580_RDO_ATF_SKIP_VAR_THD21_MASK   0x00000FFFu

#define VENC_580_REG_RDO_ATF_SKIP_VAR_THD2     0x212Cu
#define VENC_580_RDO_ATF_SKIP_VAR_THD30_SHIFT  0u
#define VENC_580_RDO_ATF_SKIP_VAR_THD30_MASK   0x00000FFFu
#define VENC_580_RDO_ATF_SKIP_VAR_THD31_SHIFT  16u
#define VENC_580_RDO_ATF_SKIP_VAR_THD31_MASK   0x00000FFFu

#define VENC_580_REG_RDO_ATF_SKIP_VAR_THD3     0x2130u
#define VENC_580_RDO_ATF_SKIP_VAR_THD40_SHIFT  0u
#define VENC_580_RDO_ATF_SKIP_VAR_THD40_MASK   0x00000FFFu
#define VENC_580_RDO_ATF_SKIP_VAR_THD41_SHIFT  16u
#define VENC_580_RDO_ATF_SKIP_VAR_THD41_MASK   0x00000FFFu

#define VENC_580_REG_RDO_ATF_SKIP_WGT0     0x2134u
#define VENC_580_RDO_ATF_SKIP_WGT00_SHIFT  0u
#define VENC_580_RDO_ATF_SKIP_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_ATF_SKIP_WGT01_SHIFT  8u
#define VENC_580_RDO_ATF_SKIP_WGT01_MASK   0x000000FFu
#define VENC_580_RDO_ATF_SKIP_WGT02_SHIFT  16u
#define VENC_580_RDO_ATF_SKIP_WGT02_MASK   0x000000FFu
#define VENC_580_RDO_ATF_SKIP_WGT03_SHIFT  24u
#define VENC_580_RDO_ATF_SKIP_WGT03_MASK   0x000000FFu

#define VENC_580_REG_RDO_ATF_SKIP_WGT1     0x2138u
#define VENC_580_RDO_ATF_SKIP_WGT10_SHIFT  0u
#define VENC_580_RDO_ATF_SKIP_WGT10_MASK   0x000000FFu
#define VENC_580_RDO_ATF_SKIP_WGT11_SHIFT  8u
#define VENC_580_RDO_ATF_SKIP_WGT11_MASK   0x000000FFu
#define VENC_580_RDO_ATF_SKIP_WGT12_SHIFT  16u
#define VENC_580_RDO_ATF_SKIP_WGT12_MASK   0x000000FFu

#define VENC_580_REG_RDO_ATF_SKIP_WGT2     0x213Cu
#define VENC_580_RDO_ATF_SKIP_WGT20_SHIFT  0u
#define VENC_580_RDO_ATF_SKIP_WGT20_MASK   0x000000FFu
#define VENC_580_RDO_ATF_SKIP_WGT21_SHIFT  8u
#define VENC_580_RDO_ATF_SKIP_WGT21_MASK   0x000000FFu
#define VENC_580_RDO_ATF_SKIP_WGT22_SHIFT  16u
#define VENC_580_RDO_ATF_SKIP_WGT22_MASK   0x000000FFu

#define VENC_580_REG_RDO_ATF_SKIP_WGT3     0x2140u
#define VENC_580_RDO_ATF_SKIP_WGT30_SHIFT  0u
#define VENC_580_RDO_ATF_SKIP_WGT30_MASK   0x000000FFu
#define VENC_580_RDO_ATF_SKIP_WGT31_SHIFT  8u
#define VENC_580_RDO_ATF_SKIP_WGT31_MASK   0x000000FFu
#define VENC_580_RDO_ATF_SKIP_WGT32_SHIFT  16u
#define VENC_580_RDO_ATF_SKIP_WGT32_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK8_INTRA_CIME_THD0    0x2144u
#define VENC_580_RDO_BLK8_INTRA_CIME_THD0_SHIFT  0u
#define VENC_580_RDO_BLK8_INTRA_CIME_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_INTRA_CIME_THD1_SHIFT  16u
#define VENC_580_RDO_BLK8_INTRA_CIME_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_INTRA_CIME_THD2    0x2148u
#define VENC_580_RDO_BLK8_INTRA_CIME_THD2_SHIFT  0u
#define VENC_580_RDO_BLK8_INTRA_CIME_THD2_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_INTRA_VAR_THD0     0x214Cu
#define VENC_580_RDO_BLK8_INTRA_VAR_THD00_SHIFT  0u
#define VENC_580_RDO_BLK8_INTRA_VAR_THD00_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_INTRA_VAR_THD01_SHIFT  16u
#define VENC_580_RDO_BLK8_INTRA_VAR_THD01_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_INTRA_VAR_THD1     0x2150u
#define VENC_580_RDO_BLK8_INTRA_VAR_THD10_SHIFT  0u
#define VENC_580_RDO_BLK8_INTRA_VAR_THD10_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_INTRA_VAR_THD11_SHIFT  16u
#define VENC_580_RDO_BLK8_INTRA_VAR_THD11_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_INTRA_VAR_THD2     0x2154u
#define VENC_580_RDO_BLK8_INTRA_VAR_THD20_SHIFT  0u
#define VENC_580_RDO_BLK8_INTRA_VAR_THD20_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_INTRA_VAR_THD21_SHIFT  16u
#define VENC_580_RDO_BLK8_INTRA_VAR_THD21_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_INTRA_VAR_THD3     0x2158u
#define VENC_580_RDO_BLK8_INTRA_VAR_THD30_SHIFT  0u
#define VENC_580_RDO_BLK8_INTRA_VAR_THD30_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_INTRA_VAR_THD31_SHIFT  16u
#define VENC_580_RDO_BLK8_INTRA_VAR_THD31_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_INTRA_WGT0     0x215Cu
#define VENC_580_RDO_BLK8_INTRA_WGT00_SHIFT  0u
#define VENC_580_RDO_BLK8_INTRA_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTRA_WGT01_SHIFT  8u
#define VENC_580_RDO_BLK8_INTRA_WGT01_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTRA_WGT02_SHIFT  16u
#define VENC_580_RDO_BLK8_INTRA_WGT02_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK8_INTRA_WGT1     0x2160u
#define VENC_580_RDO_BLK8_INTRA_WGT10_SHIFT  0u
#define VENC_580_RDO_BLK8_INTRA_WGT10_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTRA_WGT11_SHIFT  8u
#define VENC_580_RDO_BLK8_INTRA_WGT11_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTRA_WGT12_SHIFT  16u
#define VENC_580_RDO_BLK8_INTRA_WGT12_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK8_INTRA_WGT2     0x2164u
#define VENC_580_RDO_BLK8_INTRA_WGT20_SHIFT  0u
#define VENC_580_RDO_BLK8_INTRA_WGT20_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTRA_WGT21_SHIFT  8u
#define VENC_580_RDO_BLK8_INTRA_WGT21_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTRA_WGT22_SHIFT  16u
#define VENC_580_RDO_BLK8_INTRA_WGT22_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK8_INTRA_WGT3     0x2168u
#define VENC_580_RDO_BLK8_INTRA_WGT30_SHIFT  0u
#define VENC_580_RDO_BLK8_INTRA_WGT30_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTRA_WGT31_SHIFT  8u
#define VENC_580_RDO_BLK8_INTRA_WGT31_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTRA_WGT32_SHIFT  16u
#define VENC_580_RDO_BLK8_INTRA_WGT32_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK8_INTER_CIME_THD0    0x216Cu
#define VENC_580_RDO_BLK8_INTER_CIME_THD0_SHIFT  0u
#define VENC_580_RDO_BLK8_INTER_CIME_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_INTER_CIME_THD1_SHIFT  16u
#define VENC_580_RDO_BLK8_INTER_CIME_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_INTER_CIME_THD2    0x2170u
#define VENC_580_RDO_BLK8_INTER_CIME_THD2_SHIFT  0u
#define VENC_580_RDO_BLK8_INTER_CIME_THD2_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_INTER_VAR_THD0     0x2174u
#define VENC_580_RDO_BLK8_INTER_VAR_THD00_SHIFT  0u
#define VENC_580_RDO_BLK8_INTER_VAR_THD00_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_INTER_VAR_THD01_SHIFT  16u
#define VENC_580_RDO_BLK8_INTER_VAR_THD01_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_INTER_VAR_THD1     0x2178u
#define VENC_580_RDO_BLK8_INTER_VAR_THD10_SHIFT  0u
#define VENC_580_RDO_BLK8_INTER_VAR_THD10_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_INTER_VAR_THD11_SHIFT  16u
#define VENC_580_RDO_BLK8_INTER_VAR_THD11_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_INTER_VAR_THD2     0x217Cu
#define VENC_580_RDO_BLK8_INTER_VAR_THD20_SHIFT  0u
#define VENC_580_RDO_BLK8_INTER_VAR_THD20_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_INTER_VAR_THD21_SHIFT  16u
#define VENC_580_RDO_BLK8_INTER_VAR_THD21_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_INTER_VAR_THD3     0x2180u
#define VENC_580_RDO_BLK8_INTER_VAR_THD30_SHIFT  0u
#define VENC_580_RDO_BLK8_INTER_VAR_THD30_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_INTER_VAR_THD31_SHIFT  16u
#define VENC_580_RDO_BLK8_INTER_VAR_THD31_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_INTER_WGT0     0x2184u
#define VENC_580_RDO_BLK8_INTER_WGT00_SHIFT  0u
#define VENC_580_RDO_BLK8_INTER_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTER_WGT01_SHIFT  8u
#define VENC_580_RDO_BLK8_INTER_WGT01_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTER_WGT02_SHIFT  16u
#define VENC_580_RDO_BLK8_INTER_WGT02_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK8_INTER_WGT1     0x2188u
#define VENC_580_RDO_BLK8_INTER_WGT10_SHIFT  0u
#define VENC_580_RDO_BLK8_INTER_WGT10_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTER_WGT11_SHIFT  8u
#define VENC_580_RDO_BLK8_INTER_WGT11_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTER_WGT12_SHIFT  16u
#define VENC_580_RDO_BLK8_INTER_WGT12_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK8_INTER_WGT2     0x218Cu
#define VENC_580_RDO_BLK8_INTER_WGT20_SHIFT  0u
#define VENC_580_RDO_BLK8_INTER_WGT20_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTER_WGT21_SHIFT  8u
#define VENC_580_RDO_BLK8_INTER_WGT21_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTER_WGT22_SHIFT  16u
#define VENC_580_RDO_BLK8_INTER_WGT22_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK8_INTER_WGT3     0x2190u
#define VENC_580_RDO_BLK8_INTER_WGT30_SHIFT  0u
#define VENC_580_RDO_BLK8_INTER_WGT30_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTER_WGT31_SHIFT  8u
#define VENC_580_RDO_BLK8_INTER_WGT31_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_INTER_WGT32_SHIFT  16u
#define VENC_580_RDO_BLK8_INTER_WGT32_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK8_SKIP_CIME_THD0    0x2194u
#define VENC_580_RDO_BLK8_SKIP_CIME_THD0_SHIFT  0u
#define VENC_580_RDO_BLK8_SKIP_CIME_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_SKIP_CIME_THD1_SHIFT  16u
#define VENC_580_RDO_BLK8_SKIP_CIME_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_SKIP_CIME_THD2    0x2198u
#define VENC_580_RDO_BLK8_SKIP_CIME_THD2_SHIFT  0u
#define VENC_580_RDO_BLK8_SKIP_CIME_THD2_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_SKIP_CIME_THD3_SHIFT  16u
#define VENC_580_RDO_BLK8_SKIP_CIME_THD3_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_SKIP_VAR_THD0     0x219Cu
#define VENC_580_RDO_BLK8_SKIP_VAR_THD10_SHIFT  0u
#define VENC_580_RDO_BLK8_SKIP_VAR_THD10_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_SKIP_VAR_THD11_SHIFT  16u
#define VENC_580_RDO_BLK8_SKIP_VAR_THD11_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_SKIP_VAR_THD1     0x21A0u
#define VENC_580_RDO_BLK8_SKIP_VAR_THD20_SHIFT  0u
#define VENC_580_RDO_BLK8_SKIP_VAR_THD20_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_SKIP_VAR_THD21_SHIFT  16u
#define VENC_580_RDO_BLK8_SKIP_VAR_THD21_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_SKIP_VAR_THD2     0x21A4u
#define VENC_580_RDO_BLK8_SKIP_VAR_THD30_SHIFT  0u
#define VENC_580_RDO_BLK8_SKIP_VAR_THD30_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_SKIP_VAR_THD31_SHIFT  16u
#define VENC_580_RDO_BLK8_SKIP_VAR_THD31_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_SKIP_VAR_THD3     0x21A8u
#define VENC_580_RDO_BLK8_SKIP_VAR_THD40_SHIFT  0u
#define VENC_580_RDO_BLK8_SKIP_VAR_THD40_MASK   0x00000FFFu
#define VENC_580_RDO_BLK8_SKIP_VAR_THD41_SHIFT  16u
#define VENC_580_RDO_BLK8_SKIP_VAR_THD41_MASK   0x00000FFFu

#define VENC_580_REG_RDO_BLK8_SKIP_WGT0     0x21ACu
#define VENC_580_RDO_BLK8_SKIP_WGT00_SHIFT  0u
#define VENC_580_RDO_BLK8_SKIP_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_SKIP_WGT01_SHIFT  8u
#define VENC_580_RDO_BLK8_SKIP_WGT01_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_SKIP_WGT02_SHIFT  16u
#define VENC_580_RDO_BLK8_SKIP_WGT02_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_SKIP_WGT03_SHIFT  24u
#define VENC_580_RDO_BLK8_SKIP_WGT03_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK8_SKIP_WGT1     0x21B0u
#define VENC_580_RDO_BLK8_SKIP_WGT10_SHIFT  0u
#define VENC_580_RDO_BLK8_SKIP_WGT10_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_SKIP_WGT11_SHIFT  8u
#define VENC_580_RDO_BLK8_SKIP_WGT11_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_SKIP_WGT12_SHIFT  16u
#define VENC_580_RDO_BLK8_SKIP_WGT12_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK8_SKIP_WGT2     0x21B4u
#define VENC_580_RDO_BLK8_SKIP_WGT20_SHIFT  0u
#define VENC_580_RDO_BLK8_SKIP_WGT20_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_SKIP_WGT21_SHIFT  8u
#define VENC_580_RDO_BLK8_SKIP_WGT21_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_SKIP_WGT22_SHIFT  16u
#define VENC_580_RDO_BLK8_SKIP_WGT22_MASK   0x000000FFu

#define VENC_580_REG_RDO_BLK8_SKIP_WGT3     0x21B8u
#define VENC_580_RDO_BLK8_SKIP_WGT30_SHIFT  0u
#define VENC_580_RDO_BLK8_SKIP_WGT30_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_SKIP_WGT31_SHIFT  8u
#define VENC_580_RDO_BLK8_SKIP_WGT31_MASK   0x000000FFu
#define VENC_580_RDO_BLK8_SKIP_WGT32_SHIFT  16u
#define VENC_580_RDO_BLK8_SKIP_WGT32_MASK   0x000000FFu

/*
 * 0x21BC～0x21C8：分割的七档阈值。64 块的后四档是四位与（减一的）四位；32 块的
 * 后四档是两位，各档之间隔两位保留。
 */

#define VENC_580_REG_RDO_SPLIT_BLK64_THD0    0x21BCu
#define VENC_580_RDO_SPLIT_BLK64_THD0_SHIFT  0u
#define VENC_580_RDO_SPLIT_BLK64_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_SPLIT_BLK64_THD1_SHIFT  16u
#define VENC_580_RDO_SPLIT_BLK64_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_SPLIT_BLK64_THD2       0x21C0u
#define VENC_580_RDO_SPLIT_BLK64_THD2_SHIFT     0u
#define VENC_580_RDO_SPLIT_BLK64_THD2_MASK      0x00000FFFu
#define VENC_580_RDO_SPLIT_BLK64_THD3_SHIFT     16u
#define VENC_580_RDO_SPLIT_BLK64_THD3_MASK      0x0000000Fu
#define VENC_580_RDO_SPLIT_BLK64_THD4_SHIFT     20u
#define VENC_580_RDO_SPLIT_BLK64_THD4_MASK      0x0000000Fu
#define VENC_580_RDO_SPLIT_BLK64_THD5_M1_SHIFT  24u
#define VENC_580_RDO_SPLIT_BLK64_THD5_M1_MASK   0x0000000Fu
#define VENC_580_RDO_SPLIT_BLK64_THD6_M1_SHIFT  28u
#define VENC_580_RDO_SPLIT_BLK64_THD6_M1_MASK   0x0000000Fu

#define VENC_580_REG_RDO_SPLIT_BLK32_THD0    0x21C4u
#define VENC_580_RDO_SPLIT_BLK32_THD0_SHIFT  0u
#define VENC_580_RDO_SPLIT_BLK32_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_SPLIT_BLK32_THD1_SHIFT  16u
#define VENC_580_RDO_SPLIT_BLK32_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_SPLIT_BLK32_THD2       0x21C8u
#define VENC_580_RDO_SPLIT_BLK32_THD2_SHIFT     0u
#define VENC_580_RDO_SPLIT_BLK32_THD2_MASK      0x00000FFFu
#define VENC_580_RDO_SPLIT_BLK32_THD3_SHIFT     16u
#define VENC_580_RDO_SPLIT_BLK32_THD3_MASK      0x00000003u
#define VENC_580_RDO_SPLIT_BLK32_THD4_SHIFT     20u
#define VENC_580_RDO_SPLIT_BLK32_THD4_MASK      0x00000003u
#define VENC_580_RDO_SPLIT_BLK32_THD5_M1_SHIFT  24u
#define VENC_580_RDO_SPLIT_BLK32_THD5_M1_MASK   0x00000003u
#define VENC_580_RDO_SPLIT_BLK32_THD6_M1_SHIFT  28u
#define VENC_580_RDO_SPLIT_BLK32_THD6_M1_MASK   0x00000003u

/* 0x21CC：分割与涂抹的乘数，三个八位。 */

#define VENC_580_REG_RDO_SPLIT_MULTI          0x21CCu
#define VENC_580_RDO_SPLIT_BLK64_MULTI_SHIFT  0u
#define VENC_580_RDO_SPLIT_BLK64_MULTI_MASK   0x000000FFu
#define VENC_580_RDO_SPLIT_BLK32_MULTI_SHIFT  8u
#define VENC_580_RDO_SPLIT_BLK32_MULTI_MASK   0x000000FFu
#define VENC_580_RDO_SMEAR_BLK16_MULTI_SHIFT  16u
#define VENC_580_RDO_SMEAR_BLK16_MULTI_MASK   0x000000FFu

/* 0x21D0、0x21D4：涂抹的十六块 SAD 阈值，四档十二位。 */

#define VENC_580_REG_RDO_SMEAR_BLK16_THD0        0x21D0u
#define VENC_580_RDO_SMEAR_BLK16_SAD_THD0_SHIFT  0u
#define VENC_580_RDO_SMEAR_BLK16_SAD_THD0_MASK   0x00000FFFu
#define VENC_580_RDO_SMEAR_BLK16_SAD_THD1_SHIFT  16u
#define VENC_580_RDO_SMEAR_BLK16_SAD_THD1_MASK   0x00000FFFu

#define VENC_580_REG_RDO_SMEAR_BLK16_THD2        0x21D4u
#define VENC_580_RDO_SMEAR_BLK16_SAD_THD2_SHIFT  0u
#define VENC_580_RDO_SMEAR_BLK16_SAD_THD2_MASK   0x00000FFFu
#define VENC_580_RDO_SMEAR_BLK16_SAD_THD3_SHIFT  16u
#define VENC_580_RDO_SMEAR_BLK16_SAD_THD3_MASK   0x00000FFFu

/* 0x21D8～0x21E4：帧内预分析。32 块与 16 块各一组：两个方差阈值、一个三位
 * 的模式阈值、两个八位的权重。 */

#define VENC_580_REG_RDO_PRE_INTRA32_THD          0x21D8u
#define VENC_580_RDO_PRE_INTRA32_VAR_THD00_SHIFT  0u
#define VENC_580_RDO_PRE_INTRA32_VAR_THD00_MASK   0x00000FFFu
#define VENC_580_RDO_PRE_INTRA32_VAR_THD01_SHIFT  16u
#define VENC_580_RDO_PRE_INTRA32_VAR_THD01_MASK   0x00000FFFu
#define VENC_580_RDO_PRE_INTRA32_MODE_TH_SHIFT    29u
#define VENC_580_RDO_PRE_INTRA32_MODE_TH_MASK     0x00000007u

#define VENC_580_REG_RDO_PRE_INTRA32_WGT      0x21DCu
#define VENC_580_RDO_PRE_INTRA32_WGT00_SHIFT  0u
#define VENC_580_RDO_PRE_INTRA32_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_PRE_INTRA32_WGT01_SHIFT  16u
#define VENC_580_RDO_PRE_INTRA32_WGT01_MASK   0x000000FFu

#define VENC_580_REG_RDO_PRE_INTRA16_THD          0x21E0u
#define VENC_580_RDO_PRE_INTRA16_VAR_THD00_SHIFT  0u
#define VENC_580_RDO_PRE_INTRA16_VAR_THD00_MASK   0x00000FFFu
#define VENC_580_RDO_PRE_INTRA16_VAR_THD01_SHIFT  16u
#define VENC_580_RDO_PRE_INTRA16_VAR_THD01_MASK   0x00000FFFu
#define VENC_580_RDO_PRE_INTRA16_MODE_TH_SHIFT    29u
#define VENC_580_RDO_PRE_INTRA16_MODE_TH_MASK     0x00000007u

#define VENC_580_REG_RDO_PRE_INTRA16_WGT      0x21E4u
#define VENC_580_RDO_PRE_INTRA16_WGT00_SHIFT  0u
#define VENC_580_RDO_PRE_INTRA16_WGT00_MASK   0x000000FFu
#define VENC_580_RDO_PRE_INTRA16_WGT01_SHIFT  16u
#define VENC_580_RDO_PRE_INTRA16_WGT01_MASK   0x000000FFu

/*
 * 缩放段（0x2200～0x2C98）：六个 8x8 缩放列表、16x16 与 32x32 的正反量化表、直
 * 流量化值与时钟选择。这一段是整表写入：每个偏移都写，取值来自数值表。
 */

/*
 * 0x2200～0x24FC：帧内与帧间的三个分量各一个 8x8 缩放列表，每个列表六十四个
 * 系数，每寄存器两个十六位的系数，低位在前。各列表的起点相隔 0x80 字节，末寄
 * 存器是起点加 0x7C。
 */
#define VENC_580_REG_SCL_INTRA8_Y        0x2200u
#define VENC_580_REG_SCL_INTRA8_U        0x2280u
#define VENC_580_REG_SCL_INTRA8_V        0x2300u
#define VENC_580_REG_SCL_INTER8_Y        0x2380u
#define VENC_580_REG_SCL_INTER8_U        0x2400u
#define VENC_580_REG_SCL_INTER8_V        0x2480u
#define VENC_580_SCL_COEF_LOW_SHIFT      0u
#define VENC_580_SCL_COEF_LOW_MASK       0x0000FFFFu
#define VENC_580_SCL_COEF_HIGH_SHIFT     16u
#define VENC_580_SCL_COEF_HIGH_MASK      0x0000FFFFu

/*
 * 0x2500～0x2C7C：16x16 与 32x32 的正反量化表，四百八十个字，从 0x2500 每 4 字
 * 节一个。厂商不拆位域，整寄存器宽。
 */
#define VENC_580_REG_SCL_QI              0x2500u
#define VENC_580_SCL_QI_SHIFT            0u
#define VENC_580_SCL_QI_MASK             0xFFFFFFFFu

/*
 * 0x2C80～0x2C8C：四个直流量化值，依次是 16x16 的亮度、16x16 的色度 U、16x16
 * 的色度 V 与 32x32 的色度 V。0x2C90、0x2C94 是两个反向的直流值。都以整寄存器
 * 写，厂商不拆位域。
 */
#define VENC_580_REG_SCL_DC_Y16          0x2C80u
#define VENC_580_REG_SCL_DC_U16          0x2C84u
#define VENC_580_REG_SCL_DC_V16          0x2C88u
#define VENC_580_REG_SCL_DC_V32          0x2C8Cu
#define VENC_580_SCL_DC_SHIFT            0u
#define VENC_580_SCL_DC_MASK             0xFFFFFFFFu

#define VENC_580_REG_SCL_IDC_0           0x2C90u
#define VENC_580_REG_SCL_IDC_1           0x2C94u
#define VENC_580_SCL_IDC_SHIFT           0u
#define VENC_580_SCL_IDC_MASK            0xFFFFFFFFu

/* 0x2C98：缩放表的时钟选择，整寄存器宽；厂商未写取值，本库写 0。 */
#define VENC_580_REG_SCL_CLK_SEL         0x2C98u
#define VENC_580_SCL_CLK_SEL_SHIFT       0u
#define VENC_580_SCL_CLK_SEL_MASK        0xFFFFFFFFu

/*
 * OSD 段（0x3000～0x347C）：反色、八个区域的位置与地址、256 色调色板。字段照厂
 * 商的结构写全；本库不叠加 OSD，反色与区域的使能、位置、地址都写 0。
 */

/* 0x3000：反色的使能与表达式开关，亮度与色度各八位，每一位管一个区域。 */
#define VENC_580_REG_OSD_INV_CFG         0x3000u
#define VENC_580_OSD_INV_LUMA_EN_SHIFT   0u
#define VENC_580_OSD_INV_LUMA_EN_MASK    0x000000FFu
#define VENC_580_OSD_INV_CHROMA_EN_SHIFT 8u
#define VENC_580_OSD_INV_CHROMA_EN_MASK  0x000000FFu
#define VENC_580_OSD_INV_LUMA_EXPR_SHIFT 16u
#define VENC_580_OSD_INV_LUMA_EXPR_MASK  0x000000FFu
#define VENC_580_OSD_INV_CHROMA_EXPR_SHIFT 24u
#define VENC_580_OSD_INV_CHROMA_EXPR_MASK 0x000000FFu

/* 0x3004：八个区域的反色阈值，每个四位。 */
#define VENC_580_REG_OSD_INV_THD         0x3004u
#define VENC_580_OSD_INV_THD0_SHIFT      0u
#define VENC_580_OSD_INV_THD0_MASK       0x0000000Fu
#define VENC_580_OSD_INV_THD1_SHIFT      4u
#define VENC_580_OSD_INV_THD1_MASK       0x0000000Fu
#define VENC_580_OSD_INV_THD2_SHIFT      8u
#define VENC_580_OSD_INV_THD2_MASK       0x0000000Fu
#define VENC_580_OSD_INV_THD3_SHIFT      12u
#define VENC_580_OSD_INV_THD3_MASK       0x0000000Fu
#define VENC_580_OSD_INV_THD4_SHIFT      16u
#define VENC_580_OSD_INV_THD4_MASK       0x0000000Fu
#define VENC_580_OSD_INV_THD5_SHIFT      20u
#define VENC_580_OSD_INV_THD5_MASK       0x0000000Fu
#define VENC_580_OSD_INV_THD6_SHIFT      24u
#define VENC_580_OSD_INV_THD6_MASK       0x0000000Fu
#define VENC_580_OSD_INV_THD7_SHIFT      28u
#define VENC_580_OSD_INV_THD7_MASK       0x0000000Fu

/*
 * 0x3008：八个区域的使能、反色表达式的类型（按位与或按位或）、调色板的时钟域
 * 与类型。
 */
#define VENC_580_REG_OSD_CFG             0x3008u
#define VENC_580_OSD_REGION_EN_SHIFT     0u
#define VENC_580_OSD_REGION_EN_MASK      0x000000FFu
#define VENC_580_OSD_INV_TYPE_SHIFT      8u
#define VENC_580_OSD_INV_TYPE_MASK       0x000000FFu
#define VENC_580_OSD_PALETTE_CLK_SHIFT   16u
#define VENC_580_OSD_PALETTE_CLK_MASK    0x00000001u
#define VENC_580_OSD_PALETTE_TYPE_SHIFT  17u
#define VENC_580_OSD_PALETTE_TYPE_MASK   0x00000001u

/*
 * 0x3010～0x304C：八个区域的左上与右下坐标，各十位，单位是十六像素。每个区域
 * 两个寄存器：先左上（0x3010 + 8 × 区域号），再右下（0x3014 + 8 × 区域号）。
 */
#define VENC_580_REG_OSD_LEFT0           0x3010u
#define VENC_580_REG_OSD_LEFT1           0x3018u
#define VENC_580_REG_OSD_LEFT2           0x3020u
#define VENC_580_REG_OSD_LEFT3           0x3028u
#define VENC_580_REG_OSD_LEFT4           0x3030u
#define VENC_580_REG_OSD_LEFT5           0x3038u
#define VENC_580_REG_OSD_LEFT6           0x3040u
#define VENC_580_REG_OSD_LEFT7           0x3048u
#define VENC_580_REG_OSD_RIGHT0          0x3014u
#define VENC_580_REG_OSD_RIGHT1          0x301Cu
#define VENC_580_REG_OSD_RIGHT2          0x3024u
#define VENC_580_REG_OSD_RIGHT3          0x302Cu
#define VENC_580_REG_OSD_RIGHT4          0x3034u
#define VENC_580_REG_OSD_RIGHT5          0x303Cu
#define VENC_580_REG_OSD_RIGHT6          0x3044u
#define VENC_580_REG_OSD_RIGHT7          0x304Cu
#define VENC_580_OSD_LEFT_X_SHIFT        0u
#define VENC_580_OSD_LEFT_X_MASK         0x000003FFu
#define VENC_580_OSD_LEFT_Y_SHIFT        16u
#define VENC_580_OSD_LEFT_Y_MASK         0x000003FFu
#define VENC_580_OSD_RIGHT_X_SHIFT       0u
#define VENC_580_OSD_RIGHT_X_MASK        0x000003FFu
#define VENC_580_OSD_RIGHT_Y_SHIFT       16u
#define VENC_580_OSD_RIGHT_Y_MASK        0x000003FFu

/*
 * 0x3050～0x306C：八个区域的地址，16 字节对齐。地址表里含这八个偏移；不用时
 * 按普通值 0 写，不带地址标志。
 */
#define VENC_580_REG_ADDR_OSD0           0x3050u
#define VENC_580_REG_ADDR_OSD1           0x3054u
#define VENC_580_REG_ADDR_OSD2           0x3058u
#define VENC_580_REG_ADDR_OSD3           0x305Cu
#define VENC_580_REG_ADDR_OSD4           0x3060u
#define VENC_580_REG_ADDR_OSD5           0x3064u
#define VENC_580_REG_ADDR_OSD6           0x3068u
#define VENC_580_REG_ADDR_OSD7           0x306Cu
#define VENC_580_OSD_ADDR_SHIFT          0u
#define VENC_580_OSD_ADDR_MASK           0xFFFFFFFFu

/*
 * 0x3080～0x347C：256 色调色板，每项一个寄存器（0x3080 + 4 × 序号），每项四个
 * 八位的分量。
 */
#define VENC_580_REG_OSD_PALETTE         0x3080u
#define VENC_580_OSD_PALETTE_V_SHIFT     0u
#define VENC_580_OSD_PALETTE_V_MASK      0x000000FFu
#define VENC_580_OSD_PALETTE_U_SHIFT     8u
#define VENC_580_OSD_PALETTE_U_MASK      0x000000FFu
#define VENC_580_OSD_PALETTE_Y_SHIFT     16u
#define VENC_580_OSD_PALETTE_Y_MASK      0x000000FFu
#define VENC_580_OSD_PALETTE_ALPHA_SHIFT 24u
#define VENC_580_OSD_PALETTE_ALPHA_MASK  0x000000FFu

/*
 * 状态段（0x4000～0x4034）：只读。作业完成后按栅栏号取回，用来算本帧长度、
 * 平均 QP 与判断有没有溢出。
 */

/* 0x4000：本帧写出的码流字节数，整寄存器宽。 */
#define VENC_580_REG_ST_LEN             0x4000u
#define VENC_580_ST_LEN_BYTES_SHIFT     0u
#define VENC_580_ST_LEN_BYTES_MASK      0xFFFFFFFFu

/* 0x4004：长度的高 8 位（超过 4 GiB 才用）与 SSE 的低 16 位。 */
#define VENC_580_REG_ST_LEN_SSE         0x4004u
#define VENC_580_ST_LEN_SSE_LEN_HIGH_SHIFT 0u
#define VENC_580_ST_LEN_SSE_LEN_HIGH_MASK 0x000000FFu
#define VENC_580_ST_LEN_SSE_SSE_LOW_SHIFT 16u
#define VENC_580_ST_LEN_SSE_SSE_LOW_MASK 0x0000FFFFu

/* 0x4008：SSE 的高 32 位。 */
#define VENC_580_REG_ST_SSE             0x4008u
#define VENC_580_ST_SSE_HIGH_SHIFT      0u
#define VENC_580_ST_SSE_HIGH_MASK       0xFFFFFFFFu

/* 0x400C：本帧各块的 QP 之和，除以块数得平均 QP。 */
#define VENC_580_REG_ST_QP              0x400Cu
#define VENC_580_ST_QP_SUM_SHIFT        0u
#define VENC_580_ST_QP_SUM_MASK         0xFFFFFFFFu

/* 0x4020：编码状态。低两位是编码的四个阶段，bit2 是清除的进行位。 */
#define VENC_580_REG_ST_STATE           0x4020u
#define VENC_580_ST_STATE_ENCODING_SHIFT 0u
#define VENC_580_ST_STATE_ENCODING_MASK 0x00000003u
#define VENC_580_ST_STATE_CLEARING_SHIFT 2u
#define VENC_580_ST_STATE_CLEARING_MASK 0x00000001u

/* 0x402C：码流写指针。bit0 是溢出，30:3 是写到的地址。 */
#define VENC_580_REG_ST_STREAM          0x402Cu
#define VENC_580_ST_STREAM_OVERFLOW_SHIFT 0u
#define VENC_580_ST_STREAM_OVERFLOW_MASK 0x00000001u
#define VENC_580_ST_STREAM_ADDRESS_SHIFT 3u
#define VENC_580_ST_STREAM_ADDRESS_MASK 0x0FFFFFFFu

/* 0x4030：总线状态。空闲、写溢出、写错、读错的计数各占一段。 */
#define VENC_580_REG_ST_BUS             0x4030u
#define VENC_580_ST_BUS_IDLE_SHIFT      0u
#define VENC_580_ST_BUS_IDLE_MASK       0x000000FFu
#define VENC_580_ST_BUS_WRITE_OVFL_SHIFT 8u
#define VENC_580_ST_BUS_WRITE_OVFL_MASK 0x000000FFu
#define VENC_580_ST_BUS_WRITE_ERR_SHIFT 16u
#define VENC_580_ST_BUS_WRITE_ERR_MASK  0x000000FFu
#define VENC_580_ST_BUS_READ_ERR_SHIFT  24u
#define VENC_580_ST_BUS_READ_ERR_MASK   0x0000007Fu

/* 0x4034：本帧的片数，六位。 */
#define VENC_580_REG_ST_SLICES          0x4034u
#define VENC_580_ST_SLICES_COUNT_SHIFT  0u
#define VENC_580_ST_SLICES_COUNT_MASK   0x0000003Fu

/*
 * HEVC 下的 0x03B4 与 0x03B8。偏移与 H.264 的 VENC_580_REG_SPS、VENC_580_REG_PPS
 * 相同，字段的划分不同，按 0x300 的语法号（enc_stnd：0 是 H.264，1 是 HEVC）选用
 * 其中一组。位与宽度照厂商的 HEVC 寄存器结构（hal_h265e_vepu580_reg.h 的
 * reg0237_synt_sps、reg0238_synt_pps）逐个核对，取值的来源照厂商驱动的
 * vepu580_h265_set_slice_regs。两段的保留位（0x3B4 的 bit 21～31、0x3B8 的
 * bit 22～31）不写。
 */

/* 0x03B4（HEVC）：SPS 的七个字段。SAO、短期参考集个数、长期参考存在、SPS 里的长期
 * 参考个数、时域运动矢量预测、POC 低位位宽减 4、强帧内平滑。 */
#define VENC_580_H265_REG_SPS           0x03B4u
#define VENC_580_H265_SPS_SAO_EN_SHIFT  0u
#define VENC_580_H265_SPS_SAO_EN_MASK   0x00000001u
#define VENC_580_H265_SPS_NUM_ST_REF_PIC_SHIFT 1u
#define VENC_580_H265_SPS_NUM_ST_REF_PIC_MASK 0x0000007Fu
#define VENC_580_H265_SPS_LT_REF_PIC_PRESENT_SHIFT 8u
#define VENC_580_H265_SPS_LT_REF_PIC_PRESENT_MASK 0x00000001u
#define VENC_580_H265_SPS_NUM_LT_REF_PIC_SHIFT 9u
#define VENC_580_H265_SPS_NUM_LT_REF_PIC_MASK 0x0000003Fu
#define VENC_580_H265_SPS_TMVP_EN_SHIFT 15u
#define VENC_580_H265_SPS_TMVP_EN_MASK  0x00000001u
#define VENC_580_H265_SPS_LOG2_MAX_POC_LSB_MINUS4_SHIFT 16u
#define VENC_580_H265_SPS_LOG2_MAX_POC_LSB_MINUS4_MASK 0x0000000Fu
#define VENC_580_H265_SPS_STRONG_INTRA_SMOOTHING_SHIFT 20u
#define VENC_580_H265_SPS_STRONG_INTRA_SMOOTHING_MASK 0x00000001u

/* 0x03B8（HEVC）：PPS 的十四个字段。依赖片段、输出标志存在、片头额外位数、符号位
 * 隐藏、CABAC 初始化存在、起始 QP（加 26 之后的值）、CU 级 QP、片级色度 QP 偏移
 * 存在、跨片环路滤波、去块覆盖、参考表修改存在、片头扩展存在、CU 级 QP 深度、
 * 跨 tile 环路滤波。 */
#define VENC_580_H265_REG_PPS           0x03B8u
#define VENC_580_H265_PPS_DEPENDENT_SLICE_EN_SHIFT 0u
#define VENC_580_H265_PPS_DEPENDENT_SLICE_EN_MASK 0x00000001u
#define VENC_580_H265_PPS_OUTPUT_FLAG_PRESENT_SHIFT 1u
#define VENC_580_H265_PPS_OUTPUT_FLAG_PRESENT_MASK 0x00000001u
#define VENC_580_H265_PPS_NUM_EXTRA_SLICE_HDR_BITS_SHIFT 2u
#define VENC_580_H265_PPS_NUM_EXTRA_SLICE_HDR_BITS_MASK 0x00000007u
#define VENC_580_H265_PPS_SIGN_DATA_HIDING_SHIFT 5u
#define VENC_580_H265_PPS_SIGN_DATA_HIDING_MASK 0x00000001u
#define VENC_580_H265_PPS_CABAC_INIT_PRESENT_SHIFT 6u
#define VENC_580_H265_PPS_CABAC_INIT_PRESENT_MASK 0x00000001u
#define VENC_580_H265_PPS_INIT_QP_SHIFT 7u
#define VENC_580_H265_PPS_INIT_QP_MASK  0x0000003Fu
#define VENC_580_H265_PPS_CU_QP_DELTA_EN_SHIFT 13u
#define VENC_580_H265_PPS_CU_QP_DELTA_EN_MASK 0x00000001u
#define VENC_580_H265_PPS_SLICE_CHROMA_QP_OFFSETS_SHIFT 14u
#define VENC_580_H265_PPS_SLICE_CHROMA_QP_OFFSETS_MASK 0x00000001u
#define VENC_580_H265_PPS_LF_ACROSS_SLICES_SHIFT 15u
#define VENC_580_H265_PPS_LF_ACROSS_SLICES_MASK 0x00000001u
#define VENC_580_H265_PPS_DEBLOCK_OVERRIDE_EN_SHIFT 16u
#define VENC_580_H265_PPS_DEBLOCK_OVERRIDE_EN_MASK 0x00000001u
#define VENC_580_H265_PPS_LISTS_MOD_PRESENT_SHIFT 17u
#define VENC_580_H265_PPS_LISTS_MOD_PRESENT_MASK 0x00000001u
#define VENC_580_H265_PPS_SLICE_HDR_EXT_PRESENT_SHIFT 18u
#define VENC_580_H265_PPS_SLICE_HDR_EXT_PRESENT_MASK 0x00000001u
#define VENC_580_H265_PPS_CU_QP_DELTA_DEPTH_SHIFT 19u
#define VENC_580_H265_PPS_CU_QP_DELTA_DEPTH_MASK 0x00000003u
#define VENC_580_H265_PPS_LF_ACROSS_TILES_SHIFT 21u
#define VENC_580_H265_PPS_LF_ACROSS_TILES_MASK 0x00000001u

/*
 * HEVC 调优段的寄存器：偏移与字段是 HEVC 特有的划分（H.264 的对应段不同或保留）。
 * 与 H.264 通用、字段划分也相同的寄存器不在这里重抄：码率段与 KLUT 的
 * VENC_580_REG_RC_*（0x1040～0x10E0，两种格式共用厂商的 Vepu580RcKlut）与参数段
 * 运动搜索 SQI 的 VENC_580_REG_PARAM_MEI_*、ME_SAD_*、RIME_MULTI（0x1760～0x177C，
 * 共用 Vepu580WgtCommon），HEVC 写表沿用那批宏。位与宽度照厂商的 HEVC 寄存器结构
 * （hal_h265e_vepu580_reg.h）逐个核对。
 */

/* 参数段：32 与 16 变换块的帧内代价阈值（两档一组，12 位），0x1710～0x1718 保留。 */
#define VENC_580_H265_REG_LVL32_CST_THD      0x1700u
#define VENC_580_H265_LVL32_CST_THD0_SHIFT   0u
#define VENC_580_H265_LVL32_CST_THD0_MASK    0x00000FFFu
#define VENC_580_H265_LVL32_CST_THD1_SHIFT   16u
#define VENC_580_H265_LVL32_CST_THD1_MASK    0x00000FFFu
#define VENC_580_H265_REG_LVL32_CST_THD1     0x1704u
#define VENC_580_H265_LVL32_CST_THD2_SHIFT   0u
#define VENC_580_H265_LVL32_CST_THD2_MASK    0x00000FFFu
#define VENC_580_H265_LVL32_CST_THD3_SHIFT   16u
#define VENC_580_H265_LVL32_CST_THD3_MASK    0x00000FFFu
#define VENC_580_H265_REG_LVL16_CST_THD      0x1708u
#define VENC_580_H265_LVL16_CST_THD0_SHIFT   0u
#define VENC_580_H265_LVL16_CST_THD0_MASK    0x00000FFFu
#define VENC_580_H265_LVL16_CST_THD1_SHIFT   16u
#define VENC_580_H265_LVL16_CST_THD1_MASK    0x00000FFFu
#define VENC_580_H265_REG_LVL16_CST_THD1     0x170Cu
#define VENC_580_H265_LVL16_CST_THD2_SHIFT   0u
#define VENC_580_H265_LVL16_CST_THD2_MASK    0x00000FFFu
#define VENC_580_H265_LVL16_CST_THD3_SHIFT   16u
#define VENC_580_H265_LVL16_CST_THD3_MASK    0x00000FFFu

/* 参数段：帧内代价的权重（32 与 16 变换块两级各两字）。一行八个八位的值分写在两字
 * 里：第一字装前四个、第二字装后四个，末一个（WGT7，第二字的第四字节）是这一行的
 * 第 8 个值，厂商结构称这个字节为 reserved2。0x172C 保留。 */
#define VENC_580_H265_REG_LVL32_CST_WGT      0x171Cu
#define VENC_580_H265_LVL32_CST_WGT0_SHIFT   0u
#define VENC_580_H265_LVL32_CST_WGT0_MASK    0x000000FFu
#define VENC_580_H265_LVL32_CST_WGT1_SHIFT   8u
#define VENC_580_H265_LVL32_CST_WGT1_MASK    0x000000FFu
#define VENC_580_H265_LVL32_CST_WGT2_SHIFT   16u
#define VENC_580_H265_LVL32_CST_WGT2_MASK    0x000000FFu
#define VENC_580_H265_LVL32_CST_WGT3_SHIFT   24u
#define VENC_580_H265_LVL32_CST_WGT3_MASK    0x000000FFu
#define VENC_580_H265_REG_LVL32_CST_WGT1     0x1720u
#define VENC_580_H265_LVL32_CST_WGT4_SHIFT   0u
#define VENC_580_H265_LVL32_CST_WGT4_MASK    0x000000FFu
#define VENC_580_H265_LVL32_CST_WGT5_SHIFT   8u
#define VENC_580_H265_LVL32_CST_WGT5_MASK    0x000000FFu
#define VENC_580_H265_LVL32_CST_WGT6_SHIFT   16u
#define VENC_580_H265_LVL32_CST_WGT6_MASK    0x000000FFu
#define VENC_580_H265_LVL32_CST_WGT7_SHIFT   24u
#define VENC_580_H265_LVL32_CST_WGT7_MASK    0x000000FFu
#define VENC_580_H265_REG_LVL16_CST_WGT      0x1724u
#define VENC_580_H265_LVL16_CST_WGT0_SHIFT   0u
#define VENC_580_H265_LVL16_CST_WGT0_MASK    0x000000FFu
#define VENC_580_H265_LVL16_CST_WGT1_SHIFT   8u
#define VENC_580_H265_LVL16_CST_WGT1_MASK    0x000000FFu
#define VENC_580_H265_LVL16_CST_WGT2_SHIFT   16u
#define VENC_580_H265_LVL16_CST_WGT2_MASK    0x000000FFu
#define VENC_580_H265_LVL16_CST_WGT3_SHIFT   24u
#define VENC_580_H265_LVL16_CST_WGT3_MASK    0x000000FFu
#define VENC_580_H265_REG_LVL16_CST_WGT1     0x1728u
#define VENC_580_H265_LVL16_CST_WGT4_SHIFT   0u
#define VENC_580_H265_LVL16_CST_WGT4_MASK    0x000000FFu
#define VENC_580_H265_LVL16_CST_WGT5_SHIFT   8u
#define VENC_580_H265_LVL16_CST_WGT5_MASK    0x000000FFu
#define VENC_580_H265_LVL16_CST_WGT6_SHIFT   16u
#define VENC_580_H265_LVL16_CST_WGT6_MASK    0x000000FFu
#define VENC_580_H265_LVL16_CST_WGT7_SHIFT   24u
#define VENC_580_H265_LVL16_CST_WGT7_MASK    0x000000FFu

/* 参数段：量化偏置（I 片与 P 片各十位，0x1734～0x175C 是 H.264 的 ATR 段，HEVC
 * 保留）。 */
#define VENC_580_H265_REG_QUANT_BIAS         0x1730u
#define VENC_580_H265_QUANT_BIAS_I_SHIFT     0u
#define VENC_580_H265_QUANT_BIAS_I_MASK      0x000003FFu
#define VENC_580_H265_QUANT_BIAS_P_SHIFT     10u
#define VENC_580_H265_QUANT_BIAS_P_MASK      0x000003FFu

/* 帧内预分析的分类表（0x1B00～0x1B84，17 类各两字）：每字五个六位的模式序号，
 * 第 k 个在 6k 位。 */
#define VENC_580_H265_REG_PRE_INTRA_CLA      0x1B00u
#define VENC_580_H265_PRE_INTRA_CLA_SHIFT    0u
#define VENC_580_H265_PRE_INTRA_CLA_MASK     0x0000003Fu

/* 帧内 Sobel 的阈值与逐 QP 权重（0x1C00～0x1CD4）：16 变换块与 32 变换块各一段。
 * A、C 与 32 块的 A、C 是逐 QP 的六位权重（第一笔五个、第二笔四个），B、D 是
 * 15 位的两档值，E 是 12 位低半与 2 位高半（16 块）或 12 位低半与 9 位高半
 * （32 块）隔字排。 */
#define VENC_580_H265_REG_I16_SOBEL_T        0x1C00u
#define VENC_580_H265_I16_SOBEL_T0_SHIFT     0u
#define VENC_580_H265_I16_SOBEL_T0_MASK      0x00000FFFu
#define VENC_580_H265_I16_SOBEL_T1_SHIFT     16u
#define VENC_580_H265_I16_SOBEL_T1_MASK      0x00000FFFu
#define VENC_580_H265_REG_I16_SOBEL_A        0x1C04u
#define VENC_580_H265_SOBEL_A_SHIFT          0u
#define VENC_580_H265_SOBEL_A_MASK           0x0000003Fu
#define VENC_580_H265_REG_I16_SOBEL_A1       0x1C08u
#define VENC_580_H265_REG_I16_SOBEL_B        0x1C0Cu
#define VENC_580_H265_SOBEL_B_SHIFT          0u
#define VENC_580_H265_SOBEL_B_MASK           0x00007FFFu
#define VENC_580_H265_REG_I16_SOBEL_C        0x1C20u
#define VENC_580_H265_REG_I16_SOBEL_C1       0x1C24u
#define VENC_580_H265_REG_I16_SOBEL_D        0x1C28u
#define VENC_580_H265_REG_I16_SOBEL_E_LOW    0x1C3Cu
#define VENC_580_H265_REG_I16_SOBEL_E_HIGH   0x1C40u
#define VENC_580_H265_SOBEL_E_HIGH16_SHIFT   0u
#define VENC_580_H265_SOBEL_E_HIGH16_MASK    0x00000003u
#define VENC_580_H265_REG_I32_SOBEL_T0       0x1C84u
#define VENC_580_H265_I32_SOBEL_T2_SHIFT     0u
#define VENC_580_H265_I32_SOBEL_T2_MASK      0x00000FFFu
#define VENC_580_H265_I32_SOBEL_T3_SHIFT     16u
#define VENC_580_H265_I32_SOBEL_T3_MASK      0x00000FFFu
#define VENC_580_H265_REG_I32_SOBEL_T1       0x1C88u
#define VENC_580_H265_I32_SOBEL_T4_SHIFT     0u
#define VENC_580_H265_I32_SOBEL_T4_MASK      0x0000003Fu
#define VENC_580_H265_REG_I32_SOBEL_T2       0x1C8Cu
#define VENC_580_H265_I32_SOBEL_T5_SHIFT     0u
#define VENC_580_H265_I32_SOBEL_T5_MASK      0x00000FFFu
#define VENC_580_H265_I32_SOBEL_T6_SHIFT     16u
#define VENC_580_H265_I32_SOBEL_T6_MASK      0x00000FFFu
#define VENC_580_H265_REG_I32_SOBEL_A        0x1C90u
#define VENC_580_H265_REG_I32_SOBEL_B        0x1C94u
#define VENC_580_H265_REG_I32_SOBEL_C        0x1CA0u
#define VENC_580_H265_REG_I32_SOBEL_D        0x1CA4u
#define VENC_580_H265_REG_I32_SOBEL_E_LOW    0x1CB0u
#define VENC_580_H265_REG_I32_SOBEL_E_HIGH   0x1CB4u
#define VENC_580_H265_SOBEL_E_HIGH32_SHIFT   0u
#define VENC_580_H265_SOBEL_E_HIGH32_MASK    0x000001FFu

/* RDO 段（0x2000～0x21E4）：分割与涂抹的开关、十一块自适应判决（64/32/16/8 四档
 * 乘帧内、帧间与跳过三类）与两档帧内预分析。块的基址如下，块内十个字的字段序
 * 固定（帧内与帧间块：CIME 两档、方差四组两档、权重四组三位；跳过块：CIME 两字
 * 四档、方差同、第一笔权重四位），由 venc_h265_tune.c 的打包函数填写。 */
#define VENC_580_H265_REG_RDO_SQI_CFG        0x2000u
#define VENC_580_H265_RDO_SEGMENT_EN_SHIFT   0u
#define VENC_580_H265_RDO_SEGMENT_EN_MASK    0x00000001u
#define VENC_580_H265_RDO_SMEAR_EN_SHIFT     1u
#define VENC_580_H265_RDO_SMEAR_EN_MASK      0x00000001u
#define VENC_580_H265_REG_RDO_ATF_B64_INTER  0x2004u
#define VENC_580_H265_REG_RDO_ATF_B64_SKIP   0x202Cu
#define VENC_580_H265_REG_RDO_ATF_B32_INTRA  0x2054u
#define VENC_580_H265_REG_RDO_ATF_B32_INTER  0x207Cu
#define VENC_580_H265_REG_RDO_ATF_B32_SKIP   0x20A4u
#define VENC_580_H265_REG_RDO_ATF_B16_INTRA  0x20CCu
#define VENC_580_H265_REG_RDO_ATF_B16_INTER  0x20F4u
#define VENC_580_H265_REG_RDO_ATF_B16_SKIP   0x211Cu
#define VENC_580_H265_REG_RDO_ATF_B8_INTRA   0x2144u
#define VENC_580_H265_REG_RDO_ATF_B8_INTER   0x216Cu
#define VENC_580_H265_REG_RDO_ATF_B8_SKIP    0x2194u

/* RDO 段：64 与 32 块的切分阈值、切分与涂抹的倍率、16 块涂抹的 SAD 阈值。 */
#define VENC_580_H265_REG_RDO_SEG_B64_THD0   0x21BCu
#define VENC_580_H265_RDO_SEG_TH0_SHIFT      0u
#define VENC_580_H265_RDO_SEG_TH0_MASK       0x00000FFFu
#define VENC_580_H265_RDO_SEG_TH1_SHIFT      16u
#define VENC_580_H265_RDO_SEG_TH1_MASK       0x00000FFFu
#define VENC_580_H265_REG_RDO_SEG_B64_THD1   0x21C0u
#define VENC_580_H265_RDO_SEG_TH2_SHIFT      0u
#define VENC_580_H265_RDO_SEG_TH2_MASK       0x00000FFFu
#define VENC_580_H265_RDO_SEG_TH3_SHIFT      16u
#define VENC_580_H265_RDO_SEG_TH3_MASK       0x0000000Fu
#define VENC_580_H265_RDO_SEG_TH4_SHIFT      20u
#define VENC_580_H265_RDO_SEG_TH4_MASK       0x0000000Fu
#define VENC_580_H265_RDO_SEG_TH5_M1_SHIFT   24u
#define VENC_580_H265_RDO_SEG_TH5_M1_MASK    0x0000000Fu
#define VENC_580_H265_RDO_SEG_TH6_M1_SHIFT   28u
#define VENC_580_H265_RDO_SEG_TH6_M1_MASK    0x0000000Fu
#define VENC_580_H265_REG_RDO_SEG_B32_THD0   0x21C4u
#define VENC_580_H265_REG_RDO_SEG_B32_THD1   0x21C8u
#define VENC_580_H265_RDO_SEG32_TH3_SHIFT    16u
#define VENC_580_H265_RDO_SEG32_TH3_MASK     0x00000003u
#define VENC_580_H265_RDO_SEG32_TH4_SHIFT    20u
#define VENC_580_H265_RDO_SEG32_TH4_MASK     0x00000003u
#define VENC_580_H265_RDO_SEG32_TH5_M1_SHIFT 24u
#define VENC_580_H265_RDO_SEG32_TH5_M1_MASK  0x00000003u
#define VENC_580_H265_RDO_SEG32_TH6_M1_SHIFT 28u
#define VENC_580_H265_RDO_SEG32_TH6_M1_MASK  0x00000003u
#define VENC_580_H265_REG_RDO_SEG_MULTI      0x21CCu
#define VENC_580_H265_RDO_CU64_MULTI_SHIFT   0u
#define VENC_580_H265_RDO_CU64_MULTI_MASK    0x000000FFu
#define VENC_580_H265_RDO_CU32_MULTI_SHIFT   8u
#define VENC_580_H265_RDO_CU32_MULTI_MASK    0x000000FFu
#define VENC_580_H265_RDO_SMEAR_MULTI_SHIFT  16u
#define VENC_580_H265_RDO_SMEAR_MULTI_MASK   0x000000FFu
#define VENC_580_H265_REG_RDO_SMEAR_THD0     0x21D0u
#define VENC_580_H265_REG_RDO_SMEAR_THD1     0x21D4u
#define VENC_580_H265_RDO_SMEAR_TH2_SHIFT    0u
#define VENC_580_H265_RDO_SMEAR_TH2_MASK     0x00000FFFu
#define VENC_580_H265_RDO_SMEAR_TH3_SHIFT    16u
#define VENC_580_H265_RDO_SMEAR_TH3_MASK     0x00000FFFu

/* RDO 段：32 与 16 块的帧内预分析（方差两档 12 位、模式数 3 位在 29 位起；权重
 * 两个 8 位，第二个在 16 位起）。 */
#define VENC_580_H265_REG_RDO_PRE_INTRA32     0x21D8u
#define VENC_580_H265_RDO_PRE_INTRA_VAR0_SHIFT 0u
#define VENC_580_H265_RDO_PRE_INTRA_VAR0_MASK 0x00000FFFu
#define VENC_580_H265_RDO_PRE_INTRA_VAR1_SHIFT 16u
#define VENC_580_H265_RDO_PRE_INTRA_VAR1_MASK 0x00000FFFu
#define VENC_580_H265_RDO_PRE_INTRA_MODE_SHIFT 29u
#define VENC_580_H265_RDO_PRE_INTRA_MODE_MASK 0x00000007u
#define VENC_580_H265_REG_RDO_PRE_INTRA32_WGT 0x21DCu
#define VENC_580_H265_RDO_PRE_INTRA_WGT0_SHIFT 0u
#define VENC_580_H265_RDO_PRE_INTRA_WGT0_MASK 0x000000FFu
#define VENC_580_H265_RDO_PRE_INTRA_WGT1_SHIFT 16u
#define VENC_580_H265_RDO_PRE_INTRA_WGT1_MASK 0x000000FFu
#define VENC_580_H265_REG_RDO_PRE_INTRA16     0x21E0u
#define VENC_580_H265_REG_RDO_PRE_INTRA16_WGT 0x21E4u

/* 缩放段（0x2200～0x2C98）：整表 679 个字按 MPP 的 vepu580_h265_scl_tab 原样写
 * （数据在 venc_tables_data.c），末一字 0x2C98 写 0。 */
#define VENC_580_H265_REG_SCALE              0x2200u

/*
 * HEVC 基础段里字段划分与 H.264 不同的寄存器：0x03A0（RDO 配置）、0x03B0（NAL
 * 头）与 0x03BC～0x03DC（片头与参考集）；0x03B4、0x03B8 在前面的 SPS、PPS 两节。
 * 位与宽度照厂商的 HEVC 寄存器结构（hal_h265e_vepu580_reg.h 的 reg0232_rdo_cfg、
 * reg0236_synt_nal、reg0239_synt_sli0、reg0240_synt_sli1、reg0241_synt_sli2、
 * reg0242～reg0245_synt_refm、synt_long_refm0/1）逐个核对，取值的来源照厂商驱动
 * 的 hal_h265e_v580_gen_regs 与 vepu580_h265_set_slice_regs、
 * vepu580_h265_set_ref_regs。保留位不写。
 */

/* 0x03A0（HEVC）：RDO 配置。长期参考的列与下标、色度单独处理、帧间与帧内 CU 的
 * 分割开关、上下文自适应、缩放列表的选择、SATD 的旁路。 */
#define VENC_580_H265_REG_RDO                0x03A0u
#define VENC_580_H265_RDO_LTM_COL_SHIFT      0u
#define VENC_580_H265_RDO_LTM_COL_MASK       0x00000001u
#define VENC_580_H265_RDO_LTM_IDX0L0_SHIFT   1u
#define VENC_580_H265_RDO_LTM_IDX0L0_MASK    0x00000001u
#define VENC_580_H265_RDO_CHRM_SPCL_SHIFT    2u
#define VENC_580_H265_RDO_CHRM_SPCL_MASK     0x00000001u
#define VENC_580_H265_RDO_CU_INTER_SHIFT     3u
#define VENC_580_H265_RDO_CU_INTER_MASK      0x00000FFFu
#define VENC_580_H265_RDO_CU_INTRA_SHIFT     19u
#define VENC_580_H265_RDO_CU_INTRA_MASK      0x0000000Fu
#define VENC_580_H265_RDO_CCWA_EN_SHIFT      23u
#define VENC_580_H265_RDO_CCWA_EN_MASK       0x00000001u
#define VENC_580_H265_RDO_SCL_LST_SEL_SHIFT  24u
#define VENC_580_H265_RDO_SCL_LST_SEL_MASK   0x00000003u
#define VENC_580_H265_RDO_SATD_BYPASS_SHIFT  28u
#define VENC_580_H265_RDO_SATD_BYPASS_MASK   0x0000000Fu

/* 0x03B0（HEVC）：NAL 头。只有六位的 nal_unit_type：IDR 帧取 19（IDR_W_RADL）、
 * 非 IDR 的帧内帧取 21（CRA_NUT），P 帧取 1（TRAIL_R）。 */
#define VENC_580_H265_REG_NAL                0x03B0u
#define VENC_580_H265_NAL_TYPE_SHIFT         0u
#define VENC_580_H265_NAL_TYPE_MASK          0x0000003Fu

/* 0x03BC（HEVC）：片头前半。CABAC 初始化、两个合并候选方向、参考列表修改、参考
 * 号的两个缺省值与覆盖位、SAO 的两路开关、时域运动矢量预测、输出标志、片类型
 * （I 片 2、P 片 1）、片头的保留位、非独立片段、PPS 号与先前的输出。 */
#define VENC_580_H265_REG_SLICE              0x03BCu
#define VENC_580_H265_SLICE_CABAC_INIT_SHIFT     0u
#define VENC_580_H265_SLICE_CABAC_INIT_MASK      0x00000001u
#define VENC_580_H265_SLICE_MVD_L1_ZERO_SHIFT    1u
#define VENC_580_H265_SLICE_MVD_L1_ZERO_MASK     0x00000001u
#define VENC_580_H265_SLICE_MERGE_UP_SHIFT       2u
#define VENC_580_H265_SLICE_MERGE_UP_MASK        0x00000001u
#define VENC_580_H265_SLICE_MERGE_LEFT_SHIFT     3u
#define VENC_580_H265_SLICE_MERGE_LEFT_MASK      0x00000001u
#define VENC_580_H265_SLICE_REF_LST_MDF_SHIFT    5u
#define VENC_580_H265_SLICE_REF_LST_MDF_MASK     0x00000001u
#define VENC_580_H265_SLICE_REFIDX_L1_SHIFT      6u
#define VENC_580_H265_SLICE_REFIDX_L1_MASK       0x00000003u
#define VENC_580_H265_SLICE_REFIDX_L0_SHIFT      8u
#define VENC_580_H265_SLICE_REFIDX_L0_MASK       0x00000003u
#define VENC_580_H265_SLICE_REFIDX_OVRD_SHIFT    10u
#define VENC_580_H265_SLICE_REFIDX_OVRD_MASK     0x00000001u
#define VENC_580_H265_SLICE_SAO_CHROMA_SHIFT     11u
#define VENC_580_H265_SLICE_SAO_CHROMA_MASK      0x00000001u
#define VENC_580_H265_SLICE_SAO_LUMA_SHIFT       12u
#define VENC_580_H265_SLICE_SAO_LUMA_MASK        0x00000001u
#define VENC_580_H265_SLICE_TMVP_EN_SHIFT        13u
#define VENC_580_H265_SLICE_TMVP_EN_MASK         0x00000001u
#define VENC_580_H265_SLICE_PIC_OUT_SHIFT        14u
#define VENC_580_H265_SLICE_PIC_OUT_MASK         0x00000001u
#define VENC_580_H265_SLICE_TYPE_SHIFT           15u
#define VENC_580_H265_SLICE_TYPE_MASK            0x00000003u
#define VENC_580_H265_SLICE_RSRV_SHIFT           17u
#define VENC_580_H265_SLICE_RSRV_MASK            0x0000007Fu
#define VENC_580_H265_SLICE_DEPENDENT_SHIFT      24u
#define VENC_580_H265_SLICE_DEPENDENT_MASK       0x00000001u
#define VENC_580_H265_SLICE_PPS_ID_SHIFT         25u
#define VENC_580_H265_SLICE_PPS_ID_MASK          0x0000003Fu
#define VENC_580_H265_SLICE_NO_OUT_PRI_SHIFT     31u
#define VENC_580_H265_SLICE_NO_OUT_PRI_MASK      0x00000001u

/* 0x03C0（HEVC）：片头后半。去块的两个偏移与关闭位、覆盖位、跨片滤波、片级色度
 * QP 偏移、本帧的 QP、合并候选数上限、同位参考的下标与来源、参考表修改的项。 */
#define VENC_580_H265_REG_SLICE_ID           0x03C0u
#define VENC_580_H265_SLICE_ID_TC_OFFSET_SHIFT       0u
#define VENC_580_H265_SLICE_ID_TC_OFFSET_MASK        0x0000000Fu
#define VENC_580_H265_SLICE_ID_BETA_OFFSET_SHIFT     4u
#define VENC_580_H265_SLICE_ID_BETA_OFFSET_MASK      0x0000000Fu
#define VENC_580_H265_SLICE_ID_LF_ACROSS_SHIFT       8u
#define VENC_580_H265_SLICE_ID_LF_ACROSS_MASK        0x00000001u
#define VENC_580_H265_SLICE_ID_DEBLOCK_DIS_SHIFT     9u
#define VENC_580_H265_SLICE_ID_DEBLOCK_DIS_MASK      0x00000001u
#define VENC_580_H265_SLICE_ID_DEBLOCK_OVRD_SHIFT    10u
#define VENC_580_H265_SLICE_ID_DEBLOCK_OVRD_MASK     0x00000001u
#define VENC_580_H265_SLICE_ID_CB_QP_OFFSET_SHIFT    11u
#define VENC_580_H265_SLICE_ID_CB_QP_OFFSET_MASK     0x0000001Fu
#define VENC_580_H265_SLICE_ID_QP_SHIFT              16u
#define VENC_580_H265_SLICE_ID_QP_MASK               0x0000003Fu
#define VENC_580_H265_SLICE_ID_MAX_MERGE_SHIFT       22u
#define VENC_580_H265_SLICE_ID_MAX_MERGE_MASK        0x00000003u
#define VENC_580_H265_SLICE_ID_COL_REF_IDX_SHIFT     25u
#define VENC_580_H265_SLICE_ID_COL_REF_IDX_MASK      0x00000001u
#define VENC_580_H265_SLICE_ID_COL_FROM_L0_SHIFT     26u
#define VENC_580_H265_SLICE_ID_COL_FROM_L0_MASK      0x00000001u
#define VENC_580_H265_SLICE_ID_LST_ENTRY_SHIFT       27u
#define VENC_580_H265_SLICE_ID_LST_ENTRY_MASK        0x0000000Fu

/* 0x03C4（HEVC）：POC 的 16 位低位（按 65536 回绕）与片头扩展的长度。 */
#define VENC_580_H265_REG_SLICE_POC          0x03C4u
#define VENC_580_H265_SLICE_POC_LSB_SHIFT        0u
#define VENC_580_H265_SLICE_POC_LSB_MASK         0x0000FFFFu
#define VENC_580_H265_SLICE_HDR_EXT_LEN_SHIFT    16u
#define VENC_580_H265_SLICE_HDR_EXT_LEN_MASK     0x000001FFu

/* 0x03C8～0x03DC（HEVC）：片头的短期与长期参考集。短期参考集不在 SPS 里
 *（num_short_term_ref_pic_sets 为 0）时由硬件按这里直接写在片头：短期标志、长期
 * 参考的 POC 低位与个数、短期集的下标、负向张数与各张的使用位、正向张数、两张的
 * POC 差。本库只有 P 帧的一个负向参考，其余写 0。 */
#define VENC_580_H265_REG_REF_SET0           0x03C8u
#define VENC_580_H265_REF_ST_FLG_SHIFT           0u
#define VENC_580_H265_REF_ST_FLG_MASK            0x00000001u
#define VENC_580_H265_REF_POC_LSB_LT0_SHIFT      1u
#define VENC_580_H265_REF_POC_LSB_LT0_MASK       0x0000FFFFu
#define VENC_580_H265_REF_LT_IDX_SPS_SHIFT       17u
#define VENC_580_H265_REF_LT_IDX_SPS_MASK        0x0000001Fu
#define VENC_580_H265_REF_NUM_LT_PIC_SHIFT       22u
#define VENC_580_H265_REF_NUM_LT_PIC_MASK        0x00000003u
#define VENC_580_H265_REF_ST_IDX_SHIFT           24u
#define VENC_580_H265_REF_ST_IDX_MASK            0x0000003Fu
#define VENC_580_H265_REF_NUM_LT_SPS_SHIFT       30u
#define VENC_580_H265_REF_NUM_LT_SPS_MASK        0x00000003u

#define VENC_580_H265_REG_REF_SET1           0x03CCu
#define VENC_580_H265_REF_USED_S0_SHIFT          0u
#define VENC_580_H265_REF_USED_S0_MASK           0x0000000Fu
#define VENC_580_H265_REF_NUM_POS_SHIFT          4u
#define VENC_580_H265_REF_NUM_POS_MASK           0x00000001u
#define VENC_580_H265_REF_NUM_NEG_SHIFT          5u
#define VENC_580_H265_REF_NUM_NEG_MASK           0x0000001Fu
#define VENC_580_H265_REF_DLT_MSB_CYC0_SHIFT     10u
#define VENC_580_H265_REF_DLT_MSB_CYC0_MASK      0x0000FFFFu
#define VENC_580_H265_REF_DLT_MSB_PRS0_SHIFT     26u
#define VENC_580_H265_REF_DLT_MSB_PRS0_MASK      0x00000001u
#define VENC_580_H265_REF_DLT_MSB_PRS1_SHIFT     27u
#define VENC_580_H265_REF_DLT_MSB_PRS1_MASK      0x00000001u
#define VENC_580_H265_REF_DLT_MSB_PRS2_SHIFT     28u
#define VENC_580_H265_REF_DLT_MSB_PRS2_MASK      0x00000001u
#define VENC_580_H265_REF_USED_LT0_SHIFT         29u
#define VENC_580_H265_REF_USED_LT0_MASK          0x00000001u
#define VENC_580_H265_REF_USED_LT1_SHIFT         30u
#define VENC_580_H265_REF_USED_LT1_MASK          0x00000001u
#define VENC_580_H265_REF_USED_LT2_SHIFT         31u
#define VENC_580_H265_REF_USED_LT2_MASK          0x00000001u

/* 0x03D0、0x03D4：负向参考的 POC 差减一，各 16 位；自写参数集或 HasRefPoc == 0
 * 时写 0（参考在上一帧），给出 RefPoc 时写 Poc − RefPoc − 1。 */
#define VENC_580_H265_REG_REF_SET2           0x03D0u
#define VENC_580_H265_REF_DLT_S0_M10_SHIFT       0u
#define VENC_580_H265_REF_DLT_S0_M10_MASK        0x0000FFFFu
#define VENC_580_H265_REF_DLT_S0_M11_SHIFT       16u
#define VENC_580_H265_REF_DLT_S0_M11_MASK        0x0000FFFFu

#define VENC_580_H265_REG_REF_SET3           0x03D4u
#define VENC_580_H265_REF_DLT_S0_M12_SHIFT       0u
#define VENC_580_H265_REF_DLT_S0_M12_MASK        0x0000FFFFu
#define VENC_580_H265_REF_DLT_S0_M13_SHIFT       16u
#define VENC_580_H265_REF_DLT_S0_M13_MASK        0x0000FFFFu

/* 0x03D8、0x03DC：长期参考的 POC 低位两张与 POC 差两张。 */
#define VENC_580_H265_REG_REF_LT0            0x03D8u
#define VENC_580_H265_REF_POC_LSB_LT1_SHIFT      0u
#define VENC_580_H265_REF_POC_LSB_LT1_MASK       0x0000FFFFu
#define VENC_580_H265_REF_POC_LSB_LT2_SHIFT      16u
#define VENC_580_H265_REF_POC_LSB_LT2_MASK       0x0000FFFFu

#define VENC_580_H265_REG_REF_LT1            0x03DCu
#define VENC_580_H265_REF_DLT_MSB_CYC1_SHIFT     0u
#define VENC_580_H265_REF_DLT_MSB_CYC1_MASK      0x0000FFFFu
#define VENC_580_H265_REF_DLT_MSB_CYC2_SHIFT     16u
#define VENC_580_H265_REF_DLT_MSB_CYC2_MASK      0x0000FFFFu

/* 0x03F0、0x03F4：tile 的开关（两个方向的 tile 数减一）与第一块的位置。本库
 * 不用 tile，两个寄存器都写 0；字段划分照 reg0252_tile_cfg 与 tile_pos。 */
#define VENC_580_H265_REG_TILE_CFG           0x03F0u
#define VENC_580_H265_REG_TILE_POS           0x03F4u

/*
 * 码率段寄存器的固定取值：码率控制写 0x0354、0x1000～0x1028 时用的常量，取值照
 * 厂商库 MPP 的 setup_vepu580_rc_base（H.264）与 vepu580_h265_set_rc_regs（HEVC）。
 * 九个 QP 调整量按五位补码存放；前八个两种格式相同，最后一个 qp_adj8 H.264 写 1、
 * HEVC 写 0。
 */
#define VENC_580_RC_ADJ_QP0                  (-2)
#define VENC_580_RC_ADJ_QP1                  (-1)
#define VENC_580_RC_ADJ_QP2                  0
#define VENC_580_RC_ADJ_QP3                  1
#define VENC_580_RC_ADJ_QP4                  2
#define VENC_580_RC_ADJ_QP5                  0
#define VENC_580_RC_ADJ_QP6                  0
#define VENC_580_RC_ADJ_QP7                  0
#define VENC_580_RC_ADJ_QP8_H264             1
#define VENC_580_RC_ADJ_QP8_H265             0

/* 0x0354 的 QP 每行变化范围：MPP 的缺省两种格式的两种片都是 2
 * （qp_delta_row_i 与 qp_delta_row）。 */
#define VENC_580_RC_QP_RANGE_DEFAULT         2u

/* 0x0358 每块目标位数乘 16 的截断：达到上限时改写成截断值，两种格式相同。 */
#define VENC_580_RC_CTU_BITS_LIMIT           0x00100000u
#define VENC_580_RC_CTU_BITS_CLAMP           0x00050000u

/* 九个偏差阈值里后五个的开路值。 */
#define VENC_580_RC_BIAS_OPEN                0x7FFFFFFFu

#endif /* VENC_VEPU580_REGS_H */
