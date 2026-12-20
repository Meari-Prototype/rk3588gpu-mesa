/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * OpImageQueryLod（NIR 的 nir_texop_lod）分量 0 的钳位与取整。
 *
 * Vulkan 规定 LOD 查询返回 (d_l - level_base, λ')（vulkan-docs
 * chapters/textures.adoc 的 "LOD Query" 一节），其中
 *   λ   = clamp(λ', 采样器 minLod, 采样器 maxLod)，
 *   d'  = max(level_base + clamp(λ, 0, q), minLod_imageView)，q = 视图级数 - 1
 *         （同文件 1752-1754 行；minLod_imageView 是
 *         VkImageViewMinLodCreateInfoEXT::minLod，按图像的 mip 号计，没有时为 0），
 *   d_l = mipmapMode 为 NEAREST 时取 nearest(d')，否则取 d'（同文件
 *         "LOD Operation" 与 "Image Level(s) Selection" 两节）。
 * 采样器 minLod 不小于 0，因此 d_l - level_base 等于把 λ' 钳到
 * [minLod, min(maxLod, q)]，再与视图空间的最小 LOD
 * max(minLod_imageView - level_base, 0) 取大，最后按 mipmap 模式取整。
 * D3D12 的 SRV ResourceMinLODClamp 走同一字段；D3D11.3 规范 22.5.6 规定
 * CalculateLevelOfDetail 的钳位值是实际采样会用的 LOD，硬件采样同样按这个下限钳。
 *
 * 视图空间的最小 LOD 取自纹理描述符第 3 字 [0:12] 的 Minimum LOD（8 位小数的无符号
 * 定点，v7 与 v10 位置相同）：驱动建视图时用 pan_min_lod_view_space 把
 * minLod_imageView 减去视图第一级（不大于第一级时为 0），再经
 * pan_min_lod_descriptor 夹到 [0, 视图级数 - 1] 写进去（lib/pan_min_lod.h、
 * lib/pan_texture.c 的 pan_sampled_texture_emit），存的已经是相对视图第一级的值，
 * 这里不再换算。
 *
 * Mali 的 TEX_GRADIENT（Bifrost 上是 TEXC 的 GRDESC）开着硬件钳位时只按采样器描述符
 * 的 min/max LOD 钳，不看纹理的级数：D3D12 的 MaxLOD 取 D3D12_FLOAT32_MAX 时，7 级纹理
 * 上 λ' = 8 的查询返回 8 而不是 6，同一位置的隐式 LOD 采样却按 6 级取样。因此分量 0 不用
 * 硬件钳位的结果，改由着色器按上面的算式从不钳位的 λ' 算出。写法与次序照上游 mesa
 * src/panfrost/compiler/pan_nir_lower_tex.c 的 va_lower_lod。
 *
 * 采样器描述符的布局 Bifrost（v7）与 Valhall（v9 起）相同（genxml 的 Sampler）：
 *   第 0 字 [30:31] Mipmap Mode：0 = Nearest，1 = None，3 = Trilinear；
 *   第 1 字 [0:12] Minimum LOD、[16:28] Maximum LOD，都是 8 位小数的无符号定点数。
 * 纹理描述符第 3 字 [0:12] 的 Minimum LOD 两种架构也相同（genxml 的 Texture）。
 * 这里只依赖这三个字，两种架构共用。
 */
// 文档：VK-CMD-GFX

#ifndef PANVK_NIR_LOD_QUERY_H
#define PANVK_NIR_LOD_QUERY_H

#include "nir_builder.h"

/* genxml 里 Mipmap Mode 的取值，v7 与 v9 起各代相同。本头文件不依赖 PAN_ARCH，
 * 不能直接用 genxml 生成的枚举，因此在这里写出。 */
#define PANVK_LOD_QUERY_MIPMAP_NEAREST 0
#define PANVK_LOD_QUERY_MIPMAP_NONE    1

/* lambda_prime：硬件不钳位的 λ'（float32）；samp_w0、samp_w1：采样器描述符的第 0、1
 * 字；levels：纹理描述符里的级数（uint32，不减一）；tex_w3：纹理描述符的第 3 字。
 * 返回 OpImageQueryLod 的分量 0。 */
static inline nir_def *
panvk_nir_lod_query_clamped(nir_builder *b, nir_def *lambda_prime,
                            nir_def *samp_w0, nir_def *samp_w1,
                            nir_def *levels, nir_def *tex_w3)
{
   nir_def *min_lod = nir_ubitfield_extract_imm(b, samp_w1, 0, 13);
   nir_def *max_lod = nir_ubitfield_extract_imm(b, samp_w1, 16, 13);
   min_lod = nir_fdiv_imm(b, nir_u2f32(b, min_lod), 256.0);
   max_lod = nir_fdiv_imm(b, nir_u2f32(b, max_lod), 256.0);

   /* 采样器的上限再与纹理的最高一级取小 */
   nir_def *last_level = nir_u2f32(b, nir_iadd_imm(b, levels, -1));
   max_lod = nir_fmin(b, max_lod, last_level);

   nir_def *lod = nir_fclamp(b, lambda_prime, min_lod, max_lod);

   /* 视图的最小 LOD（视图空间，已夹到不超过最后一级）：在取整之前取大 */
   nir_def *view_min_lod = nir_ubitfield_extract_imm(b, tex_w3, 0, 13);
   view_min_lod = nir_fdiv_imm(b, nir_u2f32(b, view_min_lod), 256.0);
   lod = nir_fmax(b, lod, view_min_lod);

   nir_def *mipmap_mode = nir_ubitfield_extract_imm(b, samp_w0, 30, 2);

   /* None：只取第 0 级（PanVK 不建这种采样器，保留上游 va_lower_lod 的写法） */
   lod = nir_bcsel(b, nir_ieq_imm(b, mipmap_mode, PANVK_LOD_QUERY_MIPMAP_NONE),
                   nir_imm_float(b, 0.0f), lod);

   /* Nearest：规范的 nearest(d') 取 ceil(d' + 0.5) - 1，正好 .5 时取低一级 */
   nir_def *nearest_lod =
      nir_fadd_imm(b, nir_fceil(b, nir_fadd_imm(b, lod, 0.5)), -1.0);
   lod = nir_bcsel(b,
                   nir_ieq_imm(b, mipmap_mode, PANVK_LOD_QUERY_MIPMAP_NEAREST),
                   nearest_lod, lod);

   /* Trilinear（Vulkan 的 LINEAR）：不取整 */
   return lod;
}

#endif /* PANVK_NIR_LOD_QUERY_H */
