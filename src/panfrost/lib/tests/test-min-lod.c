/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * test-min-lod.c --
 *    资源最小细节级别换算（pan_min_lod.h）的 PC 单测。
 *    五组判据：
 *      1. 资源空间换视图空间（pan_min_lod_view_space）：全链视图
 *         （first_level 0）原值过去；带第一级的视图（first_level 1、2）差
 *         掉第一级；资源值低于视图第一级时 0（视图不受影响）；探针的组合
 *         值 0、1、1.5。
 *      2. 域外取值（换算入口）：负数（-1、-0.25）与非数按 0——D3D11 规范
 *         5.8.3 的资源 MinLOD 有效域是 [0, mip 级数]，域外按"不夹"处理
 *         （本机 WARP 的 SetResourceMinLOD 完全无效，探针实测，域外取
 *         值没有参照设备的实测，依据只有规范）。
 *      3. 过描述符编码（pan_min_lod_descriptor）：13 位定点（8 位小数）可
 *         精确表达的 0.5、1、1.5 原值过去；下限越过视图最后一级夹到最后
 *         一级（3 级视图夹 2，超大值 1e30 同）；NaN 作为最后的处理 0。
 *      4. 两步串联：资源值 x、全链视图、3 级——x=1.5 时描述符值 1.5
 *         （三线混合 50% 级 1 + 50% 级 2，规范 5.8.4 的例子），x=4 时夹到 2。
 *      5. 空白集（pan_min_lod_is_blank / pan_min_lod_blank_swizzle）：
 *         下限越过视图最后一级时按规范 5.8.5 判空白集，并把视图 swizzle 里
 *         读纹理通道的分量换成常量 0，常量分量（格式没有的通道给的缺省分量）
 *         保留——采样与 ld 都读回 0，不再是最后一级的颜色。
 *    取值依据：探针 min_lod 子测试的组合（资源值 0、1、1.5 × 采样器 0、2，
 *    fl11probe -pipe）；小数取值 1.5 对应规范 5.8.4 "clamp 1.1 → 90% 级 1
 *    + 10% 级 2" 的小数语义；级数 3 是探针用的三级 mip 纹理。空白集的判据
 *    取自规范 5.8.5 与 Mali 纹理描述符 Swizzle 字段的编码（每分量 3 位，
 *    0～3 取 R/G/B/A、4 是常量 0、5 是常量 1，见 genxml/pan_pack_helpers.h
 *    的 mali_component_swizzle 与 pipe 的 PIPE_SWIZZLE_* 同编号）。
 *
 *    构建：lib/meson.build 的 panfrost_min_lod；只 #include 本目录的
 *    pan_min_lod.h，不链别的库。
 * 文档：D11-PIPE-MLOD
 */

#include "pan_min_lod.h"

#include <stdio.h>

static int g_failures;

#define CHECK_EQ_F(got, want)                                                  \
   do {                                                                        \
      float got_ = (got), want_ = (want);                                      \
      if (!(got_ == want_)) {                                                  \
         fprintf(stderr, "FAIL %s:%d: %s == %g, got %g\n", __FILE__,           \
                 __LINE__, #got, (double)want_, (double)got_);                 \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

#define CHECK_EQ_U(got, want)                                                  \
   do {                                                                        \
      unsigned got_ = (unsigned)(got), want_ = (unsigned)(want);               \
      if (!(got_ == want_)) {                                                  \
         fprintf(stderr, "FAIL %s:%d: %s == %u, got %u\n", __FILE__, __LINE__, \
                 #got, want_, got_);                                          \
         g_failures++;                                                         \
      }                                                                        \
   } while (0)

int
main(void)
{
   /* 1. 资源空间换视图空间 */
   CHECK_EQ_F(pan_min_lod_view_space(0.0f, 0), 0.0f);
   CHECK_EQ_F(pan_min_lod_view_space(1.0f, 0), 1.0f);
   CHECK_EQ_F(pan_min_lod_view_space(1.5f, 0), 1.5f);
   CHECK_EQ_F(pan_min_lod_view_space(0.5f, 0), 0.5f);
   /* 带第一级的视图：SRV [1..] 时资源的 3.5 在视图空间是 2.5 */
   CHECK_EQ_F(pan_min_lod_view_space(3.5f, 1), 2.5f);
   CHECK_EQ_F(pan_min_lod_view_space(3.5f, 2), 1.5f);
   /* 资源值不高于视图第一级：本视图不受影响 */
   CHECK_EQ_F(pan_min_lod_view_space(2.0f, 2), 0.0f);
   CHECK_EQ_F(pan_min_lod_view_space(0.0f, 3), 0.0f);

   /* 2. 域外取值（换算入口） */
   CHECK_EQ_F(pan_min_lod_view_space(-1.0f, 0), 0.0f);
   CHECK_EQ_F(pan_min_lod_view_space(-0.25f, 2), 0.0f);
   CHECK_EQ_F(pan_min_lod_view_space(NAN, 0), 0.0f);
   CHECK_EQ_F(pan_min_lod_view_space(NAN, 3), 0.0f);

   /* 3. 过描述符编码 */
   CHECK_EQ_F(pan_min_lod_descriptor(0.0f, 3), 0.0f);
   CHECK_EQ_F(pan_min_lod_descriptor(0.5f, 3), 0.5f);
   CHECK_EQ_F(pan_min_lod_descriptor(1.0f, 3), 1.0f);
   CHECK_EQ_F(pan_min_lod_descriptor(1.5f, 3), 1.5f);
   /* 越过视图最后一级：夹到最后一级（"空白集"按 D3D11 是越界返 0，
    * 描述符夹子表达不出，已知偏差） */
   CHECK_EQ_F(pan_min_lod_descriptor(4.0f, 3), 2.0f);
   CHECK_EQ_F(pan_min_lod_descriptor(1e30f, 3), 2.0f);
   CHECK_EQ_F(pan_min_lod_descriptor(NAN, 3), 0.0f);
   CHECK_EQ_F(pan_min_lod_descriptor(2.0f, 1), 0.0f);

   /* 4. 两步串联（全链视图、3 级） */
   CHECK_EQ_F(pan_min_lod_descriptor(pan_min_lod_view_space(1.5f, 0), 3), 1.5f);
   CHECK_EQ_F(pan_min_lod_descriptor(pan_min_lod_view_space(4.0f, 0), 3), 2.0f);
   CHECK_EQ_F(pan_min_lod_descriptor(pan_min_lod_view_space(3.5f, 1), 5), 2.5f);

   /* 5. 空白集：判定与描述符 swizzle 改写 */
   /* 3 级视图（最后一级 2）：2 以内不是空白集，2 以上就是 */
   CHECK_EQ_U(pan_min_lod_is_blank(0.0f, 3), 0);
   CHECK_EQ_U(pan_min_lod_is_blank(2.0f, 3), 0);
   CHECK_EQ_U(pan_min_lod_is_blank(2.5f, 3), 1);
   CHECK_EQ_U(pan_min_lod_is_blank(4.0f, 3), 1);
   CHECK_EQ_U(pan_min_lod_is_blank(1e30f, 3), 1);
   /* 一级视图：任何正下限都越过最后一级 */
   CHECK_EQ_U(pan_min_lod_is_blank(0.0f, 1), 0);
   CHECK_EQ_U(pan_min_lod_is_blank(0.5f, 1), 1);
   CHECK_EQ_U(pan_min_lod_is_blank(2.0f, 1), 1);
   /* 域外取值（负数、非数）在换算入口已归 0，不是空白集 */
   CHECK_EQ_U(pan_min_lod_is_blank(-1.0f, 3), 0);
   CHECK_EQ_U(pan_min_lod_is_blank(-0.25f, 3), 0);
   CHECK_EQ_U(pan_min_lod_is_blank(NAN, 3), 0);
   /* 探针的组合值：0、1、1.5 在 3 级视图内；5.1（规范 5.8.5 的例子）越过 */
   CHECK_EQ_U(pan_min_lod_is_blank(1.5f, 3), 0);
   /* 规范 5.8.5 的例子：全链 SRV、资源 6 级（最后一级 5）上设 5.1 → 空白集；
    * 同一值在 7 级视图里还在一级之内 */
   CHECK_EQ_U(pan_min_lod_is_blank(5.1f, 6), 1);
   CHECK_EQ_U(pan_min_lod_is_blank(5.1f, 7), 0);
   /* 与描述符夹取同一边界：夹住了的那一档就是空白集 */
   CHECK_EQ_U(pan_min_lod_is_blank(3.0f, 4), 0);
   CHECK_EQ_U(pan_min_lod_is_blank(3.2f, 4), 1);

   /* swizzle 改写：读通道的分量（X～W = 0～3）换成常量 0（4），本来就是常量的
    * 分量（PIPE_SWIZZLE_0 = 4、PIPE_SWIZZLE_1 = 5）保留 */
   {
      unsigned char swz[4] = {0, 1, 2, 3};   /* 视图 swizzle RGBA：四分量都读通道 */
      pan_min_lod_blank_swizzle(swz, 4);
      CHECK_EQ_U(swz[0], 4);
      CHECK_EQ_U(swz[1], 4);
      CHECK_EQ_U(swz[2], 4);
      CHECK_EQ_U(swz[3], 4);
   }
   {
      /* 格式没有的通道在视图 swizzle 里是常量（缺省分量）：空白集时保留 */
      unsigned char swz[4] = {0, 4, 4, 5};
      pan_min_lod_blank_swizzle(swz, 4);
      CHECK_EQ_U(swz[0], 4);   /* 读通道 → 常量 0 */
      CHECK_EQ_U(swz[1], 4);   /* 本来就是常量 0 */
      CHECK_EQ_U(swz[2], 4);
      CHECK_EQ_U(swz[3], 5);   /* 常量 1 保留 */
   }
   {
      /* 深度/模板视图（v7 起把 R 复制到四个分量）：四分量都是读通道 → 全 0 */
      unsigned char swz[4] = {0, 0, 0, 0};
      pan_min_lod_blank_swizzle(swz, 4);
      CHECK_EQ_U(swz[0], 4);
      CHECK_EQ_U(swz[3], 4);
   }

   if (g_failures) {
      fprintf(stderr, "panfrost_min_lod: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("panfrost_min_lod: all checks passed\n");
   return 0;
}
