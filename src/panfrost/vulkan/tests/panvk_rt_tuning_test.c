/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 光线追踪四个调优旋钮的解析与构建取法的主机单测。
 *
 * 只测纯计算（panvk_rt_tuning.h），不建设备、不编着色器：
 *   1. 四个旋钮的解析逐例核对取值与说明行：全部未设、两侧取值、
 *      只有一项、非法取值、空串、范围边界与四个旋钮同时非法。
 *      hploc 在本 GPU 上按非法值解析（开发板实测页错误，见 panvk_rt_tuning.h
 *      文件头）："hploc,ploc" 取缺省并写说明，另核 "ploc,ploc" 两侧取值。
 *   2. panvk_as_pick_build_type 逐例核对：旋钮 auto,auto 时四种构建
 *      标志组合都保留公共运行时的选择；hploc,ploc 下顶层 64 叶取 HPLOC、底层
 *      131072 叶带 ALLOW_UPDATE 取 PLOC、底层 4 叶保留、更新模式保留；lbvh,lbvh
 *      下顶层 5 叶取 LBVH。
 * 末行 "panvk_rt_tuning_test: PASS (0 checks failed)"，退出码 0。
 */
// 文档：D12-ADV-RT

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panvk_rt_tuning.h"

static int failures;

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 说明行里某个旋钮名的出现次数 */
static unsigned
note_count(const char *note, const char *var)
{
   unsigned count = 0;
   const size_t len = strlen(var);

   for (const char *p = note; (p = strstr(p, var)) != NULL; p += len)
      count++;

   return count;
}

/* 只设 build 一项的旋钮表 */
static struct panvk_rt_tuning_env
env_build(const char *value)
{
   struct panvk_rt_tuning_env env = {0};

   env.build = value;
   return env;
}

/* 四项都不设置：全部取缺省值，说明为空 */
static void
test_all_unset(void)
{
   struct panvk_rt_tuning tuning;
   char note[PANVK_RT_TUNING_NOTE_SIZE];

   panvk_rt_tuning_parse(&(struct panvk_rt_tuning_env){0}, &tuning, note,
                         sizeof(note));

   CHECK(tuning.build_tl == PANVK_RT_BUILD_AUTO &&
            tuning.build_bl == PANVK_RT_BUILD_AUTO,
         "all unset: build is %s,%s, want auto,auto",
         panvk_rt_build_type_name(tuning.build_tl),
         panvk_rt_build_type_name(tuning.build_bl));
   CHECK(tuning.stack_pipeline == PANVK_RT_STACK_PIPELINE_DEFAULT &&
            tuning.stack_pipeline == 16 && tuning.stack_ray_query == 0,
         "all unset: stack is %u,%u, want 16,auto",
         (unsigned)tuning.stack_pipeline, (unsigned)tuning.stack_ray_query);
   CHECK(tuning.swizzle == 0 && tuning.box16 == 0,
         "all unset: swizzle %u box16 %u, want 0,0", (unsigned)tuning.swizzle,
         (unsigned)tuning.box16);
   CHECK(note[0] == '\0', "all unset: the note is \"%s\", want empty", note);
}

/* 空串按未设置处理：取缺省值且不写说明 */
static void
test_empty_strings(void)
{
   struct panvk_rt_tuning tuning;
   char note[PANVK_RT_TUNING_NOTE_SIZE];
   const struct panvk_rt_tuning_env env = {
      .build = "",
      .stack = "",
      .swizzle = "",
      .box16 = "",
   };

   panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));

   CHECK(tuning.build_tl == PANVK_RT_BUILD_AUTO &&
            tuning.build_bl == PANVK_RT_BUILD_AUTO &&
            tuning.stack_pipeline == 16 && tuning.stack_ray_query == 0 &&
            tuning.swizzle == 0 && tuning.box16 == 0,
         "empty strings did not give the defaults");
   CHECK(note[0] == '\0', "empty strings wrote a note: \"%s\"", note);
}

/* RK_VK_RT_BUILD */
static void
test_build(void)
{
   struct panvk_rt_tuning tuning;
   struct panvk_rt_tuning_env env;
   char note[PANVK_RT_TUNING_NOTE_SIZE];

   env = env_build("hploc,ploc");
   panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));
#if PANVK_RT_TUNING_HPLOC_SUBGROUP16_OK
   CHECK(tuning.build_tl == PANVK_RT_BUILD_HPLOC &&
            tuning.build_bl == PANVK_RT_BUILD_PLOC,
         "hploc,ploc: got %s,%s", panvk_rt_build_type_name(tuning.build_tl),
         panvk_rt_build_type_name(tuning.build_bl));
   CHECK(note[0] == '\0', "hploc,ploc wrote a note: \"%s\"", note);
#else
   /* hploc 在本 GPU 上不可用（panvk_rt_tuning.h 文件头）：整个旋钮取缺省 */
   CHECK(tuning.build_tl == PANVK_RT_BUILD_AUTO &&
            tuning.build_bl == PANVK_RT_BUILD_AUTO,
         "hploc,ploc: got %s,%s, want auto,auto",
         panvk_rt_build_type_name(tuning.build_tl),
         panvk_rt_build_type_name(tuning.build_bl));
   CHECK(note_count(note, "RK_VK_RT_BUILD") == 1 &&
            strstr(note, "\"hploc,ploc\"") != NULL &&
            strstr(note, "hploc faults") != NULL,
         "hploc,ploc: the note \"%s\" does not name RK_VK_RT_BUILD, its "
         "text and the reason",
         note);

   env = env_build("ploc,ploc");
   panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));
   CHECK(tuning.build_tl == PANVK_RT_BUILD_PLOC &&
            tuning.build_bl == PANVK_RT_BUILD_PLOC,
         "ploc,ploc: got %s,%s", panvk_rt_build_type_name(tuning.build_tl),
         panvk_rt_build_type_name(tuning.build_bl));
   CHECK(note[0] == '\0', "ploc,ploc wrote a note: \"%s\"", note);
#endif

   env = env_build("lbvh");
   panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));
   CHECK(tuning.build_tl == PANVK_RT_BUILD_AUTO &&
            tuning.build_bl == PANVK_RT_BUILD_AUTO,
         "one item: got %s,%s, want auto,auto",
         panvk_rt_build_type_name(tuning.build_tl),
         panvk_rt_build_type_name(tuning.build_bl));
   CHECK(note_count(note, "RK_VK_RT_BUILD") == 1 &&
            strstr(note, "\"lbvh\"") != NULL,
         "one item: the note \"%s\" does not name RK_VK_RT_BUILD and its "
         "\"lbvh\" value",
         note);

   env = env_build("ploc,fast");
   panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));
   CHECK(tuning.build_tl == PANVK_RT_BUILD_AUTO &&
            tuning.build_bl == PANVK_RT_BUILD_AUTO,
         "ploc,fast: got %s,%s, want auto,auto",
         panvk_rt_build_type_name(tuning.build_tl),
         panvk_rt_build_type_name(tuning.build_bl));
   CHECK(note_count(note, "RK_VK_RT_BUILD") == 1 &&
            strstr(note, "\"ploc,fast\"") != NULL,
         "ploc,fast: the note \"%s\" does not name RK_VK_RT_BUILD", note);
}

/* RK_VK_RT_STACK */
static void
test_stack(void)
{
   static const struct {
      const char *value;
      bool valid;
   } cases[] = {
      {"16,8", true},
      {"private,auto", true},
      {"3,8", false},
      {"65,16", false},
      {"16,0", false},
      {"private,16", true},
      {"4,64", true},
      {"64,4", true},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      struct panvk_rt_tuning tuning;
      char note[PANVK_RT_TUNING_NOTE_SIZE];
      const struct panvk_rt_tuning_env env = {.stack = cases[i].value};

      panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));

      if (cases[i].valid) {
         CHECK(note[0] == '\0', "stack=\"%s\" wrote a note: \"%s\"",
               cases[i].value, note);
      } else {
         CHECK(tuning.stack_pipeline == 16 && tuning.stack_ray_query == 0,
               "stack=\"%s\": got %u,%u, want 16,auto", cases[i].value,
               (unsigned)tuning.stack_pipeline,
               (unsigned)tuning.stack_ray_query);
         CHECK(note_count(note, "RK_VK_RT_STACK") == 1,
               "stack=\"%s\": the note \"%s\" does not name RK_VK_RT_STACK",
               cases[i].value, note);
      }
   }

   {
      struct panvk_rt_tuning tuning;
      char note[PANVK_RT_TUNING_NOTE_SIZE];
      const struct panvk_rt_tuning_env env = {.stack = "16,8"};

      panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));
      CHECK(tuning.stack_pipeline == 16 && tuning.stack_ray_query == 8,
            "stack=16,8: got %u,%u", (unsigned)tuning.stack_pipeline,
            (unsigned)tuning.stack_ray_query);
   }

   /* private 仍可取：光追管线的行为（缺省换成共享栈之后供复测） */
   {
      struct panvk_rt_tuning tuning;
      char note[PANVK_RT_TUNING_NOTE_SIZE];
      const struct panvk_rt_tuning_env env = {.stack = "private,auto"};

      panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));
      CHECK(tuning.stack_pipeline == 0 && tuning.stack_ray_query == 0 &&
               note[0] == '\0',
            "stack=private,auto: got %u,%u note \"%s\"",
            (unsigned)tuning.stack_pipeline, (unsigned)tuning.stack_ray_query,
            note);
   }

   /* 非法值的说明行写改用的缺省值 16,auto */
   {
      struct panvk_rt_tuning tuning;
      char note[PANVK_RT_TUNING_NOTE_SIZE];
      const struct panvk_rt_tuning_env env = {.stack = "3,8"};

      panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));
      CHECK(strstr(note, "16,auto") != NULL,
            "stack=3,8: the note \"%s\" does not name the default 16,auto",
            note);
   }
}

/* RK_VK_RT_SWIZZLE 与 RK_VK_RT_BOX16 */
static void
test_swizzle_box16(void)
{
   static const struct {
      const char *value;
      uint8_t want;
   } cases[] = {
      {"1", 1},
      {"2", 0},
      {"on", 0},
      {"0", 0},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      struct panvk_rt_tuning tuning;
      char note[PANVK_RT_TUNING_NOTE_SIZE];
      const struct panvk_rt_tuning_env env = {.swizzle = cases[i].value};

      panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));
      CHECK(tuning.swizzle == cases[i].want && tuning.box16 == 0,
            "swizzle=\"%s\": got swizzle %u box16 %u", cases[i].value,
            (unsigned)tuning.swizzle, (unsigned)tuning.box16);

      if (strcmp(cases[i].value, "2") == 0 ||
          strcmp(cases[i].value, "on") == 0) {
         CHECK(note_count(note, "RK_VK_RT_SWIZZLE") == 1,
               "swizzle=\"%s\": the note \"%s\" does not name "
               "RK_VK_RT_SWIZZLE",
               cases[i].value, note);
      } else {
         CHECK(note[0] == '\0', "swizzle=\"%s\" wrote a note: \"%s\"",
               cases[i].value, note);
      }
   }

   {
      struct panvk_rt_tuning tuning;
      char note[PANVK_RT_TUNING_NOTE_SIZE];
      const struct panvk_rt_tuning_env env = {.box16 = "1"};

      panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));
      CHECK(tuning.box16 == 1 && tuning.swizzle == 0,
            "box16=1: got swizzle %u box16 %u", (unsigned)tuning.swizzle,
            (unsigned)tuning.box16);
      CHECK(note[0] == '\0', "box16=1 wrote a note: \"%s\"", note);
   }

   {
      struct panvk_rt_tuning tuning;
      char note[PANVK_RT_TUNING_NOTE_SIZE];
      const struct panvk_rt_tuning_env env = {.box16 = "2"};

      panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));
      CHECK(tuning.box16 == 0, "box16=2: got %u, want 0",
            (unsigned)tuning.box16);
      CHECK(note_count(note, "RK_VK_RT_BOX16") == 1,
            "box16=2: the note \"%s\" does not name RK_VK_RT_BOX16", note);
   }
}

/* 四个旋钮同时非法：四段说明都在、各自完整、取值全为缺省值 */
static void
test_all_invalid(void)
{
   struct panvk_rt_tuning tuning;
   char note[PANVK_RT_TUNING_NOTE_SIZE];
   const struct panvk_rt_tuning_env env = {
      .build = "ploc,fast",
      .stack = "16,0",
      .swizzle = "2",
      .box16 = "on",
   };

   panvk_rt_tuning_parse(&env, &tuning, note, sizeof(note));

   CHECK(tuning.build_tl == PANVK_RT_BUILD_AUTO &&
            tuning.build_bl == PANVK_RT_BUILD_AUTO &&
            tuning.stack_pipeline == 16 && tuning.stack_ray_query == 0 &&
            tuning.swizzle == 0 && tuning.box16 == 0,
         "four invalid knobs did not give the defaults");

   CHECK(note_count(note, "RK_VK_RT_BUILD") == 1 &&
            note_count(note, "RK_VK_RT_STACK") == 1 &&
            note_count(note, "RK_VK_RT_SWIZZLE") == 1 &&
            note_count(note, "RK_VK_RT_BOX16") == 1,
         "four invalid knobs: the note \"%s\" does not carry each of the four "
         "items exactly once",
         note);
   CHECK(strstr(note, "\"ploc,fast\"") != NULL &&
            strstr(note, "\"16,0\"") != NULL &&
            strstr(note, "\"2\"") != NULL && strstr(note, "\"on\"") != NULL,
         "four invalid knobs: the note \"%s\" does not quote the four values",
         note);
}

/* 构建取法：旋钮 auto,auto 时四种标志组合都保留 */
static void
test_pick_auto(void)
{
   static const uint32_t flags[] = {
      0,
      0x1, /* VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR */
      0x2, /* PREFER_FAST_BUILD */
      0x4, /* PREFER_FAST_TRACE */
      0x7, /* 三者齐 */
   };
   const struct panvk_rt_tuning tuning = {
      .build_tl = PANVK_RT_BUILD_AUTO,
      .build_bl = PANVK_RT_BUILD_AUTO,
   };

   for (unsigned i = 0; i < ARRAY_SIZE(flags); i++) {
      CHECK(panvk_as_pick_build_type(true, flags[i], 64, false, &tuning) ==
               PANVK_RT_BUILD_AUTO,
            "auto,auto top-level, flags 0x%x: the runtime choice changed",
            flags[i]);
      CHECK(panvk_as_pick_build_type(false, flags[i], 131072, false, &tuning) ==
               PANVK_RT_BUILD_AUTO,
            "auto,auto bottom-level, flags 0x%x: the runtime choice was "
            "overridden",
            flags[i]);
   }
}

/* 构建取法：旋钮明确指定时只在非更新、叶数大于 4 时改写 */
static void
test_pick_explicit(void)
{
   const struct panvk_rt_tuning hploc_ploc = {
      .build_tl = PANVK_RT_BUILD_HPLOC,
      .build_bl = PANVK_RT_BUILD_PLOC,
   };
   const struct panvk_rt_tuning lbvh_lbvh = {
      .build_tl = PANVK_RT_BUILD_LBVH,
      .build_bl = PANVK_RT_BUILD_LBVH,
   };
   const struct panvk_rt_tuning hploc_auto = {
      .build_tl = PANVK_RT_BUILD_HPLOC,
      .build_bl = PANVK_RT_BUILD_AUTO,
   };

   CHECK(panvk_as_pick_build_type(true, 0, 64, false, &hploc_ploc) ==
            PANVK_RT_BUILD_HPLOC,
         "hploc,ploc: top-level 64 leaves did not pick HPLOC");
   CHECK(panvk_as_pick_build_type(false, 0x1, 131072, false, &hploc_ploc) ==
            PANVK_RT_BUILD_PLOC,
         "hploc,ploc: bottom-level 131072 leaves with ALLOW_UPDATE did not "
         "pick PLOC");
   CHECK(panvk_as_pick_build_type(false, 0, 4, false, &hploc_ploc) ==
            PANVK_RT_BUILD_AUTO,
         "hploc,ploc: 4 leaves did not keep the runtime choice");
   CHECK(panvk_as_pick_build_type(true, 0, 64, true, &hploc_ploc) ==
            PANVK_RT_BUILD_AUTO,
         "hploc,ploc: update mode overwrote the internal type");
   CHECK(panvk_as_pick_build_type(true, 0, 5, false, &lbvh_lbvh) ==
            PANVK_RT_BUILD_LBVH,
         "lbvh,lbvh: top-level 5 leaves did not pick LBVH");
   CHECK(panvk_as_pick_build_type(false, 0, 64, false, &hploc_auto) ==
            PANVK_RT_BUILD_AUTO,
         "hploc,auto: the bottom-level auto side did not keep the runtime "
         "choice");
}

int
main(void)
{
   test_all_unset();
   test_empty_strings();
   test_build();
   test_stack();
   test_swizzle_box16();
   test_all_invalid();
   test_pick_auto();
   test_pick_explicit();

   if (failures != 0) {
      printf("panvk_rt_tuning_test: FAIL (%d checks failed)\n", failures);
      return 1;
   }

   printf("panvk_rt_tuning_test: PASS (0 checks failed)\n");
   return 0;
}
