/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 采样位置表的换算单测。
 *
 * 帧缓冲描述符指向的采样位置表按 VkSampleLocationsInfoEXT 的坐标生成，格式与
 * src/panfrost/lib/pan_samples.c 的固定表相同（每点 x、y 各一个 16 位 8:8 定点，
 * 单位 1/256 像素；下标 32 是原点；整表 256 字节）。换算函数在
 * panvk_sample_locations.h，驱动与这里共用。核对六件事：
 *   1. 换算的边界与舍入：坐标 0、0.5、接近 1（15/16、255/256、0.9999）、正好 1、
 *      负数、NaN 与无穷大都有确定的编码。
 *   2. 整表生成：VK_SAMPLE_COUNT_FLAG_BITS 中 PanVK 支持的每一个（1、4、8、16，
 *      panvk_get_sample_counts 在 v10 报的就是这四个）各生成一遍：逐点换算、
 *      空槽清零、原点项 (128, 128)、整表 256 字节。
 *   3. 真实输入：vkgeom -raster 的采样位置表（两列棋盘式，x 取 4/16 与 12/16，
 *      y 取 1/16、3/16、…、15/16）整表核对 16 个点
 *      （电脑上 NVIDIA 与 Intel 已运行通过，由开发板判定）；以及
 *      Vulkan 标准采样位置表的 1 倍与 8 倍两张（头文件
 *      vk_standard_sample_locations.c 的取值，全是 1/16 的整数倍，编码必须精确）。
 *   4. 与固定表逐字对表：pan_upload_sample_positions 上传的固定表，每种模式的
 *      每一项解码再编码必须回到原值（换算与固定表的格式一一对应）；每种模式的
 *      原点项都是 (128, 128)；固定表不使用 256 这个编码（坐标达不到 1）。
 *   5. 开关的组合：架构取 6、7、10、12、13，RK_VK_GS 与 RK_VK_SAMPLE_LOCATIONS
 *      各取开与关，共 20 组，只有"v10 且两个都开"报。另核对不设环境变量时
 *      panvk_has_sample_locations 在 v10 上返回 false。
 *   6. 表的常量：下标 32 是原点、槽位 32 个、对齐 256、整表 256 字节。
 *   7. 图像实际使用的采样数（panvk_sample_count.h）：设备不报的采样数取到设备报
 *      的最近一个更大的采样数。真实输入是一致性测试
 *      binding_model.unused_invalid_descriptor.write.invalid.combined_image_sampler
 *      创建的图像：VK_SAMPLE_COUNT_2_BIT、VK_FORMAT_R32G32B32A32_SFLOAT，开发板
 *      实测在 v10 上以 pan_desc.h 的 "Unsupported sample count" 断言终止。取到的
 *      采样数交给 pan_sample_pattern，必须落在 v10 的固定采样模式上。
 */
// 文档：VK-RAST-SLOC

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "genxml/gen_macros.h"

#include "panfrost/lib/pan_desc.h"
#include "panfrost/lib/pan_samples.h"

#include "panvk_sample_count.h"
#include "panvk_sample_locations.h"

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

/* 一张表的存储：按 4 字节的项对齐，避免从 uint8_t 数组里按 16 位读。 */
struct sloc_table {
   struct panvk_sample_location entries[64];
};

/* 用例 1：换算的边界与舍入。 */
static void
test_encode(void)
{
   /* 精确值：0 与 1/256 的整数倍一一对应。 */
   CHECK(panvk_sample_location_encode(0.0f) == 0, "0.0 encodes to 0");
   CHECK(panvk_sample_location_encode(0.5f) == 128, "0.5 encodes to 128");
   CHECK(panvk_sample_location_encode(1.0f / 256.0f) == 1,
         "1/256 encodes to 1");
   CHECK(panvk_sample_location_encode(0.25f) == 64, "0.25 encodes to 64");
   CHECK(panvk_sample_location_encode(0.9375f) == 240,
         "0.9375 (15/16) encodes to 240");

   /* 接近 1 的边界：报出的坐标范围上限 255/256。 */
   CHECK(panvk_sample_location_encode(255.0f / 256.0f) == 255,
         "255/256 encodes to 255");
   CHECK(panvk_sample_location_encode(254.0f / 256.0f) == 254,
         "254/256 encodes to 254");
   CHECK(panvk_sample_location_encode(0.99f) == 253, "0.99 encodes to 253");
   CHECK(panvk_sample_location_encode(0.9999f) == 255,
         "0.9999 rounds up to 255");

   /* 范围外的取值夹住：负数与 NaN 取 0，达到 1 取 255，无穷大不越界。 */
   CHECK(panvk_sample_location_encode(-0.25f) == 0, "negative clamps to 0");
   CHECK(panvk_sample_location_encode(-INFINITY) == 0,
         "negative infinity clamps to 0");
   CHECK(panvk_sample_location_encode(NAN) == 0, "NaN clamps to 0");
   CHECK(panvk_sample_location_encode(1.0f) == 255, "1.0 clamps to 255");
   CHECK(panvk_sample_location_encode(2.0f) == 255, "2.0 clamps to 255");
   CHECK(panvk_sample_location_encode(INFINITY) == 255,
         "infinity clamps to 255");

   /* 舍入按加 0.5 截断：最近的 1/256。 */
   CHECK(panvk_sample_location_encode(0.49f) == 125, "0.49 rounds to 125");
   CHECK(panvk_sample_location_encode(0.51f) == 131, "0.51 rounds to 131");

   /* 解码镜像片元着色器的读法（16 位有符号转浮点乘 1/256）。 */
   CHECK(panvk_sample_location_decode(128) == 0.5f, "128 decodes to 0.5");
   CHECK(panvk_sample_location_decode(240) == 0.9375f,
         "240 decodes to 0.9375");
   CHECK(panvk_sample_location_decode(0) == 0.0f, "0 decodes to 0.0");
}

/* 用例 2 与 3 的表：vkgeom -raster 用的两列棋盘式表（真实输入）。 */
static const VkSampleLocationEXT vkgeom_locations[16] = {
   {4.0f / 16.0f, 1.0f / 16.0f},   {12.0f / 16.0f, 1.0f / 16.0f},
   {4.0f / 16.0f, 3.0f / 16.0f},   {12.0f / 16.0f, 3.0f / 16.0f},
   {4.0f / 16.0f, 5.0f / 16.0f},   {12.0f / 16.0f, 5.0f / 16.0f},
   {4.0f / 16.0f, 7.0f / 16.0f},   {12.0f / 16.0f, 7.0f / 16.0f},
   {4.0f / 16.0f, 9.0f / 16.0f},   {12.0f / 16.0f, 9.0f / 16.0f},
   {4.0f / 16.0f, 11.0f / 16.0f},  {12.0f / 16.0f, 11.0f / 16.0f},
   {4.0f / 16.0f, 13.0f / 16.0f},  {12.0f / 16.0f, 13.0f / 16.0f},
   {4.0f / 16.0f, 15.0f / 16.0f},  {12.0f / 16.0f, 15.0f / 16.0f},
};

/* 用例 3 的另一组真实输入：Vulkan 标准采样位置 1 倍与 8 倍
 * [SDK: vk_standard_sample_locations.c] 的同一份取值表。 */
static const VkSampleLocationEXT standard_locations_1x[1] = {
   {0.5f, 0.5f},
};

static const VkSampleLocationEXT standard_locations_8x[8] = {
   {0.5625f, 0.3125f}, {0.4375f, 0.6875f}, {0.8125f, 0.5625f},
   {0.3125f, 0.1875f}, {0.1875f, 0.8125f}, {0.0625f, 0.4375f},
   {0.6875f, 0.9375f}, {0.9375f, 0.0625f},
};

static void
check_table(const struct sloc_table *table,
            const VkSampleLocationEXT *locations, uint32_t count,
            const char *what)
{
   const struct panvk_sample_location *entries = table->entries;

   CHECK(sizeof(struct panvk_sample_location) == PANVK_SAMPLE_LOCATION_ENTRY_SIZE,
         "%s: entry size is %u bytes", what, PANVK_SAMPLE_LOCATION_ENTRY_SIZE);
   CHECK(sizeof(*table) == PANVK_SAMPLE_LOCATION_TABLE_SIZE,
         "%s: table is %zu bytes", what, sizeof(*table));

   for (uint32_t i = 0; i < count; i++) {
      const uint16_t x = panvk_sample_location_encode(locations[i].x);
      const uint16_t y = panvk_sample_location_encode(locations[i].y);

      CHECK(entries[i].x == x && entries[i].y == y,
            "%s: point %u is (%u, %u), expected (%u, %u)", what, i,
            entries[i].x, entries[i].y, x, y);
      CHECK(panvk_sample_location_decode(entries[i].x) >= 0.0f &&
               panvk_sample_location_decode(entries[i].x) < 1.0f,
            "%s: point %u x stays inside the pixel", what, i);
      CHECK(panvk_sample_location_decode(entries[i].y) >= 0.0f &&
               panvk_sample_location_decode(entries[i].y) < 1.0f,
            "%s: point %u y stays inside the pixel", what, i);
   }

   /* 没用到的槽位与填充项清零。 */
   for (uint32_t i = count; i < 64u; i++) {
      if (i == PANVK_SAMPLE_LOCATION_ORIGIN_INDEX)
         continue;
      CHECK(entries[i].x == 0 && entries[i].y == 0,
            "%s: slot %u is zeroed", what, i);
   }

   /* 原点项：下标 32，(128, 128) 即 (0.5, 0.5)。 */
   CHECK(entries[PANVK_SAMPLE_LOCATION_ORIGIN_INDEX].x ==
             PANVK_SAMPLE_LOCATION_ORIGIN_RAW &&
          entries[PANVK_SAMPLE_LOCATION_ORIGIN_INDEX].y ==
             PANVK_SAMPLE_LOCATION_ORIGIN_RAW,
         "%s: origin entry is (%u, %u)", what, PANVK_SAMPLE_LOCATION_ORIGIN_RAW,
         PANVK_SAMPLE_LOCATION_ORIGIN_RAW);
}

/* 用例 2：PanVK 支持的每个采样数各生成一遍。 */
static void
test_fill_each_count(void)
{
   static const VkSampleCountFlagBits counts[] = {
      VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_4_BIT,
      VK_SAMPLE_COUNT_8_BIT, VK_SAMPLE_COUNT_16_BIT,
   };

   for (size_t c = 0; c < ARRAY_SIZE(counts); c++) {
      struct sloc_table table;
      const uint32_t n = counts[c];

      /* 先填非 0 值：整表清零由生成函数自己做，不靠调用方。 */
      memset(&table, 0xAA, sizeof(table));
      panvk_sample_locations_fill(&table, vkgeom_locations, n);

      char what[64];
      snprintf(what, sizeof(what), "sample count %u", (unsigned)n);
      check_table(&table, vkgeom_locations, n, what);
   }
}

/* 用例 3：真实输入的两张表整表核对。 */
static void
test_real_inputs(void)
{
   struct sloc_table table;

   panvk_sample_locations_fill(&table, vkgeom_locations, 16);
   check_table(&table, vkgeom_locations, 16, "vkgeom 16-point table");

   panvk_sample_locations_fill(&table, standard_locations_8x, 8);
   check_table(&table, standard_locations_8x, 8, "Vulkan standard 8x table");

   panvk_sample_locations_fill(&table, standard_locations_1x, 1);
   check_table(&table, standard_locations_1x, 1, "Vulkan standard 1x table");
}

/* 用例 3 的边界表：坐标 0 与接近 1 的两个端点各一点。 */
static void
test_coordinate_edges(void)
{
   static const VkSampleLocationEXT edge_locations[4] = {
      {0.0f, 0.0f},
      {255.0f / 256.0f, 255.0f / 256.0f},
      {0.0f, 255.0f / 256.0f},
      {255.0f / 256.0f, 0.0f},
   };
   struct sloc_table table;

   panvk_sample_locations_fill(&table, edge_locations, 4);
   check_table(&table, edge_locations, 4, "coordinate edges");

   CHECK(table.entries[0].x == 0 && table.entries[0].y == 0,
         "the (0, 0) point encodes to (0, 0)");
   CHECK(table.entries[1].x == 255 && table.entries[1].y == 255,
         "the (255/256, 255/256) point encodes to (255, 255)");
}

/* 用例 3 的截断：count 超过 32 个槽时只写前 32 个，不越界。 */
static void
test_count_clamp(void)
{
   VkSampleLocationEXT many[40];
   struct sloc_table table;

   for (uint32_t i = 0; i < (uint32_t)ARRAY_SIZE(many); i++) {
      many[i].x = (float)(i % 16u) / 16.0f;
      many[i].y = (float)(i / 16u) / 16.0f;
   }

   panvk_sample_locations_fill(&table, many, (uint32_t)ARRAY_SIZE(many));

   for (uint32_t i = 0; i < PANVK_SAMPLE_LOCATION_TABLE_ENTRIES; i++) {
      CHECK(table.entries[i].x == panvk_sample_location_encode(many[i].x) &&
               table.entries[i].y == panvk_sample_location_encode(many[i].y),
            "slot %u keeps the first 32 points", i);
   }

   CHECK(table.entries[PANVK_SAMPLE_LOCATION_ORIGIN_INDEX].x ==
             PANVK_SAMPLE_LOCATION_ORIGIN_RAW,
         "the origin entry survives a count above 32");
}

/* 用例 4：与固定表逐字对表。 */
static void
test_roundtrip_fixed_lut(void)
{
   struct sloc_table lut[6];
   const size_t size = pan_sample_positions_buffer_size();

   CHECK(size == sizeof(lut), "fixed LUT is %zu bytes (6 patterns x 256)",
         size);

   pan_upload_sample_positions(lut);

   for (unsigned pattern = 0; pattern < 6; pattern++) {
      const struct panvk_sample_location *entries = lut[pattern].entries;

      for (unsigned i = 0; i < 64u; i++) {
         /* 固定表的坐标都在 1 以内，编码不会用到 255 这个夹住值。 */
         CHECK(entries[i].x <= 255 && entries[i].y <= 255,
               "pattern %u slot %u raw values are below 256 (%u, %u)",
               pattern, i, entries[i].x, entries[i].y);

         /* 解码再编码回到原值：换算与固定表的格式一一对应。 */
         CHECK(panvk_sample_location_encode(
                   panvk_sample_location_decode(entries[i].x)) == entries[i].x &&
                panvk_sample_location_encode(
                   panvk_sample_location_decode(entries[i].y)) == entries[i].y,
               "pattern %u slot %u round-trips (%u, %u)", pattern, i,
               entries[i].x, entries[i].y);
      }

      CHECK(entries[PANVK_SAMPLE_LOCATION_ORIGIN_INDEX].x ==
               PANVK_SAMPLE_LOCATION_ORIGIN_RAW &&
            entries[PANVK_SAMPLE_LOCATION_ORIGIN_INDEX].y ==
               PANVK_SAMPLE_LOCATION_ORIGIN_RAW,
            "pattern %u origin entry is (%u, %u)", pattern,
            PANVK_SAMPLE_LOCATION_ORIGIN_RAW,
            PANVK_SAMPLE_LOCATION_ORIGIN_RAW);
   }
}

/* 用例 5：开关的组合。只有 v10 且两个开关都打开才报。 */
static void
test_switch_combinations(void)
{
   static const unsigned archs[] = {6, 7, 10, 12, 13};

   for (size_t a = 0; a < ARRAY_SIZE(archs); a++) {
      for (unsigned gs = 0; gs < 2; gs++) {
         for (unsigned sloc = 0; sloc < 2; sloc++) {
            const bool expected = archs[a] == 10 && gs && sloc;
            const bool got =
               panvk_sample_locations_enabled(archs[a], gs != 0, sloc != 0);

            CHECK(got == expected, "v%u gs=%u sloc=%u is %s", archs[a], gs, sloc,
                  expected ? "on" : "off");
         }
      }
   }
}

/* 用例 5 的另一半：不设环境变量时进程内一律不报。main 先清掉
 * RK_VK_SAMPLE_LOCATIONS，所以 v10 也是 false。 */
static void
test_env_unset(void)
{
   static const unsigned archs[] = {6, 7, 10, 12, 13};

   for (size_t i = 0; i < ARRAY_SIZE(archs); i++)
      CHECK(!panvk_has_sample_locations(archs[i]),
            "sample locations are off on v%u without the environment variable",
            archs[i]);
}

/* 用例 6：表的常量。 */
static void
test_table_constants(void)
{
   CHECK(PANVK_SAMPLE_LOCATION_ORIGIN_INDEX == 32, "the origin is at index 32");
   CHECK(PANVK_SAMPLE_LOCATION_TABLE_ENTRIES == 32,
         "the table has 32 sample slots");
   CHECK(PANVK_SAMPLE_LOCATION_TABLE_ALIGN == 256,
         "the table is 256-byte aligned like the fixed LUT entries");
   CHECK(PANVK_SAMPLE_LOCATION_TABLE_SIZE == 64 * 4,
         "the table is 64 entries of 4 bytes");
   CHECK(PANVK_SAMPLE_LOCATION_ORIGIN_RAW == 128,
         "the origin is (0.5, 0.5) in 8:8 fixed point");
}

/* 用例 7：图像实际使用的采样数。
 *
 * 设备报的采样数集合按 panvk_get_sample_counts 在 v10 上的三种结果各核一遍：
 * 1 与 4 总有，8 与 16 看格式在 tile 缓冲里放不放得下。 */
static void
test_storage_samples(void)
{
   static const VkSampleCountFlags v10_sets[] = {
      VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT,
      VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT | VK_SAMPLE_COUNT_8_BIT,
      VK_SAMPLE_COUNT_1_BIT | VK_SAMPLE_COUNT_4_BIT | VK_SAMPLE_COUNT_8_BIT |
         VK_SAMPLE_COUNT_16_BIT,
   };
   static const VkSampleCountFlagBits all_counts[] = {
      VK_SAMPLE_COUNT_1_BIT,  VK_SAMPLE_COUNT_2_BIT,  VK_SAMPLE_COUNT_4_BIT,
      VK_SAMPLE_COUNT_8_BIT,  VK_SAMPLE_COUNT_16_BIT, VK_SAMPLE_COUNT_32_BIT,
      VK_SAMPLE_COUNT_64_BIT,
   };

   for (size_t s = 0; s < ARRAY_SIZE(v10_sets); s++) {
      const VkSampleCountFlags set = v10_sets[s];

      /* 开发板实测的输入：2 倍。取到 4 倍，4 倍在 v10 上是旋转网格模式；
       * 2 倍原样交给 pan_sample_pattern 时带断言的构建在这里终止。 */
      const VkSampleCountFlagBits two =
         panvk_image_storage_samples(VK_SAMPLE_COUNT_2_BIT, set);

      CHECK(two == VK_SAMPLE_COUNT_4_BIT,
            "2 samples become 4 on set 0x%x, got %u", (unsigned)set,
            (unsigned)two);
      if (two & set) {
         CHECK(pan_sample_pattern(two) == MALI_SAMPLE_PATTERN_ROTATED_4X_GRID,
               "the sample count used for a 2-sample image has the rotated "
               "4x pattern on set 0x%x", (unsigned)set);
      }

      for (size_t c = 0; c < ARRAY_SIZE(all_counts); c++) {
         const VkSampleCountFlagBits req = all_counts[c];
         const VkSampleCountFlagBits got =
            panvk_image_storage_samples(req, set);

         /* 集合里比 req 大的最小一个；没有时是 0 */
         uint32_t next = 0;
         for (uint32_t b = (uint32_t)req << 1; b <= VK_SAMPLE_COUNT_64_BIT;
              b <<= 1) {
            if (b & set) {
               next = b;
               break;
            }
         }

         if (req & set) {
            CHECK(got == req, "%u samples stay on set 0x%x, got %u",
                  (unsigned)req, (unsigned)set, (unsigned)got);
         } else if (next != 0) {
            CHECK((uint32_t)got == next,
                  "%u samples become %u on set 0x%x, got %u", (unsigned)req,
                  (unsigned)next, (unsigned)set, (unsigned)got);
         } else {
            CHECK(got == req,
                  "%u samples stay when set 0x%x has nothing larger, got %u",
                  (unsigned)req, (unsigned)set, (unsigned)got);
         }

         /* 取到的采样数只要设备报，就有固定的采样模式：这一句在带断言的构建
          * 里对没有模式的采样数终止进程。 */
         if (got & set)
            (void)pan_sample_pattern(got);
      }
   }

   /* 集合为空（调用方没有可用的信息）时不改请求。 */
   CHECK(panvk_image_storage_samples(VK_SAMPLE_COUNT_2_BIT, 0) ==
            VK_SAMPLE_COUNT_2_BIT,
         "an empty set leaves the request unchanged");
}

int
main(void)
{
   /* 单测不依赖外部环境：meson test 继承 shell 的环境，外部若设了
    * RK_VK_SAMPLE_LOCATIONS=1，test_env_unset 必然失败。先清掉再运行。 */
#ifdef _WIN32
   _putenv_s("RK_VK_SAMPLE_LOCATIONS", "");
#else
   unsetenv("RK_VK_SAMPLE_LOCATIONS");
#endif

   test_encode();
   fflush(stdout);
   test_fill_each_count();
   fflush(stdout);
   test_real_inputs();
   fflush(stdout);
   test_coordinate_edges();
   fflush(stdout);
   test_count_clamp();
   fflush(stdout);
   test_roundtrip_fixed_lut();
   fflush(stdout);
   test_switch_combinations();
   fflush(stdout);
   test_env_unset();
   fflush(stdout);
   test_table_constants();
   fflush(stdout);
   test_storage_samples();
   fflush(stdout);

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);
   return failures ? 1 : 0;
}
