/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-ADV-RT
 *
 * 后端表"光线追踪"一节的 PanVK 一侧（声明、调用规则与中立结构在 panvk_d3d12.h，
 * 后端表的一节在 d3d12_rt_backend.h）。D3D12 前端把 DDI 的输入核对并换成中立结构
 * （d3d12/d3d12_rt_rules.h），把目标、源与草稿的 GPU 地址经地址查找表
 * （d3d12/d3d12_va_map.h）换成"堆的 VkBuffer + 偏移"交下来；本文件把它们换成
 * Vulkan 的结构，调公共运行时与 PanVK 的构建、拷贝入口。
 *
 * 与 vkd3d-proton 的做法不同处：vkd3d-proton 只有公开的 Vulkan API，必须建真的
 * VkAccelerationStructureKHR 并按地址缓存视图
 * （ext-src/vkd3d-proton/libs/vkd3d/va_map.c:299-360）；本驱动静态链接 PanVK，
 * 加速结构对象按地址临时搭出（struct vk_acceleration_structure 的
 * buffer、offset、size = 缓冲余下字节；vk_object_base_init 与
 * vk_object_base_finish 成对），只在这一次录制里使用，没有视图的寿命问题。前提
 * 是公共构建代码与 PanVK 在录制期间只读对象的 buffer 与 offset、不保存对象指针：
 * vk_cmd_build_acceleration_structures 的 bvh_states 在函数内分配与释放
 * （mesa:src/vulkan/runtime/vk_acceleration_structure.c:1163 与 1469），PanVK 的
 * 构建回调（encode、header、update）与三个拷贝入口都在回调内经 VK_FROM_HANDLE
 * 解引用，跨调用不留指针。
 *
 * 构建：本次调用收下的每一份的目标与源各搭一个对象（与构建数组在同一次分配
 * 里），按几何数组换出 VkAccelerationStructureBuildGeometryInfoKHR 与范围信息，
 * 全部换好之后一次调 panvk_CmdBuildAccelerationStructuresKHR（panvk_vX_acceleration_structure.c，
 * 它保存并恢复命令缓冲的计算状态；一份时与逐份调用等价，攒批时多份共用这一次
 * 调用）。大小查询同理调
 * vk_get_as_build_sizes（mesa:src/vulkan/runtime/vk_acceleration_structure.c:
 * 1473-1490，布局的算式见 panvk_acceleration_structure.h）。
 *
 * 拷贝：同样搭源与目标（或只用一侧），经分发表调 panvk_CmdCopyAcceleration-
 * StructureKHR、CmdCopyAccelerationStructureToMemoryKHR 与
 * CmdCopyMemoryToAccelerationStructureKHR（panvk_vX_acceleration_structure.c，
 * 照 Turnip 的 mesa:src/freedreno/vulkan/tu_acceleration_structure.cc:484-630）。
 * 序列化与反序列化的目标或源是内存地址，按模式取 args 的地址字段。
 *
 * 不透明度微图数组（D12-ADV-RT 的 T88）：D3D12 的 OMM 数组没有 VkMicromapEXT
 * 对象，构建按地址交给 PanVK（panvk_micromap.h 的 panvk_omm_record_build，与
 * Vulkan 一侧共用）。预建大小按直方图用同一组纯函数算。拷贝与构建后信息不分
 * 对象：D3D12 的入口只给地址，源是加速结构还是 OMM 数组在录制时看不出来，两者
 * 都由 bvh/copy.comp 的一份着色器按头部第一个双字（OMM 魔数 0x314d4d4f）区分，
 * 派发取固定组数；OMM 数组的序列化写 56 字节的 HEADER1（块数 0），反序列化按头
 * 之后的魔数找本体。工具可视化同样由 bvh/decode.comp 按魔数分两条路（OMM 的输出
 * 是头、数组描述、26 项直方图、逐项描述与数据区）。
 *
 * OMM 链接（T89）：带 OMM 链接的三角形几何换出 Vulkan 的
 * VkAccelerationStructureTrianglesOpacityMicromapEXT，并在它的 pNext 上挂本驱动私有
 * 的 panvk_omm_link_address（OMM 数组地址 + 索引格式）：D3D12 按地址交 OMM 数组、
 * 不建 VkMicromapEXT 对象，micromap 因此是 VK_NULL_HANDLE，两个真相走私有结构
 * （设计第 8 条）。两份结构的存储与几何数组在同一次块分配里，随这一次录制的数组
 * 一起失效。Vulkan 的 indexType 照实换算（R8_UINT 写 VK_INDEX_TYPE_UINT8_EXT，即使
 * EXT 版的 VU 不许 UINT8：内部路径以私有结构的 index_format 为准）；几何换出之前
 * 按 panvk_d3d12_rt_omm_geometry_ok 核对格式、地址与步长，不合格写一行原因并拒绝
 * 整个调用。
 *
 * 构建后信息：四种信息都在对象头部——加速结构的压缩后大小 compacted_size
 * （偏移 32）、序列化大小 serialization_size（偏移 40）、当前大小
 * d3d12_current_size（偏移 100）、工具可视化的解码大小 tools_decoded_size
 * （偏移 104）；序列化的第二项在顶层结构是底层指针个数（instance_count，偏移 88），
 * 在引用 OMM 数组的底层结构是块数 1（序列化头 +48 的同一个数，其余底层结构是 0）。
 * OMM 数组的压缩后大小与当前大小是同一个字段（偏移 40），序列化大小是 56 字节头加
 * 本体，工具可视化的解码大小按头部算。与 vkd3d-proton 不同（它经查询池与
 * vkCmdCopyQueryPoolResults），本驱动不为构建后信息分配查询，也不再用
 * vkCmdCopyBuffer2：源可能是 OMM 数组、字段位置不同，改由 copy.comp 的构建后
 * 信息模式（推常量 mode 4～7）按头部魔数读字段、按 32 位字写目的地。
 *
 * 工具可视化的解码（拷贝模式 VISUALIZATION_DECODE_FOR_TOOLS）经同一个拷贝入口的
 * 模式 4 录：源是加速结构，目的是应用缓冲里的一段，后端用 bvh/decode.comp 的两次
 * 计算派发解码（见 panvk_vX_acceleration_structure.c 的 accel_struct_decode）。
 *
 * 驱动匹配标识：32 字节是序列化头的前 32 字节——前 16 字节是本物理设备的
 * driverUUID，后 16 字节是本 BVH 格式的兼容 UUID（bvh/pan_bvh.h 的
 * pan_bvh_compat_uuid，生成方法见 panvk_vX_acceleration_structure.c 的文件头，
 * GetDeviceAccelerationStructureCompatibilityKHR 用同一取值）。
 *
 * 本文件只被 D3D12 驱动调用，编进 d3d12/meson.build 的 d3d12_panvk_dev，不进
 * libpanvk（Vulkan 驱动那一档的编译单元一个也不多）；内部接口单测经
 * d3d12_panvk_dev_link 链接它。不加架构条件：经分发表调用，不读按架构展开的成员，
 * 因此编进不定义 PAN_ARCH 的那一份。
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "util/log.h"
#include "util/macros.h"
#include "util/u_atomic.h"

#include "vk_alloc.h"
#include "vk_acceleration_structure.h"
#include "vk_buffer.h"
#include "vk_meta.h"
#include "vk_physical_device.h"

#include "radix_sort/common/vk/barrier.h"

#include "panvk_d3d12.h"
#include "panvk_d3d12_rt_postbuild.h"
#include "panvk_micromap.h"

#include "panvk_device.h"

#include "model/pan_model.h"

#include "bvh/pan_bvh.h"
#include "bvh/pan_build_interface.h"
#include "bvh/pan_omm.h"

#ifdef PAN_WDDM

/* 每项是一个只写第一次的原因，之后只计数：录制中的命令列表可能从多个线程调到
 * 这里，计数走原子加（写法照 panvk_d3d12_cmd.c）。 */
enum panvk_d3d12_rt_log_reason {
   PANVK_D3D12_RT_LOG_NO_EXT = 0,
   PANVK_D3D12_RT_LOG_SIZES_PARAMS,
   PANVK_D3D12_RT_LOG_SIZES_TYPE,
   PANVK_D3D12_RT_LOG_SIZES_ALLOC,
   PANVK_D3D12_RT_LOG_BUILD_PARAMS,
   PANVK_D3D12_RT_LOG_BUILD_TYPE,
   PANVK_D3D12_RT_LOG_BUILD_SRC,
   PANVK_D3D12_RT_LOG_BUILD_FLAGS,
   PANVK_D3D12_RT_LOG_BUILD_FAIL,
   PANVK_D3D12_RT_LOG_OMM_GEOMETRY,
   PANVK_D3D12_RT_LOG_COPY_PARAMS,
   PANVK_D3D12_RT_LOG_COPY_MODE,
   PANVK_D3D12_RT_LOG_COPY_SIDE,
   PANVK_D3D12_RT_LOG_COPY_FAIL,
   PANVK_D3D12_RT_LOG_POSTBUILD_PARAMS,
   PANVK_D3D12_RT_LOG_POSTBUILD_TYPE,
   PANVK_D3D12_RT_LOG_POSTBUILD_RANGE,
   PANVK_D3D12_RT_LOG_ID_PARAMS,
   PANVK_D3D12_RT_LOG_COUNT,
};

static uint32_t panvk_d3d12_rt_log_counts[PANVK_D3D12_RT_LOG_COUNT];

static uint32_t
panvk_d3d12_rt_log_once(enum panvk_d3d12_rt_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_rt_log_counts[reason]) == 1;
}

/* 中立编号与 Vulkan 枚举的同值核对（取值表见 expect.txt 的 flags、vertex formats
 * 与 index formats 几节；D3D12 前端一侧的同值核对在后端表的转接里）。文件作用域
 * 的断言用 static_assert（STATIC_ASSERT 是语句，不能用在文件作用域）。 */
static_assert(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR == 0,
              "top level is 0");
static_assert(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR == 1,
              "bottom level is 1");
static_assert(VK_GEOMETRY_TYPE_TRIANGLES_KHR == 0, "triangles is 0");
static_assert(VK_GEOMETRY_TYPE_AABBS_KHR == 1, "aabbs is 1");
static_assert(VK_INDEX_TYPE_NONE_KHR == 1000165000, "index none is 1000165000");
static_assert(VK_INDEX_TYPE_UINT16 == 0, "index uint16 is 0");
static_assert(VK_INDEX_TYPE_UINT32 == 1, "index uint32 is 1");
static_assert(VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR == 0x1,
              "allow update is 0x1");
static_assert(VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR == 0x2,
              "allow compaction is 0x2");
static_assert(VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR == 0x4,
              "prefer fast trace is 0x4");
static_assert(VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR == 0x8,
              "prefer fast build is 0x8");
static_assert(VK_BUILD_ACCELERATION_STRUCTURE_LOW_MEMORY_BIT_KHR == 0x10,
              "low memory is 0x10");
static_assert(VK_GEOMETRY_OPAQUE_BIT_KHR == 0x1, "geometry opaque is 0x1");
static_assert(VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR == 0x2,
              "geometry no duplicate any-hit is 0x2");
static_assert(VK_COPY_ACCELERATION_STRUCTURE_MODE_CLONE_KHR == 0,
              "copy clone is 0");
static_assert(VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR == 1,
              "copy compact is 1");
static_assert(VK_COPY_ACCELERATION_STRUCTURE_MODE_SERIALIZE_KHR == 2,
              "copy serialize is 2");
static_assert(VK_COPY_ACCELERATION_STRUCTURE_MODE_DESERIALIZE_KHR == 3,
              "copy deserialize is 3");
static_assert(VK_UUID_SIZE == 16, "uuid size is 16");

/* 构建后信息的拷贝计划（panvk_d3d12_rt_postbuild.h）按四个头部字段的偏移取数，
 * 这里核对它们与头部结构的字段偏移相同。 */
static_assert(offsetof(struct pan_accel_struct_header, compacted_size) ==
                 PANVK_D3D12_RT_HEADER_COMPACTED_SIZE_OFFSET,
              "the compacted_size offset of the postbuild plan is stale");
static_assert(offsetof(struct pan_accel_struct_header, serialization_size) ==
                 PANVK_D3D12_RT_HEADER_SERIALIZATION_SIZE_OFFSET,
              "the serialization_size offset of the postbuild plan is stale");
static_assert(offsetof(struct pan_accel_struct_header, d3d12_current_size) ==
                 PANVK_D3D12_RT_HEADER_CURRENT_SIZE_OFFSET,
              "the d3d12_current_size offset of the postbuild plan is stale");
static_assert(offsetof(struct pan_accel_struct_header, instance_count) ==
                 PANVK_D3D12_RT_HEADER_INSTANCE_COUNT_OFFSET,
              "the instance_count offset of the postbuild plan is stale");
static_assert(offsetof(struct pan_accel_struct_header, tools_decoded_size) ==
                 PANVK_D3D12_RT_HEADER_TOOLS_DECODED_SIZE_OFFSET,
              "the tools_decoded_size offset of the postbuild plan is stale");

/* 内部逻辑设备是否启用了 VK_KHR_acceleration_structure：五个入口都经设备分发
 * 表调 PanVK 的对应入口，扩展没有启用时分发表的成员是空（panvk_d3d12.h 的
 * 光线追踪一节写明）。物理设备没有报告四个扩展（开关 RK_VK_RT 关、或架构低于
 * 10）时建设备的入口不启用它们。 */
static bool
panvk_d3d12_rt_ext_enabled(struct panvk_device *device,
                           enum panvk_d3d12_rt_log_reason reason)
{
   if (device->vk.enabled_extensions.KHR_acceleration_structure)
      return true;

   if (panvk_d3d12_rt_log_once(reason))
      mesa_loge("panvk_d3d12: the raytracing entry is not available: the "
                "internal logical device %p does not have "
                "VK_KHR_acceleration_structure enabled (the physical device "
                "does not report it, or the test switch RK_VK_RT is off)",
                (void *)device);
   return false;
}

/* 一个加速结构在堆缓冲里的位置是否可用：buffer 非空、偏移落在缓冲之内。 */
static bool
panvk_d3d12_rt_as_location_ok(const struct panvk_d3d12_rt_as_location *loc)
{
   return loc->buffer != VK_NULL_HANDLE &&
          loc->offset < loc->size;
}

/* 栈上搭一个加速结构对象：vk_object_base_init 与 vk_object_base_finish 成对，
 * size 是缓冲余下的字节（panvk_d3d12.h 的调用规则）。 */
static VkAccelerationStructureKHR
panvk_d3d12_rt_stack_as(struct panvk_device *device,
                        const struct panvk_d3d12_rt_as_location *loc,
                        struct vk_acceleration_structure *as)
{
   VK_FROM_HANDLE(vk_buffer, buffer, loc->buffer);

   memset(as, 0, sizeof(*as));
   vk_object_base_init(&device->vk, &as->base,
                       VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR);
   as->buffer = buffer;
   as->offset = loc->offset;
   as->size = loc->size - loc->offset;

   return vk_acceleration_structure_to_handle(as);
}

static void
panvk_d3d12_rt_stack_as_finish(struct vk_acceleration_structure *as)
{
   vk_object_base_finish(&as->base);
}

/* 由位置算缓冲里的地址（草稿与目的地的地址都从堆的 VkBuffer 加偏移得出）。 */
static VkDeviceAddress
panvk_d3d12_rt_location_address(const struct panvk_d3d12_rt_as_location *loc)
{
   VK_FROM_HANDLE(vk_buffer, buffer, loc->buffer);

   return vk_buffer_address(buffer, loc->offset);
}

/* 中立组数与 OMM 格式的组数同值（前端不引 bvh/pan_omm.h，两侧各写一份，这里
 * 核对）。 */
static_assert(PANVK_D3D12_RT_OMM_GROUP_COUNT == PAN_OMM_GROUP_COUNT,
              "the opacity micromap group count differs from bvh/pan_omm.h");

/* OMM 链接的索引类型同值：中立编号换成私有 pNext 里的 index_format
 * （panvk_micromap.h 的 panvk_omm_link_address）之后直接进 bvh/pan_bvh.h 的
 * PAN_OMM_INDEX_*，两侧各写一份，这里核对。 */
static_assert(PANVK_D3D12_RT_OMM_INDEX_NONE == PAN_OMM_INDEX_NONE,
              "the opacity micromap index none differs from bvh/pan_bvh.h");
static_assert(PANVK_D3D12_RT_OMM_INDEX_U8 == PAN_OMM_INDEX_U8,
              "the opacity micromap index u8 differs from bvh/pan_bvh.h");
static_assert(PANVK_D3D12_RT_OMM_INDEX_U16 == PAN_OMM_INDEX_U16,
              "the opacity micromap index u16 differs from bvh/pan_bvh.h");
static_assert(PANVK_D3D12_RT_OMM_INDEX_U32 == PAN_OMM_INDEX_U32,
              "the opacity micromap index u32 differs from bvh/pan_bvh.h");

/* 拷贝与构建后信息用 copy.comp 一份着色器：前四种模式是克隆、压缩、序列化与反序列
 * 化，4 起是构建后信息（4 + InfoType）。取值与 bvh/pan_build_interface.h 的
 * PAN_COPY_MODE_* 及 bvh/copy.comp 的同名常量一致。 */
#define PANVK_D3D12_RT_COPY_MODE_COPY        0u
#define PANVK_D3D12_RT_COPY_MODE_SERIALIZE   1u
#define PANVK_D3D12_RT_COPY_MODE_DESERIALIZE 2u
#define PANVK_D3D12_RT_COPY_MODE_COMPACT     3u
#define PANVK_D3D12_RT_COPY_MODE_POSTBUILD   4u

/* 拷贝与构建后信息的固定派发组数：着色器按"调用者总数乘 4 或 16 字节"循环跳步，
 * 任何大小都盖得到；源是加速结构还是 OMM 数组在录制时看不出来（由着色器按头部
 * 魔数区分），派发大小因此不取源头部的 copy_dispatch_size。256 组与反序列化、
 * 可视化解码的固定派发同一口径。 */
#define PANVK_D3D12_RT_COPY_GROUPS 256u

static const uint32_t panvk_d3d12_rt_copy_spv[] = {
#include "bvh/copy.spv.h"
};

/* 拷贝一遍的管线与推常量布局。与 Vulkan 一侧的加速结构拷贝用同一份 SPIR-V，但
 * 分开缓存（key +0x51，加速结构用 +0x49）：两侧的推常量大小相同、着色器相同，
 * 分开只为不让 D3D12 一侧依赖 Vulkan 一侧的初始化次序。 */
#define PANVK_D3D12_META_KEY_RT_COPY \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x51))

static VkResult
panvk_d3d12_rt_get_copy_pipeline(struct panvk_device *device,
                                 VkPipelineLayout *layout_out,
                                 VkPipeline *pipeline_out)
{
   const struct vk_acceleration_structure_build_args args = {
      .subgroup_size = 16,
      .bvh_bounds_offset = offsetof(struct pan_accel_struct_header, aabb),
      .root_flags_offset = offsetof(struct pan_accel_struct_header, root_flags),
   };
   VkResult result;

   result = vk_get_bvh_build_pipeline_layout(&device->vk, &device->meta,
                                             sizeof(struct copy_args),
                                             layout_out);
   if (result != VK_SUCCESS)
      return result;

   return vk_get_bvh_build_pipeline_spv(
      &device->vk, &device->meta, PANVK_D3D12_META_KEY_RT_COPY,
      panvk_d3d12_rt_copy_spv, sizeof(panvk_d3d12_rt_copy_spv),
      sizeof(struct copy_args), &args, 0, pipeline_out, false);
}

/* 序列化头里的两段 UUID：driverUUID 与加速结构格式的兼容 UUID（拷贝着色器按源
 * 头部的魔数决定写哪一种对象的头，OMM 的兼容 UUID 由着色器从这一个换出）。 */
static void
panvk_d3d12_rt_serialization_uuids(struct panvk_device *device,
                                   uint32_t driver_uuid[4],
                                   uint32_t compat_uuid[4])
{
   STATIC_ASSERT(VK_UUID_SIZE == sizeof(uint32_t) * 4);

   memcpy(driver_uuid, device->vk.physical->properties.driverUUID, VK_UUID_SIZE);
   pan_bvh_compat_uuid(compat_uuid,
                       pan_arch(device->kmod.dev->props.gpu_id));
}

/* OMM 数组地址的对齐：D3D12 的规定是 128 字节
 * （D3D12_RAYTRACING_OPACITY_MICROMAP_ARRAY_BYTE_ALIGNMENT），前端把同一个取值写在
 * d3d12_rt_rules.h 的 D3D12_RT_OMM_ALIGNMENT 里；两侧各写一份（前端与 PanVK 的内部
 * 接口头互不引用），这里点明来源。pan_omm.h 与 pan_bvh.h 里没有这一条对齐（那边只有
 * 数据区的 16 字节、压缩后大小的 4 字节与 128 字节的结点槽），因此不复用它们的常量。 */
#define PANVK_D3D12_RT_OMM_ARRAY_ALIGNMENT 128u

/* 索引格式的字节宽度：无索引 0、U8 1、U16 2、U32 4。 */
static uint32_t
panvk_d3d12_rt_omm_index_width(unsigned index_format)
{
   switch (index_format) {
   case PANVK_D3D12_RT_OMM_INDEX_U8:
      return 1;
   case PANVK_D3D12_RT_OMM_INDEX_U16:
      return 2;
   case PANVK_D3D12_RT_OMM_INDEX_U32:
      return 4;
   default:
      return 0;
   }
}

/* 一份带 OMM 链接的中立几何是否可用：链接只许出现在三角形几何上；索引格式在
 * 0～3 之内；有索引缓冲时地址非 0、步长不小于宽度且是它的整数倍、地址按宽度对齐；
 * OMM 数组地址按 128 字节对齐。不合格写一行原因（只写第一次）并回假，调用方拒绝
 * 这一次调用：编码一遍按地址与步长读下标、构建后把 OMM 数组地址记进链接表，读错
 * 就是错命中，驱动不会报错。 */
static bool
panvk_d3d12_rt_omm_geometry_ok(const struct panvk_d3d12_rt_geometry *g,
                               uint32_t index)
{
   uint32_t width;

   if (!g->omm_linked)
      return true;

   if (g->type != VK_GEOMETRY_TYPE_TRIANGLES_KHR) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_OMM_GEOMETRY))
         mesa_loge("panvk_d3d12: the raytracing build is not recorded: the "
                   "opacity micromap linkage at geometry index %u is on "
                   "geometry type %u; only triangle geometry (0) carries it",
                   index, g->type);
      return false;
   }
   if (g->omm_index_type > PANVK_D3D12_RT_OMM_INDEX_U32) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_OMM_GEOMETRY))
         mesa_loge("panvk_d3d12: the raytracing build is not recorded: the "
                   "opacity micromap linkage at geometry index %u has index "
                   "format %u; the formats are 0 (no index buffer), 1 (u8), "
                   "2 (u16) and 3 (u32)", index, g->omm_index_type);
      return false;
   }
   width = panvk_d3d12_rt_omm_index_width(g->omm_index_type);
   if (width != 0 &&
       (g->omm_index_address == 0 || g->omm_index_stride < width ||
        (g->omm_index_stride % width) != 0 ||
        (g->omm_index_address & (width - 1u)) != 0)) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_OMM_GEOMETRY))
         mesa_loge("panvk_d3d12: the raytracing build is not recorded: the "
                   "opacity micromap linkage at geometry index %u has index "
                   "address 0x%" PRIx64 " and stride %" PRIu64 " for the "
                   "%u-byte index format %u; the address is required, "
                   "aligned to the width, and the stride is a multiple of it "
                   "and at least it", index, g->omm_index_address,
                   g->omm_index_stride, width, g->omm_index_type);
      return false;
   }
   if ((g->omm_array_address & (PANVK_D3D12_RT_OMM_ARRAY_ALIGNMENT - 1u)) != 0) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_OMM_GEOMETRY))
         mesa_loge("panvk_d3d12: the raytracing build is not recorded: the "
                   "opacity micromap linkage at geometry index %u has array "
                   "address 0x%" PRIx64 ", which is not %u-byte aligned",
                   index, g->omm_array_address,
                   PANVK_D3D12_RT_OMM_ARRAY_ALIGNMENT);
      return false;
   }
   return true;
}

/* 一份中立几何换出 Vulkan 的几何：三角形的顶点格式取 VkFormat 的原值（中立
 * 编号就是 VkFormat 的取值），AABB 只带步长与地址；图元个数在范围信息里，
 * 不在这份结构里。
 *
 * 带 OMM 链接的三角形几何另外拼出 Vulkan 的
 * VkAccelerationStructureTrianglesOpacityMicromapEXT 并在它的 pNext 上挂本驱动私有
 * 的 panvk_omm_link_address（panvk_micromap.h）：D3D12 按地址交 OMM 数组、不建
 * VkMicromapEXT 对象，所以 micromap 写 VK_NULL_HANDLE，数组地址与索引格式走私有
 * 结构。两份结构的存储由调用方在它自己的块分配里给出（vk_omm 与 omm_link 各指向那
 * 一块里的一项），生存期跟着这一次录制的几何数组走，本函数不分配、也不留指针。
 * omm_linked 为假或调用方没给存储时只换三角形几何、不挂链（构建参数核对已拒绝
 * 缺存储的调用）。 */
static VkAccelerationStructureGeometryKHR
panvk_d3d12_rt_geometry_vk(const struct panvk_d3d12_rt_geometry *g,
                           VkAccelerationStructureTrianglesOpacityMicromapEXT *vk_omm,
                           struct panvk_omm_link_address *omm_link)
{
   VkAccelerationStructureGeometryKHR geom = {
      .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
      .geometryType = (VkGeometryTypeKHR)g->type,
      .flags = g->flags,
   };

   if (g->type == VK_GEOMETRY_TYPE_TRIANGLES_KHR) {
      geom.geometry.triangles =
         (VkAccelerationStructureGeometryTrianglesDataKHR){
            .sType =
               VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
            .vertexFormat = (VkFormat)g->vertex_format,
            .vertexData.deviceAddress = g->vertex_address,
            .vertexStride = g->vertex_stride,
            .maxVertex = g->max_vertex,
            .indexType = (VkIndexType)g->index_type,
            .indexData.deviceAddress = g->index_address,
            .transformData.deviceAddress = g->transform_address,
         };

      if (g->omm_linked && vk_omm != NULL && omm_link != NULL) {
         /* 中立索引格式换 Vulkan 的 indexType 与两份地址、步长。无索引缓冲时不带
          * 地址与步长（EXT 版对 NONE 只要求 indexBuffer 为 0，步长写 0 最省歧义）；
          * U8 照实写 VK_INDEX_TYPE_UINT8_EXT——EXT 版的 VU 不许 UINT8，内部路径的
          * 真相是私有结构里的 index_format（PanVK 按它取格式），Vulkan 的枚举只是
          * 照实写给公共代码看的。 */
         VkIndexType index_type;
         uint64_t index_address = g->omm_index_address;
         uint64_t index_stride = g->omm_index_stride;

         switch (g->omm_index_type) {
         case PANVK_D3D12_RT_OMM_INDEX_U8:
            index_type = VK_INDEX_TYPE_UINT8_EXT;
            break;
         case PANVK_D3D12_RT_OMM_INDEX_U16:
            index_type = VK_INDEX_TYPE_UINT16;
            break;
         case PANVK_D3D12_RT_OMM_INDEX_U32:
            index_type = VK_INDEX_TYPE_UINT32;
            break;
         case PANVK_D3D12_RT_OMM_INDEX_NONE:
         default:
            /* 越界的取值已被构建参数核对拒绝；这里按无索引缓冲处理，作防御。 */
            index_type = VK_INDEX_TYPE_NONE_KHR;
            index_address = 0;
            index_stride = 0;
            break;
         }

         *vk_omm = (VkAccelerationStructureTrianglesOpacityMicromapEXT){
            .sType =
               VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT,
            .pNext = omm_link,
            .indexType = index_type,
            .indexBuffer.deviceAddress = index_address,
            .indexStride = index_stride,
            .baseTriangle = g->omm_base_location,
            .micromap = VK_NULL_HANDLE,
         };
         *omm_link = (struct panvk_omm_link_address){
            .sType = PANVK_STRUCTURE_TYPE_OMM_LINK_ADDRESS,
            .pNext = NULL,
            .array_address = g->omm_array_address,
            .index_format = g->omm_index_type,
         };

         geom.geometry.triangles.pNext = vk_omm;
      }
   } else {
      geom.geometry.aabbs = (VkAccelerationStructureGeometryAabbsDataKHR){
         .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR,
         .data.deviceAddress = g->aabb_address,
         .stride = g->aabb_stride,
      };
   }

   return geom;
}

/* 顶层查询或构建用的实例几何：实例描述数组的地址与是不是指针数组。 */
static VkAccelerationStructureGeometryKHR
panvk_d3d12_rt_instances_vk(uint64_t instance_address, bool array_of_pointers)
{
   VkAccelerationStructureGeometryKHR geom = {
      .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
      .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR,
   };

   geom.geometry.instances = (VkAccelerationStructureGeometryInstancesDataKHR){
      .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
      .arrayOfPointers = array_of_pointers ? VK_TRUE : VK_FALSE,
      .data.deviceAddress = instance_address,
   };

   return geom;
}

bool
panvk_d3d12_internal_rt_build_sizes(
   struct panvk_device *device, const struct panvk_d3d12_rt_build_desc *desc,
   struct panvk_d3d12_rt_build_sizes *out_sizes)
{
   VkAccelerationStructureBuildSizesInfoKHR size_info = {
      .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR,
   };
   VkAccelerationStructureGeometryKHR *geoms = NULL;
   uint32_t *max_counts = NULL;
   VkAccelerationStructureTrianglesOpacityMicromapEXT *vk_omms = NULL;
   struct panvk_omm_link_address *omm_links = NULL;
   VkAccelerationStructureBuildGeometryInfoKHR build_info = {
      .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
   };
   uint32_t geometry_count;
   bool ok = false;

   if (device == NULL || desc == NULL || out_sizes == NULL) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_SIZES_PARAMS))
         mesa_loge("panvk_d3d12: the raytracing build sizes query is not "
                   "answered: device is %s, desc is %s (both are required)",
                   device == NULL ? "NULL" : "valid",
                   desc == NULL ? "NULL" : "valid");
      if (out_sizes != NULL)
         memset(out_sizes, 0, sizeof(*out_sizes));
      return false;
   }
   memset(out_sizes, 0, sizeof(*out_sizes));
   if (!panvk_d3d12_rt_ext_enabled(device, PANVK_D3D12_RT_LOG_NO_EXT))
      return false;
   if (desc->type != VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR &&
       desc->type != VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_SIZES_TYPE))
         mesa_loge("panvk_d3d12: the raytracing build sizes query is not "
                   "answered: desc->type is %u, which is neither the top "
                   "level (0) nor the bottom level (1)", desc->type);
      return false;
   }

   /* 底层按每份几何的图元数、顶层按实例个数当作构建大小查询的图元数上限。
    * 几何个数为 0（底层的空结构）时不需要数组：公共查询对 0 项按三角形算。 */
   geometry_count =
      desc->type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR
         ? 1u
         : desc->geometry_count;

   if (geometry_count > 0) {
      /* 一次块分配：几何数组、每份的图元数上限，以及带 OMM 链接的两份结构的存储
       * （Vulkan 的 VkAccelerationStructureTrianglesOpacityMicromapEXT 与私有的
       * panvk_omm_link_address，每份几何各一格，实际的链只在带链接的几何上接）。
       * 不给每份几何另分配，也不用变长栈数组。 */
      geoms = vk_alloc(&device->vk.alloc,
                       sizeof(*geoms) * (size_t)geometry_count +
                          sizeof(*max_counts) * (size_t)geometry_count +
                          sizeof(*vk_omms) * (size_t)geometry_count +
                          sizeof(*omm_links) * (size_t)geometry_count,
                       8, VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
      if (geoms == NULL) {
         if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_SIZES_ALLOC))
            mesa_loge("panvk_d3d12: the raytracing build sizes query is not "
                      "answered: no host memory for the geometry array of %u "
                      "entries", geometry_count);
         return false;
      }
      max_counts = (uint32_t *)(geoms + geometry_count);
      vk_omms = (VkAccelerationStructureTrianglesOpacityMicromapEXT *)(max_counts +
                                                                     geometry_count);
      omm_links = (struct panvk_omm_link_address *)(vk_omms + geometry_count);

      if (desc->type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR) {
         geoms[0] = panvk_d3d12_rt_instances_vk(
            desc->instance_address, desc->instance_array_of_pointers);
         max_counts[0] = desc->instance_count;
      } else {
         for (uint32_t i = 0; i < geometry_count; i++) {
            if (!panvk_d3d12_rt_omm_geometry_ok(&desc->geometries[i], i)) {
               vk_free(&device->vk.alloc, geoms);
               return false;
            }
            geoms[i] = panvk_d3d12_rt_geometry_vk(&desc->geometries[i],
                                                 &vk_omms[i], &omm_links[i]);
            max_counts[i] = desc->geometries[i].primitive_count;
         }
      }
   }

   build_info.type = (VkAccelerationStructureTypeKHR)desc->type;
   build_info.flags = desc->flags;
   build_info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
   build_info.geometryCount = geometry_count;
   build_info.pGeometries = geoms;

   device->vk.dispatch_table.GetAccelerationStructureBuildSizesKHR(
      panvk_device_to_handle(device),
      VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
      &build_info, max_counts, &size_info);

   ok = size_info.accelerationStructureSize != 0;
   if (!ok && panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_SIZES_ALLOC)) {
      /* 大小查询是纯算术（panvk_vX_acceleration_structure.c 的
       * GetAccelerationStructureBuildSizesKHR 不建基数排序），结构大小至少是
       * 头部的字节数；结果为 0 时仍按失败处理并写原因，作为防御。 */
      mesa_loge("panvk_d3d12: the raytracing build sizes query returned a "
                "zero result size (type %u, geometry count %u)",
                desc->type, geometry_count);
   }

   out_sizes->result_size = size_info.accelerationStructureSize;
   out_sizes->build_scratch_size = size_info.buildScratchSize;
   out_sizes->update_scratch_size = size_info.updateScratchSize;

   vk_free(&device->vk.alloc, geoms);
   return ok;
}

/* 一项构建后信息能否录：按拷贝计划（panvk_d3d12_rt_postbuild.h）核对每一段源
 * 落在源加速结构所在的堆缓冲之内、目的地整段落在目的缓冲之内。不通过时写一行
 * 原因（只写第一次）并回假，调用方不录这一次调用：越界的拷贝在不带断言的构建里
 * 读写缓冲之外的内存。src 与 dest_buffer 已由调用方核对非空。 */
static bool
panvk_d3d12_rt_postbuild_ok(unsigned info_type, VkBuffer dest_buffer,
                            uint64_t dest_offset,
                            const struct panvk_d3d12_rt_as_location *src)
{
   VK_FROM_HANDLE(vk_buffer, src_buffer, src->buffer);
   VK_FROM_HANDLE(vk_buffer, dst_buffer, dest_buffer);
   struct panvk_d3d12_rt_postbuild_plan plan;

   if (panvk_d3d12_rt_postbuild_plan(info_type, src->offset, dest_offset,
                                     &plan) &&
       panvk_d3d12_rt_postbuild_plan_fits(&plan, src_buffer->size,
                                          dst_buffer->size))
      return true;

   if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_POSTBUILD_RANGE))
      mesa_loge("panvk_d3d12: the raytracing postbuild info is not recorded: "
                "info type %u, source acceleration structure at offset 0x%"
                PRIx64 " of a %" PRIu64 "-byte buffer, destination at offset "
                "0x%" PRIx64 " of a %" PRIu64 "-byte buffer; the header fields "
                "read (up to offset %u of the acceleration structure) and the "
                "%u destination bytes must stay inside their buffers",
                info_type, src->offset, (uint64_t)src_buffer->size,
                dest_offset, (uint64_t)dst_buffer->size,
                PANVK_D3D12_RT_HEADER_INSTANCE_COUNT_OFFSET + 8u,
                info_type == PANVK_D3D12_RT_POSTBUILD_INFO_SERIALIZATION ? 16u
                                                                         : 8u);
   return false;
}

/* 一项 OMM 数组的内联构建后信息能否录：源（这一次构建的目标）要有完整的 64 字节
 * 头部（着色器读的字段都在其中），目的地按类型是 8 或 16 字节。不通过时写一行
 * 原因（只写第一次）并回假。与加速结构的 postbuild_ok 分开：那边读的字段到偏移
 * 112，OMM 的头只有 64 字节。 */
static bool
panvk_d3d12_rt_omm_postbuild_ok(unsigned info_type, VkBuffer dest_buffer,
                                uint64_t dest_offset,
                                const struct panvk_d3d12_rt_as_location *src)
{
   VK_FROM_HANDLE(vk_buffer, src_buffer, src->buffer);
   VK_FROM_HANDLE(vk_buffer, dst_buffer, dest_buffer);
   const uint64_t dst_size = info_type == 2 ? 16u : 8u;

   if (panvk_d3d12_rt_range_fits(src->offset, PAN_OMM_HEADER_SIZE,
                                 src_buffer->size) &&
       panvk_d3d12_rt_range_fits(dest_offset, dst_size, dst_buffer->size))
      return true;

   if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_POSTBUILD_RANGE))
      mesa_loge("panvk_d3d12: the opacity micromap postbuild info is not "
                "recorded: info type %u, source at offset 0x%" PRIx64 " of a "
                "%" PRIu64 "-byte buffer, destination at offset 0x%" PRIx64
                " of a %" PRIu64 "-byte buffer; the %u-byte header and the "
                "%" PRIu64 " destination bytes must stay inside their buffers",
                info_type, src->offset, (uint64_t)src_buffer->size, dest_offset,
                (uint64_t)dst_buffer->size, (unsigned)PAN_OMM_HEADER_SIZE,
                dst_size);
   return false;
}

/* 一项构建后信息的录制：由 copy.comp 的构建后信息模式读源头部的一个或两个字段
 * 写到目的地。类型与目标字节数见 d3d12_rt_rules.h 的 d3d12_rt_postbuild_info_size
 * （压缩后大小、工具可视化与当前大小各 8 字节，序列化 16 字节：大小与底层指针
 * 个数）。源是加速结构还是 OMM 数组由着色器按头部魔数区分：OMM 的当前大小与压缩
 * 后大小相同，序列化大小是 56 字节头加本体。目的地的地址由目的缓冲加偏移求出，
 * 着色器按 32 位字写（4 字节对齐即可）。调用方已经核对过这一项的范围与目的地的
 * 对齐。 */
static VkResult
panvk_d3d12_rt_record_postbuild(struct panvk_device *device, void *cmdbuf,
                                unsigned info_type, VkBuffer dest_buffer,
                                uint64_t dest_offset, uint64_t src_address)
{
   struct panvk_d3d12_rt_as_location dst = {
      .buffer = dest_buffer,
      .offset = dest_offset,
      .size = 0,
   };
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkResult result;

   result = panvk_d3d12_rt_get_copy_pipeline(device, &layout, &pipeline);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_POSTBUILD_TYPE))
         mesa_loge("panvk_d3d12: the raytracing postbuild info is not recorded: "
                   "the copy pipeline is not available (VkResult %d)",
                   (int)result);
      return result;
   }

   const struct copy_args consts = {
      .src_addr = src_address,
      .dst_addr = panvk_d3d12_rt_location_address(&dst),
      .mode = PANVK_D3D12_RT_COPY_MODE_POSTBUILD + info_type,
   };

   device->vk.dispatch_table.CmdBindPipeline((VkCommandBuffer)cmdbuf,
                                             VK_PIPELINE_BIND_POINT_COMPUTE,
                                             pipeline);
   device->vk.dispatch_table.CmdPushConstants(
      (VkCommandBuffer)cmdbuf, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
      sizeof(consts), &consts);
   device->vk.dispatch_table.CmdDispatch((VkCommandBuffer)cmdbuf, 1, 1, 1);
   return VK_SUCCESS;
}

/* 构建、拷贝或构建后信息的源与下一次读之间的屏障：源侧是加速结构的构建与拷贝、
 * OMM 数组的构建（计算与拷贝）以及构建后信息（拷贝），写侧访问是三种写；目的侧
 * 是拷贝一遍的计算着色器读头部。构建后信息与 OMM 数组都由 copy.comp 读头部，
 * 这里的目的侧因此是计算着色器（不再是一条 vkCmdCopyBuffer2 的拷贝读）。 */
static void
panvk_d3d12_rt_barrier_write_to_shader_read(struct panvk_device *device,
                                            void *cmdbuf)
{
   const VkMemoryBarrier2 barrier = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
      .srcStageMask =
         VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
         VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR |
         VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
         VK_PIPELINE_STAGE_2_COPY_BIT,
      .srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
                       VK_ACCESS_2_SHADER_WRITE_BIT |
                       VK_ACCESS_2_TRANSFER_WRITE_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT,
   };
   const VkDependencyInfo info = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &barrier,
   };

   device->vk.dispatch_table.CmdPipelineBarrier2((VkCommandBuffer)cmdbuf,
                                                 &info);
}

/* 一次构建的目标、草稿、源与描述是否可用（原因只写第一次）。内联构建后信息
 * 的每一项在这里一并核对：不合格的取值让整个调用在录命令之前拒绝。 */
static bool
panvk_d3d12_rt_build_args_ok(struct panvk_device *device,
                             const struct panvk_d3d12_rt_build_args *info)
{
   if (info->desc == NULL || !panvk_d3d12_rt_as_location_ok(&info->dest) ||
       !panvk_d3d12_rt_as_location_ok(&info->scratch) ||
       (info->postbuild_count > 0 && info->postbuilds == NULL)) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_BUILD_PARAMS))
         mesa_loge("panvk_d3d12: the raytracing build is not recorded: desc "
                   "is %s, dest buffer is %s, scratch buffer is %s, "
                   "postbuilds is %s; the desc, the dest and the scratch "
                   "locations are required, the offset must stay inside the "
                   "buffer",
                   info->desc == NULL ? "NULL" : "given",
                   info->dest.buffer == VK_NULL_HANDLE ? "NULL" : "given",
                   info->scratch.buffer == VK_NULL_HANDLE ? "NULL" : "given",
                   info->postbuild_count > 0 && info->postbuilds == NULL
                      ? "NULL while the count is not 0"
                      : "valid");
      return false;
   }
   if (info->desc->type != VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR &&
       info->desc->type != VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_BUILD_TYPE))
         mesa_loge("panvk_d3d12: the raytracing build is not recorded: "
                   "desc->type is %u, which is neither the top level (0) nor "
                   "the bottom level (1)", info->desc->type);
      return false;
   }
   /* PERFORM_UPDATE 时源必须给出，非更新时源必须是空（前端的核对见
    * d3d12_rt_rules.h 的构建输入一节，这里按同一条件复核）。 */
   if (info->desc->update != (info->src.buffer != VK_NULL_HANDLE)) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_BUILD_SRC))
         mesa_loge("panvk_d3d12: the raytracing build is not recorded: "
                   "desc->update is %u while the source buffer is %s; an "
                   "update needs a source and a build without "
                   "PERFORM_UPDATE needs none",
                   (unsigned)info->desc->update,
                   info->src.buffer == VK_NULL_HANDLE ? "NULL" : "given");
      return false;
   }
   /* 构建标志的第二道：D3D12 的 ALLOW_DATA_ACCESS（0x100）由前端按名字拒绝，不会
    * 下传，但它与 Vulkan 的第 8 位 ALLOW_OPACITY_MICROMAP_DATA_UPDATE（同值 0x100）
    * 撞车——一旦前端漏判，这一位会原样交给公共构建代码、被当成"允许改 OMM 数据"。
    * 前端按名字拒绝是第一道，这里是第二道：见到这一位只写一次原因并让整个调用失败。
    * 八位以内的其余取值（含 0110 档的 0x40、0x80）与 Vulkan 的同名位逐位相同，原值
    * 下传。 */
   if ((info->desc->flags &
        VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_OPACITY_MICROMAP_DATA_UPDATE_BIT_EXT) !=
       0) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_BUILD_FLAGS))
         mesa_loge("panvk_d3d12: the raytracing build is not recorded: "
                   "desc->flags is 0x%x, which has 0x100 "
                   "(ALLOW_DATA_ACCESS on the D3D12 side, Vulkan's "
                   "ALLOW_OPACITY_MICROMAP_DATA_UPDATE bit 8); the front end "
                   "rejects it by name and this driver does not implement the "
                   "bit either way",
                   (unsigned)info->desc->flags);
      return false;
   }
   /* OMM 链接的取值按几何逐份核对（只对底层结构；顶层是实例几何，没有链接）。
    * 核不过的取值让整个调用在录命令之前拒绝：编码一遍按这些地址与步长读下标，
    * 读错就是错命中，驱动不会报错。 */
   if (info->desc->type == VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR) {
      for (uint32_t j = 0; j < info->desc->geometry_count; j++) {
         if (!panvk_d3d12_rt_omm_geometry_ok(&info->desc->geometries[j], j))
            return false;
      }
   }
   for (uint32_t j = 0; j < info->postbuild_count; j++) {
      const struct panvk_d3d12_rt_postbuild_info *pb = &info->postbuilds[j];

      if (pb->info_type > 3 || pb->dest_buffer == VK_NULL_HANDLE ||
          (pb->dest_offset & 3) != 0) {
         if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_POSTBUILD_PARAMS))
            mesa_loge("panvk_d3d12: the raytracing build is not recorded: the "
                      "inline postbuild info at index %u has info type %u, "
                      "dest buffer %s, dest offset 0x%" PRIx64 "; the type is "
                      "0 to 3 and the destination needs a buffer with a "
                      "4-byte aligned offset",
                      j, pb->info_type,
                      pb->dest_buffer == VK_NULL_HANDLE ? "NULL" : "given",
                      pb->dest_offset);
         return false;
      }
      /* 内联构建后信息的源是这一次构建的目标。 */
      if (!panvk_d3d12_rt_postbuild_ok(pb->info_type, pb->dest_buffer,
                                       pb->dest_offset, &info->dest))
         return false;
   }
   return true;
}

VkResult
panvk_d3d12_internal_cmd_rt_build(struct panvk_device *device, void *cmdbuf,
                                  uint32_t info_count,
                                  const struct panvk_d3d12_rt_build_args *infos)
{
   /* 数组按批次分配：构建信息、范围信息、范围指针、几何、每份的目标/源对象，以及
    * 带 OMM 链接的两份结构的存储（Vulkan 的
    * VkAccelerationStructureTrianglesOpacityMicromapEXT 与私有的
    * panvk_omm_link_address，每份几何各一格）。个数是这一次调用收下的份数（前端攒批
    * 之后可以大于 1）。 */
   VkAccelerationStructureBuildGeometryInfoKHR *build_infos = NULL;
   VkAccelerationStructureBuildRangeInfoKHR *ranges = NULL;
   const VkAccelerationStructureBuildRangeInfoKHR **range_ptrs = NULL;
   VkAccelerationStructureGeometryKHR *geoms = NULL;
   VkAccelerationStructureTrianglesOpacityMicromapEXT *vk_omms = NULL;
   struct panvk_omm_link_address *omm_links = NULL;
   struct vk_acceleration_structure *dst_ases = NULL;
   struct vk_acceleration_structure *src_ases = NULL;
   uint32_t total_geoms = 0;
   bool have_postbuild = false;

   if (device == NULL || cmdbuf == NULL || info_count == 0 || infos == NULL) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_BUILD_PARAMS))
         mesa_loge("panvk_d3d12: the raytracing build is not recorded: "
                   "device is %s, command buffer is %s, info count %u, infos "
                   "is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid", info_count,
                   infos == NULL ? "NULL" : "given");
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   if (!panvk_d3d12_rt_ext_enabled(device, PANVK_D3D12_RT_LOG_NO_EXT))
      return VK_ERROR_INITIALIZATION_FAILED;

   for (uint32_t i = 0; i < info_count; i++) {
      if (!panvk_d3d12_rt_build_args_ok(device, &infos[i]))
         return VK_ERROR_INITIALIZATION_FAILED;
      total_geoms += infos[i].desc->type ==
                           VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR
                        ? 1u
                        : infos[i].desc->geometry_count;
      have_postbuild |= infos[i].postbuild_count > 0;
   }

   /* 公共构建代码读 pGeometries、范围信息与范围指针三组数组；一次分配，带 OMM 链接
    * 的两份结构也在这一块里（不给每份几何另分配，也不用变长栈数组）。 */
   build_infos = vk_alloc(&device->vk.alloc,
                          sizeof(*build_infos) * info_count +
                             sizeof(*ranges) * total_geoms +
                             sizeof(*range_ptrs) * info_count +
                             sizeof(*geoms) * total_geoms +
                             sizeof(*vk_omms) * total_geoms +
                             sizeof(*omm_links) * total_geoms +
                             sizeof(*dst_ases) * info_count +
                             sizeof(*src_ases) * info_count,
                          8, VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
   if (build_infos == NULL) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_BUILD_FAIL))
         mesa_loge("panvk_d3d12: the raytracing build is not recorded: no "
                   "host memory for the build arrays of %u entries",
                   info_count);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   ranges = (VkAccelerationStructureBuildRangeInfoKHR *)(build_infos +
                                                         info_count);
   range_ptrs = (const VkAccelerationStructureBuildRangeInfoKHR **)(ranges +
                                                                    total_geoms);
   geoms = (VkAccelerationStructureGeometryKHR *)(range_ptrs + info_count);
   vk_omms = (VkAccelerationStructureTrianglesOpacityMicromapEXT *)(geoms +
                                                                    total_geoms);
   omm_links = (struct panvk_omm_link_address *)(vk_omms + total_geoms);
   dst_ases = (struct vk_acceleration_structure *)(omm_links + total_geoms);
   src_ases = dst_ases + info_count;

   for (uint32_t i = 0; i < info_count; i++) {
      const struct panvk_d3d12_rt_build_desc *desc = infos[i].desc;
      const bool top =
         desc->type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
      const uint32_t geom_count = top ? 1u : desc->geometry_count;
      uint32_t base = 0;

      for (uint32_t j = 0; j < i; j++)
         base += infos[j].desc->type ==
                        VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR
                    ? 1u
                    : infos[j].desc->geometry_count;

      if (top) {
         geoms[base] =
            panvk_d3d12_rt_instances_vk(desc->instance_address,
                                        desc->instance_array_of_pointers);
         ranges[base] = (VkAccelerationStructureBuildRangeInfoKHR){
            .primitiveCount = desc->instance_count,
         };
      } else {
         for (uint32_t j = 0; j < geom_count; j++) {
            geoms[base + j] = panvk_d3d12_rt_geometry_vk(
               &desc->geometries[j], &vk_omms[base + j],
               &omm_links[base + j]);
            ranges[base + j] =
               (VkAccelerationStructureBuildRangeInfoKHR){
                  .primitiveCount = desc->geometries[j].primitive_count,
               };
         }
      }

      build_infos[i] = (VkAccelerationStructureBuildGeometryInfoKHR){
         .sType =
            VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
         .type = (VkAccelerationStructureTypeKHR)desc->type,
         /* 八位构建标志与 Vulkan 的同名位逐位相同（前五位、0110 档的
          * ALLOW_OMM_UPDATE 0x40 与 ALLOW_DISABLE_OMMS 0x80 对应 Vulkan 的第 6、7
          * 位；ALLOW_DATA_ACCESS 0x100 由前端按名字拒绝、到不了这里，见设计第 8
          * 条；0x100 与 Vulkan 的第 8 位 ALLOW_OPACITY_MICROMAP_DATA_UPDATE 同值，
          * 因此 panvk_d3d12_rt_build_args_ok 里还有一道兜底，见到这一位就拒绝整个
          * 调用）；PERFORM_UPDATE 换成更新模式。 */
         .flags = desc->flags,
         .mode = desc->update ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR
                              : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
         .geometryCount = geom_count,
         .pGeometries = geoms + base,
         .scratchData.deviceAddress =
            panvk_d3d12_rt_location_address(&infos[i].scratch),
      };

      /* 每份的目标与源对象各在数组里搭一份：数组随整批一起交给后端，构建回调
       * 在这一次录制里读对象的 buffer 与 offset（文件头的说明）。 */
      build_infos[i].dstAccelerationStructure =
         panvk_d3d12_rt_stack_as(device, &infos[i].dest, &dst_ases[i]);
      if (desc->update) {
         build_infos[i].srcAccelerationStructure =
            panvk_d3d12_rt_stack_as(device, &infos[i].src, &src_ases[i]);
      }

      range_ptrs[i] = &ranges[base];
   }

   /* 这一次调用的 n 份一起交出：后端只调一次
    * CmdBuildAccelerationStructuresKHR（Vulkan 同一次调用里各份的目的、草稿与
    * 更新源互不重叠，由前端的待建批保证）。 */
   device->vk.dispatch_table.CmdBuildAccelerationStructuresKHR(
      (VkCommandBuffer)cmdbuf, info_count, build_infos, range_ptrs);

   for (uint32_t i = 0; i < info_count; i++) {
      if (infos[i].desc->update)
         panvk_d3d12_rt_stack_as_finish(&src_ases[i]);
      panvk_d3d12_rt_stack_as_finish(&dst_ases[i]);
   }

   /* 内联构建后信息在构建之后发：先补"加速结构写 → 着色器读"的屏障，再由
    * copy.comp 的构建后信息模式读源头部的字段写到目的地（每一项的取值已在开始处
    * 核对）。 */
   if (have_postbuild)
      panvk_d3d12_rt_barrier_write_to_shader_read(device, cmdbuf);

   for (uint32_t i = 0; i < info_count; i++) {
      for (uint32_t j = 0; j < infos[i].postbuild_count; j++) {
         const struct panvk_d3d12_rt_postbuild_info *pb =
            &infos[i].postbuilds[j];

         panvk_d3d12_rt_record_postbuild(
            device, cmdbuf, pb->info_type, pb->dest_buffer, pb->dest_offset,
            panvk_d3d12_rt_location_address(&infos[i].dest));
      }
   }

   vk_free(&device->vk.alloc, build_infos);
   return VK_SUCCESS;
}

/* 录一次对象拷贝：源与目的地址都按 GPU 地址给出，模式是 bvh/copy.comp 的
 * PAN_COPY_MODE_*（克隆 0、序列化 1、反序列化 2、压缩 3）。着色器按源头部的魔数
 * 区分加速结构与 OMM 数组，这一层不看类型。派发取固定组数（见
 * PANVK_D3D12_RT_COPY_GROUPS）。 */
static VkResult
panvk_d3d12_rt_record_object_copy(struct panvk_device *device, void *cmdbuf,
                                  uint64_t src_address, uint64_t dst_address,
                                  uint32_t mode)
{
   VkPipelineLayout layout;
   VkPipeline pipeline;
   uint32_t driver_uuid[4], compat_uuid[4];
   VkResult result;

   result = panvk_d3d12_rt_get_copy_pipeline(device, &layout, &pipeline);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_COPY_FAIL))
         mesa_loge("panvk_d3d12: the raytracing copy is not recorded: the copy "
                   "pipeline is not available (VkResult %d)", (int)result);
      return result;
   }

   panvk_d3d12_rt_serialization_uuids(device, driver_uuid, compat_uuid);

   struct copy_args consts = {
      .src_addr = src_address,
      .dst_addr = dst_address,
      .mode = mode,
   };
   memcpy(consts.driver_uuid, driver_uuid, sizeof(consts.driver_uuid));
   memcpy(consts.compat_uuid, compat_uuid, sizeof(consts.compat_uuid));

   panvk_d3d12_rt_barrier_write_to_shader_read(device, cmdbuf);

   device->vk.dispatch_table.CmdBindPipeline((VkCommandBuffer)cmdbuf,
                                             VK_PIPELINE_BIND_POINT_COMPUTE,
                                             pipeline);
   device->vk.dispatch_table.CmdPushConstants(
      (VkCommandBuffer)cmdbuf, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
      sizeof(consts), &consts);
   device->vk.dispatch_table.CmdDispatch((VkCommandBuffer)cmdbuf,
                                         PANVK_D3D12_RT_COPY_GROUPS, 1, 1);
   return VK_SUCCESS;
}

/* 取一次 OMM 数组构建的三项大小：结果大小是 OMM 数组的压缩后大小（与构建写下的
 * compacted_size 相同），构建草稿是 26 个组计数器，更新草稿为 0（OMM 数组不更新）。
 * 项数与直方图各项之和必须一致，否则按参数不合法拒绝。 */
bool
panvk_d3d12_internal_rt_omm_build_sizes(
   struct panvk_device *device, const struct panvk_d3d12_rt_omm_build_desc *desc,
   struct panvk_d3d12_rt_build_sizes *out_sizes)
{
   uint64_t total = 0;

   if (device == NULL || desc == NULL || out_sizes == NULL) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_SIZES_PARAMS))
         mesa_loge("panvk_d3d12: the opacity micromap build sizes query is not "
                   "answered: device is %s, desc is %s (both are required)",
                   device == NULL ? "NULL" : "valid",
                   desc == NULL ? "NULL" : "valid");
      if (out_sizes != NULL)
         memset(out_sizes, 0, sizeof(*out_sizes));
      return false;
   }
   memset(out_sizes, 0, sizeof(*out_sizes));
   if (!panvk_d3d12_rt_ext_enabled(device, PANVK_D3D12_RT_LOG_NO_EXT))
      return false;

   for (uint32_t i = 0; i < PANVK_D3D12_RT_OMM_GROUP_COUNT; i++)
      total += desc->counts[i];
   if (total != desc->triangle_count) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_SIZES_TYPE))
         mesa_loge("panvk_d3d12: the opacity micromap build sizes query is not "
                   "answered: the histogram sums to %" PRIu64 " while the "
                   "triangle count is %u", total, desc->triangle_count);
      return false;
   }

   out_sizes->result_size =
      panvk_omm_get_micromap_size(desc->triangle_count, desc->counts);
   out_sizes->build_scratch_size = panvk_omm_get_build_scratch_size();
   out_sizes->update_scratch_size = 0;
   return out_sizes->result_size != 0;
}

/* 录一次 OMM 数组构建：头部与组计数器由 panvk_omm_record_build 写，逐项的数据由
 * 构建着色器按组计数器分配之后搬；内联构建后信息在构建之后由 copy.comp 的构建后
 * 信息模式写。 */
VkResult
panvk_d3d12_internal_cmd_rt_omm_build(
   struct panvk_device *device, void *cmdbuf,
   const struct panvk_d3d12_rt_omm_build_args *info)
{
   if (device == NULL || cmdbuf == NULL || info == NULL || info->desc == NULL) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_BUILD_PARAMS))
         mesa_loge("panvk_d3d12: the opacity micromap build is not recorded: "
                   "device is %s, command buffer is %s, info is %s, desc is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   info == NULL ? "NULL" : "given",
                   info == NULL || info->desc == NULL ? "NULL" : "given");
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   if (!panvk_d3d12_rt_ext_enabled(device, PANVK_D3D12_RT_LOG_NO_EXT))
      return VK_ERROR_INITIALIZATION_FAILED;

   if (!panvk_d3d12_rt_as_location_ok(&info->dest) ||
       !panvk_d3d12_rt_as_location_ok(&info->scratch) ||
       (info->postbuild_count > 0 && info->postbuilds == NULL)) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_BUILD_PARAMS))
         mesa_loge("panvk_d3d12: the opacity micromap build is not recorded: "
                   "dest buffer is %s, scratch buffer is %s, postbuilds is %s; "
                   "the dest and the scratch locations are required, the offset "
                   "must stay inside the buffer",
                   info->dest.buffer == VK_NULL_HANDLE ? "NULL" : "given",
                   info->scratch.buffer == VK_NULL_HANDLE ? "NULL" : "given",
                   info->postbuild_count > 0 && info->postbuilds == NULL
                      ? "NULL while the count is not 0"
                      : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   for (uint32_t j = 0; j < info->postbuild_count; j++) {
      const struct panvk_d3d12_rt_postbuild_info *pb = &info->postbuilds[j];

      if (pb->info_type > 3 || pb->dest_buffer == VK_NULL_HANDLE ||
          (pb->dest_offset & 3) != 0) {
         if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_POSTBUILD_PARAMS))
            mesa_loge("panvk_d3d12: the opacity micromap build is not recorded: "
                      "the inline postbuild info at index %u has info type %u, "
                      "dest buffer %s, dest offset 0x%" PRIx64 "; the type is "
                      "0 to 3 and the destination needs a buffer with a "
                      "4-byte aligned offset",
                      j, pb->info_type,
                      pb->dest_buffer == VK_NULL_HANDLE ? "NULL" : "given",
                      pb->dest_offset);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      if (!panvk_d3d12_rt_omm_postbuild_ok(pb->info_type, pb->dest_buffer,
                                           pb->dest_offset, &info->dest))
         return VK_ERROR_INITIALIZATION_FAILED;
   }

   panvk_omm_record_build(device, (VkCommandBuffer)cmdbuf,
                          panvk_d3d12_rt_location_address(&info->dest),
                          info->desc->desc_address,
                          (uint32_t)info->desc->desc_stride,
                          info->desc->input_buffer,
                          panvk_d3d12_rt_location_address(&info->scratch),
                          info->desc->triangle_count, info->desc->counts);

   if (info->postbuild_count > 0) {
      panvk_d3d12_rt_barrier_write_to_shader_read(device, cmdbuf);
      for (uint32_t j = 0; j < info->postbuild_count; j++) {
         const struct panvk_d3d12_rt_postbuild_info *pb =
            &info->postbuilds[j];

         panvk_d3d12_rt_record_postbuild(
            device, cmdbuf, pb->info_type, pb->dest_buffer, pb->dest_offset,
            panvk_d3d12_rt_location_address(&info->dest));
      }
   }

   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_cmd_rt_copy(struct panvk_device *device, void *cmdbuf,
                                 const struct panvk_d3d12_rt_copy_args *info)
{

   if (device == NULL || cmdbuf == NULL || info == NULL) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_COPY_PARAMS))
         mesa_loge("panvk_d3d12: the raytracing copy is not recorded: device "
                   "is %s, command buffer is %s, info is %s",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   info == NULL ? "NULL" : "given");
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   if (!panvk_d3d12_rt_ext_enabled(device, PANVK_D3D12_RT_LOG_NO_EXT))
      return VK_ERROR_INITIALIZATION_FAILED;

   switch (info->mode) {
   case VK_COPY_ACCELERATION_STRUCTURE_MODE_CLONE_KHR:
   case VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR:
   case VK_COPY_ACCELERATION_STRUCTURE_MODE_SERIALIZE_KHR:
   case VK_COPY_ACCELERATION_STRUCTURE_MODE_DESERIALIZE_KHR: {
      /* 四种对象拷贝都由 copy.comp 录：源是加速结构还是 OMM 数组由着色器按头部
       * 魔数区分，录制时只按模式取地址（克隆与压缩两侧都是对象，序列化的目的是
       * 内存地址，反序列化的源是内存地址）。 */
      uint64_t src_address = 0;
      uint64_t dst_address = 0;
      uint32_t shader_mode;
      bool src_ok;
      bool dst_ok;

      switch (info->mode) {
      case VK_COPY_ACCELERATION_STRUCTURE_MODE_CLONE_KHR:
         shader_mode = PANVK_D3D12_RT_COPY_MODE_COPY;
         src_ok = panvk_d3d12_rt_as_location_ok(&info->src_as);
         dst_ok = panvk_d3d12_rt_as_location_ok(&info->dst_as);
         if (src_ok)
            src_address = panvk_d3d12_rt_location_address(&info->src_as);
         if (dst_ok)
            dst_address = panvk_d3d12_rt_location_address(&info->dst_as);
         break;
      case VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR:
         shader_mode = PANVK_D3D12_RT_COPY_MODE_COMPACT;
         src_ok = panvk_d3d12_rt_as_location_ok(&info->src_as);
         dst_ok = panvk_d3d12_rt_as_location_ok(&info->dst_as);
         if (src_ok)
            src_address = panvk_d3d12_rt_location_address(&info->src_as);
         if (dst_ok)
            dst_address = panvk_d3d12_rt_location_address(&info->dst_as);
         break;
      case VK_COPY_ACCELERATION_STRUCTURE_MODE_SERIALIZE_KHR:
         shader_mode = PANVK_D3D12_RT_COPY_MODE_SERIALIZE;
         src_ok = panvk_d3d12_rt_as_location_ok(&info->src_as);
         dst_ok = info->dst_address != 0;
         if (src_ok)
            src_address = panvk_d3d12_rt_location_address(&info->src_as);
         dst_address = info->dst_address;
         break;
      default:
         shader_mode = PANVK_D3D12_RT_COPY_MODE_DESERIALIZE;
         src_ok = info->src_address != 0;
         dst_ok = panvk_d3d12_rt_as_location_ok(&info->dst_as);
         src_address = info->src_address;
         if (dst_ok)
            dst_address = panvk_d3d12_rt_location_address(&info->dst_as);
         break;
      }

      if (!src_ok || !dst_ok) {
         if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_COPY_SIDE))
            mesa_loge("panvk_d3d12: the raytracing copy (mode %u) is not "
                      "recorded: the src buffer is %s, the dst buffer is %s, "
                      "the src address is 0x%" PRIx64 ", the dst address is "
                      "0x%" PRIx64 "; each mode needs its object side in a "
                      "buffer with the offset inside it and its memory side at "
                      "a non-zero address",
                      info->mode,
                      info->src_as.buffer == VK_NULL_HANDLE ? "NULL" : "given",
                      info->dst_as.buffer == VK_NULL_HANDLE ? "NULL" : "given",
                      info->src_address, info->dst_address);
         return VK_ERROR_INITIALIZATION_FAILED;
      }

      return panvk_d3d12_rt_record_object_copy(device, cmdbuf, src_address,
                                               dst_address, shader_mode);
   }

   case PANVK_D3D12_RT_COPY_MODE_VISUALIZE: {
      /* 工具可视化：源是加速结构，目的是应用缓冲里的一段（地址、偏移与余下字节数）。
       * 后端用两次计算派发解码，写进目的地的余下字节数之内（见
       * panvk_vX_acceleration_structure.c 的 accel_struct_decode）。 */
      struct vk_acceleration_structure src_as;
      VkAccelerationStructureKHR src;

      if (!panvk_d3d12_rt_as_location_ok(&info->src_as) ||
          info->dst_as.buffer == VK_NULL_HANDLE || info->dst_as.size == 0 ||
          info->dst_address == 0) {
         if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_COPY_SIDE))
            mesa_loge("panvk_d3d12: the raytracing copy (tools visualization) "
                      "is not recorded: the src buffer is %s at offset 0x%"
                      PRIx64 " of a %" PRIu64 "-byte buffer, the dst buffer is "
                      "%s at offset 0x%" PRIx64 " with %" PRIu64 " byte(s) "
                      "left, the dst address is 0x%" PRIx64 "; the source is an "
                      "acceleration structure and the destination is a non-zero "
                      "address in a buffer with room left",
                      info->src_as.buffer == VK_NULL_HANDLE ? "NULL" : "given",
                      info->src_as.offset, info->src_as.size,
                      info->dst_as.buffer == VK_NULL_HANDLE ? "NULL" : "given",
                      info->dst_as.offset, info->dst_as.size,
                      info->dst_address);
         return VK_ERROR_INITIALIZATION_FAILED;
      }

      if (device->accel_struct.decode_cmd == NULL) {
         if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_COPY_MODE))
            mesa_loge("panvk_d3d12: the raytracing copy (tools visualization) "
                      "is not recorded: the internal logical device %p has no "
                      "decode entry, the acceleration structure support is off",
                      (void *)device);
         return VK_ERROR_INITIALIZATION_FAILED;
      }

      src = panvk_d3d12_rt_stack_as(device, &info->src_as, &src_as);

      device->accel_struct.decode_cmd((VkCommandBuffer)cmdbuf, src,
                                      info->dst_address, info->dst_as.size);

      panvk_d3d12_rt_stack_as_finish(&src_as);
      return VK_SUCCESS;
   }

   default:
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_COPY_MODE))
         mesa_loge("panvk_d3d12: the raytracing copy is not recorded: mode "
                   "%u is not one of clone (0), compact (1), serialize (2), "
                   "deserialize (3) and the tools visualization mode (4)",
                   info->mode);
      return VK_ERROR_INITIALIZATION_FAILED;
   }
}

VkResult
panvk_d3d12_internal_cmd_rt_postbuild_info(
   struct panvk_device *device, void *cmdbuf,
   const struct panvk_d3d12_rt_postbuild_args *info)
{
   if (device == NULL || cmdbuf == NULL || info == NULL ||
       info->source_count == 0 || info->sources == NULL ||
       info->dest_buffer == VK_NULL_HANDLE || (info->dest_offset & 3) != 0) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_POSTBUILD_PARAMS))
         mesa_loge("panvk_d3d12: the raytracing postbuild info is not "
                   "recorded: device is %s, command buffer is %s, info is %s, "
                   "source count %u, sources is %s, dest buffer is %s, dest "
                   "offset 0x%" PRIx64 "; the call needs sources, a "
                   "destination buffer and a 4-byte aligned offset",
                   device == NULL ? "NULL" : "valid",
                   cmdbuf == NULL ? "NULL" : "valid",
                   info == NULL ? "NULL" : "given",
                   info != NULL ? info->source_count : 0u,
                   info == NULL ? "n/a" : (info->sources == NULL ? "NULL" : "given"),
                   info == NULL ? "n/a"
                                : (info->dest_buffer == VK_NULL_HANDLE ? "NULL"
                                                                       : "given"),
                   info != NULL ? info->dest_offset : 0);
      return VK_ERROR_INITIALIZATION_FAILED;
   }
   if (!panvk_d3d12_rt_ext_enabled(device, PANVK_D3D12_RT_LOG_NO_EXT))
      return VK_ERROR_INITIALIZATION_FAILED;
   if (info->info_type > 3) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_POSTBUILD_TYPE))
         mesa_loge("panvk_d3d12: the raytracing postbuild info is not "
                   "recorded: info type %u is outside the four types (0 to "
                   "3)", info->info_type);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   for (uint32_t i = 0; i < info->source_count; i++) {
      if (!panvk_d3d12_rt_as_location_ok(&info->sources[i])) {
         if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_POSTBUILD_PARAMS))
            mesa_loge("panvk_d3d12: the raytracing postbuild info is not "
                      "recorded: the source at index %u has no buffer (the "
                      "location needs a buffer with the offset inside it)", i);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
      if (!panvk_d3d12_rt_postbuild_ok(info->info_type, info->dest_buffer,
                                       info->dest_offset, &info->sources[i]))
         return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 源加速结构的头部由构建或拷贝写下：先补"加速结构写 → 着色器读"的屏障，再逐
    * 个源由 copy.comp 的构建后信息模式把字段写到目的地（构建后信息不经查询池，
    * 也不再用 vkCmdCopyBuffer2：源可能是 OMM 数组，字段位置与加速结构不同）。 */
   panvk_d3d12_rt_barrier_write_to_shader_read(device, cmdbuf);

   for (uint32_t i = 0; i < info->source_count; i++) {
      panvk_d3d12_rt_record_postbuild(
         device, cmdbuf, info->info_type, info->dest_buffer, info->dest_offset,
         panvk_d3d12_rt_location_address(&info->sources[i]));
   }

   return VK_SUCCESS;
}

bool
panvk_d3d12_internal_rt_driver_identifier(struct panvk_device *device,
                                          unsigned char out[32])
{
   uint32_t compat[4];
   unsigned arch;

   if (device == NULL || out == NULL) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_ID_PARAMS))
         mesa_loge("panvk_d3d12: the raytracing driver identifier is not "
                   "answered: device is %s, out is %s (both are required)",
                   device == NULL ? "NULL" : "valid",
                   out == NULL ? "NULL" : "valid");
      return false;
   }
   if (!panvk_d3d12_rt_ext_enabled(device, PANVK_D3D12_RT_LOG_NO_EXT))
      return false;
   if (device->kmod.dev == NULL) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_ID_PARAMS))
         mesa_loge("panvk_d3d12: the raytracing driver identifier is not "
                   "answered: the internal logical device %p has no kmod "
                   "device, the architecture is unknown", (void *)device);
      return false;
   }

   /* 前 16 字节是 driverUUID，后 16 字节是兼容 UUID；生成方法与
    * GetDeviceAccelerationStructureCompatibilityKHR 相同（panvk_vX_acceleration_
    * structure.c 的文件头），那里按编译期架构取值，这里按设备的 kmod GPU 号算，
    * 同一台设备上两者一致。 */
   memcpy(out, device->vk.physical->properties.driverUUID, VK_UUID_SIZE);

   arch = pan_arch(device->kmod.dev->props.gpu_id);
   pan_bvh_compat_uuid(compat, arch);
   memcpy(out + VK_UUID_SIZE, compat, VK_UUID_SIZE);

   return true;
}

bool
panvk_d3d12_internal_rt_omm_driver_identifier(struct panvk_device *device,
                                              unsigned char out[32])
{
   uint32_t compat[4];
   unsigned arch;

   if (device == NULL || out == NULL) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_ID_PARAMS))
         mesa_loge("panvk_d3d12: the opacity micromap driver identifier is not "
                   "answered: device is %s, out is %s (both are required)",
                   device == NULL ? "NULL" : "valid",
                   out == NULL ? "NULL" : "valid");
      return false;
   }
   if (!panvk_d3d12_rt_ext_enabled(device, PANVK_D3D12_RT_LOG_NO_EXT))
      return false;
   if (device->kmod.dev == NULL) {
      if (panvk_d3d12_rt_log_once(PANVK_D3D12_RT_LOG_ID_PARAMS))
         mesa_loge("panvk_d3d12: the opacity micromap driver identifier is not "
                   "answered: the internal logical device %p has no kmod "
                   "device, the architecture is unknown", (void *)device);
      return false;
   }

   /* 前 16 字节与加速结构共用 driverUUID；后 16 字节是 OMM 格式的兼容 UUID
    * （bvh/pan_omm.h 的 pan_omm_compat_uuid，与 Vulkan 的
    * vkGetDeviceMicromapCompatibilityEXT 同一取值）。 */
   memcpy(out, device->vk.physical->properties.driverUUID, VK_UUID_SIZE);

   arch = pan_arch(device->kmod.dev->props.gpu_id);
   pan_omm_compat_uuid(compat, arch);
   memcpy(out + VK_UUID_SIZE, compat, VK_UUID_SIZE);

   return true;
}

#endif /* PAN_WDDM */
