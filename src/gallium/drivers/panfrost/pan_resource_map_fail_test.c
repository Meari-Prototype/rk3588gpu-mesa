/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 资源映射失败时的原因行（pan_resource_map_fail.h），主机单测。
 *
 * 主机上无法创建 panfrost 屏幕与上下文（须有 WDDM 设备），PC 单测档也不编译
 * gallium 的 panfrost，因此 panfrost_ptr_map 本身没有 PC 单测。这里向它调用的
 * 纯函数输入取值：
 *   - 原因表：每个原因都有写法；越界的原因（等于与大于原因数）没有写法，计数
 *     不变，生成的行写"unknown reason"。
 *   - 同一原因仅写第一次：每个原因第一次返回真、之后返回假，计数仍增加；各原因
 *     互不影响。
 *   - 原因行：输入开发板实测的取值，核对对象、字节数、返回码与设备移除标志都在
 *     行中。
 *     开发板实测（资源管理器的用户态驱动日志，设备被移除后）：
 *       SharedSync #1061 (ResourceCopyRegion): hAllocation=0xc0003a80 ...
 *       MESA: error: D3DKMTCreateAllocation2 failed (nt=0xC00002B6, size=45056)
 *     取其中的分配句柄 0xc0003a80（被拷贝的共享资源）、分配大小 45056 字节与
 *     NTSTATUS 0xC00002B6（STATUS_DEVICE_REMOVED，即设备已移除）。格式名、布局
 *     与映射范围是设想值。
 *   - 缓冲大小：每个原因都用各字段的最长取值生成一行，核对行长小于
 *     PAN_MAP_FAIL_LINE_MAX，不被截断。
 *   - 映射要等 GPU 时的诊断（D3D-PRES-CAPT 录屏）：访问记录取第一项、报忙
 *     说明的写法（点在不在本上下文已交出的范围里）、分段等待"第 1、2、4、8… 段
 *     写一行、不到半段回来按失败"的判定，以及驱动里实际运行的分段循环
 *     pan_map_wait_segmented（假时钟：第一段到点不写行、段满接着等、到点补一行、
 *     提前回来回 false）与两种行的写法和缓冲大小。
 * 文档：D3D-GAL-LOST
 */

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "pan_resource_map_fail.h"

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

#define CHECK_HAS(line, needle)                                                \
   CHECK(strstr((line), (needle)) != NULL, "line lacks \"%s\": %s", (needle),  \
         (line))

#define CHECK_LACKS(line, needle)                                              \
   CHECK(strstr((line), (needle)) == NULL, "line has \"%s\": %s", (needle),    \
         (line))

/* 每个原因都有写法；会失败的调用与"是否来自内核调用"按原因核对 */
static void
test_reason_table(void)
{
   for (unsigned r = 0; r < PAN_MAP_FAIL_REASON_COUNT; r++) {
      const struct pan_map_fail_reason_desc *d =
         pan_map_fail_reason_desc((enum pan_map_fail_reason)r);

      CHECK(d != NULL, "reason %u has no description", r);
      if (d)
         CHECK(d->what && d->what[0], "reason %u has an empty description", r);
   }

   const struct pan_map_fail_reason_desc *d;

   d = pan_map_fail_reason_desc(PAN_MAP_FAIL_STAGING_CREATE);
   CHECK(d && d->call && d->ret_is_ptr && d->kernel,
         "staging create: call returns a pointer and comes from the kernel");
   d = pan_map_fail_reason_desc(PAN_MAP_FAIL_STAGING_MMAP);
   CHECK(d && d->call && !d->ret_is_ptr && d->kernel,
         "staging mmap: call returns an int and comes from the kernel");
   d = pan_map_fail_reason_desc(PAN_MAP_FAIL_BO_MMAP);
   CHECK(d && d->call && !d->ret_is_ptr && d->kernel,
         "bo mmap: call returns an int and comes from the kernel");
   d = pan_map_fail_reason_desc(PAN_MAP_FAIL_TRANSFER_ALLOC);
   CHECK(d && d->call && d->ret_is_ptr && !d->kernel,
         "transfer alloc: CPU allocation, returns a pointer");
   d = pan_map_fail_reason_desc(PAN_MAP_FAIL_TILED_BUFFER);
   CHECK(d && d->call && d->ret_is_ptr && !d->kernel,
         "tiled buffer: CPU allocation, returns a pointer");
   d = pan_map_fail_reason_desc(PAN_MAP_FAIL_INDEX_PERSISTENT_WRITE);
   CHECK(d && !d->call && !d->kernel, "index persistent write: a refusal");

   /* 越界：等于原因数、再大一个、全 1 */
   CHECK(pan_map_fail_reason_desc(PAN_MAP_FAIL_REASON_COUNT) == NULL,
         "REASON_COUNT must have no description");
   CHECK(pan_map_fail_reason_desc(
            (enum pan_map_fail_reason)(PAN_MAP_FAIL_REASON_COUNT + 1)) == NULL,
         "REASON_COUNT + 1 must have no description");
   CHECK(pan_map_fail_reason_desc((enum pan_map_fail_reason)UINT_MAX) == NULL,
         "UINT_MAX must have no description");
}

/* 同一原因仅写第一次，之后仅计数；各原因的计数互不影响 */
static void
test_note_once(void)
{
   uint32_t counts[PAN_MAP_FAIL_REASON_COUNT] = {0};

   for (unsigned r = 0; r < PAN_MAP_FAIL_REASON_COUNT; r++) {
      enum pan_map_fail_reason reason = (enum pan_map_fail_reason)r;

      /* 后面的原因还没出现过 */
      for (unsigned o = r; o < PAN_MAP_FAIL_REASON_COUNT; o++)
         CHECK(counts[o] == 0, "reason %u counted before use (%u)", o,
               counts[o]);

      CHECK(pan_map_fail_note(counts, reason), "reason %u: first must log", r);
      CHECK(!pan_map_fail_note(counts, reason), "reason %u: second must not log",
            r);
      CHECK(!pan_map_fail_note(counts, reason), "reason %u: third must not log",
            r);
      CHECK(counts[r] == 3, "reason %u: count %u, expected 3", r, counts[r]);
   }

   /* 越界的原因不计数，返回假 */
   CHECK(!pan_map_fail_note(counts, PAN_MAP_FAIL_REASON_COUNT),
         "REASON_COUNT must not log");
   CHECK(!pan_map_fail_note(counts, (enum pan_map_fail_reason)UINT_MAX),
         "UINT_MAX must not log");
   for (unsigned r = 0; r < PAN_MAP_FAIL_REASON_COUNT; r++)
      CHECK(counts[r] == 3, "reason %u changed by an out-of-range note (%u)", r,
            counts[r]);
}

/* 开发板实测的那一次：设备被移除后，创建 AFBC 暂存资源失败 */
static void
test_board_staging_create(void)
{
   struct pan_map_fail_info info = {
      .reason = PAN_MAP_FAIL_STAGING_CREATE,
      .rsrc = (const void *)(uintptr_t)0x1000,
      .alloc = 0xc0003a80u,
      .owner = 0,
      .format = "B8G8R8A8_UNORM",
      .modifier = 0x0800000000000071ull,
      .level = 0,
      .x = 0, .y = 0, .z = 0,
      .width = 64, .height = 40, .depth = 1,
      .bytes = 45056,
      .ret = 0,
      .device_removed = true,
   };
   char line[PAN_MAP_FAIL_LINE_MAX];
   int n = pan_map_fail_format(line, sizeof(line), &info);

   CHECK(n > 0 && (unsigned)n < sizeof(line), "length %d", n);
   CHECK(strncmp(line, "panfrost: map failed: ", 22) == 0, "prefix: %s", line);
   CHECK_HAS(line, "AFBC/AFRC staging resource creation");
   CHECK_HAS(line, "(resource_create returned NULL)");
   CHECK_HAS(line, " alloc=0xc0003a80 ");
   CHECK_HAS(line, " owner=0x0 ");
   CHECK_HAS(line, " format=B8G8R8A8_UNORM ");
   CHECK_HAS(line, " modifier=0x800000000000071 ");
   CHECK_HAS(line, " level=0 box=0,0,0 64x40x1 ");
   CHECK_HAS(line, " bytes=45056 ");
   CHECK_HAS(line, " device_removed=1;");
   CHECK_HAS(line, "map returns NULL");
   CHECK_HAS(line, "NTSTATUS on the preceding pan_wddm_kmod line");
}

/* 映射到 CPU 失败：返回码按整数写 */
static void
test_mmap_line(void)
{
   static const enum pan_map_fail_reason reasons[] = {
      PAN_MAP_FAIL_STAGING_MMAP,
      PAN_MAP_FAIL_BO_MMAP,
   };

   for (unsigned i = 0; i < sizeof(reasons) / sizeof(reasons[0]); i++) {
      struct pan_map_fail_info info = {
         .reason = reasons[i],
         .alloc = 0xc0003a80u,
         .format = "R8G8B8A8_UNORM",
         .width = 256, .height = 1, .depth = 1,
         .bytes = 45056,
         .ret = -1,
         .device_removed = true,
      };
      char line[PAN_MAP_FAIL_LINE_MAX];

      pan_map_fail_format(line, sizeof(line), &info);
      CHECK_HAS(line, "map failed: ");
      CHECK_HAS(line, "(panfrost_bo_mmap returned -1)");
      CHECK_HAS(line, " bytes=45056 ");
      CHECK_HAS(line, " device_removed=1;");
      CHECK_HAS(line, "NTSTATUS on the preceding pan_wddm_kmod line");
   }
}

/* CPU 内存分配失败：不来自内核调用，行中没有 NTSTATUS；设备未被移除 */
static void
test_cpu_alloc_line(void)
{
   struct pan_map_fail_info info = {
      .reason = PAN_MAP_FAIL_TILED_BUFFER,
      .format = "R8G8B8A8_UNORM",
      .modifier = 0x0800000000000001ull,
      .level = 2,
      .x = 16, .y = 8, .z = 0,
      .width = 32, .height = 32, .depth = 1,
      .bytes = 4096,
      .device_removed = false,
   };
   char line[PAN_MAP_FAIL_LINE_MAX];

   pan_map_fail_format(line, sizeof(line), &info);
   CHECK_HAS(line, "map failed: tiled-layout CPU staging buffer allocation");
   CHECK_HAS(line, "(ralloc_size returned NULL)");
   CHECK_HAS(line, " level=2 box=16,8,0 32x32x1 ");
   CHECK_HAS(line, " bytes=4096 ");
   CHECK_HAS(line, " device_removed=0;");
   CHECK_LACKS(line, "NTSTATUS");

   info.reason = PAN_MAP_FAIL_TRANSFER_ALLOC;
   pan_map_fail_format(line, sizeof(line), &info);
   CHECK_HAS(line, "(rzalloc returned NULL)");
   CHECK_LACKS(line, "NTSTATUS");
}

/* 拒绝：不写"哪个调用返回了什么"，行中也没有 NTSTATUS */
static void
test_refusal_line(void)
{
   struct pan_map_fail_info info = {
      .reason = PAN_MAP_FAIL_INDEX_PERSISTENT_WRITE,
      .format = "R8_UINT",
      .modifier = 0,
      .width = 1024, .height = 1, .depth = 1,
      .bytes = 1024,
   };
   char line[PAN_MAP_FAIL_LINE_MAX];

   pan_map_fail_format(line, sizeof(line), &info);
   CHECK(strncmp(line, "panfrost: map refused: ", 23) == 0, "prefix: %s", line);
   CHECK_HAS(line, "index buffer");
   CHECK_LACKS(line, " returned ");
   CHECK_LACKS(line, "NTSTATUS");
   CHECK_HAS(line, " bytes=1024 ");
}

/* 暂存往返做不了的拒绝：写资源、格式、修饰符、级与盒，不写调用与 NTSTATUS。
 * 取值是平铺资源的 96 位纹理（设想值，尚未上板）：16x16 交错布局
 * （0x0800000000000001）、第 3 级、盒 8x8x1，没有 BO（alloc 为 0） */
static void
test_staging_copy_line(void)
{
   struct pan_map_fail_info info = {
      .reason = PAN_MAP_FAIL_STAGING_COPY,
      .rsrc = (const void *)(uintptr_t)0x1000,
      .format = "R32G32B32_FLOAT",
      .modifier = 0x0800000000000001ull,
      .level = 3,
      .x = 0, .y = 0, .z = 0,
      .width = 8, .height = 8, .depth = 1,
   };
   const struct pan_map_fail_reason_desc *d =
      pan_map_fail_reason_desc(PAN_MAP_FAIL_STAGING_COPY);
   char line[PAN_MAP_FAIL_LINE_MAX];

   CHECK(d && !d->call && !d->kernel && !d->at_unmap,
         "staging copy: a refusal at map time");
   pan_map_fail_format(line, sizeof(line), &info);
   CHECK(strncmp(line, "panfrost: map refused: ", 23) == 0, "prefix: %s", line);
   CHECK_HAS(line, "neither blit nor block copy");
   CHECK_HAS(line, " format=R32G32B32_FLOAT modifier=0x800000000000001 ");
   CHECK_HAS(line, " level=3 box=0,0,0 8x8x1 ");
   CHECK_HAS(line, "map returns NULL");
   CHECK_LACKS(line, " returned ");
   CHECK_LACKS(line, "NTSTATUS");
}

/* unmap 时转线性布局要新建 BO 而无法创建：资源保留交错布局，行尾写"保留并写回"
 * 而不是"map returns NULL"。取值按开发板实测的设备移除那一组：分配句柄
 * 0xc0003a80、NTSTATUS 0xC00002B6 已由 kmod 行写出；资源是 8x1024 的 R8_UNORM
 * 16x16 交错布局（设想值：交错布局 1 列 64 行微块共 16384 字节，原 BO 也是 16384
 * 字节；线性布局行距按 64 字节对齐，64 x 1024 = 65536 字节，要新建 BO）。 */
static void
test_linear_convert_line(void)
{
   struct pan_map_fail_info info = {
      .reason = PAN_MAP_FAIL_LINEAR_CONVERT_BO,
      .alloc = 0xc0003a80u,
      .format = "R8_UNORM",
      .modifier = 0x0800000000000001ull,
      .width = 8, .height = 1024, .depth = 1,
      .bytes = 65536,
      .device_removed = true,
   };
   const struct pan_map_fail_reason_desc *d =
      pan_map_fail_reason_desc(PAN_MAP_FAIL_LINEAR_CONVERT_BO);
   char line[PAN_MAP_FAIL_LINE_MAX];

   CHECK(d && d->call && d->ret_is_ptr && d->kernel && d->at_unmap,
         "linear convert: a kernel-backed failure written at unmap");

   pan_map_fail_format(line, sizeof(line), &info);
   CHECK_HAS(line, "map failed: linear-layout BO creation at unmap");
   CHECK_HAS(line, "(panfrost_bo_create returned NULL)");
   CHECK_HAS(line, " alloc=0xc0003a80 ");
   CHECK_HAS(line, " bytes=65536 ");
   CHECK_HAS(line, " device_removed=1;");
   CHECK_HAS(line, "the 16x16 interleaved layout is kept and written back");
   CHECK_LACKS(line, "map returns NULL");
   CHECK_HAS(line, "NTSTATUS on the preceding pan_wddm_kmod line");

   /* 其余原因的行尾不变 */
   for (unsigned r = 0; r < PAN_MAP_FAIL_REASON_COUNT; r++) {
      if (r == PAN_MAP_FAIL_LINEAR_CONVERT_BO)
         continue;
      info.reason = (enum pan_map_fail_reason)r;
      pan_map_fail_format(line, sizeof(line), &info);
      CHECK_HAS(line, "map returns NULL");
   }
}

/* 越界的原因：仅写一行"unknown reason"，不读其余字段 */
static void
test_unknown_reason_line(void)
{
   struct pan_map_fail_info info = {
      .reason = PAN_MAP_FAIL_REASON_COUNT,
   };
   char line[PAN_MAP_FAIL_LINE_MAX];

   pan_map_fail_format(line, sizeof(line), &info);
   CHECK_HAS(line, "unknown reason");
}

/* 各字段都取最长值时，每个原因的行长都小于 PAN_MAP_FAIL_LINE_MAX */
static void
test_line_fits(void)
{
   /* 比任何 util_format_short_name 都长的格式名 */
   static const char long_format[] =
      "R32G32B32A32_SSCALED_LONGEST_FORMAT_NAME_XXXXXXXX";

   for (unsigned r = 0; r < PAN_MAP_FAIL_REASON_COUNT; r++) {
      struct pan_map_fail_info info = {
         .reason = (enum pan_map_fail_reason)r,
         .rsrc = (const void *)UINTPTR_MAX,
         .alloc = UINT32_MAX,
         .owner = UINT64_MAX,
         .format = long_format,
         .modifier = UINT64_MAX,
         .level = UINT_MAX,
         .x = INT_MIN, .y = INT_MIN, .z = INT_MIN,
         .width = INT_MIN, .height = INT_MIN, .depth = INT_MIN,
         .bytes = UINT64_MAX,
         .ret = INT_MIN,
         .device_removed = true,
      };
      char line[PAN_MAP_FAIL_LINE_MAX];
      int n = pan_map_fail_format(line, sizeof(line), &info);

      CHECK(n > 0 && (unsigned)n < sizeof(line),
            "reason %u: worst-case line needs %d bytes, buffer is %u", r, n,
            PAN_MAP_FAIL_LINE_MAX);
   }
}

/* ---- 映射要等 GPU 时的诊断（D3D-PRES-CAPT 录屏） ----
 *
 * 开发板现场（驱动包，D3D-PRES-CAPT:record 的 rec-sw-gpu）：录屏在
 * Finalize 里卡满 30 s，用户态驱动日志末尾一组是
 *   ResourceCopyRegion / ResourceMap / ResourceMap / ResourceMap（之后再无入口），
 * 前面 79 组都是复制之后报忙一两次、第三次映射成功再 Unmap；采样到的报忙行
 * （ResourceMap #720、#780）原因是 driver map would block，资源
 * hResource=000002018F4FE330、hAllocation=0x0。点值开发板没有记，下面的点与读数是设想值，按"第一次报忙交出写者、第二次已交出
 * 没到点"的形状取。 */

/* 访问记录取 pending 与第一项：到点的、点 0 的项跳过，饱和值算没到 */
static void
test_map_wait_records(void)
{
   struct pan_map_wait_note n = {0};
   /* 本上下文写过（812，读数 810）、别的上下文只读过（写点 0）、别的上下文写过
    * 且已到点 */
   const uint64_t points[] = {812, 0, 40};
   const uint64_t current[] = {810, 7, 40};
   const bool self[] = {true, false, false};

   pan_map_wait_note_records(&n, 3, points, current, self);
   CHECK(n.pending == 1 && n.first_self && n.point == 812 && n.current == 810,
         "records: pending=%u self=%d point=%llu current=%llu", n.pending,
         n.first_self, (unsigned long long)n.point,
         (unsigned long long)n.current);

   /* 第一项到点、第二项是别的上下文且栅栏饱和（设备丢失）：算没到，第一项取它 */
   const uint64_t points2[] = {5, 9, 11};
   const uint64_t current2[] = {5, UINT64_MAX, 3};
   const bool self2[] = {true, false, true};

   pan_map_wait_note_records(&n, 3, points2, current2, self2);
   CHECK(n.pending == 2 && !n.first_self && n.point == 9 &&
            n.current == UINT64_MAX,
         "records with TDR: pending=%u self=%d point=%llu", n.pending,
         n.first_self, (unsigned long long)n.point);

   /* 全部到点：pending 0，第一项清零 */
   pan_map_wait_note_records(&n, 1, points, (const uint64_t[]){812}, self);
   CHECK(n.pending == 0 && n.point == 0 && n.current == 0 && !n.first_self,
         "all reached: pending=%u point=%llu", n.pending,
         (unsigned long long)n.point);
}

/* 报忙说明：原因名、第一项、点在不在已交出范围、未交出批数都在文字里 */
static void
test_map_busy_note(void)
{
   char text[PAN_MAP_WAIT_NOTE_MAX];

   for (unsigned w = 0; w < PAN_MAP_BUSY_WHY_COUNT; w++) {
      const char *name = pan_map_busy_why_name((enum pan_map_busy_why)w);

      CHECK(name && strcmp(name, "?") != 0, "why %u has no name", w);
      for (unsigned v = 0; v < w; v++)
         CHECK(strcmp(name, pan_map_busy_why_name((enum pan_map_busy_why)v)),
               "why %u and %u share the name %s", w, v, name);
   }
   CHECK(strcmp(pan_map_busy_why_name(PAN_MAP_BUSY_WHY_COUNT), "?") == 0,
         "out-of-range why should be \"?\"");

   /* 第一次报忙：写它的批还在本上下文里，当场交出；点 812 已在交出范围 */
   struct pan_map_wait_note n = {
      .why = PAN_MAP_BUSY_WRITER_FLUSHED,
      .pending = 1, .first_self = true, .point = 812, .current = 810,
      .ctx_point = 812, .ctx_value = 810, .unsubmitted = 0,
   };
   pan_map_wait_note_format(text, sizeof(text), &n);
   CHECK_HAS(text, "busy=unsubmitted-writer-flushed");
   CHECK_HAS(text, "pending=1 first=self point=812 current=810 submitted=yes");
   CHECK_HAS(text, "ctx-submitted=812 ctx-fence=810 unsubmitted-batches=0 "
                   "last-submit-gpu-waits=0 paging-point=0 paging-fence=0");
   CHECK_LACKS(text, "(TDR)");

   /* 记录里的点越过本上下文已交出的最后一个点：驱动自己的错，写 submitted=no；
    * 同一块 BO 还被一个未交出的批用着；最近一次提交排在一个别的上下文的点与一个
    * 没到的分页点后面 */
   n.why = PAN_MAP_BUSY_SUBMITTED;
   n.point = 813;
   n.unsubmitted = 1;
   n.gpu_waits = 1;
   n.paging_point = 77;
   n.paging_value = 76;
   pan_map_wait_note_format(text, sizeof(text), &n);
   CHECK_HAS(text, "busy=submitted-access-pending");
   CHECK_HAS(text, "point=813 current=810 submitted=no");
   CHECK_HAS(text, "unsubmitted-batches=1 last-submit-gpu-waits=1 "
                   "paging-point=77 paging-fence=76");

   /* 别的上下文的点：看不到那一侧交到哪里；栅栏饱和标 (TDR) */
   n.first_self = false;
   n.current = UINT64_MAX;
   n.ctx_value = UINT64_MAX;
   pan_map_wait_note_format(text, sizeof(text), &n);
   CHECK_HAS(text, "first=other point=813 current=18446744073709551615(TDR) "
                   "submitted=other-context");
   CHECK_HAS(text, "ctx-fence=18446744073709551615(TDR)");

   /* 没有没到点的项（例如只有 GPU 地址的资源按上下文栅栏判忙） */
   struct pan_map_wait_note ctx_only = {
      .why = PAN_MAP_BUSY_CTX_FENCE, .ctx_point = 9, .ctx_value = 8,
   };
   pan_map_wait_note_format(text, sizeof(text), &ctx_only);
   CHECK_HAS(text, "busy=context-fence-pending pending=0 first=- point=0 "
                   "current=0 submitted=-");
}

/* 分段等待的判定：第 1、2、4、8… 段写；不到半段回来不算段满 */
static void
test_map_wait_schedule(void)
{
   for (uint32_t s = 0; s <= 40; s++) {
      const bool want = s == 1 || s == 2 || s == 4 || s == 8 || s == 16 ||
                        s == 32;

      CHECK(pan_map_wait_log_due(s) == want, "segment %u: due=%d", s,
            pan_map_wait_log_due(s));
   }

   const uint64_t seg = (uint64_t)PAN_MAP_WAIT_SEGMENT_MS * 1000000u;

   CHECK(pan_map_wait_segment_full(seg, seg), "a full segment is full");
   CHECK(pan_map_wait_segment_full(seg / 2u, seg), "half a segment is full");
   CHECK(!pan_map_wait_segment_full(seg / 2u - 1u, seg),
         "less than half a segment is an early return");
   CHECK(!pan_map_wait_segment_full(0, seg), "an immediate return is early");
}

/* 假时钟与假等待：前 full 段等满（时钟走一段），之后按 outcome 到点或提前回来 */
struct fake_wait {
   uint64_t now;
   uint32_t calls;
   uint32_t full;
   bool reach;           /* 段满之后这一次到点（true）还是提前失败（false） */
   uint32_t reports;
   bool report_reached[16];
   uint32_t report_segment[16];
   uint64_t report_ms[16];
};

static bool
fake_wait_wait(void *p, uint64_t segment_ns)
{
   struct fake_wait *f = p;

   if (f->calls++ < f->full) {
      f->now += segment_ns;
      return false;
   }
   f->now += 1000000u; /* 1 ms 之后回来 */
   return f->reach;
}

static uint64_t
fake_wait_now(void *p)
{
   return ((struct fake_wait *)p)->now;
}

static void
fake_wait_report(void *p, bool reached, uint32_t segment, uint64_t waited_ns)
{
   struct fake_wait *f = p;

   if (f->reports < 16) {
      f->report_reached[f->reports] = reached;
      f->report_segment[f->reports] = segment;
      f->report_ms[f->reports] = waited_ns / 1000000u;
   }
   f->reports++;
}

static const struct pan_map_wait_ops fake_wait_ops = {
   .wait = fake_wait_wait,
   .now_ns = fake_wait_now,
   .report = fake_wait_report,
};

static void
test_map_wait_segmented(void)
{
   /* 第一段就到点：不写行（热路径只有一次等待） */
   struct fake_wait f = {.now = 5, .full = 0, .reach = true};

   CHECK(pan_map_wait_segmented(&fake_wait_ops, &f) && f.calls == 1 &&
            f.reports == 0,
         "reached at once: calls=%u reports=%u", f.calls, f.reports);

   /* 开发板卡满 30 s 时等满 15 段，在第 1、2、4、8 段（2、4、8、16 s）各写一行。
    * 这里前 16 段等满、第 17 段到点：第 1、2、4、8、16 段写"还在等"，到点后写
    * 一行（等满 16 段，32 s 又 1 ms） */
   f = (struct fake_wait){.now = 5, .full = 16, .reach = true};
   CHECK(pan_map_wait_segmented(&fake_wait_ops, &f), "should reach");
   CHECK(f.calls == 17 && f.reports == 6, "calls=%u reports=%u", f.calls,
         f.reports);
   const uint32_t segs[] = {1, 2, 4, 8, 16};
   for (unsigned i = 0; i < 5 && i < f.reports; i++)
      CHECK(!f.report_reached[i] && f.report_segment[i] == segs[i] &&
               f.report_ms[i] == segs[i] * PAN_MAP_WAIT_SEGMENT_MS,
            "report %u: reached=%d segment=%u ms=%llu", i, f.report_reached[i],
            f.report_segment[i], (unsigned long long)f.report_ms[i]);
   CHECK(f.reports >= 6 && f.report_reached[5] && f.report_segment[5] == 16 &&
            f.report_ms[5] == 16 * PAN_MAP_WAIT_SEGMENT_MS + 1,
         "reached report: reached=%d segment=%u ms=%llu", f.report_reached[5],
         f.report_segment[5], (unsigned long long)f.report_ms[5]);

   /* 三段之后设备丢失（等待 1 ms 就回来、没到点）：回 false，不再等，与一次
    * 等到底的失败结果相同；已写的两行之后不写"到点" */
   f = (struct fake_wait){.now = 5, .full = 3, .reach = false};
   CHECK(!pan_map_wait_segmented(&fake_wait_ops, &f) && f.calls == 4 &&
            f.reports == 2,
         "early failure: calls=%u reports=%u", f.calls, f.reports);

   /* 第一段就提前失败：一行都不写 */
   f = (struct fake_wait){.now = 5, .full = 0, .reach = false};
   CHECK(!pan_map_wait_segmented(&fake_wait_ops, &f) && f.calls == 1 &&
            f.reports == 0,
         "immediate failure: calls=%u reports=%u", f.calls, f.reports);
}

/* 读回等待的两种行：对象、段号、已等毫秒数与报忙说明都在行里；行里有
 * "CPU wait"，开发板 capture-check 转出 CAPDIAG umd 段时按 /cpu wait/i 挑行 */
static void
test_map_wait_lines(void)
{
   const struct pan_map_wait_note n = {
      .why = PAN_MAP_BUSY_SUBMITTED,
      .pending = 1, .first_self = true, .point = 812, .current = 810,
      .ctx_point = 812, .ctx_value = 810,
   };
   char line[PAN_MAP_WAIT_LINE_MAX];

   pan_map_wait_line(line, sizeof(line), false, 4, 8000,
                     (const void *)(uintptr_t)0x2018f4fe330ull, 0, 8294400,
                     "B8G8R8A8_UNORM", &n);
   CHECK_HAS(line, "panfrost: read-back map CPU wait still pending: segment 4, "
                   "waited 8000 ms");
   CHECK_HAS(line, "alloc=0x0 bytes=8294400 format=B8G8R8A8_UNORM; "
                   "busy=submitted-access-pending pending=1 first=self "
                   "point=812 current=810 submitted=yes");
   CHECK_HAS(line, "the wait goes on");

   pan_map_wait_line(line, sizeof(line), true, 4, 8123, NULL, 0, 0, NULL, &n);
   CHECK_HAS(line, "panfrost: read-back map CPU wait reached after 8123 ms "
                   "(4 full segment(s) of 2000 ms)");
   CHECK_HAS(line, "format=?");

   /* 最长取值不截断 */
   static const char long_format[] =
      "R32G32B32A32_SSCALED_LONGEST_FORMAT_NAME_XXXXXXXX";
   const struct pan_map_wait_note worst = {
      .why = PAN_MAP_BUSY_SERVER_WAIT,
      .pending = UINT32_MAX, .first_self = false, .point = UINT64_MAX,
      .current = UINT64_MAX, .ctx_point = UINT64_MAX,
      .ctx_value = UINT64_MAX, .unsubmitted = UINT32_MAX,
      .gpu_waits = UINT32_MAX, .paging_point = UINT64_MAX,
      .paging_value = UINT64_MAX,
   };
   char text[PAN_MAP_WAIT_NOTE_MAX];
   int len = pan_map_wait_note_format(text, sizeof(text), &worst);

   CHECK(len > 0 && (unsigned)len < sizeof(text),
         "worst-case note needs %d bytes, buffer is %u", len,
         PAN_MAP_WAIT_NOTE_MAX);
   for (unsigned r = 0; r < 2; r++) {
      len = pan_map_wait_line(line, sizeof(line), r != 0, UINT32_MAX,
                              UINT64_MAX, (const void *)UINTPTR_MAX, UINT32_MAX,
                              UINT64_MAX, long_format, &worst);
      CHECK(len > 0 && (unsigned)len < sizeof(line),
            "worst-case %s line needs %d bytes, buffer is %u",
            r ? "reached" : "pending", len, PAN_MAP_WAIT_LINE_MAX);
   }
}

int
main(void)
{
   test_reason_table();
   test_note_once();
   test_board_staging_create();
   test_mmap_line();
   test_cpu_alloc_line();
   test_refusal_line();
   test_staging_copy_line();
   test_linear_convert_line();
   test_unknown_reason_line();
   test_line_fits();
   test_map_wait_records();
   test_map_busy_note();
   test_map_wait_schedule();
   test_map_wait_segmented();
   test_map_wait_lines();

   if (failures) {
      printf("pan_resource_map_fail: %d failure(s)\n", failures);
      return 1;
   }
   printf("pan_resource_map_fail: all passed\n");
   return 0;
}
