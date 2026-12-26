/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * PanFormatBridge_test.c --
 *    PanFormatBridge.c（d3d10umd_pan10_format_row）的 PC 单测。本文件是 C，
 *    直接包含 pan_format.h，按真结构 struct pan_format / struct
 *    pan_blendable_format 读 v10 表，与桥函数的输出逐格式对照：
 *      1. 0..PIPE_FORMAT_COUNT-1 每个格式问一遍。PIPE_FORMAT_NONE 返回 false 且
 *         不写出参；其余返回 true，hw、texfeat_bit、bind 与
 *         pan_pipe_format_v10[f] 相等，blend_internal 与
 *         pan_blendable_formats_v10[f].internal 相等。
 *      2. 越界（PIPE_FORMAT_COUNT、PIPE_FORMAT_COUNT + 1、0x7fffffff）返回
 *         false 且不写出参。
 *      3. D3D10UMD_PAN_BIND_* 与 PAN_BIND_* 逐个相等（桥文件另有 static_assert），
 *         bind 只用到这六位。
 *      4. 几个已知行点名：B8G8R8A8_UNORM 可采样、可渲染、可混色；R32_FLOAT
 *         可渲染、不可固定功能混色；Z24_UNORM_S8_UINT 可当深度模板；
 *         BPTC_RGBA_UNORM 有纹理特性位、不可当存储图像。
 *    表由 ../pan_format.c 按 PAN_ARCH=10 编进本测试（与 DLL 里同一份）。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build 的 d3d10umd_pan_format_bridge。
 * 文档：D11-FL-FMT
 */

#include <stdio.h>
#include <string.h>

#include "pan_format.h"

#include "PanFormatBridge.h"

static int g_failures;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

/* 出参先填满这个值：返回 false 时必须原样不动。 */
#define SENTINEL 0xa5a5a5a5u

static void
fill_sentinel(struct d3d10umd_pan_format_row *row)
{
   row->hw = SENTINEL;
   row->texfeat_bit = SENTINEL;
   row->bind = SENTINEL;
   row->blend_internal = SENTINEL;
}

static bool
untouched(const struct d3d10umd_pan_format_row *row)
{
   return row->hw == SENTINEL && row->texfeat_bit == SENTINEL &&
          row->bind == SENTINEL && row->blend_internal == SENTINEL;
}

static struct d3d10umd_pan_format_row
row_of(enum pipe_format f)
{
   struct d3d10umd_pan_format_row row;
   fill_sentinel(&row);
   CHECK(d3d10umd_pan10_format_row(f, &row));
   return row;
}

int
main(void)
{
   const unsigned all_binds =
      D3D10UMD_PAN_BIND_DEPTH_STENCIL | D3D10UMD_PAN_BIND_RENDER_TARGET |
      D3D10UMD_PAN_BIND_SAMPLER_VIEW | D3D10UMD_PAN_BIND_VERTEX_BUFFER |
      D3D10UMD_PAN_BIND_STORAGE_IMAGE | D3D10UMD_PAN_BIND_TEXEL_BUFFER;

   /* 3. 绑定位的数值。 */
   CHECK(D3D10UMD_PAN_BIND_DEPTH_STENCIL == PAN_BIND_DEPTH_STENCIL);
   CHECK(D3D10UMD_PAN_BIND_RENDER_TARGET == PAN_BIND_RENDER_TARGET);
   CHECK(D3D10UMD_PAN_BIND_SAMPLER_VIEW == PAN_BIND_SAMPLER_VIEW);
   CHECK(D3D10UMD_PAN_BIND_VERTEX_BUFFER == PAN_BIND_VERTEX_BUFFER);
   CHECK(D3D10UMD_PAN_BIND_STORAGE_IMAGE == PAN_BIND_STORAGE_IMAGE);
   CHECK(D3D10UMD_PAN_BIND_TEXEL_BUFFER == PAN_BIND_TEXEL_BUFFER);

   /* 1. 逐格式对照。 */
   unsigned rows = 0, with_hw = 0, with_blend = 0, mismatches = 0;
   for (unsigned i = 0; i < PIPE_FORMAT_COUNT; i++) {
      const enum pipe_format f = (enum pipe_format)i;
      struct d3d10umd_pan_format_row row;
      fill_sentinel(&row);
      const bool ok = d3d10umd_pan10_format_row(f, &row);

      if (f == PIPE_FORMAT_NONE) {
         CHECK(!ok);
         CHECK(untouched(&row));
         continue;
      }

      const struct pan_format *fmt = &pan_pipe_format_v10[f];
      const struct pan_blendable_format *blend = &pan_blendable_formats_v10[f];
      if (!ok || row.hw != fmt->hw || row.texfeat_bit != fmt->texfeat_bit ||
          row.bind != fmt->bind || row.blend_internal != blend->internal) {
         fprintf(stderr,
                 "FAIL format %u (%s): ok=%d hw=0x%x/0x%x texfeat=%u/%u "
                 "bind=0x%x/0x%x internal=0x%x/0x%x (bridge/table)\n",
                 i, util_format_name(f), (int)ok, row.hw, (unsigned)fmt->hw,
                 row.texfeat_bit, (unsigned)fmt->texfeat_bit, row.bind,
                 (unsigned)fmt->bind, row.blend_internal,
                 (unsigned)blend->internal);
         mismatches++;
         g_failures++;
         continue;
      }
      CHECK((row.bind & ~all_binds) == 0);

      rows++;
      if (MALI_EXTRACT_INDEX(row.hw))
         with_hw++;
      if (row.blend_internal)
         with_blend++;
   }

   /* 2. 越界。 */
   {
      const unsigned bad[] = { PIPE_FORMAT_COUNT, PIPE_FORMAT_COUNT + 1u,
                               0x7fffffffu };
      for (unsigned k = 0; k < sizeof(bad) / sizeof(bad[0]); k++) {
         struct d3d10umd_pan_format_row row;
         fill_sentinel(&row);
         CHECK(!d3d10umd_pan10_format_row((enum pipe_format)bad[k], &row));
         CHECK(untouched(&row));
      }
   }

   /* 4. 已知行点名。 */
   {
      const struct d3d10umd_pan_format_row bgra = row_of(PIPE_FORMAT_B8G8R8A8_UNORM);
      CHECK(MALI_EXTRACT_INDEX(bgra.hw) != 0);
      CHECK(bgra.bind & D3D10UMD_PAN_BIND_SAMPLER_VIEW);
      CHECK(bgra.bind & D3D10UMD_PAN_BIND_RENDER_TARGET);
      CHECK(bgra.blend_internal != 0);

      const struct d3d10umd_pan_format_row r32f = row_of(PIPE_FORMAT_R32_FLOAT);
      CHECK(r32f.bind & D3D10UMD_PAN_BIND_RENDER_TARGET);
      CHECK(r32f.blend_internal == 0);

      const struct d3d10umd_pan_format_row ds = row_of(PIPE_FORMAT_Z24_UNORM_S8_UINT);
      CHECK(ds.bind & D3D10UMD_PAN_BIND_DEPTH_STENCIL);

      const struct d3d10umd_pan_format_row bc7 = row_of(PIPE_FORMAT_BPTC_RGBA_UNORM);
      CHECK(MALI_EXTRACT_INDEX(bc7.hw) != 0);
      CHECK(bc7.texfeat_bit != 0);
      CHECK((bc7.bind & D3D10UMD_PAN_BIND_STORAGE_IMAGE) == 0);
   }

   printf("pan format bridge: %u formats compared, %u with a hw index, "
          "%u blendable, %u mismatches\n",
          rows, with_hw, with_blend, mismatches);
   if (g_failures) {
      fprintf(stderr, "PanFormatBridge_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("PanFormatBridge_test: all passed\n");
   return 0;
}
