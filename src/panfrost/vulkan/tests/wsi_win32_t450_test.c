/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * WSI 硬件呈现分段计时的分布统计的主机单测。
 *
 * wsi_win32_t450_add / wsi_win32_t450_avg / wsi_win32_t450_pct 是 static inline 的
 * 纯函数（声明在 wsi_common_win32_rules.h，经 wsi_common.h 包含），
 * MESA_VK_WSI_DEBUG=t450 的直方图靠它们给出均值、p50、p99 与最大值；主机上不需要
 * D3D11 设备与窗口。
 *
 * 逐项传入：
 * - 空表：均值为 0、百分位为 0、最大值为 0（没有样本时输出行整行不打，这里只
 *   核对函数本身不读出未初始化的格子）；
 * - 落格边界：0、49 与 50 微秒分别落在第 0 格与第 1 格，报出的格下界是 0 与 50；
 *   一格是 50 微秒；
 * - 溢出格：15950 微秒（最后一格的格下界）落在最后一格，20000 微秒也落在最后一
 *   格；两者按最近秩法落在溢出格时报实测最大值而不是格下界；
 * - 最近秩法与平均值：100 个 1000 微秒的样本（全部落在第 20 格），以及 98 个
 *   100 微秒加 2 个 3000 微秒的混合分布（第 99 个样本落在 3000 的那一格）；
 * - 均值向下取整：101 微秒分两个样本，均值为 50；
 * - 最大值是精确值，不受格宽影响；
 * - 百分位参数 0 与超过 100 的取值钳到 1 与 100。
 *
 * 取值取开发板实测的量级：一次 1080p 的 CopyResource 与一次 Present1 在几十微秒
 * 到两毫秒之间，最长的一次呈现 22.173 ms（pres.txt 的 present 段最大值）。
 */
// 文档：VK-WSI-HWP

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* VK_USE_PLATFORM_WIN32_KHR 由 meson 的 c_args 传进来（与驱动同一口径） */
#include <vulkan/vulkan_core.h>

#include "vulkan/wsi/wsi_common.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                   \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

int
main(void)
{
   /* 一格 50 微秒，最后一格是溢出格 */
   CHECK(WSI_WIN32_T450_BUCKET_US == 50, "a bucket is 50 us");
   CHECK(WSI_WIN32_T450_BUCKET_COUNT == 320, "320 buckets cover 0 to 16 ms");

   /* 空表 */
   {
      struct wsi_win32_t450_hist h = { 0 };

      CHECK(wsi_win32_t450_avg(&h) == 0, "an empty table has no average");
      CHECK(wsi_win32_t450_pct(&h, 50) == 0, "an empty table has no p50");
      CHECK(wsi_win32_t450_pct(&h, 99) == 0, "an empty table has no p99");
      CHECK(h.max_us == 0, "an empty table has no maximum");
   }

   /* 落格边界：格 i 收 [i*50, (i+1)*50) 微秒，报出的格下界是 i*50 */
   {
      struct wsi_win32_t450_hist h = { 0 };

      wsi_win32_t450_add(&h, 0);
      CHECK(h.n == 1, "one sample");
      CHECK(h.buckets[0] == 1, "0 us lands in the first bucket");
      CHECK(wsi_win32_t450_pct(&h, 50) == 0, "the first bucket reports 0 us");

      wsi_win32_t450_add(&h, 49);
      CHECK(h.buckets[0] == 2, "49 us is still the first bucket");
      CHECK(h.max_us == 49, "the maximum is the exact value");

      wsi_win32_t450_add(&h, 50);
      CHECK(h.buckets[1] == 1, "50 us starts the second bucket");
      CHECK(wsi_win32_t450_pct(&h, 99) == 50,
            "the second bucket reports 50 us");
      CHECK(wsi_win32_t450_pct(&h, 100) == 50,
            "the 100th percentile is the largest sample");
   }

   /* 溢出格按实测最大值报，不按格下界 */
   {
      struct wsi_win32_t450_hist h = { 0 };
      const uint32_t last = WSI_WIN32_T450_BUCKET_COUNT - 1;

      wsi_win32_t450_add(&h, (uint64_t)last * 50);
      CHECK(h.buckets[last] == 1, "15950 us is the overflow bucket");
      CHECK(wsi_win32_t450_pct(&h, 50) == (uint64_t)last * 50,
            "the overflow bucket reports the exact sample");

      wsi_win32_t450_add(&h, 22173); /* 开发板实测的一次最长呈现 */
      CHECK(h.buckets[last] == 2, "22173 us is in the overflow bucket too");
      CHECK(wsi_win32_t450_pct(&h, 99) == 22173,
            "an overflowing sample is reported as its exact value");
      CHECK(h.max_us == 22173, "the maximum follows the larger sample");
   }

   /* 最近秩法：100 个样本全落在同一格 */
   {
      struct wsi_win32_t450_hist h = { 0 };

      for (uint32_t i = 0; i < 100; i++)
         wsi_win32_t450_add(&h, 1000);

      CHECK(h.n == 100, "100 samples");
      CHECK(h.buckets[20] == 100, "1000 us lands in bucket 20");
      CHECK(wsi_win32_t450_avg(&h) == 1000, "the average is 1000 us");
      CHECK(wsi_win32_t450_pct(&h, 50) == 1000, "p50 is 1000 us");
      CHECK(wsi_win32_t450_pct(&h, 99) == 1000, "p99 is 1000 us");
      CHECK(h.max_us == 1000, "the maximum is 1000 us");
   }

   /* 混合分布：98 个 100 微秒加 2 个 3000 微秒，第 99 个样本在 3000 那一格 */
   {
      struct wsi_win32_t450_hist h = { 0 };

      for (uint32_t i = 0; i < 98; i++)
         wsi_win32_t450_add(&h, 100);
      for (uint32_t i = 0; i < 2; i++)
         wsi_win32_t450_add(&h, 3000);

      CHECK(h.buckets[2] == 98, "100 us lands in bucket 2");
      CHECK(h.buckets[60] == 2, "3000 us lands in bucket 60");
      CHECK(wsi_win32_t450_pct(&h, 50) == 100,
            "p50 stays in the fast bucket");
      CHECK(wsi_win32_t450_pct(&h, 98) == 100,
            "the 98th percentile is still the fast bucket");
      CHECK(wsi_win32_t450_pct(&h, 99) == 3000,
            "p99 reaches the slow bucket");
      CHECK(wsi_win32_t450_avg(&h) == 158,
            "the average is (98*100 + 2*3000) / 100");
      CHECK(h.max_us == 3000, "the maximum is 3000 us");
   }

   /* 均值向下取整，最大值精确 */
   {
      struct wsi_win32_t450_hist h = { 0 };

      wsi_win32_t450_add(&h, 50);
      wsi_win32_t450_add(&h, 51);
      CHECK(wsi_win32_t450_avg(&h) == 50, "101 us over two samples averages 50");
      CHECK(h.max_us == 51, "the maximum is 51 us");
   }

   /* 百分位参数钳位：0 按第 1 个样本，超过 100 按最大样本 */
   {
      struct wsi_win32_t450_hist h = { 0 };

      wsi_win32_t450_add(&h, 200);
      wsi_win32_t450_add(&h, 400);
      CHECK(wsi_win32_t450_pct(&h, 0) == 200,
            "the 0th percentile is clamped to the first sample");
      CHECK(wsi_win32_t450_pct(&h, 150) == 400,
            "a percentile above 100 is clamped to 100");
   }

   if (failures == 0) {
      printf("wsi_win32_t450: all checks passed\n");
      return 0;
   }

   printf("wsi_win32_t450: %d checks failed\n", failures);
   return 1;
}
