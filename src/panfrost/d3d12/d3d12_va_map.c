/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-MEM-GVA
 */

/*
 * 地址查找表的实现（模块文档 rk3588gpu-win/docs/d3d12/memory/gpu-va/ 的"查找表"
 * 一节）。
 *
 * 区间条目按起始地址存进红黑树（util/rb_tree.h）。这棵树的插入方向由比较函数
 * 的正负决定：现有结点比较小于新结点时新结点挂左边。比较函数按 mesa 树里地址
 * 查找的同一约定写成倒序（结点起始小于地址回正值，aub_mem 与 pvr_bo 的区间
 * 查找同款），整棵树由此按起始地址升序排列：rb_tree_first 是最小的起始，
 * rb_node_prev 是更小的起始。rb_tree_search_sloppy 沿同一比较下行，精确相等时
 * 返回它，否则返回与目的地址相邻的结点（floor 或 ceiling）；返回的条目起始
 * 大于目的地址（ceiling）时取它的前一个，得到"起始不大于目的地址的最后一个
 * 条目"，再判地址是否落在它的区间内，判一次即得结果。
 *
 * 每个条目是一个放缓冲的堆：堆建成时登记 [堆地址, 堆地址 + 堆大小) 与堆的
 * VkBuffer，堆拆除时注销。放置在堆里的缓冲不另登记，它们的地址都落在所在堆的
 * 区间里，查到的是堆的 VkBuffer 与堆内偏移。不同的堆的地址区间互不相交（逻辑
 * 设备的地址分配器保证），因此条目互不重叠。这与 vkd3d-proton 的地址表相同：每块
 * 分配建出时插入一条、释放时删除一条
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/memory.c:1271]、[参考: ext-src/vkd3d-proton/libs/vkd3d/memory.c:1359]。
 *
 * 保留缓冲另登记一条：区间是 [它的地址, 地址 + 资源大小)，资源大小是块数乘
 * 64 KiB，不是描述里的 Width。原因：保留缓冲按 64 KiB 块划分，末块整块属于该
 * 资源，与堆条目按整个堆的大小登记是同一口径。缓冲是它的稀疏 VkBuffer，条目另存
 * 保留资源本身。稀疏缓冲的地址同样由 PanVK 建缓冲时从逻辑设备的地址分配器取
 * （panvk_buffer.c 的 panvk_as_alloc），与堆的区间不相交。查找对两类条目同一
 * 判法；只有 d3d12_va_map_lookup_reserved 交出所属资源，供写入口记写记录。
 *
 * 登记交回条目的指针，注销按这个指针摘除。
 *
 * 锁的用法：查找只读树，取共享锁；登记、注销与销毁改树，取排他锁。SRWLOCK
 * 排他申请在同一线程不可重入：登记与注销都由堆与保留资源的建拆入口调用，表的锁
 * 内不调用别的模块，不与其它锁嵌套。查找在放开共享锁之后才交出 VkBuffer 与保留
 * 资源：它们的生存期跟随堆或保留资源，应用须保证它们比引用它们的命令列表活得更久
 * （D3D12 的对象生存期规则）。
 */

#include "d3d12_va_map.h"

#include <windows.h>

#include "d3d12_log.h"

/* 一个区间条目：红黑树结点、起始地址、大小、后端缓冲句柄与所属保留资源（堆的
 * 条目为 NULL）。条目地址按 rb_node_data 从 node 反推，node 不必是首成员。 */
struct d3d12_va_map_entry {
   struct rb_node node;
   uint64_t address;
   uint64_t size;
   void *buffer;
   const struct d3d12_resource *reserved;
};

/* 按起始地址比较，倒序约定（结点起始小于地址回正值）：util/rb_tree.h 的插入
 * 以"比较小于零挂左边"定方向，倒序比较让整棵树按起始地址升序排列，区间查找
 * 不必给条目另存辅助字段（aub_mem、pvr_bo 的同一做法）。插入用结点对结点的
 * 版本，查找用结点对地址的版本；两者同一次序。 */
static int
va_map_cmp_nodes(const struct rb_node *a, const struct rb_node *b)
{
   const struct d3d12_va_map_entry *ea =
      rb_node_data(struct d3d12_va_map_entry, a, node);
   const struct d3d12_va_map_entry *eb =
      rb_node_data(struct d3d12_va_map_entry, b, node);

   if (ea->address < eb->address)
      return 1;
   if (ea->address > eb->address)
      return -1;
   return 0;
}

static int
va_map_cmp_key(const struct rb_node *node, const void *key)
{
   const struct d3d12_va_map_entry *entry =
      rb_node_data(struct d3d12_va_map_entry, node, node);
   uint64_t address = *(const uint64_t *)key;

   if (entry->address < address)
      return 1;
   if (entry->address > address)
      return -1;
   return 0;
}

void
d3d12_va_map_init(struct d3d12_va_map *map)
{
   rb_tree_init(&map->tree);
   InitializeSRWLock(&map->lock);
}

void
d3d12_va_map_destroy(struct d3d12_va_map *map)
{
   struct rb_node *node;
   unsigned left = 0;

   AcquireSRWLockExclusive(&map->lock);
   node = rb_tree_first(&map->tree);
   while (node != NULL) {
      struct d3d12_va_map_entry *entry =
         rb_node_data(struct d3d12_va_map_entry, node, node);
      struct rb_node *next = rb_node_next(node);

      rb_tree_remove(&map->tree, node);
      HeapFree(GetProcessHeap(), 0, entry);
      left++;
      node = next;
   }
   ReleaseSRWLockExclusive(&map->lock);

   if (left > 0) {
      D3D12_LOG_ONCE("va map entries left",
                     "d3d12_va_map_destroy: %u address range(s) were not "
                     "unregistered by their heaps before the device was "
                     "destroyed, they are freed here",
                     left);
   }
}

static struct d3d12_va_map_entry *
va_map_register(struct d3d12_va_map *map, uint64_t address, uint64_t size,
                void *buffer, const struct d3d12_resource *reserved)
{
   struct d3d12_va_map_entry *entry;

   entry =
      (struct d3d12_va_map_entry *)HeapAlloc(GetProcessHeap(), 0, sizeof(*entry));
   if (entry == NULL) {
      D3D12_LOG_ONCE("va map oom",
                     "d3d12_va_map_register: out of memory for the entry of "
                     "address 0x%016llx size=%llu (buffer %p, reserved "
                     "resource %p), the range is not registered",
                     (unsigned long long)address, (unsigned long long)size,
                     buffer, (const void *)reserved);
      return NULL;
   }
   entry->address = address;
   entry->size = size;
   entry->buffer = buffer;
   entry->reserved = reserved;

   AcquireSRWLockExclusive(&map->lock);
   rb_tree_insert(&map->tree, &entry->node, va_map_cmp_nodes);
   ReleaseSRWLockExclusive(&map->lock);
   d3d12_log_verbose("d3d12_va_map_register: range 0x%016llx..0x%016llx "
                     "(size=%llu) registered for buffer %p (reserved resource "
                     "%p)",
                     (unsigned long long)address,
                     (unsigned long long)(address + size),
                     (unsigned long long)size, buffer, (const void *)reserved);
   return entry;
}

struct d3d12_va_map_entry *
d3d12_va_map_register(struct d3d12_va_map *map, uint64_t address,
                      uint64_t size, void *buffer)
{
   return va_map_register(map, address, size, buffer, NULL);
}

struct d3d12_va_map_entry *
d3d12_va_map_register_reserved(struct d3d12_va_map *map, uint64_t address,
                               uint64_t size, void *buffer,
                               const struct d3d12_resource *resource)
{
   return va_map_register(map, address, size, buffer, resource);
}

void
d3d12_va_map_unregister(struct d3d12_va_map *map,
                        struct d3d12_va_map_entry *entry)
{
   uint64_t address;

   /* 登记没有成功的堆没有条目：原因已在登记时写过。 */
   if (entry == NULL)
      return;

   address = entry->address;
   AcquireSRWLockExclusive(&map->lock);
   rb_tree_remove(&map->tree, &entry->node);
   ReleaseSRWLockExclusive(&map->lock);
   HeapFree(GetProcessHeap(), 0, entry);
   d3d12_log_verbose("d3d12_va_map_unregister: range starting at 0x%016llx "
                     "removed",
                     (unsigned long long)address);
}

/* address 是否落在 [start, start + size) 之内：比较用减法，两端都不回绕。 */
static bool
va_map_range_has(uint64_t start, uint64_t size, uint64_t address)
{
   return address >= start && address - start < size;
}

bool
d3d12_va_map_lookup_reserved(struct d3d12_va_map *map, uint64_t address,
                             void **out_buffer, uint64_t *out_offset,
                             uint64_t *out_size,
                             const struct d3d12_resource **out_reserved)
{
   struct rb_node *node;
   bool hit = false;

   *out_reserved = NULL;

   AcquireSRWLockShared(&map->lock);

   /* sloppy 返回查找路径上最后一个结点，它与目的地址相邻（floor 或 ceiling）。
    * 起始大于目的地址（比较函数回负值）时取前一个，得到 floor。 */
   node = rb_tree_search_sloppy(&map->tree, &address, va_map_cmp_key);
   if (node != NULL && va_map_cmp_key(node, &address) < 0)
      node = rb_node_prev(node);
   if (node != NULL) {
      const struct d3d12_va_map_entry *entry =
         rb_node_data(struct d3d12_va_map_entry, node, node);

      if (va_map_range_has(entry->address, entry->size, address)) {
         *out_buffer = entry->buffer;
         *out_offset = address - entry->address;
         *out_size = entry->size;
         *out_reserved = entry->reserved;
         hit = true;
      }
   }

   ReleaseSRWLockShared(&map->lock);
   return hit;
}

bool
d3d12_va_map_lookup(struct d3d12_va_map *map, uint64_t address,
                    void **out_buffer, uint64_t *out_offset, uint64_t *out_size)
{
   const struct d3d12_resource *reserved;

   return d3d12_va_map_lookup_reserved(map, address, out_buffer, out_offset,
                                       out_size, &reserved);
}

unsigned
d3d12_va_map_entry_count(struct d3d12_va_map *map)
{
   struct rb_node *node;
   unsigned count = 0;

   AcquireSRWLockShared(&map->lock);
   for (node = rb_tree_first(&map->tree); node != NULL; node = rb_node_next(node))
      count++;
   ReleaseSRWLockShared(&map->lock);
   return count;
}
