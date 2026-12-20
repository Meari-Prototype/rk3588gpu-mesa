/*
 * Copyright 2026 Google LLC
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-CC-PRE

#pragma once

#include <stdint.h>

/* 间接拷贝内核的工作组宽度与每块的字节数。工作组宽度是上游在 G610 MC4 上
 * 实测选定的值：命令流按大小算出的工作组数最多到这个宽度换算的上限。 */
#define PANLIB_COPY_MEM_INDIRECT_WG_SIZE    64
#define PANLIB_COPY_MEM_INDIRECT_CHUNK_SIZE 16

/* 一个线程从 off的块只搬 chunk 字节，最后一块夹到 size - chunk，避免越过
 * 源与目的的末尾。调用方保证 off < size 且 size >= chunk。内核与主机单测共用
 * 这一个取法，两边算出的块偏移一致。 */
static inline uint64_t
panlib_copy_mem_indirect_block_offset(uint64_t off, uint64_t size, uint32_t chunk)
{
   uint64_t last = size - chunk;

   return off < last ? off : last;
}
