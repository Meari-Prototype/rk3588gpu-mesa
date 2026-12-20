/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * test-desc-64k.cpp 的 v10 描述符解包（说明见 test-desc-64k.h）。
 * 文档：VK-DEV-SPARS
 */

#define PAN_ARCH 10

#include "genxml/gen_macros.h"

#include "test-desc-64k.h"

unsigned
il64k_v10_block_format_interleaved_64k(void)
{
   return MALI_BLOCK_FORMAT_INTERLEAVED_64K;
}

unsigned
il64k_v10_clump_ordering_interleaved_64k(void)
{
   return MALI_CLUMP_ORDERING_INTERLEAVED_64K;
}

unsigned
il64k_v10_msaa_single(void)
{
   return MALI_MSAA_SINGLE;
}

unsigned
il64k_v10_zs_format_d32(void)
{
   return MALI_ZS_FORMAT_D32;
}

unsigned
il64k_v10_s_format_s8(void)
{
   return MALI_S_FORMAT_S8;
}

unsigned
il64k_v10_plane_size(void)
{
   return pan_size(NULL_PLANE);
}

unsigned
il64k_v10_rt_size(void)
{
   return pan_size(RGB_RENDER_TARGET);
}

unsigned
il64k_v10_zs_target_size(void)
{
   return pan_size(ZS_TARGET);
}

unsigned
il64k_v10_s_target_size(void)
{
   return pan_size(S_TARGET);
}

void
il64k_v10_unpack_generic_plane(const void *payload,
                               struct il64k_plane_fields *out)
{
   pan_cast_and_unpack(payload, GENERIC_PLANE, p);
   out->clump_ordering = p.clump_ordering;
   out->pointer = p.pointer;
   out->size = p.size;
   out->row_stride = p.row_stride;
   out->slice_stride = p.slice_stride;
   out->width = p.width;
   out->height = p.height;
}

void
il64k_v10_unpack_rgb_rt(const void *payload, struct il64k_target_fields *out)
{
   pan_cast_and_unpack(payload, RGB_RENDER_TARGET, rt);
   out->block_format = rt.writeback_block_format;
   out->msaa = rt.writeback_msaa;
   out->write_format = 0;
   out->write_enable = rt.write_enable;
   out->base = rt.writeback_buffer.base;
   out->row_stride = rt.writeback_buffer.row_stride;
   out->surface_stride = rt.writeback_buffer.surface_stride;
}

void
il64k_v10_unpack_zs_target(const void *payload, struct il64k_target_fields *out)
{
   pan_cast_and_unpack(payload, ZS_TARGET, zs);
   out->block_format = zs.block_format;
   out->msaa = zs.msaa;
   out->write_format = zs.write_format;
   out->write_enable = 0;
   out->base = zs.base;
   out->row_stride = zs.row_stride;
   out->surface_stride = zs.surface_stride;
}

void
il64k_v10_unpack_s_target(const void *payload, struct il64k_target_fields *out)
{
   pan_cast_and_unpack(payload, S_TARGET, s);
   out->block_format = s.block_format;
   out->msaa = s.msaa;
   out->write_format = s.write_format;
   out->write_enable = 0;
   out->base = s.base;
   out->row_stride = s.row_stride;
   out->surface_stride = s.surface_stride;
}
