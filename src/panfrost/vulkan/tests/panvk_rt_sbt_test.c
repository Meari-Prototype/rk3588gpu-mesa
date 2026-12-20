/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 着色器表的下标与记录地址（panvk_rt_sbt.h 的三个 C 纯函数）的主机单测。
 *
 * 命中记录下标 = 实例记录偏移的低 24 位 + sbtRecordOffset 的低 4 位 + 几何号 ×
 * sbtRecordStride 的低 4 位，记录地址 = 基址 + 步长 × 下标（与 panvk_rt_sbt.h 的
 * 算式相同）。六个命中例与三个未命中例逐个核对下标与地址。六个命中例覆盖实例记录
 * 偏移、4 位截断的 sbtRecordOffset（0x13 取 3）与 sbtRecordStride（0x11 取 1）、
 * 两种步长，以及 24 位实例偏移全 1 加两个 0xf 的边界；其中最后一个的地址超过 32
 * 位，核对的是 64 位加法。另加一例 sbtRecordOffset 为 0x10，只取低 4 位得 0。
 *
 * panvk_rt_sbt.h 里同一组算式另有 NIR 版本（panvk_nir_rt_hit_index 等），与这三个
 * C 函数逐项对应，注释里互相指明；NIR 版本要编译成着色器才能运行，这里不核对。
 * 只测纯计算，不建设备。
 */
// 文档：D12-ADV-RT

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "panvk_rt_sbt.h"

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

struct hit_case {
   const char *name;
   uint32_t inst_off;
   uint32_t sbt_offset;
   uint32_t sbt_stride;
   uint32_t geom;
   uint64_t base;
   uint64_t stride;
   uint32_t want_index;
   uint64_t want_addr;
};

/* 前六例按上述算式算得，最后一例是本测试另加的 4 位截断例。 */
static const struct hit_case hit_cases[] = {
   {"inst 0x0 offset 0x0 stride 0x1 geom 0", 0x0, 0x0, 0x1, 0, 0x100000, 32,
    0, 0x100000},
   {"inst 0x0 offset 0x0 stride 0x1 geom 1", 0x0, 0x0, 0x1, 1, 0x100000, 32,
    1, 0x100020},
   {"inst 0x2 offset 0x0 stride 0x1 geom 0", 0x2, 0x0, 0x1, 0, 0x100000, 32,
    2, 0x100040},
   {"inst 0x2 stride 64", 0x2, 0x0, 0x1, 0, 0x100000, 64,
    2, 0x100080},
   {"inst 0x0 offset 0x13 stride 0x11 geom 3", 0x0, 0x13, 0x11, 3, 0x100000, 64,
    6, 0x100180},
   {"inst 0xffffff offset 0xf stride 0xf geom 1", 0xffffff, 0xf, 0xf, 1,
    0x100000, 4096, 16777245, 0x100011d000},
   /* sbt_offset 的高位不算：0x10 只取低 4 位得 0，下标仍是实例偏移加几何乘步长 */
   {"inst 0x3 offset 0x10 stride 0x1 geom 2", 0x3, 0x10, 0x1, 2, 0x300000, 32,
    5, 0x3000a0},
};

struct miss_case {
   const char *name;
   uint32_t miss;
   uint64_t base;
   uint64_t stride;
   uint32_t want_index;
   uint64_t want_addr;
};

static const struct miss_case miss_cases[] = {
   {"miss 0x0", 0x0, 0x200000, 32, 0, 0x200000},
   {"miss 0x1", 0x1, 0x200000, 32, 1, 0x200020},
   {"miss 0x10001 stride 64", 0x10001, 0x200000, 64, 1, 0x200040},
};

static void
test_hit_index(void)
{
   for (unsigned i = 0; i < sizeof(hit_cases) / sizeof(hit_cases[0]); i++) {
      const struct hit_case *c = &hit_cases[i];
      uint32_t index =
         panvk_rt_hit_index(c->inst_off, c->sbt_offset, c->sbt_stride, c->geom);
      uint64_t addr = panvk_rt_record_addr(c->base, c->stride, index);

      CHECK(index == c->want_index,
            "%s: index %" PRIu32 ", want %" PRIu32, c->name, index,
            c->want_index);
      CHECK(addr == c->want_addr,
            "%s: address 0x%" PRIx64 ", want 0x%" PRIx64, c->name, addr,
            c->want_addr);
   }
}

static void
test_miss_index(void)
{
   for (unsigned i = 0; i < sizeof(miss_cases) / sizeof(miss_cases[0]); i++) {
      const struct miss_case *c = &miss_cases[i];
      uint32_t index = panvk_rt_miss_index(c->miss);
      uint64_t addr = panvk_rt_record_addr(c->base, c->stride, index);

      CHECK(index == c->want_index,
            "%s: index %" PRIu32 ", want %" PRIu32, c->name, index,
            c->want_index);
      CHECK(addr == c->want_addr,
            "%s: address 0x%" PRIx64 ", want 0x%" PRIx64, c->name, addr,
            c->want_addr);
   }
}

int
main(void)
{
   test_hit_index();
   test_miss_index();

   if (failures) {
      printf("panvk_rt_sbt_test: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_rt_sbt_test: PASS (0 checks failed)\n");
   return 0;
}
