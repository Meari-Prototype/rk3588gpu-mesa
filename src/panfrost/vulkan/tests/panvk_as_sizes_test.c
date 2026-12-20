/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 加速结构大小查询不建基数排序的主机单测。
 *
 * 大小查询 GetAccelerationStructureBuildSizesKHR 只用
 * panvk_as_radix_sort_sizes_only 填出的描述（只有配置，管线与布局全为空句柄），
 * 不建基数排序。本测试核对三件事：
 *   1. 大小查询用的描述只带配置：八份管线与布局都是 VK_NULL_HANDLE，配置各字段与
 *      建基数排序所用的 panvk_as_radix_sort_config 相同；
 *   2. 按这份配置，radix_sort_vk_get_memory_requirements 的排序键与内部区字节数
 *      等于按算式手算的字面值（叶数 0、1、1000、65536）；
 *   3. 经公共运行时 vk_get_as_build_sizes，用这份描述与用"建好的"描述（同一配置、
 *      八份非空的管线与布局句柄、radix_sort_vk_create 填的内部偏移）算出的结构大小、
 *      构建草稿与更新草稿三项逐项相同；用例是 vkray 的 sizes 一项的 21 组输入，
 *      加上允许更新、偏快构建、0 叶、65536 叶与两份几何几组。前 21 组的结构大小
 *      另与 vkray 的期望表（mesa/tests/vkray/vkray.c 的 vkray_expect_size）核对。
 *
 * 设备是一个只填对象类型与构建操作表的 vk_device；操作表里与大小有关的两项照
 * panvk_vX_acceleration_structure.c 的 panvk_as_get_as_size 与
 * panvk_as_get_update_scratch_size 写（布局函数与更新草稿的宏是同一份）。不建
 * 真设备、不编着色器。
 */
// 文档：D12-ADV-RT

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "vk_device.h"

#include "panvk_acceleration_structure.h"

#include "bvh/pan_build_interface.h"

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

/* ---------------------------------------------------------------- 假设备 */

static VkDeviceSize
test_get_as_size(VkDevice device,
                 const struct vk_acceleration_structure_build_state *state)
{
   struct panvk_as_layout layout;

   (void)device;
   panvk_as_layout(vk_get_as_geometry_type(state->build_info),
                   state->build_info->geometryCount, state->leaf_node_count,
                   &layout);
   return layout.size;
}

static VkDeviceSize
test_get_update_scratch_size(
   VkDevice device, const struct vk_acceleration_structure_build_state *state)
{
   (void)device;
   return PAN_UPDATE_READY_COUNT_OFFSET +
          sizeof(uint32_t) *
             PAN_UPDATE_INTERNAL_NODE_COUNT(state->leaf_node_count);
}

/* 只为让公共运行时走"有更新一遍"的分支（底层结构的更新草稿按驱动给的大小），
 * 大小查询不调它。 */
static void
test_update_as(VkCommandBuffer commandBuffer,
               const struct vk_acceleration_structure_build_state *state)
{
   (void)commandBuffer;
   (void)state;
}

static const struct vk_acceleration_structure_build_ops test_ops = {
   .get_as_size = test_get_as_size,
   .get_update_scratch_size = test_get_update_scratch_size,
   .update_as = {test_update_as},
};

static struct vk_device test_device;

/* ---------------------------------------------------------------- 基数排序描述 */

static bool
handles_all_null(const struct radix_sort_vk *rs)
{
   for (unsigned i = 0; i < ARRAY_SIZE(rs->pipelines.handles); i++) {
      if (rs->pipelines.handles[i] != VK_NULL_HANDLE)
         return false;
   }
   for (unsigned i = 0; i < ARRAY_SIZE(rs->pipeline_layouts.handles); i++) {
      if (rs->pipeline_layouts.handles[i] != VK_NULL_HANDLE)
         return false;
   }
   return true;
}

/* "建好的"描述：配置相同，八份管线与布局填非空的假句柄，内部偏移按
 * radix_sort_vk_create 的写法（直方图在内部区起点，每个排序键字节一份 256 项的
 * 直方图，分区紧随其后）。 */
static void
fill_built_radix_sort(struct radix_sort_vk *rs)
{
   memset(rs, 0, sizeof(*rs));
   rs->config = panvk_as_radix_sort_config();

   for (unsigned i = 0; i < ARRAY_SIZE(rs->pipelines.handles); i++) {
      rs->pipelines.handles[i] = (VkPipeline)(uintptr_t)(0x1000 + i);
      rs->pipeline_layouts.handles[i] =
         (VkPipelineLayout)(uintptr_t)(0x2000 + i);
   }

   const VkDeviceSize keyval_bytes =
      rs->config.keyval_dwords * sizeof(uint32_t);
   const VkDeviceSize histo_size = 256 * sizeof(uint32_t);

   rs->internal.histograms.offset = 0;
   rs->internal.histograms.range = keyval_bytes * histo_size;
   rs->internal.partitions.offset = rs->internal.histograms.range;
}

/* 逐字段比较：结构末尾的 bool 之后有填充字节，不能整块 memcmp。 */
static bool
config_equal(const struct radix_sort_vk_target_config *a,
             const struct radix_sort_vk_target_config *b)
{
   return a->keyval_dwords == b->keyval_dwords &&
          a->init.workgroup_size_log2 == b->init.workgroup_size_log2 &&
          a->fill.workgroup_size_log2 == b->fill.workgroup_size_log2 &&
          a->fill.block_rows == b->fill.block_rows &&
          a->histogram.workgroup_size_log2 == b->histogram.workgroup_size_log2 &&
          a->histogram.subgroup_size_log2 == b->histogram.subgroup_size_log2 &&
          a->histogram.block_rows == b->histogram.block_rows &&
          a->prefix.workgroup_size_log2 == b->prefix.workgroup_size_log2 &&
          a->prefix.subgroup_size_log2 == b->prefix.subgroup_size_log2 &&
          a->scatter.workgroup_size_log2 == b->scatter.workgroup_size_log2 &&
          a->scatter.subgroup_size_log2 == b->scatter.subgroup_size_log2 &&
          a->scatter.block_rows == b->scatter.block_rows &&
          a->nonsequential_dispatch == b->nonsequential_dispatch;
}

static void
check_sizes_only_descriptor(void)
{
   struct radix_sort_vk rs;
   const struct radix_sort_vk_target_config want =
      panvk_as_radix_sort_config();

   memset(&rs, 0xab, sizeof(rs));
   panvk_as_radix_sort_sizes_only(&rs);

   CHECK(handles_all_null(&rs),
         "sizes-only radix sort: pipelines and layouts must be VK_NULL_HANDLE");
   CHECK(rs.internal.histograms.offset == 0 &&
            rs.internal.histograms.range == 0 &&
            rs.internal.partitions.offset == 0,
         "sizes-only radix sort: internal offsets must be 0");
   CHECK(config_equal(&rs.config, &want),
         "sizes-only radix sort: config differs from panvk_as_radix_sort_config");

   /* 配置的各字段，与模块文档 design.md 的"基数排序一遍"一致。 */
   CHECK(want.keyval_dwords == 2, "keyval_dwords: got %u, expected 2",
         want.keyval_dwords);
   CHECK(want.init.workgroup_size_log2 == 8 &&
            want.fill.workgroup_size_log2 == 8 &&
            want.histogram.workgroup_size_log2 == 8 &&
            want.prefix.workgroup_size_log2 == 8 &&
            want.scatter.workgroup_size_log2 == 8,
         "workgroup_size_log2 must be 8 in all five steps");
   CHECK(want.histogram.subgroup_size_log2 == 4 &&
            want.prefix.subgroup_size_log2 == 4 &&
            want.scatter.subgroup_size_log2 == 4,
         "subgroup_size_log2 must be 4 (PanVK subgroup size 16)");
   CHECK(want.fill.block_rows == 8 && want.histogram.block_rows == 14 &&
            want.scatter.block_rows == 14,
         "block_rows: fill %u histogram %u scatter %u, expected 8/14/14",
         want.fill.block_rows, want.histogram.block_rows,
         want.scatter.block_rows);
   CHECK(want.nonsequential_dispatch, "nonsequential_dispatch must be true");
}

/* 排序键区与内部区的字节数。算式（radix_sort_vk.c 的
 * radix_sort_vk_get_memory_requirements）：每块 2^8 × 14 = 3584 个键，键区 =
 * 8 字节 × 按块向上取整的键数；内部区 = (8 + 分块数 - 1) × 1024 + 8 × 4。 */
struct rs_req_case {
   uint32_t count;
   VkDeviceSize keyvals_size;
   VkDeviceSize internal_size;
};

static const struct rs_req_case rs_req_cases[] = {
   {0, 0, 0},
   {1, 28672, 8224},
   {1000, 28672, 8224},
   {65536, 544768, 26656},
};

static void
check_radix_requirements(void)
{
   struct radix_sort_vk sizes_rs;
   struct radix_sort_vk built_rs;

   panvk_as_radix_sort_sizes_only(&sizes_rs);
   fill_built_radix_sort(&built_rs);

   for (unsigned i = 0; i < ARRAY_SIZE(rs_req_cases); i++) {
      const struct rs_req_case *c = &rs_req_cases[i];
      radix_sort_vk_memory_requirements_t a = {0}, b = {0};

      radix_sort_vk_get_memory_requirements(&sizes_rs, c->count, &a);
      radix_sort_vk_get_memory_requirements(&built_rs, c->count, &b);

      CHECK(a.keyvals_size == c->keyvals_size,
            "count=%u keyvals_size: got %" PRIu64 ", expected %" PRIu64,
            c->count, (uint64_t)a.keyvals_size, (uint64_t)c->keyvals_size);
      CHECK(a.internal_size == c->internal_size,
            "count=%u internal_size: got %" PRIu64 ", expected %" PRIu64,
            c->count, (uint64_t)a.internal_size, (uint64_t)c->internal_size);
      CHECK(memcmp(&a, &b, sizeof(a)) == 0,
            "count=%u: sizes-only and built radix sort requirements differ",
            c->count);
   }
}

/* ---------------------------------------------------------------- 三个大小 */

struct sizes_case {
   const char *name;
   VkAccelerationStructureTypeKHR type;
   VkGeometryTypeKHR geometry_type;
   VkBuildAccelerationStructureFlagsKHR flags;
   uint32_t geometry_count;
   uint32_t max_primitives[2];
   /* 0 表示不核对结构大小的字面值，只核对两种描述算得一致。 */
   uint64_t expect_size;
};

#define BLAS VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR
#define TLAS VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR
#define TRI VK_GEOMETRY_TYPE_TRIANGLES_KHR
#define AABB VK_GEOMETRY_TYPE_AABBS_KHR
#define INST VK_GEOMETRY_TYPE_INSTANCES_KHR

/* 前 21 组是 vkray 的 sizes 一项（三类几何 × 叶数 1、2、3、4、7、100、1000，几何
 * 一份、不带标志），结构大小取 vkray_expect_size。 */
static const struct sizes_case sizes_cases[] = {
   {"vkray", BLAS, TRI, 0, 1, {1}, 384},
   {"vkray", BLAS, TRI, 0, 1, {2}, 576},
   {"vkray", BLAS, TRI, 0, 1, {3}, 768},
   {"vkray", BLAS, TRI, 0, 1, {4}, 832},
   {"vkray", BLAS, TRI, 0, 1, {7}, 1344},
   {"vkray", BLAS, TRI, 0, 1, {100}, 16064},
   {"vkray", BLAS, TRI, 0, 1, {1000}, 158848},
   {"vkray", BLAS, AABB, 0, 1, {1}, 384},
   {"vkray", BLAS, AABB, 0, 1, {2}, 576},
   {"vkray", BLAS, AABB, 0, 1, {3}, 768},
   {"vkray", BLAS, AABB, 0, 1, {4}, 832},
   {"vkray", BLAS, AABB, 0, 1, {7}, 1344},
   {"vkray", BLAS, AABB, 0, 1, {100}, 16064},
   {"vkray", BLAS, AABB, 0, 1, {1000}, 158848},
   {"vkray", TLAS, INST, 0, 1, {1}, 384},
   {"vkray", TLAS, INST, 0, 1, {2}, 704},
   {"vkray", TLAS, INST, 0, 1, {3}, 960},
   {"vkray", TLAS, INST, 0, 1, {4}, 1088},
   {"vkray", TLAS, INST, 0, 1, {7}, 1792},
   {"vkray", TLAS, INST, 0, 1, {100}, 22848},
   {"vkray", TLAS, INST, 0, 1, {1000}, 226880},
   {"allow-update", BLAS, TRI,
    VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR, 1, {1000}, 0},
   {"prefer-fast-build", BLAS, AABB,
    VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR, 1, {100}, 0},
   {"compaction", TLAS, INST,
    VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR, 1, {16}, 0},
   {"empty", BLAS, TRI, 0, 1, {0}, 0},
   {"large", BLAS, TRI, 0, 1, {65536}, 0},
   {"two-geometries", BLAS, TRI,
    VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR, 2, {3, 5}, 0},
};

static void
query_sizes(const struct sizes_case *c, const struct radix_sort_vk *rs,
            VkAccelerationStructureBuildSizesInfoKHR *out)
{
   VkAccelerationStructureGeometryKHR geoms[2];
   VkAccelerationStructureBuildGeometryInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
      .type = c->type,
      .flags = c->flags,
      .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
      .geometryCount = c->geometry_count,
      .pGeometries = geoms,
   };
   /* 构建参数照 panvk_as_get_build_args；大小查询只用到 radix_sort 一项。 */
   const struct vk_acceleration_structure_build_args args = {
      .subgroup_size = 16,
      .bvh_bounds_offset = offsetof(struct pan_accel_struct_header, aabb),
      .root_flags_offset = offsetof(struct pan_accel_struct_header, root_flags),
      .radix_sort = rs,
   };

   memset(geoms, 0, sizeof(geoms));
   for (uint32_t i = 0; i < c->geometry_count; i++) {
      geoms[i].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
      geoms[i].geometryType = c->geometry_type;
   }

   memset(out, 0, sizeof(*out));
   out->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
   vk_get_as_build_sizes(vk_device_to_handle(&test_device),
                         VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info,
                         c->max_primitives, out, &args);
}

static void
check_build_sizes(void)
{
   struct radix_sort_vk sizes_rs;
   struct radix_sort_vk built_rs;

   panvk_as_radix_sort_sizes_only(&sizes_rs);
   fill_built_radix_sort(&built_rs);

   for (unsigned i = 0; i < ARRAY_SIZE(sizes_cases); i++) {
      const struct sizes_case *c = &sizes_cases[i];
      VkAccelerationStructureBuildSizesInfoKHR a, b;

      query_sizes(c, &sizes_rs, &a);
      query_sizes(c, &built_rs, &b);

      CHECK(a.accelerationStructureSize == b.accelerationStructureSize &&
               a.buildScratchSize == b.buildScratchSize &&
               a.updateScratchSize == b.updateScratchSize,
            "case %u (%s, %u leaves): sizes-only %" PRIu64 "/%" PRIu64
            "/%" PRIu64 " != built %" PRIu64 "/%" PRIu64 "/%" PRIu64,
            i, c->name, c->max_primitives[0],
            (uint64_t)a.accelerationStructureSize,
            (uint64_t)a.buildScratchSize, (uint64_t)a.updateScratchSize,
            (uint64_t)b.accelerationStructureSize,
            (uint64_t)b.buildScratchSize, (uint64_t)b.updateScratchSize);

      /* 构建草稿要放下两份排序键区（叶数不为 0 时至少 2 × 28672）：配置没传进
       * 来时这一项会少掉这一块。 */
      if (c->max_primitives[0] != 0) {
         CHECK(a.buildScratchSize >= 2 * 28672,
               "case %u (%s): buildScratchSize %" PRIu64
               " misses the two keyval buffers",
               i, c->name, (uint64_t)a.buildScratchSize);
      }

      if (c->expect_size != 0) {
         CHECK(a.accelerationStructureSize == c->expect_size,
               "case %u (%s, %u leaves): accelerationStructureSize got %" PRIu64
               ", expected %" PRIu64,
               i, c->name, c->max_primitives[0],
               (uint64_t)a.accelerationStructureSize, c->expect_size);
      }
   }
}

int
main(void)
{
   test_device.base.type = VK_OBJECT_TYPE_DEVICE;
   test_device.as_build_ops = &test_ops;

   check_sizes_only_descriptor();
   check_radix_requirements();
   check_build_sizes();

   printf("panvk_as_sizes_test: %s (%d checks failed)\n",
          failures == 0 ? "PASS" : "FAIL", failures);

   return failures == 0 ? 0 : 1;
}
