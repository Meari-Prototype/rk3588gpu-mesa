/*
 * Copyright © 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifndef PANVK_FB_PRELOAD_H
#define PANVK_FB_PRELOAD_H

#include "panvk_cmd_buffer.h"

#include "util/format/u_formats.h"

VkResult panvk_per_arch(cmd_fb_preload)(struct panvk_cmd_buffer *cmdbuf,
                                        struct pan_fb_info *fbinfo);

/* 主机单测（tests/panvk_fb_preload_test.c）用的入口，定义在 panvk_vX_cmd_fb_preload.c：
 * 键结构不对外公开，按字节交给单测比较与回传。 */
struct nir_shader;
struct panvk_image_view;

size_t panvk_per_arch(fb_preload_test_key_size)(void);
void panvk_per_arch(fb_preload_test_color_key)(
   void *key_buf, size_t key_size, VkSampleCountFlagBits samples,
   bool needs_layer_id, uint32_t rt_count,
   const struct panvk_image_view *const *iviews,
   const enum pipe_format *formats, const bool *preload);
void panvk_per_arch(fb_preload_test_zs_key)(
   void *key_buf, size_t key_size, VkSampleCountFlagBits samples,
   bool needs_layer_id, const struct panvk_image_view *z_iview,
   const struct panvk_image_view *s_iview);
struct nir_shader *panvk_per_arch(fb_preload_test_nir_shader)(
   const void *key_buf, size_t key_size);

#endif
