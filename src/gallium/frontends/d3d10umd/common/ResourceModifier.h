/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * ResourceModifier.h --
 *    资源的 DRM 格式修饰符查询，交帧选路、直接翻转询问与资源布局查询共用一份。
 *
 *    panfrost 的 resource_get_param 返回 PIPE_RESOURCE_PARAM_MODIFIER；软件档、屏
 *    没有这个参数或查询失败时按线性（0）处理。调用方判 AFBC 按修饰符族（AfbcPrimary.h
 *    的 ModifierIsAfbcFamily），不只认本驱动主表面用的那一个值：panfrost 自选的
 *    AFBC 还可能带 SPLIT、TILED 等位。
 * 文档：D3D-PRES-AFBC
 */

#ifndef D3D10UMD_RESOURCE_MODIFIER_H
#define D3D10UMD_RESOURCE_MODIFIER_H

#include <stdint.h>

#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "drm-uapi/drm_fourcc.h"

#include "AfbcPrimary.h"

/* 纯函数里写死的族判据与 drm_fourcc.h 对齐：任何一个 AFBC 修饰符的高 12 位都是
 * ARM 厂商号与 AFBC 类别 */
static_assert((DRM_FORMAT_MOD_ARM_AFBC(0) >> 52) ==
                 d3d10umd_afbc_primary::MODIFIER_AFBC_FAMILY_TOP12,
              "AFBC modifier family drifted from drm_fourcc.h");
static_assert(d3d10umd_afbc_primary::ModifierIsAfbcFamily(
                 DRM_FORMAT_MOD_ARM_AFBC(AFBC_FORMAT_MOD_BLOCK_SIZE_16x16 |
                                         AFBC_FORMAT_MOD_YTR | AFBC_FORMAT_MOD_SPARSE)),
              "16x16 | YTR | SPARSE is AFBC");
static_assert(!d3d10umd_afbc_primary::ModifierIsAfbcFamily(DRM_FORMAT_MOD_LINEAR),
              "linear is not AFBC");

static inline uint64_t
ResourceModifierOf(struct pipe_screen *screen, struct pipe_resource *r)
{
   uint64_t modifier = 0;

   if (!screen || !screen->resource_get_param || !r)
      return 0;
   if (!screen->resource_get_param(screen, NULL, r, 0, 0, 0,
                                   PIPE_RESOURCE_PARAM_MODIFIER, 0, &modifier))
      return 0;
   return modifier;
}

#endif /* D3D10UMD_RESOURCE_MODIFIER_H */
