/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 32 位下 hash_table_u64 的键是另分配的 hash_key_u64，释放表时由一个挂在表下的
 * 析构回调遍历条目数组、逐个 FREE。表扩容后条目数组是另分配的 ralloc 块；它若先于析构回调
 * 释放，回调就读写已释放的内存（开发板 x86 用户态驱动编译着色器时偶发访问违例）。
 *
 * 本测试在扩容后的条目数组上挂一个析构回调：数组释放时所有条目的键应已被清成 NULL，
 * 说明键的析构回调先运行。64 位下键直接存在条目里，没有这个析构回调，测试跳过。
 * 文档：D3D-LOAD-FWD
 */

#undef NDEBUG

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "util/hash_table.h"
#include "util/ralloc.h"

enum free_path {
   FREE_PARENT,  /* 释放父 context，同 bifrost 编译完 ralloc_free(ctx) */
   FREE_DESTROY, /* _mesa_hash_table_u64_destroy */
};

static struct hash_entry *watched_table;
static unsigned watched_size;
static bool array_freed;
static unsigned keys_left;

static void
array_destructor(void *ptr)
{
   struct hash_entry *table = ptr;

   assert(table == watched_table);
   array_freed = true;
   keys_left = 0;
   for (unsigned i = 0; i < watched_size; i++) {
      if (table[i].key != NULL)
         keys_left++;
   }
}

/* 低 32 位像 bi_index 的 SSA 号，高 32 位也有取值；避开保留键 0 和 1。 */
static uint64_t
key_of(unsigned i)
{
   return ((uint64_t)(i % 4) << 32) | (uint64_t)(i + 2);
}

static int
run(unsigned count, unsigned removed, enum free_path path)
{
   const char *path_name = path == FREE_PARENT ? "free-parent" : "destroy";
   void *parent = ralloc_context(NULL);
   struct hash_table_u64 *ht = _mesa_hash_table_u64_create(parent);
   int failures = 0;

   assert(ht);
   for (unsigned i = 0; i < count; i++)
      _mesa_hash_table_u64_insert(ht, key_of(i), (void *)(uintptr_t)(i + 1));
   /* 删掉一部分再补回同样多，走一遍有删除标记时的同尺寸重排。 */
   for (unsigned i = 0; i < removed; i++)
      _mesa_hash_table_u64_remove(ht, key_of(i));
   for (unsigned i = 0; i < removed; i++)
      _mesa_hash_table_u64_insert(ht, key_of(count + i), (void *)(uintptr_t)(count + i + 1));

   for (unsigned i = removed; i < count + removed; i++) {
      if (_mesa_hash_table_u64_search(ht, key_of(i)) != (void *)(uintptr_t)(i + 1)) {
         printf("FAIL count=%u removed=%u %s: lookup of key %u lost\n",
                count, removed, path_name, i);
         failures++;
      }
   }

   watched_table = ht->table.table;
   watched_size = ht->table.size;
   array_freed = false;
   keys_left = 0;
   bool rehashed = watched_table != ht->table._initial_storage;
   if (rehashed)
      ralloc_set_destructor(watched_table, array_destructor);

   if (path == FREE_DESTROY)
      _mesa_hash_table_u64_destroy(ht);
   ralloc_free(parent);

   if (rehashed && !array_freed) {
      printf("FAIL count=%u removed=%u %s: entries array was not freed\n",
             count, removed, path_name);
      failures++;
   }
   if (keys_left) {
      printf("FAIL count=%u removed=%u %s: %u keys still set when the entries "
             "array (size %u) was freed; the key destructor ran after it\n",
             count, removed, path_name, keys_left, watched_size);
      failures++;
   }
   if (!failures)
      printf("ok   count=%u removed=%u %s: rehashed=%d size=%u\n",
             count, removed, path_name, rehashed, watched_size);
   return failures;
}

int
main(void)
{
   if (sizeof(void *) == 8) {
      printf("SKIP: 64-bit hash_table_u64 stores keys in the entries, no key destructor\n");
      return 77;
   }

   /* 16 条不扩容；17 条第一次扩容；22、46 是开发板两份转储里出事的表（43 格、73 格）；
    * 1000 条多次扩容。 */
   static const unsigned counts[] = { 16, 17, 22, 46, 1000 };
   int failures = 0;

   for (unsigned i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
      failures += run(counts[i], 0, FREE_PARENT);
      failures += run(counts[i], 0, FREE_DESTROY);
      failures += run(counts[i], counts[i] / 2, FREE_PARENT);
   }

   printf("RESULT %s failures=%d\n", failures ? "FAIL" : "PASS", failures);
   return failures ? 1 : 0;
}
