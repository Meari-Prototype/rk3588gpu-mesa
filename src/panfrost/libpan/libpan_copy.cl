/*
 * Copyright 2026 Google LLC
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-CC-PRE
#include "compiler/libcl/libcl.h"
#include "libpan_copy.h"

#if PAN_ARCH >= 10
/* 从 GPU 内存里的 VkCopyMemoryIndirectCommandKHR 读源地址、目的地址与大小，
 * 按块搬运。命令流算出的工作组数可能少于按大小算出的组数（v10 没有移位
 * 指令，只取近似上限），所以每个线程循环到整个大小搬完为止。命令只保证
 * 4 字节对齐，地址与大小都按 32 位字读。 */
KERNEL(PANLIB_COPY_MEM_INDIRECT_WG_SIZE)
panlib_copy_mem_indirect(global const uint32_t *cmd)
{
   uintptr_t src = upsample(cmd[1], cmd[0]);
   uintptr_t dst = upsample(cmd[3], cmd[2]);
   uint64_t size = upsample(cmd[5], cmd[4]);

   bool use_16B = size >= PANLIB_COPY_MEM_INDIRECT_CHUNK_SIZE;
   uint32_t chunk = use_16B ? PANLIB_COPY_MEM_INDIRECT_CHUNK_SIZE : 4;
   uint64_t stride =
      (uint64_t)cl_num_groups.x * PANLIB_COPY_MEM_INDIRECT_WG_SIZE * chunk;

   for (uint64_t off = (uint64_t)cl_global_id.x * chunk; off < size;
        off += stride) {
      uint64_t o = panlib_copy_mem_indirect_block_offset(off, size, chunk);

      if (use_16B) {
         uint4 data = vload4(0, (global uint32_t *)(src + o));
         vstore4(data, 0, (global uint32_t *)(dst + o));
      } else {
         *(global uint32_t *)(dst + o) = *(global uint32_t *)(src + o);
      }
   }
}
#endif
