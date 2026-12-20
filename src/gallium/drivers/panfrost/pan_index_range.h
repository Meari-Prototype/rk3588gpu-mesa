/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 索引缓冲在一次绘制里可读的范围：从起始索引到缓冲末尾（pipe_resource 的 width0）。
 *
 * 绘制给出的起始索引与索引数只受应用约束，可以越过缓冲末尾。越界的读取结果为 0
 * [参考: D3D11.3 功能规范:
 * 10721-10725，8.19.2 "Any calculated address that would fall out of bounds for a
 * Buffer being accessed results in out-of-bounds behavior being invoked, where the
 * return is 0"]，硬件与 GPU 一侧的取索引都只能读到缓冲之内：
 *   - v10 起的 IDVS 绘制按 INDEX_BUFFER_SIZE 限界，越界的索引读到 0；PanVK 对空的
 *     索引缓冲描述符依赖同一行为 [参考: src/panfrost/vulkan/panvk_vX_cmd_draw.c
 *     的 CmdBindIndexBuffer2 一段注释 "rely on out-of-bounds behavior against the
 *     zero size of the buffer ... only works for v10+"]。直接绘制把它设成本次读的
 *     字节数夹到缓冲末尾（pan_csf.c），间接绘制设成整个缓冲的完整项（pan_cmdstream.c）。
 *   - 几何链与细分链的 GPU 取索引按可用项数限界（pan_gs.c、pan_tess.c）：poly_load_index
 *     对越界的索引读第 0 项以免越界访问，结果置 0。
 *   - v9 及以前在 CPU 上算索引的最小、最大值（pan_helpers.c 的
 *     panfrost_get_index_buffer_bounded），读的范围同样夹到缓冲末尾，不映射缓冲
 *     之外的内存。这几代硬件没有索引缓冲的大小字段（PanVK 同一段注释），硬件
 *     取索引本身不限界。
 * 因此前端为没绑索引缓冲的绘制建的全零缓冲不必盖住全部索引：越过它末尾的索引同样
 * 读到 0。
 *
 * 纯函数，只依赖标准头；驱动与 pan_index_range_test.c 用同一份。
 */
// 文档：D11-TESS-CHAIN

#ifndef PAN_INDEX_RANGE_H
#define PAN_INDEX_RANGE_H

#include <stdint.h>

/* 从字节偏移 offset_B 起，缓冲里完整的索引项数。index_size 为 0 或偏移不在缓冲内
 * 时为 0；超过 32 位时取 UINT32_MAX。 */
static inline uint32_t
pan_index_range_el(uint64_t width0, uint64_t offset_B, unsigned index_size)
{
   if (index_size == 0 || width0 <= offset_B)
      return 0;

   const uint64_t n = (width0 - offset_B) / index_size;

   return n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}

/* 一次直接绘制从起始索引 start 起读 count 个索引时，实际能读的字节数：
 * count × index_size，夹到缓冲末尾。超过 32 位时取能表示的最大整项数。 */
static inline uint32_t
pan_index_draw_bytes(uint64_t width0, uint32_t start, uint32_t count,
                     unsigned index_size)
{
   const uint32_t avail =
      pan_index_range_el(width0, (uint64_t)start * index_size, index_size);
   const uint32_t n = count < avail ? count : avail;
   const uint64_t bytes = (uint64_t)n * index_size;

   if (bytes > UINT32_MAX)
      return index_size ? (uint32_t)(UINT32_MAX / index_size) * index_size : 0;
   return (uint32_t)bytes;
}

#endif /* PAN_INDEX_RANGE_H */
