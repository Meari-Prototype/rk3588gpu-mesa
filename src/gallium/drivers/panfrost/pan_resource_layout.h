/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panfrost 资源布局对外给出的几个量，与平铺资源布局的核对。
 *
 * 前端要按 panfrost 实际排出的布局寻址，不自己复写布局公式：线性纹理的层距、
 * 平铺纹理每一级每一层的起点与行距都经 gallium 的 resource_get_param 取
 * （pan_resource.c 的 panfrost_resource_get_param）：
 *   - PIPE_RESOURCE_PARAM_LAYER_STRIDE：相邻两层的字节距离。数组、立方取整条 mip 链
 *     的层距 array_stride_B；3D 纹理的"层"是深度切片，取该级的切片距离
 *     surface_stride_B；
 *   - PIPE_RESOURCE_PARAM_OFFSET：(level, layer) 的起点相对资源起点的字节偏移，即
 *     该级起点 offset_B 加 layer 个层距；
 *   - PIPE_RESOURCE_PARAM_STRIDE：该级一行像素（块压缩格式是一行块）的字节数。16x16
 *     交错布局里一行微块的字节数是它乘微块高（非压缩 16，块压缩 4）。
 *
 * 平铺资源（D3D11 Tier 1）的前端按"每级的字节数与偏移逐级相接、每级行距按 4096
 * 对齐、层距按 64 KiB 对齐"把 64 KiB 的块拆成地址段（d3d10umd TileLayout.h）。
 * pan_gpu_va_layout_check 在建资源时逐级核对 panfrost 排出的布局满足这些前提，
 * 不满足就拒绝建立并写出第一处不符的级、字段与取值，不让块落到错误的地址上。
 *
 * WDDM 共享的单级线性表面的行距与大小也在这里（pan_wddm_shared_linear_pitch）。
 *
 * 纯函数，只依赖标准头。pan_resource.c 与主机单测 pan_resource_layout_test.c 调用
 * 同一份。
 */
// 文档：D3D-GAL-PANF

#ifndef PAN_RESOURCE_LAYOUT_H
#define PAN_RESOURCE_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>

/* 一级的布局量，取自 pan_image_slice_layout */
struct pan_resource_level_layout {
   uint64_t offset_B;         /* 该级起点相对层起点 */
   uint64_t size_B;           /* 该级字节数（含全部采样平面） */
   uint32_t row_stride_B;     /* 线性：一行像素；交错：一行微块 */
   uint64_t surface_stride_B; /* 一个深度切片或一个采样平面的字节数 */
};

/* 层距。is_3d 时取该级的切片距离。 */
static inline uint64_t
pan_resource_layer_stride(bool is_3d, uint64_t array_stride_B,
                          const struct pan_resource_level_layout *level)
{
   return is_3d ? level->surface_stride_B : array_stride_B;
}

/* (level, layer) 的起点。layer 必须小于该级的层数（数组层数或该级深度），由调用方
 * 核过。 */
static inline uint64_t
pan_resource_layer_offset(bool is_3d, uint64_t array_stride_B,
                          const struct pan_resource_level_layout *level,
                          unsigned layer)
{
   return level->offset_B +
          (uint64_t)layer * pan_resource_layer_stride(is_3d, array_stride_B, level);
}

/* ---- 按块寻址 -------------------------------------------------------------
 *
 * GPU 块拷贝（pan_resource.c 的 panfrost_copy_blocks_gpu）按块寻址：一个"块"是
 * 块压缩格式的一个压缩块，或非压缩格式的一个像素。线性布局里块 (bx, by) 在
 * by × 行距 + bx × 块字节数。16x16 交错布局按微块排：微块边长 2^tile_shift 个块
 * （非压缩 16，块压缩 4，pan_layout.h 的 pan_u_interleaved_tile_size_el），一行
 * 微块的字节数是行距；微块内的次序把 y 的每一位复制成两位、与 x 的各位间隔展开
 * 后异或 [参考: src/panfrost/shared/pan_tiling.c 的 bit_duplication、space_4 与
 * pan_access_tiled_image_unaligned]。拷贝着色器按同一公式生成 NIR，主机单测
 * pan_resource_layout_test.c 拿它与 pan_tiling.c 的软件平铺逐块核对。 */

/* 低 4 位的各位间隔展开：第 i 位放到第 2i 位（pan_tiling.c 的 space_4）。 */
static inline uint32_t
pan_block_space4(uint32_t v)
{
   return (v & 1) | ((v & 2) << 1) | ((v & 4) << 2) | ((v & 8) << 3);
}

/* 块 (bx, by) 相对 (level, layer) 起点的字节偏移。tile_shift 为 0 表示线性布局，
 * 否则是 16x16 交错布局里微块边长的 log2（4 或 2）。row_stride_B：线性是一行块的
 * 字节数，交错是一行微块的字节数。 */
static inline uint64_t
pan_block_offset(unsigned tile_shift, uint32_t row_stride_B, unsigned block_B,
                 uint32_t bx, uint32_t by)
{
   if (tile_shift == 0)
      return (uint64_t)by * row_stride_B + (uint64_t)bx * block_B;

   const uint32_t mask = (1u << tile_shift) - 1;
   /* bit_duplication[v] 等于 space_4[v] × 3：每一位占相邻两位 */
   const uint32_t within =
      (pan_block_space4(by & mask) * 3) ^ pan_block_space4(bx & mask);
   const uint64_t tile = (uint64_t)(bx >> tile_shift) << (2 * tile_shift);

   return (uint64_t)(by >> tile_shift) * row_stride_B +
          (tile + within) * block_B;
}

enum pan_gpu_va_layout_status {
   PAN_GPU_VA_LAYOUT_OK = 0,
   /* 第 0 级不从层起点开始 */
   PAN_GPU_VA_LAYOUT_FIRST_OFFSET,
   /* 该级的起点不等于上一级的起点加字节数（前端逐级求和得到偏移） */
   PAN_GPU_VA_LAYOUT_OFFSET_CHAIN,
   /* 行距不是 row_align_B 的倍数（块拆段按 4096 对齐） */
   PAN_GPU_VA_LAYOUT_ROW_ALIGN,
   /* 切片距离不等于行距 × 微块行数、按 64 字节取整 */
   PAN_GPU_VA_LAYOUT_SURFACE_STRIDE,
   /* 字节数不等于切片距离 × 采样数 */
   PAN_GPU_VA_LAYOUT_LEVEL_SIZE,
   /* 层距不是 array_align_B 的倍数，或小于一条 mip 链 */
   PAN_GPU_VA_LAYOUT_ARRAY_STRIDE,
   /* 最后一层的最后一级超出预留段 */
   PAN_GPU_VA_LAYOUT_RESERVATION,
};

static inline const char *
pan_gpu_va_layout_status_name(enum pan_gpu_va_layout_status status)
{
   switch (status) {
   case PAN_GPU_VA_LAYOUT_OK:
      return "ok";
   case PAN_GPU_VA_LAYOUT_FIRST_OFFSET:
      return "level 0 does not start at the layer start";
   case PAN_GPU_VA_LAYOUT_OFFSET_CHAIN:
      return "level offset is not the previous offset plus its size";
   case PAN_GPU_VA_LAYOUT_ROW_ALIGN:
      return "row stride is not a multiple of the row alignment";
   case PAN_GPU_VA_LAYOUT_SURFACE_STRIDE:
      return "surface stride is not row stride x tile rows aligned to 64";
   case PAN_GPU_VA_LAYOUT_LEVEL_SIZE:
      return "level size is not surface stride x samples";
   case PAN_GPU_VA_LAYOUT_ARRAY_STRIDE:
      return "array stride is not aligned or shorter than one mip chain";
   case PAN_GPU_VA_LAYOUT_RESERVATION:
      return "last layer runs past the reserved range";
   }
   return "unknown";
}

/* 逐级核对平铺资源的布局。levels[l].tile_rows 由 tile_rows[l] 给出（该级的微块
 * 行数）。返回第一处不符；*bad_level 写那一级（层距与预留段的不符写 nr_levels）。 */
static inline enum pan_gpu_va_layout_status
pan_gpu_va_layout_check(const struct pan_resource_level_layout *levels,
                        const uint32_t *tile_rows, unsigned nr_levels,
                        unsigned nr_samples, uint64_t array_stride_B,
                        unsigned array_size, uint32_t row_align_B,
                        uint32_t array_align_B, uint64_t reservation_B,
                        unsigned *bad_level)
{
   uint64_t chain_end = 0;

   for (unsigned l = 0; l < nr_levels; l++) {
      const struct pan_resource_level_layout *lv = &levels[l];
      const uint64_t surface =
         (((uint64_t)lv->row_stride_B * tile_rows[l]) + 63) & ~(uint64_t)63;

      *bad_level = l;

      if (l == 0 && lv->offset_B != 0)
         return PAN_GPU_VA_LAYOUT_FIRST_OFFSET;
      if (l > 0 && lv->offset_B != chain_end)
         return PAN_GPU_VA_LAYOUT_OFFSET_CHAIN;
      if (row_align_B && lv->row_stride_B % row_align_B)
         return PAN_GPU_VA_LAYOUT_ROW_ALIGN;
      if (lv->surface_stride_B != surface)
         return PAN_GPU_VA_LAYOUT_SURFACE_STRIDE;
      if (lv->size_B != lv->surface_stride_B * nr_samples)
         return PAN_GPU_VA_LAYOUT_LEVEL_SIZE;

      chain_end = lv->offset_B + lv->size_B;
   }

   *bad_level = nr_levels;

   if ((array_align_B && array_stride_B % array_align_B) ||
       array_stride_B < chain_end)
      return PAN_GPU_VA_LAYOUT_ARRAY_STRIDE;

   if (array_size == 0 ||
       (uint64_t)(array_size - 1) * array_stride_B + chain_end > reservation_B)
      return PAN_GPU_VA_LAYOUT_RESERVATION;

   return PAN_GPU_VA_LAYOUT_OK;
}

/* ---- WDDM 共享的单级线性表面 ----------------------------------------------
 *
 * D3D 用户态驱动建单级、单层的共享线性纹理时，第 0 级的行距与分配大小按这一条
 * 规则定（pan_resource.c 的 panfrost_wddm_shared_linear_layout 调它，再交显式布局
 * 核对）：行距是一行块的字节数（util_format_get_stride）按 row_pitch_align 向上
 * 取整，行数是块行数（util_format_get_nblocksy），分配大小是两者之积。块压缩格式
 * 一行块覆盖 4 个像素行，按像素宽乘块字节、乘像素高会把行距与行数各多算 4 倍。
 * 对齐值由调用方给：显示路径要求扫描缓冲的行距是 256 字节的倍数，这个对齐属于
 * 内核与用户态的共享约定。
 * 返回 false 表示对齐值为 0 或结果超出 32 位行距。 */
static inline bool
pan_wddm_shared_linear_pitch(uint64_t row_bytes, uint32_t block_rows,
                             uint32_t row_pitch_align, uint32_t *out_pitch,
                             uint64_t *out_size)
{
   uint64_t pitch;

   if (row_pitch_align == 0)
      return false;
   pitch = (row_bytes + row_pitch_align - 1) / row_pitch_align * row_pitch_align;
   if (pitch == 0 || pitch > UINT32_MAX)
      return false;
   *out_pitch = (uint32_t)pitch;
   *out_size = pitch * block_rows;
   return true;
}

#endif /* PAN_RESOURCE_LAYOUT_H */
