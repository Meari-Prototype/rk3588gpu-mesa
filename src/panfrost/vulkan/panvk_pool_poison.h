/*
 * Copyright (c) 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-DEV

#ifndef PANVK_POOL_POISON_H
#define PANVK_POOL_POISON_H

/*
 * 内存池后备块的哨兵值（纯函数，不含设备类型，主机单测直接包含）。
 *
 * 用途：上板实验开关 PAN_WDDM_COHERENCY_DIAG=pool_poison（pan_wddm_kmod.h）打开时，
 * panvk_mempool.c 在内存池把一个后备块交给调用者之前，把整块按 64 位字填成
 *
 *    PANVK_POOL_POISON_BASE + (池号 << 28) + 块内字节偏移
 *
 * 这些值落在 Windows 后端从不映射的 GPU 地址区间（开发板实测：进程的用户映射在
 * 0x1E3000000～0x1FFFFF000，内核对象预留区从 0x200000 起，共 256 MiB）。GPU 把池里
 * 没有初始化的字当作指针解引用时，
 * 页错误的地址等于哨兵值加上被访问字段的偏移，由它可以直接读出是哪个池、块内哪个
 * 偏移处的字没有被写过。内核驱动的页错误诊断按同一公式解码（rk3588gpu-win 仓库
 * driver/pfscene.h 的 RkgPfsPoisonDecode），两处的常量必须一致。
 *
 * 池号是池的标签（panvk_pool_properties.label）的 8 位散列。mempool 在每个池号第一次
 * 出现时写一行日志给出标签，离线按日志把池号对回池；两个标签散列到同一池号时日志里
 * 会出现两行，一看即知。
 *
 * 无参考：上游 PanVK 没有这类诊断。
 */

#include <stddef.h>
#include <stdint.h>

#define PANVK_POOL_POISON_BASE      0x00007E0000000000ull
#define PANVK_POOL_POISON_ID_SHIFT  28
#define PANVK_POOL_POISON_OFF_MASK  0x0FFFFFFFull

/* 标签的 8 位散列：32 位 FNV-1a 折成 8 位。NULL 与空串回 0 */
static inline uint8_t
panvk_pool_poison_id(const char *label)
{
   uint32_t h = 2166136261u;

   if (label == NULL || label[0] == '\0')
      return 0;

   for (const char *c = label; *c; c++) {
      h ^= (uint8_t)*c;
      h *= 16777619u;
   }

   return (uint8_t)(h ^ (h >> 8) ^ (h >> 16) ^ (h >> 24));
}

/* 池号 id 的块在字节偏移 offset 处的哨兵值。偏移只取低 28 位（块不超过 256 MiB） */
static inline uint64_t
panvk_pool_poison_word(uint8_t id, uint64_t offset)
{
   return PANVK_POOL_POISON_BASE | ((uint64_t)id << PANVK_POOL_POISON_ID_SHIFT) |
          (offset & PANVK_POOL_POISON_OFF_MASK);
}

/*
 * 把 [cpu, cpu + size) 填成哨兵。cpu 是块的 CPU 映射（写合并），按对齐的 8 字节写；
 * size 不是 8 的倍数时末尾不足 8 字节的部分不写。
 */
static inline void
panvk_pool_poison_fill(void *cpu, size_t size, uint8_t id)
{
   volatile uint64_t *w = (volatile uint64_t *)cpu;
   const size_t words = size / sizeof(uint64_t);

   for (size_t i = 0; i < words; i++)
      w[i] = panvk_pool_poison_word(id, (uint64_t)i * sizeof(uint64_t));
}

#endif
