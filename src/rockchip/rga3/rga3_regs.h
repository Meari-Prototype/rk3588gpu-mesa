/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * RGA3 命令段的 48 个寄存器与各字段的位。
 *
 * 偏移相对系统段的窗口基址，命令段从 0x100 起、连续 48 个字到 0x1BC。窗口 1
 * 的同名寄存器比窗口 0 大 0x40。名称为本项目的写法；手册名与厂商名的对照见
 * rk3588gpu-win/docs/external/rk3588-video/rga3.md 的寄存器表。
 *
 * 每个字段写成两条宏：<寄存器>_<字段>_SHIFT 与 _WIDTH，取值用 RGA3_FIELD 拼。
 * 未定义的偏移（0x104～0x10C、0x13C、0x144～0x14C、0x17C、0x1BC）写 0。
 */
#pragma once

/* 一个字段拼进寄存器值：低 Width 位有效。 */
#define RGA3_FIELD(Val, Shift, Width) \
   ((((uint32_t)(Val)) & ((1u << (Width)) - 1u)) << (Shift))

/* 命令段的范围与长度。 */
#define RGA3_CMD_REG_FIRST    0x100u
#define RGA3_CMD_REG_LAST     0x1BCu
#define RGA3_CMD_REG_COUNT    48u
#define RGA3_CMD_REG_STRIDE   4u

/* ---- 窗口 0（0x100～0x13C） -------------------------------------------------------------------------------------- */

#define RGA3_R_WIN0_RD_CTRL        0x100u
#define RGA3_R_WIN0_Y_BASE         0x110u
#define RGA3_R_WIN0_U_BASE         0x114u
#define RGA3_R_WIN0_V_BASE         0x118u
#define RGA3_R_WIN0_VIR_STRIDE     0x11Cu
#define RGA3_R_WIN0_FBC_OFF        0x120u
#define RGA3_R_WIN0_SRC_SIZE       0x124u
#define RGA3_R_WIN0_ACT_OFF        0x128u
#define RGA3_R_WIN0_ACT_SIZE       0x12Cu
#define RGA3_R_WIN0_DST_SIZE       0x130u
#define RGA3_R_WIN0_SCL_FAC        0x134u
#define RGA3_R_WIN0_UV_VIR_STRIDE  0x138u

/* ---- 窗口 1（0x140～0x17C） -------------------------------------------------------------------------------------- */

#define RGA3_R_WIN1_RD_CTRL        0x140u
#define RGA3_R_WIN1_Y_BASE         0x150u
#define RGA3_R_WIN1_U_BASE         0x154u
#define RGA3_R_WIN1_V_BASE         0x158u
#define RGA3_R_WIN1_VIR_STRIDE     0x15Cu
#define RGA3_R_WIN1_FBC_OFF        0x160u
#define RGA3_R_WIN1_SRC_SIZE       0x164u
#define RGA3_R_WIN1_ACT_OFF        0x168u
#define RGA3_R_WIN1_ACT_SIZE       0x16Cu
#define RGA3_R_WIN1_DST_SIZE       0x170u
#define RGA3_R_WIN1_SCL_FAC        0x174u
#define RGA3_R_WIN1_UV_VIR_STRIDE  0x178u

/* ---- 叠加段（0x180～0x19C） -------------------------------------------------------------------------------------- */

#define RGA3_R_OVLP_CTRL           0x180u
#define RGA3_R_OVLP_OFF            0x184u
#define RGA3_R_OVLP_TOP_KEY_MIN    0x188u
#define RGA3_R_OVLP_TOP_KEY_MAX    0x18Cu
#define RGA3_R_OVLP_TOP_CTRL       0x190u
#define RGA3_R_OVLP_BOT_CTRL       0x194u
#define RGA3_R_OVLP_TOP_ALPHA      0x198u
#define RGA3_R_OVLP_BOT_ALPHA      0x19Cu

/* ---- 写出段（0x1A0～0x1B8） -------------------------------------------------------------------------------------- */

#define RGA3_R_WR_CTRL             0x1A0u
#define RGA3_R_WR_FBCE_CTRL        0x1A4u
#define RGA3_R_WR_VIR_STRIDE       0x1A8u
#define RGA3_R_WR_PL_VIR_STRIDE    0x1ACu
#define RGA3_R_WR_Y_BASE           0x1B0u
#define RGA3_R_WR_U_BASE           0x1B4u
#define RGA3_R_WR_V_BASE           0x1B8u

/* ---- 窗口读控制（窗口 0 与窗口 1 同名） -------------------------------------------------------------------------- */

#define RGA3_WIN_RD_EN_SHIFT             0u
#define RGA3_WIN_RD_EN_WIDTH             1u
#define RGA3_WIN_RD_MODE_SHIFT           1u
#define RGA3_WIN_RD_MODE_WIDTH           2u
#define RGA3_WIN_PIC_FORMAT_SHIFT        4u
#define RGA3_WIN_PIC_FORMAT_WIDTH        4u
#define RGA3_WIN_LAYOUT_SHIFT            8u
#define RGA3_WIN_LAYOUT_WIDTH            2u
#define RGA3_WIN_COMPACT10_SHIFT         10u
#define RGA3_WIN_COMPACT10_WIDTH         1u
#define RGA3_WIN_ENDIAN10_SHIFT          11u
#define RGA3_WIN_ENDIAN10_WIDTH          1u
#define RGA3_WIN_PIX_SWAP_SHIFT          12u
#define RGA3_WIN_PIX_SWAP_WIDTH          1u
#define RGA3_WIN_YC_SWAP_SHIFT           13u
#define RGA3_WIN_YC_SWAP_WIDTH           1u
#define RGA3_WIN_ROT_SHIFT               16u
#define RGA3_WIN_ROT_WIDTH               1u
#define RGA3_WIN_XMIRROR_SHIFT           17u
#define RGA3_WIN_XMIRROR_WIDTH           1u
#define RGA3_WIN_YMIRROR_SHIFT           18u
#define RGA3_WIN_YMIRROR_WIDTH           1u
#define RGA3_WIN_BYPASS_H_SHIFT          20u
#define RGA3_WIN_BYPASS_H_WIDTH          1u
#define RGA3_WIN_UP_H_SHIFT              21u
#define RGA3_WIN_UP_H_WIDTH              1u
#define RGA3_WIN_BYPASS_V_SHIFT          22u
#define RGA3_WIN_BYPASS_V_WIDTH          1u
#define RGA3_WIN_UP_V_SHIFT              23u
#define RGA3_WIN_UP_V_WIDTH              1u
#define RGA3_WIN_Y2R_SHIFT               24u
#define RGA3_WIN_Y2R_WIDTH               1u
#define RGA3_WIN_R2Y_SHIFT               25u
#define RGA3_WIN_R2Y_WIDTH               1u
#define RGA3_WIN_CSC_MODE_SHIFT          26u
#define RGA3_WIN_CSC_MODE_WIDTH          2u
#define RGA3_WIN_NO_PERF_SHIFT           29u
#define RGA3_WIN_NO_PERF_WIDTH           1u
#define RGA3_WIN_NO_ALIGN_SHIFT          30u
#define RGA3_WIN_NO_ALIGN_WIDTH          1u

/* 读模式与存放方式的取值。 */
#define RGA3_RD_MODE_RASTER              0u
#define RGA3_LAYOUT_SEMI_PLANAR          1u
#define RGA3_LAYOUT_INTERLEAVED          2u

/* 色彩转换模式的取值（Y2R 与 R2Y 共用一个字段）。 */
#define RGA3_CSC_601_LIMITED             0u
#define RGA3_CSC_709_LIMITED             1u
#define RGA3_CSC_601_FULL                2u
#define RGA3_CSC_2020_LIMITED            3u

/* ---- 窗口的基址、行距、块偏移与尺寸 ------------------------------------------------------------------------------ */

/* 基址占 31:4，低 4 位保留，即 16 字节对齐。 */
#define RGA3_WIN_BASE_ADDR_SHIFT         4u
#define RGA3_WIN_BASE_ADDR_WIDTH         28u

/* 行距的单位是字（4 字节），占 14:0，也就是 16 字节对齐后的字节数右移 2 位。 */
#define RGA3_WIN_STRIDE_SHIFT            0u
#define RGA3_WIN_STRIDE_WIDTH            15u

/* FBCD 块偏移：12:0 水平、28:16 垂直；光栅模式下写 0。 */
#define RGA3_WIN_FBC_XOFF_SHIFT          0u
#define RGA3_WIN_FBC_XOFF_WIDTH          13u
#define RGA3_WIN_FBC_YOFF_SHIFT          16u
#define RGA3_WIN_FBC_YOFF_WIDTH          13u

/* SRC_SIZE、ACT_SIZE、DST_SIZE：宽 12:0、高 28:16，各 13 位。 */
#define RGA3_WIN_SIZE_W_SHIFT            0u
#define RGA3_WIN_SIZE_W_WIDTH            13u
#define RGA3_WIN_SIZE_H_SHIFT            16u
#define RGA3_WIN_SIZE_H_WIDTH            13u

/* ACT_OFF：读入起点的 x 与 y，按源图方向。 */
#define RGA3_WIN_OFF_X_SHIFT             0u
#define RGA3_WIN_OFF_X_WIDTH             13u
#define RGA3_WIN_OFF_Y_SHIFT             16u
#define RGA3_WIN_OFF_Y_WIDTH             13u

/* SCL_FAC：低 16 位水平、高 16 位垂直。 */
#define RGA3_WIN_SCL_FAC_H_SHIFT         0u
#define RGA3_WIN_SCL_FAC_H_WIDTH         16u
#define RGA3_WIN_SCL_FAC_V_SHIFT         16u
#define RGA3_WIN_SCL_FAC_V_WIDTH         16u

/* ---- 叠加段 ------------------------------------------------------------------------------------------------------ */

/* OVLP_CTRL：bit0 为 1 表示 ABB（写回底层的地址），为 0 表示 ABC；bit2 是叠加
 * 的域（0 RGB，1 YUV）；bit4 是顶层 alpha 使能。 */
#define RGA3_OVLP_ABB_SHIFT              0u
#define RGA3_OVLP_ABB_WIDTH              1u
#define RGA3_OVLP_YUV_DOMAIN_SHIFT       2u
#define RGA3_OVLP_YUV_DOMAIN_WIDTH       1u
#define RGA3_OVLP_TOP_ALPHA_EN_SHIFT     4u
#define RGA3_OVLP_TOP_ALPHA_EN_WIDTH     1u

/* OVLP_OFF：顶层的目标起点，12:0 为 x、28:16 为 y。 */
#define RGA3_OVLP_OFF_X_SHIFT            0u
#define RGA3_OVLP_OFF_X_WIDTH            13u
#define RGA3_OVLP_OFF_Y_SHIFT            16u
#define RGA3_OVLP_OFF_Y_WIDTH            13u

/* 色键的两个寄存器：三个 10 位分量，9:0 为 Y 或 G、19:10 为 U 或 B、
 * 29:20 为 V 或 R。8 位格式的取值左移 2 位。 */
#define RGA3_OVLP_KEY_Y_SHIFT            0u
#define RGA3_OVLP_KEY_Y_WIDTH            10u
#define RGA3_OVLP_KEY_U_SHIFT            10u
#define RGA3_OVLP_KEY_U_WIDTH            10u
#define RGA3_OVLP_KEY_V_SHIFT            20u
#define RGA3_OVLP_KEY_V_WIDTH            10u

/* TOP_CTRL、BOT_CTRL：颜色与 alpha 的控制。 */
#define RGA3_OVLP_COLOR_MODE_SHIFT       0u
#define RGA3_OVLP_COLOR_MODE_WIDTH       1u
#define RGA3_OVLP_ALPHA_MODE_SHIFT       1u
#define RGA3_OVLP_ALPHA_MODE_WIDTH       1u
#define RGA3_OVLP_BLEND_MODE_SHIFT       2u
#define RGA3_OVLP_BLEND_MODE_WIDTH       2u
#define RGA3_OVLP_ALPHA_CAL_MODE_SHIFT   4u
#define RGA3_OVLP_ALPHA_CAL_MODE_WIDTH   1u
#define RGA3_OVLP_FACTOR_MODE_SHIFT      5u
#define RGA3_OVLP_FACTOR_MODE_WIDTH      3u
#define RGA3_OVLP_GLOBAL_ALPHA_SHIFT     16u
#define RGA3_OVLP_GLOBAL_ALPHA_WIDTH     8u

/* TOP_ALPHA、BOT_ALPHA：没有 color_mode 与 global_alpha，其余字段的位同上。 */
#define RGA3_ALPHA_MODE_SHIFT            1u
#define RGA3_ALPHA_MODE_WIDTH            1u
#define RGA3_ALPHA_BLEND_MODE_SHIFT      2u
#define RGA3_ALPHA_BLEND_MODE_WIDTH      2u
#define RGA3_ALPHA_CAL_MODE_SHIFT        4u
#define RGA3_ALPHA_CAL_MODE_WIDTH        1u
#define RGA3_ALPHA_FACTOR_MODE_SHIFT     5u
#define RGA3_ALPHA_FACTOR_MODE_WIDTH     3u

/* 两个控制寄存器的字段取值。 */
#define RGA3_COLOR_MODE_PREMULTIPLIED    0u    /* 预乘 */
#define RGA3_COLOR_MODE_STRAIGHT         1u    /* 不预乘 */
#define RGA3_ALPHA_MODE_PIXEL            0u    /* 取逐像素 alpha */
#define RGA3_ALPHA_MODE_INVERSE          1u    /* 取 255 减逐像素 alpha */
#define RGA3_BLEND_MODE_GLOBAL           0u
#define RGA3_BLEND_MODE_PIXEL            1u
#define RGA3_BLEND_MODE_PIXEL_TIMES_GLOBAL 2u
#define RGA3_ALPHA_CAL_SATURATE          0u
#define RGA3_ALPHA_CAL_NO_SATURATE       1u
#define RGA3_FACTOR_MODE_ZERO            0u
#define RGA3_FACTOR_MODE_ONE             1u    /* 1，即 256 */
#define RGA3_FACTOR_MODE_OTHER           2u
#define RGA3_FACTOR_MODE_ONE_MINUS_OTHER 3u
#define RGA3_FACTOR_MODE_SELF            4u

/* ---- 写出段 ------------------------------------------------------------------------------------------------------ */

/* WR_CTRL：写模式 [1:0]（0 光栅、1 FBCE、2 Tile8x8）、FBCE 稀疏位 2、像素格式
 * [7:4]、存放方式 [9:8]、10 位紧凑 10、10 位字节序 11、像素交换 12、
 * OUTSTANDING_MAX [18:13]、YC 交换 20。 */
#define RGA3_WR_MODE_SHIFT               0u
#define RGA3_WR_MODE_WIDTH               2u
#define RGA3_WR_FBCE_SPARSE_SHIFT        2u
#define RGA3_WR_FBCE_SPARSE_WIDTH        1u
#define RGA3_WR_PIC_FORMAT_SHIFT         4u
#define RGA3_WR_PIC_FORMAT_WIDTH         4u
#define RGA3_WR_LAYOUT_SHIFT             8u
#define RGA3_WR_LAYOUT_WIDTH             2u
#define RGA3_WR_COMPACT10_SHIFT          10u
#define RGA3_WR_COMPACT10_WIDTH          1u
#define RGA3_WR_ENDIAN10_SHIFT           11u
#define RGA3_WR_ENDIAN10_WIDTH           1u
#define RGA3_WR_PIX_SWAP_SHIFT           12u
#define RGA3_WR_PIX_SWAP_WIDTH           1u
#define RGA3_WR_OUTSTANDING_MAX_SHIFT    13u
#define RGA3_WR_OUTSTANDING_MAX_WIDTH    6u
#define RGA3_WR_YC_SWAP_SHIFT            20u
#define RGA3_WR_YC_SWAP_WIDTH            1u

#define RGA3_WR_MODE_RASTER              0u
#define RGA3_WR_OUTSTANDING_MAX_VALUE    0xFu

/* WR_VIR_STRIDE 占 14:0；WR_PL_VIR_STRIDE 占 16:0。两者单位都是字。 */
#define RGA3_WR_STRIDE_SHIFT             0u
#define RGA3_WR_STRIDE_WIDTH             15u
#define RGA3_WR_PL_STRIDE_SHIFT          0u
#define RGA3_WR_PL_STRIDE_WIDTH          17u

/* WR_Y_BASE、WR_U_BASE、WR_V_BASE 按 32 位写地址，注记 16 字节对齐。 */
#define RGA3_WR_BASE_ADDR_SHIFT          0u
#define RGA3_WR_BASE_ADDR_WIDTH          32u
