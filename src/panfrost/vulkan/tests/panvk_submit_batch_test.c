/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 一次提交的流怎样切成提交包的主机单测。
 *
 * 只测纯计算：每条流的"此后分包"标记、流数与每包上限。流数取提交路径上真实的
 * 几种组合——一个主命令缓冲三个子队列各一条（EndCommandBuffer 的 finish_cs），
 * 有事件且非 ONE_TIME_SUBMIT 时每条子队列再一条 utrace 克隆流，请求资源的子队列
 * 一条资源初始化的流（panvk_queue_submit_init_req_resource）；有段时每段再一条
 * 到三条流（一个段最多三个子队列）。
 *
 * 电脑上没有 Mali，切段与真实的提交要上开发板才执行；这里只核对分包的位置。
 *
 * 命令缓冲之间按累计段长分包的几项另用驱动的拆分计划（panvk_dispatch_split.h）
 * 算出命令缓冲结束时的累计，输入取开发板实测的派发耗时。
 */
// 文档：VK-DEV-SYNC-SUBM

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "genxml/cs_builder.h"

#include "csf/panvk_cmd_query_ts.h"
#include "csf/panvk_queue.h"
#include "panvk_dispatch_split.h"
#include "panvk_mempool.h"
#include "panvk_offline.h"
#include "panvk_submit_batch.h"

#include "panvk_cs_eval.h"
#include "util/perf/u_trace.h"

#ifndef PAN_WDDM
#include "vk_drm_syncobj.h"
#endif

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                            \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

#define MAX_TEST_STREAMS 64

/* 一次提交的流，按放置顺序；cut_after[i] 是第 i 条流之后的标记 */
struct test_layout {
   bool cut_after[MAX_TEST_STREAMS];
   unsigned count;
};

static void
place(struct test_layout *layout, bool cut_after)
{
   CHECK(layout->count < MAX_TEST_STREAMS, "too many streams");
   if (layout->count >= MAX_TEST_STREAMS)
      return;

   layout->cut_after[layout->count++] = cut_after;
}

/* 按被测函数分包，返回包数，每包的条数写进 sizes */
static unsigned
packets_of(const struct test_layout *layout, unsigned *sizes)
{
   unsigned packets = 0;
   uint32_t off = 0;

   while (off < layout->count) {
      uint32_t len = panvk_submit_packet_streams(
         layout->cut_after, layout->count, off, PANVK_SUBMIT_MAX_STREAMS);

      CHECK(len > 0 && len <= PANVK_SUBMIT_MAX_STREAMS, "off %u len %u", off,
            len);
      sizes[packets++] = len;
      off += len;
   }

   return packets;
}
/* 对照实现：每 8 条一包，不看标记 */
static unsigned
legacy_packets(unsigned stream_count, unsigned *sizes)
{
   unsigned packets = 0;

   for (unsigned off = 0; off < stream_count;
        off += PANVK_SUBMIT_MAX_STREAMS) {
      const unsigned left = stream_count - off;

      sizes[packets++] = left < PANVK_SUBMIT_MAX_STREAMS ? left
                                                         : PANVK_SUBMIT_MAX_STREAMS;
   }

   return packets;
}

static void
check_packets(const char *name, const struct test_layout *layout,
              const unsigned *want, unsigned want_count)
{
   unsigned got[MAX_TEST_STREAMS];
   const unsigned got_count = packets_of(layout, got);
   unsigned total = 0;

   CHECK(got_count == want_count, "%s: %u packets, want %u", name, got_count,
         want_count);

   const unsigned n = got_count < want_count ? got_count : want_count;
   for (unsigned i = 0; i < n; i++)
      CHECK(got[i] == want[i], "%s: packet %u has %u streams, want %u", name, i,
            got[i], want[i]);

   for (unsigned i = 0; i < got_count; i++)
      total += got[i];

   CHECK(total == layout->count, "%s: packets cover %u of %u streams", name,
         total, layout->count);
}
/* 没有段：1、3、6、8、9、17 条流的分包与逐包期望相同。6 条是一个主命令缓冲
 * 三个子队列各一条流加三条 utrace 克隆流，8 条恰好一包 */
static void
test_no_segments(void)
{
   static const unsigned counts[] = {1, 3, 6, 8, 9, 17};

   for (unsigned c = 0; c < sizeof(counts) / sizeof(counts[0]); c++) {
      struct test_layout layout = {0};
      unsigned want[MAX_TEST_STREAMS];

      for (unsigned i = 0; i < counts[c]; i++)
         place(&layout, false);

      const unsigned want_count = legacy_packets(counts[c], want);

      check_packets("no segments", &layout, want, want_count);
   }

   printf("no segments: packets identical to the fixed stride of %u\n",
          PANVK_SUBMIT_MAX_STREAMS);
}

/* 一个命令缓冲三段（每段一条流）加根块三条流，前面一条请求资源的流。资源流与
 * 第一段同包：它只做初始化，段标记只在段末 */
static void
test_one_cmdbuf_segments(void)
{
   struct test_layout layout = {0};

   place(&layout, false); /* 资源请求流 */
   place(&layout, true);  /* 第 0 段 */
   place(&layout, true);  /* 第 1 段 */
   place(&layout, true);  /* 第 2 段 */
   place(&layout, false); /* 根块，顶点/分块 */
   place(&layout, false); /* 根块，片元 */
   place(&layout, true);  /* 根块，计算；带段的命令缓冲的最后一条流 */

   static const unsigned want[] = {2, 1, 1, 3};

   check_packets("one cmdbuf with 3 segments", &layout, want,
                 sizeof(want) / sizeof(want[0]));
   printf("one cmdbuf with 3 segments: 7 streams in 4 packets\n");
}

/* 标记正好落在第 8 条流上：第一包仍是 8 条，不与第 9 条同包 */
static void
test_mark_on_eighth(void)
{
   struct test_layout layout = {0};

   for (unsigned i = 0; i < 17; i++)
      place(&layout, i == 7);

   static const unsigned want[] = {8, 8, 1};

   check_packets("mark on the 8th stream", &layout, want,
                 sizeof(want) / sizeof(want[0]));
   printf("mark on the 8th stream: the packet still holds 8 streams\n");
}

/* 两条命令缓冲，前一条没有段，后一条两段（每段一条流）加根块两条流：前一条的
 * 最后一条流不标，因此与后一条的第一段同包 */
static void
test_two_cmdbufs(void)
{
   struct test_layout layout = {0};

   place(&layout, false); /* 命令缓冲 A：三个子队列 */
   place(&layout, false);
   place(&layout, false);
   place(&layout, true);  /* 命令缓冲 B：第 0 段 */
   place(&layout, true);  /* 第 1 段 */
   place(&layout, false); /* 根块，顶点/分块 */
   place(&layout, true);  /* 根块，计算；B 的最后一条流 */

   static const unsigned want[] = {4, 1, 2};

   check_packets("two cmdbufs, the second one split", &layout, want,
                 sizeof(want) / sizeof(want[0]));
   printf("two cmdbufs, the second one split: 7 streams in 3 packets\n");
}

/* 每条流之后都标：每包一条流 */
static void
test_mark_every_stream(void)
{
   struct test_layout layout = {0};

   for (unsigned i = 0; i < 10; i++)
      place(&layout, true);

   static const unsigned want[] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1};

   check_packets("mark after every stream", &layout, want,
                 sizeof(want) / sizeof(want[0]));
   printf("mark after every stream: one stream per packet\n");
}

/* 最后一条流之后标：9 条流为 8 + 1 */
static void
test_mark_on_last(void)
{
   struct test_layout layout = {0};

   for (unsigned i = 0; i < 9; i++)
      place(&layout, i == 8);

   static const unsigned want[] = {8, 1};

   check_packets("mark on the last stream", &layout, want,
                 sizeof(want) / sizeof(want[0]));
   printf("mark on the last stream: 9 streams in 2 packets\n");
}

/*
 * 命令缓冲之间按累计段长分包。
 *
 * 一个命令缓冲在模型里是：若干段（每段一条流，估时 seg_ns）、根块的若干条流，以及
 * 结束时的累计 carry_ns（记在根块最后一条流上，算作它的 GPU 时间）。放置的次序与
 * panvk_queue_submit_init_cmdbufs 相同：段先放、每段之后标；根块随后；带段的命令
 * 缓冲最后一条流之后标；按累计分包时，在放下一个命令缓冲之前给上一条流标。
 */
struct test_cmdbuf {
   unsigned segments;
   uint64_t seg_ns;
   unsigned root_streams;
   uint64_t carry_ns;
};

struct test_timed_layout {
   struct test_layout layout;
   uint64_t ns[MAX_TEST_STREAMS];
};

static void
place_cmdbufs(struct test_timed_layout *t, const struct test_cmdbuf *cmdbufs,
              unsigned count, uint64_t target_ns, bool by_carry)
{
   uint64_t running = 0;

   for (unsigned c = 0; c < count; c++) {
      const struct test_cmdbuf *cb = &cmdbufs[c];
      const bool has_segments = cb->segments != 0;
      bool cut_before = false;

      if (by_carry) {
         cut_before = panvk_submit_cut_before_cmdbuf(running, cb->carry_ns,
                                                     has_segments, target_ns);
         if (cut_before && t->layout.count > 0)
            t->layout.cut_after[t->layout.count - 1] = true;
      }

      for (unsigned s = 0; s < cb->segments; s++) {
         t->ns[t->layout.count] = cb->seg_ns;
         place(&t->layout, true);
      }

      for (unsigned r = 0; r < cb->root_streams; r++) {
         const bool last = r + 1 == cb->root_streams;

         t->ns[t->layout.count] = last ? cb->carry_ns : 0;
         place(&t->layout, last && has_segments);
      }

      if (by_carry)
         running = panvk_submit_running_after_cmdbuf(running, cut_before,
                                                     cb->carry_ns, has_segments);
   }
}

/* 各包 GPU 时间的最大值，包数写进 packets */
static uint64_t
max_packet_ns(const struct test_timed_layout *t, unsigned *packets)
{
   uint64_t max_ns = 0;
   uint32_t off = 0;

   *packets = 0;
   while (off < t->layout.count) {
      const uint32_t len = panvk_submit_packet_streams(
         t->layout.cut_after, t->layout.count, off, PANVK_SUBMIT_MAX_STREAMS);
      uint64_t sum = 0;

      for (uint32_t i = off; i < off + len; i++)
         sum += t->ns[i];
      if (sum > max_ns)
         max_ns = sum;
      off += len;
      (*packets)++;
   }

   return max_ns;
}

/*
 * 真实输入：开发板实测的 vision_transformer 注意力投影 bin=b83cbf40a623e119，
 * 7680 次调用每次 92.218 ms（出处同 panvk_dispatch_split_test.c 的 vit_layer）。
 * 一个命令缓冲录 5 次这样的派发：按驱动的计划逐次累计，5 次合计 461 ms，没有一次
 * 超过 500 ms 的目标段长，命令缓冲内不切段。一次提交带 4 个这样的命令缓冲（每个
 */
static uint64_t
vit_cmdbuf_carry(const struct panvk_split_config *cfg, unsigned *cuts)
{
   const uint64_t ps = panvk_split_ps_per_inv(92218000ull, 7680);
   const struct panvk_split_dispatch d = {
      .num_wg = {480, 1, 1},
      .local_size = 16,
      .indirect = false,
   };
   uint64_t carry = 0;

   *cuts = 0;
   for (unsigned i = 0; i < 5; i++) {
      const struct panvk_split_plan plan = panvk_split_make_plan(
         &d, 256, ps, PANVK_SPLIT_RATE_EXACT, carry, cfg);

      *cuts += plan.cut_before;
      carry = plan.carry_ns;
   }

   return carry;
}

static void
test_carry_across_cmdbufs(void)
{
   struct panvk_split_env env = {0};
   struct panvk_split_config cfg;
   char line[512];

   panvk_split_config_init(&cfg, &env, line, sizeof(line));

   const uint64_t target_ns = (uint64_t)cfg.target_ms * 1000000ull;
   unsigned cuts;
   const uint64_t carry = vit_cmdbuf_carry(&cfg, &cuts);

   CHECK(cuts == 0 && carry > 450000000ull && carry <= target_ns,
         "vit cmdbuf: %u cuts, carry %" PRIu64 " ns", cuts, carry);

   const struct test_cmdbuf four[4] = {
      {0, 0, 1, carry}, {0, 0, 1, carry}, {0, 0, 1, carry}, {0, 0, 1, carry},
   };
   struct test_timed_layout legacy = {0};
   struct test_timed_layout fixed = {0};
   unsigned legacy_packets_n, fixed_packets_n;

   place_cmdbufs(&legacy, four, 4, target_ns, false);
   place_cmdbufs(&fixed, four, 4, target_ns, true);

   const uint64_t legacy_max = max_packet_ns(&legacy, &legacy_packets_n);
   const uint64_t fixed_max = max_packet_ns(&fixed, &fixed_packets_n);

   /* 只按段标记分包时四个命令缓冲同包：这是要修的情形 */
   CHECK(legacy_packets_n == 1 && legacy_max > 3 * target_ns,
         "without carry: %u packets, longest %" PRIu64 " ns", legacy_packets_n,
         legacy_max);
   CHECK(fixed_packets_n == 4 && fixed_max <= target_ns,
         "4 x vit cmdbufs: %u packets, longest %" PRIu64 " ns, want 4 packets "
         "each <= %" PRIu64,
         fixed_packets_n, fixed_max, target_ns);

   printf("carry across cmdbufs: 4 x %" PRIu64 " ns in one submit -> %u packets "
          "(longest %" PRIu64 " ns; %u packet of %" PRIu64 " ns without it)\n",
          carry, fixed_packets_n, fixed_max, legacy_packets_n, legacy_max);
}

/* 累计之和不超过目标的命令缓冲照旧同包；图形命令缓冲（累计 0）不引起分包 */
static void
test_carry_small_and_graphics(void)
{
   const uint64_t target_ns = 500000000ull;
   /* 生成阶段一个词元的矩阵向量乘，开发板每次 2.40 ms，一个命令缓冲 140 次 */
   const uint64_t gen_ns = 140ull * 2400000ull;
   const struct test_cmdbuf mix[4] = {
      {0, 0, 3, 0},      /* 图形：三个子队列，没有计算派发 */
      {0, 0, 1, gen_ns}, /* 336 ms */
      {0, 0, 3, 0},      /* 图形 */
      {0, 0, 1, 100000000ull},
   };
   struct test_timed_layout t = {0};
   unsigned packets;

   place_cmdbufs(&t, mix, 4, target_ns, true);

   const uint64_t max_ns = max_packet_ns(&t, &packets);

   CHECK(packets == 1 && max_ns == gen_ns + 100000000ull,
         "graphics + 336 ms + 100 ms: %u packets, longest %" PRIu64, packets,
         max_ns);

   /* 恰好等于目标不分包，多 1 ns 分包 */
   CHECK(!panvk_submit_cut_before_cmdbuf(target_ns - 1, 1, false, target_ns),
         "sum equal to the target must not cut");
   CHECK(panvk_submit_cut_before_cmdbuf(target_ns - 1, 2, false, target_ns),
         "sum over the target must cut");
   CHECK(!panvk_submit_cut_before_cmdbuf(0, UINT64_MAX, true, target_ns),
         "an empty packet never cuts");
   CHECK(panvk_submit_cut_before_cmdbuf(UINT64_MAX, UINT64_MAX, false,
                                        target_ns),
         "saturating sum must cut");

   printf("carry small and graphics: 8 streams stay in 1 packet\n");
}

/*
 * 最后一个派发没有实测值的命令缓冲：驱动把它的累计记满（等于目标段长），下一个有
 * 累计的命令缓冲另起一包。下一个命令缓冲带段时，本次已有累计也先分包；带段的命令
 * 缓冲之后从 0 起累计。
 */
static void
test_carry_unmeasured_and_segments(void)
{
   const uint64_t target_ns = 500000000ull;
   const struct test_cmdbuf seq[4] = {
      {0, 0, 1, target_ns},         /* 结尾是没有实测值的派发 */
      {0, 0, 1, 1300000ull},        /* 开发板 LayerNorm 1.3 ms */
      {2, 450000000ull, 1, 20000000ull}, /* 两段加根块 */
      {0, 0, 1, 400000000ull},
   };
   struct test_timed_layout t = {0};
   unsigned packets;

   place_cmdbufs(&t, seq, 4, target_ns, true);

   const uint64_t max_ns = max_packet_ns(&t, &packets);

   /* 包：[记满] [1.3 ms] [第 0 段] [第 1 段] [根块 20 ms] [400 ms] */
   static const unsigned want[] = {1, 1, 1, 1, 1, 1};

   check_packets("unmeasured then segments", &t.layout, want,
                 sizeof(want) / sizeof(want[0]));
   CHECK(max_ns <= target_ns, "longest packet %" PRIu64, max_ns);
   printf("carry unmeasured and segments: %u packets, longest %" PRIu64
          " ns\n",
          packets, max_ns);
}

/* 纯计算单流闭环：build_tlas_8x8 的序列里 VT/FRAG 一直空着，提交路径只为 COMPUTE
 * 放一条流，切成一个包；图形帧仍是 VT/FRAG/COMPUTE 三条流同包。 */
static void
test_single_compute_vs_graphics_streams(void)
{
   struct test_layout pure = {0};

   place(&pure, false); /* 唯一的 COMPUTE 流 */
   static const unsigned one[] = {1};
   check_packets("single compute stream", &pure, one, 1);
   CHECK(pure.count == 1,
         "single compute: %u streams, want 1 (VT/FRAG must stay empty)",
         pure.count);

   /* 图形帧三条流，最末一条带段时仍同包（没有段时第三条不切）。 */
   struct test_layout gfx = {0};

   place(&gfx, false); /* VT */
   place(&gfx, false); /* FRAG */
   place(&gfx, false); /* COMPUTE */
   static const unsigned three[] = {3};
   check_packets("graphics 3 streams", &gfx, three, 1);
   CHECK(gfx.count == 3, "graphics frame: %u streams, want 3", gfx.count);

   printf("single compute: 1 stream in 1 packet; graphics: 3 streams in 1 "
          "packet\n");
}

/* Real queue progress ledger + prelude: a pure-compute cmdbuf leaves VT/FRAG
 * progress regs behind; the queue ledger records the deficit and emits a real
 * ADD_IMM64 prelude stream, evaluated to check the three progress regs. */
static void
test_progress_prelude_real(void)
{
   enum { CODE_WORDS = 256 };
   uint64_t code[CODE_WORDS];
   memset(code, 0, sizeof(code));

   struct cs_builder b;
   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
      .ls_sb_slot = SB_ID(LS),
   };
   const struct cs_buffer buffer = {
      .cpu = code,
      .gpu = 0x200000,
      .capacity = CODE_WORDS,
   };
   cs_builder_init(&b, &conf, buffer);

   struct panvk_queue_progress p;
   panvk_queue_progress_init(&p);

   uint64_t adds[PANVK_SUBQUEUE_COUNT] = {0, 0, 1};
   uint64_t emitted[PANVK_SUBQUEUE_COUNT][PANVK_SUBQUEUE_COUNT] = {{0}};
   emitted[PANVK_SUBQUEUE_COMPUTE][PANVK_SUBQUEUE_COMPUTE] = 1;
   panvk_queue_progress_account(&p, adds, emitted);

   CHECK(p.deficit[PANVK_SUBQUEUE_VERTEX_TILER][PANVK_SUBQUEUE_COMPUTE] == 1,
         "queue LEDGER must owe VT COMPUTE+1");
   CHECK(p.deficit[PANVK_SUBQUEUE_FRAGMENT][PANVK_SUBQUEUE_COMPUTE] == 1,
         "queue ledger must owe FRAG COMPUTE+1");
   CHECK(p.deficit[PANVK_SUBQUEUE_COMPUTE][PANVK_SUBQUEUE_COMPUTE] == 0,
         "COMPUTE already emitted its step");

   /* Add extra per-source deficits to exercise every register in the prelude. */
   p.deficit[PANVK_SUBQUEUE_VERTEX_TILER][PANVK_SUBQUEUE_VERTEX_TILER] = 2;
   p.deficit[PANVK_SUBQUEUE_VERTEX_TILER][PANVK_SUBQUEUE_FRAGMENT] = 3;

   uint64_t delta[PANVK_SUBQUEUE_COUNT];
   CHECK(panvk_queue_progress_take_prelude(&p, PANVK_SUBQUEUE_VERTEX_TILER,
                                           delta),
         "VT prelude must be produced");
   CHECK(delta[PANVK_SUBQUEUE_VERTEX_TILER] == 2 &&
            delta[PANVK_SUBQUEUE_FRAGMENT] == 3 &&
            delta[PANVK_SUBQUEUE_COMPUTE] == 1,
         "prelude delta mismatch: %" PRIu64 ", %" PRIu64 ", %" PRIu64,
         delta[0], delta[1], delta[2]);
   CHECK(p.deficit[PANVK_SUBQUEUE_VERTEX_TILER][PANVK_SUBQUEUE_VERTEX_TILER] ==
            0 &&
            p.deficit[PANVK_SUBQUEUE_VERTEX_TILER][PANVK_SUBQUEUE_FRAGMENT] ==
               0 &&
            p.deficit[PANVK_SUBQUEUE_VERTEX_TILER][PANVK_SUBQUEUE_COMPUTE] == 0,
         "taking a prelude must clear the whole row");
   CHECK(!panvk_queue_progress_take_prelude(&p, PANVK_SUBQUEUE_VERTEX_TILER,
                                            delta),
         "second take without new work must be empty");

   const uint64_t prelude_delta[PANVK_SUBQUEUE_COUNT] = {2, 3, 1};
   panvk_emit_progress_prelude(&b, prelude_delta);
   cs_end(&b);

   struct panvk_cs_eval eval;
   panvk_cs_eval_init(&eval);
   CHECK(panvk_cs_eval_run(&eval, code, b.root_chunk.size),
         "prelude stream failed: %s", eval.error ? eval.error : "unknown");
   const uint32_t vt_reg = PANVK_CS_REG_PROGRESS_SEQNO_START;
   const uint32_t frag_reg =
      PANVK_CS_REG_PROGRESS_SEQNO_START + PANVK_SUBQUEUE_FRAGMENT * 2;
   const uint32_t comp_reg =
      PANVK_CS_REG_PROGRESS_SEQNO_START + PANVK_SUBQUEUE_COMPUTE * 2;
   CHECK(eval.regs[vt_reg] == 2 && eval.regs[frag_reg] == 3 &&
            eval.regs[comp_reg] == 1,
         "prelude regs mismatch: VT %u, FRAG %u, COMPUTE %u",
         eval.regs[vt_reg], eval.regs[frag_reg], eval.regs[comp_reg]);
   CHECK(!panvk_progress_wait_passed(1, eval.regs[comp_reg], 0) &&
            panvk_progress_wait_passed(2, eval.regs[comp_reg], 0),
         "prelude-adjusted wait predicate mismatch");

   cs_builder_fini(&b);
}

/* ------------------------------------------------------------------------- */
/* Real production submit preparation: call panvk_queue_submit_init_cmdbufs
 * through the test entry with a real offline device + fake mempool, and check
 * prelude placement, actual stream counts, independent per-submit prelude
 * memory, duplicate / SIMULTANEOUS_USE submissions and error propagation. */

#include "csf/panvk_queue.h"
#include "panvk_offline.h"

#define SB_BO_MAX 16u
#define SB_BO_SIZE 65536u

static struct panvk_offline sb_offline;
static struct pan_kmod_vm sb_vm;
static struct pan_kmod_bo sb_extra_bos[SB_BO_MAX];
static uint8_t sb_extra_bytes[SB_BO_MAX][SB_BO_SIZE];
static unsigned sb_extra_used;
static uint64_t sb_next_va = 0x30000000ull;
static bool sb_fail_bo_alloc;

static struct pan_kmod_bo *
sb_bo_alloc(struct pan_kmod_dev *dev, struct pan_kmod_vm *exclusive_vm,
            uint64_t size, uint32_t flags, struct pan_kmod_alloc_failure *why)
{
   (void)exclusive_vm;
   (void)why;
   if (sb_fail_bo_alloc || size > SB_BO_SIZE || sb_extra_used >= SB_BO_MAX)
      return NULL;

   const unsigned i = sb_extra_used++;
   struct pan_kmod_bo *bo = &sb_extra_bos[i];

   memset(bo, 0, sizeof(*bo));
   bo->refcnt = 1000;
   bo->size = size;
   bo->handle = 0x400u + i;
   bo->flags = flags;
   bo->dev = dev;
   bo->user_priv = sb_extra_bytes[i];
   memset(sb_extra_bytes[i], 0, sizeof(sb_extra_bytes[i]));
   return bo;
}

static void
sb_bo_free(struct pan_kmod_bo *bo)
{
   (void)bo;
}

static void *
sb_bo_mmap(struct pan_kmod_bo *bo, off_t bo_offset, size_t size, int prot,
           int flags, void *host_addr)
{
   (void)prot;
   (void)flags;
   (void)host_addr;
   if (bo->user_priv == NULL || (uint64_t)bo_offset + size > bo->size)
      return MAP_FAILED;
   return (uint8_t *)bo->user_priv + bo_offset;
}

static int
sb_flush_bo_map_syncs(struct pan_kmod_dev *dev)
{
   (void)dev;
   return 0;
}

static int
sb_vm_bind(struct pan_kmod_vm *vm, enum pan_kmod_vm_op_mode mode,
           struct pan_kmod_vm_op *ops, uint32_t op_count)
{
   (void)vm;
   (void)mode;
   for (uint32_t i = 0; i < op_count; i++) {
      if (ops[i].type == PAN_KMOD_VM_OP_TYPE_MAP &&
          ops[i].va.start == PAN_KMOD_VM_MAP_AUTO_VA) {
         ops[i].va.start = sb_next_va;
         sb_next_va += ops[i].va.size;
      }
   }
   return 0;
}

static const struct pan_kmod_ops sb_kmod_ops = {
   .bo_alloc = sb_bo_alloc,
   .bo_free = sb_bo_free,
   .bo_mmap = sb_bo_mmap,
   .flush_bo_map_syncs = sb_flush_bo_map_syncs,
   .vm_bind = sb_vm_bind,
};

static struct pan_kmod_bo sb_bo_rw;
static struct panvk_priv_bo sb_priv_rw;
static uint8_t sb_rw_bytes[SB_BO_SIZE];
static struct panvk_bo_pool sb_pool_rw;

static void
sb_env_init(void)
{
   char err[256];

   if (!panvk_per_arch(offline_init)(&sb_offline,
                                     PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      CHECK(false, "offline_init failed: %s", err);
      return;
   }

   memset(&sb_vm, 0, sizeof(sb_vm));
   sb_vm.dev = &sb_offline.kmod_dev;
   sb_vm.flags = PAN_KMOD_VM_FLAG_AUTO_VA;
   sb_vm.pgsize_bitmap = PAN_PGSIZE_4K;

   memset(sb_extra_bos, 0, sizeof(sb_extra_bos));
   sb_extra_used = 0;
   sb_next_va = 0x30000000ull;
   sb_fail_bo_alloc = false;

   sb_offline.kmod_dev.props.supported_bo_flags =
      PAN_KMOD_BO_FLAG_WB_MMAP | PAN_KMOD_BO_FLAG_GPU_UNCACHED;
   sb_offline.kmod_dev.ops = &sb_kmod_ops;
   simple_mtx_init(&sb_offline.kmod_dev.handle_to_bo.lock, mtx_plain);
   util_sparse_array_init(&sb_offline.kmod_dev.handle_to_bo.array,
                          sizeof(struct pan_kmod_bo *), 512);
   simple_mtx_init(&sb_offline.kmod_dev.pending_bo_syncs.lock, mtx_plain);
   util_dynarray_init(&sb_offline.kmod_dev.pending_bo_syncs.array, NULL);
   sb_offline.dev.kmod.dev = &sb_offline.kmod_dev;
   sb_offline.dev.kmod.vm = &sb_vm;
#ifdef PAN_WDDM
   /* 真设备在 panvk_vX_device.c 里初始化私有 BO 的延迟释放表；这里的设备是手搭
    * 的，补上，否则建 BO 前顺手回收（panvk_priv_bo_retire_flush）会遍历全零的
    * 链表头。 */
   panvk_retire_init(&sb_offline.dev.retire);
#endif

   /* Failure injection must not enter the first-failure VA/logging path,
    * which expects the full device VA heap to be initialized. */
   for (unsigned i = 0; i < PANVK_ALLOC_FAIL_KIND_COUNT; i++)
      p_atomic_set(&sb_offline.dev.alloc_diag.count[i], 1);

   memset(&sb_bo_rw, 0, sizeof(sb_bo_rw));
   sb_bo_rw.refcnt = 1000;
   sb_bo_rw.size = SB_BO_SIZE;
   sb_bo_rw.flags = PAN_KMOD_BO_FLAG_WB_MMAP;
   sb_bo_rw.dev = &sb_offline.kmod_dev;
   sb_bo_rw.user_priv = sb_rw_bytes;
   memset(sb_rw_bytes, 0, sizeof(sb_rw_bytes));

   memset(&sb_priv_rw, 0, sizeof(sb_priv_rw));
   sb_priv_rw.refcnt = 1000;
   sb_priv_rw.dev = &sb_offline.dev;
   sb_priv_rw.bo = &sb_bo_rw;
   sb_priv_rw.addr.host = sb_rw_bytes;
   sb_priv_rw.addr.dev = 0x10000000ull;
   list_inithead(&sb_priv_rw.node);

   panvk_bo_pool_init(&sb_pool_rw);
   list_addtail(&sb_priv_rw.node, &sb_pool_rw.free_bos);

   const struct panvk_pool_properties rw_props = {
      .create_flags = PAN_KMOD_BO_FLAG_WB_MMAP,
      .slab_size = SB_BO_SIZE,
      .label = "test submit rw memory",
      .owns_bos = false,
      .needs_locking = true,
      .prealloc = false,
   };
   panvk_pool_init(&sb_offline.dev.mempools.rw, &sb_offline.dev, &sb_pool_rw,
                   NULL, &rw_props);
}

#define SB_CODE_WORDS 1024u

struct sb_cmd {
   struct panvk_cmd_buffer *c;
   uint64_t code[PANVK_SUBQUEUE_COUNT][SB_CODE_WORDS];
};

static struct sb_cmd *
sb_cmd_create(bool gfx)
{
   struct sb_cmd *f = calloc(1, sizeof(*f));

   f->c = calloc(1, sizeof(*f->c));
   f->c->vk.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   f->c->vk.base.type = VK_OBJECT_TYPE_COMMAND_BUFFER;
   f->c->vk.base.device = &sb_offline.dev.vk;
   f->c->state.has_gfx_work = gfx;

   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
      .ls_sb_slot = SB_ID(LS),
   };
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      const struct cs_buffer buffer = {
         .cpu = f->code[i],
         .gpu = 0x100000 + i * 0x10000,
         .capacity = SB_CODE_WORDS,
      };
      cs_builder_init(&f->c->state.cs[i].builder, &conf, buffer);
      u_trace_init(&f->c->utrace.uts[i], &sb_offline.dev.utrace.utctx);
   }

   struct cs_builder *cb = &f->c->state.cs[PANVK_SUBQUEUE_COMPUTE].builder;
   cs_move64_to(cb, cs_scratch_reg64(cb, 0), 0x1122334455667788ull);
   cs_end(cb);
   if (gfx) {
      struct cs_builder *vb =
         &f->c->state.cs[PANVK_SUBQUEUE_VERTEX_TILER].builder;
      struct cs_builder *fb = &f->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder;
      cs_move64_to(vb, cs_scratch_reg64(vb, 0), 0x2233445566778899ull);
      cs_move64_to(fb, cs_scratch_reg64(fb, 0), 0x33445566778899aaull);
      cs_end(vb);
      cs_end(fb);
   }

   return f;
}

static void
sb_cmd_destroy(struct sb_cmd *f)
{
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      u_trace_fini(&f->c->utrace.uts[i]);
      cs_builder_fini(&f->c->state.cs[i].builder);
   }
   free(f->c);
   free(f);
}

#ifndef PAN_WDDM
/* 非 WDDM 单测的 prelude 同步对象替身：只需要让 vk_sync_as_drm_syncobj 认得
 * 类型并给 signal-only qsubmit 提供 handle；实际信号不会被发出。 */
static struct vk_drm_syncobj sb_prelude_syncobjs[PANVK_SUBQUEUE_COUNT];
static const struct vk_sync_type sb_prelude_drm_sync_type = {
   .finish = vk_drm_syncobj_finish,
};
#endif

static struct panvk_gpu_queue *
sb_queue_create(void)
{
   struct panvk_gpu_queue *q = calloc(1, sizeof(*q));

   q->vk.base.device = &sb_offline.dev.vk;
   q->vk.base.type = VK_OBJECT_TYPE_QUEUE;
   panvk_queue_progress_init(&q->progress);
   list_inithead(&q->prelude.retired);
#ifndef PAN_WDDM
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      sb_prelude_syncobjs[i] = (struct vk_drm_syncobj){
         .base = {
            .type = &sb_prelude_drm_sync_type,
            .flags = VK_SYNC_IS_TIMELINE,
         },
         .syncobj = 0x500u + i,
      };
      q->prelude.syncs[i] = &sb_prelude_syncobjs[i].base;
   }
#endif
   return q;
}

static VkResult
sb_prepare(struct panvk_gpu_queue *q, struct sb_cmd **cmds, uint32_t count,
           struct panvk_queue_submit_test_result *out)
{
   struct vk_command_buffer *buffers[4];

   for (uint32_t i = 0; i < count; i++)
      buffers[i] = &cmds[i]->c->vk;
   struct vk_queue_submit submit = {
      .command_buffer_count = count,
      .command_buffers = buffers,
   };
   return panvk_per_arch(gpu_queue_submit_prepare_for_test)(&q->vk, &submit,
                                                            out);
}

static bool
sb_eval_prelude(const struct panvk_queue_submit_test_stream *stream,
                uint32_t expected_vt, uint32_t expected_frag,
                uint32_t expected_comp)
{
   struct panvk_cs_eval eval;
   panvk_cs_eval_init(&eval);
   const unsigned words = stream->stream_size / sizeof(uint64_t);
   uint64_t code[8];
   const unsigned n = MIN2(words, (unsigned)ARRAY_SIZE(code));
   memcpy(code, stream->head, n * sizeof(uint64_t));
   if (!panvk_cs_eval_run(&eval, code, n)) {
      CHECK(false, "prelude stream eval failed: %s",
            eval.error ? eval.error : "unknown");
      return false;
   }

   const uint32_t base = PANVK_CS_REG_PROGRESS_SEQNO_START;
   CHECK(eval.regs[base] == expected_vt &&
            eval.regs[base + PANVK_SUBQUEUE_FRAGMENT * 2] == expected_frag &&
            eval.regs[base + PANVK_SUBQUEUE_COMPUTE * 2] == expected_comp,
         "prelude progress regs got VT %u FRAG %u COMPUTE %u, want %u %u %u",
         eval.regs[base], eval.regs[base + PANVK_SUBQUEUE_FRAGMENT * 2],
         eval.regs[base + PANVK_SUBQUEUE_COMPUTE * 2], expected_vt,
         expected_frag, expected_comp);
   return true;
}

static uint32_t
sb_prelude_stream_mask(const struct panvk_queue_submit_test_result *out)
{
   uint32_t mask = 0;

   for (uint32_t i = 0; i < out->stream_count &&
                        i < ARRAY_SIZE(out->streams); i++) {
      if (out->streams[i].is_prelude)
         mask |= BITFIELD_BIT(out->streams[i].queue_index);
   }
   return mask;
}

/* 校验 prelude 所属子队列集合、signal-only qsubmit 的 queue_index 集合与
 * 等待完成条件一致。 */
static void
sb_check_prelude_signal_plan(const char *name,
                             const struct panvk_queue_submit_test_result *out,
                             uint32_t want_mask)
{
   CHECK(out->prelude_subqueue_mask == want_mask,
         "%s: prelude subqueue mask 0x%x, want 0x%x", name,
         out->prelude_subqueue_mask, want_mask);
   CHECK(sb_prelude_stream_mask(out) == out->prelude_subqueue_mask,
         "%s: prelude streams cover subqueues 0x%x, mask says 0x%x", name,
         sb_prelude_stream_mask(out), out->prelude_subqueue_mask);
#ifndef PAN_WDDM
   CHECK(out->prelude_signal_queue_mask == out->prelude_subqueue_mask,
         "%s: signal-only qsubmit queue_index set 0x%x != prelude subqueues 0x%x",
         name, out->prelude_signal_queue_mask, out->prelude_subqueue_mask);
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      if (want_mask & BITFIELD_BIT(i)) {
         CHECK(out->prelude_signal_values[i] > 0,
               "%s: subqueue %u prelude signal point must advance", name, i);
      }
   }
#else
   /* WDDM 没有 signal-only qsubmit：信号在 SubmitCommand 之后经上下文/组队列
    * 排进，覆盖本次提交全部子队列（见 pan_wddm_fence_signal_objects 的 join）。 */
   CHECK(out->prelude_signal_queue_mask == 0,
         "%s: WDDM must not emit signal-only prelude qsubmits", name);
#endif
}

/* 假时间线 sync：测试 pop/失败/设备丢失/销毁路径的退休与释放条件。 */
struct sb_fake_sync {
   struct vk_sync base;
   uint64_t value;
};

static struct sb_fake_sync sb_fake_syncs[PANVK_SUBQUEUE_COUNT];
static bool sb_fake_wait_uses_status;
static VkResult sb_fake_wait_status;
static unsigned sb_fake_wait_calls;
static unsigned sb_fake_get_calls;

static VkResult
sb_fake_sync_get_value(struct vk_device *dev, struct vk_sync *sync,
                       uint64_t *value)
{
   (void)dev;
   sb_fake_get_calls++;
   struct sb_fake_sync *s = container_of(sync, struct sb_fake_sync, base);
   *value = s->value;
   return VK_SUCCESS;
}

static VkResult
sb_fake_sync_wait(struct vk_device *dev, struct vk_sync *sync,
                  uint64_t wait_value, enum vk_sync_wait_flags wait_flags,
                  uint64_t abs_timeout_ns)
{
   (void)dev;
   (void)wait_flags;
   (void)abs_timeout_ns;
   sb_fake_wait_calls++;
   if (sb_fake_wait_uses_status)
      return sb_fake_wait_status;

   struct sb_fake_sync *s = container_of(sync, struct sb_fake_sync, base);
   return s->value >= wait_value ? VK_SUCCESS : VK_TIMEOUT;
}

static const struct vk_sync_type sb_fake_sync_type = {
   .size = sizeof(struct sb_fake_sync),
   .features = VK_SYNC_FEATURE_TIMELINE | VK_SYNC_FEATURE_CPU_WAIT,
   .get_value = sb_fake_sync_get_value,
   .wait = sb_fake_sync_wait,
};

static void
sb_fake_sync_init(struct sb_fake_sync *s, uint64_t value)
{
   *s = (struct sb_fake_sync){
      .base = {
         .type = &sb_fake_sync_type,
         .flags = VK_SYNC_IS_TIMELINE,
      },
      .value = value,
   };
}

static void
test_prelude_retire_lifecycle(struct panvk_gpu_queue *q)
{
   static const uint32_t vt = BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER);
   static const uint32_t frag = BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT);
   uint64_t fp[PANVK_SUBQUEUE_COUNT] = {0};

   /* 等待完成条件：同一提交涉及多个子队列时，只要有一个没到点就不能回收。 */
   fp[PANVK_SUBQUEUE_VERTEX_TILER] = 1;
   fp[PANVK_SUBQUEUE_FRAGMENT] = 1;
   uint64_t done[PANVK_SUBQUEUE_COUNT] = {1, 0, 1};
   CHECK(!panvk_queue_prelude_retire_ready(vt | frag, fp, done),
         "prelude retire must wait for FRAG as well as VT");
   done[PANVK_SUBQUEUE_FRAGMENT] = 1;
   CHECK(panvk_queue_prelude_retire_ready(vt | frag, fp, done),
         "prelude retire is ready only after all involved subqueues arrive");

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++)
      sb_fake_sync_init(&sb_fake_syncs[i], 0);
   sb_fake_wait_uses_status = false;
   sb_fake_wait_status = VK_SUCCESS;
   sb_fake_wait_calls = 0;
   sb_fake_get_calls = 0;

#ifdef PAN_WDDM
   q->prelude.sync = &sb_fake_syncs[0].base;
   q->prelude.point = 2;

   /* 1) 非销毁路径只回收已完成点的退休项，另一个保持待回收。 */
   panvk_per_arch(gpu_queue_prelude_add_retire_for_test)(
      &q->vk, BITFIELD_MASK(PANVK_SUBQUEUE_COUNT), 1, NULL);
   panvk_per_arch(gpu_queue_prelude_add_retire_for_test)(
      &q->vk, BITFIELD_MASK(PANVK_SUBQUEUE_COUNT), 2, NULL);
   sb_fake_syncs[0].value = 1;
   CHECK(panvk_per_arch(gpu_queue_prelude_prune_for_test)(&q->vk, false) == 1,
         "WDDM prune(false) must free the point-1 entry and keep point-2");
   sb_fake_syncs[0].value = 2;
   CHECK(panvk_per_arch(gpu_queue_prelude_prune_for_test)(&q->vk, false) == 0,
         "WDDM prune(false) must free the completed point-2 entry");

   /* 2) 销毁等待超时/失败不能假装完成而提前释放。 */
   panvk_per_arch(gpu_queue_prelude_add_retire_for_test)(
      &q->vk, BITFIELD_MASK(PANVK_SUBQUEUE_COUNT), 1, NULL);
   sb_fake_syncs[0].value = 0;
   sb_fake_wait_uses_status = true;
   sb_fake_wait_status = VK_TIMEOUT;
   sb_fake_wait_calls = 0;
   CHECK(panvk_per_arch(gpu_queue_prelude_prune_for_test)(&q->vk, true) == 1,
         "WDDM wait timeout must not free unconfirmed prelude memory");
   CHECK(sb_fake_wait_calls > 0, "destroy prune must perform a bounded wait");
   CHECK(panvk_per_arch(gpu_queue_prelude_destroy_cleanup_for_test)(&q->vk) ==
            0,
         "destroy cleanup must release entries left by a timed-out prune");

   /* 3) 等待报设备丢失：无执行保证，安全释放并返回。 */
   panvk_per_arch(gpu_queue_prelude_add_retire_for_test)(
      &q->vk, BITFIELD_MASK(PANVK_SUBQUEUE_COUNT), 1, NULL);
   sb_fake_wait_status = VK_ERROR_DEVICE_LOST;
   CHECK(panvk_per_arch(gpu_queue_prelude_prune_for_test)(&q->vk, true) == 0,
         "WDDM device-lost wait failure must release retired prelude memory");

   /* 4) 队列已丢失：不等待（不调用 wait/get_value）直接清理，销毁不挂死。 */
   panvk_per_arch(gpu_queue_prelude_add_retire_for_test)(
      &q->vk, BITFIELD_MASK(PANVK_SUBQUEUE_COUNT), 1, NULL);
   q->vk._lost.lost = 1;
   sb_fake_wait_calls = 0;
   sb_fake_get_calls = 0;
   CHECK(panvk_per_arch(gpu_queue_prelude_prune_for_test)(&q->vk, true) == 0,
         "lost queue destroy prune must release retired entries");
   CHECK(sb_fake_wait_calls == 0 && sb_fake_get_calls == 0,
         "lost queue prune must not wait on unsignaled prelude fences");
   q->vk._lost.lost = 0;
   sb_fake_wait_uses_status = false;
#else
   const uint32_t comp = BITFIELD_BIT(PANVK_SUBQUEUE_COMPUTE);

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      q->prelude.syncs[i] = &sb_fake_syncs[i].base;
      q->prelude.points[i] = 1;
   }
   fp[0] = 1;
   fp[1] = 1;
   fp[2] = 0;

   /* 1) 只到达 VT/COMPUTE、FRAG 没到：不能回收。 */
   panvk_per_arch(gpu_queue_prelude_add_retire_for_test)(
      &q->vk, vt | frag, 0, fp);
   sb_fake_syncs[PANVK_SUBQUEUE_VERTEX_TILER].value = 1;
   sb_fake_syncs[PANVK_SUBQUEUE_FRAGMENT].value = 0;
   sb_fake_syncs[PANVK_SUBQUEUE_COMPUTE].value = 1;
   CHECK(panvk_per_arch(gpu_queue_prelude_prune_for_test)(&q->vk, false) == 1,
         "non-WDDM prune(false) must not free before all prelude subqueues arrive");
   sb_fake_syncs[PANVK_SUBQUEUE_FRAGMENT].value = 1;
   CHECK(panvk_per_arch(gpu_queue_prelude_prune_for_test)(&q->vk, false) == 0,
         "non-WDDM prune(false) frees after every involved subqueue arrives");

   /* 2) 销毁等待超时不能提前释放；设备丢失/队列丢失直接清理且不等。 */
   fp[PANVK_SUBQUEUE_COMPUTE] = 1;
   panvk_per_arch(gpu_queue_prelude_add_retire_for_test)(
      &q->vk, comp, 0, fp);
   sb_fake_syncs[PANVK_SUBQUEUE_COMPUTE].value = 0;
   sb_fake_wait_uses_status = true;
   sb_fake_wait_status = VK_TIMEOUT;
   CHECK(panvk_per_arch(gpu_queue_prelude_prune_for_test)(&q->vk, true) == 1,
         "non-WDDM wait timeout must keep unconfirmed prelude memory");
   CHECK(panvk_per_arch(gpu_queue_prelude_destroy_cleanup_for_test)(&q->vk) ==
            0,
         "non-WDDM destroy cleanup must release timed-out prune entries");
   panvk_per_arch(gpu_queue_prelude_add_retire_for_test)(
      &q->vk, comp, 0, fp);
   sb_fake_wait_status = VK_ERROR_DEVICE_LOST;
   CHECK(panvk_per_arch(gpu_queue_prelude_prune_for_test)(&q->vk, true) == 0,
         "non-WDDM device-lost wait failure must release retired memory");

   panvk_per_arch(gpu_queue_prelude_add_retire_for_test)(
      &q->vk, vt | frag, 0, fp);
   q->vk._lost.lost = 1;
   sb_fake_wait_calls = 0;
   sb_fake_get_calls = 0;
   CHECK(panvk_per_arch(gpu_queue_prelude_prune_for_test)(&q->vk, true) == 0,
         "non-WDDM lost queue destroy prune must release retired entries");
   CHECK(sb_fake_wait_calls == 0 && sb_fake_get_calls == 0,
         "non-WDDM lost queue prune must not wait on prelude syncs");
   q->vk._lost.lost = 0;
   sb_fake_wait_uses_status = false;
#endif
}

static void
test_submit_init_cmdbufs_real(void)
{
   sb_env_init();
   struct panvk_gpu_queue *q = sb_queue_create();
   struct sb_cmd *gfx = sb_cmd_create(true);
   struct sb_cmd *pure = sb_cmd_create(false);
   struct panvk_queue_submit_test_result out;

   /* 1) Account path: pure compute adds one COMPUTE sync64 add and emits it
    * on COMPUTE, leaving VT/FRAG progress deficits on the real queue ledger. */
   pure->c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] = 1;
   pure->c->state.progress_emitted[PANVK_SUBQUEUE_COMPUTE]
                                  [PANVK_SUBQUEUE_COMPUTE] = 1;
   VkResult res = sb_prepare(q, &pure, 1, &out);
   CHECK(res == VK_SUCCESS, "pure compute prepare failed: %d", (int)res);
   CHECK(out.stream_count == 1 && out.prelude_count == 0,
         "pure compute prepare must have 1 actual stream, 0 preludes (got %u/%u)",
         out.stream_count, out.prelude_count);
   CHECK(out.progress_after.deficit[PANVK_SUBQUEUE_VERTEX_TILER]
                                  [PANVK_SUBQUEUE_COMPUTE] == 1 &&
            out.progress_after.deficit[PANVK_SUBQUEUE_FRAGMENT]
                                      [PANVK_SUBQUEUE_COMPUTE] == 1 &&
            out.progress_after.deficit[PANVK_SUBQUEUE_COMPUTE]
                                      [PANVK_SUBQUEUE_COMPUTE] == 0,
         "real init_cmdbufs accounting must owe VT/FRAG one step only");
   /* 公共路径必须初始化 prelude 容量（非 WDDM 缺它会直接 OOM）。 */
   CHECK(out.prelude_max_slots == PANVK_SUBQUEUE_COUNT && out.prelude_slots_used == 0,
         "pure compute submit must still initialize prelude slots (%u max, %u used)",
         out.prelude_max_slots, out.prelude_slots_used);
   sb_check_prelude_signal_plan("pure compute", &out, 0);

   /* 2) Next submit: gfx cmdbuf with initial deficits gets one prelude before
    * each of its three actual streams; evaluate the prelude register adds. */
   panvk_queue_progress_init(&q->progress);
   q->progress.deficit[PANVK_SUBQUEUE_VERTEX_TILER]
                    [PANVK_SUBQUEUE_COMPUTE] = 1;
   q->progress.deficit[PANVK_SUBQUEUE_FRAGMENT]
                    [PANVK_SUBQUEUE_COMPUTE] = 1;
   res = sb_prepare(q, &gfx, 1, &out);
   CHECK(res == VK_SUCCESS, "gfx prepare failed: %d", (int)res);
   CHECK(out.stream_count == 5 && out.prelude_count == 2,
         "gfx prelude prepare must have 3 actual + 2 prelude streams (got %u/%u)",
         out.stream_count, out.prelude_count);
   if (out.stream_count == 5 && out.prelude_count == 2) {
      CHECK(out.streams[0].is_prelude && out.streams[1].is_prelude,
            "both preludes must be placed before the root streams");
      CHECK(out.streams[0].queue_index == PANVK_SUBQUEUE_VERTEX_TILER &&
               out.streams[1].queue_index == PANVK_SUBQUEUE_FRAGMENT,
            "preludes must target their own subqueues");
      CHECK(out.streams[2].queue_index == PANVK_SUBQUEUE_VERTEX_TILER &&
               out.streams[3].queue_index == PANVK_SUBQUEUE_FRAGMENT &&
               out.streams[4].queue_index == PANVK_SUBQUEUE_COMPUTE &&
               !out.streams[2].is_prelude && !out.streams[3].is_prelude &&
               !out.streams[4].is_prelude,
            "the three actual streams must follow in VT/FRAG/COMPUTE order");
      CHECK(out.streams[1].stream_addr ==
                  out.streams[0].stream_addr + PANVK_PRELUDE_SLOT_BYTES,
            "prelude slots must be independent consecutive slices");
      CHECK(out.streams[0].stream_addr != out.streams[2].stream_addr &&
               out.streams[1].stream_addr != out.streams[3].stream_addr,
            "prelude stream addresses must be independent of cmdbuf streams");
      sb_eval_prelude(&out.streams[0], 0, 0, 1);
      sb_eval_prelude(&out.streams[1], 0, 0, 1);
   }
   CHECK(out.prelude_max_slots == PANVK_SUBQUEUE_COUNT && out.prelude_slots_used == 2,
         "gfx submit must use 2 of %u prelude slots (%u used)",
         out.prelude_max_slots, out.prelude_slots_used);
   sb_check_prelude_signal_plan(
      "gfx VT/FRAG prelude", &out,
      BITFIELD_BIT(PANVK_SUBQUEUE_VERTEX_TILER) |
         BITFIELD_BIT(PANVK_SUBQUEUE_FRAGMENT));

   /* 3) Same submit repeats the same cmdbuf twice: actual stream count doubles,
    * duplicate occurrences reuse only read-only cmdbuf streams, and the
    * submit-level prelude slots remain independent. */
   panvk_queue_progress_init(&q->progress);
   q->progress.deficit[PANVK_SUBQUEUE_VERTEX_TILER]
                    [PANVK_SUBQUEUE_COMPUTE] = 1;
   q->progress.deficit[PANVK_SUBQUEUE_FRAGMENT]
                    [PANVK_SUBQUEUE_COMPUTE] = 1;
   q->progress.deficit[PANVK_SUBQUEUE_COMPUTE]
                    [PANVK_SUBQUEUE_COMPUTE] = 1;
   struct sb_cmd *dup_cmds[2] = {gfx, gfx};
   res = sb_prepare(q, dup_cmds, 2, &out);
   CHECK(res == VK_SUCCESS, "duplicate cmdbuf prepare failed: %d", (int)res);
   CHECK(out.stream_count == 9 && out.prelude_count == 3,
         "duplicate gfx cmdbuf must have 6 actual + 3 prelude streams (got %u/%u)",
         out.stream_count, out.prelude_count);
   if (out.stream_count == 9 && out.prelude_count == 3) {
      CHECK(out.streams[0].is_prelude && out.streams[1].is_prelude &&
               out.streams[2].is_prelude &&
               !out.streams[3].is_prelude && !out.streams[4].is_prelude &&
               !out.streams[5].is_prelude,
            "single submit preludes must be placed once before all streams");
      CHECK(out.streams[1].stream_addr ==
                  out.streams[0].stream_addr + PANVK_PRELUDE_SLOT_BYTES &&
               out.streams[2].stream_addr ==
                  out.streams[1].stream_addr + PANVK_PRELUDE_SLOT_BYTES,
            "three submit prelude slots must be consecutive and independent");
      CHECK(out.streams[6].stream_addr == out.streams[3].stream_addr &&
               out.streams[7].stream_addr == out.streams[4].stream_addr &&
               out.streams[8].stream_addr == out.streams[5].stream_addr,
            "duplicate cmdbuf occurrences must submit the same read-only "
            "cmdbuf streams");
   }
   CHECK(out.prelude_max_slots == 2 * PANVK_SUBQUEUE_COUNT &&
            out.prelude_slots_used == 3,
         "duplicate cmdbuf submit must have 6 prelude slots, 3 used (got %u/%u)",
         out.prelude_max_slots, out.prelude_slots_used);
   sb_check_prelude_signal_plan("duplicate gfx prelude", &out,
                                BITFIELD_MASK(PANVK_SUBQUEUE_COUNT));

   /* 4) SIMULTANEOUS_USE: two independent prepare calls for the same cmdbuf
    * must each allocate their own submit-local prelude memory (disjoint
    * address ranges), not rewrite cmdbuf shared memory. */
   gfx->c->flags |= VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
   panvk_queue_progress_init(&q->progress);
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      q->progress.deficit[i][PANVK_SUBQUEUE_VERTEX_TILER] = 1;
      q->progress.deficit[i][PANVK_SUBQUEUE_FRAGMENT] = 2;
      q->progress.deficit[i][PANVK_SUBQUEUE_COMPUTE] = 3;
   }
   struct panvk_queue_submit_test_result out2;
   res = sb_prepare(q, &gfx, 1, &out);
   CHECK(res == VK_SUCCESS, "SIMULTANEOUS_USE prepare 1 failed: %d", (int)res);
   res = sb_prepare(q, &gfx, 1, &out2);
   CHECK(res == VK_SUCCESS, "SIMULTANEOUS_USE prepare 2 failed: %d", (int)res);
   CHECK(out.stream_count == 6 && out.prelude_count == 3 &&
            out2.stream_count == 6 && out2.prelude_count == 3,
         "each SIMULTANEOUS_USE prepare must get 3 preludes + 3 actual streams "
         "(got %u/%u and %u/%u)",
         out.stream_count, out.prelude_count, out2.stream_count,
         out2.prelude_count);
   if (out.prelude_count == 3 && out2.prelude_count == 3) {
      const uint64_t a_lo = out.streams[0].stream_addr;
      const uint64_t a_hi = out.streams[2].stream_addr + PANVK_PRELUDE_SLOT_BYTES;
      const uint64_t b_lo = out2.streams[0].stream_addr;
      const uint64_t b_hi =
         out2.streams[2].stream_addr + PANVK_PRELUDE_SLOT_BYTES;
      CHECK(a_hi <= b_lo || b_hi <= a_lo,
            "concurrent submit prelude ranges must not overlap "
            "(0x%" PRIx64 "..0x%" PRIx64 " vs 0x%" PRIx64 "..0x%" PRIx64 ")",
            a_lo, a_hi, b_lo, b_hi);
      sb_eval_prelude(&out.streams[0], 1, 2, 3);
      sb_eval_prelude(&out2.streams[0], 1, 2, 3);
   }
   sb_check_prelude_signal_plan("SIMULTANEOUS_USE prelude 1", &out,
                                BITFIELD_MASK(PANVK_SUBQUEUE_COUNT));
   sb_check_prelude_signal_plan("SIMULTANEOUS_USE prelude 2", &out2,
                                BITFIELD_MASK(PANVK_SUBQUEUE_COUNT));

   /* 5) Error propagation (Minor 6): if prelude memory allocation fails,
    * init_cmdbufs/prepare must fail cleanly, restore queue progress, release
    * temporary storage and must not set an error on the already-ended cmdbuf. */
   struct panvk_bo_pool empty_pool;
   panvk_bo_pool_init(&empty_pool);
   const struct panvk_pool_properties rw_props = {
      .create_flags = PAN_KMOD_BO_FLAG_WB_MMAP,
      .slab_size = SB_BO_SIZE,
      .label = "test submit failing rw memory",
      .owns_bos = false,
      .needs_locking = true,
      .prealloc = false,
   };
   struct panvk_pool failing_pool;
   panvk_pool_init(&failing_pool, &sb_offline.dev, &empty_pool, NULL, &rw_props);
   struct panvk_pool saved_pool = sb_offline.dev.mempools.rw;
   sb_offline.dev.mempools.rw = failing_pool;
   sb_fail_bo_alloc = true;
   panvk_queue_progress_init(&q->progress);
   q->progress.deficit[PANVK_SUBQUEUE_VERTEX_TILER]
                    [PANVK_SUBQUEUE_COMPUTE] = 1;
   memset(&out, 0, sizeof(out));
   res = sb_prepare(q, &gfx, 1, &out);
   CHECK(res != VK_SUCCESS,
         "prelude allocation failure must abort submit preparation");
   CHECK(out.stream_count == 0 && out.prelude_count == 0,
         "failed preparation must not return streams");
   CHECK(q->progress.deficit[PANVK_SUBQUEUE_VERTEX_TILER]
                           [PANVK_SUBQUEUE_COMPUTE] == 1,
         "failed preparation must restore the queue progress ledger");
   CHECK(!vk_command_buffer_has_error(&gfx->c->vk),
         "failed prelude placement must not mark the ended cmdbuf failed");
   sb_fail_bo_alloc = false;
   sb_offline.dev.mempools.rw = saved_pool;
   panvk_pool_cleanup(&failing_pool);

   /* 6) init_cmdbufs 失败路径释放 utrace.data_storage（Minor 4）：让本次
    * 提交真的带 utrace 需求（data_storage 已分配），再让 prelude 分配失败。 */
   {
      struct panvk_bo_pool empty_pool2;
      panvk_bo_pool_init(&empty_pool2);
      struct panvk_pool failing_pool2;
      panvk_pool_init(&failing_pool2, &sb_offline.dev, &empty_pool2, NULL,
                      &rw_props);
      struct panvk_pool saved_pool2 = sb_offline.dev.mempools.rw;
      struct {
         struct list_head node;
      } fake_chunk;

      struct u_trace *ut =
         &gfx->c->utrace.uts[PANVK_SUBQUEUE_VERTEX_TILER];
      list_inithead(&fake_chunk.node);
      list_addtail(&fake_chunk.node, &ut->trace_chunks);

      const enum u_trace_type saved_enabled =
         sb_offline.dev.utrace.utctx.enabled_traces;
      const uint32_t saved_ts_freq =
         sb_offline.kmod_dev.props.timestamp_frequency;
      sb_offline.dev.utrace.utctx.enabled_traces =
         U_TRACE_TYPE_REQUIRE_PROCESSING;
      sb_offline.kmod_dev.props.timestamp_frequency = 1;

      /* 第一个命令缓冲只做 utrace flush、不出 prelude；它记账产生的 deficit
       * 让第二个命令缓冲需要 prelude，失败注入在预检阶段就失败，不会发生在
       * 第一个命令缓冲的 utrace 已转交之后（否则旧实现会释放悬挂数组）。 */
      gfx->c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] = 1;
      sb_offline.dev.mempools.rw = failing_pool2;
      sb_fail_bo_alloc = true;
      panvk_queue_progress_init(&q->progress);
      const uint32_t live_before =
         panvk_per_arch(gpu_queue_submit_utrace_storage_live_for_test)();
      memset(&out, 0, sizeof(out));
      struct sb_cmd *two_cmds[2] = {gfx, pure};
      res = sb_prepare(q, two_cmds, 2, &out);
      CHECK(res != VK_SUCCESS,
            "utrace-enabled prelude allocation failure must abort prepare");
      gfx->c->state.sync_adds_total[PANVK_SUBQUEUE_COMPUTE] = 0;
      CHECK(panvk_per_arch(gpu_queue_submit_utrace_storage_live_for_test)() ==
               live_before,
            "init_cmdbufs failure must free utrace.data_storage (live %u -> %u)",
            live_before,
            panvk_per_arch(gpu_queue_submit_utrace_storage_live_for_test)());
      CHECK(q->progress.deficit[PANVK_SUBQUEUE_VERTEX_TILER]
                              [PANVK_SUBQUEUE_COMPUTE] == 0,
            "utrace failure path must restore the pre-submit progress ledger");

      list_delinit(&fake_chunk.node);
      sb_offline.dev.utrace.utctx.enabled_traces = saved_enabled;
      sb_offline.kmod_dev.props.timestamp_frequency = saved_ts_freq;
      sb_fail_bo_alloc = false;
      sb_offline.dev.mempools.rw = saved_pool2;
      panvk_pool_cleanup(&failing_pool2);
   }

   /* 7) 退休/丢失/销毁路径的等待与释放条件。 */
   test_prelude_retire_lifecycle(q);

   sb_cmd_destroy(gfx);
   sb_cmd_destroy(pure);
   free(q);
}

int
main(void)
{
   test_no_segments();
   test_one_cmdbuf_segments();
   test_mark_on_eighth();
   test_two_cmdbufs();
   test_mark_every_stream();
   test_mark_on_last();
   test_carry_across_cmdbufs();
   test_carry_small_and_graphics();
   test_carry_unmeasured_and_segments();
   test_single_compute_vs_graphics_streams();
   test_progress_prelude_real();
   test_submit_init_cmdbufs_real();

   if (failures) {
      printf("panvk_submit_batch: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_submit_batch: all checks passed\n");
   return 0;
}
