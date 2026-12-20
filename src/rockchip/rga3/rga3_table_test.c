/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 由 48 个值写表（rga3_table.c）的主机单测。
 *
 * 48 个值取自参考实现第 6 节的 J1（NV12 1920×1080、BT.709 有限 → BGRA
 * 1280×720、输出不透明），逐条与脚本的输出相同，不由被测代码算出。
 *
 * 核对三件事：
 *   - 表的头：单元 7、格式 0x500、条目数 48、标志 0，magic 与版本取契约头的
 *     常量。
 *   - 条目：48 条、偏移从 0x100 升序到 0x1BC、值与原值相同；地址标志只在
 *     0x110、0x114、0x1B0 三条上（其余地址寄存器的值为 0）。
 *   - 本地整表核对：J1 通过；把预留的 0x1BC 改成 1 时回 table，字段
 *     entry.reserved_1bc，取值为 1。
 * 文档：VID-D11V-RGA
 */

#include <stdio.h>
#include <string.h>

#include "rga3.h"
#include "rga3_regs.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* J1 的 48 个值，按偏移 0x100～0x1BC 升序。 */
static const uint32_t j1_values[RGA3_CMD_REG_COUNT] = {
   0x05000501u,   /* 0x100 WIN0_RD_CTRL */
   0x00000000u,   /* 0x104 保留 */
   0x00000000u,   /* 0x108 保留 */
   0x00000000u,   /* 0x10C 保留 */
   0x10000000u,   /* 0x110 WIN0_Y_BASE */
   0x101FE000u,   /* 0x114 WIN0_U_BASE */
   0x00000000u,   /* 0x118 WIN0_V_BASE */
   0x000001E0u,   /* 0x11C WIN0_VIR_STRIDE */
   0x00000000u,   /* 0x120 WIN0_FBC_OFF */
   0x04400780u,   /* 0x124 WIN0_SRC_SIZE */
   0x00000000u,   /* 0x128 WIN0_ACT_OFF */
   0x04380780u,   /* 0x12C WIN0_ACT_SIZE */
   0x02D00500u,   /* 0x130 WIN0_DST_SIZE */
   0xAA97AAA0u,   /* 0x134 WIN0_SCL_FAC */
   0x000001E0u,   /* 0x138 WIN0_UV_VIR_STRIDE */
   0x00000000u,   /* 0x13C 保留 */
   0x00000000u,   /* 0x140 WIN1_RD_CTRL */
   0x00000000u,   /* 0x144 保留 */
   0x00000000u,   /* 0x148 保留 */
   0x00000000u,   /* 0x14C 保留 */
   0x00000000u,   /* 0x150 WIN1_Y_BASE */
   0x00000000u,   /* 0x154 WIN1_U_BASE */
   0x00000000u,   /* 0x158 WIN1_V_BASE */
   0x00000000u,   /* 0x15C WIN1_VIR_STRIDE */
   0x00000000u,   /* 0x160 WIN1_FBC_OFF */
   0x00000000u,   /* 0x164 WIN1_SRC_SIZE */
   0x00000000u,   /* 0x168 WIN1_ACT_OFF */
   0x00000000u,   /* 0x16C WIN1_ACT_SIZE */
   0x00000000u,   /* 0x170 WIN1_DST_SIZE */
   0x00000000u,   /* 0x174 WIN1_SCL_FAC */
   0x00000000u,   /* 0x178 WIN1_UV_VIR_STRIDE */
   0x00000000u,   /* 0x17C 保留 */
   0x00000000u,   /* 0x180 OVLP_CTRL */
   0x00000000u,   /* 0x184 OVLP_OFF */
   0x00000000u,   /* 0x188 OVLP_TOP_KEY_MIN */
   0x00000000u,   /* 0x18C OVLP_TOP_KEY_MAX */
   0x00000000u,   /* 0x190 OVLP_TOP_CTRL */
   0x00FF0000u,   /* 0x194 OVLP_BOT_CTRL */
   0x00000000u,   /* 0x198 OVLP_TOP_ALPHA */
   0x00000000u,   /* 0x19C OVLP_BOT_ALPHA */
   0x0001E664u,   /* 0x1A0 WR_CTRL */
   0x00000000u,   /* 0x1A4 WR_FBCE_CTRL */
   0x00000500u,   /* 0x1A8 WR_VIR_STRIDE */
   0x00000140u,   /* 0x1AC WR_PL_VIR_STRIDE */
   0x20000000u,   /* 0x1B0 WR_Y_BASE */
   0x00000000u,   /* 0x1B4 WR_U_BASE */
   0x00000000u,   /* 0x1B8 WR_V_BASE */
   0x00000000u,   /* 0x1BC 保留，必须为 0 */
};

/* 写 J1 的值，要求通过；顺带核对头与每一条。 */
static void
test_j1_table (void)
{
   RKG_VID_SUB_PRIV   table;
   struct rga3_reject why;
   uint32_t           i;

   CHECK(RGA3_CMD_REG_COUNT == 48u, "command register count %u",
         RGA3_CMD_REG_COUNT);
   CHECK(RGA3_CMD_REG_FIRST + (RGA3_CMD_REG_COUNT - 1u) * RGA3_CMD_REG_STRIDE ==
         RGA3_CMD_REG_LAST, "the command range does not end at 0x1BC");

   memset(&table, 0xEE, sizeof(table));
   memset(&why, 0xEE, sizeof(why));
   CHECK(rga3_table_write(j1_values, &table, &why) == RGA3_OK,
         "J1 was rejected: %s at %s", rga3_reason_text(why.reason),
         why.field != NULL ? why.field : "(null)");
   CHECK(why.reason == RGA3_OK, "J1 out reason %u", why.reason);
   CHECK(why.field == NULL, "J1 out field '%s'",
         why.field != NULL ? why.field : "(null)");
   CHECK(why.value == 0u, "J1 out value 0x%x", why.value);

   CHECK(table.Magic == RKG_VID_SUB_PRIV_MAGIC, "magic 0x%x", table.Magic);
   CHECK(table.Version == RKG_VID_SUB_PRIV_VERSION, "version %u",
         table.Version);
   CHECK(table.Unit == RKG_VID_SUB_UNIT_RGA3, "unit %u", table.Unit);
   CHECK(table.Format == RKG_VID_SUB_FMT_RGA3, "format 0x%x", table.Format);
   CHECK(table.Count == RGA3_CMD_REG_COUNT, "count %u", table.Count);
   CHECK(table.Flags == 0u, "flags 0x%x", table.Flags);

   for (i = 0u; i < RGA3_CMD_REG_COUNT; i++) {
      uint32_t reg = RGA3_CMD_REG_FIRST + i * RGA3_CMD_REG_STRIDE;
      uint32_t expect_flags =
         (i == 4u || i == 5u || i == 44u) ? RKG_VID_REG_F_IOVA : 0u;

      CHECK(table.Entry[i].Reg == reg, "entry %u: reg 0x%x, expected 0x%x", i,
            table.Entry[i].Reg, reg);
      CHECK(table.Entry[i].Value == j1_values[i],
            "entry %u (0x%x): value 0x%x, expected 0x%x", i, reg,
            table.Entry[i].Value, j1_values[i]);
      CHECK(table.Entry[i].Flags == expect_flags,
            "entry %u (0x%x): flags 0x%x, expected 0x%x", i, reg,
            table.Entry[i].Flags, expect_flags);
   }

   /* 偏移严格升序，且九个地址寄存器只在值为 0 时不带地址标志。 */
   for (i = 1u; i < RGA3_CMD_REG_COUNT; i++)
      CHECK(table.Entry[i - 1u].Reg < table.Entry[i].Reg, "entry %u not ascending",
            i);
   CHECK(table.Entry[6].Reg == RGA3_R_WIN0_V_BASE &&
         table.Entry[6].Value == 0u && table.Entry[6].Flags == 0u,
         "the zero V base carries a flag");
   CHECK(table.Entry[45].Reg == RGA3_R_WR_U_BASE &&
         table.Entry[45].Flags == 0u, "the zero U base carries a flag");
   CHECK(table.Entry[46].Reg == RGA3_R_WR_V_BASE &&
         table.Entry[46].Flags == 0u, "the zero V base carries a flag");
}

/* 预留的 0x1BC 写 1：本地整表核对拒绝，字段与取值来自内核共享头。 */
static void
test_reserved_1bc (void)
{
   uint32_t           values[RGA3_CMD_REG_COUNT];
   RKG_VID_SUB_PRIV   table;
   struct rga3_reject why;

   memcpy(values, j1_values, sizeof(values));
   values[RGA3_CMD_REG_COUNT - 1u] = 1u;

   memset(&table, 0, sizeof(table));
   memset(&why, 0, sizeof(why));
   CHECK(rga3_table_write(values, &table, &why) == RGA3_REJ_TABLE,
         "a nonzero 0x1bc was accepted");
   CHECK(why.reason == RGA3_REJ_TABLE, "out reason %u", why.reason);
   CHECK(why.field != NULL && strcmp(why.field, "entry.reserved_1bc") == 0,
         "field '%s', expected 'entry.reserved_1bc'",
         why.field != NULL ? why.field : "(null)");
   CHECK(why.value == 1u, "value 0x%x, expected 1", why.value);
}

/* 没有输出参数时同样写表并返回结果。 */
static void
test_without_out_parameter (void)
{
   RKG_VID_SUB_PRIV table;

   CHECK(rga3_table_write(j1_values, &table, NULL) == RGA3_OK,
         "J1 without an out parameter");
   CHECK(table.Count == RGA3_CMD_REG_COUNT, "count %u", table.Count);
}

int
main (void)
{
   test_j1_table();
   test_reserved_1bc();
   test_without_out_parameter();

   if (failures) {
      printf("rga3_table: %d failed\n", failures);
      return 1;
   }
   printf("rga3_table: all passed\n");
   return 0;
}
