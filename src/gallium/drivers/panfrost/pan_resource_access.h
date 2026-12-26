/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 资源的 CPU 访问路径与 GPU 拷贝的几条判定（pan_resource.c 的 panfrost_ptr_map、
 * panfrost_map_would_block、panfrost_resource_copy_region 与布局选择调用）。
 *
 *   - 暂存纹理按线性建：PIPE_USAGE_STAGING 的非深度模板纹理只给 CPU 读写，交错或
 *     压缩布局每次映射都要软件转换或暂存 blit [参考: src/gallium/drivers/freedreno/
 *     freedreno_resource.c 的布局选择，PIPE_USAGE_STAGING 且非深度模板取线性]。
 *   - 经暂存资源映射：AFBC、AFRC 没有软件读写例程；只有 GPU 地址的平铺资源与导入
 *     时标了 PIPE_RESOURCE_FLAG_UNMAPPABLE 的分配没有 CPU 映射（p_defines.h 中该标志的注释：
 *     意味着经暂存资源传输）。
 *   - GPU 块拷贝能不能做（pan_copy_blocks_ok，见文件末一节）：blit 不了的纹理
 *     （块压缩、不可渲染的格式）在 resource_copy_region 与暂存往返里都走它；经暂存
 *     资源映射的资源在 blit 与块拷贝都不支持时拒绝映射（pan_resource.c 的
 *     panfrost_staging_roundtrip_ok）。
 *   - GPU 缓冲拷贝一个线程拷几字节：两边地址与长度都能整除的最大单元（16、4、1）。
 *   - GPU 纹理拷贝的视图格式：两边同一格式族、不是浮点与 SNORM 时取去掉 sRGB 的
 *     格式；其余换同字节数的 UINT，逐位保留（radeonsi si_gfx_copy_image 同一做法
 *     [参考: src/gallium/drivers/radeonsi/si_blit.c 的 si_gfx_copy_image]）。
 *
 * 纯函数。驱动与主机单测 pan_resource_access_test.c 调用同一份。
 */
// 文档：D3D-GAL-PANF

#ifndef PAN_RESOURCE_ACCESS_H
#define PAN_RESOURCE_ACCESS_H

#include <stdbool.h>
#include <stdint.h>

#include "pipe/p_defines.h"
#include "util/format/u_format.h"

static inline bool
pan_staging_is_linear(enum pipe_resource_usage usage, enum pipe_format format)
{
   return usage == PIPE_USAGE_STAGING &&
          !util_format_is_depth_or_stencil(format);
}

static inline bool
pan_map_uses_staging(bool afbc, bool afrc, bool gpu_va_only, bool unmappable)
{
   return afbc || afrc || gpu_va_only || unmappable;
}

/* 带 DISCARD_RANGE 的映射能不能按"旧内容作废"处理（pan_resource.c 的
 * panfrost_can_discard，映射与解除映射两处调用）：范围盖住整个资源，且不是非同步
 * 映射、持久映射、共享 BO。没有 BO 的资源（只有 GPU 地址的平铺资源，经暂存资源
 * 映射）不按作废处理，保留旧内容：没有 BO 可查共享标志，按保守的一边取。 */
static inline bool
pan_map_can_discard(bool discard_range, bool unsynchronized, bool persistent,
                    bool covers_resource, bool has_bo, bool bo_shared)
{
   return discard_range && !unsynchronized && !persistent && covers_resource &&
          has_bo && !bo_shared;
}

/* ---- 写者表的查找：一份分配上的全部资源对象 ------------------------------
 *
 * 写者表（pan_context.h 的 writers）的键是资源对象，值是有一个还没交出的写批的批。
 * 一份分配被拆成多个资源对象时（d3d10umd 的视频格式资源按平面导入成 VideoResource
 * 的 alias[0] 亮度与 alias[1] 色度，另有 compact[] 与 packed422），这些资源对象共用
 * 同一块 BO（pan_resource.c 的 WDDM 导入按分配句柄去重，pan_bo_wddm.c 的
 * panfrost_bo_import_wddm），按其中一个查表查不到另一个上的写批：读映射亮度别名时，
 * 色度别名上的写批既不交出也不等，CPU 读到旧色度。
 *
 * 所以查表按"写这份分配"判，不按"写这个资源对象"：键相同，或键不同而两块 BO 相同
 * （同一块 BO 的另一个资源对象）都算命中。pan_job.c 的 panfrost_batch_writing_rsrc
 * 用这一份判定，panfrost_any_batch_writes_rsrc、panfrost_flush_writer 与
 * panfrost_batch_update_access 都经它查表。
 *
 * 读方那一侧本来就按 BO 判（pan_job.c 的 panfrost_batch_uses_resource），所以
 * panfrost_any_batch_reads_rsrc 与 panfrost_flush_batches_accessing_rsrc 不用改。
 *
 * 没有 BO 的资源（只有 GPU 地址的平铺资源，pan_gpu_va_only.h）只按键相同算：没有
 * BO 可比，按保守的一边取（这类资源不进批次表的 BO 表，写者表也不按 BO 记它）。 */
static inline bool
pan_writer_is_same_alloc(const void *entry_rsrc, const void *target_rsrc,
                         const void *entry_bo, const void *target_bo)
{
   if (entry_rsrc == target_rsrc)
      return true;
   return target_bo != NULL && entry_bo == target_bo;
}

static inline unsigned
pan_copy_buffer_unit(uint64_t src_va, uint64_t dst_va, uint64_t size)
{
   static const unsigned units[] = {16, 4};

   for (unsigned i = 0; i < 2; i++) {
      if (((src_va | dst_va | size) % units[i]) == 0)
         return units[i];
   }
   return 1;
}

static inline enum pipe_format
pan_copy_view_format(enum pipe_format src, enum pipe_format dst)
{
   const enum pipe_format base = util_format_linear(src);

   if (base == util_format_linear(dst) && !util_format_is_float(base) &&
       !util_format_is_snorm(base))
      return base;

   switch (util_format_get_blocksize(src)) {
   case 1:
      return PIPE_FORMAT_R8_UINT;
   case 2:
      return PIPE_FORMAT_R16_UINT;
   case 4:
      return PIPE_FORMAT_R32_UINT;
   case 8:
      return PIPE_FORMAT_R32G32_UINT;
   case 16:
      return PIPE_FORMAT_R32G32B32A32_UINT;
   default:
      return PIPE_FORMAT_NONE;
   }
}

/* ---- GPU 块拷贝 -----------------------------------------------------------
 *
 * 块压缩格式不能作渲染目标，96 位等格式不能渲染，这两类纹理 blit 不了；块拷贝
 * 用计算着色器按块寻址逐块搬字节（pan_resource.c 的 panfrost_copy_blocks_gpu，
 * 寻址见 pan_resource_layout.h 的 pan_block_offset）。只用于两种布局：线性与 16x16
 * 交错。AFBC、AFRC 的块在压缩数据里，没有按块的地址；它们只用于能渲染的格式，
 * 由 blit 处理。radeonsi 的 si_compute_copy_image 靠描述符把块压缩格式按 UINT
 * 读（BLOCK_FORMAT_AS_UINT），Mali 的 16x16 交错布局里块压缩格式的微块是 4x4 个
 * 块、UINT 视图的微块是 16x16 个像素，两者寻址不同，没有对应手段，所以这里直接
 * 按地址拷 [参考: src/panfrost/lib/pan_layout.h 的 pan_u_interleaved_tile_size_el；
 * src/panfrost/vulkan/panvk_image.c 对 BLOCK_TEXEL_VIEW_COMPATIBLE 的块压缩图像
 * 改用线性布局一段]。 */

enum pan_copy_layout {
   PAN_COPY_LAYOUT_LINEAR,
   PAN_COPY_LAYOUT_U_INTERLEAVED,
   /* AFBC、AFRC 等没有按块地址的布局，以及缓冲 */
   PAN_COPY_LAYOUT_OTHER,
};

/* 16x16 交错布局里微块边长的 log2：块压缩格式 2（4x4 个块），1x1 块的非压缩格式
 * 4（16x16 个像素）。其余格式（块不是 1x1 的非压缩格式，例如 4:2:2 打包格式，
 * 微块不是正方形）返回 0，块拷贝不处理。 */
static inline unsigned
pan_copy_block_tile_shift(enum pipe_format format)
{
   if (util_format_is_compressed(format))
      return 2;
   if (util_format_get_blockwidth(format) == 1 &&
       util_format_get_blockheight(format) == 1)
      return 4;
   return 0;
}

/* 块拷贝着色器支持的块字节数：一个线程按 1、2 或 4 字节的单元拷 1～4 个单元 */
static inline bool
pan_copy_block_bytes_ok(unsigned block_B)
{
   switch (block_B) {
   case 1:
   case 2:
   case 3:
   case 4:
   case 6:
   case 8:
   case 12:
   case 16:
      return true;
   default:
      return false;
   }
}

/* 一边能不能参与块拷贝：单平面、单采样、布局是线性或 16x16 交错（交错时格式要有
 * 正方形微块）。 */
static inline bool
pan_copy_blocks_side_ok(enum pipe_format format, enum pan_copy_layout layout,
                        unsigned samples)
{
   if (util_format_get_num_planes(format) != 1 || samples > 1)
      return false;
   if (layout == PAN_COPY_LAYOUT_LINEAR)
      return true;
   return layout == PAN_COPY_LAYOUT_U_INTERLEAVED &&
          pan_copy_block_tile_shift(format) != 0;
}

/* 一对资源能不能块拷贝：两边各自可以，块字节数相同且在支持的范围内。块的宽高
 * 可以不同（D3D 允许块压缩格式与同块字节数的非压缩格式之间拷贝），两边各按自己的
 * 块宽高换算坐标。 */
static inline bool
pan_copy_blocks_ok(enum pipe_format src, enum pan_copy_layout src_layout,
                   unsigned src_samples, enum pipe_format dst,
                   enum pan_copy_layout dst_layout, unsigned dst_samples)
{
   const unsigned block_B = util_format_get_blocksize(src);

   return block_B == util_format_get_blocksize(dst) &&
          pan_copy_block_bytes_ok(block_B) &&
          pan_copy_blocks_side_ok(src, src_layout, src_samples) &&
          pan_copy_blocks_side_ok(dst, dst_layout, dst_samples);
}

#endif /* PAN_RESOURCE_ACCESS_H */
