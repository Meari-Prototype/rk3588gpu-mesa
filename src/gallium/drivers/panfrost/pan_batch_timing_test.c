/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 批次切换的分类计时（pan_batch_timing.h）的 x64 主机单测。
 *
 * 判定与 pan_job.c 的计时行共用一份：一行里取耗时最长的一段写进 top 字段。
 * 输入取开发板 x64 HDRLighting 的绘制计时（`RK_UMD_D3D9_TIMING=1`）：换到另一个
 * 帧缓冲的那次绑定 6.3～7.3 ms、同一帧缓冲上接着画的 6～24 us，两种都与帧缓冲
 * 大小无关；另有各段可能的量级（建批的缓冲对象、提交、等待、回收）按同一批
 * 日志的比例构造。
 * 文档：D9-TEST-APPS
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_batch_timing.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
         ++g_failures;                                                         \
      }                                                                        \
   } while (0)

/* 开发板实测：换帧缓冲的那次绑定（fb_us 的取值区间） */
#define BOARD_SWITCH_US 6600u
/* 开发板实测：同一帧缓冲上接着画的绑定 */
#define BOARD_SAME_FB_US 20u

static struct pan_batch_timing
timing_with(uint64_t front_us, uint64_t setfb_us, uint64_t lookup_us,
            uint64_t init_us, uint64_t pool_us, uint64_t csf_init_us,
            uint64_t submit_us, uint64_t wait_us, uint64_t cleanup_us)
{
   struct pan_batch_timing t = {0};

   t.ns[PAN_BATCH_TIMING_FRONT] = front_us * 1000u;
   t.ns[PAN_BATCH_TIMING_SETFB] = setfb_us * 1000u;
   t.ns[PAN_BATCH_TIMING_LOOKUP] = lookup_us * 1000u;
   t.ns[PAN_BATCH_TIMING_INIT] = init_us * 1000u;
   t.ns[PAN_BATCH_TIMING_POOL] = pool_us * 1000u;
   t.ns[PAN_BATCH_TIMING_CSF_INIT] = csf_init_us * 1000u;
   t.ns[PAN_BATCH_TIMING_SUBMIT] = submit_us * 1000u;
   t.ns[PAN_BATCH_TIMING_WAIT] = wait_us * 1000u;
   t.ns[PAN_BATCH_TIMING_CLEANUP] = cleanup_us * 1000u;
   return t;
}

static void
test_no_reading(void)
{
   /* 开关关闭：一行里全为 0，判出"没有非零段" */
   struct pan_batch_timing t = {0};

   CHECK(pan_batch_timing_dominant(&t) == PAN_BATCH_TIMING_SEGMENTS);
   CHECK(strcmp(pan_batch_timing_segment_name(pan_batch_timing_dominant(&t)),
                "none") == 0);
}

static void
test_each_segment_alone(void)
{
   /* 每一段单独非零时都判成它自己，名字与枚举一一对应 */
   static const char *const expected[PAN_BATCH_TIMING_SEGMENTS] = {
      "front", "setfb", "lookup", "init", "pool", "csf_init", "submit", "wait",
      "cleanup",
   };

   for (unsigned i = 0; i < PAN_BATCH_TIMING_SEGMENTS; i++) {
      struct pan_batch_timing t = {0};

      t.ns[i] = 1;
      CHECK(pan_batch_timing_dominant(&t) ==
            (enum pan_batch_timing_segment)i);
      CHECK(strcmp(pan_batch_timing_segment_name(
                      pan_batch_timing_dominant(&t)),
                   expected[i]) == 0);
   }
}

static void
test_board_switch(void)
{
   /* 按开发板实测的换帧缓冲那一次构造：绑定 6.6 ms，批次自己的各段按同一批
    * 日志的比例取几百微秒。若 6.6 ms 落在两次绑定之间，判成 front。 */
   struct pan_batch_timing t = timing_with(
      BOARD_SWITCH_US, 2, 3, 60, 40, 50, 320, 280, 40);

   CHECK(pan_batch_timing_dominant(&t) == PAN_BATCH_TIMING_FRONT);
   CHECK(strcmp(pan_batch_timing_segment_name(pan_batch_timing_dominant(&t)),
                "front") == 0);
}

static void
test_board_same_fb(void)
{
   /* 开发板实测：同一帧缓冲上接着画，绑定 20 us，批次命中不重建 */
   struct pan_batch_timing t = timing_with(BOARD_SAME_FB_US, 1, 0, 0, 0, 0, 0, 0,
                                           0);

   CHECK(pan_batch_timing_dominant(&t) == PAN_BATCH_TIMING_FRONT);
}

static void
test_other_candidates(void)
{
   /* 建批的缓冲对象占多数：判成 pool，而不是含它的 init */
   struct pan_batch_timing pool_heavy =
      timing_with(30, 2, 3, 20, 5200, 60, 300, 200, 40);

   CHECK(pan_batch_timing_dominant(&pool_heavy) == PAN_BATCH_TIMING_POOL);

   /* 提交占多数：判成 submit，而不是含等待的整段 */
   struct pan_batch_timing submit_heavy =
      timing_with(30, 2, 3, 60, 40, 50, 5200, 300, 40);

   CHECK(pan_batch_timing_dominant(&submit_heavy) == PAN_BATCH_TIMING_SUBMIT);

   /* 等 GPU 占多数：判成 wait */
   struct pan_batch_timing wait_heavy =
      timing_with(30, 2, 3, 60, 40, 50, 200, 5200, 40);

   CHECK(pan_batch_timing_dominant(&wait_heavy) == PAN_BATCH_TIMING_WAIT);

   /* 回收占多数：判成 cleanup */
   struct pan_batch_timing cleanup_heavy =
      timing_with(30, 2, 3, 60, 40, 50, 200, 300, 5200);

   CHECK(pan_batch_timing_dominant(&cleanup_heavy) ==
         PAN_BATCH_TIMING_CLEANUP);

   /* 换帧缓冲本体占多数：判成 setfb */
   struct pan_batch_timing setfb_heavy =
      timing_with(30, 5200, 3, 60, 40, 50, 200, 300, 40);

   CHECK(pan_batch_timing_dominant(&setfb_heavy) == PAN_BATCH_TIMING_SETFB);
}

static void
test_ties(void)
{
   /* 并列时取枚举里靠前的一段：front 与 submit 同为 1 ms 判 front */
   struct pan_batch_timing t = timing_with(1000, 0, 0, 0, 0, 0, 1000, 0, 0);

   CHECK(pan_batch_timing_dominant(&t) == PAN_BATCH_TIMING_FRONT);

   /* init 与 pool 同为 1 ms 判 init：两段并列时取枚举里靠前的 */
   struct pan_batch_timing nested = timing_with(0, 0, 0, 1000, 1000, 0, 0, 0, 0);

   CHECK(pan_batch_timing_dominant(&nested) == PAN_BATCH_TIMING_INIT);
}

static void
test_subset_fields_ignored(void)
{
   /* bo_ns 与 cso_ns 是别的段的子集，不参与最大段的选取：只有它们非零时
    * 判"没有非零段"，不会把子段当成主因。 */
   struct pan_batch_timing t = {0};

   t.bo_ns = 6000 * 1000u;
   t.bo_map_ns = 5000 * 1000u;
   t.bo_wait_ns = 900 * 1000u;
   t.cso_ns = 6100 * 1000u;
   t.bo_new = 2;
   t.cso_vs_new = 1;
   t.cso_fs_new = 1;

   CHECK(pan_batch_timing_dominant(&t) == PAN_BATCH_TIMING_SEGMENTS);
}

int
main(void)
{
   test_no_reading();
   test_each_segment_alone();
   test_board_switch();
   test_board_same_fb();
   test_other_candidates();
   test_ties();
   test_subset_fields_ignored();

   if (g_failures) {
      fprintf(stderr, "%d failure(s)\n", g_failures);
      return 1;
   }

   printf("pan_batch_timing: all checks passed\n");
   return 0;
}
