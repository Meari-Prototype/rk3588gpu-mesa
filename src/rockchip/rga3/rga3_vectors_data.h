/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * RGA3 写表库单测的向量数据。由 rga3_vectors_import.py 生成，不手工修改。
 *
 * 生成命令（在 mesa 源树根运行；加 --check 只比较不写文件）：
 *   python -I src/rockchip/rga3/rga3_vectors_import.py \
 *       --input rga3_lib_ref.out.txt \
 *       --output src/rockchip/rga3/rga3_vectors_data.h
 *
 * 输入文件的 SHA-256：d206c710a32e590711e6ff67a29346f5011fe777922be540f10149245e505cee
 *
 * 两组数据的来源是参考脚本的第 6、7 节：七张完整写表（J1～J7）的
 * 每条偏移、标志与值，26 个核对用例的原因短词与字段名。求值不在这里
 * 进行，单测只比较。
 */
#pragma once

#include <stdint.h>

#define RGA3_VECTOR_TABLE_COUNT 7u
#define RGA3_VECTOR_ENTRY_COUNT 48u
#define RGA3_VECTOR_VERDICT_COUNT 26u

/* 一条写表条目：寄存器偏移、地址标志、32 位取值。寄存器名只作
 * 注释，单测按偏移核对。 */
struct rga3_vector_entry {
   uint32_t offset;
   uint32_t flags;
   uint32_t value;
};

struct rga3_vector_table {
   const char *name;
   struct rga3_vector_entry entries[RGA3_VECTOR_ENTRY_COUNT];
};

static const struct rga3_vector_table
   rga3_vector_tables[RGA3_VECTOR_TABLE_COUNT] = {
   { .name = "J1 nv12 1920x1080 bt709L -> bgra 1280x720 opaque",
     .entries = {
        { 0x100u, 0u, 0x05000501u },   /* WIN0_RD_CTRL */
        { 0x104u, 0u, 0x00000000u },   /* reserved */
        { 0x108u, 0u, 0x00000000u },   /* reserved */
        { 0x10Cu, 0u, 0x00000000u },   /* reserved */
        { 0x110u, 1u, 0x10000000u },   /* WIN0_Y_BASE */
        { 0x114u, 1u, 0x101FE000u },   /* WIN0_U_BASE */
        { 0x118u, 0u, 0x00000000u },   /* WIN0_V_BASE */
        { 0x11Cu, 0u, 0x000001E0u },   /* WIN0_VIR_STRIDE */
        { 0x120u, 0u, 0x00000000u },   /* WIN0_FBC_OFF */
        { 0x124u, 0u, 0x04400780u },   /* WIN0_SRC_SIZE */
        { 0x128u, 0u, 0x00000000u },   /* WIN0_ACT_OFF */
        { 0x12Cu, 0u, 0x04380780u },   /* WIN0_ACT_SIZE */
        { 0x130u, 0u, 0x02D00500u },   /* WIN0_DST_SIZE */
        { 0x134u, 0u, 0xAA97AAA0u },   /* WIN0_SCL_FAC */
        { 0x138u, 0u, 0x000001E0u },   /* WIN0_UV_VIR_STRIDE */
        { 0x13Cu, 0u, 0x00000000u },   /* reserved */
        { 0x140u, 0u, 0x00000000u },   /* WIN1_RD_CTRL */
        { 0x144u, 0u, 0x00000000u },   /* reserved */
        { 0x148u, 0u, 0x00000000u },   /* reserved */
        { 0x14Cu, 0u, 0x00000000u },   /* reserved */
        { 0x150u, 0u, 0x00000000u },   /* WIN1_Y_BASE */
        { 0x154u, 0u, 0x00000000u },   /* WIN1_U_BASE */
        { 0x158u, 0u, 0x00000000u },   /* WIN1_V_BASE */
        { 0x15Cu, 0u, 0x00000000u },   /* WIN1_VIR_STRIDE */
        { 0x160u, 0u, 0x00000000u },   /* WIN1_FBC_OFF */
        { 0x164u, 0u, 0x00000000u },   /* WIN1_SRC_SIZE */
        { 0x168u, 0u, 0x00000000u },   /* WIN1_ACT_OFF */
        { 0x16Cu, 0u, 0x00000000u },   /* WIN1_ACT_SIZE */
        { 0x170u, 0u, 0x00000000u },   /* WIN1_DST_SIZE */
        { 0x174u, 0u, 0x00000000u },   /* WIN1_SCL_FAC */
        { 0x178u, 0u, 0x00000000u },   /* WIN1_UV_VIR_STRIDE */
        { 0x17Cu, 0u, 0x00000000u },   /* reserved */
        { 0x180u, 0u, 0x00000000u },   /* OVLP_CTRL */
        { 0x184u, 0u, 0x00000000u },   /* OVLP_OFF */
        { 0x188u, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MIN */
        { 0x18Cu, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MAX */
        { 0x190u, 0u, 0x00000000u },   /* OVLP_TOP_CTRL */
        { 0x194u, 0u, 0x00FF0000u },   /* OVLP_BOT_CTRL */
        { 0x198u, 0u, 0x00000000u },   /* OVLP_TOP_ALPHA */
        { 0x19Cu, 0u, 0x00000000u },   /* OVLP_BOT_ALPHA */
        { 0x1A0u, 0u, 0x0001E664u },   /* WR_CTRL */
        { 0x1A4u, 0u, 0x00000000u },   /* WR_FBCE_CTRL */
        { 0x1A8u, 0u, 0x00000500u },   /* WR_VIR_STRIDE */
        { 0x1ACu, 0u, 0x00000140u },   /* WR_PL_VIR_STRIDE */
        { 0x1B0u, 1u, 0x20000000u },   /* WR_Y_BASE */
        { 0x1B4u, 0u, 0x00000000u },   /* WR_U_BASE */
        { 0x1B8u, 0u, 0x00000000u },   /* WR_V_BASE */
        { 0x1BCu, 0u, 0x00000000u },   /* reserved */
     } },
   { .name = "J2 nv12 1280x720 bt601L -> nv12 640x360 same cs",
     .entries = {
        { 0x100u, 0u, 0x00000501u },   /* WIN0_RD_CTRL */
        { 0x104u, 0u, 0x00000000u },   /* reserved */
        { 0x108u, 0u, 0x00000000u },   /* reserved */
        { 0x10Cu, 0u, 0x00000000u },   /* reserved */
        { 0x110u, 1u, 0x10400000u },   /* WIN0_Y_BASE */
        { 0x114u, 1u, 0x104F0000u },   /* WIN0_U_BASE */
        { 0x118u, 0u, 0x00000000u },   /* WIN0_V_BASE */
        { 0x11Cu, 0u, 0x00000140u },   /* WIN0_VIR_STRIDE */
        { 0x120u, 0u, 0x00000000u },   /* WIN0_FBC_OFF */
        { 0x124u, 0u, 0x02D00500u },   /* WIN0_SRC_SIZE */
        { 0x128u, 0u, 0x00000000u },   /* WIN0_ACT_OFF */
        { 0x12Cu, 0u, 0x02D00500u },   /* WIN0_ACT_SIZE */
        { 0x130u, 0u, 0x01680280u },   /* WIN0_DST_SIZE */
        { 0x134u, 0u, 0x7FD37FE7u },   /* WIN0_SCL_FAC */
        { 0x138u, 0u, 0x00000140u },   /* WIN0_UV_VIR_STRIDE */
        { 0x13Cu, 0u, 0x00000000u },   /* reserved */
        { 0x140u, 0u, 0x00000000u },   /* WIN1_RD_CTRL */
        { 0x144u, 0u, 0x00000000u },   /* reserved */
        { 0x148u, 0u, 0x00000000u },   /* reserved */
        { 0x14Cu, 0u, 0x00000000u },   /* reserved */
        { 0x150u, 0u, 0x00000000u },   /* WIN1_Y_BASE */
        { 0x154u, 0u, 0x00000000u },   /* WIN1_U_BASE */
        { 0x158u, 0u, 0x00000000u },   /* WIN1_V_BASE */
        { 0x15Cu, 0u, 0x00000000u },   /* WIN1_VIR_STRIDE */
        { 0x160u, 0u, 0x00000000u },   /* WIN1_FBC_OFF */
        { 0x164u, 0u, 0x00000000u },   /* WIN1_SRC_SIZE */
        { 0x168u, 0u, 0x00000000u },   /* WIN1_ACT_OFF */
        { 0x16Cu, 0u, 0x00000000u },   /* WIN1_ACT_SIZE */
        { 0x170u, 0u, 0x00000000u },   /* WIN1_DST_SIZE */
        { 0x174u, 0u, 0x00000000u },   /* WIN1_SCL_FAC */
        { 0x178u, 0u, 0x00000000u },   /* WIN1_UV_VIR_STRIDE */
        { 0x17Cu, 0u, 0x00000000u },   /* reserved */
        { 0x180u, 0u, 0x00000004u },   /* OVLP_CTRL */
        { 0x184u, 0u, 0x00000000u },   /* OVLP_OFF */
        { 0x188u, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MIN */
        { 0x18Cu, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MAX */
        { 0x190u, 0u, 0x00000000u },   /* OVLP_TOP_CTRL */
        { 0x194u, 0u, 0x00FF0000u },   /* OVLP_BOT_CTRL */
        { 0x198u, 0u, 0x00000000u },   /* OVLP_TOP_ALPHA */
        { 0x19Cu, 0u, 0x00000000u },   /* OVLP_BOT_ALPHA */
        { 0x1A0u, 0u, 0x0001E504u },   /* WR_CTRL */
        { 0x1A4u, 0u, 0x00000000u },   /* WR_FBCE_CTRL */
        { 0x1A8u, 0u, 0x000000A0u },   /* WR_VIR_STRIDE */
        { 0x1ACu, 0u, 0x000000A0u },   /* WR_PL_VIR_STRIDE */
        { 0x1B0u, 1u, 0x20000000u },   /* WR_Y_BASE */
        { 0x1B4u, 1u, 0x20038400u },   /* WR_U_BASE */
        { 0x1B8u, 0u, 0x00000000u },   /* WR_V_BASE */
        { 0x1BCu, 0u, 0x00000000u },   /* reserved */
     } },
   { .name = "J3 bgra 640x480 -> nv12 1280x720 at (16,8) 1248x704, bt709L",
     .entries = {
        { 0x100u, 0u, 0x06A00661u },   /* WIN0_RD_CTRL */
        { 0x104u, 0u, 0x00000000u },   /* reserved */
        { 0x108u, 0u, 0x00000000u },   /* reserved */
        { 0x10Cu, 0u, 0x00000000u },   /* reserved */
        { 0x110u, 1u, 0x10800000u },   /* WIN0_Y_BASE */
        { 0x114u, 0u, 0x00000000u },   /* WIN0_U_BASE */
        { 0x118u, 0u, 0x00000000u },   /* WIN0_V_BASE */
        { 0x11Cu, 0u, 0x00000280u },   /* WIN0_VIR_STRIDE */
        { 0x120u, 0u, 0x00000000u },   /* WIN0_FBC_OFF */
        { 0x124u, 0u, 0x01E00280u },   /* WIN0_SRC_SIZE */
        { 0x128u, 0u, 0x00000000u },   /* WIN0_ACT_OFF */
        { 0x12Cu, 0u, 0x01E00280u },   /* WIN0_ACT_SIZE */
        { 0x130u, 0u, 0x02C004E0u },   /* WIN0_DST_SIZE */
        { 0x134u, 0u, 0xAE6D832Eu },   /* WIN0_SCL_FAC */
        { 0x138u, 0u, 0x00000280u },   /* WIN0_UV_VIR_STRIDE */
        { 0x13Cu, 0u, 0x00000000u },   /* reserved */
        { 0x140u, 0u, 0x00000000u },   /* WIN1_RD_CTRL */
        { 0x144u, 0u, 0x00000000u },   /* reserved */
        { 0x148u, 0u, 0x00000000u },   /* reserved */
        { 0x14Cu, 0u, 0x00000000u },   /* reserved */
        { 0x150u, 0u, 0x00000000u },   /* WIN1_Y_BASE */
        { 0x154u, 0u, 0x00000000u },   /* WIN1_U_BASE */
        { 0x158u, 0u, 0x00000000u },   /* WIN1_V_BASE */
        { 0x15Cu, 0u, 0x00000000u },   /* WIN1_VIR_STRIDE */
        { 0x160u, 0u, 0x00000000u },   /* WIN1_FBC_OFF */
        { 0x164u, 0u, 0x00000000u },   /* WIN1_SRC_SIZE */
        { 0x168u, 0u, 0x00000000u },   /* WIN1_ACT_OFF */
        { 0x16Cu, 0u, 0x00000000u },   /* WIN1_ACT_SIZE */
        { 0x170u, 0u, 0x00000000u },   /* WIN1_DST_SIZE */
        { 0x174u, 0u, 0x00000000u },   /* WIN1_SCL_FAC */
        { 0x178u, 0u, 0x00000000u },   /* WIN1_UV_VIR_STRIDE */
        { 0x17Cu, 0u, 0x00000000u },   /* reserved */
        { 0x180u, 0u, 0x00000004u },   /* OVLP_CTRL */
        { 0x184u, 0u, 0x00000000u },   /* OVLP_OFF */
        { 0x188u, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MIN */
        { 0x18Cu, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MAX */
        { 0x190u, 0u, 0x00000000u },   /* OVLP_TOP_CTRL */
        { 0x194u, 0u, 0x00FF0000u },   /* OVLP_BOT_CTRL */
        { 0x198u, 0u, 0x00000000u },   /* OVLP_TOP_ALPHA */
        { 0x19Cu, 0u, 0x00000000u },   /* OVLP_BOT_ALPHA */
        { 0x1A0u, 0u, 0x0001E504u },   /* WR_CTRL */
        { 0x1A4u, 0u, 0x00000000u },   /* WR_FBCE_CTRL */
        { 0x1A8u, 0u, 0x00000140u },   /* WR_VIR_STRIDE */
        { 0x1ACu, 0u, 0x00000140u },   /* WR_PL_VIR_STRIDE */
        { 0x1B0u, 1u, 0x20002810u },   /* WR_Y_BASE */
        { 0x1B4u, 1u, 0x200E2410u },   /* WR_U_BASE */
        { 0x1B8u, 0u, 0x00000000u },   /* WR_V_BASE */
        { 0x1BCu, 0u, 0x00000000u },   /* reserved */
     } },
   { .name = "J4 nv12 720x480 crop (8,4,704,472) bt601L -> rgba 472x704 rot90 + hflip",
     .entries = {
        { 0x100u, 0u, 0x01530501u },   /* WIN0_RD_CTRL */
        { 0x104u, 0u, 0x00000000u },   /* reserved */
        { 0x108u, 0u, 0x00000000u },   /* reserved */
        { 0x10Cu, 0u, 0x00000000u },   /* reserved */
        { 0x110u, 1u, 0x10C00000u },   /* WIN0_Y_BASE */
        { 0x114u, 1u, 0x10C5A000u },   /* WIN0_U_BASE */
        { 0x118u, 0u, 0x00000000u },   /* WIN0_V_BASE */
        { 0x11Cu, 0u, 0x000000C0u },   /* WIN0_VIR_STRIDE */
        { 0x120u, 0u, 0x00000000u },   /* WIN0_FBC_OFF */
        { 0x124u, 0u, 0x01E002D0u },   /* WIN0_SRC_SIZE */
        { 0x128u, 0u, 0x00040008u },   /* WIN0_ACT_OFF */
        { 0x12Cu, 0u, 0x01D802C0u },   /* WIN0_ACT_SIZE */
        { 0x130u, 0u, 0x02C001D8u },   /* WIN0_DST_SIZE */
        { 0x134u, 0u, 0x00000000u },   /* WIN0_SCL_FAC */
        { 0x138u, 0u, 0x000000C0u },   /* WIN0_UV_VIR_STRIDE */
        { 0x13Cu, 0u, 0x00000000u },   /* reserved */
        { 0x140u, 0u, 0x00000000u },   /* WIN1_RD_CTRL */
        { 0x144u, 0u, 0x00000000u },   /* reserved */
        { 0x148u, 0u, 0x00000000u },   /* reserved */
        { 0x14Cu, 0u, 0x00000000u },   /* reserved */
        { 0x150u, 0u, 0x00000000u },   /* WIN1_Y_BASE */
        { 0x154u, 0u, 0x00000000u },   /* WIN1_U_BASE */
        { 0x158u, 0u, 0x00000000u },   /* WIN1_V_BASE */
        { 0x15Cu, 0u, 0x00000000u },   /* WIN1_VIR_STRIDE */
        { 0x160u, 0u, 0x00000000u },   /* WIN1_FBC_OFF */
        { 0x164u, 0u, 0x00000000u },   /* WIN1_SRC_SIZE */
        { 0x168u, 0u, 0x00000000u },   /* WIN1_ACT_OFF */
        { 0x16Cu, 0u, 0x00000000u },   /* WIN1_ACT_SIZE */
        { 0x170u, 0u, 0x00000000u },   /* WIN1_DST_SIZE */
        { 0x174u, 0u, 0x00000000u },   /* WIN1_SCL_FAC */
        { 0x178u, 0u, 0x00000000u },   /* WIN1_UV_VIR_STRIDE */
        { 0x17Cu, 0u, 0x00000000u },   /* reserved */
        { 0x180u, 0u, 0x00000000u },   /* OVLP_CTRL */
        { 0x184u, 0u, 0x00000000u },   /* OVLP_OFF */
        { 0x188u, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MIN */
        { 0x18Cu, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MAX */
        { 0x190u, 0u, 0x00000000u },   /* OVLP_TOP_CTRL */
        { 0x194u, 0u, 0x00FF0000u },   /* OVLP_BOT_CTRL */
        { 0x198u, 0u, 0x00000000u },   /* OVLP_TOP_ALPHA */
        { 0x19Cu, 0u, 0x00000000u },   /* OVLP_BOT_ALPHA */
        { 0x1A0u, 0u, 0x0001F664u },   /* WR_CTRL */
        { 0x1A4u, 0u, 0x00000000u },   /* WR_FBCE_CTRL */
        { 0x1A8u, 0u, 0x000001E0u },   /* WR_VIR_STRIDE */
        { 0x1ACu, 0u, 0x00000078u },   /* WR_PL_VIR_STRIDE */
        { 0x1B0u, 1u, 0x20000000u },   /* WR_Y_BASE */
        { 0x1B4u, 0u, 0x00000000u },   /* WR_U_BASE */
        { 0x1B8u, 0u, 0x00000000u },   /* WR_V_BASE */
        { 0x1BCu, 0u, 0x00000000u },   /* reserved */
     } },
   { .name = "J5 bgra 1024x768 crop (10,20,800,600) -> bgra 800x600 bypass, alpha source",
     .entries = {
        { 0x100u, 0u, 0x00500661u },   /* WIN0_RD_CTRL */
        { 0x104u, 0u, 0x00000000u },   /* reserved */
        { 0x108u, 0u, 0x00000000u },   /* reserved */
        { 0x10Cu, 0u, 0x00000000u },   /* reserved */
        { 0x110u, 1u, 0x11000000u },   /* WIN0_Y_BASE */
        { 0x114u, 0u, 0x00000000u },   /* WIN0_U_BASE */
        { 0x118u, 0u, 0x00000000u },   /* WIN0_V_BASE */
        { 0x11Cu, 0u, 0x00000400u },   /* WIN0_VIR_STRIDE */
        { 0x120u, 0u, 0x00000000u },   /* WIN0_FBC_OFF */
        { 0x124u, 0u, 0x02700330u },   /* WIN0_SRC_SIZE */
        { 0x128u, 0u, 0x0014000Au },   /* WIN0_ACT_OFF */
        { 0x12Cu, 0u, 0x02580320u },   /* WIN0_ACT_SIZE */
        { 0x130u, 0u, 0x02580320u },   /* WIN0_DST_SIZE */
        { 0x134u, 0u, 0x00000000u },   /* WIN0_SCL_FAC */
        { 0x138u, 0u, 0x00000400u },   /* WIN0_UV_VIR_STRIDE */
        { 0x13Cu, 0u, 0x00000000u },   /* reserved */
        { 0x140u, 0u, 0x00000000u },   /* WIN1_RD_CTRL */
        { 0x144u, 0u, 0x00000000u },   /* reserved */
        { 0x148u, 0u, 0x00000000u },   /* reserved */
        { 0x14Cu, 0u, 0x00000000u },   /* reserved */
        { 0x150u, 0u, 0x00000000u },   /* WIN1_Y_BASE */
        { 0x154u, 0u, 0x00000000u },   /* WIN1_U_BASE */
        { 0x158u, 0u, 0x00000000u },   /* WIN1_V_BASE */
        { 0x15Cu, 0u, 0x00000000u },   /* WIN1_VIR_STRIDE */
        { 0x160u, 0u, 0x00000000u },   /* WIN1_FBC_OFF */
        { 0x164u, 0u, 0x00000000u },   /* WIN1_SRC_SIZE */
        { 0x168u, 0u, 0x00000000u },   /* WIN1_ACT_OFF */
        { 0x16Cu, 0u, 0x00000000u },   /* WIN1_ACT_SIZE */
        { 0x170u, 0u, 0x00000000u },   /* WIN1_DST_SIZE */
        { 0x174u, 0u, 0x00000000u },   /* WIN1_SCL_FAC */
        { 0x178u, 0u, 0x00000000u },   /* WIN1_UV_VIR_STRIDE */
        { 0x17Cu, 0u, 0x00000000u },   /* reserved */
        { 0x180u, 0u, 0x00000000u },   /* OVLP_CTRL */
        { 0x184u, 0u, 0x00000000u },   /* OVLP_OFF */
        { 0x188u, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MIN */
        { 0x18Cu, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MAX */
        { 0x190u, 0u, 0x00000000u },   /* OVLP_TOP_CTRL */
        { 0x194u, 0u, 0x00000000u },   /* OVLP_BOT_CTRL */
        { 0x198u, 0u, 0x00000000u },   /* OVLP_TOP_ALPHA */
        { 0x19Cu, 0u, 0x00000014u },   /* OVLP_BOT_ALPHA */
        { 0x1A0u, 0u, 0x0001E664u },   /* WR_CTRL */
        { 0x1A4u, 0u, 0x00000000u },   /* WR_FBCE_CTRL */
        { 0x1A8u, 0u, 0x00000320u },   /* WR_VIR_STRIDE */
        { 0x1ACu, 0u, 0x000000C8u },   /* WR_PL_VIR_STRIDE */
        { 0x1B0u, 1u, 0x20000000u },   /* WR_Y_BASE */
        { 0x1B4u, 0u, 0x00000000u },   /* WR_U_BASE */
        { 0x1B8u, 0u, 0x00000000u },   /* WR_V_BASE */
        { 0x1BCu, 0u, 0x00000000u },   /* reserved */
     } },
   { .name = "J6 two layers: nv12 1920x1080 bt709L -> bgrx 1920x1080; bgra 256x128 x2 at (100,900) alpha 0.5 pixel",
     .entries = {
        { 0x100u, 0u, 0x05500501u },   /* WIN0_RD_CTRL */
        { 0x104u, 0u, 0x00000000u },   /* reserved */
        { 0x108u, 0u, 0x00000000u },   /* reserved */
        { 0x10Cu, 0u, 0x00000000u },   /* reserved */
        { 0x110u, 1u, 0x10000000u },   /* WIN0_Y_BASE */
        { 0x114u, 1u, 0x101FE000u },   /* WIN0_U_BASE */
        { 0x118u, 0u, 0x00000000u },   /* WIN0_V_BASE */
        { 0x11Cu, 0u, 0x000001E0u },   /* WIN0_VIR_STRIDE */
        { 0x120u, 0u, 0x00000000u },   /* WIN0_FBC_OFF */
        { 0x124u, 0u, 0x04400780u },   /* WIN0_SRC_SIZE */
        { 0x128u, 0u, 0x00000000u },   /* WIN0_ACT_OFF */
        { 0x12Cu, 0u, 0x04380780u },   /* WIN0_ACT_SIZE */
        { 0x130u, 0u, 0x04380780u },   /* WIN0_DST_SIZE */
        { 0x134u, 0u, 0x00000000u },   /* WIN0_SCL_FAC */
        { 0x138u, 0u, 0x000001E0u },   /* WIN0_UV_VIR_STRIDE */
        { 0x13Cu, 0u, 0x00000000u },   /* reserved */
        { 0x140u, 0u, 0x00600661u },   /* WIN1_RD_CTRL */
        { 0x144u, 0u, 0x00000000u },   /* reserved */
        { 0x148u, 0u, 0x00000000u },   /* reserved */
        { 0x14Cu, 0u, 0x00000000u },   /* reserved */
        { 0x150u, 1u, 0x11400000u },   /* WIN1_Y_BASE */
        { 0x154u, 0u, 0x00000000u },   /* WIN1_U_BASE */
        { 0x158u, 0u, 0x00000000u },   /* WIN1_V_BASE */
        { 0x15Cu, 0u, 0x00000100u },   /* WIN1_VIR_STRIDE */
        { 0x160u, 0u, 0x00000000u },   /* WIN1_FBC_OFF */
        { 0x164u, 0u, 0x00800100u },   /* WIN1_SRC_SIZE */
        { 0x168u, 0u, 0x00000000u },   /* WIN1_ACT_OFF */
        { 0x16Cu, 0u, 0x00800100u },   /* WIN1_ACT_SIZE */
        { 0x170u, 0u, 0x00800200u },   /* WIN1_DST_SIZE */
        { 0x174u, 0u, 0x00007FBFu },   /* WIN1_SCL_FAC */
        { 0x178u, 0u, 0x00000100u },   /* WIN1_UV_VIR_STRIDE */
        { 0x17Cu, 0u, 0x00000000u },   /* reserved */
        { 0x180u, 0u, 0x00000010u },   /* OVLP_CTRL */
        { 0x184u, 0u, 0x03840064u },   /* OVLP_OFF */
        { 0x188u, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MIN */
        { 0x18Cu, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MAX */
        { 0x190u, 0u, 0x00800029u },   /* OVLP_TOP_CTRL */
        { 0x194u, 0u, 0x00FF0061u },   /* OVLP_BOT_CTRL */
        { 0x198u, 0u, 0x00000028u },   /* OVLP_TOP_ALPHA */
        { 0x19Cu, 0u, 0x00000060u },   /* OVLP_BOT_ALPHA */
        { 0x1A0u, 0u, 0x0001E664u },   /* WR_CTRL */
        { 0x1A4u, 0u, 0x00000000u },   /* WR_FBCE_CTRL */
        { 0x1A8u, 0u, 0x00000780u },   /* WR_VIR_STRIDE */
        { 0x1ACu, 0u, 0x000001E0u },   /* WR_PL_VIR_STRIDE */
        { 0x1B0u, 1u, 0x20000000u },   /* WR_Y_BASE */
        { 0x1B4u, 0u, 0x00000000u },   /* WR_U_BASE */
        { 0x1B8u, 0u, 0x00000000u },   /* WR_V_BASE */
        { 0x1BCu, 0u, 0x00000000u },   /* reserved */
     } },
   { .name = "J7 yuy2 720x480 bt601L -> bgra 1440x960 rot180",
     .entries = {
        { 0x100u, 0u, 0x01A62611u },   /* WIN0_RD_CTRL */
        { 0x104u, 0u, 0x00000000u },   /* reserved */
        { 0x108u, 0u, 0x00000000u },   /* reserved */
        { 0x10Cu, 0u, 0x00000000u },   /* reserved */
        { 0x110u, 1u, 0x11800000u },   /* WIN0_Y_BASE */
        { 0x114u, 0u, 0x00000000u },   /* WIN0_U_BASE */
        { 0x118u, 0u, 0x00000000u },   /* WIN0_V_BASE */
        { 0x11Cu, 0u, 0x00000168u },   /* WIN0_VIR_STRIDE */
        { 0x120u, 0u, 0x00000000u },   /* WIN0_FBC_OFF */
        { 0x124u, 0u, 0x01E002D0u },   /* WIN0_SRC_SIZE */
        { 0x128u, 0u, 0x00000000u },   /* WIN0_ACT_OFF */
        { 0x12Cu, 0u, 0x01E002D0u },   /* WIN0_ACT_SIZE */
        { 0x130u, 0u, 0x03C005A0u },   /* WIN0_DST_SIZE */
        { 0x134u, 0u, 0x7FDD7FE9u },   /* WIN0_SCL_FAC */
        { 0x138u, 0u, 0x00000168u },   /* WIN0_UV_VIR_STRIDE */
        { 0x13Cu, 0u, 0x00000000u },   /* reserved */
        { 0x140u, 0u, 0x00000000u },   /* WIN1_RD_CTRL */
        { 0x144u, 0u, 0x00000000u },   /* reserved */
        { 0x148u, 0u, 0x00000000u },   /* reserved */
        { 0x14Cu, 0u, 0x00000000u },   /* reserved */
        { 0x150u, 0u, 0x00000000u },   /* WIN1_Y_BASE */
        { 0x154u, 0u, 0x00000000u },   /* WIN1_U_BASE */
        { 0x158u, 0u, 0x00000000u },   /* WIN1_V_BASE */
        { 0x15Cu, 0u, 0x00000000u },   /* WIN1_VIR_STRIDE */
        { 0x160u, 0u, 0x00000000u },   /* WIN1_FBC_OFF */
        { 0x164u, 0u, 0x00000000u },   /* WIN1_SRC_SIZE */
        { 0x168u, 0u, 0x00000000u },   /* WIN1_ACT_OFF */
        { 0x16Cu, 0u, 0x00000000u },   /* WIN1_ACT_SIZE */
        { 0x170u, 0u, 0x00000000u },   /* WIN1_DST_SIZE */
        { 0x174u, 0u, 0x00000000u },   /* WIN1_SCL_FAC */
        { 0x178u, 0u, 0x00000000u },   /* WIN1_UV_VIR_STRIDE */
        { 0x17Cu, 0u, 0x00000000u },   /* reserved */
        { 0x180u, 0u, 0x00000000u },   /* OVLP_CTRL */
        { 0x184u, 0u, 0x00000000u },   /* OVLP_OFF */
        { 0x188u, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MIN */
        { 0x18Cu, 0u, 0x00000000u },   /* OVLP_TOP_KEY_MAX */
        { 0x190u, 0u, 0x00000000u },   /* OVLP_TOP_CTRL */
        { 0x194u, 0u, 0x00FF0000u },   /* OVLP_BOT_CTRL */
        { 0x198u, 0u, 0x00000000u },   /* OVLP_TOP_ALPHA */
        { 0x19Cu, 0u, 0x00000000u },   /* OVLP_BOT_ALPHA */
        { 0x1A0u, 0u, 0x0001E664u },   /* WR_CTRL */
        { 0x1A4u, 0u, 0x00000000u },   /* WR_FBCE_CTRL */
        { 0x1A8u, 0u, 0x000005A0u },   /* WR_VIR_STRIDE */
        { 0x1ACu, 0u, 0x00000168u },   /* WR_PL_VIR_STRIDE */
        { 0x1B0u, 1u, 0x20000000u },   /* WR_Y_BASE */
        { 0x1B4u, 0u, 0x00000000u },   /* WR_U_BASE */
        { 0x1B8u, 0u, 0x00000000u },   /* WR_V_BASE */
        { 0x1BCu, 0u, 0x00000000u },   /* reserved */
     } },
};

/* 一个核对用例：说明（与输入相同）、原因短词（通过与拒绝都用短词）、
 * 字段名（通过时为空串）。 */
struct rga3_vector_verdict {
   const char *name;
   const char *reason;
   const char *field;
};

static const struct rga3_vector_verdict
   rga3_vector_verdicts[RGA3_VECTOR_VERDICT_COUNT] = {
   { "out format P010", "format", "out.format" },
   { "out format R16G16B16A16_FLOAT", "format", "out.format" },
   { "in format AYUV", "format", "layer0.format" },
   { "in format P010", "format", "layer0.format" },
   { "out format YUY2 (write side has no YUY2 in the table)", "format", "out.format" },
   { "out pitch 5128 (not 16-aligned)", "pitch", "out.pitch" },
   { "in pitch 32784 (> 32768)", "pitch", "layer0.pitch" },
   { "in chroma address 0x10FF0008 (not 16-aligned)", "address", "layer0.c" },
   { "in luma address 0xFFE00000", "address", "layer0.y" },
   { "crop width 66 (< 68)", "size", "layer0.crop" },
   { "crop odd x 1 for nv12", "parity", "layer0.crop" },
   { "crop odd height 1079 for nv12", "parity", "layer0.crop" },
   { "downscale 1920 -> 239 (below 1/8)", "scale", "layer0.dst" },
   { "downscale 1920 -> 240 (exactly 1/8, allowed)", "ok", "" },
   { "upscale 80 -> 648 (above 8x)", "scale", "layer0.dst" },
   { "upscale 80 -> 647 (allowed)", "ok", "" },
   { "cs 709F (no mode)", "csc-mode", "layer0.cs" },
   { "out cs RGBL (limited RGB)", "rgb-range", "layer0.cs" },
   { "layer0 dst not equal to out rect", "rect", "layer0.dst" },
   { "out rect x 2 for bgra (8 bytes, not 16-aligned)", "align", "out.rect.x" },
   { "out rect x 4 for bgra (16 bytes, allowed)", "ok", "" },
   { "alpha source with nv12 input", "alpha", "job.out_alpha" },
   { "layer0 global alpha 128", "alpha", "layer0.alpha" },
   { "yuy2 input rot90", "rotation", "layer0.rotation" },
   { "output nv12 rect odd width 1279", "parity", "out.rect" },
   { "nv12 -> nv12 with 601L -> 709L (same domain, different cs)", "csc-same-domain", "layer0.cs" },
};
