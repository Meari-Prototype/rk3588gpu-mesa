/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 光追派发的组数与启动下标（panvk_rt_launch.h）的主机单测。
 *
 * 用例按 DispatchRays 的组数与启动下标规则核对，不另行设想：十一例核对三个组数，
 * 七例核对三个启动下标。另加两例核对上限：2^30 + 1 个调用者返回假，2^32 个调用者
 * （三维之积在 32 位里回绕成 0）同样返回假。每个通过的例子再核一次"组数乘工作组
 * 大小覆盖全部调用者"。
 *
 * 间接派发用的换算着色器有一份 C 参照（panvk_rt_launch_groups_shader）：同十一例
 * 与前面两例逐个比较，允许时三个组数必须与 panvk_rt_launch_groups 相同，拒绝时参照
 * 写 0。
 *
 * 以上都在排布关闭（swizzle 为假）时核对，与起点的用例相同。排布打开时另核三组：
 *   - 组数与小块排布的启动下标：逐例核组数、启动下标
 *     与越界判定，换算着色器的 C 参照对同一组输入给出相同组数；
 *   - 一一对应：几种小尺寸逐个枚举全部组与组内号，没越界的调用者恰好覆盖
 *     [0, w) × [0, h) × [0, d) 的每个格子一次；
 *   - 排布关闭时三个函数不看 w、h，与起点相同（关闭与打开在 w 或 h 小于 4 时一致）。
 *
 * 只测纯计算，不建设备、不读文件。
 */
// 文档：D12-ADV-RT

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "panvk_rt_launch.h"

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

struct groups_case {
   const char *name;
   uint32_t w, h, d;
   bool want_ok;
   uint32_t gx, gy, gz;
};

static const struct groups_case groups_cases[] = {
   {"16x16x1", 16, 16, 1, true, 16, 1, 1},
   {"13x7x1", 13, 7, 1, true, 6, 1, 1},
   {"1x1x1", 1, 1, 1, true, 1, 1, 1},
   {"17x3x2", 17, 3, 2, true, 7, 1, 1},
   {"0x16x1", 0, 16, 1, true, 0, 0, 0},
   {"16x0x1", 16, 0, 1, true, 0, 0, 0},
   {"65535x1x1", 65535, 1, 1, true, 4096, 1, 1},
   {"1048561x1x1", 1048561, 1, 1, true, 65535, 2, 1},
   {"1x1048576x1", 1, 1048576, 1, true, 65535, 2, 1},
   {"1073741824x1x1", 1073741824, 1, 1, true, 65535, 1025, 1},
   {"1024x1024x1024", 1024, 1024, 1024, true, 65535, 1025, 1},
   /* CTS launchidext/launchsizeext 三组大尺寸与 vkd3d huge_dispatch 二维 2^30 */
   {"317x3331x1", 317, 3331, 1, true, 65535, 2, 1},
   {"128x128x128", 128, 128, 128, true, 65535, 3, 1},
   {"2048x4096x1", 2048, 4096, 1, true, 65535, 9, 1},
   {"32768x32768x1", 32768, 32768, 1, true, 65535, 1025, 1},

   /* 上限 2^30 个调用者；超出 1 个就拒绝 */
   {"2^30+1x1x1", 1073741825, 1, 1, false, 0, 0, 0},
   /* 三维之积 2^32：在 32 位里算回绕成 0，按 64 位算才判得出超限 */
   {"65536x65536x1", 65536, 65536, 1, false, 0, 0, 0},
   /* 三维之积超 64 位：回绕 mod 2^64 后落进 [0, 2^30]，不判溢出就会漏判 */
   {"0x7fff0001x0x80010001x4 (2^64+4)", 0x7fff0001u, 0x80010001u, 4u, false, 0,
    0, 0},
   {"0x80000000x0x80000000x4 (2^64)", 0x80000000u, 0x80000000u, 4u, false, 0, 0,
    0},
   /* 前两维之积超 2^30 但第三维为 0：总调用数为 0，仍返回真并写 0x0x0 */
   {"0xffffffffx0xffffffffx0", 0xffffffffu, 0xffffffffu, 0u, true, 0, 0, 0},
};

static void
test_groups(void)
{
   for (unsigned i = 0; i < sizeof(groups_cases) / sizeof(groups_cases[0]); i++) {
      const struct groups_case *c = &groups_cases[i];
      const uint64_t total = (uint64_t)c->w * c->h * c->d;
      uint32_t gx = 0xdeadbeefu, gy = 0xdeadbeefu, gz = 0xdeadbeefu;

      const bool got = panvk_rt_launch_groups(c->w, c->h, c->d, false, &gx, &gy,
                                               &gz);

      CHECK(got == c->want_ok, "%s: returned %s, want %s", c->name,
            got ? "true" : "false", c->want_ok ? "true" : "false");

      if (!got) {
         /* 拒绝时不写三个输出：调用方不派发，读到旧值也无妨，这里核一下约定 */
         CHECK(gx == 0xdeadbeefu && gy == 0xdeadbeefu && gz == 0xdeadbeefu,
               "%s: outputs written on rejection (%" PRIu32 ", %" PRIu32
               ", %" PRIu32 ")",
               c->name, gx, gy, gz);
         continue;
      }

      CHECK(gx == c->gx && gy == c->gy && gz == c->gz,
            "%s: groups %" PRIu32 "x%" PRIu32 "x%" PRIu32 ", want %" PRIu32
            "x%" PRIu32 "x%" PRIu32,
            c->name, gx, gy, gz, c->gx, c->gy, c->gz);

      if (total == 0)
         continue;

      CHECK(gx <= PANVK_RT_LAUNCH_MAX_GROUPS_X, "%s: groups_x %" PRIu32
            " over the per-dimension limit %u",
            c->name, gx, PANVK_RT_LAUNCH_MAX_GROUPS_X);

      /* 组数覆盖全部调用者：着色器按线性下标算，落在这个范围以外的都是越界调用者 */
      CHECK((uint64_t)gx * gy * gz * PANVK_RT_LAUNCH_WORKGROUP_SIZE >= total,
            "%s: %" PRIu32 "x%" PRIu32 "x%" PRIu32 " groups x %u cover less than "
            "%" PRIu64 " invocations",
            c->name, gx, gy, gz, PANVK_RT_LAUNCH_WORKGROUP_SIZE, total);
   }
}

struct id_case {
   const char *name;
   uint32_t w, h;
   uint32_t idx;
   uint32_t x, y, z;
};

static const struct id_case id_cases[] = {
   {"16x16x1 idx 0", 16, 16, 0, 0, 0, 0},
   {"16x16x1 idx 17", 16, 16, 17, 1, 1, 0},
   {"16x16x1 idx 255", 16, 16, 255, 15, 15, 0},
   {"13x7x1 idx 90", 13, 7, 90, 12, 6, 0},
   {"17x3x2 idx 101", 17, 3, 101, 16, 2, 1},
   {"17x3x2 idx 51", 17, 3, 51, 0, 0, 1},
   {"1x1048576x1 idx 1048575", 1, 1048576, 1048575, 0, 1048575, 0},
};

static void
test_launch_id(void)
{
   for (unsigned i = 0; i < sizeof(id_cases) / sizeof(id_cases[0]); i++) {
      const struct id_case *c = &id_cases[i];
      uint32_t x = 0xdeadbeefu, y = 0xdeadbeefu, z = 0xdeadbeefu;

      panvk_rt_launch_id(c->idx, c->w, c->h, false, &x, &y, &z);

      CHECK(x == c->x && y == c->y && z == c->z,
            "%s: launch id (%" PRIu32 ", %" PRIu32 ", %" PRIu32
            "), want (%" PRIu32 ", %" PRIu32 ", %" PRIu32 ")",
            c->name, x, y, z, c->x, c->y, c->z);

      /* 折回去的下标必须落在发射尺寸以内 */
      CHECK((uint64_t)z * c->w * c->h + (uint64_t)y * c->w + x == c->idx,
            "%s: launch id does not fold back to index %" PRIu32, c->name,
            c->idx);
   }
}

/* 换算着色器的 C 参照与 panvk_rt_launch_groups 逐个例子相同：前面十一例（含三维之积
 * 为 0 的两例）与两例越限。允许时三个组数一致，拒绝时参照写 0。
 *
 * 参照与着色器的对应关系写在 panvk_rt_launch.h 的注释里：着色器只有 32 位整数，乘积
 * 用 umul_high 的高位判越限，越限按 0 处理；本函数按同一顺序写。 */
static void
test_groups_shader_reference(void)
{
   for (unsigned i = 0; i < sizeof(groups_cases) / sizeof(groups_cases[0]); i++) {
      const struct groups_case *c = &groups_cases[i];
      uint32_t ref_x = 0xdeadbeefu, ref_y = 0xdeadbeefu, ref_z = 0xdeadbeefu;
      uint32_t gx = 0xdeadbeefu, gy = 0xdeadbeefu, gz = 0xdeadbeefu;

      panvk_rt_launch_groups_shader(c->w, c->h, c->d, false, &ref_x, &ref_y,
                                    &ref_z);

      /* 越限的例子：CPU 一侧的入口返回假、不派发，着色器把三个组数写成 0 */
      if (!c->want_ok) {
         CHECK(ref_x == 0 && ref_y == 0 && ref_z == 0,
               "%s: reference wrote %" PRIu32 "x%" PRIu32 "x%" PRIu32
               " for a rejected launch, want 0x0x0",
               c->name, ref_x, ref_y, ref_z);
         continue;
      }

      const bool got =
         panvk_rt_launch_groups(c->w, c->h, c->d, false, &gx, &gy, &gz);

      CHECK(got, "%s: panvk_rt_launch_groups rejected a case the reference "
            "accepts", c->name);
      CHECK(ref_x == gx && ref_y == gy && ref_z == gz,
            "%s: reference %" PRIu32 "x%" PRIu32 "x%" PRIu32
            ", panvk_rt_launch_groups %" PRIu32 "x%" PRIu32 "x%" PRIu32,
            c->name, ref_x, ref_y, ref_z, gx, gy, gz);
   }
}

/* 排布打开时的组数（按行排布的两例与越限一例是排布打开时仍按行算
 * 或仍拒绝的情形）。换算着色器的 C 参照对同一组输入给出相同组数。 */
static const struct groups_case tiled_groups_cases[] = {
   {"13x7x1", 13, 7, 1, true, 8, 1, 1},
   {"16x16x1", 16, 16, 1, true, 16, 1, 1},
   {"1280x720x1", 1280, 720, 1, true, 57600, 1, 1},
   {"1024x1x1 (rows)", 1024, 1, 1, true, 64, 1, 1},
   {"3x1024x1 (rows)", 3, 1024, 1, true, 192, 1, 1},
   {"0x16x1", 0, 16, 1, true, 0, 0, 0},
   {"8x8x3", 8, 8, 3, true, 12, 1, 1},
   {"1280x720x2", 1280, 720, 2, true, 65535, 2, 1},
   {"1024x1024x1024", 1024, 1024, 1024, true, 65535, 1025, 1},
   {"317x3331x1", 317, 3331, 1, true, 65535, 2, 1},
   {"128x128x128", 128, 128, 128, true, 65535, 3, 1},
   {"2048x4096x1", 2048, 4096, 1, true, 65535, 9, 1},
   {"32768x32768x1", 32768, 32768, 1, true, 65535, 1025, 1},
   {"2^30+1x1x1", 1073741825, 1, 1, false, 0, 0, 0},
   {"0x7fff0001x0x80010001x4 (2^64+4)", 0x7fff0001u, 0x80010001u, 4u, false, 0,
    0, 0},
   {"0x80000000x0x80000000x4 (2^64)", 0x80000000u, 0x80000000u, 4u, false, 0, 0,
    0},
   {"0xffffffffx0xffffffffx0", 0xffffffffu, 0xffffffffu, 0u, true, 0, 0, 0},
};

static void
test_tiled_groups(void)
{
   for (unsigned i = 0;
        i < sizeof(tiled_groups_cases) / sizeof(tiled_groups_cases[0]); i++) {
      const struct groups_case *c = &tiled_groups_cases[i];
      uint32_t gx = 0xdeadbeefu, gy = 0xdeadbeefu, gz = 0xdeadbeefu;
      uint32_t ref_x = 0xdeadbeefu, ref_y = 0xdeadbeefu, ref_z = 0xdeadbeefu;

      const bool got =
         panvk_rt_launch_groups(c->w, c->h, c->d, true, &gx, &gy, &gz);
      panvk_rt_launch_groups_shader(c->w, c->h, c->d, true, &ref_x, &ref_y,
                                    &ref_z);

      CHECK(got == c->want_ok, "tiled %s: returned %s, want %s", c->name,
            got ? "true" : "false", c->want_ok ? "true" : "false");

      if (!got) {
         CHECK(ref_x == 0 && ref_y == 0 && ref_z == 0,
               "tiled %s: reference wrote %" PRIu32 "x%" PRIu32 "x%" PRIu32
               " for a rejected launch, want 0x0x0",
               c->name, ref_x, ref_y, ref_z);
         continue;
      }

      CHECK(gx == c->gx && gy == c->gy && gz == c->gz,
            "tiled %s: groups %" PRIu32 "x%" PRIu32 "x%" PRIu32 ", want %" PRIu32
            "x%" PRIu32 "x%" PRIu32,
            c->name, gx, gy, gz, c->gx, c->gy, c->gz);
      CHECK(ref_x == gx && ref_y == gy && ref_z == gz,
            "tiled %s: reference %" PRIu32 "x%" PRIu32 "x%" PRIu32
            ", panvk_rt_launch_groups %" PRIu32 "x%" PRIu32 "x%" PRIu32,
            c->name, ref_x, ref_y, ref_z, gx, gy, gz);
   }
}

/* 排布打开时的启动下标与越界：下标 = 组的线性号 × 16 + 组内号。 */
struct tiled_id_case {
   const char *name;
   uint32_t w, h, d;
   uint32_t group, lane;
   uint32_t x, y, z;
   bool out_of_bounds;
};

static const struct tiled_id_case tiled_id_cases[] = {
   {"13x7x1 group 0 lane 0", 13, 7, 1, 0, 0, 0, 0, 0, false},
   {"13x7x1 group 0 lane 1", 13, 7, 1, 0, 1, 1, 0, 0, false},
   {"13x7x1 group 0 lane 2", 13, 7, 1, 0, 2, 0, 1, 0, false},
   {"13x7x1 group 0 lane 3", 13, 7, 1, 0, 3, 1, 1, 0, false},
   {"13x7x1 group 0 lane 4", 13, 7, 1, 0, 4, 2, 0, 0, false},
   {"13x7x1 group 0 lane 15", 13, 7, 1, 0, 15, 3, 3, 0, false},
   {"13x7x1 group 3 lane 1", 13, 7, 1, 3, 1, 13, 0, 0, true},
   {"13x7x1 group 7 lane 0", 13, 7, 1, 7, 0, 12, 4, 0, false},
   {"13x7x1 group 7 lane 15", 13, 7, 1, 7, 15, 15, 7, 0, true},
   {"8x8x3 group 4 lane 0", 8, 8, 3, 4, 0, 0, 0, 1, false},
};

static void
test_tiled_launch_id(void)
{
   for (unsigned i = 0; i < sizeof(tiled_id_cases) / sizeof(tiled_id_cases[0]);
        i++) {
      const struct tiled_id_case *c = &tiled_id_cases[i];
      const uint32_t index = c->group * PANVK_RT_LAUNCH_WORKGROUP_SIZE + c->lane;
      uint32_t x = 0xdeadbeefu, y = 0xdeadbeefu, z = 0xdeadbeefu;

      panvk_rt_launch_id(index, c->w, c->h, true, &x, &y, &z);

      CHECK(x == c->x && y == c->y && z == c->z,
            "tiled %s: launch id (%" PRIu32 ", %" PRIu32 ", %" PRIu32
            "), want (%" PRIu32 ", %" PRIu32 ", %" PRIu32 ")",
            c->name, x, y, z, c->x, c->y, c->z);

      const bool oob =
         panvk_rt_launch_out_of_bounds(index, c->w, c->h, c->d, true);

      CHECK(oob == c->out_of_bounds, "tiled %s: out of bounds %s, want %s",
            c->name, oob ? "true" : "false",
            c->out_of_bounds ? "true" : "false");
   }
}

/* 一一对应：按 panvk_rt_launch_groups 给的网格逐个枚举组的线性号（组号.y × 组数.x +
 * 组号.x，与 panvk_nir_rt_linear_index 相同）与组内号，没越界的调用者算出的启动下标
 * 必须落在网格里，且每个格子恰好一次。排布打开与关闭各核一遍；w 或 h 小于 4 的
 * 尺寸在打开时按行排布，两遍的每个调用者结果相同。1280x720x2 的小块数超过 65535，
 * 网格折成两行，第二行末尾多出来的组必须全部越界。 */
struct cover_case {
   uint32_t w, h, d;
};

static const struct cover_case cover_cases[] = {
   {13, 7, 1}, {16, 16, 1}, {8, 8, 3}, {5, 4, 2}, {4, 4, 1},  {4, 9, 3},
   {17, 5, 1}, {3, 9, 2},   {9, 3, 1}, {1, 1, 1}, {1280, 720, 2},
};

static void
test_cover(void)
{
   for (unsigned i = 0; i < sizeof(cover_cases) / sizeof(cover_cases[0]); i++) {
      const struct cover_case *c = &cover_cases[i];
      const uint64_t cells = (uint64_t)c->w * c->h * c->d;

      for (unsigned pass = 0; pass < 2; pass++) {
         const bool swizzle = pass == 1;
         uint32_t gx = 0, gy = 0, gz = 0;
         unsigned char *seen = calloc((size_t)cells, 1);
         uint64_t hits = 0;
         unsigned bad = 0;

         if (seen == NULL) {
            CHECK(false, "%ux%ux%u: out of memory", c->w, c->h, c->d);
            return;
         }

         CHECK(panvk_rt_launch_groups(c->w, c->h, c->d, swizzle, &gx, &gy, &gz),
               "%ux%ux%u swizzle %d: rejected", c->w, c->h, c->d, swizzle);

         const uint64_t indices =
            (uint64_t)gx * gy * gz * PANVK_RT_LAUNCH_WORKGROUP_SIZE;

         for (uint64_t index = 0; index < indices; index++) {
            const uint32_t idx = (uint32_t)index;
            uint32_t x, y, z;

            if (panvk_rt_launch_out_of_bounds(idx, c->w, c->h, c->d, swizzle))
               continue;

            panvk_rt_launch_id(idx, c->w, c->h, swizzle, &x, &y, &z);

            if (x >= c->w || y >= c->h || z >= c->d) {
               if (bad++ == 0)
                  CHECK(false,
                        "%ux%ux%u swizzle %d: index %" PRIu32
                        " in bounds but launch id (%" PRIu32 ", %" PRIu32
                        ", %" PRIu32 ") is outside the grid",
                        c->w, c->h, c->d, swizzle, idx, x, y, z);
               continue;
            }

            const uint64_t cell =
               ((uint64_t)z * c->h + y) * c->w + x;

            if (seen[cell]++ != 0 && bad++ == 0)
               CHECK(false,
                     "%ux%ux%u swizzle %d: cell (%" PRIu32 ", %" PRIu32
                     ", %" PRIu32 ") computed twice (index %" PRIu32 ")",
                     c->w, c->h, c->d, swizzle, x, y, z, idx);
            hits++;

            /* w 或 h 小于 4 时打开与关闭是同一种排布 */
            if (swizzle && (c->w < PANVK_RT_LAUNCH_TILE ||
                            c->h < PANVK_RT_LAUNCH_TILE)) {
               uint32_t rx, ry, rz;

               panvk_rt_launch_id(idx, c->w, c->h, false, &rx, &ry, &rz);
               if ((rx != x || ry != y || rz != z) && bad++ == 0)
                  CHECK(false,
                        "%ux%ux%u: index %" PRIu32 " differs between the two "
                        "layouts below the tile size",
                        c->w, c->h, c->d, idx);
            }
         }

         CHECK(hits == cells,
               "%ux%ux%u swizzle %d: %" PRIu64 " invocations in bounds, want %"
               PRIu64,
               c->w, c->h, c->d, swizzle, hits, cells);

         free(seen);
      }
   }
}

/* 越界判定遇到 64 位回绕的三维乘积时也不能把在界内的下标误判成越界 */
static void
test_out_of_bounds_wraparound(void)
{
   CHECK(!panvk_rt_launch_out_of_bounds(4u, 0x80000000u, 0x80000000u, 4u, false),
         "oob wrap 2^64: index 4 should be in bounds");
   CHECK(!panvk_rt_launch_out_of_bounds(5u, 0x7fff0001u, 0x80010001u, 4u, false),
         "oob wrap 2^64+4: index 5 should be in bounds");
   CHECK(panvk_rt_launch_out_of_bounds(0u, 0xffffffffu, 0xffffffffu, 0u, false),
         "oob zero depth: index 0 should be out of bounds");
}

/* 深递归光追派发的拆分片数：仅在递归管线且深度 >= 8、工作组 >= 2 时按
 * min(wg, max_pieces) 拆分，非递归与浅递归保持 0（不影响 rtperf 等常规管线）。 */
static void
test_recursive_split_pieces(void)
{
   CHECK(panvk_rt_recursive_split_pieces(false, 15, 32, 64) == 0,
         "non-recursive depth 15 should not force split");
   CHECK(panvk_rt_recursive_split_pieces(true, 1, 32, 64) == 0,
         "recursive depth 1 should not force split");
   CHECK(panvk_rt_recursive_split_pieces(true, 7, 32, 64) == 0,
         "recursive depth 7 should not force split");
   CHECK(panvk_rt_recursive_split_pieces(true, 15, 1, 64) == 0,
         "single workgroup should not force split");
   CHECK(panvk_rt_recursive_split_pieces(true, 8, 32, 64) == 32,
         "recursive depth 8 wg 32 -> want 32 pieces");
   CHECK(panvk_rt_recursive_split_pieces(true, 13, 32, 64) == 32,
         "recursive depth 13 wg 32 -> want 32 pieces");
   CHECK(panvk_rt_recursive_split_pieces(true, 15, 32, 64) == 32,
         "recursive depth 15 wg 32 -> want 32 pieces");
   CHECK(panvk_rt_recursive_split_pieces(true, 15, 1000, 64) == 64,
         "recursive depth 15 wg 1000 max 64 -> want 64 pieces");
}

int
main(void)
{
   CHECK(PANVK_RT_LAUNCH_WORKGROUP_SIZE == 16,
         "workgroup size %u, want 16", PANVK_RT_LAUNCH_WORKGROUP_SIZE);
   CHECK(PANVK_RT_LAUNCH_MAX_GROUPS_X == 65535, "groups x limit %u, want 65535",
         PANVK_RT_LAUNCH_MAX_GROUPS_X);
   CHECK(PANVK_RT_MAX_DISPATCH_INVOCATIONS == 1073741824ull,
         "invocation limit %" PRIu64 ", want 2^30", PANVK_RT_MAX_DISPATCH_INVOCATIONS);

   test_groups();
   test_launch_id();
   test_groups_shader_reference();
   test_tiled_groups();
   test_tiled_launch_id();
   test_out_of_bounds_wraparound();
   test_recursive_split_pieces();
   test_cover();

   if (failures) {
      printf("panvk_rt_launch_test: %d checks failed\n", failures);
      return 1;
   }

   printf("panvk_rt_launch_test: PASS (0 checks failed)\n");
   return 0;
}
