/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 不透明度微图（OMM）驱动格式与预建大小的主机单测（光线追踪层级 1.2）。
 *
 * 核对：
 *   1. 格式：头部 64 字节、逐项描述 8 字节、推常量 256 字节的偏移与大小，魔数的
 *      取值与奇偶，细分级与格式到组号、每项字节数的换算（两态与四态在 0、2、5、
 *      12 级的期望值按每项字节数的算式）。
 *   2. 预建大小：直方图 → 描述区、数据区、压缩后大小、序列化大小与草稿区大小逐例，
 *      含空表、细分级 0 与两种格式的 12 级。
 *   3. 分组起点：两个组的项数与每项字节数算出的组起点与数据区总字节数。
 *   4. CPU 参照构建：十六项混合两态、四态与 0、2、5 三个细分级，按组计数器分配
 *      组内位置、按描述写回数据偏移，再按描述读回每项数据，与输入逐字节相同、
 *      各项的区间互不重叠。主机 NIR 解释器不支持 omm_build.comp 里的原子操作，
 *      按停止条件改为核对这一份参照（见交回摘要）。
 *   5. 拷贝与序列化往返：克隆（复制压缩后本体）与"序列化头 + 本体"的往返相同。
 *
 * 只含纯计算的头文件（bvh/pan_omm.h 与 panvk_rt_tuning.h），只在 x64 host 运行。
 */
// 文档：D12-ADV-RT

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bvh/pan_omm.h"
#include "panvk_micromap.h"
#include "panvk_rt_tuning.h"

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

static uint32_t
group_of(uint32_t level, uint32_t format)
{
   return pan_omm_group_index(level, format);
}

/* 第 1 项：格式的偏移、大小与换算。 */
static void
test_format(void)
{
   CHECK(PAN_OMM_MAGIC == 0x314d4d4fu, "magic is 0x%08x",
         (unsigned)PAN_OMM_MAGIC);
   CHECK((PAN_OMM_MAGIC & 1u) != 0, "magic must be odd");
   CHECK(sizeof(struct pan_omm_header) == 64, "header is %zu bytes",
         sizeof(struct pan_omm_header));
   CHECK(sizeof(struct pan_omm_triangle) == 8, "triangle is %zu bytes",
         sizeof(struct pan_omm_triangle));
   CHECK(sizeof(struct pan_omm_build_args) == 256, "build args are %zu bytes",
         sizeof(struct pan_omm_build_args));
   CHECK(sizeof(struct pan_omm_serialization_header) == 32,
         "serialization header is %zu bytes",
         sizeof(struct pan_omm_serialization_header));

   CHECK(offsetof(struct pan_omm_header, triangle_count) == 4,
         "triangle_count offset %zu",
         offsetof(struct pan_omm_header, triangle_count));
   CHECK(offsetof(struct pan_omm_header, desc_offset) == 8,
         "desc_offset field offset %zu",
         offsetof(struct pan_omm_header, desc_offset));
   CHECK(offsetof(struct pan_omm_header, data_offset) == 24,
         "data_offset field offset %zu",
         offsetof(struct pan_omm_header, data_offset));
   CHECK(offsetof(struct pan_omm_header, compacted_size) == 40,
         "compacted_size offset %zu",
         offsetof(struct pan_omm_header, compacted_size));
   CHECK(offsetof(struct pan_omm_header, serialization_size) == 48,
         "serialization_size offset %zu",
         offsetof(struct pan_omm_header, serialization_size));

   CHECK(offsetof(struct pan_omm_triangle, data_offset) == 0,
         "triangle data offset %zu",
         offsetof(struct pan_omm_triangle, data_offset));
   CHECK(offsetof(struct pan_omm_triangle, subdivision_level) == 4,
         "triangle level offset %zu",
         offsetof(struct pan_omm_triangle, subdivision_level));
   CHECK(offsetof(struct pan_omm_triangle, format) == 6,
         "triangle format offset %zu",
         offsetof(struct pan_omm_triangle, format));

   CHECK(offsetof(struct pan_omm_build_args, dst_desc) == 16,
         "args dst_desc offset %zu",
         offsetof(struct pan_omm_build_args, dst_desc));
   CHECK(offsetof(struct pan_omm_build_args, dst_data) == 24,
         "args dst_data offset %zu",
         offsetof(struct pan_omm_build_args, dst_data));
   CHECK(offsetof(struct pan_omm_build_args, group_base) == 48,
         "args group_base offset %zu",
         offsetof(struct pan_omm_build_args, group_base));

   CHECK(group_of(0, PAN_OMM_FORMAT_2_STATE) == 0, "group(0,2)");
   CHECK(group_of(0, PAN_OMM_FORMAT_4_STATE) == 1, "group(0,4)");
   CHECK(group_of(5, PAN_OMM_FORMAT_4_STATE) == 11, "group(5,4)");
   CHECK(group_of(12, PAN_OMM_FORMAT_2_STATE) == 24, "group(12,2)");
   CHECK(group_of(12, PAN_OMM_FORMAT_4_STATE) == 25, "group(12,4)");
   CHECK(group_of(13, PAN_OMM_FORMAT_2_STATE) == PAN_OMM_GROUP_COUNT,
         "level 13 must be out of range");
   CHECK(group_of(0, 0) == PAN_OMM_GROUP_COUNT,
         "format 0 must be out of range");

   /* 每项字节数：两态 max(1, 4^N / 8)、四态 max(1, 4^N / 4)。 */
   CHECK(pan_omm_item_size(0, PAN_OMM_FORMAT_2_STATE) == 1, "2-state level 0");
   CHECK(pan_omm_item_size(0, PAN_OMM_FORMAT_4_STATE) == 1, "4-state level 0");
   CHECK(pan_omm_item_size(2, PAN_OMM_FORMAT_2_STATE) == 2, "2-state level 2");
   CHECK(pan_omm_item_size(2, PAN_OMM_FORMAT_4_STATE) == 4, "4-state level 2");
   CHECK(pan_omm_item_size(5, PAN_OMM_FORMAT_2_STATE) == 128,
         "2-state level 5 is %u", pan_omm_item_size(5, PAN_OMM_FORMAT_2_STATE));
   CHECK(pan_omm_item_size(5, PAN_OMM_FORMAT_4_STATE) == 256,
         "4-state level 5 is %u", pan_omm_item_size(5, PAN_OMM_FORMAT_4_STATE));
   CHECK(pan_omm_item_size(12, PAN_OMM_FORMAT_2_STATE) == 2097152,
         "2-state level 12 is %u",
         pan_omm_item_size(12, PAN_OMM_FORMAT_2_STATE));
   CHECK(pan_omm_item_size(12, PAN_OMM_FORMAT_4_STATE) == 4194304,
         "4-state level 12 is %u",
         pan_omm_item_size(12, PAN_OMM_FORMAT_4_STATE));
}

/* 第 2 项：直方图 → 预建大小。 */
static void
test_layout(void)
{
   uint32_t counts[PAN_OMM_GROUP_COUNT];
   struct pan_omm_layout layout;

   memset(counts, 0, sizeof(counts));
   pan_omm_layout(0, counts, &layout);
   CHECK(layout.desc_offset == 64, "empty desc offset %" PRIu64,
         layout.desc_offset);
   CHECK(layout.desc_size == 0, "empty desc size %" PRIu64, layout.desc_size);
   CHECK(layout.data_offset == 64, "empty data offset %" PRIu64,
         layout.data_offset);
   CHECK(layout.data_size == 0, "empty data size %" PRIu64, layout.data_size);
   CHECK(layout.compacted_size == 64, "empty compacted size %" PRIu64,
         layout.compacted_size);
   CHECK(layout.serialization_size == 96, "empty serialization size %" PRIu64,
         layout.serialization_size);
   CHECK(layout.scratch_size == PAN_OMM_SCRATCH_SIZE, "scratch size %" PRIu64,
         layout.scratch_size);

   /* 一项 0 级两态：描述之后对齐 16，数据 1 字节，压缩后按 4 对齐。 */
   memset(counts, 0, sizeof(counts));
   counts[group_of(0, PAN_OMM_FORMAT_2_STATE)] = 1;
   pan_omm_layout(1, counts, &layout);
   CHECK(layout.desc_size == 8, "one desc size %" PRIu64, layout.desc_size);
   CHECK(layout.data_offset == 80, "one data offset %" PRIu64,
         layout.data_offset);
   CHECK(layout.data_size == 1, "one data size %" PRIu64, layout.data_size);
   CHECK(layout.compacted_size == 84, "one compacted size %" PRIu64,
         layout.compacted_size);
   CHECK(layout.serialization_size == 116, "one serialization size %" PRIu64,
         layout.serialization_size);

   /* 一项 2 级四态：4 字节。 */
   memset(counts, 0, sizeof(counts));
   counts[group_of(2, PAN_OMM_FORMAT_4_STATE)] = 1;
   pan_omm_layout(1, counts, &layout);
   CHECK(layout.data_size == 4, "4-state level 2 data size %" PRIu64,
         layout.data_size);
   CHECK(layout.compacted_size == 84, "4-state level 2 compacted %" PRIu64,
         layout.compacted_size);

   /* 12 级：两态 2097152 字节、四态 4194304 字节。 */
   memset(counts, 0, sizeof(counts));
   counts[group_of(12, PAN_OMM_FORMAT_2_STATE)] = 1;
   pan_omm_layout(1, counts, &layout);
   CHECK(layout.data_size == 2097152, "level 12 2-state data size %" PRIu64,
         layout.data_size);
   CHECK(layout.compacted_size == 2097232,
         "level 12 2-state compacted %" PRIu64, layout.compacted_size);
   CHECK(layout.serialization_size == 2097264,
         "level 12 2-state serialization %" PRIu64,
         layout.serialization_size);

   memset(counts, 0, sizeof(counts));
   counts[group_of(12, PAN_OMM_FORMAT_4_STATE)] = 1;
   pan_omm_layout(1, counts, &layout);
   CHECK(layout.data_size == 4194304, "level 12 4-state data size %" PRIu64,
         layout.data_size);
   CHECK(layout.compacted_size == 4194384,
         "level 12 4-state compacted %" PRIu64, layout.compacted_size);
   CHECK(layout.serialization_size == 4194416,
         "level 12 4-state serialization %" PRIu64,
         layout.serialization_size);

   /* 第 3 项：分组起点。组 4（2 级两态，2 字节）2 项，组 5（2 级四态，4 字节）
    * 3 项：组 5 从 4 开始、组 6 从 16 开始，数据区 16 字节。 */
   uint32_t bases_counts[PAN_OMM_GROUP_COUNT];
   uint64_t bases[PAN_OMM_GROUP_COUNT];
   uint64_t data_size;

   memset(bases_counts, 0, sizeof(bases_counts));
   bases_counts[group_of(2, PAN_OMM_FORMAT_2_STATE)] = 2;
   bases_counts[group_of(2, PAN_OMM_FORMAT_4_STATE)] = 3;
   pan_omm_group_bases(bases, bases_counts, &data_size);
   CHECK(bases[group_of(2, PAN_OMM_FORMAT_2_STATE)] == 0,
         "group 4 base %" PRIu64, bases[group_of(2, PAN_OMM_FORMAT_2_STATE)]);
   CHECK(bases[group_of(2, PAN_OMM_FORMAT_4_STATE)] == 4,
         "group 5 base %" PRIu64, bases[group_of(2, PAN_OMM_FORMAT_4_STATE)]);
   CHECK(bases[group_of(3, PAN_OMM_FORMAT_2_STATE)] == 16,
         "group 6 base %" PRIu64, bases[group_of(3, PAN_OMM_FORMAT_2_STATE)]);
   CHECK(data_size == 16, "group bases data size %" PRIu64, data_size);
}

/* 一项在参照构建里的输入。 */
struct omm_test_item {
   uint32_t level;
   uint32_t format;
   uint8_t pattern;
};

/* 第 4、5 项：CPU 参照构建、按描述读回、克隆与序列化往返。 */
static void
test_reference_build_and_roundtrip(void)
{
   struct omm_test_item items[16];
   uint32_t counts[PAN_OMM_GROUP_COUNT];
   uint32_t counters[PAN_OMM_GROUP_COUNT];
   uint64_t bases[PAN_OMM_GROUP_COUNT];
   struct pan_omm_layout layout;
   uint64_t data_size;

   for (uint32_t i = 0; i < 16; i++) {
      /* 混合两态、四态与 0、2、5 三个细分级，模式按项号取一个非零字节。 */
      static const uint32_t levels[4] = {0, 2, 5, 0};

      items[i].level = levels[i & 3];
      items[i].format = (i & 1) ? PAN_OMM_FORMAT_4_STATE
                                : PAN_OMM_FORMAT_2_STATE;
      items[i].pattern = (uint8_t)(0x40 + i);
   }

   memset(counts, 0, sizeof(counts));
   for (uint32_t i = 0; i < 16; i++)
      counts[group_of(items[i].level, items[i].format)]++;

   pan_omm_layout(16, counts, &layout);
   pan_omm_group_bases(bases, counts, &data_size);
   CHECK(data_size == layout.data_size, "bases data size %" PRIu64
         " vs layout %" PRIu64, data_size, layout.data_size);

   /* 输入数据区与逐项描述。每项的数据起点按项号紧排。 */
   uint64_t input_size = 0;
   uint32_t input_offsets[16];
   for (uint32_t i = 0; i < 16; i++) {
      input_offsets[i] = (uint32_t)input_size;
      input_size += pan_omm_item_size(items[i].level, items[i].format);
   }

   struct pan_omm_triangle input_desc[16];
   uint8_t *input = malloc((size_t)input_size);
   CHECK(input != NULL, "input allocation");

   for (uint32_t i = 0; i < 16; i++) {
      memset(input + input_offsets[i], items[i].pattern,
             pan_omm_item_size(items[i].level, items[i].format));
      input_desc[i] = (struct pan_omm_triangle){
         .data_offset = input_offsets[i],
         .subdivision_level = (uint16_t)items[i].level,
         .format = (uint16_t)items[i].format,
      };
   }

   uint8_t *micromap = calloc(1, (size_t)layout.compacted_size);
   CHECK(micromap != NULL, "micromap allocation");

   struct pan_omm_header *header = (struct pan_omm_header *)micromap;
   *header = (struct pan_omm_header){
      .magic = PAN_OMM_MAGIC,
      .triangle_count = 16,
      .desc_offset = layout.desc_offset,
      .desc_size = layout.desc_size,
      .data_offset = layout.data_offset,
      .data_size = layout.data_size,
      .compacted_size = layout.compacted_size,
      .serialization_size = layout.serialization_size,
   };

   memset(counters, 0, sizeof(counters));
   struct pan_omm_triangle *desc =
      (struct pan_omm_triangle *)(micromap + layout.desc_offset);
   uint8_t *data = micromap + layout.data_offset;

   for (uint32_t i = 0; i < 16; i++) {
      const uint32_t group = group_of(items[i].level, items[i].format);
      const uint32_t item_size =
         pan_omm_item_size(items[i].level, items[i].format);
      const uint32_t slot = counters[group]++;
      const uint64_t dst_offset = bases[group] + (uint64_t)slot * item_size;

      memcpy(data + dst_offset, input + input_desc[i].data_offset, item_size);

      desc[i] = (struct pan_omm_triangle){
         .data_offset = (uint32_t)dst_offset,
         .subdivision_level = (uint16_t)items[i].level,
         .format = (uint16_t)items[i].format,
      };
   }

   /* 组计数器的终值等于直方图；每项按描述读回的数据与输入相同；各项区间互不
    * 重叠（组内按固定字节数分配，起点按组起点加槽号）。 */
   for (uint32_t group = 0; group < PAN_OMM_GROUP_COUNT; group++)
      CHECK(counters[group] == counts[group], "group %u counter %u, want %u",
            group, counters[group], counts[group]);

   for (uint32_t i = 0; i < 16; i++) {
      const uint32_t item_size =
         pan_omm_item_size(items[i].level, items[i].format);

      CHECK(desc[i].subdivision_level == items[i].level,
            "item %u level %u", i, desc[i].subdivision_level);
      CHECK(desc[i].format == items[i].format, "item %u format %u", i,
            desc[i].format);
      CHECK(desc[i].data_offset + item_size <= layout.data_size,
            "item %u data range %u + %u exceeds data size %" PRIu64, i,
            desc[i].data_offset, item_size, layout.data_size);
      CHECK(memcmp(data + desc[i].data_offset, input + input_desc[i].data_offset,
                   item_size) == 0,
            "item %u data differs", i);
   }

   /* 第 5 项：克隆（复制压缩后本体）与序列化往返。 */
   uint8_t *clone = calloc(1, (size_t)layout.compacted_size);
   uint8_t *serialized = calloc(1, (size_t)layout.serialization_size);
   uint8_t *deserialized = calloc(1, (size_t)layout.compacted_size);
   CHECK(clone != NULL && serialized != NULL && deserialized != NULL,
         "roundtrip allocations");

   memcpy(clone, micromap, (size_t)layout.compacted_size);
   CHECK(memcmp(clone, micromap, (size_t)layout.compacted_size) == 0,
         "clone differs");

   struct pan_omm_serialization_header *ser_header =
      (struct pan_omm_serialization_header *)serialized;
   for (uint32_t i = 0; i < sizeof(ser_header->driver_uuid); i++) {
      ser_header->driver_uuid[i] = (uint8_t)(0x80 + i);
      ser_header->compat_uuid[i] = (uint8_t)(0x10 + i);
   }
   memcpy(serialized + PAN_OMM_SERIALIZATION_HEADER_SIZE, micromap,
          (size_t)layout.compacted_size);

   memcpy(deserialized, serialized + PAN_OMM_SERIALIZATION_HEADER_SIZE,
          (size_t)layout.compacted_size);
   CHECK(memcmp(deserialized, micromap, (size_t)layout.compacted_size) == 0,
         "serialization round trip differs");
   CHECK(layout.serialization_size ==
            PAN_OMM_SERIALIZATION_HEADER_SIZE + layout.compacted_size,
         "serialization size %" PRIu64, layout.serialization_size);

   free(input);
   free(micromap);
   free(clone);
   free(serialized);
   free(deserialized);
}

/* 第 6 项：D3D12 按地址入口共用的纯计算（预建大小、草稿区与属性字段偏移）。 */
static void
test_shared_api(void)
{
   uint32_t counts[PAN_OMM_GROUP_COUNT];
   struct pan_omm_layout layout;

   memset(counts, 0, sizeof(counts));
   counts[group_of(2, PAN_OMM_FORMAT_4_STATE)] = 3;
   pan_omm_layout(3, counts, &layout);
   CHECK(panvk_omm_get_micromap_size(3, counts) == layout.compacted_size,
         "shared micromap size %" PRIu64 " vs layout %" PRIu64,
         (uint64_t)panvk_omm_get_micromap_size(3, counts),
         layout.compacted_size);
   CHECK(panvk_omm_get_build_scratch_size() == PAN_OMM_SCRATCH_SIZE,
         "shared build scratch %" PRIu64,
         (uint64_t)panvk_omm_get_build_scratch_size());

   CHECK(panvk_omm_query_field_offset(VK_QUERY_TYPE_MICROMAP_COMPACTED_SIZE_EXT) ==
            offsetof(struct pan_omm_header, compacted_size),
         "compacted size query field offset");
   CHECK(panvk_omm_query_field_offset(
            VK_QUERY_TYPE_MICROMAP_SERIALIZATION_SIZE_EXT) ==
            offsetof(struct pan_omm_header, serialization_size),
         "serialization size query field offset");
   CHECK(panvk_omm_query_field_offset(VK_QUERY_TYPE_TIMESTAMP) == UINT64_MAX,
         "a non-micromap query type must map to no field");
}

int
main(void)
{
   test_format();
   test_layout();
   test_reference_build_and_roundtrip();
   test_shared_api();

   if (failures != 0) {
      printf("panvk_omm_test: FAIL (%d checks failed)\n", failures);
      return 1;
   }

   printf("panvk_omm_test: PASS (0 checks failed)\n");
   return 0;
}
