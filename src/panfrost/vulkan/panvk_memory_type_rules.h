/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-MEM

/*
 * 物理设备报给应用的内存类型表：panvk_physical_device.c 的 get_device_heaps 按
 * kmod 报的设备属性填出整张表，单测（tests/panvk_memory_type_test.c）传同一组
 * 属性核对逐项取值与次序。
 *
 * 表的内容按上游 PanVK 的次序，另加本平台的一种（下标按下面的缺省次序）：
 *   0 DEVICE_LOCAL
 *     没有 VRAM，只报这一种设备本地类型，用来阻止别的驱动或子系统的 dma-buf 被
 *     CPU 映射。
 *   1 DEVICE_LOCAL | HOST_VISIBLE | HOST_COHERENT
 *     写合并映射的主机可见类型，任何平台都有；缺省排在这一位。
 *   2 DEVICE_LOCAL | HOST_VISIBLE | HOST_CACHED（wb_mmap 且没关 NO_WB_MMAP）
 *     上游的"可缓存但不一致"类型：应用自己按需要做缓存维护。缺省排在上一种之后。
 *   3 DEVICE_LOCAL | HOST_VISIBLE | HOST_CACHED | HOST_COHERENT（wb_mmap_coherent
 *     且设备不 IO 一致：IO 一致时第 1 种就是这一组属性，不再重复报）
 *     本平台新加的一种，用来满足 Vulkan 视频码流缓冲按
 *     HOST_VISIBLE | HOST_COHERENT | HOST_CACHED 的协商（一致性测试的
 *     selectBestMemoryType 找不到这种类型时报 "No compatible memory type found"）。
 *     非 IO 一致平台上硬件没有 IO 一致，兑现不了可缓存映射的 HOST_COHERENT：
 *     常驻映射不经提交边界换页，VidMm 不清/失效处理器缓存，应用见 HOST_COHERENT
 *     也不再调 vkFlush/InvalidateMappedMemoryRanges。因此这一种只向应用报这组
 *     属性，底层一律走物理写合并（WC）映射（不带 WB_MMAP 与 WB_MMAP_COHERENT），
 *     严守 HOST_COHERENT 的硬件一致契约；HOST_CACHED 只是性能提示。
 *     IO 一致的设备上第 1 种就是它（HOST_CACHED | HOST_COHERENT），不再另报。
 *
 * 只有内核报得出时才加带 HOST_CACHED 的那几种：kmod 的 supported_bo_flags 里有
 * PAN_KMOD_BO_FLAG_WB_MMAP（CPU 映射可缓存）与 PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT
 * （WDDM 后端按内核驱动的 RKGPU_CAP_BO_WB_MMAP 置，见 pan_wddm_kmod.h）。两者都
 * 报不出时表与上游逐项相同（只剩 0 与写合并那一种）。
 *
 * 分配时的映射属性（panvk_memory_type_bo_flags）：只有纯非一致的可缓存类型
 * （类型 2，有 HOST_CACHED 且没有 HOST_COHERENT）才带 WB_MMAP，由应用依法调用
 * vkFlush/InvalidateMappedMemoryRanges 维护缓存；任何含 HOST_COHERENT 的类型
 * （类型 1 的写合并类型、非 IO 一致平台上的类型 3、IO 一致设备的第 1 种）都
 * 不带 WB_MMAP 或 WB_MMAP_COHERENT，走写合并映射。导出缓冲维持 WB_MMAP 之前的
 * 非可缓存行为。
 *
 * 次序：缺省是写合并（HOST_COHERENT）那一种排在下标小的位置，非一致的 HOST_CACHED
 * 排在它之后——按属性位择一的调用（CTS 的 selectBestMemoryType，m_encodeBuffer 的
 * 186 条）选到前面那一种，也就是"不需要 CPU 缓存维护"的那一种；上游次序反过来，
 * 破的 CTS 用例（漏了或写错了 flush/invalidate）太多，被要求时就给前一种。
 * COHERENT_BEFORE_CACHED 调试开关强制这一缺省次序，CACHED_BEFORE_COHERENT 把它
 * 换回上游次序（两者同时打开时按缺省）。带 HOST_CACHED | HOST_COHERENT 的那一种
 * 恒在末尾，换位不影响它的下标。 */

#ifndef PANVK_MEMORY_TYPE_RULES_H
#define PANVK_MEMORY_TYPE_RULES_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

/* 表的最大项数：两种 WB 都报、设备不 IO 一致时正好四项 */
#define PANVK_MEMORY_TYPE_MAX 4u

struct panvk_memory_type_table {
   VkMemoryType types[PANVK_MEMORY_TYPE_MAX];
   uint32_t count;

   /* 下面几个下标写"表里第几项"（换位之后跟着表一起更新），没有这种类型时为 -1 */
   int io_coherent_idx;
   int cached_not_coherent_idx;
   int coherent_not_cached_idx;
   int cached_coherent_idx;
};

static inline void
panvk_memory_type_table_fill(struct panvk_memory_type_table *table,
                             bool io_coherent, bool wb_mmap,
                             bool wb_mmap_coherent, bool allow_wb_mmap,
                             bool coherent_before_cached)
{
   *table = (struct panvk_memory_type_table){
      .io_coherent_idx = -1,
      .cached_not_coherent_idx = -1,
      .coherent_not_cached_idx = -1,
      .cached_coherent_idx = -1,
   };

   /* 没有 VRAM，但报一种只有 DEVICE_LOCAL 的类型 */
   table->types[table->count++] = (VkMemoryType){
      .propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
      .heapIndex = 0,
   };

   if (io_coherent) {
      table->io_coherent_idx = (int)table->count;
      table->types[table->count++] = (VkMemoryType){
         .propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                          VK_MEMORY_PROPERTY_HOST_CACHED_BIT |
                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
         .heapIndex = 0,
      };
   }

   if (allow_wb_mmap && wb_mmap) {
      table->cached_not_coherent_idx = (int)table->count;
      table->types[table->count++] = (VkMemoryType){
         .propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                          VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
         .heapIndex = 0,
      };
   }

   table->coherent_not_cached_idx = (int)table->count;
   table->types[table->count++] = (VkMemoryType){
      .propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                       VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
      .heapIndex = 0,
   };

   if (coherent_before_cached && table->cached_not_coherent_idx != -1 &&
       table->coherent_not_cached_idx > table->cached_not_coherent_idx) {
      VkMemoryType cached =
         table->types[table->cached_not_coherent_idx];

      table->types[table->cached_not_coherent_idx] =
         table->types[table->coherent_not_cached_idx];
      table->types[table->coherent_not_cached_idx] = cached;

      /* 下标字段跟着表一起换：字段说的是"表里第几项"（见结构定义），换位之后
       * 用这两个下标取值的地方（单测）拿到的才是正确的那一项。 */
      const int cached_idx = table->cached_not_coherent_idx;

      table->cached_not_coherent_idx = table->coherent_not_cached_idx;
      table->coherent_not_cached_idx = cached_idx;
   }

   if (allow_wb_mmap && wb_mmap_coherent && !io_coherent) {
      /* 只报属性（视频 CTS 按属性位挑类型）；底层映射走 WC，见文件头注释。
       * 这一种恒在表末尾，换位不影响它的下标。 */
      table->cached_coherent_idx = (int)table->count;
      table->types[table->count++] = (VkMemoryType){
         .propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                          VK_MEMORY_PROPERTY_HOST_CACHED_BIT |
                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
         .heapIndex = 0,
      };
   }
}

/*
 * 一次普通（非导入、非导出）分配的 WB 标志：只有纯非一致的可缓存类型
 * （HOST_CACHED 且无 HOST_COHERENT，即表中的类型 2）才返回 wb_mmap_flag；
 * 含 HOST_COHERENT 的类型（类型 1、非 IO 一致平台上的类型 3、IO 一致设备的
 * 第 1 种）一律返回 0，走写合并（WC）映射，绝不给 WB_MMAP 或
 * WB_MMAP_COHERENT。导出缓冲维持 WB_MMAP 之前的非可缓存行为。
 *
 * wb_mmap_flag 由调用方传入（PAN_KMOD_BO_FLAG_WB_MMAP），让本头文件保持
 * 纯 Vulkan 头依赖，单测可直接核对真实标志位。
 */
static inline uint32_t
panvk_memory_type_bo_flags(VkMemoryPropertyFlags property_flags,
                           bool can_be_exported, uint32_t wb_mmap_flag)
{
   if (can_be_exported)
      return 0;

   if ((property_flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) &&
       !(property_flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
      return wb_mmap_flag;

   return 0;
}

#endif /* PANVK_MEMORY_TYPE_RULES_H */
