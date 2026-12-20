/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 内部池 BO 标志的单测（meson test，套件 panvk）。
 *
 * 被测代码：panvk_device.h 的 panvk_internal_bo_flags 与
 * panvk_device_adjust_bo_flags / panvk_device_adjust_internal_bo_flags，以及
 * panvk_memory_type_rules.h 的 panvk_memory_type_bo_flags（分配时按内存类型
 * 属性位选 WB 标志）。
 * 用户态没有缓存维护指令时（Windows/ARM64，判据是
 * pan_kmod_can_sync_bo_map_from_userland：util_has_cache_ops() 为假，或设备带
 * PAN_KMOD_DEV_FLAG_MMAP_SYNC_THROUGH_KERNEL），驱动内部的池与私有 BO 要剥掉
 * WB_MMAP 与 WB_MMAP_COHERENT、用写合并映射；应用只对纯非一致的可缓存类型
 * （类型 2：HOST_CACHED 且无 HOST_COHERENT）带 WB_MMAP，任何含 HOST_COHERENT
 * 的类型（类型 1 与类型 3）都不带 WB_MMAP 或 WB_MMAP_COHERENT，走写合并映射。
 *
 * 用例：
 *   1. 纯换算：can_sync = false 时两位一起剥掉，GPU_UNCACHED / EXECUTABLE /
 *      NO_MMAP 等其它位原样保留。
 *   2. 纯换算：can_sync = true 时原样返回（DRM 一侧保留可缓存映射）。
 *   3. 设备上、设备报出 WB_MMAP 与 WB_MMAP_COHERENT、用户态没有 sync 时：
 *      应用路径（panvk_device_adjust_bo_flags）保留 WB_MMAP，
 *      内部池路径（panvk_device_adjust_internal_bo_flags）两位都不带。
 *   4. 内核报不出 WB_MMAP 时两条路径都不带（原来的行为不变）。
 *   5. 按非 IO 一致平台的四项内存类型表选分配标志：
 *      类型 1（写合并，HOST_COHERENT）与类型 3（HOST_CACHED | HOST_COHERENT）
 *      都不带 WB_MMAP 与 WB_MMAP_COHERENT；类型 2（HOST_CACHED 非一致）带 WB_MMAP；
 *      IO 一致设备的类型 1（HOST_CACHED | HOST_COHERENT）也不带；导出缓冲不带。
 *
 * 假设备只在栈/静态区里填标志位，不建 Vulkan 设备、不访问开发板。末行
 * RESULT PASS，退出码非 0 表示失败。
 * 文档：VK-DEV-MEM
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "panvk_device.h"
#include "panvk_memory_type_rules.h"

/* panvk_instance.h 声明 panvk_debug（PANVK_DEBUG() 读它），实现在
 * panvk_instance.c。本测只调 header 里的 inline 换算，链接时不拉 libpanvk
 * 的任何目标文件（离线设备依赖链里有别的模块尚未完成的符号），因此在这里给
 * 一份零值定义：两条路径都只在缺省开关下核对，panvk_debug 恒 0。 */
uint64_t panvk_debug;

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static struct pan_kmod_dev kdev;
static struct panvk_physical_device pdev;
static struct panvk_device dev;

int
main(void)
{
   const uint32_t wb = PAN_KMOD_BO_FLAG_WB_MMAP;
   const uint32_t wbc = PAN_KMOD_BO_FLAG_WB_MMAP_COHERENT;
   const uint32_t other = PAN_KMOD_BO_FLAG_GPU_UNCACHED |
                          PAN_KMOD_BO_FLAG_EXECUTABLE | PAN_KMOD_BO_FLAG_NO_MMAP;

   /* 1. 没有用户态缓存维护：两位一起剥掉，其它位不动 */
   {
      const uint32_t got = panvk_internal_bo_flags(false, wb | wbc | other);

      CHECK((got & wb) == 0, "no-sync: WB_MMAP still set (0x%x)", (unsigned)got);
      CHECK((got & wbc) == 0, "no-sync: WB_MMAP_COHERENT still set (0x%x)",
            (unsigned)got);
      CHECK((got & other) == other,
            "no-sync: other flags changed (0x%x, want 0x%x)", (unsigned)got,
            (unsigned)other);
   }

   /* 2. 有用户态缓存维护：原样返回（DRM 一侧） */
   {
      const uint32_t got = panvk_internal_bo_flags(true, wb | wbc | other);

      CHECK(got == (wb | wbc | other),
            "sync: flags changed (0x%x, want 0x%x)", (unsigned)got,
            (unsigned)(wb | wbc | other));
   }

   /* 假设备：物理设备与逻辑设备共用同一个内核设备 */
   pdev.kmod.dev = &kdev;
   dev.vk.physical = &pdev.vk;
   dev.kmod.dev = &kdev;
   /* 用户态没有 sync：与 Windows/ARM64 的 util_has_cache_ops() 为假同一个判据 */
   kdev.flags = PAN_KMOD_DEV_FLAG_MMAP_SYNC_THROUGH_KERNEL;
   kdev.props.supported_bo_flags = wb | wbc | PAN_KMOD_BO_FLAG_GPU_UNCACHED;

   /* 3a. 应用显式 HOST_CACHED 的 VkDeviceMemory：保留 WB_MMAP */
   {
      const uint32_t got = panvk_device_adjust_bo_flags(&dev, wb | wbc);

      CHECK((got & wb) != 0, "app: WB_MMAP dropped (0x%x)", (unsigned)got);
      CHECK((got & wbc) != 0, "app: WB_MMAP_COHERENT dropped (0x%x)",
            (unsigned)got);
   }

   /* 3b. 驱动内部池：两位都不带，GPU 侧能力标志保留 */
   {
      const uint32_t got = panvk_device_adjust_internal_bo_flags(
         &dev, wb | wbc | PAN_KMOD_BO_FLAG_GPU_UNCACHED);

      CHECK((got & wb) == 0, "internal: WB_MMAP still set (0x%x)", (unsigned)got);
      CHECK((got & wbc) == 0, "internal: WB_MMAP_COHERENT still set (0x%x)",
            (unsigned)got);
      CHECK((got & PAN_KMOD_BO_FLAG_GPU_UNCACHED) != 0,
            "internal: GPU_UNCACHED dropped (0x%x)", (unsigned)got);
   }

   /* 4. 内核报不出 WB_MMAP：两条路径都不带（与改动前相同） */
   kdev.props.supported_bo_flags = PAN_KMOD_BO_FLAG_GPU_UNCACHED;
   {
      const uint32_t app = panvk_device_adjust_bo_flags(&dev, wb);
      const uint32_t in = panvk_device_adjust_internal_bo_flags(&dev, wb);

      CHECK(app == 0, "no-wb: app path kept WB_MMAP (0x%x)", (unsigned)app);
      CHECK(in == 0, "no-wb: internal path kept WB_MMAP (0x%x)", (unsigned)in);
   }

   /* 5. 按内存类型属性位选 WB 标志，再接设备收敛（用户态没有 sync）。
    *    设备照常报两项 WB 能力，用来证明剥掉来自类型选择而不是设备不支持。 */
   kdev.props.supported_bo_flags = wb | wbc | PAN_KMOD_BO_FLAG_GPU_UNCACHED;
   {
      struct panvk_memory_type_table table;
      struct panvk_memory_type_table io_table;
      uint32_t flags_by_type[4];
      VkMemoryPropertyFlags f1, f2, f3;

      panvk_memory_type_table_fill(&table, false, true, true, true, true);
      CHECK(table.count == 4u, "types: count %u, want 4", (unsigned)table.count);
      CHECK(table.coherent_not_cached_idx == 1 &&
            table.cached_not_coherent_idx == 2 &&
            table.cached_coherent_idx == 3,
            "types: indices changed (1:%d 2:%d 3:%d)",
            table.coherent_not_cached_idx, table.cached_not_coherent_idx,
            table.cached_coherent_idx);

      /* 逐项构造真实的分配标志并过设备收敛 */
      for (uint32_t i = 0; i < table.count; i++) {
         flags_by_type[i] = panvk_memory_type_bo_flags(
            table.types[i].propertyFlags, false, wb);
         flags_by_type[i] = panvk_device_adjust_bo_flags(&dev, flags_by_type[i]);
      }

      /* 0：只有 DEVICE_LOCAL */
      CHECK(flags_by_type[0] == 0, "type 0: got WB flags (0x%x)",
            (unsigned)flags_by_type[0]);

      /* 1：HOST_VISIBLE | HOST_COHERENT（写合并）：绝不带两位中的任何一位 */
      f1 = table.types[1].propertyFlags;
      CHECK((f1 & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0 &&
            (f1 & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) == 0,
            "type 1: unexpected flags (0x%x)", (unsigned)f1);
      CHECK((flags_by_type[1] & (wb | wbc)) == 0,
            "type 1 coherent: WB flags set (0x%x)",
            (unsigned)flags_by_type[1]);

      /* 2：HOST_CACHED 且非一致：唯一的可缓存映射类型，带 WB_MMAP */
      f2 = table.types[2].propertyFlags;
      CHECK((f2 & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0 &&
            (f2 & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0,
            "type 2: unexpected flags (0x%x)", (unsigned)f2);
      CHECK((flags_by_type[2] & wb) != 0,
            "type 2 non-coherent cached: WB_MMAP missing (0x%x)",
            (unsigned)flags_by_type[2]);
      CHECK((flags_by_type[2] & wbc) == 0,
            "type 2 non-coherent cached: WB_MMAP_COHERENT set (0x%x)",
            (unsigned)flags_by_type[2]);

      /* 3：HOST_CACHED | HOST_COHERENT（非 IO 一致平台）：绝不带两位中的任何一位，
       *    底层走 WC；导出缓冲同样不带 */
      f3 = table.types[3].propertyFlags;
      CHECK((f3 & (VK_MEMORY_PROPERTY_HOST_CACHED_BIT |
                   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
               (VK_MEMORY_PROPERTY_HOST_CACHED_BIT |
                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
            "type 3: unexpected flags (0x%x)", (unsigned)f3);
      CHECK((flags_by_type[3] & (wb | wbc)) == 0,
            "type 3 cached coherent: WB flags set (0x%x)",
            (unsigned)flags_by_type[3]);
      CHECK(panvk_memory_type_bo_flags(f3, true, wb) == 0,
            "type 3 exported: WB flags set");
      CHECK(panvk_memory_type_bo_flags(f2, true, wb) == 0,
            "type 2 exported: WB flags set");

      /* IO 一致设备的第 1 种（HOST_CACHED | HOST_COHERENT）同样是 WC */
      panvk_memory_type_table_fill(&io_table, true, false, false, true, true);
      CHECK(io_table.io_coherent_idx == 1,
            "io-coherent: type at %d", io_table.io_coherent_idx);
      if (io_table.io_coherent_idx >= 0) {
         const uint32_t io_flags = panvk_memory_type_bo_flags(
            io_table.types[io_table.io_coherent_idx].propertyFlags, false, wb);

         CHECK((io_flags & (wb | wbc)) == 0,
               "io-coherent cached coherent: WB flags set (0x%x)",
               (unsigned)io_flags);
      }
   }

   printf("RESULT %s (%d failure(s))\n", failures ? "FAIL" : "PASS", failures);
   return failures ? 1 : 0;
}
