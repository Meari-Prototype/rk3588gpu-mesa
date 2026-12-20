/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-CMD-RAYQ、D12-ADV-RT
 */

#ifndef PAN_BVH_BUILD_INTERFACE_H
#define PAN_BVH_BUILD_INTERFACE_H

/* 构建 BVH 的几份计算着色器的推常量结构，C 一侧与着色器共用。
 *
 * 结构照 RADV 的 mesa:src/amd/vulkan/bvh/build_interface.h（GFX10 一支所用到的几项），
 * 去掉只有 GFX12 的编码、更新两遍使用、以及本驱动不做压缩结点后不再需要的部分：
 * encode_gfx12_args、encode_triangles_gfx12_args、update_gfx12_args 与
 * RADV_BUILD_FLAG_* 里的 GFX12 项。
 */

#include "vk_build_interface.h"
#include "pan_bvh.h"

/* 构建输入里的 OMM 链接表，每份几何一项（编码与更新两遍的推常量给出这张表的
 * 设备地址）。index_buffer 是应用给的 OMM 下标缓冲（0 表示没有，三角形的序号即
 * OMM 数组的项号），index_stride 是每项字节数，index_format 取 PAN_OMM_INDEX_*，
 * base_triangle 是 VkAccelerationStructureTrianglesOpacityMicromapEXT 的
 * baseTriangle，micromap_addr 是这份几何引用的 OMM 数组地址，flags 的
 * PAN_OMM_INPUT_LINKED 位表示这份几何带 OMM 链接。这张表只用于构建，构建之后
 * 应用可以释放下标缓冲与 OMM 数组的引用关系由结构里的 OMM 链接表保存。 */
struct pan_accel_struct_omm_input {
   uint64_t index_buffer;
   uint64_t micromap_addr;
   uint32_t index_stride;
   uint32_t index_format;
   uint32_t base_triangle;
   uint32_t flags;
};

#ifndef VULKAN
static_assert(offsetof(struct pan_accel_struct_omm_input, index_buffer) == 0,
              "omm input index buffer offset");
static_assert(offsetof(struct pan_accel_struct_omm_input, micromap_addr) == 8,
              "omm input micromap address offset");
static_assert(offsetof(struct pan_accel_struct_omm_input, index_stride) == 16,
              "omm input index stride offset");
static_assert(offsetof(struct pan_accel_struct_omm_input, index_format) == 20,
              "omm input index format offset");
static_assert(offsetof(struct pan_accel_struct_omm_input, base_triangle) == 24,
              "omm input base triangle offset");
static_assert(offsetof(struct pan_accel_struct_omm_input, flags) == 28,
              "omm input flags offset");
static_assert(sizeof(struct pan_accel_struct_omm_input) == 32,
              "omm input size");
#endif

/* 编码一遍的推常量。output_bvh 是根结点的地址（加速结构起点加 bvh_offset），
 * output_bvh_offset 是根结点相对加速结构起点的偏移，编码里由它反推出头部地址。
 * omm_inputs 是 OMM 链接输入表的设备地址，0 表示没有几何带 OMM 链接。 */
struct encode_args {
   VOID_REF intermediate_bvh;
   VOID_REF output_bvh;
   REF(vk_ir_header) header;
   uint32_t output_bvh_offset;
   uint32_t leaf_node_count;
   uint32_t geometry_type;
   VOID_REF omm_inputs;
};

/* 头部一遍的推常量。src 是草稿区的中间头部，dst 是加速结构头部。
 * omm_geometry_count 是有几何带 OMM 链接时底层结构的几何份数（序列化大小要多算一个
 * 16 + 8·几何数 字节的块），没有几何带 OMM 链接时为 0。 */
struct header_args {
   REF(vk_ir_header) src;
   REF(pan_accel_struct_header) dst;
   uint32_t bvh_offset;
   uint32_t instance_count;
   uint32_t omm_geometry_count;
};

/* 拷贝一遍的模式。克隆（COPY）与压缩（COMPACT）搬的字节相同：本格式的结点号与
 * 父链接都是相对结构起点的偏移（见 pan_bvh.h），压缩后的结构本体与当前大小相同，
 * 两者都只是把结构本体搬到另一个地址；压缩另把目标头部的 d3d12_current_size 改成
 * compacted_size（DXR 规定压缩过的结构报压缩后大小）。序列化与反序列化各一种，见
 * copy.comp；反序列化同样把 d3d12_current_size 改成 compacted_size。RADV 只有 COPY、
 * SERIALIZE 与 DESERIALIZE 三种，前三个编号相同。 */
#define PAN_COPY_MODE_COPY        0
#define PAN_COPY_MODE_SERIALIZE   1
#define PAN_COPY_MODE_DESERIALIZE 2
#define PAN_COPY_MODE_COMPACT     3

/* 拷贝一遍的推常量。src_addr 与 dst_addr 是源与目标的加速结构地址：拷贝、压缩与
 * 序列化时 src_addr 是源结构的起点；序列化的 dst_addr 是应用给的序列化缓冲起点；
 * 反序列化时 src_addr 是序列化数据的起点、dst_addr 是结构起点。
 *
 * 序列化头的前 32 字节是两个 UUID，由调用者 0 写：driver_uuid 是本驱动物理设备的
 * driverUUID，compat_uuid 是本格式的兼容 UUID（pan_bvh.h 的 pan_bvh_compat_uuid
 * 生成）。各给 4 个 32 位字，着色器按缓冲的字节顺序逐个写，不使用 8 位的缓冲分量；
 * 反序列化不读这两项，调用方已按规范核对过兼容性。 */
struct copy_args {
   VOID_REF src_addr;
   VOID_REF dst_addr;
   uint32_t mode;
   uint32_t driver_uuid[4];
   uint32_t compat_uuid[4];
};

/* 可视化解码一遍的两遍：先填（头、描述与预填值），再解码被内部结点引用的叶。两遍
 * 是同一条管线，由推常量区分；两遍之间补一条"着色器写 → 着色器读写"的屏障。 */
#define PAN_DECODE_STAGE_FILL   0
#define PAN_DECODE_STAGE_LEAVES 1

/* 可视化解码一遍的推常量。src_addr 是加速结构的起点（头部在这里），dst_addr 是
 * 应用给的缓冲里目的地的 GPU 地址，dst_remaining 是从它起缓冲余下的字节数：
 * 头部记的解码大小大于它时两遍都什么也不写（录制时读不到头部，大小只能在这里判）。
 * stage 取 PAN_DECODE_STAGE_*。字段偏移在 C 与着色器的 std430 之间一致：src_addr 0、
 * dst_addr 8、dst_remaining 16、stage 24，大小 32。 */
struct decode_args {
   VOID_REF src_addr;
   VOID_REF dst_addr;
   uint64_t dst_remaining;
   uint32_t stage;
};

/* 更新一遍的额外构建标志，位号接在公共运行时的两个标志之后。RADV 在它之后还有
 * BVH8 一位，本驱动不做 BVH8，这一位空出不用。原地更新时源等于目标，内部结点
 * 不必从源写回。PAN_BUILD_FLAG_UPDATE_OMM 由
 * VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_OPACITY_MICROMAP_UPDATE_BIT_EXT 打开：
 * 更新一遍按新的 OMM 链接输入重写叶结点的下标，OMM 链接表由构建一侧重写。 */
#define PAN_BUILD_FLAG_UPDATE_IN_PLACE (1u << (VK_BUILD_FLAG_COUNT + 0))
#define PAN_BUILD_FLAG_UPDATE_OMM      (1u << (VK_BUILD_FLAG_COUNT + 2))

/* 更新一遍的推常量。src 与 dst 是加速结构头部的地址（原地更新时相同）；
 * internal_ready_count 是草稿区里内部结点就绪计数的地址；leaf_node_count 是本结构
 * 的叶结点总数；geom_data 是公共运行时按每个几何填的输入（first_id 是该几何第一个
 * 叶结点的序号）；primitive_count 是该几何的图元数。
 *
 * 更新一遍按几何分次派发，每次的派发大小是该几何的图元数。本驱动没有 RADV 的
 * PARTIAL_TG_EN，派发只能派整工作组，构建操作表的 cmd_dispatch_unaligned 会向上取整
 * 到工作组的倍数；多出的调用者要用 primitive_count 判越界后直接返回（见 update.comp
 * 的 main），不能靠工作组大小保证。
 *
 * 字段偏移在 C 与着色器的 std430 之间必须一致：src 0、dst 8、internal_ready_count 16、
 * leaf_node_count 24、geom_data 32（内嵌结构按 8 字节对齐，前面补 4 字节）、
 * primitive_count 80、omm_inputs 88，大小 96。C 一侧的偏移与大小由构建接线的单测用
 * 编译期断言核对，着色器一侧由 spirv-dis 读回同一组偏移。 */
struct update_args {
   REF(pan_accel_struct_header) src;
   REF(pan_accel_struct_header) dst;
   REF(uint32_t) internal_ready_count;
   uint32_t leaf_node_count;
   vk_bvh_geometry_data geom_data;
   uint32_t primitive_count;
   /* OMM 链接输入表的设备地址，0 表示更新时不重写下标（没有带
    * VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_OPACITY_MICROMAP_UPDATE_BIT_EXT）。 */
   VOID_REF omm_inputs;
};

/* 更新草稿区的布局，照 RADV 的 update_scratch_layout 的 GFX10 一支：只有内部结点的
 * 就绪计数一项，从草稿区起点开始，每个内部结点一个 32 位计数。更新一遍用原子加一
 * 检出儿子已全部处理完的父结点（见 update.comp）。内部结点的个数按
 * MAX2(leaf_node_count, 2) - 1，与公共运行时的 internal_count 和 RADV 相同。
 * RADV 在 BVH8 一路另外放每个几何的输入与每个内部结点的包围盒；本驱动的更新从推
 * 常量取几何、从目标结点已写好的儿子包围盒重算，两项都不需要。草稿区的总大小是
 * 内部结点个数乘 4，由构建操作表的 get_update_scratch_size 返回。 */
#define PAN_UPDATE_READY_COUNT_OFFSET 0
#define PAN_UPDATE_INTERNAL_NODE_COUNT(leaf_node_count) \
   ((leaf_node_count) > 2 ? (leaf_node_count) - 1 : 1)

#ifndef VULKAN
/* 更新草稿区里 OMM 链接输入表的起点：内部结点就绪计数之后，按 8 字节对齐
 * （输入表含 64 位字段，着色器的 TYPE 对齐是 8）。就绪计数只占前面的
 * 4 × 结点数个字节，余下的对齐空位不写。 */
static inline uint64_t
pan_bvh_update_omm_input_offset(uint32_t leaf_node_count)
{
   const uint64_t ready_end =
      PAN_UPDATE_READY_COUNT_OFFSET +
      (uint64_t)sizeof(uint32_t) *
         PAN_UPDATE_INTERNAL_NODE_COUNT(leaf_node_count);

   return (ready_end + 7) & ~UINT64_C(7);
}
#endif

#ifndef VULKAN
static_assert(PAN_BUILD_FLAG_UPDATE_IN_PLACE == (1u << (VK_BUILD_FLAG_COUNT + 0)),
              "update in place build flag bit");
static_assert(PAN_BUILD_FLAG_UPDATE_OMM == (1u << (VK_BUILD_FLAG_COUNT + 2)),
              "omm update build flag bit");
static_assert(offsetof(struct encode_args, omm_inputs) == 40,
              "encode omm inputs offset");
static_assert(sizeof(struct encode_args) == 48, "encode args size");
static_assert(offsetof(struct update_args, omm_inputs) == 88,
              "update omm inputs offset");
static_assert(sizeof(struct update_args) == 96, "update args size");
static_assert(sizeof(struct vk_ir_header) % 8 == 0,
              "encode omm inputs must start 8 byte aligned");
#endif

#ifdef VULKAN
/* 着色器一侧的引用类型：对齐照 C 一侧的天然对齐。 */
TYPE(pan_accel_struct_omm_input, 8);
#endif

#endif
