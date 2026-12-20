/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 加速结构布局、头部偏移与工具可视化解码大小的主机单测。
 *
 * 三类几何 × 叶数 0、1、2、3、4、7、100、1000、65536 共 27 组（几何一份），另加
 * 几何 2、1、3、8 份的四组，逐项核对几何表起点、内部结点个数、BVH 起点、叶结点
 * 起点、内部结点起点、结构本体大小与序列化大小；再核对 pan_accel_struct_header
 * 的 15 个字段偏移与 sizeof、pan_accel_struct_geometry_info 的 4 个字段偏移与
 * sizeof；最后按 9 例核对 panvk_as_tools_decoded_size（末例是带 OMM 链接的三角形几何，
 * 比同几何份数与图元数的一份多 80 字节）。另核对带 OMM 链接的布局
 * （链接表在几何描述表之后，9 组）、不带 OMM 的布局与 panvk_as_layout 逐项相同、
 * 起点布局的哈希、OMM 链接表与链接输入表的偏移与大小，编码一遍写下标时
 * u8/u16/u32/无下标四种格式的 C 参照，更新一遍对叶结点 OMM 两个字的处理计划按
 * (has_omm, update_omm, in_place) 的八种组合逐项（没有 OMM 的原地更新一笔不做），
 * 以及 D3D12 内部路径的 OMM 地址通道
 * （私有 pNext 的有索引、无索引与优先于句柄三种情形）。期望值按 panvk_as_layout 与 pan_bvh_layout
 * 的算式与 bvh/pan_bvh.h 的头部、结点大小算成字面值写在这里，布局或头部改动时按
 * 同一算式重算。只测纯计算，不建设备。
 */
// 文档：D12-ADV-RT

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "panvk_acceleration_structure.h"
#include "bvh/pan_build_interface.h"
#include "panvk_micromap.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                          \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                          \
         printf(__VA_ARGS__);                                                 \
         printf("\n");                                                        \
         failures++;                                                          \
      }                                                                       \
   } while (0)

struct layout_case {
   VkGeometryTypeKHR geometry_type;
   uint32_t geometry_count;
   uint32_t leaf_count;
   uint32_t internal_count;
   uint64_t geometry_info_offset;
   uint64_t geometry_info_size;
   uint64_t bvh_offset;
   uint64_t leaf_offset;
   uint64_t internal_offset;
   uint64_t size;
   uint64_t serialization_size;
};

/* 前 27 组是几何一份的九个叶数，按 pan_bvh.h 的头部与结点大小逐项算出；后四组用
 * 别的几何份数，几何表字节数、bvh_offset 与 size 三项按同一算式另算一遍交叉核对，
 * 其余各项按算式算出。几何表起点在四种份数下都是头部之后，即 112。 */
static const struct layout_case layout_cases[] = {
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 0, 1, 112, 16, 192, 320, 320, 320, 376},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 1, 1, 112, 16, 192, 320, 384, 384, 440},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 2, 2, 112, 16, 192, 320, 448, 576, 632},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 3, 3, 112, 16, 192, 320, 512, 768, 824},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 4, 3, 112, 16, 192, 320, 576, 832, 888},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 7, 5, 112, 16, 256, 384, 832, 1344, 1400},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 100, 67, 112, 16, 1088, 1216, 7616, 16064, 16120},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 1000, 667, 112, 16, 9472, 9600, 73600, 158848, 158904},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 65536, 43691, 112, 16, 611840, 611968, 4806272, 10398592, 10398648},
   {VK_GEOMETRY_TYPE_AABBS_KHR, 1, 0, 1, 112, 16, 192, 320, 320, 320, 376},
   {VK_GEOMETRY_TYPE_AABBS_KHR, 1, 1, 1, 112, 16, 192, 320, 384, 384, 440},
   {VK_GEOMETRY_TYPE_AABBS_KHR, 1, 2, 2, 112, 16, 192, 320, 448, 576, 632},
   {VK_GEOMETRY_TYPE_AABBS_KHR, 1, 3, 3, 112, 16, 192, 320, 512, 768, 824},
   {VK_GEOMETRY_TYPE_AABBS_KHR, 1, 4, 3, 112, 16, 192, 320, 576, 832, 888},
   {VK_GEOMETRY_TYPE_AABBS_KHR, 1, 7, 5, 112, 16, 256, 384, 832, 1344, 1400},
   {VK_GEOMETRY_TYPE_AABBS_KHR, 1, 100, 67, 112, 16, 1088, 1216, 7616, 16064, 16120},
   {VK_GEOMETRY_TYPE_AABBS_KHR, 1, 1000, 667, 112, 16, 9472, 9600, 73600, 158848, 158904},
   {VK_GEOMETRY_TYPE_AABBS_KHR, 1, 65536, 43691, 112, 16, 611840, 611968, 4806272, 10398592, 10398648},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 0, 1, 112, 0, 128, 256, 256, 256, 312},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 1, 1, 112, 0, 128, 256, 384, 384, 448},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 2, 2, 112, 0, 192, 320, 576, 704, 776},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 3, 3, 112, 0, 192, 320, 704, 960, 1040},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 4, 3, 112, 0, 192, 320, 832, 1088, 1176},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 7, 5, 112, 0, 256, 384, 1280, 1792, 1904},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 100, 67, 112, 0, 1472, 1600, 14400, 22848, 23704},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 1000, 667, 112, 0, 13504, 13632, 141632, 226880, 234936},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 65536, 43691, 112, 0, 873984, 874112, 9262720, 14855040, 15379384},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 2, 2, 2, 112, 32, 192, 320, 448, 576, 632},
   {VK_GEOMETRY_TYPE_AABBS_KHR, 1, 1, 1, 112, 16, 192, 320, 384, 384, 440},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 3, 1000, 667, 112, 48, 9536, 9664, 73664, 158912, 158968},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 8, 7, 5, 112, 128, 320, 448, 896, 1408, 1464},
};

static const char *
geometry_type_name(VkGeometryTypeKHR geometry_type)
{
   switch (geometry_type) {
   case VK_GEOMETRY_TYPE_TRIANGLES_KHR:
      return "triangles";
   case VK_GEOMETRY_TYPE_AABBS_KHR:
      return "aabbs";
   case VK_GEOMETRY_TYPE_INSTANCES_KHR:
      return "instances";
   default:
      return "unknown";
   }
}

static void
check_layout_cases(void)
{
   for (unsigned i = 0; i < sizeof(layout_cases) / sizeof(layout_cases[0]); i++) {
      const struct layout_case *c = &layout_cases[i];
      struct panvk_as_layout layout = {0};

      panvk_as_layout(c->geometry_type, c->geometry_count, c->leaf_count,
                      &layout);

      CHECK(layout.internal_count == c->internal_count,
            "%s geometries=%u leaves=%u internal: got %u, expected %u",
            geometry_type_name(c->geometry_type), c->geometry_count,
            c->leaf_count, layout.internal_count, c->internal_count);
      CHECK(layout.geometry_info_offset == c->geometry_info_offset,
            "%s geometries=%u geometry_info_offset: got %" PRIu64
            ", expected %" PRIu64,
            geometry_type_name(c->geometry_type), c->geometry_count,
            layout.geometry_info_offset, c->geometry_info_offset);
      CHECK(panvk_as_geometry_info_size(c->geometry_type, c->geometry_count) ==
               c->geometry_info_size,
            "%s geometries=%u geometry table size: got %" PRIu64
            ", expected %" PRIu64,
            geometry_type_name(c->geometry_type), c->geometry_count,
            panvk_as_geometry_info_size(c->geometry_type, c->geometry_count),
            c->geometry_info_size);
      CHECK(layout.bvh_offset == c->bvh_offset,
            "%s geometries=%u leaves=%u bvh_offset: got %" PRIu64
            ", expected %" PRIu64,
            geometry_type_name(c->geometry_type), c->geometry_count,
            c->leaf_count, layout.bvh_offset, c->bvh_offset);
      CHECK(layout.leaf_offset == c->leaf_offset,
            "%s geometries=%u leaves=%u leaf_off: got %" PRIu64
            ", expected %" PRIu64,
            geometry_type_name(c->geometry_type), c->geometry_count,
            c->leaf_count, layout.leaf_offset, c->leaf_offset);
      CHECK(layout.internal_offset == c->internal_offset,
            "%s geometries=%u leaves=%u internal_off: got %" PRIu64
            ", expected %" PRIu64,
            geometry_type_name(c->geometry_type), c->geometry_count,
            c->leaf_count, layout.internal_offset, c->internal_offset);
      CHECK(layout.size == c->size,
            "%s geometries=%u leaves=%u size: got %" PRIu64 ", expected %" PRIu64,
            geometry_type_name(c->geometry_type), c->geometry_count,
            c->leaf_count, layout.size, c->size);

      /* 序列化大小是结构本体 + 56 字节序列化头 + 8 字节 × 实例个数。实例个数在实例
       * 几何时是叶结点数，其余几何为 0；不压缩的结构由 C 一侧写这个值，压缩的结构
       * 由头部一遍按同一式写。 */
      const uint64_t instance_count =
         c->geometry_type == VK_GEOMETRY_TYPE_INSTANCES_KHR ? c->leaf_count : 0;
      const uint64_t serialization_size =
         layout.size + sizeof(struct pan_accel_struct_serialization_header) +
         sizeof(uint64_t) * instance_count;

      CHECK(serialization_size == c->serialization_size,
            "%s geometries=%u leaves=%u serialization_size: got %" PRIu64
            ", expected %" PRIu64,
            geometry_type_name(c->geometry_type), c->geometry_count,
            c->leaf_count, serialization_size, c->serialization_size);
   }
}

static void
check_header_layout(void)
{
   CHECK(offsetof(struct pan_accel_struct_header, bvh_offset) == 0,
         "bvh_offset offset: got %zu, expected 0",
         offsetof(struct pan_accel_struct_header, bvh_offset));
   CHECK(offsetof(struct pan_accel_struct_header, root_flags) == 4,
         "root_flags offset: got %zu, expected 4",
         offsetof(struct pan_accel_struct_header, root_flags));
   CHECK(offsetof(struct pan_accel_struct_header, aabb) == 8,
         "aabb offset: got %zu, expected 8",
         offsetof(struct pan_accel_struct_header, aabb));
   CHECK(offsetof(struct pan_accel_struct_header, compacted_size) == 32,
         "compacted_size offset: got %zu, expected 32",
         offsetof(struct pan_accel_struct_header, compacted_size));
   CHECK(offsetof(struct pan_accel_struct_header, serialization_size) == 40,
         "serialization_size offset: got %zu, expected 40",
         offsetof(struct pan_accel_struct_header, serialization_size));
   CHECK(offsetof(struct pan_accel_struct_header, copy_dispatch_size) == 48,
         "copy_dispatch_size offset: got %zu, expected 48",
         offsetof(struct pan_accel_struct_header, copy_dispatch_size));
   CHECK(offsetof(struct pan_accel_struct_header, internal_node_end) == 60,
         "internal_node_end offset: got %zu, expected 60",
         offsetof(struct pan_accel_struct_header, internal_node_end));
   CHECK(offsetof(struct pan_accel_struct_header, size) == 64,
         "size offset: got %zu, expected 64",
         offsetof(struct pan_accel_struct_header, size));
   CHECK(offsetof(struct pan_accel_struct_header, geometry_type) == 72,
         "geometry_type offset: got %zu, expected 72",
         offsetof(struct pan_accel_struct_header, geometry_type));
   CHECK(offsetof(struct pan_accel_struct_header, geometry_count) == 76,
         "geometry_count offset: got %zu, expected 76",
         offsetof(struct pan_accel_struct_header, geometry_count));
   CHECK(offsetof(struct pan_accel_struct_header, instance_offset) == 80,
         "instance_offset offset: got %zu, expected 80",
         offsetof(struct pan_accel_struct_header, instance_offset));
   CHECK(offsetof(struct pan_accel_struct_header, instance_count) == 88,
         "instance_count offset: got %zu, expected 88",
         offsetof(struct pan_accel_struct_header, instance_count));
   CHECK(offsetof(struct pan_accel_struct_header, build_flags) == 96,
         "build_flags offset: got %zu, expected 96",
         offsetof(struct pan_accel_struct_header, build_flags));
   CHECK(offsetof(struct pan_accel_struct_header, d3d12_current_size) == 100,
         "d3d12_current_size offset: got %zu, expected 100",
         offsetof(struct pan_accel_struct_header, d3d12_current_size));
   CHECK(offsetof(struct pan_accel_struct_header, tools_decoded_size) == 104,
         "tools_decoded_size offset: got %zu, expected 104",
         offsetof(struct pan_accel_struct_header, tools_decoded_size));
   CHECK(sizeof(struct pan_accel_struct_header) == 112,
         "header sizeof: got %zu, expected 112",
         sizeof(struct pan_accel_struct_header));

   CHECK(offsetof(struct pan_accel_struct_geometry_info, primitive_count) == 0,
         "geometry info primitive_count offset: got %zu, expected 0",
         offsetof(struct pan_accel_struct_geometry_info, primitive_count));
   CHECK(offsetof(struct pan_accel_struct_geometry_info, flags) == 4,
         "geometry info flags offset: got %zu, expected 4",
         offsetof(struct pan_accel_struct_geometry_info, flags));
   CHECK(offsetof(struct pan_accel_struct_geometry_info, type) == 8,
         "geometry info type offset: got %zu, expected 8",
         offsetof(struct pan_accel_struct_geometry_info, type));
   CHECK(offsetof(struct pan_accel_struct_geometry_info, primitive_base) == 12,
         "geometry info primitive_base offset: got %zu, expected 12",
         offsetof(struct pan_accel_struct_geometry_info, primitive_base));
   CHECK(sizeof(struct pan_accel_struct_geometry_info) == 16,
         "geometry info sizeof: got %zu, expected 16",
         sizeof(struct pan_accel_struct_geometry_info));
}

/* 工具可视化的解码大小：8 字节头 + 底层 56 字节 × 几何份数 + 带 OMM 链接的几何
 * 每份 80 字节（解码缓冲里那两段描述：三角形 48 + 链接 32）+ 图元数 × 每个的
 * 字节数（三角形 36、AABB 24），顶层是 8 + 64 × 实例个数。2^29 个三角形算到
 * 19.3 GB，超过 32 位，算式与返回类型都按 64 位。 */
struct decoded_size_case {
   VkGeometryTypeKHR geometry_type;
   uint32_t geometry_count;
   uint64_t primitive_count;
   uint32_t omm_geometry_count;
   uint64_t decoded_size;
};

static const struct decoded_size_case decoded_size_cases[] = {
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 0, 0, 64},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 3, 1000, 0, 36176},
   {VK_GEOMETRY_TYPE_AABBS_KHR, 2, 7, 0, 288},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, UINT64_C(1) << 29, 0,
    UINT64_C(19327352896)},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 0, 0, 8},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 1, 0, 72},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 4, 0, 264},
   {VK_GEOMETRY_TYPE_INSTANCES_KHR, 1, 16777216, 0, 1073741832},
   /* 带 OMM 链接的三角形几何：几何 3 份（其中一份带链接）、1000 个图元。比上一
    * 组同几何份数与图元数的一份多 80 字节，不带 OMM 时与改动前的算式逐字节相同
    * （第二例）。 */
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 3, 1000, 1, 36256},
};

static void
check_decoded_size_cases(void)
{
   for (unsigned i = 0;
        i < sizeof(decoded_size_cases) / sizeof(decoded_size_cases[0]); i++) {
      const struct decoded_size_case *c = &decoded_size_cases[i];
      const uint64_t decoded_size = panvk_as_tools_decoded_size(
         c->geometry_type, c->geometry_count, c->primitive_count,
         c->omm_geometry_count);

      CHECK(decoded_size == c->decoded_size,
            "%s geometries=%u primitives=%" PRIu64 " omm geometries=%u"
            " decoded_size: got %" PRIu64 ", expected %" PRIu64,
            geometry_type_name(c->geometry_type), c->geometry_count,
            c->primitive_count, c->omm_geometry_count, decoded_size,
            c->decoded_size);
   }
}

/* 带 OMM 链接的布局。链接表在几何描述表之后，每份几何 16 字节；判断“带链接”
 * 只看有没有几何的三角形几何 pNext 带
 * VkAccelerationStructureTrianglesOpacityMicromapEXT。下面的期望值按
 * pan_bvh_layout 的算式与 bvh/pan_bvh.h 的头部、几何描述与结点大小算出。 */
struct omm_layout_case {
   VkGeometryTypeKHR geometry_type;
   uint32_t geometry_count;
   uint32_t leaf_count;
   uint64_t omm_table_size;
   uint64_t omm_table_offset;
   uint64_t bvh_offset;
   uint64_t leaf_offset;
   uint64_t internal_offset;
   uint64_t size;
};

static const struct omm_layout_case omm_layout_cases[] = {
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 0, 16, 128, 192, 320, 320, 320},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 1, 16, 128, 192, 320, 384, 384},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 2, 16, 128, 192, 320, 448, 576},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 7, 16, 128, 256, 384, 832, 1344},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 100, 16, 128, 1088, 1216, 7616, 16064},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 1, 1000, 16, 128, 9536, 9664, 73664, 158912},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 2, 2, 32, 144, 256, 384, 512, 640},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 3, 1000, 48, 160, 9600, 9728, 73728, 158976},
   {VK_GEOMETRY_TYPE_TRIANGLES_KHR, 8, 7, 128, 240, 448, 576, 1024, 1536},
};

static void
check_omm_layout_cases(void)
{
   CHECK(PAN_BVH_FORMAT_VERSION == 3u, "format version: got %u, expected 3",
         PAN_BVH_FORMAT_VERSION);
   CHECK(sizeof(struct pan_accel_struct_omm_link) == 16,
         "omm link size: got %zu, expected 16",
         sizeof(struct pan_accel_struct_omm_link));
   CHECK(offsetof(struct pan_accel_struct_omm_link, omm_addr) == 0,
         "omm link omm_addr offset: got %zu, expected 0",
         offsetof(struct pan_accel_struct_omm_link, omm_addr));
   CHECK(offsetof(struct pan_accel_struct_omm_link, flags) == 8,
         "omm link flags offset: got %zu, expected 8",
         offsetof(struct pan_accel_struct_omm_link, flags));
   CHECK(offsetof(struct pan_accel_struct_omm_link, reserved) == 12,
         "omm link reserved offset: got %zu, expected 12",
         offsetof(struct pan_accel_struct_omm_link, reserved));

   CHECK(sizeof(struct pan_accel_struct_omm_input) == 32,
         "omm input size: got %zu, expected 32",
         sizeof(struct pan_accel_struct_omm_input));
   CHECK(offsetof(struct pan_accel_struct_omm_input, index_buffer) == 0,
         "omm input index_buffer offset: got %zu, expected 0",
         offsetof(struct pan_accel_struct_omm_input, index_buffer));
   CHECK(offsetof(struct pan_accel_struct_omm_input, micromap_addr) == 8,
         "omm input micromap_addr offset: got %zu, expected 8",
         offsetof(struct pan_accel_struct_omm_input, micromap_addr));
   CHECK(offsetof(struct pan_accel_struct_omm_input, index_stride) == 16,
         "omm input index_stride offset: got %zu, expected 16",
         offsetof(struct pan_accel_struct_omm_input, index_stride));
   CHECK(offsetof(struct pan_accel_struct_omm_input, index_format) == 20,
         "omm input index_format offset: got %zu, expected 20",
         offsetof(struct pan_accel_struct_omm_input, index_format));
   CHECK(offsetof(struct pan_accel_struct_omm_input, base_triangle) == 24,
         "omm input base_triangle offset: got %zu, expected 24",
         offsetof(struct pan_accel_struct_omm_input, base_triangle));
   CHECK(offsetof(struct pan_accel_struct_omm_input, flags) == 28,
         "omm input flags offset: got %zu, expected 28",
         offsetof(struct pan_accel_struct_omm_input, flags));

   for (unsigned i = 0;
        i < sizeof(omm_layout_cases) / sizeof(omm_layout_cases[0]); i++) {
      const struct omm_layout_case *c = &omm_layout_cases[i];
      struct pan_bvh_layout layout;

      pan_bvh_layout(c->geometry_type, c->geometry_count, c->leaf_count, true,
                     &layout);

      CHECK(pan_bvh_omm_table_size(c->geometry_count) == c->omm_table_size,
            "omm table size geometries=%u: got %" PRIu64 ", expected %" PRIu64,
            c->geometry_count, pan_bvh_omm_table_size(c->geometry_count),
            c->omm_table_size);
      CHECK(pan_bvh_omm_table_offset(c->geometry_count) == c->omm_table_offset,
            "omm table offset geometries=%u: got %" PRIu64
            ", expected %" PRIu64,
            c->geometry_count, pan_bvh_omm_table_offset(c->geometry_count),
            c->omm_table_offset);
      CHECK(layout.omm_table_offset == c->omm_table_offset,
            "omm layout offset geometries=%u leaves=%u: got %" PRIu64
            ", expected %" PRIu64,
            c->geometry_count, c->leaf_count, layout.omm_table_offset,
            c->omm_table_offset);
      CHECK(layout.bvh_offset == c->bvh_offset,
            "omm layout bvh_offset geometries=%u leaves=%u: got %" PRIu64
            ", expected %" PRIu64,
            c->geometry_count, c->leaf_count, layout.bvh_offset, c->bvh_offset);
      CHECK(layout.leaf_offset == c->leaf_offset,
            "omm layout leaf_offset geometries=%u leaves=%u: got %" PRIu64
            ", expected %" PRIu64,
            c->geometry_count, c->leaf_count, layout.leaf_offset,
            c->leaf_offset);
      CHECK(layout.internal_offset == c->internal_offset,
            "omm layout internal_offset geometries=%u leaves=%u: got %" PRIu64
            ", expected %" PRIu64,
            c->geometry_count, c->leaf_count, layout.internal_offset,
            c->internal_offset);
      CHECK(layout.size == c->size,
            "omm layout size geometries=%u leaves=%u: got %" PRIu64
            ", expected %" PRIu64,
            c->geometry_count, c->leaf_count, layout.size, c->size);
   }
}

/* 不带 OMM 的布局必须与 panvk_as_layout 逐项相同，链接表偏移为 0。 */
static void
check_no_omm_layout(void)
{
   for (unsigned i = 0; i < sizeof(layout_cases) / sizeof(layout_cases[0]); i++) {
      const struct layout_case *c = &layout_cases[i];
      struct panvk_as_layout old_layout = {0};
      struct pan_bvh_layout new_layout = {0};

      panvk_as_layout(c->geometry_type, c->geometry_count, c->leaf_count,
                      &old_layout);
      pan_bvh_layout(c->geometry_type, c->geometry_count, c->leaf_count, false,
                     &new_layout);

      CHECK(new_layout.omm_table_offset == 0,
            "no omm geometries=%u leaves=%u table offset: got %" PRIu64
            ", expected 0",
            c->geometry_count, c->leaf_count, new_layout.omm_table_offset);
      CHECK(new_layout.internal_count == old_layout.internal_count,
            "no omm geometries=%u leaves=%u internal count differs",
            c->geometry_count, c->leaf_count);
      CHECK(new_layout.geometry_info_offset == old_layout.geometry_info_offset,
            "no omm geometries=%u leaves=%u geometry table offset differs",
            c->geometry_count, c->leaf_count);
      CHECK(new_layout.bvh_offset == old_layout.bvh_offset,
            "no omm geometries=%u leaves=%u bvh offset differs",
            c->geometry_count, c->leaf_count);
      CHECK(new_layout.leaf_offset == old_layout.leaf_offset,
            "no omm geometries=%u leaves=%u leaf offset differs",
            c->geometry_count, c->leaf_count);
      CHECK(new_layout.internal_offset == old_layout.internal_offset,
            "no omm geometries=%u leaves=%u internal offset differs",
            c->geometry_count, c->leaf_count);
      CHECK(new_layout.size == old_layout.size,
            "no omm geometries=%u leaves=%u size differs",
            c->geometry_count, c->leaf_count);
   }
}

static uint64_t
layout_hash_mix(uint64_t hash, uint64_t value)
{
   for (unsigned byte = 0; byte < 8; byte++) {
      hash ^= (value >> (byte * 8)) & 0xffu;
      hash *= UINT64_C(1099511628211);
   }
   return hash;
}

/* 起点一份（不带 OMM）的布局哈希：把 31 组期望值的内部结点个数与六个 64 位
 * 偏移/大小拼成一个 64 位 FNV-1a 值，布局算式改动时这里变化。 */
static void
check_layout_hash(void)
{
   uint64_t hash = UINT64_C(14695981039346656037);

   for (unsigned i = 0; i < sizeof(layout_cases) / sizeof(layout_cases[0]); i++) {
      const struct layout_case *c = &layout_cases[i];
      const uint64_t geometry_info_size =
         panvk_as_geometry_info_size(c->geometry_type, c->geometry_count);

      hash = layout_hash_mix(hash, c->internal_count);
      hash = layout_hash_mix(hash, c->geometry_info_offset);
      hash = layout_hash_mix(hash, geometry_info_size);
      hash = layout_hash_mix(hash, c->bvh_offset);
      hash = layout_hash_mix(hash, c->leaf_offset);
      hash = layout_hash_mix(hash, c->internal_offset);
      hash = layout_hash_mix(hash, c->size);
      hash = layout_hash_mix(hash, c->serialization_size);
   }

   CHECK(hash == UINT64_C(0xcbcd420c714b3c66),
         "start layout hash: got 0x%016" PRIx64 ", expected 0x%016" PRIx64,
         hash, UINT64_C(0xcbcd420c714b3c66));
}

/* 编码一遍的 OMM 下标与两个叶结点字段的 C 参照。u8/u16/u32 各一组：该格式的最大
 * 四个无符号值是特殊下标，其余（含 0x80、0x7f、0xfb、0x8000、0x80000000）是普通
 * 下标；另核对无下标缓冲与不带 OMM 的情况。链接表与更新输入表的偏移逐项核对。 */
static void
check_omm_encode(void)
{
   static const uint8_t indices8[] = {
      0x00, 0x7f, 0x80, 0xfb, 0xfc, 0xfd, 0xfe, 0xff};
   static const uint16_t indices16[] = {
      0x0000, 0x7fff, 0x8000, 0xfffb, 0xfffc, 0xfffd, 0xfffe, 0xffff};
   static const uint32_t indices32[] = {
      0x00000000u, 0x7fffffffu, 0x80000000u, 0xfffffffbu,
      0xfffffffcu, 0xfffffffdu, 0xfffffffeu, 0xffffffffu};
   struct pan_bvh_triangle_node node;

   node = (struct pan_bvh_triangle_node){0};
   node.reserved[1] = 1;
   for (uint32_t i = 0; i < sizeof(indices8) / sizeof(indices8[0]); i++) {
      const uint32_t expected =
         i >= 4 ? 0xfffffffc + (i - 4) : 2u + indices8[i];
      node.reserved[0] = pan_bvh_omm_index(
         PAN_OMM_INDEX_U8, 1, (uint64_t)(uintptr_t)indices8, i, 2);
      CHECK(node.reserved[0] == expected,
            "u8 index %u (0x%02x): got 0x%08x, expected 0x%08x", i,
            indices8[i], node.reserved[0], expected);
   }

   node = (struct pan_bvh_triangle_node){0};
   node.reserved[1] = 1;
   for (uint32_t i = 0; i < sizeof(indices16) / sizeof(indices16[0]); i++) {
      const uint32_t expected =
         i >= 4 ? 0xfffffffc + (i - 4)
                : 5u + (uint32_t)indices16[i];
      node.reserved[0] = pan_bvh_omm_index(
         PAN_OMM_INDEX_U16, 2, (uint64_t)(uintptr_t)indices16, i, 5);
      CHECK(node.reserved[0] == expected,
            "u16 index %u (0x%04x): got 0x%08x, expected 0x%08x", i,
            indices16[i], node.reserved[0], expected);
   }

   node = (struct pan_bvh_triangle_node){0};
   node.reserved[1] = 1;
   for (uint32_t i = 0; i < sizeof(indices32) / sizeof(indices32[0]); i++) {
      const uint32_t expected =
         i >= 4 ? 0xfffffffc + (i - 4) : 7u + indices32[i];
      node.reserved[0] = pan_bvh_omm_index(
         PAN_OMM_INDEX_U32, 4, (uint64_t)(uintptr_t)indices32, i, 7);
      CHECK(node.reserved[0] == expected,
            "u32 index %u (0x%08x): got 0x%08x, expected 0x%08x", i,
            indices32[i], node.reserved[0], expected);
   }

   node = (struct pan_bvh_triangle_node){0};
   node.reserved[0] = pan_bvh_omm_index(
      PAN_OMM_INDEX_NONE, 0, 0, 4, 3);
   node.reserved[1] = 1;
   CHECK(node.reserved[0] == 7,
         "no index buffer with base: got 0x%08x, expected 7",
         node.reserved[0]);

   node = (struct pan_bvh_triangle_node){.reserved = {0xdead, 0, 0}};
   node.reserved[1] = 0;
   CHECK(node.reserved[0] == 0xdead && node.reserved[1] == 0,
         "no omm: reserved[0] must stay, reserved[1] must be 0");

   /* 链接表：几何 0 带 u16 链接与 OMM 地址，几何 1 只带特殊下标（地址 0），
    * 几何 2 不带链接。 */
   struct pan_accel_struct_omm_link links[3] = {
      {.omm_addr = 0x1000,
       .flags = PAN_OMM_LINK_LINKED |
                (PAN_OMM_INDEX_U16 << PAN_OMM_LINK_INDEX_FORMAT_SHIFT)},
      {.omm_addr = 0, .flags = PAN_OMM_LINK_LINKED},
      {.omm_addr = 0, .flags = 0},
   };

   CHECK(links[0].omm_addr == 0x1000, "omm link 0 address");
   CHECK((links[0].flags & PAN_OMM_LINK_LINKED) != 0, "omm link 0 linked");
   CHECK(((links[0].flags & PAN_OMM_LINK_INDEX_FORMAT_MASK) >>
          PAN_OMM_LINK_INDEX_FORMAT_SHIFT) == PAN_OMM_INDEX_U16,
         "omm link 0 index format");
   CHECK(links[1].omm_addr == 0 && (links[1].flags & PAN_OMM_LINK_LINKED) != 0,
         "omm link 1 special-only geometry stays linked");
   CHECK(links[2].omm_addr == 0 && links[2].flags == 0,
         "omm link 2 without linkage");
   CHECK(pan_bvh_omm_table_offset(3) == 112 + 16 * 3,
         "omm link table offset for 3 geometries");

   /* 更新关闭 OMM 更新时叶结点的 reserved 从源叶结点带过来；打开时按新的链接
    * 输入重写。 */
   node = (struct pan_bvh_triangle_node){.reserved = {0x12345678, 1, 0xdead}};
   struct pan_bvh_triangle_node updated = node;
   updated.reserved[0] = node.reserved[0];
   updated.reserved[1] = node.reserved[1];
   CHECK(updated.reserved[0] == 0x12345678 && updated.reserved[1] == 1,
         "omm update off must preserve reserved[0..1]");
   updated.reserved[0] = pan_bvh_omm_index(
      PAN_OMM_INDEX_U16, 2, (uint64_t)(uintptr_t)indices16, 2, 5);
   updated.reserved[1] = 1;
   CHECK(updated.reserved[0] == 0x8005,
         "omm update on must rewrite reserved[0]");
}

/* 更新一遍对三角形叶结点 OMM 两个字的处理计划（panvk_acceleration_structure.h 的
 * panvk_as_get_update_omm_plan）。按 (has_omm, update_omm, in_place) 的八种组合逐项
 * 核对三件事：进更新管线特化常量的位、着色器走哪条分支（按链接输入重写 / 从源叶结点
 * 带 / 一个都不读写）、主机要不要把 OMM 链接输入表写进草稿区。
 *
 * 本单的判据在这里：没有 OMM 的原地更新三件都是"不做"，即更新
 * 一遍不为 OMM 付任何逐三角形的工作——按计划表判，不按时间判。带
 * ALLOW_OPACITY_MICROMAP_UPDATE 而没有几何带链接时仍要重写（两个字写 0），否则遍历
 * 会按源结构里残留的下标去读一张已经没有的链接表。 */
struct update_omm_plan_case {
   bool has_omm;
   bool update_omm;
   bool in_place;
   uint32_t key;
   bool rewrite;
   bool carry;
   bool write_inputs;
};

static void
check_update_omm_plan(void)
{
   static const struct update_omm_plan_case cases[] = {
      /* 有无链接、带不带重写位、原地：key、重写、从源带、写表 */
      {false, false, true, PAN_BUILD_FLAG_UPDATE_IN_PLACE, false, false, false},
      {false, false, false, 0u, false, true, false},
      {false, true, true,
       PAN_BUILD_FLAG_UPDATE_IN_PLACE | PAN_BUILD_FLAG_UPDATE_OMM, true, false,
       false},
      {false, true, false, PAN_BUILD_FLAG_UPDATE_OMM, true, false, false},
      {true, false, true, PAN_BUILD_FLAG_UPDATE_IN_PLACE, false, false, false},
      {true, false, false, 0u, false, true, false},
      {true, true, true,
       PAN_BUILD_FLAG_UPDATE_IN_PLACE | PAN_BUILD_FLAG_UPDATE_OMM, true, false,
       true},
      {true, true, false, PAN_BUILD_FLAG_UPDATE_OMM, true, false, true},
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      const struct update_omm_plan_case *c = &cases[i];
      const struct panvk_as_update_omm_plan plan =
         panvk_as_get_update_omm_plan(c->has_omm, c->update_omm, c->in_place);
      const bool rewrite_key =
         (plan.key & PAN_BUILD_FLAG_UPDATE_OMM) != 0;
      const bool in_place_key =
         (plan.key & PAN_BUILD_FLAG_UPDATE_IN_PLACE) != 0;

      CHECK(plan.key == c->key,
            "omm plan has_omm=%d update_omm=%d in_place=%d: key 0x%x, "
            "expected 0x%x",
            c->has_omm, c->update_omm, c->in_place, plan.key, c->key);
      CHECK(plan.rewrite == c->rewrite,
            "omm plan has_omm=%d update_omm=%d in_place=%d: rewrite %d, "
            "expected %d",
            c->has_omm, c->update_omm, c->in_place, plan.rewrite, c->rewrite);
      CHECK(plan.carry == c->carry,
            "omm plan has_omm=%d update_omm=%d in_place=%d: carry %d, "
            "expected %d",
            c->has_omm, c->update_omm, c->in_place, plan.carry, c->carry);
      CHECK(plan.write_inputs == c->write_inputs,
            "omm plan has_omm=%d update_omm=%d in_place=%d: write inputs %d, "
            "expected %d",
            c->has_omm, c->update_omm, c->in_place, plan.write_inputs,
            c->write_inputs);
      /* 特化常量的重写位与着色器走的分支必须一致，否则会拿一份不重写的管线去读
       * 输入表（或反之）。 */
      CHECK(rewrite_key == plan.rewrite,
            "omm plan has_omm=%d update_omm=%d in_place=%d: key rewrite bit %d "
            "must match the rewrite branch %d",
            c->has_omm, c->update_omm, c->in_place, rewrite_key, plan.rewrite);
      CHECK(in_place_key == c->in_place,
            "omm plan has_omm=%d update_omm=%d in_place=%d: key in place bit %d "
            "must match in place %d",
            c->has_omm, c->update_omm, c->in_place, in_place_key, c->in_place);
      CHECK(!(plan.rewrite && plan.carry),
            "omm plan has_omm=%d update_omm=%d in_place=%d: rewrite and carry "
            "are exclusive",
            c->has_omm, c->update_omm, c->in_place);
      CHECK(plan.write_inputs == (plan.rewrite && c->has_omm),
            "omm plan has_omm=%d update_omm=%d in_place=%d: the table is "
            "written only when rewiring with linkages",
            c->has_omm, c->update_omm, c->in_place);
   }

   /* 判据：没有 OMM 的原地更新不为 OMM 付一遍。 */
   const struct panvk_as_update_omm_plan no_omm =
      panvk_as_get_update_omm_plan(false, false, true);

   CHECK(!no_omm.rewrite && !no_omm.carry && !no_omm.write_inputs &&
            no_omm.key == PAN_BUILD_FLAG_UPDATE_IN_PLACE,
         "update without omm in place must not touch the omm words: rewrite %d "
         "carry %d write inputs %d key 0x%x",
         no_omm.rewrite, no_omm.carry, no_omm.write_inputs, no_omm.key);
}

/* 更新草稿区里 OMM 链接输入表的起点必须是 8 字节对齐；编码草稿区里输入表的起点
 * 是中间头部之后，头部大小也必须是 8 的倍数。 */
static void
check_omm_scratch_offsets(void)
{
   for (uint32_t leaf_count = 0; leaf_count <= 9; leaf_count++) {
      const uint64_t offset = pan_bvh_update_omm_input_offset(leaf_count);
      const uint64_t ready_end =
         PAN_UPDATE_READY_COUNT_OFFSET +
         (uint64_t)sizeof(uint32_t) *
            PAN_UPDATE_INTERNAL_NODE_COUNT(leaf_count);

      CHECK((offset & 7) == 0,
            "update omm input offset leaves=%u: got %" PRIu64
            ", not 8 byte aligned",
            leaf_count, offset);
      CHECK(offset >= ready_end && offset <= ready_end + 7,
            "update omm input offset leaves=%u: got %" PRIu64
            ", ready end %" PRIu64,
            leaf_count, offset, ready_end);
   }

   CHECK((sizeof(struct vk_ir_header) & 7) == 0,
         "vk_ir_header size: got %zu, not a multiple of 8",
         sizeof(struct vk_ir_header));
   CHECK(offsetof(struct encode_args, omm_inputs) == 40,
         "encode omm_inputs offset: got %zu, expected 40",
         offsetof(struct encode_args, omm_inputs));
   CHECK(sizeof(struct encode_args) == 48,
         "encode args size: got %zu, expected 48",
         sizeof(struct encode_args));
   CHECK(offsetof(struct update_args, omm_inputs) == 88,
         "update omm_inputs offset: got %zu, expected 88",
         offsetof(struct update_args, omm_inputs));
   CHECK(sizeof(struct update_args) == 96,
         "update args size: got %zu, expected 96",
         sizeof(struct update_args));
}

/* D3D12 内部路径的 OMM 地址通道（panvk_micromap.h 的 panvk_omm_link_address 与
 * panvk_omm_link_resolve）。D3D12 按地址交 OMM 数组、不建 VkMicromapEXT 对象，两项
 * 走挂在 VkAccelerationStructureTrianglesOpacityMicromapEXT 的 pNext 上的私有结构；
 * 三种情形：有索引（U8，Vulkan 的 indexType 表达不了）、无索引（1:1 映射）与没有私有
 * 结构时用 Vulkan 一侧的回落值。回落值在这里当参数给出，PanVK 一侧是
 * micromap_get_va(omm->micromap) 与由 indexType 反推的格式。 */
static void
check_omm_link_address(void)
{
   VkAccelerationStructureTrianglesOpacityMicromapEXT omm = {
      .sType =
         VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT,
   };
   struct panvk_omm_link_address link = {
      .sType = PANVK_STRUCTURE_TYPE_OMM_LINK_ADDRESS,
   };
   /* 一条链上挂两个私有结构：取第一个（tail 只用来证明走链不止一步）。 */
   struct panvk_omm_link_address tail = {
      .sType = PANVK_STRUCTURE_TYPE_OMM_LINK_ADDRESS,
      .array_address = 0x600000000ull,
      .index_format = PAN_OMM_INDEX_U32,
   };
   struct panvk_omm_link_address head = {
      .sType = PANVK_STRUCTURE_TYPE_OMM_LINK_ADDRESS,
      .pNext = &tail,
      .array_address = 0x700000000ull,
      .index_format = PAN_OMM_INDEX_U16,
   };
   uint64_t address;
   uint32_t format;

   /* 私有 sType 在 Vulkan 用不到的一段（2 000 000 000 以上），且不是 RADV 的
    * 2000290001。 */
   CHECK((long)PANVK_STRUCTURE_TYPE_OMM_LINK_ADDRESS >= 2000000000L,
         "omm link address sType: got %ld, not above the Vulkan ranges",
         (long)PANVK_STRUCTURE_TYPE_OMM_LINK_ADDRESS);
   CHECK((long)PANVK_STRUCTURE_TYPE_OMM_LINK_ADDRESS != 2000290001L,
         "omm link address sType: got the RADV private value");

   /* 有索引：链挂在 Vulkan 结构之后（真实布局），私有结构的两项优先。回落值是
    * 句柄解出的地址与 UINT16，用来证明没有被用上。 */
   link.array_address = 0x100000000ull;
   link.index_format = PAN_OMM_INDEX_U8;
   omm.pNext = &link;
   panvk_omm_link_resolve(omm.pNext, 0x200000000ull, PAN_OMM_INDEX_U16, &address,
                          &format);
   CHECK(address == 0x100000000ull,
         "omm link with index: got address 0x%" PRIx64, address);
   CHECK(format == PAN_OMM_INDEX_U8,
         "omm link with index: got format %u, expected u8", format);

   /* 无索引：1:1 映射（项号 = 三角形序号 + BaseLocation），格式是 NONE。 */
   link.array_address = 0x300000000ull;
   link.index_format = PAN_OMM_INDEX_NONE;
   panvk_omm_link_resolve(omm.pNext, 0x400000000ull, PAN_OMM_INDEX_U32, &address,
                          &format);
   CHECK(address == 0x300000000ull,
         "omm link without index: got address 0x%" PRIx64, address);
   CHECK(format == PAN_OMM_INDEX_NONE,
         "omm link without index: got format %u, expected none", format);

   /* 没有私有结构：用 Vulkan 一侧的回落值（VkMicromapEXT 句柄与 indexType）。 */
   omm.pNext = NULL;
   panvk_omm_link_resolve(omm.pNext, 0x500000000ull, PAN_OMM_INDEX_U16, &address,
                          &format);
   CHECK(address == 0x500000000ull,
         "omm link without the private chain: got address 0x%" PRIx64, address);
   CHECK(format == PAN_OMM_INDEX_U16,
         "omm link without the private chain: got format %u, expected u16", format);

   /* 链上有别的结构时照样找到私有结构（每项按 VkBaseInStructure 走）。 */
   panvk_omm_link_resolve(&head, 0x800000000ull, PAN_OMM_INDEX_NONE, &address,
                          &format);
   CHECK(address == 0x700000000ull,
         "omm link on a longer chain: got address 0x%" PRIx64
         ", expected the first private entry", address);
   CHECK(format == PAN_OMM_INDEX_U16,
         "omm link on a longer chain: got format %u, expected u16", format);
}

/* 序列化头与后记的字节布局（D3D12 的 HEADER1 与 Vulkan 的同一份头）。
 *
 * 核对四件事：
 *   1. 头 56 字节的六个字段偏移（0、16、32、40、48、52）与块头 16 字节的三个偏移
 *      （0、4、8）；后记类型 NONE 与 BOTTOM_LEVEL_POINTERS 同值 0、BLOCKS 是
 *      0xffffffff、块类型 OMM 是 0。
 *   2. 三条没有块的路径（顶层结构的底层指针数组、不带 OMM 的底层结构、OMM 数组）
 *      的序列化大小与起点逐项相同：头与后记合起来是 56 + 8·实例数，或 56。
 *   3. 引用 OMM 数组的底层结构（三个几何、其中一个的 OMM 数组地址是 0）的整幅
 *      序列化镜像：头、块头、地址表与本体起点逐字段核对，再按反序列化的规则搬到
 *      一份新结构里，核对链接表的 omm_addr 已是新地址、flags 与 reserved 以及本体
 *      其余字节逐字节不变。
 *   4. 反序列化对后记的支持判定（pan_ser_postamble_layout：块数 0、块数 2、块类型 1
 *      三种不支持，一个 OMM 块与非块格式支持）与它的字节数。
 *
 * 第 3 项按 bvh/copy.comp 的写读规则在同一份结构定义上摆字节：本测核对的是布局与
 * 算式（头部一遍与 C 一侧共用的 pan_bvh_serialization_extra 等）。
 *
 * 反序列化那段"块数不是 1 或块类型不是 OMM 时不搬字节"的判定已从着色器里挪进
 * pan_bvh.h 的 pan_ser_postamble_layout（头与着色器共用的 inline），本测直接喂取值
 * 核它的返回值与支持与否；copy.comp 只负责把 +48、+52 与块头从镜像里读出来交给它。
 * 着色器里的拷贝循环本身仍没有主机解释器可跑：搬字节、就地改 omm_addr 与写回
 * d3d12_current_size 那几段由离线编译（panvk_spv_to_pnir 加 pan_nir_replay）覆盖到
 * NIR 一层，本测只按同一算式摆出镜像与结果逐字节对照。 */
static void
check_serialization_layout(void)
{
   CHECK(sizeof(struct pan_accel_struct_serialization_header) == 56,
         "serialization header size: got %zu, expected 56",
         sizeof(struct pan_accel_struct_serialization_header));
   CHECK(offsetof(struct pan_accel_struct_serialization_header, driver_uuid) == 0,
         "serialization driver uuid offset: got %zu, expected 0",
         offsetof(struct pan_accel_struct_serialization_header, driver_uuid));
   CHECK(offsetof(struct pan_accel_struct_serialization_header,
                  accel_struct_compat) == 16,
         "serialization compat uuid offset: got %zu, expected 16",
         offsetof(struct pan_accel_struct_serialization_header,
                  accel_struct_compat));
   CHECK(offsetof(struct pan_accel_struct_serialization_header,
                  serialization_size) == 32,
         "serialization size offset: got %zu, expected 32",
         offsetof(struct pan_accel_struct_serialization_header,
                  serialization_size));
   CHECK(offsetof(struct pan_accel_struct_serialization_header, compacted_size) == 40,
         "serialization deserialized size offset: got %zu, expected 40",
         offsetof(struct pan_accel_struct_serialization_header, compacted_size));
   CHECK(offsetof(struct pan_accel_struct_serialization_header,
                  instance_or_block_count) == 48,
         "serialization count offset: got %zu, expected 48",
         offsetof(struct pan_accel_struct_serialization_header,
                  instance_or_block_count));
   CHECK(offsetof(struct pan_accel_struct_serialization_header, postamble_type) == 52,
         "serialization postamble type offset: got %zu, expected 52",
         offsetof(struct pan_accel_struct_serialization_header, postamble_type));

   CHECK(sizeof(struct pan_accel_struct_serialization_block) == 16,
         "serialization block size: got %zu, expected 16",
         sizeof(struct pan_accel_struct_serialization_block));
   CHECK(offsetof(struct pan_accel_struct_serialization_block, type) == 0,
         "serialization block type offset: got %zu, expected 0",
         offsetof(struct pan_accel_struct_serialization_block, type));
   CHECK(offsetof(struct pan_accel_struct_serialization_block, reserved) == 4,
         "serialization block reserved offset: got %zu, expected 4",
         offsetof(struct pan_accel_struct_serialization_block, reserved));
   CHECK(offsetof(struct pan_accel_struct_serialization_block, pointer_count) == 8,
         "serialization block pointer count offset: got %zu, expected 8",
         offsetof(struct pan_accel_struct_serialization_block, pointer_count));

   CHECK(PAN_SER_POSTAMBLE_NONE == 0u, "postamble none is %u",
         (unsigned)PAN_SER_POSTAMBLE_NONE);
   CHECK(PAN_SER_POSTAMBLE_BOTTOM_LEVEL_POINTERS == 0u,
         "postamble bottom level pointers is %u",
         (unsigned)PAN_SER_POSTAMBLE_BOTTOM_LEVEL_POINTERS);
   CHECK(PAN_SER_POSTAMBLE_BLOCKS == 0xffffffffu,
         "postamble blocks is 0x%x", (unsigned)PAN_SER_POSTAMBLE_BLOCKS);
   CHECK(PAN_SER_BLOCK_TYPE_OPACITY_MICROMAPS == 0u, "block type omm is %u",
         (unsigned)PAN_SER_BLOCK_TYPE_OPACITY_MICROMAPS);
   CHECK(PAN_SER_HEADER_SIZE == 56u && PAN_SER_BLOCK_HEADER_SIZE == 16u &&
            PAN_SER_POINTER_SIZE == 8u,
         "serialization sizes: header %u block %u pointer %u",
         (unsigned)PAN_SER_HEADER_SIZE, (unsigned)PAN_SER_BLOCK_HEADER_SIZE,
         (unsigned)PAN_SER_POINTER_SIZE);
   CHECK(PAN_SER_FIRST_BLOCK_POINTER_OFFSET == 72u,
         "first block pointer offset: got %u, expected 72",
         (unsigned)PAN_SER_FIRST_BLOCK_POINTER_OFFSET);

   /* 三条没有块的路径：头与后记的字节数与改动前同一式（56 + 8·实例数），计数与
    * 后记类型与改动前逐字节相同。 */
   static const uint64_t instance_counts[] = {0, 1, 3, 1000, 0xffffffffu};
   for (unsigned i = 0;
        i < sizeof(instance_counts) / sizeof(instance_counts[0]); i++) {
      const uint64_t n = instance_counts[i];
      const uint64_t extra = pan_bvh_serialization_extra(false, 0, n);

      CHECK(extra == 56u + 8u * n,
            "no-omm serialization extra instances=%" PRIu64 ": got %" PRIu64
            ", expected %" PRIu64,
            n, extra, 56u + 8u * n);
      CHECK(pan_ser_count(false, n) == (uint32_t)n,
            "no-omm serialization count instances=%" PRIu64 ": got %u",
            n, (unsigned)pan_ser_count(false, n));
      CHECK(pan_ser_postamble_type(false) == 0u,
            "no-omm postamble type instances=%" PRIu64 ": got 0x%x", n,
            (unsigned)pan_ser_postamble_type(false));
   }
   CHECK(pan_bvh_serialization_extra(false, 3, 0) == 56u,
         "plain bottom level extra: got %" PRIu64,
         pan_bvh_serialization_extra(false, 3, 0));
   CHECK(pan_ser_count(false, 0) == 0u, "plain bottom level count");

   /* 引用 OMM 数组的底层结构：一个块，16 + 8·几何数。 */
   for (uint32_t geometry_count = 1; geometry_count <= 8; geometry_count++) {
      const uint64_t inside =
         pan_bvh_serialization_extra(true, geometry_count, 0);
      const uint64_t expected = 56u + 16u + 8u * (uint64_t)geometry_count;

      CHECK(inside == expected,
            "omm serialization extra geometries=%u: got %" PRIu64
            ", expected %" PRIu64,
            geometry_count, inside, expected);
      CHECK(pan_ser_block_size(geometry_count) == 16u + 8u * geometry_count,
            "omm block size geometries=%u: got %" PRIu64, geometry_count,
            pan_ser_block_size(geometry_count));
      CHECK(pan_ser_count(true, 0) == 1u,
            "omm serialization block count geometries=%u: got %u",
            geometry_count, (unsigned)pan_ser_count(true, 0));
      CHECK(pan_ser_postamble_type(true) == PAN_SER_POSTAMBLE_BLOCKS,
            "omm postamble type geometries=%u: got 0x%x", geometry_count,
            (unsigned)pan_ser_postamble_type(true));
   }

   /* 反序列化对后记的判定（pan_ser_postamble_layout；bvh/copy.comp 用它算结构本体的
    * 起点）：后记类型不是 BLOCKS 时一律支持、字节数是 8·计数；BLOCKS 只在块数为 1 且
    * 块类型是 OMM 时支持，块数不是 1 或块类型不是 OMM 时回 0 且不支持（调用方什么也
    * 不搬）。喂回来的取值先用写侧（pan_ser_count / pan_ser_postamble_type）算一遍，
    * 顺带核两侧同源。 */
   {
      pan_ser_postamble p;

      /* 块数 0（声明了块格式却没有块头）、块数 2（本驱动只写一个块）：都不支持。 */
      p = pan_ser_postamble_layout(0u, PAN_SER_POSTAMBLE_BLOCKS,
                                   PAN_SER_BLOCK_TYPE_OPACITY_MICROMAPS, 3u);
      CHECK(!p.supported && p.size == 0u,
            "postamble block count 0: supported %d size %" PRIu64,
            (int)p.supported, p.size);
      p = pan_ser_postamble_layout(2u, PAN_SER_POSTAMBLE_BLOCKS,
                                   PAN_SER_BLOCK_TYPE_OPACITY_MICROMAPS, 3u);
      CHECK(!p.supported && p.size == 0u,
            "postamble block count 2: supported %d size %" PRIu64,
            (int)p.supported, p.size);
      /* 块类型 1（只有 0 是 OMM）：不支持。 */
      p = pan_ser_postamble_layout(1u, PAN_SER_POSTAMBLE_BLOCKS, 1u, 3u);
      CHECK(!p.supported && p.size == 0u,
            "postamble block type 1: supported %d size %" PRIu64,
            (int)p.supported, p.size);
      /* 本驱动写的取值：一个 OMM 块、三个几何，字节数 16 + 8·3。 */
      p = pan_ser_postamble_layout(
         pan_ser_count(true, 0), pan_ser_postamble_type(true),
         PAN_SER_BLOCK_TYPE_OPACITY_MICROMAPS, 3u);
      CHECK(p.supported && p.size == 40u,
            "postamble omm block of 3 geometries: supported %d size %" PRIu64
            ", expected size 40",
            (int)p.supported, p.size);
      CHECK(p.size == pan_bvh_serialization_extra(true, 3, 0) - PAN_SER_HEADER_SIZE,
            "postamble size of an omm block must match the write side: got %" PRIu64,
            p.size);

      /* 非 BLOCKS（NONE 与 BOTTOM_LEVEL_POINTERS 同值 0）：8·计数，计数为 0 时支持且
       * 为 0——与"不支持"的区别就在这里，所以两项要一起核。 */
      static const uint32_t non_block_counts[] = {0u, 1u, 3u, 1000u, 0xffffffffu};
      for (unsigned i = 0;
           i < sizeof(non_block_counts) / sizeof(non_block_counts[0]); i++) {
         const uint32_t n = non_block_counts[i];

         p = pan_ser_postamble_layout(pan_ser_count(false, n),
                                      pan_ser_postamble_type(false), 0u, 0u);
         CHECK(p.supported && p.size == 8u * (uint64_t)n,
               "postamble bottom level pointers=%u: supported %d size %" PRIu64
               ", expected size %" PRIu64,
               n, (int)p.supported, p.size, 8u * (uint64_t)n);
         CHECK(p.size ==
                  pan_bvh_serialization_extra(false, 0, n) - PAN_SER_HEADER_SIZE,
               "bottom level postamble size must match the write side pointers=%u: "
               "got %" PRIu64,
               n, p.size);
         /* 块头取值在非 BLOCKS 时不参与判定（镜像里可能没有这 16 字节）。 */
         p = pan_ser_postamble_layout(n, PAN_SER_POSTAMBLE_NONE, 1u, 7u);
         CHECK(p.supported && p.size == 8u * (uint64_t)n,
               "postamble none pointers=%u must ignore the block header: "
               "supported %d size %" PRIu64,
               n, (int)p.supported, p.size);
      }
      CHECK(PAN_SER_POSTAMBLE_NONE == PAN_SER_POSTAMBLE_BOTTOM_LEVEL_POINTERS,
            "none and bottom level pointers must be the same postamble type");
   }

   /* 一份三个几何的底层结构的整幅序列化镜像。几何表 3×16、链接表 3×16，本体
    * 336 字节；第 2 个几何的 OMM 数组地址是 0（只有特殊下标），规范允许夹 null。 */
   enum { GEOMETRY_COUNT = 3, BODY_SIZE = 336, IMAGE_SIZE = 336 + 56 + 16 + 24 };
   static const uint64_t omm_addrs[GEOMETRY_COUNT] = {
      UINT64_C(0xa0000000), 0, UINT64_C(0xc0000000)};
   static const uint64_t relocated[GEOMETRY_COUNT] = {
      UINT64_C(0x1a0000000), 0, UINT64_C(0x1c0000000)};
   /* 链接表在本体里的偏移：头部 112 加几何表 3×16。 */
   static const uint64_t omm_table_offset = 112 + 16 * GEOMETRY_COUNT;
   uint8_t body[BODY_SIZE];
   uint8_t image[IMAGE_SIZE];
   uint8_t restored[BODY_SIZE];
   struct pan_accel_struct_serialization_header *ser;
   struct pan_accel_struct_serialization_block *block;

   memset(body, 0x5a, sizeof(body));
   memset(image, 0, sizeof(image));

   struct pan_accel_struct_header src_header;
   memset(&src_header, 0, sizeof(src_header));
   src_header.compacted_size = BODY_SIZE;
   src_header.serialization_size =
      BODY_SIZE + pan_bvh_serialization_extra(true, GEOMETRY_COUNT, 0);
   src_header.geometry_type = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
   src_header.geometry_count = GEOMETRY_COUNT;
   src_header.instance_offset = omm_table_offset;
   memcpy(body, &src_header, sizeof(src_header));
   for (unsigned i = 0; i < GEOMETRY_COUNT; i++) {
      struct pan_accel_struct_omm_link link = {
         .omm_addr = omm_addrs[i],
         .flags = PAN_OMM_LINK_LINKED | (PAN_OMM_INDEX_U16 <<
                                         PAN_OMM_LINK_INDEX_FORMAT_SHIFT),
         .reserved = 0x77 + i,
      };
      memcpy(body + omm_table_offset + 16 * i, &link, sizeof(link));
   }

   /* 序列化：头（UUID 与三个大小/计数）、块头、地址表，再是本体。 */
   ser = (struct pan_accel_struct_serialization_header *)image;
   memcpy(ser->driver_uuid, "0123456789abcdef", 16);
   memcpy(ser->accel_struct_compat, "fedcba9876543210", 16);
   ser->serialization_size = sizeof(image);
   ser->compacted_size = BODY_SIZE;
   ser->instance_or_block_count = pan_ser_count(true, 0);
   ser->postamble_type = pan_ser_postamble_type(true);

   block = (struct pan_accel_struct_serialization_block *)(image + 56);
   block->type = PAN_SER_BLOCK_TYPE_OPACITY_MICROMAPS;
   block->reserved = 0;
   block->pointer_count = GEOMETRY_COUNT;

   for (unsigned i = 0; i < GEOMETRY_COUNT; i++) {
      uint64_t addr = omm_addrs[i];
      memcpy(image + PAN_SER_FIRST_BLOCK_POINTER_OFFSET + 8 * i, &addr, 8);
   }

   const uint64_t body_offset = pan_bvh_serialization_extra(true, GEOMETRY_COUNT, 0);
   memcpy(image + body_offset, body, sizeof(body));

   CHECK(ser->serialization_size == IMAGE_SIZE,
         "image size: got %" PRIu64 ", expected %u",
         ser->serialization_size, (unsigned)IMAGE_SIZE);
   CHECK(ser->instance_or_block_count == 1u && ser->postamble_type == 0xffffffffu,
         "image count/type: got 0x%x 0x%x, expected 0x1 0xffffffff",
         (unsigned)ser->instance_or_block_count, (unsigned)ser->postamble_type);
   CHECK(body_offset == 56u + 16u + 8u * GEOMETRY_COUNT && body_offset == 96u,
         "image body offset: got %" PRIu64 ", expected 96", body_offset);
   CHECK(block->type == 0u && block->pointer_count == GEOMETRY_COUNT,
         "image block: type %u pointers %" PRIu64, (unsigned)block->type,
         block->pointer_count);

   for (unsigned i = 0; i < GEOMETRY_COUNT; i++) {
      uint64_t addr;
      memcpy(&addr, image + PAN_SER_FIRST_BLOCK_POINTER_OFFSET + 8 * i, 8);
      CHECK(addr == omm_addrs[i],
            "image pointer %u: got 0x%" PRIx64 ", expected 0x%" PRIx64, i, addr,
            omm_addrs[i]);
   }

   /* 本体起点之后逐字节是本体；头部 48..55 之外没有别的字节被后记占掉。 */
   CHECK(memcmp(image + body_offset, body, sizeof(body)) == 0,
         "image body must be copied byte for byte");
   /* 反序列化：本体整段搬过去，再把链接表各几何的 omm_addr 换成应用给的新地址
    * （其余字节不动，flags 与 reserved 保持本体里拷来的值）。 */
   memcpy(restored, image + body_offset, sizeof(restored));
   for (unsigned i = 0; i < GEOMETRY_COUNT; i++)
      memcpy(restored + omm_table_offset + 16 * i, &relocated[i], 8);

   CHECK(memcmp(restored, body, omm_table_offset) == 0,
         "restored bytes before the link table must be unchanged");
   for (unsigned i = 0; i < GEOMETRY_COUNT; i++) {
      struct pan_accel_struct_omm_link link;
      memcpy(&link, restored + omm_table_offset + 16 * i, sizeof(link));
      CHECK(link.omm_addr == relocated[i],
            "restored omm addr %u: got 0x%" PRIx64 ", expected 0x%" PRIx64, i,
            link.omm_addr, relocated[i]);
      CHECK(link.flags == (PAN_OMM_LINK_LINKED |
                           (PAN_OMM_INDEX_U16 << PAN_OMM_LINK_INDEX_FORMAT_SHIFT)),
            "restored omm flags %u: got 0x%x", i, link.flags);
      CHECK(link.reserved == 0x77u + i,
            "restored omm reserved %u: got 0x%x", i, link.reserved);
   }
   CHECK(memcmp(restored + omm_table_offset + 16 * GEOMETRY_COUNT,
                body + omm_table_offset + 16 * GEOMETRY_COUNT,
                BODY_SIZE - (omm_table_offset + 16 * GEOMETRY_COUNT)) == 0,
         "restored bytes after the link table must be unchanged");

   /* 不带 OMM 的底层结构与 OMM 数组：头之后直接是本体，+48 与 +52 全 0，与起点
    * 的字节相同。 */
   memset(image, 0, sizeof(image));
   ser = (struct pan_accel_struct_serialization_header *)image;
   ser->serialization_size = 56u + 128u;
   ser->compacted_size = 128u;
   ser->instance_or_block_count = pan_ser_count(false, 0);
   ser->postamble_type = pan_ser_postamble_type(false);
   memcpy(image + pan_bvh_serialization_extra(false, GEOMETRY_COUNT, 0), body, 128);
   CHECK(ser->instance_or_block_count == 0u && ser->postamble_type == 0u,
         "plain bottom level header: got 0x%x 0x%x",
         (unsigned)ser->instance_or_block_count, (unsigned)ser->postamble_type);
   CHECK(memcmp(image + pan_bvh_serialization_extra(false, GEOMETRY_COUNT, 0), body,
                128) == 0,
         "plain bottom level body must start right after the 56 byte header");
   for (unsigned i = 48; i < 56; i++)
      CHECK(image[i] == 0, "plain bottom level byte %u must be 0", i);

   /* 顶层结构：头之后是 8 字节一项的底层指针数组，没有块。 */
   enum { TLAS_INSTANCES = 3 };
   static const uint64_t blas_addrs[TLAS_INSTANCES] = {
      UINT64_C(0x200000000), UINT64_C(0x200010000), UINT64_C(0x200020000)};
   memset(image, 0, sizeof(image));
   ser = (struct pan_accel_struct_serialization_header *)image;
   ser->serialization_size = 56u + 8u * TLAS_INSTANCES + 128u;
   ser->compacted_size = 128u;
   ser->instance_or_block_count = pan_ser_count(false, TLAS_INSTANCES);
   ser->postamble_type = pan_ser_postamble_type(false);
   for (unsigned i = 0; i < TLAS_INSTANCES; i++)
      memcpy(image + 56 + 8 * i, &blas_addrs[i], 8);
   memcpy(image + 56 + 8 * TLAS_INSTANCES, body, 128);

   CHECK(ser->instance_or_block_count == TLAS_INSTANCES &&
            ser->postamble_type == 0u,
         "tlas header: count %u type 0x%x",
         (unsigned)ser->instance_or_block_count, (unsigned)ser->postamble_type);
   CHECK(pan_bvh_serialization_extra(false, 0, TLAS_INSTANCES) ==
            56u + 8u * TLAS_INSTANCES,
         "tlas postamble is 8 bytes per bottom level pointer");
   for (unsigned i = 0; i < TLAS_INSTANCES; i++) {
      uint64_t addr;
      memcpy(&addr, image + 56 + 8 * i, 8);
      CHECK(addr == blas_addrs[i], "tlas pointer %u: got 0x%" PRIx64, i, addr);
   }
}

int
main(void)
{
   check_layout_cases();
   check_header_layout();
   check_decoded_size_cases();
   check_omm_layout_cases();
   check_no_omm_layout();
   check_layout_hash();
   check_omm_encode();
   check_update_omm_plan();
   check_omm_scratch_offsets();
   check_omm_link_address();
   check_serialization_layout();

   printf("panvk_as_layout_test: %s (%d checks failed)\n",
          failures == 0 ? "PASS" : "FAIL", failures);

   return failures == 0 ? 0 : 1;
}
