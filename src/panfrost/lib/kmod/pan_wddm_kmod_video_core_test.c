/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * kmod 视频一层（pan_wddm_kmod_video_core.h）的 PC 单测（meson test，仅 x64 host）。
 *
 * 被测的一层是"由单步入口组成的一层"：本文件把那一组单步入口整组换成下面的假
 * 入口，每一步的返回码与回填值由用例给，收到的参数与调用次序记进记录表。这样五组
 * 入口的每条失败路径都单独走得到——建上下文三步各自失败一次、映射结果为空、GPU
 * 等待与信号失败、提交失败的几种 NT 码、CPU 等待的三类结果——并且看得见失败时
 * 已建的部分按什么次序拆掉。CPU 等待的分段由假等待按用例给的段数回 -ETIMEDOUT
 * （每段把栅栏页推一步），再回到点或失败。
 *
 * 日志不在一层里直接写出：调用方给的回调收到已格式化的文字，本文件把它存进缓冲，
 * 与期望串逐字比较。期望串按起点 src/gallium/frontends/d3d10umd/video/VideoCore.cpp 里
 * 同一调用的格式串与取值拼出，不从新代码抄。限频口照 d3d10umd_log_slot 的缺省档
 * （同一个计数器前 3 次写），并记下每次收到的计数器指针：调用点各失败一次时，前 32
 * 个各拿到一个计数器，第 33 个起共用最后一组（限频表 32 格，满了共用最后一组，
 * 所以第 33 个与第 34 个是同一个计数器）；这一组排在最前，别的用例不占格子。
 *
 * 真实输入：节点序 2 与单元号 3 是"AV1 关、编码开"时节点 2 上的编码核（前提 C2 里
 * 记录的组合；VideoCaps.h 的 VideoUnit 里 VEPU580 是单元 3）。写表取契约头的
 * RKG_VID_SUB_PRIV（3088 字节、384 条写表），字节数由 sizeof 取，不写死。栅栏值取
 * 开发板时间线上的小整数与两个特殊值 0（还没提交过）与 UINT64_MAX（TDR 饱和值 =
 * 设备丢失）。映射地址取开发板实测的首个解码块 0x10200000。
 *
 * 上下文句柄在开发板上打印过的是普通链建上下文之后的 0x40000300（kmtsmoke 与
 * pan_wddm_kmod_hwq_test.c 的同一取值）；视频上下文的句柄没有在开发板打印，沿用
 * 同一形态的取值。
 *
 * 只输出文本，不建窗口，不访问开发板。末行 RESULT PASS，退出码非 0 表示失败。
 * 文档：VID-D11V-CORE
 */

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "util/os_time.h"   /* OS_TIMEOUT_INFINITE 与 os_time_get_nano：核对分段的截止时刻 */

#include "pan_wddm_kmod_video_core.h"

/* 开发板的上下文句柄形态（kmtsmoke 打印的 0x40000300）与首个解码块地址（开发板
 * 实测）。 */
#define FAKE_VCONTEXT    0x40000300ull
#define BOARD_MAP_VA     0x10200000ull

static unsigned fails;

static void
check_bool(const char *name, bool got, bool want)
{
   const bool pass = got == want;

   printf("%s  %-52s got=%u (want %u)\n", pass ? "PASS" : "FAIL", name,
          (unsigned)got, (unsigned)want);
   if (!pass)
      fails++;
}

static void
check_int(const char *name, int got, int want)
{
   const bool pass = got == want;

   printf("%s  %-52s got=%d (want %d)\n", pass ? "PASS" : "FAIL", name, got, want);
   if (!pass)
      fails++;
}

static void
check_u64(const char *name, uint64_t got, uint64_t want)
{
   const bool pass = got == want;

   printf("%s  %-52s got=%" PRIu64 " (want %" PRIu64 ")\n",
          pass ? "PASS" : "FAIL", name, got, want);
   if (!pass)
      fails++;
}

/* ---- 假的单步入口：返回码与回填值由用例给，调用记进记录表 ---- */

enum fake_call {
   FC_CTX_CREATE = 0,
   FC_CTX_DESTROY,
   FC_CMDBUF_CREATE,
   FC_CMDBUF_DESTROY,
   FC_FENCE_CREATE,
   FC_FENCE_DESTROY,
   FC_MAP,
   FC_SUBMIT,
   FC_WAIT_FENCE,
   FC_WAIT_GPU,
   FC_SIGNAL_GPU,
};

static const char *const fake_call_names[] = {
   "ctx-create", "ctx-destroy", "cmdbuf-create", "cmdbuf-destroy",
   "fence-create", "fence-destroy", "map", "submit", "wait-fence",
   "wait-gpu", "signal-gpu",
};

#define FAKE_MAX_CALLS 64
#define FAKE_MAX_LINES 16
#define FAKE_MAX_SLOTS 40
/* 假等待被调用的次数上限：被测函数若把"段满"当成别的结果一直重试，到这里假等待
 * 改回 -EIO 并记一笔，用例判失败而不是挂住。 */
#define FAKE_WAIT_RUNAWAY 4096u

static struct {
   /* 每一步的返回码与回填值 */
   int      create_ret;
   uint64_t create_hcontext;
   int      cmdbuf_create_ret;
   int      fence_create_ret;
   int      map_ret;
   uint64_t map_va;
   int      wait_gpu_ret;
   int      signal_gpu_ret;
   int      submit_ret;
   int32_t  submit_nt;
   int      submit_saturates;   /* 提交之后栅栏读到饱和值（设备在提交里掉了） */
   int      wait_fence_ret;
   /* CPU 等栅栏的分段：先有 wait_timeouts 段等满（每段回 -ETIMEDOUT，栅栏页加
    * wait_bump，模拟栅栏在走但还没到点），之后回 wait_fence_ret；回 0 时栅栏页
    * 推到等的点。 */
   unsigned wait_timeouts;
   uint64_t wait_bump;
   unsigned nwaits;               /* 假等待被调用的次数 */
   bool     wait_infinite_seen;   /* 有一段的截止时刻是 OS_TIMEOUT_INFINITE */
   bool     wait_deadline_bad;    /* 有一段的截止时刻不在 (现在, 现在 + 一段] 之内 */
   bool     wait_runaway;         /* 调用次数超过 FAKE_WAIT_RUNAWAY */

   /* pan_wddm_fence_read 读的那一页：栅栏当前值 */
   volatile uint64_t fence_page;

   /* 记录：调用次序、收到的关键参数 */
   enum fake_call calls[FAKE_MAX_CALLS];
   unsigned       ncalls;
   uint32_t       got_node;
   uint32_t       got_unit;
   uint64_t       got_submit_fence_value;
   uint32_t       got_submit_table_bytes;
   uint64_t       got_signal_value;
   uint64_t       got_wait_point;

   /* 日志回调收到的行（每条已格式化，含结尾换行）与限频口收到的计数器 */
   char     lines[FAKE_MAX_LINES][512];
   unsigned nlines;
   /* 详细档回调收到的行 */
   char     vlines[FAKE_MAX_LINES][512];
   unsigned nvlines;
   int      slot_always;   /* 限频口恒回"写"：只为核对行文，不掺限频的上限 */
   unsigned *slots[FAKE_MAX_SLOTS];
   unsigned nslots;
   struct {
      unsigned *key;
      unsigned  count;
   } slot_keys[FAKE_MAX_SLOTS];
   unsigned nslot_keys;
} fake;

/* 设备丢失上报口：只记次数与最近一次的三项。 */
static struct {
   unsigned calls;
   uint64_t fence_value;
   uint32_t nt;
   char     reason[64];
} lost;

static void
fake_reset(void)
{
   memset(&fake, 0, sizeof fake);
   fake.create_hcontext = FAKE_VCONTEXT;
   fake.map_va = BOARD_MAP_VA;
}

static void
lost_reset(void)
{
   memset(&lost, 0, sizeof lost);
}

static void
fake_record(enum fake_call id)
{
   if (fake.ncalls < FAKE_MAX_CALLS)
      fake.calls[fake.ncalls] = id;
   fake.ncalls++;
}

/* 日志口：把行存进缓冲。 */
static void
fake_log_line(void *ctx, const char *text)
{
   (void)ctx;
   if (fake.nlines < FAKE_MAX_LINES) {
      strncpy(fake.lines[fake.nlines], text, sizeof fake.lines[0] - 1);
      fake.lines[fake.nlines][sizeof fake.lines[0] - 1] = '\0';
   }
   fake.nlines++;
}

/* 限频口：照 d3d10umd_log_slot 的缺省档（同一个计数器前 3 次写），同时记下收到的
 * 计数器指针，供"调用点多于表的格数时共用最后一组"的核对。slot_always 置 1 之后
 * 恒回"写"：核对行文的用例不掺限频的上限（共用的那一组在 34 个调用点的用例里
 * 已经用掉了前 3 次）。 */
static int
fake_log_slot(void *ctx, unsigned *counter)
{
   (void)ctx;
   if (fake.nslots < FAKE_MAX_SLOTS)
      fake.slots[fake.nslots] = counter;
   fake.nslots++;
   if (fake.slot_always)
      return 1;

   for (unsigned i = 0; i < fake.nslot_keys; i++) {
      if (fake.slot_keys[i].key == counter)
         return ++fake.slot_keys[i].count <= 3;
   }
   if (fake.nslot_keys < FAKE_MAX_SLOTS) {
      fake.slot_keys[fake.nslot_keys].key = counter;
      fake.slot_keys[fake.nslot_keys].count = 1;
      fake.nslot_keys++;
   }
   return 1;
}

static void
fake_lost(void *ctx, uint64_t fence_value, uint32_t nt, const char *reason)
{
   (void)ctx;
   lost.calls++;
   lost.fence_value = fence_value;
   lost.nt = nt;
   strncpy(lost.reason, reason, sizeof lost.reason - 1);
   lost.reason[sizeof lost.reason - 1] = '\0';
}

/* 详细档：把行存进另一个缓冲（与关键行分开核对）。 */
static void
fake_log_verbose(void *ctx, const char *text)
{
   (void)ctx;
   if (fake.nvlines < FAKE_MAX_LINES) {
      strncpy(fake.vlines[fake.nvlines], text, sizeof fake.vlines[0] - 1);
      fake.vlines[fake.nvlines][sizeof fake.vlines[0] - 1] = '\0';
   }
   fake.nvlines++;
}

static const struct pan_wddm_kmod_video_core_log fake_log = {
   fake_log_line, fake_log_slot, fake_lost, NULL, NULL, fake_log_verbose,
};

/* ---- 被替换的那一组单步入口（签名照 pan_wddm_kmod_video.h 与 pan_wddm_fence.h） ---- */

int
pan_wddm_kmod_video_create_context_node(struct pan_kmod_dev *dev,
                                        uint32_t node_ordinal, uint32_t unit,
                                        uint64_t *out_hcontext)
{
   (void)dev;
   fake_record(FC_CTX_CREATE);
   fake.got_node = node_ordinal;
   fake.got_unit = unit;
   if (out_hcontext)
      *out_hcontext = 0;
   if (fake.create_ret != 0)
      return fake.create_ret;
   if (out_hcontext)
      *out_hcontext = fake.create_hcontext;
   return 0;
}

void
pan_wddm_kmod_video_destroy_context(struct pan_kmod_dev *dev, uint64_t hcontext)
{
   (void)dev;
   (void)hcontext;
   fake_record(FC_CTX_DESTROY);
}

int
pan_wddm_kmod_video_cmdbuf_create(struct pan_kmod_dev *dev,
                                  struct pan_wddm_kmod_video_cmdbuf *out)
{
   (void)dev;
   fake_record(FC_CMDBUF_CREATE);
   memset(out, 0, sizeof *out);
   if (fake.cmdbuf_create_ret != 0)
      return fake.cmdbuf_create_ret;
   out->paging_queue = 1;
   out->sync_object = 2;
   out->allocation = 3;
   out->size = 64u * 1024u;
   out->gpu_va = 0x800000000000ull;
   out->cpu = NULL;
   return 0;
}

void
pan_wddm_kmod_video_cmdbuf_destroy(struct pan_kmod_dev *dev,
                                   struct pan_wddm_kmod_video_cmdbuf *cmdbuf)
{
   (void)dev;
   (void)cmdbuf;
   fake_record(FC_CMDBUF_DESTROY);
}

int
pan_wddm_kmod_video_fence_create(struct pan_kmod_dev *dev,
                                 struct pan_wddm_fence *out)
{
   (void)dev;
   fake_record(FC_FENCE_CREATE);
   memset(out, 0, sizeof *out);
   if (fake.fence_create_ret != 0)
      return fake.fence_create_ret;
   out->handle = 0x30u;
   out->cpu_va = &fake.fence_page;
   out->gpu_va = 0;
   return 0;
}

void
pan_wddm_kmod_video_fence_destroy(struct pan_kmod_dev *dev,
                                  const struct pan_wddm_fence *fence)
{
   (void)dev;
   (void)fence;
   fake_record(FC_FENCE_DESTROY);
}

int
pan_wddm_kmod_video_map(struct pan_kmod_dev *dev, uint32_t allocation_handle,
                        uint64_t size_in_bytes, uint32_t paging_queue,
                        uint32_t sync_object,
                        struct pan_wddm_kmod_video_map_result *out)
{
   (void)dev;
   (void)allocation_handle;
   (void)size_in_bytes;
   (void)paging_queue;
   (void)sync_object;
   fake_record(FC_MAP);
   out->gpu_va = 0;
   if (fake.map_ret != 0)
      return fake.map_ret;
   out->gpu_va = fake.map_va;
   return 0;
}

int
pan_wddm_kmod_video_submit(struct pan_kmod_dev *dev, uint64_t hcontext,
                           uint64_t cmd_buf_va, uint32_t cmd_buf_len,
                           const void *sub_priv, uint32_t sub_priv_size,
                           const struct pan_wddm_fence *fence,
                           uint64_t current_fence_value,
                           uint64_t *out_fence_value, int32_t *out_nt)
{
   (void)dev;
   (void)hcontext;
   (void)cmd_buf_va;
   (void)cmd_buf_len;
   (void)sub_priv;
   (void)fence;
   fake_record(FC_SUBMIT);
   fake.got_submit_fence_value = current_fence_value;
   fake.got_submit_table_bytes = sub_priv_size;
   if (out_fence_value)
      *out_fence_value = current_fence_value;
   if (out_nt)
      *out_nt = 0;
   if (fake.submit_ret != 0) {
      if (out_nt)
         *out_nt = fake.submit_nt;
      /* 提交进了内核而设备在这一次作业里掉了：栅栏被置成饱和值。 */
      if (fake.submit_saturates)
         fake.fence_page = UINT64_MAX;
      return fake.submit_ret;
   }
   /* 单步入口成功时把栅栏信号到下一个值（pan_wddm_kmod_video_signal_value_next）
    * 并把它交回调用方。 */
   if (out_fence_value)
      *out_fence_value = current_fence_value + 1u;
   return 0;
}

int
pan_wddm_kmod_video_wait_fence(struct pan_kmod_dev *dev,
                               const struct pan_wddm_fence *fence,
                               uint64_t point, uint64_t abs_timeout_ns)
{
   (void)dev;
   fake_record(FC_WAIT_FENCE);
   fake.got_wait_point = point;
   fake.nwaits++;
   if (abs_timeout_ns == OS_TIMEOUT_INFINITE) {
      fake.wait_infinite_seen = true;
   } else {
      const uint64_t now = (uint64_t)os_time_get_nano();
      const uint64_t segment_ns =
         (uint64_t)PAN_WDDM_VIDEO_CORE_CPU_WAIT_SEGMENT_MS * 1000000ull;

      if (abs_timeout_ns <= now || abs_timeout_ns - now > segment_ns)
         fake.wait_deadline_bad = true;
   }
   if (fake.nwaits > FAKE_WAIT_RUNAWAY) {
      fake.wait_runaway = true;
      return -EIO;
   }
   if (fake.wait_timeouts != 0u) {
      fake.wait_timeouts--;
      fake.fence_page += fake.wait_bump;
      return -ETIMEDOUT;
   }
   /* 等到了：栅栏页推到等的点（与真的等待回 0 时读到的值一致）。 */
   if (fake.wait_fence_ret == 0 && fence != NULL && fence->cpu_va != NULL &&
       *fence->cpu_va < point)
      *(uint64_t *)fence->cpu_va = point;
   return fake.wait_fence_ret;
}

uint64_t
pan_wddm_fence_read(const struct pan_wddm_fence *fence)
{
   if (fence == NULL || fence->cpu_va == NULL)
      return 0;
   return *fence->cpu_va;
}

int
pan_wddm_fence_wait_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                             uint32_t count, const struct pan_wddm_fence *fences,
                             const uint64_t *values)
{
   (void)dev;
   (void)hcontext;
   (void)count;
   (void)fences;
   (void)values;
   fake_record(FC_WAIT_GPU);
   return fake.wait_gpu_ret;
}

int
pan_wddm_fence_signal_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                               const struct pan_wddm_fence *fence, uint64_t value)
{
   (void)dev;
   (void)hcontext;
   fake_record(FC_SIGNAL_GPU);
   fake.got_signal_value = value;
   if (fake.signal_gpu_ret != 0)
      return fake.signal_gpu_ret;
   /* 信号排进上下文之后栅栏到点：这里直接让栅栏页上的值前移，后续读到的就是它。 */
   if (fence != NULL && fence->cpu_va != NULL)
      *(uint64_t *)fence->cpu_va = value;
   return 0;
}

/* ---- 核对的小工具 ---- */

static void
log_reset(void)
{
   fake.nlines = 0;
}

/* 最后一行日志与期望串逐字相同。期望串含结尾换行，打印时不另加。 */
static void
check_last_line(const char *name, const char *want)
{
   const char *got = fake.nlines ? fake.lines[fake.nlines - 1] : "<no line>";
   const bool pass = fake.nlines > 0 && strcmp(got, want) == 0;

   printf("%s  %-52s lines=%u\n", pass ? "PASS" : "FAIL", name, fake.nlines);
   if (!pass) {
      printf("      want: %s", want);
      printf("      got : %s", got);
      fails++;
   }
}

static void
check_no_line(const char *name)
{
   const bool pass = fake.nlines == 0;

   printf("%s  %-52s lines=%u\n", pass ? "PASS" : "FAIL", name, fake.nlines);
   if (!pass) {
      printf("      got : %s", fake.lines[0]);
      fails++;
   }
}

/* 调用次序与期望逐项相同（多出的调用也算不符）。 */
static void
check_calls(const char *name, const enum fake_call *want, unsigned n)
{
   bool pass = fake.ncalls == n;

   for (unsigned i = 0; pass && i < n; i++)
      pass = fake.calls[i] == want[i];

   printf("%s  %-52s calls=%u (want %u)\n", pass ? "PASS" : "FAIL", name,
          fake.ncalls, n);
   if (!pass) {
      printf("      want:");
      for (unsigned i = 0; i < n; i++)
         printf(" %s", fake_call_names[want[i]]);
      printf("\n      got :");
      for (unsigned i = 0; i < fake.ncalls && i < FAKE_MAX_CALLS; i++)
         printf(" %s", fake_call_names[fake.calls[i]]);
      printf("\n");
      fails++;
   }
}

static void
check_lost(const char *name, unsigned want_calls, const char *want_reason,
           uint32_t want_nt)
{
   const bool pass = lost.calls == want_calls &&
                     strcmp(lost.reason, want_reason) == 0 &&
                     lost.nt == want_nt;

   printf("%s  %-52s calls=%u nt=0x%08X reason=%s\n", pass ? "PASS" : "FAIL",
          name, lost.calls, (unsigned)lost.nt, lost.reason);
   if (!pass)
      fails++;
}

/* ---- 用例 ---- */

/* 1. 建节点上下文：三步各自失败一次，每次一行、已建的部分按逆序拆掉；成功一次
 *    之后拆掉（栅栏 → 命令缓冲 → 上下文）。 */
static void
case_ctx_create(void)
{
   struct pan_wddm_kmod_video_core_ctx ctx;
   char want[512];

   /* 1a. 建上下文失败：没有已建的部分可拆。 */
   fake_reset();
   fake.create_ret = -1;
   log_reset();
   check_int("ctx create: context step fails",
             pan_wddm_kmod_video_core_ctx_create(NULL, 2, 3, &ctx, &fake_log), -1);
   {
      static const enum fake_call want_calls[] = { FC_CTX_CREATE };

      check_calls("ctx create: context step fails, calls", want_calls, 1);
   }
   snprintf(want, sizeof want,
            "video: CreateVideoDecoder build video context failed "
            "(object=video context field=NodeOrdinal value=2 unit=3 ret=nonzero)\n");
   check_last_line("ctx create: context step fails, line", want);
   check_u64("ctx create: context step fails, hcontext cleared", ctx.hcontext, 0);

   /* 1b. 建命令缓冲失败：上下文已建，按逆序拆掉。 */
   fake_reset();
   fake.cmdbuf_create_ret = -1;
   log_reset();
   check_int("ctx create: cmdbuf step fails",
             pan_wddm_kmod_video_core_ctx_create(NULL, 2, 3, &ctx, &fake_log), -1);
   {
      static const enum fake_call want_calls[] = {
         FC_CTX_CREATE, FC_CMDBUF_CREATE, FC_CTX_DESTROY,
      };

      check_calls("ctx create: cmdbuf step fails, calls", want_calls, 3);
   }
   snprintf(want, sizeof want,
            "video: CreateVideoDecoder build command buffer failed "
            "(object=video cmdbuf field=create ret=nonzero node=2 "
            "hcontext=0x%llX)\n", (unsigned long long)FAKE_VCONTEXT);
   check_last_line("ctx create: cmdbuf step fails, line", want);
   check_u64("ctx create: cmdbuf step fails, hcontext cleared", ctx.hcontext, 0);

   /* 1c. 建栅栏失败：命令缓冲与上下文按逆序拆掉。 */
   fake_reset();
   fake.fence_create_ret = -1;
   log_reset();
   check_int("ctx create: fence step fails",
             pan_wddm_kmod_video_core_ctx_create(NULL, 2, 3, &ctx, &fake_log), -1);
   {
      static const enum fake_call want_calls[] = {
         FC_CTX_CREATE, FC_CMDBUF_CREATE, FC_FENCE_CREATE, FC_CMDBUF_DESTROY,
         FC_CTX_DESTROY,
      };

      check_calls("ctx create: fence step fails, calls", want_calls, 5);
   }
   snprintf(want, sizeof want,
            "video: CreateVideoDecoder build video fence failed "
            "(object=video fence field=create ret=nonzero node=2)\n");
   check_last_line("ctx create: fence step fails, line", want);
   check_u64("ctx create: fence step fails, hcontext cleared", ctx.hcontext, 0);

   /* 1d. 三步都成：填 dev、上下文句柄与清 0 的最高值；拆的次序是栅栏 → 命令缓冲
    *     → 上下文。 */
   fake_reset();
   log_reset();
   check_int("ctx create: succeeds",
             pan_wddm_kmod_video_core_ctx_create(NULL, 2, 3, &ctx, &fake_log), 0);
   check_bool("ctx create: succeeds without a line", fake.nlines == 0, true);
   check_u64("ctx create: succeeds, hcontext", ctx.hcontext, FAKE_VCONTEXT);
   check_u64("ctx create: succeeds, fence_value cleared", ctx.fence_value, 0);

   fake.ncalls = 0;
   pan_wddm_kmod_video_core_ctx_destroy(&ctx);
   {
      static const enum fake_call want_calls[] = {
         FC_FENCE_DESTROY, FC_CMDBUF_DESTROY, FC_CTX_DESTROY,
      };

      check_calls("ctx destroy: fence, cmdbuf, context", want_calls, 3);
   }
   check_u64("ctx destroy: hcontext cleared", ctx.hcontext, 0);
}

/* 2. 32 位映射：映射失败与映射结果为 0 都回 -1 且一行都不写；成功回地址。 */
static void
case_map32(void)
{
   struct pan_wddm_kmod_video_cmdbuf cmdbuf;
   uint64_t va = 0;

   memset(&cmdbuf, 0, sizeof cmdbuf);
   cmdbuf.paging_queue = 1;
   cmdbuf.sync_object = 2;

   fake_reset();
   fake.map_ret = -1;
   log_reset();
   check_int("map32: map fails",
             pan_wddm_kmod_video_core_map32(NULL, &cmdbuf, 0x10u, 28672, &va), -1);
   check_no_line("map32: map fails, no line");

   fake_reset();
   fake.map_va = 0;
   log_reset();
   check_int("map32: map returns 0 with VA 0",
             pan_wddm_kmod_video_core_map32(NULL, &cmdbuf, 0x10u, 28672, &va), -1);
   check_no_line("map32: map returns 0 with VA 0, no line");

   fake_reset();
   log_reset();
   va = 0;
   check_int("map32: succeeds",
             pan_wddm_kmod_video_core_map32(NULL, &cmdbuf, 0x10u, 28672, &va), 0);
   check_u64("map32: succeeds, VA is the mapped address", va, BOARD_MAP_VA);
   check_no_line("map32: succeeds, no line");
}

/* 3. 两个视频节点之间的接力：GPU 等待失败一次、信号失败一次（设备丢失）、成功
 *    一次（值接在已提交的最高值之后）；读到的最高值已是饱和值时不信号。 */
static void
case_chain_fence(void)
{
   struct pan_wddm_fence wait_fence;
   struct pan_wddm_fence signal_fence;
   uint32_t mask = 0;
   uint64_t last_submitted;
   int lost_flag;
   uint64_t next;
   char want[512];

   memset(&wait_fence, 0, sizeof wait_fence);
   wait_fence.handle = 0x30u;
   memset(&signal_fence, 0, sizeof signal_fence);
   signal_fence.handle = 0x31u;

   /* 3a. GPU 等待失败（-EINVAL）：一行，tag 与帧号照 AV1 的调用点。 */
   fake_reset();
   signal_fence.cpu_va = &fake.fence_page;
   fake.wait_gpu_ret = -EINVAL;
   last_submitted = 3;
   mask = 0;
   lost_flag = 0;
   log_reset();
   next = pan_wddm_kmod_video_core_chain_fence(NULL, 0x40000300ull, &wait_fence,
                                              7u, &signal_fence,
                                              &last_submitted, &mask, 0x1u, 12u,
                                              "av1", &lost_flag, &fake_log);
   check_u64("chain: gpu wait fails, returns 0", next, 0);
   check_int("chain: gpu wait fails, not lost", lost_flag, 0);
   snprintf(want, sizeof want,
            "video: EndFrame av1 node 2 -> node 1 fence chain failed "
            "(object=video decoder field=chain value=7 ret=%d frame=12; "
            "falls back to a CPU wait)\n", -EINVAL);
   check_last_line("chain: gpu wait fails, line", want);
   check_u64("chain: gpu wait fails, last_submitted kept", last_submitted, 3);

   /* 3b. 信号失败（-ENODEV）：一行，并置设备丢失。 */
   fake_reset();
   signal_fence.cpu_va = &fake.fence_page;
   fake.signal_gpu_ret = -ENODEV;
   last_submitted = 3;
   mask = 0;
   lost_flag = 0;
   log_reset();
   next = pan_wddm_kmod_video_core_chain_fence(NULL, 0x40000300ull, &wait_fence,
                                              7u, &signal_fence,
                                              &last_submitted, &mask, 0x2u, 12u,
                                              "av1", &lost_flag, &fake_log);
   check_u64("chain: signal fails, returns 0", next, 0);
   check_int("chain: signal fails, lost", lost_flag, 1);
   snprintf(want, sizeof want,
            "video: EndFrame av1 node 2 -> node 1 fence chain failed "
            "(object=video decoder field=chain value=7 ret=%d frame=12; "
            "falls back to a CPU wait)\n", -ENODEV);
   check_last_line("chain: signal fails, line", want);

   /* 3c. 成功：信号的栅栏当前值 5、已提交最高值 3 → 接力的值 6，写回最高值。 */
   fake_reset();
   signal_fence.cpu_va = &fake.fence_page;
   fake.fence_page = 5;
   last_submitted = 3;
   mask = 0;
   lost_flag = 0;
   log_reset();
   next = pan_wddm_kmod_video_core_chain_fence(NULL, 0x40000300ull, &wait_fence,
                                              7u, &signal_fence,
                                              &last_submitted, &mask, 0x1u, 12u,
                                              "av1", &lost_flag, &fake_log);
   check_u64("chain: succeeds, next = completed + 1", next, 6);
   check_u64("chain: succeeds, signal value", fake.got_signal_value, 6);
   check_u64("chain: succeeds, last_submitted written back", last_submitted, 6);
   check_int("chain: succeeds, not lost", lost_flag, 0);
   check_no_line("chain: succeeds, no line");

   /* 3d. 信号的栅栏读到饱和值：不再信号，置设备丢失。 */
   fake_reset();
   signal_fence.cpu_va = &fake.fence_page;
   fake.fence_page = UINT64_MAX;
   last_submitted = 3;
   mask = 0;
   lost_flag = 0;
   log_reset();
   next = pan_wddm_kmod_video_core_chain_fence(NULL, 0x40000300ull, &wait_fence,
                                              7u, &signal_fence,
                                              &last_submitted, &mask, 0x1u, 12u,
                                              "av1", &lost_flag, &fake_log);
   check_u64("chain: saturated fence, returns 0", next, 0);
   check_int("chain: saturated fence, lost", lost_flag, 1);
   check_u64("chain: saturated fence, last_submitted kept", last_submitted, 3);
   check_no_line("chain: saturated fence, no line");
}

/* 4. 写表提交：栅栏饱和、两种设备丢失 NT 码、其它错误、信号回 -ENODEV、提交之后
 *    栅栏饱和、成功两次（第二次的最高值大于栅栏当前值）。 */
static void
case_submit(void)
{
   struct pan_wddm_fence fence;
   RKG_VID_SUB_PRIV table;
   uint32_t mask = 0;
   uint64_t last_submitted = 0;
   uint64_t out_fence = 0;
   char want[512];

   memset(&fence, 0, sizeof fence);
   fence.handle = 0x30u;
   fence.cpu_va = &fake.fence_page;
   memset(&table, 0, sizeof table);
   table.Count = 9u;

   /* 4a. 栅栏已经饱和：不提交、上报一次、保持最高值。 */
   fake_reset();
   fence.cpu_va = &fake.fence_page;
   fake.fence_page = UINT64_MAX;
   lost_reset();
   log_reset();
   check_int("submit: saturated fence",
             pan_wddm_kmod_video_core_submit(NULL, 0x40000300ull, 0x800000000000ull,
                                             64u * 1024u, &table, (uint32_t)sizeof table, &fence,
                                             &last_submitted, &mask, 0x1u, 4u, 1u,
                                             "", &out_fence, &fake_log),
             PAN_WDDM_VIDEO_CORE_DEVICE_LOST);
   check_calls("submit: saturated fence, nothing called", NULL, 0);
   check_lost("submit: saturated fence, reported", 1, "video-fence", 0);
   check_u64("submit: saturated fence, last_submitted kept", last_submitted, 0);
   check_no_line("submit: saturated fence, no line");

   /* 4b. 提交回 STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE（0xC01E0200）：设备丢失。 */
   fake_reset();
   fence.cpu_va = &fake.fence_page;
   fake.fence_page = 3;
   fake.submit_ret = -1;
   fake.submit_nt = (int32_t)0xC01E0200u;
   lost_reset();
   mask = 0;
   log_reset();
   check_int("submit: nt 0xC01E0200",
             pan_wddm_kmod_video_core_submit(NULL, 0x40000300ull, 0x800000000000ull,
                                             64u * 1024u, &table, (uint32_t)sizeof table, &fence,
                                             &last_submitted, &mask, 0x1u, 4u, 1u,
                                             "", &out_fence, &fake_log),
             PAN_WDDM_VIDEO_CORE_DEVICE_LOST);
   snprintf(want, sizeof want,
            "video: EndFrame FAIL object=video decoder field=Submit value=-1 "
            "nt=0xC01E0200 fence=3 now=3 frame=4 slot=1 entries=9\n");
   check_last_line("submit: nt 0xC01E0200, line", want);
   check_lost("submit: nt 0xC01E0200, reported", 1, "submit", 0xC01E0200u);

   /* 4c. 提交回 STATUS_DEVICE_REMOVED（0xC00002B6）：设备丢失。 */
   fake_reset();
   fence.cpu_va = &fake.fence_page;
   fake.fence_page = 3;
   fake.submit_ret = -1;
   fake.submit_nt = (int32_t)0xC00002B6u;
   lost_reset();
   mask = 0;
   log_reset();
   check_int("submit: nt 0xC00002B6",
             pan_wddm_kmod_video_core_submit(NULL, 0x40000300ull, 0x800000000000ull,
                                             64u * 1024u, &table, (uint32_t)sizeof table, &fence,
                                             &last_submitted, &mask, 0x1u, 4u, 1u,
                                             "", &out_fence, &fake_log),
             PAN_WDDM_VIDEO_CORE_DEVICE_LOST);
   check_lost("submit: nt 0xC00002B6, reported", 1, "submit", 0xC00002B6u);

   /* 4d. 其它错误（0xC000000D，系统拒绝参数）：只回失败、一行、不上报。 */
   fake_reset();
   fence.cpu_va = &fake.fence_page;
   fake.fence_page = 3;
   fake.submit_ret = -1;
   fake.submit_nt = (int32_t)0xC000000Du;
   lost_reset();
   mask = 0;
   log_reset();
   check_int("submit: other error",
             pan_wddm_kmod_video_core_submit(NULL, 0x40000300ull, 0x800000000000ull,
                                             64u * 1024u, &table, (uint32_t)sizeof table, &fence,
                                             &last_submitted, &mask, 0x1u, 4u, 1u,
                                             "", &out_fence, &fake_log),
             PAN_WDDM_VIDEO_CORE_FAILED);
   snprintf(want, sizeof want,
            "video: EndFrame FAIL object=video decoder field=Submit value=-1 "
            "nt=0xC000000D fence=3 now=3 frame=4 slot=1 entries=9\n");
   check_last_line("submit: other error, line", want);
   check_lost("submit: other error, not reported", 0, "", 0);

   /* 4e. 提交成功而信号回 -ENODEV：按设备丢失上报。 */
   fake_reset();
   fence.cpu_va = &fake.fence_page;
   fake.fence_page = 3;
   fake.submit_ret = -ENODEV;
   lost_reset();
   mask = 0;
   log_reset();
   check_int("submit: signal -ENODEV",
             pan_wddm_kmod_video_core_submit(NULL, 0x40000300ull, 0x800000000000ull,
                                             64u * 1024u, &table, (uint32_t)sizeof table, &fence,
                                             &last_submitted, &mask, 0x1u, 4u, 1u,
                                             "", &out_fence, &fake_log),
             PAN_WDDM_VIDEO_CORE_DEVICE_LOST);
   check_lost("submit: signal -ENODEV, reported", 1, "submit", 0);

   /* 4f. 提交失败而提交之后栅栏读到饱和值：同样按设备丢失。 */
   fake_reset();
   fence.cpu_va = &fake.fence_page;
   fake.fence_page = 3;
   fake.submit_ret = -1;
   fake.submit_saturates = 1;
   lost_reset();
   mask = 0;
   log_reset();
   check_int("submit: fence saturates after submit",
             pan_wddm_kmod_video_core_submit(NULL, 0x40000300ull, 0x800000000000ull,
                                             64u * 1024u, &table, (uint32_t)sizeof table, &fence,
                                             &last_submitted, &mask, 0x1u, 4u, 1u,
                                             "", &out_fence, &fake_log),
             PAN_WDDM_VIDEO_CORE_DEVICE_LOST);
   check_lost("submit: fence saturates after submit, reported", 1, "submit", 0);

   /* 4g. 成功两次：第二次的已提交最高值（6）大于栅栏当前值（3），本帧的值接在
    *     最高值之后（7），而不是接在栅栏已完成值（3）之后（4）。 */
   fake_reset();
   fence.cpu_va = &fake.fence_page;
   fake.fence_page = 3;
   last_submitted = 0;
   mask = 0;
   out_fence = 0;
   log_reset();
   check_int("submit: first frame",
             pan_wddm_kmod_video_core_submit(NULL, 0x40000300ull, 0x800000000000ull,
                                             64u * 1024u, &table, (uint32_t)sizeof table, &fence,
                                             &last_submitted, &mask, 0x1u, 4u, 1u,
                                             "", &out_fence, &fake_log),
             PAN_WDDM_VIDEO_CORE_OK);
   check_u64("submit: first frame, fence", out_fence, 4);
   check_u64("submit: first frame, last_submitted", last_submitted, 4);
   check_u64("submit: first frame, base given to kmod", fake.got_submit_fence_value, 3);
   check_u64("submit: first frame, table bytes", fake.got_submit_table_bytes,
             (uint64_t)sizeof(RKG_VID_SUB_PRIV));

   last_submitted = 6;
   out_fence = 0;
   log_reset();
   check_int("submit: second frame",
             pan_wddm_kmod_video_core_submit(NULL, 0x40000300ull, 0x800000000000ull,
                                             64u * 1024u, &table, (uint32_t)sizeof table, &fence,
                                             &last_submitted, &mask, 0x1u, 5u, 2u,
                                             "", &out_fence, &fake_log),
             PAN_WDDM_VIDEO_CORE_OK);
   check_u64("submit: second frame, fence", out_fence, 7);
   check_u64("submit: second frame, last_submitted", last_submitted, 7);
   check_u64("submit: second frame, base given to kmod",
             fake.got_submit_fence_value, 6);
   check_no_line("submit: second frame, no line");
}

/* 5. 栅栏值算式：与前端 VideoDecoderState.h 的 VideoSubmitFenceBase 逐值相同（取
 *    两个值里较大的一个）。期望值按那个函数的算式写出。 */
static void
case_fence_base(void)
{
   check_u64("fence base: 0/0", pan_wddm_kmod_video_core_fence_base(0, 0), 0);
   check_u64("fence base: 5/3", pan_wddm_kmod_video_core_fence_base(5, 3), 5);
   check_u64("fence base: 3/5", pan_wddm_kmod_video_core_fence_base(3, 5), 5);
   check_u64("fence base: saturated/7",
             pan_wddm_kmod_video_core_fence_base(UINT64_MAX, 7), UINT64_MAX);
   check_u64("fence base: 7/saturated",
             pan_wddm_kmod_video_core_fence_base(7, UINT64_MAX), UINT64_MAX);
   check_u64("fence base: saturated/saturated",
             pan_wddm_kmod_video_core_fence_base(UINT64_MAX, UINT64_MAX),
             UINT64_MAX);
}

/* 6. CPU 等栅栏：调用点多于限频表的格数时共用最后一组；点 0、已到点、空设备、
 *    空栅栏、超时与设备丢失。 */
static void
case_cpu_wait(void)
{
   struct pan_wddm_fence fence;
   /* 34 个不同的调用点：字符串各不同，指针就不会因字面量合并而相同。前 32 个各占
    * 一格，第 33 个起进共用的那一组。 */
   static const char *const points[34] = {
      "point-00", "point-01", "point-02", "point-03", "point-04", "point-05",
      "point-06", "point-07", "point-08", "point-09", "point-10", "point-11",
      "point-12", "point-13", "point-14", "point-15", "point-16", "point-17",
      "point-18", "point-19", "point-20", "point-21", "point-22", "point-23",
      "point-24", "point-25", "point-26", "point-27", "point-28", "point-29",
      "point-30", "point-31", "point-32", "point-33",
   };
   char want[512];

   /* 6a. 34 个调用点各被拒绝一次（设备为空、栅栏未到点）：前 32 个各一个计数器，
    *     第 33 个进共用的那一组，第 34 个与第 33 个共用。这一组排在最前，别的用例
    *     不占格。 */
   fake_reset();
   memset(&fence, 0, sizeof fence);
   fence.handle = 0x30u;
   fence.cpu_va = &fake.fence_page;
   fake.fence_page = 0;
   log_reset();
   for (unsigned i = 0; i < 34u; i++) {
      const int r = pan_wddm_kmod_video_core_cpu_wait(NULL, &fence, 1u, &fake_log,
                                                      points[i]);

      if (r != -EINVAL)
         check_int("cpu wait: 34 points, every wait refused", r, -EINVAL);
   }
   check_bool("cpu wait: 34 points, every call asks the limiter", fake.nslots == 34u,
              true);
   {
      bool distinct = true;

      for (unsigned i = 0; i < 32u && i + 1u < fake.nslots; i++) {
         for (unsigned j = i + 1u; j < 32u && j < fake.nslots; j++)
            if (fake.slots[i] == fake.slots[j])
               distinct = false;
      }
      check_bool("cpu wait: first 32 points use 32 counters", distinct, true);
      check_bool("cpu wait: 33rd point starts the shared group",
                 fake.nslots == 34u && fake.slots[32] != fake.slots[31], true);
      check_bool("cpu wait: 34th point shares the last counter",
                 fake.nslots == 34u && fake.slots[33] == fake.slots[32], true);
   }

   /* 以下用例只核对行文：限频口恒回"写"。 */
   fake.slot_always = 1;

   /* 6b. 点 0：不等，什么都不调。 */
   fake.ncalls = 0;
   log_reset();
   check_int("cpu wait: point 0 returns at once",
             pan_wddm_kmod_video_core_cpu_wait(NULL, &fence, 0u, &fake_log,
                                               "video-fence-wait"), 0);
   check_calls("cpu wait: point 0, nothing called", NULL, 0);

   /* 6c. 栅栏已到点：不再等。 */
   fake.ncalls = 0;
   fake.fence_page = 10;
   log_reset();
   check_int("cpu wait: already reached",
             pan_wddm_kmod_video_core_cpu_wait(NULL, &fence, 10u, &fake_log,
                                               "video-fence-wait"), 0);
   check_calls("cpu wait: already reached, nothing called", NULL, 0);

   /* 6d. 设备为空：拒绝，一行（对象、字段与取值）。 */
   fake.fence_page = 0;
   log_reset();
   check_int("cpu wait: no device",
             pan_wddm_kmod_video_core_cpu_wait(NULL, &fence, 7u, &fake_log,
                                               "video-fence-wait"), -EINVAL);
   snprintf(want, sizeof want,
            "video: CPU wait refused (object=fence field=kmod_dev value=7 "
            "dev=%p fence=%p where=video-fence-wait)\n", (void *)NULL,
            (const void *)&fence);
   check_last_line("cpu wait: no device, line", want);

   /* 6e. 栅栏为空：同样拒绝，字段写 fence。 */
   log_reset();
   check_int("cpu wait: no fence",
             pan_wddm_kmod_video_core_cpu_wait((struct pan_kmod_dev *)&fake, NULL,
                                               7u, &fake_log, "video-fence-wait"),
             -EINVAL);
   snprintf(want, sizeof want,
            "video: CPU wait refused (object=fence field=fence value=7 "
            "dev=%p fence=%p where=video-fence-wait)\n", (void *)&fake,
            (const void *)NULL);
   check_last_line("cpu wait: no fence, line", want);

   /* 6f. 等待失败：一行带当前值与返回码，不重试。等待按段进行，一段等满的
    *     -ETIMEDOUT 只是"接着等"（用例 7），这里取段满以外的失败：无法创建等待
    *     事件（pan_wddm_fence_wait_from_cpu 的 -ENOMEM）。 */
   fake.ncalls = 0;
   fake.nwaits = 0;
   fake.fence_page = 3;
   fake.wait_fence_ret = -ENOMEM;
   log_reset();
   check_int("cpu wait: wait fails",
             pan_wddm_kmod_video_core_cpu_wait((struct pan_kmod_dev *)&fake, &fence,
                                               7u, &fake_log, "video-fence-wait"),
             -ENOMEM);
   check_u64("cpu wait: wait fails, waited for the point", fake.got_wait_point, 7);
   check_int("cpu wait: wait fails, not retried", (int)fake.nwaits, 1);
   snprintf(want, sizeof want,
            "video: CPU wait failed (object=fence field=video-fence-wait value=7 "
            "current=3 ret=%d)\n", -ENOMEM);
   check_last_line("cpu wait: wait fails, line", want);

   /* 6g. 等待回 -ENODEV：设备丢失上报一次，不写等待失败行。 */
   fake.ncalls = 0;
   fake.fence_page = 4;
   fake.wait_fence_ret = -ENODEV;
   lost_reset();
   log_reset();
   check_int("cpu wait: device removed",
             pan_wddm_kmod_video_core_cpu_wait((struct pan_kmod_dev *)&fake, &fence,
                                               7u, &fake_log, "video-fence-wait"),
             -ENODEV);
   check_lost("cpu wait: device removed, reported", 1, "video-fence-wait", 0);
   check_u64("cpu wait: device removed, reported fence value", lost.fence_value, 4);
   check_no_line("cpu wait: device removed, no line");
}

/* 第 idx 行关键行是 want_prefix 接一个十进制数（已等毫秒数，取自真时钟，不核对
 * 取值）再接 ")\n"。 */
static void
check_wait_line(const char *name, unsigned idx, const char *want_prefix)
{
   const char *got = idx < fake.nlines && idx < FAKE_MAX_LINES ? fake.lines[idx]
                                                              : "<no line>\n";
   const size_t n = strlen(want_prefix);
   bool pass = idx < fake.nlines && strncmp(got, want_prefix, n) == 0;

   if (pass) {
      const char *p = got + n;

      pass = isdigit((unsigned char)*p) != 0;
      while (isdigit((unsigned char)*p))
         p++;
      pass = pass && strcmp(p, ")\n") == 0;
   }
   printf("%s  %-52s lines=%u\n", pass ? "PASS" : "FAIL", name, fake.nlines);
   if (!pass) {
      printf("      want: %s<ms>)\n", want_prefix);
      printf("      got : %s", got);
      fails++;
   }
}

/* 每段的截止时刻都是有限的、在将来一段之内，没有触到假等待的调用上限。 */
static void
check_wait_segments(const char *name, unsigned want_waits)
{
   char what[96];

   snprintf(what, sizeof what, "%s, waits", name);
   check_int(what, (int)fake.nwaits, (int)want_waits);
   snprintf(what, sizeof what, "%s, no infinite segment", name);
   check_bool(what, fake.wait_infinite_seen, false);
   snprintf(what, sizeof what, "%s, deadline within a segment", name);
   check_bool(what, fake.wait_deadline_bad, false);
   snprintf(what, sizeof what, "%s, no runaway", name);
   check_bool(what, fake.wait_runaway, false);
}

/* 7. CPU 等栅栏分段（开发板上录屏的 Finalize 挂满 30 s 看门狗时，不设上限的
 *    CPU 等待没有任何一行，日志看不出停在哪个等待点）。每段
 *    PAN_WDDM_VIDEO_CORE_CPU_WAIT_SEGMENT_MS，段满回 -ETIMEDOUT 只表示接着等；
 *    第 1、2、4、8… 段写一行"还在等"，之后到点写一行"到点"；进入阻塞前写一行
 *    详细行。调用点取 VideoVpHwWaitUse 的 "video processing surface"（RGA3 跟踪
 *    槽的等待，可疑点），栅栏句柄取假栅栏的 0x30。 */
static void
case_cpu_wait_segments(void)
{
   static const char where[] = "video processing surface";
   struct pan_wddm_fence fence;
   char want[512];

   memset(&fence, 0, sizeof fence);
   fence.handle = 0x30u;
   fence.cpu_va = &fake.fence_page;

   /* 7a. 写不写的判定：段号是 2 的幂才写，0 不写。期望按移位逐个列出，不用
    *     被测的位运算。 */
   {
      bool all = true;

      for (uint32_t s = 0u; s <= 4100u; s++) {
         bool pow2 = false;

         for (unsigned k = 0u; k < 32u; k++)
            pow2 = pow2 || s == (1u << k);
         if (pan_wddm_kmod_video_core_wait_log_due(s) != pow2) {
            printf("      segment %u: got %u want %u\n", (unsigned)s,
                   (unsigned)pan_wddm_kmod_video_core_wait_log_due(s),
                   (unsigned)pow2);
            all = false;
         }
      }
      check_bool("segments: log due on 1, 2, 4, 8 ... up to 4096", all, true);
      check_bool("segments: log due on 2^31",
                 pan_wddm_kmod_video_core_wait_log_due(0x80000000u), true);
      check_bool("segments: no log on 2^32-1",
                 pan_wddm_kmod_video_core_wait_log_due(0xFFFFFFFFu), false);
   }

   /* 7b. 第一段里到点：回 0，只等一次，截止时刻有限；不写关键行，详细档写一行
    *     进入等待（调用点、栅栏句柄、等的点与进入时的当前值）。 */
   fake_reset();
   lost_reset();
   fake.fence_page = 3;
   check_int("segments: reached in the first segment",
             pan_wddm_kmod_video_core_cpu_wait((struct pan_kmod_dev *)&fake, &fence,
                                               7u, &fake_log, where), 0);
   check_wait_segments("segments: first segment", 1u);
   check_u64("segments: first segment, waited for the point", fake.got_wait_point, 7);
   check_no_line("segments: first segment, no key line");
   check_int("segments: first segment, one detail line", (int)fake.nvlines, 1);
   check_bool("segments: first segment, detail line text",
              fake.nvlines >= 1u &&
                 strcmp(fake.vlines[0],
                        "video: CPU wait begin (object=fence field=video processing "
                        "surface handle=0x30 value=7 current=3)\n") == 0,
              true);
   if (fake.nvlines >= 1u)
      printf("      detail: %s", fake.vlines[0]);

   /* 7b'. 调用方没有详细档（verbose 为 NULL，D3D12 与 PanVK 的回调表）：照样等，
    *      不写详细行。 */
   {
      struct pan_wddm_kmod_video_core_log quiet = fake_log;

      quiet.verbose = NULL;
      fake_reset();
      fake.fence_page = 3;
      check_int("segments: no detail sink, reached",
                pan_wddm_kmod_video_core_cpu_wait((struct pan_kmod_dev *)&fake,
                                                  &fence, 7u, &quiet, where), 0);
      check_int("segments: no detail sink, no detail line", (int)fake.nvlines, 0);
   }

   /* 7c. 两段等满之后到点：不回超时，接着等到点回 0；第 1、2 段各写一行"还在等"
    *     （当前值是那一刻重读的栅栏值，栅栏每段走一步），到点写一行"到点"（等满
    *     两段，当前值是等的点）。 */
   fake_reset();
   lost_reset();
   fake.fence_page = 3;
   fake.wait_timeouts = 2u;
   fake.wait_bump = 1u;
   check_int("segments: two segments then reached",
             pan_wddm_kmod_video_core_cpu_wait((struct pan_kmod_dev *)&fake, &fence,
                                               7u, &fake_log, where), 0);
   check_wait_segments("segments: two segments", 3u);
   check_int("segments: two segments, three key lines", (int)fake.nlines, 3);
   check_wait_line("segments: two segments, line after segment 1", 0u,
                   "video: CPU wait still pending (object=fence field=video "
                   "processing surface handle=0x30 value=7 current=4 segment=1 "
                   "waited_ms=");
   check_wait_line("segments: two segments, line after segment 2", 1u,
                   "video: CPU wait still pending (object=fence field=video "
                   "processing surface handle=0x30 value=7 current=5 segment=2 "
                   "waited_ms=");
   check_wait_line("segments: two segments, reached line", 2u,
                   "video: CPU wait reached (object=fence field=video processing "
                   "surface handle=0x30 value=7 current=7 segments=2 waited_ms=");
   check_int("segments: two segments, one detail line", (int)fake.nvlines, 1);
   check_int("segments: two segments, nothing reported lost", (int)lost.calls, 0);

   /* 7d. 40 段等满之后到点：关键行只在第 1、2、4、8、16、32 段写（6 行），再加
    *     到点一行；其余 34 段不写。 */
   fake_reset();
   lost_reset();
   fake.fence_page = 100;
   fake.wait_timeouts = 40u;
   fake.wait_bump = 1u;
   check_int("segments: forty segments then reached",
             pan_wddm_kmod_video_core_cpu_wait((struct pan_kmod_dev *)&fake, &fence,
                                               1000u, &fake_log, where), 0);
   check_wait_segments("segments: forty segments", 41u);
   check_int("segments: forty segments, seven key lines", (int)fake.nlines, 7);
   {
      static const unsigned logged[6] = { 1u, 2u, 4u, 8u, 16u, 32u };

      for (unsigned i = 0u; i < 6u; i++) {
         char name[96];

         snprintf(want, sizeof want,
                  "video: CPU wait still pending (object=fence field=video "
                  "processing surface handle=0x30 value=1000 current=%u "
                  "segment=%u waited_ms=", 100u + logged[i], logged[i]);
         snprintf(name, sizeof name, "segments: forty segments, line %u (segment %u)",
                  i + 1u, logged[i]);
         check_wait_line(name, i, want);
      }
   }
   check_wait_line("segments: forty segments, reached line", 6u,
                   "video: CPU wait reached (object=fence field=video processing "
                   "surface handle=0x30 value=1000 current=1000 segments=40 "
                   "waited_ms=");

   /* 7e. 三段等满之后设备丢失：回 -ENODEV、上报一次；"还在等"只有第 1、2 段，
    *     没有"到点"一行。 */
   fake_reset();
   lost_reset();
   fake.fence_page = 3;
   fake.wait_timeouts = 3u;
   fake.wait_bump = 1u;
   fake.wait_fence_ret = -ENODEV;
   check_int("segments: three segments then device removed",
             pan_wddm_kmod_video_core_cpu_wait((struct pan_kmod_dev *)&fake, &fence,
                                               7u, &fake_log, where), -ENODEV);
   check_wait_segments("segments: device removed", 4u);
   check_lost("segments: device removed, reported", 1, where, 0);
   check_int("segments: device removed, two key lines", (int)fake.nlines, 2);
   check_wait_line("segments: device removed, last line is segment 2", 1u,
                   "video: CPU wait still pending (object=fence field=video "
                   "processing surface handle=0x30 value=7 current=5 segment=2 "
                   "waited_ms=");
}

int
main(void)
{
   /* 结构布局：前端的 VideoNodeCtx（VideoCore.h，对本结构有 static_assert）按同一份字段序读写本层的
    * 上下文，两处任一字段挪位都要在这里看出来。 */
   check_bool("ctx: dev at offset 0",
              offsetof(struct pan_wddm_kmod_video_core_ctx, dev) == 0, true);
   check_bool("ctx: cmdbuf at offset 16",
              offsetof(struct pan_wddm_kmod_video_core_ctx, cmdbuf) == 16, true);
   check_bool("ctx: fence follows the cmdbuf",
              offsetof(struct pan_wddm_kmod_video_core_ctx, fence) ==
                 offsetof(struct pan_wddm_kmod_video_core_ctx, cmdbuf) +
                    sizeof(struct pan_wddm_kmod_video_cmdbuf), true);
   check_bool("ctx: fence_value follows the fence",
              offsetof(struct pan_wddm_kmod_video_core_ctx, fence_value) ==
                 offsetof(struct pan_wddm_kmod_video_core_ctx, fence) +
                    sizeof(struct pan_wddm_fence), true);
   /* 回调表：前端（VideoCore.cpp）按位置写 pan_wddm_kmod_video_core_log 的初始化，详细档排在
    * 两个对象之后。 */
   check_bool("log: verbose follows lost_ctx",
              offsetof(struct pan_wddm_kmod_video_core_log, verbose) ==
                 5u * sizeof(void *), true);
   check_bool("log: six pointers",
              sizeof(struct pan_wddm_kmod_video_core_log) == 6u * sizeof(void *),
              true);

   case_ctx_create();
   case_map32();
   case_chain_fence();
   case_submit();
   case_fence_base();
   case_cpu_wait();
   case_cpu_wait_segments();

   printf("pan_wddm_kmod_video_core_test: %u check(s) failed\n", fails);
   printf("RESULT %s\n", fails ? "FAIL" : "PASS");
   return fails ? 1 : 0;
}
