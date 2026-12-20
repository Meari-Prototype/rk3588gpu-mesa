/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 平铺器上下文复位三条 STORE_MULTIPLE 的写入范围（上游 get_tiler_desc）。
 *
 * 待核的疑点：偏移 96 那条 STORE_MULTIPLE 是否写出 128 字节的平铺器上下文之外。一个
 * TILER_CONTEXT 描述符是 32 个字、128 字节（genxml 的 mali_tiler_context_packed 是
 * opaque[32]）。get_tiler_desc 发三条：
 *   偏移 0  → BITFIELD_MASK(16)，16 个字
 *   偏移 64 → BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6)
 *   偏移 96 → 同一掩码
 * BITFIELD_RANGE(b, count) 是"从第 b 位起 count 位"，所以第二条与第三条的掩码是
 * 第 0、1、10～15 位，共 8 个字（0xfc03），不是 9 个：疑点来自把掩码当"位号即字偏移"
 * 读——那样最后 6 个字落在字节 136～159，确实越界。
 *
 * 掩码的布局按开发板实测：选出的寄存器依次写到从偏移量起的连续字上（见
 * panvk_cs_eval.h 的说明，实测出处 rk3588gpu-win/docs/vulkan/raster/fill-mode/
 * design.md）。据此三条写的是：
 *   偏移 0  → 字 0～15（字节 0～63）
 *   偏移 64 → 字 16～23（字节 64～95，genxml 要求为 0 的那一段）
 *   偏移 96 → 字 24～31（字节 96～127，private state）
 * 末字正好落在字节 124～127，一个字节都不越出上下文。
 *
 * 本用例按 get_tiler_desc 的取值原样发这三条，用主机上的命令流求值器测出实际写到
 * 哪个字节：0～127 全写、128 起一个字节都不动，且上下文里每个字落的是哪个暂存字。
 *
 * 只编 PAN_ARCH=10 一份，只在 x64 host 跑。
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "genxml/cs_builder.h"
#include "panvk_cs_eval.h"
#include "util/macros.h"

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

/* 一个 TILER_CONTEXT 描述符：32 个字、128 字节；后面再留一块当"紧随其后的分配" */
#define CTX_BYTES 128u
#define AFTER_BYTES 64u
#define POISON_BYTE 0xa5u

/* 与 get_tiler_desc 相同的寄存器分配：地址寄存器 40（IDVS SR TILER_CTX），暂存
 * 0～15 号从 66 起。 */
#define CTX_ADDR 0x1fffc6140ull
#define ADDR_REG 40u
#define DATA_REG 66u
#define MAX_OUTPUT_SIZE 64u

/* get_tiler_desc 里 0 号对是 0（复位分块表）、2、3、5 号字来自模板、6～9 号字来自
 * 子队列上下文（tiler_heap 与 geom_buf）、10～15 号字清零。这里给一组可区分的值，
 * 数值与真实模板无关，只看落在哪个字上。 */
static uint32_t
tuple_word(unsigned i)
{
   if (i <= 1 || i >= 10)
      return 0;

   return 0x1000u + i;
}

/* 掩码选中的暂存字，按落字的次序 */
static const unsigned store_sel[] = { 0, 1, 10, 11, 12, 13, 14, 15 };

static unsigned
build_stores(uint64_t *out)
{
   struct cs_builder b;
   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
   };
   const struct cs_buffer buffer = {
      .cpu = out,
      .gpu = 0x0,
      .capacity = MAX_OUTPUT_SIZE,
   };

   memset(out, 0, MAX_OUTPUT_SIZE * sizeof(*out));
   cs_builder_init(&b, &conf, buffer);

   const struct cs_index data = cs_reg_tuple(&b, DATA_REG, 16);
   const struct cs_index addr = cs_reg64(&b, ADDR_REG);

   cs_move64_to(&b, addr, CTX_ADDR);
   for (unsigned i = 0; i < 16; i++)
      cs_move32_to(&b, cs_reg32(&b, DATA_REG + i), tuple_word(i));

   /* get_tiler_desc 的三条，掩码与偏移逐字相同 */
   cs_store(&b, data, addr, BITFIELD_MASK(16), 0);
   cs_store(&b, data, addr, BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6), 64);
   cs_store(&b, data, addr, BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6), 96);
   cs_flush_stores(&b);

   const bool valid = cs_is_valid(&b);

   cs_end(&b);
   const unsigned count = valid ? b.root_chunk.size : 0;

   cs_builder_fini(&b);
   return count;
}

static uint32_t
rd32(const uint8_t *p)
{
   uint32_t v;

   memcpy(&v, p, sizeof(v));

   return v;
}

int
main(void)
{
   static uint64_t instrs[MAX_OUTPUT_SIZE];
   uint8_t mem[CTX_BYTES + AFTER_BYTES];
   struct panvk_cs_eval eval;
   const uint32_t mask_16 = BITFIELD_MASK(16);
   const uint32_t mask_8 =
      BITFIELD_RANGE(0, 2) | BITFIELD_RANGE(10, 6);
   unsigned count;

   /* 掩码先钉死：疑点成立与否取决于它是 8 个字还是 9 个字 */
   CHECK(mask_16 == 0xffffu, "the 16-word mask is 0x%x, want 0xffff", mask_16);
   CHECK(mask_8 == 0xfc03u, "the store mask is 0x%x, want 0xfc03 (8 words: "
         "bits 0, 1 and 10..15)", mask_8);
   CHECK(util_bitcount(mask_8) == 8, "the store mask selects %u words, want 8",
         util_bitcount(mask_8));

   count = build_stores(instrs);
   CHECK(count != 0, "the builder rejected the stream");

   memset(mem, POISON_BYTE, sizeof(mem));

   panvk_cs_eval_init(&eval);
   if (!panvk_cs_eval_add_mem(&eval, CTX_ADDR, mem, sizeof(mem)) ||
       !panvk_cs_eval_run(&eval, instrs, count)) {
      printf("FAIL tiler ctx stores: %s\n",
             eval.error ? eval.error : "(no reason)");
      return 1;
   }

   /* 上下文里每个字：字 0～15 来自第一条，字 16～23 来自第二条，字 24～31 来自
    * 第三条（后写的盖住先写的）。 */
   for (unsigned w = 0; w < 16; w++) {
      CHECK(rd32(&mem[w * 4]) == tuple_word(w),
            "word %u is 0x%08x, want the template word 0x%08x", w,
            rd32(&mem[w * 4]), tuple_word(w));
   }
   for (unsigned w = 16; w < 32; w++) {
      const uint32_t want = tuple_word(store_sel[w - 16]);

      CHECK(rd32(&mem[w * 4]) == want,
            "word %u is 0x%08x, want 0x%08x (scratch %u, offset %u store)", w,
            rd32(&mem[w * 4]), want, store_sel[w - 16],
            w < 24 ? 64u : 96u);
   }

   /* 结论：一个字节都不越出 128 字节的上下文 */
   for (unsigned i = CTX_BYTES; i < sizeof(mem); i++) {
      CHECK(mem[i] == POISON_BYTE,
            "byte +0x%x past the %u-byte tiler context was written: 0x%02x", i,
            CTX_BYTES, mem[i]);
   }

   if (failures == 0) {
      printf("panvk_tiler_ctx_store: the three stores fill all %u bytes of the "
             "tiler context and write nothing past it\n", CTX_BYTES);
      return 0;
   }

   printf("panvk_tiler_ctx_store: %d checks failed\n", failures);
   return 1;
}
