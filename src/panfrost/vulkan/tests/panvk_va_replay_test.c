/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* GPU 地址两本账（主地址堆与预留池）的主机单测。
 *
 * 只调 panvk_va_replay.h 的五个函数与 util_vma_heap：不建设备、不分配内存，表用栈上的
 * 数组。主地址堆按开发板实测的区间 [0x102000000, 0x200000000)（长 0xFE000000）建。
 *
 * 期望值按堆区间与请求的起止地址逐项算出：
 * 预留之后两个堆的 free_size、按给定地址取占用与释放之后两个堆的 free_size、跨界与
 * 已占用的拒绝。另加：预留与已分配地址相交、表为空、两条范围时的判定（A5 的合并结果）、
 * 探针缓冲的 65536 字节（A13 的范围）。
 */
// 文档：D12-INTG-TOOL

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panvk_va_replay.h"
#include "panvk_va_budget.h"

#include "util/vma.h"

/* 开发板实测：逻辑设备的 GPU 地址堆 [0x102000000, 0x200000000)，长 0xFE000000 */
#define HEAP_START UINT64_C(0x102000000)
#define HEAP_SIZE UINT64_C(0xFE000000)

/* 开发板实测：堆 262144 字节、对齐 65536；探针缓冲 65536 字节 */
#define HEAP_BYTES UINT64_C(262144)
#define PAGE_64K UINT64_C(65536)

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                          \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                          \
         printf(__VA_ARGS__);                                                 \
         printf("\n");                                                        \
         failures++;                                                          \
      }                                                                       \
   } while (0)

/* 一台设备的地址分配器：两本账与预留范围表。表用上面这个栈上的数组，容量 8 条。 */
struct replay_heap {
   struct util_vma_heap main;
   struct util_vma_heap pool;
   struct panvk_va_replay_table table;
   struct panvk_va_replay_range storage[8];
};

static void
replay_heap_init(struct replay_heap *h)
{
   util_vma_heap_init(&h->main, HEAP_START, HEAP_SIZE);
   util_vma_heap_init(&h->pool, 0, 0);
   h->table = (struct panvk_va_replay_table){
      .ranges = h->storage,
      .count = 0,
      .capacity = sizeof(h->storage) / sizeof(h->storage[0]),
   };
}

/* 核对两个堆的 free_size，并打印一行，格式与 expect.txt 第 C 节的同一行相同。 */
static void
check_free_sizes(const struct replay_heap *h, const char *step, uint64_t main_free,
                 uint64_t pool_free)
{
   printf("%s: main free_size=0x%08" PRIx64 " pool free_size=0x%" PRIx64 "\n",
          step, h->main.free_size, h->pool.free_size);
   CHECK(h->main.free_size == main_free,
         "%s: main free_size got 0x%" PRIx64 ", expected 0x%" PRIx64, step,
         h->main.free_size, main_free);
   CHECK(h->pool.free_size == pool_free,
         "%s: pool free_size got 0x%" PRIx64 ", expected 0x%" PRIx64, step,
         h->pool.free_size, pool_free);
}

static bool
alloc_at(struct replay_heap *h, uint64_t addr, uint64_t size)
{
   return panvk_va_replay_alloc_at(&h->main, &h->pool, &h->table, addr, size);
}

static enum panvk_va_replay_class
free_at(struct replay_heap *h, uint64_t addr, uint64_t size)
{
   return panvk_va_replay_free(&h->main, &h->pool, &h->table, addr, size);
}

static enum panvk_va_replay_class
classify(const struct replay_heap *h, uint64_t addr, uint64_t size)
{
   return panvk_va_replay_classify(&h->table, addr, size);
}

static bool
reserve(struct replay_heap *h, uint64_t start, uint64_t end)
{
   return panvk_va_replay_reserve(&h->main, &h->pool, &h->table, start, end);
}

/* expect.txt 第 C 节：预留一条范围，再从两本账各取一段、释放回去。 */
static void
check_two_ledgers(void)
{
   struct replay_heap h;

   replay_heap_init(&h);

   /* C0：预留 [0x110000000, 0x110030000)。主堆少 0x30000，池多 0x30000。 */
   CHECK(reserve(&h, UINT64_C(0x110000000), UINT64_C(0x110030000)),
         "C0: reserving [0x110000000, 0x110030000) failed");
   CHECK(h.table.count == 1, "C0: table count got %u, expected 1", h.table.count);
   check_free_sizes(&h, "C0", UINT64_C(0xFDFD0000), UINT64_C(0x30000));

   /* C1：从池里按给定地址取 64 KiB。 */
   CHECK(classify(&h, UINT64_C(0x110000000), PAGE_64K) ==
            PANVK_VA_REPLAY_CLASS_POOL,
         "C1: 0x110000000 + 0x10000 is not classified as the reserve pool");
   CHECK(alloc_at(&h, UINT64_C(0x110000000), PAGE_64K),
         "C1: allocating 0x110000000 + 0x10000 from the reserve pool failed");
   check_free_sizes(&h, "C1", UINT64_C(0xFDFD0000), UINT64_C(0x20000));

   /* C2：同一地址再取一次，池里已占用。 */
   CHECK(!alloc_at(&h, UINT64_C(0x110000000), PAGE_64K),
         "C2: allocating 0x110000000 + 0x10000 twice from the reserve pool "
         "succeeded");
   check_free_sizes(&h, "C2", UINT64_C(0xFDFD0000), UINT64_C(0x20000));

   /* C3：0x110020000 + 0x20000 越过预留范围的终点 0x110030000：跨界，拒绝。 */
   CHECK(classify(&h, UINT64_C(0x110020000), UINT64_C(0x20000)) ==
            PANVK_VA_REPLAY_CLASS_SPLIT,
         "C3: 0x110020000 + 0x20000 is not classified as crossing the edge");
   CHECK(!alloc_at(&h, UINT64_C(0x110020000), UINT64_C(0x20000)),
         "C3: allocating 0x110020000 + 0x20000 across the reserve edge succeeded");
   check_free_sizes(&h, "C3", UINT64_C(0xFDFD0000), UINT64_C(0x20000));

   /* C4：0x150000000 + 0x10000 不与预留范围相交，从主堆取。 */
   CHECK(classify(&h, UINT64_C(0x150000000), PAGE_64K) ==
            PANVK_VA_REPLAY_CLASS_MAIN,
         "C4: 0x150000000 + 0x10000 is not classified as the main heap");
   CHECK(alloc_at(&h, UINT64_C(0x150000000), PAGE_64K),
         "C4: allocating 0x150000000 + 0x10000 from the main heap failed");
   check_free_sizes(&h, "C4", UINT64_C(0xFDFC0000), UINT64_C(0x20000));

   /* C5：释放回到池。 */
   CHECK(free_at(&h, UINT64_C(0x110000000), PAGE_64K) ==
            PANVK_VA_REPLAY_CLASS_POOL,
         "C5: freeing 0x110000000 + 0x10000 did not go back to the reserve pool");
   check_free_sizes(&h, "C5", UINT64_C(0xFDFC0000), UINT64_C(0x30000));

   /* C6：释放回到主堆。 */
   CHECK(free_at(&h, UINT64_C(0x150000000), PAGE_64K) ==
            PANVK_VA_REPLAY_CLASS_MAIN,
         "C6: freeing 0x150000000 + 0x10000 did not go back to the main heap");
   check_free_sizes(&h, "C6", UINT64_C(0xFDFD0000), UINT64_C(0x30000));
}

/* 预留的范围与已经分配出去的地址相交：主堆里不空闲，预留失败，两个堆与表都不变。 */
static void
check_reserve_over_allocation(void)
{
   struct replay_heap h;

   replay_heap_init(&h);

   CHECK(util_vma_heap_alloc_addr(&h.main, UINT64_C(0x120000000), PAGE_64K),
         "reserve over allocation: allocating 0x120000000 + 0x10000 failed");
   const uint64_t main_free = h.main.free_size;
   const uint64_t pool_free = h.pool.free_size;
   const uint32_t count = h.table.count;

   CHECK(!reserve(&h, UINT64_C(0x120000000), UINT64_C(0x120020000)),
         "reserve over allocation: reserving [0x120000000, 0x120020000) over an "
         "allocated range succeeded");
   printf("reserve over allocation: main free_size=0x%08" PRIx64
          " pool free_size=0x%" PRIx64 " count=%u\n",
          h.main.free_size, h.pool.free_size, h.table.count);
   CHECK(h.main.free_size == main_free,
         "reserve over allocation: main free_size got 0x%" PRIx64
         ", expected 0x%" PRIx64,
         h.main.free_size, main_free);
   CHECK(h.pool.free_size == pool_free,
         "reserve over allocation: pool free_size got 0x%" PRIx64
         ", expected 0x%" PRIx64,
         h.pool.free_size, pool_free);
   CHECK(h.table.count == count,
         "reserve over allocation: table count got %u, expected %u",
         h.table.count, count);
}

/* 表为空：按给定地址取址走主地址堆，释放也回主地址堆，判定回主堆。 */
static void
check_empty_table(void)
{
   struct replay_heap h;

   replay_heap_init(&h);

   CHECK(classify(&h, HEAP_START, PAGE_64K) == PANVK_VA_REPLAY_CLASS_MAIN,
         "empty table: the first heap address is not classified as the main heap");
   CHECK(alloc_at(&h, HEAP_START, PAGE_64K),
         "empty table: allocating 0x102000000 + 0x10000 from the main heap failed");
   CHECK(h.main.free_size == HEAP_SIZE - PAGE_64K,
         "empty table: main free_size got 0x%" PRIx64 ", expected 0x%" PRIx64,
         h.main.free_size, HEAP_SIZE - PAGE_64K);
   CHECK(free_at(&h, HEAP_START, PAGE_64K) == PANVK_VA_REPLAY_CLASS_MAIN,
         "empty table: freeing 0x102000000 + 0x10000 did not go back to the main "
         "heap");
   CHECK(h.main.free_size == HEAP_SIZE,
         "empty table: main free_size after free got 0x%" PRIx64
         ", expected 0x%" PRIx64,
         h.main.free_size, HEAP_SIZE);

   /* 开发板实测的整块堆（HEAP_BYTES，expect.txt B1 的 262144 字节）：此时整段
    * 主堆空闲，从刚释放的 64 KiB 之后取 0x102010000 + 0x40000 成功，free_size 少
    * 0x40000（0xFE000000 - 0x40000 = 0xFDFC0000）；释放回去后复原。 */
   CHECK(alloc_at(&h, HEAP_START + PAGE_64K, HEAP_BYTES),
         "empty table: allocating 0x102010000 + %" PRIu64
         " from the main heap failed",
         HEAP_BYTES);
   CHECK(h.main.free_size == HEAP_SIZE - HEAP_BYTES,
         "empty table: main free_size after a full heap alloc got 0x%" PRIx64
         ", expected 0x%" PRIx64,
         h.main.free_size, HEAP_SIZE - HEAP_BYTES);
   CHECK(free_at(&h, HEAP_START + PAGE_64K, HEAP_BYTES) ==
            PANVK_VA_REPLAY_CLASS_MAIN,
         "empty table: freeing 0x102010000 + %" PRIu64
         " did not go back to the main heap",
         HEAP_BYTES);
   CHECK(h.main.free_size == HEAP_SIZE,
         "empty table: main free_size after freeing a full heap got 0x%" PRIx64
         ", expected 0x%" PRIx64,
         h.main.free_size, HEAP_SIZE);
}

/* 两条范围（expect.txt A5 的合并结果）：范围里、范围前、跨过终点、范围后。 */
static void
check_two_ranges(void)
{
   struct replay_heap h;

   replay_heap_init(&h);

   CHECK(reserve(&h, UINT64_C(0x110000000), UINT64_C(0x110010000)),
         "two ranges: reserving [0x110000000, 0x110010000) failed");
   CHECK(reserve(&h, UINT64_C(0x120000000), UINT64_C(0x120010000)),
         "two ranges: reserving [0x120000000, 0x120010000) failed");
   CHECK(h.table.count == 2, "two ranges: table count got %u, expected 2",
         h.table.count);
   CHECK(h.table.ranges[0].start == UINT64_C(0x110000000) &&
            h.table.ranges[1].start == UINT64_C(0x120000000),
         "two ranges: the table is not sorted by start");

   /* 范围之前的一段：整段在空隙里，回主堆 */
   CHECK(classify(&h, UINT64_C(0x10FFF0000), PAGE_64K) ==
            PANVK_VA_REPLAY_CLASS_MAIN,
         "two ranges: 0x10FFF0000 + 0x10000 is not classified as the main heap");
   /* 第一条范围里 */
   CHECK(classify(&h, UINT64_C(0x110000000), PAGE_64K) ==
            PANVK_VA_REPLAY_CLASS_POOL,
         "two ranges: 0x110000000 + 0x10000 is not classified as the reserve pool");
   /* 从两条范围之间起、压到第二条范围的终点：跨界 */
   CHECK(classify(&h, UINT64_C(0x11FFF0000), UINT64_C(0x20000)) ==
            PANVK_VA_REPLAY_CLASS_SPLIT,
         "two ranges: 0x11FFF0000 + 0x20000 is not classified as crossing the "
         "edge");
   /* 第二条范围之后 */
   CHECK(classify(&h, UINT64_C(0x120010000), PAGE_64K) ==
            PANVK_VA_REPLAY_CLASS_MAIN,
         "two ranges: 0x120010000 + 0x10000 is not classified as the main heap");
}

/* 探针缓冲的真实大小：地址堆顶端的 65536 字节（expect.txt A13 的范围），从池里取。 */
static void
check_probe_buffer_size(void)
{
   struct replay_heap h;

   replay_heap_init(&h);

   CHECK(reserve(&h, UINT64_C(0x1FFFF0000), UINT64_C(0x200000000)),
         "probe buffer: reserving [0x1FFFF0000, 0x200000000) failed");
   CHECK(h.pool.free_size == PAGE_64K,
         "probe buffer: pool free_size got 0x%" PRIx64 ", expected 0x%" PRIx64,
         h.pool.free_size, PAGE_64K);
   CHECK(alloc_at(&h, UINT64_C(0x1FFFF0000), PAGE_64K),
         "probe buffer: allocating 0x1FFFF0000 + 65536 from the reserve pool "
         "failed");
   CHECK(h.pool.free_size == 0,
         "probe buffer: pool free_size after alloc got 0x%" PRIx64 ", expected 0",
         h.pool.free_size);
   CHECK(h.main.free_size == HEAP_SIZE - PAGE_64K,
         "probe buffer: main free_size got 0x%" PRIx64 ", expected 0x%" PRIx64,
         h.main.free_size, HEAP_SIZE - PAGE_64K);
}

/* ---- 独立数据 VA 堆按需扩窗：直接调用生产头 panvk_va_budget.h 的
 * panvk_data_va_alloc / panvk_data_va_contains / panvk_va_stats_fill_data /
 * panvk_format_alloc_failure / panvk_va_heap_cap ----
 * T490 backend-ops 的 MUL_MAT(n=8400000)：首窗 [4 GiB, 8 GiB) 的可用堆
 * [4 GiB + 32 MiB, 8 GiB) 里内部同窗对象先占 0xc4247240（3.065 GiB），随后
 * vkAllocateMemory 连续要 2.003 GiB（0x80350000）与 1.001 GiB（0x40164000）。
 * 修复前都从首窗取 → 真实诊断格式化报 VA_HEAP OOM；修复后普通应用内存走
 * 数据堆，首次分配按需申请 4 GiB 数据窗，两个分配都成功且内部对象仍在首
 * 4 GiB 窗内。 */
#define DATA_WIN_SIZE 0x100000000ull
#define AS_WIN_BASE   0x100000000ull
#define DATA_AS_START 0x102000000ull
#define DATA_AS_END   0x200000000ull
#define DATA_AS_HEAP  (DATA_AS_END - DATA_AS_START)
#define DATA_AS_BASE_WIN (DATA_AS_START / DATA_WIN_SIZE)
#define DATA_OPS_USED 0xc4247240ull
#define DATA_OPS_SRC1 0x80350000ull
#define DATA_OPS_DST  0x40164000ull

struct data_grow {
   uint64_t next;
   unsigned calls;
};

static int
data_grow_window(void *p, uint64_t *out_start, uint64_t *out_size)
{
   struct data_grow *g = p;

   g->calls++;
   *out_start = g->next;
   *out_size = DATA_WIN_SIZE;
   g->next += DATA_WIN_SIZE;
   return 0;
}

static void
check_data_heap_backend_ops(void)
{
   const uint64_t align = 2ull << 20;
   struct util_vma_heap as_heap, data_heap;
   struct panvk_data_heap data = {0};
   struct data_grow g = { .next = DATA_AS_END };
   uint32_t grown = 0;

   /* 首窗：内部对象占 3.065 GiB，必须在首 4 GiB 窗内且不跨边界 */
   util_vma_heap_init(&as_heap, DATA_AS_START, DATA_AS_HEAP);
   const uint64_t used = util_vma_heap_alloc(&as_heap, DATA_OPS_USED, align);

   CHECK(used != 0 && used >= DATA_AS_START && used + DATA_OPS_USED <= DATA_AS_END,
         "internal 0x%" PRIx64 " [0x%" PRIx64 ", 0x%" PRIx64 ") leaves the first window",
         DATA_OPS_USED, used, used + DATA_OPS_USED);
   CHECK(used / DATA_WIN_SIZE == DATA_AS_BASE_WIN,
         "internal object crosses a 4 GiB boundary at 0x%" PRIx64, used);

   /* 修复前（只有首窗 as.heap）：2.003 GiB 分不出来，用生产格式化函数出真实
    * 诊断行（不是自造字符串） */
   CHECK(util_vma_heap_alloc(&as_heap, DATA_OPS_SRC1, align) == 0,
         "before the fix 2.003 GiB should exhaust the first window");
   struct panvk_va_stats old_st = {0};
   char line[512];

   old_st.start = DATA_AS_START;
   old_st.size = DATA_AS_HEAP;
   old_st.used = DATA_AS_HEAP - as_heap.free_size;
   old_st.largest_free =
      util_vma_heap_get_max_free_continuous_size(&as_heap);
   panvk_format_alloc_failure(line, sizeof(line), PANVK_ALLOC_FAIL_VA_HEAP,
                              "vkAllocateMemory", DATA_OPS_SRC1, align, 0,
                              &old_st);
   CHECK(strstr(line, "vkAllocateMemory needs 0x80350000 bytes") != NULL &&
            strstr(line, "GPU VA heap has no free block that large") != NULL &&
            strstr(line, "first va_heap failure on this device") != NULL,
         "old diagnostic: %s", line);
   CHECK(strstr(line, "data VA heap") == NULL,
         "no data heap segment expected without data windows: %s", line);

   /* 修复后：数据堆空起步，按需申请第 1 个 4 GiB 数据窗，两次分配都成功 */
   util_vma_heap_init(&data_heap, 0, 0);
   const uint64_t src1 = panvk_data_va_alloc(&data_heap, &data, DATA_OPS_SRC1,
                                             align, data_grow_window, &g,
                                             &grown);
   CHECK(src1 != 0 && grown == 1 && data.windows == 1 && g.calls == 1,
         "2.003 GiB did not trigger the first data window: addr 0x%" PRIx64
         " grown %u windows %u calls %u", src1, grown, data.windows, g.calls);
   CHECK(data.window_start[0] == DATA_AS_END &&
            data.size == PANVK_AS_DATA_WINDOW_USABLE &&
            data.peak == DATA_OPS_SRC1,
         "data window at 0x%" PRIx64 " size 0x%" PRIx64 " peak 0x%" PRIx64,
         data.window_start[0], data.size, data.peak);
   CHECK(src1 >= DATA_AS_END && src1 + DATA_OPS_SRC1 <= DATA_AS_END + DATA_WIN_SIZE,
         "src1 [0x%" PRIx64 ", 0x%" PRIx64 ") is not in the data window", src1,
         src1 + DATA_OPS_SRC1);
   CHECK(panvk_data_va_contains(&data, src1, DATA_OPS_SRC1) &&
            !panvk_data_va_contains(&data, used, DATA_OPS_USED),
         "panvk_data_va_contains misclassified internal vs data addresses");

   const uint64_t dst = panvk_data_va_alloc(&data_heap, &data, DATA_OPS_DST,
                                            align, data_grow_window, &g,
                                            &grown);
   CHECK(dst != 0 && grown == 0 && data.windows == 1 && g.calls == 1,
         "1.001 GiB failed or grew a second window: addr 0x%" PRIx64
         " grown %u windows %u", dst, grown, data.windows);
   CHECK(dst >= DATA_AS_END && dst + DATA_OPS_DST <= DATA_AS_END + DATA_WIN_SIZE &&
            (src1 + DATA_OPS_SRC1 <= dst || dst + DATA_OPS_DST <= src1),
         "data allocations [0x%" PRIx64 ", +0x%" PRIx64 ") / [0x%" PRIx64
         ", +0x%" PRIx64 ") overlap or leave the window", src1, DATA_OPS_SRC1,
         dst, DATA_OPS_DST);
   CHECK(panvk_data_va_contains(&data, dst, DATA_OPS_DST),
         "panvk_data_va_contains missed the second data allocation");

   /* 数据窗是 4 GiB 对齐整窗，内部对象仍在首 4 GiB 窗内、不跨边界 */
   CHECK((data.window_start[0] % DATA_WIN_SIZE) == 0 &&
            (data.window_start[0] / DATA_WIN_SIZE) ==
               (DATA_AS_END / DATA_WIN_SIZE),
         "data window 0x%" PRIx64 " is not the next 4 GiB aligned window",
         data.window_start[0]);
   CHECK(used >= AS_WIN_BASE && used + DATA_OPS_USED <= DATA_AS_END &&
            (used / DATA_WIN_SIZE) == (DATA_AS_START / DATA_WIN_SIZE),
         "internal object [0x%" PRIx64 ", 0x%" PRIx64 ") is not strictly inside the "
         "first 4 GiB window", used, used + DATA_OPS_USED);
   CHECK(data.window_start[0] >= DATA_AS_END,
         "data window overlaps the first window");

   /* 真实统计填充 + 格式化：data_heap 用量与窗口数进诊断行 */
   struct panvk_va_stats st = {0};

   st.start = DATA_AS_START;
   st.size = DATA_AS_HEAP;
   st.used = DATA_OPS_USED;
   panvk_va_stats_fill_data(&st, &data, &data_heap);
   CHECK(st.data_windows == 1 && st.data_size == PANVK_AS_DATA_WINDOW_USABLE &&
            st.data_used == DATA_OPS_SRC1 + DATA_OPS_DST &&
            st.data_largest_free ==
               util_vma_heap_get_max_free_continuous_size(&data_heap),
         "fill_data stats: windows %u size 0x%" PRIx64 " used 0x%" PRIx64
         " largest 0x%" PRIx64, st.data_windows, st.data_size, st.data_used,
         st.data_largest_free);
   panvk_format_alloc_failure(line, sizeof(line), PANVK_ALLOC_FAIL_VA_HEAP,
                              "vkAllocateMemory", DATA_OPS_SRC1, align, 0, &st);
   char data_seg[192];

   snprintf(data_seg, sizeof(data_seg),
            "; data VA heap used 0x%" PRIx64 " of 0x%" PRIx64
            " (1 window(s)), largest free 0x%" PRIx64,
            st.data_used, st.data_size, st.data_largest_free);
   CHECK(strstr(line, "GPU VA used 0xc4247240 of 0xfe000000") != NULL &&
            strstr(line, data_seg) != NULL,
         "new diagnostic: %s", line);

   /* 容量上限 helper 三个分支 */
   CHECK(panvk_va_heap_cap(4ull << 30, PANVK_AS_DATA_WINDOW_MAX, true) >=
            9169ull * 1024 * 1024,
         "capable full-window cap should cover the 9169 MiB heap");
   CHECK(panvk_va_heap_cap(4ull << 30, PANVK_AS_DATA_WINDOW_MAX, false) ==
            (4ull << 30) - (32ull << 20),
         "no-grow cap should clip to the 4064 MiB single first window");
   CHECK(panvk_va_heap_cap(3ull << 30, PANVK_AS_DATA_WINDOW_MAX, false) ==
            (3ull << 30),
         "fallback cap should be the 3 GiB single window");

   printf("backend-ops replay: internal 0x%" PRIx64 " in first window [0x%" PRIx64
          ", 0x%" PRIx64 "); data 0x%" PRIx64 " + 0x%" PRIx64 " in %u new "
          "window(s) [0x%" PRIx64 ", 0x%" PRIx64 ")\n",
          DATA_OPS_USED, DATA_AS_START, DATA_AS_END, DATA_OPS_SRC1,
          DATA_OPS_DST, data.windows, data.window_start[0],
          data.window_start[0] + data.window_size[0]);

   util_vma_heap_free(&data_heap, src1, DATA_OPS_SRC1);
   util_vma_heap_free(&data_heap, dst, DATA_OPS_DST);
   CHECK(data.size - data_heap.free_size == 0,
         "data heap still used 0x%" PRIx64 " after free",
         data.size - data_heap.free_size);
   util_vma_heap_finish(&as_heap);
   util_vma_heap_finish(&data_heap);
}

/* 回放在首窗外按地址开数据窗（D12-MEM-GVA）：数据窗里的一段按地址预留，从数据堆
 * 挪进预留池；之后按给定地址从预留池取，自选的数据堆分配不落进这一段；释放的分账
 * 先判预留范围，再判数据窗，其余回首窗（panvk_va_free_app）。 */
static void
check_data_window_reserve(void)
{
   const uint64_t win = UINT64_C(0x300000000);
   const uint64_t res_start = win + UINT64_C(0x40000000);
   const uint64_t res_end = res_start + HEAP_BYTES;
   struct replay_heap h;
   struct util_vma_heap data_heap;
   struct panvk_data_heap data = {0};
   enum panvk_va_replay_class cls;
   uint64_t free_pool, free_data, free_first, auto_va, first_va, data_va;

   replay_heap_init(&h);
   util_vma_heap_init(&data_heap, 0, 0);

   /* 按地址开数据窗：整窗灌进数据堆（顶部隔开相邻窗的一段不灌） */
   CHECK(panvk_data_va_add_window(&data_heap, &data, win, UINT64_C(0x100000000)),
         "the data window at 0x%" PRIx64 " opens", win);
   CHECK(!panvk_data_va_add_window(&data_heap, &data, win,
                                   UINT64_C(0x100000000)),
         "the same window cannot be added twice");
   CHECK(data.windows == 1 && data.size == PANVK_AS_DATA_WINDOW_USABLE &&
            data_heap.free_size == PANVK_AS_DATA_WINDOW_USABLE,
         "one window of 0x%" PRIx64 " usable bytes", data.size);

   /* 数据窗里的一段挪进预留池 */
   CHECK(panvk_va_replay_reserve(&data_heap, &h.pool, &h.table, res_start,
                                 res_end),
         "the data-window range [0x%" PRIx64 ", 0x%" PRIx64 ") is reserved",
         res_start, res_end);
   CHECK(data_heap.free_size == PANVK_AS_DATA_WINDOW_USABLE - HEAP_BYTES &&
            h.pool.free_size == HEAP_BYTES &&
            data.size - data_heap.free_size == HEAP_BYTES,
         "the reserved range left the data heap and counts as used there");

   /* 按给定地址从预留池取成功 */
   CHECK(panvk_va_replay_alloc_at(&h.main, &h.pool, &h.table, res_start,
                                  HEAP_BYTES),
         "allocation at the reserved data-window address comes from the pool");
   CHECK(h.pool.free_size == 0, "the pool range is taken");

   /* 自选的数据堆分配不落进这一段 */
   auto_va = util_vma_heap_alloc(&data_heap, UINT64_C(0x80000000), PAGE_64K);
   CHECK(auto_va != 0 &&
            (auto_va + UINT64_C(0x80000000) <= res_start || auto_va >= res_end),
         "an automatic data allocation 0x%" PRIx64 " avoids the reserved range",
         auto_va);
   data_va = auto_va;

   /* 首窗里的一段（自选） */
   first_va = util_vma_heap_alloc(&h.main, PAGE_64K, PAGE_64K);
   CHECK(first_va >= HEAP_START, "first-window allocation");

   free_pool = h.pool.free_size;
   free_data = data_heap.free_size;
   free_first = h.main.free_size;

   /* 释放：预留池里的数据窗地址回预留池，不回数据堆 */
   CHECK(panvk_va_free_app(&h.main, &h.pool, &h.table, &data_heap, &data,
                           res_start, HEAP_BYTES, &cls) ==
               PANVK_VA_SOURCE_POOL &&
            cls == PANVK_VA_REPLAY_CLASS_POOL &&
            h.pool.free_size == free_pool + HEAP_BYTES &&
            data_heap.free_size == free_data,
         "a reserved data-window range goes back to the pool, not the data "
         "heap (pool free 0x%" PRIx64 ", data free 0x%" PRIx64 ")",
         h.pool.free_size, data_heap.free_size);
   /* 再按给定地址取一次仍成功 */
   CHECK(panvk_va_replay_alloc_at(&h.main, &h.pool, &h.table, res_start,
                                  HEAP_BYTES),
         "the reserved range can be taken at its address again");
   util_vma_heap_free(&h.pool, res_start, HEAP_BYTES);

   /* 数据窗里不在预留范围的一段回数据堆 */
   CHECK(panvk_va_free_app(&h.main, &h.pool, &h.table, &data_heap, &data,
                           data_va, UINT64_C(0x80000000), &cls) ==
               PANVK_VA_SOURCE_DATA &&
            cls == PANVK_VA_REPLAY_CLASS_MAIN &&
            data_heap.free_size == free_data + UINT64_C(0x80000000),
         "a data-window range outside the reserved ranges goes back to the "
         "data heap");

   /* 首窗的一段回首窗 */
   CHECK(panvk_va_free_app(&h.main, &h.pool, &h.table, &data_heap, &data,
                           first_va, PAGE_64K, &cls) ==
               PANVK_VA_SOURCE_FIRST &&
            h.main.free_size == free_first + PAGE_64K,
         "a first-window range goes back to the first-window heap");

   util_vma_heap_finish(&data_heap);
   util_vma_heap_finish(&h.main);
   util_vma_heap_finish(&h.pool);
}

int
main(void)
{
   check_two_ledgers();
   check_reserve_over_allocation();
   check_empty_table();
   check_two_ranges();
   check_probe_buffer_size();
   check_data_heap_backend_ops();
   check_data_window_reserve();

   printf("panvk_va_replay_test: %s (%d checks failed)\n",
          failures == 0 ? "PASS" : "FAIL", failures);

   return failures == 0 ? 0 : 1;
}
