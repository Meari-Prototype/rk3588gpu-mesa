/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD、D12-LOAD-LOG

/*
 * 关键级独立日志通道的实现，接口、行格式与预算见 pan_wddm_keylog.h 与
 * rk3588gpu-win/docs/d3d12/loading/logging/reference.md 的"关键通道"一节。
 *
 * 文件 C:\rock5t\tmp\d3d12umd-<pid>-key.log：第一次有事件时打开；已在时按
 * 第一行的 open 行（进程号 + 进程创建时刻）认出本进程（驱动 DLL 卸载后重新
 * 装载）接在末尾写、上限从现有大小起算，否则截断重写（同 d3d12_log.c 的口径）。
 * 打不开（目录不存在或无写权限）时经 OutputDebugStringA 写一行路径与
 * GetLastError，之后不再重试、丢弃本通道的行（主日志不受影响）。
 *
 * 写文件、字节账与全部计数在同一把 SRWLOCK 下；GetTickCount64（单测可换假时钟）
 * 做秒桶，GetLocalTime 做行前缀与 per-sec 的 sec=。文件句柄在 DllMain 卸载时
 * 由 pan_wddm_keylog_detach 关掉（不取锁、不开文件、不写行）。
 */

#ifndef _WIN32
/* 非 Windows 档不编本文件（见头文件的空内联与 meson.build 的 with_panthor_win
 * 分支）。留一个空翻译单元，避免误加进别的档时报错。 */
typedef int pan_wddm_keylog_unused_non_windows;
#else

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pan_wddm_keylog.h"

#define KEYLOG_DIR "C:\\rock5t\\tmp"
#define KEYLOG_NAME "d3d12umd-%lu-key.log"
#define KEYLOG_OPEN_PREFIX "keylog log open pid="
#define KEYLOG_FLUSH_INTERVAL_MS 250u
#define KEYLOG_RING_ENTRY_MAX 320u

struct keylog_ts {
   unsigned h, m, s, ms;
   unsigned long tid;
   unsigned long long tick;
};

/* 一类事件的状态。ring 是最近至多 64 条紧凑明细（含行内 #序号），按写入次序
 * 存在 head 回绕的定长表里；head 指向下一个写入槽。 */
struct keylog_tag_state {
   unsigned long n;
   uint64_t bytes;
   uint64_t min;
   uint64_t max;
   unsigned long cat[PAN_WDDM_KEYLOG_CAT_MAX];
   unsigned long detail_lines;
   unsigned long sec_buckets;
   int bucket_active;
   unsigned long long bucket_tick_sec;
   unsigned sec_h, sec_m, sec_s;
   unsigned long b_n;
   uint64_t b_bytes;
   uint64_t b_min;
   uint64_t b_max;
   unsigned long b_cat[PAN_WDDM_KEYLOG_CAT_MAX];
   char ring[PAN_WDDM_KEYLOG_RING_MAX][KEYLOG_RING_ENTRY_MAX];
   unsigned ring_head;
   unsigned ring_count;
};

static SRWLOCK keylog_lock = SRWLOCK_INIT;
static int keylog_started;
static int keylog_disabled;
static int keylog_drop_output;
static HANDLE keylog_file = INVALID_HANDLE_VALUE;
static unsigned long long keylog_bytes;
static unsigned long long keylog_lines;
static int keylog_flushed;
static unsigned long long keylog_last_flush;
static size_t keylog_cap_marked;
static size_t keylog_reserve_marked;
static struct keylog_tag_state keylog_tags[PAN_WDDM_KEYLOG_TAG_COUNT];

/* 只供单测，口径同 d3d12_log.c 的同名状态。 */
static pan_wddm_keylog_sink_fn keylog_sink;
static void *keylog_sink_user;
static const char *keylog_test_dir;
static size_t keylog_test_cap;
static size_t keylog_test_reserve;
static unsigned keylog_test_budget[PAN_WDDM_KEYLOG_TAG_COUNT];
static int keylog_test_clock_on;
static unsigned long long keylog_test_tick;
static unsigned keylog_test_sec_of_day;

static size_t
keylog_cap_active(void)
{
   return keylog_test_cap != 0 ? keylog_test_cap
                               : PAN_WDDM_KEYLOG_CAP_BYTES;
}

static size_t
keylog_reserve_active(void)
{
   return keylog_test_reserve != 0 ? keylog_test_reserve
                                   : PAN_WDDM_KEYLOG_RESERVE_BYTES;
}

static unsigned
keylog_tag_budget(enum pan_wddm_keylog_tag tag)
{
   if (keylog_test_budget[tag] != 0)
      return keylog_test_budget[tag];
   return (tag == PAN_WDDM_KEYLOG_HEAP_CREATE ||
           tag == PAN_WDDM_KEYLOG_HEAP_DESTROY)
             ? PAN_WDDM_KEYLOG_DETAIL_HEAP
             : PAN_WDDM_KEYLOG_DETAIL_BO;
}

static const char *
keylog_tag_name(enum pan_wddm_keylog_tag tag)
{
   switch (tag) {
   case PAN_WDDM_KEYLOG_HEAP_CREATE: return "heap-create";
   case PAN_WDDM_KEYLOG_HEAP_DESTROY: return "heap-destroy";
   case PAN_WDDM_KEYLOG_BO_ALLOC: return "bo-alloc";
   case PAN_WDDM_KEYLOG_BO_FREE: return "bo-free";
   default: return "unknown";
   }
}

static void
keylog_clock(struct keylog_ts *ts)
{
   if (keylog_test_clock_on) {
      unsigned sod = keylog_test_sec_of_day % 86400u;

      ts->tick = keylog_test_tick;
      ts->h = sod / 3600u;
      ts->m = (sod / 60u) % 60u;
      ts->s = sod % 60u;
      ts->ms = (unsigned)(keylog_test_tick % 1000u);
      return;
   }
   {
      SYSTEMTIME st;

      GetLocalTime(&st);
      ts->h = (unsigned)st.wHour;
      ts->m = (unsigned)st.wMinute;
      ts->s = (unsigned)st.wSecond;
      ts->ms = (unsigned)st.wMilliseconds;
      ts->tick = (unsigned long long)GetTickCount64();
   }
}

static void
keylog_format_line(char *out, size_t out_size, const struct keylog_ts *ts,
                   const char *body)
{
   snprintf(out, out_size, "%02u:%02u:%02u.%03u t%lu K %s\n", ts->h, ts->m,
            ts->s, ts->ms, ts->tid, body);
}

static void
keylog_flush_now(const struct keylog_ts *ts)
{
   if (keylog_sink != NULL || keylog_file == INVALID_HANDLE_VALUE)
      return;
   FlushFileBuffers(keylog_file);
   keylog_flushed = 1;
   keylog_last_flush = ts->tick;
}

/* 已格式化一行的物理写出。须持锁。 */
static void
keylog_write_text(const char *text, size_t len, const struct keylog_ts *ts)
{
   if (keylog_sink != NULL) {
      keylog_sink(text, keylog_sink_user);
      return;
   }
   if (keylog_file != INVALID_HANDLE_VALUE) {
      DWORD written;

      WriteFile(keylog_file, text, (DWORD)len, &written, NULL);
      if (!keylog_flushed ||
          ts->tick - keylog_last_flush >= KEYLOG_FLUSH_INTERVAL_MS) {
         FlushFileBuffers(keylog_file);
         keylog_flushed = 1;
         keylog_last_flush = ts->tick;
      }
      return;
   }
   /* 打开失败（已写过一行 OutputDebugStringA 说明）或关闭后：丢弃。 */
}

/* 把一行（正文已按 BODY_MAX 截断）按字节账写出去。须持锁。reserve 非 0 的行
 * 走"上限 + 余量"。返回 1 表示原行写出、0 表示被上限拦下（已写说明或丢弃）。 */
/* 按文件的真实长度刷新字节账：同一进程里两个 DLL（rk3588gpu_umd12 与
 * vulkan_panfrost）各有一份静态状态、共享同一个文件，按真实长度判上限才不会被
 * 对方的写入瞒过。须持锁。 */
static void
keylog_refresh_bytes(void)
{
   LARGE_INTEGER size;

   if (keylog_sink != NULL || keylog_file == INVALID_HANDLE_VALUE)
      return;
   if (GetFileSizeEx(keylog_file, &size) && size.QuadPart >= 0)
      keylog_bytes = (unsigned long long)size.QuadPart;
}

static int
keylog_line_out(const char *body, int reserve, const struct keylog_ts *ts,
                int force_flush)
{
   char line[PAN_WDDM_KEYLOG_LINE_MAX + 1];
   char note[PAN_WDDM_KEYLOG_BODY_MAX + 1];
   size_t *marked = reserve ? &keylog_reserve_marked : &keylog_cap_marked;
   size_t len, limit;
   int n;

   keylog_refresh_bytes();
   limit = pan_wddm_keylog_line_limit(reserve, keylog_cap_active(),
                                      keylog_reserve_active());
   if (*marked == limit)
      return 0;

   keylog_format_line(line, sizeof(line), ts, body);
   len = strlen(line);

   switch (pan_wddm_keylog_cap_decide((size_t)keylog_bytes, len, limit,
                                      *marked)) {
   case PAN_WDDM_KEYLOG_CAP_WRITE:
      keylog_write_text(line, len, ts);
      keylog_bytes += len;
      keylog_lines++;
      if (force_flush)
         keylog_flush_now(ts);
      return 1;
   case PAN_WDDM_KEYLOG_CAP_MARK:
      *marked = limit;
      n = snprintf(note, sizeof(note),
                   reserve ? PAN_WDDM_KEYLOG_RESERVE_NOTE
                           : PAN_WDDM_KEYLOG_CAP_NOTE,
                   (unsigned long long)limit);
      if (n >= 0) {
         keylog_format_line(line, sizeof(line), ts, note);
         keylog_write_text(line, strlen(line), ts);
         keylog_lines++;
         keylog_flush_now(ts);
      }
      return 0;
   case PAN_WDDM_KEYLOG_CAP_DROP:
   default:
      return 0;
   }
}

/* 本进程的创建时刻（FILETIME，100 ns 为单位；口径同 d3d12_log_process_start）。 */
static unsigned long long
keylog_process_start(void)
{
   FILETIME created, exited, kernel, user;

   if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
      return 0;
   return ((unsigned long long)created.dwHighDateTime << 32) |
          created.dwLowDateTime;
}

static const char *
keylog_scan_u64(const char *p, unsigned long long *out)
{
   const char *s = p;
   unsigned long long v = 0;

   while (*p >= '0' && *p <= '9' && p - s < 20) {
      v = v * 10u + (unsigned)(*p - '0');
      p++;
   }
   *out = v;
   return p == s ? NULL : p;
}

/* 文件第一行是不是本进程写的 open 行（进程号与进程创建时刻都相同）。 */
static int
keylog_head_is_self(const char *head, unsigned long pid,
                    unsigned long long start)
{
   const char *p = strstr(head, KEYLOG_OPEN_PREFIX);
   unsigned long long v;

   if (p == NULL)
      return 0;
   p = keylog_scan_u64(p + strlen(KEYLOG_OPEN_PREFIX), &v);
   if (p == NULL || v != pid || strncmp(p, " start=", 7) != 0)
      return 0;
   p = keylog_scan_u64(p + 7, &v);
   return p != NULL && v == start && (*p == ' ' || *p == '\0');
}

static void
keylog_open_file(void)
{
   char path[MAX_PATH];
   char note[MAX_PATH + 128];
   char head[PAN_WDDM_KEYLOG_LINE_MAX + 1];
   char *nl;
   DWORD got = 0;
   LARGE_INTEGER zero, size;
   HANDLE h;
   unsigned long pid = (unsigned long)GetCurrentProcessId();
   unsigned long long start = keylog_process_start();
   const DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE;

   if (keylog_sink != NULL)
      return;
   snprintf(path, sizeof(path), "%s\\" KEYLOG_NAME,
            keylog_test_dir != NULL ? keylog_test_dir : KEYLOG_DIR, pid);

   /* 第一遍用可写句柄读首行并（需要时）截断：不是本进程写的旧文件才截断；同进程
    * 另一个 DLL 写过的（pid+start 相同）接着追加。 */
   h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, share, NULL, OPEN_ALWAYS,
                   FILE_ATTRIBUTE_NORMAL, NULL);
   if (h == INVALID_HANDLE_VALUE) {
      unsigned long error = (unsigned long)GetLastError();

      snprintf(note, sizeof(note),
               "pan_wddm keylog: cannot open the key log file %s "
               "(CreateFileA failed, GetLastError=%lu); key log lines dropped\n",
               path, error);
      OutputDebugStringA(note);
      keylog_drop_output = 1;
      return;
   }
   if (!ReadFile(h, head, sizeof(head) - 1, &got, NULL))
      got = 0;
   head[got] = '\0';
   nl = strchr(head, '\n');
   if (nl != NULL)
      *nl = '\0';
   zero.QuadPart = 0;
   if (!keylog_head_is_self(head, pid, start) &&
       SetFilePointerEx(h, zero, NULL, FILE_BEGIN) && SetEndOfFile(h))
      keylog_bytes = 0;
   CloseHandle(h);

   /* 第二遍只请求追加权限：FILE_APPEND_DATA 不带 FILE_WRITE_DATA 时 WriteFile 由
    * 系统原子追加到文件末尾、不看句柄的文件指针；两个 DLL 各持自己的追加句柄写
    * 同一文件也不会互相覆盖（带 GENERIC_WRITE 时 FILE_APPEND_DATA 被系统忽略，
    * 实测会按各句柄旧指针覆写开头）。 */
   keylog_file = CreateFileA(path, GENERIC_READ | FILE_APPEND_DATA, share, NULL,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
   if (keylog_file == INVALID_HANDLE_VALUE) {
      unsigned long error = (unsigned long)GetLastError();

      snprintf(note, sizeof(note),
               "pan_wddm keylog: cannot open the key log file %s "
               "(CreateFileA append failed, GetLastError=%lu); key log lines "
               "dropped\n", path, error);
      OutputDebugStringA(note);
      keylog_drop_output = 1;
      return;
   }
   if (!GetFileSizeEx(keylog_file, &size) || size.QuadPart < 0)
      size.QuadPart = 0;
   keylog_bytes = (unsigned long long)size.QuadPart;
}

/* 第一次写之前的初始化：读开关 RK_D3D12_KEYLOG（恰为"0"关闭）、开文件、写
 * open 行（走余量）。须持锁。 */
static void
keylog_ensure_started(const struct keylog_ts *ts)
{
   char value[16];
   DWORD n;
   char body[PAN_WDDM_KEYLOG_BODY_MAX + 1];

   if (keylog_started)
      return;
   keylog_started = 1;
   n = GetEnvironmentVariableA("RK_D3D12_KEYLOG", value, sizeof(value));
   if (n == 1 && value[0] == '0' && value[1] == '\0') {
      keylog_disabled = 1;
      return;
   }
   keylog_open_file();
   snprintf(body, sizeof(body),
            "keylog log open pid=%lu start=%llu cap=%llu reserve=%llu",
            (unsigned long)GetCurrentProcessId(), keylog_process_start(),
            (unsigned long long)keylog_cap_active(),
            (unsigned long long)keylog_reserve_active());
   keylog_line_out(body, 1, ts, 1);
}

/* 秒桶：有事件就累加；跨秒（tick 的秒数变了）时把上一秒写成一行 per-sec。 */

static void
keylog_flush_bucket(enum pan_wddm_keylog_tag tag, const struct keylog_ts *ts)
{
   struct keylog_tag_state *t = &keylog_tags[tag];
   char body[PAN_WDDM_KEYLOG_BODY_MAX + 1];
   int n;

   if (!t->bucket_active)
      return;
   switch (tag) {
   case PAN_WDDM_KEYLOG_HEAP_CREATE:
      n = snprintf(body, sizeof(body),
                   "heap-create per-sec sec=%02u:%02u:%02u n=%lu bytes=%llu "
                   "min=%llu max=%llu kmod=%lu runtime=%lu",
                   t->sec_h, t->sec_m, t->sec_s, t->b_n,
                   (unsigned long long)t->b_bytes,
                   (unsigned long long)t->b_min,
                   (unsigned long long)t->b_max, t->b_cat[0], t->b_cat[1]);
      break;
   case PAN_WDDM_KEYLOG_HEAP_DESTROY:
      n = snprintf(body, sizeof(body),
                   "heap-destroy per-sec sec=%02u:%02u:%02u n=%lu bytes=%llu "
                   "min=%llu max=%llu by_reason={app:%lu device:%lu "
                   "rollback:%lu mismatch:%lu}",
                   t->sec_h, t->sec_m, t->sec_s, t->b_n,
                   (unsigned long long)t->b_bytes,
                   (unsigned long long)t->b_min,
                   (unsigned long long)t->b_max, t->b_cat[0], t->b_cat[1],
                   t->b_cat[2], t->b_cat[3]);
      break;
   case PAN_WDDM_KEYLOG_BO_ALLOC:
      n = snprintf(body, sizeof(body),
                   "bo-alloc per-sec sec=%02u:%02u:%02u n=%lu bytes=%llu "
                   "min=%llu max=%llu by_size={0x4000:%lu 0x5000:%lu "
                   "0x17000:%lu 0x1d000:%lu other:%lu}",
                   t->sec_h, t->sec_m, t->sec_s, t->b_n,
                   (unsigned long long)t->b_bytes,
                   (unsigned long long)t->b_min,
                   (unsigned long long)t->b_max, t->b_cat[0], t->b_cat[1],
                   t->b_cat[2], t->b_cat[3], t->b_cat[4]);
      break;
   case PAN_WDDM_KEYLOG_BO_FREE:
   default:
      n = snprintf(body, sizeof(body),
                   "bo-free per-sec sec=%02u:%02u:%02u n=%lu bytes=%llu "
                   "min=%llu max=%llu by_reason={immediate:%lu retired:%lu "
                   "aged:%lu device:%lu other:%lu}",
                   t->sec_h, t->sec_m, t->sec_s, t->b_n,
                   (unsigned long long)t->b_bytes,
                   (unsigned long long)t->b_min,
                   (unsigned long long)t->b_max, t->b_cat[0], t->b_cat[1],
                   t->b_cat[2], t->b_cat[3], t->b_cat[4]);
      break;
   }
   if (n >= 0)
      keylog_line_out(body, 0, ts, 0);
   t->sec_buckets++;
   t->bucket_active = 0;
}

static struct keylog_tag_state *
keylog_begin_event(enum pan_wddm_keylog_tag tag, struct keylog_ts *ts)
{
   struct keylog_tag_state *t = &keylog_tags[tag];
   unsigned long long sec;

   keylog_clock(ts);
   ts->tid = (unsigned long)GetCurrentThreadId();
   keylog_ensure_started(ts);
   if (keylog_disabled)
      return NULL;
   sec = ts->tick / 1000u;
   if (t->bucket_active && t->bucket_tick_sec != sec)
      keylog_flush_bucket(tag, ts);
   return t;
}

static void
keylog_accumulate(enum pan_wddm_keylog_tag tag, const struct keylog_ts *ts,
                  uint64_t size, unsigned cat)
{
   struct keylog_tag_state *t = &keylog_tags[tag];
   unsigned long long sec = ts->tick / 1000u;

   if (cat >= PAN_WDDM_KEYLOG_CAT_MAX)
      cat = PAN_WDDM_KEYLOG_CAT_MAX - 1u;
   if (t->n == 0 || size < t->min)
      t->min = size;
   if (t->n == 0 || size > t->max)
      t->max = size;
   t->n++;
   t->bytes += size;
   t->cat[cat]++;

   if (!t->bucket_active) {
      t->bucket_active = 1;
      t->bucket_tick_sec = sec;
      t->sec_h = ts->h;
      t->sec_m = ts->m;
      t->sec_s = ts->s;
      t->b_n = 0;
      t->b_bytes = 0;
      t->b_min = UINT64_MAX;
      t->b_max = 0;
      memset(t->b_cat, 0, sizeof(t->b_cat));
   }
   if (t->b_n == 0 || size < t->b_min)
      t->b_min = size;
   if (t->b_n == 0 || size > t->b_max)
      t->b_max = size;
   t->b_n++;
   t->b_bytes += size;
   t->b_cat[cat]++;
}

static void
keylog_ring_add(enum pan_wddm_keylog_tag tag, const char *compact)
{
   struct keylog_tag_state *t = &keylog_tags[tag];

   snprintf(t->ring[t->ring_head], sizeof(t->ring[t->ring_head]), "%s",
            compact);
   t->ring_head = (t->ring_head + 1u) % PAN_WDDM_KEYLOG_RING_MAX;
   if (t->ring_count < PAN_WDDM_KEYLOG_RING_MAX)
      t->ring_count++;
}

/* 一条事件的公共后半：按预算决定写详写首行/紧凑明细，始终更新环形缓冲。
 * first 与 compact 都由调用方按 n 格式化。须持锁。 */
static void
keylog_emit_detail(enum pan_wddm_keylog_tag tag, const struct keylog_ts *ts,
                   const char *first, const char *compact)
{
   struct keylog_tag_state *t = &keylog_tags[tag];
   unsigned budget = keylog_tag_budget(tag);

   if (t->n == 1u) {
      if (budget >= 1u && keylog_line_out(first, 1, ts, 0))
         t->detail_lines++;
   } else if (t->detail_lines < budget) {
      if (keylog_line_out(compact, 0, ts, 0))
         t->detail_lines++;
   }
   keylog_ring_add(tag, compact);
}

static const char *
keylog_label_text(const char *label)
{
   return label != NULL && label[0] != '\0' ? label : "unnamed";
}

static const char *
keylog_yes_no(int value)
{
   return value ? "yes" : "no";
}

static const char *
keylog_residency_name(int runtime)
{
   return runtime ? "runtime" : "kmod";
}

static void
keylog_fmt_points(char *out, size_t out_size, const uint64_t *points,
                  unsigned n_points)
{
   size_t used = 0;
   unsigned n = n_points;

   if (n == 0 || points == NULL) {
      snprintf(out, out_size, "none");
      return;
   }
   if (n > 8u)
      n = 8u;
   for (unsigned i = 0; i < n; i++) {
      int k = snprintf(out + used, out_size - used, "%s%llu",
                       i == 0 ? "" : ",", (unsigned long long)points[i]);

      if (k < 0 || (size_t)k >= out_size - used)
         break;
      used += (size_t)k;
   }
}

void
pan_wddm_keylog_heap_create(const struct pan_wddm_keylog_heap_create_info *e)
{
   struct keylog_ts ts = {0};
   struct keylog_tag_state *t;
   char first[PAN_WDDM_KEYLOG_BODY_MAX + 1];
   char compact[PAN_WDDM_KEYLOG_BODY_MAX + 1];
   const char *name = e->heap_name != NULL ? e->heap_name : "unknown";

   if (e == NULL)
      return;
   AcquireSRWLockExclusive(&keylog_lock);
   t = keylog_begin_event(PAN_WDDM_KEYLOG_HEAP_CREATE, &ts);
   if (t == NULL) {
      ReleaseSRWLockExclusive(&keylog_lock);
      return;
   }
   keylog_accumulate(PAN_WDDM_KEYLOG_HEAP_CREATE, &ts, e->size,
                     e->runtime_residency ? 1u : 0u);
   snprintf(first, sizeof(first),
            "heap-create first: n=1 dev=%p heap=%p size=%llu(0x%llx) "
            "pool=%u cpu_page=%u flags=0x%x hAllocation=0x%08x hResource=%p "
            "owned=%s residency=%s address=0x%016llx heap_name=%s "
            "create_at=%u",
            e->dev, e->heap, (unsigned long long)e->size,
            (unsigned long long)e->size, e->pool, e->cpu_page, e->flags,
            e->h_allocation, e->h_rt_resource, keylog_yes_no(e->owned),
            keylog_residency_name(e->runtime_residency),
            (unsigned long long)e->address, name, e->create_at);
   snprintf(compact, sizeof(compact),
            "heap-create #%lu: heap=%p size=%llu(0x%llx) address=0x%016llx "
            "owned=%s residency=%s",
            t->n, e->heap, (unsigned long long)e->size,
            (unsigned long long)e->size, (unsigned long long)e->address,
            keylog_yes_no(e->owned),
            keylog_residency_name(e->runtime_residency));
   keylog_emit_detail(PAN_WDDM_KEYLOG_HEAP_CREATE, &ts, first, compact);
   ReleaseSRWLockExclusive(&keylog_lock);
}

void
pan_wddm_keylog_heap_destroy(const struct pan_wddm_keylog_heap_destroy_info *e)
{
   struct keylog_ts ts = {0};
   struct keylog_tag_state *t;
   char first[PAN_WDDM_KEYLOG_BODY_MAX + 1];
   char compact[PAN_WDDM_KEYLOG_BODY_MAX + 1];
   char fence[32], queue[32];
   const char *reason = pan_wddm_keylog_heap_destroy_reason_name(e->reason);

   if (e == NULL)
      return;
   AcquireSRWLockExclusive(&keylog_lock);
   t = keylog_begin_event(PAN_WDDM_KEYLOG_HEAP_DESTROY, &ts);
   if (t == NULL) {
      ReleaseSRWLockExclusive(&keylog_lock);
      return;
   }
   if (e->has_wait_fence)
      snprintf(fence, sizeof(fence), "%llu",
               (unsigned long long)e->wait_fence);
   else
      snprintf(fence, sizeof(fence), "none");
   if (e->has_wait_queue)
      snprintf(queue, sizeof(queue), "%llu",
               (unsigned long long)e->wait_queue);
   else
      snprintf(queue, sizeof(queue), "none");
   keylog_accumulate(PAN_WDDM_KEYLOG_HEAP_DESTROY, &ts, e->size,
                     e->reason < PAN_WDDM_KEYLOG_CAT_MAX ? e->reason
                                                         : PAN_WDDM_KEYLOG_CAT_MAX - 1u);
   snprintf(first, sizeof(first),
            "heap-destroy first: n=1 heap=%p size=%llu(0x%llx) "
            "address=0x%016llx hAllocation=0x%08x opened=%s residency=%s "
            "live_alloc=%u reason=%s wait_fence=%s wait_queue=%s",
            e->heap, (unsigned long long)e->size,
            (unsigned long long)e->size, (unsigned long long)e->address,
            e->h_allocation, keylog_yes_no(e->opened),
            keylog_residency_name(e->runtime_residency), e->live_alloc, reason,
            fence, queue);
   snprintf(compact, sizeof(compact),
            "heap-destroy #%lu: heap=%p size=%llu(0x%llx) "
            "address=0x%016llx hAllocation=0x%08x opened=%s residency=%s "
            "reason=%s wait_fence=%s",
            t->n, e->heap, (unsigned long long)e->size,
            (unsigned long long)e->size, (unsigned long long)e->address,
            e->h_allocation, keylog_yes_no(e->opened),
            keylog_residency_name(e->runtime_residency), reason, fence);
   keylog_emit_detail(PAN_WDDM_KEYLOG_HEAP_DESTROY, &ts, first, compact);
   ReleaseSRWLockExclusive(&keylog_lock);
}

void
pan_wddm_keylog_bo_alloc(const struct pan_wddm_keylog_bo_alloc_info *e)
{
   struct keylog_ts ts = {0};
   struct keylog_tag_state *t;
   char first[PAN_WDDM_KEYLOG_BODY_MAX + 1];
   char compact[PAN_WDDM_KEYLOG_BODY_MAX + 1];
   const char *label = keylog_label_text(e->label);
   unsigned long long live;

   if (e == NULL)
      return;
   AcquireSRWLockExclusive(&keylog_lock);
   t = keylog_begin_event(PAN_WDDM_KEYLOG_BO_ALLOC, &ts);
   if (t == NULL) {
      ReleaseSRWLockExclusive(&keylog_lock);
      return;
   }
   keylog_accumulate(PAN_WDDM_KEYLOG_BO_ALLOC, &ts, e->size,
                     pan_wddm_keylog_size_bucket(e->size));
   live = keylog_tags[PAN_WDDM_KEYLOG_BO_ALLOC].n >=
                 keylog_tags[PAN_WDDM_KEYLOG_BO_FREE].n
             ? keylog_tags[PAN_WDDM_KEYLOG_BO_ALLOC].n -
                  keylog_tags[PAN_WDDM_KEYLOG_BO_FREE].n
             : 0;
   snprintf(first, sizeof(first),
            "bo-alloc first: n=1 dev=%p va=0x%016llx size=%llu(0x%llx) "
            "handle=0x%x flags=0x%x label=%s live=%llu",
            e->dev, (unsigned long long)e->va, (unsigned long long)e->size,
            (unsigned long long)e->size, e->handle, e->flags, label, live);
   snprintf(compact, sizeof(compact),
            "bo-alloc #%lu: va=0x%016llx size=%llu(0x%llx) handle=0x%x "
            "flags=0x%x label=%s",
            t->n, (unsigned long long)e->va, (unsigned long long)e->size,
            (unsigned long long)e->size, e->handle, e->flags, label);
   keylog_emit_detail(PAN_WDDM_KEYLOG_BO_ALLOC, &ts, first, compact);
   ReleaseSRWLockExclusive(&keylog_lock);
}

void
pan_wddm_keylog_bo_free(const struct pan_wddm_keylog_bo_free_info *e)
{
   struct keylog_ts ts = {0};
   struct keylog_tag_state *t;
   char first[PAN_WDDM_KEYLOG_BODY_MAX + 1];
   char compact[PAN_WDDM_KEYLOG_BODY_MAX + 1];
   char fence[160];
   const char *label = keylog_label_text(e->label);
   const char *reason = pan_wddm_keylog_bo_free_reason_name(e->reason);

   if (e == NULL)
      return;
   AcquireSRWLockExclusive(&keylog_lock);
   t = keylog_begin_event(PAN_WDDM_KEYLOG_BO_FREE, &ts);
   if (t == NULL) {
      ReleaseSRWLockExclusive(&keylog_lock);
      return;
   }
   keylog_fmt_points(fence, sizeof(fence), e->points, e->n_points);
   keylog_accumulate(PAN_WDDM_KEYLOG_BO_FREE, &ts, e->size,
                     e->reason < PAN_WDDM_KEYLOG_CAT_MAX
                         ? e->reason
                         : PAN_WDDM_KEYLOG_CAT_MAX - 1u);
   snprintf(first, sizeof(first),
            "bo-free first: n=1 va=0x%016llx size=%llu(0x%llx) handle=0x%x "
            "flags=0x%x label=%s reason=%s dev=%p wait_fence=%s points=%u "
            "waited_ms=%llu",
            (unsigned long long)e->va, (unsigned long long)e->size,
            (unsigned long long)e->size, e->handle, e->flags, label, reason,
            e->dev, fence, e->n_points, (unsigned long long)e->waited_ms);
   snprintf(compact, sizeof(compact),
            "bo-free #%lu: va=0x%016llx size=%llu(0x%llx) handle=0x%x "
            "label=%s reason=%s wait_fence=%s waited_ms=%llu",
            t->n, (unsigned long long)e->va, (unsigned long long)e->size,
            (unsigned long long)e->size, e->handle, label, reason, fence,
            (unsigned long long)e->waited_ms);
   keylog_emit_detail(PAN_WDDM_KEYLOG_BO_FREE, &ts, first, compact);
   ReleaseSRWLockExclusive(&keylog_lock);
}

void
pan_wddm_keylog_retire_summary(const struct pan_wddm_keylog_retire_info *e)
{
   struct keylog_ts ts = {0};
   char body[PAN_WDDM_KEYLOG_BODY_MAX + 1];

   if (e == NULL)
      return;
   AcquireSRWLockExclusive(&keylog_lock);
   keylog_clock(&ts);
   ts.tid = (unsigned long)GetCurrentThreadId();
   keylog_ensure_started(&ts);
   if (keylog_disabled) {
      ReleaseSRWLockExclusive(&keylog_lock);
      return;
   }
   snprintf(body, sizeof(body),
            "retire-summary: dev=%p added=%llu immediate=%llu later=%llu "
            "aged=%llu device=%llu freed_on_fini=%llu left=%u",
            e->dev, (unsigned long long)e->added,
            (unsigned long long)e->reclaimed_immediate,
            (unsigned long long)e->reclaimed_later,
            (unsigned long long)e->aged,
            (unsigned long long)e->reclaimed_device,
            (unsigned long long)e->freed_on_fini, e->left);
   keylog_line_out(body, 1, &ts, 1);
   ReleaseSRWLockExclusive(&keylog_lock);
}

static void
keylog_summary_tag(enum pan_wddm_keylog_tag tag, const struct keylog_ts *ts)
{
   struct keylog_tag_state *t = &keylog_tags[tag];
   char body[PAN_WDDM_KEYLOG_BODY_MAX + 1];
   const char *name = keylog_tag_name(tag);
   int n;

   if (t->n == 0)
      return;
   switch (tag) {
   case PAN_WDDM_KEYLOG_HEAP_CREATE:
      n = snprintf(body, sizeof(body),
                   "keylog summary %s: n=%lu bytes=%llu min=%llu max=%llu "
                   "by_residency={kmod:%lu runtime:%lu} detail_lines=%lu "
                   "sec_buckets=%lu",
                   name, t->n, (unsigned long long)t->bytes,
                   (unsigned long long)t->min, (unsigned long long)t->max,
                   t->cat[0], t->cat[1], t->detail_lines, t->sec_buckets);
      break;
   case PAN_WDDM_KEYLOG_HEAP_DESTROY:
      n = snprintf(body, sizeof(body),
                   "keylog summary %s: n=%lu bytes=%llu min=%llu max=%llu "
                   "by_reason={app:%lu device:%lu rollback:%lu mismatch:%lu} "
                   "detail_lines=%lu sec_buckets=%lu",
                   name, t->n, (unsigned long long)t->bytes,
                   (unsigned long long)t->min, (unsigned long long)t->max,
                   t->cat[0], t->cat[1], t->cat[2], t->cat[3],
                   t->detail_lines, t->sec_buckets);
      break;
   case PAN_WDDM_KEYLOG_BO_ALLOC:
      n = snprintf(body, sizeof(body),
                   "keylog summary %s: n=%lu bytes=%llu min=%llu max=%llu "
                   "by_size={0x4000:%lu 0x5000:%lu 0x17000:%lu 0x1d000:%lu "
                   "other:%lu} detail_lines=%lu sec_buckets=%lu",
                   name, t->n, (unsigned long long)t->bytes,
                   (unsigned long long)t->min, (unsigned long long)t->max,
                   t->cat[0], t->cat[1], t->cat[2], t->cat[3], t->cat[4],
                   t->detail_lines, t->sec_buckets);
      break;
   case PAN_WDDM_KEYLOG_BO_FREE:
   default:
      n = snprintf(body, sizeof(body),
                   "keylog summary %s: n=%lu bytes=%llu min=%llu max=%llu "
                   "by_reason={immediate:%lu retired:%lu aged:%lu device:%lu "
                   "other:%lu} detail_lines=%lu sec_buckets=%lu",
                   name, t->n, (unsigned long long)t->bytes,
                   (unsigned long long)t->min, (unsigned long long)t->max,
                   t->cat[0], t->cat[1], t->cat[2], t->cat[3], t->cat[4],
                   t->detail_lines, t->sec_buckets);
      break;
   }
   if (n >= 0)
      keylog_line_out(body, 1, ts, 0);
}

void
pan_wddm_keylog_summary(const char *where, int dump_ring)
{
   struct keylog_ts ts = {0};
   char body[PAN_WDDM_KEYLOG_BODY_MAX + 1];
   const char *name = where != NULL ? where : "summary";

   AcquireSRWLockExclusive(&keylog_lock);
   if (!keylog_started || keylog_disabled) {
      ReleaseSRWLockExclusive(&keylog_lock);
      return;
   }
   keylog_clock(&ts);
   ts.tid = (unsigned long)GetCurrentThreadId();
   for (unsigned i = 0; i < PAN_WDDM_KEYLOG_TAG_COUNT; i++) {
      if (keylog_tags[i].bucket_active)
         keylog_flush_bucket((enum pan_wddm_keylog_tag)i, &ts);
   }
   snprintf(body, sizeof(body),
            "keylog summary %s: lines=%llu bytes_written=%llu cap=%llu "
            "reserve=%llu",
            name, keylog_lines, keylog_bytes,
            (unsigned long long)keylog_cap_active(),
            (unsigned long long)keylog_reserve_active());
   keylog_line_out(body, 1, &ts, 0);
   for (unsigned i = 0; i < PAN_WDDM_KEYLOG_TAG_COUNT; i++)
      keylog_summary_tag((enum pan_wddm_keylog_tag)i, &ts);
   if (dump_ring) {
      for (unsigned i = 0; i < PAN_WDDM_KEYLOG_TAG_COUNT; i++) {
         struct keylog_tag_state *t = &keylog_tags[i];
         unsigned start, count;

         if (t->ring_count == 0)
            continue;
         count = t->ring_count;
         start = (t->ring_head + PAN_WDDM_KEYLOG_RING_MAX - count) %
                 PAN_WDDM_KEYLOG_RING_MAX;
         for (unsigned j = 0; j < count; j++) {
            const char *entry =
               t->ring[(start + j) % PAN_WDDM_KEYLOG_RING_MAX];

            snprintf(body, sizeof(body), "keylog ring %s: %s",
                     keylog_tag_name((enum pan_wddm_keylog_tag)i), entry);
            keylog_line_out(body, 1, &ts, 0);
         }
      }
   }
   keylog_flush_now(&ts);
   ReleaseSRWLockExclusive(&keylog_lock);
}

void
pan_wddm_keylog_detach(void)
{
   /* DllMain 卸载路径：不取锁、不开文件、不写行（同 d3d12_log_detach）。 */
   if (keylog_file != INVALID_HANDLE_VALUE) {
      CloseHandle(keylog_file);
      keylog_file = INVALID_HANDLE_VALUE;
   }
}

/* ---- 只供单测 ---- */

void
pan_wddm_keylog_set_sink(pan_wddm_keylog_sink_fn sink, void *user)
{
   AcquireSRWLockExclusive(&keylog_lock);
   keylog_sink = sink;
   keylog_sink_user = user;
   ReleaseSRWLockExclusive(&keylog_lock);
}

void
pan_wddm_keylog_set_test_dir(const char *dir)
{
   AcquireSRWLockExclusive(&keylog_lock);
   keylog_test_dir = dir;
   ReleaseSRWLockExclusive(&keylog_lock);
}

void
pan_wddm_keylog_set_test_cap(size_t bytes)
{
   AcquireSRWLockExclusive(&keylog_lock);
   keylog_test_cap = bytes;
   ReleaseSRWLockExclusive(&keylog_lock);
}

void
pan_wddm_keylog_set_test_reserve(size_t bytes)
{
   AcquireSRWLockExclusive(&keylog_lock);
   keylog_test_reserve = bytes;
   ReleaseSRWLockExclusive(&keylog_lock);
}

void
pan_wddm_keylog_set_test_detail_budget(enum pan_wddm_keylog_tag tag,
                                       unsigned budget)
{
   if ((unsigned)tag >= PAN_WDDM_KEYLOG_TAG_COUNT)
      return;
   AcquireSRWLockExclusive(&keylog_lock);
   keylog_test_budget[tag] = budget;
   ReleaseSRWLockExclusive(&keylog_lock);
}

void
pan_wddm_keylog_set_test_now(unsigned long long tick_ms,
                             unsigned sec_of_day)
{
   AcquireSRWLockExclusive(&keylog_lock);
   keylog_test_clock_on = 1;
   keylog_test_tick = tick_ms;
   keylog_test_sec_of_day = sec_of_day;
   ReleaseSRWLockExclusive(&keylog_lock);
}

void
pan_wddm_keylog_clear_test_now(void)
{
   AcquireSRWLockExclusive(&keylog_lock);
   keylog_test_clock_on = 0;
   keylog_test_tick = 0;
   keylog_test_sec_of_day = 0;
   ReleaseSRWLockExclusive(&keylog_lock);
}

void
pan_wddm_keylog_reset_for_test(void)
{
   AcquireSRWLockExclusive(&keylog_lock);
   if (keylog_file != INVALID_HANDLE_VALUE) {
      CloseHandle(keylog_file);
      keylog_file = INVALID_HANDLE_VALUE;
   }
   keylog_started = 0;
   keylog_disabled = 0;
   keylog_drop_output = 0;
   keylog_bytes = 0;
   keylog_lines = 0;
   keylog_flushed = 0;
   keylog_last_flush = 0;
   keylog_cap_marked = 0;
   keylog_reserve_marked = 0;
   memset(keylog_tags, 0, sizeof(keylog_tags));
   keylog_test_cap = 0;
   keylog_test_reserve = 0;
   memset(keylog_test_budget, 0, sizeof(keylog_test_budget));
   keylog_test_clock_on = 0;
   keylog_test_tick = 0;
   keylog_test_sec_of_day = 0;
   ReleaseSRWLockExclusive(&keylog_lock);
}

#endif /* _WIN32 */
