/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：VK-CMD-RAYQ、D12-ADV-RT
 */

#ifndef PANVK_MICROMAP_H
#define PANVK_MICROMAP_H

#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

#include "bvh/pan_omm.h"

/* 不透明度微图的按地址入口，供 D3D12 前端（panvk_d3d12_rt.c）与 PanVK 的
 * VkMicromapEXT 入口共用。这些函数不依赖架构：构建与拷贝用 device->vk 的分发表与
 * `device->meta` 的命令管线，微贴图内容按 bvh/pan_omm.h 的地址访问。
 *
 * 与 VkMicromapEXT 入口的分工：本文件里的入口只录 GPU 命令（写头、清零组计数器、
 * 构建派发、拷贝与序列化），不碰 PanVK 命令缓冲的计算状态；PanVK 的入口在它外面
 * 保存与恢复计算状态（应用随后接着录自己的计算命令）。D3D12 前端不依赖 PanVK 的
 * 计算状态，直接调用。
 *
 * 预建大小、草稿区大小与属性查询的字段偏移是纯计算，做成头文件里的 inline，主机
 * 单测直接包含本文件核对。
 */

struct panvk_device;

/* ---- D3D12 内部路径的 OMM 地址通道（D12-ADV-RT 的 T89） ------------------- */

/* D3D12 的 OMM 数组只有设备地址，没有 VkMicromapEXT 对象（设计第 8 条），PanVK
 * 内部也不为它建对象。这个私有 pNext 结构把"OMM 数组的设备地址 + 逐三角形的索引
 * 格式"带进来，挂在 VkAccelerationStructureTrianglesOpacityMicromapEXT 的 pNext
 * 上：PanVK 的 OMM 入口只在 geometry.triangles.pNext 上走链
 * （panvk_vX_acceleration_structure.c 的 panvk_as_omm_link），私有结构挂在 Vulkan
 * 结构之后才算同一条链，另挂一处走不到。
 *
 * 两项都优先于 Vulkan 结构的对应项（取值见 panvk_as_omm_array）：
 *   - array_address 代替 micromap_get_va(omm->micromap)：D3D12 一侧没有句柄，那个
 *     字段是 VK_NULL_HANDLE；
 *   - index_format 代替由 indexType 反推的格式：D3D12 允许无索引缓冲（1:1 映射，
 *     项号就是三角形序号加 BaseLocation）与 R8_UINT，而 EXT 版的
 *     VkAccelerationStructureTrianglesOpacityMicromapEXT 的 VU 只许 UINT16、
 *     UINT32 与 NONE，不许 UINT8（VUID 10719，[参考: ext-src/vulkan-docs/
 *     chapters/accelstructures.adoc:1373-1375]），Vulkan 的枚举因此表达不了
 *     R8_UINT。内部路径的真相是这里的 index_format，Vulkan 结构的 indexType
 *     只是照实写给公共代码看的。
 *
 * 只在本驱动与 D3D12 前端之间使用，不交给应用，不进 vk.xml。本头不引
 * bvh/pan_bvh.h（主机单测 panvk_omm_test 只带 bvh/pan_omm.h 的头路径），
 * index_format 的取值限 0～3 由构造它的 D3D12 一层核对
 * （panvk_d3d12_rt.c 的 OMM 几何核对），消费一侧再挡一次。
 */

/* 本驱动私有的 sType。Vulkan 的 VkStructureType 取值分三段：0～999 是核心；
 * 1 000 000 000 起按"扩展号 × 1000 + 偏移"分段（VK_EXT_opacity_micromap 是
 * 1000396000～1000396999，见 src/vulkan/registry/vk.xml:26057-26070 与本树
 * include/vulkan/vulkan_core.h）；2 000 000 000 以上在 Vulkan 注册表里一个
 * 取值也没有（vk.xml 与 vulkan_core.h 都查不到，RADV 的私有结构取自同一段的
 * 2000290001，见 src/amd/vulkan/radv_pipeline_graphics.h）。本驱动取
 * 2 000 500 001 这一个槽位：既不在 Vulkan 已用的两段区间里，也不与 RADV 的取值
 * 相同。 */
#define PANVK_STRUCTURE_TYPE_OMM_LINK_ADDRESS ((VkStructureType)2000500001)

struct panvk_omm_link_address {
   VkStructureType sType;
   const void *pNext;
   /* OMM 数组的设备地址（bvh/pan_omm.h 的格式）。构建只记地址、不拷内容，遍历时
    * 才按它读逐项描述与数据。 */
   uint64_t array_address;
   /* 逐三角形的索引格式，取值是 bvh/pan_bvh.h 的 PAN_OMM_INDEX_*：NONE 表示没有
    * 索引缓冲（三角形的序号加 BaseLocation 就是项号），U8、U16、U32 是索引缓冲的
    * 宽度。 */
   unsigned index_format;
};

/* 从 pNext 链上找私有结构：每项按 VkBaseInStructure 走，与 panvk_as_omm_link 同一
 * 写法（不按两种结构各自的类型强转）。没有时返回 NULL。 */
static inline const struct panvk_omm_link_address *
panvk_omm_link_address_find(const void *pNext)
{
   const VkBaseInStructure *next = (const VkBaseInStructure *)pNext;

   while (next != NULL) {
      if (next->sType == PANVK_STRUCTURE_TYPE_OMM_LINK_ADDRESS)
         return (const struct panvk_omm_link_address *)next;
      next = next->pNext;
   }

   return NULL;
}

/* 一条 OMM 链接要的两项：OMM 数组地址与索引格式。链上有私有结构就按它取（D3D12
 * 的内部路径），没有才用调用者算好的回落值（Vulkan 一侧：地址是
 * micromap_get_va(omm->micromap)，格式由 indexType 与索引缓冲地址反推）。回落值
 * 要按架构解句柄，所以由调用者先算好交进来，本函数保持纯计算——主机单测
 * （vulkan/tests/panvk_as_layout_test.c）直接调它核对有索引、无索引与"私有结构
 * 优先于句柄"三种情形。 */
static inline void
panvk_omm_link_resolve(const void *pNext, uint64_t fallback_address,
                       uint32_t fallback_index_format, uint64_t *array_address,
                       uint32_t *index_format)
{
   const struct panvk_omm_link_address *link = panvk_omm_link_address_find(pNext);

   *array_address = link != NULL ? link->array_address : fallback_address;
   *index_format = link != NULL ? (uint32_t)link->index_format
                                : fallback_index_format;
}

/* 预建大小（也是压缩后大小）。counts 是按 26 个"细分级 × 格式"组统计的直方图，
 * 组号与 pan_omm_group_index 相同。 */
static inline VkDeviceSize
panvk_omm_get_micromap_size(uint32_t triangle_count,
                            const uint32_t counts[PAN_OMM_GROUP_COUNT])
{
   struct pan_omm_layout layout;

   pan_omm_layout(triangle_count, counts, &layout);
   return layout.compacted_size;
}

/* 构建草稿区的大小：26 个 32 位组计数器。 */
static inline VkDeviceSize
panvk_omm_get_build_scratch_size(void)
{
   return PAN_OMM_SCRATCH_SIZE;
}

/* 两种属性查询在头部里的字段偏移；其它类型返回 UINT64_MAX。 */
static inline uint64_t
panvk_omm_query_field_offset(VkQueryType query_type)
{
   switch (query_type) {
   case VK_QUERY_TYPE_MICROMAP_COMPACTED_SIZE_EXT:
      return offsetof(struct pan_omm_header, compacted_size);
   case VK_QUERY_TYPE_MICROMAP_SERIALIZATION_SIZE_EXT:
      return offsetof(struct pan_omm_header, serialization_size);
   default:
      return UINT64_MAX;
   }
}

/* OMM 格式的兼容 UUID（16 字节按 4 个 32 位字）。arch 取
 * pan_arch(device->kmod.dev->props.gpu_id)，与序列化头后半段、Vulkan 的
 * vkGetDeviceMicromapCompatibilityEXT 用同一取值；D3D12 的
 * pfnCheckDriverMatchingIdentifier 用它，不要自行拼。 */
static inline void
panvk_omm_get_compat_uuid(uint32_t uuid[4], uint32_t arch)
{
   pan_omm_compat_uuid(uuid, arch);
}

/* VkMicromapEXT 的设备地址：返回对象所在 VkBuffer 的地址加创建时的偏移，
 * VK_NULL_HANDLE 返回 0。加速结构的 OMM 链接表按设备地址记录 OMM 数组的引用，
 * 构建之后应用仍可释放这个 VkMicromapEXT，结构里的链接表不会跟着变。按架构
 * 编译：同一份单测会链多个架构的 libpanvk，名字带架构号才不会重复定义。 */
#if defined(PAN_ARCH) && defined(panvk_per_arch)
uint64_t panvk_per_arch(micromap_get_va)(VkMicromapEXT micromap);
#endif

/*
 * 给 D3D12 的 TOOLS_VISUALIZATION 用的头部布局（T88 按 DXR 的格式自己组大小与
 * 描述；本文件不猜 D3D12 结构体的大小，只说明本格式的字段）：
 *   - 头部 64 字节，偏移：magic 0、triangle_count 4、desc_offset 8、desc_size 16、
 *     data_offset 24、data_size 32、compacted_size 40、serialization_size 48、
 *     reserved 56（恒为 0，不是兼容 UUID 的存放处）。
 *   - 逐项描述在 desc_offset（64），每项 8 字节：data_offset 0（相对数据区起点，
 *     与 D3D12 OpacityMicromapDesc 的 ByteOffset 相对于 InputBuffer 同义）、
 *     subdivision_level 4、format 6（取值同 VkOpacityMicromapFormatEXT）。
 *   - 数据区在 data_offset，字节数为 data_size。
 * DXR 规定 OMM 数组的可视化输出是"头 + D3D12_RAYTRACING_OPACITY_MICROMAP_ARRAY_DESC
 * （pOmmUsageCounts 换成 GPUVA）+ 直方图 + PerOmmDescs + InputBuffer"。T88 可以把本
 * 格式的描述数组与数据区直接当作 PerOmmDescs 与 InputBuffer（两者的相对偏移语义
 * 相同），直方图取自己的构建输入；可视化所需字节数由 T88 按 DXR 的头、数组描述与
 * 直方图结构自行算，本文件不提供 panvk_omm_get_visualization_size。
 */

/* 序列化：在 dst 写 32 字节 Vulkan 微贴图序列化头（driverUUID 与 OMM 兼容 UUID），
 * 本体接在之后；deserialize 从 src 的序列化头之后搬回 dst 的微贴图起点。
 *
 * D3D12 的序列化头是 56 字节的 HEADER1，与这里的 32 字节头不是同一种格式：T88 要
 * 自己写 HEADER1，再用 panvk_omm_record_copy 把本体搬到 HEADER1 之后；不要用本函数
 * 生成 D3D12 的序列化数据，也不要把 HEADER1 交给 deserialize。 */
void panvk_omm_record_serialize(struct panvk_device *device,
                                VkCommandBuffer commandBuffer,
                                VkDeviceAddress src, VkDeviceAddress dst,
                                VkDeviceSize dispatch_size);

/* 录一份微贴图的构建：dst 是微贴图起点（头部与描述、数据区都在它之后），
 * triangle_array 是应用的逐项描述数组，data 是输入数据区，scratch 是草稿区。
 * 头部由本函数写，组计数器清零后由 omm_build.comp 的每个调用者写一项。
 * triangle_count 与 counts 必须一致，counts 的总和等于 triangle_count。 */
void panvk_omm_record_build(struct panvk_device *device,
                            VkCommandBuffer commandBuffer, VkDeviceAddress dst,
                            VkDeviceAddress triangle_array,
                            uint32_t triangle_stride, VkDeviceAddress data,
                            VkDeviceAddress scratch, uint32_t triangle_count,
                            const uint32_t counts[PAN_OMM_GROUP_COUNT]);

/* 克隆与压缩：把 src 的本体（头部 + 描述 + 数据区，大小为源头部记的压缩后大小）
 * 搬到 dst。dispatch_size 是派发用的上界，取对象的创建大小。 */
void panvk_omm_record_copy(struct panvk_device *device,
                           VkCommandBuffer commandBuffer, VkDeviceAddress src,
                           VkDeviceAddress dst, VkDeviceSize dispatch_size);

void panvk_omm_record_deserialize(struct panvk_device *device,
                                  VkCommandBuffer commandBuffer,
                                  VkDeviceAddress src, VkDeviceAddress dst,
                                  VkDeviceSize dispatch_size);

#endif /* PANVK_MICROMAP_H */
