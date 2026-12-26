/*
 * Copyright © 2024 Valve Corporation
 * Copyright © 2024 Alyssa Rosenzweig
 * Copyright © 2022 Collabora Ltd.
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 内部直通几何着色器设备级缓存的键，与按键生成 NIR 的入口。
 *
 * 生成器本身移植自 Asahi 的 src/asahi/vulkan/hk_nir_passthrough_gs.c（MIT），放在
 * src/panfrost/compiler 的 pan_nir_poly.c，与 gallium 共用。本文件的差别：
 *   - 键里的流输出信息自己拷一遍，不问调用方的着色器结构；
 *   - 键的哈希与比较按 output_count 推出的实际字节数来算，不含结构体尾部的填充。
 * 本文件不依赖 PAN_ARCH，也不碰 Vulkan 对象：编译在 panvk_vX_internal_gs.c 里。
 */
// 文档：VK-GTS-XFB

#include "panvk_passthrough_gs.h"

#include <string.h>

#include "util/bitscan.h"
#include "util/hash_table.h"

#include "compiler/nir/nir.h"
#include "panfrost/compiler/pan_nir_poly.h"

void
panvk_passthrough_gs_key_init(
   struct panvk_passthrough_gs_key *key, enum mesa_prim prim, uint64_t outputs,
   struct panvk_io16_slots io16, uint8_t clip_distance_array_size,
   uint8_t cull_distance_array_size, const nir_xfb_info *xfb_info,
   const uint16_t xfb_stride[MAX_XFB_BUFFERS])
{
   const uint16_t xfb_output_count = xfb_info ? xfb_info->output_count : 0;

   /* 整个键清零：字段之间的填隙与 xfb_info 里没用的项都参与哈希与比较。 */
   memset(key, 0, panvk_passthrough_gs_key_size(xfb_output_count));

   key->prim = prim;
   key->outputs = outputs;
   key->io16 = io16;
   key->clip_distance_array_size = clip_distance_array_size;
   key->cull_distance_array_size = cull_distance_array_size;

   if (!xfb_output_count)
      return;

   memcpy(key->xfb_stride, xfb_stride, sizeof(key->xfb_stride));

   /* 逐项拷，不整段 memcpy：源结构的填隙可能是旧值，带进来会让同一个键算出
    * 不同的哈希。 */
   key->xfb_info.buffers_written = xfb_info->buffers_written;
   key->xfb_info.streams_written = xfb_info->streams_written;
   memcpy(key->xfb_info.buffers, xfb_info->buffers,
          sizeof(key->xfb_info.buffers));
   memcpy(key->xfb_info.buffer_to_stream, xfb_info->buffer_to_stream,
          sizeof(key->xfb_info.buffer_to_stream));
   key->xfb_info.output_count = xfb_output_count;
   memcpy(key->xfb_info.outputs, xfb_info->outputs,
          xfb_output_count * sizeof(nir_xfb_output_info));
}

uint32_t
panvk_passthrough_gs_key_hash(const void *key_)
{
   const struct panvk_passthrough_gs_key *key = key_;

   return _mesa_hash_data(key, panvk_passthrough_gs_key_total_size(key));
}

bool
panvk_passthrough_gs_key_equal(const void *a_, const void *b_)
{
   const struct panvk_passthrough_gs_key *a = a_;
   const struct panvk_passthrough_gs_key *b = b_;

   if (a->xfb_info.output_count != b->xfb_info.output_count)
      return false;

   /* 有没有尾部决定参与比较的字节数，先比这一位：一侧有尾部、一侧没有时不能按
    * 其中一侧的长度比较。 */
   if ((a->bary_flags & PANVK_BARY_FLAG_TAIL) !=
       (b->bary_flags & PANVK_BARY_FLAG_TAIL))
      return false;

   return memcmp(a, b, panvk_passthrough_gs_key_total_size(a)) == 0;
}

void
panvk_passthrough_gs_key_set_bary(struct panvk_passthrough_gs_key *key,
                                  bool barycentric, uint64_t per_vertex_slots,
                                  uint64_t varying_mask)
{
   const bool tail = per_vertex_slots != 0 || varying_mask != 0;

   key->bary_flags =
      (barycentric ? PANVK_BARY_FLAG_READS : 0) |
      (tail ? PANVK_BARY_FLAG_TAIL : 0);

   if (!tail)
      return;

   /* 尾部与它前面的对齐填隙一起清零：两者都在哈希范围内，带着旧值会让同一个键
    * 算出不同的哈希。 */
   const size_t base = panvk_passthrough_gs_key_size(key->xfb_info.output_count);
   const size_t total = panvk_passthrough_gs_key_total_size(key);

   memset((char *)key + base, 0, total - base);

   struct panvk_passthrough_gs_key_bary *bary =
      panvk_passthrough_gs_key_tail(key);

   bary->per_vertex_slots = per_vertex_slots;
   bary->varying_mask = varying_mask;
}

/* 生成器与 gallium 共用（src/panfrost/compiler 的 pan_nir_poly.c）：键里的各项原样
 * 交给共用的描述结构。键的 xfb_stride 照旧写进 info.xfb_stride。 */
void
panvk_nir_passthrough_gs(struct nir_builder *b, const void *key_)
{
   const struct panvk_passthrough_gs_key *key = key_;
   const struct pan_nir_io16_slots io16 = {
      .slots = key->io16.slots,
      .float_slots = key->io16.float_slots,
   };
   const struct pan_nir_passthrough_gs_desc desc = {
      .prim = key->prim,
      .patch_vertices = key->patch_vertices,
      .outputs = key->outputs,
      .io16 = &io16,
      .clip_distance_array_size = key->clip_distance_array_size,
      .cull_distance_array_size = key->cull_distance_array_size,
      .xfb_info = key->xfb_info.output_count ? &key->xfb_info : NULL,
      .xfb_stride = key->xfb_stride,
   };

   pan_nir_passthrough_gs(b, &desc);
}
