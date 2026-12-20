/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 内存类型表的单测（meson test，套件 panvk，名称按被测模块的文档号
 * VK-DEV-MEM）。被测代码是 panvk_memory_type_rules.h 的纯函数
 * panvk_memory_type_table_fill：panvk_physical_device.c 的 get_device_heaps 按
 * kmod 报的外部属性调它填出整张表，这里传同一组属性。
 *
 * 用例（次序参数取物理设备实际传的值：coherent_before_cached = true，缺省
 * "写合并（HOST_COHERENT）在前、非一致的 HOST_CACHED 在后"）：
 *   1. 本平台（开发板实测）：设备不 IO 一致、kmod 报 WB_MMAP 与
 *      WB_MMAP_COHERENT，表是四项：0 只有 DEVICE_LOCAL，1 写合并的主机可见类型，
 *      2 非一致的 HOST_CACHED，3 HOST_CACHED | HOST_COHERENT。断言写合并那种的
 *      下标小于可缓存那种，且 HOST_VISIBLE | HOST_COHERENT | HOST_CACHED 那一项
 *      还在表里（CTS m_encodeBuffer 的 186 条依赖它，不能删）。类型 3 只是向
 *      应用报这组属性，底层映射走 WC（panvk_memory_type_bo_flags 不给它 WB 标志，
 *      见 panvk_device_bo_flags_test），属性位与顺序保持不变。
 *   2. 旧内核（没有 RKGPU_CAP_BO_WB_MMAP）：只有两项，没有带 HOST_CACHED 的类型，
 *      与改动前逐项相同。
 *   3. 只有 WB_MMAP、没有 WB_MMAP_COHERENT（DRM 的 panthor 后端那种情形）：三项，
 *      带 HOST_CACHED 的那一种不承诺一致，排在写合并那种之后。
 *   4. IO 一致的设备：带 HOST_CACHED 与 HOST_COHERENT 的类型从第二项起就成立，
 *      表项数与次序照上游（第 1 项是 IO 一致那种，第 2 项写合并）。
 *   5. 四种同时成立（IO 一致且两种 WB 都报）：表满四项，第 1 种已经同时可缓存与
 *      一致，第 4 种不重复报。
 *   6. NO_WB_MMAP 调试开关（allow_wb_mmap = false）去掉两种可缓存的类型，只留下
 *      只有 DEVICE_LOCAL 的一种与写合并的一种。
 *   7. 次序开关两个方向：coherent_before_cached = true（缺省，物理设备实际传的值）
 *      写合并在下标 1；false（CACHED_BEFORE_COHERENT 打开）换回上游次序。两种方向
 *      下第 4 种（HOST_CACHED | HOST_COHERENT）都在末尾。
 *
 * 只输出文本，不建 Vulkan 设备、不访问开发板。末行 RESULT PASS，退出码非 0 表示失败。
 * 文档：VK-DEV-MEM
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "panvk_memory_type_rules.h"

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

#define DL (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
#define DL_VIS (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |                          \
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
#define DL_VIS_CACHED (DL_VIS | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
#define DL_VIS_COHERENT (DL_VIS | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
#define DL_VIS_CACHED_COHERENT (DL_VIS_CACHED | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)

/* 报给应用的属性快照：逐项写属性位与堆号 */
static void
check_table(const char *name, const struct panvk_memory_type_table *table,
            const VkMemoryPropertyFlags *want, uint32_t want_count)
{
   CHECK(table->count == want_count, "%s: count %u, want %u", name,
         (unsigned)table->count, (unsigned)want_count);

   for (uint32_t i = 0; i < table->count && i < want_count; i++) {
      CHECK(table->types[i].propertyFlags == want[i],
            "%s: type %u flags 0x%x, want 0x%x", name, (unsigned)i,
            (unsigned)table->types[i].propertyFlags, (unsigned)want[i]);
      CHECK(table->types[i].heapIndex == 0, "%s: type %u heap %u", name,
            (unsigned)i, (unsigned)table->types[i].heapIndex);
   }

   /* 类型表里每一项的属性位都唯一：应用按属性位挑类型，两种同属性的类型没有
    * 意义，也会让 selectBestMemoryType 的取舍变得不确定 */
   for (uint32_t i = 0; i < table->count; i++) {
      for (uint32_t j = i + 1; j < table->count; j++)
         CHECK(table->types[i].propertyFlags != table->types[j].propertyFlags,
               "%s: types %u and %u have the same flags 0x%x", name,
               (unsigned)i, (unsigned)j,
               (unsigned)table->types[i].propertyFlags);
   }
}

int
main(void)
{
   struct panvk_memory_type_table table;

   /* 1. 本平台：不 IO 一致，两种 WB 都报（内核报出 RKGPU_CAP_BO_WB_MMAP）。
    *    次序取物理设备实际传的缺省值（coherent_before_cached = true）。 */
   {
      static const VkMemoryPropertyFlags want[] = {
         DL, DL_VIS_COHERENT, DL_VIS_CACHED, DL_VIS_CACHED_COHERENT,
      };

      panvk_memory_type_table_fill(&table, false, true, true, true, true);
      check_table("board", &table, want, 4u);
      CHECK(table.io_coherent_idx == -1, "board: no IO-coherent type");
      CHECK(table.coherent_not_cached_idx == 1,
            "board: write-combined type at 1, got %d",
            table.coherent_not_cached_idx);
      CHECK(table.cached_not_coherent_idx == 2,
            "board: cached type at 2, got %d",
            table.cached_not_coherent_idx);
      CHECK(table.cached_coherent_idx == 3,
            "board: cached-and-coherent type at 3, got %d",
            table.cached_coherent_idx);
      /* 报出的属性位不变（T495 的视频 CTS 按属性位挑类型），底层走 WC 由
       * panvk_memory_type_bo_flags 决定，不在这里改表 */
      CHECK(table.types[3].propertyFlags == DL_VIS_CACHED_COHERENT,
            "board: type 3 flags changed (0x%x)",
            (unsigned)table.types[3].propertyFlags);

      /* 缺省次序：写合并（HOST_COHERENT）的下标小于非一致的 HOST_CACHED */
      CHECK(table.coherent_not_cached_idx < table.cached_not_coherent_idx,
            "board: write-combined type must come before the cached one (%d < %d)",
            table.coherent_not_cached_idx, table.cached_not_coherent_idx);

      /* 视频的码流缓冲要这一组属性：表里必须有恰好这一项，且不能因为换位被删掉 */
      uint32_t video_host_visible = 0;
      for (uint32_t i = 0; i < table.count; i++) {
         const VkMemoryPropertyFlags f = table.types[i].propertyFlags;
         if ((f & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                   VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) ==
             (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
              VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
            video_host_visible++;
      }
      CHECK(video_host_visible == 1,
            "board: exactly one host-visible, coherent, cached type (got %u)",
            (unsigned)video_host_visible);
   }

   /* 2. 旧内核：不报任何 WB 能力，表与改动前相同 */
   {
      static const VkMemoryPropertyFlags want[] = {DL, DL_VIS_COHERENT};

      panvk_memory_type_table_fill(&table, false, false, false, true, true);
      check_table("no-wb", &table, want, 2u);
      CHECK(table.cached_not_coherent_idx == -1, "no-wb: no cached type");
      CHECK(table.cached_coherent_idx == -1,
            "no-wb: no cached-and-coherent type");
   }

   /* 3. 只有可缓存映射、不承诺一致（DRM 后端的 WB_MMAP） */
   {
      static const VkMemoryPropertyFlags want[] = {
         DL, DL_VIS_COHERENT, DL_VIS_CACHED,
      };

      panvk_memory_type_table_fill(&table, false, true, false, true, true);
      check_table("wb-only", &table, want, 3u);
      CHECK(table.cached_coherent_idx == -1,
            "wb-only: no cached-and-coherent type");
      CHECK(table.cached_not_coherent_idx == 2, "wb-only: cached type at 2, got %d",
            table.cached_not_coherent_idx);
   }

   /* 4. IO 一致的设备：第 1 种就是 HOST_CACHED | HOST_COHERENT，换位只动它后面的
    *    写合并那种 */
   {
      static const VkMemoryPropertyFlags want[] = {
         DL, DL_VIS_CACHED_COHERENT, DL_VIS_COHERENT,
      };

      panvk_memory_type_table_fill(&table, true, false, false, true, true);
      check_table("io-coherent", &table, want, 3u);
      CHECK(table.io_coherent_idx == 1, "io-coherent: type at 1, got %d",
            table.io_coherent_idx);
   }

   /* 5. IO 一致且两种 WB 都报：第 1 种已经同时可缓存与一致，第 4 种不重复报 */
   {
      static const VkMemoryPropertyFlags want[] = {
         DL, DL_VIS_CACHED_COHERENT, DL_VIS_COHERENT, DL_VIS_CACHED,
      };

      panvk_memory_type_table_fill(&table, true, true, true, true, true);
      check_table("all", &table, want, 4u);
      CHECK(table.io_coherent_idx == 1 && table.coherent_not_cached_idx == 2 &&
            table.cached_not_coherent_idx == 3 &&
            table.cached_coherent_idx == -1,
            "all: IO-coherent type already has HOST_CACHED, no extra type");
   }

   /* 6. NO_WB_MMAP：两种可缓存的类型一起去掉 */
   {
      static const VkMemoryPropertyFlags want[] = {DL, DL_VIS_COHERENT};

      panvk_memory_type_table_fill(&table, false, true, true, false, true);
      check_table("no-wb-mmap", &table, want, 2u);
      CHECK(table.cached_coherent_idx == -1,
            "no-wb-mmap: no cached-and-coherent type");
   }

   /* 7. 次序开关两个方向：true（缺省）写合并在下标 1；false 换回上游次序。
    *    两种方向下 HOST_CACHED | HOST_COHERENT 的那一种都在末尾。 */
   {
      panvk_memory_type_table_fill(&table, false, true, true, true, true);
      CHECK(table.count == 4u, "swap/default: count %u, want 4",
            (unsigned)table.count);
      CHECK(table.types[1].propertyFlags == DL_VIS_COHERENT &&
            table.types[2].propertyFlags == DL_VIS_CACHED,
            "swap/default: write-combined type before the cached one");
      CHECK(table.types[3].propertyFlags == DL_VIS_CACHED_COHERENT,
            "swap/default: cached-and-coherent type stays last");

      panvk_memory_type_table_fill(&table, false, true, true, true, false);
      CHECK(table.count == 4u, "swap/reversed: count %u, want 4",
            (unsigned)table.count);
      CHECK(table.types[1].propertyFlags == DL_VIS_CACHED &&
            table.types[2].propertyFlags == DL_VIS_COHERENT,
            "swap/reversed: cached type before the write-combined one");
      CHECK(table.types[3].propertyFlags == DL_VIS_CACHED_COHERENT,
            "swap/reversed: cached-and-coherent type stays last");
   }

   printf("RESULT %s (%d failure(s))\n", failures ? "FAIL" : "PASS", failures);
   return failures ? 1 : 0;
}
