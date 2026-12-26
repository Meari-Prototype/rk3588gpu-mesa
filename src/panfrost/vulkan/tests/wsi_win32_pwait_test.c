/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * WSI 呈现标识与呈现等待的判定的主机单测。
 *
 * 被测函数都声明在 wsi_common_win32_pwait.h，是 static inline 的纯函数：不读
 * 全局状态、不建设备、不要窗口。这里逐项传入：
 *
 *   键比较：呈现计数与目标键的十一组取值（含回绕与相差 2^31 的两侧）。
 *   呈现环：容量 16、入列与退回、标识 0 不入列、第 17 次入列挤掉最旧的一项。
 *   延迟记账：九个记账序列的每一步，以及开发板 L2 读数的四组呈现与置位总数。
 *   最大延迟：缓冲数 0、1、2、3、8。
 *   合成链的限流与来源：是否启用呈现等待与等待对象是否建成的四种组合；只限流、
 *     不开呈现等待的链的记账序列（3 次登记后要等、1 次置位放行、失败退回、环
 *     为空），以及等待入口在这种链上停滞那一条轮不到。
 *   停滞：2 s 的前一毫秒、恰好 2 s、没有未完成帧、时刻相同。
 *   一轮判定：八个出口，以及每两条判定之间的先后。
 *   截止时刻：应用的超时加到当前时刻，含 UINT64_MAX 与 2^63。
 *   一轮毫秒数：剩余 0、1 ns、1 ms、1 ms 加 1 ns、250 ms、无限。
 *   被丢弃的帧：FIFO_LATEST_READY 的链上标识 1、2、3 依次交出，统计显示 2 未
 *     上屏、3 上屏；统计一推进退回已入列的全部帧，等 2 与等 3 都成功。同步
 *     间隔 1 的链按键退回，上屏的 3 还要等。
 *
 * 期望值逐项算出。
 * 呈现计数与帧统计的语义取自开发板读数：L1（建链后信号量为 1，
 * SetMaximumFrameLatency 再加 N-1）、L2（不等待地呈现 100 次，置位总数恰好
 * 100，中途最多积压 38 次）、L3（带标志的 Present1 不限速）、L4（SyncInterval
 * 为 0 也置位）、L5（最小化、隐藏时 10 次呈现各等到 10 次）；F3（停止呈现
 * 100 ms 后最后一帧仍不计，PresentCount 89、最后 90，第一次 GetFrameStatistics
 * 返回 0x887A000B）；F4（最小化、被盖住时 PresentCount 停住，Present1 返回
 * S_OK）。L2 的计数按 calc2-out.txt 的第九节分段给出。
 */
// 文档：VK-WSI-PWAIT

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* VK_USE_PLATFORM_WIN32_KHR 由 meson 的 c_args 传进来（与驱动同一口径） */
#include <vulkan/vulkan_core.h>

#include "vulkan/wsi/wsi_common_win32_pwait.h"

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

#define MS(x) ((uint64_t)(x) * 1000ull * 1000ull)
#define NO_DEADLINE WSI_WIN32_PWAIT_NO_DEADLINE

/* 开发板读数里的量：一帧呈现之后等帧延迟等待对象的平均时间 14.8 ms（复制模式
 * 60 帧的读数），一轮等待的上限 400 ms（F3 的读数用 400 ms 等每一帧）。 */
#define FRAME_NS 14800000ull
#define WAIT_TIMEOUT_NS MS(400)

/* 时刻取一个较大的值，模拟 os_time_get_nano 的实际读数 */
#define START_NS MS(123456789)

/* ---- 键比较（calc-out.txt 第二节） ---- */

struct key_case {
   uint32_t done;
   uint32_t want;
   int expected;
};

static void
check_key_reached(void)
{
   static const struct key_case cases[] = {
      { 0x00000000u, 0x00000000u, 1 },
      { 0x00000004u, 0x00000005u, 0 },
      { 0x00000005u, 0x00000005u, 1 },
      { 0x00000006u, 0x00000005u, 1 },
      { 0xffffffffu, 0xffffffffu, 1 },
      { 0x00000000u, 0xffffffffu, 1 },
      { 0xfffffffeu, 0xffffffffu, 0 },
      { 0x00000001u, 0xfffffff0u, 1 },
      { 0xfffffff0u, 0x00000001u, 0 },
      { 0x80000000u, 0x00000000u, 0 },
      { 0x7fffffffu, 0x00000000u, 1 },
   };

   for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct key_case *c = &cases[i];
      const bool reached = wsi_win32_pwait_key_reached(c->done, c->want);

      CHECK(reached == (c->expected != 0),
            "key 0x%08x done 0x%08x: reached %d, expected %d", c->done,
            c->want, (int)reached, c->expected);
   }
}

/* ---- 呈现环（calc-out.txt 第三节） ---- */

/* 往环里按次序压入 count 项，标识与键都从 first_id / first_key 起逐项加一，
 * 入列时刻按开发板的一帧间隔递增。 */
static void
ring_push_range(struct wsi_win32_pwait_ring *ring, uint64_t first_id,
                uint32_t first_key, uint32_t count)
{
   for (uint32_t i = 0; i < count; i++)
      wsi_win32_pwait_ring_push(ring, first_id + i, first_key + i,
                                START_NS + (uint64_t)i * FRAME_NS);
}

static void
check_ring_retire_by_key(void)
{
   /* 标识 10 到 25、键 100 到 115，即 calc-out.txt 第三节的环 */
   static const struct {
      uint32_t done_key;
      uint64_t completed;
      uint32_t count_after;
   } cases[] = {
      { 99, 0, 16 },
      { 100, 10, 15 },
      { 107, 17, 8 },
      { 115, 25, 0 },
      { 200, 25, 0 },
   };

   for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct wsi_win32_pwait_ring ring;

      wsi_win32_pwait_ring_init(&ring);
      ring_push_range(&ring, 10, 100, 16);

      const uint64_t completed =
         wsi_win32_pwait_ring_retire(&ring, cases[i].done_key);

      CHECK(completed == cases[i].completed,
            "done key %u: completed %llu, expected %llu", cases[i].done_key,
            (unsigned long long)completed,
            (unsigned long long)cases[i].completed);
      CHECK(ring.count == cases[i].count_after,
            "done key %u: count %u, expected %u", cases[i].done_key,
            ring.count, cases[i].count_after);
      CHECK(ring.dropped_upto == 0, "done key %u: dropped_upto %llu",
            cases[i].done_key, (unsigned long long)ring.dropped_upto);
   }
}

static void
check_ring_fields_and_order(void)
{
   struct wsi_win32_pwait_ring ring;

   wsi_win32_pwait_ring_init(&ring);

   /* 标识 0 不入列 */
   wsi_win32_pwait_ring_push(&ring, 0, 500, START_NS);
   CHECK(ring.count == 0, "id 0 pushed: count %u", ring.count);

   /* 键也可以是 0（呈现计数回绕时会出现），按回绕的比较仍能退回 */
   wsi_win32_pwait_ring_push(&ring, 7, 0, START_NS);
   CHECK(ring.count == 1, "id 7 pushed: count %u", ring.count);
   CHECK(wsi_win32_pwait_ring_retire(&ring, 0) == 7,
         "id 7 with key 0 should retire at key 0");

   /* 16 项入满：最旧的是标识 10、键 100、时刻 START_NS，最新的是 25、115 */
   wsi_win32_pwait_ring_init(&ring);
   ring_push_range(&ring, 10, 100, 16);
   CHECK(ring.count == WSI_WIN32_PWAIT_RING_CAP, "full count %u", ring.count);
   CHECK(ring.head == 0, "full head %u", ring.head);
   CHECK(ring.entries[0].id == 10 && ring.entries[0].key == 100 &&
            ring.entries[0].pushed_ns == START_NS && ring.entries[0].valid,
         "oldest entry id %llu key %u",
         (unsigned long long)ring.entries[0].id, ring.entries[0].key);
   CHECK(ring.entries[15].id == 25 && ring.entries[15].key == 115 &&
            ring.entries[15].pushed_ns == START_NS + 15 * FRAME_NS &&
            ring.entries[15].valid,
         "newest entry id %llu key %u",
         (unsigned long long)ring.entries[15].id, ring.entries[15].key);

   /* 第 17 次入列：挤掉最旧的（标识 10、键 100），记录为 dropped_upto */
   wsi_win32_pwait_ring_push(&ring, 26, 116, START_NS + 16 * FRAME_NS);
   CHECK(ring.count == WSI_WIN32_PWAIT_RING_CAP, "17th push count %u",
         ring.count);
   CHECK(ring.head == 1, "17th push head %u", ring.head);
   CHECK(ring.dropped_upto == 10, "17th push dropped_upto %llu",
         (unsigned long long)ring.dropped_upto);
   CHECK(ring.entries[1].id == 11 && ring.entries[1].key == 101,
         "17th push oldest id %llu key %u",
         (unsigned long long)ring.entries[1].id, ring.entries[1].key);
   /* 空出来的格子立即被新项占用，标识 10 已不在环里 */
   CHECK(ring.entries[0].id == 26 && ring.entries[0].valid,
         "17th push newest id %llu",
         (unsigned long long)ring.entries[0].id);

   /* 被挤掉的标识 10 的键 100 已到达，但环里最旧的键是 101：一项也退不回，
    * dropped_upto 留到下一次 */
   CHECK(wsi_win32_pwait_ring_retire(&ring, 100) == 0,
         "retire at key 100 should not complete a kept entry");
   CHECK(ring.count == WSI_WIN32_PWAIT_RING_CAP &&
            ring.dropped_upto == 10,
         "after retire at key 100: count %u dropped %llu", ring.count,
         (unsigned long long)ring.dropped_upto);

   /* 标识 11 的键 101 到达：退回 11，被挤掉的 10 一并算作完成 */
   CHECK(wsi_win32_pwait_ring_retire(&ring, 101) == 11,
         "retire at key 101 should complete id 11");
   CHECK(ring.count == 15 && ring.head == 2 && ring.dropped_upto == 0,
         "after retire at key 101: count %u head %u dropped %llu", ring.count,
         ring.head, (unsigned long long)ring.dropped_upto);

   /* 再入列一项：退回 11 之后环里空出一格，这一项不挤掉任何项 */
   wsi_win32_pwait_ring_push(&ring, 27, 117, START_NS + 17 * FRAME_NS);
   CHECK(ring.dropped_upto == 0 && ring.count == 16 && ring.head == 2,
         "18th push count %u head %u dropped %llu", ring.count, ring.head,
         (unsigned long long)ring.dropped_upto);
   CHECK(ring.entries[1].id == 27 && ring.entries[1].valid,
         "18th push newest id %llu",
         (unsigned long long)ring.entries[1].id);

   /* 第 19 次入列：环又满了，挤掉最旧的标识 12（11 已在前一步退回），
    * dropped_upto 取最大（12） */
   wsi_win32_pwait_ring_push(&ring, 28, 118, START_NS + 18 * FRAME_NS);
   CHECK(ring.dropped_upto == 12, "19th push dropped_upto %llu",
         (unsigned long long)ring.dropped_upto);
   CHECK(ring.head == 3 && ring.count == 16,
         "19th push head %u count %u", ring.head, ring.count);
   CHECK(ring.entries[3].id == 13, "19th push oldest id %llu",
         (unsigned long long)ring.entries[3].id);
   CHECK(ring.entries[2].id == 28, "19th push newest id %llu",
         (unsigned long long)ring.entries[2].id);

   /* 环里的项退完之后 dropped_upto 清掉 */
   CHECK(wsi_win32_pwait_ring_retire(&ring, 200) == 28,
         "retire all should return the newest id 28");
   CHECK(ring.count == 0 && ring.head == 3 && ring.dropped_upto == 0,
         "after retire all: count %u head %u dropped %llu", ring.count,
         ring.head, (unsigned long long)ring.dropped_upto);
}

/* ---- 延迟记账（calc2-out.txt 第九节） ---- */

struct latency_step {
   /* 'P' 呈现、'S' 置位、'R' 停滞放行、'U' 退回一次呈现 */
   char event;
   /* P 的新键，R 的放弃帧数，其它不用 */
   uint32_t key_or_lost;
   uint32_t presented;
   uint32_t retired;
   uint32_t outstanding;
   int can_present;
   uint32_t spurious;
};

struct latency_case {
   const char *name;
   uint32_t n;
   uint32_t start;
   uint32_t step_count;
   const struct latency_step *steps;
};

static void
check_latency_state(const char *name, const struct wsi_win32_latency *latency,
                    const struct latency_step *step)
{
   CHECK(latency->presented == step->presented,
         "%s: presented 0x%08x, expected 0x%08x", name, latency->presented,
         step->presented);
   CHECK(latency->retired == step->retired,
         "%s: retired 0x%08x, expected 0x%08x", name, latency->retired,
         step->retired);
   CHECK(wsi_win32_latency_outstanding(latency) == step->outstanding,
         "%s: outstanding %u, expected %u", name,
         wsi_win32_latency_outstanding(latency), step->outstanding);
   CHECK(wsi_win32_latency_can_present(latency) ==
            (step->can_present != 0),
         "%s: can_present %d, expected %d", name,
         (int)wsi_win32_latency_can_present(latency), step->can_present);
   CHECK(latency->spurious == step->spurious,
         "%s: spurious %u, expected %u", name, latency->spurious,
         step->spurious);
}

static void
run_latency_case(const struct latency_case *c)
{
   struct wsi_win32_latency latency = {
      .n = c->n,
      .presented = c->start,
      .retired = c->start,
      .spurious = 0,
   };

   /* 起始行：presented 与 retired 都是 start，未完成 0，可以呈现，无多余置位 */
   const struct latency_step start_step = {
      .event = 0,
      .key_or_lost = 0,
      .presented = c->start,
      .retired = c->start,
      .outstanding = 0,
      .can_present = 1,
      .spurious = 0,
   };
   check_latency_state(c->name, &latency, &start_step);

   for (uint32_t i = 0; i < c->step_count; i++) {
      const struct latency_step *step = &c->steps[i];

      switch (step->event) {
      case 'P': {
         const uint32_t key = wsi_win32_latency_present(&latency);

         CHECK(key == step->key_or_lost, "%s step %u: P key 0x%08x, expected "
               "0x%08x", c->name, i, key, step->key_or_lost);
         break;
      }
      case 'S':
         wsi_win32_latency_signal(&latency);
         break;
      case 'R': {
         const uint32_t lost = wsi_win32_latency_resync(&latency);

         CHECK(lost == step->key_or_lost, "%s step %u: R lost %u, expected %u",
               c->name, i, lost, step->key_or_lost);
         break;
      }
      case 'U':
         wsi_win32_latency_unpresent(&latency);
         break;
      default:
         CHECK(false, "%s step %u: unknown event %c", c->name, i, step->event);
         break;
      }

      check_latency_state(c->name, &latency, step);
   }
}

static void
check_latency_sequences(void)
{
   static const struct latency_step n1_steps[] = {
      { 'P', 0x00000001, 0x00000001, 0x00000000, 1, 0, 0 },
      { 'S', 0,          0x00000001, 0x00000001, 0, 1, 0 },
      { 'P', 0x00000002, 0x00000002, 0x00000001, 1, 0, 0 },
      { 'S', 0,          0x00000002, 0x00000002, 0, 1, 0 },
   };
   static const struct latency_step n3_steps[] = {
      { 'P', 0x00000001, 0x00000001, 0x00000000, 1, 1, 0 },
      { 'P', 0x00000002, 0x00000002, 0x00000000, 2, 1, 0 },
      { 'P', 0x00000003, 0x00000003, 0x00000000, 3, 0, 0 },
      { 'S', 0,          0x00000003, 0x00000001, 2, 1, 0 },
      { 'P', 0x00000004, 0x00000004, 0x00000001, 3, 0, 0 },
      { 'S', 0,          0x00000004, 0x00000002, 2, 1, 0 },
      { 'S', 0,          0x00000004, 0x00000003, 1, 1, 0 },
      { 'S', 0,          0x00000004, 0x00000004, 0, 1, 0 },
   };
   static const struct latency_step wrap_steps[] = {
      { 'P', 0xffffffff, 0xffffffff, 0xfffffffe, 1, 1, 0 },
      { 'P', 0x00000000, 0x00000000, 0xfffffffe, 2, 1, 0 },
      { 'P', 0x00000001, 0x00000001, 0xfffffffe, 3, 0, 0 },
      { 'S', 0,          0x00000001, 0xffffffff, 2, 1, 0 },
      { 'S', 0,          0x00000001, 0x00000000, 1, 1, 0 },
      { 'S', 0,          0x00000001, 0x00000001, 0, 1, 0 },
   };
   static const struct latency_step spurious_steps[] = {
      { 'S', 0,          0x00000000, 0x00000000, 0, 1, 1 },
      { 'P', 0x00000001, 0x00000001, 0x00000000, 1, 1, 1 },
      { 'S', 0,          0x00000001, 0x00000001, 0, 1, 1 },
   };
   static const struct latency_step resync_late_steps[] = {
      { 'P', 0x00000001, 0x00000001, 0x00000000, 1, 1, 0 },
      { 'P', 0x00000002, 0x00000002, 0x00000000, 2, 0, 0 },
      { 'R', 2,          0x00000002, 0x00000002, 0, 1, 0 },
      { 'S', 0,          0x00000002, 0x00000002, 0, 1, 1 },
      { 'P', 0x00000003, 0x00000003, 0x00000002, 1, 1, 1 },
      { 'S', 0,          0x00000003, 0x00000003, 0, 1, 1 },
   };
   static const struct latency_step resync_empty_steps[] = {
      { 'R', 0,          0x00000000, 0x00000000, 0, 1, 0 },
   };
   static const struct latency_step unpresent_steps[] = {
      { 'P', 0x00000001, 0x00000001, 0x00000000, 1, 1, 0 },
      { 'P', 0x00000002, 0x00000002, 0x00000000, 2, 0, 0 },
      { 'U', 0,          0x00000001, 0x00000000, 1, 1, 0 },
      { 'P', 0x00000002, 0x00000002, 0x00000000, 2, 0, 0 },
      { 'S', 0,          0x00000002, 0x00000001, 1, 1, 0 },
      { 'S', 0,          0x00000002, 0x00000002, 0, 1, 0 },
   };
   static const struct latency_step unpresent_raced_steps[] = {
      { 'P', 0x00000001, 0x00000001, 0x00000000, 1, 1, 0 },
      { 'S', 0,          0x00000001, 0x00000001, 0, 1, 0 },
      { 'U', 0,          0x00000001, 0x00000001, 0, 1, 0 },
   };
   static const struct latency_step unpresent_wrap_steps[] = {
      { 'P', 0x00000000, 0x00000000, 0xffffffff, 1, 1, 0 },
      { 'U', 0,          0xffffffff, 0xffffffff, 0, 1, 0 },
      { 'P', 0x00000000, 0x00000000, 0xffffffff, 1, 1, 0 },
      { 'S', 0,          0x00000000, 0x00000000, 0, 1, 0 },
   };
   static const struct latency_case cases[] = {
      { "n1", 1, 0x00000000,
        sizeof(n1_steps) / sizeof(n1_steps[0]), n1_steps },
      { "n3", 3, 0x00000000,
        sizeof(n3_steps) / sizeof(n3_steps[0]), n3_steps },
      { "wrap", 3, 0xfffffffe,
        sizeof(wrap_steps) / sizeof(wrap_steps[0]), wrap_steps },
      { "spurious", 2, 0x00000000,
        sizeof(spurious_steps) / sizeof(spurious_steps[0]), spurious_steps },
      { "resync_late", 2, 0x00000000,
        sizeof(resync_late_steps) / sizeof(resync_late_steps[0]),
        resync_late_steps },
      { "resync_empty", 2, 0x00000000,
        sizeof(resync_empty_steps) / sizeof(resync_empty_steps[0]),
        resync_empty_steps },
      { "unpresent", 2, 0x00000000,
        sizeof(unpresent_steps) / sizeof(unpresent_steps[0]), unpresent_steps },
      { "unpresent_raced", 2, 0x00000000,
        sizeof(unpresent_raced_steps) / sizeof(unpresent_raced_steps[0]),
        unpresent_raced_steps },
      { "unpresent_wrap", 2, 0xffffffff,
        sizeof(unpresent_wrap_steps) / sizeof(unpresent_wrap_steps[0]),
        unpresent_wrap_steps },
   };

   for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
      run_latency_case(&cases[i]);
}

/* ---- 开发板 L2 读数：不等待地呈现，置位不丢 ---- */

struct board_stage {
   uint32_t presents;
   uint32_t signals;
   uint32_t outstanding;
   uint32_t spurious;
};

struct board_case {
   const char *name;
   uint32_t stage_count;
   const struct board_stage *stages;
};

static void
check_board_counts(void)
{
   static const struct board_stage comp_n1_stages[] = {
      { 60, 43, 17, 0 }, { 30, 38, 9, 0 }, { 10, 19, 0, 0 },
   };
   static const struct board_stage comp_n3_stages[] = {
      { 60, 38, 22, 0 }, { 30, 37, 15, 0 }, { 10, 25, 0, 0 },
   };
   static const struct board_stage comp_n16_stages[] = {
      { 60, 41, 19, 0 }, { 30, 38, 11, 0 }, { 10, 21, 0, 0 },
   };
   static const struct board_stage win_n1_stages[] = {
      { 60, 38, 22, 0 }, { 30, 38, 14, 0 }, { 10, 24, 0, 0 },
   };
   static const struct board_case cases[] = {
      { "comp_n1", sizeof(comp_n1_stages) / sizeof(comp_n1_stages[0]),
        comp_n1_stages },
      { "comp_n3", sizeof(comp_n3_stages) / sizeof(comp_n3_stages[0]),
        comp_n3_stages },
      { "comp_n16", sizeof(comp_n16_stages) / sizeof(comp_n16_stages[0]),
        comp_n16_stages },
      { "win_n1", sizeof(win_n1_stages) / sizeof(win_n1_stages[0]),
        win_n1_stages },
   };

   for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct board_case *c = &cases[i];
      struct wsi_win32_latency latency = {
         .n = 1u << 30, /* 不限速：置位只落后不丢 */
         .presented = 0,
         .retired = 0,
         .spurious = 0,
      };
      uint32_t total_presents = 0;
      uint32_t total_signals = 0;

      for (uint32_t j = 0; j < c->stage_count; j++) {
         const struct board_stage *stage = &c->stages[j];

         for (uint32_t k = 0; k < stage->presents; k++)
            (void)wsi_win32_latency_present(&latency);
         for (uint32_t k = 0; k < stage->signals; k++)
            wsi_win32_latency_signal(&latency);

         total_presents += stage->presents;
         total_signals += stage->signals;

         CHECK(wsi_win32_latency_outstanding(&latency) == stage->outstanding,
               "%s stage %u: outstanding %u, expected %u", c->name, j,
               wsi_win32_latency_outstanding(&latency), stage->outstanding);
         CHECK(latency.spurious == stage->spurious,
               "%s stage %u: spurious %u, expected %u", c->name, j,
               latency.spurious, stage->spurious);
         CHECK(wsi_win32_latency_can_present(&latency),
               "%s stage %u: should still allow presents", c->name, j);
         CHECK(latency.presented == total_presents,
               "%s stage %u: presented %u, expected %u", c->name, j,
               latency.presented, total_presents);
         CHECK(latency.retired == total_signals,
               "%s stage %u: retired %u, expected %u", c->name, j,
               latency.retired, total_signals);
      }

      CHECK(wsi_win32_latency_outstanding(&latency) == 0,
            "%s: final outstanding %u", c->name,
            wsi_win32_latency_outstanding(&latency));
      CHECK(latency.spurious == 0, "%s: final spurious %u", c->name,
            latency.spurious);
   }
}

/* ---- 最大延迟 ---- */

static void
check_max_latency(void)
{
   static const struct {
      uint32_t buffers;
      uint32_t expected;
   } cases[] = {
      { 0, 1 }, { 1, 1 }, { 2, 2 }, { 3, 3 }, { 8, 3 },
   };

   for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const uint32_t n = wsi_win32_latency_for_buffers(cases[i].buffers);

      CHECK(n == cases[i].expected,
            "%u buffers: max latency %u, expected %u", cases[i].buffers, n,
            cases[i].expected);
   }
}

/* ---- 合成链的限流与来源 ---- */

/* 建成的合成链都带帧延迟等待对象并限流，与是否启用呈现等待无关；呈现等待只
 * 决定一帧完成的来源。四种组合逐项比，再把没开呈现等待、只限流的链按呈现
 * 路径的记账顺序走一遍：Present1 前登记、置位后放行、Present1 失败退回，环一直
 * 为空；等待入口在这种链上的判定仍是"目标尚未入列"先命中，停滞那一条轮不到，
 * 结局与改前（completed 与 last_pushed 恒为 0）相同。 */
static void
check_comp_pacing(void)
{
   static const struct {
      bool present_wait;
      bool waitable_ok;
      bool throttle;
      enum wsi_win32_pwait_source source;
   } cases[] = {
      { true, true, true, WSI_WIN32_PWAIT_SOURCE_LATENCY },
      { false, true, true, WSI_WIN32_PWAIT_SOURCE_FRAME_STATS },
      { true, false, false, WSI_WIN32_PWAIT_SOURCE_FRAME_STATS },
      { false, false, false, WSI_WIN32_PWAIT_SOURCE_FRAME_STATS },
   };

   for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct wsi_win32_comp_pacing pacing =
         wsi_win32_comp_pacing_for(cases[i].present_wait,
                                   cases[i].waitable_ok);

      CHECK(pacing.throttle == cases[i].throttle,
            "present_wait %d waitable_ok %d: throttle %d, expected %d",
            (int)cases[i].present_wait, (int)cases[i].waitable_ok,
            (int)pacing.throttle, (int)cases[i].throttle);
      CHECK(pacing.source == cases[i].source,
            "present_wait %d waitable_ok %d: source %d, expected %d",
            (int)cases[i].present_wait, (int)cases[i].waitable_ok,
            (int)pacing.source, (int)cases[i].source);
   }

   /* 只限流、不开呈现等待的链：4 个缓冲，最大延迟 3 */
   const struct wsi_win32_comp_pacing pacing =
      wsi_win32_comp_pacing_for(false, true);
   struct wsi_win32_pwait_ring ring;
   struct wsi_win32_latency latency = { 0 };
   const uint64_t completed = 0;
   const uint64_t last_pushed = 0;
   struct wsi_win32_pwait_step step;

   CHECK(pacing.throttle && pacing.source == WSI_WIN32_PWAIT_SOURCE_FRAME_STATS,
         "throttle-only chain: throttle %d, source %d", (int)pacing.throttle,
         (int)pacing.source);

   wsi_win32_pwait_ring_init(&ring);
   latency.n = wsi_win32_latency_for_buffers(4);
   CHECK(latency.n == 3, "throttle-only chain: max latency %u, expected 3",
         latency.n);

   /* 连续 3 次 Present1 之前登记：第 4 帧要等 */
   for (uint32_t i = 0; i < 3; i++) {
      CHECK(wsi_win32_latency_can_present(&latency),
            "throttle-only chain: frame %u must be allowed", i + 1);
      CHECK(wsi_win32_latency_present(&latency) == i + 1,
            "throttle-only chain: key of frame %u", i + 1);
   }
   CHECK(!wsi_win32_latency_can_present(&latency),
         "throttle-only chain: frame 4 must wait with 3 outstanding");

   /* 1 次置位放行 */
   wsi_win32_latency_signal(&latency);
   CHECK(wsi_win32_latency_can_present(&latency),
         "throttle-only chain: one signal must release frame 4");
   CHECK(latency.retired == 1 && latency.spurious == 0,
         "throttle-only chain: retired %u spurious %u after one signal",
         latency.retired, latency.spurious);

   /* 第 4 帧登记后 Present1 失败：presented 退回 */
   CHECK(wsi_win32_latency_present(&latency) == 4,
         "throttle-only chain: key of frame 4");
   wsi_win32_latency_unpresent(&latency);
   CHECK(latency.presented == 3 && wsi_win32_latency_outstanding(&latency) == 2,
         "throttle-only chain: presented %u outstanding %u after unpresent",
         latency.presented, wsi_win32_latency_outstanding(&latency));

   /* 没开呈现等待的链不入列：环一直为空，退环得 0 */
   CHECK(ring.count == 0, "throttle-only chain: ring holds %u entries",
         ring.count);
   CHECK(wsi_win32_pwait_ring_retire(&ring, latency.retired) == 0,
         "throttle-only chain: retiring an empty ring must give 0");

   /* 等待入口：未完成帧在、已停滞，仍按"目标尚未入列"判 */
   step = wsi_win32_pwait_judge(5, completed, last_pushed, pacing.source, true,
                                START_NS, START_NS + MS(3000),
                                WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_SUCCESS);
   CHECK(step.result == VK_SUCCESS && step.reason == WSI_WIN32_PWAIT_REASON_NONE,
         "throttle-only chain: before the deadline result %d reason %d",
         (int)step.result, (int)step.reason);
   step = wsi_win32_pwait_judge(5, completed, last_pushed, pacing.source, true,
                                START_NS + MS(3000), START_NS + MS(3000),
                                WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_SUCCESS);
   CHECK(step.result == VK_TIMEOUT &&
            step.reason == WSI_WIN32_PWAIT_REASON_TIMEOUT,
         "throttle-only chain: at the deadline result %d reason %d",
         (int)step.result, (int)step.reason);
}

/* ---- 停滞 ---- */

static void
check_stalled(void)
{
   const uint64_t last_progress = START_NS;

   CHECK(!wsi_win32_pwait_stalled(last_progress + MS(2000) - MS(1),
                                  last_progress, 1),
         "one millisecond before 2 s should not stall");
   CHECK(wsi_win32_pwait_stalled(last_progress + MS(2000), last_progress, 1),
         "exactly 2 s should stall");
   CHECK(!wsi_win32_pwait_stalled(last_progress + MS(3000), last_progress, 0),
         "no outstanding frame should never stall");
   CHECK(!wsi_win32_pwait_stalled(last_progress, last_progress, 1),
         "same instant should not stall");
}

/* ---- 一轮判定 ---- */

struct judge_case {
   const char *name;
   uint64_t target_id;
   uint64_t completed_id;
   uint64_t last_pushed_id;
   enum wsi_win32_pwait_source source;
   bool stalled;
   uint64_t now_ns;
   uint64_t deadline_ns;
   enum wsi_win32_pwait_window window;
   VkResult chain_status;
   VkResult expected_result;
   enum wsi_win32_pwait_reason expected_reason;
};

static const char *
reason_name(enum wsi_win32_pwait_reason reason)
{
   switch (reason) {
   case WSI_WIN32_PWAIT_REASON_NONE:         return "NONE";
   case WSI_WIN32_PWAIT_REASON_DONE:         return "DONE";
   case WSI_WIN32_PWAIT_REASON_OCCLUDED:     return "OCCLUDED";
   case WSI_WIN32_PWAIT_REASON_STALLED:      return "STALLED";
   case WSI_WIN32_PWAIT_REASON_TIMEOUT:      return "TIMEOUT";
   case WSI_WIN32_PWAIT_REASON_CHAIN_ERROR:  return "CHAIN_ERROR";
   case WSI_WIN32_PWAIT_REASON_SURFACE_LOST: return "SURFACE_LOST";
   default:                                  return "?";
   }
}

static void
check_judge(void)
{
   /* 目标的编号取开发板的 PresentCount 与最后一帧（F3：89 与 90）；时刻与截止
    * 时刻按开发板每帧轮询 1 ms、等待上限 400 ms 的量。 */
   static const struct judge_case cases[] = {
      /* 出口 1：链状态原值返回，即使目标已完成 */
      { "chain_device_lost", 90, 90, 90, WSI_WIN32_PWAIT_SOURCE_LATENCY,
        false, START_NS, START_NS + WAIT_TIMEOUT_NS,
        WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_ERROR_DEVICE_LOST,
        VK_ERROR_DEVICE_LOST, WSI_WIN32_PWAIT_REASON_CHAIN_ERROR },
      { "chain_surface_lost", 90, 89, 90, WSI_WIN32_PWAIT_SOURCE_FRAME_STATS,
        false, START_NS, START_NS + WAIT_TIMEOUT_NS,
        WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_ERROR_SURFACE_LOST_KHR,
        VK_ERROR_SURFACE_LOST_KHR, WSI_WIN32_PWAIT_REASON_CHAIN_ERROR },
      { "chain_out_of_date", 90, 89, 90, WSI_WIN32_PWAIT_SOURCE_LATENCY,
        false, START_NS, START_NS + WAIT_TIMEOUT_NS,
        WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_ERROR_OUT_OF_DATE_KHR,
        VK_ERROR_OUT_OF_DATE_KHR, WSI_WIN32_PWAIT_REASON_CHAIN_ERROR },
      { "chain_out_of_host_memory", 90, 89, 90,
        WSI_WIN32_PWAIT_SOURCE_LATENCY, false, START_NS,
        START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_NORMAL,
        VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_OUT_OF_HOST_MEMORY,
        WSI_WIN32_PWAIT_REASON_CHAIN_ERROR },
      { "chain_out_of_device_memory", 90, 89, 90,
        WSI_WIN32_PWAIT_SOURCE_LATENCY, false, START_NS,
        START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_NORMAL,
        VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_DEVICE_MEMORY,
        WSI_WIN32_PWAIT_REASON_CHAIN_ERROR },
      /* 出口 2：目标已完成，含相等与超过，且先于窗口销毁 */
      { "done_equal", 90, 90, 90, WSI_WIN32_PWAIT_SOURCE_LATENCY, false,
        START_NS, START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_NORMAL,
        VK_SUCCESS, VK_SUCCESS, WSI_WIN32_PWAIT_REASON_DONE },
      { "done_greater", 89, 90, 90, WSI_WIN32_PWAIT_SOURCE_LATENCY, false,
        START_NS, START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_NORMAL,
        VK_SUCCESS, VK_SUCCESS, WSI_WIN32_PWAIT_REASON_DONE },
      { "done_before_destroyed", 90, 90, 90, WSI_WIN32_PWAIT_SOURCE_LATENCY,
        false, START_NS, START_NS + WAIT_TIMEOUT_NS,
        WSI_WIN32_PWAIT_WINDOW_DESTROYED, VK_SUCCESS, VK_SUCCESS,
        WSI_WIN32_PWAIT_REASON_DONE },
      /* 出口 3：窗口已销毁 */
      { "window_destroyed", 90, 89, 90, WSI_WIN32_PWAIT_SOURCE_LATENCY,
        false, START_NS, START_NS + WAIT_TIMEOUT_NS,
        WSI_WIN32_PWAIT_WINDOW_DESTROYED, VK_SUCCESS,
        VK_ERROR_SURFACE_LOST_KHR, WSI_WIN32_PWAIT_REASON_SURFACE_LOST },
      /* 出口 4：目标尚未入列，先于独占链的最小化分支 */
      { "not_pushed_wait", 91, 90, 90, WSI_WIN32_PWAIT_SOURCE_FRAME_STATS,
        false, START_NS, START_NS + WAIT_TIMEOUT_NS,
        WSI_WIN32_PWAIT_WINDOW_MINIMIZED_OR_EMPTY, VK_SUCCESS, VK_SUCCESS,
        WSI_WIN32_PWAIT_REASON_NONE },
      { "not_pushed_timeout", 91, 90, 90, WSI_WIN32_PWAIT_SOURCE_LATENCY,
        false, START_NS + WAIT_TIMEOUT_NS, START_NS + WAIT_TIMEOUT_NS,
        WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_SUCCESS, VK_TIMEOUT,
        WSI_WIN32_PWAIT_REASON_TIMEOUT },
      /* 出口 5：独占链窗口不可见、目标已入列；先于停滞（即使已经停滞） */
      { "frame_stats_occluded", 90, 89, 90,
        WSI_WIN32_PWAIT_SOURCE_FRAME_STATS, false, START_NS,
        START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_MINIMIZED_OR_EMPTY,
        VK_SUCCESS, VK_SUCCESS, WSI_WIN32_PWAIT_REASON_OCCLUDED },
      { "frame_stats_occluded_stalled", 90, 89, 90,
        WSI_WIN32_PWAIT_SOURCE_FRAME_STATS, true, START_NS,
        START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_MINIMIZED_OR_EMPTY,
        VK_SUCCESS, VK_SUCCESS, WSI_WIN32_PWAIT_REASON_OCCLUDED },
      /* 出口 6：停滞放行，先于截止已到 */
      { "latency_stalled", 90, 89, 90, WSI_WIN32_PWAIT_SOURCE_LATENCY, true,
        START_NS, START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_NORMAL,
        VK_SUCCESS, VK_SUCCESS, WSI_WIN32_PWAIT_REASON_STALLED },
      { "stalled_before_deadline", 90, 89, 90,
        WSI_WIN32_PWAIT_SOURCE_LATENCY, true, START_NS + WAIT_TIMEOUT_NS,
        START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_SUCCESS,
        VK_SUCCESS, WSI_WIN32_PWAIT_REASON_STALLED },
      /* 出口 7：截止已到 */
      { "deadline_reached", 90, 89, 90, WSI_WIN32_PWAIT_SOURCE_LATENCY,
        false, START_NS + WAIT_TIMEOUT_NS, START_NS + WAIT_TIMEOUT_NS,
        WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_SUCCESS, VK_TIMEOUT,
        WSI_WIN32_PWAIT_REASON_TIMEOUT },
      /* 出口 8：其它情形继续等，含合成链最小化（L5 照样置位）与独占链正常 */
      { "latency_minimized_wait", 90, 89, 90,
        WSI_WIN32_PWAIT_SOURCE_LATENCY, false, START_NS,
        START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_MINIMIZED_OR_EMPTY,
        VK_SUCCESS, VK_SUCCESS, WSI_WIN32_PWAIT_REASON_NONE },
      { "frame_stats_normal_wait", 90, 89, 90,
        WSI_WIN32_PWAIT_SOURCE_FRAME_STATS, false, START_NS,
        START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_SUCCESS,
        VK_SUCCESS, WSI_WIN32_PWAIT_REASON_NONE },
      /* UINT64_MAX 超时：截止时刻为无限，不返回 TIMEOUT */
      { "infinite_timeout", 90, 89, 90, WSI_WIN32_PWAIT_SOURCE_LATENCY,
        false, START_NS, NO_DEADLINE, WSI_WIN32_PWAIT_WINDOW_NORMAL,
        VK_SUCCESS, VK_SUCCESS, WSI_WIN32_PWAIT_REASON_NONE },
   };

   for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct judge_case *c = &cases[i];
      const struct wsi_win32_pwait_step step = wsi_win32_pwait_judge(
         c->target_id, c->completed_id, c->last_pushed_id, c->source,
         c->stalled, c->now_ns, c->deadline_ns, c->window, c->chain_status);

      CHECK(step.result == c->expected_result,
            "%s: result %d, expected %d", c->name, (int)step.result,
            (int)c->expected_result);
      CHECK(step.reason == c->expected_reason,
            "%s: reason %s, expected %s", c->name, reason_name(step.reason),
            reason_name(c->expected_reason));
   }

   /* UINT64_MAX 超时经换算为无限：等待者仍继续等，不返回 TIMEOUT */
   {
      const uint64_t unlimited =
         wsi_win32_pwait_deadline(START_NS, UINT64_MAX);
      const struct wsi_win32_pwait_step step = wsi_win32_pwait_judge(
         90, 89, 90, WSI_WIN32_PWAIT_SOURCE_LATENCY, false, START_NS,
         unlimited, WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_SUCCESS);

      CHECK(unlimited == NO_DEADLINE,
            "UINT64_MAX timeout should become infinite, got %llu",
            (unsigned long long)unlimited);
      CHECK(step.result != VK_TIMEOUT,
            "UINT64_MAX timeout must not time out, got %d", (int)step.result);
      CHECK(step.result == VK_SUCCESS &&
               step.reason == WSI_WIN32_PWAIT_REASON_NONE,
            "UINT64_MAX timeout should keep waiting");
   }
}

/* ---- 截止时刻（calc-out.txt 第七节） ---- */

static void
check_deadline(void)
{
   static const struct {
      uint64_t now_ns;
      uint64_t timeout_ns;
      uint64_t expected;
   } cases[] = {
      { 1000, 0, 1000 },
      { 1000, 1, 1001 },
      { 1000, 10000000000ull, 10000001000ull },
      { 1000000000000ull, UINT64_MAX, UINT64_MAX },
      { 1000000000000ull, 0x8000000000000000ull, UINT64_MAX },
      /* 和恰好等于 INT64_MAX 仍算有效 */
      { 1000, 0x7ffffffffffffc17ull, 0x7fffffffffffffffull },
      /* 再多 1 ns 就是无限 */
      { 1000, 0x7ffffffffffffc18ull, UINT64_MAX },
   };

   for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const uint64_t got =
         wsi_win32_pwait_deadline(cases[i].now_ns, cases[i].timeout_ns);

      CHECK(got == cases[i].expected,
            "now %llu timeout %llu: deadline %llu, expected %llu",
            (unsigned long long)cases[i].now_ns,
            (unsigned long long)cases[i].timeout_ns,
            (unsigned long long)got,
            (unsigned long long)cases[i].expected);
   }
}

/* ---- 一轮等待的毫秒数 ---- */

static void
check_slice_ms(void)
{
   static const struct {
      uint64_t remaining_ns;
      uint32_t expected;
   } cases[] = {
      { 0, 0 },
      { 1, 1 },
      { MS(1), 1 },
      { MS(1) + 1, 2 },
      { MS(250), 100 },
      { UINT64_MAX, 100 },
      { MS(100), 100 },
      { MS(100) + 1, 100 },
   };

   for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const uint32_t got = wsi_win32_pwait_slice_ms(cases[i].remaining_ns);

      CHECK(got == cases[i].expected,
            "remaining %llu ns: %u ms, expected %u",
            (unsigned long long)cases[i].remaining_ns, got,
            cases[i].expected);
   }
}

/* ---- 没有开启呈现等待的链 ---- */

/* 原因行的结局措辞与 wsi_win32_pwait_judge 在 completed = last_pushed = 0（这种链的
 * 呈现路径不登记）时的实际判定一致：标识 0 立即成功；不限时（UINT64_MAX 超时，
 * DXVK 的用法）一直继续等；其余（开发板 vkswap 的 3 s 上限）到截止时刻超时。另核
 * 每条链写行的次数规则：第 1、10 次与每 100 次。 */
static void
check_pwait_off(void)
{
   const uint64_t finite = wsi_win32_pwait_deadline(START_NS, MS(3000));
   const uint64_t endless = wsi_win32_pwait_deadline(START_NS, UINT64_MAX);
   struct wsi_win32_pwait_step step;

   CHECK(wsi_win32_pwait_off_outcome(0, finite) == WSI_WIN32_PWAIT_OFF_IMMEDIATE,
         "present id 0 must be immediate");
   CHECK(wsi_win32_pwait_off_outcome(0, endless) == WSI_WIN32_PWAIT_OFF_IMMEDIATE,
         "present id 0 with no deadline must be immediate");
   CHECK(wsi_win32_pwait_off_outcome(1, endless) == WSI_WIN32_PWAIT_OFF_NO_DEADLINE,
         "UINT64_MAX timeout must have no deadline");
   CHECK(wsi_win32_pwait_off_outcome(1, finite) == WSI_WIN32_PWAIT_OFF_DEADLINE,
         "3 s timeout must end at the deadline");

   step = wsi_win32_pwait_judge(0, 0, 0, WSI_WIN32_PWAIT_SOURCE_LATENCY, false,
                                START_NS, finite, WSI_WIN32_PWAIT_WINDOW_NORMAL,
                                VK_SUCCESS);
   CHECK(step.reason == WSI_WIN32_PWAIT_REASON_DONE && step.result == VK_SUCCESS,
         "judge: present id 0 is done, reason %d", (int)step.reason);
   step = wsi_win32_pwait_judge(5, 0, 0, WSI_WIN32_PWAIT_SOURCE_LATENCY, false,
                                START_NS + MS(1000000), endless,
                                WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_SUCCESS);
   CHECK(step.reason == WSI_WIN32_PWAIT_REASON_NONE,
         "judge: no deadline keeps waiting, reason %d", (int)step.reason);
   step = wsi_win32_pwait_judge(5, 0, 0, WSI_WIN32_PWAIT_SOURCE_LATENCY, false,
                                finite, finite, WSI_WIN32_PWAIT_WINDOW_NORMAL,
                                VK_SUCCESS);
   CHECK(step.reason == WSI_WIN32_PWAIT_REASON_TIMEOUT &&
            step.result == VK_TIMEOUT,
         "judge: the deadline gives VK_TIMEOUT, reason %d", (int)step.reason);

   for (uint32_t i = 0; i <= WSI_WIN32_PWAIT_OFF_DEADLINE; i++) {
      const char *text =
         wsi_win32_pwait_off_text((enum wsi_win32_pwait_off)i);
      CHECK(text != NULL && text[0] != '\0', "outcome %u has no text", i);
   }

   CHECK(wsi_win32_pwait_note_due(1), "call 1 must be logged");
   CHECK(!wsi_win32_pwait_note_due(2), "call 2 must only be counted");
   CHECK(wsi_win32_pwait_note_due(10), "call 10 must be logged");
   CHECK(!wsi_win32_pwait_note_due(99), "call 99 must only be counted");
   CHECK(wsi_win32_pwait_note_due(100), "call 100 must be logged");
   CHECK(wsi_win32_pwait_note_due(200), "call 200 must be logged");
}

/* ---- 帧统计的返回值 ---- */

static void
check_stats_status(void)
{
   /* S_OK 与其它成功值有计数；0x887A000B（F3 第一次调用的返回值）只让本轮
    * 没有新计数；其它失败记 source_failed。 */
   CHECK(wsi_win32_pwait_stats_status((int32_t)0x00000000) ==
            WSI_WIN32_PWAIT_STATS_COUNT,
         "S_OK must count");
   CHECK(wsi_win32_pwait_stats_status((int32_t)0x00000001) ==
            WSI_WIN32_PWAIT_STATS_COUNT,
         "S_FALSE must count");
   CHECK(wsi_win32_pwait_stats_status((int32_t)0x887A000B) ==
            WSI_WIN32_PWAIT_STATS_DISJOINT,
         "0x887A000B must be disjoint");
   CHECK(wsi_win32_pwait_stats_status((int32_t)0x887A0001) ==
            WSI_WIN32_PWAIT_STATS_FAILED,
         "0x887A0001 must be a failure");
   CHECK(wsi_win32_pwait_stats_status((int32_t)0x887A0005) ==
            WSI_WIN32_PWAIT_STATS_FAILED,
         "0x887A0005 must be a failure");
}

/* ---- 被 DXGI 丢弃的帧 ---- */

/* FIFO_LATEST_READY 的链用间隔 0，DXGI 在有更新的帧排队时丢弃这一帧。帧统计的
 * PresentCount 只计上屏的图像，丢弃的帧不计入，但 GetLastPresentCount（呈现环
 * 的键）计入每一次 Present，两个计数从此相差被丢弃的帧数。DXGI flip 模型的例子
 * 里间隔 0 的帧在有更新的帧排队时被丢弃：A: 3、B: 0、C: 0、D: 1、E: 0 依次排队，
 * B 与 C 被丢弃。据此推断
 * 标识 1、2、3 依次交出、统计显示 2 未上屏、3 上屏时，统计推进一次退回已入
 * 列的全部帧，等 2 与等 3 都返回成功、不等超时 [推断]。 */
static void
check_discarded_frames(void)
{
   struct wsi_win32_pwait_ring ring;

   wsi_win32_pwait_ring_init(&ring);
   ring_push_range(&ring, 1, 1, 3);

   CHECK(wsi_win32_pwait_ring_newest_key(&ring) == 3,
         "newest key %u, expected 3",
         (unsigned)wsi_win32_pwait_ring_newest_key(&ring));

   /* 统计的 PresentCount 是 2（上屏的是 1 与 3），被丢弃的 2 不计入 */
   const uint32_t done_key = wsi_win32_pwait_stats_retire_key(
      2, wsi_win32_pwait_ring_newest_key(&ring), true);

   CHECK(done_key == 3, "latest ready retire key %u, expected 3",
         (unsigned)done_key);

   const uint64_t completed = wsi_win32_pwait_ring_retire(&ring, done_key);

   CHECK(completed == 3, "completed %llu, expected 3",
         (unsigned long long)completed);
   CHECK(ring.count == 0, "ring count %u after retiring all", ring.count);

   /* 等被丢弃的 2 与上屏的 3 都已完成 */
   const struct wsi_win32_pwait_step step2 = wsi_win32_pwait_judge(
      2, completed, 3, WSI_WIN32_PWAIT_SOURCE_FRAME_STATS, false, START_NS,
      START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_SUCCESS);

   CHECK(step2.result == VK_SUCCESS &&
            step2.reason == WSI_WIN32_PWAIT_REASON_DONE,
         "wait for dropped frame 2: result %d, reason %d", (int)step2.result,
         (int)step2.reason);

   const struct wsi_win32_pwait_step step3 = wsi_win32_pwait_judge(
      3, completed, 3, WSI_WIN32_PWAIT_SOURCE_FRAME_STATS, false, START_NS,
      START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_NORMAL, VK_SUCCESS);

   CHECK(step3.result == VK_SUCCESS &&
            step3.reason == WSI_WIN32_PWAIT_REASON_DONE,
         "wait for presented frame 3: result %d, reason %d", (int)step3.result,
         (int)step3.reason);

   /* 同步间隔 1 的链按键退回：PresentCount 2 时只完成 1、2，上屏的 3 还要等。
    * 这一组守住"只在 FIFO_LATEST_READY 上按已入列的最大键退回"。 */
   wsi_win32_pwait_ring_init(&ring);
   ring_push_range(&ring, 1, 1, 3);

   const uint32_t sync_key = wsi_win32_pwait_stats_retire_key(
      2, wsi_win32_pwait_ring_newest_key(&ring), false);
   const uint64_t sync_completed =
      wsi_win32_pwait_ring_retire(&ring, sync_key);

   CHECK(sync_key == 2 && sync_completed == 2,
         "sync interval 1: retire key %u, completed %llu, expected 2 and 2",
         (unsigned)sync_key, (unsigned long long)sync_completed);

   const struct wsi_win32_pwait_step sync_step3 = wsi_win32_pwait_judge(
      3, sync_completed, 3, WSI_WIN32_PWAIT_SOURCE_FRAME_STATS, false,
      START_NS, START_NS + WAIT_TIMEOUT_NS, WSI_WIN32_PWAIT_WINDOW_NORMAL,
      VK_SUCCESS);

   CHECK(sync_step3.result == VK_SUCCESS &&
            sync_step3.reason == WSI_WIN32_PWAIT_REASON_NONE,
         "sync interval 1, wait for frame 3: result %d, reason %d",
         (int)sync_step3.result, (int)sync_step3.reason);
}

int
main(void)
{
   check_key_reached();
   check_ring_retire_by_key();
   check_ring_fields_and_order();
   check_latency_sequences();
   check_board_counts();
   check_max_latency();
   check_comp_pacing();
   check_stalled();
   check_judge();
   check_deadline();
   check_slice_ms();
   check_pwait_off();
   check_stats_status();
   check_discarded_frames();

   if (failures == 0) {
      printf("wsi_win32_pwait: all checks passed\n");
      return 0;
   }

   printf("wsi_win32_pwait: %d checks failed\n", failures);
   return 1;
}
