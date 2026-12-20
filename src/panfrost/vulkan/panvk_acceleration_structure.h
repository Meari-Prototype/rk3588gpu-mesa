/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

#ifndef PANVK_ACCELERATION_STRUCTURE_H
#define PANVK_ACCELERATION_STRUCTURE_H

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

#include "vk_acceleration_structure.h"

#include "panvk_macros.h"

#include "bvh/pan_bvh.h"
#include "bvh/pan_build_interface.h"

/* PanVK 的加速结构：布局函数与构建一侧的入口。
 *
 * 格式与三份构建着色器见 bvh/pan_bvh.h 与 bvh/pan_build_interface.h；公共构建流程
 * 见 src/vulkan/runtime/vk_acceleration_structure.h。本文件只放三样东西：布局函数
 * （纯计算，主机单测直接调）、基数排序的配置与大小查询用的描述，以及设备一侧状态的
 * 建立、拆除入口。
 *
 * 布局照 RADV 的 radv_get_acceleration_structure_layout 的 GFX10 一支
 * （mesa:src/amd/vulkan/radv_acceleration_structure.c），四叉、box32、不写叶序号；
 * 底层的几何表一律写，供工具可视化。各项数值由 bvh/pan_bvh.h 里的头部与结点大小按
 * 下面的算式决定，由单测 panvk_as_layout_test 逐个核对。
 */

/* 加速结构对象。第一个成员必须是 vk_acceleration_structure：公共运行时的
 * vk_acceleration_structure_get_va 与 vk_common_ 的建、取地址、销毁三个入口都直接
 * 把它当 vk_acceleration_structure 用，描述符一侧从加速结构句柄取地址也走同一个
 * 函数。本驱动用 vk_common_CreateAccelerationStructureKHR 建对象，对象里目前只有
 * 这一个成员；以后要加字段时必须加在它后面。 */
struct panvk_acceleration_structure {
   struct vk_acceleration_structure vk;
};

/* 布局的各项：内部结点个数、几何表起点、BVH 起点、叶结点起点、内部结点起点与结构
 * 本体总大小，都是相对加速结构起点的字节数（内部结点个数除外）。 */
struct panvk_as_layout {
   uint32_t internal_count;
   uint64_t geometry_info_offset;
   uint64_t bvh_offset;
   uint64_t leaf_offset;
   uint64_t internal_offset;
   uint64_t size;
};

/* 一类几何的叶结点字节数。 */
static inline uint32_t
panvk_as_leaf_size(VkGeometryTypeKHR geometry_type)
{
   switch (geometry_type) {
   case VK_GEOMETRY_TYPE_TRIANGLES_KHR:
      return sizeof(struct pan_bvh_triangle_node);
   case VK_GEOMETRY_TYPE_AABBS_KHR:
      return sizeof(struct pan_bvh_aabb_node);
   case VK_GEOMETRY_TYPE_INSTANCES_KHR:
      return sizeof(struct pan_bvh_instance_node);
   default:
      return 0;
   }
}

/* 底层结构的几何表字节数：每份几何一项。顶层结构不放表（实例描述就是可视化的
 * 全部内容），因此 0。 */
static inline uint64_t
panvk_as_geometry_info_size(VkGeometryTypeKHR geometry_type,
                            uint32_t geometry_count)
{
   if (geometry_type == VK_GEOMETRY_TYPE_INSTANCES_KHR)
      return 0;

   return (uint64_t)sizeof(struct pan_accel_struct_geometry_info) * geometry_count;
}

/* 工具可视化解码所需的目的缓冲字节数，写进头部的 tools_decoded_size。格式见
 * bvh/decode.comp 与模块文档：头 8 字节，底层结构每份几何一份 56 字节的几何描述，
 * 之后是数据区（三角形每个 36 字节、AABB 每个 24 字节）；顶层结构头之后是每个实例
 * 64 字节的描述。图元数与实例个数都含未启用的，解码时全部写出（未启用的写全 NaN
 * 或全 0）。
 *
 * 带 OMM 链接的三角形几何另有 80 字节：解码缓冲里排在几何描述表之后的是 48 字节的
 * D3D12_RAYTRACING_GEOMETRY_TRIANGLES_DESC 与 32 字节的
 * D3D12_RAYTRACING_GEOMETRY_OMM_LINKAGE_DESC，Type 2 的几何描述用两个指针指向它们
 * （规范没写这两个指针指向何处，本驱动自定）。omm_geometry_count 只对三角形几何
 * 非零，AABB 与顶层结构传 0。纯函数，64 位：2^29 个三角形约 19.3 GB。 */
static inline uint64_t
panvk_as_tools_decoded_size(VkGeometryTypeKHR geometry_type,
                            uint32_t geometry_count, uint64_t primitive_count,
                            uint32_t omm_geometry_count)
{
   const uint64_t header_size = 8;
   const uint64_t geometry_desc_size = 56;
   const uint64_t instance_desc_size = 64;
   const uint64_t omm_block_size = 48 + 32;
   uint64_t leaf_size;

   switch (geometry_type) {
   case VK_GEOMETRY_TYPE_TRIANGLES_KHR:
      leaf_size = 36;
      break;
   case VK_GEOMETRY_TYPE_AABBS_KHR:
      leaf_size = 24;
      break;
   case VK_GEOMETRY_TYPE_INSTANCES_KHR:
      return header_size + instance_desc_size * primitive_count;
   default:
      return header_size;
   }

   return header_size + geometry_desc_size * geometry_count +
          omm_block_size * omm_geometry_count + leaf_size * primitive_count;
}

/* 算一个加速结构的布局。算式与 RADV 的 radv_get_acceleration_structure_layout 的
 * GFX10 一支相同：
 *   - 内部结点个数按 leaves × 4 ÷ (2 × 3) + 1 预留，与 RADV 的 CalcAccelStruct-
 *     InternalNodeCount 同式；
 *   - 底层结构的头部之后放几何表，每份几何一项；
 *   - 父链接每 64 字节 BVH 一个 32 位号，紧挨 bvh_offset 之前；bvh_offset 按 64
 *     字节对齐；
 *   - 根结点是第一个 box32；叶结点逐个排在它后面；内部结点（根结点之外）再排在
 *     叶结点之后。
 * 三类几何只在叶结点大小、几何表与内部结点三项上不同。纯函数，只用整数运算。 */
static inline void
panvk_as_layout(VkGeometryTypeKHR geometry_type, uint32_t geometry_count,
                uint32_t leaf_count, struct panvk_as_layout *layout)
{
   const uint32_t leaf_size = panvk_as_leaf_size(geometry_type);
   const uint32_t internal_size = sizeof(struct pan_bvh_box32_node);
   const uint32_t internal_count = leaf_count * 4 / (2 * 3) + 1;
   const uint64_t bvh_size =
      (uint64_t)leaf_size * leaf_count + (uint64_t)internal_size * internal_count;
   const uint64_t geometry_info_size =
      panvk_as_geometry_info_size(geometry_type, geometry_count);

   uint64_t offset = sizeof(struct pan_accel_struct_header);

   layout->geometry_info_offset = offset;

   offset += geometry_info_size;
   offset += bvh_size / 64 * 4;
   offset = (offset + 63) & ~UINT64_C(63);

   layout->internal_count = internal_count;
   layout->bvh_offset = offset;

   offset += internal_size;
   layout->leaf_offset = offset;

   offset += (uint64_t)leaf_size * leaf_count;
   layout->internal_offset = offset;

   offset += (uint64_t)internal_size * (internal_count - 1);
   layout->size = offset;
}

/* 更新一遍对三角形叶结点里 OMM 两个字（bvh/pan_bvh.h 的 struct
 * pan_bvh_triangle_node 的 reserved[0]、reserved[1]）的处理方式，以及主机这一侧要做的
 * 两件事：把哪几位放进更新管线的特化常量、要不要把 OMM 链接输入表写进草稿区。四项
 * 合成一份计划，构建配置与实际更新两处都从这里取，主机单测按 (has_omm, update_omm,
 * in_place) 的八种组合逐项核对（tests/panvk_as_layout_test.c 的
 * check_update_omm_plan）。
 *
 *   - has_omm：当前构建描述里有没有几何带
 *     VkAccelerationStructureTrianglesOpacityMicromapEXT；
 *   - update_omm：构建带不带
 *     VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_OPACITY_MICROMAP_UPDATE_BIT_EXT；
 *   - in_place：srcAccelerationStructure 与 dstAccelerationStructure 是不是同一个
 *     （原地更新）。
 *
 * 三种处理：REWRITE 时每个三角形按新的链接输入重写两个字，没有几何带链接就写 0；
 * CARRY 时两个字从源结构的同一叶结点带过来（异地更新的叶结点区不从源拷）；NONE 时
 * 一个也不读写，三角形叶结点只写自己的坐标与三个标识字。NONE 只出现在原地更新
 * 且不重写的情形：源与目标是同一份内存，两个字已经在位。update_m256 一类原地更新
 * 因此不承担 OMM 这一遍，见模块文档的"性能的取法"。 */
struct panvk_as_update_omm_plan {
   /* 放进 state->config.update_key[0] 的位：PAN_BUILD_FLAG_UPDATE_IN_PLACE 与
    * PAN_BUILD_FLAG_UPDATE_OMM（bvh/pan_build_interface.h）。 */
   uint32_t key;
   /* bvh/update.comp 的第一个分支：按 OMM 链接输入表重写两个字（没有链接时写 0）。 */
   bool rewrite;
   /* bvh/update.comp 的第二个分支：两个字从源叶结点带过来。 */
   bool carry;
   /* 主机把 OMM 链接输入表写进草稿区、推常量里的表地址非 0。没有几何带链接时不写，
    * 着色器按没有表处理。 */
   bool write_inputs;
};

static inline struct panvk_as_update_omm_plan
panvk_as_get_update_omm_plan(bool has_omm, bool update_omm, bool in_place)
{
   struct panvk_as_update_omm_plan plan = {0};

   if (in_place)
      plan.key |= PAN_BUILD_FLAG_UPDATE_IN_PLACE;

   if (update_omm) {
      plan.key |= PAN_BUILD_FLAG_UPDATE_OMM;
      plan.rewrite = true;
      plan.write_inputs = has_omm;
   } else {
      /* 不带重写位的异地更新必须把两个字带过来，源结构里可能是上一次带链接的构建
       * 写下的值；不带链接时这两个字也是 0，遍历照样要读到确定的 0 才按几何的不透明
       * 位判。 */
      plan.carry = !in_place;
   }

   return plan;
}

/* 基数排序的目标配置。配置取 ANV 架构 20 起使用的一组（keyval_dwords = 2、工作组
 * 2^8、三处子组宽 16、fill 每块 8 行、histogram 与 scatter 每块 14 行）。子组宽 16
 * 与 PanVK 的子组宽相同，64 位的排序键因此按 2 个 dword 处理。
 * nonsequential_dispatch 照 lavapipe 取 true：scatter 的工作组按全局原子计数器领号，
 * 不用 gl_WorkGroupID。scatter 的前缀回看要等号更小的分块，取 false 时依赖硬件按工作
 * 组号递增发出工作组（Turnip 取 false）；Mali 的工作组发出次序未查到 ARM 文档，领号
 * 之后等的都是已在执行的工作组，不依赖这一条。领号用的数组已计入 radix_sort_vk 的
 * 草稿大小（workgroup_ids_size 不论这一项都加）。
 * 建基数排序与大小查询都从这里取，两处的草稿大小因此一致。 */
static inline struct radix_sort_vk_target_config
panvk_as_radix_sort_config(void)
{
   return (struct radix_sort_vk_target_config){
      .keyval_dwords = 2,
      .init = {.workgroup_size_log2 = 8},
      .fill = {.workgroup_size_log2 = 8, .block_rows = 8},
      .histogram = {
         .workgroup_size_log2 = 8,
         .subgroup_size_log2 = 4,
         .block_rows = 14,
      },
      .prefix = {
         .workgroup_size_log2 = 8,
         .subgroup_size_log2 = 4,
      },
      .scatter = {
         .workgroup_size_log2 = 8,
         .subgroup_size_log2 = 4,
         .block_rows = 14,
      },
      .nonsequential_dispatch = true,
   };
}

/* 大小查询用的基数排序描述：只填配置，八份管线、管线布局与内部偏移都留空。
 * vk_get_as_build_sizes 只经 radix_sort_vk_get_memory_requirements 用到基数排序，
 * 那里只读 config（mesa:src/vulkan/runtime/radix_sort/radix_sort_vk.c），因此
 * 大小查询不必建出基数排序：建它要编八份计算管线，开发板上 vkray 的 sizes 一项
 * （21 次查询共 9.7 秒）几乎全花在第一次查询建它上。三个大小与用建好的基数排序算的
 * 相同，由单测 panvk_as_sizes_test 逐项核对。 */
static inline void
panvk_as_radix_sort_sizes_only(struct radix_sort_vk *rs)
{
   *rs = (struct radix_sort_vk){
      .config = panvk_as_radix_sort_config(),
   };
}

#if PAN_ARCH >= 10
struct panvk_device;

/* 在设备建成之后装加速结构的构建表、四个命令钩子，并清出基数排序的位置；拆除时
 * 放掉基数排序。基数排序本身在第一次构建时才建（见构建一侧的实现；大小查询不建，
 * 见 panvk_as_radix_sort_sizes_only），因此这里不会失败。 */
void panvk_per_arch(accel_struct_build_state_init)(struct panvk_device *device);
void panvk_per_arch(accel_struct_build_state_cleanup)(struct panvk_device *device);

/* 把加速结构解码成 DXR 的可视化格式，写进应用给的缓冲（D3D12 的拷贝模式
 * VISUALIZATION_DECODE_FOR_TOOLS，见 bvh/decode.comp）。accelerationStructure 是
 * 源结构，dst_address 是目的地所在的 GPU 地址（应用缓冲的 GPU 地址加偏移），
 * dst_remaining 是从它起缓冲余下的字节数：头部记的解码大小大于它时两次派发都不写。
 *
 * 录一条"加速结构写 → 着色器读"的屏障、一次 fill 派发、一条"着色器写 → 着色器
 * 读写"的屏障与一次 leaves 派发，派发都取固定组数；改动的计算状态录完恢复。本
 * 入口按架构编译，D3D12 一侧的渲染线程经设备里的 decode_cmd 指针调它
 * （panvk_device.h 的 accel_struct 一节）。 */
void panvk_per_arch(accel_struct_decode)(
   VkCommandBuffer commandBuffer,
   VkAccelerationStructureKHR acceleration_structure, VkDeviceAddress dst_address,
   VkDeviceSize dst_remaining);
#endif

#endif
