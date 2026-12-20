/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 加速结构的构建输入核对与换算纯函数的单测（meson test，套件 d3d12，名称按
 * 被测模块的文档号；框架约定见模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_rt_rules.h（header-only，不链接 d3d12_cmd_rtas.c）。用例与
 * 模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/ 的 design.md、reference.md 逐条对应：
 *   1. 构建标志与几何标志的位、顶点格式与索引格式的编号、拷贝模式与构建后信息
 *      的编号：用编译期断言核对数值。
 *   2. 构建输入的每条拒绝：构建标志的未知位、PERFORM_UPDATE 的源地址、非更新时
 *      的源地址、类型、DescsLayout、项数上限、几何类型与混用、几何标志、顶点与
 *      索引格式、变换地址对齐、AABB 步长、图元总数。
 *   3. 图元数与 maxVertex 的换算：有索引按 IndexCount / 3，无索引按
 *      VertexCount / 3。
 *   4. 序列化头的 56 字节与五个偏移；驱动匹配标识的四种状态。
 *   5. 目标、草稿、实例描述与 AABB 地址的对齐。
 *   6. OMM 三角形几何（D12-ADV-RT 的 T89）：几何类型 2 换成三角形加六个 omm_*
 *      字段的收下与换算（无索引、R8、R16、R32 四种索引、BaseLocation 原样、有
 *      格式而步长为 0），与普通三角形混用允许、与 AABB 混用拒绝，八种拒绝（两个
 *      指针为空、索引格式表外、无索引时索引地址与步长非 0、有格式而索引地址为 0、
 *      索引步长不是格式字节数的整数倍、索引地址不按宽度对齐、OMM 数组不按 128
 *      字节对齐）；0110 的两个 OMM 构建标志收下、原值保留，ALLOW_DATA_ACCESS
 *      （0x100）拒绝且中立 flags 里不出现这一位。
 *
 * 输入说明：构建入参按开发板实测的原值输入一遍（层级 1.1 的测试开关下，运行时
 * 把四个构建调用原样交给驱动）：底层结构 0（两份三角形几何，几何 0 带不透明
 * 标志、索引格式 UNKNOWN、顶点格式 R32G32B32_FLOAT、步长 12、顶点数 3）、底层
 * 结构 1（一个 AABB、步长 24）、顶层结构（4 个实例）与原地更新（Flags 0x23、
 * 源等于目标）。构建后信息四种类型的编号与目标地址也按实测值输入。驱动匹配标识
 * 的实测输入是类型 0、GUID 与版本数据全 0，本驱动的标识取非 0 的两段字节，应得
 * UNRECOGNIZED。
 */
// 文档：D12-ADV-RT

#include "d3d12_rt_rules.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 构建标志、几何标志与实例标志的位（本文件的中立值与 DDI 的取值相同）。
 * 每一位先与本文件写下的中立值对照，再与 DDI 的同名枚举对照。 */
_Static_assert(D3D12_RT_BUILD_FLAG_ALLOW_UPDATE == 0x01,
               "the neutral ALLOW_UPDATE is 0x1");
_Static_assert(D3D12_RT_BUILD_FLAG_ALLOW_UPDATE ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE,
               "the neutral ALLOW_UPDATE equals the DDI build flag");
_Static_assert(D3D12_RT_BUILD_FLAG_ALLOW_COMPACTION == 0x02,
               "the neutral ALLOW_COMPACTION is 0x2");
_Static_assert(D3D12_RT_BUILD_FLAG_ALLOW_COMPACTION ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION,
               "the neutral ALLOW_COMPACTION equals the DDI build flag");
_Static_assert(D3D12_RT_BUILD_FLAG_PREFER_FAST_TRACE == 0x04,
               "the neutral PREFER_FAST_TRACE is 0x4");
_Static_assert(D3D12_RT_BUILD_FLAG_PREFER_FAST_TRACE ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE,
               "the neutral PREFER_FAST_TRACE equals the DDI build flag");
_Static_assert(D3D12_RT_BUILD_FLAG_PREFER_FAST_BUILD == 0x08,
               "the neutral PREFER_FAST_BUILD is 0x8");
_Static_assert(D3D12_RT_BUILD_FLAG_PREFER_FAST_BUILD ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD,
               "the neutral PREFER_FAST_BUILD equals the DDI build flag");
_Static_assert(D3D12_RT_BUILD_FLAG_MINIMIZE_MEMORY == 0x10,
               "the neutral MINIMIZE_MEMORY is 0x10");
_Static_assert(D3D12_RT_BUILD_FLAG_MINIMIZE_MEMORY ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_MINIMIZE_MEMORY,
               "the neutral MINIMIZE_MEMORY equals the DDI build flag");
_Static_assert(D3D12_RT_BUILD_FLAG_PERFORM_UPDATE == 0x20,
               "the neutral PERFORM_UPDATE is 0x20");
_Static_assert(D3D12_RT_BUILD_FLAG_PERFORM_UPDATE ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE,
               "the neutral PERFORM_UPDATE equals the DDI build flag");
/* 0110 档的三个构建标志（D12-ADV-RT 的 T89）。前两个与 Vulkan 的第 6、7 位同值
 * （ALLOW_OPACITY_MICROMAP_UPDATE、ALLOW_DISABLE_OPACITY_MICROMAPS），收下并原值
 * 下传；第三个在 Vulkan 一侧是第 11 位（ALLOW_DATA_ACCESS_BIT_KHR，0x800），而
 * Vulkan 的第 8 位（0x100）是 ALLOW_OPACITY_MICROMAP_DATA_UPDATE——本驱动拒绝
 * D3D12 的 0x100，绝不能把它当下传成第 8 位（设计第 8 条）。 */
_Static_assert(D3D12_RT_BUILD_FLAG_ALLOW_OMM_UPDATE == 0x40,
               "the neutral ALLOW_OMM_UPDATE is 0x40");
_Static_assert(D3D12_RT_BUILD_FLAG_ALLOW_OMM_UPDATE ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_OMM_UPDATE_0110,
               "the neutral ALLOW_OMM_UPDATE equals the DDI 0110 build flag");
_Static_assert(D3D12_RT_BUILD_FLAG_ALLOW_DISABLE_OMMS == 0x80,
               "the neutral ALLOW_DISABLE_OMMS is 0x80");
_Static_assert(D3D12_RT_BUILD_FLAG_ALLOW_DISABLE_OMMS ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_DISABLE_OMMS_0110,
               "the neutral ALLOW_DISABLE_OMMS equals the DDI 0110 build flag");
_Static_assert(D3D12_RT_BUILD_FLAG_ALLOW_DATA_ACCESS == 0x100,
               "the D3D12 ALLOW_DATA_ACCESS is 0x100");
_Static_assert(D3D12_RT_BUILD_FLAG_ALLOW_DATA_ACCESS ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_DATA_ACCESS_0110,
               "the neutral ALLOW_DATA_ACCESS equals the DDI 0110 build flag");
_Static_assert(D3D12_RT_BUILD_FLAGS_KNOWN == 0xff,
               "the known build flags are 0x3f plus the OMM 0x40 and 0x80");
_Static_assert(D3D12_RT_GEOMETRY_FLAG_OPAQUE == 0x01,
               "the neutral OPAQUE is 0x1");
_Static_assert(D3D12_RT_GEOMETRY_FLAG_OPAQUE ==
                  (unsigned)D3D12DDI_RAYTRACING_GEOMETRY_FLAG_OPAQUE,
               "the neutral OPAQUE equals the DDI geometry flag");
_Static_assert(D3D12_RT_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION == 0x02,
               "the neutral NO_DUPLICATE_ANYHIT_INVOCATION is 0x2");
_Static_assert(D3D12_RT_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION,
               "the neutral NO_DUPLICATE_ANYHIT_INVOCATION equals the DDI "
               "geometry flag");
_Static_assert(D3D12_RT_GEOMETRY_FLAGS_KNOWN == 0x03,
               "the known geometry flags are 0x3");
_Static_assert(D3D12_RT_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE == 0x01,
               "the neutral TRIANGLE_CULL_DISABLE is 0x1");
_Static_assert(D3D12_RT_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE,
               "the neutral TRIANGLE_CULL_DISABLE equals the DDI instance flag");
_Static_assert(D3D12_RT_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE == 0x02,
               "the neutral TRIANGLE_FRONT_COUNTERCLOCKWISE is 0x2");
_Static_assert(D3D12_RT_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE,
               "the neutral TRIANGLE_FRONT_COUNTERCLOCKWISE equals the DDI "
               "instance flag");
_Static_assert(D3D12_RT_INSTANCE_FLAG_FORCE_OPAQUE == 0x04,
               "the neutral FORCE_OPAQUE is 0x4");
_Static_assert(D3D12_RT_INSTANCE_FLAG_FORCE_OPAQUE ==
                  (unsigned)D3D12DDI_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE,
               "the neutral FORCE_OPAQUE equals the DDI instance flag");
_Static_assert(D3D12_RT_INSTANCE_FLAG_FORCE_NON_OPAQUE == 0x08,
               "the neutral FORCE_NON_OPAQUE is 0x8");
_Static_assert(D3D12_RT_INSTANCE_FLAG_FORCE_NON_OPAQUE ==
                  (unsigned)D3D12DDI_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE,
               "the neutral FORCE_NON_OPAQUE equals the DDI instance flag");
_Static_assert(D3D12_RT_INSTANCE_FLAG_FORCE_OMM_2_STATE == 0x10,
               "the neutral FORCE_OMM_2_STATE is 0x10");
_Static_assert(D3D12_RT_INSTANCE_FLAG_FORCE_OMM_2_STATE ==
                  (unsigned)
                     D3D12DDI_RAYTRACING_INSTANCE_FLAG_FORCE_OMM_2_STATE_0110,
               "the neutral FORCE_OMM_2_STATE equals the DDI instance flag");
_Static_assert(D3D12_RT_INSTANCE_FLAG_DISABLE_OMMS == 0x20,
               "the neutral DISABLE_OMMS is 0x20");
_Static_assert(D3D12_RT_INSTANCE_FLAG_DISABLE_OMMS ==
                  (unsigned)D3D12DDI_RAYTRACING_INSTANCE_FLAG_DISABLE_OMMS_0110,
               "the neutral DISABLE_OMMS equals the DDI instance flag");
_Static_assert(D3D12_RT_INSTANCE_FLAGS_KNOWN == 0x3f,
               "the known instance flags are the four 1.1 bits plus the OMM "
               "0x10 and 0x20");
/* OMM 链接的索引类型（T89）：与 bvh/pan_bvh.h 的 PAN_OMM_INDEX_* 同值（NONE 0、
 * U8 1、U16 2、U32 3）。前端不引那个头，相等由后端一侧的编译期断言对上
 * （d3d12_device_panvk.c 对 panvk_d3d12.h 的镜像常量、PanVK 一侧对 PAN_OMM_*）。 */
_Static_assert(D3D12_RT_OMM_INDEX_NONE == 0, "PAN_OMM_INDEX_NONE is 0");
_Static_assert(D3D12_RT_OMM_INDEX_U8 == 1, "PAN_OMM_INDEX_U8 is 1");
_Static_assert(D3D12_RT_OMM_INDEX_U16 == 2, "PAN_OMM_INDEX_U16 is 2");
_Static_assert(D3D12_RT_OMM_INDEX_U32 == 3, "PAN_OMM_INDEX_U32 is 3");

/* 几何类型的编号。DDI 的枚举有三个取值：三角形 0、AABB 1 与 OMM 三角形 2
 * （OMM_TRIANGLES_0110，取值 2）。第三个自 D12-ADV-RT 的 T89 起收下：中立结构仍
 * 记三角形，另填六个 omm_* 字段；表外取值拒绝。 */
_Static_assert((unsigned)D3D12DDI_RAYTRACING_GEOMETRY_TYPE_TRIANGLES ==
                  (unsigned)D3D12_RT_GEOMETRY_TRIANGLES,
               "the DDI triangle geometry type equals the neutral one");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS ==
                  (unsigned)D3D12_RT_GEOMETRY_PROCEDURAL_PRIMITIVE_AABBS,
               "the DDI AABB geometry type equals the neutral one");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES_0110 ==
                  2,
               "the DDI OMM triangle geometry type is 2");

/* 顶点格式与索引格式的编号（取 VkFormat 与 VkIndexType 的取值）。 */
_Static_assert(D3D12_RT_VERTEX_FORMAT_UNDEFINED == 0,
               "VK_FORMAT_UNDEFINED is 0");
_Static_assert(D3D12_RT_VERTEX_FORMAT_R32G32_FLOAT == 103,
               "VK_FORMAT_R32G32_SFLOAT is 103");
_Static_assert(D3D12_RT_VERTEX_FORMAT_R32G32B32_FLOAT == 106,
               "VK_FORMAT_R32G32B32_SFLOAT is 106");
_Static_assert(D3D12_RT_VERTEX_FORMAT_R16G16_FLOAT == 83,
               "VK_FORMAT_R16G16_SFLOAT is 83");
_Static_assert(D3D12_RT_VERTEX_FORMAT_R16G16B16A16_FLOAT == 97,
               "VK_FORMAT_R16G16B16A16_SFLOAT is 97");
_Static_assert(D3D12_RT_VERTEX_FORMAT_R16G16_SNORM == 78,
               "VK_FORMAT_R16G16_SNORM is 78");
_Static_assert(D3D12_RT_VERTEX_FORMAT_R16G16B16A16_SNORM == 92,
               "VK_FORMAT_R16G16B16A16_SNORM is 92");
_Static_assert(D3D12_RT_VERTEX_FORMAT_R16G16B16A16_UNORM == 91,
               "VK_FORMAT_R16G16B16A16_UNORM is 91");
_Static_assert(D3D12_RT_VERTEX_FORMAT_R16G16_UNORM == 77,
               "VK_FORMAT_R16G16_UNORM is 77");
_Static_assert(D3D12_RT_VERTEX_FORMAT_A2B10G10R10_UNORM_PACK32 == 64,
               "VK_FORMAT_A2B10G10R10_UNORM_PACK32 is 64");
_Static_assert(D3D12_RT_VERTEX_FORMAT_R8G8B8A8_UNORM == 37,
               "VK_FORMAT_R8G8B8A8_UNORM is 37");
_Static_assert(D3D12_RT_VERTEX_FORMAT_R8G8_UNORM == 16,
               "VK_FORMAT_R8G8_UNORM is 16");
_Static_assert(D3D12_RT_VERTEX_FORMAT_R8G8B8A8_SNORM == 38,
               "VK_FORMAT_R8G8B8A8_SNORM is 38");
_Static_assert(D3D12_RT_VERTEX_FORMAT_R8G8_SNORM == 17,
               "VK_FORMAT_R8G8_SNORM is 17");
_Static_assert(D3D12_RT_INDEX_TYPE_NONE == 1000165000,
               "VK_INDEX_TYPE_NONE_KHR is 1000165000");
_Static_assert(D3D12_RT_INDEX_TYPE_UINT16 == 0, "VK_INDEX_TYPE_UINT16 is 0");
_Static_assert(D3D12_RT_INDEX_TYPE_UINT32 == 1, "VK_INDEX_TYPE_UINT32 is 1");

/* 拷贝模式与构建后信息的编号（按 DXR 规范的模式、类型与描述大小）。 */
_Static_assert(D3D12_RT_COPY_MODE_CLONE == 0, "clone is 0");
_Static_assert(D3D12_RT_COPY_MODE_COMPACT == 1, "compact is 1");
_Static_assert(D3D12_RT_COPY_MODE_SERIALIZE == 2, "serialize is 2");
_Static_assert(D3D12_RT_COPY_MODE_DESERIALIZE == 3, "deserialize is 3");
/* 工具可视化的中立编号是本驱动自己的 4（DDI 的同一个模式是 2，它不是 Vulkan
 * 的取值，因此与 DDI 的编号不同）。 */
_Static_assert(D3D12_RT_COPY_MODE_VISUALIZE == 4, "tools visualization is 4");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE ==
                    0,
               "the DDI clone mode is 0");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT ==
                    1,
               "the DDI compact mode is 1");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_VISUALIZATION_DECODE_FOR_TOOLS ==
                    2,
               "the DDI tools visualization mode is 2");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_SERIALIZE ==
                    3,
               "the DDI serialize mode is 3");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_DESERIALIZE ==
                    4,
               "the DDI deserialize mode is 4");
_Static_assert(D3D12_RT_POSTBUILD_INFO_COMPACTED_SIZE == 0, "compacted is 0");
_Static_assert(D3D12_RT_POSTBUILD_INFO_TOOLS_VISUALIZATION == 1,
               "tools visualization is 1");
_Static_assert(D3D12_RT_POSTBUILD_INFO_SERIALIZATION == 2, "serialization is 2");
_Static_assert(D3D12_RT_POSTBUILD_INFO_CURRENT_SIZE == 3, "current size is 3");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE ==
                    0,
               "the DDI compacted size type is 0");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_TOOLS_VISUALIZATION ==
                    1,
               "the DDI tools visualization type is 1");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_SERIALIZATION ==
                    2,
               "the DDI serialization type is 2");
_Static_assert((unsigned)D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_CURRENT_SIZE ==
                    3,
               "the DDI current size type is 3");

/* 对齐常量与上限（按 DXR 规范）。 */
_Static_assert(D3D12_RT_ACCELERATION_STRUCTURE_ALIGNMENT == 256,
               "the acceleration structure alignment is 256");
_Static_assert(D3D12_RT_AABB_ALIGNMENT == 8, "the AABB alignment is 8");
_Static_assert(D3D12_RT_INSTANCE_DESCS_ALIGNMENT == 16,
               "the instance descs alignment is 16");
_Static_assert(D3D12_RT_TRANSFORM3X4_ALIGNMENT == 16,
               "the transform alignment is 16");
_Static_assert(D3D12_RT_MAX_GEOMETRIES == 16777216u, "the geometry limit is 2^24");
_Static_assert(D3D12_RT_MAX_INSTANCES == 16777216u, "the instance limit is 2^24");
_Static_assert(D3D12_RT_MAX_PRIMITIVES == 536870912u,
               "the primitive limit is 2^29");

/* 序列化头与实例描述的大小、偏移（按 DXR 规范）。头结构取 DDI 的同名结构
 * （字段顺序与偏移 0、16、32、40、48）。 */
_Static_assert(sizeof(GUID) == 16, "a GUID is 16 bytes");
_Static_assert(sizeof(D3D12DDI_SERIALIZED_RAYTRACING_ACCELERATION_STRUCTURE_HEADER_0054) ==
                    56,
               "the serialized header is 56 bytes");
_Static_assert(offsetof(D3D12DDI_SERIALIZED_RAYTRACING_ACCELERATION_STRUCTURE_HEADER_0054,
                         DriverMatchingIdentifier) == 0,
               "the driver matching identifier is at offset 0");
_Static_assert(offsetof(D3D12DDI_SERIALIZED_RAYTRACING_ACCELERATION_STRUCTURE_HEADER_0054,
                         DriverMatchingIdentifier.DriverOpaqueVersioningData) ==
                    16,
               "the versioning data is at offset 16");
_Static_assert(offsetof(D3D12DDI_SERIALIZED_RAYTRACING_ACCELERATION_STRUCTURE_HEADER_0054,
                         SerializedSizeInBytesIncludingHeader) == 32,
               "the serialized size is at offset 32");
_Static_assert(offsetof(D3D12DDI_SERIALIZED_RAYTRACING_ACCELERATION_STRUCTURE_HEADER_0054,
                         DeserializedSizeInBytes) == 40,
               "the deserialized size is at offset 40");
_Static_assert(offsetof(D3D12DDI_SERIALIZED_RAYTRACING_ACCELERATION_STRUCTURE_HEADER_0054,
                         NumBottomLevelAccelerationStructurePointersAfterHeader) ==
                    48,
               "the bottom level pointer count is at offset 48");
_Static_assert(sizeof(D3D12DDI_RAYTRACING_INSTANCE_DESC_0054) == 64,
               "the DDI instance desc is 64 bytes");
_Static_assert(sizeof(D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054) ==
                    32,
               "the DDI matching identifier is 32 bytes");
_Static_assert(sizeof(D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054) ==
                    16,
               "the DDI postbuild info desc is 16 bytes");
_Static_assert(D3D12_RT_DRIVER_IDENTIFIER_SIZE == 32,
               "the driver identifier is 32 bytes");

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 开发板实测的地址（层级 1.1，运行时把构建调用原样交给驱动）。 */
#define BOARD_RTAS_BLAS0_DEST 0x1fffa0000ull
#define BOARD_RTAS_BLAS0_SCRATCH 0x1fff70000ull
#define BOARD_RTAS_BLAS0_VERTEX0 0x1fffd0000ull
#define BOARD_RTAS_BLAS0_VERTEX1 0x1fffd0024ull
#define BOARD_RTAS_BLAS1_DEST 0x1fff90000ull
#define BOARD_RTAS_BLAS1_SCRATCH 0x1fff60000ull
#define BOARD_RTAS_BLAS1_AABB 0x1fffc0000ull
#define BOARD_RTAS_TLAS_DEST 0x1fff80000ull
#define BOARD_RTAS_TLAS_SCRATCH 0x1fff50000ull
#define BOARD_RTAS_TLAS_INSTANCES 0x1fffb0000ull
#define BOARD_RTAS_UPDATE_SCRATCH 0x1fff20000ull
#define BOARD_RTAS_POSTBUILD_BASE 0x1fff40000ull
/* OMM 链接的地址（T89）：数组 128 字节对齐，索引缓冲按 4 字节取（三种索引宽度
 * 都能用）。OMM 数组在探针场景里与加速结构分开，取一个不与上面几个重叠的。 */
#define BOARD_RTAS_BLAS0_OMM 0x1fffd0400ull
#define BOARD_RTAS_BLAS0_OMM_INDEX 0x1fff11000ull

/* 构造一份三角形几何，再按参数替换。 */
static D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054
make_triangles(DXGI_FORMAT vertex_format, DXGI_FORMAT index_format,
               UINT index_count, UINT vertex_count, uint64_t index_buffer,
               uint64_t vertex_buffer, uint64_t stride, uint64_t transform)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom;

   memset(&geom, 0, sizeof(geom));
   geom.Type = D3D12DDI_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
   geom.Flags = D3D12DDI_RAYTRACING_GEOMETRY_FLAG_NONE;
   geom.Triangles.ColumnMajorTransform3x4 = transform;
   geom.Triangles.IndexFormat = index_format;
   geom.Triangles.VertexFormat = vertex_format;
   geom.Triangles.IndexCount = index_count;
   geom.Triangles.VertexCount = vertex_count;
   geom.Triangles.IndexBuffer = index_buffer;
   geom.Triangles.VertexBuffer.StartAddress = vertex_buffer;
   geom.Triangles.VertexBuffer.StrideInBytes = stride;
   return geom;
}

/* 构造一份 AABB 几何。 */
static D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054
make_aabbs(uint64_t count, uint64_t address, uint64_t stride)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom;

   memset(&geom, 0, sizeof(geom));
   geom.Type = D3D12DDI_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS;
   geom.Flags = D3D12DDI_RAYTRACING_GEOMETRY_FLAG_NONE;
   geom.AABBs.AABBCount = count;
   geom.AABBs.AABBs.StartAddress = address;
   geom.AABBs.AABBs.StrideInBytes = stride;
   return geom;
}

/* 构造一次构建的入参（几何数组由调用方在后面填）。 */
static D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054
make_build(D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE type,
           unsigned flags, UINT num_descs,
           D3D12DDI_ELEMENTS_LAYOUT layout, uint64_t dest, uint64_t source,
           uint64_t scratch)
{
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 args;

   memset(&args, 0, sizeof(args));
   args.DestAccelerationStructureData = dest;
   args.SourceAccelerationStructureData = source;
   args.ScratchAccelerationStructureData = scratch;
   args.Inputs.Type = type;
   args.Inputs.Flags =
      (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS)flags;
   args.Inputs.NumDescs = num_descs;
   args.Inputs.DescsLayout = layout;
   return args;
}

/* 一份收下的构建：一份不透明三角形几何，地址与标志都合法。 */
static D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054
make_valid_blas(D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 *geom,
                unsigned flags, uint64_t dest, uint64_t source)
{
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 args;

   *geom = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0,
                          3, 0, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   geom->Flags = D3D12DDI_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
   args = make_build(D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL,
                     flags, 1, D3D12DDI_ELEMENTS_LAYOUT_ARRAY, dest, source,
                     0x12345000ull);
   args.Inputs.pGeometryDescs = geom;
   return args;
}

static void
check_accept(int accepted)
{
   CHECK(accepted == 1);
}

/* 核对一次拒绝：字段名、原值与原因短语都要与代码写出的相同。失配时打出实际值。 */
static void
check_reject(int accepted, const struct d3d12_rt_rules_error *err,
             const char *field, unsigned long long value, const char *reason)
{
   if (accepted == 0 && err->field != NULL &&
       strcmp(err->field, field) == 0 && err->value == value &&
       err->reason != NULL && strcmp(err->reason, reason) == 0)
      return;

   fprintf(stderr,
           "FAIL reject: accepted=%d field=%s value=0x%llx reason=%s\n"
           "              expected field=%s value=0x%llx reason=%s\n", accepted,
           err->field != NULL ? err->field : "(null)", err->value,
           err->reason != NULL ? err->reason : "(null)", field, value, reason);
   fails++;
}

static void
case_constants(void)
{
   /* 数值由文件头的编译期断言核对。这里只核两个纯函数的边界。 */
   enum d3d12_rt_vertex_format vertex_format;
   enum d3d12_rt_index_type index_type;

   CHECK(d3d12_rt_vertex_format(DXGI_FORMAT_R32G32_FLOAT, &vertex_format) == 1);
   CHECK(vertex_format == D3D12_RT_VERTEX_FORMAT_R32G32_FLOAT);
   CHECK(d3d12_rt_index_type(DXGI_FORMAT_UNKNOWN, &index_type) == 1);
   CHECK(index_type == D3D12_RT_INDEX_TYPE_NONE);
}

static void
case_build_flags(void)
{
   struct d3d12_rt_build_desc desc;
   struct d3d12_rt_geometry geometry;
   struct d3d12_rt_rules_error err;
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom;
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 args;
   int accepted;

   memset(&err, 0, sizeof(err));

   /* 开发板实测的底层结构 0：Flags=0x3 收下。 */
   args = make_valid_blas(&geom, 0x3, BOARD_RTAS_BLAS0_DEST, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(desc.type == D3D12_RT_STRUCTURE_BOTTOM_LEVEL);
   CHECK(desc.flags == 0x3);
   CHECK(desc.update == false);
   CHECK(desc.geometry_count == 1);
   /* 同一个入参经只核对的入口也收下。 */
   check_accept(d3d12_rt_build_info_check(&args, &err));

   /* 0110 的两个 OMM 构建标志收下，中立 flags 原值保留（它们与 Vulkan 的第 6、7
    * 位同值，后端按原值下传）：0x40 单独、0x80 单独与两者相加各一遍。 */
   args = make_valid_blas(&geom, 0x40, BOARD_RTAS_BLAS0_DEST, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(desc.flags == 0x40);
   args = make_valid_blas(&geom, 0x80, BOARD_RTAS_BLAS0_DEST, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(desc.flags == 0x80);
   args = make_valid_blas(&geom, 0xc3, BOARD_RTAS_BLAS0_DEST, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(desc.flags == 0xc3);

   /* ALLOW_DATA_ACCESS（0x100）拒绝：它不是 Vulkan 的第 8 位，中立 flags 里绝不
    * 出现 0x100（第 8 位是 ALLOW_OPACITY_MICROMAP_DATA_UPDATE）。单跑一遍与带上
    * 两个 OMM 位各一遍，两遍都写原值。 */
   memset(&desc, 0, sizeof(desc));
   args = make_valid_blas(&geom, 0x100, BOARD_RTAS_BLAS0_DEST, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_reject(accepted, &err, "Flags", 0x100,
                "has ALLOW_DATA_ACCESS_0110 0x100, which is not implemented "
                "(this driver does not implement triangle vertex position "
                "data access, and 0x100 must not be passed down as Vulkan bit "
                "8, ALLOW_OPACITY_MICROMAP_DATA_UPDATE_BIT_EXT)");
   CHECK(desc.flags == 0 && desc.update == false);
   args = make_valid_blas(&geom, 0x1c0, BOARD_RTAS_BLAS0_DEST, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_reject(accepted, &err, "Flags", 0x1c0,
                "has ALLOW_DATA_ACCESS_0110 0x100, which is not implemented "
                "(this driver does not implement triangle vertex position "
                "data access, and 0x100 must not be passed down as Vulkan bit "
                "8, ALLOW_OPACITY_MICROMAP_DATA_UPDATE_BIT_EXT)");
   CHECK((desc.flags & 0x100) == 0);

   /* 已知位之外（0x200 与它上面的位）照旧拒绝。 */
   args = make_valid_blas(&geom, 0x200, BOARD_RTAS_BLAS0_DEST, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_reject(accepted, &err, "Flags", 0x200,
                "has bits outside the known build flags (0xff)");
   args = make_valid_blas(&geom, 0x800, BOARD_RTAS_BLAS0_DEST, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_reject(accepted, &err, "Flags", 0x800,
                "has bits outside the known build flags (0xff)");

   /* PERFORM_UPDATE 但源地址为 0：拒绝。 */
   args = make_valid_blas(&geom, 0x20, BOARD_RTAS_BLAS0_DEST, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_reject(accepted, &err, "SourceAccelerationStructureData", 0,
                "is 0 while PERFORM_UPDATE is set");

   /* 原地更新：源等于目标，收下。 */
   args = make_valid_blas(&geom, 0x20, BOARD_RTAS_BLAS0_DEST,
                          BOARD_RTAS_BLAS0_DEST);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(desc.update == true);

   /* 更新后的结果仍可更新：0x21 收下。中立结构的 flags 去掉 PERFORM_UPDATE
    * 一位，其余照原值。 */
   args = make_valid_blas(&geom, 0x21, BOARD_RTAS_BLAS0_DEST,
                          BOARD_RTAS_BLAS0_DEST);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(desc.flags == 0x01);
   CHECK(desc.update == true);

   /* 不更新时源地址必须是 0。 */
   args = make_valid_blas(&geom, 0x1, BOARD_RTAS_BLAS0_DEST,
                          BOARD_RTAS_BLAS0_DEST);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_reject(accepted, &err, "SourceAccelerationStructureData",
                BOARD_RTAS_BLAS0_DEST,
                "is not 0 while PERFORM_UPDATE is not set");

   /* 结构类型只收顶层与底层。 */
   args = make_valid_blas(&geom, 0x3, BOARD_RTAS_BLAS0_DEST, 0);
   args.Inputs.Type = (D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE)2;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_reject(accepted, &err, "Type", 2,
                "is not a raytracing structure type");

   /* DescsLayout 只收数组与指针数组。 */
   args = make_valid_blas(&geom, 0x3, BOARD_RTAS_BLAS0_DEST, 0);
   args.Inputs.DescsLayout = (D3D12DDI_ELEMENTS_LAYOUT)2;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_reject(accepted, &err, "DescsLayout", 2,
                "is not a raytracing elements layout");

   /* 入参为空：拒绝。 */
   accepted = d3d12_rt_build_desc_convert(NULL, &desc, &geometry, &err);
   check_reject(accepted, &err, "args", 0, "is NULL");

   /* 项数上限：顶层按实例、底层按几何，各收 2^24，2^24 + 1 拒绝。 */
   CHECK(d3d12_rt_build_count_valid(D3D12_RT_STRUCTURE_TOP_LEVEL,
                                    D3D12_RT_MAX_INSTANCES) == 1);
   CHECK(d3d12_rt_build_count_valid(D3D12_RT_STRUCTURE_BOTTOM_LEVEL,
                                    D3D12_RT_MAX_GEOMETRIES) == 1);
   CHECK(d3d12_rt_build_count_valid(D3D12_RT_STRUCTURE_TOP_LEVEL,
                                    D3D12_RT_MAX_INSTANCES + 1) == 0);
   CHECK(d3d12_rt_build_count_valid(D3D12_RT_STRUCTURE_BOTTOM_LEVEL,
                                    D3D12_RT_MAX_GEOMETRIES + 1) == 0);
   CHECK(d3d12_rt_build_count_valid(2, 0) == 0);
}

static void
case_vertex_formats(void)
{
   static const struct {
      DXGI_FORMAT dxgi;
      enum d3d12_rt_vertex_format expected;
   } table[] = {
      {DXGI_FORMAT_R32G32_FLOAT, D3D12_RT_VERTEX_FORMAT_R32G32_FLOAT},
      {DXGI_FORMAT_R32G32B32_FLOAT, D3D12_RT_VERTEX_FORMAT_R32G32B32_FLOAT},
      {DXGI_FORMAT_R16G16_FLOAT, D3D12_RT_VERTEX_FORMAT_R16G16_FLOAT},
      {DXGI_FORMAT_R16G16B16A16_FLOAT,
       D3D12_RT_VERTEX_FORMAT_R16G16B16A16_FLOAT},
      {DXGI_FORMAT_R16G16_SNORM, D3D12_RT_VERTEX_FORMAT_R16G16_SNORM},
      {DXGI_FORMAT_R16G16B16A16_SNORM,
       D3D12_RT_VERTEX_FORMAT_R16G16B16A16_SNORM},
      {DXGI_FORMAT_R16G16B16A16_UNORM,
       D3D12_RT_VERTEX_FORMAT_R16G16B16A16_UNORM},
      {DXGI_FORMAT_R16G16_UNORM, D3D12_RT_VERTEX_FORMAT_R16G16_UNORM},
      {DXGI_FORMAT_R10G10B10A2_UNORM,
       D3D12_RT_VERTEX_FORMAT_A2B10G10R10_UNORM_PACK32},
      {DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RT_VERTEX_FORMAT_R8G8B8A8_UNORM},
      {DXGI_FORMAT_R8G8_UNORM, D3D12_RT_VERTEX_FORMAT_R8G8_UNORM},
      {DXGI_FORMAT_R8G8B8A8_SNORM, D3D12_RT_VERTEX_FORMAT_R8G8B8A8_SNORM},
      {DXGI_FORMAT_R8G8_SNORM, D3D12_RT_VERTEX_FORMAT_R8G8_SNORM},
   };
   struct d3d12_rt_build_desc desc;
   struct d3d12_rt_geometry geometry;
   struct d3d12_rt_rules_error err;
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom;
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 args;
   enum d3d12_rt_vertex_format format;
   unsigned i;
   int accepted;

   memset(&err, 0, sizeof(err));
   for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      CHECK(d3d12_rt_vertex_format(table[i].dxgi, &format) == 1);
      CHECK(format == table[i].expected);

      /* 换算函数与构建入口对每一种都给出同一个编号。 */
      geom = make_triangles(table[i].dxgi, DXGI_FORMAT_UNKNOWN, 0, 3, 0,
                            BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
      args = make_build(
         D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 1,
         D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0, 0x12345000ull);
      args.Inputs.pGeometryDescs = &geom;
      accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
      check_accept(accepted);
      CHECK(geometry.vertex_format == table[i].expected);
   }

   /* 表外的三种取值拒绝。 */
   geom = make_triangles(DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_UNKNOWN, 0,
                         3, 0, BOARD_RTAS_BLAS0_VERTEX0, 16, 0);
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 1,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0, 0x12345000ull);
   args.Inputs.pGeometryDescs = &geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_reject(accepted, &err, "Geometry.VertexFormat", 2,
                "is not a raytracing vertex format");

   geom = make_triangles(DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_UNKNOWN, 0, 3, 0,
                         BOARD_RTAS_BLAS0_VERTEX0, 1, 0);
   args.Inputs.pGeometryDescs = &geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_reject(accepted, &err, "Geometry.VertexFormat", 61,
                "is not a raytracing vertex format");

   geom = make_triangles(DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, 0, 3, 0,
                         BOARD_RTAS_BLAS0_VERTEX0, 0, 0);
   args.Inputs.pGeometryDescs = &geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_reject(accepted, &err, "Geometry.VertexFormat", 0,
                "is not a raytracing vertex format");
}

static void
case_index_formats(void)
{
   struct d3d12_rt_build_desc desc;
   struct d3d12_rt_geometry geometry;
   struct d3d12_rt_rules_error err;
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom;
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 args;
   enum d3d12_rt_index_type index_type;
   int accepted;

   memset(&err, 0, sizeof(err));

   CHECK(d3d12_rt_index_type(DXGI_FORMAT_UNKNOWN, &index_type) == 1);
   CHECK(index_type == D3D12_RT_INDEX_TYPE_NONE);
   CHECK(d3d12_rt_index_type(DXGI_FORMAT_R16_UINT, &index_type) == 1);
   CHECK(index_type == D3D12_RT_INDEX_TYPE_UINT16);
   CHECK(d3d12_rt_index_type(DXGI_FORMAT_R32_UINT, &index_type) == 1);
   CHECK(index_type == D3D12_RT_INDEX_TYPE_UINT32);
   CHECK(d3d12_rt_index_type(DXGI_FORMAT_R8_UINT, &index_type) == 0);

   /* 无索引与两种索引格式各经构建入口收下一次。 */
   geom = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0, 3,
                         0, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 1,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0, 0x12345000ull);
   args.Inputs.pGeometryDescs = &geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(geometry.index_type == D3D12_RT_INDEX_TYPE_NONE);

   geom = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R16_UINT, 6,
                         8, 0x1fff00000ull, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   args.Inputs.pGeometryDescs = &geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(geometry.index_type == D3D12_RT_INDEX_TYPE_UINT16);

   geom = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R32_UINT, 6,
                         8, 0x1fff00000ull, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   args.Inputs.pGeometryDescs = &geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(geometry.index_type == D3D12_RT_INDEX_TYPE_UINT32);

   /* R8_UINT 拒绝。 */
   geom = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R8_UINT, 6,
                         8, 0x1fff00000ull, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   args.Inputs.pGeometryDescs = &geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_reject(accepted, &err, "Geometry.IndexFormat", 62,
                "is not a raytracing index format");
}

static void
case_primitive_counts(void)
{
   struct d3d12_rt_build_desc desc;
   struct d3d12_rt_geometry geometry;
   struct d3d12_rt_rules_error err;
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom;
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 args;
   int accepted;

   memset(&err, 0, sizeof(err));
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 1,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0, 0x12345000ull);

   /* 有索引：IndexCount 7 换 2 个三角形。 */
   geom = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R16_UINT, 7,
                         8, 0x1fff00000ull, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   args.Inputs.pGeometryDescs = &geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(geometry.primitive_count == 2);
   CHECK(geometry.max_vertex == 7);
   CHECK(geometry.vertex_count == 8);

   /* 无索引：VertexCount 5 换 1 个三角形，maxVertex 4。 */
   geom = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0, 5,
                         0, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   args.Inputs.pGeometryDescs = &geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(geometry.primitive_count == 1);
   CHECK(geometry.max_vertex == 4);

   /* 顶点数为 0：图元 0、maxVertex 0。 */
   geom = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0, 0,
                         0, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   args.Inputs.pGeometryDescs = &geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(geometry.primitive_count == 0);
   CHECK(geometry.max_vertex == 0);

   /* AABB：个数就是图元数，步长为 0 也收下。 */
   geom = make_aabbs(3, BOARD_RTAS_BLAS1_AABB, 24);
   args.Inputs.pGeometryDescs = &geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(geometry.primitive_count == 3);
   CHECK(geometry.aabb_stride == 24);

   geom.AABBs.AABBs.StrideInBytes = 0;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, &geometry, &err);
   check_accept(accepted);
   CHECK(geometry.aabb_stride == 0);
}

static void
case_scenes(void)
{
   struct d3d12_rt_build_desc desc;
   struct d3d12_rt_geometry geometries[2];
   struct d3d12_rt_rules_error err;
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom[2];
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 args;
   const D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 *pointers[1];
   int accepted;

   memset(&err, 0, sizeof(err));

   /* 底层结构 0：两份三角形几何，几何 0 带不透明标志，两份都是无索引、
    * R32G32B32_FLOAT、步长 12、顶点数 3。 */
   geom[0] = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0,
                            3, 0, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   geom[0].Flags = D3D12DDI_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
   geom[1] = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0,
                            3, 0, BOARD_RTAS_BLAS0_VERTEX1, 12, 0);
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 2,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0,
      BOARD_RTAS_BLAS0_SCRATCH);
   args.Inputs.pGeometryDescs = geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_accept(accepted);
   CHECK(desc.type == D3D12_RT_STRUCTURE_BOTTOM_LEVEL);
   CHECK(desc.flags == 0x3);
   CHECK(desc.update == false);
   CHECK(desc.geometry_count == 2);
   CHECK(desc.geometries == geometries);
   CHECK(desc.instance_count == 0);
   CHECK(desc.instance_address == 0);
   CHECK(desc.instance_array_of_pointers == false);
   CHECK(geometries[0].type == D3D12_RT_GEOMETRY_TRIANGLES);
   CHECK(geometries[0].flags == D3D12_RT_GEOMETRY_FLAG_OPAQUE);
   CHECK(geometries[0].vertex_format == D3D12_RT_VERTEX_FORMAT_R32G32B32_FLOAT);
   CHECK(geometries[0].vertex_stride == 12);
   CHECK(geometries[0].vertex_count == 3);
   CHECK(geometries[0].vertex_address == BOARD_RTAS_BLAS0_VERTEX0);
   CHECK(geometries[0].index_type == D3D12_RT_INDEX_TYPE_NONE);
   CHECK(geometries[0].index_address == 0);
   CHECK(geometries[0].transform_address == 0);
   CHECK(geometries[0].aabb_stride == 0);
   CHECK(geometries[0].aabb_address == 0);
   CHECK(geometries[0].primitive_count == 1);
   CHECK(geometries[0].max_vertex == 2);
   CHECK(geometries[1].type == D3D12_RT_GEOMETRY_TRIANGLES);
   CHECK(geometries[1].flags == 0);
   CHECK(geometries[1].vertex_address == BOARD_RTAS_BLAS0_VERTEX1);
   CHECK(geometries[1].primitive_count == 1);
   CHECK(geometries[1].max_vertex == 2);

   /* 底层结构 1：一个 AABB、步长 24。 */
   geom[0] = make_aabbs(1, BOARD_RTAS_BLAS1_AABB, 24);
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 1,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS1_DEST, 0,
      BOARD_RTAS_BLAS1_SCRATCH);
   args.Inputs.pGeometryDescs = geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_accept(accepted);
   CHECK(desc.geometry_count == 1);
   CHECK(geometries[0].type == D3D12_RT_GEOMETRY_PROCEDURAL_PRIMITIVE_AABBS);
   CHECK(geometries[0].flags == 0);
   CHECK(geometries[0].vertex_format == D3D12_RT_VERTEX_FORMAT_UNDEFINED);
   CHECK(geometries[0].index_type == D3D12_RT_INDEX_TYPE_NONE);
   CHECK(geometries[0].vertex_stride == 0);
   CHECK(geometries[0].vertex_count == 0);
   CHECK(geometries[0].vertex_address == 0);
   CHECK(geometries[0].index_address == 0);
   CHECK(geometries[0].transform_address == 0);
   CHECK(geometries[0].aabb_stride == 24);
   CHECK(geometries[0].aabb_address == BOARD_RTAS_BLAS1_AABB);
   CHECK(geometries[0].primitive_count == 1);
   CHECK(geometries[0].max_vertex == 0);

   /* 顶层结构：4 个实例。 */
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL, 0x2, 4,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_TLAS_DEST, 0,
      BOARD_RTAS_TLAS_SCRATCH);
   args.Inputs.InstanceDescs = BOARD_RTAS_TLAS_INSTANCES;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, NULL, &err);
   check_accept(accepted);
   CHECK(desc.type == D3D12_RT_STRUCTURE_TOP_LEVEL);
   CHECK(desc.flags == 0x2);
   CHECK(desc.update == false);
   CHECK(desc.geometry_count == 0);
   CHECK(desc.geometries == NULL);
   CHECK(desc.instance_count == 4);
   CHECK(desc.instance_address == BOARD_RTAS_TLAS_INSTANCES);
   CHECK(desc.instance_array_of_pointers == false);

   /* 同一顶层输入以 ARRAY_OF_POINTERS 再一次。 */
   args.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, NULL, &err);
   check_accept(accepted);
   CHECK(desc.instance_count == 4);
   CHECK(desc.instance_address == BOARD_RTAS_TLAS_INSTANCES);
   CHECK(desc.instance_array_of_pointers == true);

   /* 原地更新：Flags=0x23，源等于目标，两份几何与底层结构 0 相同。 */
   geom[0] = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0,
                            3, 0, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   geom[0].Flags = D3D12DDI_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
   geom[1] = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0,
                            3, 0, BOARD_RTAS_BLAS0_VERTEX1, 12, 0);
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x23, 2,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST,
      BOARD_RTAS_BLAS0_DEST, BOARD_RTAS_UPDATE_SCRATCH);
   args.Inputs.pGeometryDescs = geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_accept(accepted);
   CHECK(desc.flags == 0x03);
   CHECK(desc.update == true);
   CHECK(desc.geometry_count == 2);
   CHECK(geometries[0].vertex_address == BOARD_RTAS_BLAS0_VERTEX0);
   CHECK(geometries[1].vertex_address == BOARD_RTAS_BLAS0_VERTEX1);

   /* 三角形与 AABB 混用拒绝。 */
   geom[1] = make_aabbs(1, BOARD_RTAS_BLAS1_AABB, 24);
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 2,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0,
      BOARD_RTAS_BLAS0_SCRATCH);
   args.Inputs.pGeometryDescs = geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.Type", 1,
                "mixes triangle and AABB geometries in one bottom-level "
                "structure");

   /* 几何类型的第三个取值 OMM_TRIANGLES_0110（2）自 T89 起收下，但那一份必须带
    * pTriangles 与 pOmmLinkage：只写类型、两个指针为空时按 pTriangles 拒绝（收下
    * 与换算的完整一组见 case_omm_geometry）。表外值 3 仍按类型拒绝。 */
   geom[0] = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0,
                            3, 0, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   geom[0].Type = D3D12DDI_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES_0110;
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 1,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0,
      BOARD_RTAS_BLAS0_SCRATCH);
   args.Inputs.pGeometryDescs = geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.OMMTriangles.pTriangles", 0,
                "is NULL while the geometry type is OMM_TRIANGLES_0110");

   geom[0].Type = (D3D12DDI_RAYTRACING_GEOMETRY_TYPE)3;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.Type", 3,
                "is not a raytracing geometry type");

   /* 几何标志的未知位拒绝。 */
   geom[0] = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0,
                            3, 0, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   geom[0].Flags = (D3D12DDI_RAYTRACING_GEOMETRY_FLAGS)0x4;
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 1,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0,
      BOARD_RTAS_BLAS0_SCRATCH);
   args.Inputs.pGeometryDescs = geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.Flags", 4,
                "has bits outside the known geometry flags (0x3)");

   /* 变换地址不是 16 字节对齐拒绝。 */
   geom[0] = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0,
                            3, 0, BOARD_RTAS_BLAS0_VERTEX0, 12, 1);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.Transform3x4", 1,
                "is not 16-byte aligned");

   /* AABB 步长不是 8 的倍数拒绝。 */
   geom[0] = make_aabbs(1, BOARD_RTAS_BLAS1_AABB, 25);
   args.Inputs.pGeometryDescs = geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.AABBs.AABBs.StrideInBytes", 25,
                "is not a multiple of 8");

   /* 单个 AABB 的图元数超过 2^29 拒绝。 */
   geom[0] = make_aabbs(D3D12_RT_MAX_PRIMITIVES + 1ull, BOARD_RTAS_BLAS1_AABB,
                        24);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.AABBs.AABBCount",
                D3D12_RT_MAX_PRIMITIVES + 1ull,
                "exceeds 2^29 primitives in one bottom-level structure");

   /* 恰好 2^29 收下；两份各 2^28 + 1 的合计超过 2^29 拒绝。 */
   geom[0] = make_aabbs(D3D12_RT_MAX_PRIMITIVES, BOARD_RTAS_BLAS1_AABB, 24);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_accept(accepted);
   CHECK(geometries[0].primitive_count == D3D12_RT_MAX_PRIMITIVES);

   geom[0] = make_aabbs(0x10000001ull, BOARD_RTAS_BLAS1_AABB, 24);
   geom[1] = make_aabbs(0x10000001ull, BOARD_RTAS_BLAS1_AABB, 24);
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 2,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0,
      BOARD_RTAS_BLAS0_SCRATCH);
   args.Inputs.pGeometryDescs = geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "primitive count", 0x20000002ull,
                "exceeds 2^29 primitives in one bottom-level structure");

   /* 几何数组为空与指针数组的空项拒绝。 */
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 1,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0,
      BOARD_RTAS_BLAS0_SCRATCH);
   args.Inputs.pGeometryDescs = NULL;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "pGeometryDescs", 0,
                "is NULL while NumDescs is not 0");

   pointers[0] = NULL;
   args.Inputs.DescsLayout = D3D12DDI_ELEMENTS_LAYOUT_ARRAY_OF_POINTERS;
   args.Inputs.ppGeometryDescs = pointers;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "ppGeometryDescs", 0,
                "has a NULL entry (the geometry desc at this index is NULL)");

   /* 指针数组的一路：同一份几何经指针数组收下。 */
   geom[0] = make_aabbs(1, BOARD_RTAS_BLAS1_AABB, 24);
   pointers[0] = &geom[0];
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_accept(accepted);
   CHECK(geometries[0].aabb_address == BOARD_RTAS_BLAS1_AABB);
}

/* 三角形描述（OMM 三角形几何的 pTriangles 指的那一份）：字段与 make_triangles
 * 写的那一组相同。 */
static D3D12DDI_RAYTRACING_GEOMETRY_TRIANGLES_DESC_0054
make_triangles_desc(DXGI_FORMAT vertex_format, DXGI_FORMAT index_format,
                    UINT index_count, UINT vertex_count, uint64_t index_buffer,
                    uint64_t vertex_buffer, uint64_t stride, uint64_t transform)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom =
      make_triangles(vertex_format, index_format, index_count, vertex_count,
                     index_buffer, vertex_buffer, stride, transform);

   return geom.Triangles;
}

/* OMM 链接描述（OMM 三角形几何的 pOmmLinkage 指的那一份）：索引缓冲的地址与
 * 步长、索引格式、BaseLocation 与 OMM 数组的地址。 */
static D3D12DDI_RAYTRACING_GEOMETRY_OMM_LINKAGE_DESC_0110
make_omm_linkage(uint64_t index_address, uint64_t index_stride,
                 DXGI_FORMAT index_format, UINT base_location,
                 uint64_t omm_array)
{
   D3D12DDI_RAYTRACING_GEOMETRY_OMM_LINKAGE_DESC_0110 omm;

   memset(&omm, 0, sizeof(omm));
   omm.OpacityMicromapIndexBuffer.StartAddress = index_address;
   omm.OpacityMicromapIndexBuffer.StrideInBytes = index_stride;
   omm.OpacityMicromapIndexFormat = index_format;
   omm.OpacityMicromapBaseLocation = base_location;
   omm.OpacityMicromapArray = omm_array;
   return omm;
}

/* 一份 OMM 三角形几何：类型 2（OMM_TRIANGLES_0110），两个指针指向调用方给的两份
 * 描述（指针可以为空，用于拒绝用例）。 */
static D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054
make_omm_triangles(const D3D12DDI_RAYTRACING_GEOMETRY_TRIANGLES_DESC_0054 *tri,
                   const D3D12DDI_RAYTRACING_GEOMETRY_OMM_LINKAGE_DESC_0110 *omm,
                   unsigned flags)
{
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom;

   memset(&geom, 0, sizeof(geom));
   geom.Type = D3D12DDI_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES_0110;
   geom.Flags = (D3D12DDI_RAYTRACING_GEOMETRY_FLAGS)flags;
   geom.OMMTriangles.pTriangles = tri;
   geom.OMMTriangles.pOmmLinkage = omm;
   return geom;
}

/* OMM 三角形几何（D12-ADV-RT 的 T89）：中立结构仍是三角形，另填六个 omm_* 字段。
 * 收下与换算的四种索引格式（无索引、R8、R16、R32）、BaseLocation 原样、与普通
 * 三角形混用允许、与 AABB 混用拒绝，以及七种拒绝（两个指针为空、索引格式表外、
 * 无索引时索引地址与步长必须为 0、有索引时步长为宽度的整数倍、索引地址按宽度
 * 对齐、OMM 数组按 128 字节对齐）。 */
static void
case_omm_geometry(void)
{
   struct d3d12_rt_build_desc desc;
   struct d3d12_rt_geometry geometries[2];
   struct d3d12_rt_rules_error err;
   D3D12DDI_RAYTRACING_GEOMETRY_DESC_0054 geom[2];
   D3D12DDI_RAYTRACING_GEOMETRY_TRIANGLES_DESC_0054 tri;
   D3D12DDI_RAYTRACING_GEOMETRY_OMM_LINKAGE_DESC_0110 omm;
   D3D12DDIARG_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_0054 args;
   enum d3d12_rt_omm_index_type index_type;
   int accepted;

   memset(&err, 0, sizeof(err));
   tri = make_triangles_desc(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R16_UINT, 6,
                             8, BOARD_RTAS_BLAS0_VERTEX1,
                             BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 1,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0,
      BOARD_RTAS_BLAS0_SCRATCH);

   /* 索引格式的换算函数与宽度：四种取值，表外回 0。 */
   CHECK(d3d12_rt_omm_index_format(DXGI_FORMAT_UNKNOWN, &index_type) == 1);
   CHECK(index_type == D3D12_RT_OMM_INDEX_NONE);
   CHECK(d3d12_rt_omm_index_format(DXGI_FORMAT_R8_UINT, &index_type) == 1);
   CHECK(index_type == D3D12_RT_OMM_INDEX_U8);
   CHECK(d3d12_rt_omm_index_format(DXGI_FORMAT_R16_UINT, &index_type) == 1);
   CHECK(index_type == D3D12_RT_OMM_INDEX_U16);
   CHECK(d3d12_rt_omm_index_format(DXGI_FORMAT_R32_UINT, &index_type) == 1);
   CHECK(index_type == D3D12_RT_OMM_INDEX_U32);
   CHECK(d3d12_rt_omm_index_format(DXGI_FORMAT_R8G8_UNORM, &index_type) == 0);
   CHECK(d3d12_rt_omm_index_width(D3D12_RT_OMM_INDEX_NONE) == 0);
   CHECK(d3d12_rt_omm_index_width(D3D12_RT_OMM_INDEX_U8) == 1);
   CHECK(d3d12_rt_omm_index_width(D3D12_RT_OMM_INDEX_U16) == 2);
   CHECK(d3d12_rt_omm_index_width(D3D12_RT_OMM_INDEX_U32) == 4);

   /* 无索引缓冲（UNKNOWN）：地址与步长都是 0，BaseLocation 原样，三角形序号就是
    * OMM 数组的项号。三角形一侧的字段与普通三角形同一套算式。 */
   omm = make_omm_linkage(0, 0, DXGI_FORMAT_UNKNOWN, 5, BOARD_RTAS_BLAS0_OMM);
   geom[0] =
      make_omm_triangles(&tri, &omm, D3D12DDI_RAYTRACING_GEOMETRY_FLAG_OPAQUE);
   args.Inputs.pGeometryDescs = geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_accept(accepted);
   CHECK(geometries[0].type == D3D12_RT_GEOMETRY_TRIANGLES);
   CHECK(geometries[0].flags == D3D12_RT_GEOMETRY_FLAG_OPAQUE);
   CHECK(geometries[0].vertex_format == D3D12_RT_VERTEX_FORMAT_R32G32B32_FLOAT);
   CHECK(geometries[0].vertex_stride == 12);
   CHECK(geometries[0].vertex_count == 8);
   CHECK(geometries[0].vertex_address == BOARD_RTAS_BLAS0_VERTEX0);
   CHECK(geometries[0].index_type == D3D12_RT_INDEX_TYPE_UINT16);
   CHECK(geometries[0].index_address == BOARD_RTAS_BLAS0_VERTEX1);
   CHECK(geometries[0].transform_address == 0);
   CHECK(geometries[0].primitive_count == 2);
   CHECK(geometries[0].max_vertex == 7);
   CHECK(geometries[0].omm_linked == true);
   CHECK(geometries[0].omm_array_address == BOARD_RTAS_BLAS0_OMM);
   CHECK(geometries[0].omm_index_address == 0);
   CHECK(geometries[0].omm_index_stride == 0);
   CHECK(geometries[0].omm_index_type == D3D12_RT_OMM_INDEX_NONE);
   CHECK(geometries[0].omm_base_location == 5);

   /* 三种索引格式各收下一次：R8（步长 1）、R16（步长 4）、R32（步长 4），
    * BaseLocation 换一个值再核一遍原样。 */
   omm = make_omm_linkage(BOARD_RTAS_BLAS0_OMM_INDEX, 1, DXGI_FORMAT_R8_UINT, 0,
                          BOARD_RTAS_BLAS0_OMM);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_accept(accepted);
   CHECK(geometries[0].omm_index_type == D3D12_RT_OMM_INDEX_U8);
   CHECK(geometries[0].omm_index_stride == 1);
   CHECK(geometries[0].omm_index_address == BOARD_RTAS_BLAS0_OMM_INDEX);

   omm = make_omm_linkage(BOARD_RTAS_BLAS0_OMM_INDEX, 4, DXGI_FORMAT_R16_UINT, 0,
                          BOARD_RTAS_BLAS0_OMM);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_accept(accepted);
   CHECK(geometries[0].omm_index_type == D3D12_RT_OMM_INDEX_U16);
   CHECK(geometries[0].omm_index_stride == 4);

   omm = make_omm_linkage(BOARD_RTAS_BLAS0_OMM_INDEX, 4, DXGI_FORMAT_R32_UINT, 9,
                          BOARD_RTAS_BLAS0_OMM);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_accept(accepted);
   CHECK(geometries[0].omm_index_type == D3D12_RT_OMM_INDEX_U32);
   CHECK(geometries[0].omm_base_location == 9);

   /* 步长 0 收下：DXR 只要求步长是索引格式字节数的整数倍
    * （[参考: ext-src/DirectX-Specs/d3d/Raytracing.md:4472]），步长 0 表示所有三角形
    * 读同一项，规范允许，这里不再当"小于索引宽度"拒绝。地址仍要按宽度对齐。 */
   omm = make_omm_linkage(BOARD_RTAS_BLAS0_OMM_INDEX, 0, DXGI_FORMAT_R16_UINT, 0,
                          BOARD_RTAS_BLAS0_OMM);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_accept(accepted);
   CHECK(geometries[0].omm_index_type == D3D12_RT_OMM_INDEX_U16);
   CHECK(geometries[0].omm_index_stride == 0);
   CHECK(geometries[0].omm_index_address == BOARD_RTAS_BLAS0_OMM_INDEX);

   /* 与普通三角形混用允许（同一份底层结构里三角形与 OMM 三角形并存）：普通三角形
    * 的六个 omm_* 字段全为 0。 */
   geom[0] = make_triangles(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0, 3,
                            0, BOARD_RTAS_BLAS0_VERTEX0, 12, 0);
   omm = make_omm_linkage(0, 0, DXGI_FORMAT_UNKNOWN, 0, BOARD_RTAS_BLAS0_OMM);
   geom[1] = make_omm_triangles(&tri, &omm, 0);
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 2,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0,
      BOARD_RTAS_BLAS0_SCRATCH);
   args.Inputs.pGeometryDescs = geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_accept(accepted);
   CHECK(desc.geometry_count == 2);
   CHECK(geometries[0].type == D3D12_RT_GEOMETRY_TRIANGLES);
   CHECK(geometries[0].omm_linked == false);
   CHECK(geometries[0].omm_array_address == 0);
   CHECK(geometries[0].omm_index_address == 0);
   CHECK(geometries[0].omm_index_stride == 0);
   CHECK(geometries[0].omm_index_type == D3D12_RT_OMM_INDEX_NONE);
   CHECK(geometries[0].omm_base_location == 0);
   CHECK(geometries[1].omm_linked == true);

   /* 与 AABB 混用拒绝：OMM 三角形在前、AABB 在后，写出后一份的类型 1。 */
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   geom[1] = make_aabbs(1, BOARD_RTAS_BLAS1_AABB, 24);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.Type", 1,
                "mixes triangle and AABB geometries in one bottom-level "
                "structure");

   /* 两个指针为空：各按自己的字段拒绝。 */
   args = make_build(
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL, 0x3, 1,
      D3D12DDI_ELEMENTS_LAYOUT_ARRAY, BOARD_RTAS_BLAS0_DEST, 0,
      BOARD_RTAS_BLAS0_SCRATCH);
   geom[0] = make_omm_triangles(NULL, &omm, 0);
   args.Inputs.pGeometryDescs = geom;
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.OMMTriangles.pTriangles", 0,
                "is NULL while the geometry type is OMM_TRIANGLES_0110");

   geom[0] = make_omm_triangles(&tri, NULL, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.OMMTriangles.pOmmLinkage", 0,
                "is NULL while the geometry type is OMM_TRIANGLES_0110 (an "
                "OMM triangle geometry always carries its linkage)");

   /* 索引格式表外（R8G8_UNORM）：拒绝。 */
   omm = make_omm_linkage(BOARD_RTAS_BLAS0_OMM_INDEX, 2, DXGI_FORMAT_R8G8_UNORM,
                          0, BOARD_RTAS_BLAS0_OMM);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err,
                "Geometry.OmmLinkage.OpacityMicromapIndexFormat",
                (unsigned long long)DXGI_FORMAT_R8G8_UNORM,
                "is not an opacity micromap index format (UNKNOWN, R8_UINT, "
                "R16_UINT or R32_UINT)");

   /* 无索引缓冲时索引地址与步长都必须是 0：各一遍。 */
   omm = make_omm_linkage(BOARD_RTAS_BLAS0_OMM_INDEX, 0, DXGI_FORMAT_UNKNOWN, 0,
                          BOARD_RTAS_BLAS0_OMM);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(
      accepted, &err,
      "Geometry.OmmLinkage.OpacityMicromapIndexBuffer.StartAddress",
      BOARD_RTAS_BLAS0_OMM_INDEX,
      "is not 0 while the opacity micromap index format is UNKNOWN (the "
      "triangle index is the micromap index)");

   omm = make_omm_linkage(0, 2, DXGI_FORMAT_UNKNOWN, 0, BOARD_RTAS_BLAS0_OMM);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(
      accepted, &err,
      "Geometry.OmmLinkage.OpacityMicromapIndexBuffer.StrideInBytes", 2,
      "is not 0 while the opacity micromap index format is UNKNOWN (the "
      "triangle index is the micromap index)");

   /* 索引格式不是 UNKNOWN 而索引地址是 0：拒绝（内部会按 U16/U32 从地址 0 读
    * 下标，见 pan_bvh.h 的 pan_bvh_omm_index）。R16 一遍，原因行按格式点名。 */
   omm = make_omm_linkage(0, 2, DXGI_FORMAT_R16_UINT, 0, BOARD_RTAS_BLAS0_OMM);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(
      accepted, &err,
      "Geometry.OmmLinkage.OpacityMicromapIndexBuffer.StartAddress", 0,
      "is 0 while the opacity micromap index format is R16_UINT (the 16-bit "
      "index would be read at address 0)");

   /* 有索引缓冲时步长必须是索引宽度的整数倍（不再要求不小于一个索引的宽度：
    * 步长 0 表示读同一项，上面已收下）：R16 步长 1 与 R32 步长 6 各拒绝一遍。 */
   omm = make_omm_linkage(BOARD_RTAS_BLAS0_OMM_INDEX, 1, DXGI_FORMAT_R16_UINT, 0,
                          BOARD_RTAS_BLAS0_OMM);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(
      accepted, &err,
      "Geometry.OmmLinkage.OpacityMicromapIndexBuffer.StrideInBytes", 1,
      "is not a multiple of the opacity micromap index format size (1, 2 or 4 "
      "bytes)");

   omm = make_omm_linkage(BOARD_RTAS_BLAS0_OMM_INDEX, 6, DXGI_FORMAT_R32_UINT, 0,
                          BOARD_RTAS_BLAS0_OMM);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(
      accepted, &err,
      "Geometry.OmmLinkage.OpacityMicromapIndexBuffer.StrideInBytes", 6,
      "is not a multiple of the opacity micromap index format size (1, 2 or 4 "
      "bytes)");

   /* 索引地址按索引宽度对齐：R32 的地址 +2 拒绝。 */
   omm = make_omm_linkage(BOARD_RTAS_BLAS0_OMM_INDEX + 2, 4, DXGI_FORMAT_R32_UINT,
                          0, BOARD_RTAS_BLAS0_OMM);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(
      accepted, &err,
      "Geometry.OmmLinkage.OpacityMicromapIndexBuffer.StartAddress",
      BOARD_RTAS_BLAS0_OMM_INDEX + 2,
      "is not aligned to the opacity micromap index width (1, 2 or 4 bytes)");

   /* OMM 数组的地址按 128 字节对齐：+0x40 拒绝。 */
   omm = make_omm_linkage(0, 0, DXGI_FORMAT_UNKNOWN, 0,
                          BOARD_RTAS_BLAS0_OMM + 0x40);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.OmmLinkage.OpacityMicromapArray",
                BOARD_RTAS_BLAS0_OMM + 0x40,
                "is not 128-byte aligned (D3D12_RAYTRACING_OPACITY_MICROMAP_"
                "ARRAY_BYTE_ALIGNMENT)");

   /* 三角形一侧的核对同样走 pTriangles：变换地址与顶点格式各拒绝一遍。 */
   tri = make_triangles_desc(DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_UNKNOWN, 0, 3,
                             0, BOARD_RTAS_BLAS0_VERTEX0, 12, 8);
   omm = make_omm_linkage(0, 0, DXGI_FORMAT_UNKNOWN, 0, BOARD_RTAS_BLAS0_OMM);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.Transform3x4", 8,
                "is not 16-byte aligned");

   tri = make_triangles_desc(DXGI_FORMAT_R32G32B32A32_FLOAT, DXGI_FORMAT_UNKNOWN, 0,
                             3, 0, BOARD_RTAS_BLAS0_VERTEX0, 16, 0);
   geom[0] = make_omm_triangles(&tri, &omm, 0);
   accepted = d3d12_rt_build_desc_convert(&args, &desc, geometries, &err);
   check_reject(accepted, &err, "Geometry.VertexFormat",
                (unsigned long long)DXGI_FORMAT_R32G32B32A32_FLOAT,
                "is not a raytracing vertex format");
}

static void
case_postbuild_and_copy(void)
{
   static const struct {
      D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_TYPE type;
      uint64_t offset;
      uint64_t size;
   } infos[] = {
      {D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE,
       0x0, 8},
      {D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_TOOLS_VISUALIZATION,
       0x10, 8},
      {D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_SERIALIZATION,
       0x18, 16},
      {D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_CURRENT_SIZE,
       0x8, 8},
   };
   D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC_0054 descs[4];
   enum d3d12_rt_copy_mode mode;
   struct d3d12_rt_rules_error err;
   unsigned i;

   memset(&err, 0, sizeof(err));

   /* 开发板实测的四种类型与目标地址：同一结构的四种目标是 +0x0、+0x10、
    * +0x18 与 +0x8。第二组从 +0x30 起。 */
   for (i = 0; i < sizeof(infos) / sizeof(infos[0]); i++) {
      descs[i].DestBuffer = BOARD_RTAS_POSTBUILD_BASE + infos[i].offset;
      descs[i].InfoType = infos[i].type;
      CHECK(descs[i].DestBuffer ==
            BOARD_RTAS_POSTBUILD_BASE + infos[i].offset);
      CHECK(d3d12_rt_postbuild_info_size((unsigned)infos[i].type) ==
            infos[i].size);
   }
   CHECK(descs[0].DestBuffer == 0x1fff40000ull);
   CHECK(descs[1].DestBuffer == 0x1fff40010ull);
   CHECK(descs[2].DestBuffer == 0x1fff40018ull);
   CHECK(descs[3].DestBuffer == 0x1fff40008ull);
   CHECK(d3d12_rt_postbuild_info_size(4) == 0);
   CHECK(d3d12_rt_postbuild_info_size(0xffffffffu) == 0);

   /* 拷贝模式：五种换算（工具可视化换成中立编号 4），表外值拒绝。 */
   CHECK(d3d12_rt_copy_mode(
            D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_CLONE, &mode,
            &err) == 1);
   CHECK(mode == D3D12_RT_COPY_MODE_CLONE);
   CHECK(d3d12_rt_copy_mode(
            D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT, &mode,
            &err) == 1);
   CHECK(mode == D3D12_RT_COPY_MODE_COMPACT);
   CHECK(d3d12_rt_copy_mode(
            D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_SERIALIZE,
            &mode, &err) == 1);
   CHECK(mode == D3D12_RT_COPY_MODE_SERIALIZE);
   CHECK(d3d12_rt_copy_mode(
            D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_DESERIALIZE,
            &mode, &err) == 1);
   CHECK(mode == D3D12_RT_COPY_MODE_DESERIALIZE);
   CHECK(d3d12_rt_copy_mode(
            D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_VISUALIZATION_DECODE_FOR_TOOLS,
            &mode, &err) == 1);
   CHECK(mode == D3D12_RT_COPY_MODE_VISUALIZE);
   CHECK(d3d12_rt_copy_mode(5, &mode, &err) == 0);
   check_reject(0, &err, "Mode", 5, "is not a raytracing copy mode");
}

static void
case_serialization(void)
{
   unsigned char driver_identifier[D3D12_RT_DRIVER_IDENTIFIER_SIZE];
   D3D12DDI_SERIALIZED_DATA_DRIVER_MATCHING_IDENTIFIER_0054 identifier;
   unsigned i;

   memset(driver_identifier, 0, sizeof(driver_identifier));
   for (i = 0; i < sizeof(driver_identifier); i++)
      driver_identifier[i] = (unsigned char)(0x5a + i);

   /* 类型不是光线追踪加速结构：UNSUPPORTED_TYPE。 */
   memset(&identifier, 0, sizeof(identifier));
   CHECK(d3d12_rt_check_driver_matching_identifier(
            (D3D12DDI_SERIALIZED_DATA_TYPE)1, &identifier,
            driver_identifier) ==
         D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNSUPPORTED_TYPE);

   /* 标识为空：UNRECOGNIZED。 */
   CHECK(d3d12_rt_check_driver_matching_identifier(
            D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE, NULL,
            driver_identifier) ==
         D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED);

   /* GUID 不同：UNRECOGNIZED。 */
   memset(&identifier, 0, sizeof(identifier));
   CHECK(d3d12_rt_check_driver_matching_identifier(
            D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE,
            &identifier, driver_identifier) ==
         D3D12DDI_DRIVER_MATCHING_IDENTIFIER_UNRECOGNIZED);

   /* GUID 相同、版本数据不同：INCOMPATIBLE_VERSION。 */
   memcpy(&identifier.DriverOpaqueGUID, driver_identifier, sizeof(GUID));
   CHECK(d3d12_rt_check_driver_matching_identifier(
            D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE,
            &identifier, driver_identifier) ==
         D3D12DDI_DRIVER_MATCHING_IDENTIFIER_INCOMPATIBLE_VERSION);

   /* 都相同：COMPATIBLE_WITH_DEVICE。 */
   memcpy(identifier.DriverOpaqueVersioningData, driver_identifier + sizeof(GUID),
          16);
   CHECK(d3d12_rt_check_driver_matching_identifier(
            D3D12DDI_SERIALIZED_DATA_RAYTRACING_ACCELERATION_STRUCTURE,
            &identifier, driver_identifier) ==
         D3D12DDI_DRIVER_MATCHING_IDENTIFIER_COMPATIBLE_WITH_DEVICE);
}

static void
case_alignment(void)
{
   CHECK(d3d12_rt_acceleration_structure_address_aligned(0) == 1);
   CHECK(d3d12_rt_acceleration_structure_address_aligned(256) == 1);
   CHECK(d3d12_rt_acceleration_structure_address_aligned(BOARD_RTAS_BLAS0_DEST) ==
         1);
   CHECK(d3d12_rt_acceleration_structure_address_aligned(BOARD_RTAS_BLAS0_DEST +
                                                         8) == 0);
   CHECK(d3d12_rt_instance_descs_address_aligned(BOARD_RTAS_TLAS_INSTANCES) == 1);
   CHECK(d3d12_rt_instance_descs_address_aligned(BOARD_RTAS_TLAS_INSTANCES + 8) ==
         0);
   CHECK(d3d12_rt_aabb_address_aligned(BOARD_RTAS_BLAS1_AABB) == 1);
   CHECK(d3d12_rt_aabb_address_aligned(BOARD_RTAS_BLAS1_AABB + 4) == 0);
   CHECK(d3d12_rt_address_aligned(0x1fff40018ull,
                                  D3D12_RT_AABB_ALIGNMENT) == 1);
}

int
main(void)
{
   case_constants();
   case_build_flags();
   case_vertex_formats();
   case_index_formats();
   case_primitive_counts();
   case_scenes();
   case_omm_geometry();
   case_postbuild_and_copy();
   case_serialization();
   case_alignment();

   printf("d3d12_rt_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
