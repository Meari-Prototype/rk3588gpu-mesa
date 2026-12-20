/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_min_lod.h --
 *    D3D11 SetResourceMinLOD 的采样下限换算（rk3588gpu-win）。
 *    纯逻辑：不依赖 WDK / D3D / gallium 头、不读全局状态，C 与 C++ 都能
 *    include；PC 单测是 tests/test-min-lod.c（lib/meson.build 注册）。
 *
 *    D3D11 的资源 MinLOD 记在资源上、是资源 mip 空间的绝对值（最细一级是
 *    0）Mali 纹理描述符的 Minimum LOD 夹的是算出来的 LOD，坐标是视图的
 *    mip 空间（视图第一级是 0）。采样生效的下限 = max(资源 MinLOD 的视图
 *    空间值，采样器 MinLOD)——采样器那一半在 SAMPLER 描述符里，硬件把两
 *    个夹子都套在算出的 LOD 上。语义依据 D3D11 规范 5.8（Per-Resource
 *    Mipmap Clamping）5.8.3 两套坐标，5.8.4 小数取值随三线混合生效。
 *
 *    下限越过视图最后一级是规范 5.8.5 的"空白集"：采样与 ld 都按越界算，
 *    返 0 与缺省分量。Minimum LOD 夹子表达不出返 0，由描述符 Swizzle 字段的
 *    常量 0 表达（pan_min_lod_is_blank 判定、pan_min_lod_blank_swizzle 改写）。
 */
// 文档：D11-PIPE-MLOD

#ifndef PAN_MIN_LOD_H
#define PAN_MIN_LOD_H

#include <math.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 资源 MinLOD 换到视图 mip 空间：差掉视图第一级。资源值不高于视图第一级
 * 时本视图不受影响，回 0（无额外下限）。
 *
 * NaN 与负数都按 0（无下限）SetResourceMinLOD 的 MinLOD 有效域是
 * [0, 资源 mip 级数]（SetResourceMinLOD 的 API 说明），两者都在域外；
 * D3D 的 min/max 浮点规则遇 NaN 回另一个操作数（D3D11 规范 3.1.3.1），
 * NaN 夹不出有效下限，按"不夹"处理。域外取值没有参照设备的实测可引：
 * 参照设备（本机 WARP）带 RESOURCE_CLAMP 时按语义生效，实测的只有 0、1、
 * 1.5 三档，小于 0 与非数未测，取值依据只有规范。 */
static inline float
pan_min_lod_view_space(float resource_min_lod, unsigned view_first_level)
{
   if (isnan(resource_min_lod))
      return 0.0f;

   float view_space = resource_min_lod - (float)view_first_level;
   if (!(view_space > 0.0f))
      return 0.0f;

   return view_space;
}

/* 视图空间下限过描述符的编码域：Mali 纹理描述符的 Minimum LOD 是 13 位
 * 无符号定点（8 位小数，可表达的最大值约 31.996），且要与 Maximum LOD
 * （视图级数 - 1）不倒挂，超出的夹到视图最后一级。
 *
 * 下限越过视图最后一级在 D3D11 是"空白集"：采样按越界算，返 0 与缺省分
 * 量（规范 5.8.5）。描述符的 LOD 夹子表达不出越界返 0，这里夹到最后一级
 * ——采最后一级，已知偏差（资源 MinLOD 大于视图覆盖范围的应用本驱动见
 * 到的是粗一级的颜色而不是 0），见 rk3588gpu-win/docs/d3d11/pipeline/min-lod/design.md。
 * NaN 在换算入口已换成 0，这里再兜一道（正数判断对 NaN 为假，直接归 0，
 * 不靠 CLAMP 宏的比较次序）。 */
static inline float
pan_min_lod_descriptor(float view_min_lod, unsigned view_levels)
{
   if (isnan(view_min_lod) || !(view_min_lod > 0.0f))
      return 0.0f;

   float descriptor_max = (float)(view_levels - 1);
   if (view_min_lod > descriptor_max)
      return descriptor_max;

   return view_min_lod;
}

/* 空白集判定（D3D11 规范 5.8.5）：下限越过视图最后一级时，视图覆盖的级里
 * 没有一级可采——规范定义采样与 ld 都按越界算，返 0 与缺省分量，而不是采
 * 最后一级的颜色。边界与 pan_min_lod_descriptor 的夹取同一处：下限大于视图
 * 最后一级（视图级数 - 1），也就是描述符那一侧被夹住的那些取值。
 * 负数与非数在换算入口就归 0（NaN 的比较为假），不算空白集。
 * 回 1 表示空白集，回 0 表示下限在视图范围内（描述符的 Minimum LOD 表达
 * 得了，行为与不带本功能时相同）。 */
static inline int
pan_min_lod_is_blank(float view_min_lod, unsigned view_levels)
{
   if (isnan(view_min_lod) || !(view_min_lod > 0.0f))
      return 0;

   return view_min_lod > (float)(view_levels - 1) ? 1 : 0;
}

/* 空白集时视图 swizzle 的改写：读纹理通道的分量换成常量 0，本来就是常量的
 * 分量保留——格式没有的通道由视图 swizzle 给的缺省分量（常量 0 与常量 1）
 * 在空白集时仍然成立。Mali 纹理描述符的 Swizzle 字段每分量 3 位，值 0～3 取
 * R/G/B/A、4 是常量 0、5 是常量 1（genxml/pan_pack_helpers.h 的
 * mali_component_swizzle 的 "RGBA01??"），与 pipe 的 PIPE_SWIZZLE_X～W、
 * PIPE_SWIZZLE_0、PIPE_SWIZZLE_1 同编号；zero_component 由调用方给
 * （pan_texture.c 传 PIPE_SWIZZLE_0），本头不引 gallium 头。
 * 描述符的 LOD 夹子表达不出"越界返 0"，Swizzle 的常量 0 表达得出——采样与
 * ld 读回的都是 0，代价是描述符里一个字段，不占指令、不占常量缓冲。 */
static inline void
pan_min_lod_blank_swizzle(unsigned char swizzle[4],
                          unsigned char zero_component)
{
   for (unsigned i = 0; i < 4; ++i) {
      if (swizzle[i] < 4)
         swizzle[i] = zero_component;
   }
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* PAN_MIN_LOD_H */
