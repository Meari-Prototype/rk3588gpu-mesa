/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VID-D11V-RGA

/*
 * 由 48 个命令寄存器的值写一张提交写表。
 *
 * 表头固定为单元 7（RGA3）、格式 0x500、条目数 48、标志 0：命令段 0x100～0x1BC
 * 每个偏移都写，寄存器在作业之间保持上一次的值，少写一个就继承上一个作业的
 * 配置。条目按偏移升序，未定义的偏移写调用方给的值（调用方写 0）。
 *
 * 九个地址寄存器（窗口的 Y、U、V 基址与写出的三条）值非 0 时置
 * RKG_VID_REG_F_IOVA；值 0 时不置，因为 0 不是地址。哪九个由内核共享头的
 * 单元 7 地址表判定，两边不会各写一份。
 *
 * 写好之后按内核共享头的整表核对走一遍（预留区入参取 0、0）：结果与内核收到
 * 这张表时的结论相同，本地不通过就不必提交。
 */

#include <string.h>

#include "rga3.h"
#include "rga3_regs.h"
#include "video_wtab.h"

RKGPU_W_STATIC_ASSERT (RGA3_CMD_REG_COUNT == RKG_VID_VALID_RGA3_WRITABLE_COUNT,
                       "48 command registers match the kernel header");
RKGPU_W_STATIC_ASSERT (RGA3_CMD_REG_FIRST == RKG_VID_VALID_RGA3_REG_FIRST &&
                       RGA3_CMD_REG_LAST == RKG_VID_VALID_RGA3_REG_LAST,
                       "the command range matches the kernel header");

uint32_t
rga3_table_write (const uint32_t *values, RKG_VID_SUB_PRIV *table,
                  struct rga3_reject *why)
{
   RKG_VID_VALID_RES res;
   uint32_t          i;
   uint32_t          reg;
   uint32_t          value;

   if (values == NULL || table == NULL)
      return rga3_reject_set(why, RGA3_REJ_TABLE, "table", 0u);

   memset(table, 0, sizeof(*table));
   table->Magic = RKG_VID_SUB_PRIV_MAGIC;
   table->Version = RKG_VID_SUB_PRIV_VERSION;
   table->Unit = RKG_VID_SUB_UNIT_RGA3;
   table->Format = RKG_VID_SUB_FMT_RGA3;
   table->Flags = 0u;

   for (i = 0u; i < RGA3_CMD_REG_COUNT; i++) {
      reg = RGA3_CMD_REG_FIRST + i * RGA3_CMD_REG_STRIDE;
      value = values[i];
      table->Entry[i].Reg = (uint16_t)reg;
      table->Entry[i].Flags =
         (value != 0u && RkgVidValidAddrRga3(table->Format, reg) != 0u) ?
         RKG_VID_REG_F_IOVA : 0u;
      table->Entry[i].Value = value;
   }
   table->Count = (uint16_t)RGA3_CMD_REG_COUNT;

   if (RkgVidValidSubmit(table, table->Entry, RKG_VID_SUB_MAX_ENTRIES,
                         RKG_VID_SUB_UNIT_RGA3, 0ull, 0ull, &res) !=
       RKG_VID_VALID_OK)
      return rga3_reject_set(why, RGA3_REJ_TABLE,
                             res.Field != NULL ? res.Field : "entry.reg",
                             res.Value);

   return rga3_reject_set(why, RGA3_OK, NULL, 0u);
}
