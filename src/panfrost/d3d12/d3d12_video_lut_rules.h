/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频处理的一维与三维查找表的纯逻辑头（模块文档 rk3588gpu-win/docs/video/d3d12-video/lut/）。
 *
 * 三部分：
 *   - 能力与配置：三张表（一维表、一维表的间隔曲线、三维表）接受的格式、参数块的
 *     常量，以及建处理器时对查找表配置的核对（ConfigFlags、两张表的格式、三维表
 *     的插值模式与维度）；
 *   - 复合级与混合的 C 参照：通道映射、CSC、一维表的两种间隔、三维表的两种插值，
 *     以及层与中间缓冲在输出一侧线性光上的混合，与 internal_shaders/vp_layer.comp
 *     的对应几段逐式相同，只给单测核对；
 *   - 表拷进缓冲时的行距、层距与总字节数。
 *
 * 输入输出格式与颜色空间的格式对由调用方经 d3d12_video_process_pair_check 判定。
 * 本头不包含 DDI 头、不调用 C 外壳，只有静态内联函数；C 与 C++ 都能包含（单测按
 * C 包含）。格式码取 d3d12_video_vp_rules.h 的 enum d3d12_video_vp_fmt：复合级与
 * 视频处理的层着色器按同一组码拆包。
 *
 * 枚举与常量与 WDK 头 d3d12umddi.h（10.0.28000.0）同值，两个 DXGI 取值取自
 * shared/dxgiformat.h 与 dxgicommon.h；d3d12_video_vp.c 用 _Static_assert 逐项
 * 核对。
 *
 * 文档：VID-D12V-LUT
 */

#ifndef D3D12_VIDEO_LUT_RULES_H
#define D3D12_VIDEO_LUT_RULES_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include "d3d12_video_vp_rules.h"

/* 原因短词：拒绝行里 field=<短词>。配置核对只判这几项，输入输出的格式对由共用
 * 判定给出自己的短词。 */
#define D3D12_VIDEO_LUT_WHY_FLAGS "lut-flags"
#define D3D12_VIDEO_LUT_WHY_FORMAT_1D "lut-format-1d"
#define D3D12_VIDEO_LUT_WHY_FORMAT_3D "lut-format-3d"
#define D3D12_VIDEO_LUT_WHY_INTERP "lut-interp"
#define D3D12_VIDEO_LUT_WHY_DIMENSION "lut-dimension"

/* 一维表的项数：能力回答的 Native1DLUTSize，也是一维表与间隔曲线的宽度。取 1024
 * 让 10 位输入的每个码值各占一项、8 位输入在相邻两项之间插值；8 字节一项时表为
 * 8 KiB。 */
#define D3D12_VIDEO_LUT_NATIVE_1D_SIZE 1024u

/* 能力回答的三组位，与 D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAG_0111_0_*、
 * D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_SUPPORT_FLAG_0106_* 与
 * D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_SUPPORT_FLAG_0106_* 同值。第一组的
 * 三位：0x1 表示做整个复合级；0x2 表示一维表接受输入的间隔曲线
 * （…_1DLUT_SPACING_CURVE）；0x4 表示不要求一维表的表值（变换曲线）单调递增
 * （…_1DLUT_NON_MONOTONICALLY_INCREASING_CURVE），查表按区间二分，与表值的单调性
 * 无关。本驱动三张表都做：一维表接受带与不带间隔曲线两种输入，两种插值与四个维度
 * 都报。 */
#define D3D12_VIDEO_LUT_SUPPORT_SUPPORTED 0x1u
#define D3D12_VIDEO_LUT_SUPPORT_1D_SPACING_CURVE 0x2u
#define D3D12_VIDEO_LUT_SUPPORT_1D_NON_MONOTONIC 0x4u
#define D3D12_VIDEO_LUT_SUPPORT_FLAGS 0x7u

#define D3D12_VIDEO_LUT_INTERP_TRILINEAR_FLAG 0x1u
#define D3D12_VIDEO_LUT_INTERP_TETRAHEDRAL_FLAG 0x2u
#define D3D12_VIDEO_LUT_INTERP_FLAGS 0x3u

#define D3D12_VIDEO_LUT_DIM_17_FLAG 0x1u
#define D3D12_VIDEO_LUT_DIM_33_FLAG 0x2u
#define D3D12_VIDEO_LUT_DIM_45_FLAG 0x4u
#define D3D12_VIDEO_LUT_DIM_65_FLAG 0x8u
#define D3D12_VIDEO_LUT_DIM_FLAGS 0xFu

/* 查找表配置的位：与
 * D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE 同值。
 * 复合级的三个阶段（CSC、一维表、三维表）一起开一起关；应用用单位阵与线性表做
 * 某一级的缺省值。 */
#define D3D12_VIDEO_LUT_CONFIG_ENABLE 0x1u

/* 三维表的维度码，与 D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106 同值。 */
#define D3D12_VIDEO_LUT_DIMENSION_17 0u
#define D3D12_VIDEO_LUT_DIMENSION_33 1u
#define D3D12_VIDEO_LUT_DIMENSION_45 2u
#define D3D12_VIDEO_LUT_DIMENSION_65 3u

/* 三维表的插值模式码，与
 * D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106 同值。 */
#define D3D12_VIDEO_LUT_MODE_TRILINEAR 0u
#define D3D12_VIDEO_LUT_MODE_TETRAHEDRAL 1u

/* 表资源的 DXGI 格式：五种 RGB 格式各一个取值，一维表、间隔曲线与三维表都用这里
 * 的格式（间隔曲线固定 DXGI_FORMAT_R16_FLOAT）。 */
#define D3D12_VIDEO_LUT_FORMAT_R16G16B16A16_FLOAT 10u
#define D3D12_VIDEO_LUT_FORMAT_R10G10B10A2_UNORM 24u
#define D3D12_VIDEO_LUT_FORMAT_R8G8B8A8_UNORM 28u
#define D3D12_VIDEO_LUT_FORMAT_R16_FLOAT 54u
#define D3D12_VIDEO_LUT_FORMAT_B8G8R8A8_UNORM 87u
#define D3D12_VIDEO_LUT_FORMAT_B8G8R8X8_UNORM 88u

/* 走查找表复合级的输入颜色空间：DXGI_COLOR_SPACE_CUSTOM 的取值。应用把表数据的
 * 语义留给表与矩阵，输入流的颜色空间不再是已定义的空间。 */
#define D3D12_VIDEO_LUT_CUSTOM_COLOR_SPACE 0xFFFFFFFFu

/* 两个表资源标志，与 D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_3DLUT_ONLY、
 * D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_1DLUT_ONLY 同值。本驱动不为这两个
 * 标志选特别的布局，按普通纹理建；表内容每帧经拷贝进缓冲。 */
#define D3D12_VIDEO_LUT_RESOURCE_FLAG_3D 0x4000u
#define D3D12_VIDEO_LUT_RESOURCE_FLAG_1D 0x10000u

/* 表拷进缓冲时的行距对齐：命令分配器的临时缓冲按 256 字节放置。 */
#define D3D12_VIDEO_LUT_ROW_ALIGN 256u

/* 查找表一项的最大字节数：R16G16B16A16_FLOAT 是 8 字节，其余格式更小。 */
#define D3D12_VIDEO_LUT_MAX_BPP 8u

/* 查找表配置的核对输入。字段与
 * D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_0111_0 同名同序，C 外壳从
 * DDI 结构逐项填。UpsampledChromaInput 与 ColorSpace3DLUTOutput 不参与本头的
 * 核对：前者由录制入口取色度取样位置，后者由调用方代入输入输出的格式对判定。 */
struct d3d12_video_lut_config_view {
   uint32_t ConfigFlags;
   uint32_t UpsampledChromaInput;
   uint32_t Format1DLUT;
   uint32_t Format3DLUT;
   uint32_t ColorSpace3DLUTOutput;
   uint32_t Interpolation3DLUT;
   uint32_t Dimension3DLUT;
};

/* 一张表或间隔曲线的格式：五种 RGB 格式都可以。返回 1 表示可以建表。 */
static inline int
d3d12_video_lut_format_ok(uint32_t dxgi)
{
   switch (dxgi) {
   case D3D12_VIDEO_LUT_FORMAT_R8G8B8A8_UNORM:
   case D3D12_VIDEO_LUT_FORMAT_B8G8R8A8_UNORM:
   case D3D12_VIDEO_LUT_FORMAT_B8G8R8X8_UNORM:
   case D3D12_VIDEO_LUT_FORMAT_R10G10B10A2_UNORM:
   case D3D12_VIDEO_LUT_FORMAT_R16G16B16A16_FLOAT:
      return 1;
   default:
      return 0;
   }
}

/* 表格式对应的层着色器格式码（enum d3d12_video_vp_fmt 的 5～9）。表外格式回
 * D3D12_VIDEO_VP_FMT_NONE。 */
static inline uint32_t
d3d12_video_lut_fmt_code(uint32_t dxgi)
{
   if (!d3d12_video_lut_format_ok(dxgi))
      return D3D12_VIDEO_VP_FMT_NONE;
   return (uint32_t)d3d12_video_vp_fmt_of_dxgi(dxgi);
}

/* 三维表的维度码对应的每条边的顶点数：17、33、45、65；表外码返回 0。 */
static inline uint32_t
d3d12_video_lut_dimension_n(uint32_t code)
{
   switch (code) {
   case D3D12_VIDEO_LUT_DIMENSION_17:
      return 17u;
   case D3D12_VIDEO_LUT_DIMENSION_33:
      return 33u;
   case D3D12_VIDEO_LUT_DIMENSION_45:
      return 45u;
   case D3D12_VIDEO_LUT_DIMENSION_65:
      return 65u;
   default:
      return 0u;
   }
}

/* 查找表配置的核对。通过返回 1、*why 置 NULL；拒绝返回 0、*why 置短词。次序固定，
 * 第一处不合即停：
 *   1. ConfigFlags 只含 ENABLE（lut-flags）；
 *   2. 开了 ENABLE 时，一维表的格式是五种之一（lut-format-1d）、三维表的格式是
 *      五种之一（lut-format-3d）、插值模式是 0 或 1（lut-interp）、维度码是 0～3
 *      （lut-dimension）。
 * 没开 ENABLE 时不看其余字段：应用可以留任意值。why 不得为空。 */
static inline int
d3d12_video_lut_config_check(const struct d3d12_video_lut_config_view *cfg,
                             const char **why)
{
   *why = NULL;
   if (cfg == NULL) {
      *why = D3D12_VIDEO_LUT_WHY_FLAGS;
      return 0;
   }
   if ((cfg->ConfigFlags & ~D3D12_VIDEO_LUT_CONFIG_ENABLE) != 0u) {
      *why = D3D12_VIDEO_LUT_WHY_FLAGS;
      return 0;
   }
   if ((cfg->ConfigFlags & D3D12_VIDEO_LUT_CONFIG_ENABLE) == 0u)
      return 1;
   if (!d3d12_video_lut_format_ok(cfg->Format1DLUT)) {
      *why = D3D12_VIDEO_LUT_WHY_FORMAT_1D;
      return 0;
   }
   if (!d3d12_video_lut_format_ok(cfg->Format3DLUT)) {
      *why = D3D12_VIDEO_LUT_WHY_FORMAT_3D;
      return 0;
   }
   if (cfg->Interpolation3DLUT != D3D12_VIDEO_LUT_MODE_TRILINEAR &&
       cfg->Interpolation3DLUT != D3D12_VIDEO_LUT_MODE_TETRAHEDRAL) {
      *why = D3D12_VIDEO_LUT_WHY_INTERP;
      return 0;
   }
   if (d3d12_video_lut_dimension_n(cfg->Dimension3DLUT) == 0u) {
      *why = D3D12_VIDEO_LUT_WHY_DIMENSION;
      return 0;
   }
   return 1;
}

/* 层着色器读的查找表参数块。由录制入口每帧填进层参数块所指的一块临时缓冲，
 * 成员按 std430 对齐（一维表的三行四列占 48 字节，地址按 8 字节对齐）；下面的
 * 静态断言锁住每个偏移，GLSL 侧的结构逐字段相同。lut_params 为 0 表示这一层不
 * 走复合级。
 *
 * 排法：csc 是 CSC 的三行四列（第 c 行是 M0c、M1c、M2c、M3c）。enable 为 0 时
 * 整个参数块不看。in_map 说明输入是 YUV（R=V、G=U、B=Y）还是 RGB；out_yuv 说明
 * 三维表的输出空间是 YCbCr（Y=B、U=G、V=R）；interp 取模式码；lut1d_size 是
 * 一维表与间隔曲线的项数（本驱动固定 1024）；spacing_addr 为 0 表示均匀间隔；
 * lut3d_n 是三维表每条边的顶点数（也就说明维度码）；行距与层距是表在缓冲里的
 * 字节距离。 */
struct d3d12_video_vp_lut_params {
   uint32_t enable;
   uint32_t in_map;
   uint32_t out_yuv;
   uint32_t interp;
   float csc[12];
   uint64_t lut1d_addr;
   uint32_t lut1d_fmt;
   uint32_t lut1d_size;
   uint64_t spacing_addr;
   uint32_t lut3d_fmt;
   uint32_t lut3d_n;
   uint64_t lut3d_addr;
   uint32_t lut3d_row_pitch;
   uint32_t lut3d_slice_pitch;
};

static_assert(offsetof(struct d3d12_video_vp_lut_params, enable) == 0 &&
                 offsetof(struct d3d12_video_vp_lut_params, in_map) == 4 &&
                 offsetof(struct d3d12_video_vp_lut_params, out_yuv) == 8 &&
                 offsetof(struct d3d12_video_vp_lut_params, interp) == 12 &&
                 offsetof(struct d3d12_video_vp_lut_params, csc) == 16 &&
                 offsetof(struct d3d12_video_vp_lut_params, lut1d_addr) == 64 &&
                 offsetof(struct d3d12_video_vp_lut_params, lut1d_fmt) == 72 &&
                 offsetof(struct d3d12_video_vp_lut_params, lut1d_size) == 76 &&
                 offsetof(struct d3d12_video_vp_lut_params, spacing_addr) == 80 &&
                 offsetof(struct d3d12_video_vp_lut_params, lut3d_fmt) == 88 &&
                 offsetof(struct d3d12_video_vp_lut_params, lut3d_n) == 92 &&
                 offsetof(struct d3d12_video_vp_lut_params, lut3d_addr) == 96 &&
                 offsetof(struct d3d12_video_vp_lut_params, lut3d_row_pitch) ==
                    104 &&
                 offsetof(struct d3d12_video_vp_lut_params, lut3d_slice_pitch) ==
                    108,
              "d3d12_video_vp_lut_params must match vp_layer.comp");
static_assert(sizeof(struct d3d12_video_vp_lut_params) == 112,
              "d3d12_video_vp_lut_params must be 112 bytes");

/* ---- 复合级的参照 ---------------------------------------------------------- */

/* 三通道的钳位：CSC 与一维表的输出都钳到 [0, 1]。 */
static inline float
d3d12_video_lut_clamp01(float value)
{
   return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
}

/* CSC 矩阵的转置：pCSCMatrix[x][y] 是 Mxy，着色器读三行四列，第 c 行是
 * (M0c, M1c, M2c, M3c)。参数块的 csc 用的就是这个排法。 */
static inline void
d3d12_video_lut_csc_rows(const float m[4][3], float rows[12])
{
   uint32_t c;

   for (c = 0; c < 3u; ++c) {
      rows[c * 4u + 0u] = m[0][c];
      rows[c * 4u + 1u] = m[1][c];
      rows[c * 4u + 2u] = m[2][c];
      rows[c * 4u + 3u] = m[3][c];
   }
}

/* CSC：O_c = M0c·R + M1c·G + M2c·B + M3c，三通道各钳到 [0, 1]。rows 是
 * csc_rows 的结果。 */
static inline void
d3d12_video_lut_csc_apply(const float rows[12], const float rgb[3],
                          float out[3])
{
   uint32_t c;

   for (c = 0; c < 3u; ++c) {
      out[c] = d3d12_video_lut_clamp01(rows[c * 4u + 0u] * rgb[0] +
                                       rows[c * 4u + 1u] * rgb[1] +
                                       rows[c * 4u + 2u] * rgb[2] +
                                       rows[c * 4u + 3u]);
   }
}

/* 一维表的均匀间隔：x 落在 [0, 1]，第 i 项对应 i/(n-1)。在相邻两项之间线性
 * 插值，结果钳到 [0, 1]（规范要求一维表的输出先钳位再交给三维表，浮点表的表值
 * 可以大于 1）。表为空或只有一项时无从插值，返回 0 或那一项（一维表的项数是 1024，
 * 只是防御）。 */
static inline float
d3d12_video_lut_1d_uniform(float x, const float *table, uint32_t n)
{
   float p, f;
   uint32_t i;

   if (table == NULL || n == 0u)
      return 0.0f;
   if (n == 1u)
      return d3d12_video_lut_clamp01(table[0]);
   p = d3d12_video_lut_clamp01(x) * (float)(n - 1u);
   i = (uint32_t)p;
   if (i > n - 2u)
      i = n - 2u;
   f = p - (float)i;
   return d3d12_video_lut_clamp01(table[i] * (1.0f - f) + table[i + 1u] * f);
}

/* 一维表的按间隔曲线：找 spacing[lo] < x <= spacing[hi] 的区间，在区间内线性
 * 插值，结果钳到 [0, 1]；x 不大于首项时取 table[0]，不小于末项时取 table[n-1]。
 * spacing 必须按升序（规范只要求它把 [0, 1] 映射到表的项，不要求一维表的表值
 * 单调）。 */
static inline float
d3d12_video_lut_1d_spacing(float x, const float *table, const float *spacing,
                           uint32_t n)
{
   uint32_t lo, hi, mid;
   float denom, f;

   if (table == NULL || spacing == NULL)
      return 0.0f;
   if (n < 2u)
      return n == 1u ? d3d12_video_lut_clamp01(table[0]) : 0.0f;
   if (x <= spacing[0])
      return d3d12_video_lut_clamp01(table[0]);
   if (x >= spacing[n - 1u])
      return d3d12_video_lut_clamp01(table[n - 1u]);
   lo = 0u;
   hi = n - 1u;
   while (hi - lo > 1u) {
      mid = lo + (hi - lo) / 2u;
      if (spacing[mid] < x)
         lo = mid;
      else
         hi = mid;
   }
   denom = spacing[hi] - spacing[lo];
   if (denom <= 0.0f)
      return d3d12_video_lut_clamp01(table[hi]);
   f = (x - spacing[lo]) / denom;
   return d3d12_video_lut_clamp01(table[lo] * (1.0f - f) + table[hi] * f);
}

/* 三维表的一个顶点：R 走宽（x）、G 走高（y）、B 走深（z），每项三个分量按
 * R、G、B 排。表按 z 外层、y 中层、x 内层复制进缓冲（规范的填写次序）。 */
static inline const float *
d3d12_video_lut_cube_at(uint32_t n, const float *cube, uint32_t x, uint32_t y,
                        uint32_t z)
{
   size_t index = (((size_t)z * n + y) * n + x) * 3u;

   return &cube[index];
}

/* 输入坐标的落点与小数部分：坐标 x = r·(N-1)，格子下标取不大于坐标的最大整数，
 * 到最后一个格子为止（坐标恰为 N-1 时取末格、小数部分为 1）。 */
static inline void
d3d12_video_lut_3d_cell(uint32_t n, const float rgb[3], uint32_t idx[3],
                        float frac[3])
{
   uint32_t k;

   for (k = 0; k < 3u; ++k) {
      float p = d3d12_video_lut_clamp01(rgb[k]) * (float)(n - 1u);

      idx[k] = (uint32_t)p;
      if (idx[k] > n - 2u)
         idx[k] = n - 2u;
      frac[k] = p - (float)idx[k];
   }
}

/* 三维表的三线性插值：取周围的 8 个顶点，按三方向的小数部分加权。n 小于 2 时
 * 出参三通道都是 0（三维表的每边至少 17 个顶点，只是防御）。 */
static inline void
d3d12_video_lut_3d_trilinear(uint32_t n, const float *cube, const float rgb[3],
                             float out[3])
{
   uint32_t idx[3];
   float frac[3];
   float acc[3] = {0.0f, 0.0f, 0.0f};
   uint32_t dx, dy, dz, c;

   if (n < 2u || cube == NULL) {
      out[0] = 0.0f;
      out[1] = 0.0f;
      out[2] = 0.0f;
      return;
   }
   d3d12_video_lut_3d_cell(n, rgb, idx, frac);
   for (dz = 0; dz < 2u; ++dz) {
      for (dy = 0; dy < 2u; ++dy) {
         for (dx = 0; dx < 2u; ++dx) {
            const float *v = d3d12_video_lut_cube_at(
               n, cube, idx[0] + dx, idx[1] + dy, idx[2] + dz);
            float w = (dx ? frac[0] : 1.0f - frac[0]) *
                      (dy ? frac[1] : 1.0f - frac[1]) *
                      (dz ? frac[2] : 1.0f - frac[2]);

            for (c = 0; c < 3u; ++c)
               acc[c] += w * v[c];
         }
      }
   }
   for (c = 0; c < 3u; ++c)
      out[c] = acc[c];
}

/* 三维表的四面体插值：按三个小数部分的大小次序选出六个四面体之一，取其中的 4
 * 个顶点加权。立方体的对角线两端始终参与。n 小于 2 时出参三通道都是 0。 */
static inline void
d3d12_video_lut_3d_tetrahedral(uint32_t n, const float *cube, const float rgb[3],
                               float out[3])
{
   uint32_t idx[3];
   float frac[3];
   const float *c000, *c111, *a, *b;
   float w0, w1, w2, w3;
   uint32_t c;

   if (n < 2u || cube == NULL) {
      out[0] = 0.0f;
      out[1] = 0.0f;
      out[2] = 0.0f;
      return;
   }
   d3d12_video_lut_3d_cell(n, rgb, idx, frac);
   c000 = d3d12_video_lut_cube_at(n, cube, idx[0], idx[1], idx[2]);
   c111 = d3d12_video_lut_cube_at(n, cube, idx[0] + 1u, idx[1] + 1u,
                                  idx[2] + 1u);
   if (frac[0] >= frac[1] && frac[1] >= frac[2]) {
      a = d3d12_video_lut_cube_at(n, cube, idx[0] + 1u, idx[1], idx[2]);
      b = d3d12_video_lut_cube_at(n, cube, idx[0] + 1u, idx[1] + 1u, idx[2]);
      w0 = 1.0f - frac[0];
      w1 = frac[0] - frac[1];
      w2 = frac[1] - frac[2];
      w3 = frac[2];
   } else if (frac[0] >= frac[2] && frac[2] >= frac[1]) {
      a = d3d12_video_lut_cube_at(n, cube, idx[0] + 1u, idx[1], idx[2]);
      b = d3d12_video_lut_cube_at(n, cube, idx[0] + 1u, idx[1], idx[2] + 1u);
      w0 = 1.0f - frac[0];
      w1 = frac[0] - frac[2];
      w2 = frac[2] - frac[1];
      w3 = frac[1];
   } else if (frac[2] >= frac[0] && frac[0] >= frac[1]) {
      a = d3d12_video_lut_cube_at(n, cube, idx[0], idx[1], idx[2] + 1u);
      b = d3d12_video_lut_cube_at(n, cube, idx[0] + 1u, idx[1], idx[2] + 1u);
      w0 = 1.0f - frac[2];
      w1 = frac[2] - frac[0];
      w2 = frac[0] - frac[1];
      w3 = frac[1];
   } else if (frac[1] >= frac[0] && frac[0] >= frac[2]) {
      a = d3d12_video_lut_cube_at(n, cube, idx[0], idx[1] + 1u, idx[2]);
      b = d3d12_video_lut_cube_at(n, cube, idx[0] + 1u, idx[1] + 1u, idx[2]);
      w0 = 1.0f - frac[1];
      w1 = frac[1] - frac[0];
      w2 = frac[0] - frac[2];
      w3 = frac[2];
   } else if (frac[1] >= frac[2] && frac[2] >= frac[0]) {
      a = d3d12_video_lut_cube_at(n, cube, idx[0], idx[1] + 1u, idx[2]);
      b = d3d12_video_lut_cube_at(n, cube, idx[0], idx[1] + 1u, idx[2] + 1u);
      w0 = 1.0f - frac[1];
      w1 = frac[1] - frac[2];
      w2 = frac[2] - frac[0];
      w3 = frac[0];
   } else {
      a = d3d12_video_lut_cube_at(n, cube, idx[0], idx[1], idx[2] + 1u);
      b = d3d12_video_lut_cube_at(n, cube, idx[0], idx[1] + 1u, idx[2] + 1u);
      w0 = 1.0f - frac[2];
      w1 = frac[2] - frac[1];
      w2 = frac[1] - frac[0];
      w3 = frac[0];
   }
   for (c = 0; c < 3u; ++c)
      out[c] = w0 * c000[c] + w1 * a[c] + w2 * b[c] + w3 * c111[c];
}

/* 进复合级的通道映射：YUV 格式的输入取 R = V、G = U、B = Y（NV12、P010、YUY2、
 * AYUV 都是这个映射），RGB 格式的输入按 R、G、B 原样。alpha 不参与复合级。 */
static inline void
d3d12_video_lut_map_in(int yuv, const float in[3], float rgb[3])
{
   if (yuv) {
      rgb[0] = in[2];
      rgb[1] = in[1];
      rgb[2] = in[0];
   } else {
      rgb[0] = in[0];
      rgb[1] = in[1];
      rgb[2] = in[2];
   }
}

/* 三维表的输出回到取样值：三维表的输出空间是 YCbCr 时按 Y = B、U = G、V = R
 * 排回去，是 RGB 时原样。 */
static inline void
d3d12_video_lut_map_out(int yuv_out, const float rgb[3], float out[3])
{
   if (yuv_out) {
      out[0] = rgb[2];
      out[1] = rgb[1];
      out[2] = rgb[0];
   } else {
      out[0] = rgb[0];
      out[1] = rgb[1];
      out[2] = rgb[2];
   }
}

/* ---- 混合的参照（输出一侧的线性光） ---------------------------------------- */

/* 传输特性码，与 VideoProcessorState.h 的 enum VlTransfer 同值；层参数块的
 * in_transfer、out_transfer 取的就是这一组码，层着色器的 trc_to_linear 与
 * trc_from_linear 也按同一组码分支。 */
#define D3D12_VIDEO_LUT_TRC_BT709 1u
#define D3D12_VIDEO_LUT_TRC_GAMMA22 4u
#define D3D12_VIDEO_LUT_TRC_GAMMA28 5u
#define D3D12_VIDEO_LUT_TRC_LINEAR 8u
#define D3D12_VIDEO_LUT_TRC_SMPTE2084 16u

/* ST 2084（PQ）的曲线常数与 SDR 白的亮度，与 vl_compositor_cs.c 的
 * cs_trc_to_linear 相同。 */
#define D3D12_VIDEO_LUT_SDR_WHITE 203.0f
#define D3D12_VIDEO_LUT_PQ_C1 (3424.0f / 4096.0f)
#define D3D12_VIDEO_LUT_PQ_C2 (2413.0f / 4096.0f * 32.0f)
#define D3D12_VIDEO_LUT_PQ_C3 (2392.0f / 4096.0f * 32.0f)
#define D3D12_VIDEO_LUT_PQ_M1 (2610.0f / 4096.0f * 0.25f)
#define D3D12_VIDEO_LUT_PQ_M2 (2523.0f / 4096.0f * 128.0f)

/* 输出一侧传递特性上的一个通道解到线性光。BT709 一档按 BT.1886（2.4 次幂）；
 * PQ 按 ST 2084 的曲线解出，再乘 10000/203 换成相对 SDR 白的倍数（与着色器
 * 相同，SDR 内容的读数因此不再落在 [0, 1]）。负值先钳到 0，与着色器的 max 同。 */
static inline float
d3d12_video_lut_trc_to_linear(float value, uint32_t trc)
{
   const float c = value < 0.0f ? 0.0f : value;

   if (trc == D3D12_VIDEO_LUT_TRC_GAMMA22)
      return powf(c, 2.2f);
   if (trc == D3D12_VIDEO_LUT_TRC_GAMMA28)
      return powf(c, 2.8f);
   if (trc == D3D12_VIDEO_LUT_TRC_LINEAR)
      return c;
   if (trc == D3D12_VIDEO_LUT_TRC_SMPTE2084) {
      const float p = powf(c, 1.0f / D3D12_VIDEO_LUT_PQ_M2);
      const float d1 = p - D3D12_VIDEO_LUT_PQ_C1;
      const float d2 = D3D12_VIDEO_LUT_PQ_C2 - p * D3D12_VIDEO_LUT_PQ_C3;

      return powf((d1 < 0.0f ? 0.0f : d1) / d2, 1.0f / D3D12_VIDEO_LUT_PQ_M1) *
             (10000.0f / D3D12_VIDEO_LUT_SDR_WHITE);
   }
   return powf(c, 2.4f);
}

/* 线性光的一个通道编码回输出一侧的传递特性：trc_to_linear 的逆。负值同样钳到
 * 0。PQ 一格把 10000/203 的倍数换回读数再按曲线编码。 */
static inline float
d3d12_video_lut_trc_from_linear(float value, uint32_t trc)
{
   const float c = value < 0.0f ? 0.0f : value;

   if (trc == D3D12_VIDEO_LUT_TRC_GAMMA22)
      return powf(c, 1.0f / 2.2f);
   if (trc == D3D12_VIDEO_LUT_TRC_GAMMA28)
      return powf(c, 1.0f / 2.8f);
   if (trc == D3D12_VIDEO_LUT_TRC_LINEAR)
      return c;
   if (trc == D3D12_VIDEO_LUT_TRC_SMPTE2084) {
      const float p = powf(c * (D3D12_VIDEO_LUT_SDR_WHITE / 10000.0f),
                           D3D12_VIDEO_LUT_PQ_M1);
      const float d1 = p * D3D12_VIDEO_LUT_PQ_C2 + D3D12_VIDEO_LUT_PQ_C1;
      const float d2 = p * D3D12_VIDEO_LUT_PQ_C3 + 1.0f;

      return powf(d1 / d2, D3D12_VIDEO_LUT_PQ_M2);
   }
   return powf(c, 1.0f / 2.4f);
}

/* 混合：src 是这一层算出的三个通道（输出一侧传递特性上），dst 是中间缓冲里已有
 * 的值（同一侧），k 是混合系数（平面 alpha 乘像素 alpha）。规范要求复合级之后的
 * 混合总在线性伽马上做 [参考: ext-src/DirectX-Specs/d3d/D3D12_Video_Processing_LUT.md:26]，
 * 因此两侧都先解到线性、按 k 加权、再编码回同一侧写回 dst。
 *
 * k 为 1 时直接覆盖、k 为 0 时 dst 不变，两者都不做换算：单路与完全不透明的一路
 * 结果与没有这一段时逐个相同。 */
static inline void
d3d12_video_lut_blend_linear(const float src[3], float dst[3], float k,
                             uint32_t trc)
{
   uint32_t c;

   if (k >= 1.0f) {
      for (c = 0; c < 3u; ++c)
         dst[c] = src[c];
      return;
   }
   if (!(k > 0.0f))
      return;
   for (c = 0; c < 3u; ++c) {
      const float lin = d3d12_video_lut_trc_to_linear(src[c], trc);
      const float was = d3d12_video_lut_trc_to_linear(dst[c], trc);

      dst[c] = d3d12_video_lut_trc_from_linear(was + (lin - was) * k, trc);
   }
}

/* 一张表拷进缓冲的字节数：行距按 256 取整，层距是行距 × 每条边的顶点数，总字节
 * 是层距 × 顶点数（三维表）。
 *
 * 前提：n 不超过 D3D12_VIDEO_LUT_NATIVE_1D_SIZE（1024，一维表与间隔曲线的宽度；
 * 三维表的 n 是 17、33、45 或 65），bpp 不超过 D3D12_VIDEO_LUT_MAX_BPP（8）。在此
 * 范围内层距不超过 8192 × 1024 = 2^23，row 与 slice 用 32 位不会截断；超出时三个
 * 出参都是 0，返回 0。n 为 0 或 bpp 为 0 时三个出参同样都是 0，返回 1。其余返回 1。
 *
 * total 与中间结果按 64 位算，32 位与 64 位进程结果相同。驱动只对三维表取
 * total（65 的维度、8 字节一项时 3,244,800 字节），一维表与间隔曲线只取 row。 */
static inline int
d3d12_video_lut_staging(uint32_t n, uint32_t bpp, uint32_t *row,
                        uint32_t *slice, uint64_t *total)
{
   uint64_t r = 0u;
   const int ok =
      n <= D3D12_VIDEO_LUT_NATIVE_1D_SIZE && bpp <= D3D12_VIDEO_LUT_MAX_BPP;

   if (ok && n != 0u && bpp != 0u) {
      uint64_t bytes = (uint64_t)n * bpp;

      r = (bytes + D3D12_VIDEO_LUT_ROW_ALIGN - 1u) / D3D12_VIDEO_LUT_ROW_ALIGN *
          D3D12_VIDEO_LUT_ROW_ALIGN;
   }
   if (row != NULL)
      *row = (uint32_t)r;
   if (slice != NULL)
      *slice = (uint32_t)(r * n);
   if (total != NULL)
      *total = r * n * n;
   return ok;
}

#endif /* D3D12_VIDEO_LUT_RULES_H */
