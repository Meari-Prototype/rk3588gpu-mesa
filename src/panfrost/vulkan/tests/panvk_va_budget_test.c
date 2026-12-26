/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * GPU VA 预算的主机单测。
 *
 * 开发板 llama.cpp 读提示词时 vkEndCommandBuffer 返回
 * VK_ERROR_OUT_OF_DEVICE_MEMORY。主机上无法创建 panvk 设备，这里用同一套尺寸公式
 * （libpanfrost 的真实现）和 Windows 上同一个 VA 区间的 util_vma_heap，
 * 按开发板看到的分配序列重放两种策略：
 *   - 对照策略：每次派发各分一块 WLS、每个命令缓冲各分一块 TLS——VA 堆耗尽；
 *   - 修后：WLS 按计分板格数轮转复用（panvk_wls_ring_pick 的真实现），
 *     TLS 按命令池共享一块——装得下。
 * 重放序列仅含计算子队列的派发：开发板序列是 llama.cpp 的计算派发，全部录在计算
 * 子队列上，因此重放把全部 WLS 分配送进环。顶点/分块子队列每次单独分配的选路
 * 由 test_ring_subqueue_isolation 与 test_dispatch_precomp_wls_policy 检查。
 * 另测 WLS 环的间隔性质与诊断行的文字。
 */
// 文档：VK-DEV-MEM

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kmod/pan_kmod.h"
#include "pan_desc.h"
#include "pan_encoder.h"
#include "pan_props.h"

#include "util/vma.h"

#include "panvk_dispatch_split.h"
#include "panvk_tls_layout.h"
#include "panvk_va_budget.h"

static int failures;

struct allocation_log {
   unsigned calls;
   uint64_t next;
};

static uint64_t
observe_wls_alloc(void *data, uint64_t size)
{
   struct allocation_log *log = data;
   log->calls++;
   return log->next++ * 0x1000 + size;
}

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 本开发板 GPU 参数。shader_present 与线程寄存器取自内核驱动的启动日志
 * "engine: READY ... shader 50005 ... thread 04010000/2048/1024/1024"
 *；
 * 换算同 pan_wddm_kmod.c 的 wddm_dev_query_props：max_tasks_per_core 取
 * thread_features 高 8 位，TLS 实例数等于每核线程数。 */
static struct pan_kmod_dev_props
board_props(void)
{
   return (struct pan_kmod_dev_props){
      .shader_present = 0x50005,
      .max_threads_per_core = 2048,
      .max_tasks_per_core = 0x04010000 >> 24,
      .max_threads_per_wg = 1024,
      .max_tls_instance_per_core = 2048,
   };
}

/* 开发板 llama-completion 该次的 VA 堆 [0x102000000, 0x200000000)：
 * */
#define BOARD_VA_START 0x102000000ull
#define BOARD_VA_END   0x200000000ull

/* Windows 后端报的用户 VA 区间 [1 GiB, 4 GiB)  */
#define VA_START 0x40000000ull
#define VA_END   0x100000000ull

/* 开发板出错前约 400 次分配的大小分布（内核驱动日志）：
 * */
#define SZ_MM_BIG   0x980000ull  /* 146 次 */
#define SZ_FA       0x130000ull  /* 60 次 */
#define SZ_NORM     0x26000ull   /* 59 次 */
#define SZ_MM_SMALL 0x260000ull  /* 30 次 */
#define SZ_TLS      0x9800000ull /* 9 次 */
#define SZ_SLAB     0x10000ull   /* 60 次，命令流与描述符池的 64 KiB 块 */

/* 模型缓冲 1011.16 MiB；计算缓冲 9.66 MiB + 0.41 MiB  */
#define SZ_MODEL    ((uint64_t)(1011.16 * 1024 * 1024))
#define SZ_COMPUTE  ((uint64_t)((9.66 + 0.41) * 1024 * 1024))

/* 本开发板 CS 计分板 8 格，迭代器格数 = MIN(8 - 3, 5) = 5
 *  */
#define BOARD_ITER_COUNT 5

static void
test_board_sizes(void)
{
   struct pan_kmod_dev_props props = board_props();
   unsigned core_id_range;
   unsigned cores = pan_query_core_count(&props, &core_id_range);

   CHECK(cores == 4 && core_id_range == 19,
         "core count %u, core_id_range %u", cores, core_id_range);

   /* 32 KiB 共享内存、128 线程的工作组：每核实例数封顶 16 */
   struct pan_compute_dim wg128 = {128, 1, 1};
   struct pan_compute_dim wg512 = {512, 1, 1};
   struct pan_compute_dim many = {24, 1, 1};
   struct pan_compute_dim four = {4, 1, 1};

   unsigned inst = pan_calc_wls_instances(&wg128, &props, &many);
   CHECK(inst == 16, "instances %u", inst);
   CHECK(pan_calc_total_wls_size(32768, inst, core_id_range) == SZ_MM_BIG,
         "32 KiB x %u x %u", inst, core_id_range);

   /* 只有 4 个工作组时实例数取 4 */
   inst = pan_calc_wls_instances(&wg128, &props, &four);
   CHECK(pan_calc_total_wls_size(32768, inst, core_id_range) == SZ_MM_SMALL,
         "32 KiB x %u", inst);

   inst = pan_calc_wls_instances(&wg128, &props, &many);
   CHECK(pan_calc_total_wls_size(4096, inst, core_id_range) == SZ_FA,
         "4 KiB x %u", inst);

   /* 512 线程的工作组：每核实例数封顶 4 */
   inst = pan_calc_wls_instances(&wg512, &props, &many);
   CHECK(inst == 4, "instances %u", inst);
   CHECK(pan_calc_total_wls_size(2048, inst, core_id_range) == SZ_NORM,
         "2 KiB x %u", inst);

   /* TLS：每线程 4 KiB 栈 × 2048 线程 × 19 */
   unsigned tls = pan_get_total_stack_size(
      4096, pan_query_thread_tls_alloc(&props), core_id_range);
   CHECK(tls == SZ_TLS, "tls 0x%x", tls);

   printf("board sizes: WLS 0x%" PRIx64 "/0x%" PRIx64 "/0x%" PRIx64
          "/0x%" PRIx64 ", TLS 0x%" PRIx64 " match the kernel log\n",
          SZ_MM_BIG, SZ_MM_SMALL, SZ_FA, SZ_NORM, SZ_TLS);
}

static void
test_ring_basics(void)
{
   struct panvk_wls_ring ring = {0};
   bool need;

   /* 第一圈每个槽都要分配 */
   for (unsigned i = 0; i < BOARD_ITER_COUNT; i++) {
      unsigned slot = panvk_wls_ring_pick(&ring, BOARD_ITER_COUNT,
                                          SZ_MM_BIG, &need);
      CHECK(slot == i && need, "round 1 slot %u need %d", slot, need);
      panvk_wls_ring_set(&ring, slot, 0x1000 * (i + 1), SZ_MM_BIG);
   }

   /* 第二圈：同样大或更小的请求复用 */
   unsigned slot = panvk_wls_ring_pick(&ring, BOARD_ITER_COUNT, SZ_NORM,
                                       &need);
   CHECK(slot == 0 && !need && ring.slots[0].dev_addr == 0x1000,
         "reuse slot %u need %d", slot, need);

   /* 更大的请求要换块 */
   slot = panvk_wls_ring_pick(&ring, BOARD_ITER_COUNT, SZ_MM_BIG * 2, &need);
   CHECK(slot == 1 && need, "grow slot %u need %d", slot, need);
}

/*
 * 按 v10 的迭代器计分板规则模拟一条计算命令流：第 j 个作业推进到第
 * j % ITER 格，开始前等这一格上的上一个作业结束。于是第 j 个作业开始时，
 * 序号不大于 j - ITER 的作业都已结束。每个带 WLS 的作业检查：它的槽上一个
 * 用户（另一个作业）是否已经结束。不带 WLS 的作业随机插在中间。
 */
static void
test_ring_separation(void)
{
   struct panvk_wls_ring ring = {0};
   int64_t last_user[PANVK_WLS_RING_MAX_SLOTS];
   unsigned seed = 12345;
   unsigned wls_jobs = 0;

   for (unsigned i = 0; i < PANVK_WLS_RING_MAX_SLOTS; i++)
      last_user[i] = -1;

   for (int64_t job = 0; job < 20000; job++) {
      seed = seed * 1103515245u + 12345u;
      if ((seed >> 16) % 3 == 0)
         continue; /* 不带 WLS 的作业，只推进计分板 */

      bool need;
      unsigned slot = panvk_wls_ring_pick(&ring, BOARD_ITER_COUNT, 64, &need);

      if (need)
         panvk_wls_ring_set(&ring, slot, 0x1000, 64);

      int64_t prev = last_user[slot];
      CHECK(prev < 0 || prev <= job - BOARD_ITER_COUNT,
            "job %" PRId64 " slot %u previous user %" PRId64 " still running",
            job, slot, prev);
      last_user[slot] = job;
      wls_jobs++;
   }

   printf("ring separation: %u WLS jobs, previous slot user always finished\n",
          wls_jobs);
}

/* 两个环的 next 与各槽的地址、大小全部相同时返回 true */
static bool
ring_equal(const struct panvk_wls_ring *a, const struct panvk_wls_ring *b)
{
   if (a->next != b->next)
      return false;

   for (unsigned i = 0; i < PANVK_WLS_RING_MAX_SLOTS; i++) {
      if (a->slots[i].dev_addr != b->slots[i].dev_addr ||
          a->slots[i].size != b->slots[i].size)
         return false;
   }

   return true;
}

/*
 * 一个命令缓冲只有一个 WLS 环，计算派发与顶点/分块派发都以它调用
 * panvk_wls_alloc_for_subqueue()。环的复用依赖计算子队列的计分板；顶点/分块
 * 子队列有自己的命令流与计分板，它的等待不约束计算作业的先后。当顶点/分块的
 * 派发占用环中的槽时，后续计算派发可能在它结束之前改写同一块 WLS。
 *
 * 本测试对同一个环交替以计算子队列、顶点/分块子队列调用生产的分配函数，共两圈：
 *   - 顶点/分块的调用每次单独分配，不改动环的 next 与各槽内容。它请求的大小
 *     大于槽里的块，进入环时必然换块，因此槽内容的比较能发现误入环的情形；
 *   - 计算的调用仍按槽轮转：第一圈每槽分配一次，第二圈复用第一圈的地址。
 * 子队列编号取 CSF 的 panvk_subqueue_id：0 = 顶点/分块，2 = 计算。
 */
static void
test_ring_subqueue_isolation(void)
{
   const unsigned vertex_tiler = 0;
   const unsigned compute = 2;
   struct panvk_wls_ring ring = {0};
   struct allocation_log log = {0, 1};
   uint64_t compute_addr[BOARD_ITER_COUNT];
   unsigned vertex_calls = 0;

   for (unsigned round = 0; round < 2; round++) {
      for (unsigned i = 0; i < BOARD_ITER_COUNT; i++) {
         unsigned calls = log.calls;

         CHECK(ring.next == i, "round %u: compute dispatch %u starts at next %u",
               round, i, ring.next);
         uint64_t addr = panvk_wls_alloc_for_subqueue(
            &ring, BOARD_ITER_COUNT, compute, SZ_MM_SMALL, observe_wls_alloc,
            &log, NULL);
         CHECK(ring.next == (i + 1) % BOARD_ITER_COUNT,
               "round %u: compute dispatch %u left next %u", round, i,
               ring.next);
         CHECK(ring.slots[i].dev_addr == addr &&
                  ring.slots[i].size == SZ_MM_SMALL,
               "round %u: compute dispatch %u is not in slot %u", round, i, i);
         if (round == 0) {
            CHECK(addr != 0 && log.calls == calls + 1,
                  "round 0: compute dispatch %u allocated %u times", i,
                  log.calls - calls);
            compute_addr[i] = addr;
         } else {
            CHECK(addr == compute_addr[i] && log.calls == calls,
                  "round 1: compute dispatch %u did not reuse slot %u", i, i);
         }

         struct panvk_wls_ring before = ring;
         calls = log.calls;
         uint64_t vertex_addr = panvk_wls_alloc_for_subqueue(
            &ring, BOARD_ITER_COUNT, vertex_tiler, SZ_MM_BIG,
            observe_wls_alloc, &log, NULL);
         vertex_calls++;
         CHECK(vertex_addr != 0 && log.calls == calls + 1,
               "round %u: vertex/tiler dispatch %u allocated %u times", round, i,
               log.calls - calls);
         CHECK(ring_equal(&before, &ring),
               "round %u: vertex/tiler dispatch %u changed the compute ring",
               round, i);
      }
   }

   printf("ring subqueue isolation: %u compute dispatches rotated through %u "
          "slots, %u vertex/tiler dispatches left the ring unchanged\n",
          2u * BOARD_ITER_COUNT, (unsigned)BOARD_ITER_COUNT, vertex_calls);
}

/*
 * 走 dispatch_precomp 使用的同一个生产策略，而不是只比较两个裸环：一条
 * 子队列连续两次派发时，计算子队列应复用地址，vertex/tiler 与 fragment
 * 则必须各自分配。最后两项覆盖 enum 的 COUNT 及未指定/保留值；未知值按
 * 生产代码的保守约定不得复用。
 */
static void
test_dispatch_precomp_wls_policy(void)
{
   const unsigned subqueues[] = {0, 1, 2, 3, 0x7f, UINT_MAX};

   for (unsigned i = 0; i < ARRAY_SIZE(subqueues); i++) {
      unsigned subqueue = subqueues[i];
      struct panvk_wls_ring ring = {0};
      struct allocation_log log = {0, i + 1};
      uint64_t first = panvk_wls_alloc_for_subqueue(
         &ring, BOARD_ITER_COUNT, subqueue, SZ_MM_SMALL,
         observe_wls_alloc, &log, NULL);
      uint64_t second = first;
      unsigned dispatches = 1;
      if (subqueue == 2) {
         /* 生产代码的环按计分板格数轮转：第 1 次派发占第 0 槽，第 2～5 次
          * 各占一个新槽并各分配一次，第 6 次回到第 0 槽，复用第 1 次的地址。 */
         for (unsigned j = 0; j < BOARD_ITER_COUNT; j++) {
            second = panvk_wls_alloc_for_subqueue(
               &ring, BOARD_ITER_COUNT, subqueue, SZ_MM_SMALL,
               observe_wls_alloc, &log, NULL);
            dispatches++;
         }
      } else {
         second = panvk_wls_alloc_for_subqueue(
            &ring, BOARD_ITER_COUNT, subqueue, SZ_MM_SMALL,
            observe_wls_alloc, &log, NULL);
         dispatches++;
      }

      CHECK(first != 0 && second != 0,
            "production WLS allocation branch returned no address for %u", subqueue);
      if (subqueue == 2) {
         CHECK(log.calls == BOARD_ITER_COUNT && first == second,
               "compute dispatch did not reuse WLS for subqueue %u", subqueue);
      } else {
         CHECK(log.calls == 2 && first != second,
               "non-compute dispatch did not allocate independently for subqueue %u",
               subqueue);
      }
      printf("dispatch_precomp production WLS branch: subqueue=%u dispatches=%u calls=%u %s\n",
             subqueue, dispatches, log.calls,
             subqueue == 2 ? "reused" : "independent");
   }

   printf("dispatch_precomp production WLS branch covered compute, vertex/tiler, "
          "fragment, COUNT, reserved, and invalid values\n");
}

/*
 * 实际交出的块大小：环里的槽只增不减，复用旧槽时交回的是旧槽的字节数，而本次要的
 * 可能小得多。派发路径拿这个数核覆盖、写诊断行（csf/panvk_vX_cmd_dispatch.c），
 * 若报「本次要的」而不是「实际交出的」，页错误落在「实际块内、本次要的区间之外」
 * 时会被读成不在 WLS 里。
 *
 * 覆盖核对比的是「实际交出的块」与「描述符口径的布局」，不是「本次要的字节数」与
 * 布局：后者与布局出自同一个公式，恒成立（那是本轮之前那一版，等于空转）。
 */
static void
test_ring_block_size(void)
{
   struct panvk_wls_ring ring = {0};
   struct allocation_log log = {0, 1};
   uint64_t block = 0;

   /* 第一次：32 KiB 共享内存 × 16 个实例 × 19 个核号 = 0x980000，槽里记这个数 */
   uint64_t big = panvk_wls_alloc_for_subqueue(
      &ring, BOARD_ITER_COUNT, 2, SZ_MM_BIG, observe_wls_alloc, &log, &block);

   CHECK(big != 0 && block == SZ_MM_BIG,
         "first block 0x%" PRIx64 ", want 0x%" PRIx64, block, SZ_MM_BIG);

   /* 环转一圈回到这个槽：这次只 0x260000，交回的仍是旧槽，块大小按旧槽报 */
   for (unsigned i = 0; i < BOARD_ITER_COUNT - 1; i++)
      CHECK(panvk_wls_alloc_for_subqueue(&ring, BOARD_ITER_COUNT, 2,
                                         SZ_MM_SMALL, observe_wls_alloc, &log,
                                         NULL) != 0,
            "slot %u of the rotation did not allocate", i + 1);

   block = 0;
   uint64_t again = panvk_wls_alloc_for_subqueue(
      &ring, BOARD_ITER_COUNT, 2, SZ_MM_SMALL, observe_wls_alloc, &log, &block);

   CHECK(again == big, "the reused slot hands back 0x%" PRIx64 ", want 0x%" PRIx64,
         again, big);
   CHECK(block == SZ_MM_BIG,
         "the reused slot reports 0x%" PRIx64 " bytes, the block it really is is "
         "0x%" PRIx64, block, SZ_MM_BIG);

   /* 不走环的子队列每次单独分配：块大小就是请求 */
   block = 0;
   CHECK(panvk_wls_alloc_for_subqueue(&ring, BOARD_ITER_COUNT, 0, SZ_MM_SMALL,
                                      observe_wls_alloc, &log, &block) != 0 &&
            block == SZ_MM_SMALL,
         "a standalone allocation reports 0x%" PRIx64 ", want 0x%" PRIx64, block,
         SZ_MM_SMALL);

   /* 覆盖核对：整块算覆盖，少一个核号的分区不算。后者不 fail 时这一组就是空转。
    * 核号范围取本板 shader_present 0x50005 的 19（与 TLS_CORE_ID_RANGE 同一个数，
    * 那个宏在文件后半才定义） */
   const unsigned core_ids = 19;

   CHECK(panvk_wls_layout_covers(SZ_MM_BIG, 32768, 16, core_ids),
         "the board block does not cover its own layout");
   CHECK(!panvk_wls_layout_covers(SZ_MM_BIG - 0x80000, 32768, 16, core_ids),
         "a block one core partition short covers the layout");

   printf("WLS block size: ring slot reports 0x%" PRIx64 " for a 0x%" PRIx64
          " request; standalone 0x%" PRIx64 "\n",
          SZ_MM_BIG, (uint64_t)SZ_MM_SMALL, (uint64_t)SZ_MM_SMALL);
}

struct replay {
   struct util_vma_heap heap;
   struct pan_kmod_vm vm;
   /* 这个重放用的堆区间。开发板的堆与默认的不同，峰值与诊断行都按它算 */
   uint64_t start;
   uint64_t size;
   uint64_t peak;
   bool failed;
   char fail_line[512];
};

static void
replay_heap_init(struct replay *r, uint64_t start, uint64_t size)
{
   memset(r, 0, sizeof(*r));
   r->start = start;
   r->size = size;
   util_vma_heap_init(&r->heap, start, size);
   /* Windows 后端的 VM 页大小 4 KiB | 2 MiB  */
   r->vm.pgsize_bitmap = PAN_PGSIZE_4K | PAN_PGSIZE_2M;
}

static void
replay_init(struct replay *r)
{
   replay_heap_init(r, VA_START, VA_END - VA_START);
}

/* 这个重放用了多少地址 */
static uint64_t
replay_used(const struct replay *r)
{
   return r->size - r->heap.free_size;
}

/* 同 panvk_priv_bo_create：BO 大小按 4 KiB 取整，VA 对齐按页大小选 */
static bool
replay_alloc(struct replay *r, const char *what, uint64_t size)
{
   if (r->failed)
      return false;

   size = ALIGN_POT(size, 4096);
   uint64_t align = pan_choose_gpu_va_alignment(&r->vm, size);
   uint64_t va = util_vma_heap_alloc(&r->heap, size, align);

   if (!va) {
      struct panvk_va_stats st = {
         .start = r->start,
         .size = r->size,
         .used = replay_used(r),
         .largest_free = util_vma_heap_get_max_free_continuous_size(&r->heap),
      };
      panvk_format_alloc_failure(r->fail_line, sizeof(r->fail_line),
                                 PANVK_ALLOC_FAIL_VA_HEAP, what, size, align,
                                 0, &st);
      r->failed = true;
      return false;
   }

   uint64_t used = replay_used(r);
   if (used > r->peak)
      r->peak = used;
   return true;
}

enum policy {
   POLICY_BEFORE,    /* 对照策略 */
   POLICY_RING_ONLY, /* 只改 WLS */
   POLICY_TLS_ONLY,  /* 只改 TLS */
   POLICY_AFTER,     /* 修后 */
};

static const char *
policy_name(enum policy p)
{
   switch (p) {
   case POLICY_BEFORE:
      return "before (WLS per dispatch, TLS per command buffer)";
   case POLICY_RING_ONLY:
      return "WLS ring only";
   case POLICY_TLS_ONLY:
      return "shared TLS only";
   default:
      return "after (WLS ring + TLS shared per command pool)";
   }
}

/*
 * 一张计算图：9 个命令缓冲（开发板实测 9 次 TLS 大小的分配），开发板的 WLS 分配按轮转
 * 分到各命令缓冲里，命令缓冲结束时分 TLS。整张图录完才重置命令池，所以录制
 * 期间不释放任何东西（ggml-vulkan 在图算完后才重置命令池 [推断]）。
 */
static struct replay
run_replay(enum policy policy)
{
   struct replay r;
   const unsigned cmdbufs = 9;
   const struct {
      uint64_t size;
      unsigned count;
   } wls[] = {
      {SZ_NORM, 59},
      {SZ_MM_BIG, 146},
      {SZ_FA, 60},
      {SZ_MM_SMALL, 30},
   };
   unsigned left[ARRAY_SIZE(wls)];
   bool ring_wls = policy == POLICY_RING_ONLY || policy == POLICY_AFTER;
   bool shared_tls = policy == POLICY_TLS_ONLY || policy == POLICY_AFTER;
   bool tls_done = false;

   replay_init(&r);
   replay_alloc(&r, "vkAllocateMemory", SZ_MODEL);
   replay_alloc(&r, "vkAllocateMemory", SZ_COMPUTE);

   for (unsigned i = 0; i < ARRAY_SIZE(wls); i++)
      left[i] = wls[i].count;

   for (unsigned cb = 0; cb < cmdbufs && !r.failed; cb++) {
      struct panvk_wls_ring ring = {0};

      for (unsigned s = 0; s < 60 / cmdbufs + 1; s++)
         replay_alloc(&r, "Command buffer descriptor pool", SZ_SLAB);

      /* 每个命令缓冲分到各类 WLS 的 1/cmdbufs，按类轮流排开 */
      bool any = true;
      unsigned quota[ARRAY_SIZE(wls)];
      for (unsigned i = 0; i < ARRAY_SIZE(wls); i++)
         quota[i] = cb + 1 == cmdbufs ? left[i]
                                      : DIV_ROUND_UP(wls[i].count, cmdbufs);

      while (any && !r.failed) {
         any = false;
         for (unsigned i = 0; i < ARRAY_SIZE(wls); i++) {
            if (!quota[i] || !left[i])
               continue;
            quota[i]--;
            left[i]--;
            any = true;

            if (!ring_wls) {
               replay_alloc(&r, "TLS pool", wls[i].size);
               continue;
            }

            bool need;
            unsigned slot = panvk_wls_ring_pick(&ring, BOARD_ITER_COUNT,
                                                wls[i].size, &need);
            if (need && replay_alloc(&r, "TLS pool", wls[i].size))
               panvk_wls_ring_set(&ring, slot, 1, wls[i].size);
         }
      }

      /* vkEndCommandBuffer 的 emit_tls */
      if (!shared_tls)
         replay_alloc(&r, "TLS pool", SZ_TLS);
      else if (!tls_done)
         tls_done = replay_alloc(&r, "Command pool shared TLS", SZ_TLS);
   }

   util_vma_heap_finish(&r.heap);
   return r;
}

static void
test_replay(void)
{
   for (enum policy p = POLICY_BEFORE; p <= POLICY_AFTER; p++) {
      struct replay r = run_replay(p);

      printf("replay %-50s: %s, VA peak 0x%" PRIx64 " of 0x%" PRIx64 "\n",
             policy_name(p), r.failed ? "VA heap exhausted" : "fits",
             r.peak, VA_END - VA_START);
      if (r.failed)
         printf("  diagnostic line: %s\n", r.fail_line);

      if (p == POLICY_BEFORE) {
         /* 对照策略必须复现开发板的失败 */
         CHECK(r.failed, "the pre-fix policy should exhaust the VA heap");
         CHECK(strstr(r.fail_line, "TLS pool") &&
                  strstr(r.fail_line, "GPU VA heap has no free block") &&
                  strstr(r.fail_line, "of 0xc0000000 [0x40000000, 0x100000000)"),
               "diagnostic line: %s", r.fail_line);
      }

      if (p == POLICY_AFTER) {
         CHECK(!r.failed, "the fixed policy should fit: %s", r.fail_line);
         /* 留出至少 1 GiB 余量，给 KV 缓存、着色器与更多命令缓冲 */
         CHECK(r.peak + (1ull << 30) <= VA_END - VA_START,
               "peak 0x%" PRIx64 " leaves less than 1 GiB", r.peak);
      }
   }
}

/*
 * 切段之后一个命令缓冲切出的段占用多少 GPU VA，以及开发板那一次为什么分不出 WLS。
 *
 * 开发板原文：
 *   panvk: out of device memory: TLS pool needs 0x980000 bytes (align 0x200000):
 *   GPU VA heap has no free block that large ...; GPU VA used 0xf83d90c0 of
 *   0xfe000000 [0x102000000, 0x200000000), largest free block 0x200000
 * 同一条命令在旧驱动（没有长派发）上通过，用的是同一个堆。
 *
 * 段数按开发板实测。klog 里 64 KiB 的映射（`pg upd … n 16 … prot 2 … alloc FFFF` 行，
 * n=16 即 16 × 4 KiB）text-new 1242 条、text-base 184 条，差 1058 条，就是长派发切出的
 * 段数；每段一条。对照策略每段的根块固定 1 KiB，装不下这一段（一片最多 5 个长方体、每个
 * 长方体要重发一遍计算状态与一条 RUN_COMPUTE，SPLIT_SEGMENT_BYTES 是这一步的推断值），
 * 构建器按 alloc_cs_buffer 再接一块 64 KiB，每段因此占 64 KiB 的地址：1058 × 64 KiB =
 * 66 MiB，与 klog 里多出的 1058 条对得上。
 *
 * 负向性由两条断言承担，两条都用 panvk_split_root_bytes(SPLIT_SEGMENT_BYTES)，把根块
 * 退回固定 1 KiB 时都失败：
 *   - 根块要不小于一段的实际用量，否则这一段就接块、每段又占 64 KiB；
 *   - 修后这 1058 段的根块合计要不小于 1058 × 一段用量，也就是每段都分到了装得下的
 *     根块；退回固定 1 KiB 时合计只有 1058 KiB，小于这个数。
 * 对照策略 1058 段各一整块 64 KiB、合计 66 MiB（占掉开发板出错时余量的七成以上）只是把开发板
 * 的用量报出来，不当作断言。
 *
 * 重放本身只覆盖模型、KV 缓存、计算缓冲、共用的 TLS、WLS 环与切段，用完多少地址在
 * 输出里写明；它比开发板的 0xf83d90c0 少一截（应用别处的缓冲、各池其余的 64 KiB 块没有
 * 逐项建模），因此重放两遍都装得下，不承担"对照策略的失败"。开发板失败的直接原因是碎片：出错
 * 时堆里还有 92.15 MiB，最大空洞只有 0x200000，而那一块 WLS 要 0x980000。
 */

/* 开发板实测：klog 里 64 KiB 的映射 text-new 1242 条、text-base 184 条 */
#define SPLIT_SEGMENTS 1058
/* 一段在根块里写下的字节数：一片的计算状态加一条 RUN_COMPUTE [推断] */
#define SPLIT_SEGMENT_BYTES 1200

/* 开发板出错时的用量与最大空洞（原文见文件头的引用行） */
#define BOARD_USED         0xf83d90c0ull
#define BOARD_LARGEST_FREE 0x200000ull

/* 那一块 WLS 请求的对齐。pan_choose_gpu_va_alignment 对 0x980000 取得页大小表里不大于它
 * 的最大一档，也就是 2 MiB；开发板的诊断行写的 align 0x200000 来源在此，与最大空洞的
 * 取值恰好相同只是巧合，两者不能互相顶替 */
#define SPLIT_REQUEST_ALIGN (2ull << 20)

/* 应用侧三项：模型 1011.16 MiB 是开发板实测（同上面的重放）；KV 缓存按 n_ctx 32768 ×
 * 28 层 × K 与 V 两套 × 2 个头 × 128 × 2 字节 = 896 MiB，计算缓冲按 n_batch 2048 的
 * 计算图取 1024 MiB，这两项是推断值 */
#define SZ_MODEL_Q15B ((uint64_t)(1011.16 * 1024 * 1024))
#define SZ_KV_CACHE   ((uint64_t)(32768ull * 28 * 2 * 2 * 128 * 2))
#define SZ_COMPUTE_QS ((uint64_t)(1024.0 * 1024 * 1024))

/* 把 n 段按根块大小 root 挤进 cs 池的 64 KiB 块，返回块的总字节数（一块算一整块） */
static uint64_t
split_roots_packed(uint64_t n, uint64_t root)
{
   const uint64_t per_block = SZ_SLAB / root;

   return ((n + per_block - 1) / per_block) * SZ_SLAB;
}

/* 一张图里切段的地址用量：对照策略每段一整块 64 KiB，当前策略只有挤在一起的根块 */
static uint64_t
split_segments_total(bool before)
{
   if (before)
      return split_roots_packed(SPLIT_SEGMENTS, panvk_split_root_bytes(0)) +
             SPLIT_SEGMENTS * SZ_SLAB;

   return split_roots_packed(
      SPLIT_SEGMENTS, panvk_split_root_bytes(SPLIT_SEGMENT_BYTES));
}

/* 开发板那一级的重放：应用侧 + 共用 TLS + WLS 环 + 切段，看整堆用掉多少 */
static struct replay
run_split_replay(bool before)
{
   struct replay r;

   /* 开发板这个堆是 [0x102000000, 0x200000000)，比上面重放用的 [1 GiB, 4 GiB) 大
    * 0x2000000 */
   replay_heap_init(&r, BOARD_VA_START, BOARD_VA_END - BOARD_VA_START);

   replay_alloc(&r, "vkAllocateMemory", SZ_MODEL_Q15B);
   replay_alloc(&r, "vkAllocateMemory", SZ_KV_CACHE);
   replay_alloc(&r, "vkAllocateMemory", SZ_COMPUTE_QS);

   /* 命令池共用的 TLS，一块 152 MiB */
   replay_alloc(&r, "Command pool shared TLS", SZ_TLS);

   /* WLS 的复用环：一个命令缓冲 5 块 32 KiB 共享内存的矩阵乘（开发板拆分行里的
 * 1024×1×1、每组 64 线程那一类）。取 9 个命令缓冲是该次重放的量，
    * 本测试没有这个数的出处 [推断] */
   for (unsigned cb = 0; cb < 9 && !r.failed; cb++) {
      struct panvk_wls_ring ring = {0};

      for (unsigned i = 0; i < BOARD_ITER_COUNT && !r.failed; i++) {
         bool need;
         unsigned slot =
            panvk_wls_ring_pick(&ring, BOARD_ITER_COUNT, SZ_MM_BIG, &need);

         if (need && replay_alloc(&r, "TLS pool", SZ_MM_BIG))
            panvk_wls_ring_set(&ring, slot, 1, SZ_MM_BIG);
      }
   }

   /* 切出的段 */
   if (before) {
      for (uint64_t i = 0; i < SPLIT_SEGMENTS && !r.failed; i++)
         replay_alloc(&r, "Command buffer CS pool", SZ_SLAB);
      replay_alloc(&r, "Command buffer CS pool",
                   split_roots_packed(SPLIT_SEGMENTS, panvk_split_root_bytes(0)));
   } else {
      replay_alloc(&r, "Command buffer CS pool",
                   split_roots_packed(SPLIT_SEGMENTS,
                                      panvk_split_root_bytes(SPLIT_SEGMENT_BYTES)));
   }

   util_vma_heap_finish(&r.heap);
   return r;
}

static void
test_replay_split(void)
{
   const uint64_t heap_size = BOARD_VA_END - BOARD_VA_START;
   const uint64_t board_free = heap_size - BOARD_USED;
   const uint64_t before_cost = split_segments_total(true);
   const uint64_t after_cost = split_segments_total(false);
   struct replay before = run_split_replay(true);
   struct replay after = run_split_replay(false);
   char line[PANVK_REFUSAL_LINE_MAX];

   printf("split segments: %u segments, before 0x%" PRIx64 " bytes, after 0x%"
          PRIx64 " bytes (one root %u bytes)\n",
          SPLIT_SEGMENTS, before_cost, after_cost,
          panvk_split_root_bytes(SPLIT_SEGMENT_BYTES));

   /* 1. 开发板那一条诊断行按开发板取到的量拼出来，必须与原文逐字相同。这一步核对格式化：
    *    输入是开发板取到的固定量，回不回归都通过，不承担负向性（第 2、4 段才承担）。
    *    同时把开发板的用量报出来：余量 92.15 MiB、最大空洞 2 MiB，而那一块 WLS 要 9.5 MiB */
   printf("board: free %.2f MiB, largest free block 0x%" PRIx64
          ", the WLS request is 0x%" PRIx64 "\n",
          (double)board_free / (1 << 20), BOARD_LARGEST_FREE, SZ_MM_BIG);

   {
      struct panvk_va_stats st = {
         .start = BOARD_VA_START,
         .size = heap_size,
         .used = BOARD_USED,
         .largest_free = BOARD_LARGEST_FREE,
      };

      panvk_format_alloc_failure(line, sizeof(line), PANVK_ALLOC_FAIL_VA_HEAP,
                                 "TLS pool", SZ_MM_BIG, SPLIT_REQUEST_ALIGN, 0,
                                 &st);
      CHECK(strcmp(line,
                   "panvk: out of device memory: TLS pool needs 0x980000 bytes "
                   "(align 0x200000): GPU VA heap has no free block that large "
                   "(util_vma_heap_alloc returned 0); GPU VA used 0xf83d90c0 of "
                   "0xfe000000 [0x102000000, 0x200000000), largest free block "
                   "0x200000; first va_heap failure on this device, later ones "
                   "are counted") == 0,
            "line: %s", line);
   }

   /* 2. 负向性的第一条：修后这 1058 段的根块合计要不小于 1058 × 一段的用量，也就是每
    *    段都分到了装得下的根块。退回固定 1 KiB 时合计只有 1058 KiB（挤在 17 个 64 KiB
    *    块里），小于这个数，这一条失败。
    *    对照策略那 1058 段各一整块 64 KiB、合计 66 MiB（占掉开发板余量的七成以上）只报出来 */

   printf("replay split before (64 KiB block per segment): %s, VA peak 0x%"
          PRIx64 " of 0x%" PRIx64 "\n",
          before.failed ? "VA heap exhausted" : "fits", before.peak, heap_size);
   printf("replay split after  (root sized by the segment): %s, VA peak 0x%"
          PRIx64 " of 0x%" PRIx64 "\n",
          after.failed ? "VA heap exhausted" : "fits", after.peak, heap_size);

   CHECK(after_cost >= SPLIT_SEGMENTS * (uint64_t)SPLIT_SEGMENT_BYTES,
         "post-fix 0x%" PRIx64 " bytes is less than %u segments of %u bytes",
         after_cost, SPLIT_SEGMENTS, SPLIT_SEGMENT_BYTES);
   CHECK(after_cost * 8 <= before_cost,
         "post-fix 0x%" PRIx64 " bytes is not 8x smaller than pre-fix 0x%" PRIx64,
         after_cost, before_cost);

   printf("segments: pre-fix 0x%" PRIx64 " bytes (%.1f%% of what the board had "
          "left), post-fix 0x%" PRIx64 " bytes\n",
          before_cost, 100.0 * (double)before_cost / (double)board_free, after_cost);

   /* 3. 整堆重放：同样的应用侧与复用，只换切段的做法。两遍都装得下，这里只报用量与
    *    省下的量；重放的用量比开发板少一截，见文件头 */
   CHECK(!before.failed && !after.failed,
         "the replay should fit both ways: %s / %s", before.fail_line,
         after.fail_line);
   CHECK(before.peak >= after.peak + (60ull << 20),
         "the fix should return at least 60 MiB: before 0x%" PRIx64
         " after 0x%" PRIx64, before.peak, after.peak);
   printf("replay split saving: %.1f MiB (model uses %.1f MiB, the board used "
          "%.1f MiB)\n",
          (double)(before.peak - after.peak) / (1 << 20),
          (double)before.peak / (1 << 20), (double)BOARD_USED / (1 << 20));

   /* 4. 负向性的另一条：根块本身也要不小于一段的实际用量，否则这一段就接一块 64 KiB。
    *    退回固定 1 KiB 时这一条与上面那条一起失败 */
   CHECK(panvk_split_root_bytes(SPLIT_SEGMENT_BYTES) >= SPLIT_SEGMENT_BYTES,
         "a root of %u bytes does not hold a %u-byte segment",
         panvk_split_root_bytes(SPLIT_SEGMENT_BYTES), SPLIT_SEGMENT_BYTES);
}

/*
 * 每线程 64 KiB 栈那一块 TLS 的重放。
 *
 * 开发板原文（test-backend-ops 跑完 1866 秒、7819 项 OK 之后）：
 *   panvk: out of device memory: Command pool shared TLS needs 0x98000000 bytes
 *   (align 0x200000): GPU VA heap has no free block that large ...; GPU VA used
 *   0x549d8ac0 of 0xfe000000 [0x102000000, 0x200000000), largest free block
 *   0x6a800000
 *
 * 0x98000000 = 19 个核号 × 每核 2048 个实例 × 每线程 65536 字节。每线程栈的来处是
 * 编译侧的暂存区：llama.cpp 的 mul_mat_vecq（IQ1_S／IQ1_M 的 MMQ 路径，
 * test-backend-ops 的 MUL_MAT(type_a=iq1_s…) 走这一支）把 iq1s_grid_gpu_const[2048]
 * 这张 uint 表放进局部变量，按 vec4 的 16 字节步长排是 2048 × 16 = 32768 字节；一次
 * 溢出就让 2 的幂进位成 64 KiB。修法在 pan_scratch_layout.h：元素步长取自然大小，
 * 同一个着色器变成 8192 字节、进位成 16 KiB 的栈（0x26000000 字节）。
 *
 * 这一例把开发板那个堆原样摆出来（已用 0x549d8ac0、最大空洞 0x6a800000，开发板正是
 * 靠碎片失败的：可用总量 2.65 GiB 比要的 2.4 GiB 多，但分不出连续的一块），核三件事：
 *   1. 栈的算术：64 KiB、32 KiB、16 KiB 三档乘出来各是多少字节；
 *   2. 64 KiB 那一档放不下时，分配侧按 panvk_tls_fits 先拒绝（不把整块交给分配器），
 *      诊断行写清每核实例数、核号范围与每线程栈；按开发板的最大空洞，放得下的最大一档
 *      是每线程 32 KiB，修后的 16 KiB 因此有两倍余量；
 *   3. 32 KiB 与 16 KiB 两档确实装得进那个堆的 0x6a800000 空洞。
 * 负向性由第 1、2 两组承担：栈的取整或每核实例数一变，第 1 组的三个数就不再对上
 * （0x98000000 是开发板的原文）；panvk_tls_max_stack_bytes 的进位一变（例如返回
 * 65536），第 2 组的取值与"两倍余量"都失败。
 */
/* 开发板出错时的用量与最大空洞（原文见上面引用的那一行） */
#define T490_USED         0x549d8ac0ull
#define T490_LARGEST_FREE 0x6a800000ull

#define TLS_INSTANCES_PER_CORE 2048u
#define TLS_CORE_ID_RANGE      19u

/* 三种每线程栈：开发板那次 64 KiB、改动之前的着色器 32 KiB、改动之后 16 KiB */
#define TLS_STACK_BOARD  65536u
#define TLS_STACK_BEFORE 32768u
#define TLS_STACK_FIXED  16384u

static void
test_replay_stack_64k(void)
{
   const uint64_t heap_size = BOARD_VA_END - BOARD_VA_START;
   const uint64_t board_size =
      panvk_tls_total_size(TLS_STACK_BOARD, TLS_INSTANCES_PER_CORE,
                           TLS_CORE_ID_RANGE);
   const uint64_t before_size =
      panvk_tls_total_size(TLS_STACK_BEFORE, TLS_INSTANCES_PER_CORE,
                           TLS_CORE_ID_RANGE);
   const uint64_t fixed_size =
      panvk_tls_total_size(TLS_STACK_FIXED, TLS_INSTANCES_PER_CORE,
                           TLS_CORE_ID_RANGE);

   /* 1. 栈的算术与开发板的请求逐字节相同 */
   CHECK(board_size == 0x98000000ull, "64 KiB stack: 0x%" PRIx64,
         board_size);

   printf("64 KiB stack: %u instances x %u core ids x %u bytes = 0x%" PRIx64
          " bytes; 32 KiB -> 0x%" PRIx64 ", 16 KiB -> 0x%" PRIx64 "\n",
          TLS_INSTANCES_PER_CORE, TLS_CORE_ID_RANGE, TLS_STACK_BOARD,
          board_size, before_size, fixed_size);

   /* 开发板那个堆：已用 0x549d8ac0、最大空洞 0x6a800000、其余空间碎成一块更小的。
    * 摆法：占住已用量里除一块 64 KiB 之外的部分，整段占住剩下的空间，再把其中
    * 0x6a800000 那一块与最后剩下的一块放掉，两块之间隔着那 64 KiB（相邻的空闲块在
    * 释放时会连成一块，最大空洞就不是开发板那个数了）。
    * 这几笔的地址对齐取 16 字节：VA 堆只要求请求自己的对齐，按页对齐反而会在
    * 0x549d8ac0 这种收尾上留下空隙，已用量就对不上开发板了 */
   struct util_vma_heap heap;

   util_vma_heap_init(&heap, BOARD_VA_START, heap_size);

   const uint64_t used_lo = T490_USED - SZ_SLAB;
   const uint64_t used = util_vma_heap_alloc(&heap, used_lo, 16);
   const uint64_t big = util_vma_heap_alloc(&heap, T490_LARGEST_FREE, 16);
   const uint64_t barrier = util_vma_heap_alloc(&heap, SZ_SLAB, 16);
   const uint64_t rest_size = heap.free_size;
   const uint64_t rest = util_vma_heap_alloc(&heap, rest_size, 16);

   CHECK(used && big && barrier && rest && rest_size < board_size &&
            T490_LARGEST_FREE < board_size,
         "the board's heap does not fit the replay: used 0x%" PRIx64
         " largest 0x%" PRIx64 " rest 0x%" PRIx64,
         T490_USED, T490_LARGEST_FREE, rest_size);

   util_vma_heap_free(&heap, big, T490_LARGEST_FREE);
   util_vma_heap_free(&heap, rest, rest_size);

   const uint64_t used_now = heap_size - heap.free_size;
   const uint64_t largest_now = util_vma_heap_get_max_free_continuous_size(&heap);

   CHECK(used_now == T490_USED, "replay uses 0x%" PRIx64 ", board 0x%" PRIx64,
         used_now, T490_USED);
   CHECK(largest_now == T490_LARGEST_FREE,
         "replay largest free block 0x%" PRIx64 ", board 0x%" PRIx64,
         largest_now, T490_LARGEST_FREE);

   printf("board heap replay: 0x%" PRIx64 " bytes used, largest free block 0x%"
          PRIx64 ", 0x%" PRIx64 " bytes free in total\n",
          used_now, largest_now, heap.free_size);

   /* 2. 64 KiB 那一档：策略先拒绝，整块不再交给分配器。放得下的最大一档是 32 KiB，
    *    修后的 16 KiB 因此有两倍余量 */
   CHECK(!panvk_tls_fits(board_size, largest_now),
         "0x%" PRIx64 " bytes should not fit a 0x%" PRIx64 " block", board_size,
         largest_now);
   CHECK(panvk_tls_fits(fixed_size, largest_now),
         "0x%" PRIx64 " bytes does not fit a 0x%" PRIx64 " block", fixed_size,
         largest_now);

   const uint32_t max_stack = panvk_tls_max_stack_bytes(
      TLS_INSTANCES_PER_CORE, TLS_CORE_ID_RANGE, largest_now);

   CHECK(max_stack == TLS_STACK_BEFORE,
         "the largest affordable stack is %u bytes, want %u", max_stack,
         TLS_STACK_BEFORE);
   CHECK(max_stack >= 2 * TLS_STACK_FIXED,
         "the fixed 16 KiB stack leaves less than 2x headroom: %u", max_stack);
   CHECK(panvk_tls_total_size(max_stack, TLS_INSTANCES_PER_CORE,
                              TLS_CORE_ID_RANGE) <= largest_now,
         "the reported stack %u does not fit the block it was derived from",
         max_stack);

   char line[PANVK_REFUSAL_LINE_MAX];

   int refusal_len = panvk_tls_format_refusal(
      line, sizeof(line), TLS_STACK_BOARD, TLS_INSTANCES_PER_CORE,
      TLS_CORE_ID_RANGE, TLS_STACK_BEFORE, board_size, largest_now);

   /* 截断时下面的逐段比对会失败，但看不出是长度问题，先单独核一次 */
   CHECK(refusal_len > 0 && (size_t)refusal_len < sizeof(line),
         "the refusal line is truncated: %d bytes, buffer %u", refusal_len,
         (unsigned)sizeof(line));
   CHECK(strstr(line, "Command pool shared TLS needs 0x98000000 bytes") &&
            strstr(line, "2048 instances per core") &&
            strstr(line, "x 19 core ids") &&
            strstr(line, "x 65536 bytes per thread") &&
            strstr(line, "32768 bytes") &&
            strstr(line, "largest free block is 0x6a800000 bytes"),
         "refusal line: %s", line);
   printf("refusal line: %s\n", line);

   /* 3. 32 KiB（改动之前的着色器）与 16 KiB（修后）两档在那个空洞里都装得下。
    *    两遍各用一个新堆，前一遍的分配不占后一遍的地址 */
   {
      struct util_vma_heap h;

      util_vma_heap_init(&h, BOARD_VA_START, heap_size);
      util_vma_heap_alloc(&h, T490_USED, 16);
      CHECK(util_vma_heap_alloc(&h, before_size, 16) != 0,
            "the pre-fix 32 KiB stack does not fit the board's heap: 0x%" PRIx64,
            before_size);
      util_vma_heap_finish(&h);

      util_vma_heap_init(&h, BOARD_VA_START, heap_size);
      util_vma_heap_alloc(&h, T490_USED, 16);
      const uint64_t got = util_vma_heap_alloc(&h, fixed_size, 16);

      CHECK(got != 0, "the fixed 16 KiB stack does not fit: 0x%" PRIx64,
            fixed_size);
      printf("board heap replay: 0x%" PRIx64 " bytes used, then the 16 KiB stack "
             "block 0x%" PRIx64 " at 0x%" PRIx64 "\n", T490_USED, fixed_size,
             got);
      util_vma_heap_finish(&h);
   }

   /* 64 KiB 那一档在同一个堆上确实失败，与开发板的原文一致（对照） */
   {
      struct util_vma_heap h;

      util_vma_heap_init(&h, BOARD_VA_START, heap_size);
      util_vma_heap_alloc(&h, T490_USED, 16);
      util_vma_heap_alloc(&h, T490_LARGEST_FREE, 16);
      CHECK(util_vma_heap_alloc(&h, board_size, 16) == 0,
            "0x%" PRIx64 " bytes should not be allocatable here", board_size);
      util_vma_heap_finish(&h);
   }

   util_vma_heap_finish(&heap);
}

/* 页错误地址 0x1fb000000（包 30.26.1214.2106，切片 CMP-AI-BENCH:backend-ops）
 * 那一侧的重放：按开发板的参数把 TLS 与 WLS 两块的大小与按核分区在主机上算一遍，
 * 核「0x1fb000000 这块页是谁的块尾」。
 *
 * 开发板实测（2026-12-14，CMP-AI-BENCH 的
 * backend-ops，ops-klog.txt 第 1329 行起）：内核驱动报 AS7（vm 19）在
 * 0x1fb000000 上一次 load-store 写页错误、核 18（着色器），并说明这一页在记录
 * 窗口里没有映射；0x1fb000900 是同一种形状的另一个地址（同一页，线程槽 144）。
 * 两个都在堆里、堆的区间是 [0x102000000, 0x200000000)。
 *
 * 本组是**自洽检查，不是复现**：基址由「页错误地址 - 块大小」反推，`end == 0x1fb000000`
 * 与「核号 19」都是这一步构造出来的，板上并没有量到基址。它的用处是把「块尾正好是
 * 该地址」这一形状与三种块尺寸的换算固定下来——stride、每核实例数、核号范围、packed
 * 布局里谁是核号谁是栈偏移，这几处任何一处改坏，这里都会红。
 *
 * 本组用这三种块摆一遍：16 KiB 栈的 TLS（0x26000000，本单修后）、32 KiB 栈的
 * TLS（0x4c000000，按 32 KiB 栈分配时的块）、32 KiB 共享内存的 WLS（0x980000）。
 * 三种都满足「18 号核的分区正好到 0x1fb000000」（块尾），换一种块大小就是另一个
 * 基址——所以光凭页错误地址定不了是哪一块，要靠 RK_VK_TESS_DIAG=1 的 diag 行报出来
 * 的区间（下一轮上板要看的就是那两行）。
 *
 * 算出的核号与 klog 的 core 18 差一，两者不矛盾：内核报的 `core 18` 是发出那次访存的
 * 硬件核；18 号核的分区是 [base + 18s, base + 19s)，它的栈偏移走满一整栈（o = s）就
 * 落在 base + 19s，正是块尾——而 packed 布局把同一地址也算成「19 号分区的第 0 字节」。
 * 也就是说「核 18 的第一个越界字节」与「核 19 的第 0 字节」在这个换算里是同一个地址：
 * 换算只能定形状，定不了是哪一块，也分不出「少一个核号的分区」与「分区内偏移超出整栈」
 * 这两种来历。要在主机上分开这两者，需要板上的 diag 行报出块区间与每线程栈。
 */
static void
test_replay_page_fault(void)
{
   const uint64_t fault = 0x1fb000000ull;
   const uint64_t tls_fixed =
      panvk_tls_total_size(TLS_STACK_FIXED, TLS_INSTANCES_PER_CORE,
                           TLS_CORE_ID_RANGE);
   const uint64_t tls_before =
      panvk_tls_total_size(TLS_STACK_BEFORE, TLS_INSTANCES_PER_CORE,
                            TLS_CORE_ID_RANGE);
   const uint32_t wls_size = 32768;
   const uint32_t wls_instances = 16;
   const uint64_t wls_total =
      panvk_wls_total_size(wls_size, wls_instances, TLS_CORE_ID_RANGE);

   CHECK(tls_fixed == 0x26000000ull && tls_before == 0x4c000000ull,
         "TLS blocks 0x%" PRIx64 " / 0x%" PRIx64, tls_fixed, tls_before);
   CHECK(wls_total == 0x980000ull, "WLS block 0x%" PRIx64, wls_total);

   /* 1. TLS 一侧：块尾正好是 0x1fb000000 时，18 号核（核号范围的最后一个）的
    *    分区结束在块尾；页错误落在块尾之后的第一个字节，按 packed 布局换算就是
    *    「核号 19、栈偏移 0、线程槽 0」——核号范围只有 0..18。换一档每线程栈，
    *    块基址变、块尾不变，页内偏移都是 0 / 0x900 */
   struct {
      uint32_t stack;
      uint64_t size;
   } tls_cases[] = {
      {TLS_STACK_FIXED, tls_fixed},
      {TLS_STACK_BEFORE, tls_before},
   };

   for (unsigned i = 0; i < sizeof(tls_cases) / sizeof(tls_cases[0]); i++) {
      const uint64_t base = fault - tls_cases[i].size;
      uint64_t start, end;
      struct panvk_tls_location loc;

      panvk_tls_core_region(base, tls_cases[i].stack, TLS_INSTANCES_PER_CORE,
                            18, &start, &end);
      CHECK(end == fault,
            "core 18 of the 0x%" PRIx64 " block ends at 0x%" PRIx64
            ", want 0x%" PRIx64, tls_cases[i].size, end, fault);
      CHECK(start >= base && start < end,
            "core 18 [0x%" PRIx64 ", 0x%" PRIx64 ")", start, end);

      CHECK(panvk_tls_locate(base, fault, tls_cases[i].stack,
                             TLS_INSTANCES_PER_CORE, &loc) &&
               loc.core == 19 && loc.stack_offset == 0 && loc.thread == 0,
            "fault 0x%" PRIx64 " of the 0x%" PRIx64 " block: core %" PRIu64
            ", stack offset %" PRIu64 ", thread %" PRIu64,
            fault, tls_cases[i].size, loc.core, loc.stack_offset, loc.thread);

      /* 上一轮那个地址：同一块、同一栈偏移，线程槽 144 */
      CHECK(panvk_tls_locate(base, 0x1fb000900ull, tls_cases[i].stack,
                             TLS_INSTANCES_PER_CORE, &loc) &&
               loc.core == 19 && loc.stack_offset == 0 && loc.thread == 144,
            "fault 0x1fb000900 of the 0x%" PRIx64 " block: core %" PRIu64
            ", stack offset %" PRIu64 ", thread %" PRIu64,
            tls_cases[i].size, loc.core, loc.stack_offset, loc.thread);

      printf("TLS 0x%" PRIx64 " bytes at 0x%" PRIx64 ": core 18 [0x%" PRIx64
             ", 0x%" PRIx64 "), page 0x%" PRIx64 " is one partition past the "
             "last core id\n",
             tls_cases[i].size, base, start, end, fault);
   }

   /* 2. WLS 一侧：同样的口径。少一个核号（18 个分区）的块过不了覆盖核对，
    *    18 号核的分区起点正好是块尾——与页错误的地址形状相同 */
   {
      const uint64_t base = fault - wls_total;
      const uint64_t short_total =
         panvk_wls_core_stride(wls_size, wls_instances) * 18ull;
      uint64_t start, end;
      struct panvk_wls_location loc;

      panvk_wls_core_region(base, wls_size, wls_instances, 18, &start, &end);
      CHECK(end == fault, "core 18 of the WLS block ends at 0x%" PRIx64, end);
      const uint64_t full_start = start, full_end = end;
      CHECK(panvk_wls_layout_covers(wls_total, wls_size, wls_instances,
                                    TLS_CORE_ID_RANGE),
            "the 0x%" PRIx64 " WLS block does not cover its own layout",
            wls_total);
      CHECK(!panvk_wls_layout_covers(short_total, wls_size, wls_instances,
                                     TLS_CORE_ID_RANGE),
            "an 18 core id WLS block covers a 19 core id layout");

      panvk_wls_core_region(fault - short_total, wls_size, wls_instances, 18,
                            &start, &end);
      CHECK(start == fault,
            "core 18 of the short WLS block starts at 0x%" PRIx64, start);

      CHECK(panvk_wls_locate(base, fault, wls_size, wls_instances, &loc) &&
               loc.core == 19 && loc.instance == 0 && loc.inner == 0,
            "WLS fault 0x%" PRIx64 ": core %" PRIu64 ", instance %" PRIu64
            ", offset 0x%" PRIx64, fault, loc.core, loc.instance, loc.inner);
      CHECK(panvk_wls_locate(base, 0x1fb000900ull, wls_size, wls_instances,
                             &loc) && loc.core == 19 && loc.inner == 0x900,
            "WLS fault 0x1fb000900: core %" PRIu64 ", offset 0x%" PRIx64,
            loc.core, loc.inner);

      printf("WLS 0x%" PRIx64 " bytes at 0x%" PRIx64 ": core 18 [0x%" PRIx64
             ", 0x%" PRIx64 "); the first page past it is 0x%" PRIx64
             ", and a block of 18 core ids would end there\n",
             wls_total, base, full_start, full_end, fault);
   }

   /* 3. 分配侧的覆盖核对：整块装得下按描述符排出的布局，半块装不下。这正是本单
    *    两轮在做的事（一处只抬了编码、没抬分配时，块就装不下） */
   CHECK(panvk_tls_layout_covers(tls_fixed,
                                 panvk_tls_stack_shift(TLS_STACK_FIXED - 1),
                                 TLS_INSTANCES_PER_CORE, TLS_CORE_ID_RANGE),
         "the 0x%" PRIx64 " TLS block does not cover a stack just under 16 KiB",
         tls_fixed);
   CHECK(!panvk_tls_layout_covers(tls_fixed / 2,
                                  panvk_tls_stack_shift(TLS_STACK_BEFORE - 1),
                                  TLS_INSTANCES_PER_CORE, TLS_CORE_ID_RANGE),
         "half the TLS block covers a 32 KiB stack");

   /* 4. 开发板那个堆上的分配：先占住那次已用的 0x549d8ac0，再要 16 KiB 栈的
    *    TLS 块。块落在堆里（顶向下分配），各核分区都在块内，18 号核的分区正好
    *    到块尾 */
   {
      struct util_vma_heap heap;
      const uint64_t heap_size = BOARD_VA_END - BOARD_VA_START;

      util_vma_heap_init(&heap, BOARD_VA_START, heap_size);
      CHECK(util_vma_heap_alloc(&heap, T490_USED, 16) != 0,
            "the board's used 0x%" PRIx64 " does not fit its heap", T490_USED);

      const uint64_t got = util_vma_heap_alloc(&heap, tls_fixed, 16);

      CHECK(got != 0, "the 0x%" PRIx64 " TLS block does not fit", tls_fixed);
      CHECK(got >= BOARD_VA_START && got + tls_fixed <= BOARD_VA_END,
            "the TLS block [0x%" PRIx64 ", 0x%" PRIx64 ") leaves the heap", got,
            got + tls_fixed);

      uint64_t start, end;

      panvk_tls_core_region(got, TLS_STACK_FIXED, TLS_INSTANCES_PER_CORE, 18,
                            &start, &end);
      CHECK(start >= got && end <= got + tls_fixed,
            "core 18 [0x%" PRIx64 ", 0x%" PRIx64 ") outside the block at 0x%"
            PRIx64, start, end, got);
      CHECK(end == got + tls_fixed,
            "core 18 ends at 0x%" PRIx64 ", the block ends at 0x%" PRIx64, end,
            got + tls_fixed);

      /* 同一尺寸再要一次拿到的是另一块（池里的块按命令池保留，不重复发同一块） */
      CHECK(util_vma_heap_alloc(&heap, tls_fixed, 16) != got,
            "the replay handed out the same TLS block twice");

      printf("board heap replay: 0x%" PRIx64 " bytes for the TLS block at 0x%"
             PRIx64 "; core 18 [0x%" PRIx64 ", 0x%" PRIx64 ")\n", tls_fixed,
             got, start, end);

      util_vma_heap_finish(&heap);
   }
}

/* ---- 独立数据 VA 堆（as.data_heap）按需扩窗：T490 test-backend-ops 的
 * MUL_MAT(q4_0, f32, m=16, n=8400000, k=32, nr=[2,1]) 场景 ----
 * 首窗 [4 GiB, 8 GiB)（可用堆 [4 GiB + 32 MiB, 8 GiB) = 0xfe000000 = 4064 MiB）
 * 里内部对象（WLS/TLS/priv_bo 等同窗对象）先占 0xc4247240（3.065 GiB），随后
 * 应用两次 vkAllocateMemory：src1 = 2.003 GiB（0x80350000）、dst = 1.001 GiB
 * （0x40164000）。修复前两次都从首窗 as.heap 取，2.003 GiB 必报 VA_HEAP OOM；
 * 修复后普通应用内存走 data_heap，首次分配按需向 kmod 要一个 4 GiB 数据窗，
 * 两次分配都落在数据窗里；内部对象仍严格留在首 4 GiB 窗内。 */
#define DATA_WIN_SIZE   0x100000000ull
#define AS_WIN_BASE     0x100000000ull
#define AS_WIN_START    0x102000000ull  /* 4 GiB + 32 MiB：首窗可用堆下界 */
#define AS_WIN_END      0x200000000ull  /* 8 GiB：首窗上界 */
#define AS_WIN_HEAP     (AS_WIN_END - AS_WIN_START) /* 0xfe000000 */
#define OPS_USED        0xc4247240ull   /* 已占 3.065 GiB */
#define OPS_SRC1        0x80350000ull   /* 2.003 GiB */
#define OPS_DST         0x40164000ull   /* 1.001 GiB */

struct fake_win_grow {
   uint64_t next;
   uint32_t calls;
   uint32_t max_calls;   /* 非 0：超过这个次数后回失败 */
   bool unsupported;
   bool fail;            /* true：每次都回 EXHAUSTED（-2），仍计数尝试次数 */
};

static int
fake_grow_window(void *data, uint64_t *out_start, uint64_t *out_size)
{
   struct fake_win_grow *g = data;

   if (g->unsupported)
      return PANVK_DATA_WINDOW_UNSUPPORTED;
   g->calls++;
   if (g->fail || (g->max_calls && g->calls > g->max_calls))
      return -2;
   *out_start = g->next;
   *out_size = DATA_WIN_SIZE;
   g->next += DATA_WIN_SIZE;
   return 0;
}

static void
test_data_heap_backend_ops(void)
{
   const uint64_t align = 2ull << 20; /* pan_choose_gpu_va_alignment 对 2 GiB 档给 2 MiB */
   struct util_vma_heap internal, old_heap, data_heap;
   struct panvk_data_heap data = {0};
   struct fake_win_grow g = { .next = AS_WIN_END };

   /* 首窗的区间是 [4 GiB, 8 GiB) 整窗，堆只用 [4 GiB + 32 MiB, 8 GiB)：不含窗
    * 下界保留的 32 MiB，整窗落在一个 4 GiB 对齐窗口里、不跨 4 GiB 边界 */
   CHECK(AS_WIN_BASE == 0x100000000ull && AS_WIN_END == 0x200000000ull &&
            (AS_WIN_BASE % DATA_WIN_SIZE) == 0 &&
            (AS_WIN_END % DATA_WIN_SIZE) == 0,
         "first-window bounds are not 4 GiB aligned");

   util_vma_heap_init(&internal, AS_WIN_START, AS_WIN_HEAP);
   const uint64_t used_va = util_vma_heap_alloc(&internal, OPS_USED, align);

   CHECK(used_va != 0, "the 3.065 GiB internal usage does not fit the first window");
   CHECK(used_va >= AS_WIN_BASE && used_va + OPS_USED <= AS_WIN_END,
         "internal object [0x%" PRIx64 ", 0x%" PRIx64 ") leaves the first 4 GiB window",
         used_va, used_va + OPS_USED);

   /* 修复前：同样从首窗取 2.003 GiB，剩余不足 → VA_HEAP OOM */
   util_vma_heap_init(&old_heap, AS_WIN_START, AS_WIN_HEAP);
   CHECK(util_vma_heap_alloc(&old_heap, OPS_USED, align) == used_va,
         "old-heap replica placed the internal usage elsewhere");
   CHECK(util_vma_heap_alloc(&old_heap, OPS_SRC1, align) == 0,
         "before the fix 2.003 GiB should not fit a 4064 MiB window after 3.065 GiB");
   struct panvk_va_stats old_st = {
      .start = AS_WIN_START,
      .size = AS_WIN_HEAP,
      .used = AS_WIN_HEAP - old_heap.free_size,
      .largest_free = util_vma_heap_get_max_free_continuous_size(&old_heap),
   };
   char old_line[512];

   panvk_format_alloc_failure(old_line, sizeof(old_line), PANVK_ALLOC_FAIL_VA_HEAP,
                              "vkAllocateMemory", OPS_SRC1, align, 0, &old_st);
   CHECK(strstr(old_line, "vkAllocateMemory needs 0x80350000 bytes") &&
            strstr(old_line, "GPU VA heap has no free block that large") &&
            strstr(old_line, "first va_heap failure on this device"),
         "old diagnostic: %s", old_line);
   printf("backend-ops before fix: 0x%" PRIx64 " + 0x%" PRIx64
          " in the first window -> VA_HEAP OOM (largest free 0x%" PRIx64 ")\n",
          OPS_USED, OPS_SRC1, old_st.largest_free);
   util_vma_heap_finish(&old_heap);

   /* 修复后：data_heap 建成空堆；首次分配触发一个按需 4 GiB 数据窗 */
   util_vma_heap_init(&data_heap, 0, 0);
   uint32_t grown = 0;
   const uint64_t src1 = panvk_data_va_alloc(&data_heap, &data, OPS_SRC1,
                                             align, fake_grow_window, &g,
                                             &grown);
   CHECK(src1 != 0, "2.003 GiB data allocation failed after growing a window");
   CHECK(grown == 1 && g.calls == 1 && data.windows == 1 &&
            data.window_start[0] == AS_WIN_END &&
            data.window_size[0] == DATA_WIN_SIZE &&
            data.size == PANVK_AS_DATA_WINDOW_USABLE,
         "grow was not triggered as expected: grown %u calls %u windows %u start 0x%"
         PRIx64, grown, g.calls, data.windows, data.window_start[0]);
   CHECK(src1 >= AS_WIN_END && src1 + OPS_SRC1 <= AS_WIN_END + DATA_WIN_SIZE,
         "src1 [0x%" PRIx64 ", 0x%" PRIx64 ") is outside the data window",
         src1, src1 + OPS_SRC1);

   const uint64_t dst = panvk_data_va_alloc(&data_heap, &data, OPS_DST, align,
                                            fake_grow_window, &g, &grown);
   CHECK(dst != 0, "1.001 GiB data allocation failed");
   CHECK(grown == 0 && g.calls == 1 && data.windows == 1,
         "1.001 GiB should fit the window opened for 2.003 GiB: grown %u calls %u "
         "windows %u", grown, g.calls, data.windows);
   CHECK(dst >= AS_WIN_END && dst + OPS_DST <= AS_WIN_END + DATA_WIN_SIZE &&
            dst != src1,
         "dst [0x%" PRIx64 ", 0x%" PRIx64 ") is outside the data window",
         dst, dst + OPS_DST);
   CHECK(src1 + OPS_SRC1 <= dst || dst + OPS_DST <= src1,
         "the two data allocations overlap: [0x%" PRIx64 ", +0x%" PRIx64 ") and "
         "[0x%" PRIx64 ", +0x%" PRIx64 ")", src1, OPS_SRC1, dst, OPS_DST);
   CHECK(panvk_data_va_contains(&data, src1, OPS_SRC1) &&
            panvk_data_va_contains(&data, dst, OPS_DST) &&
            !panvk_data_va_contains(&data, used_va, OPS_USED),
         "data heap does not route its own addresses back to data_heap");

   /* 内部同窗对象仍在首 4 GiB 窗内，没有因为数据堆扩窗被挪出或跨边界 */
   CHECK(used_va >= AS_WIN_BASE && used_va + OPS_USED <= AS_WIN_END &&
            (used_va / DATA_WIN_SIZE) == (AS_WIN_BASE / DATA_WIN_SIZE),
         "internal object [0x%" PRIx64 ", 0x%" PRIx64 ") crosses the 4 GiB boundary",
         used_va, used_va + OPS_USED);
   CHECK(data.peak == OPS_SRC1 + OPS_DST,
         "data heap peak 0x%" PRIx64 ", expected 0x%" PRIx64, data.peak,
         OPS_SRC1 + OPS_DST);

   /* 完整统计格式化：用生产同一份 panvk_va_stats_fill_data 从状态与堆填
    * data_* 四字段（不再手工摆字段），诊断行把 as.heap 与 data_heap 分开写 */
   struct panvk_va_stats st = {0};
   char line[512];

   st.start = AS_WIN_START;
   st.size = AS_WIN_HEAP;
   st.used = OPS_USED;
   st.largest_free = 0;
   panvk_va_stats_fill_data(&st, &data, &data_heap);
   CHECK(st.data_windows == 1 && st.data_size == PANVK_AS_DATA_WINDOW_USABLE &&
            st.data_used == OPS_SRC1 + OPS_DST &&
            st.data_largest_free ==
               util_vma_heap_get_max_free_continuous_size(&data_heap),
         "fill_data stats: windows %u size 0x%" PRIx64 " used 0x%" PRIx64
         " largest 0x%" PRIx64, st.data_windows, st.data_size, st.data_used,
         st.data_largest_free);

   panvk_format_alloc_failure(line, sizeof(line), PANVK_ALLOC_FAIL_VA_HEAP,
                              "vkAllocateMemory", OPS_SRC1, align, 0, &st);
   char data_seg[192];

   snprintf(data_seg, sizeof(data_seg),
            "; data VA heap used 0x%" PRIx64 " of 0x%" PRIx64
            " (1 window(s)), largest free 0x%" PRIx64,
            st.data_used, st.data_size, st.data_largest_free);
   CHECK(strstr(line, "GPU VA used 0xc4247240 of 0xfe000000") != NULL &&
            strstr(line, data_seg) != NULL,
         "data-heap diagnostic line: %s", line);

   /* 释放复用：回 data_heap 后可以再分配回来，已用量归零 */
   util_vma_heap_free(&data_heap, src1, OPS_SRC1);
   util_vma_heap_free(&data_heap, dst, OPS_DST);
   CHECK(data.size - data_heap.free_size == 0,
         "data heap still has 0x%" PRIx64 " bytes used after freeing both",
         data.size - data_heap.free_size);
   printf("backend-ops after fix: 0x%" PRIx64 " + 0x%" PRIx64 " in data windows "
          "[0x%" PRIx64 ", 0x%" PRIx64 "); internal 0x%" PRIx64
          " stays in first window [0x%" PRIx64 ", 0x%" PRIx64 ")\n",
          OPS_SRC1, OPS_DST, AS_WIN_END, AS_WIN_END + DATA_WIN_SIZE, OPS_USED,
          AS_WIN_BASE, AS_WIN_END);

   util_vma_heap_finish(&internal);
   util_vma_heap_finish(&data_heap);
}

/* 数据堆多个窗、窗用尽、退路（kmod 回 UNSUPPORTED 回退 as.heap）与上报容量 */
static void
test_data_heap_limits(void)
{
   struct util_vma_heap data_heap;
   struct panvk_data_heap data = {0};
   struct fake_win_grow g = { .next = AS_WIN_END };
   const uint64_t chunk = 3ull * 1024 * 1024 * 1024; /* 3 GiB：每窗只放得下一个 */

   util_vma_heap_init(&data_heap, 0, 0);
   uint64_t addrs[PANVK_AS_DATA_WINDOW_MAX + 1] = {0};
   for (unsigned i = 0; i < PANVK_AS_DATA_WINDOW_MAX; i++) {
      uint32_t grown = 0;
      addrs[i] = panvk_data_va_alloc(&data_heap, &data, chunk, 4096,
                                     fake_grow_window, &g, &grown);
      CHECK(addrs[i] != 0 && grown == 1, "3 GiB data alloc %u failed", i);
      CHECK(data.windows == i + 1, "data windows %u, expected %u", data.windows, i + 1);
   }
   CHECK(g.calls == PANVK_AS_DATA_WINDOW_MAX &&
            data.size ==
               (uint64_t)PANVK_AS_DATA_WINDOW_MAX * PANVK_AS_DATA_WINDOW_USABLE,
         "data heap grew %u windows, size 0x%" PRIx64, g.calls, data.size);
   /* 第 5 个 3 GiB：窗数封顶，不再向 kmod 申请，返回 0 让调用方回退 as.heap */
   uint32_t grown = 0;
   CHECK(panvk_data_va_alloc(&data_heap, &data, chunk, 4096, fake_grow_window,
                             &g, &grown) == 0,
         "a 5th data window should be refused");
   CHECK(grown == 0 && g.calls == PANVK_AS_DATA_WINDOW_MAX && data.windows == 4,
         "no grow should happen past the cap: calls %u windows %u", g.calls,
         data.windows);
   /* 所有数据窗互不重叠且 4 GiB 对齐 */
   for (unsigned i = 0; i < data.windows; i++) {
      CHECK((data.window_start[i] % DATA_WIN_SIZE) == 0,
            "data window %u start 0x%" PRIx64 " is not 4 GiB aligned", i,
            data.window_start[i]);
      for (unsigned j = i + 1; j < data.windows; j++)
         CHECK(data.window_start[i] + data.window_size[i] <= data.window_start[j] ||
                  data.window_start[j] + data.window_size[j] <= data.window_start[i],
               "data windows %u and %u overlap", i, j);
   }
   printf("data heap cap: %u windows of 0x%" PRIx64 " usable bytes = 0x%" PRIx64
          " bytes; 5th 3 GiB allocation refused -> fallback as.heap\n",
          data.windows, PANVK_AS_DATA_WINDOW_USABLE, data.size);
   for (unsigned i = 0; i < data.windows; i++)
      util_vma_heap_free(&data_heap, addrs[i], chunk);
   CHECK(data.size - data_heap.free_size == 0, "data heap leaked after freeing");
   util_vma_heap_finish(&data_heap);

   /* 退路模式（kmod 回 UNSUPPORTED）：数据堆不可用，unsupported 记下，之后不再
    * 问 kmod；调用方回退走 as.heap（首窗按原行为可分配） */
   struct util_vma_heap as_heap;
   struct panvk_data_heap fb = {0};
   struct fake_win_grow ug = { .next = AS_WIN_END, .unsupported = true };

   util_vma_heap_init(&data_heap, 0, 0);
   util_vma_heap_init(&as_heap, AS_WIN_START, AS_WIN_HEAP);
   const uint64_t fallback =
      panvk_data_va_alloc(&data_heap, &fb, 0x100000, 4096, fake_grow_window,
                          &ug, &grown);
   CHECK(fallback == 0 && fb.unsupported && fb.windows == 0,
         "unsupported grow should leave the data heap empty");
   /* 回退 as.heap（与原行为相同） */
   const uint64_t from_as = util_vma_heap_alloc(&as_heap, 0x100000, 4096);
   CHECK(from_as >= AS_WIN_START && from_as + 0x100000 <= AS_WIN_END,
         "fallback as.heap allocation is outside the first window");
   const uint32_t calls_before = ug.calls;
   CHECK(panvk_data_va_alloc(&data_heap, &fb, 0x100000, 4096,
                             fake_grow_window, &ug, &grown) == 0 &&
            fb.unsupported && ug.calls == calls_before,
         "unsupported data heap must not ask kmod again");
   printf("data heap fallback: UNSUPPORTED sets unsupported=%d, as.heap fallback "
          "at 0x%" PRIx64 "\n", (int)fb.unsupported, from_as);
   util_vma_heap_finish(&as_heap);
   util_vma_heap_finish(&data_heap);

   /* 扩窗失败退避：EXHAUSTED 一次后下一次分配不再调 grow；退避计数 1→3→7
    * 递增，恢复成功后清零并正常用数据窗 */
   {
      struct util_vma_heap th;
      struct panvk_data_heap td = {0};
      struct fake_win_grow fg = { .next = AS_WIN_END, .fail = true };
      uint32_t tgrown = 0;

      util_vma_heap_init(&th, 0, 0);
      CHECK(panvk_data_va_alloc(&th, &td, 0x100000, 4096, fake_grow_window,
                                &fg, &tgrown) == 0,
            "exhausted grow should fail the data allocation");
      CHECK(fg.calls == 1 && td.grow_failures == 1 && td.grow_skip == 1 &&
               td.windows == 0,
            "first failure: calls %u failures %u skip %u", fg.calls,
            td.grow_failures, td.grow_skip);
      /* 退避中的下一次分配：不调 grow */
      CHECK(panvk_data_va_alloc(&th, &td, 0x100000, 4096, fake_grow_window,
                                &fg, &tgrown) == 0,
            "allocation during backoff should fail the data heap");
      CHECK(fg.calls == 1 && td.grow_skip == 0 && td.windows == 0,
            "backoff should skip grow: calls %u skip %u", fg.calls,
            td.grow_skip);
      /* 退避期过后再试仍失败：skip 变 3，再跳过 3 次分配 */
      CHECK(panvk_data_va_alloc(&th, &td, 0x100000, 4096, fake_grow_window,
                                &fg, &tgrown) == 0,
            "retry after backoff should still fail while exhausted");
      CHECK(fg.calls == 2 && td.grow_failures == 2 && td.grow_skip == 3,
            "second failure: calls %u failures %u skip %u", fg.calls,
            td.grow_failures, td.grow_skip);
      for (unsigned i = 0; i < 3; i++)
         CHECK(panvk_data_va_alloc(&th, &td, 0x100000, 4096,
                                   fake_grow_window, &fg, &tgrown) == 0,
               "skipped allocation %u should fail the data heap", i);
      CHECK(fg.calls == 2 && td.grow_skip == 0,
            "3 skipped allocations must not call grow: calls %u skip %u",
            fg.calls, td.grow_skip);
      /* 条件恢复（别的设备释放了窗口）：下一次重试成功，退避清零 */
      fg.fail = false;
      uint64_t recovered =
         panvk_data_va_alloc(&th, &td, 0x100000, 4096, fake_grow_window, &fg,
                             &tgrown);
      CHECK(recovered != 0 && fg.calls == 3 && td.grow_failures == 0 &&
               td.grow_skip == 0 && td.windows == 1 && tgrown == 1,
            "recovery: addr 0x%" PRIx64 " calls %u failures %u skip %u windows %u",
            recovered, fg.calls, td.grow_failures, td.grow_skip, td.windows);
      printf("data heap backoff: EXHAUSTED throttled grow calls (1 -> skip 1 -> "
             "1 -> skip 3 -> 1), recovery at 0x%" PRIx64 "\n", recovered);
      util_vma_heap_finish(&th);
   }

   /* memoryHeaps[0].size 上限（单设备最大可达 VA）：有扩窗能力时整窗模式
    * ~20 GiB 不截断 9169 MiB；无扩窗能力（无预留入口/回调缺失）按单首窗
    * 4064 MiB；退路单窗模式 [1 GiB, 4 GiB) 3 GiB 截到 3 GiB */
   const uint64_t full_win_cap =
      panvk_va_heap_cap(4ull << 30, PANVK_AS_DATA_WINDOW_MAX, true);
   CHECK(full_win_cap == (4ull << 30) - (32ull << 20) +
                             (uint64_t)PANVK_AS_DATA_WINDOW_MAX * (4ull << 30),
         "full-window cap 0x%" PRIx64, full_win_cap);
   CHECK(full_win_cap >= 9169ull * 1024 * 1024,
         "full-window cap 0x%" PRIx64 " is below the 9169 MiB heap", full_win_cap);
   const uint64_t no_grow_cap =
      panvk_va_heap_cap(4ull << 30, PANVK_AS_DATA_WINDOW_MAX, false);
   CHECK(no_grow_cap == (4ull << 30) - (32ull << 20),
         "no-grow cap 0x%" PRIx64 ", expected 0xfe000000", no_grow_cap);
   CHECK(no_grow_cap < 9169ull * 1024 * 1024,
         "no-grow cap 0x%" PRIx64 " must clip the 9169 MiB heap", no_grow_cap);
   CHECK(panvk_va_heap_cap(3ull << 30, PANVK_AS_DATA_WINDOW_MAX, false) ==
            (3ull << 30),
         "fallback cap should be the 3 GiB single window");
   printf("heap VA cap: grow 0x%" PRIx64 ", no-grow single window 0x%" PRIx64
          ", fallback single window 0x%" PRIx64 " (reported heap <= 0x%" PRIx64
          ")\n",
          full_win_cap, no_grow_cap, (uint64_t)(3ull << 30),
          MIN2((uint64_t)9169 * 1024 * 1024, full_win_cap));
}

static void
test_format(void)
{
   struct panvk_va_stats st = {
      .start = VA_START,
      .size = VA_END - VA_START,
      .used = 0xbfe00000,
      .largest_free = 0x180000,
   };
   char line[PANVK_REFUSAL_LINE_MAX];

   panvk_format_alloc_failure(line, sizeof(line), PANVK_ALLOC_FAIL_VM_BIND,
                              "Command buffer CS pool", 0x10000, 0, -12, &st);
   CHECK(strcmp(line,
                "panvk: out of device memory: Command buffer CS pool needs "
                "0x10000 bytes (align 0x0): pan_kmod_vm_bind returned -12 "
                "(the kmod backend line above has the OS status); GPU VA used "
                "0xbfe00000 of 0xc0000000 [0x40000000, 0x100000000), largest "
                "free block 0x180000; first vm_bind failure on this device, "
                "later ones are counted") == 0,
         "line: %s", line);

   panvk_format_alloc_failure(line, sizeof(line), PANVK_ALLOC_FAIL_VA_HEAP,
                              NULL, 0x1000, 0, 0, &st);
   CHECK(strstr(line, "unnamed allocation needs 0x1000") != NULL, "line: %s",
         line);

   /* 建 BO 失败的原因行按 kmod 后端交来的原因写。后端没有给原因时如实写，不
    * 让读者去找一行可能不存在的 OS 状态；用真的 kmod 后端走出各种原因的用例
    * 在 pan_wddm_kmod_create_fail_test.c */
   const struct pan_kmod_alloc_failure no_reason = {0};

   CHECK(panvk_bo_alloc_fail_kind(&no_reason) == PANVK_ALLOC_FAIL_BO_ALLOC,
         "kind %d", (int)panvk_bo_alloc_fail_kind(&no_reason));
   CHECK(panvk_bo_alloc_fail_result(&no_reason) ==
            VK_ERROR_OUT_OF_DEVICE_MEMORY,
         "result %d", (int)panvk_bo_alloc_fail_result(&no_reason));
   panvk_format_bo_alloc_failure(line, sizeof(line), NULL, 0x1000, &no_reason,
                                 &st);
   CHECK(strcmp(line,
                "panvk: out of device memory: unnamed allocation needs 0x1000 "
                "bytes (align 0x0): pan_kmod_bo_alloc returned NULL (the kmod "
                "backend gave no reason); GPU VA used 0xbfe00000 of 0xc0000000 "
                "[0x40000000, 0x100000000), largest free block 0x180000; first "
                "bo_alloc failure on this device, later ones are counted") == 0,
         "line: %s", line);

   /* 主机分配失败单独计数，名称进汇总行 */
   CHECK(strcmp(panvk_alloc_fail_kind_name(PANVK_ALLOC_FAIL_BO_ALLOC_HOST),
                "bo_alloc_host") == 0,
         "name %s", panvk_alloc_fail_kind_name(PANVK_ALLOC_FAIL_BO_ALLOC_HOST));
}

/* ---- 应用数据的取址次序、统计填法与多台设备共用窗口池（D12-MEM-GVA） ----
 *
 * D3D12 的应用堆与 Vulkan 的 vkAllocateMemory 共用 panvk_va_alloc_app：先数据堆
 * （按需扩窗、退避），取不到再退回首窗，并交回地址来自哪本账。 */

/* 进程级窗口池的假实现：几个设备共用，池里还剩 free_windows 个空窗。回调的 data
 * 指向设备各自的 struct fake_pool_dev，经它找到共用的池。 */
struct fake_pool {
   uint64_t next;
   uint32_t free_windows;
};

struct fake_pool_dev {
   struct fake_pool *pool;
   uint32_t calls;
   uint64_t held[PANVK_AS_DATA_WINDOW_MAX];
   uint32_t n_held;
};

static int
fake_pool_grow(void *data, uint64_t *out_start, uint64_t *out_size)
{
   struct fake_pool_dev *d = data;

   d->calls++;
   if (d->pool->free_windows == 0)
      return -2; /* PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED */
   d->pool->free_windows--;
   *out_start = d->pool->next;
   *out_size = DATA_WIN_SIZE;
   d->pool->next += DATA_WIN_SIZE;
   d->held[d->n_held++] = *out_start;
   return 0;
}

/* 一台设备的地址堆状态：首窗堆、数据堆与它的策略状态 */
struct fake_as {
   struct util_vma_heap first;
   uint64_t first_size;
   uint64_t first_peak;
   struct util_vma_heap data_heap;
   struct panvk_data_heap data;
};

static void
fake_as_init(struct fake_as *as, uint64_t first_start)
{
   memset(as, 0, sizeof(*as));
   util_vma_heap_init(&as->first, first_start, AS_WIN_HEAP);
   as->first_size = AS_WIN_HEAP;
   util_vma_heap_init(&as->data_heap, 0, 0);
}

static void
fake_as_finish(struct fake_as *as)
{
   util_vma_heap_finish(&as->first);
   util_vma_heap_finish(&as->data_heap);
}

static uint64_t
fake_as_alloc_app(struct fake_as *as, uint64_t size, struct fake_pool_dev *dev,
                  enum panvk_va_heap_source *source)
{
   return panvk_va_alloc_app(&as->first, as->first_size, &as->first_peak,
                             &as->data_heap, &as->data, size, 65536,
                             fake_pool_grow, dev, NULL, source);
}

static void
test_app_alloc_order(void)
{
   struct util_vma_heap first, data_heap;
   struct panvk_data_heap data = {0};
   struct fake_win_grow g = { .next = AS_WIN_END };
   enum panvk_va_heap_source source = PANVK_VA_SOURCE_NONE;
   uint64_t first_peak = 0, a, b, c;
   uint32_t grown = 0;

   util_vma_heap_init(&first, AS_WIN_START, AS_WIN_HEAP);
   util_vma_heap_init(&data_heap, 0, 0);

   /* 1. 第一次应用分配：扩出第 1 个数据窗，地址在数据窗里，来源 DATA，首窗不动 */
   a = panvk_va_alloc_app(&first, AS_WIN_HEAP, &first_peak, &data_heap, &data,
                          0x7E30000ull, 65536, fake_grow_window, &g, &grown,
                          &source);
   CHECK(a >= AS_WIN_END && a + 0x7E30000ull <= AS_WIN_END + DATA_WIN_SIZE &&
            source == PANVK_VA_SOURCE_DATA && grown == 1 && first_peak == 0 &&
            first.free_size == AS_WIN_HEAP,
         "first application allocation: va 0x%" PRIx64 " source %d grown %u "
         "first peak 0x%" PRIx64, a, (int)source, grown, first_peak);

   /* 2. 数据窗剩下的放不下、扩窗回 EXHAUSTED：退回首窗，来源 FIRST，首窗峰值记下 */
   g.fail = true;
   c = panvk_va_alloc_app(&first, AS_WIN_HEAP, &first_peak, &data_heap, &data,
                          0xF8800000ull, 65536, fake_grow_window, &g, &grown,
                          &source);
   CHECK(c >= AS_WIN_START && c + 0xF8800000ull <= AS_WIN_END &&
            source == PANVK_VA_SOURCE_FIRST && first_peak == 0xF8800000ull &&
            data.grow_failures == 1 && grown == 0,
         "data heap exhausted: the allocation falls back to the first "
         "window: va 0x%" PRIx64 " source %d first peak 0x%" PRIx64, c,
         (int)source, first_peak);

   /* 两本账都放不下：返回 0，来源 NONE */
   b = panvk_va_alloc_app(&first, AS_WIN_HEAP, &first_peak, &data_heap, &data,
                          0xFC000000ull, 65536, fake_grow_window, &g, &grown,
                          &source);
   CHECK(b == 0 && source == PANVK_VA_SOURCE_NONE,
         "an allocation that fits neither heap fails: va 0x%" PRIx64
         " source %d", b, (int)source);
   g.fail = false;

   /* 3. 释放的分账：数据窗的段回数据堆，首窗的段回首窗 */
   {
      struct panvk_va_replay_table empty = {0};
      struct util_vma_heap pool;
      enum panvk_va_replay_class cls;

      util_vma_heap_init(&pool, 0, 0);
      CHECK(panvk_va_free_app(&first, &pool, &empty, &data_heap, &data, a,
                              0x7E30000ull, &cls) == PANVK_VA_SOURCE_DATA &&
               cls == PANVK_VA_REPLAY_CLASS_MAIN,
            "a data-window address goes back to the data heap");
      CHECK(panvk_va_free_app(&first, &pool, &empty, &data_heap, &data, c,
                              0xF8800000ull, &cls) == PANVK_VA_SOURCE_FIRST,
            "a first-window address goes back to the first-window heap");
      CHECK(first.free_size == AS_WIN_HEAP &&
               data_heap.free_size == data.size,
            "both heaps are empty again: first free 0x%" PRIx64
            " data free 0x%" PRIx64 " of 0x%" PRIx64, first.free_size,
            data_heap.free_size, data.size);
      util_vma_heap_finish(&pool);
   }

   util_vma_heap_finish(&first);
   util_vma_heap_finish(&data_heap);
}

/* 相邻的两个数据窗：util_vma_heap 会把相邻的空洞并起来，分配不能因此跨过两窗的
 * 边界（两窗是 VidMm 的两次独立预留）。每窗顶部 PANVK_AS_DATA_WINDOW_GUARD 不进堆，
 * 两窗的空洞永远隔开：第 1 窗顶部那一段把它与紧挨着的第 2 窗隔开。 */
static void
test_data_windows_never_straddle(void)
{
   struct util_vma_heap data_heap;
   struct panvk_data_heap data = {0};
   struct fake_win_grow g = { .next = AS_WIN_END };
   uint64_t big, rest[2], probe;
   uint32_t grown = 0;

   util_vma_heap_init(&data_heap, 0, 0);
   /* 第 1 窗灌进来，整窗分出去 */
   big = panvk_data_va_alloc(&data_heap, &data, PANVK_AS_DATA_WINDOW_USABLE,
                             65536, fake_grow_window, &g, &grown);
   CHECK(big == AS_WIN_END && grown == 1 &&
            data.size == PANVK_AS_DATA_WINDOW_USABLE,
         "one whole data window: va 0x%" PRIx64 " size 0x%" PRIx64, big,
         data.size);
   /* 第 2 窗紧挨着第 1 窗：分走它的顶部大半 */
   rest[0] = panvk_data_va_alloc(&data_heap, &data, 0xC0000000ull, 65536,
                                 fake_grow_window, &g, &grown);
   CHECK(rest[0] >= AS_WIN_END + DATA_WIN_SIZE && grown == 1 &&
            data.windows == 2 &&
            data.window_start[1] == AS_WIN_END + DATA_WIN_SIZE,
         "second adjacent window: va 0x%" PRIx64, rest[0]);
   /* 放掉第 1 窗的整块：它的空洞与第 2 窗底部的空洞只隔着第 1 窗顶部那一段 */
   util_vma_heap_free(&data_heap, big, PANVK_AS_DATA_WINDOW_USABLE);
   /* 第 2 窗剩下约 1 GiB：要一块比它大、比第 1 窗小的，只能整块落在第 1 窗里 */
   probe = panvk_data_va_alloc(&data_heap, &data, 0x60000000ull, 65536,
                               fake_grow_window, &g, &grown);
   rest[1] = probe;
   CHECK(probe != 0 && panvk_data_va_contains(&data, probe, 0x60000000ull),
         "an allocation never straddles two adjacent data windows: va 0x%"
         PRIx64 " (windows at 0x%" PRIx64 " and 0x%" PRIx64 ")", probe,
         data.window_start[0], data.window_start[1]);
   CHECK(util_vma_heap_get_max_free_continuous_size(&data_heap) <
            PANVK_AS_DATA_WINDOW_SIZE,
         "no free hole spans two windows");
   util_vma_heap_free(&data_heap, rest[0], 0xC0000000ull);
   util_vma_heap_free(&data_heap, rest[1], 0x60000000ull);
   CHECK(data.size - data_heap.free_size == 0,
         "data heap leaked 0x%" PRIx64 " bytes", data.size - data_heap.free_size);
   util_vma_heap_finish(&data_heap);
}

/* 大对齐的整窗分配（D12-MEM-GVA 第 2 轮）：隔离段在窗顶，空洞从 4 GiB 对齐的窗
 * 起点 ws 起，util_vma_heap 自顶向下取址、起点向下按对齐取整后仍落在 ws 上。
 * 三种情形依次核：0xFFF00000@2M（Vulkan 2 MiB 对齐的 vkAllocateMemory，
 * (4 GiB-2 MiB, 4 GiB-64 KiB] 一档）、0xFFE00000@4M 与 0xFFFF0000@4M（4 MiB 对齐的
 * MSAA 应用堆，前端按 [0, USABLE) 判为放得下）。每种先在新开的第 1 窗里取，地址
 * 必须等于 ws；再在紧挨着的第 2 窗里取一次，地址等于第 2 窗起点，两块都只落在
 * 各自的窗里、不跨界。扩窗回调只放行需要的窗数（max_calls），取不到时直接回 0，
 * 不会悄悄扩到下一个窗而误判为通过。最后按地址开窗（panvk_data_va_add_window）
 * 的窗走同一核对。隔离段放回窗底时这三种都取不到。 */
static void
test_data_window_big_alignment(void)
{
   static const struct {
      uint64_t size, alignment;
   } cases[] = {
      { 0xFFF00000ull, 2ull << 20 },
      { 0xFFE00000ull, 4ull << 20 },
      { PANVK_AS_DATA_WINDOW_USABLE, 4ull << 20 },
   };

   CHECK(PANVK_AS_DATA_WINDOW_USABLE == 0xFFFF0000ull,
         "a data window holds 0xFFFF0000 bytes");
   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      const uint64_t size = cases[i].size, alignment = cases[i].alignment;
      struct util_vma_heap data_heap;
      struct panvk_data_heap data = {0};
      /* 只放行 1 个窗：第 1 窗放不下时回 0，不扩到第 2 窗 */
      struct fake_win_grow g = { .next = AS_WIN_END, .max_calls = 1 };
      uint64_t va[2] = {0, 0};
      uint32_t grown = 0;

      util_vma_heap_init(&data_heap, 0, 0);
      va[0] = panvk_data_va_alloc(&data_heap, &data, size, alignment,
                                  fake_grow_window, &g, &grown);
      CHECK(va[0] == AS_WIN_END && grown == 1 && data.windows == 1 &&
               g.calls == 1 &&
               panvk_data_va_contains(&data, va[0], size) &&
               va[0] + size <= data.window_start[0] + data.window_size[0] -
                                  PANVK_AS_DATA_WINDOW_GUARD,
            "0x%" PRIx64 " bytes at 0x%" PRIx64 " alignment fit a fresh "
            "window at its start: va 0x%" PRIx64 " (window 0x%" PRIx64
            ") grown %u grow calls %u", size, alignment, va[0],
            data.window_start[0], grown, g.calls);

      /* 第 2 窗紧挨着第 1 窗：再放行 1 个窗，同样的块取在第 2 窗起点 */
      g.max_calls = 2;
      va[1] = panvk_data_va_alloc(&data_heap, &data, size, alignment,
                                  fake_grow_window, &g, &grown);
      CHECK(va[1] == AS_WIN_END + DATA_WIN_SIZE && grown == 1 &&
               data.windows == 2 && g.calls == 2 &&
               data.window_start[1] == AS_WIN_END + DATA_WIN_SIZE &&
               panvk_data_va_contains(&data, va[1], size),
            "0x%" PRIx64 " bytes at 0x%" PRIx64 " alignment fit the adjacent "
            "second window at its start: va 0x%" PRIx64 " grown %u",
            size, alignment, va[1], grown);
      /* 两块各在自己的窗里：第 1 块不伸进第 2 窗，第 2 块不伸出窗顶隔离段 */
      CHECK(va[0] + size <= data.window_start[1] &&
               va[1] >= data.window_start[1] &&
               va[1] + size <= data.window_start[1] + data.window_size[1] -
                                  PANVK_AS_DATA_WINDOW_GUARD,
            "the two blocks stay inside their own windows: [0x%" PRIx64
            ", 0x%" PRIx64 ") and [0x%" PRIx64 ", 0x%" PRIx64 ")", va[0],
            va[0] + size, va[1], va[1] + size);

      /* 取不到时地址是 0（隔离段放回窗底就是这样），不还 */
      for (unsigned k = 0; k < 2; k++) {
         if (va[k] != 0)
            util_vma_heap_free(&data_heap, va[k], size);
      }
      CHECK(data.size - data_heap.free_size == 0,
            "data heap leaked 0x%" PRIx64 " bytes",
            data.size - data_heap.free_size);
      util_vma_heap_finish(&data_heap);
   }

   /* 按地址开的窗（D3D12 回放）：同样从窗起点取到最大的一块 */
   {
      const uint64_t ws = 0x500000000ull;
      struct util_vma_heap data_heap;
      struct panvk_data_heap data = {0};
      uint64_t va;

      util_vma_heap_init(&data_heap, 0, 0);
      CHECK(panvk_data_va_add_window(&data_heap, &data, ws, DATA_WIN_SIZE),
            "a data window opens at 0x%" PRIx64, ws);
      va = util_vma_heap_alloc(&data_heap, PANVK_AS_DATA_WINDOW_USABLE,
                               4ull << 20);
      CHECK(va == ws && panvk_data_va_contains(&data, va,
                                               PANVK_AS_DATA_WINDOW_USABLE),
            "a window opened at its address holds 0xFFFF0000 bytes at 4 MiB "
            "alignment from its start: va 0x%" PRIx64, va);
      if (va)
         util_vma_heap_free(&data_heap, va, PANVK_AS_DATA_WINDOW_USABLE);
      util_vma_heap_finish(&data_heap);
   }
}

/* 统计填法：首窗与数据堆的已用量、峰值每次都填，最大空洞只在要求时算 */
static void
test_stats_fill(void)
{
   struct fake_as as;
   struct fake_win_grow g = { .next = AS_WIN_END };
   struct panvk_va_stats st;
   uint64_t a, b;

   fake_as_init(&as, AS_WIN_START);
   a = util_vma_heap_alloc(&as.first, 0x10000000ull, 65536);
   as.first_peak = 0x10000000ull;
   b = panvk_data_va_alloc(&as.data_heap, &as.data, 0x20000000ull, 65536,
                           fake_grow_window, &g, NULL);
   CHECK(a != 0 && b != 0, "setup allocations");

   memset(&st, 0xA5, sizeof(st));
   st = (struct panvk_va_stats){0};
   panvk_va_stats_fill_first(&st, AS_WIN_START, AS_WIN_HEAP, as.first_peak,
                             &as.first, false);
   panvk_va_stats_fill_data_opt(&st, &as.data, &as.data_heap, false);
   CHECK(st.start == AS_WIN_START && st.size == AS_WIN_HEAP &&
            st.used == 0x10000000ull && st.peak == 0x10000000ull &&
            st.largest_free == 0 && st.data_windows == 1 &&
            st.data_size == PANVK_AS_DATA_WINDOW_USABLE &&
            st.data_used == 0x20000000ull && st.data_peak == 0x20000000ull &&
            st.data_largest_free == 0,
         "stats without the largest free blocks: used 0x%" PRIx64
         " largest 0x%" PRIx64 " data used 0x%" PRIx64 " data largest 0x%"
         PRIx64, st.used, st.largest_free, st.data_used, st.data_largest_free);

   panvk_va_stats_fill_first(&st, AS_WIN_START, AS_WIN_HEAP, as.first_peak,
                             &as.first, true);
   panvk_va_stats_fill_data_opt(&st, &as.data, &as.data_heap, true);
   CHECK(st.largest_free == AS_WIN_HEAP - 0x10000000ull &&
            st.data_largest_free ==
               PANVK_AS_DATA_WINDOW_USABLE - 0x20000000ull,
         "stats with the largest free blocks: 0x%" PRIx64 " and 0x%" PRIx64,
         st.largest_free, st.data_largest_free);
   fake_as_finish(&as);
}

/* 多台设备共用一个进程级窗口池，池里只剩 1 个空窗（事实 I）。 */
static void
test_multi_device_window_pool(void)
{
   struct fake_pool pool = { .next = 0x300000000ull, .free_windows = 1 };
   struct fake_pool_dev da = { .pool = &pool }, db = { .pool = &pool };
   struct fake_as a, b;
   enum panvk_va_heap_source source;
   uint64_t va_a, va_b1, va_b2, va_b3;
   const uint64_t a_first = 0x102000000ull; /* A 的首窗 */
   const uint64_t b_first = 0x202000000ull; /* B 的首窗 */

   fake_as_init(&a, a_first);
   fake_as_init(&b, b_first);

   /* 1. A 的应用分配拿到池里唯一的空窗 */
   va_a = fake_as_alloc_app(&a, 0x7E30000ull, &da, &source);
   CHECK(va_a >= 0x300000000ull && va_a < 0x400000000ull &&
            source == PANVK_VA_SOURCE_DATA && pool.free_windows == 0,
         "device A takes the last free window: va 0x%" PRIx64, va_a);

   /* 2. B 的应用分配：扩窗回 EXHAUSTED，退回 B 自己的首窗，来源 FIRST */
   va_b1 = fake_as_alloc_app(&b, 0x7E30000ull, &db, &source);
   CHECK(va_b1 >= b_first && va_b1 + 0x7E30000ull <= b_first + AS_WIN_HEAP &&
            source == PANVK_VA_SOURCE_FIRST && db.calls == 1 &&
            b.data.grow_failures == 1,
         "device B falls back to its first window: va 0x%" PRIx64
         " source %d calls %u failures %u", va_b1, (int)source, db.calls,
         b.data.grow_failures);

   /* 3. 退避期内 B 的下一次应用分配不调回调，直接退回首窗 */
   va_b2 = fake_as_alloc_app(&b, 0x100000ull, &db, &source);
   CHECK(va_b2 >= b_first && source == PANVK_VA_SOURCE_FIRST && db.calls == 1,
         "device B backs off: callback calls %u", db.calls);

   /* 4. A 拆掉，窗还给池；B 过了退避再分配，扩窗成功，地址在新数据窗里 */
   util_vma_heap_free(&a.data_heap, va_a, 0x7E30000ull);
   pool.free_windows += da.n_held;
   pool.next = da.held[0];
   fake_as_finish(&a);
   for (unsigned i = 0; i < 8 && b.data.grow_skip; i++) {
      uint64_t skip = fake_as_alloc_app(&b, 0x10000ull, &db, &source);

      CHECK(source == PANVK_VA_SOURCE_FIRST, "during back-off B stays in its "
            "first window");
      util_vma_heap_free(&b.first, skip, 0x10000ull);
   }
   va_b3 = fake_as_alloc_app(&b, 0x7E30000ull, &db, &source);
   CHECK(va_b3 >= 0x300000000ull && va_b3 < 0x400000000ull &&
            source == PANVK_VA_SOURCE_DATA && db.calls == 2 &&
            b.data.windows == 1 && b.data.grow_failures == 0,
         "device B grows a window after A released it: va 0x%" PRIx64
         " calls %u", va_b3, db.calls);

   /* 5. B 退回首窗时取的那段按地址还回 B 的首窗堆，不进数据堆 */
   {
      struct panvk_va_replay_table empty = {0};
      struct util_vma_heap pool_heap;
      const uint64_t first_free = b.first.free_size;
      const uint64_t data_free = b.data_heap.free_size;

      util_vma_heap_init(&pool_heap, 0, 0);
      CHECK(panvk_va_free_app(&b.first, &pool_heap, &empty, &b.data_heap,
                              &b.data, va_b1, 0x7E30000ull, NULL) ==
               PANVK_VA_SOURCE_FIRST &&
               b.first.free_size == first_free + 0x7E30000ull &&
               b.data_heap.free_size == data_free,
            "the fallback range goes back to B's first-window heap");
      util_vma_heap_finish(&pool_heap);
   }
   fake_as_finish(&b);
}

int
main(void)
{
   test_board_sizes();
   test_ring_basics();
   test_ring_separation();
   test_ring_subqueue_isolation();
   test_ring_block_size();
   test_dispatch_precomp_wls_policy();
   test_replay();
   test_replay_split();
   test_replay_stack_64k();
   test_replay_page_fault();
   test_data_heap_backend_ops();
   test_data_heap_limits();
   test_app_alloc_order();
   test_data_windows_never_straddle();
   test_data_window_big_alignment();
   test_stats_fill();
   test_multi_device_window_pool();
   test_format();

   if (failures) {
      printf("panvk_va_budget: %d check(s) failed\n", failures);
      return 1;
   }

   printf("panvk_va_budget: all checks passed\n");
   return 0;
}
