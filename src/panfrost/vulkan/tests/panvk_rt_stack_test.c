/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 光追管线的栈大小与栈容量（panvk_rt_stack.h 的纯函数）的主机单测。
 *
 * 缺省栈大小按规范公式核对六例（48、16、240、128、720、144），另补三例边界：全 0 输入、
 * 深度 2^32 - 1（公式饱和到 UINT32_MAX）与命中属性只在相交与任意命中一侧。
 *
 * 组栈大小按 vulkan_core.h 的 VkShaderGroupShaderKHR 四个取值（GENERAL 0、
 * CLOSEST_HIT 1、ANY_HIT 2、INTERSECTION 3）与两个表外值（4 与
 * VK_SHADER_GROUP_SHADER_MAX_ENUM_KHR）各输入一遍，有相交与没有相交两种组各一轮。
 *
 * 栈容量（编进循环调度着色器暂存区的栈字节数）：不带与带动态栈大小两种，各取
 * vkray 完整管线的阶段栈大小（光线生成 64、最近命中 128，深度 2；可调用为 0，两种
 * 结果相同）、有可调用阶段的一例（可调用一项按 2 倍与 31 倍）、深度 31 的一例、
 * 全 0 输入（只剩栈顶预留）与深度 2^32 - 1（饱和到 UINT32_MAX）；另核对栈容量上限
 * 与 TLS 上限的关系。期望值按规范公式加补的差额算出。
 *
 * 栈顶预留（取命中属性区的 32 字节）只补差额：某一层在公式里记的帧不小于 32 时不补，
 * 否则补到 32。表里四类边界各一例：每层都大于预留（不补）、每层
 * 16 字节（补 16）、每层 0 字节（补满 32）、深度 0 与深度 1 两个端与深度 15 的
 * 每层 112 字节那一档（开发板上的深递归形状，不补）。
 *
 * 只测纯计算，不建设备。
 */
// 文档：D12-ADV-RT

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "panvk_rt_stack.h"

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

/* 期望文件 "default pipeline stack size" 一节的六例：各阶段的栈大小与深度，末项
 * 是文件给出的结果。 */
struct stack_case {
   uint32_t raygen;
   uint32_t closest_hit;
   uint32_t miss;
   uint32_t intersection;
   uint32_t any_hit;
   uint32_t callable;
   uint32_t depth;
   uint32_t want;
};

static const struct stack_case expect_cases[] = {
   {16, 32, 16, 0, 0, 0, 1, 48},
   {16, 32, 16, 0, 0, 0, 0, 16},
   {48, 64, 16, 8, 8, 32, 2, 240},
   {0, 0, 0, 64, 64, 0, 1, 128},
   {32, 16, 16, 0, 0, 96, 31, 720},
   {16, 48, 16, 0, 0, 16, 2, 144},
};

static void
test_default_stack_size(void)
{
   for (unsigned i = 0; i < sizeof(expect_cases) / sizeof(expect_cases[0]); i++) {
      const struct stack_case *c = &expect_cases[i];
      const uint32_t got = panvk_rt_default_stack_size(
         c->raygen, c->closest_hit, c->miss, c->intersection, c->any_hit,
         c->callable, c->depth);

      CHECK(got == c->want,
            "case %u (raygen %" PRIu32 " chit %" PRIu32 " miss %" PRIu32
            " isec %" PRIu32 " ahit %" PRIu32 " callable %" PRIu32
            " depth %" PRIu32 "): %" PRIu32 ", want %" PRIu32,
            i, c->raygen, c->closest_hit, c->miss, c->intersection, c->any_hit,
            c->callable, c->depth, got, c->want);
   }

   /* 没有任何阶段、深度为 0：没有栈可用，也没有栈可算 */
   CHECK(panvk_rt_default_stack_size(0, 0, 0, 0, 0, 0, 0) == 0,
         "all zero: %" PRIu32, panvk_rt_default_stack_size(0, 0, 0, 0, 0, 0, 0));

   /* 合法的深度上限是物理设备报的 maxRayRecursionDepth（31），按 32 位里能给的
    * 最大深度算一遍：结果必须饱和而不是回绕成一个很小的值 */
   CHECK(panvk_rt_default_stack_size(32, 16, 16, 0, 0, 96, UINT32_MAX) ==
            UINT32_MAX,
         "depth 2^32-1: %" PRIu32,
         panvk_rt_default_stack_size(32, 16, 16, 0, 0, 96, UINT32_MAX));

   /* 相交与任意命中只在第三项里取和：深度 1 时它们与最近命中、未命中取最大 */
   CHECK(panvk_rt_default_stack_size(0, 8, 8, 32, 32, 0, 1) == 64,
         "isec+ahit: %" PRIu32,
         panvk_rt_default_stack_size(0, 8, 8, 32, 32, 0, 1));

   /* 深度 1 时第二项只算一层，深度 2 起每多一层加一次 max(最近命中, 未命中) */
   CHECK(panvk_rt_default_stack_size(0, 0, 0, 0, 0, 0, 1) == 0,
         "no stages depth 1: %" PRIu32,
         panvk_rt_default_stack_size(0, 0, 0, 0, 0, 0, 1));
}

/* 组栈大小的一轮输入：四个阶段值与"组里有没有相交"。 */
struct group_sizes_case {
   uint32_t general;
   uint32_t closest_hit;
   uint32_t any_hit;
   uint32_t intersection;
   bool has_intersection;
};

static void
check_group_shader(VkShaderGroupShaderKHR shader, const char *name,
                   const struct group_sizes_case *c, uint32_t want)
{
   struct panvk_rt_group_stack_sizes sizes = {
      .general = c->general,
      .closest_hit = c->closest_hit,
      .any_hit = c->any_hit,
      .intersection = c->intersection,
      .has_intersection = c->has_intersection,
   };
   const uint32_t got = panvk_rt_group_stack_size(shader, &sizes);

   CHECK(got == want, "%s: %" PRIu32 ", want %" PRIu32, name, got, want);
}

static void
test_group_stack_size(void)
{
   /* 四个值互不相同，取错一项一眼可辨；有相交时任意命中回答 0 */
   const struct group_sizes_case with_isec = {
      .general = 11,
      .closest_hit = 22,
      .any_hit = 33,
      .intersection = 44,
      .has_intersection = true,
   };
   const struct group_sizes_case without_isec = {
      .general = 11,
      .closest_hit = 22,
      .any_hit = 33,
      .intersection = 44,
      .has_intersection = false,
   };

   /* vulkan_core.h 的四个取值 */
   check_group_shader(VK_SHADER_GROUP_SHADER_GENERAL_KHR,
                      "GENERAL with isec", &with_isec, 11);
   check_group_shader(VK_SHADER_GROUP_SHADER_CLOSEST_HIT_KHR,
                      "CLOSEST_HIT with isec", &with_isec, 22);
   check_group_shader(VK_SHADER_GROUP_SHADER_ANY_HIT_KHR,
                      "ANY_HIT with isec", &with_isec, 0);
   check_group_shader(VK_SHADER_GROUP_SHADER_INTERSECTION_KHR,
                      "INTERSECTION with isec", &with_isec, 44);

   check_group_shader(VK_SHADER_GROUP_SHADER_GENERAL_KHR,
                      "GENERAL without isec", &without_isec, 11);
   check_group_shader(VK_SHADER_GROUP_SHADER_CLOSEST_HIT_KHR,
                      "CLOSEST_HIT without isec", &without_isec, 22);
   check_group_shader(VK_SHADER_GROUP_SHADER_ANY_HIT_KHR,
                      "ANY_HIT without isec", &without_isec, 33);
   check_group_shader(VK_SHADER_GROUP_SHADER_INTERSECTION_KHR,
                      "INTERSECTION without isec", &without_isec, 44);

   /* 表外值：vulkan_core.h 的四个有效取值之后的最小值 4，与最大枚举值
    * VK_SHADER_GROUP_SHADER_MAX_ENUM_KHR */
   check_group_shader((VkShaderGroupShaderKHR)4, "value 4 with isec", &with_isec,
                      0);
   check_group_shader((VkShaderGroupShaderKHR)4, "value 4 without isec",
                      &without_isec, 0);
   check_group_shader(VK_SHADER_GROUP_SHADER_MAX_ENUM_KHR,
                      "MAX_ENUM without isec", &without_isec, 0);
}

/* 栈容量的一例：阶段栈大小、深度、栈顶预留补的差额与两种结果（不带与带动态栈大小），
 * 栈顶预留取命中属性区的 32 字节。want_pad 是这一例该补的差额：某一层在公式里记的
 * 帧不小于预留时不补（0），否则补差额（见 panvk_rt_stack_capacity）。 */
struct capacity_case {
   uint32_t raygen;
   uint32_t closest_hit;
   uint32_t miss;
   uint32_t intersection;
   uint32_t any_hit;
   uint32_t callable;
   uint32_t depth;
   uint32_t want_pad;
   uint32_t want_static;
   uint32_t want_dynamic;
};

#define TEST_TOP_RESERVE 32u

static const struct capacity_case capacity_cases[] = {
   /* vkray 的完整管线：缺省栈大小 320，每层的帧都不小于预留，不补 */
   {64, 128, 0, 0, 0, 0, 2, 0, 320, 320},
   /* 有可调用阶段：缺省 240；动态时可调用一项 31 × 32 = 992 替换 2 × 32 */
   {48, 64, 16, 8, 8, 32, 2, 0, 240, 1168},
   /* 深度 31：缺省 720；动态时可调用一项 31 × 96。每层 16 字节，补 32 - 16 */
   {32, 16, 16, 0, 0, 96, 31, 16, 736, 3520},
   /* 没有阶段：只有栈顶预留 */
   {0, 0, 0, 0, 0, 0, 1, 32, 32, 32},
   /* 深度 0：没有可调用的层，照旧整块补预留 */
   {64, 128, 0, 0, 0, 0, 0, 32, 96, 96},
   /* 命中属性只在相交与任意命中一侧、没有最近命中与未命中：第 2 层起记 0 字节，补满 */
   {0, 0, 0, 32, 0, 0, 2, 32, 64, 64},
   /* 组里只有空未命中着色器（每层 0 字节）：第 1 层记 intersect + any_hit，其余层记 0 */
   {64, 0, 0, 0, 0, 0, 3, 32, 96, 96},
   /* 只有未命中、每层 16 字节：补 32 - 16 */
   {64, 0, 16, 0, 0, 0, 2, 16, 112, 112},
   /* 深度 1 且第 1 层的帧不小于预留：不补 */
   {0, 64, 0, 0, 0, 0, 1, 0, 64, 64},
   /* 深递归的每层 112 字节（开发板上的那一档）：深度 15 记 64 + 112 + 14 × 112，不补 */
   {64, 112, 0, 0, 0, 0, 15, 0, 1744, 1744},
   /* 深度 2^32 - 1：公式饱和，补差额之后仍是 UINT32_MAX */
   {32, 16, 16, 0, 0, 96, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX},
};

static void
test_stack_capacity(void)
{
   for (unsigned i = 0; i < sizeof(capacity_cases) / sizeof(capacity_cases[0]);
        i++) {
      const struct capacity_case *c = &capacity_cases[i];

      for (unsigned dynamic = 0; dynamic < 2; dynamic++) {
         const uint32_t got = panvk_rt_stack_capacity(
            c->raygen, c->closest_hit, c->miss, c->intersection, c->any_hit,
            c->callable, c->depth, dynamic != 0, TEST_TOP_RESERVE);
         const uint32_t want = dynamic ? c->want_dynamic : c->want_static;

         CHECK(got == want,
               "capacity case %u %s: %" PRIu32 ", want %" PRIu32, i,
               dynamic ? "dynamic" : "static", got, want);
      }

      /* 不带动态栈大小时，栈容量就是缺省栈大小加补的差额（最多补满预留）：缺省值
       * 一定放得下 */
      const uint32_t def = panvk_rt_default_stack_size(
         c->raygen, c->closest_hit, c->miss, c->intersection, c->any_hit,
         c->callable, c->depth);

      /* 饱和的一例没有差额可比：公式已经到 UINT32_MAX */
      if (c->want_static == UINT32_MAX)
         continue;

      CHECK(c->want_pad <= TEST_TOP_RESERVE,
            "capacity case %u: pad %" PRIu32 " is more than the reserve %u",
            i, c->want_pad, TEST_TOP_RESERVE);
      CHECK(c->want_static == def + c->want_pad,
            "capacity case %u: default stack size %" PRIu32
            " plus the pad %" PRIu32 " is not the static capacity %" PRIu32,
            i, def, c->want_pad, c->want_static);
   }

   /* 栈容量上限保留 TLS 上限的 1/8 这一保守值：光追暂存区已按 4 字节字自然降下
    * （不再按 vec4 放大 4 倍），但仍要给着色器自身的变量、寄存器溢出槽与 16 字节
    * packed TLS 行对齐留地方；这里不改动已接受的管线范围 */
   CHECK((uint64_t)PANVK_RT_MAX_STACK_CAPACITY * 8u == PANVK_RT_MAX_TLS_SIZE,
         "stack capacity limit %u is not 1/8 of the TLS limit %u",
         PANVK_RT_MAX_STACK_CAPACITY, PANVK_RT_MAX_TLS_SIZE);
}

int
main(void)
{
   test_default_stack_size();
   test_group_stack_size();
   test_stack_capacity();

   if (failures) {
      printf("panvk_rt_stack_test: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_rt_stack_test: PASS (0 checks failed)\n");
   return 0;
}
