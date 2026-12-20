/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * RKVKTRACE 开关判定纯函数（panvk_trace_policy.h 的
 * panvk_trace_switch_on，panvk_instance.c 的 panvk_trace_on 用它读一次环境
 * 变量）的主机单测。判定的约定：不设（NULL）、空串与恰好 "0" 不写；"1" 与
 * 其余非空文本写。前四个输入在前，后面补"形似 0 而不是 0"的一组，
 * 确认只有恰好 "0" 关。不建设备、不写日志。
 */
// 文档：VK-DEV

#include <stdbool.h>
#include <stdio.h>

#include "panvk_trace_policy.h"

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

/* 固定的四个输入：不设、空串、"0" 不写，"1" 写。 */
static void
test_switch_cases(void)
{
   static const struct {
      const char *text;
      bool want;
   } cases[] = {
      {NULL, false},
      {"",   false},
      {"0",  false},
      {"1",  true},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      bool got = panvk_trace_switch_on(cases[i].text);

      CHECK(got == cases[i].want, "\"%s\": %s, want %s",
            cases[i].text ? cases[i].text : "(null)", got ? "on" : "off",
            cases[i].want ? "on" : "off");
   }
}

/* "只有恰好 "0" 关"的边界：多一个字符、多一个空白、大小写不同、数值相近的
 * 都开；连续的 0 与前后带空白的 0 也不算恰好 "0"。 */
static void
test_switch_near_misses(void)
{
   static const char *on_texts[] = {
      "00", "0 ", " 0", "0\t", "0\n", "0x0", "0.0", "-0", "+0",
      "false", "off", "OFF", "disable", "2", "9",
   };

   for (unsigned i = 0; i < sizeof(on_texts) / sizeof(on_texts[0]); i++) {
      bool got = panvk_trace_switch_on(on_texts[i]);

      CHECK(got, "\"%s\": expected on (anything but exactly \"0\")",
            on_texts[i]);
   }

   /* "0" 之后再判一次，确认判定没有改写入参的副作用 */
   CHECK(!panvk_trace_switch_on("0"), "\"0\" still off");
   CHECK(!panvk_trace_switch_on(NULL), "NULL still off");
}

int
main(void)
{
   test_switch_cases();
   test_switch_near_misses();

   if (failures) {
      printf("panvk_trace_switch_test: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_trace_switch_test: PASS (0 checks failed)\n");
   return 0;
}
