/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 采样视图的尺寸格、采样数格的取值，与相对下标查询表的填法。
 *
 * pan_cmdstream.c 的 panfrost_upload_txs_sysval（一个视图一格，
 * PAN_SYSVAL_TEXTURE_SIZE）与 panfrost_upload_texture_table_sysval（本阶段全部
 * 视图逐槽一条，PAN_SYSVAL_TEXTURE_SIZE_TABLE / PAN_SYSVAL_TEXTURE_SAMPLES_TABLE）
 * 调这里的函数；表的格式与着色器一侧的读法见 pan_context.h 的这两项系统值与
 * pan_nir_lower_sysvals.c。只依赖 gallium 的状态结构与 util 的格式表，主机单测
 * （pan_txs_table_test.c）直接调用。
 */
// 文档：D11-SM5-T2N

#ifndef PAN_TXS_TABLE_H
#define PAN_TXS_TABLE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "pipe/p_state.h"
#include "util/format/u_format.h"
#include "util/u_math.h"

#include "pan_compiler.h" /* PAN_SHADER_OOB_ADDRESS */
#include "pan_tex2d_from_buf.h"

/* 相对下标查询表每条的字节数（PAN_SYSVAL_TEXTURE_SIZE_TABLE、
 * PAN_SYSVAL_TEXTURE_SAMPLES_TABLE）。 */
#define PAN_TEXTURE_SIZE_TABLE_ENTRY_SIZE    16
#define PAN_TEXTURE_SAMPLES_TABLE_ENTRY_SIZE 4

/* 一个采样视图的尺寸格：xyz 是宽、高、深（按 dim 个分量）与数组层数（is_array
 * 时在第 dim 个分量），w 是视图的 mip 级数（nir_texop_query_levels 读）。视图为
 * NULL 或没有资源时四个分量都是 0（没有绑定的资源，D3D 的 resinfo 返回 0）。
 *
 * 层数取视图自己的层范围（first_layer..last_layer），不取资源的 array_size：
 * D3D 的 resinfo 与 GetDimensions 对数组视图回视图的 ArraySize，GL 的
 * textureSize 对纹理视图同样回视图的层数。立方体数组视图的层范围按面计，
 * 按每个立方体 6 个面换算成立方体数；立方体资源上建成二维数组的视图按面数报。
 *
 * 一维纹素缓冲的宽是元素数，夹到 max_texel_buffer_elements（硬件的上限，调用方按
 * 架构给）；缓冲上的二维图像取视图给的宽高、1 级 mip。
 *
 * 相对下标的尺寸表逐槽调本函数，表里的视图种类可以与着色器指令声明的维度不同
 * （该槽实际上不会被这条指令读到），所以这里按视图种类取值、不对维度作断言。 */
static inline void
pan_txs_entry(const struct pipe_sampler_view *tex, unsigned dim, bool is_array,
              unsigned max_texel_buffer_elements, uint32_t out[4])
{
   memset(out, 0, 4 * sizeof(uint32_t));
   if (tex == NULL || tex->texture == NULL)
      return;

   const enum pan_view_kind kind =
      pan_view_kind(tex->target, tex->is_tex2d_from_buf);

   if (kind == PAN_VIEW_KIND_TEX2D_FROM_BUF) {
      out[0] = tex->u.tex2d_from_buf.width;
      out[1] = tex->u.tex2d_from_buf.height;
      out[3] = 1;
      return;
   }

   if (kind == PAN_VIEW_KIND_BUFFER) {
      unsigned elements =
         tex->u.buf.size / util_format_get_blocksize(tex->format);
      out[0] = MIN2(elements, max_texel_buffer_elements);
      return;
   }

   out[0] = u_minify(tex->texture->width0, tex->u.tex.first_level);

   if (dim > 1)
      out[1] = u_minify(tex->texture->height0, tex->u.tex.first_level);

   if (dim > 2)
      out[2] = u_minify(tex->texture->depth0, tex->u.tex.first_level);

   if (is_array && dim < 3) {
      unsigned size = tex->u.tex.last_layer - tex->u.tex.first_layer + 1;

      if (tex->target == PIPE_TEXTURE_CUBE_ARRAY)
         size /= 6;

      out[dim] = size;
   }

   out[3] = tex->u.tex.last_level - tex->u.tex.first_level + 1;
}

/* 一个采样视图的采样数格：多重采样以外的视图是 1，没有绑定时是 0。 */
static inline uint32_t
pan_view_samples_entry(const struct pipe_sampler_view *tex)
{
   return tex && tex->texture ? MAX2(tex->texture->nr_samples, 1) : 0;
}

/* 表的条数：本阶段的采样视图槽数，至少 1 条（没有绑定视图时是一条全 0），
 * 着色器把下标夹到条数之内再读。 */
static inline unsigned
pan_texture_table_entries(unsigned view_count)
{
   return MAX2(view_count, 1);
}

/* 填表：共 pan_texture_table_entries(view_count) 条，第 i 条按 views[i] 取值；
 * views[i] 为 NULL 与 i 不小于 view_count 的条目按没有绑定填 0。sizes 为真时
 * 填尺寸表（每条 16 字节，dim 与 is_array 取着色器指令的系统值号），为假时填
 * 采样数表（每条 4 字节）。 */
static inline void
pan_texture_table_fill(void *table, bool sizes,
                       const struct pipe_sampler_view *const *views,
                       unsigned view_count, unsigned dim, bool is_array,
                       unsigned max_texel_buffer_elements)
{
   const unsigned entries = pan_texture_table_entries(view_count);

   for (unsigned i = 0; i < entries; i++) {
      const struct pipe_sampler_view *view = i < view_count ? views[i] : NULL;

      if (sizes) {
         uint32_t entry[4];

         pan_txs_entry(view, dim, is_array, max_texel_buffer_elements, entry);
         memcpy((uint8_t *)table + (size_t)i * PAN_TEXTURE_SIZE_TABLE_ENTRY_SIZE,
                entry, PAN_TEXTURE_SIZE_TABLE_ENTRY_SIZE);
      } else {
         const uint32_t samples = pan_view_samples_entry(view);

         memcpy((uint8_t *)table +
                   (size_t)i * PAN_TEXTURE_SAMPLES_TABLE_ENTRY_SIZE,
                &samples, PAN_TEXTURE_SAMPLES_TABLE_ENTRY_SIZE);
      }
   }
}

/* 交给着色器的两项：表的设备地址（系统值的 du[0]）与条数（u[2]）。 */
struct pan_texture_table_ref {
   uint64_t address;
   uint32_t entries;
};

/* allocated 为假（本批内存池分配不到）时地址给 PAN_SHADER_OOB_ADDRESS（硬件
 * 读得 0）、条数给 0，查询读到 0，与没有绑定的资源相同。 */
static inline struct pan_texture_table_ref
pan_texture_table_ref_for(bool allocated, uint64_t gpu_address,
                          unsigned view_count)
{
   if (!allocated)
      return (struct pan_texture_table_ref){PAN_SHADER_OOB_ADDRESS, 0};

   return (struct pan_texture_table_ref){
      gpu_address, pan_texture_table_entries(view_count)};
}

#endif /* PAN_TXS_TABLE_H */
