/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 地址查找表的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定
 * 见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测对象是 src/panfrost/d3d12/d3d12_va_map.c 的一张表：放缓冲的堆的建拆在
 * d3d12_heap 与 d3d12_resource 的用例里经设备走过，这里直接对表登记与注销，
 * 覆盖区间判定的取值与多线程。用例与模块文档 gpu-va/design.md"查找表"一节的
 * "电脑上的检查"逐条对应：
 *   1. 空表：建出来的表条目为 0，查找不命中；销毁空表无事。
 *   2. 命中：登记两个堆后，首地址、尾地址（最后 4 字节对齐的位置）与中间
 *      各命中一次，交回的缓冲句柄、偏移与区间长度和登记的一致。
 *   3. 区间外：两个堆之间的缝隙、最小地址之前、最大区间之后、末尾地址
 *      （最后一个字节）查不到；表为空时同样查不到。
 *   4. 注销：逐个注销后查不到、条目数归 0；注销空条目（登记没有成功）不动作。
 *   5. 覆盖：整窗宽度（0x100000000 起的地址堆区间，开发板实测）与 4 GiB 边界
 *      附近的取值各核一遍。
 *   6. 每个堆一条：开发板实测的堆（0x1fffd0000，131072 字节）里两块放置缓冲的
 *      地址都命中堆的一条，偏移按堆算、长度是堆的大小；相邻的堆与隔开缝隙的
 *      堆各自命中，缝隙里的地址判一次即不命中；注销中间的堆不影响两侧。拆表时
 *      残留的条目写一行。
 *   7. 并发：两个线程一个反复建拆、一个反复查找，各 10,000 次，结束后条目数
 *      与建拆配平。
 *   8. 保留缓冲：登记一个保留缓冲（0x100000000 起 0x30000 字节）与紧接其后的
 *      一个堆；区间内与末字节命中保留缓冲、交出资源指针、偏移为差值，末字节加一
 *      命中堆、资源指针为空，区间前一字节不命中；不带资源出参的查找交出同一条；
 *      注销后不命中，条目数归 0。
 * 文档：D12-MEM-GVA
 */

#include "d3d12_va_map.h"

#include <stdio.h>
#include <string.h>

#include "d3d12_log.h"

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 日志收集器（d3d12_cmd_copy_test.c 同一写法） -------------------------- */

static char sink_buf[64 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
   d3d12_log_reset_for_test();
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* ---- 辅助 ------------------------------------------------------------------ */

static bool
lookup_is(struct d3d12_va_map *map, uint64_t address, void *buffer,
          uint64_t offset, uint64_t size)
{
   void *out_buffer = NULL;
   uint64_t out_offset = 0;
   uint64_t out_size = 0;
   bool hit = d3d12_va_map_lookup(map, address, &out_buffer, &out_offset,
                                  &out_size);

   return hit && out_buffer == buffer && out_offset == offset &&
          out_size == size;
}

static bool
lookup_miss(struct d3d12_va_map *map, uint64_t address)
{
   void *out_buffer = (void *)0x1;
   uint64_t out_offset = 1;
   uint64_t out_size = 1;

   return !d3d12_va_map_lookup(map, address, &out_buffer, &out_offset,
                               &out_size);
}

/* 登记一个堆的区间与它的缓冲。 */
static struct d3d12_va_map_entry *
reg(struct d3d12_va_map *map, uint64_t address, uint64_t size, void *buffer)
{
   return d3d12_va_map_register(map, address, size, buffer);
}

/* 开发板实测的地址堆区间 [0x102000000, 0x200000000)：大区间的取值照它输入。 */
#define BOARD_HEAP_START 0x102000000ull
#define BOARD_HEAP_END 0x200000000ull

/* ---- 用例 ------------------------------------------------------------------ */

static void
case_empty(void)
{
   struct d3d12_va_map map;

   d3d12_va_map_init(&map);
   CHECK(d3d12_va_map_entry_count(&map) == 0);
   CHECK(lookup_miss(&map, 0));
   CHECK(lookup_miss(&map, BOARD_HEAP_START));
   CHECK(lookup_miss(&map, UINT64_MAX));
   d3d12_va_map_destroy(&map);
}

/* 两个缓冲：A [0x1000, 0x1000+0x10000)、B [0x100000, 0x100000+0x1000)。 */
#define A_START 0x1000ull
#define A_SIZE 0x10000ull
#define B_START 0x100000ull
#define B_SIZE 0x1000ull

static void
case_hit_inside(void)
{
   struct d3d12_va_map map;
   int a = 0xA;
   int b = 0xB;

   d3d12_va_map_init(&map);
   reg(&map, A_START, A_SIZE, &a);
   reg(&map, B_START, B_SIZE, &b);
   CHECK(d3d12_va_map_entry_count(&map) == 2);

   /* 首地址、中间与尾地址（最后 4 字节对齐的位置）。 */
   CHECK(lookup_is(&map, A_START, &a, 0, A_SIZE));
   CHECK(lookup_is(&map, A_START + A_SIZE / 2, &a, A_SIZE / 2, A_SIZE));
   CHECK(lookup_is(&map, A_START + A_SIZE - 4, &a, A_SIZE - 4, A_SIZE));
   CHECK(lookup_is(&map, B_START, &b, 0, B_SIZE));
   CHECK(lookup_is(&map, B_START + B_SIZE - 4, &b, B_SIZE - 4, B_SIZE));

   /* 缝隙与两端之外。 */
   CHECK(lookup_miss(&map, A_START - 4));
   CHECK(lookup_miss(&map, A_START + A_SIZE));
   CHECK(lookup_miss(&map, B_START - 4));
   CHECK(lookup_miss(&map, B_START + B_SIZE));
   CHECK(lookup_miss(&map, A_START + A_SIZE + 8));

   d3d12_va_map_destroy(&map);
}

/* 大区间：开发板实测的地址堆区间按原样输入，命中首、中（1.5 GiB 附近）
 * 与尾。 */
static void
case_large_ranges(void)
{
   struct d3d12_va_map map;
   int big = 0xC;

   d3d12_va_map_init(&map);
   reg(&map, BOARD_HEAP_START, BOARD_HEAP_END - BOARD_HEAP_START, &big);
   CHECK(d3d12_va_map_entry_count(&map) == 1);
   CHECK(lookup_is(&map, BOARD_HEAP_START, &big, 0,
                   BOARD_HEAP_END - BOARD_HEAP_START));
   CHECK(lookup_is(&map, 0x180000000ull, &big,
                   0x180000000ull - BOARD_HEAP_START,
                   BOARD_HEAP_END - BOARD_HEAP_START));
   CHECK(lookup_is(&map, BOARD_HEAP_END - 4, &big,
                   BOARD_HEAP_END - 4 - BOARD_HEAP_START,
                   BOARD_HEAP_END - BOARD_HEAP_START));
   CHECK(lookup_miss(&map, BOARD_HEAP_END));
   CHECK(lookup_miss(&map, BOARD_HEAP_START - 64));
   d3d12_va_map_destroy(&map);
}

static void
case_unregister(void)
{
   struct d3d12_va_map map;
   struct d3d12_va_map_entry *ea;
   struct d3d12_va_map_entry *eb;
   int a = 0xA;
   int b = 0xB;

   d3d12_va_map_init(&map);
   ea = reg(&map, A_START, A_SIZE, &a);
   eb = reg(&map, B_START, B_SIZE, &b);
   CHECK(ea != NULL && eb != NULL && ea != eb);

   /* 空条目（登记没有成功的缓冲）：不动作，不写行。 */
   sink_reset();
   d3d12_va_map_unregister(&map, NULL);
   CHECK(sink_len == 0);
   CHECK(d3d12_va_map_entry_count(&map) == 2);

   d3d12_va_map_unregister(&map, ea);
   CHECK(d3d12_va_map_entry_count(&map) == 1);
   CHECK(lookup_miss(&map, A_START));
   CHECK(lookup_is(&map, B_START, &b, 0, B_SIZE));

   d3d12_va_map_unregister(&map, eb);
   CHECK(d3d12_va_map_entry_count(&map) == 0);
   CHECK(lookup_miss(&map, B_START));
   d3d12_va_map_destroy(&map);
}

/* 相邻区间：前一个的末尾与后一个的起始只差 4 字节，各自命中自己的条目。 */
static void
case_adjacent(void)
{
   struct d3d12_va_map map;
   int low = 0x10;
   int high = 0x20;

   d3d12_va_map_init(&map);
   reg(&map, 0x10000, 0x1000, &low);
   reg(&map, 0x11000, 0x1000, &high);
   CHECK(lookup_is(&map, 0x10ffc, &low, 0xffc, 0x1000));
   CHECK(lookup_is(&map, 0x11000, &high, 0, 0x1000));
   d3d12_va_map_destroy(&map);
}

/* 每个放缓冲的堆一条。开发板实测：堆 131072 字节，GPU 地址 0x1fffd0000；放在
 * 堆里偏移 0 与 65536 的两块 65536 字节的缓冲不另登记，它们的地址都落在堆的
 * 条目里，查到的是堆的缓冲与堆内偏移。 */
#define HEAP_VA 0x1fffd0000ull
#define HEAP_SIZE 131072ull
#define PLACED_SIZE 65536ull

static void
case_heap_entries(void)
{
   struct d3d12_va_map map;
   struct d3d12_va_map_entry *eh;
   struct d3d12_va_map_entry *en;
   struct d3d12_va_map_entry *ef;
   int heap = 0x1;
   int neighbour = 0x5;
   int far_heap = 0x6;

   d3d12_va_map_init(&map);
   sink_reset();

   eh = reg(&map, HEAP_VA, HEAP_SIZE, &heap);
   CHECK(eh != NULL);
   CHECK(d3d12_va_map_entry_count(&map) == 1);
   /* 两块放置缓冲的首地址、中间与末 4 字节都命中堆的一条，偏移按堆算，长度是
    * 堆的大小：跨过两块放置缓冲边界的视图从地址起还能用到堆末尾。 */
   CHECK(lookup_is(&map, HEAP_VA, &heap, 0, HEAP_SIZE));
   CHECK(lookup_is(&map, HEAP_VA + 8, &heap, 8, HEAP_SIZE));
   CHECK(lookup_is(&map, HEAP_VA + PLACED_SIZE - 4, &heap, PLACED_SIZE - 4,
                   HEAP_SIZE));
   CHECK(lookup_is(&map, HEAP_VA + PLACED_SIZE, &heap, PLACED_SIZE,
                   HEAP_SIZE));
   CHECK(lookup_is(&map, HEAP_VA + HEAP_SIZE - 4, &heap, HEAP_SIZE - 4,
                   HEAP_SIZE));
   CHECK(lookup_miss(&map, HEAP_VA + HEAP_SIZE));
   CHECK(lookup_miss(&map, HEAP_VA - 4));

   /* 地址更低的相邻堆 [HEAP_VA - 65536, HEAP_VA) 与更高处隔开一段缝隙的堆：
    * 各自命中自己的条目；缝隙里的地址判一次即不命中，不向前取别的堆。 */
   en = reg(&map, HEAP_VA - PLACED_SIZE, PLACED_SIZE, &neighbour);
   ef = reg(&map, HEAP_VA + HEAP_SIZE + 0x100000, PLACED_SIZE, &far_heap);
   CHECK(d3d12_va_map_entry_count(&map) == 3);
   CHECK(lookup_is(&map, HEAP_VA - 4, &neighbour, PLACED_SIZE - 4,
                   PLACED_SIZE));
   CHECK(lookup_is(&map, HEAP_VA, &heap, 0, HEAP_SIZE));
   CHECK(lookup_miss(&map, HEAP_VA + HEAP_SIZE + 0x8000));
   CHECK(lookup_is(&map, HEAP_VA + HEAP_SIZE + 0x100000 + 4, &far_heap, 4,
                   PLACED_SIZE));
   CHECK(lookup_miss(&map, HEAP_VA + HEAP_SIZE + 0x100000 + PLACED_SIZE));

   /* 注销中间的堆：它的地址查不到，两侧的堆不受影响。 */
   d3d12_va_map_unregister(&map, eh);
   CHECK(lookup_miss(&map, HEAP_VA + 8));
   CHECK(lookup_miss(&map, HEAP_VA + PLACED_SIZE + 8));
   CHECK(lookup_is(&map, HEAP_VA - 4, &neighbour, PLACED_SIZE - 4,
                   PLACED_SIZE));
   CHECK(lookup_is(&map, HEAP_VA + HEAP_SIZE + 0x100000, &far_heap, 0,
                   PLACED_SIZE));

   d3d12_va_map_unregister(&map, en);
   d3d12_va_map_unregister(&map, ef);
   CHECK(d3d12_va_map_entry_count(&map) == 0);
   /* 整个过程没有登记或注销的错误行。 */
   CHECK(!sink_contains("out of memory"));
   d3d12_va_map_destroy(&map);
   CHECK(!sink_contains("were not unregistered"));
}

/* 拆设备时表里还有条目（某个堆没按正常路径注销）：销毁释放它并写一行。 */
static void
case_destroy_left(void)
{
   struct d3d12_va_map map;
   int heap = 0x1;

   d3d12_va_map_init(&map);
   sink_reset();
   CHECK(reg(&map, HEAP_VA, HEAP_SIZE, &heap) != NULL);
   d3d12_va_map_destroy(&map);
   CHECK(sink_contains("1 address range(s) were not unregistered by their "
                       "heaps"));
}

/* ---- 保留缓冲的条目 -------------------------------------------------------- */

/* 查保留缓冲一侧：命中且缓冲、偏移、大小与所属资源都与期望相同。 */
static bool
lookup_reserved_is(struct d3d12_va_map *map, uint64_t address, void *buffer,
                   uint64_t offset, uint64_t size,
                   const struct d3d12_resource *reserved)
{
   const struct d3d12_resource *out_reserved = (const void *)0x1;
   void *out_buffer = NULL;
   uint64_t out_offset = 0;
   uint64_t out_size = 0;
   bool hit = d3d12_va_map_lookup_reserved(map, address, &out_buffer,
                                           &out_offset, &out_size,
                                           &out_reserved);

   return hit && out_buffer == buffer && out_offset == offset &&
          out_size == size && out_reserved == reserved;
}

#define RSV_VA 0x100000000ull
#define RSV_SIZE 0x30000ull

static void
case_reserved_entries(void)
{
   struct d3d12_va_map map;
   struct d3d12_va_map_entry *er;
   struct d3d12_va_map_entry *eh;
   /* 资源指针只作比较，表不解引用：取一块栈上地址即可。 */
   int resource_storage = 0;
   const struct d3d12_resource *res =
      (const struct d3d12_resource *)(void *)&resource_storage;
   int rsv_buffer = 0x52;
   int heap_buffer = 0x48;

   d3d12_va_map_init(&map);
   sink_reset();
   er = d3d12_va_map_register_reserved(&map, RSV_VA, RSV_SIZE, &rsv_buffer,
                                       res);
   eh = reg(&map, RSV_VA + RSV_SIZE, 0x10000, &heap_buffer);
   CHECK(er != NULL && eh != NULL);
   CHECK(d3d12_va_map_entry_count(&map) == 2);

   /* 区间内与末字节：命中保留缓冲，交出资源指针，偏移为差值。 */
   CHECK(lookup_reserved_is(&map, RSV_VA, &rsv_buffer, 0, RSV_SIZE, res));
   CHECK(lookup_reserved_is(&map, RSV_VA + 0x10000, &rsv_buffer, 0x10000,
                            RSV_SIZE, res));
   CHECK(lookup_reserved_is(&map, RSV_VA + RSV_SIZE - 1, &rsv_buffer,
                            RSV_SIZE - 1, RSV_SIZE, res));
   /* 末字节加一：命中相邻的堆，资源指针为空。 */
   CHECK(lookup_reserved_is(&map, RSV_VA + RSV_SIZE, &heap_buffer, 0, 0x10000,
                            NULL));
   /* 区间前一字节：不命中，资源出参写空。 */
   {
      const struct d3d12_resource *out_reserved = res;
      void *out_buffer;
      uint64_t out_offset, out_size;

      CHECK(!d3d12_va_map_lookup_reserved(&map, RSV_VA - 1, &out_buffer,
                                          &out_offset, &out_size,
                                          &out_reserved));
      CHECK(out_reserved == NULL);
   }
   /* 不带资源出参的查找对两类条目同一判法。 */
   CHECK(lookup_is(&map, RSV_VA + 0x10000, &rsv_buffer, 0x10000, RSV_SIZE));
   CHECK(lookup_is(&map, RSV_VA + RSV_SIZE + 8, &heap_buffer, 8, 0x10000));

   /* 注销保留缓冲：它的区间不再命中，堆不受影响。 */
   d3d12_va_map_unregister(&map, er);
   CHECK(lookup_miss(&map, RSV_VA));
   CHECK(lookup_miss(&map, RSV_VA + RSV_SIZE - 1));
   CHECK(lookup_reserved_is(&map, RSV_VA + RSV_SIZE, &heap_buffer, 0, 0x10000,
                            NULL));
   d3d12_va_map_unregister(&map, eh);
   CHECK(d3d12_va_map_entry_count(&map) == 0);
   d3d12_va_map_destroy(&map);
   CHECK(!sink_contains("were not unregistered"));
}

/* ---- 并发：一个线程建拆、一个线程查找，各 10,000 次 ------------------------ */

#define CONC_ROUNDS 10000

/* 两个线程共用的表：放在文件作用域，线程函数与用例都能直接取用。 */
static struct d3d12_va_map conc_map;

struct map_conc_arg {
   int fails;
};

/* 建拆线程：登记 8 个固定区间再逐个注销，循环 CONC_ROUNDS 次。 */
static DWORD WINAPI
map_writer_thread(LPVOID arg)
{
   struct map_conc_arg *out = (struct map_conc_arg *)arg;
   static const uint64_t starts[8] = {
      0x1000000, 0x2000000, 0x4000000, 0x8000000,
      0x10000000, 0x102000000, 0x140000000, 0x180000000,
   };
   struct d3d12_va_map *map = &conc_map;
   struct d3d12_va_map_entry *entries[8];
   int payload[8];
   unsigned round;
   unsigned i;

   for (i = 0; i < 8; i++)
      payload[i] = (int)i;

   for (round = 0; round < CONC_ROUNDS; round++) {
      for (i = 0; i < 8; i++)
         entries[i] = reg(map, starts[i], 0x10000, &payload[i]);
      for (i = 0; i < 8; i++)
         d3d12_va_map_unregister(map, entries[i]);
   }
   out->fails = 0;
   return 0;
}

/* 查找线程：对建拆中的地址反复查找，不判命中（建拆与查找没有次序约定），
 * 只核对交回的取值自洽：命中时偏移落在区间之内。 */
static DWORD WINAPI
map_reader_thread(LPVOID arg)
{
   struct map_conc_arg *out = (struct map_conc_arg *)arg;
   struct d3d12_va_map *map = &conc_map;
   static const uint64_t probes[4] = {
      0x1000000, 0x4000004, 0x102000000, 0x1fffff00,
   };
   unsigned round;
   unsigned i;

   for (round = 0; round < CONC_ROUNDS; round++) {
      for (i = 0; i < 4; i++) {
         void *buffer = NULL;
         uint64_t offset = 0;
         uint64_t size = 0;

         if (d3d12_va_map_lookup(map, probes[i], &buffer, &offset, &size)) {
            if (offset >= size) {
               fprintf(stderr, "FAIL: lookup offset=%llu not inside size=%llu\n",
                       (unsigned long long)offset, (unsigned long long)size);
               out->fails++;
               return 0;
            }
         }
      }
   }
   out->fails = 0;
   return 0;
}

static void
case_concurrent(void)
{
   struct map_conc_arg writer = { 0 };
   struct map_conc_arg reader = { 0 };
   HANDLE t1;
   HANDLE t2;

   d3d12_va_map_init(&conc_map);
   t1 = CreateThread(NULL, 0, map_writer_thread, &writer, 0, NULL);
   t2 = CreateThread(NULL, 0, map_reader_thread, &reader, 0, NULL);
   CHECK(t1 != NULL && t2 != NULL);
   if (t1 != NULL && t2 != NULL) {
      WaitForSingleObject(t1, INFINITE);
      WaitForSingleObject(t2, INFINITE);
   }
   if (t1 != NULL)
      CloseHandle(t1);
   if (t2 != NULL)
      CloseHandle(t2);

   CHECK(writer.fails == 0 && reader.fails == 0);
   /* 建拆配平：全部注销之后表为空。 */
   CHECK(d3d12_va_map_entry_count(&conc_map) == 0);
   d3d12_va_map_destroy(&conc_map);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);

   case_empty();
   case_hit_inside();
   case_large_ranges();
   case_unregister();
   case_adjacent();
   case_heap_entries();
   case_destroy_left();
   case_reserved_entries();
   case_concurrent();

   if (fails != 0) {
      fprintf(stderr, "d3d12_va_map_test: %d check(s) failed\n", fails);
      return 1;
   }
   printf("d3d12_va_map_test: ok\n");
   return 0;
}
