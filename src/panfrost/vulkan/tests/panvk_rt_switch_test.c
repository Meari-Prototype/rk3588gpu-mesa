/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * RK_VK_RT 开关判定纯函数（panvk_rt_switch_from_text，
 * panvk_nir_lower_ray_queries.c）的主机单测。
 *
 * 判定的约定：不设（NULL）与空串打开，只有恰好 "0" 关闭，其余文本一律打开
 * （照 RK_VK_GS 的判定抽出的纯函数）。固定的五个输入在前（NULL、""、"0"、
 * "1"、"off"）；后面补"形似 0 而不是 0"与大小写、带空白的一组，把"不是 "0"
 * 时打开"逐字符核对到（开关文本是环境变量的原样取值，没有规范化一步）。
 * 不建设备，不发命令。
 */
// 文档：D12-ADV-RT

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "panvk_rt_tuning.h"

bool
panvk_rt_switch_from_text(const char *text);

/* 本测试把 panvk_nir_lower_ray_queries.c 整个编进来，
 * 该文件的 init_ray_query_vars 读旋钮 panvk_rt_tuning_get。主机单测不读环境变量，
 * 取值固定为缺省：build=auto,auto、光追管线 private、光线查询 auto、swizzle=0、
 * box16=0，与起点的行为一致（见 panvk_rt_tuning.h 的缺省值）。 */
static const struct panvk_rt_tuning test_default_tuning;

const struct panvk_rt_tuning *
panvk_rt_tuning_get(void)
{
   return &test_default_tuning;
}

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

/* 固定的五个输入：期望开、开、关、开、开。 */
static void
test_switch_cases(void)
{
   static const struct {
      const char *text;
      bool want;
   } cases[] = {
      {NULL, true},
      {"",   true},
      {"0",  false},
      {"1",  true},
      {"off", true},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      bool got = panvk_rt_switch_from_text(cases[i].text);

      CHECK(got == cases[i].want, "\"%s\": %s, want %s",
            cases[i].text ? cases[i].text : "(null)", got ? "on" : "off",
            cases[i].want ? "on" : "off");
   }
}

/* "不是 "0" 时打开"的边界：多一个字符、多一个空格、大小写不同、数值相近、
 * 换行结尾的都开；连续的 0、前后的空白都不算 "0"。 */
static void
test_switch_near_misses(void)
{
   static const char *on_texts[] = {
      "00", "0 ", " 0", "0\t", "0\n", "0x0", "0.0", "-0", "+0",
      "false", "off0", "OFF", "Off", "disable", "2", "9",
   };

   for (unsigned i = 0; i < sizeof(on_texts) / sizeof(on_texts[0]); i++) {
      bool got = panvk_rt_switch_from_text(on_texts[i]);

      CHECK(got, "\"%s\": expected on (anything but exactly \"0\")",
            on_texts[i]);
   }

   /* "0" 之后再判一次，确认开不是把入参改写了的副作用 */
   CHECK(!panvk_rt_switch_from_text("0"), "\"0\" still off");
   CHECK(panvk_rt_switch_from_text(NULL), "NULL still on");
}

int
main(void)
{
   test_switch_cases();
   test_switch_near_misses();

   if (failures) {
      printf("panvk_rt_switch_test: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_rt_switch_test: PASS (0 checks failed)\n");
   return 0;
}
