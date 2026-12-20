/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * IEP2 去隔行单元的寄存器偏移与字段位。
 *
 * 偏移是窗口内的字节偏移，窗口基址 0xFDBB0000（长 0x1000；单元自身到 0x500，性能
 * 计数在 0x600 起，IOMMU 在 +0x800）。一个作业就是一张 60 条的写表；内核另写
 * FRM_START、WORK_MODE、INT_EN 三笔并读 STATUS、INT_STS 等，用户态写不到这些偏移
 * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:626-640]。
 * 内核一侧的偏移常量见 `driver/video_iep2_calc.h` 的 `RKG_VID_IEP2_*`。
 *
 * 每个字段写成 _SHIFT 与 _WIDTH 两条宏，取值用 IEP2_FIELD 拼。厂商的位域宏名与
 * 本文件的对应关系写在每段之前。
 * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/rockchip_iep2_regs.h:15-160]
 */
#pragma once

#include <stdint.h>

/* 一个字段拼进寄存器值：低 Width 位有效，其余位为 0。 */
#define IEP2_FIELD(Val, Shift, Width) \
   ((((uint32_t)(Val)) & ((1u << (Width)) - 1u)) << (Shift))

/* IEP2 的尺寸上限与对齐：硬件按 16 像素宽、4 行的块读写，写表的尺寸字段按块对齐
 * 之后减 1。宽 1920、高 1088 是两路缓冲的上限（MD 缓冲按 1920 × 1088 字节）。 */
#define IEP2_MAX_WIDTH      1920u
#define IEP2_MAX_HEIGHT     1088u
#define IEP2_TILE_W         16u
#define IEP2_TILE_H         4u

/* 每个会话三块跨帧缓冲的字节数。运动检测（MD）与运动矢量（MV）的缓冲既是源也是
 * 目标，同一地址跨帧保留；ROI 缓冲每作业写一块全 0 的 120 × 272 字节。
 * [参考: ext-src/rockchip-mpp/mpp/vproc/iep2/iep2.c:189-208] */
#define IEP2_MD_BYTES       2088960u    /* 1920 × 1088 */
#define IEP2_MV_BYTES       57600u      /* 120 × 480 */
#define IEP2_ROI_BYTES      32640u      /* 120 × 272 */

/* 一张作业写表的条目数：单元 8 的全部可写寄存器（共 60 个）每个一条。
 * 写表的偏移集合与内核共享头 driver/video_wtab.h 的可写表相同。 */
#define IEP2_WTAB_ENTRIES   60u

/* 作业之后读回的寄存器个数：检测计数 0x400～0x434 共 14 个字，运动矢量直方
 * 0x480～0x4EC 共 28 个字（每字两个 16 位 bin）。OSD 区另有 8 组坐标。
 * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:721-756] */
#define IEP2_DECT_WORDS     14u
#define IEP2_HIST_WORDS     28u
#define IEP2_OSD_AREAS      8u
#define IEP2_MTN_TAB_WORDS  16u
#define IEP2_MV_TRU_COUNT   8u

/* ---- 内核自管的偏移 ------------------------------------------------------------------------------------------------
 * 这三个偏移由内核在每个作业里写，加启动笔 0x000 由内核最后写：用户写表里出现它们
 * 会被作业校验按"内核自管"拒绝。列在这里是为了说明写表为什么从 0x004 起、为什么
 * 没有 0x008、0x020、0x050。
 * [参考: ext-src/rockchip-kernel-6.1-mpp/drivers/video/rockchip/mpp/mpp_iep2.c:626-640] */
#define IEP2_R_FRM_START        0x000u  /* FRM_START：bit0 写 1 启动作业 */
#define IEP2_R_WORK_MODE        0x008u  /* WORK_MODE：bit0 为 1 是 IEP2 模式（本驱动只用这一种） */
#define IEP2_R_STATUS           0x014u  /* STATUS：bit0 是软复位完成 */
#define IEP2_R_INT_EN           0x020u  /* INT_EN：bit0 帧完成、bit1 OSD 区超限、bit4 总线错、bit5 超时 */
#define IEP2_R_INT_CLR          0x024u  /* INT_CLR：写 1 清 */
#define IEP2_R_INT_STS          0x028u  /* INT_STS：作业完成之后的有效中断位 */
#define IEP2_R_INT_RAW_STS      0x02Cu  /* INT_RAW_STS */
#define IEP2_R_TIMEOUT_CFG      0x050u  /* TIMEOUT_CFG：bit31 使能，[25:0] 是超时计数 */
#define IEP2_R_VERSION          0x054u  /* VERSION：只读 */

/* 中断位：作业完成看 bit0，读回无效看 bit4（总线错）与 bit5（超时）。 */
#define IEP2_INT_FRM_DONE       0x00000001u
#define IEP2_INT_OSD_MAX        0x00000002u
#define IEP2_INT_BUS_ERROR      0x00000010u
#define IEP2_INT_TIMEOUT        0x00000020u

/* ---- 0x004 IEP_CONFIG0：输入与输出的格式 ----------------------------------------------------------------------------
 * 厂商名 SRC_FMT、SRC_YUV_SWAP、DST_FMT、DST_YUV_SWAP、DEBUG_DATA_EN；bit19～22 是
 * 复位与保护位（RST_PROTECT_EN、HANDSAVE_P、ACLK_SRESET_P、CCLK_SRESET_P），内核
 * 在作业之间复位单元时写它们，用户值里出现任何一个都被作业校验拒绝。 */
#define IEP2_R_IEP_CONFIG0      0x004u
#define IEP2_CFG0_SRC_FMT_SHIFT      0u
#define IEP2_CFG0_SRC_FMT_WIDTH      2u
#define IEP2_CFG0_SRC_YUV_SWAP_SHIFT 4u
#define IEP2_CFG0_SRC_YUV_SWAP_WIDTH 2u
#define IEP2_CFG0_DST_FMT_SHIFT      8u
#define IEP2_CFG0_DST_FMT_WIDTH      2u
#define IEP2_CFG0_DST_YUV_SWAP_SHIFT 12u
#define IEP2_CFG0_DST_YUV_SWAP_WIDTH 2u
#define IEP2_CFG0_DEBUG_DATA_EN_SHIFT 16u
#define IEP2_CFG0_DEBUG_DATA_EN_WIDTH 1u
#define IEP2_CFG0_RESET_MASK    0x00780000u  /* bit19～22：拒绝用户写 */

#define IEP2_CFG0_SRC_FMT(V) \
   IEP2_FIELD(V, IEP2_CFG0_SRC_FMT_SHIFT, IEP2_CFG0_SRC_FMT_WIDTH)
#define IEP2_CFG0_SRC_YUV_SWAP(V) \
   IEP2_FIELD(V, IEP2_CFG0_SRC_YUV_SWAP_SHIFT, IEP2_CFG0_SRC_YUV_SWAP_WIDTH)
#define IEP2_CFG0_DST_FMT(V) \
   IEP2_FIELD(V, IEP2_CFG0_DST_FMT_SHIFT, IEP2_CFG0_DST_FMT_WIDTH)
#define IEP2_CFG0_DST_YUV_SWAP(V) \
   IEP2_FIELD(V, IEP2_CFG0_DST_YUV_SWAP_SHIFT, IEP2_CFG0_DST_YUV_SWAP_WIDTH)
#define IEP2_CFG0_DEBUG_DATA_EN(V) \
   IEP2_FIELD(V, IEP2_CFG0_DEBUG_DATA_EN_SHIFT, IEP2_CFG0_DEBUG_DATA_EN_WIDTH)

/* 格式与分量次序的取值：420 与 422 的半平面（SP）与平面（P）四种。半平面时 UV
 * 行距与 Y 相同。 */
#define IEP2_FMT_YUV420         3u   /* 厂商名 IEP2_FMT_YUV420 */
#define IEP2_FMT_YUV422         2u
#define IEP2_YUV_SWAP_SP_UV     0u   /* 半平面 UV 在前：NV12 的次序 */
#define IEP2_YUV_SWAP_SP_VU     1u   /* 半平面 VU 在前：NV21 的次序 */
#define IEP2_YUV_SWAP_P0        2u
#define IEP2_YUV_SWAP_P         3u

/* ---- 0x030 源图宽度寄存器：两个行距按 32 位字计 ---------------------------------------------------------------
 * 厂商名 SRC_VIR_Y_STRIDE、SRC_VIR_UV_STRIDE。半平面格式的 UV 行距与 Y 相同。 */
#define IEP2_R_VIR_SRC_IMG_WIDTH 0x030u
#define IEP2_SRC_Y_STRIDE_SHIFT      0u
#define IEP2_SRC_Y_STRIDE_WIDTH      16u
#define IEP2_SRC_UV_STRIDE_SHIFT     16u
#define IEP2_SRC_UV_STRIDE_WIDTH     16u
#define IEP2_SRC_Y_STRIDE(V) \
   IEP2_FIELD(V, IEP2_SRC_Y_STRIDE_SHIFT, IEP2_SRC_Y_STRIDE_WIDTH)
#define IEP2_SRC_UV_STRIDE(V) \
   IEP2_FIELD(V, IEP2_SRC_UV_STRIDE_SHIFT, IEP2_SRC_UV_STRIDE_WIDTH)

/* ---- 0x034 目的图宽度寄存器：一个行距，按 32 位字计 --------------------------------------------------------- */
#define IEP2_R_VIR_DST_IMG_WIDTH 0x034u
#define IEP2_DST_Y_STRIDE_SHIFT      0u
#define IEP2_DST_Y_STRIDE_WIDTH      16u
#define IEP2_DST_Y_STRIDE(V) \
   IEP2_FIELD(V, IEP2_DST_Y_STRIDE_SHIFT, IEP2_DST_Y_STRIDE_WIDTH)

/* ---- 0x038 源图尺寸：按 16 × 4 的块对齐之后减 1 -------------------------------------------------------------- */
#define IEP2_R_SRC_IMG_SIZE     0x038u
#define IEP2_SRC_PIC_WIDTH_SHIFT     0u
#define IEP2_SRC_PIC_WIDTH_WIDTH     11u
#define IEP2_SRC_PIC_HEIGHT_SHIFT    16u
#define IEP2_SRC_PIC_HEIGHT_WIDTH    11u
#define IEP2_SRC_PIC_WIDTH(V) \
   IEP2_FIELD(V, IEP2_SRC_PIC_WIDTH_SHIFT, IEP2_SRC_PIC_WIDTH_WIDTH)
#define IEP2_SRC_PIC_HEIGHT(V) \
   IEP2_FIELD(V, IEP2_SRC_PIC_HEIGHT_SHIFT, IEP2_SRC_PIC_HEIGHT_WIDTH)

/* ---- 0x040 DIL_CONFIG0：去隔行模式与各路检测的使能 ------------------------------------------------------------
 * 厂商名 DIL_MODE、DIL_OUT_MODE、DIL_FIELD_ORDER 与 DIL_*_EN。I5O2 模式置 bit9～15
 * 与 bit17；md_lambda 小于 8 时再置 bit8（预检测）；roi_en 为 1 时置 bit16。 */
#define IEP2_R_DIL_CONFIG0      0x040u
#define IEP2_DIL_MODE_SHIFT          0u
#define IEP2_DIL_MODE_WIDTH          4u
#define IEP2_DIL_OUT_MODE_SHIFT      4u
#define IEP2_DIL_OUT_MODE_WIDTH      1u
#define IEP2_DIL_FIELD_ORDER_SHIFT   5u
#define IEP2_DIL_FIELD_ORDER_WIDTH   1u
#define IEP2_DIL_MODE(V) \
   IEP2_FIELD(V, IEP2_DIL_MODE_SHIFT, IEP2_DIL_MODE_WIDTH)
#define IEP2_DIL_OUT_MODE(V) \
   IEP2_FIELD(V, IEP2_DIL_OUT_MODE_SHIFT, IEP2_DIL_OUT_MODE_WIDTH)
#define IEP2_DIL_FIELD_ORDER(V) \
   IEP2_FIELD(V, IEP2_DIL_FIELD_ORDER_SHIFT, IEP2_DIL_FIELD_ORDER_WIDTH)

#define IEP2_DIL_MD_PRE_EN      0x00000100u  /* bit8：运动检测预检测，md_lambda < 8 时置 */
#define IEP2_DIL_FF_EN          0x00000200u  /* bit9：场序检测 */
#define IEP2_DIL_PD_EN          0x00000400u  /* bit10：反电视电影检测 */
#define IEP2_DIL_OSD_EN         0x00000800u  /* bit11：OSD 区检测 */
#define IEP2_DIL_MEMC_EN        0x00001000u  /* bit12：运动补偿 */
#define IEP2_DIL_EEDI_EN        0x00002000u  /* bit13：边缘插值 */
#define IEP2_DIL_BLE_EN         0x00004000u  /* bit14：边界消除 */
#define IEP2_DIL_COMB_EN        0x00008000u  /* bit15：帧合并 */
#define IEP2_DIL_ROI_EN         0x00010000u  /* bit16：ROI 分析 */
#define IEP2_DIL_MV_HIST_EN     0x00020000u  /* bit17：运动矢量直方，反馈的来源 */

#define IEP2_DIL_MODE_DISABLE   0u
#define IEP2_DIL_MODE_I5O2      1u
#define IEP2_OUT_MODE_FRAME     0u   /* 厂商名 IEP2_OUT_MODE_LINE，0 = 逐行输出 */
#define IEP2_FIELD_TFF          0u
#define IEP2_FIELD_BFF          1u

/* ---- 三帧输入的地址：Y 与 UV，V 在半平面格式里不用，写 0 且不标地址 ---------------------------------------- */
#define IEP2_R_SRC_ADDR_CURY    0x060u
#define IEP2_R_SRC_ADDR_NXTY    0x064u
#define IEP2_R_SRC_ADDR_PREY    0x068u
#define IEP2_R_SRC_ADDR_CURUV   0x06Cu
#define IEP2_R_SRC_ADDR_CURV    0x070u
#define IEP2_R_SRC_ADDR_NXTUV   0x074u
#define IEP2_R_SRC_ADDR_NXTV    0x078u
#define IEP2_R_SRC_ADDR_PREUV   0x07Cu
#define IEP2_R_SRC_ADDR_PREV    0x080u

/* ---- 运动检测与运动矢量缓冲（0x084、0x088 是源，0x0C0、0x0C4 是目标）与 ROI ------------------------------- */
#define IEP2_R_SRC_ADDR_MD      0x084u
#define IEP2_R_SRC_ADDR_MV      0x088u
#define IEP2_R_ROI_ADDR         0x08Cu
#define IEP2_R_DST_ADDR_MD      0x0C0u
#define IEP2_R_DST_ADDR_MV      0x0C4u

/* ---- 两场输出的地址：顶场帧与底场帧的 Y、C ---------------------------------------------------------------- */
#define IEP2_R_DST_ADDR_TOPY    0x0B0u
#define IEP2_R_DST_ADDR_BOTY    0x0B4u
#define IEP2_R_DST_ADDR_TOPC    0x0B8u
#define IEP2_R_DST_ADDR_BOTC    0x0BCu

/* ---- 0x0E0 MD_CONFIG0：运动检测的三个参数 ------------------------------------------------------------------- */
#define IEP2_R_MD_CONFIG0       0x0E0u
#define IEP2_MD_LAMBDA_SHIFT         0u
#define IEP2_MD_LAMBDA_WIDTH         4u
#define IEP2_MD_R_SHIFT              4u
#define IEP2_MD_R_WIDTH              4u
#define IEP2_MD_THETA_SHIFT          8u
#define IEP2_MD_THETA_WIDTH          2u
#define IEP2_MD_LAMBDA(V) \
   IEP2_FIELD(V, IEP2_MD_LAMBDA_SHIFT, IEP2_MD_LAMBDA_WIDTH)
#define IEP2_MD_R(V) IEP2_FIELD(V, IEP2_MD_R_SHIFT, IEP2_MD_R_WIDTH)
#define IEP2_MD_THETA(V) IEP2_FIELD(V, IEP2_MD_THETA_SHIFT, IEP2_MD_THETA_WIDTH)

/* ---- 0x0E4 DECT_CONFIG0：场序检测与 OSD 的门限 ------------------------------------------------------------ */
#define IEP2_R_DECT_CONFIG0     0x0E4u
#define IEP2_DECT_RESI_THR_SHIFT     0u
#define IEP2_DECT_RESI_THR_WIDTH     8u
#define IEP2_OSD_AREA_NUM_SHIFT      8u
#define IEP2_OSD_AREA_NUM_WIDTH      4u
#define IEP2_OSD_GRADH_THR_SHIFT     16u
#define IEP2_OSD_GRADH_THR_WIDTH     8u
#define IEP2_OSD_GRADV_THR_SHIFT     24u
#define IEP2_OSD_GRADV_THR_WIDTH     8u
#define IEP2_DECT_RESI_THR(V) \
   IEP2_FIELD(V, IEP2_DECT_RESI_THR_SHIFT, IEP2_DECT_RESI_THR_WIDTH)
#define IEP2_OSD_AREA_NUM(V) \
   IEP2_FIELD(V, IEP2_OSD_AREA_NUM_SHIFT, IEP2_OSD_AREA_NUM_WIDTH)
#define IEP2_OSD_GRADH_THR(V) \
   IEP2_FIELD(V, IEP2_OSD_GRADH_THR_SHIFT, IEP2_OSD_GRADH_THR_WIDTH)
#define IEP2_OSD_GRADV_THR(V) \
   IEP2_FIELD(V, IEP2_OSD_GRADV_THR_SHIFT, IEP2_OSD_GRADV_THR_WIDTH)

/* ---- 0x0F0～0x0F8 OSD 的位置限制与两个限制区 -------------------------------------------------------------- */
#define IEP2_R_OSD_LIMIT_CONFIG 0x0F0u
#define IEP2_OSD_POS_LIMIT_EN       0x00000001u  /* bit0 */
#define IEP2_OSD_POS_LIMIT_NUM_SHIFT 4u
#define IEP2_OSD_POS_LIMIT_NUM_WIDTH 3u
#define IEP2_OSD_POS_LIMIT_NUM(V) \
   IEP2_FIELD(V, IEP2_OSD_POS_LIMIT_NUM_SHIFT, IEP2_OSD_POS_LIMIT_NUM_WIDTH)
#define IEP2_R_OSD_LIMIT_AREA(I) (0x0F4u + 4u * (I))   /* I = 0、1 */

/* ---- 0x0FC OSD_CONFIG0：像素门限与行数 --------------------------------------------------------------------- */
#define IEP2_R_OSD_CONFIG0      0x0FCu
#define IEP2_OSD_PEC_THR_SHIFT       0u
#define IEP2_OSD_PEC_THR_WIDTH       11u
#define IEP2_OSD_LINE_NUM_SHIFT      16u
#define IEP2_OSD_LINE_NUM_WIDTH      9u
#define IEP2_OSD_PEC_THR(V) \
   IEP2_FIELD(V, IEP2_OSD_PEC_THR_SHIFT, IEP2_OSD_PEC_THR_WIDTH)
#define IEP2_OSD_LINE_NUM(V) \
   IEP2_FIELD(V, IEP2_OSD_LINE_NUM_SHIFT, IEP2_OSD_LINE_NUM_WIDTH)

/* ---- 0x100～0x11C OSD 的八个区：每区的 x、y 起止 ----------------------------------------------------------- */
#define IEP2_R_OSD_AREA_CONF(I) (0x100u + 4u * (I))   /* I = 0～7 */
#define IEP2_OSD_X_STA_SHIFT         0u
#define IEP2_OSD_X_STA_WIDTH         7u
#define IEP2_OSD_X_END_SHIFT         7u
#define IEP2_OSD_X_END_WIDTH         7u
#define IEP2_OSD_Y_STA_SHIFT         14u
#define IEP2_OSD_Y_STA_WIDTH         9u
#define IEP2_OSD_Y_END_SHIFT         23u
#define IEP2_OSD_Y_END_WIDTH         9u
#define IEP2_OSD_X_STA(V) IEP2_FIELD(V, IEP2_OSD_X_STA_SHIFT, IEP2_OSD_X_STA_WIDTH)
#define IEP2_OSD_X_END(V) IEP2_FIELD(V, IEP2_OSD_X_END_SHIFT, IEP2_OSD_X_END_WIDTH)
#define IEP2_OSD_Y_STA(V) IEP2_FIELD(V, IEP2_OSD_Y_STA_SHIFT, IEP2_OSD_Y_STA_WIDTH)
#define IEP2_OSD_Y_END(V) IEP2_FIELD(V, IEP2_OSD_Y_END_SHIFT, IEP2_OSD_Y_END_WIDTH)

/* ---- 0x120 ME_CONFIG0：运动估计的五个参数 ------------------------------------------------------------------ */
#define IEP2_R_ME_CONFIG0       0x120u
#define IEP2_ME_PENA_SHIFT           0u
#define IEP2_ME_PENA_WIDTH           4u
#define IEP2_MV_BONUS_SHIFT          4u
#define IEP2_MV_BONUS_WIDTH          4u
#define IEP2_MV_SIMILAR_THR_SHIFT    8u
#define IEP2_MV_SIMILAR_THR_WIDTH    4u
#define IEP2_MV_SIMILAR_NUM_THR0_SHIFT 12u
#define IEP2_MV_SIMILAR_NUM_THR0_WIDTH 4u
#define IEP2_ME_THR_OFFSET_SHIFT     16u
#define IEP2_ME_THR_OFFSET_WIDTH     8u
#define IEP2_ME_PENA(V) IEP2_FIELD(V, IEP2_ME_PENA_SHIFT, IEP2_ME_PENA_WIDTH)
#define IEP2_MV_BONUS(V) IEP2_FIELD(V, IEP2_MV_BONUS_SHIFT, IEP2_MV_BONUS_WIDTH)
#define IEP2_MV_SIMILAR_THR(V) \
   IEP2_FIELD(V, IEP2_MV_SIMILAR_THR_SHIFT, IEP2_MV_SIMILAR_THR_WIDTH)
#define IEP2_MV_SIMILAR_NUM_THR0(V) \
   IEP2_FIELD(V, IEP2_MV_SIMILAR_NUM_THR0_SHIFT, IEP2_MV_SIMILAR_NUM_THR0_WIDTH)
#define IEP2_ME_THR_OFFSET(V) \
   IEP2_FIELD(V, IEP2_ME_THR_OFFSET_SHIFT, IEP2_ME_THR_OFFSET_WIDTH)

/* ---- 0x124 ME_LIMIT_CONFIG：运动矢量的左右界 --------------------------------------------------------------
 * 左界写负数的 6 位补码：缺省 28 写成 (-28) & 0x3F = 0x24。手册把左界标成 −27～0，
 * 厂商直接写补码且直方图里有 −28 一格，按厂商写。 */
#define IEP2_R_ME_LIMIT_CONFIG  0x124u
#define IEP2_MV_LEFT_LIMIT_SHIFT     0u
#define IEP2_MV_LEFT_LIMIT_WIDTH     6u
#define IEP2_MV_RIGHT_LIMIT_SHIFT    8u
#define IEP2_MV_RIGHT_LIMIT_WIDTH    6u
#define IEP2_MV_LEFT_LIMIT(V) \
   IEP2_FIELD(V, IEP2_MV_LEFT_LIMIT_SHIFT, IEP2_MV_LEFT_LIMIT_WIDTH)
#define IEP2_MV_RIGHT_LIMIT(V) \
   IEP2_FIELD(V, IEP2_MV_RIGHT_LIMIT_SHIFT, IEP2_MV_RIGHT_LIMIT_WIDTH)

/* ---- 0x128、0x12C MV_TRU_LIST：真运动矢量表，每个字四项 ----------------------------------------------------
 * 项 k（k = 0～3）的 6 位值在 [8k+7:8k+2]，有效位在 bit 8k；第 4～7 项在第二个字。
 * 负数取 6 位补码。 */
#define IEP2_R_MV_TRU_LIST(I)   (0x128u + 4u * (I))     /* I = 0、1 */
#define IEP2_MV_TRU_VALUE_SHIFT(K)   (2u + 8u * (K))    /* K = 0～3 */
#define IEP2_MV_TRU_VALUE_WIDTH      6u
#define IEP2_MV_TRU_VLD_SHIFT(K)     (8u * (K))         /* K = 0～3 */
#define IEP2_MV_TRU_VLD_WIDTH        1u
#define IEP2_MV_TRU_VALUE(K, V) \
   IEP2_FIELD(V, IEP2_MV_TRU_VALUE_SHIFT(K), IEP2_MV_TRU_VALUE_WIDTH)
#define IEP2_MV_TRU_VLD(K) \
   IEP2_FIELD(1u, IEP2_MV_TRU_VLD_SHIFT(K), IEP2_MV_TRU_VLD_WIDTH)

/* ---- 0x130 EEDI_CONFIG0、0x134 BLE_CONFIG0 ---------------------------------------------------------------- */
#define IEP2_R_EEDI_CONFIG0     0x130u
#define IEP2_EEDI_THR0_SHIFT         0u
#define IEP2_EEDI_THR0_WIDTH         5u
#define IEP2_EEDI_THR0(V) IEP2_FIELD(V, IEP2_EEDI_THR0_SHIFT, IEP2_EEDI_THR0_WIDTH)

#define IEP2_R_BLE_CONFIG0      0x134u
#define IEP2_BLE_BACKTOMA_NUM_SHIFT  0u
#define IEP2_BLE_BACKTOMA_NUM_WIDTH  3u
#define IEP2_BLE_BACKTOMA_NUM(V) \
   IEP2_FIELD(V, IEP2_BLE_BACKTOMA_NUM_SHIFT, IEP2_BLE_BACKTOMA_NUM_WIDTH)

/* ---- 0x138 COMB_CONFIG0：帧合并的三个门限与八路的 OSD 有效位 ------------------------------------------------
 * 厂商名 COMB_T_THR、COMB_FEATRUE_THR（原文如此）、COMB_CNT_THR、COMB_OSD_VLD(i)。 */
#define IEP2_R_COMB_CONFIG0     0x138u
#define IEP2_COMB_OSD_VLD(I)    (1u << (I))            /* I = 0～7 */
#define IEP2_COMB_T_THR_SHIFT        8u
#define IEP2_COMB_T_THR_WIDTH        8u
#define IEP2_COMB_FEATURE_THR_SHIFT  16u
#define IEP2_COMB_FEATURE_THR_WIDTH  6u
#define IEP2_COMB_CNT_THR_SHIFT      24u
#define IEP2_COMB_CNT_THR_WIDTH      4u
#define IEP2_COMB_T_THR(V) \
   IEP2_FIELD(V, IEP2_COMB_T_THR_SHIFT, IEP2_COMB_T_THR_WIDTH)
#define IEP2_COMB_FEATURE_THR(V) \
   IEP2_FIELD(V, IEP2_COMB_FEATURE_THR_SHIFT, IEP2_COMB_FEATURE_THR_WIDTH)
#define IEP2_COMB_CNT_THR(V) \
   IEP2_FIELD(V, IEP2_COMB_CNT_THR_SHIFT, IEP2_COMB_CNT_THR_WIDTH)

/* ---- 0x140～0x17C DIL_MTN_TAB：16 个运动表寄存器 ------------------------------------------------------------
 * 每个字四项 7 位子表，按厂商的缺省级联表写。 */
#define IEP2_R_DIL_MTN_TAB(I)   (0x140u + 4u * (I))     /* I = 0～15 */
#define IEP2_MTN_SUB_TAB0_SHIFT      0u
#define IEP2_MTN_SUB_TAB0_WIDTH      7u
#define IEP2_MTN_SUB_TAB1_SHIFT      8u
#define IEP2_MTN_SUB_TAB1_WIDTH      7u
#define IEP2_MTN_SUB_TAB2_SHIFT      16u
#define IEP2_MTN_SUB_TAB2_WIDTH      7u
#define IEP2_MTN_SUB_TAB3_SHIFT      24u
#define IEP2_MTN_SUB_TAB3_WIDTH      7u

/* ---- 作业之后读回的检测数据（0x400～0x434，14 个字） -------------------------------------------------------
 * 这 14 个字的次序就是结果结构里检测计数数组的次序。 */
#define IEP2_R_RO_PD_TCNT           0x400u
#define IEP2_R_RO_PD_BCNT           0x404u
#define IEP2_R_RO_FF_CUR_TCNT       0x408u
#define IEP2_R_RO_FF_CUR_BCNT       0x40Cu
#define IEP2_R_RO_FF_NXT_TCNT       0x410u
#define IEP2_R_RO_FF_NXT_BCNT       0x414u
#define IEP2_R_RO_FF_BLE_TCNT       0x418u
#define IEP2_R_RO_FF_BLE_BCNT       0x41Cu
#define IEP2_R_RO_FF_COMB_NZ        0x420u
#define IEP2_R_RO_FF_COMB_F         0x424u
#define IEP2_R_RO_OSD_NUM           0x428u
#define IEP2_R_RO_COMB_CNT          0x42Cu
#define IEP2_R_RO_FF_GRADT_TCNT     0x430u
#define IEP2_R_RO_FF_GRADT_BCNT     0x434u

/* 0x440～0x47C OSD 八个区的读回坐标：区 i 的 x 在 0x440 + 8i、y 在 0x444 + 8i。 */
#define IEP2_R_RO_OSD_AREA_X(I)     (0x440u + 8u * (I))  /* I = 0～7 */
#define IEP2_R_RO_OSD_AREA_Y(I)     (0x444u + 8u * (I))
#define IEP2_RO_OSD_X_STA_SHIFT      0u
#define IEP2_RO_OSD_X_STA_WIDTH      11u
#define IEP2_RO_OSD_X_END_SHIFT      16u
#define IEP2_RO_OSD_X_END_WIDTH      11u
#define IEP2_RO_OSD_Y_STA_SHIFT      0u
#define IEP2_RO_OSD_Y_STA_WIDTH      11u
#define IEP2_RO_OSD_Y_END_SHIFT      16u
#define IEP2_RO_OSD_Y_END_WIDTH      11u

/* 0x480～0x4EC 运动矢量直方：28 个字，每个字两个 16 位 bin，低半在前。下标 0～55
 * 对应运动矢量 −28～+27，零运动的下标是 28。 */
#define IEP2_R_RO_MV_HIST_BIN(I)    (0x480u + 4u * (I))  /* I = 0～27 */
#define IEP2_RO_MV_HIST_EVEN_SHIFT   0u
#define IEP2_RO_MV_HIST_EVEN_WIDTH   16u
#define IEP2_RO_MV_HIST_ODD_SHIFT    16u
#define IEP2_RO_MV_HIST_ODD_WIDTH    16u
