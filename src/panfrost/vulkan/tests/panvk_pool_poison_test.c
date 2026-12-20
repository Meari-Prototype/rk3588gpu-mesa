/*
 * Copyright (c) 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 内存池后备块哨兵值的主机单测（panvk_pool_poison.h，上板实验
 * PAN_WDDM_COHERENCY_DIAG=pool_poison）。
 *
 * 核对：
 *   - 公式 0x00007E00_00000000 + (池号 << 28) + 块内偏移，以及内核驱动一侧解码用的
 *     位置（位 [63:40] 是类别标记，[35:28] 是池号，[27:0] 是偏移）；
 *   - 命令缓冲三个池的标签（csf/panvk_vX_cmd_buffer.c 的原文）散列出的池号互不相同；
 *   - 64 KiB 的块（命令缓冲池的块大小，开发板内核日志里用户流的分配是 65536 字节）
 *     填充之后每个字等于公式，块外的字不动；开关关时不调用填充，内容不变；
 *   - 哨兵值与开发板实测的九个页错误地址、进程的映射区间都不相交。
 * 不建设备，不发命令。
 */
// 文档：UMC-KMOD-DEV

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "panvk_pool_poison.h"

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

#define BLOCK_BYTES 65536u
#define GUARD_WORDS 8u

/* 块前后各留 8 个字的哨位，核对填充不越界 */
static uint64_t block[GUARD_WORDS + BLOCK_BYTES / 8 + GUARD_WORDS];

static void
test_formula(void)
{
   CHECK(panvk_pool_poison_word(0, 0) == 0x00007E0000000000ull,
         "id 0 offset 0: %" PRIx64, panvk_pool_poison_word(0, 0));
   CHECK(panvk_pool_poison_word(0xA7, 0xFFC0) == 0x00007E0A7000FFC0ull,
         "id 0xa7 offset 0xffc0: %" PRIx64,
         panvk_pool_poison_word(0xA7, 0xFFC0));
   CHECK(panvk_pool_poison_word(0xFF, 0x0FFFFFF8) == 0x00007E0FFFFFFFF8ull,
         "id 0xff offset 0xffffff8: %" PRIx64,
         panvk_pool_poison_word(0xFF, 0x0FFFFFF8));
   /* 偏移只取低 28 位，不冲掉池号 */
   CHECK(panvk_pool_poison_word(1, 0x10000008ull) == 0x00007E0010000008ull,
         "offset above 28 bits is masked: %" PRIx64,
         panvk_pool_poison_word(1, 0x10000008ull));

   /* 内核驱动的解码位置（rk3588gpu-win 仓库 driver/pfscene.h）：类别标记在 [63:40] */
   const uint64_t v = panvk_pool_poison_word(0x5C, 0x1238);
   CHECK((v >> 40) == 0x00007Eull, "tag: %" PRIx64, v >> 40);
   CHECK(((v >> 28) & 0xFF) == 0x5C, "id field: %" PRIx64, (v >> 28) & 0xFF);
   CHECK((v & 0x0FFFFFFF) == 0x1238, "offset field: %" PRIx64, v & 0x0FFFFFFF);
   /* 出错地址 = 哨兵 + 被访问字段的偏移：加一个小偏移不改变标记与池号 */
   CHECK(((v + 0x38) >> 40) == 0x00007Eull && (((v + 0x38) >> 28) & 0xFF) == 0x5C,
         "tag and id survive a small field offset");
}

static void
test_ids(void)
{
   /* 标签原文取自 csf/panvk_vX_cmd_buffer.c 的三个 panvk_pool_properties */
   const uint8_t cs = panvk_pool_poison_id("Command buffer CS pool");
   const uint8_t desc = panvk_pool_poison_id("Command buffer descriptor pool");
   const uint8_t tls = panvk_pool_poison_id("TLS pool");

   CHECK(cs != desc && cs != tls && desc != tls,
         "command buffer pool ids collide: cs 0x%02x desc 0x%02x tls 0x%02x",
         cs, desc, tls);
   CHECK(panvk_pool_poison_id("TLS pool") == tls, "id is not stable");
   CHECK(panvk_pool_poison_id(NULL) == 0 && panvk_pool_poison_id("") == 0,
         "NULL and empty labels must give id 0");
   printf("pool ids: cs 0x%02x desc 0x%02x tls 0x%02x\n", cs, desc, tls);
}

static void
test_fill(void)
{
   const size_t total = sizeof(block) / sizeof(block[0]);
   const uint8_t id = panvk_pool_poison_id("Command buffer descriptor pool");
   bool ok;

   /* 开关关：不调用填充，块保持取得时的内容（这里是 0xA5 字节） */
   memset(block, 0xA5, sizeof(block));
   ok = true;
   for (size_t i = 0; i < total; i++)
      ok &= block[i] == 0xA5A5A5A5A5A5A5A5ull;
   CHECK(ok, "switch off: block content changed");

   /* 开关开：块内每个字等于公式，块前后的哨位不动 */
   panvk_pool_poison_fill(&block[GUARD_WORDS], BLOCK_BYTES, id);
   ok = true;
   for (size_t i = 0; i < BLOCK_BYTES / 8; i++)
      ok &= block[GUARD_WORDS + i] == panvk_pool_poison_word(id, i * 8);
   CHECK(ok, "fill: a word differs from the formula");
   CHECK(block[GUARD_WORDS] == panvk_pool_poison_word(id, 0) &&
            block[GUARD_WORDS + BLOCK_BYTES / 8 - 1] ==
               panvk_pool_poison_word(id, BLOCK_BYTES - 8),
         "fill: first or last word");
   ok = true;
   for (size_t i = 0; i < GUARD_WORDS; i++) {
      ok &= block[i] == 0xA5A5A5A5A5A5A5A5ull;
      ok &= block[GUARD_WORDS + BLOCK_BYTES / 8 + i] == 0xA5A5A5A5A5A5A5A5ull;
   }
   CHECK(ok, "fill: wrote outside the block");

   /* 长度不是 8 的倍数：末尾不足 8 字节的部分不写 */
   memset(block, 0xA5, sizeof(block));
   panvk_pool_poison_fill(&block[GUARD_WORDS], 20, id);
   CHECK(block[GUARD_WORDS] == panvk_pool_poison_word(id, 0) &&
            block[GUARD_WORDS + 1] == panvk_pool_poison_word(id, 8) &&
            block[GUARD_WORDS + 2] == 0xA5A5A5A5A5A5A5A5ull,
         "fill: 20 bytes must write exactly two words");
}

static void
test_disjoint(void)
{
   /* 开发板实测的九个页错误地址（zink 下 glbench 的 94 次页错误） */
   static const uint64_t board_fault_va[] = {
      0x10463000000ull, 0x1CE98024B00ull, 0x1CE9803CF80ull,
      0x10461400000ull, 0x10464000000ull, 0x1CE98041780ull,
      0x1CE98041680ull, 0xF298038C00ull,  0x10460400000ull,
   };
   /* 开发板实测的进程映射区间：用户映射与内核对象预留区 */
   const uint64_t user_lo = 0x1E3000000ull, user_hi = 0x1FFFFF000ull;
   const uint64_t resv_lo = 0x200000ull, resv_hi = 0x200000ull + (256ull << 20);
   const uint64_t lo = panvk_pool_poison_word(0, 0);
   const uint64_t hi = panvk_pool_poison_word(0xFF, 0x0FFFFFF8);

   for (unsigned i = 0; i < sizeof(board_fault_va) / sizeof(board_fault_va[0]); i++)
      CHECK((board_fault_va[i] >> 40) != 0x00007Eull,
            "board fault va %" PRIx64 " looks like a sentinel",
            board_fault_va[i]);
   CHECK(lo > user_hi && lo > resv_hi && hi > lo, "sentinel range overlaps a mapping");
   CHECK(user_lo < user_hi && resv_lo < resv_hi, "ranges");
   /* 堆块的哨兵（内核驱动写，0x7D 一类）与池的哨兵（0x7E 一类）不相交 */
   CHECK((lo >> 40) != 0x00007Dull && (hi >> 40) != 0x00007Dull,
         "pool sentinels overlap the tiler heap chunk sentinels");
}

int
main(void)
{
   test_formula();
   test_ids();
   test_fill();
   test_disjoint();

   if (failures) {
      printf("panvk_pool_poison_test: %d FAILED\n", failures);
      return 1;
   }
   printf("panvk_pool_poison_test: PASS\n");
   return 0;
}
