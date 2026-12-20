/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 光线追踪着色器组的表项与三个纯函数（panvk_rt_groups.h）的主机单测。
 *
 * 组类型按 vulkan_core.h 的三个取值（GENERAL 0、TRIANGLES_HIT_GROUP 1、
 * PROCEDURAL_HIT_GROUP 2）与一个表外值 3 逐个输入，每种配"三个下标全给"与"全为
 * VK_SHADER_UNUSED_KHR"两例；再补两例：三角形组给了相交着色器时忽略它，程序化组
 * 没有相交着色器时不收任意命中。句柄 1 与 0x12345678 两例先把 32 字节填成 0xff，
 * 再逐字节核对前 4 字节小端、其余归零。组的换算按 stage_base 为 0 与 5 两例（5 是
 * 一份库里常见的阶段数），另补"全是未用"与"部分未用"两例，句柄逐例核对不变；再补
 * 两层嵌套一例（库 A 链进库 B、B 再链进最终管线），三层写出的 32 字节句柄逐字节
 * 相同，下标按两层起点累加。只测纯计算，不建设备。
 */
// 文档：D12-ADV-RT

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panvk_rt_groups.h"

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

struct group_case {
   const char *name;
   VkRayTracingShaderGroupTypeKHR type;
   uint32_t general;
   uint32_t closest_hit;
   uint32_t any_hit;
   uint32_t intersection;
   bool want_ok;
   uint32_t want_general;
   uint32_t want_closest_hit;
   uint32_t want_any_hit;
   uint32_t want_intersection;
};

/* 下标用 0、1、2、3 四个不同的值，哪个字段取了哪一个一眼可辨。 */
static const struct group_case group_cases[] = {
   {"GENERAL all given", VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR,
    0, 1, 2, 3, true,
    0, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR},
   {"GENERAL all unused", VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR,
    VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR,
    VK_SHADER_UNUSED_KHR, true,
    VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR,
    VK_SHADER_UNUSED_KHR},

   {"TRIANGLES all given", VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR,
    0, 1, 2, 3, true,
    VK_SHADER_UNUSED_KHR, 1, 2, VK_SHADER_UNUSED_KHR},
   {"TRIANGLES all unused", VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR,
    VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR,
    VK_SHADER_UNUSED_KHR, true,
    VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR,
    VK_SHADER_UNUSED_KHR},

   {"PROCEDURAL all given", VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR,
    0, 1, 2, 3, true,
    VK_SHADER_UNUSED_KHR, 1, 2, 3},
   {"PROCEDURAL all unused", VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR,
    VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR,
    VK_SHADER_UNUSED_KHR, true,
    VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR,
    VK_SHADER_UNUSED_KHR},

   /* 表外值 3：vulkan_core.h 的三个有效取值之外的最小值 */
   {"type 3 all given", (VkRayTracingShaderGroupTypeKHR)3,
    0, 1, 2, 3, false,
    VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR,
    VK_SHADER_UNUSED_KHR},
   {"type 3 all unused", (VkRayTracingShaderGroupTypeKHR)3,
    VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR,
    VK_SHADER_UNUSED_KHR, false,
    VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR,
    VK_SHADER_UNUSED_KHR},

   /* 三角形组给了相交着色器：忽略它，其余两项照收 */
   {"TRIANGLES intersection ignored",
    VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR,
    VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, 3, true,
    VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR,
    VK_SHADER_UNUSED_KHR},

   /* 程序化组没有相交着色器：任意命中不收 */
   {"PROCEDURAL any hit without intersection",
    VK_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP_KHR,
    VK_SHADER_UNUSED_KHR, 1, 2, VK_SHADER_UNUSED_KHR, true,
    VK_SHADER_UNUSED_KHR, 1, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR},
};

static void
test_group_from_info(void)
{
   for (unsigned i = 0; i < sizeof(group_cases) / sizeof(group_cases[0]); i++) {
      const struct group_case *c = &group_cases[i];
      struct panvk_rt_group group;

      const bool got = panvk_rt_group_from_info(
         c->type, c->general, c->closest_hit, c->any_hit, c->intersection,
         &group);

      CHECK(got == c->want_ok, "%s: returned %s, want %s", c->name,
            got ? "true" : "false", c->want_ok ? "true" : "false");
      CHECK(group.general == c->want_general, "%s: general %" PRIu32 ", want %" PRIu32,
            c->name, group.general, c->want_general);
      CHECK(group.closest_hit == c->want_closest_hit,
            "%s: closest_hit %" PRIu32 ", want %" PRIu32, c->name,
            group.closest_hit, c->want_closest_hit);
      CHECK(group.any_hit == c->want_any_hit, "%s: any_hit %" PRIu32 ", want %" PRIu32,
            c->name, group.any_hit, c->want_any_hit);
      CHECK(group.intersection == c->want_intersection,
            "%s: intersection %" PRIu32 ", want %" PRIu32, c->name,
            group.intersection, c->want_intersection);
   }
}

static void
check_handle(uint32_t handle, const uint8_t want_le[4])
{
   uint8_t bytes[PANVK_RT_GROUP_HANDLE_SIZE];

   /* 先填满非零，确认函数把后 28 字节写成 0，而不是原样保留 */
   memset(bytes, 0xff, sizeof(bytes));
   panvk_rt_write_handle(handle, bytes);

   for (unsigned i = 0; i < 4; i++)
      CHECK(bytes[i] == want_le[i],
            "handle 0x%08" PRIx32 ": byte %u is 0x%02x, want 0x%02x", handle, i,
            bytes[i], want_le[i]);

   for (unsigned i = 4; i < PANVK_RT_GROUP_HANDLE_SIZE; i++)
      CHECK(bytes[i] == 0,
            "handle 0x%08" PRIx32 ": byte %u is 0x%02x, want 0x00", handle, i,
            bytes[i]);
}

static void
test_write_handle(void)
{
   static const uint8_t one[4] = {0x01, 0x00, 0x00, 0x00};
   static const uint8_t big[4] = {0x78, 0x56, 0x34, 0x12};

   CHECK(PANVK_RT_GROUP_HANDLE_SIZE == 32,
         "handle size %u, want 32 (Vulkan requires exactly 32)",
         PANVK_RT_GROUP_HANDLE_SIZE);

   check_handle(1, one);
   check_handle(0x12345678u, big);
}

/* 换算的一例：库里的组（src）、该库的阶段在最终管线的阶段表里的起点、期望的四个
 * 下标。句柄一律核对与 src 相同。 */
struct rebase_case {
   const char *name;
   struct panvk_rt_group src;
   uint32_t stage_base;
   uint32_t want_general;
   uint32_t want_closest_hit;
   uint32_t want_any_hit;
   uint32_t want_intersection;
};

/* 下标用 0～3、句柄用库里实际分配得到的一类值（1、7）与一个高位值 */
static const struct rebase_case rebase_cases[] = {
   {"base 0 all given",
    {.handle = 1, .general = 0, .closest_hit = 1, .any_hit = 2, .intersection = 3},
    0, 0, 1, 2, 3},
   {"base 5 all given",
    {.handle = 7, .general = 0, .closest_hit = 1, .any_hit = 2, .intersection = 3},
    5, 5, 6, 7, 8},
   {"base 0 all unused",
    {.handle = 0x12345678u,
     .general = VK_SHADER_UNUSED_KHR,
     .closest_hit = VK_SHADER_UNUSED_KHR,
     .any_hit = VK_SHADER_UNUSED_KHR,
     .intersection = VK_SHADER_UNUSED_KHR},
    0, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR, VK_SHADER_UNUSED_KHR,
    VK_SHADER_UNUSED_KHR},
   {"base 5 partly unused",
    {.handle = 7, .general = 2, .closest_hit = VK_SHADER_UNUSED_KHR, .any_hit = 3,
     .intersection = VK_SHADER_UNUSED_KHR},
    5, 7, VK_SHADER_UNUSED_KHR, 8, VK_SHADER_UNUSED_KHR},
   /* 两份库、第一份有三个阶段时，第二份库的组从 3 起（程序化组：相交 3、最近命中 4，
    * 没有一般着色器与任意命中） */
   {"base 3 procedural hit group",
    {.handle = 2, .general = VK_SHADER_UNUSED_KHR, .closest_hit = 4,
     .any_hit = VK_SHADER_UNUSED_KHR, .intersection = 3},
    3, VK_SHADER_UNUSED_KHR, 7, VK_SHADER_UNUSED_KHR, 6},
};

static void
test_group_rebase(void)
{
   for (unsigned i = 0; i < sizeof(rebase_cases) / sizeof(rebase_cases[0]); i++) {
      const struct rebase_case *c = &rebase_cases[i];
      struct panvk_rt_group got;

      memset(&got, 0xff, sizeof(got));
      panvk_rt_group_rebase(&c->src, c->stage_base, &got);

      CHECK(got.handle == c->src.handle,
            "%s: handle 0x%08" PRIx32 ", want 0x%08" PRIx32 " (unchanged)", c->name,
            got.handle, c->src.handle);
      CHECK(got.general == c->want_general,
            "%s: general %" PRIu32 ", want %" PRIu32, c->name, got.general,
            c->want_general);
      CHECK(got.closest_hit == c->want_closest_hit,
            "%s: closest_hit %" PRIu32 ", want %" PRIu32, c->name,
            got.closest_hit, c->want_closest_hit);
      CHECK(got.any_hit == c->want_any_hit,
            "%s: any_hit %" PRIu32 ", want %" PRIu32, c->name, got.any_hit,
            c->want_any_hit);
      CHECK(got.intersection == c->want_intersection,
            "%s: intersection %" PRIu32 ", want %" PRIu32, c->name,
            got.intersection, c->want_intersection);
   }
}

/* 两层嵌套：库 A 链进库 B，B 再链进最终管线。pipelineLibraryGroupHandles 要求从库
 * 查到的句柄在任何引用它的管线里逐位相同，嵌套时也一样。三层按
 * GetRayTracingShaderGroupHandlesKHR 的写法各写一份 32 字节句柄，逐字节比较；下标
 * 按两层阶段起点累加。
 *
 * 布局：A 有两个阶段，组 a0 是程序化命中组（相交 0、最近命中 1、任意命中未用）；B
 * 自己有三个阶段与一个一般组 b0（一般 2），A 的阶段接在 B 的阶段之后（起点 3）；
 * 最终管线自己有一个阶段，B 的阶段接在其后（起点 1）。 */
static void
test_group_rebase_nested(void)
{
   const struct panvk_rt_group a0 = {
      .handle = 0x00c0ffeeu,
      .general = VK_SHADER_UNUSED_KHR,
      .closest_hit = 1,
      .any_hit = VK_SHADER_UNUSED_KHR,
      .intersection = 0,
   };
   const struct panvk_rt_group b0 = {
      .handle = 9,
      .general = 2,
      .closest_hit = VK_SHADER_UNUSED_KHR,
      .any_hit = VK_SHADER_UNUSED_KHR,
      .intersection = VK_SHADER_UNUSED_KHR,
   };
   const uint32_t a_in_b_base = 3;
   const uint32_t b_in_final_base = 1;
   struct panvk_rt_group b_groups[2], final_groups[2];

   memset(b_groups, 0xff, sizeof(b_groups));
   memset(final_groups, 0xff, sizeof(final_groups));

   /* 库 B：自己的组在前，A 的组接在后面 */
   b_groups[0] = b0;
   panvk_rt_group_rebase(&a0, a_in_b_base, &b_groups[1]);

   /* 最终管线：B 的两组（含从 A 来的一组）整体再换算一次 */
   for (unsigned i = 0; i < 2; i++)
      panvk_rt_group_rebase(&b_groups[i], b_in_final_base, &final_groups[i]);

   uint8_t from_a[PANVK_RT_GROUP_HANDLE_SIZE];
   uint8_t from_b[PANVK_RT_GROUP_HANDLE_SIZE];
   uint8_t from_final[PANVK_RT_GROUP_HANDLE_SIZE];

   panvk_rt_write_handle(a0.handle, from_a);
   panvk_rt_write_handle(b_groups[1].handle, from_b);
   panvk_rt_write_handle(final_groups[1].handle, from_final);

   CHECK(memcmp(from_a, from_b, PANVK_RT_GROUP_HANDLE_SIZE) == 0,
         "nested: A's group handle in B (0x%08" PRIx32 ") differs from A "
         "(0x%08" PRIx32 ")",
         b_groups[1].handle, a0.handle);
   CHECK(memcmp(from_a, from_final, PANVK_RT_GROUP_HANDLE_SIZE) == 0,
         "nested: A's group handle in the final pipeline (0x%08" PRIx32 ") "
         "differs from A (0x%08" PRIx32 ")",
         final_groups[1].handle, a0.handle);

   /* B 自己的组在最终管线里同样不变 */
   uint8_t b_own[PANVK_RT_GROUP_HANDLE_SIZE];
   uint8_t b_own_final[PANVK_RT_GROUP_HANDLE_SIZE];

   panvk_rt_write_handle(b0.handle, b_own);
   panvk_rt_write_handle(final_groups[0].handle, b_own_final);
   CHECK(memcmp(b_own, b_own_final, PANVK_RT_GROUP_HANDLE_SIZE) == 0,
         "nested: B's own group handle in the final pipeline (0x%08" PRIx32
         ") differs from B (0x%08" PRIx32 ")",
         final_groups[0].handle, b0.handle);

   /* 下标：A 的组在 B 里加 3，在最终管线里再加 1；未用项一路保持 */
   CHECK(b_groups[1].intersection == 3 && b_groups[1].closest_hit == 4 &&
            b_groups[1].general == VK_SHADER_UNUSED_KHR &&
            b_groups[1].any_hit == VK_SHADER_UNUSED_KHR,
         "nested: A's group in B is general %" PRIu32 ", closest_hit %" PRIu32
         ", any_hit %" PRIu32 ", intersection %" PRIu32
         "; want unused, 4, unused, 3",
         b_groups[1].general, b_groups[1].closest_hit, b_groups[1].any_hit,
         b_groups[1].intersection);
   CHECK(final_groups[1].intersection == 4 && final_groups[1].closest_hit == 5 &&
            final_groups[1].general == VK_SHADER_UNUSED_KHR &&
            final_groups[1].any_hit == VK_SHADER_UNUSED_KHR,
         "nested: A's group in the final pipeline is general %" PRIu32
         ", closest_hit %" PRIu32 ", any_hit %" PRIu32 ", intersection %" PRIu32
         "; want unused, 5, unused, 4",
         final_groups[1].general, final_groups[1].closest_hit,
         final_groups[1].any_hit, final_groups[1].intersection);
   CHECK(final_groups[0].general == 3 &&
            final_groups[0].closest_hit == VK_SHADER_UNUSED_KHR &&
            final_groups[0].any_hit == VK_SHADER_UNUSED_KHR &&
            final_groups[0].intersection == VK_SHADER_UNUSED_KHR,
         "nested: B's own group in the final pipeline is general %" PRIu32
         ", closest_hit %" PRIu32 ", any_hit %" PRIu32 ", intersection %" PRIu32
         "; want 3, unused, unused, unused",
         final_groups[0].general, final_groups[0].closest_hit,
         final_groups[0].any_hit, final_groups[0].intersection);
}

int
main(void)
{
   test_group_from_info();
   test_write_handle();
   test_group_rebase();
   test_group_rebase_nested();

   if (failures) {
      printf("panvk_rt_groups_test: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_rt_groups_test: PASS (0 checks failed)\n");
   return 0;
}
