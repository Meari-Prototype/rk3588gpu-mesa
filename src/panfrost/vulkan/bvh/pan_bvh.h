/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-CMD-RAYQ、D12-ADV-RT
 */

#ifndef PAN_BVH_H
#define PAN_BVH_H

/* PanVK 的 BVH 格式：加速结构头部、三类叶结点、四叉内部结点与序列化头，以及结点号
 * 的编解码。C 一侧的构建、拷贝与遍历代码和编码、头部、拷贝、更新几份计算着色器共用
 * 这一份定义，因此字段只用 C 与 GLSL 都认识的基本类型，字段偏移与大小用 C 的
 * static_assert 固定。
 *
 * 结构与 RADV 的 GFX10 一支逐项相同，来源：
 *   - mesa:src/amd/vulkan/bvh/bvh.h：radv_accel_struct_header、
 *     radv_accel_struct_serialization_header、radv_bvh_triangle_node、
 *     radv_bvh_aabb_node、radv_bvh_instance_node、radv_bvh_box32_node 及各项标志位；
 *   - mesa:src/amd/vulkan/bvh/build_helpers.h：结点号的编解码（id_to_offset、
 *     pack_node_id、addr_to_node、node_to_addr、ir_type_to_bvh_type）。
 *
 * 与 RADV 不同处：
 *   - 头部去掉只有 GFX12 使用的 update_dispatch_size[3] 与 leaf_node_offsets_offset，
 *     因此没有 update_dispatch_size 的派发，更新走 GFX10 一支；
 *   - box16 压缩结点（类型 4）只在编码键的 PAN_BUILD_FLAG_USE_BOX16 位为 1 时产生
 *     （RK_VK_RT_BOX16=1），缺省不产生，编码结果与起点逐字节相同。它仍占一个 128
 *     字节的槽（见 struct pan_bvh_box16_node 的注释），也不写 RRA 的叶序号；底层的
 *     几何表照 RADV 的格式写，但一律写（应用随时可能对任一结构要工具可视化），并多
 *     一项 primitive_base，见 struct pan_accel_struct_geometry_info；
 *   - 底层结构的几何表之后放 OMM 链接表（每份几何 16 字节，见
 *     struct pan_accel_struct_omm_link），只有存在 OMM 链接时才有。头部的
 *     instance_offset 在底层结构里存这张表的偏移（0 表示没有几何带 OMM 链接），
 *     顶层结构里仍是实例数组的偏移；
 *   - 序列化大小按规范算作"结构本体 + 56 字节序列化头 + 8 字节的底层指针数组"，不按
 *     128 字节对齐那一段。依据：规范规定底层指针紧跟在头的计数之后（[参考:
 *     ext-src/vulkan-docs/chapters/accelstructures.adoc:3036-3072]），
 *     而 D3D12 的序列化头与这一份同布局（56 字节），没有对齐余量。引用 OMM 数组的
 *     底层结构还有后记的一个块（16 + 8·几何数 字节），见
 *     struct pan_accel_struct_serialization_block 与 pan_bvh_serialization_extra。
 *
 * 头部的字段名与 D3D12 一侧的对应：serialization_size 对
 * D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_SERIALIZATION_HEADER 的
 * SerializedSizeInBytesIncludingHeader，compacted_size 对 DeserializedSizeInBytes，
 * instance_or_block_count 对 HEADER1 的 union（NumBottomLevelAccelerationStructure-
 * PointersAfterHeader / NumBlocks），postamble_type 对 HeaderPostambleType。
 */

#ifdef VULKAN
#include "vk_build_helpers.h"
#else
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 公共运行时的中间表示与 vk_aabb：C 一侧只需要其中的类型定义。 */
#include "vk_bvh.h"
#endif

/* 结点号：偏移（相对 bvh_offset，64 字节对齐）除以 8，再或上 3 位的结点类型。
 * 类型 4 是 RADV 的 box16，只有编码键里打开 PAN_BUILD_FLAG_USE_BOX16 时产生；5、6、
 * 7 与 RADV 同值，两边的结点号可以互相换算，便于对照。 */
#define pan_bvh_node_box16     4
#define pan_bvh_node_triangle 0
#define pan_bvh_node_box32    5
#define pan_bvh_node_instance 6
#define pan_bvh_node_aabb     7

#define PAN_BVH_ROOT_NODE    pan_bvh_node_box32
#define PAN_BVH_INVALID_NODE 0xffffffffu

/* 编码一遍的驱动自定义构建标志位：box16 旋钮（RK_VK_RT_BOX16=1）为 1 时编码按保守
 * 取整产生 box16 结点，为 0 时不产生。它经 state->config.encode_key[0] 作为 BUILD_FLAGS
 * 特化常量交给编码管线。位号取公共运行时的两个标志（第 0、1 位）与
 * PAN_BUILD_FLAG_UPDATE_IN_PLACE（1u << (VK_BUILD_FLAG_COUNT + 0) = 1u << 2）之后的
 * 第 3 位。pan_bvh.h 在 pan_build_interface.h 之前被着色器包含，那里还没有
 * VK_BUILD_FLAG_COUNT，因此这里写死位号；公共标志的个数变化时这里一起改。 */
#define PAN_BUILD_FLAG_USE_BOX16 (1u << 3)

/* 遍历按结点类型分派时依次测试的三个位，用法见下面的 PAN_BVH_TRAVERSAL_CASE：
 *   1. PAN_BVH_TEST_NOT_TRIANGLE（第 2 位）：box16、box32、实例与 AABB 都有，三角形
 *      没有；
 *   2. 在前一位为 1 的四类里，PAN_BVH_TEST_LEAF（第 1 位）：实例与 AABB 有，
 *      box16、box32 没有；
 *   3. 在第一位的第 2 位为 1、第 1 位为 0 的两类里，PAN_BVH_TEST_BOX32（第 0 位）：
 *      box32 有，box16 没有；
 *   4. 在前两位都为 1 的两类里，PAN_BVH_TEST_AABB（第 0 位）：AABB 有，实例没有。
 * 第 3、4 层用的是同一个位（类型值的最低有效位），因为第 2 位把两组分开了：不满足
 * LEAF 的一组只有 box16（4=100）与 box32（5=101），满足 LEAF 的一组只有实例
 * （6=110）与 AABB（7=111）。三个位按类型编码的取值写死，编码改动时 C 一侧的
 * static_assert 报错。不能从类型值推导（例如 ffs(pan_bvh_node_box32)），box32 的最
 * 低位是第 0 位，不是第 2 位。NIR 遍历（panvk_nir_rt.c）与主机单测都用这些宏。 */
#define PAN_BVH_TEST_NOT_TRIANGLE (1u << 2)
#define PAN_BVH_TEST_LEAF         (1u << 1)
#define PAN_BVH_TEST_BOX32        (1u << 0)
#define PAN_BVH_TEST_AABB         (1u << 0)

/* 头部 d3d12_current_size 字段的偏移。拷贝着色器按 16 字节一块搬头部，用它找出这一
 * 字段所在的块；C 一侧用 static_assert 核对它与 offsetof 相同。 */
#define PAN_HEADER_D3D12_CURRENT_SIZE_OFFSET 100

/* 序列化头之后紧跟一个 64 位地址数组，元素个数取 instance_count。 */
#define PAN_BVH_INSTANCE_POINTER_SIZE 8

/* OMM 链接表每份几何一项 16 字节：OMM 数组的设备地址与一个标志字。表只在底层
 * 结构有几何带 OMM 链接时存在，位置由头部的 instance_offset 给出（见该字段的
 * 注释）。每个三角形的 OMM 下标存在三角形叶结点的 reserved[0]，reserved[1] 为 1
 * 表示这个三角形带 OMM 下标。 */
#define PAN_OMM_LINK_LINKED            (1u << 0)
#define PAN_OMM_LINK_INDEX_FORMAT_SHIFT 1
#define PAN_OMM_LINK_INDEX_FORMAT_MASK  (3u << PAN_OMM_LINK_INDEX_FORMAT_SHIFT)

/* 构建输入里的 OMM 下标格式。NONE 表示没有下标缓冲，三角形的序号即 OMM 数组的
 * 项号；U8/U16/U32 从下标缓冲读一个整数。Vulkan 的 OMM 下标允许 UINT8（
 * KHR_index_type_uint8 或 1.4 起）、UINT16、UINT32 与 NONE；U8 也供 D3D12 的
 * OMM 链接使用。 */
#define PAN_OMM_INPUT_LINKED (1u << 0)
#define PAN_OMM_INDEX_NONE   0u
#define PAN_OMM_INDEX_U8     1u
#define PAN_OMM_INDEX_U16    2u
#define PAN_OMM_INDEX_U32    3u

/* 实例结点 sbt_offset_and_flags 的高 8 位是实例标志，编码时换成这几位，遍历时直接
 * 读；低 24 位仍是 sbt offset。值照 RADV（mesa:src/amd/vulkan/bvh/bvh.h）。
 * D3D12 的四个实例标志与 Vulkan 同值，换算见 D3D12 前端的规则头。 */
#define PAN_INSTANCE_FORCE_OPAQUE                 (1u << 31)
#define PAN_INSTANCE_NO_FORCE_NOT_OPAQUE          (1u << 30)
#define PAN_INSTANCE_TRIANGLE_FACING_CULL_DISABLE (1u << 29)
#define PAN_INSTANCE_TRIANGLE_FLIP_FACING         (1u << 28)

/* 实例结点的 bvh_ptr 是底层结构的根结点号，高 8 位以外的空闲位放这几个标志，
 * 遍历进入底层结构时按位取出后清掉。位号照 RADV；结点号只有 32 位，这些标志所在的
 * 高位不与它重叠。 */
#define PAN_BLAS_POINTER_FORCE_OPAQUE     (1ul << 54)
#define PAN_BLAS_POINTER_FORCE_NON_OPAQUE (1ul << 55)
#define PAN_BLAS_POINTER_DISABLE_TRI_CULL (1ul << 56)
#define PAN_BLAS_POINTER_FLIP_FACING      (1ul << 57)
#define PAN_BLAS_POINTER_SKIP_TRIANGLES   (1ul << 62)
#define PAN_BLAS_POINTER_SKIP_AABBS       (1ul << 63)

/* 结点号与偏移的换算，照 RADV 的 id_to_offset、id_to_type 与 pack_node_id。 */
#define PAN_BVH_ID_TO_OFFSET(id)          (((id) & ~7u) << 3)
#define PAN_BVH_ID_TO_TYPE(id)            ((id) & 7u)
#define PAN_BVH_PACK_NODE_ID(offset, type) (((offset) >> 3) | (type))

/* GPU 地址与结点号的换算，照 RADV 的 addr_to_node 与 node_to_addr。结点号是 32 位，
 * 低 3 位放结点类型，其余 29 位是结点偏移除以 8，因此对应的地址只占第 3～34 位，高
 * 29 位为 0。换算式沿用 RADV 的 45 位掩码与移位写法，多出的高位在赋给 32 位结点号
 * 时丢弃。两边的 64 位常量后缀不同，C 的 unsigned long 只有 32 位。 */
#ifdef VULKAN
#define PAN_BVH_ADDR_TO_NODE(addr) (((addr) >> 3) & ((1ul << 45) - 1))
#define PAN_BVH_NODE_TO_ADDR(node) (int64_t((node) & ~7ul) << 19 >> 16)
#else
#define PAN_BVH_ADDR_TO_NODE(addr) \
   ((((uint64_t)(addr)) >> 3) & ((((uint64_t)1) << 45) - 1))
#define PAN_BVH_NODE_TO_ADDR(node) \
   ((((int64_t)(((uint64_t)(node)) & ~((uint64_t)7)) << 19)) >> 16)
#endif

/* 加速结构头部，字段偏移与 sizeof 由下面的 static_assert 固定，数值由单测
 * panvk_as_layout_test 逐个核对。偏移依次是 0、4、8、32、40、48、60、64、72、76、
 * 80、88、96、100、104，sizeof 为 112。 */
struct pan_accel_struct_header {
   /* 根结点相对加速结构起点的偏移，64 字节对齐。 */
   uint32_t bvh_offset;
   /* 根结点的不透明标志，省去一次经 bvh_offset 的间接。 */
   uint32_t root_flags;
   /* 整棵 BVH 的包围盒。 */
   vk_aabb aabb;
   /* 压缩后的大小，也是结构本体（不含序列化头与底层指针数组）的大小。 */
   uint64_t compacted_size;
   /* 序列化后的大小，含 56 字节序列化头与底层指针数组。 */
   uint64_t serialization_size;
   /* 拷贝结构本体时拷贝着色器的派发大小，x 维按 16 * 64 字节一组。 */
   uint32_t copy_dispatch_size[3];
   /* 已用内部结点的终点，相对 bvh_offset：编码一遍分配内部儿子结点的计数器
    * dst_node_offset 的终值。叶结点按序号排、未启用的大多没有写，按叶顺序扫会读到
    * 没写过的内存，工具可视化的解码因此只从根结点与这一段区间里的内部结点出发。
    * 占用头部原先的 4 字节填充位。 */
   uint32_t internal_node_end;
   /* 结构本体的大小，即当前大小查询的结果。 */
   uint64_t size;
   /* VkGeometryTypeKHR 的取值。 */
   uint32_t geometry_type;
   uint32_t geometry_count;
   /* 实例叶结点的起点，相对加速结构起点。顶层结构存实例数组的偏移；底层结构存
    * OMM 链接表的偏移（0 表示没有几何带 OMM 链接，见 struct
    * pan_accel_struct_omm_link）。OMM 只用于底层结构的三角形几何，两种用途不会
    * 同时出现。 */
   uint64_t instance_offset;
   /* 实例叶结点的个数，底层结构为 0。 */
   uint64_t instance_count;
   /* VkBuildAccelerationStructureFlagsKHR 的取值。 */
   uint32_t build_flags;
   /* D3D12 的当前大小（D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_
    * CURRENT_SIZE）。DXR 规范规定：没有压缩过的结构报构建时的预建大小，压缩过的
    * 报压缩后大小。构建时写布局函数的 size（即预建的结果大小，与是否带
    * ALLOW_COMPACTION 无关）；压缩与反序列化的拷贝一遍改写成 compacted_size；克隆、
    * 序列化与异地更新原样带过去。Vulkan 的当前大小查询读 size，不读这一项。
    * 占用头部末尾原本的 4 字节对齐空位，头部大小不变；与 compacted_size 同样按 32 位
    * 计（头部一遍算出的 compacted_size 也是 32 位）。 */
   uint32_t d3d12_current_size;
   /* 工具可视化（构建后信息 TOOLS_VISUALIZATION）解码所需的目的缓冲字节数，按几何
    * 描述在录构建时算好：底层三角形为 8 + 56 × 几何份数 + 80 × 带 OMM 链接的几何
    * 份数 + 36 × 图元数（那 80 字节是解码缓冲里给每份带 OMM 链接的几何另写的两段
    * 描述：48 字节的三角形描述与 32 字节的链接描述），底层 AABB 为 8 + 56 × 几何
    * 份数 + 24 × 图元数，顶层为 8 + 64 × 实例个数，图元数与实例个数都含未启用的。
    * 顶层结构的这一项与底层同样写，解码时 CPU 与 GPU 都只读头部，不必再按几何描述
    * 重算。 */
   uint64_t tools_decoded_size;
};

/* 一份几何的描述，紧跟在头部之后，底层结构每份几何一项、顶层结构不放表（16 字节）。
 * 布局照 RADV 的 radv_accel_struct_geometry_info（mesa:src/amd/vulkan/bvh/bvh.h），
 * 与它不同处：本驱动一律写这张表（应用随时可能对任一结构要可视化，构建时没有标志
 * 可查），并多一项 primitive_base（前面各份几何的图元数之和），解码时不必逐线程求
 * 前缀和；RADV 只在打开 RRA 抓取时写，每项 12 字节。 */
struct pan_accel_struct_geometry_info {
   /* 这份几何的图元数，即构建范围里的 primitiveCount，含未启用的。 */
   uint32_t primitive_count;
   /* VkGeometryFlagBitsKHR 的取值。 */
   uint32_t flags;
   /* VkGeometryTypeKHR 的取值。 */
   uint32_t type;
   /* 这份几何的第一个图元在叶结点顺序里的序号，即前面各份几何的图元数之和。 */
   uint32_t primitive_base;
};

/* 底层结构的 OMM 链接表项，16 字节，紧跟在几何描述表之后（表本身的偏移记在头部
 * 的 instance_offset）。omm_addr 是这份几何引用的 OMM 数组的设备地址，0 表示不带
 * OMM 数组（可能只用特殊下标）。flags 的 PAN_OMM_LINK_LINKED 位表示这份几何的
 * 三角形几何 pNext 带 VkAccelerationStructureTrianglesOpacityMicromapEXT，低两位
 * 以上的 PAN_OMM_LINK_INDEX_FORMAT_* 记链接输入的下标格式。reserved 写 0。
 *
 * 叶结点里的 OMM 下标由构建的编码一遍写下：三角形带链接时 reserved[1] 为 1，
 * reserved[0] 是加过 baseTriangle 的下标或原样的特殊下标；不带链接时 reserved[1]
 * 为 0。OMM 数组只在遍历时解引用，构建之后应用可以释放下标缓冲。 */
struct pan_accel_struct_omm_link {
   uint64_t omm_addr;
   uint32_t flags;
   uint32_t reserved;
};

/* 三角形的叶结点，64 字节。coords 是物体空间的三个顶点，triangle_id 是应用给的
 * 图元号，geometry_id_and_flags 的低 28 位是几何号、最高位是不透明标志。
 * reserved[0] 是 OMM 下标（构建时由编码一遍写下，特殊下标原样），reserved[1] 为 1
 * 表示这个三角形带 OMM 链接；不带 OMM 时 reserved[1] 为 0，遍历按几何的不透明位
 * 判。reserved[2] 与 id 在 RADV 是硬件求交用的字段，软件求交不读。 */
struct pan_bvh_triangle_node {
   float coords[3][3];
   uint32_t reserved[3];
   uint32_t triangle_id;
   uint32_t geometry_id_and_flags;
   uint32_t reserved2;
   /* RADV 在这里放硬件重心坐标的控制字，软件求交不读。 */
   uint32_t id;
};

/* 程序化图元的叶结点，64 字节。它与三角形叶共用三角形结点的高 16 字节以外的部分
 * 里的两个字段，其余留空，使拷贝与遍历按 64 字节步长处理三类叶结点。 */
struct pan_bvh_aabb_node {
   uint32_t primitive_id;
   uint32_t geometry_id_and_flags;
   uint32_t reserved[14];
};

/* 实例的叶结点，128 字节。wto_matrix 是物体到世界的变换的逆（世界到物体），
 * otw_matrix 是物体到世界的变换；两者都是行主序的 3x4 矩阵，与
 * VkTransformMatrixKHR 同布局。 */
struct pan_bvh_instance_node {
   /* 底层结构的根结点号，预先移位与掩码，遍历时直接作结点基址；高位放
    * PAN_BLAS_POINTER_* 与 PAN_INSTANCE_FORCE_* 标志。 */
   uint64_t bvh_ptr;

   /* 低 24 位是应用的实例号（custom instance index），高 8 位是可见性掩码。 */
   uint32_t custom_instance_and_mask;
   /* 低 24 位是 sbt offset，高 8 位是换成 PAN_INSTANCE_* 的实例标志。 */
   uint32_t sbt_offset_and_flags;

   mat3x4 wto_matrix;

   uint32_t instance_id;
   /* 底层结构头部的 bvh_offset，反序列化时用来把指针数组里的地址换回结点号。 */
   uint32_t bvh_offset;
   uint32_t reserved[2];

   mat3x4 otw_matrix;
};

/* 半精度的包围盒：六个 f16，次序 min_x、min_y、min_z、max_x、max_y、max_z，12 字节；
 * 与 RADV 的 radv_aabb16 同布局。着色器一侧的字段用 float16_t（编码一遍按字节写同一
 * 位型）；C 一侧只按 16 位位型放，换算用下面的 pan_bvh_f32_to_f16_bits 与
 * pan_bvh_f16_bits_to_f32。 */
#ifdef VULKAN
struct pan_bvh_aabb16 {
   float16_t min_x;
   float16_t min_y;
   float16_t min_z;
   float16_t max_x;
   float16_t max_y;
   float16_t max_z;
};
#else
struct pan_bvh_aabb16 {
   uint16_t min_x;
   uint16_t min_y;
   uint16_t min_z;
   uint16_t max_x;
   uint16_t max_y;
   uint16_t max_z;
};

/* C 里用 typedef 让结点里的写法与着色器一致（着色器的结构类型名不带 struct）。 */
typedef struct pan_bvh_aabb16 pan_bvh_aabb16;
#endif

/* box16 内部结点，64 字节：children 与 box32 同偏移，四个儿子的包围盒改存 f16（每个
 * 12 字节）。本驱动仍给它分配一个 128 字节的槽（dst_node_offset 按 box32 的大小
 * 递增），使可视化解码按 128 字节步长扫内部结点的做法、布局函数、预建大小、
 * internal_node_end 与拷贝、序列化都不变；读入的字节减半，压缩后大小不变。没有
 * flags 字段：本驱动把 propagate_cull_flags 定为 false，box32 的 flags 本来就不写。 */
struct pan_bvh_box16_node {
   uint32_t children[4];
   pan_bvh_aabb16 coords[4];
};

/* 四叉内部结点，128 字节。children 是四个子结点号，无效的儿子写
 * PAN_BVH_INVALID_NODE；coords 是四个儿子的包围盒，无效的儿子写 NaN。
 * flags 每 8 位一个儿子，低 2 位是 VK_BVH_BOX_FLAG_ONLY_OPAQUE 或
 * VK_BVH_BOX_FLAG_NO_OPAQUE，只在公共构建代码要求传播剔除标志时填写。 */
struct pan_bvh_box32_node {
   uint32_t children[4];
   vk_aabb coords[4];
   uint32_t flags;
   uint32_t reserved[3];
};

/* 序列化头之后的后记类型，取值照 D3D12 的 D3D12DDI_HEADER_POSTAMBLE_TYPE 与 Vulkan
 * 的微贴图版序列化头（accelstructures.adoc 的 "serialized-as-header" 一节）：
 *   - NONE 与 BOTTOM_LEVEL_POINTERS 同值 0，靠计数是否为 0 区分。此时头之后紧跟
 *     计数那么多个 64 位底层结构地址（顶层结构），或者什么也没有（底层结构、OMM
 *     数组，计数为 0）；
 *   - BLOCKS：头之后是块区，每块先是 16 字节的块头、再是块头里记的个数那么多个
 *     64 位地址。引用 OMM 数组的底层结构用一个类型为 0 的块，地址按几何序排。
 * NONE 与 BOTTOM_LEVEL_POINTERS 写成两个名字只为对照规范，取值相同。 */
#define PAN_SER_POSTAMBLE_NONE                 0u
#define PAN_SER_POSTAMBLE_BOTTOM_LEVEL_POINTERS 0u
#define PAN_SER_POSTAMBLE_BLOCKS               0xffffffffu

/* 序列化头的 +48 与 +52 两个 32 位字段在 D3D12 的 HEADER1 里是一个 union（底层指针
 * 个数 / 块数）与一个枚举。GLSL 没有 union，两侧共用的写法是一个 32 位字段
 * instance_or_block_count（顶层结构是底层指针个数，引用 OMM 的底层结构是块数）加一个
 * 32 位字段 postamble_type。D3D12 与 Vulkan 的规范都把这两项打包成一个 64 位整数：
 * 低 4 字节是计数、高 4 字节是后记类型，小端下就是 +48 与 +52。 */
struct pan_accel_struct_serialization_header {
   uint8_t driver_uuid[VK_UUID_SIZE];
   uint8_t accel_struct_compat[VK_UUID_SIZE];
   /* +32 序列化后的大小。 */
   uint64_t serialization_size;
   /* +40 反序列化后结构本体的大小。 */
   uint64_t compacted_size;
   /* +48 底层指针个数（顶层结构）或块数（引用 OMM 的底层结构）；其余结构为 0。 */
   uint32_t instance_or_block_count;
   /* +52 后记类型：PAN_SER_POSTAMBLE_*。 */
   uint32_t postamble_type;
#ifndef VULKAN
   /* 头之后紧跟的后记（底层指针数组或块区），长度与内容按上面两个字段与后记类型
    * 定；个数不定，只作 C 一侧的布局说明，不计入 sizeof。 */
   uint64_t postamble[];
#endif
};

/* 序列化块的头，16 字节，布局照 D3D12 的 D3D12DDI_RAYTRACING_SERIALIZED_BLOCK_0110
 * 与 Vulkan 的块：Type u32@0、填充 u32@4、NumBlockPointersAfterHeader u64@8，块后
 * 紧跟这个数目的 64 位设备地址。块类型里本驱动只写 OMM（取值 0，D3D12 的
 * D3D12DDI_RAYTRACING_SERIALIZED_BLOCK_TYPE_OPACITY_MICROMAPS 与 Vulkan 的
 * VK_ACCELERATION_STRUCTURE_SERIALIZED_BLOCK_TYPE_OPACITY_MICROMAP_KHR 同值）。 */
struct pan_accel_struct_serialization_block {
   uint32_t type;
   uint32_t reserved;
   uint64_t pointer_count;
};

#define PAN_SER_BLOCK_TYPE_OPACITY_MICROMAPS 0u

/* 头、块头与地址的字节数。着色器里没有 sizeof，两侧共用这几个常量；C 一侧用下面
 * 的 static_assert 核对它们与结构的 sizeof 相同。 */
#define PAN_SER_HEADER_SIZE       56u
#define PAN_SER_BLOCK_HEADER_SIZE 16u
#define PAN_SER_POINTER_SIZE      8u

/* 块头与地址表里第一个地址的偏移（头之后紧跟块头）；只支持一个块时用。 */
#define PAN_SER_FIRST_BLOCK_POINTER_OFFSET \
   (PAN_SER_HEADER_SIZE + PAN_SER_BLOCK_HEADER_SIZE)

/* pan_omm.h 的做法：着色器里函数不带 static inline（GLSL 不认识），C 里两者都要，
 * 免得头文件被多个源文件包含时重复定义。类型转换也一样：GLSL 只认
 * uint64_t(x) 这种写法，C 只认 (uint64_t)x。 */
#ifdef VULKAN
#define PAN_SER_FUNC(type) type
#define PAN_SER_U64(x)     uint64_t(x)
#define PAN_SER_U32(x)     uint32_t(x)
#else
#define PAN_SER_FUNC(type) static inline type
#define PAN_SER_U64(x)     ((uint64_t)(x))
#define PAN_SER_U32(x)     ((uint32_t)(x))
#endif

/* 序列化块与地址表的字节数：16 + 8·个数。 */
PAN_SER_FUNC(uint64_t)
pan_ser_block_size(uint64_t pointer_count)
{
   return PAN_SER_U64(PAN_SER_BLOCK_HEADER_SIZE) +
          PAN_SER_U64(PAN_SER_POINTER_SIZE) * pointer_count;
}

/* 序列化大小 = 56 + Σ(16 + 8·NumBlockPointers) + 结构本体。本驱动只写一个块
 * （引用 OMM 数组的底层结构），其余结构没有块：顶层结构是 56 + 8·底层指针个数 + 本体，
 * 不带 OMM 的底层结构与 OMM 数组是 56 + 本体。返回头与后记合起来的字节数。 */
PAN_SER_FUNC(uint64_t)
pan_bvh_serialization_extra(bool has_omm_link, uint32_t omm_geometry_count,
                            uint64_t instance_count)
{
   if (has_omm_link)
      return PAN_SER_U64(PAN_SER_HEADER_SIZE) +
             pan_ser_block_size(omm_geometry_count);

   return PAN_SER_U64(PAN_SER_HEADER_SIZE) +
          PAN_SER_U64(PAN_SER_POINTER_SIZE) * instance_count;
}

/* 序列化头 +48 的取值：引用 OMM 数组的底层结构写块数 1，其余结构写底层指针个数
 * （不带 OMM 的底层结构与 OMM 数组是 0）。构建后信息的第二项用同一个数。 */
PAN_SER_FUNC(uint32_t)
pan_ser_count(bool has_omm_link, uint64_t instance_count)
{
   return has_omm_link ? 1u : PAN_SER_U32(instance_count);
}

/* 序列化头 +52 的取值。 */
PAN_SER_FUNC(uint32_t)
pan_ser_postamble_type(bool has_omm_link)
{
   return has_omm_link ? PAN_SER_POSTAMBLE_BLOCKS
                       : PAN_SER_POSTAMBLE_BOTTOM_LEVEL_POINTERS;
}

/* 反序列化要算的两项：这段后记是不是本驱动认识的后记，以及它在头之后占多少字节
 * （结构本体的起点 = 头 + 这个数）。着色器里函数只能回一个值，因此用一个两项的结构。 */
struct pan_ser_postamble {
   bool supported;
   uint64_t size;
};

#ifndef VULKAN
/* 与 pan_bvh_aabb16 同样的写法：C 里用 typedef，两侧就都能直接写这个类型名。 */
typedef struct pan_ser_postamble pan_ser_postamble;
#endif

/* 反序列化：按头里的 +48（计数）与 +52（后记类型）、块头的类型与地址个数算出后记的
 * 字节数与是否支持。取值由调用方从镜像里读出来交进来，本函数不碰内存，主机侧因此能
 * 直接喂取值核判定：
 *   - 后记类型不是 BLOCKS：头之后是 8·计数 字节的底层指针数组（计数为 0 时什么也
 *     没有），一律支持；
 *   - BLOCKS：本驱动只写一个类型为 OMM 的块。块数不是 1、或块类型不是 OMM 时回
 *     size 0 且 supported 为假，调用方按不支持处理（本体起点算不出来，整段不搬）。
 * 反序列化与序列化两侧的写法必须一致，见 bvh/copy.comp 的调用处。 */
PAN_SER_FUNC(pan_ser_postamble)
pan_ser_postamble_layout(uint32_t count, uint32_t postamble_type,
                         uint32_t block_type, uint64_t block_pointer_count)
{
   pan_ser_postamble result;

   result.supported = true;
   if (postamble_type != PAN_SER_POSTAMBLE_BLOCKS) {
      result.size = PAN_SER_U64(PAN_SER_POINTER_SIZE) * PAN_SER_U64(count);
      return result;
   }

   if (count != 1u || block_type != PAN_SER_BLOCK_TYPE_OPACITY_MICROMAPS) {
      result.supported = false;
      result.size = 0u;
      return result;
   }

   result.size = pan_ser_block_size(block_pointer_count);
   return result;
}

/* 兼容 UUID 的格式版本：结点布局或头部有任何改动时加一，旧版本的序列化数据因此
 * 判为不兼容。版本 2：头部加 internal_node_end 与 tools_decoded_size，底层结构在
 * 头部之后加几何表，bvh_offset 因此后移。版本 3：底层结构在几何表之后加 OMM 链接
 * 表，instance_offset 在底层结构里改存这张表的偏移。 */
#define PAN_BVH_FORMAT_VERSION 3u

#ifndef VULKAN
/* 兼容 UUID 由本格式的标识、格式版本与架构号生成，16 字节按 4 个 32 位字填写：
 * 字 0 是标识 0x50414e42（"PANB"），字 1 的低 16 位是格式版本、高 16 位是架构号，
 * 字 2 与字 3 为 0。同一格式版本与架构的加速结构可以互相反序列化；架构号不同
 * 说明结点里放了那一代的结构，也不兼容。 */
static inline void
pan_bvh_compat_uuid(uint32_t uuid[4], uint32_t arch)
{
   uuid[0] = 0x50414e42u;
   uuid[1] = PAN_BVH_FORMAT_VERSION | (arch << 16);
   uuid[2] = 0;
   uuid[3] = 0;
}

/* f16 位型转 f32。非规格化数按 2^-24 起的步长归一化。NaN 与 ±Inf 原样映射过去。 */
static inline float
pan_bvh_f16_bits_to_f32(uint16_t bits)
{
   const uint32_t sign = ((uint32_t)(bits & 0x8000u)) << 16;
   const uint32_t exp = (bits >> 10) & 0x1fu;
   uint32_t mantissa = bits & 0x3ffu;
   uint32_t f32_bits;

   if (exp == 0) {
      if (mantissa == 0) {
         f32_bits = sign;
      } else {
         int32_t unbiased = -14;
         while ((mantissa & 0x400u) == 0) {
            mantissa <<= 1;
            unbiased--;
         }
         mantissa &= 0x3ffu;
         f32_bits = sign | ((uint32_t)(unbiased + 127) << 23) | (mantissa << 13);
      }
   } else if (exp == 31) {
      f32_bits = sign | 0x7f800000u | (mantissa << 13);
   } else {
      f32_bits = sign | ((exp + 112u) << 23) | (mantissa << 13);
   }

   float value;
   memcpy(&value, &f32_bits, sizeof(value));
   return value;
}

/* f32 按最近值取整成 f16 的位型，四舍六入五成双（与 GLSL 的 packHalf2x16 同一条
 * 规范）。超出 f16 有限范围时给 ±Inf；f32 的非规格化数与下溢到半个最小非规格化数
 * 以下的值给 ±0（保留符号）。 */
static inline uint16_t
pan_bvh_f32_to_f16_nearest(float value)
{
   uint32_t f32_bits;
   memcpy(&f32_bits, &value, sizeof(f32_bits));

   const uint32_t sign = (f32_bits >> 16) & 0x8000u;
   const uint32_t exp = (f32_bits >> 23) & 0xffu;
   const uint32_t mantissa = f32_bits & 0x7fffffu;

   if (exp == 0xffu)
      return (uint16_t)(sign | (mantissa != 0 ? 0x7e00u : 0x7c00u));

   /* f32 的非规格化数最大约 1.2e-38，小到 f16 一律取整到 0。 */
   if (exp == 0)
      return (uint16_t)sign;

   const int32_t half_exp = (int32_t)exp - 127 + 15;

   if (half_exp >= 31)
      return (uint16_t)(sign | 0x7c00u);

   if (half_exp <= 0) {
      /* 半精度非规格化：把隐含位补上后右移，移出的位决定舍入。shift 大于 24 时全部
       * 移出，值小于半个最小非规格化数，取整到 ±0。 */
      const uint32_t shift = (uint32_t)(14 - half_exp);

      if (shift > 24)
         return (uint16_t)sign;

      const uint32_t full = 0x800000u | mantissa;
      uint32_t half_mantissa = full >> shift;
      const uint32_t round_bits = full & ((1u << shift) - 1u);
      const uint32_t halfway = 1u << (shift - 1u);

      if (round_bits > halfway || (round_bits == halfway && (half_mantissa & 1u)))
         half_mantissa++;

      return (uint16_t)(sign | half_mantissa);
   }

   uint32_t half_mantissa = mantissa >> 13;
   const uint32_t round_bits = mantissa & 0x1fffu;

   if (round_bits > 0x1000u || (round_bits == 0x1000u && (half_mantissa & 1u)))
      half_mantissa++;

   return (uint16_t)(sign | ((uint32_t)half_exp << 10) | half_mantissa);
}

/* f32 到 f16 的保守取整：up 为假时取不大于原值的最大值（包围盒的最小值向 -inf），
 * up 为真时取不小于原值的最小值（最大值向 +inf）。先按最近值取整，方向不满足时把
 * 位型在数轴上往 ±inf 走一个 ULP（负数位型的数值随位型增大而减小，正数相反）。
 * 与 encode.comp 的 pan_f32_to_f16 同一条算法，主机单测核对六个例子。 */
static inline uint16_t
pan_bvh_f32_to_f16_bits(float value, bool up)
{
   uint16_t bits = pan_bvh_f32_to_f16_nearest(value);
   const float rounded = pan_bvh_f16_bits_to_f32(bits);

   if (!(up ? rounded < value : rounded > value))
      return bits;

   const bool negative = (bits & 0x8000u) != 0;

   if (up)
      return negative ? (uint16_t)(bits - 1u) : (uint16_t)(bits + 1u);

   return negative ? (uint16_t)(bits + 1u) : (uint16_t)(bits - 1u);
}

/* box16 的一个儿子包围盒换成 f32。 */
static inline vk_aabb
pan_bvh_aabb16_to_f32(const struct pan_bvh_aabb16 *aabb16)
{
   vk_aabb aabb = {
      .min = {
         pan_bvh_f16_bits_to_f32(aabb16->min_x),
         pan_bvh_f16_bits_to_f32(aabb16->min_y),
         pan_bvh_f16_bits_to_f32(aabb16->min_z),
      },
      .max = {
         pan_bvh_f16_bits_to_f32(aabb16->max_x),
         pan_bvh_f16_bits_to_f32(aabb16->max_y),
         pan_bvh_f16_bits_to_f32(aabb16->max_z),
      },
   };
   return aabb;
}

/* OMM 链接表与 OMM 链接输入表的布局。链接表在底层结构的几何描述表之后，每份
 * 几何一项；输入表是构建时上传的临时表（地址进编码与更新两遍的推常量），每份几何
 * 一项，字段见 pan_build_interface.h 的 struct pan_accel_struct_omm_input。 */
static inline uint64_t
pan_bvh_omm_table_size(uint32_t geometry_count)
{
   return (uint64_t)sizeof(struct pan_accel_struct_omm_link) * geometry_count;
}

static inline uint64_t
pan_bvh_omm_table_offset(uint32_t geometry_count)
{
   return sizeof(struct pan_accel_struct_header) +
          (uint64_t)sizeof(struct pan_accel_struct_geometry_info) * geometry_count;
}

/* 加速结构的布局。has_omm 为真时在几何描述表之后放 OMM 链接表；底层结构的
 * instance_offset 因此存链接表的偏移，其余偏移随之按原有的对齐步骤后移。不带
 * OMM 时各项与 panvk_as_layout 的算式逐项相同。 */
struct pan_bvh_layout {
   uint32_t internal_count;
   uint64_t geometry_info_offset;
   uint64_t omm_table_offset;
   uint64_t bvh_offset;
   uint64_t leaf_offset;
   uint64_t internal_offset;
   uint64_t size;
};

static inline void
pan_bvh_layout(VkGeometryTypeKHR geometry_type, uint32_t geometry_count,
               uint32_t leaf_count, bool has_omm, struct pan_bvh_layout *layout)
{
   const uint32_t leaf_size =
      geometry_type == VK_GEOMETRY_TYPE_TRIANGLES_KHR
         ? sizeof(struct pan_bvh_triangle_node)
      : geometry_type == VK_GEOMETRY_TYPE_AABBS_KHR
         ? sizeof(struct pan_bvh_aabb_node)
         : sizeof(struct pan_bvh_instance_node);
   const uint32_t internal_size = sizeof(struct pan_bvh_box32_node);
   const uint32_t internal_count = leaf_count * 4 / (2 * 3) + 1;
   const uint64_t bvh_size =
      (uint64_t)leaf_size * leaf_count + (uint64_t)internal_size * internal_count;
   const uint64_t geometry_info_size =
      (geometry_type == VK_GEOMETRY_TYPE_INSTANCES_KHR
          ? 0
          : (uint64_t)sizeof(struct pan_accel_struct_geometry_info) * geometry_count);
   const uint64_t omm_table_size =
      has_omm && geometry_type == VK_GEOMETRY_TYPE_TRIANGLES_KHR
         ? pan_bvh_omm_table_size(geometry_count)
         : 0;

   uint64_t offset = sizeof(struct pan_accel_struct_header);

   layout->geometry_info_offset = offset;
   layout->omm_table_offset =
      omm_table_size != 0 ? pan_bvh_omm_table_offset(geometry_count) : 0;

   offset += geometry_info_size;
   offset += omm_table_size;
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

/* 编码一遍与更新一遍按 OMM 链接输入表读一个三角形的 OMM 下标，供主机单测当参照。
 * index_buffer 是主机或设备的地址；三角形序号是几何内的序号。只有该格式的最大四个
 * 无符号值（u8 0xFC～0xFF、u16 0xFFFC～0xFFFF、u32 0xFFFFFFFC～0xFFFFFFFF）是
 * VkOpacityMicromapSpecialIndexKHR 的特殊下标，映射到 32 位的 -1～-4 原样返回；
 * 其余（包括 0x80、0x8000、0x80000000）都是普通下标，加 base_triangle。 */
static inline uint32_t
pan_bvh_omm_index(uint32_t index_format, uint32_t index_stride,
                  uint64_t index_buffer, uint32_t triangle_id,
                  uint32_t base_triangle)
{
   uint32_t raw;
   uint32_t special_max;

   switch (index_format) {
   case PAN_OMM_INDEX_U8: {
      const uint8_t *p = (const uint8_t *)(uintptr_t)(
         index_buffer + (uint64_t)triangle_id * index_stride);
      raw = *p;
      special_max = 0xffu;
      break;
   }
   case PAN_OMM_INDEX_U16: {
      const uint16_t *p = (const uint16_t *)(uintptr_t)(
         index_buffer + (uint64_t)triangle_id * index_stride);
      raw = *p;
      special_max = 0xffffu;
      break;
   }
   case PAN_OMM_INDEX_U32: {
      const uint32_t *p = (const uint32_t *)(uintptr_t)(
         index_buffer + (uint64_t)triangle_id * index_stride);
      raw = *p;
      special_max = 0xffffffffu;
      break;
   }
   default:
      raw = triangle_id;
      special_max = 0;
      break;
   }

   if (special_max != 0 && raw >= special_max - 3u)
      return 0xffffffffu - (special_max - raw);

   return raw + base_triangle;
}

/* 头部每个字段的偏移与 sizeof 取单测 panvk_as_layout_test 的期望值。 */
static_assert(offsetof(struct pan_accel_struct_header, bvh_offset) == 0,
              "bvh_offset offset");
static_assert(offsetof(struct pan_accel_struct_header, root_flags) == 4,
              "root_flags offset");
static_assert(offsetof(struct pan_accel_struct_header, aabb) == 8,
              "aabb offset");
static_assert(offsetof(struct pan_accel_struct_header, compacted_size) == 32,
              "compacted_size offset");
static_assert(offsetof(struct pan_accel_struct_header, serialization_size) == 40,
              "serialization_size offset");
static_assert(offsetof(struct pan_accel_struct_header, copy_dispatch_size) == 48,
              "copy_dispatch_size offset");
static_assert(offsetof(struct pan_accel_struct_header, internal_node_end) == 60,
              "internal_node_end offset");
static_assert(offsetof(struct pan_accel_struct_header, size) == 64,
              "size offset");
static_assert(offsetof(struct pan_accel_struct_header, geometry_type) == 72,
              "geometry_type offset");
static_assert(offsetof(struct pan_accel_struct_header, geometry_count) == 76,
              "geometry_count offset");
static_assert(offsetof(struct pan_accel_struct_header, instance_offset) == 80,
              "instance_offset offset");
static_assert(offsetof(struct pan_accel_struct_header, instance_count) == 88,
              "instance_count offset");
static_assert(offsetof(struct pan_accel_struct_header, build_flags) == 96,
              "build_flags offset");
static_assert(offsetof(struct pan_accel_struct_header, d3d12_current_size) ==
                 PAN_HEADER_D3D12_CURRENT_SIZE_OFFSET,
              "d3d12_current_size offset");
static_assert(offsetof(struct pan_accel_struct_header, tools_decoded_size) == 104,
              "tools_decoded_size offset");
static_assert(sizeof(struct pan_accel_struct_header) == 112,
              "acceleration structure header size");

static_assert(offsetof(struct pan_accel_struct_geometry_info, primitive_count) == 0,
              "geometry info primitive_count offset");
static_assert(offsetof(struct pan_accel_struct_geometry_info, flags) == 4,
              "geometry info flags offset");
static_assert(offsetof(struct pan_accel_struct_geometry_info, type) == 8,
              "geometry info type offset");
static_assert(offsetof(struct pan_accel_struct_geometry_info, primitive_base) == 12,
              "geometry info primitive_base offset");
static_assert(sizeof(struct pan_accel_struct_geometry_info) == 16,
              "geometry info size");

static_assert(offsetof(struct pan_accel_struct_omm_link, omm_addr) == 0,
              "omm link address offset");
static_assert(offsetof(struct pan_accel_struct_omm_link, flags) == 8,
              "omm link flags offset");
static_assert(offsetof(struct pan_accel_struct_omm_link, reserved) == 12,
              "omm link reserved offset");
static_assert(sizeof(struct pan_accel_struct_omm_link) == 16, "omm link size");

static_assert(sizeof(struct pan_bvh_box32_node) == 128, "box32 node size");
static_assert(sizeof(struct pan_bvh_aabb16) == 12, "f16 aabb size");
static_assert(sizeof(struct pan_bvh_box16_node) == 64, "box16 node size");
static_assert(sizeof(struct pan_bvh_triangle_node) == 64, "triangle node size");
static_assert(sizeof(struct pan_bvh_aabb_node) == 64, "aabb node size");
static_assert(sizeof(struct pan_bvh_instance_node) == 128, "instance node size");

static_assert(offsetof(struct pan_bvh_triangle_node, coords) == 0,
              "triangle coords offset");
static_assert(offsetof(struct pan_bvh_triangle_node, triangle_id) == 48,
              "triangle id offset");
static_assert(offsetof(struct pan_bvh_triangle_node, geometry_id_and_flags) == 52,
              "triangle geometry offset");

static_assert(offsetof(struct pan_bvh_aabb_node, primitive_id) == 0,
              "aabb primitive offset");
static_assert(offsetof(struct pan_bvh_aabb_node, geometry_id_and_flags) == 4,
              "aabb geometry offset");

static_assert(offsetof(struct pan_bvh_instance_node, bvh_ptr) == 0,
              "instance bvh_ptr offset");
static_assert(offsetof(struct pan_bvh_instance_node, custom_instance_and_mask) == 8,
              "instance custom index offset");
static_assert(offsetof(struct pan_bvh_instance_node, sbt_offset_and_flags) == 12,
              "instance sbt offset offset");
static_assert(offsetof(struct pan_bvh_instance_node, wto_matrix) == 16,
              "instance wto matrix offset");
static_assert(offsetof(struct pan_bvh_instance_node, instance_id) == 64,
              "instance id offset");
static_assert(offsetof(struct pan_bvh_instance_node, bvh_offset) == 68,
              "instance bvh offset");
static_assert(offsetof(struct pan_bvh_instance_node, otw_matrix) == 80,
              "instance otw matrix offset");

static_assert(offsetof(struct pan_bvh_box32_node, children) == 0,
              "box32 children offset");
static_assert(offsetof(struct pan_bvh_box32_node, coords) == 16,
              "box32 coords offset");
static_assert(offsetof(struct pan_bvh_box32_node, flags) == 112,
              "box32 flags offset");

static_assert(offsetof(struct pan_bvh_box16_node, children) == 0,
              "box16 children offset");
static_assert(offsetof(struct pan_bvh_box16_node, coords) == 16,
              "box16 coords offset");
static_assert(offsetof(struct pan_bvh_aabb16, min_x) == 0, "aabb16 min_x offset");
static_assert(offsetof(struct pan_bvh_aabb16, min_y) == 2, "aabb16 min_y offset");
static_assert(offsetof(struct pan_bvh_aabb16, min_z) == 4, "aabb16 min_z offset");
static_assert(offsetof(struct pan_bvh_aabb16, max_x) == 6, "aabb16 max_x offset");
static_assert(offsetof(struct pan_bvh_aabb16, max_y) == 8, "aabb16 max_y offset");
static_assert(offsetof(struct pan_bvh_aabb16, max_z) == 10, "aabb16 max_z offset");

static_assert(sizeof(struct pan_accel_struct_serialization_header) ==
                 PAN_SER_HEADER_SIZE,
              "serialization header size");
static_assert(offsetof(struct pan_accel_struct_serialization_header, serialization_size) ==
                 32,
              "serialization size offset");
static_assert(offsetof(struct pan_accel_struct_serialization_header, compacted_size) == 40,
              "serialization deserialized size offset");
static_assert(
   offsetof(struct pan_accel_struct_serialization_header, instance_or_block_count) == 48,
   "serialization instance or block count offset");
static_assert(offsetof(struct pan_accel_struct_serialization_header, postamble_type) == 52,
              "serialization postamble type offset");

static_assert(sizeof(struct pan_accel_struct_serialization_block) ==
                 PAN_SER_BLOCK_HEADER_SIZE,
              "serialization block header size");
static_assert(offsetof(struct pan_accel_struct_serialization_block, type) == 0,
              "serialization block type offset");
static_assert(offsetof(struct pan_accel_struct_serialization_block, pointer_count) == 8,
              "serialization block pointer count offset");

/* 遍历的五条分支。前四个取值保持不变；box16 接在后面，便于与改动前的编号对照。 */
#define PAN_BVH_CASE_TRIANGLE 0
#define PAN_BVH_CASE_BOX32    1
#define PAN_BVH_CASE_INSTANCE 2
#define PAN_BVH_CASE_AABB     3
#define PAN_BVH_CASE_BOX16    4

/* 结点号（相对或绝对，只看低 3 位）落到哪条分支。嵌套次序与 panvk_nir_rt.c 遍历
 * 循环里的四层 if 相同；改动其中一边时两边一起改。第 2 位分出三角形，第 1 位分出
 * 实例与 AABB，剩下两类（box16 与 box32）再用第 0 位分：不满足 LEAF 的一组里第 0
 * 位为 1 是 box32、为 0 是 box16。 */
#define PAN_BVH_TRAVERSAL_CASE(node)                                           \
   (!((node) & PAN_BVH_TEST_NOT_TRIANGLE) ? PAN_BVH_CASE_TRIANGLE              \
    : !((node) & PAN_BVH_TEST_LEAF)                                            \
       ? (!((node) & PAN_BVH_TEST_BOX32) ? PAN_BVH_CASE_BOX16                  \
                                         : PAN_BVH_CASE_BOX32)                 \
    : !((node) & PAN_BVH_TEST_AABB)       ? PAN_BVH_CASE_INSTANCE              \
                                          : PAN_BVH_CASE_AABB)

static_assert(PAN_BVH_TRAVERSAL_CASE(pan_bvh_node_triangle) == PAN_BVH_CASE_TRIANGLE,
              "triangle node must reach the triangle case");
static_assert(PAN_BVH_TRAVERSAL_CASE(pan_bvh_node_box16) == PAN_BVH_CASE_BOX16,
              "box16 node must reach the box16 case");
static_assert(PAN_BVH_TRAVERSAL_CASE(pan_bvh_node_box32) == PAN_BVH_CASE_BOX32,
              "box32 node must reach the box32 case");
static_assert(PAN_BVH_TRAVERSAL_CASE(pan_bvh_node_instance) == PAN_BVH_CASE_INSTANCE,
              "instance node must reach the instance case");
static_assert(PAN_BVH_TRAVERSAL_CASE(pan_bvh_node_aabb) == PAN_BVH_CASE_AABB,
              "aabb node must reach the aabb case");

/* 第 1 位为 0 的两类里第 0 位分 box32 与 box16：box32 有、box16 没有。 */
static_assert((pan_bvh_node_box32 & PAN_BVH_TEST_BOX32) != 0,
              "box32 type must set the box32 test bit");
static_assert((pan_bvh_node_box16 & PAN_BVH_TEST_BOX32) == 0,
              "box16 type must clear the box32 test bit");
#if defined(VK_BUILD_FLAG_COUNT)
/* 与公共运行时的标志个数对齐：驱动位接在两个公共标志之后，UPDATE_IN_PLACE 占 +0。 */
static_assert(PAN_BUILD_FLAG_USE_BOX16 == (1u << (VK_BUILD_FLAG_COUNT + 1)),
              "box16 build flag bit must follow the shared flags");
#endif
#endif

#ifdef VULKAN
/* 着色器一侧的引用类型：对齐照 C 一侧的天然对齐。 */
TYPE(pan_accel_struct_header, 8);
TYPE(pan_accel_struct_geometry_info, 4);
TYPE(pan_accel_struct_omm_link, 8);
TYPE(pan_accel_struct_serialization_header, 8);
TYPE(pan_accel_struct_serialization_block, 8);
TYPE(pan_bvh_triangle_node, 4);
TYPE(pan_bvh_aabb_node, 4);
TYPE(pan_bvh_instance_node, 8);
TYPE(pan_bvh_box32_node, 4);
TYPE(pan_bvh_box16_node, 4);
#endif

#endif
