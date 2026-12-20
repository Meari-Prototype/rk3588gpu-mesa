/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-CMD-RAYQ、D12-ADV-RT
 */

#ifndef PAN_OMM_H
#define PAN_OMM_H

/* PanVK 的不透明度微贴图（OMM）驱动格式。C 一侧的微贴图对象、构建、拷贝与序列化
 * 和构建着色器 omm_build.comp 共用这一份定义，字段只用 C 与 GLSL 都认识的基本类型。
 *
 * 布局（设计第 3 条）：64 字节头 + 逐项描述数组 + 数据区。
 *   - 头的第一个双字是魔数 0x314d4d4f（"OMM1"，奇数），其余是项数、描述数组与
 *     数据区的偏移与大小、压缩后大小与序列化大小。32 位 CPU 与 GLSL 都按小端写。
 *   - 逐项描述 8 字节，布局与 D3D12 的
 *     D3D12DDI_RAYTRACING_OPACITY_MICROMAP_DESC_0110 和 Vulkan 的
 *     VkMicromapTriangleEXT 相同（数据偏移 32 位、细分级 16 位、格式 16 位），数据
 *     偏移改为相对数据区起点。构建一遍按源描述里的偏移读输入、按组原子分到的新
 *     偏移写回。
 *   - 数据区按"细分级 × 格式"分组（13 个细分级 × 2 种格式 = 26 组）：各组的起点
 *     由直方图在 CPU 上算出，组内每项的位置由草稿区的一个组计数器原子分配，每项占
 *     这一组的固定字节数（两态 max(1, 4^N / 8) 字节、四态 max(1, 4^N / 4) 字节）。
 *     组内次序不是契约：单测按描述读回数据核对，不按字节比较整个数据区。
 *   - 魔数为奇数，任何 64 字节对齐的 bvh_offset 都不等于它；D3D12 一侧的拷贝着色器
 *     据此区分 OMM 数组与加速结构（设计第 9 条，T88）。
 *
 * 两种格式的取值与 Vulkan 的 VkOpacityMicromapFormatEXT 相同（两态 1、四态 2），
 * 由 panvk_vX_micromap.c 的编译期断言核对。微三角形数据按 LSB 到 MSB 打包，与
 * Vulkan 规范 micromaps.adoc 的 "packed from LSB to MSB in each byte" 一致。
 *
 * 序列化：32 字节序列化头（本物理设备的 driverUUID 与 OMM 格式的兼容 UUID，各 16
 * 字节）之后是压缩后的本体（头 + 描述 + 数据区）。兼容 UUID 由本格式的标识、格式
 * 版本与架构号生成，取法照加速结构的 pan_bvh_compat_uuid，另起一个标识与版本号。
 */

#define PAN_OMM_MAGIC 0x314d4d4fu
#define PAN_OMM_HEADER_SIZE 64u
#define PAN_OMM_DESC_SIZE 8u
#define PAN_OMM_MAX_SUBDIVISION 12u
/* (0～12 个细分级) × (两态、四态) */
#define PAN_OMM_GROUP_COUNT 26u
/* 草稿区：每个组一个 32 位计数器，构建一遍用原子加分配组内位置 */
#define PAN_OMM_SCRATCH_SIZE (PAN_OMM_GROUP_COUNT * 4u)
/* 序列化头：两个 UUID，与加速结构的序列化头前 32 字节同布局 */
#define PAN_OMM_SERIALIZATION_HEADER_SIZE 32u
/* OMM 格式的兼容 UUID 版本。结点或头部布局改变时加一。 */
#define PAN_OMM_FORMAT_VERSION 1u

/* 与 VkOpacityMicromapFormatEXT 同值 */
#define PAN_OMM_FORMAT_2_STATE 1u
#define PAN_OMM_FORMAT_4_STATE 2u

#ifdef VULKAN
#include "vk_build_helpers.h"
#define PAN_OMM_FUNC(type) type
#else
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#define PAN_OMM_FUNC(type) static inline type
#endif

struct pan_omm_header {
   /* PAN_OMM_MAGIC。 */
   uint32_t magic;
   /* 微贴图的三角形项数（描述数组的项数）。 */
   uint32_t triangle_count;
   /* 描述数组相对微贴图起点的偏移与字节数，构造时分别写 64 与 triangle_count × 8。 */
   uint64_t desc_offset;
   uint64_t desc_size;
   /* 数据区相对微贴图起点的偏移与字节数（按直方图算出）。 */
   uint64_t data_offset;
   uint64_t data_size;
   /* 压缩后大小，也是结构本体（头 + 描述 + 数据区）的大小；本驱动压缩不缩短，
   * 等于构建时的预建大小。 */
   uint64_t compacted_size;
   /* 序列化后的大小，含 32 字节序列化头。 */
   uint64_t serialization_size;
   /* 保留，写 0。 */
   uint64_t reserved;
};

/* 一项微贴图的描述，8 字节，布局同 VkMicromapTriangleEXT。 */
struct pan_omm_triangle {
   /* 这一项的数据在数据区里的偏移，字节对齐。 */
   uint32_t data_offset;
   uint16_t subdivision_level;
   uint16_t format;
};

struct pan_omm_serialization_header {
   uint8_t driver_uuid[16];
   uint8_t compat_uuid[16];
};

/* 构建一遍的推常量，C 与着色器共用。字段偏移与 std430 一致：triangle_array 0、
 * data_in 8、dst_desc 16、dst_data 24、counters 32、triangle_count 40、
 * triangle_stride 44、group_base 48（8 字节对齐），大小 256，正好是 PanVK 的推
 * 常量上限。 */
struct pan_omm_build_args {
   /* 应用的逐项描述数组（VkMicromapTriangleEXT）与本项输入数据的起点。 */
   uint64_t triangle_array;
   uint64_t data_in;
   /* 目标的描述数组起点（微贴图起点 + desc_offset）。 */
   uint64_t dst_desc;
   /* 目标的数据区起点（微贴图起点 + data_offset）。 */
   uint64_t dst_data;
   /* 草稿区的组计数器起点，26 个 32 位计数。 */
   uint64_t counters;
   uint32_t triangle_count;
   uint32_t triangle_stride;
   /* 各组的数据区起点，相对数据区，26 项。 */
   uint64_t group_base[PAN_OMM_GROUP_COUNT];
};

/* 一组（细分级与格式）在直方图与数据区里的下标；越界的细分级或未知格式返回
 * PAN_OMM_GROUP_COUNT。 */
PAN_OMM_FUNC(uint32_t)
pan_omm_group_index(uint32_t subdivision_level, uint32_t format)
{
   if (subdivision_level > PAN_OMM_MAX_SUBDIVISION ||
       (format != PAN_OMM_FORMAT_2_STATE && format != PAN_OMM_FORMAT_4_STATE))
      return PAN_OMM_GROUP_COUNT;

   return subdivision_level * 2 + (format == PAN_OMM_FORMAT_4_STATE ? 1u : 0u);
}

/* 一项在这个细分级与格式下占的字节数：两态 max(1, 4^N / 8)、四态 max(1, 4^N / 4)
 * （期望值第 2 条）。越界的细分级返回 0，未知格式按两态算。 */
PAN_OMM_FUNC(uint32_t)
pan_omm_item_size(uint32_t subdivision_level, uint32_t format)
{
   uint32_t micro_triangles;
   uint32_t divisor;
   uint32_t bytes;

   if (subdivision_level > PAN_OMM_MAX_SUBDIVISION)
      return 0;

   micro_triangles = 1u << (2u * subdivision_level);
   divisor = format == PAN_OMM_FORMAT_4_STATE ? 4u : 8u;
   bytes = micro_triangles / divisor;
   return bytes > 0 ? bytes : 1u;
}

#ifndef VULKAN

/* 预建大小与构建一遍的分组起点都按这一份布局算（纯整数运算）。 */
struct pan_omm_layout {
   uint64_t desc_offset;
   uint64_t desc_size;
   uint64_t data_offset;
   uint64_t data_size;
   uint64_t compacted_size;
   uint64_t serialization_size;
   uint64_t scratch_size;
};

PAN_OMM_FUNC(uint64_t)
pan_omm_align_up64(uint64_t value, uint64_t alignment)
{
   return (value + alignment - 1) & ~(alignment - 1);
}

/* 各组的数据区起点（相对数据区）与数据区总字节数。组内每项占这一组的固定字节数，
 * 组起点按项的字节数累加；同一组的项由构建一遍按组计数器分配。 */
PAN_OMM_FUNC(void)
pan_omm_group_bases(uint64_t bases[PAN_OMM_GROUP_COUNT],
                    const uint32_t counts[PAN_OMM_GROUP_COUNT],
                    uint64_t *data_size)
{
   uint64_t offset = 0;

   for (uint32_t group = 0; group < PAN_OMM_GROUP_COUNT; group++) {
      const uint32_t level = group / 2;
      const uint32_t format = (group & 1) ? PAN_OMM_FORMAT_4_STATE
                                          : PAN_OMM_FORMAT_2_STATE;

      bases[group] = offset;
      offset += (uint64_t)counts[group] * pan_omm_item_size(level, format);
   }

   *data_size = offset;
}

/* 按项数与直方图算布局：头 64 字节，描述数组每项 8 字节，数据区从描述数组之后按
 * 16 字节对齐开始；压缩后大小按 4 字节对齐（序列化与拷贝按 32 位字搬）。 */
PAN_OMM_FUNC(void)
pan_omm_layout(uint32_t triangle_count,
               const uint32_t counts[PAN_OMM_GROUP_COUNT],
               struct pan_omm_layout *layout)
{
   uint64_t bases[PAN_OMM_GROUP_COUNT];
   uint64_t data_size;

   pan_omm_group_bases(bases, counts, &data_size);

   layout->desc_offset = PAN_OMM_HEADER_SIZE;
   layout->desc_size = (uint64_t)triangle_count * PAN_OMM_DESC_SIZE;
   layout->data_offset = pan_omm_align_up64(
      layout->desc_offset + layout->desc_size, 16);
   layout->data_size = data_size;
   layout->compacted_size =
      pan_omm_align_up64(layout->data_offset + data_size, 4);
   layout->serialization_size =
      PAN_OMM_SERIALIZATION_HEADER_SIZE + layout->compacted_size;
   layout->scratch_size = PAN_OMM_SCRATCH_SIZE;
}

/* OMM 格式的兼容 UUID：16 字节按 4 个 32 位字填写，字 0 是标识 0x50414e4d
 * （"PANM"），字 1 的低 16 位是格式版本、高 16 位是架构号，字 2 与字 3 为 0。 */
PAN_OMM_FUNC(void)
pan_omm_compat_uuid(uint32_t uuid[4], uint32_t arch)
{
   uuid[0] = 0x50414e4du;
   uuid[1] = PAN_OMM_FORMAT_VERSION | (arch << 16);
   uuid[2] = 0;
   uuid[3] = 0;
}

/* 头部、描述与推常量的偏移与大小由静态断言固定，数值由单测 panvk_omm_test 核对。 */
static_assert(offsetof(struct pan_omm_header, magic) == 0, "omm magic offset");
static_assert(offsetof(struct pan_omm_header, triangle_count) == 4,
              "omm triangle count offset");
static_assert(offsetof(struct pan_omm_header, desc_offset) == 8,
              "omm desc offset field offset");
static_assert(offsetof(struct pan_omm_header, desc_size) == 16,
              "omm desc size offset");
static_assert(offsetof(struct pan_omm_header, data_offset) == 24,
              "omm data offset field offset");
static_assert(offsetof(struct pan_omm_header, data_size) == 32,
              "omm data size offset");
static_assert(offsetof(struct pan_omm_header, compacted_size) == 40,
              "omm compacted size offset");
static_assert(offsetof(struct pan_omm_header, serialization_size) == 48,
              "omm serialization size offset");
static_assert(offsetof(struct pan_omm_header, reserved) == 56,
              "omm reserved offset");
static_assert(sizeof(struct pan_omm_header) == PAN_OMM_HEADER_SIZE,
              "omm header size");

static_assert(offsetof(struct pan_omm_triangle, data_offset) == 0,
              "omm triangle data offset");
static_assert(offsetof(struct pan_omm_triangle, subdivision_level) == 4,
              "omm triangle subdivision offset");
static_assert(offsetof(struct pan_omm_triangle, format) == 6,
              "omm triangle format offset");
static_assert(sizeof(struct pan_omm_triangle) == PAN_OMM_DESC_SIZE,
              "omm triangle size");

static_assert(sizeof(struct pan_omm_serialization_header) ==
                 PAN_OMM_SERIALIZATION_HEADER_SIZE,
              "omm serialization header size");

static_assert(offsetof(struct pan_omm_build_args, triangle_array) == 0,
              "omm args triangle array offset");
static_assert(offsetof(struct pan_omm_build_args, data_in) == 8,
              "omm args data offset");
static_assert(offsetof(struct pan_omm_build_args, dst_desc) == 16,
              "omm args dst desc offset");
static_assert(offsetof(struct pan_omm_build_args, dst_data) == 24,
              "omm args dst data offset");
static_assert(offsetof(struct pan_omm_build_args, counters) == 32,
              "omm args counters offset");
static_assert(offsetof(struct pan_omm_build_args, triangle_count) == 40,
              "omm args count offset");
static_assert(offsetof(struct pan_omm_build_args, triangle_stride) == 44,
              "omm args stride offset");
static_assert(offsetof(struct pan_omm_build_args, group_base) == 48,
              "omm args group base offset");
static_assert(sizeof(struct pan_omm_build_args) == 256, "omm args size");

/* 魔数为奇数：任何 64 字节对齐的 bvh_offset（低 6 位为 0）都不等于它。 */
static_assert((PAN_OMM_MAGIC & 1u) != 0, "omm magic must be odd");
static_assert(PAN_OMM_HEADER_SIZE % 64 == 0, "omm header must be 64 bytes");

#endif /* !VULKAN */

#ifdef VULKAN
/* 着色器一侧的引用类型：对齐照 C 一侧的天然对齐。 */
TYPE(pan_omm_header, 8);
TYPE(pan_omm_triangle, 4);
#endif

#endif /* PAN_OMM_H */
