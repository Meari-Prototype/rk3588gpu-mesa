/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

/* PanVK 接公共 BVH 构建：构建操作表、基数排序、四个命令钩子与加速结构的四个入口。
 *
 * 结构照 Turnip（mesa:src/freedreno/vulkan/tu_acceleration_structure.cc 第 57～482
 * 行）：构建操作表按名字经 vk_meta 缓存管线，编码与头部两遍，基数排序懒建并加锁，
 * CmdBuildAccelerationStructuresKHR 保存并恢复计算状态。布局照 RADV 的 GFX10 一支
 * （mesa:src/amd/vulkan/radv_acceleration_structure.c 第 105～440 行），四个钩子照
 * Intel（mesa:src/intel/vulkan/genX_acceleration_structure.c 第 525～560 行）。
 *
 * 与 Turnip 不同处：
 *   - 子组宽取 16（PanVK 的子组宽），不是 64 或 128；
 *   - 编码、头部、更新三份管线用驱动专用的 vk_meta key，不用公共运行时的
 *     VK_META_OBJECT_KEY_LEAF 等值（那几个值归公共运行时的叶结点、莫顿码等管线，
 *     共用会取到别人的管线）；
 *   - write_buffer_cp 与 cmd_fill_buffer_addr 走内部计算写：PanVK 没有命令处理器
 *     直接写内存的报文（Turnip 的 CP_MEM_WRITE），而 vk_meta 的填充与更新入口按
 *     VkBuffer 定位、钩子只拿到设备地址，因此本文件用 nir_builder 写两份小着色器，
 *     经 device->meta 建管线，按地址读写（写法照 panvk_video_b10.c 的转换着色器）；
 *   - 更新一遍的推常量多一个 primitive_count，由本文件的 update_as 在每个几何
 *     vk_fill_geometry_data 之后填入（见 bvh/pan_build_interface.h 的 update_args）；
 *   - 兼容 UUID 由本格式的格式版本与架构号生成，不用管线缓存 UUID。
 *
 * 四个拷贝入口（克隆、压缩、序列化、反序列化）照 Turnip 的
 * mesa:src/freedreno/vulkan/tu_acceleration_structure.cc 第 484～630 行：克隆、压缩
 * 与序列化按源头部 copy_dispatch_size 的三个字间接派发，反序列化派固定组数（源是
 * 序列化缓冲，派发大小要等拷贝着色器读序列化头才知道）。与 Turnip 不同处：
 *   - 序列化头的两个 UUID 不像 Turnip 那样在派发后用命令处理器补写（PanVK 没有命
 *     令处理器写内存的报文），而是随推常量交给拷贝着色器，由调用者 0 写进头（见
 *     bvh/copy.comp）；
 *   - 派发前补一条"加速结构写 → 着色器读"的屏障，Turnip 没有这条（AMD 的拷贝用
 *     命令处理器读头部，与着色器写之间由驱动在别处同步；本驱动的拷贝读与写都在
 *     着色器里，按 Vulkan 的阶段与访问补同步）。
 *
 * 另有一个 D3D12 专用、不属于公开 Vulkan API 的入口 accel_struct_decode：把结构
 * 解码成 DXR 的工具可视化格式写进应用给的缓冲（D3D12 的拷贝模式
 * VISUALIZATION_DECODE_FOR_TOOLS，见 bvh/decode.comp）。它按架构编译，D3D12 一侧
 * 不按架构编译的录制代码经设备里的 decode_cmd 指针调它（panvk_device.h 的
 * accel_struct 一节）。
 *
 * 兼容 UUID 的生成方法与 bvh/pan_bvh.h 的 pan_bvh_compat_uuid 相同，写成常量：
 * 16 字节按 4 个 32 位字，字 0 是 0x50414e42（"PANB"），字 1 的低 16 位是
 * PAN_BVH_FORMAT_VERSION、高 16 位是 PAN_ARCH，字 2 与字 3 为 0。序列化头的前 16
 * 字节是本物理设备的 driverUUID，后 16 字节是这个常量；GetDeviceAcceleration-
 * StructureCompatibilityKHR 按这两段核对。
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* nir_builder.h 的一处缩进在 clang 下报 -Wmisleading-indentation（上游的写法，与本
 * 文件无关）；其它包含它的文件同样在包含处关掉这一条。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "compiler/nir/nir_builder.h"
#pragma clang diagnostic pop

#include "util/log.h"
#include "util/macros.h"
#include "util/ralloc.h"
#include "util/u_atomic.h"

#include "vk_alloc.h"
#include "vk_command_buffer.h"
#include "vk_common_entrypoints.h"
#include "vk_meta.h"

#include "radix_sort/common/vk/barrier.h"
#include "radix_sort/radix_sort_u64.h"

#include "panvk_acceleration_structure.h"

/* 本文件用不到 csf/panvk_cmd_buffer.h 里那两个 static 辅助函数，头文件因此在每个
 * 计算架构建一次 -Wunused-function；警告落在头文件上，在本文件包含处关掉。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_meta.h"
#pragma clang diagnostic pop

#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_meta.h"
#include "panvk_micromap.h"
#include "panvk_physical_device.h"
#include "panvk_rt_tuning.h"
#include "panvk_shader.h"

#include "bvh/pan_build_interface.h"

#if PAN_ARCH >= 10

static const uint32_t encode_spv[] = {
#include "bvh/encode.spv.h"
};

static const uint32_t header_spv[] = {
#include "bvh/header.spv.h"
};

static const uint32_t update_spv[] = {
#include "bvh/update.spv.h"
};

static const uint32_t copy_spv[] = {
#include "bvh/copy.spv.h"
};

static const uint32_t decode_spv[] = {
#include "bvh/decode.spv.h"
};

/* 编码、头部、更新、拷贝与可视化解码五份管线，加上内部计算写的四份管线在 vk_meta
 * 里的 key。PanVK 自己的三个 key 在 VK_META_OBJECT_KEY_DRIVER_OFFSET 之后 0～2，
 * 视频的 b10 转换用 +0x40、+0x41，这里接在后面。 */
#define PANVK_META_KEY_BVH_ENCODE \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x42))
#define PANVK_META_KEY_BVH_HEADER \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x43))
#define PANVK_META_KEY_BVH_UPDATE \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x44))
#define PANVK_META_KEY_BVH_ADDR_COPY \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x45))
#define PANVK_META_KEY_BVH_ADDR_FILL \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x46))
#define PANVK_META_KEY_BVH_ADDR_COPY_LAYOUT \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x47))
#define PANVK_META_KEY_BVH_ADDR_FILL_LAYOUT \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x48))
#define PANVK_META_KEY_BVH_COPY \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x49))
#define PANVK_META_KEY_BVH_DECODE \
   ((enum vk_meta_object_key_type)(VK_META_OBJECT_KEY_DRIVER_OFFSET + 0x4a))

/* 头部一遍的两个 key 取值：压缩时头部走派发（编码一遍算出的实际结点占用写在中间
 * 头部里，只有着色器读得到），不压缩时四个大小由 C 一侧按布局直接写。用法与
 * Turnip 的 HEADER_NO_DISPATCH、HEADER_USE_DISPATCH 相同。 */
enum panvk_header_key {
   PANVK_HEADER_NO_DISPATCH,
   PANVK_HEADER_USE_DISPATCH,
};

#define PANVK_META_KEY_STRUCT(name) \
   struct name {                    \
      enum vk_meta_object_key_type type; \
   }

/* 内部计算写的一份推常量布局与管线。key 只含 type 一个字段，管线按它缓存。 */
PANVK_META_KEY_STRUCT(panvk_layout_key);
PANVK_META_KEY_STRUCT(panvk_pipeline_key);

/* 下面几处按地址的读写定义在构建操作表之后，构建操作表与更新草稿区先用到它们。 */
static void panvk_as_copy_addr(VkCommandBuffer commandBuffer,
                               VkDeviceAddress dst_addr,
                               VkDeviceAddress src_addr, uint64_t size);
static void panvk_cmd_fill_buffer_addr(VkCommandBuffer commandBuffer,
                                       VkDeviceAddress addr, VkDeviceSize size,
                                       uint32_t data);

/* 首次失败写一行原因，此后只计数。多份命令缓冲共用这条消息，对象写出命令缓冲的
 * 句柄，便于在日志里与录制它的那条命令对上。录制失败已由
 * vk_command_buffer_set_error 记在命令缓冲上，提交时应用取得到错误码。大小查询
 * 是纯算术，不会失败，不走这里。 */
static void
panvk_as_log_failure(int *count, VkCommandBuffer commandBuffer,
                     const char *field, VkResult result)
{
   if (p_atomic_inc_return(count) != 1)
      return;

   mesa_loge("panvk: the acceleration structure command is not recorded "
             "(object=command buffer %p, field=%s, value=%d)",
             (void *)commandBuffer, field, (int)result);
}

/* ---------------------------------------------------------------- 构建参数 */

/* 公共构建代码的推常量。子组宽 16 与 PanVK 的子组宽相同；包围盒与根结点标志的
 * 偏移取头部结构的字段偏移。不写调试标记（emit_markers 恒假），也不按结点传播
 * 剔除标志：本驱动的遍历按叶结点与实例结点上的标志判剔除，不读 box32 的 flags。 */
static void
panvk_as_get_build_args(struct panvk_device *device,
                        struct vk_acceleration_structure_build_args *args)
{
   *args = (struct vk_acceleration_structure_build_args){
      .subgroup_size = 16,
      .bvh_bounds_offset = offsetof(struct pan_accel_struct_header, aabb),
      .root_flags_offset = offsetof(struct pan_accel_struct_header, root_flags),
      .propagate_cull_flags = false,
      .emit_markers = false,
      .radix_sort = device->accel_struct.radix_sort,
   };
}

/* 取构建描述里第 i 份几何。pGeometries 与 ppGeometries 只有一个非空。 */
static const VkAccelerationStructureGeometryKHR *
panvk_as_geometry(const VkAccelerationStructureBuildGeometryInfoKHR *build_info,
                  uint32_t index)
{
   return build_info->pGeometries ? &build_info->pGeometries[index]
                                  : build_info->ppGeometries[index];
}

/* 三角形几何的 pNext 里的 VkAccelerationStructureTrianglesOpacityMicromapEXT，
 * 没有时返回 NULL。链表的每一项都按 VkBaseInStructure 走，不按两种结构各自的
 * 类型强转，避免读到别的 pNext 结构的字段。 */
static const VkAccelerationStructureTrianglesOpacityMicromapEXT *
panvk_as_omm_link(const VkAccelerationStructureGeometryKHR *geometry)
{
   const VkBaseInStructure *next;

   if (geometry->geometryType != VK_GEOMETRY_TYPE_TRIANGLES_KHR)
      return NULL;

   next = (const VkBaseInStructure *)geometry->geometry.triangles.pNext;
   while (next != NULL) {
      if (next->sType ==
          VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT)
         return (const VkAccelerationStructureTrianglesOpacityMicromapEXT *)next;
      next = next->pNext;
   }

   return NULL;
}

/* 有没有任何一份几何带 OMM 链接。判定只看 pNext 里的
 * VkAccelerationStructureTrianglesOpacityMicromapEXT，与 micromap 是否为
 * VK_NULL_HANDLE 无关：只用特殊下标的几何也带链接，链接表必须有这一项。 */
static bool
panvk_as_has_omm_linkage(
   const VkAccelerationStructureBuildGeometryInfoKHR *build_info)
{
   for (uint32_t i = 0; i < build_info->geometryCount; i++) {
      if (panvk_as_omm_link(panvk_as_geometry(build_info, i)) != NULL)
         return true;
   }

   return false;
}

/* 带 OMM 链接的几何份数。工具可视化解码按它给每份这样的几何多留 80 字节（两段
 * 描述），与解码着色器读链接表数出来的一样（bvh/decode.comp 的 omm_link_count
 * 读结构的链接表，这里读构建描述，判据同为 pNext 里有没有
 * VkAccelerationStructureTrianglesOpacityMicromapEXT）。 */
static uint32_t
panvk_as_omm_link_count(
   const VkAccelerationStructureBuildGeometryInfoKHR *build_info)
{
   uint32_t count = 0;

   for (uint32_t i = 0; i < build_info->geometryCount; i++) {
      if (panvk_as_omm_link(panvk_as_geometry(build_info, i)) != NULL)
         count++;
   }

   return count;
}

/* 链接输入的下标格式（Vulkan 一侧的回落值）。Vulkan 的 OMM 下标允许 UINT8
 * （KHR_index_type_uint8 或 1.4 起）、UINT16、UINT32 与 NONE；没有下标缓冲（地址
 * 为 0）按 1:1 映射。 */
static uint32_t
panvk_as_omm_index_type_format(VkIndexType index_type, bool has_buffer)
{
   if (!has_buffer)
      return PAN_OMM_INDEX_NONE;

   switch (index_type) {
   case VK_INDEX_TYPE_UINT8:
      return PAN_OMM_INDEX_U8;
   case VK_INDEX_TYPE_UINT16:
      return PAN_OMM_INDEX_U16;
   case VK_INDEX_TYPE_UINT32:
      return PAN_OMM_INDEX_U32;
   default:
      return PAN_OMM_INDEX_NONE;
   }
}

/* 一条 OMM 链接要的两项：OMM 数组的设备地址与逐三角形的索引格式（链接输入表与
 * 链接表都按它填，遍历时按后者的地址读微贴图）。
 *
 * 两项先按 Vulkan 的结构算回落值——地址是 micromap 句柄的设备地址（VK_NULL_HANDLE
 * 给 0），格式由 indexType 与索引缓冲地址反推；pNext 链上有本驱动私有的
 * panvk_omm_link_address（panvk_micromap.h，D3D12 的内部路径按地址交 OMM 数组、
 * 没有 VkMicromapEXT 对象）时以它为准：那边还有 Vulkan 的枚举表达不了的两项——
 * 无索引缓冲的 1:1 映射与 R8_UINT。私有结构的 index_format 越过 0～3 时（构造它的
 * 一层已核对，这里是防御）按无索引处理，不让越界的格式进编码一遍。 */
static void
panvk_as_omm_array(const VkAccelerationStructureTrianglesOpacityMicromapEXT *omm,
                   uint64_t *array_address, uint32_t *index_format)
{
   uint32_t format;

   panvk_omm_link_resolve(
      omm->pNext, panvk_per_arch(micromap_get_va)(omm->micromap),
      panvk_as_omm_index_type_format(omm->indexType,
                                     omm->indexBuffer.deviceAddress != 0),
      array_address, &format);

   *index_format = format <= PAN_OMM_INDEX_U32 ? format : PAN_OMM_INDEX_NONE;
}

/* 填构建输入的 OMM 链接表（编码一遍与更新一遍读它）。每份几何一项，没有链接的
 * 项全 0。 */
static void
panvk_as_fill_omm_inputs(
   const VkAccelerationStructureBuildGeometryInfoKHR *build_info,
   struct pan_accel_struct_omm_input *inputs)
{
   for (uint32_t i = 0; i < build_info->geometryCount; i++) {
      const VkAccelerationStructureGeometryKHR *geometry =
         panvk_as_geometry(build_info, i);
      const VkAccelerationStructureTrianglesOpacityMicromapEXT *omm =
         panvk_as_omm_link(geometry);
      uint64_t array_address = 0;
      uint32_t index_format = PAN_OMM_INDEX_NONE;

      inputs[i] = (struct pan_accel_struct_omm_input){0};
      if (omm == NULL)
         continue;

      panvk_as_omm_array(omm, &array_address, &index_format);

      inputs[i].index_buffer = omm->indexBuffer.deviceAddress;
      inputs[i].index_stride = (uint32_t)omm->indexStride;
      inputs[i].index_format = index_format;
      inputs[i].base_triangle = omm->baseTriangle;
      inputs[i].micromap_addr = array_address;
      inputs[i].flags = PAN_OMM_INPUT_LINKED;
   }
}

/* 填结构里的 OMM 链接表（遍历时按几何号查 OMM 数组的地址）。每份几何一项，
 * 没有链接的项地址与标志都是 0。 */
static void
panvk_as_fill_omm_links(
   const VkAccelerationStructureBuildGeometryInfoKHR *build_info,
   struct pan_accel_struct_omm_link *links)
{
   for (uint32_t i = 0; i < build_info->geometryCount; i++) {
      const VkAccelerationStructureGeometryKHR *geometry =
         panvk_as_geometry(build_info, i);
      const VkAccelerationStructureTrianglesOpacityMicromapEXT *omm =
         panvk_as_omm_link(geometry);
      uint64_t array_address = 0;
      uint32_t index_format = PAN_OMM_INDEX_NONE;

      links[i] = (struct pan_accel_struct_omm_link){0};
      if (omm == NULL)
         continue;

      panvk_as_omm_array(omm, &array_address, &index_format);

      links[i].omm_addr = array_address;
      links[i].flags = PAN_OMM_LINK_LINKED |
         (index_format << PAN_OMM_LINK_INDEX_FORMAT_SHIFT);
   }
}

/* 构建与更新两处的布局：带 OMM 链接时在几何描述表之后放 OMM 链接表。 */
static void
panvk_as_layout_for_build(VkGeometryTypeKHR geometry_type,
                          uint32_t geometry_count, uint32_t leaf_count,
                          bool has_omm, struct pan_bvh_layout *layout)
{
   pan_bvh_layout(geometry_type, geometry_count, leaf_count, has_omm, layout);
}

/* 更新草稿区里内部结点就绪计数之后的 OMM 链接输入表起点，按 8 字节对齐。 */
static uint64_t
panvk_as_update_ready_size(const struct vk_acceleration_structure_build_state *state)
{
   return pan_bvh_update_omm_input_offset(state->leaf_node_count);
}

/* 第一次构建时建基数排序，之后复用。照 Turnip 的 init_radix_sort：先无锁读一次，
 * 没有时加锁再建。配置与理由见 panvk_acceleration_structure.h 的
 * panvk_as_radix_sort_config；大小查询不调这里（见 GetAccelerationStructure-
 * BuildSizesKHR）。 */
static VkResult
panvk_as_init_radix_sort(struct panvk_device *device)
{
   if (device->accel_struct.radix_sort != NULL)
      return VK_SUCCESS;

   const struct radix_sort_vk_target_config config =
      panvk_as_radix_sort_config();

   simple_mtx_lock(&device->accel_struct.lock);
   if (device->accel_struct.radix_sort == NULL) {
      device->accel_struct.radix_sort =
         vk_create_radix_sort_u64(vk_device_to_handle(&device->vk),
                                  &device->vk.alloc, VK_NULL_HANDLE, config);
   }
   simple_mtx_unlock(&device->accel_struct.lock);

   return device->accel_struct.radix_sort != NULL ? VK_SUCCESS
                                                  : VK_ERROR_OUT_OF_HOST_MEMORY;
}

/* ---------------------------------------------------------------- 构建操作表 */

static VkDeviceSize
panvk_as_get_as_size(VkDevice _device,
                     const struct vk_acceleration_structure_build_state *state)
{
   struct pan_bvh_layout layout;

   panvk_as_layout_for_build(vk_get_as_geometry_type(state->build_info),
                             state->build_info->geometryCount,
                             state->leaf_node_count,
                             panvk_as_has_omm_linkage(state->build_info),
                             &layout);
   return layout.size;
}

/* 编码草稿区里的 OMM 链接输入表：每份几何一项，编码一遍按几何号查。表接在公共
 * 运行时给编码一遍的草稿区起点（中间头部之后），只在有几何带 OMM 链接时占用。 */
static VkDeviceSize
panvk_as_get_encode_scratch_size(
   VkDevice _device, const struct vk_acceleration_structure_build_state *state)
{
   (void)_device;

   if (!panvk_as_has_omm_linkage(state->build_info))
      return 0;

   return (VkDeviceSize)sizeof(struct pan_accel_struct_omm_input) *
      state->build_info->geometryCount;
}

/* 公共运行时先按构建标志与叶数选拓扑，随后调本钩子。本钩子照起点写头部两遍的
 * key 与原地更新位，另按 RK_VK_RT_BUILD 改写拓扑（设计第 7 条）：
 * panvk_as_pick_build_type 只在旋钮明确指定、且不是更新模式、叶数大于 4 时返回一种
 * 拓扑，其余返回 PANVK_RT_BUILD_AUTO（保留公共运行时的选择）。钩子在草稿区布局
 * 之前调用，改写后的类型随之按 PLOC/LBVH/HPLOC 算草稿大小（公共运行时的第
 * 130～151、182～187 行）。预建大小查询与实际构建都走这里，两处取同一个值。 */
static void
panvk_as_get_build_config(VkDevice _device,
                          struct vk_acceleration_structure_build_state *state)
{
   state->config.encode_key[1] =
      (state->build_info->flags &
       VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR)
         ? PANVK_HEADER_USE_DISPATCH
         : PANVK_HEADER_NO_DISPATCH;

   /* 更新一遍的两处 OMM 决定（特化常量的位、要不要写输入表）与三角叶结点的两个字
    * 怎么处理都由这一份计划给出，见 panvk_acceleration_structure.h 的
    * panvk_as_get_update_omm_plan。 */
   const struct panvk_as_update_omm_plan omm_plan = panvk_as_get_update_omm_plan(
      panvk_as_has_omm_linkage(state->build_info),
      (state->build_info->flags &
       VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_OPACITY_MICROMAP_UPDATE_BIT_EXT) != 0,
      state->build_info->srcAccelerationStructure ==
         state->build_info->dstAccelerationStructure);

   state->config.update_key[0] = omm_plan.key;

   const bool is_top_level =
      state->build_info->type == VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
   const bool is_update =
      state->config.internal_type == VK_INTERNAL_BUILD_TYPE_UPDATE;

   /* 编码一遍的驱动自定义位：RK_VK_RT_BOX16 为 1、结构不带 ALLOW_UPDATE 且不是更新
    * 模式时打开 box16。更新一遍只改写 box32 的坐标（bvh/update.comp），带
    * ALLOW_UPDATE 的结构因此整棵都按 box32 编；预建大小查询与实际构建都走这里，
    * 两处取同一个编码变体。 */
   const bool box16_enabled =
      panvk_rt_tuning_get()->box16 != 0 &&
      !(state->build_info->flags &
        VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR) &&
      !is_update;
   state->config.encode_key[0] =
      box16_enabled ? PAN_BUILD_FLAG_USE_BOX16 : 0;

   const enum panvk_rt_build_type picked = panvk_as_pick_build_type(
      is_top_level, state->build_info->flags, state->leaf_node_count, is_update,
      panvk_rt_tuning_get());

   switch (picked) {
   case PANVK_RT_BUILD_LBVH:
      state->config.internal_type = VK_INTERNAL_BUILD_TYPE_LBVH;
      break;
   case PANVK_RT_BUILD_PLOC:
      state->config.internal_type = VK_INTERNAL_BUILD_TYPE_PLOC;
      break;
   case PANVK_RT_BUILD_HPLOC:
      state->config.internal_type = VK_INTERNAL_BUILD_TYPE_HPLOC;
      break;
   default:
      /* PANVK_RT_BUILD_AUTO：保留公共运行时的选择 */
      break;
   }
}

/* 取一份构建管线。公共运行时的 vk_get_bvh_build_pipeline_spv 按 key 缓存管线与
 * 管线布局，推常量布局的字节数由调用方给。 */
static VkResult
panvk_as_get_pipeline(struct panvk_device *device,
                      enum vk_meta_object_key_type key,
                      const uint32_t *spv, uint32_t spv_size,
                      uint32_t push_constant_size, uint32_t flags,
                      VkPipeline *pipeline)
{
   struct vk_acceleration_structure_build_args args;

   panvk_as_get_build_args(device, &args);

   return vk_get_bvh_build_pipeline_spv(&device->vk, &device->meta, key, spv,
                                        spv_size, push_constant_size, &args,
                                        flags, pipeline,
                                        false /* unaligned_dispatch */);
}

static VkResult
panvk_as_encode_bind_pipeline(
   VkCommandBuffer commandBuffer,
   const struct vk_acceleration_structure_build_state *state)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   static int failures;
   VkPipeline pipeline;
   VkResult result =
      panvk_as_get_pipeline(device, PANVK_META_KEY_BVH_ENCODE, encode_spv,
                            sizeof(encode_spv), sizeof(struct encode_args),
                            state->config.encode_key[0], &pipeline);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "encode pipeline",
                           result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return result;
   }

   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
   return VK_SUCCESS;
}

/* 编码一遍：一个调用者编一个叶结点，内部结点倒着编码。派发按编码着色器的组大小
 * 64 向上取整，着色器自己按 leaf_node_count 与 ir_internal_node_count 判越界。
 * 至少派一组：叶结点为 0 时根结点仍要写。 */
static void
panvk_as_encode(VkCommandBuffer commandBuffer,
                const struct vk_acceleration_structure_build_state *state)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   VK_FROM_HANDLE(vk_acceleration_structure, dst,
                  state->build_info->dstAccelerationStructure);
   const VkGeometryTypeKHR geometry_type =
      vk_get_as_geometry_type(state->build_info);
   const bool has_omm = panvk_as_has_omm_linkage(state->build_info);
   struct pan_bvh_layout layout;
   VkPipeline pipeline;
   VkPipelineLayout pipeline_layout;
   VkResult result;
   static int failures;

   panvk_as_layout_for_build(geometry_type, state->build_info->geometryCount,
                             state->leaf_node_count, has_omm, &layout);

   result = vk_get_bvh_build_pipeline_layout(&device->vk, &device->meta,
                                             sizeof(struct encode_args),
                                             &pipeline_layout);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "encode pipeline layout",
                           result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return;
   }

   result = panvk_as_get_pipeline(device, PANVK_META_KEY_BVH_ENCODE, encode_spv,
                                 sizeof(encode_spv), sizeof(struct encode_args),
                                 state->config.encode_key[0], &pipeline);
   if (result != VK_SUCCESS)
      return;

   const VkDeviceAddress ir_header_addr =
      state->build_info->scratchData.deviceAddress + state->scratch.header_offset;

   /* OMM 链接输入表放在编码草稿区的起点（中间头部之后），编码一遍按几何号查。
    * 公共运行时已把这张表的大小算进编码草稿区（get_encode_scratch_size）。 */
   VkDeviceAddress omm_inputs_addr = 0;
   if (has_omm) {
      const uint32_t omm_inputs_size =
         (uint32_t)(sizeof(struct pan_accel_struct_omm_input) *
                    state->build_info->geometryCount);
      struct pan_accel_struct_omm_input *inputs =
         vk_alloc(&device->vk.alloc, omm_inputs_size, 8,
                  VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);

      if (inputs == NULL) {
         panvk_as_log_failure(&failures, commandBuffer, "omm input table",
                              VK_ERROR_OUT_OF_HOST_MEMORY);
         vk_command_buffer_set_error(&cmdbuf->vk, VK_ERROR_OUT_OF_HOST_MEMORY);
         return;
      }

      panvk_as_fill_omm_inputs(state->build_info, inputs);
      omm_inputs_addr = ir_header_addr + sizeof(struct vk_ir_header);
      assert((omm_inputs_addr & 7) == 0);
      device->vk.write_buffer_cp(commandBuffer, omm_inputs_addr, inputs,
                                 omm_inputs_size);
      vk_free(&device->vk.alloc, inputs);
   }

   /* 中间头部的 dst_node_offset 是编码一遍分配内部儿子结点的计数器，起点是第一个
    * 内部结点（根结点与叶结点之后）相对 bvh_offset 的偏移；头部一遍再用它的终值
    * 算压缩后大小。公共运行时写中间头部时它是 0，由驱动在编码前写起点，照 RADV
    * 的 radv_encode_as。不写时第一个内部儿子落在偏移 0，盖掉根结点。
    * write_buffer_cp 是一次计算拷贝，会换掉绑定的管线，因此之后加计算之间的屏障
    * 并重新绑定编码管线。 */
   uint32_t dst_node_start = (uint32_t)(layout.internal_offset - layout.bvh_offset);

   device->vk.write_buffer_cp(
      commandBuffer, ir_header_addr + offsetof(struct vk_ir_header, dst_node_offset),
      &dst_node_start, sizeof(dst_node_start));
   vk_barrier_compute_w_to_compute_r(commandBuffer);

   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);

   const struct encode_args args = {
      .intermediate_bvh = state->build_info->scratchData.deviceAddress +
                          state->scratch.ir_offset,
      .output_bvh = vk_acceleration_structure_get_va(dst) + layout.bvh_offset,
      .header = ir_header_addr,
      .output_bvh_offset = layout.bvh_offset,
      .leaf_node_count = state->leaf_node_count,
      .geometry_type = geometry_type,
      .omm_inputs = omm_inputs_addr,
   };

   device->vk.dispatch_table.CmdPushConstants(
      commandBuffer, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
      sizeof(args), &args);
   device->vk.dispatch_table.CmdDispatch(
      commandBuffer, DIV_ROUND_UP(MAX2(state->leaf_node_count, 1), 64), 1, 1);
}

static VkResult
panvk_as_header_bind_pipeline(
   VkCommandBuffer commandBuffer,
   const struct vk_acceleration_structure_build_state *state)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   static int failures;

   if (state->config.encode_key[1] != PANVK_HEADER_USE_DISPATCH)
      return VK_SUCCESS;

   /* 头部一遍读编码一遍写在中间头部里的结点占用，先等编码一遍写完。 */
   vk_barrier_compute_w_to_compute_r(commandBuffer);

   VkPipeline pipeline;
   VkResult result =
      panvk_as_get_pipeline(device, PANVK_META_KEY_BVH_HEADER, header_spv,
                            sizeof(header_spv), sizeof(struct header_args), 0,
                            &pipeline);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "header pipeline",
                           result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return result;
   }

   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
   return VK_SUCCESS;
}

/* 头部一遍与 C 一侧的头部字段，以及底层结构的几何表。
 *
 * 头部的字段次序是 bvh_offset、root_flags、aabb、compacted_size、serialization_
 * size、copy_dispatch_size、internal_node_end、size、geometry_type、geometry_count、
 * instance_offset、instance_count、build_flags、d3d12_current_size、
 * tools_decoded_size；bvh_offset、root_flags 与包围盒由编码一遍写，internal_node_end
 * 由下面编码之后的四字节拷贝写，都不在这里写。
 *
 * 压缩时头部走派发：header.comp 写 compacted_size、serialization_size、
 * copy_dispatch_size、size 与 instance_count，C 一侧补 geometry_type、
 * geometry_count、instance_offset、build_flags、d3d12_current_size 与
 * tools_decoded_size。不压缩时 C 一侧从 compacted_size 起写到头尾，共十一个字段，
 * 与 Turnip 的 HEADER_NO_DISPATCH 一条相同。
 *
 * 几何表紧跟在头部之后，只在底层结构上写；OMM 链接表紧跟在几何表之后，只在有
 * 几何带 OMM 链接时写。几何表、链接表与头部各字段的写互不重叠，因此三者之间
 * 不需要屏障；末尾的四字节拷贝要读编码一遍写下的中间头部，前面加一条计算之间
 * 的屏障。 */
static void
panvk_as_header(VkCommandBuffer commandBuffer,
                const struct vk_acceleration_structure_build_state *state)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   VK_FROM_HANDLE(vk_acceleration_structure, dst,
                  state->build_info->dstAccelerationStructure);
   const VkGeometryTypeKHR geometry_type =
      vk_get_as_geometry_type(state->build_info);
   const VkDeviceAddress dst_va = vk_acceleration_structure_get_va(dst);
   const uint32_t instance_count =
      geometry_type == VK_GEOMETRY_TYPE_INSTANCES_KHR ? state->leaf_node_count : 0;
   const bool has_omm = panvk_as_has_omm_linkage(state->build_info);
   struct pan_bvh_layout layout;
   static int failures;

   panvk_as_layout_for_build(geometry_type, state->build_info->geometryCount,
                             state->leaf_node_count, has_omm, &layout);

   if (state->config.encode_key[1] == PANVK_HEADER_USE_DISPATCH) {
      VkPipeline pipeline;
      VkPipelineLayout pipeline_layout;

      VkResult result = vk_get_bvh_build_pipeline_layout(
         &device->vk, &device->meta, sizeof(struct header_args),
         &pipeline_layout);
      if (result != VK_SUCCESS) {
         panvk_as_log_failure(&failures, commandBuffer,
                              "header pipeline layout", result);
         vk_command_buffer_set_error(&cmdbuf->vk, result);
         return;
      }

      result = panvk_as_get_pipeline(device, PANVK_META_KEY_BVH_HEADER,
                                     header_spv, sizeof(header_spv),
                                     sizeof(struct header_args), 0, &pipeline);
      if (result != VK_SUCCESS)
         return;

      const struct header_args args = {
         .src = state->build_info->scratchData.deviceAddress +
                state->scratch.header_offset,
         .dst = dst_va,
         .bvh_offset = layout.bvh_offset,
         .instance_count = instance_count,
         /* 序列化大小要多算后记：引用 OMM 的底层结构是一个块（16 + 8·几何数），
          * 顶层结构是底层指针数组（8·实例数）。没有几何带 OMM 链接时写 0。 */
         .omm_geometry_count = has_omm ? state->build_info->geometryCount : 0,
      };

      /* 同一批的上一个结构在下面用 write_buffer_cp（计算拷贝）写过头部字段，绑定
       * 的已是拷贝管线；每个结构派发前重新绑定头部管线。 */
      device->vk.dispatch_table.CmdBindPipeline(
         commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
      device->vk.dispatch_table.CmdPushConstants(
         commandBuffer, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
         sizeof(args), &args);
      device->vk.dispatch_table.CmdDispatch(commandBuffer, 1, 1, 1);
   }

   struct pan_accel_struct_header header = {0};

   header.geometry_type = geometry_type;
   header.geometry_count = state->build_info->geometryCount;
   /* 底层结构里这个字段存 OMM 链接表的偏移（0 表示没有），顶层结构仍是实例数组
    * 的起点。 */
   header.instance_offset =
      geometry_type == VK_GEOMETRY_TYPE_INSTANCES_KHR ? layout.leaf_offset
      : has_omm ? layout.omm_table_offset
      : 0;
   header.build_flags = state->build_info->flags;
   /* D3D12 的当前大小：没有压缩过的结构报预建大小（见 pan_bvh.h 的字段注释）。
    * 布局函数的 size 就是预建信息报的结果大小，带不带 ALLOW_COMPACTION 都写它。 */
   header.d3d12_current_size = (uint32_t)layout.size;
   /* 工具可视化的解码大小：底层的图元数与顶层的实例个数都是叶结点数（含未启用
    * 的），底层的几何份数取构建描述里的份数，顶层没有几何表。带 OMM 链接的三角形
    * 几何各多 80 字节（两段描述，见 panvk_as_tools_decoded_size）。 */
   header.tools_decoded_size = panvk_as_tools_decoded_size(
      geometry_type, state->build_info->geometryCount, state->leaf_node_count,
      geometry_type == VK_GEOMETRY_TYPE_TRIANGLES_KHR
         ? panvk_as_omm_link_count(state->build_info)
         : 0);

   if (state->config.encode_key[1] != PANVK_HEADER_USE_DISPATCH) {
      header.compacted_size = layout.size;
      header.copy_dispatch_size[0] = DIV_ROUND_UP(layout.size, 16 * 64);
      header.copy_dispatch_size[1] = 1;
      header.copy_dispatch_size[2] = 1;
      header.serialization_size =
         layout.size + pan_bvh_serialization_extra(
                          has_omm, state->build_info->geometryCount, instance_count);
      header.size = layout.size;
      header.instance_count = instance_count;
   }

   if (state->config.encode_key[1] == PANVK_HEADER_USE_DISPATCH) {
      /* 两段：几何类型、几何个数、实例起点，再从构建标志到头尾（含 D3D12 的当前
       * 大小）。从 compacted_size 起的四个大小与 instance_count 归头部一遍写，这里
       * 不覆盖。 */
      const size_t geometry_base =
         offsetof(struct pan_accel_struct_header, geometry_type);
      const size_t instance_count_base =
         offsetof(struct pan_accel_struct_header, instance_count);
      const size_t flags_base =
         offsetof(struct pan_accel_struct_header, build_flags);

      device->vk.write_buffer_cp(
         commandBuffer, dst_va + geometry_base,
         (uint8_t *)&header + geometry_base,
         instance_count_base - geometry_base);
      device->vk.write_buffer_cp(commandBuffer, dst_va + flags_base,
                                 (uint8_t *)&header + flags_base,
                                 sizeof(header) - flags_base);
   } else {
      /* 非压缩：压缩后大小、序列化大小、拷贝派发大小、结构本体大小、几何类型与
       * 个数、实例起点与个数、构建标志。前两项在 copy_dispatch_size 之前，起点取
       * compacted_size。internal_node_end 也在这一段之内，这里写 0，终值由下面编码
       * 之后的四字节拷贝写入。 */
      const size_t base =
         offsetof(struct pan_accel_struct_header, compacted_size);

      device->vk.write_buffer_cp(commandBuffer, dst_va + base,
                                 (uint8_t *)&header + base,
                                 sizeof(header) - base);
   }

   /* 几何表：底层结构的头部之后一份几何一项，顶层结构没有表。 */
   const uint64_t geometry_info_size = panvk_as_geometry_info_size(
      geometry_type, state->build_info->geometryCount);
   if (geometry_info_size > 0) {
      struct pan_accel_struct_geometry_info *info =
         vk_alloc(&device->vk.alloc, geometry_info_size, 8,
                  VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
      if (info == NULL) {
         panvk_as_log_failure(&failures, commandBuffer, "geometry info array",
                              VK_ERROR_OUT_OF_HOST_MEMORY);
         vk_command_buffer_set_error(&cmdbuf->vk, VK_ERROR_OUT_OF_HOST_MEMORY);
         return;
      }

      uint32_t primitive_base = 0;
      for (uint32_t i = 0; i < state->build_info->geometryCount; i++) {
         const VkAccelerationStructureGeometryKHR *geom =
            state->build_info->pGeometries ? &state->build_info->pGeometries[i]
                                           : state->build_info->ppGeometries[i];
         const uint32_t primitive_count =
            state->build_range_infos[i].primitiveCount;

         info[i] = (struct pan_accel_struct_geometry_info){
            .primitive_count = primitive_count,
            .flags = geom->flags,
            .type = geom->geometryType,
            .primitive_base = primitive_base,
         };
         primitive_base += primitive_count;
      }

      device->vk.write_buffer_cp(commandBuffer,
                                 dst_va + layout.geometry_info_offset, info,
                                 (uint32_t)geometry_info_size);
      vk_free(&device->vk.alloc, info);
   }

   /* OMM 链接表：几何表之后每份几何一项，只在有几何带 OMM 链接时写。表项记录
    * OMM 数组的设备地址，遍历时按几何号查；没有链接的项写 0。 */
   if (has_omm) {
      const uint32_t links_size =
         (uint32_t)pan_bvh_omm_table_size(state->build_info->geometryCount);
      struct pan_accel_struct_omm_link *links =
         vk_alloc(&device->vk.alloc, links_size, 8,
                  VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);

      if (links == NULL) {
         panvk_as_log_failure(&failures, commandBuffer, "omm link table",
                              VK_ERROR_OUT_OF_HOST_MEMORY);
         vk_command_buffer_set_error(&cmdbuf->vk, VK_ERROR_OUT_OF_HOST_MEMORY);
         return;
      }

      panvk_as_fill_omm_links(state->build_info, links);
      device->vk.write_buffer_cp(commandBuffer, dst_va + layout.omm_table_offset,
                                 links, links_size);
      vk_free(&device->vk.alloc, links);
   }

   /* 内部结点的终点：编码一遍把中间头部的 dst_node_offset 从第一个内部结点起累加
    * 每个儿子结点，终值就是已用的内部结点区间长度，相对 bvh_offset。C 一侧看不到
    * 它的值，编码之后用一次四字节的计算拷贝拷进来；头部走派发时同样由这一次拷贝
    * 写。拷贝要读中间头部，前面加一条计算之间的屏障（非压缩一支此前没有屏障），
    * 这条屏障同时把上面写头部与几何表的计算写排在拷贝之前。 */
   vk_barrier_compute_w_to_compute_r(commandBuffer);
   panvk_as_copy_addr(
      commandBuffer, dst_va + offsetof(struct pan_accel_struct_header,
                                      internal_node_end),
      state->build_info->scratchData.deviceAddress + state->scratch.header_offset +
         offsetof(struct vk_ir_header, dst_node_offset),
      sizeof(uint32_t));
}

static VkDeviceSize
panvk_as_get_update_scratch_size(
   VkDevice _device, const struct vk_acceleration_structure_build_state *state)
{
   VkDeviceSize size = panvk_as_update_ready_size(state);

   if (panvk_as_has_omm_linkage(state->build_info))
      size += (VkDeviceSize)sizeof(struct pan_accel_struct_omm_input) *
              state->build_info->geometryCount;

   return size;
}

/* 更新草稿区：内部结点的就绪计数清零。走按地址填充，填充入口自带一次计算之间的
 * 屏障。 */
static void
panvk_as_init_update_scratch(
   VkCommandBuffer commandBuffer,
   const struct vk_acceleration_structure_build_state *state)
{
   const uint32_t count =
      PAN_UPDATE_INTERNAL_NODE_COUNT(state->leaf_node_count);

   panvk_cmd_fill_buffer_addr(
      commandBuffer,
      state->build_info->scratchData.deviceAddress +
         PAN_UPDATE_READY_COUNT_OFFSET,
      sizeof(uint32_t) * count, 0);
}

static void
panvk_as_update_bind_pipeline(
   VkCommandBuffer commandBuffer,
   const struct vk_acceleration_structure_build_state *state,
   bool flushed_cp_after_init_update_scratch,
   bool flushed_compute_after_init_update_scratch)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   static int failures;

   (void)flushed_cp_after_init_update_scratch;

   /* 草稿区由内部计算写清零，它与更新着色器都是计算作业，要一次计算之间的屏障；
    * 同一批里前面跑过构建的，公共运行时已加过。 */
   if (!flushed_compute_after_init_update_scratch)
      vk_barrier_compute_w_to_compute_r(commandBuffer);

   VkPipeline pipeline;
   VkResult result = panvk_as_get_pipeline(
      device, PANVK_META_KEY_BVH_UPDATE, update_spv, sizeof(update_spv),
      sizeof(struct update_args), state->config.update_key[0], &pipeline);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "update pipeline",
                           result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return;
   }

   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
}

/* 更新一遍：按几何分次派发，每次的调用者数是该几何的图元数；着色器按
 * primitive_count 判越界（派发只能派整工作组，向上取整到 64 的倍数）。异地更新
 * 时先把头部、几何表、OMM 链接表与父链接从源搬到目标，搬完加一次计算之间的
 * 屏障。带 VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_OPACITY_MICROMAP_UPDATE_BIT_EXT
 * 时另按新的 OMM 链接输入重写下标与链接表；不带时叶结点的两个字只在异地更新里从
 * 源带过来（原地更新时它们在位，一个字也不读写，见 omm_plan）。推常量的
 * primitive_count 在 vk_fill_geometry_data 之后填。 */
static void
panvk_as_update(VkCommandBuffer commandBuffer,
                const struct vk_acceleration_structure_build_state *state)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   VK_FROM_HANDLE(vk_acceleration_structure, src,
                  state->build_info->srcAccelerationStructure);
   VK_FROM_HANDLE(vk_acceleration_structure, dst,
                  state->build_info->dstAccelerationStructure);
   const VkDeviceAddress src_va = vk_acceleration_structure_get_va(src);
   const VkDeviceAddress dst_va = vk_acceleration_structure_get_va(dst);
   const bool has_omm = panvk_as_has_omm_linkage(state->build_info);
   const struct panvk_as_update_omm_plan omm_plan = panvk_as_get_update_omm_plan(
      has_omm,
      (state->build_info->flags &
       VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_OPACITY_MICROMAP_UPDATE_BIT_EXT) != 0,
      state->build_info->srcAccelerationStructure ==
         state->build_info->dstAccelerationStructure);
   struct pan_bvh_layout layout;
   VkPipeline pipeline;
   VkPipelineLayout pipeline_layout;
   VkResult result;
   static int failures;

   panvk_as_layout_for_build(vk_get_as_geometry_type(state->build_info),
                             state->build_info->geometryCount,
                             state->leaf_node_count, has_omm, &layout);

   result = vk_get_bvh_build_pipeline_layout(&device->vk, &device->meta,
                                             sizeof(struct update_args),
                                             &pipeline_layout);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "update pipeline layout",
                           result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return;
   }

   result = panvk_as_get_pipeline(
      device, PANVK_META_KEY_BVH_UPDATE, update_spv, sizeof(update_spv),
      sizeof(struct update_args), state->config.update_key[0], &pipeline);
   if (result != VK_SUCCESS)
      return;

   VkDeviceAddress omm_inputs_addr = 0;
   if (omm_plan.write_inputs) {
      const uint32_t omm_inputs_size =
         (uint32_t)(sizeof(struct pan_accel_struct_omm_input) *
                    state->build_info->geometryCount);
      struct pan_accel_struct_omm_input *inputs =
         vk_alloc(&device->vk.alloc, omm_inputs_size, 8,
                  VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);

      if (inputs == NULL) {
         panvk_as_log_failure(&failures, commandBuffer, "omm input table",
                              VK_ERROR_OUT_OF_HOST_MEMORY);
         vk_command_buffer_set_error(&cmdbuf->vk, VK_ERROR_OUT_OF_HOST_MEMORY);
         return;
      }

      panvk_as_fill_omm_inputs(state->build_info, inputs);
      omm_inputs_addr = state->build_info->scratchData.deviceAddress +
                        panvk_as_update_ready_size(state);
      assert((omm_inputs_addr & 7) == 0);
      device->vk.write_buffer_cp(commandBuffer, omm_inputs_addr, inputs,
                                 omm_inputs_size);
      vk_free(&device->vk.alloc, inputs);
   }

   if (src != dst) {
      /* 头部、几何表、OMM 链接表与父链接，四者都在 bvh_offset 之前：头部的
       * internal_node_end 与 tools_decoded_size、几何表与链接表都随这一段原样带到
       * 目标。 */
      panvk_as_copy_addr(commandBuffer, dst_va, src_va, layout.bvh_offset);
   }

   if (omm_plan.write_inputs) {
      /* 链接表按新的 OMM 链接输入重写；表的地址不变，遍历随即看到新的 OMM 数组。 */
      const uint32_t links_size =
         (uint32_t)pan_bvh_omm_table_size(state->build_info->geometryCount);
      struct pan_accel_struct_omm_link *links =
         vk_alloc(&device->vk.alloc, links_size, 8,
                  VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);

      if (links == NULL) {
         panvk_as_log_failure(&failures, commandBuffer, "omm link table",
                              VK_ERROR_OUT_OF_HOST_MEMORY);
         vk_command_buffer_set_error(&cmdbuf->vk, VK_ERROR_OUT_OF_HOST_MEMORY);
         return;
      }

      panvk_as_fill_omm_links(state->build_info, links);
      device->vk.write_buffer_cp(commandBuffer, dst_va + layout.omm_table_offset,
                                 links, links_size);
      vk_free(&device->vk.alloc, links);
   }

   /* 上面的拷贝与写都是计算作业，更新着色器要读它们。 */
   if (src != dst || omm_plan.write_inputs)
      vk_barrier_compute_w_to_compute_r(commandBuffer);

   /* 异地更新的拷贝换掉了绑定的管线；同一批的前一个结构也可能是异地更新。派发
    * 前一律重新绑定更新管线。 */
   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);

   uint32_t first_id = 0;
   for (uint32_t i = 0; i < state->build_info->geometryCount; i++) {
      const VkAccelerationStructureGeometryKHR *geom =
         panvk_as_geometry(state->build_info, i);
      const VkAccelerationStructureBuildRangeInfoKHR *range_info =
         &state->build_range_infos[i];

      struct update_args args = {
         .src = src_va,
         .dst = dst_va,
         .internal_ready_count = state->build_info->scratchData.deviceAddress +
                                 PAN_UPDATE_READY_COUNT_OFFSET,
         .leaf_node_count = state->leaf_node_count,
      };

      args.geom_data = vk_fill_geometry_data(state->build_info->type, first_id, i,
                                            geom, range_info);
      /* 派发只派整工作组，多出的调用者要靠这个字段判越界。 */
      args.primitive_count = range_info->primitiveCount;
      args.omm_inputs = omm_plan.rewrite ? omm_inputs_addr : 0;

      first_id += range_info->primitiveCount;

      if (range_info->primitiveCount == 0)
         continue;

      device->vk.dispatch_table.CmdPushConstants(
         commandBuffer, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
         sizeof(args), &args);
      device->vk.dispatch_table.CmdDispatch(
         commandBuffer, DIV_ROUND_UP(range_info->primitiveCount, 64), 1, 1);
   }
}

static const struct vk_acceleration_structure_build_ops panvk_as_build_ops = {
   .get_build_config = panvk_as_get_build_config,
   .get_as_size = panvk_as_get_as_size,
   .get_encode_scratch_size = panvk_as_get_encode_scratch_size,
   .get_update_scratch_size = panvk_as_get_update_scratch_size,
   .encode_bind_pipeline = {panvk_as_encode_bind_pipeline,
                            panvk_as_header_bind_pipeline},
   .encode_as = {panvk_as_encode, panvk_as_header},
   .init_update_scratch = panvk_as_init_update_scratch,
   .update_bind_pipeline = {panvk_as_update_bind_pipeline},
   .update_as = {panvk_as_update},
};

/* ------------------------------------------------------------ 按地址的读与写 */

/* 按地址拷贝一遍的推常量：源与目标都是设备地址，每个调用者搬 4 字节。 */
struct panvk_as_copy_args {
   uint64_t src_addr;
   uint64_t dst_addr;
   uint32_t size;
};

/* 按地址填充一遍的推常量。 */
struct panvk_as_fill_args {
   uint64_t addr;
   uint32_t size;
   uint32_t data;
};

static nir_def *
panvk_as_push_constant(nir_builder *b, unsigned bit_size, unsigned offset)
{
   return nir_load_push_constant(b, 1, bit_size, nir_imm_int(b, (int)offset));
}

/* 拷贝着色器：一个调用者读一个 32 位字写到另一个地址，按 size 判越界。
 * local_size_x = 64。 */
static nir_shader *
panvk_as_build_copy_shader(void)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, NULL,
                                                  "panvk-bvh-addr-copy");
   b.shader->info.workgroup_size[0] = 64;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   nir_def *gid = nir_load_global_invocation_id(&b, 32);
   nir_def *offset = nir_ishl_imm(&b, nir_channel(&b, gid, 0), 2);
   nir_def *size = panvk_as_push_constant(
      &b, 32, offsetof(struct panvk_as_copy_args, size));

   nir_push_if(&b, nir_ult(&b, offset, size));

   nir_def *src = panvk_as_push_constant(
      &b, 64, offsetof(struct panvk_as_copy_args, src_addr));
   nir_def *dst = panvk_as_push_constant(
      &b, 64, offsetof(struct panvk_as_copy_args, dst_addr));
   nir_def *src_addr = nir_iadd(&b, src, nir_u2u64(&b, offset));
   nir_def *dst_addr = nir_iadd(&b, dst, nir_u2u64(&b, offset));

   nir_def *word = nir_load_global(&b, 1, 32, src_addr);
   nir_store_global(&b, word, dst_addr);

   nir_pop_if(&b, NULL);

   return b.shader;
}

/* 填充着色器：一个调用者写一个 32 位字，按 size 判越界。local_size_x = 64。 */
static nir_shader *
panvk_as_build_fill_shader(void)
{
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, NULL,
                                                  "panvk-bvh-addr-fill");
   b.shader->info.workgroup_size[0] = 64;
   b.shader->info.workgroup_size[1] = 1;
   b.shader->info.workgroup_size[2] = 1;

   nir_def *gid = nir_load_global_invocation_id(&b, 32);
   nir_def *offset = nir_ishl_imm(&b, nir_channel(&b, gid, 0), 2);
   nir_def *size = panvk_as_push_constant(
      &b, 32, offsetof(struct panvk_as_fill_args, size));

   nir_push_if(&b, nir_ult(&b, offset, size));

   nir_def *addr = panvk_as_push_constant(
      &b, 64, offsetof(struct panvk_as_fill_args, addr));
   nir_def *data = panvk_as_push_constant(
      &b, 32, offsetof(struct panvk_as_fill_args, data));

   nir_store_global(&b, data, nir_iadd(&b, addr, nir_u2u64(&b, offset)));

   nir_pop_if(&b, NULL);

   return b.shader;
}

/* 取或建一份内部计算写的管线与其推常量布局。key 分四份（拷贝、填充各一份管线与
 * 一份布局），经 device->meta 缓存。 */
static VkResult
panvk_as_get_mem_pipeline(struct panvk_device *device,
                          enum vk_meta_object_key_type layout_key_type,
                          enum vk_meta_object_key_type pipeline_key_type,
                          uint32_t push_constant_size,
                          nir_shader *(*build_shader)(void),
                          VkPipelineLayout *layout_out,
                          VkPipeline *pipeline_out)
{
   const struct panvk_layout_key layout_key = {.type = layout_key_type};
   const struct panvk_pipeline_key pipeline_key = {.type = pipeline_key_type};
   struct vk_meta_device *meta = &device->meta;
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkResult result;

   layout = vk_meta_lookup_pipeline_layout(meta, &layout_key, sizeof(layout_key));
   if (layout == VK_NULL_HANDLE) {
      const VkPushConstantRange range = {
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
         .offset = 0,
         .size = push_constant_size,
      };

      result = vk_meta_get_pipeline_layout(&device->vk, meta, NULL, &range,
                                           &layout_key, sizeof(layout_key),
                                           &layout);
      if (result != VK_SUCCESS)
         return result;
   }

   pipeline = vk_meta_lookup_pipeline(meta, &pipeline_key, sizeof(pipeline_key));
   if (pipeline == VK_NULL_HANDLE) {
      VkPipelineShaderStageNirCreateInfoMESA nir_info = {
         .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA,
         .nir = build_shader(),
      };
      const VkComputePipelineCreateInfo info = {
         .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
         .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .pNext = &nir_info,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .pName = "main",
         },
         .layout = layout,
      };

      result = vk_meta_create_compute_pipeline(&device->vk, meta, &info,
                                               &pipeline_key,
                                               sizeof(pipeline_key), &pipeline);
      ralloc_free(nir_info.nir);
      if (result != VK_SUCCESS)
         return result;
   }

   *layout_out = layout;
   *pipeline_out = pipeline;
   return VK_SUCCESS;
}

/* 按地址拷贝一段：两个地址都按 4 字节对齐、长度是 4 的倍数。只录一次派发，不加
 * 屏障，由调用方决定要不要。 */
static void
panvk_as_copy_addr(VkCommandBuffer commandBuffer, VkDeviceAddress dst_addr,
                   VkDeviceAddress src_addr, uint64_t size)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   static int failures;
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkResult result;

   if (size == 0)
      return;

   assert((dst_addr & 3) == 0);
   assert((src_addr & 3) == 0);
   assert((size & 3) == 0);

   result = panvk_as_get_mem_pipeline(
      device, PANVK_META_KEY_BVH_ADDR_COPY_LAYOUT, PANVK_META_KEY_BVH_ADDR_COPY,
      sizeof(struct panvk_as_copy_args), panvk_as_build_copy_shader, &layout,
      &pipeline);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "address copy pipeline",
                           result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return;
   }

   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);

   while (size > 0) {
      const uint32_t chunk = (uint32_t)MIN2(size, UINT32_MAX & ~UINT64_C(3));
      const struct panvk_as_copy_args args = {
         .src_addr = src_addr,
         .dst_addr = dst_addr,
         .size = chunk,
      };

      device->vk.dispatch_table.CmdPushConstants(
         commandBuffer, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(args),
         &args);
      device->vk.dispatch_table.CmdDispatch(
         commandBuffer, DIV_ROUND_UP(chunk, 64 * 4), 1, 1);

      src_addr += chunk;
      dst_addr += chunk;
      size -= chunk;
   }
}

/* 公共运行时的 write_buffer_cp：把一小段主机数据写到设备地址。PanVK 没有命令处理器
 * 直接写内存的报文。4 字节对齐且不超过 256 字节的小块（加速结构头部字段、几何表
 * 一类常量头）直接在计算子队列的命令流上发 MOVE64 + STORE32，一次刷存落地，跳过
 * vk_meta 建临时缓冲、绑管线、派发拷贝着色器与随后的计算屏障；大块或非对齐仍走
 * "临时缓冲 + 按地址拷贝"：临时缓冲由 vk_meta 建、经 cmd_bind_map_buffer 映射并
 * 定下设备地址（与 PanVK 的 CmdUpdateBuffer 同一条路），数据搬到临时缓冲之后由
 * 拷贝着色器搬到目标地址。 */
static void
panvk_write_buffer_cp(VkCommandBuffer commandBuffer, VkDeviceAddress addr,
                      void *data, uint32_t size)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   static int failures;
   VkResult result;

   if (size == 0)
      return;

   if ((addr & 3) == 0 && (size & 3) == 0 && size <= 256) {
      panvk_per_arch(cmd_flush_pending_sync)(cmdbuf, PANVK_SUBQUEUE_COMPUTE);
      struct cs_builder *b =
         panvk_get_cs_builder(cmdbuf, PANVK_SUBQUEUE_COMPUTE);
      struct cs_index dst = cs_scratch_reg64(b, 0);
      struct cs_index word_reg = cs_scratch_reg32(b, 2);
      const uint8_t *src = data;

      cs_move64_to(b, dst, addr);
      for (uint32_t off = 0; off < size; off += 4) {
         uint32_t word;

         memcpy(&word, src + off, sizeof(word));
         cs_move32_to(b, word_reg, word);
         cs_store32(b, word_reg, dst, off);
      }
      cs_flush_stores(b);
      return;
   }

   assert((addr & 3) == 0);
   assert((size & 3) == 0);

   const VkBufferCreateInfo buffer_info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
      .queueFamilyIndexCount = 1,
      .pQueueFamilyIndices = &cmdbuf->vk.pool->queue_family_index,
   };

   VkBuffer tmp_buffer = VK_NULL_HANDLE;
   result = vk_meta_create_buffer(&cmdbuf->vk, &device->meta, &buffer_info,
                                  &tmp_buffer);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "temporary buffer",
                           result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return;
   }

   void *map = NULL;
   result = device->meta.cmd_bind_map_buffer(&cmdbuf->vk, &device->meta,
                                             tmp_buffer, &map);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "temporary buffer map",
                           result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return;
   }

   memcpy(map, data, size);

   cmdbuf->state.write_buffer_cp_used_shader = true;
   panvk_as_copy_addr(commandBuffer, addr,
                      vk_meta_buffer_address(&device->vk, tmp_buffer, 0, size),
                      size);
}

/* 公共运行时的 flush_buffer_write_cp：write_buffer_cp 走拷贝着色器（计算作业）时与
 * 后面的读取之间要一次计算之间的屏障；公共运行时随后还加一条从 TOP_OF_PIPE 起的
 * 屏障，那条屏障的源阶段不含计算，不能代替这一条。只走小块直写（CS 存按流序执行
 * 并已刷存）时不必等 all_iters_mask，直接跳过。 */
static void
panvk_flush_buffer_write_cp(VkCommandBuffer commandBuffer)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);

   if (!cmdbuf->state.write_buffer_cp_used_shader)
      return;

   cmdbuf->state.write_buffer_cp_used_shader = false;
   vk_barrier_compute_w_to_compute_r(commandBuffer);
}

/* 公共运行时的 cmd_dispatch_unaligned：发 x 个调用者，x 可以不是工作组大小的
 * 倍数（mesa:src/vulkan/runtime/vk_device.h 的同名钩子）。公共构建代码经这个钩子
 * 派发叶结点、莫顿码与 LBVH 的两份着色器，它们的 local_size_x 取子组宽 16。叶结点
 * 与莫顿码两份着色器不判越界：调用者号直接当图元号或排序键的下标，多出的调用者
 * 会把不存在的图元算进 active_leaf_count、把中间结点与排序键写到各自区间之外，
 * 建出的中间 BVH 不成树，编码一遍的调用者等不到父结点而不结束。
 *
 * 硬件的计算作业以工作组为单位，这里按当前管线的工作组大小向上取整，把 x 记在
 * 计算状态里；派发准备把它写进 sysval unaligned_invocations_x，这几份管线带
 * VK_PIPELINE_CREATE_2_UNALIGNED_DISPATCH_BIT_MESA 创建，着色器入口处调用者号
 * 不小于它的直接返回（panvk_nir_lower_unaligned_dispatch.c）。做法照 ANV
 * （mesa:src/intel/vulkan/anv_nir_lower_unaligned_dispatch.c 与
 * genX_cmd_compute.c 的 cmd_dispatch_unaligned）。 */
static void
panvk_cmd_dispatch_unaligned(VkCommandBuffer commandBuffer, uint32_t x,
                             uint32_t y, uint32_t z)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   const struct panvk_shader_variant *cs =
      panvk_shader_only_variant(cmdbuf->state.compute.shader);
   uint32_t local_size_x = cs != NULL ? cs->cs.local_size.x : 1;

   if (local_size_x == 0)
      local_size_x = 1;

   cmdbuf->state.compute.unaligned.enabled = true;
   cmdbuf->state.compute.unaligned.invocations_x = x;

   device->vk.dispatch_table.CmdDispatch(
      commandBuffer, DIV_ROUND_UP(x, local_size_x), y, z);

   cmdbuf->state.compute.unaligned.enabled = false;
   cmdbuf->state.compute.unaligned.invocations_x = 0;
}

/* 公共运行时的 cmd_fill_buffer_addr：按地址填一个 32 位图案。填充是计算作业，录完
 * 加一次计算之间的屏障——公共运行时在填充之后加的那条屏障以 TRANSFER 为源阶段，
 * 不能代替它。 */
static void
panvk_cmd_fill_buffer_addr(VkCommandBuffer commandBuffer, VkDeviceAddress addr,
                           VkDeviceSize size, uint32_t data)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   static int failures;
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkResult result;

   if (size == 0)
      return;

   assert((addr & 3) == 0);
   assert((size & 3) == 0);

   result = panvk_as_get_mem_pipeline(
      device, PANVK_META_KEY_BVH_ADDR_FILL_LAYOUT, PANVK_META_KEY_BVH_ADDR_FILL,
      sizeof(struct panvk_as_fill_args), panvk_as_build_fill_shader, &layout,
      &pipeline);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "address fill pipeline",
                           result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return;
   }

   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);

   while (size > 0) {
      const uint32_t chunk = (uint32_t)(size > UINT32_MAX ? UINT32_MAX & ~UINT64_C(3)
                                                          : size);
      const struct panvk_as_fill_args args = {
         .addr = addr,
         .size = chunk,
         .data = data,
      };

      device->vk.dispatch_table.CmdPushConstants(
         commandBuffer, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(args),
         &args);
      device->vk.dispatch_table.CmdDispatch(
         commandBuffer, DIV_ROUND_UP(chunk, 64 * 4), 1, 1);

      addr += chunk;
      size -= chunk;
   }

   vk_barrier_compute_w_to_compute_r(commandBuffer);
}

/* ------------------------------------------------------------ 设备的加速结构状态 */

void
panvk_per_arch(accel_struct_build_state_init)(struct panvk_device *device)
{
   memset(&device->accel_struct, 0, sizeof(device->accel_struct));
   simple_mtx_init(&device->accel_struct.lock, mtx_plain);

   device->vk.as_build_ops = &panvk_as_build_ops;
   device->vk.write_buffer_cp = panvk_write_buffer_cp;
   device->vk.flush_buffer_write_cp = panvk_flush_buffer_write_cp;
   device->vk.cmd_dispatch_unaligned = panvk_cmd_dispatch_unaligned;
   device->vk.cmd_fill_buffer_addr = panvk_cmd_fill_buffer_addr;
   device->accel_struct.decode_cmd = panvk_per_arch(accel_struct_decode);
}

void
panvk_per_arch(accel_struct_build_state_cleanup)(struct panvk_device *device)
{
   if (device->accel_struct.radix_sort != NULL) {
      radix_sort_vk_destroy(device->accel_struct.radix_sort,
                            vk_device_to_handle(&device->vk),
                            &device->vk.alloc);
      device->accel_struct.radix_sort = NULL;
   }

   simple_mtx_destroy(&device->accel_struct.lock);
}

/* ---------------------------------------------------------------- 入口 */

/* 建、取地址与销毁三个入口直接用 vk_common_ 的实现：对象只有 buffer、offset 与
 * size 三项，PanVK 不需要另加字段。 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(CreateAccelerationStructureKHR)(
   VkDevice _device, const VkAccelerationStructureCreateInfoKHR *pCreateInfo,
   const VkAllocationCallbacks *pAllocator,
   VkAccelerationStructureKHR *pAccelerationStructure)
{
   return vk_common_CreateAccelerationStructureKHR(
      _device, pCreateInfo, pAllocator, pAccelerationStructure);
}

VKAPI_ATTR VkDeviceAddress VKAPI_CALL
panvk_per_arch(GetAccelerationStructureDeviceAddressKHR)(
   VkDevice _device, const VkAccelerationStructureDeviceAddressInfoKHR *pInfo)
{
   return vk_common_GetAccelerationStructureDeviceAddressKHR(_device, pInfo);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(DestroyAccelerationStructureKHR)(
   VkDevice _device, VkAccelerationStructureKHR accelerationStructure,
   const VkAllocationCallbacks *pAllocator)
{
   vk_common_DestroyAccelerationStructureKHR(_device, accelerationStructure,
                                             pAllocator);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdBuildAccelerationStructuresKHR)(
   VkCommandBuffer commandBuffer, uint32_t infoCount,
   const VkAccelerationStructureBuildGeometryInfoKHR *pInfos,
   const VkAccelerationStructureBuildRangeInfoKHR *const *ppBuildRangeInfos)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   static int failures;

   VkResult result = panvk_as_init_radix_sort(device);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "radix sort", result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return;
   }

   /* 公共构建代码用 Vulkan 的绑定与推常量入口，会改掉命令缓冲里的计算管线、
   * 描述符与推常量；录完恢复，应用随后直接接着录它的计算或图形命令。D3D12 前端的
   * 根签名与计算状态也在同一份命令缓冲状态里，恢复后不需要前端另设。 */
   struct panvk_cmd_meta_compute_save_ctx save = {0};
   struct panvk_cmd_meta_cond_render_save cond_save = {0};

   panvk_per_arch(cmd_meta_compute_save)(cmdbuf, &save, &cond_save);

   struct vk_acceleration_structure_build_args args;

   panvk_as_get_build_args(device, &args);
   vk_cmd_build_acceleration_structures(commandBuffer, &device->vk,
                                        &device->meta, infoCount, pInfos,
                                        ppBuildRangeInfos, &args);

   panvk_per_arch(cmd_meta_compute_restore)(cmdbuf, &save, &cond_save);
}

/* ---------------------------------------------------------------- 拷贝入口 */

/* 拷贝与属性查询读取加速结构之前的屏障。源侧是加速结构的构建与拷贝（两个阶段
 * 在本驱动都落在计算子队列上，见 csf/panvk_vX_cmd_buffer.c 的屏障换算），写侧
 * 访问是加速结构写；目的侧是计算着色器：克隆、压缩与序列化读源结构，反序列化
 * 与序列化还写目标，访问因此含读与写。间接派发的派发大小从源头部读，这次读取
 * 发生在计算命令流上、排在着色器之前，被这条屏障在计算子队列上的等待一起盖住，
 * 所以目的侧不引 DRAW_INDIRECT 阶段（引了会把等待插到顶点/分块子队列上）。 */
static void
panvk_as_barrier_as_write_to_shader_read(VkCommandBuffer commandBuffer)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);

   const VkMemoryBarrier2 barrier = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
      .srcStageMask =
         VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
         VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR,
      .srcAccessMask = VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
      .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
   };
   const VkDependencyInfo info = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &barrier,
   };

   device->vk.dispatch_table.CmdPipelineBarrier2(commandBuffer, &info);
}

/* 拷贝一遍的管线与推常量布局。着色器只有 copy.comp 一份，四种模式由推常量的
 * mode 区分；管线经 vk_meta 缓存。失败时写一行原因、记在命令缓冲上并回假。 */
static bool
panvk_as_get_copy_pipeline(VkCommandBuffer commandBuffer,
                           VkPipelineLayout *layout_out, VkPipeline *pipeline_out)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   static int failures;
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkResult result;

   result = vk_get_bvh_build_pipeline_layout(&device->vk, &device->meta,
                                             sizeof(struct copy_args), &layout);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "copy pipeline layout",
                           result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return false;
   }

   result = panvk_as_get_pipeline(device, PANVK_META_KEY_BVH_COPY, copy_spv,
                                  sizeof(copy_spv), sizeof(struct copy_args), 0,
                                  &pipeline);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "copy pipeline", result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return false;
   }

   *layout_out = layout;
   *pipeline_out = pipeline;
   return true;
}

/* 可视化解码一遍的管线与推常量布局。着色器只有 decode.comp 一份，fill 与 leaves
 * 两遍由推常量的 stage 区分；管线经 vk_meta 缓存。失败时写一行原因、记在命令缓冲
 * 上并回假。 */
static bool
panvk_as_get_decode_pipeline(VkCommandBuffer commandBuffer,
                             VkPipelineLayout *layout_out,
                             VkPipeline *pipeline_out)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   static int failures;
   VkPipelineLayout layout;
   VkPipeline pipeline;
   VkResult result;

   result = vk_get_bvh_build_pipeline_layout(&device->vk, &device->meta,
                                             sizeof(struct decode_args), &layout);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "decode pipeline layout",
                           result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return false;
   }

   result = panvk_as_get_pipeline(device, PANVK_META_KEY_BVH_DECODE, decode_spv,
                                  sizeof(decode_spv), sizeof(struct decode_args),
                                  0, &pipeline);
   if (result != VK_SUCCESS) {
      panvk_as_log_failure(&failures, commandBuffer, "decode pipeline", result);
      vk_command_buffer_set_error(&cmdbuf->vk, result);
      return false;
   }

   *layout_out = layout;
   *pipeline_out = pipeline;
   return true;
}

/* 解码两遍之间的屏障：fill 写下的预填值先完成，leaves 才改写同一段字节。两侧都是
 * 计算着色器，写侧是着色器写；目的侧的访问含写（同一段字节被两遍先后写，
 * vk_barrier_compute_w_to_compute_r 只给读，盖不住这一次改写）。 */
static void
panvk_as_barrier_shader_write_to_shader(VkCommandBuffer commandBuffer)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);

   const VkMemoryBarrier2 barrier = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
      .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
      .dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT,
   };
   const VkDependencyInfo info = {
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .memoryBarrierCount = 1,
      .pMemoryBarriers = &barrier,
   };

   device->vk.dispatch_table.CmdPipelineBarrier2(commandBuffer, &info);
}

/* 序列化头里的两段 UUID：前 16 字节是本物理设备的 driverUUID，后 16 字节是本格式
 * 的兼容 UUID（pan_bvh.h 的 pan_bvh_compat_uuid，与 GetDeviceAccelerationStructure-
 * CompatibilityKHR 同一取值）。加速结构缓冲没有主机侧可写的映射，两段 UUID 随
 * 推常量交给拷贝着色器，由调用者 0 写进序列化头。 */
static void
panvk_as_serialization_uuids(struct panvk_device *device, uint32_t driver_uuid[4],
                             uint32_t compat_uuid[4])
{
   STATIC_ASSERT(VK_UUID_SIZE == sizeof(uint32_t) * 4);

   memcpy(driver_uuid, device->vk.physical->properties.driverUUID, VK_UUID_SIZE);
   pan_bvh_compat_uuid(compat_uuid, PAN_ARCH);
}

/* 克隆与压缩搬同样的字节：本格式的结点号与父链接都是相对结构起点的偏移，压缩后的
 * 结构本体与当前大小相同，两种模式都只是把结构本体搬到新地址；压缩另改写目标头部
 * 的 D3D12 当前大小（见 bvh/pan_build_interface.h 的 PAN_COPY_MODE_* 一节）。派发大小取源头部
 * copy_dispatch_size 的三个字（构建时写好），照 Turnip 的
 * tu_CmdCopyAccelerationStructureKHR 间接派发。 */
VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdCopyAccelerationStructureKHR)(
   VkCommandBuffer commandBuffer, const VkCopyAccelerationStructureInfoKHR *pInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(vk_acceleration_structure, src, pInfo->src);
   VK_FROM_HANDLE(vk_acceleration_structure, dst, pInfo->dst);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   VkPipelineLayout layout;
   VkPipeline pipeline;

   if (!panvk_as_get_copy_pipeline(commandBuffer, &layout, &pipeline))
      return;

   /* 拷贝改命令缓冲里的计算状态，录完恢复（与构建同一做法）。 */
   struct panvk_cmd_meta_compute_save_ctx save = {0};
   struct panvk_cmd_meta_cond_render_save cond_save = {0};

   panvk_per_arch(cmd_meta_compute_save)(cmdbuf, &save, &cond_save);

   panvk_as_barrier_as_write_to_shader_read(commandBuffer);

   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);

   /* 压缩与克隆搬的字节相同，压缩另把目标头部的 D3D12 当前大小改成压缩后大小。 */
   const struct copy_args consts = {
      .src_addr = vk_acceleration_structure_get_va(src),
      .dst_addr = vk_acceleration_structure_get_va(dst),
      .mode = pInfo->mode == VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR
                 ? PAN_COPY_MODE_COMPACT
                 : PAN_COPY_MODE_COPY,
   };

   device->vk.dispatch_table.CmdPushConstants(
      commandBuffer, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(consts),
      &consts);
   device->vk.dispatch_table.CmdDispatchIndirect(
      commandBuffer, vk_buffer_to_handle(src->buffer),
      src->offset + offsetof(struct pan_accel_struct_header, copy_dispatch_size));

   panvk_per_arch(cmd_meta_compute_restore)(cmdbuf, &save, &cond_save);
}

/* 序列化：把结构本体搬进应用给的缓冲，搬之前由调用者 0 写 56 字节序列化头（两段
 * UUID 与三个大小字段）和底层结构地址数组，见 copy.comp。派发大小同样取源头部的
 * copy_dispatch_size。 */
VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdCopyAccelerationStructureToMemoryKHR)(
   VkCommandBuffer commandBuffer,
   const VkCopyAccelerationStructureToMemoryInfoKHR *pInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(vk_acceleration_structure, src, pInfo->src);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   VkPipelineLayout layout;
   VkPipeline pipeline;

   if (!panvk_as_get_copy_pipeline(commandBuffer, &layout, &pipeline))
      return;

   struct panvk_cmd_meta_compute_save_ctx save = {0};
   struct panvk_cmd_meta_cond_render_save cond_save = {0};

   panvk_per_arch(cmd_meta_compute_save)(cmdbuf, &save, &cond_save);

   panvk_as_barrier_as_write_to_shader_read(commandBuffer);

   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);

   uint32_t driver_uuid[4], compat_uuid[4];
   panvk_as_serialization_uuids(device, driver_uuid, compat_uuid);

   struct copy_args consts = {
      .src_addr = vk_acceleration_structure_get_va(src),
      .dst_addr = pInfo->dst.deviceAddress,
      .mode = PAN_COPY_MODE_SERIALIZE,
   };
   memcpy(consts.driver_uuid, driver_uuid, sizeof(consts.driver_uuid));
   memcpy(consts.compat_uuid, compat_uuid, sizeof(consts.compat_uuid));

   device->vk.dispatch_table.CmdPushConstants(
      commandBuffer, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(consts),
      &consts);
   device->vk.dispatch_table.CmdDispatchIndirect(
      commandBuffer, vk_buffer_to_handle(src->buffer),
      src->offset + offsetof(struct pan_accel_struct_header, copy_dispatch_size));

   panvk_per_arch(cmd_meta_compute_restore)(cmdbuf, &save, &cond_save);
}

/* 反序列化：源是应用给的序列化缓冲，结构与底层指针个数要等拷贝着色器读了序列化
 * 头才知道，派发大小取不到，照 Turnip 的 tu_CmdCopyMemoryToAccelerationStructure-
 * KHR 派固定组数；拷贝一遍按"调用者总数乘 16 字节"循环跳步，任何大小都盖得到。
 * 推常量里的两段 UUID 只有序列化写头时用，这里置 0。 */
VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(CmdCopyMemoryToAccelerationStructureKHR)(
   VkCommandBuffer commandBuffer,
   const VkCopyMemoryToAccelerationStructureInfoKHR *pInfo)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(vk_acceleration_structure, dst, pInfo->dst);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   VkPipelineLayout layout;
   VkPipeline pipeline;

   if (!panvk_as_get_copy_pipeline(commandBuffer, &layout, &pipeline))
      return;

   struct panvk_cmd_meta_compute_save_ctx save = {0};
   struct panvk_cmd_meta_cond_render_save cond_save = {0};

   panvk_per_arch(cmd_meta_compute_save)(cmdbuf, &save, &cond_save);

   panvk_as_barrier_as_write_to_shader_read(commandBuffer);

   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);

   const struct copy_args consts = {
      .src_addr = pInfo->src.deviceAddress,
      .dst_addr = vk_acceleration_structure_get_va(dst),
      .mode = PAN_COPY_MODE_DESERIALIZE,
   };

   device->vk.dispatch_table.CmdPushConstants(
      commandBuffer, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(consts),
      &consts);
   device->vk.dispatch_table.CmdDispatch(commandBuffer, 256, 1, 1);

   panvk_per_arch(cmd_meta_compute_restore)(cmdbuf, &save, &cond_save);
}

/* 工具可视化（D3D12 的拷贝模式 VISUALIZATION_DECODE_FOR_TOOLS）：把本驱动的 BVH
 * 解码成 DXR 的可视化格式写进应用给的缓冲，格式与两遍的内容见 bvh/decode.comp。
 * 录一条"加速结构写 → 着色器读"的屏障、fill 派发、一条"着色器写 → 着色器读写"
 * 的屏障与 leaves 派发；两遍都先核头部记的解码大小不大于目的缓冲余下的字节数，
 * 不够时着色器什么也不写（录制时在 CPU 上读不到头部，解码大小只有着色器看得到）。
 *
 * 派发取固定组数（照反序列化的 256 组），着色器自己按结点个数与解码大小跳步：
 * CPU 一侧算不出需要的调用者个数，那条路要读头部。加速结构一侧只读，屏障与三个
 * 拷贝入口相同。 */
void
panvk_per_arch(accel_struct_decode)(VkCommandBuffer commandBuffer,
                                    VkAccelerationStructureKHR accelerationStructure,
                                    VkDeviceAddress dst_address,
                                    VkDeviceSize dst_remaining)
{
   VK_FROM_HANDLE(panvk_cmd_buffer, cmdbuf, commandBuffer);
   VK_FROM_HANDLE(vk_acceleration_structure, src, accelerationStructure);
   struct panvk_device *device = to_panvk_device(cmdbuf->vk.base.device);
   VkPipelineLayout layout;
   VkPipeline pipeline;

   if (!panvk_as_get_decode_pipeline(commandBuffer, &layout, &pipeline))
      return;

   struct panvk_cmd_meta_compute_save_ctx save = {0};
   struct panvk_cmd_meta_cond_render_save cond_save = {0};

   panvk_per_arch(cmd_meta_compute_save)(cmdbuf, &save, &cond_save);

   panvk_as_barrier_as_write_to_shader_read(commandBuffer);

   device->vk.dispatch_table.CmdBindPipeline(
      commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);

   struct decode_args consts = {
      .src_addr = vk_acceleration_structure_get_va(src),
      .dst_addr = dst_address,
      .dst_remaining = dst_remaining,
      .stage = PAN_DECODE_STAGE_FILL,
   };

   device->vk.dispatch_table.CmdPushConstants(
      commandBuffer, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(consts),
      &consts);
   device->vk.dispatch_table.CmdDispatch(commandBuffer, 256, 1, 1);

   /* 预填值写完之后才能解码：同一段字节先填后改，两遍之间要一条带写的屏障。 */
   panvk_as_barrier_shader_write_to_shader(commandBuffer);

   consts.stage = PAN_DECODE_STAGE_LEAVES;

   device->vk.dispatch_table.CmdPushConstants(
      commandBuffer, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(consts),
      &consts);
   device->vk.dispatch_table.CmdDispatch(commandBuffer, 256, 1, 1);

   panvk_per_arch(cmd_meta_compute_restore)(cmdbuf, &save, &cond_save);
}

VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(GetAccelerationStructureBuildSizesKHR)(
   VkDevice _device, VkAccelerationStructureBuildTypeKHR buildType,
   const VkAccelerationStructureBuildGeometryInfoKHR *pBuildInfo,
   const uint32_t *pMaxPrimitiveCounts,
   VkAccelerationStructureBuildSizesInfoKHR *pSizeInfo)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   struct vk_acceleration_structure_build_args args;
   struct radix_sort_vk rs_sizes;

   /* 只算字节数，不建基数排序：公共运行时算草稿大小只读基数排序的配置（见
    * panvk_as_radix_sort_sizes_only）。建基数排序要编八份计算管线，留到第一次
    * 构建；查询因此是纯算术，不会失败。 */
   panvk_as_radix_sort_sizes_only(&rs_sizes);
   panvk_as_get_build_args(device, &args);
   args.radix_sort = &rs_sizes;
   vk_get_as_build_sizes(_device, buildType, pBuildInfo, pMaxPrimitiveCounts,
                         pSizeInfo, &args);
}

/* 序列化头的前 16 字节是本物理设备的 driverUUID，后 16 字节是兼容 UUID；两段都对
 * 得上才判兼容。兼容 UUID 的生成方法见本文件头。 */
VKAPI_ATTR void VKAPI_CALL
panvk_per_arch(GetDeviceAccelerationStructureCompatibilityKHR)(
   VkDevice _device, const VkAccelerationStructureVersionInfoKHR *pVersionInfo,
   VkAccelerationStructureCompatibilityKHR *pCompatibility)
{
   VK_FROM_HANDLE(panvk_device, device, _device);
   const uint32_t compat_uuid[4] = {
      0x50414e42u,
      PAN_BVH_FORMAT_VERSION | (PAN_ARCH << 16),
      0,
      0,
   };

   const bool compatible =
      memcmp(pVersionInfo->pVersionData,
             device->vk.physical->properties.driverUUID, VK_UUID_SIZE) == 0 &&
      memcmp(pVersionInfo->pVersionData + VK_UUID_SIZE, compat_uuid,
             VK_UUID_SIZE) == 0;

   *pCompatibility = compatible
                        ? VK_ACCELERATION_STRUCTURE_COMPATIBILITY_COMPATIBLE_KHR
                        : VK_ACCELERATION_STRUCTURE_COMPATIBILITY_INCOMPATIBLE_KHR;
}

#endif
