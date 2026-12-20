/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 图像槽掩码与描述符表长度（pan_image_slots.h），主机单测。
 *
 * 纯函数，输入是槽号或一段槽。驱动的绑定与发射调用同一份。
 *
 * 取值 0、31、32、63、64：单个槽号（64 超出范围），以及从槽 0 起连续绑定的个数。
 * 另按开发板上三组实际绑定各走一遍。那一轮槽 0～31 的写入到达，槽 32 仍是探针
 * 预填的 0xdeadbeef；u40 的追加缓冲是未写的 0xcdcdcdcd。32 位掩码会丢掉这些槽。
 * 文档：D11-F111-UAV64
 */

#include <inttypes.h>
#include <stdio.h>
#include <stdint.h>

#include "util/macros.h"

#include "pan_image_slots.h"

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

/* 从槽 0 起连续绑定 count 个，返回掩码。count 为 0 时是空掩码。 */
static uint64_t
bind_prefix(unsigned count)
{
   uint64_t mask = 0;

   for (unsigned slot = 0; slot < count; slot++)
      mask = pan_image_mask_set(mask, slot, true);

   return mask;
}

/* 32 位掩码写回后再用 32 位扫描得到的表长。用来对照槽 32 及以上被截掉。 */
static unsigned
desc_count_as_u32(uint64_t mask)
{
   return util_last_bit((unsigned)mask);
}

static void
test_single_slots(void)
{
   static const unsigned slots[] = {0, 31, 32, 63};

   for (unsigned i = 0; i < ARRAY_SIZE(slots); i++) {
      unsigned slot = slots[i];
      uint64_t mask = pan_image_mask_set(0, slot, true);

      CHECK(pan_image_slot_bound(mask, slot), "slot %u bit is clear", slot);
      CHECK(pan_image_desc_count(mask) == slot + 1,
            "slot %u: desc count %u, want %u", slot,
            pan_image_desc_count(mask), slot + 1);

      for (unsigned other = 0; other < PAN_IMAGE_SLOT_COUNT; other++) {
         if (other == slot)
            continue;
         CHECK(!pan_image_slot_bound(mask, other),
               "slot %u mask also has slot %u", slot, other);
      }
   }

   /* 只绑槽 32 或槽 63 时，32 位掩码是 0，表长变成 0。 */
   uint64_t slot32 = pan_image_mask_set(0, 32, true);
   uint64_t slot63 = pan_image_mask_set(0, 63, true);

   CHECK((uint32_t)slot32 == 0, "slot 32 survives a 32-bit store");
   CHECK((uint32_t)slot63 == 0, "slot 63 survives a 32-bit store");
   CHECK(desc_count_as_u32(slot32) == 0, "32-bit scan of slot 32 is %u, want 0",
         desc_count_as_u32(slot32));
   CHECK(desc_count_as_u32(slot63) == 0, "32-bit scan of slot 63 is %u, want 0",
         desc_count_as_u32(slot63));
   CHECK(pan_image_desc_count(slot32) == 33, "slot 32 desc count %u, want 33",
         pan_image_desc_count(slot32));
   CHECK(pan_image_desc_count(slot63) == 64, "slot 63 desc count %u, want 64",
         pan_image_desc_count(slot63));

   /* 槽号 64 不在范围内，不能当成已绑。 */
   CHECK(!pan_image_slot_in_range(64), "slot 64 is in range");
   CHECK(!pan_image_slot_bound(slot63, 64), "slot 64 reads as bound");
}

static void
test_prefix_counts(void)
{
   static const unsigned counts[] = {0, 31, 32, 63, 64};

   for (unsigned i = 0; i < ARRAY_SIZE(counts); i++) {
      unsigned count = counts[i];
      uint64_t mask = bind_prefix(count);

      CHECK(pan_image_desc_count(mask) == count,
            "prefix %u: desc count %u, want %u", count,
            pan_image_desc_count(mask), count);

      if (count == 0) {
         CHECK(mask == 0, "empty prefix is 0x%" PRIx64, mask);
         continue;
      }

      CHECK(pan_image_slot_bound(mask, count - 1),
            "prefix %u: last slot is clear", count);
      if (count < PAN_IMAGE_SLOT_COUNT) {
         CHECK(!pan_image_slot_bound(mask, count),
               "prefix %u: slot %u is set", count, count);
      }
   }

   /* 前 32 个槽（0～31）用 32 位装得下，表长仍是 32。第 33 个槽开始被截掉。 */
   uint64_t low32 = bind_prefix(32);
   uint64_t low33 = bind_prefix(33);

   CHECK(desc_count_as_u32(low32) == 32, "32-bit scan of slots 0..31 is %u",
         desc_count_as_u32(low32));
   CHECK(desc_count_as_u32(low33) == 32,
         "32-bit scan of slots 0..32 is %u, want 32 (slot 32 dropped)",
         desc_count_as_u32(low33));
   CHECK(pan_image_desc_count(low33) == 33, "slots 0..32 desc count %u, want 33",
         pan_image_desc_count(low33));
   CHECK(pan_image_slot_bound(low33, 32), "prefix 33 dropped slot 32");
}

static void
test_clear_range(void)
{
   uint64_t all = bind_prefix(64);

   CHECK(pan_image_mask_clear_range(all, 0, 0) == all,
         "clearing nothing changed the mask");
   CHECK(pan_image_mask_clear_range(all, 0, 64) == 0,
         "clearing 64 slots left 0x%" PRIx64,
         pan_image_mask_clear_range(all, 0, 64));

   uint64_t cleared32 = pan_image_mask_clear_range(all, 32, 1);

   CHECK(!pan_image_slot_bound(cleared32, 32), "clearing slot 32 left it set");
   CHECK(pan_image_slot_bound(cleared32, 31), "clearing slot 32 cleared slot 31");
   CHECK(pan_image_slot_bound(cleared32, 33), "clearing slot 32 cleared slot 33");
   CHECK(pan_image_desc_count(cleared32) == 64,
         "after clearing only slot 32, desc count %u, want 64",
         pan_image_desc_count(cleared32));

   /* 只绑到槽 32，再清掉它：表长回到 32，槽 0～31 还在。 */
   uint64_t up_to_32 = pan_image_mask_set(bind_prefix(32), 32, true);
   uint64_t back = pan_image_mask_set(up_to_32, 32, false);

   CHECK(pan_image_desc_count(up_to_32) == 33, "slots 0..32 count %u, want 33",
         pan_image_desc_count(up_to_32));
   CHECK(pan_image_desc_count(back) == 32, "after unbind 32, count %u, want 32",
         pan_image_desc_count(back));
   CHECK(!pan_image_slot_bound(back, 32), "unbind left slot 32 set");

   /* 从槽 32 起清 32 个：低 32 槽还在，表长回到 32。 */
   uint64_t low = pan_image_mask_clear_range(all, 32, 32);

   CHECK(pan_image_desc_count(low) == 32, "clear 32..63: desc count %u, want 32",
         pan_image_desc_count(low));
   CHECK(pan_image_slot_bound(low, 31), "clear 32..63 cleared slot 31");
   CHECK(!pan_image_slot_bound(low, 32), "clear 32..63 left slot 32 set");
   CHECK(!pan_image_slot_bound(low, 63), "clear 32..63 left slot 63 set");
}

/*
 * 开发板实测的三组绑定。
 * uav64_cs：u0～u63。槽 32 的字是 0xdeadbeef。
 * uav64_om：u1～u63，u0 不绑。第一个不对的仍是槽 32，值 0xdeadbeef。
 * uav64_counter：u0、u40、u63。u40 的内容是 0xcdcdcdcd。
 */
static void
test_board_bindings(void)
{
   uint64_t cs = bind_prefix(64);

   CHECK(pan_image_desc_count(cs) == 64, "uav64_cs desc count %u, want 64",
         pan_image_desc_count(cs));
   CHECK(pan_image_slot_bound(cs, 32), "uav64_cs slot 32 is clear");
   CHECK(desc_count_as_u32(cs) == 32,
         "uav64_cs 32-bit desc count %u, want 32", desc_count_as_u32(cs));
   CHECK(!pan_image_slot_bound((uint32_t)cs, 32),
         "uav64_cs slot 32 still set after a 32-bit store");

   uint64_t om = 0;

   for (unsigned slot = 1; slot < 64; slot++)
      om = pan_image_mask_set(om, slot, true);

   CHECK(!pan_image_slot_bound(om, 0), "uav64_om slot 0 is set");
   CHECK(pan_image_slot_bound(om, 32), "uav64_om slot 32 is clear");
   CHECK(pan_image_slot_bound(om, 63), "uav64_om slot 63 is clear");
   CHECK(pan_image_desc_count(om) == 64, "uav64_om desc count %u, want 64",
         pan_image_desc_count(om));
   CHECK(!pan_image_slot_bound((uint32_t)om, 32),
         "uav64_om slot 32 still set after a 32-bit store");

   uint64_t counter = 0;

   counter = pan_image_mask_set(counter, 0, true);
   counter = pan_image_mask_set(counter, 40, true);
   counter = pan_image_mask_set(counter, 63, true);

   CHECK(pan_image_slot_bound(counter, 0), "uav64_counter slot 0 is clear");
   CHECK(pan_image_slot_bound(counter, 40), "uav64_counter slot 40 is clear");
   CHECK(pan_image_slot_bound(counter, 63), "uav64_counter slot 63 is clear");
   CHECK(!pan_image_slot_bound(counter, 32), "uav64_counter slot 32 is set");
   CHECK(pan_image_desc_count(counter) == 64,
         "uav64_counter desc count %u, want 64",
         pan_image_desc_count(counter));
   CHECK(pan_image_slot_bound((uint32_t)counter, 0),
         "uav64_counter lost slot 0 in a 32-bit store");
   CHECK(!pan_image_slot_bound((uint32_t)counter, 40),
         "uav64_counter slot 40 still set after a 32-bit store");
   CHECK(desc_count_as_u32(counter) == 1,
         "uav64_counter 32-bit desc count %u, want 1",
         desc_count_as_u32(counter));
}

int
main(void)
{
   test_single_slots();
   test_prefix_counts();
   test_clear_range();
   test_board_bindings();

   if (failures) {
      printf("pan_image_slots: %d failure(s)\n", failures);
      return 1;
   }

   printf("pan_image_slots: all passed\n");
   return 0;
}
