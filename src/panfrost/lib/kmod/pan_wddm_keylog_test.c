/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD、D12-LOAD-LOG

/*
 * 关键级独立日志通道（pan_wddm_keylog.h）的主机单测：假 sink、假上限/余量、
 * 假时钟（pan_wddm_keylog_set_test_cap/set_test_reserve/set_test_now）。
 *
 * 用例：
 *   A. 上限写满后关键通道仍写出：cap=4096、reserve=256，灌 200 条堆事件把
 *      上限写满并出现 `key log cap reached (4096 bytes)`，再写一条新类事件
 *      （bo-alloc 首行走余量）仍在 sink 里；其后 100 条普通行全被丢弃。
 *   B. 首行详写 + 每秒至多一行 per-sec：假时钟跨 10 秒喂 1000 条 bo-free，
 *      首行恰好 1 条、明细 1000 条、per-sec 恰好 10 条。
 *   C. 明细预算耗尽转汇总：把 bo-free 明细预算压到 4，跨 3 秒喂 100 条不同
 *      字节数的事件，断言 4 条明细（首行 + 3 条紧凑）、per-sec 3 条且 n 合计
 *      100、bytes 和与 min/max 正确；收尾倾出环形缓冲恰好 64 条。
 *   D. 字段与顺序：四类首行的键名、取值与先后次序逐项核对，另核行前缀时间。
 *   E. 文件级：单测目录真写 d3d12umd-<pid>-key.log，断言存在、末段含 keylog
 *      summary、文件大小有界。
 *   F. 双句柄/双状态共写同一文件（B8）：模块持句柄时，测试用另一带读写权限
 *      的句柄（FILE_SHARE_READ|FILE_SHARE_WRITE）打开同一文件应成功（共享模式
 *      含写）；再用纯追加句柄（GENERIC_READ|FILE_APPEND_DATA）在当前模块持写
 *      句柄时写 marker，模块随后再写一行：模块新行在 marker 之后、open 首行
 *      不被覆写（原子追加回归锁）。关掉句柄后模拟同一进程另一个 DLL 重新打开
 *      （首行是同 pid+start 的 open 行）：不截断、旧内容保留、追加第二条 open
 *      行。另测文件已有外部内容（自认 open 首行 + 一段外部内容）时模块打开不
 *      截断，关键行追加在其后（原内容仍在）；以及真实文件长度：外部纯追加句柄
 *      把文件追到超过上限后，模块下一次普通行按已到上限拦下并写 cap 说明
 *      （keylog_refresh_bytes 生效）。
 *   边界：同一 DLL 的静态状态只有一份，另一个 DLL 的“独立静态状态”由第二个
 *   系统文件句柄 + 重置模块状态后重新打开来模拟。模块写句柄与外部纯追加句柄
 *   都是 FILE_APPEND_DATA（无 FILE_WRITE_DATA），每行走系统原子追加、不看各自
 *   文件指针；两 DLL 的 4 MiB 预算仍非原子共享（见 handback.md）。
 *
 * 不链接 libpankmod_lib：本测试直接编 pan_wddm_keylog.c（同一份实现），
 * 只用到 Windows 基础 API。
 */

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_wddm_keylog.h"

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

static char sink_buf[1024 * 1024];
static size_t sink_len;
static unsigned sink_lines;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
   sink_lines++;
}

static void
sink_clear(void)
{
   sink_buf[0] = '\0';
   sink_len = 0;
   sink_lines = 0;
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   size_t n = strlen(sub);
   int c = 0;

   while ((p = strstr(p, sub)) != NULL) {
      c++;
      p += n;
   }
   return c;
}

static int
sink_order(const char *const *needles, unsigned n)
{
   const char *p = sink_buf;

   for (unsigned i = 0; i < n; i++) {
      const char *q = strstr(p, needles[i]);

      if (q == NULL)
         return 0;
      p = q + strlen(needles[i]);
   }
   return 1;
}

static struct pan_wddm_keylog_heap_create_info
heap_create_info(uint64_t size, uint64_t address)
{
   struct pan_wddm_keylog_heap_create_info e = {
      .dev = (const void *)(uintptr_t)0x11,
      .heap = (const void *)(uintptr_t)0x22,
      .h_rt_resource = (const void *)(uintptr_t)0x55,
      .size = size,
      .address = address,
      .pool = 1,
      .cpu_page = 2,
      .flags = 3,
      .h_allocation = 4,
      .create_at = 1,
      .heap_name = "data",
      .owned = 1,
      .runtime_residency = 1,
   };

   return e;
}

static struct pan_wddm_keylog_bo_free_info
bo_free_info(uint64_t size, uint64_t va, unsigned reason, unsigned n_points,
             const uint64_t *points, uint64_t waited_ms)
{
   struct pan_wddm_keylog_bo_free_info e = {
      .dev = (const void *)(uintptr_t)0x33,
      .size = size,
      .va = va,
      .handle = 0x44,
      .flags = 0,
      .label = "Device RW cached memory pool",
      .reason = reason,
      .n_points = n_points,
      .points = points,
      .waited_ms = waited_ms,
   };

   return e;
}

/* 用例 A：上限写满后关键通道仍写出（首行走余量）。 */
static void
case_cap_reserve(void)
{
   const uint64_t base = 1000000;
   unsigned detail_before;

   pan_wddm_keylog_reset_for_test();
   pan_wddm_keylog_set_sink(sink_collect, NULL);
   sink_clear();
   pan_wddm_keylog_set_test_cap(4096);
   pan_wddm_keylog_set_test_reserve(256);
   pan_wddm_keylog_set_test_now(base, 12 * 3600 + 0 * 60 + 0);

   for (unsigned i = 0; i < 200; i++) {
      struct pan_wddm_keylog_heap_create_info e =
         heap_create_info(4096, 0x100000 + i * 4096);

      pan_wddm_keylog_heap_create(&e);
   }
   CHECK(sink_contains("key log cap reached (4096 bytes)"),
         "cap note written: %s", sink_len > 0 ? "yes" : "no");
   CHECK(!sink_contains("key log reserve reached"),
         "reserve is still there after the cap note");
   detail_before = (unsigned)sink_count("heap-create #");
   CHECK(detail_before > 0, "some detail lines fit before the cap");

   /* 另一类的首行走余量：上限写满之后仍写出。 */
   {
      struct pan_wddm_keylog_bo_alloc_info e = {
         .dev = (const void *)(uintptr_t)0x11,
         .size = 0x1d000,
         .va = 0x0000000100000000ull,
         .handle = 0x77,
         .flags = 0x1,
         .label = "Command pool shared TLS",
      };

      pan_wddm_keylog_bo_alloc(&e);
   }
   CHECK(sink_contains("bo-alloc first:"),
         "the first bo-alloc line goes through the reserve after the cap");
   CHECK(sink_contains("size=118784(0x1d000)"),
         "the 0x1d000 BO size is in the first line");

   /* 100 条普通行全部被丢（同一秒内，不产生 per-sec）。 */
   for (unsigned i = 0; i < 100; i++) {
      struct pan_wddm_keylog_heap_create_info e =
         heap_create_info(0x4000, 0x200000 + i * 0x4000);

      pan_wddm_keylog_heap_create(&e);
   }
   CHECK((unsigned)sink_count("heap-create #") == detail_before,
         "100 more detail lines are dropped after the cap (%u -> %u)",
         detail_before, (unsigned)sink_count("heap-create #"));
   CHECK(!sink_contains("bo-alloc #"),
         "no compact bo-alloc detail after the cap");

   pan_wddm_keylog_set_sink(NULL, NULL);
}

/* 用例 B：首行详写 + 每秒恰好一行 per-sec。 */
static void
case_first_and_persec(void)
{
   const uint64_t base = 2000000;

   pan_wddm_keylog_reset_for_test();
   pan_wddm_keylog_set_sink(sink_collect, NULL);
   sink_clear();

   for (unsigned sec = 0; sec < 10; sec++) {
      pan_wddm_keylog_set_test_now(base + (uint64_t)sec * 1000u + 250u,
                                   12 * 3600 + 34 * 60 + sec);
      for (unsigned i = 0; i < 100; i++) {
         uint64_t pts[2] = { 100 + sec, 200 + sec };
         struct pan_wddm_keylog_bo_free_info e =
            bo_free_info(0x4000, 0x300000 + (uint64_t)sec * 0x100000 + i * 0x4000,
                         PAN_WDDM_KEYLOG_BO_FREE_RETIRED, 2, pts, 7);

         pan_wddm_keylog_bo_free(&e);
      }
   }
   CHECK(sink_count("bo-free first:") == 1, "exactly one first line");
   CHECK(sink_count("bo-free #") == 999,
         "999 compact detail lines (%d)", sink_count("bo-free #"));
   /* 最后一个秒桶在 summary 时倾出；其余 9 个在跨秒时倾出。 */
   pan_wddm_keylog_summary("persec", 0);
   CHECK(sink_count("bo-free per-sec") == 10,
         "exactly one per-sec line per second with events (%d)",
         sink_count("bo-free per-sec"));
   CHECK(sink_contains("bo-free per-sec sec=12:34:00"),
         "the per-sec sec= is the local h:m:s of the bucket");
   CHECK(sink_contains("bo-free #1000:"), "the last detail has #1000");

   pan_wddm_keylog_set_sink(NULL, NULL);
}

/* 用例 C：明细预算耗尽转秒桶；totals 与环形缓冲。 */
static void
case_budget_exhausted(void)
{
   const uint64_t base = 3000000;
   uint64_t sizes[100];
   uint64_t sum = 0, min = UINT64_MAX, max = 0;
   char want[256];
   size_t target = 0;

   for (unsigned i = 0; i < 100; i++) {
      sizes[i] = 0x4000 + (uint64_t)(i % 7) * 0x1000;
      sum += sizes[i];
      if (sizes[i] < min)
         min = sizes[i];
      if (sizes[i] > max)
         max = sizes[i];
   }

   pan_wddm_keylog_reset_for_test();
   pan_wddm_keylog_set_sink(sink_collect, NULL);
   sink_clear();
   pan_wddm_keylog_set_test_detail_budget(PAN_WDDM_KEYLOG_BO_FREE, 4);

   for (unsigned sec = 0; sec < 3; sec++) {
      unsigned count = sec == 0 ? 40 : 30;

      pan_wddm_keylog_set_test_now(base + (uint64_t)sec * 1000u, 13 * 3600 + sec);
      for (unsigned i = 0; i < count; i++) {
         uint64_t pts = 9;
         struct pan_wddm_keylog_bo_free_info e =
            bo_free_info(sizes[target], 0x400000 + target * 0x4000,
                         PAN_WDDM_KEYLOG_BO_FREE_AGED, 1, &pts, 1234);

         pan_wddm_keylog_bo_free(&e);
         target++;
      }
   }
   CHECK(target == 100, "100 events fed");
   CHECK(sink_count("bo-free first:") == 1, "1 detailed first line");
   CHECK(sink_count("bo-free #") == 3,
         "3 compact details with budget 4 (%d)", sink_count("bo-free #"));
   CHECK(sink_count("bo-free per-sec") == 2,
         "the last second bucket is still open before summary (%d)",
         sink_count("bo-free per-sec"));

   pan_wddm_keylog_summary("budget", 1);
   CHECK(sink_count("bo-free per-sec") == 3,
         "each of the 3 seconds has one per-sec line (%d)",
         sink_count("bo-free per-sec"));
   snprintf(want, sizeof(want),
            "keylog summary bo-free: n=100 bytes=%llu min=%llu max=%llu "
            "by_reason={immediate:0 retired:0 aged:100 device:0 other:0} "
            "detail_lines=4 sec_buckets=3",
            (unsigned long long)sum, (unsigned long long)min,
            (unsigned long long)max);
   CHECK(sink_contains(want), "summary totals: %s", want);
   CHECK(sink_count("keylog ring bo-free:") == 64,
         "ring holds the last 64 entries (%d)",
         sink_count("keylog ring bo-free:"));
   CHECK(sink_contains("keylog ring bo-free: bo-free #100:"),
         "the newest ring entry is #100");

   pan_wddm_keylog_set_sink(NULL, NULL);
}

/* 用例 D：字段与顺序、行前缀。 */
static void
case_fields_order(void)
{
   static const char *const heap_create_fields[] = {
      "heap-create first: n=1 dev=", " heap=", "size=4096(0x1000)",
      "pool=1 cpu_page=2 flags=0x3", "hAllocation=0x00000004",
      "hResource=", "owned=yes residency=runtime",
      "address=0x0000000012345678", "heap_name=data", "create_at=1",
   };
   static const char *const heap_destroy_fields[] = {
      "heap-destroy first: n=1 heap=", "size=8192(0x2000)",
      "address=0x0000000023456789", "hAllocation=0x0000000a",
      "opened=yes residency=kmod live_alloc=7", "reason=device-teardown",
      "wait_fence=none wait_queue=none",
   };
   static const char *const bo_alloc_fields[] = {
      "bo-alloc first: n=1 dev=", "va=0x0000001234567890",
      "size=118784(0x1d000)", "handle=0x9b flags=0x5",
      "label=Command pool shared TLS", "live=1",
   };
   static const char *const bo_free_fields[] = {
      "bo-free first: n=1 va=0x0000000abcdef000",
      "size=16384(0x4000)", "handle=0x9b flags=0x0",
      "label=Device RW cached memory pool", "reason=retired",
      "wait_fence=12,34 points=2 waited_ms=250",
   };

   pan_wddm_keylog_reset_for_test();
   pan_wddm_keylog_set_sink(sink_collect, NULL);
   sink_clear();
   pan_wddm_keylog_set_test_now(123456750u, 8 * 3600 + 9 * 60 + 10);

   {
      struct pan_wddm_keylog_heap_create_info e =
         heap_create_info(4096, 0x12345678ull);

      pan_wddm_keylog_heap_create(&e);
   }
   CHECK(sink_order(heap_create_fields,
                    sizeof(heap_create_fields) / sizeof(heap_create_fields[0])),
         "heap-create first fields in order");
   CHECK(sink_contains("08:09:10.750 t"),
         "line prefix carries HH:MM:SS.mmm and the thread id");

   {
      struct pan_wddm_keylog_heap_destroy_info e = {
         .heap = (const void *)(uintptr_t)0x66,
         .size = 8192,
         .address = 0x23456789ull,
         .h_allocation = 0x0a,
         .live_alloc = 7,
         .reason = PAN_WDDM_KEYLOG_HEAP_DESTROY_DEVICE,
         .opened = 1,
         .runtime_residency = 0,
         .has_wait_fence = 0,
         .has_wait_queue = 0,
      };

      pan_wddm_keylog_heap_destroy(&e);
   }
   CHECK(sink_order(heap_destroy_fields,
                    sizeof(heap_destroy_fields) /
                       sizeof(heap_destroy_fields[0])),
         "heap-destroy first fields in order");

   {
      struct pan_wddm_keylog_bo_alloc_info e = {
         .dev = (const void *)(uintptr_t)0x33,
         .size = 0x1d000,
         .va = 0x1234567890ull,
         .handle = 0x9b,
         .flags = 0x5,
         .label = "Command pool shared TLS",
      };

      pan_wddm_keylog_bo_alloc(&e);
   }
   CHECK(sink_order(bo_alloc_fields,
                    sizeof(bo_alloc_fields) / sizeof(bo_alloc_fields[0])),
         "bo-alloc first fields in order");

   {
      uint64_t pts[2] = { 12, 34 };
      struct pan_wddm_keylog_bo_free_info e =
         bo_free_info(0x4000, 0xabcdef000ull, PAN_WDDM_KEYLOG_BO_FREE_RETIRED,
                      2, pts, 250);

      e.handle = 0x9b;
      pan_wddm_keylog_bo_free(&e);
   }
   CHECK(sink_order(bo_free_fields,
                    sizeof(bo_free_fields) / sizeof(bo_free_fields[0])),
         "bo-free first fields in order");

   /* 当场销毁（没取快照/没有未完成点）：wait_fence=none points=0。 */
   {
      struct pan_wddm_keylog_bo_free_info e =
         bo_free_info(0x1d000, 0x100000000ull, PAN_WDDM_KEYLOG_BO_FREE_IMMEDIATE,
                      0, NULL, 0);

      pan_wddm_keylog_bo_free(&e);
   }
   CHECK(sink_contains("reason=immediate"), "immediate reason");
   CHECK(sink_contains("reason=immediate wait_fence=none waited_ms=0"),
         "immediate destroy records no pending points");

   pan_wddm_keylog_set_sink(NULL, NULL);
}

/* 用例 E：文件级（真写单测目录下的 d3d12umd-<pid>-key.log）。 */
static void
case_file(void)
{
   char dir[MAX_PATH], path[MAX_PATH];
   char got[8192];
   size_t n;
   FILE *f;
   DWORD pid = GetCurrentProcessId();

   GetTempPathA(sizeof(dir), dir);
   snprintf(dir + strlen(dir), sizeof(dir) - strlen(dir), "klog-%lu", pid);
   CreateDirectoryA(dir, NULL);
   snprintf(path, sizeof(path), "%s\\d3d12umd-%lu-key.log", dir, pid);
   DeleteFileA(path);

   pan_wddm_keylog_reset_for_test();
   pan_wddm_keylog_set_sink(NULL, NULL);
   pan_wddm_keylog_set_test_dir(dir);
   pan_wddm_keylog_set_test_cap(2048);
   pan_wddm_keylog_set_test_reserve(512);
   pan_wddm_keylog_set_test_now(5000000, 14 * 3600);

   for (unsigned i = 0; i < 40; i++) {
      struct pan_wddm_keylog_heap_create_info e =
         heap_create_info(4096, 0x100000 + i * 4096);

      pan_wddm_keylog_heap_create(&e);
   }
   pan_wddm_keylog_summary("filetest", 0);
   /* 写完即写盘；从句柄读到文件里。 */
   pan_wddm_keylog_detach();

   f = fopen(path, "rb");
   CHECK(f != NULL, "the key log file exists: %s", path);
   if (f != NULL) {
      n = fread(got, 1, sizeof(got) - 1, f);
      got[n] = '\0';
      fclose(f);
      CHECK(n > 0, "the key log file has content");
      CHECK(strstr(got, "keylog summary filetest:") != NULL,
            "global summary line in the file");
      CHECK(strstr(got, "keylog summary heap-create:") != NULL,
            "heap-create summary line in the file");
      CHECK(strstr(got, "08:00:00") != NULL || strstr(got, "14:00:00") != NULL,
            "local time in the file lines");
      CHECK(n <= 2048 + 512 + 1024,
            "the file size is bounded by cap + reserve + notes (%u)", (unsigned)n);
   }
   pan_wddm_keylog_reset_for_test();
   pan_wddm_keylog_set_test_dir(NULL);
   DeleteFileA(path);
   RemoveDirectoryA(dir);
}

/* 用例 F：双句柄共写同一文件（共享读写 + 追加）与按真实文件长度判上限。 */
static unsigned long long
test_process_start(void)
{
   FILETIME created, exited, kernel, user;

   if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
      return 0;
   return ((unsigned long long)created.dwHighDateTime << 32) |
          created.dwLowDateTime;
}

static size_t
text_count(const char *text, const char *sub)
{
   const char *p = text;
   size_t n = strlen(sub), c = 0;

   while ((p = strstr(p, sub)) != NULL) {
      c++;
      p += n;
   }
   return c;
}

static int
read_file_all(const char *path, char *out, size_t out_size, size_t *len_out)
{
   FILE *f = fopen(path, "rb");
   size_t n;

   if (f == NULL)
      return 0;
   n = fread(out, 1, out_size - 1, f);
   out[n] = '\0';
   fclose(f);
   if (len_out != NULL)
      *len_out = n;
   return 1;
}

static void
case_dual_handle_and_refresh(void)
{
   char dir[MAX_PATH], path[MAX_PATH];
   char got[32768];
   size_t n1 = 0, n2 = 0;
   DWORD pid = GetCurrentProcessId();
   HANDLE second, direct;
   DWORD written;
   BOOL ok;

   GetTempPathA(sizeof(dir), dir);
   snprintf(dir + strlen(dir), sizeof(dir) - strlen(dir), "klogb-%lu", pid);
   CreateDirectoryA(dir, NULL);
   snprintf(path, sizeof(path), "%s\\d3d12umd-%lu-key.log", dir, pid);
   DeleteFileA(path);

   pan_wddm_keylog_reset_for_test();
   pan_wddm_keylog_set_sink(NULL, NULL);
   pan_wddm_keylog_set_test_dir(dir);
   pan_wddm_keylog_set_test_cap(4096);
   pan_wddm_keylog_set_test_reserve(1024);
   pan_wddm_keylog_set_test_now(7000000, 15 * 3600);

   /* 模块打开文件写第一条事件；另一带写权限的句柄同时打开同一文件必须成功
    * （模块开文件时共享模式含 FILE_SHARE_WRITE，旧实现只有 FILE_SHARE_READ 会
    * 在这里拿到 ERROR_SHARING_VIOLATION 并丢掉整段关键日志） */
   {
      struct pan_wddm_keylog_heap_create_info e =
         heap_create_info(4096, 0x100000);

      pan_wddm_keylog_heap_create(&e);
   }
   second = CreateFileA(path, GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
   CHECK(second != INVALID_HANDLE_VALUE,
         "second read/write handle opens the file while the module holds it "
         "(GetLastError=%lu)",
         (unsigned long)GetLastError());
   if (second != INVALID_HANDLE_VALUE)
      CloseHandle(second);

   /* 纯追加句柄（GENERIC_READ|FILE_APPEND_DATA，没 FILE_WRITE_DATA）在模块持写
    * 句柄时写 marker，随后模块再写一行：marker 保留，模块后续行在 marker 之后、
    * open 首行与模块之前的内容不被覆写（系统原子追加锁死回归点）。 */
   {
      static const char marker[] = "PURE-APPEND-MARKER-LINE-0123456789\n";
      HANDLE append = CreateFileA(path, GENERIC_READ | FILE_APPEND_DATA,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
      struct pan_wddm_keylog_heap_create_info e2 =
         heap_create_info(8192, 0x180000);

      CHECK(append != INVALID_HANDLE_VALUE,
            "pure-append handle opens while the module holds its handle "
            "(GetLastError=%lu)", (unsigned long)GetLastError());
      if (append != INVALID_HANDLE_VALUE) {
         ok = WriteFile(append, marker, (DWORD)(sizeof(marker) - 1), &written,
                        NULL) &&
              written == sizeof(marker) - 1;
         CHECK(ok, "pure-append marker written while the module holds its handle");
         CloseHandle(append);
      }
      pan_wddm_keylog_heap_create(&e2);
   }
   pan_wddm_keylog_detach();

   CHECK(read_file_all(path, got, sizeof(got), &n1),
         "key log file readable after the first state wrote");
   CHECK(strstr(got, "keylog log open pid=") != NULL,
         "first state wrote its open line");
   CHECK(strstr(got, "heap-create first:") != NULL,
         "first state wrote its first event line");
   {
      const char *p_open = strstr(got, "keylog log open pid=");
      const char *p_first = strstr(got, "heap-create first:");
      const char *p_marker = strstr(got, "PURE-APPEND-MARKER-LINE-0123456789");
      const char *p_next = strstr(got, "heap-create #2:");
      const char *eol = strchr(got, '\n');

      CHECK(p_marker != NULL, "the pure-append marker is in the file");
      CHECK(eol != NULL && p_open != NULL && p_open < eol,
            "the open line is still the first line (not overwritten)");
      CHECK(p_open != NULL && p_first != NULL && p_open < p_first &&
            p_first < p_marker,
            "the module's first event stays before the external marker");
      CHECK(p_next != NULL && p_marker != NULL && p_marker < p_next,
            "the module's later line is appended after the marker");
   }

   /* 模拟同进程另一个 DLL 重新打开同一文件（首行是同 pid+start 的 open 行）：
    * 不截断、保留旧内容、追加第二条 open 行 */
   pan_wddm_keylog_reset_for_test();
   pan_wddm_keylog_set_test_cap(4096);
   pan_wddm_keylog_set_test_reserve(1024);
   pan_wddm_keylog_set_test_now(7001000, 15 * 3600 + 1);
   {
      struct pan_wddm_keylog_heap_create_info e =
         heap_create_info(8192, 0x300000);

      pan_wddm_keylog_heap_create(&e);
   }
   pan_wddm_keylog_detach();

   CHECK(read_file_all(path, got, sizeof(got), &n2),
         "key log file readable after the second open");
   CHECK(text_count(got, "keylog log open pid=") == 2,
         "second open appends an open line instead of truncating (%u)",
         (unsigned)text_count(got, "keylog log open pid="));
   CHECK(text_count(got, "heap-create first:") == 2,
         "both states' first event lines are in the file (%u)",
         (unsigned)text_count(got, "heap-create first:"));
   CHECK(n2 > n1, "file grew on reopen (%u -> %u)", (unsigned)n1,
         (unsigned)n2);

   /* ③ 文件已有内容（由另一方写入的自认 open 首行 + 一段外部内容）时模块打开
    * 不截断，关键行追加在现有内容之后，原内容仍在 */
   DeleteFileA(path);
   {
      char head[256];
      static const char existing[] =
         "PREEXISTING-CONTENT-LINE-0123456789\n";

      snprintf(head, sizeof(head),
               "00:00:00.000 t0 K keylog log open pid=%lu start=%llu "
               "cap=4096 reserve=1024\n",
               (unsigned long)pid, test_process_start());
      direct = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
      CHECK(direct != INVALID_HANDLE_VALUE,
            "test creates the pre-existing file (GetLastError=%lu)",
            (unsigned long)GetLastError());
      if (direct != INVALID_HANDLE_VALUE) {
         ok = WriteFile(direct, head, (DWORD)strlen(head), &written, NULL) &&
              written == strlen(head);
         CHECK(ok, "test writes the self open head");
         ok = WriteFile(direct, existing, (DWORD)(sizeof(existing) - 1),
                        &written, NULL) &&
              written == sizeof(existing) - 1;
         CHECK(ok, "test writes external content");
         CloseHandle(direct);
      }
   }
   pan_wddm_keylog_reset_for_test();
   pan_wddm_keylog_set_test_dir(dir);
   pan_wddm_keylog_set_test_cap(4096);
   pan_wddm_keylog_set_test_reserve(1024);
   pan_wddm_keylog_set_test_now(7002000, 15 * 3600 + 2);
   {
      struct pan_wddm_keylog_heap_create_info e =
         heap_create_info(4096, 0x200000);

      pan_wddm_keylog_heap_create(&e);
   }
   pan_wddm_keylog_detach();

   CHECK(read_file_all(path, got, sizeof(got), &n1),
         "pre-existing content file readable");
   if (n1 > 0) {
      const char *p_old = strstr(got, "PREEXISTING-CONTENT-LINE-0123456789");
      const char *p_new = strstr(got, "heap-create first:");

      CHECK(p_old != NULL, "pre-existing external content is kept");
      CHECK(p_new != NULL, "key line written on top of the existing file");
      CHECK(p_old != NULL && p_new != NULL && p_old < p_new,
            "key line is appended after the pre-existing content");
   }

   /* ② 真实文件长度判上限：模块先写一条事件，随后外部句柄以纯追加方式
    * （只有 FILE_APPEND_DATA、没有 FILE_WRITE_DATA）把文件追到超过 cap；模块
    * 下一行普通明细必须按已到上限拦下并写 cap 说明（没有 keylog_refresh_bytes
    * 时会按自己的旧字节账误以为还小、把明细写出去） */
   DeleteFileA(path);
   pan_wddm_keylog_reset_for_test();
   pan_wddm_keylog_set_test_dir(dir);
   pan_wddm_keylog_set_test_cap(1024);
   pan_wddm_keylog_set_test_reserve(512);
   pan_wddm_keylog_set_test_now(8000000, 16 * 3600);
   {
      struct pan_wddm_keylog_heap_create_info e =
         heap_create_info(4096, 0x400000);

      pan_wddm_keylog_heap_create(&e);
   }
   second = CreateFileA(path, FILE_APPEND_DATA | GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
   CHECK(second != INVALID_HANDLE_VALUE,
         "pure-append handle opens for the cap test (GetLastError=%lu)",
         (unsigned long)GetLastError());
   if (second != INVALID_HANDLE_VALUE) {
      char filler[1201];

      memset(filler, 'X', 1200);
      filler[1200] = '\n';
      ok = WriteFile(second, filler, (DWORD)sizeof(filler), &written, NULL);
      CHECK(ok && written == sizeof(filler),
             "external writer pushes the real file past the cap (%lu)",
             (unsigned long)written);
      CloseHandle(second);
   }
   {
      struct pan_wddm_keylog_heap_create_info e =
         heap_create_info(4096, 0x500000);

      pan_wddm_keylog_heap_create(&e);
   }
   pan_wddm_keylog_detach();

   CHECK(read_file_all(path, got, sizeof(got), &n1), "cap test file readable");
   CHECK(strstr(got, "key log cap reached (1024 bytes)") != NULL,
         "ordinary line sees the real file length and writes the cap note");
   CHECK(strstr(got, "heap-create #2:") == NULL,
         "the compact detail line is blocked after the real file passed the cap");
   CHECK(strstr(got, "heap-create first:") != NULL,
         "the reserve first line written before the cap is kept");
   CHECK(strstr(got, "XXXX") != NULL,
         "the external filler tail is still in the file");
   CHECK(n1 > 1024, "real file is larger than cap (%u)", (unsigned)n1);

   pan_wddm_keylog_reset_for_test();
   pan_wddm_keylog_set_test_dir(NULL);
   DeleteFileA(path);
   RemoveDirectoryA(dir);
}

int
main(void)
{
   case_cap_reserve();
   case_first_and_persec();
   case_budget_exhausted();
   case_fields_order();
   case_file();
   case_dual_handle_and_refresh();

   pan_wddm_keylog_set_sink(NULL, NULL);
   pan_wddm_keylog_reset_for_test();

   if (failures) {
      printf("pan_wddm_keylog: %d failure(s)\n", failures);
      return 1;
   }
   printf("pan_wddm_keylog OK\n");
   return 0;
}

#else /* !_WIN32 */

int
main(void)
{
   return 0;
}

#endif /* _WIN32 */
