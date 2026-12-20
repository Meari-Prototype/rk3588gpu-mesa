/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 描述符池容量与资源表条目的主机单测。
 *
 * 开发板统一描述符大小为 32 字节，组合图像采样器的最大 stride 为
 * PANVK_MAX_PLANES(3) + PANVK_MAX_DESCS_PER_SAMPLER(2)。这里不建设备，
 * 直接用这些值逐个核对 Vulkan 描述符类型、数量、dummy 槽、64 位溢出，
 * 以及未使用、NULL、空集和非空集的资源表条目。
 */
// 文档：VK-CMD-GFX

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "panvk_descriptor_calc.h"

#define BOARD_DESC_SIZE       32
#define BOARD_COMBINED_STRIDE 5
#define ARRAY_SIZE(a)         (sizeof(a) / sizeof((a)[0]))

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                          \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                        \
         failures++;                                                           \
      }                                                                        \
   } while (0)

struct type_case {
   VkDescriptorType type;
   const char *name;
   uint32_t pool_stride;
};

static const struct type_case type_cases[] = {
   {VK_DESCRIPTOR_TYPE_SAMPLER, "sampler", 1},
   {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, "combined image sampler",
    BOARD_COMBINED_STRIDE},
   {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, "sampled image", 1},
   {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, "storage image", 1},
   {VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, "uniform texel buffer", 1},
   {VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, "storage texel buffer", 1},
   {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, "uniform buffer", 1},
   {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, "storage buffer", 1},
   {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, "dynamic uniform buffer", 0},
   {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, "dynamic storage buffer", 0},
   {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, "input attachment", 1},
   {VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK, "inline uniform block", 1},
   {VK_DESCRIPTOR_TYPE_MUTABLE_EXT, "mutable", 1},
};

/* 每个类型都走 0、1、2 和跨一个开发板描述符大小的 33。内联统一块在这里
 * 核对池创建原有的 poolSizes 公式，不改用 set layout 的字节转槽数公式。 */
static void
test_pool_each_type_and_count(void)
{
   static const uint32_t counts[] = {0, 1, 2, 33};
   const uint32_t max_sets = 3;

   for (size_t t = 0; t < ARRAY_SIZE(type_cases); t++) {
      for (size_t c = 0; c < ARRAY_SIZE(counts); c++) {
         const VkDescriptorPoolSize pool_size = {
            .type = type_cases[t].type,
            .descriptorCount = counts[c],
         };
         struct panvk_descriptor_pool_capacity capacity;
         const bool ok = panvk_descriptor_pool_calc_capacity(
            max_sets, &pool_size, 1, BOARD_DESC_SIZE,
            BOARD_COMBINED_STRIDE, &capacity);
         const uint64_t pool_descs =
            (uint64_t)counts[c] * type_cases[t].pool_stride;
         const uint64_t expected_descs =
            pool_descs ? max_sets + pool_descs : 0;

         CHECK(ok, "%s count %u: capacity calculation failed",
               type_cases[t].name, counts[c]);
         CHECK(capacity.desc_count == expected_descs,
               "%s count %u: desc_count=%" PRIu64 ", expected=%" PRIu64,
               type_cases[t].name, counts[c], capacity.desc_count,
               expected_descs);
         CHECK(capacity.size == expected_descs * BOARD_DESC_SIZE,
               "%s count %u: size=%" PRIu64 ", expected=%" PRIu64,
               type_cases[t].name, counts[c], capacity.size,
               expected_descs * BOARD_DESC_SIZE);
      }
   }

   printf("pool type/count cases: %zu\n",
          ARRAY_SIZE(type_cases) * ARRAY_SIZE(counts));
}

static void
test_pool_dummy_and_mixed_sizes(void)
{
   struct panvk_descriptor_pool_capacity capacity;

   /* 保留原公式：没有非动态描述符槽时不分配 dummy 空间。 */
   CHECK(panvk_descriptor_pool_calc_capacity(
            4, NULL, 0, BOARD_DESC_SIZE, BOARD_COMBINED_STRIDE, &capacity),
         "empty poolSizes calculation failed");
   CHECK(capacity.desc_count == 0 && capacity.size == 0,
         "empty poolSizes: desc_count=%" PRIu64 ", size=%" PRIu64,
         capacity.desc_count, capacity.size);

   const VkDescriptorPoolSize dynamic_only = {
      .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC,
      .descriptorCount = 1024,
   };
   CHECK(panvk_descriptor_pool_calc_capacity(
            2, &dynamic_only, 1, BOARD_DESC_SIZE, BOARD_COMBINED_STRIDE,
            &capacity),
         "dynamic-only pool calculation failed");
   CHECK(capacity.desc_count == 0 && capacity.size == 0,
         "dynamic-only pool: desc_count=%" PRIu64 ", size=%" PRIu64,
         capacity.desc_count, capacity.size);

   const VkDescriptorPoolSize with_dummy = {
      .type = VK_DESCRIPTOR_TYPE_SAMPLER,
      .descriptorCount = 1,
   };
   CHECK(panvk_descriptor_pool_calc_capacity(
            4, &with_dummy, 1, BOARD_DESC_SIZE, BOARD_COMBINED_STRIDE,
            &capacity),
         "pool with dummy slots calculation failed");
   CHECK(capacity.desc_count == 5 && capacity.size == 160,
         "pool with dummy slots: desc_count=%" PRIu64 ", size=%" PRIu64,
         capacity.desc_count, capacity.size);

   const VkDescriptorPoolSize mixed[] = {
      {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2},
      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 3},
      {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 100},
      {VK_DESCRIPTOR_TYPE_SAMPLER, 1},
   };
   /* 2 * 5 + 3 + 1 + 两个 dummy = 16 个槽。 */
   CHECK(panvk_descriptor_pool_calc_capacity(
            2, mixed, ARRAY_SIZE(mixed), BOARD_DESC_SIZE,
            BOARD_COMBINED_STRIDE, &capacity),
         "mixed pool calculation failed");
   CHECK(capacity.desc_count == 16 && capacity.size == 512,
         "mixed pool: desc_count=%" PRIu64 ", size=%" PRIu64,
         capacity.desc_count, capacity.size);

   CHECK(panvk_descriptor_pool_calc_capacity(
            0, NULL, 0, BOARD_DESC_SIZE, BOARD_COMBINED_STRIDE, &capacity),
         "zero-capacity calculation failed");
   CHECK(capacity.desc_count == 0 && capacity.size == 0,
         "zero capacity is not empty");
}

static void
test_pool_overflow(void)
{
   /* 一个最大数量的组合类型不足以让 64 位槽数溢出，但乘上最大的 32 位
    * 描述符大小会溢出；容量必须失败，不能截断成一个小分配。 */
   const VkDescriptorPoolSize large = {
      .type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
      .descriptorCount = UINT32_MAX,
   };
   struct panvk_descriptor_pool_capacity capacity;
   const uint64_t large_desc_count =
      (uint64_t)UINT32_MAX * BOARD_COMBINED_STRIDE;
   /* 同一输入在开发板 32 字节描述符下仍可由 64 位表示，必须算出精确值，
    * 不能像 32 位累加器那样回绕。 */
   CHECK(panvk_descriptor_pool_calc_capacity(
            0, &large, 1, BOARD_DESC_SIZE, BOARD_COMBINED_STRIDE, &capacity),
         "64-bit pool capacity was rejected");
   CHECK(capacity.desc_count == large_desc_count &&
            capacity.size == large_desc_count * BOARD_DESC_SIZE,
         "64-bit pool capacity: desc_count=%" PRIu64 ", size=%" PRIu64,
         capacity.desc_count, capacity.size);

   capacity = (struct panvk_descriptor_pool_capacity){
      .desc_count = 1,
      .size = 1,
   };

   CHECK(!panvk_descriptor_pool_calc_capacity(
            0, &large, 1, UINT32_MAX, BOARD_COMBINED_STRIDE, &capacity),
         "byte-size overflow was not rejected");
   CHECK(capacity.desc_count == 0 && capacity.size == 0,
         "failed capacity calculation left partial results");

   /* 直接覆盖累加器的加法边界，避免构造数千万个 poolSizes 项。 */
   uint64_t desc_count = UINT64_MAX - 32;
   CHECK(panvk_descriptor_pool_add(&desc_count, 1, 32),
         "exact UINT64_MAX accumulation was rejected");
   CHECK(desc_count == UINT64_MAX, "exact accumulation is wrong");
   CHECK(!panvk_descriptor_pool_add(&desc_count, 1, 1),
         "descriptor-count overflow was not rejected");
   CHECK(desc_count == UINT64_MAX, "failed accumulation changed the count");

   desc_count = 7;
   CHECK(!panvk_descriptor_pool_add(&desc_count, UINT64_MAX, 2),
         "multiplication/addition overflow was not rejected");
   CHECK(desc_count == 7, "failed multiplication changed the count");
}

static void
check_zero_entry(const struct panvk_resource_table_entry *entry,
                 const char *what)
{
   CHECK(entry->address == 0 && entry->size == 0 &&
            !entry->contains_descriptors,
         "%s: address=%" PRIu64 ", size=%" PRIu64 ", contains=%d", what,
         entry->address, entry->size, entry->contains_descriptors);
}

static void
test_resource_table_entries(void)
{
   struct panvk_resource_table_entry entry;
   enum panvk_resource_table_entry_status status;

   /* 未使用的槽不需要绑定集，即使其余输入是垃圾也必须写成全零。 */
   status = panvk_resource_table_entry_calc(false, false, UINT64_MAX,
                                            UINT64_MAX, BOARD_DESC_SIZE, &entry);
   CHECK(status == PANVK_RESOURCE_TABLE_ENTRY_OK,
         "unused entry returned status %d", status);
   check_zero_entry(&entry, "unused entry");

   /* used NULL 是错误，不能伪装成合法空集。 */
   status = panvk_resource_table_entry_calc(true, false, 0, 0,
                                            BOARD_DESC_SIZE, &entry);
   CHECK(status == PANVK_RESOURCE_TABLE_ENTRY_MISSING_SET,
         "used NULL returned status %d", status);
   check_zero_entry(&entry, "used NULL");

   /* 开发板 address=0、desc_count=0 的合法空集。 */
   status = panvk_resource_table_entry_calc(true, true, 0, 0,
                                            BOARD_DESC_SIZE, &entry);
   CHECK(status == PANVK_RESOURCE_TABLE_ENTRY_OK,
         "empty set returned status %d", status);
   check_zero_entry(&entry, "empty set at address zero");

   /* 空集即使留有旧地址，也只能生成不含描述符的全零条目。 */
   status = panvk_resource_table_entry_calc(true, true, 0x40000000ull, 0,
                                            BOARD_DESC_SIZE, &entry);
   CHECK(status == PANVK_RESOURCE_TABLE_ENTRY_OK,
         "empty set with stale address returned status %d", status);
   check_zero_entry(&entry, "empty set with stale address");

   /* 非空集没有设备地址同样是失败分配留下的无效状态，不能交给 GPU。 */
   status = panvk_resource_table_entry_calc(true, true, 0, 1,
                                            BOARD_DESC_SIZE, &entry);
   CHECK(status == PANVK_RESOURCE_TABLE_ENTRY_INVALID_ADDRESS,
         "non-empty set at address zero returned status %d", status);
   check_zero_entry(&entry, "non-empty set at address zero");

   static const uint64_t desc_counts[] = {1, 2, 17};
   for (size_t i = 0; i < ARRAY_SIZE(desc_counts); i++) {
      status = panvk_resource_table_entry_calc(
         true, true, 0x40000000ull, desc_counts[i], BOARD_DESC_SIZE, &entry);
      CHECK(status == PANVK_RESOURCE_TABLE_ENTRY_OK,
            "non-empty set count=%" PRIu64 " returned status %d",
            desc_counts[i], status);
      CHECK(entry.address == 0x40000000ull &&
               entry.size == desc_counts[i] * BOARD_DESC_SIZE &&
               entry.contains_descriptors,
            "non-empty set count=%" PRIu64
            ": address=%" PRIu64 ", size=%" PRIu64 ", contains=%d",
            desc_counts[i], entry.address, entry.size,
            entry.contains_descriptors);
   }

   status = panvk_resource_table_entry_calc(true, true, 0x40000000ull,
                                            UINT64_MAX, BOARD_DESC_SIZE, &entry);
   CHECK(status == PANVK_RESOURCE_TABLE_ENTRY_INVALID_SIZE,
         "resource size overflow returned status %d", status);
   check_zero_entry(&entry, "overflowing resource entry");

   status = panvk_resource_table_entry_calc(true, true, 0x40000000ull, 1, 0,
                                            &entry);
   CHECK(status == PANVK_RESOURCE_TABLE_ENTRY_INVALID_SIZE,
         "zero descriptor size returned status %d", status);
   check_zero_entry(&entry, "zero-size descriptor entry");
}

int
main(void)
{
   test_pool_each_type_and_count();
   test_pool_dummy_and_mixed_sizes();
   test_pool_overflow();
   test_resource_table_entries();

   if (failures) {
      printf("panvk descriptor calculations: %d failure(s)\n", failures);
      return EXIT_FAILURE;
   }

   printf("panvk descriptor calculations: all tests passed "
          "(desc_size=%u, combined_stride=%u, empty_address=0)\n",
          BOARD_DESC_SIZE, BOARD_COMBINED_STRIDE);
   return EXIT_SUCCESS;
}
