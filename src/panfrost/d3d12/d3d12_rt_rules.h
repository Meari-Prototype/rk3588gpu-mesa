/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 加速结构的构建输入核对与换算的纯函数（模块文档
 * rk3588gpu-win/docs/d3d12/advanced/raytracing/）。
 *
 * 本头不含 Vulkan 头：只用 D3D12 DDI 的结构核对入参，再换成后端表要的中立结构
 * struct d3d12_rt_build_desc（结构类型、构建标志、每份几何的类型与地址、图元数
 * 与顶点格式）。构建后信息的四种类型换成目标字节数，拷贝模式换成后端的中立
 * 编号，序列化头与驱动匹配标识按 DDI 的头结构比较。加速结构目标、草稿、实例
 * 描述、AABB 与 3×4 变换的对齐由构建入口另用这里的小函数核对。
 *
 * 中立编号的取值与 Vulkan 的对应枚举相同：结构类型、几何类型与拷贝模式的编号
 * 直接就是 VkAccelerationStructureTypeKHR、VkGeometryTypeKHR 与
 * VkCopyAccelerationStructureModeKHR 的值，构建与几何标志的位两边相同
 * （[参考: ext-src/vkd3d-proton/libs/vkd3d/acceleration_structure.c:24-60] 的换算
 * 就是逐位复制），顶点格式取 VkFormat 的值，索引类型取 VkIndexType 的值。后端
 * 一侧用编译期断言核对两边相同后直接取值，本头因此可以给不含 Vulkan 头的前端
 * 使用，换算表只有一份。
 *
 * 核对次序固定，一处拒绝就返回，不再看后面。驱动在 CPU 一侧不核对源加速结构
 * 是否带过 ALLOW_UPDATE：该标志记在 GPU 内存里，规范要求应用保证
 * （"The source acceleration structure must have specified ALLOW_UPDATE"
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:4216]）。
 *
 * 文档：D12-ADV-RT
 */

#ifndef D3D12_RT_RULES_H
#define D3D12_RT_RULES_H

#include "d3d12_adapter.h"

#include <stdint.h>
#include <string.h>

/* 加速结构目标与草稿地址、实例描述数组、AABB 数组与 3×4 变换的对齐。数值取自
 * SDK 的同名常量 [SDK: um/d3d12.h 的 D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO 等对齐常量]。
 * 不透明度微图（OMM）数组的目标、草稿与输入缓冲按 128 字节对齐
 * （D3D12_RAYTRACING_OPACITY_MICROMAP_ARRAY_BYTE_ALIGNMENT，见 T88 的
 * d3d12_rt_omm_* 一节）：加速结构的 256 也是 128 的倍数，两个口径并存。 */
#define D3D12_RT_ACCELERATION_STRUCTURE_ALIGNMENT 256
#define D3D12_RT_AABB_ALIGNMENT 8
#define D3D12_RT_INSTANCE_DESCS_ALIGNMENT 16
#define D3D12_RT_TRANSFORM3X4_ALIGNMENT 16

/* 一次构建的项数上限与图元总数上限 [SDK: um/d3d12.h 的 D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO 等上限]。 */
#define D3D12_RT_MAX_GEOMETRIES 16777216u
#define D3D12_RT_MAX_INSTANCES 16777216u
#define D3D12_RT_MAX_PRIMITIVES 536870912u

/* 构建标志的五位与 PERFORM_UPDATE 一位。取值与 Vulkan 的五个构建标志相同；
 * PERFORM_UPDATE 不是 Vulkan 标志，后端换成更新模式（VkBuildAccelerationStructureModeKHR）
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:4195-4205]。
 *
 * 0110 档再加三个（D12-ADV-RT 的 T89，WDK 的
 * D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_*_0110）：
 *   - ALLOW_OMM_UPDATE 0x40 与 Vulkan 的
 *     VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_OPACITY_MICROMAP_UPDATE_BIT_EXT 同位（第 6 位）；
 *   - ALLOW_DISABLE_OMMS 0x80 与
 *     VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_DISABLE_OPACITY_MICROMAPS_BIT_EXT 同位（第 7 位）；
 *   - ALLOW_DATA_ACCESS 0x100 在 Vulkan 一侧是第 11 位（ALLOW_DATA_ACCESS_BIT_KHR，
 *     取值 0x800），而 Vulkan 的第 8 位是 ALLOW_OPACITY_MICROMAP_DATA_UPDATE_BIT_EXT
 *     （取值 0x100，mesa 树 src/vulkan/registry/vk.xml 的 VK_EXT_opacity_micromap 一节）。
 *     本驱动不实现取三角形顶点位置的数据访问，这一位维持起点的处理：拒绝。绝不能因为
 *     放宽已知位掩码，把它当成 Vulkan 的第 8 位下传——0090 档以前 ATL 来的应用可能带
 *     这一位，下传就变成"允许改微图数据"，语义全错（设计第 8 条：按名字逐位换算，
 *     不按位掩码下传）。
 * 已知位的掩码因此是 0x3f 加 0x40 与 0x80：0xff。 */
#define D3D12_RT_BUILD_FLAG_ALLOW_UPDATE 0x01u
#define D3D12_RT_BUILD_FLAG_ALLOW_COMPACTION 0x02u
#define D3D12_RT_BUILD_FLAG_PREFER_FAST_TRACE 0x04u
#define D3D12_RT_BUILD_FLAG_PREFER_FAST_BUILD 0x08u
#define D3D12_RT_BUILD_FLAG_MINIMIZE_MEMORY 0x10u
#define D3D12_RT_BUILD_FLAG_PERFORM_UPDATE 0x20u
#define D3D12_RT_BUILD_FLAG_ALLOW_OMM_UPDATE 0x40u
#define D3D12_RT_BUILD_FLAG_ALLOW_DISABLE_OMMS 0x80u
#define D3D12_RT_BUILD_FLAG_ALLOW_DATA_ACCESS 0x100u
#define D3D12_RT_BUILD_FLAGS_KNOWN 0xffu

/* 几何标志的两位与实例标志的六位。取值两边相同（expect.txt 的 flags 一节）。
 *
 * 实例标志的后两位是 0110 档加的（D12-ADV-RT 的 T85、T89）：D3D12 的
 * FORCE_OMM_2_STATE 0x10 与 DISABLE_OMMS 0x20 分别与 Vulkan 的
 * VK_GEOMETRY_INSTANCE_FORCE_OPACITY_MICROMAP_2_STATE_BIT_EXT（第 4 位）与
 * _DISABLE_OPACITY_MICROMAPS_BIT_EXT（第 5 位）同位，因此实例标志整体可以按原值
 * 下传。这两位在实例描述里由后端单方向 GPU 交出去（前端不读实例数据），遍历时按
 * 它们判（T85）。本头不放校验点：实例标志不在前端的核对路径上（实例描述是一段
 * GPU 地址，见 d3d12_rt_build_desc 的 instance_address），已知位掩码只作两端取值
 * 的说明用。 */
#define D3D12_RT_GEOMETRY_FLAG_OPAQUE 0x01u
#define D3D12_RT_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION 0x02u
#define D3D12_RT_GEOMETRY_FLAGS_KNOWN 0x03u
#define D3D12_RT_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE 0x01u
#define D3D12_RT_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE 0x02u
#define D3D12_RT_INSTANCE_FLAG_FORCE_OPAQUE 0x04u
#define D3D12_RT_INSTANCE_FLAG_FORCE_NON_OPAQUE 0x08u
#define D3D12_RT_INSTANCE_FLAG_FORCE_OMM_2_STATE 0x10u
#define D3D12_RT_INSTANCE_FLAG_DISABLE_OMMS 0x20u
#define D3D12_RT_INSTANCE_FLAGS_KNOWN 0x3fu

/* 加速结构的类型。取值与 VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR 与
 * _BOTTOM_LEVEL_KHR 相同，也与 DDI 的枚举相同；OMM 数组（2）只在 D3D12 一侧有，
 * 不对应 VkAccelerationStructureTypeKHR 的取值。 */
enum d3d12_rt_structure_type {
   D3D12_RT_STRUCTURE_TOP_LEVEL = 0,
   D3D12_RT_STRUCTURE_BOTTOM_LEVEL = 1,
   D3D12_RT_STRUCTURE_OPACITY_MICROMAP_ARRAY = 2,
};

/* 几何的类型。取值与 VK_GEOMETRY_TYPE_TRIANGLES_KHR 与 _AABBS_KHR 相同，也与
 * DDI 的枚举相同（三角形 0、AABB 1）。DDI 的第三个取值是
 * D3D12DDI_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES_0110（2，D12-ADV-RT 的 T89）：
 * 三角形几何加一份 OMM 链接。Vulkan 没有 OMM 几何类型（链接走三角形几何的 pNext），
 * 所以中立编号仍写 TRIANGLES，OMM 的部分用 struct d3d12_rt_geometry 的六个
 * omm_* 字段表达（omm_linked 为真表示这份几何带链接）。 */
enum d3d12_rt_geometry_type {
   D3D12_RT_GEOMETRY_TRIANGLES = 0,
   D3D12_RT_GEOMETRY_PROCEDURAL_PRIMITIVE_AABBS = 1,
};

/* OMM 链接的索引类型（D12-ADV-RT 的 T89）。取值与 PanVK 一侧的
 * PAN_OMM_INDEX_*（bvh/pan_bvh.h）相同，两边由后端一侧的编译期断言对上。
 * 不是 VkIndexType 的取值：D3D12 的 OMM 索引还允许 U8 与"无索引缓冲"
 * （没有下标缓冲时三角形的序号就是 OMM 数组的项号），Vulkan 只交 U16/U32 与无。
 * 对应 DDI 的 OpacityMicromapIndexFormat：UNKNOWN（无）、R8_UINT、R16_UINT、
 * R32_UINT。 */
enum d3d12_rt_omm_index_type {
   D3D12_RT_OMM_INDEX_NONE = 0,
   D3D12_RT_OMM_INDEX_U8 = 1,
   D3D12_RT_OMM_INDEX_U16 = 2,
   D3D12_RT_OMM_INDEX_U32 = 3,
};

/* 三角形顶点格式的中立编号：VkFormat 的取值。层级 1.0 六种，层级 1.1 再加七种
 * [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:4329]；DXGI 与 VkFormat 的对应
 * 与 vkd3d-proton 的格式表同口径（[参考:
 * ext-src/vkd3d-proton/libs/vkd3d/utils.c:55-87]）。A2 分量对
 * R10G10B10A2_UNORM 被忽略，A8 分量对 8 位格式被忽略，这些由后端带着原格式使用。
 * 不属于这里 13 种的取值一律拒绝（含 R32G32B32A32_FLOAT 与 R8_UNORM）。 */
enum d3d12_rt_vertex_format {
   D3D12_RT_VERTEX_FORMAT_UNDEFINED = 0,
   D3D12_RT_VERTEX_FORMAT_R32G32_FLOAT = 103,
   D3D12_RT_VERTEX_FORMAT_R32G32B32_FLOAT = 106,
   D3D12_RT_VERTEX_FORMAT_R16G16_FLOAT = 83,
   D3D12_RT_VERTEX_FORMAT_R16G16B16A16_FLOAT = 97,
   D3D12_RT_VERTEX_FORMAT_R16G16_SNORM = 78,
   D3D12_RT_VERTEX_FORMAT_R16G16B16A16_SNORM = 92,
   D3D12_RT_VERTEX_FORMAT_R16G16B16A16_UNORM = 91,
   D3D12_RT_VERTEX_FORMAT_R16G16_UNORM = 77,
   D3D12_RT_VERTEX_FORMAT_A2B10G10R10_UNORM_PACK32 = 64,
   D3D12_RT_VERTEX_FORMAT_R8G8B8A8_UNORM = 37,
   D3D12_RT_VERTEX_FORMAT_R8G8_UNORM = 16,
   D3D12_RT_VERTEX_FORMAT_R8G8B8A8_SNORM = 38,
   D3D12_RT_VERTEX_FORMAT_R8G8_SNORM = 17,
};

/* 索引格式的中立编号：VkIndexType 的取值。索引缓冲只有无索引、R16_UINT 与
 * R32_UINT 三种 [参考: ext-src/DirectX-Specs/d3d/Raytracing.md:4328]，
 * R8_UINT 一类取值拒绝。 */
enum d3d12_rt_index_type {
   D3D12_RT_INDEX_TYPE_NONE = 1000165000,
   D3D12_RT_INDEX_TYPE_UINT16 = 0,
   D3D12_RT_INDEX_TYPE_UINT32 = 1,
};

/* 拷贝模式的中立编号：克隆、压缩、序列化与反序列化取
 * VkCopyAccelerationStructureModeKHR 的取值；工具可视化（DDI 的
 * VISUALIZATION_DECODE_FOR_TOOLS，取值 2）取本驱动自己的编号 4，它不是 Vulkan
 * 的取值（D3D12 的这一个模式不在公开的 Vulkan API 里，见模块文档
 * rk3588gpu-win/docs/d3d12/advanced/raytracing/design.md"工具可视化"一节）。DDI 的 SERIALIZE
 * （3）与 DESERIALIZE（4）分别换成中立编号 2 与 3。 */
enum d3d12_rt_copy_mode {
   D3D12_RT_COPY_MODE_CLONE = 0,
   D3D12_RT_COPY_MODE_COMPACT = 1,
   D3D12_RT_COPY_MODE_SERIALIZE = 2,
   D3D12_RT_COPY_MODE_DESERIALIZE = 3,
   D3D12_RT_COPY_MODE_VISUALIZE = 4,
};

/* 构建后信息的四种类型与 DDI 的枚举同值。目标字节数见
 * d3d12_rt_postbuild_info_size。 */
enum d3d12_rt_postbuild_info_type {
   D3D12_RT_POSTBUILD_INFO_COMPACTED_SIZE = 0,
   D3D12_RT_POSTBUILD_INFO_TOOLS_VISUALIZATION = 1,
   D3D12_RT_POSTBUILD_INFO_SERIALIZATION = 2,
   D3D12_RT_POSTBUILD_INFO_CURRENT_SIZE = 3,
};

/* 不透明度微图数组（D12-ADV-RT 的 T88）。D3D12 的构建、预建信息、构建后信息与
 * 拷贝四个入口与加速结构共用，结构类型多一个 OPACITY_MICROMAP_ARRAY（取值 2，
 * DDI 名带 _0110 后缀）。本驱动的 OMM 数组格式在 bvh/pan_omm.h：64 字节头（第一个
 * 双字是魔数 0x314d4d4f）、每项 8 字节的逐项描述、按"细分级 × 格式"分组的数据区。
 * 这里只放前端核对要用的取值，布局与大小由 PanVK 一侧的纯函数算（经后端表取，
 * 见 d3d12_rt_backend.h 光线追踪一节的 rt_omm_build_sizes）。 */
#define D3D12_RT_OMM_ALIGNMENT 128
#define D3D12_RT_OMM_HEADER_SIZE 64
#define D3D12_RT_OMM_DESC_SIZE 8
#define D3D12_RT_OMM_MAX_SUBDIVISION 12
#define D3D12_RT_OMM_GROUP_COUNT 26
#define D3D12_RT_OMM_SERIALIZATION_HEADER_SIZE 56
#define D3D12_RT_OMM_MAGIC 0x314d4d4fu
#define D3D12_RT_OMM_FORMAT_2_STATE 1
#define D3D12_RT_OMM_FORMAT_4_STATE 2

/* OMM 数组构建标志的已知位：ALLOW_COMPACTION（0x2）、PREFER_FAST_TRACE（0x4）、
 * PREFER_FAST_BUILD（0x8）与 MINIMIZE_MEMORY（0x10）。ALLOW_UPDATE（0x1）与
 * PERFORM_UPDATE（0x20）对 OMM 数组构建无效，和表外的位一样拒绝。 */
#define D3D12_RT_OMM_BUILD_FLAGS_KNOWN 0x1eu

/* 一份 OMM 数组构建的中立描述。直方图在核对时换成 26 个"细分级 × 格式"组的项数
 * （组号与 PanVK 的 pan_omm_group_index 相同），triangle_count 是各组的项数之和；
 * input_buffer 与 desc_address 是应用的原始数据与逐项描述数组的 GPU 地址，
 * desc_stride 是逐项描述的步长（至少 8）。后端按这一份算预建大小并录构建。 */
struct d3d12_rt_omm_build_desc {
   uint32_t triangle_count;
   uint32_t counts[D3D12_RT_OMM_GROUP_COUNT];
   uint64_t input_buffer;
   uint64_t desc_address;
   uint64_t desc_stride;
};

/* 校验失败时的对象：字段名、该字段的原值与原因短语。形状与
 * d3d12_resource_rules.h 的 struct d3d12_resource_rules_error 相同，调用方把
 * 三个值写进一行日志（原因短语是英文）。 */
struct d3d12_rt_rules_error {
   const char *field;
   unsigned long long value;
   const char *reason;
};

/* 记一次拒绝。err 可以为空：只需要判定、不写日志的调用方传空。 */
static inline void
d3d12_rt_rules_reject(struct d3d12_rt_rules_error *err, const char *field,
                      unsigned long long value, const char *reason)
{
   if (err != NULL) {
      err->field = field;
      err->value = value;
      err->reason = reason;
   }
}

/* 地址是否按 alignment 对齐。alignment 必须是 2 的幂，调用方传本头的四个常量。
 * 地址 0 按任何对齐都算对齐（变换地址为 0 表示不变换）。 */
static inline int
d3d12_rt_address_aligned(uint64_t address, uint64_t alignment)
{
   return (address & (alignment - 1)) == 0;
}

/* 加速结构的目标、源与草稿地址按 256 字节对齐。 */
static inline int
d3d12_rt_acceleration_structure_address_aligned(uint64_t address)
{
   return d3d12_rt_address_aligned(
      address, D3D12_RT_ACCELERATION_STRUCTURE_ALIGNMENT);
}

/* 实例描述数组（或指针数组）的地址按 16 字节对齐。 */
static inline int
d3d12_rt_instance_descs_address_aligned(uint64_t address)
{
   return d3d12_rt_address_aligned(address, D3D12_RT_INSTANCE_DESCS_ALIGNMENT);
}

/* AABB 数组的地址按 8 字节对齐。 */
static inline int
d3d12_rt_aabb_address_aligned(uint64_t address)
{
   return d3d12_rt_address_aligned(address, D3D12_RT_AABB_ALIGNMENT);
}

/* 构建后信息的目标字节数：COMPACTED_SIZE、TOOLS_VISUALIZATION 与
 * CURRENT_SIZE 各 8 字节，SERIALIZATION 是 16 字节（大小与底层指针个数）。
 * 表外的类型回 0。TOOLS_VISUALIZATION 写的是头部记的解码大小（工具据此为解码
 * 结果分配缓冲），结构本体由拷贝模式的 VISUALIZATION_DECODE_FOR_TOOLS 解码。 */
static inline uint64_t
d3d12_rt_postbuild_info_size(unsigned info_type)
{
   switch (info_type) {
   case D3D12_RT_POSTBUILD_INFO_COMPACTED_SIZE:
   case D3D12_RT_POSTBUILD_INFO_TOOLS_VISUALIZATION:
   case D3D12_RT_POSTBUILD_INFO_CURRENT_SIZE:
      return 8;
   case D3D12_RT_POSTBUILD_INFO_SERIALIZATION:
      return 16;
   default:
      return 0;
   }
}

/* 拷贝模式的换算。收下回 1 并把中立编号写进 out；拒绝回 0 并写出原值与原因。
 * 工具的 VISUALIZATION_DECODE_FOR_TOOLS 换成中立编号 4；表外的取值拒绝。 */
static inline int
d3d12_rt_copy_mode(unsigned mode, enum d3d12_rt_copy_mode *out,
                   struct d3d12_rt_rules_error *err)
{
   switch (mode) {
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE:
      *out = D3D12_RT_COPY_MODE_CLONE;
      return 1;
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT:
      *out = D3D12_RT_COPY_MODE_COMPACT;
      return 1;
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_SERIALIZE:
      *out = D3D12_RT_COPY_MODE_SERIALIZE;
      return 1;
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_DESERIALIZE:
      *out = D3D12_RT_COPY_MODE_DESERIALIZE;
      return 1;
   case D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_VISUALIZATION_DECODE_FOR_TOOLS:
      *out = D3D12_RT_COPY_MODE_VISUALIZE;
      return 1;
   default:
      d3d12_rt_rules_reject(err, "Mode", mode,
                            "is not a raytracing copy mode");
      return 0;
   }
}

/* 地址按 OMM 数组的 128 字节对齐（D3D12_RAYTRACING_OPACITY_MICROMAP_ARRAY_BYTE_
 * ALIGNMENT）。地址 0 按任何对齐都算对齐。 */
static inline int
d3d12_rt_omm_address_aligned(uint64_t address)
{
   return d3d12_rt_address_aligned(address, D3D12_RT_OMM_ALIGNMENT);
}

/* OMM 数组构建标志的核对：只收 d3d12_rt_omm_build_flags_ok 的已知位（0x1e）。
 * ALLOW_UPDATE 与 PERFORM_UPDATE 不在其中：本驱动的 OMM 数组不原地更新，更新源与
 * 更新草稿都不存在。收下回 1，拒绝回 0 并写出原值与原因。 */
static inline int
d3d12_rt_omm_build_flags_ok(unsigned flags, struct d3d12_rt_rules_error *err)
{
   if ((flags & ~D3D12_RT_OMM_BUILD_FLAGS_KNOWN) != 0) {
      d3d12_rt_rules_reject(
         err, "Flags", flags,
         "has bits outside the known opacity micromap build flags (0x1e; "
         "ALLOW_UPDATE 0x1 and PERFORM_UPDATE 0x20 are not allowed for an "
         "opacity micromap array)");
      return 0;
   }
   return 1;
}

/* 直方图换成 26 个组的项数与总项数。越界的细分级与未知格式拒绝（合法应用不会
 * 给）。组的次序与 PanVK 的 pan_omm_group_index 相同：细分级乘 2，四态加一。 */
static inline int
d3d12_rt_omm_histogram_convert(
   const D3D12DDI_RAYTRACING_OPACITY_MICROMAP_HISTOGRAM_ENTRY_0110 *entries,
   uint32_t entry_count, struct d3d12_rt_omm_build_desc *out,
   struct d3d12_rt_rules_error *err)
{
   uint64_t total = 0;

   memset(out->counts, 0, sizeof(out->counts));
   for (uint32_t i = 0; i < entry_count; i++) {
      const unsigned level = entries[i].SubdivisionLevel;
      const unsigned format = (unsigned)entries[i].Format;
      uint32_t group;

      if (level > D3D12_RT_OMM_MAX_SUBDIVISION) {
         d3d12_rt_rules_reject(
            err, "Histogram.SubdivisionLevel", level,
            "exceeds 12 (D3D12_RAYTRACING_OPACITY_MICROMAP_OC1_MAX_"
            "SUBDIVISION_LEVEL)");
         return 0;
      }
      if (format != D3D12_RT_OMM_FORMAT_2_STATE &&
          format != D3D12_RT_OMM_FORMAT_4_STATE) {
         d3d12_rt_rules_reject(err, "Histogram.Format", format,
                               "is not an opacity micromap format");
         return 0;
      }

      group = level * 2u +
              (format == D3D12_RT_OMM_FORMAT_4_STATE ? 1u : 0u);
      out->counts[group] += entries[i].Count;
      total += entries[i].Count;
   }

   if (total > UINT32_MAX) {
      d3d12_rt_rules_reject(err, "Histogram.Count", total,
                            "exceeds the 32-bit opacity micromap count");
      return 0;
   }
   out->triangle_count = (uint32_t)total;
   return 1;
}

/* 一份 OMM 数组构建输入的核对与换算（Type 为 OPACITY_MICROMAP_ARRAY）。核对次序：
 *   1. 类型是 OMM 数组、NumDescs 为 1、DescsLayout 为 ARRAY、描述非空（DXR 的
 *      D3D12_RAYTRACING_OPACITY_MICROMAP_ARRAY_DESC 一节：输入是单个描述，描述
 *      本身再指向若干 OMM）；
 *   2. 直方图每项的细分级 0～12、格式两态或四态；
 *   3. 输入缓冲按 128 字节对齐；项数不为 0 时地址非 0；
 *   4. 逐项描述的地址与步长按 4 字节对齐，项数不为 0 时步长至少 8。
 * 收下回 1 并把中立描述写进 out；拒绝回 0 并在 err 非空时写出第一个不合格的字段、
 * 原值与原因。标志另由 d3d12_rt_omm_build_flags_ok 核对（预建信息与构建共用本
 * 函数）。 */
static inline int
d3d12_rt_omm_build_desc_convert(
   const D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 *in,
   struct d3d12_rt_omm_build_desc *out, struct d3d12_rt_rules_error *err)
{
   const D3D12DDI_RAYTRACING_OPACITY_MICROMAP_ARRAY_DESC_0110 *desc;

   if (in == NULL) {
      d3d12_rt_rules_reject(err, "args", 0, "is NULL");
      return 0;
   }
   if (in->Type !=
       D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_OPACITY_MICROMAP_ARRAY_0110) {
      d3d12_rt_rules_reject(err, "Type", (unsigned)in->Type,
                            "is not an opacity micromap array");
      return 0;
   }
   if (in->NumDescs != 1) {
      d3d12_rt_rules_reject(err, "NumDescs", in->NumDescs,
                            "must be 1 for an opacity micromap array");
      return 0;
   }
   if (in->DescsLayout != D3D12DDI_ELEMENTS_LAYOUT_ARRAY) {
      d3d12_rt_rules_reject(err, "DescsLayout", (unsigned)in->DescsLayout,
                            "must be ARRAY for an opacity micromap array");
      return 0;
   }
   desc = in->pOpacityMicromapArrayDesc;
   if (desc == NULL) {
      d3d12_rt_rules_reject(err, "pOpacityMicromapArrayDesc", 0, "is NULL");
      return 0;
   }
   if (desc->NumOmmHistogramEntries != 0 && desc->pOmmHistogram == NULL) {
      d3d12_rt_rules_reject(err, "pOmmHistogram", 0,
                            "is NULL while NumOmmHistogramEntries is not 0");
      return 0;
   }
   if (!d3d12_rt_omm_histogram_convert(desc->pOmmHistogram,
                                       desc->NumOmmHistogramEntries, out, err))
      return 0;

   if (out->triangle_count != 0 && desc->InputBuffer == 0) {
      d3d12_rt_rules_reject(err, "InputBuffer", 0,
                            "is 0 while the histogram has entries");
      return 0;
   }
   if (!d3d12_rt_omm_address_aligned(desc->InputBuffer)) {
      d3d12_rt_rules_reject(err, "InputBuffer", desc->InputBuffer,
                            "is not 128-byte aligned");
      return 0;
   }
   if ((desc->PerOmmDescs.StartAddress & 3u) != 0) {
      d3d12_rt_rules_reject(err, "PerOmmDescs.StartAddress",
                            desc->PerOmmDescs.StartAddress,
                            "is not 4-byte aligned");
      return 0;
   }
   if ((desc->PerOmmDescs.StrideInBytes & 3u) != 0) {
      d3d12_rt_rules_reject(err, "PerOmmDescs.StrideInBytes",
                            desc->PerOmmDescs.StrideInBytes,
                            "is not 4-byte aligned");
      return 0;
   }
   if (out->triangle_count != 0 &&
       desc->PerOmmDescs.StrideInBytes < D3D12_RT_OMM_DESC_SIZE) {
      d3d12_rt_rules_reject(err, "PerOmmDescs.StrideInBytes",
                            desc->PerOmmDescs.StrideInBytes,
                            "is smaller than one 8-byte opacity micromap desc");
      return 0;
   }

   out->input_buffer = desc->InputBuffer;
   out->desc_address = desc->PerOmmDescs.StartAddress;
   out->desc_stride = desc->PerOmmDescs.StrideInBytes;
   return 1;
}

/* 一份几何的中立描述。三角形填顶点与索引的各字段、AABB 留 0 且顶点格式是
 * UNDEFINED、索引类型是 NONE；AABB 填步长与地址、三角形的 AABB 字段留 0。
 * primitive_count 是三角形个数（IndexCount / 3 或无索引时 VertexCount / 3）或
 * AABB 个数；max_vertex 是 max(1, VertexCount) - 1，AABB 为 0。
 *
 * OMM 链接（D12-ADV-RT 的 T89）：DDI 的 OMM_TRIANGLES_0110 几何在这一份结构里仍是
 * type = D3D12_RT_GEOMETRY_TRIANGLES（Vulkan 没有 OMM 几何类型），多出的六个
 * omm_* 字段就是那份链接，omm_linked 为真表示带链接（其余五字段才有效）。普通
 * 三角形与 AABB 几何的这六个字段一律为 0 或假。字段名是两端约定的接口名：PanVK
 * 一侧（panvk_d3d12.h 的同形结构）按同一组名字取值。 */
struct d3d12_rt_geometry {
   enum d3d12_rt_geometry_type type;
   unsigned flags;
   enum d3d12_rt_vertex_format vertex_format;
   uint64_t vertex_stride;
   unsigned vertex_count;
   uint64_t vertex_address;
   enum d3d12_rt_index_type index_type;
   uint64_t index_address;
   uint64_t transform_address;
   uint64_t aabb_stride;
   uint64_t aabb_address;
   uint32_t primitive_count;
   uint32_t max_vertex;
   /* OMM 链接：OMM 数组的 GPU 地址（0 表示这份几何只用特殊下标、不指 OMM 数组）、
    * 索引缓冲的地址与步长、索引类型、BaseLocation（原值）。BaseLocation 只加在
    * 非特殊的 OMM 下标上，−1～−4 四个特殊下标不加；加哪一位由编码一遍在写下标时
    * 做（T84、T85 的同一口径），前端只把原值交下去。 */
   bool omm_linked;
   uint64_t omm_array_address;
   uint64_t omm_index_address;
   uint64_t omm_index_stride;
   enum d3d12_rt_omm_index_type omm_index_type;
   uint32_t omm_base_location;
};

/* 一次构建的中立描述。flags 是已知八位构建标志的原值（0x3f 加 OMM 的 0x40 与
 * 0x80；取值与 Vulkan 的同名位相同，ALLOW_DATA_ACCESS 那位被拒、不会出现在这里。
 * PERFORM_UPDATE 不含在里面，单列成 update）；顶层的 geometry_count 为 0、
 * geometries 为空，实例个数取 instance_count，实例描述数组的地址取
 * instance_address（指针数组时 instance_array_of_pointers 为真）。实例描述的内容
 * 前端不读：六个实例标志（含 OMM 的两位）随实例数据原样进构建。底层的
 * geometry_count 是几何个数，geometries 指向调用方提供的数组。 */
struct d3d12_rt_build_desc {
   enum d3d12_rt_structure_type type;
   unsigned flags;
   bool update;
   uint32_t geometry_count;
   struct d3d12_rt_geometry *geometries;
   uint32_t instance_count;
   uint64_t instance_address;
   bool instance_array_of_pointers;
};

/* 一次构建的项数是否在上限之内：顶层按实例个数、底层按几何个数。类型不是
 * 顶层与底层时回 0。 */
static inline int
d3d12_rt_build_count_valid(unsigned type, uint32_t count)
{
   switch (type) {
   case D3D12_RT_STRUCTURE_TOP_LEVEL:
      return count <= D3D12_RT_MAX_INSTANCES;
   case D3D12_RT_STRUCTURE_BOTTOM_LEVEL:
      return count <= D3D12_RT_MAX_GEOMETRIES;
   default:
      return 0;
   }
}

/* 三角形顶点格式的换算。收下回 1 并把中立编号写进 out，收不下回 0。 */
static inline int
d3d12_rt_vertex_format(DXGI_FORMAT format, enum d3d12_rt_vertex_format *out)
{
   switch (format) {
   case DXGI_FORMAT_R32G32_FLOAT:
      *out = D3D12_RT_VERTEX_FORMAT_R32G32_FLOAT;
      return 1;
   case DXGI_FORMAT_R32G32B32_FLOAT:
      *out = D3D12_RT_VERTEX_FORMAT_R32G32B32_FLOAT;
      return 1;
   case DXGI_FORMAT_R16G16_FLOAT:
      *out = D3D12_RT_VERTEX_FORMAT_R16G16_FLOAT;
      return 1;
   case DXGI_FORMAT_R16G16B16A16_FLOAT:
      *out = D3D12_RT_VERTEX_FORMAT_R16G16B16A16_FLOAT;
      return 1;
   case DXGI_FORMAT_R16G16_SNORM:
      *out = D3D12_RT_VERTEX_FORMAT_R16G16_SNORM;
      return 1;
   case DXGI_FORMAT_R16G16B16A16_SNORM:
      *out = D3D12_RT_VERTEX_FORMAT_R16G16B16A16_SNORM;
      return 1;
   case DXGI_FORMAT_R16G16B16A16_UNORM:
      *out = D3D12_RT_VERTEX_FORMAT_R16G16B16A16_UNORM;
      return 1;
   case DXGI_FORMAT_R16G16_UNORM:
      *out = D3D12_RT_VERTEX_FORMAT_R16G16_UNORM;
      return 1;
   case DXGI_FORMAT_R10G10B10A2_UNORM:
      *out = D3D12_RT_VERTEX_FORMAT_A2B10G10R10_UNORM_PACK32;
      return 1;
   case DXGI_FORMAT_R8G8B8A8_UNORM:
      *out = D3D12_RT_VERTEX_FORMAT_R8G8B8A8_UNORM;
      return 1;
   case DXGI_FORMAT_R8G8_UNORM:
      *out = D3D12_RT_VERTEX_FORMAT_R8G8_UNORM;
      return 1;
   case DXGI_FORMAT_R8G8B8A8_SNORM:
      *out = D3D12_RT_VERTEX_FORMAT_R8G8B8A8_SNORM;
      return 1;
   case DXGI_FORMAT_R8G8_SNORM:
      *out = D3D12_RT_VERTEX_FORMAT_R8G8_SNORM;
      return 1;
   default:
      return 0;
   }
}

/* 索引格式的换算。收下回 1 并把中立编号写进 out，收不下回 0。 */
static inline int
d3d12_rt_index_type(DXGI_FORMAT format, enum d3d12_rt_index_type *out)
{
   switch (format) {
   case DXGI_FORMAT_UNKNOWN:
      *out = D3D12_RT_INDEX_TYPE_NONE;
      return 1;
   case DXGI_FORMAT_R16_UINT:
      *out = D3D12_RT_INDEX_TYPE_UINT16;
      return 1;
   case DXGI_FORMAT_R32_UINT:
      *out = D3D12_RT_INDEX_TYPE_UINT32;
      return 1;
   default:
      return 0;
   }
}

/* OMM 链接的索引格式换算（D12-ADV-RT 的 T89）：UNKNOWN 是无索引缓冲，R8_UINT、
 * R16_UINT 与 R32_UINT 是三种宽度的下标缓冲。其余取值收不下，回 0。 */
static inline int
d3d12_rt_omm_index_format(DXGI_FORMAT format,
                          enum d3d12_rt_omm_index_type *out)
{
   switch (format) {
   case DXGI_FORMAT_UNKNOWN:
      *out = D3D12_RT_OMM_INDEX_NONE;
      return 1;
   case DXGI_FORMAT_R8_UINT:
      *out = D3D12_RT_OMM_INDEX_U8;
      return 1;
   case DXGI_FORMAT_R16_UINT:
      *out = D3D12_RT_OMM_INDEX_U16;
      return 1;
   case DXGI_FORMAT_R32_UINT:
      *out = D3D12_RT_OMM_INDEX_U32;
      return 1;
   default:
      return 0;
   }
}

/* OMM 索引的字节宽度：无索引缓冲 0、U8 1、U16 2、U32 4，表外取值回 0（调用方先
 * 用 d3d12_rt_omm_index_format 核对过，走不到）。 */
static inline unsigned
d3d12_rt_omm_index_width(enum d3d12_rt_omm_index_type type)
{
   switch (type) {
   case D3D12_RT_OMM_INDEX_U8:
      return 1;
   case D3D12_RT_OMM_INDEX_U16:
      return 2;
   case D3D12_RT_OMM_INDEX_U32:
      return 4;
   default:
      return 0;
   }
}

/* 构建输入的核对与换算。args 是 DDI 的构建入参；out 非空时写中立描述，geometries
 * 非空时按 NumDescs 逐份写底层的几何（调用方按核对后的个数提供数组）。三者都可
 * 以传空：out 与 geometries 都为空时只核对。收下回 1；拒绝回 0，并在 err 非空
 * 时写出第一个不合格的字段、原值与原因。拒绝时 out 的内容没有意义，调用方丢弃。
 *
 * 核对次序（ext-src/DirectX-Specs/d3d/Raytracing.md:4105-4350）：
 *   1. Type 是顶层或底层；
 *   2. Flags 只含已知的八位（0x3f 加 OMM 的 0x40、0x80）；ALLOW_DATA_ACCESS
 *      （0x100）单列成一条拒绝（它不是 Vulkan 的第 8 位，见上面的标志表）；
 *      PERFORM_UPDATE 时源地址非 0，否则源地址是 0（"this address must be NULL"，
 *      原地更新时源等于目标）；
 *   3. DescsLayout 是数组或指针数组；
 *   4. 顶层实例数、底层几何个数不超过 2^24；底层的几何数组与指针数组的每一项
 *      非空；
 *   5. 每份几何：类型在三种之内（三角形、AABB 与 OMM 三角形，最后一种按三角形
 *      参与混用判定）、三角形与 AABB 不混用、几何标志只含已知两位、顶点格式 13
 *      种、索引格式 3 种、变换地址 16 字节对齐、AABB 步长是 8 的倍数；
 *   6. OMM 三角形几何另核 pTriangles 与 pOmmLinkage 非空、OMM 索引格式四种、
 *      无索引缓冲时索引地址与步长都是 0、有索引缓冲时步长不小于索引宽度且是它的
 *      整数倍、索引地址按索引宽度对齐、OMM 数组地址按 128 字节对齐；
 *   7. 底层的图元总数不超过 2^29。
 * 地址对齐（目标、草稿 256，实例 16，AABB 地址 8）由构建入口另核，用上面三个
 * 地址函数。 */
static inline int
d3d12_rt_build_desc_convert(
   const D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 *args,
   struct d3d12_rt_build_desc *out,
   struct d3d12_rt_geometry *geometries,
   struct d3d12_rt_rules_error *err)
{
   const D3D12DDI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS_0054 *in;
   unsigned flags;
   uint32_t i;
   uint64_t total_primitives = 0;
   unsigned first_geometry_type = 0;
   int have_geometry_type = 0;

   if (args == NULL) {
      d3d12_rt_rules_reject(err, "args", 0, "is NULL");
      return 0;
   }
   in = &args->Inputs;

   if (in->Type != D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL &&
       in->Type !=
          D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL) {
      d3d12_rt_rules_reject(err, "Type", (unsigned)in->Type,
                            "is not a raytracing structure type");
      return 0;
   }

   flags = (unsigned)in->Flags;
   if ((flags & D3D12_RT_BUILD_FLAG_ALLOW_DATA_ACCESS) != 0) {
      d3d12_rt_rules_reject(
         err, "Flags", flags,
         "has ALLOW_DATA_ACCESS_0110 0x100, which is not implemented (this "
         "driver does not implement triangle vertex position data access, "
         "and 0x100 must not be passed down as Vulkan bit 8, ALLOW_OPACITY_"
         "MICROMAP_DATA_UPDATE_BIT_EXT)");
      return 0;
   }
   if ((flags & ~D3D12_RT_BUILD_FLAGS_KNOWN) != 0) {
      d3d12_rt_rules_reject(
         err, "Flags", flags,
         "has bits outside the known build flags (0xff)");
      return 0;
   }

   if ((flags & D3D12_RT_BUILD_FLAG_PERFORM_UPDATE) != 0) {
      if (args->SourceAccelerationStructureData == 0) {
         d3d12_rt_rules_reject(err, "SourceAccelerationStructureData", 0,
                               "is 0 while PERFORM_UPDATE is set");
         return 0;
      }
   } else if (args->SourceAccelerationStructureData != 0) {
      d3d12_rt_rules_reject(
         err, "SourceAccelerationStructureData",
         args->SourceAccelerationStructureData,
         "is not 0 while PERFORM_UPDATE is not set");
      return 0;
   }

   if (in->DescsLayout != D3D12DDI_ELEMENTS_LAYOUT_ARRAY &&
       in->DescsLayout != D3D12DDI_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS) {
      d3d12_rt_rules_reject(err, "DescsLayout", (unsigned)in->DescsLayout,
                            "is not a raytracing elements layout");
      return 0;
   }

   if (!d3d12_rt_build_count_valid((unsigned)in->Type, in->NumDescs)) {
      if (in->Type ==
          D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL) {
         d3d12_rt_rules_reject(
            err, "NumDescs", in->NumDescs,
            "exceeds 16777216 "
            "(D3D12_RAYTRACING_MAX_INSTANCES_PER_TOP_LEVEL_ACCELERATION_"
            "STRUCTURE)");
      } else {
         d3d12_rt_rules_reject(
            err, "NumDescs", in->NumDescs,
            "exceeds 16777216 "
            "(D3D12_RAYTRACING_MAX_GEOMETRIES_PER_BOTTOM_LEVEL_ACCELERATION_"
            "STRUCTURE)");
      }
      return 0;
   }

   if (in->Type ==
       D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL &&
       in->NumDescs != 0) {
      if (in->DescsLayout == D3D12DDI_ELEMENTS_LAYOUT_ARRAY) {
         if (in->pGeometryDescs == NULL) {
            d3d12_rt_rules_reject(err, "pGeometryDescs", 0,
                                  "is NULL while NumDescs is not 0");
            return 0;
         }
      } else if (in->ppGeometryDescs == NULL) {
         d3d12_rt_rules_reject(err, "ppGeometryDescs", 0,
                               "is NULL while NumDescs is not 0");
         return 0;
      }
   }

   if (out != NULL) {
      out->type = (enum d3d12_rt_structure_type)in->Type;
      out->flags = flags & ~D3D12_RT_BUILD_FLAG_PERFORM_UPDATE;
      out->update = (flags & D3D12_RT_BUILD_FLAG_PERFORM_UPDATE) != 0;
      out->geometry_count = 0;
      out->geometries = NULL;
      out->instance_count = 0;
      out->instance_address = 0;
      out->instance_array_of_pointers = false;
      if (in->Type ==
          D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL) {
         out->instance_count = in->NumDescs;
         out->instance_address = in->InstanceDescs;
         out->instance_array_of_pointers =
            in->DescsLayout == D3D12DDI_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS;
      } else {
         out->geometry_count = in->NumDescs;
         out->geometries = geometries;
      }
   }

   if (in->Type != D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL)
      return 1;

   for (i = 0; i < in->NumDescs; i++) {
      const D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 *geom;
      const D3D12DDI_RAYTRACING_GEOMETRY_TRIANGLES_DESC_0054 *tri = NULL;
      const D3D12DDI_RAYTRACING_GEOMETRY_OMM_LINKAGE_DESC_0110 *omm = NULL;
      enum d3d12_rt_vertex_format vertex_format =
         D3D12_RT_VERTEX_FORMAT_UNDEFINED;
      enum d3d12_rt_index_type index_type = D3D12_RT_INDEX_TYPE_NONE;
      enum d3d12_rt_omm_index_type omm_index = D3D12_RT_OMM_INDEX_NONE;
      unsigned geom_flags;
      unsigned mixed_type;
      bool is_omm;
      uint64_t primitive_count;
      uint64_t max_vertex = 0;

      if (in->DescsLayout == D3D12DDI_ELEMENTS_LAYOUT_ARRAY) {
         geom = &in->pGeometryDescs[i];
      } else {
         geom = in->ppGeometryDescs[i];
         if (geom == NULL) {
            d3d12_rt_rules_reject(
               err, "ppGeometryDescs", i,
               "has a NULL entry (the geometry desc at this index is NULL)");
            return 0;
         }
      }

      /* 几何类型三种：三角形、AABB 与 OMM 三角形（0110 档，2）。OMM 三角形在
       * 混用判定里按三角形算：同一份底层结构里三角形与 OMM 三角形可以并存，
       * 与 AABB 不能并存。 */
      is_omm = geom->Type ==
               D3D12DDI_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES_0110;
      if (geom->Type !=
             D3D12DDI_RAYTRACING_GEOMETRY_TYPE_TRIANGLES &&
          geom->Type !=
             D3D12DDI_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS &&
          !is_omm) {
         d3d12_rt_rules_reject(err, "Geometry.Type", (unsigned)geom->Type,
                               "is not a raytracing geometry type");
         return 0;
      }
      mixed_type = is_omm ? (unsigned)D3D12DDI_RAYTRACING_GEOMETRY_TYPE_TRIANGLES
                          : (unsigned)geom->Type;
      if (have_geometry_type && mixed_type != first_geometry_type) {
         d3d12_rt_rules_reject(
            err, "Geometry.Type", (unsigned)geom->Type,
            "mixes triangle and AABB geometries in one bottom-level structure");
         return 0;
      }
      first_geometry_type = mixed_type;
      have_geometry_type = 1;

      geom_flags = (unsigned)geom->Flags;
      if ((geom_flags & ~D3D12_RT_GEOMETRY_FLAGS_KNOWN) != 0) {
         d3d12_rt_rules_reject(
            err, "Geometry.Flags", geom_flags,
            "has bits outside the known geometry flags (0x3)");
         return 0;
      }

      /* 三角形的字段：普通三角形在 Triangles 一格，OMM 三角形在
       * OMMTriangles.pTriangles 指的那一份。两份都要求指针非空。 */
      if (is_omm) {
         if (geom->OMMTriangles.pTriangles == NULL) {
            d3d12_rt_rules_reject(
               err, "Geometry.OMMTriangles.pTriangles", 0,
               "is NULL while the geometry type is OMM_TRIANGLES_0110");
            return 0;
         }
         if (geom->OMMTriangles.pOmmLinkage == NULL) {
            d3d12_rt_rules_reject(
               err, "Geometry.OMMTriangles.pOmmLinkage", 0,
               "is NULL while the geometry type is OMM_TRIANGLES_0110 (an "
               "OMM triangle geometry always carries its linkage)");
            return 0;
         }
         tri = geom->OMMTriangles.pTriangles;
         omm = geom->OMMTriangles.pOmmLinkage;
      } else if (geom->Type == D3D12DDI_RAYTRACING_GEOMETRY_TYPE_TRIANGLES) {
         tri = &geom->Triangles;
      }

      if (tri != NULL) {
         if (!d3d12_rt_vertex_format(tri->VertexFormat, &vertex_format)) {
            d3d12_rt_rules_reject(err, "Geometry.VertexFormat",
                                  (unsigned)tri->VertexFormat,
                                  "is not a raytracing vertex format");
            return 0;
         }
         if (!d3d12_rt_index_type(tri->IndexFormat, &index_type)) {
            d3d12_rt_rules_reject(err, "Geometry.IndexFormat",
                                  (unsigned)tri->IndexFormat,
                                  "is not a raytracing index format");
            return 0;
         }
         if (!d3d12_rt_address_aligned(tri->ColumnMajorTransform3x4,
                                       D3D12_RT_TRANSFORM3X4_ALIGNMENT)) {
            d3d12_rt_rules_reject(err, "Geometry.Transform3x4",
                                  tri->ColumnMajorTransform3x4,
                                  "is not 16-byte aligned");
            return 0;
         }

         /* OMM 链接的核对（只有 OMM 三角形几何带链接）：索引格式四种；没有索引
          * 缓冲时索引地址与步长都是 0（三角形的序号就是 OMM 数组的项号）；有索引
          * 缓冲时步长是索引宽度的整数倍（DXR 原文只要求"地址与步长按索引格式的字节
          * 数对齐"，[参考: ext-src/DirectX-Specs/d3d/Raytracing.md:4472]，因此不要求
          * 步长不小于一个索引的宽度：步长 0 表示所有三角形读同一项，规范允许）、索引
          * 地址不为 0（格式不是 UNKNOWN 时内部会按 U8/U16/U32 从该地址读下标，见
          * pan_bvh.h 的 pan_bvh_omm_index）且按索引宽度对齐；OMM 数组的地址按 128
          * 字节对齐（D3D12_RAYTRACING_OPACITY_MICROMAP_ARRAY_BYTE_ALIGNMENT，地址
          * 0 表示这份几何只用特殊下标，按对齐算）。 */
         if (omm != NULL) {
            if (!d3d12_rt_omm_index_format(omm->OpacityMicromapIndexFormat,
                                           &omm_index)) {
               d3d12_rt_rules_reject(
                  err, "Geometry.OmmLinkage.OpacityMicromapIndexFormat",
                  (unsigned)omm->OpacityMicromapIndexFormat,
                  "is not an opacity micromap index format (UNKNOWN, R8_UINT, "
                  "R16_UINT or R32_UINT)");
               return 0;
            }
            if (omm_index == D3D12_RT_OMM_INDEX_NONE) {
               if (omm->OpacityMicromapIndexBuffer.StartAddress != 0) {
                  d3d12_rt_rules_reject(
                     err,
                     "Geometry.OmmLinkage.OpacityMicromapIndexBuffer."
                     "StartAddress",
                     omm->OpacityMicromapIndexBuffer.StartAddress,
                     "is not 0 while the opacity micromap index format is "
                     "UNKNOWN (the triangle index is the micromap index)");
                  return 0;
               }
               if (omm->OpacityMicromapIndexBuffer.StrideInBytes != 0) {
                  d3d12_rt_rules_reject(
                     err,
                     "Geometry.OmmLinkage.OpacityMicromapIndexBuffer."
                     "StrideInBytes",
                     omm->OpacityMicromapIndexBuffer.StrideInBytes,
                     "is not 0 while the opacity micromap index format is "
                     "UNKNOWN (the triangle index is the micromap index)");
                  return 0;
               }
            } else {
               const unsigned omm_width =
                  d3d12_rt_omm_index_width(omm_index);

               /* 格式不是 UNKNOWN 却没有索引缓冲：内部按格式宽度从这个地址读下标
                * （pan_bvh.h 的 pan_bvh_omm_index 加到 index_buffer 上再解引用），
                * 地址 0 会去读 0 号地址，必须在这里拒绝。原因行按格式点名。 */
               if (omm->OpacityMicromapIndexBuffer.StartAddress == 0) {
                  d3d12_rt_rules_reject(
                     err,
                     "Geometry.OmmLinkage.OpacityMicromapIndexBuffer."
                     "StartAddress",
                     0,
                     omm_index == D3D12_RT_OMM_INDEX_U8
                        ? "is 0 while the opacity micromap index format is "
                          "R8_UINT (the 8-bit index would be read at address 0)"
                        : omm_index == D3D12_RT_OMM_INDEX_U16
                             ? "is 0 while the opacity micromap index format is "
                               "R16_UINT (the 16-bit index would be read at "
                               "address 0)"
                             : "is 0 while the opacity micromap index format is "
                               "R32_UINT (the 32-bit index would be read at "
                               "address 0)");
                  return 0;
               }
               /* 只核整数倍：DXR 要求"地址与步长按索引格式的字节数对齐"
                * （[参考: ext-src/DirectX-Specs/d3d/Raytracing.md:4472]），没有
                * "步长不小于一个索引"这一条。步长 0 全部三角形读第一项，规范允许。 */
               if ((omm->OpacityMicromapIndexBuffer.StrideInBytes %
                    omm_width) != 0) {
                  d3d12_rt_rules_reject(
                     err,
                     "Geometry.OmmLinkage.OpacityMicromapIndexBuffer."
                     "StrideInBytes",
                     omm->OpacityMicromapIndexBuffer.StrideInBytes,
                     "is not a multiple of the opacity micromap index format "
                     "size (1, 2 or 4 bytes)");
                  return 0;
               }
               if ((omm->OpacityMicromapIndexBuffer.StartAddress %
                    omm_width) != 0) {
                  d3d12_rt_rules_reject(
                     err,
                     "Geometry.OmmLinkage.OpacityMicromapIndexBuffer."
                     "StartAddress",
                     omm->OpacityMicromapIndexBuffer.StartAddress,
                     "is not aligned to the opacity micromap index width "
                     "(1, 2 or 4 bytes)");
                  return 0;
               }
            }
            if (!d3d12_rt_omm_address_aligned(omm->OpacityMicromapArray)) {
               d3d12_rt_rules_reject(
                  err, "Geometry.OmmLinkage.OpacityMicromapArray",
                  omm->OpacityMicromapArray,
                  "is not 128-byte aligned (D3D12_RAYTRACING_OPACITY_"
                  "MICROMAP_ARRAY_BYTE_ALIGNMENT)");
               return 0;
            }
         }

         if (index_type == D3D12_RT_INDEX_TYPE_NONE) {
            primitive_count = tri->VertexCount / 3;
         } else {
            primitive_count = tri->IndexCount / 3;
         }
         max_vertex = (tri->VertexCount > 1 ? tri->VertexCount : 1) - 1;
      } else {
         if (geom->AABBs.AABBCount > D3D12_RT_MAX_PRIMITIVES) {
            d3d12_rt_rules_reject(
               err, "Geometry.AABBs.AABBCount", geom->AABBs.AABBCount,
               "exceeds 2^29 primitives in one bottom-level structure");
            return 0;
         }
         if ((geom->AABBs.AABBs.StrideInBytes &
              (D3D12_RT_AABB_ALIGNMENT - 1)) != 0) {
            d3d12_rt_rules_reject(
               err, "Geometry.AABBs.AABBs.StrideInBytes",
               geom->AABBs.AABBs.StrideInBytes,
               "is not a multiple of 8");
            return 0;
         }
         primitive_count = geom->AABBs.AABBCount;
      }

      total_primitives += primitive_count;
      if (total_primitives > D3D12_RT_MAX_PRIMITIVES) {
         d3d12_rt_rules_reject(
            err, "primitive count", total_primitives,
            "exceeds 2^29 primitives in one bottom-level structure");
         return 0;
      }

      if (out != NULL && geometries != NULL) {
         struct d3d12_rt_geometry *g = &geometries[i];

         memset(g, 0, sizeof(*g));
         g->type = tri != NULL ? D3D12_RT_GEOMETRY_TRIANGLES
                               : D3D12_RT_GEOMETRY_PROCEDURAL_PRIMITIVE_AABBS;
         g->flags = geom_flags & D3D12_RT_GEOMETRY_FLAGS_KNOWN;
         g->vertex_format = vertex_format;
         g->index_type = index_type;
         g->primitive_count = (uint32_t)primitive_count;
         g->max_vertex = (uint32_t)max_vertex;
         if (tri != NULL) {
            g->vertex_stride = tri->VertexBuffer.StrideInBytes;
            g->vertex_count = tri->VertexCount;
            g->vertex_address = tri->VertexBuffer.StartAddress;
            g->index_address = tri->IndexBuffer;
            g->transform_address = tri->ColumnMajorTransform3x4;
         } else {
            g->aabb_stride = geom->AABBs.AABBs.StrideInBytes;
            g->aabb_address = geom->AABBs.AABBs.StartAddress;
         }
         /* OMM 链接：OMM 数组的地址、索引缓冲的地址与步长、索引类型与
          * BaseLocation 原值交给后端。普通三角形与 AABB 几何的六个 omm_* 字段
          * 保持 memset 写下的 0（omm_linked 为假）。 */
         g->omm_linked = omm != NULL;
         if (omm != NULL) {
            g->omm_array_address = omm->OpacityMicromapArray;
            g->omm_index_address = omm->OpacityMicromapIndexBuffer.StartAddress;
            g->omm_index_stride =
               omm->OpacityMicromapIndexBuffer.StrideInBytes;
            g->omm_index_type = omm_index;
            g->omm_base_location = omm->OpacityMicromapBaseLocation;
         }
      }
   }

   return 1;
}

/* 只核对、不换算的快捷入口，供只需要判定的调用方使用。 */
static inline int
d3d12_rt_build_info_check(
   const D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 *args,
   struct d3d12_rt_rules_error *err)
{
   return d3d12_rt_build_desc_convert(args, NULL, NULL, err);
}

/* 驱动匹配标识的 32 字节：前 16 字节是 GUID 的内存表示，后 16 字节是版本数据。
 * 后端从 Vulkan 的驱动 UUID 与兼容 UUID 取这两个字段（expect.txt 的
 * "vk serialization header" 一节：driver_uuid@0、accel_struct_compat@16）。 */
#define D3D12_RT_DRIVER_IDENTIFIER_SIZE 32

/* 序列化加速结构的头是 DDI 的
 * D3D12DDI_SERIALIZED_RAYTRACING_ACCELERATION_STRUCTURE_HEADER_0054，共 56 字节：
 * 驱动匹配标识（16 字节 GUID 加 16 字节版本数据，偏移 0 与 16）之后是序列化大小含
 * 头@32 与反序列化后的大小@40 两个 64 位数，最后 @48 那 8 字节在 0054 里是一个 64
 * 位数的底层结构指针个数。0110 档的同名结构把那 8 字节拆成两个 32 位字段（union 的
 * NumBottomLevelAccelerationStructurePointersAfterHeader / NumBlocks 与紧随的
 * HeaderPostambleType），本驱动写的正是拆开后的这一份，与 bvh/pan_bvh.h 的
 * struct pan_accel_struct_serialization_header 同布局：
 *   - +48 是计数：顶层结构是头之后的底层结构指针个数，引用 OMM 数组的底层结构是块数
 *     1，其余是 0（pan_ser_count）；
 *   - +52 是后记类型：NONE 与 BOTTOM_LEVEL_POINTERS 同值 0、BLOCKS 是 0xffffffff
 *     （pan_ser_postamble_type）。
 * 版本数据在标识内的偏移 16；单测用编译期断言按 0054 的结构核对字段偏移与 sizeof
 * （拆开前后是同一位置）。 */

/* 比较一份序列化数据头里的驱动匹配标识与本驱动的标识，给出四种状态：
 *   1. 类型不是光线追踪加速结构：UNSUPPORTED_TYPE；
 *   2. 标识为空或 GUID 的 16 字节不同：UNRECOGNIZED；
 *   3. GUID 相同、版本数据的 16 字节不同：INCOMPATIBLE_VERSION；
 *   4. 都相同：COMPATIBLE_WITH_DEVICE。
 * GUID 按内存里的 16 字节比较，不按字段逐个比较（[参考:
 * ext-src/DirectX-Specs/d3d/Raytracing.md:3872-3962]）。 */
static inline D3D12DDI_DRIVER_MATCHING_IDENTIFIER_STATUS
d3d12_rt_check_driver_matching_identifier(
   D3D12DDI_SERIALIZED_DATA_TYPE type,
   const D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054 *identifier,
   const unsigned char driver_identifier[D3D12_RT_DRIVER_IDENTIFIER_SIZE])
{
   if (type != D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE)
      return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE;
   if (identifier == NULL)
      return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED;
   if (memcmp(&identifier->DriverOpaqueGUID, driver_identifier, sizeof(GUID)) !=
       0)
      return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED;
   if (memcmp(identifier->DriverOpaqueVersioningData,
              driver_identifier + sizeof(GUID), 16) != 0)
      return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_VERSION;
   return D3D12DDI_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE;
}

#endif /* D3D12_RT_RULES_H */
