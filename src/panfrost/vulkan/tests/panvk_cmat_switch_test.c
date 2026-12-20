/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * RK_VK_CMAT 开关判定纯函数（panvk_cmat_enabled_for_arch，panvk_cmat_switch.h）
 * 的主机单测。
 *
 * 三档架构各一条规则：
 *   - v9 及以前一律不报：没有满子组的 4×4 线程网格（v6/v7 的子组是 4/8、v8 是 8），
 *     v10 模拟的前提不成立；
 *   - v10 缺省不报，只有恰好 "1" 才报：没有 MMUL，乘加由子组洗牌加标量乘加展开，
 *     报出会把 ncnn 与 llama.cpp 换到比它们自己的内核更慢的路上；不设、空串、
 *     "0" 与其余文本都不报；
 *   - v11 及以后有 MMUL，照 RK_VK_RT 的约定：不设与空串打开，只有恰好 "0" 关闭，
 *     其余文本一律打开。
 *
 * "1" 与 "0" 的边界逐字符核对到（开关文本是环境变量的原样取值，没有规范化一步）：
 * 多一个字符、多一个空格、大小写不同、数值相近的都不算 "1"/"0"。
 *
 * 属性函数 panvk_GetPhysicalDeviceCooperativeMatrixPropertiesKHR 要在
 * VkPhysicalDevice 上取架构与开关，主机上没有可建的物理设备，这一测不覆盖它；
 * 组数与形状由开发板探针 vkcompute -cmat 按设备枚举逐组核对。
 *
 * 不建设备，不发命令。
 */
// 文档：VK-CMD-CMAT

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "panvk_cmat_switch.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         fflush(stdout);                                                       \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* v10：缺省不报，只有恰好 "1" 才报。 */
static void
test_v10_cases(void)
{
   static const struct {
      const char *text;
      bool want;
   } cases[] = {
      {NULL,  false},
      {"",    false},
      {"0",   false},
      {"1",   true},
      {"off", false},
      {"on",  false},
      {"2",   false},
      {"true", false},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      bool got = panvk_cmat_enabled_for_arch(10, cases[i].text);

      CHECK(got == cases[i].want, "v10 \"%s\": %s, want %s",
            cases[i].text ? cases[i].text : "(null)", got ? "on" : "off",
            cases[i].want ? "on" : "off");
   }
}

/* v11 及以后：不设与空串打开，恰好 "0" 关闭。12 与 13 两档同一规则。 */
static void
test_v11_and_later_cases(void)
{
   static const unsigned arches[] = { 11, 12, 13 };
   static const struct {
      const char *text;
      bool want;
   } cases[] = {
      {NULL,  true},
      {"",    true},
      {"0",   false},
      {"1",   true},
      {"off", true},
      {"on",  true},
   };

   for (unsigned a = 0; a < sizeof(arches) / sizeof(arches[0]); a++) {
      for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
         bool got = panvk_cmat_enabled_for_arch(arches[a], cases[i].text);

         CHECK(got == cases[i].want, "v%u \"%s\": %s, want %s", arches[a],
               cases[i].text ? cases[i].text : "(null)", got ? "on" : "off",
               cases[i].want ? "on" : "off");
      }
   }
}

/* v9 及以前一律不报，开关写什么都不改结论。 */
static void
test_earlier_arches(void)
{
   static const unsigned arches[] = { 6, 7, 8, 9 };
   static const char *texts[] = { NULL, "", "0", "1", "off" };

   for (unsigned a = 0; a < sizeof(arches) / sizeof(arches[0]); a++) {
      for (unsigned i = 0; i < sizeof(texts) / sizeof(texts[0]); i++)
         CHECK(!panvk_cmat_enabled_for_arch(arches[a], texts[i]),
               "v%u \"%s\": on, want off", arches[a],
               texts[i] ? texts[i] : "(null)");
   }
}

/* "形似 1 而不是 1"与"形似 0 而不是 0"的边界：v10 上这些都不算打开，v11 上这些
 * 都不算关闭。 */
static void
test_near_misses(void)
{
   static const char *near_one[] = { " 1", "1 ", "1\t", "01", "0x1", "1.0",
                                     "+1", "-1", "１" };
   static const char *near_zero[] = { " 0", "0 ", "0\t", "00", "0x0", "0.0",
                                      "-0", "+0", "false", "OFF" };

   for (unsigned i = 0; i < sizeof(near_one) / sizeof(near_one[0]); i++) {
      CHECK(!panvk_cmat_enabled_for_arch(10, near_one[i]),
            "v10 \"%s\": on, want off (only exactly \"1\" opts in)", near_one[i]);
      CHECK(panvk_cmat_enabled_for_arch(11, near_one[i]),
            "v11 \"%s\": off, want on (only exactly \"0\" opts out)",
            near_one[i]);
   }

   for (unsigned i = 0; i < sizeof(near_zero) / sizeof(near_zero[0]); i++) {
      CHECK(!panvk_cmat_enabled_for_arch(10, near_zero[i]),
            "v10 \"%s\": on, want off", near_zero[i]);
      CHECK(panvk_cmat_enabled_for_arch(11, near_zero[i]),
            "v11 \"%s\": off, want on", near_zero[i]);
   }

   /* "1" 之后再判一次，确认判定不是把入参改写了的副作用。 */
   CHECK(panvk_cmat_enabled_for_arch(10, "1"), "v10 \"1\" still on");
   CHECK(!panvk_cmat_enabled_for_arch(10, "0"), "v10 \"0\" still off");
   CHECK(panvk_cmat_enabled_for_arch(11, NULL), "v11 NULL still on");
   CHECK(!panvk_cmat_enabled_for_arch(11, "0"), "v11 \"0\" still off");
}

int
main(void)
{
   test_v10_cases();
   test_v11_and_later_cases();
   test_earlier_arches();
   test_near_misses();

   if (failures) {
      printf("panvk_cmat_switch: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_cmat_switch: all checks passed\n");
   return 0;
}
