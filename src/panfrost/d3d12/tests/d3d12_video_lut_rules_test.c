/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频处理一维与三维查找表的纯逻辑用例（模块文档
 * rk3588gpu-win/docs/video/d3d12-video/lut/）：只 include d3d12_video_lut_rules.h，
 * 不建设备、不建列表。逐项核对表的格式与格式码、配置核对的判定次序与原因短词、
 * 参数块的偏移、通道映射、CSC 的转置与钳位、一维表的两种间隔与输出的钳位、三维表
 * 的两种插值、输出一侧线性光上的两路混合与单路覆盖，以及表拷进缓冲的行距、层距与
 * 总字节数。
 *
 * 输入与期望按 D3D12 视频查找表的三条规则逐值算出：CSC 的转置、一维表的区间、
 * 三维表的坐标。表格式取同两组真实用例：能力回答
 * 与探针要用的组合（一维与三维表同为 R8G8B8A8，以及同为 R10G10B10A2），插值与
 * 维度取探针计划要运行的两种插值与 Native1DLUTSize 以外的四个维度。配置核对另按
 * 枚举表外的取值输入一遍（ConfigFlags 0x2、Interpolation3DLUT 2、
 * Dimension3DLUT 4，以及三维表的格式填 NV12）。
 * 文档：VID-D12V-LUT
 */

#include "d3d12_video_lut_rules.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

static void
expect_near(unsigned line, float got, double want, double tol)
{
   double diff = (double)got - want;

   if (diff < 0.0)
      diff = -diff;
   if (diff > tol) {
      fprintf(stderr, "FAIL %u: got %.9g want %.9g (tol %.1e)\n", line,
              (double)got, want, tol);
      fails++;
   }
}

#define EXPECT_NEAR(got, want, tol) expect_near(__LINE__, (got), (want), (tol))

static void
expect_rgb(unsigned line, const float got[3], double r, double g, double b,
           double tol)
{
   double dr = (double)got[0] - r;
   double dg = (double)got[1] - g;
   double db = (double)got[2] - b;

   if (dr < 0.0)
      dr = -dr;
   if (dg < 0.0)
      dg = -dg;
   if (db < 0.0)
      db = -db;
   if (dr > tol || dg > tol || db > tol) {
      fprintf(stderr, "FAIL %u: got (%.9g, %.9g, %.9g) want (%.9g, %.9g, %.9g)"
              " (tol %.1e)\n",
              line, (double)got[0], (double)got[1], (double)got[2], r, g, b,
              tol);
      fails++;
   }
}

#define EXPECT_RGB(got, r, g, b, tol) expect_rgb(__LINE__, (got), (r), (g), (b), (tol))

/* ---- 表的格式与格式码 ------------------------------------------------------ */

static void
case_formats(void)
{
   /* 五种 RGB 格式可以建表；解码与视频处理的 YUV 格式不能，间隔曲线的格式
    * R16_FLOAT 也不能（间隔曲线另有固定的格式）。 */
   CHECK(d3d12_video_lut_format_ok(D3D12_VIDEO_LUT_FORMAT_R8G8B8A8_UNORM));
   CHECK(d3d12_video_lut_format_ok(D3D12_VIDEO_LUT_FORMAT_B8G8R8A8_UNORM));
   CHECK(d3d12_video_lut_format_ok(D3D12_VIDEO_LUT_FORMAT_B8G8R8X8_UNORM));
   CHECK(d3d12_video_lut_format_ok(D3D12_VIDEO_LUT_FORMAT_R10G10B10A2_UNORM));
   CHECK(d3d12_video_lut_format_ok(D3D12_VIDEO_LUT_FORMAT_R16G16B16A16_FLOAT));

   CHECK(!d3d12_video_lut_format_ok(103u)); /* DXGI_FORMAT_NV12 */
   CHECK(!d3d12_video_lut_format_ok(104u)); /* DXGI_FORMAT_P010 */
   CHECK(!d3d12_video_lut_format_ok(100u)); /* DXGI_FORMAT_AYUV */
   CHECK(!d3d12_video_lut_format_ok(107u)); /* DXGI_FORMAT_YUY2 */
   CHECK(!d3d12_video_lut_format_ok(D3D12_VIDEO_LUT_FORMAT_R16_FLOAT));
   CHECK(!d3d12_video_lut_format_ok(0u));

   /* 格式码取视频处理的 enum d3d12_video_vp_fmt 的 5～9，层着色器按同一组码
    * 拆包；表外格式回 NONE。 */
   CHECK(d3d12_video_lut_fmt_code(D3D12_VIDEO_LUT_FORMAT_R8G8B8A8_UNORM) ==
         (uint32_t)D3D12_VIDEO_VP_FMT_R8G8B8A8);
   CHECK(d3d12_video_lut_fmt_code(D3D12_VIDEO_LUT_FORMAT_B8G8R8A8_UNORM) ==
         (uint32_t)D3D12_VIDEO_VP_FMT_B8G8R8A8);
   CHECK(d3d12_video_lut_fmt_code(D3D12_VIDEO_LUT_FORMAT_B8G8R8X8_UNORM) ==
         (uint32_t)D3D12_VIDEO_VP_FMT_B8G8R8X8);
   CHECK(d3d12_video_lut_fmt_code(D3D12_VIDEO_LUT_FORMAT_R10G10B10A2_UNORM) ==
         (uint32_t)D3D12_VIDEO_VP_FMT_R10G10B10A2);
   CHECK(d3d12_video_lut_fmt_code(D3D12_VIDEO_LUT_FORMAT_R16G16B16A16_FLOAT) ==
         (uint32_t)D3D12_VIDEO_VP_FMT_R16G16B16A16_FLOAT);
   CHECK(d3d12_video_lut_fmt_code(103u) == (uint32_t)D3D12_VIDEO_VP_FMT_NONE);

   /* 四个维度码各对应一条边的顶点数，表外码回 0。 */
   CHECK(d3d12_video_lut_dimension_n(D3D12_VIDEO_LUT_DIMENSION_17) == 17u);
   CHECK(d3d12_video_lut_dimension_n(D3D12_VIDEO_LUT_DIMENSION_33) == 33u);
   CHECK(d3d12_video_lut_dimension_n(D3D12_VIDEO_LUT_DIMENSION_45) == 45u);
   CHECK(d3d12_video_lut_dimension_n(D3D12_VIDEO_LUT_DIMENSION_65) == 65u);
   CHECK(d3d12_video_lut_dimension_n(4u) == 0u);

   /* 能力回答的三组位与配置的位。 */
   CHECK(D3D12_VIDEO_LUT_SUPPORT_FLAGS == 0x7u);
   CHECK(D3D12_VIDEO_LUT_INTERP_FLAGS == 0x3u);
   CHECK(D3D12_VIDEO_LUT_DIM_FLAGS == 0xFu);
   CHECK(D3D12_VIDEO_LUT_CONFIG_ENABLE == 0x1u);
   CHECK(D3D12_VIDEO_LUT_NATIVE_1D_SIZE == 1024u);
   CHECK(D3D12_VIDEO_LUT_CUSTOM_COLOR_SPACE == 0xFFFFFFFFu);
   CHECK(D3D12_VIDEO_LUT_RESOURCE_FLAG_3D == 0x4000u);
   CHECK(D3D12_VIDEO_LUT_RESOURCE_FLAG_1D == 0x10000u);
}

/* ---- 配置核对 -------------------------------------------------------------- */

/* 能力回答与探针要用的一组合法配置：两张表都是 R8G8B8A8、三维表 33、四面体。 */
static struct d3d12_video_lut_config_view
good_config(void)
{
   struct d3d12_video_lut_config_view cfg;

   cfg.ConfigFlags = D3D12_VIDEO_LUT_CONFIG_ENABLE;
   cfg.UpsampledChromaInput = 0u; /* DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 */
   cfg.Format1DLUT = D3D12_VIDEO_LUT_FORMAT_R8G8B8A8_UNORM;
   cfg.Format3DLUT = D3D12_VIDEO_LUT_FORMAT_R8G8B8A8_UNORM;
   cfg.ColorSpace3DLUTOutput = 0u; /* RGB_FULL_G22_NONE_P709 */
   cfg.Interpolation3DLUT = D3D12_VIDEO_LUT_MODE_TETRAHEDRAL;
   cfg.Dimension3DLUT = D3D12_VIDEO_LUT_DIMENSION_33;
   return cfg;
}

static void
expect_config(unsigned line, const struct d3d12_video_lut_config_view *cfg,
              const char *want)
{
   const char *why = "not-called";
   int ok = d3d12_video_lut_config_check(cfg, &why);

   if (want == NULL) {
      if (!ok || why != NULL) {
         fprintf(stderr, "FAIL %u: expected pass, got ok=%d why=%s\n", line, ok,
                 why != NULL ? why : "NULL");
         fails++;
      }
      return;
   }
   if (ok || why == NULL || strcmp(why, want) != 0) {
      fprintf(stderr, "FAIL %u: expected %s, got ok=%d why=%s\n", line, want, ok,
              why != NULL ? why : "NULL");
      fails++;
   }
}

#define EXPECT_CONFIG(cfg, want) expect_config(__LINE__, &(cfg), (want))

static void
case_config(void)
{
   struct d3d12_video_lut_config_view cfg;

   /* 真实的合法组合：能力回答第 52 类的两个例子各来一组。第一个例子是
    * R10G10B10A2 的输入与表（Custom to sRGB），第二个是 R8G8B8A8 的表（P010
    * 输入到 R10G10B10A2 输出）。插值与维度取探针要运行的两种插值与 33、65。 */
   cfg = good_config();
   cfg.Format1DLUT = D3D12_VIDEO_LUT_FORMAT_R10G10B10A2_UNORM;
   cfg.Format3DLUT = D3D12_VIDEO_LUT_FORMAT_R10G10B10A2_UNORM;
   cfg.Interpolation3DLUT = D3D12_VIDEO_LUT_MODE_TRILINEAR;
   cfg.Dimension3DLUT = D3D12_VIDEO_LUT_DIMENSION_65;
   EXPECT_CONFIG(cfg, NULL);

   cfg = good_config();
   EXPECT_CONFIG(cfg, NULL);

   /* 十六位浮点表（HDR 的表）与 17、45 两个维度。 */
   cfg = good_config();
   cfg.Format1DLUT = D3D12_VIDEO_LUT_FORMAT_R16G16B16A16_FLOAT;
   cfg.Format3DLUT = D3D12_VIDEO_LUT_FORMAT_R16G16B16A16_FLOAT;
   cfg.Dimension3DLUT = D3D12_VIDEO_LUT_DIMENSION_17;
   EXPECT_CONFIG(cfg, NULL);
   cfg.Dimension3DLUT = D3D12_VIDEO_LUT_DIMENSION_45;
   EXPECT_CONFIG(cfg, NULL);

   /* 未开 ENABLE 时其余字段不看：应用可以留任意值。 */
   cfg = good_config();
   cfg.ConfigFlags = 0u;
   cfg.Format1DLUT = 0u;
   cfg.Format3DLUT = 0u;
   cfg.Interpolation3DLUT = 2u;
   cfg.Dimension3DLUT = 4u;
   EXPECT_CONFIG(cfg, NULL);

   /* 枚举表外的取值：ConfigFlags 只许含 ENABLE。 */
   cfg = good_config();
   cfg.ConfigFlags = 0x2u;
   EXPECT_CONFIG(cfg, D3D12_VIDEO_LUT_WHY_FLAGS);
   cfg = good_config();
   cfg.ConfigFlags = D3D12_VIDEO_LUT_CONFIG_ENABLE | 0x2u;
   EXPECT_CONFIG(cfg, D3D12_VIDEO_LUT_WHY_FLAGS);

   /* 两张表的格式各判一次；三维表的格式填 YUV 格式（NV12）最容易被当成可用。 */
   cfg = good_config();
   cfg.Format1DLUT = 103u;
   EXPECT_CONFIG(cfg, D3D12_VIDEO_LUT_WHY_FORMAT_1D);
   cfg = good_config();
   cfg.Format1DLUT = D3D12_VIDEO_LUT_FORMAT_R16_FLOAT;
   EXPECT_CONFIG(cfg, D3D12_VIDEO_LUT_WHY_FORMAT_1D);
   cfg = good_config();
   cfg.Format3DLUT = 103u;
   EXPECT_CONFIG(cfg, D3D12_VIDEO_LUT_WHY_FORMAT_3D);

   /* 插值模式的枚举表外取值 2，维度码的枚举表外取值 4。 */
   cfg = good_config();
   cfg.Interpolation3DLUT = 2u;
   EXPECT_CONFIG(cfg, D3D12_VIDEO_LUT_WHY_INTERP);
   cfg = good_config();
   cfg.Dimension3DLUT = 4u;
   EXPECT_CONFIG(cfg, D3D12_VIDEO_LUT_WHY_DIMENSION);

   /* 两张表同时不合时按次序先报一维表。 */
   cfg = good_config();
   cfg.Format1DLUT = 103u;
   cfg.Format3DLUT = 103u;
   EXPECT_CONFIG(cfg, D3D12_VIDEO_LUT_WHY_FORMAT_1D);

   /* 空指针按 flags 拒绝。 */
   expect_config(__LINE__, NULL, D3D12_VIDEO_LUT_WHY_FLAGS);
}

/* ---- 参数块 ---------------------------------------------------------------- */

static void
case_params(void)
{
   struct d3d12_video_vp_lut_params p;

   CHECK(offsetof(struct d3d12_video_vp_lut_params, enable) == 0u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, in_map) == 4u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, out_yuv) == 8u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, interp) == 12u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, csc) == 16u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, lut1d_addr) == 64u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, lut1d_fmt) == 72u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, lut1d_size) == 76u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, spacing_addr) == 80u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, lut3d_fmt) == 88u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, lut3d_n) == 92u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, lut3d_addr) == 96u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, lut3d_row_pitch) == 104u);
   CHECK(offsetof(struct d3d12_video_vp_lut_params, lut3d_slice_pitch) == 108u);
   CHECK(sizeof(struct d3d12_video_vp_lut_params) == 112u);

   /* 参数块的初值可以整块清零：enable 为 0 表示这一层不走复合级。 */
   memset(&p, 0, sizeof p);
   CHECK(p.enable == 0u);
}

/* ---- CSC ------------------------------------------------------------------- */

static void
case_csc(void)
{
   /* 查找表规范的例子：pCSCMatrix[x][y] = Mxy。 */
   const float m[4][3] = {{0.5f, 0.1f, 0.0f},
                          {0.2f, 0.6f, 0.1f},
                          {0.1f, 0.1f, 0.7f},
                          {0.05f, -0.02f, 0.1f}};
   const float in[3] = {0.4f, 0.6f, 0.8f};
   float rows[12];
   float out[3];

   d3d12_video_lut_csc_rows(m, rows);
   /* 三行四列，第 c 行是 (M0c, M1c, M2c, M3c)。 */
   EXPECT_NEAR(rows[0], 0.5, 1e-6);
   EXPECT_NEAR(rows[1], 0.2, 1e-6);
   EXPECT_NEAR(rows[2], 0.1, 1e-6);
   EXPECT_NEAR(rows[3], 0.05, 1e-6);
   EXPECT_NEAR(rows[4], 0.1, 1e-6);
   EXPECT_NEAR(rows[5], 0.6, 1e-6);
   EXPECT_NEAR(rows[6], 0.1, 1e-6);
   EXPECT_NEAR(rows[7], -0.02, 1e-6);
   EXPECT_NEAR(rows[8], 0.0, 1e-6);
   EXPECT_NEAR(rows[9], 0.1, 1e-6);
   EXPECT_NEAR(rows[10], 0.7, 1e-6);
   EXPECT_NEAR(rows[11], 0.1, 1e-6);

   d3d12_video_lut_csc_apply(rows, in, out);
   EXPECT_RGB(out, 0.45, 0.46, 0.72, 1e-6);
   CHECK(out[0] >= 0.0f && out[0] <= 1.0f);
   CHECK(out[1] >= 0.0f && out[1] <= 1.0f);
   CHECK(out[2] >= 0.0f && out[2] <= 1.0f);

   /* 钳位：2 倍增益与 B 偏置 -0.5，R 与 B 落到 [0, 1] 之外。 */
   {
      const float m2[4][3] = {{2.0f, 0.0f, 0.0f},
                              {0.0f, 2.0f, 0.0f},
                              {0.0f, 0.0f, 2.0f},
                              {0.0f, 0.0f, -0.5f}};
      const float in2[3] = {0.9f, 0.1f, 0.2f};

      d3d12_video_lut_csc_rows(m2, rows);
      d3d12_video_lut_csc_apply(rows, in2, out);
      EXPECT_RGB(out, 1.0, 0.2, 0.0, 1e-6);
   }
}

/* ---- 通道映射 -------------------------------------------------------------- */

static void
case_map(void)
{
   /* NV12、P010、YUY2、AYUV 的输入按 R=V、G=U、B=Y。 */
   const float yuv[3] = {0.5f, 0.25f, 0.75f}; /* Y、U、V */
   float rgb[3];
   float out[3];

   d3d12_video_lut_map_in(1, yuv, rgb);
   EXPECT_RGB(rgb, 0.75, 0.25, 0.5, 1e-6);

   /* RGB 格式的输入按原样。 */
   d3d12_video_lut_map_in(0, yuv, rgb);
   EXPECT_RGB(rgb, 0.5, 0.25, 0.75, 1e-6);

   /* 三维表的输出空间是 YCbCr 时按 Y=B、U=G、V=R 排回去，与进复合级的映射
    * 互为反向：R、G、B 为 0.75、0.25、0.5 时回到 Y、U、V 为 0.5、0.25、0.75。 */
   {
      const float rgb2[3] = {0.75f, 0.25f, 0.5f};

      d3d12_video_lut_map_out(1, rgb2, out);
      EXPECT_RGB(out, 0.5, 0.25, 0.75, 1e-6);
      d3d12_video_lut_map_out(0, rgb2, out);
      EXPECT_RGB(out, 0.75, 0.25, 0.5, 1e-6);
   }
}

/* ---- 一维表 ---------------------------------------------------------------- */

static void
case_1d_uniform(void)
{
   float table[D3D12_VIDEO_LUT_NATIVE_1D_SIZE];
   uint32_t i;

   /* 1024 项的伽马 2.2 表：t[i] = (i/1023)^2.2，查到的近似 x^2.2。 */
   for (i = 0; i < D3D12_VIDEO_LUT_NATIVE_1D_SIZE; ++i)
      table[i] = powf((float)i / 1023.0f, 2.2f);

   EXPECT_NEAR(d3d12_video_lut_1d_uniform(0.0f, table, 1024u), 0.0, 1e-5);
   EXPECT_NEAR(d3d12_video_lut_1d_uniform(0.25f, table, 1024u), 0.047366, 1e-5);
   EXPECT_NEAR(d3d12_video_lut_1d_uniform(0.5f, table, 1024u), 0.217638, 1e-5);
   EXPECT_NEAR(d3d12_video_lut_1d_uniform(0.123456f, table, 1024u), 0.010031,
               1e-5);
   EXPECT_NEAR(d3d12_video_lut_1d_uniform(1.0f, table, 1024u), 1.0, 1e-5);

   /* 越界的 x 先钳到 [0, 1]。 */
   EXPECT_NEAR(d3d12_video_lut_1d_uniform(-0.5f, table, 1024u), 0.0, 1e-5);
   EXPECT_NEAR(d3d12_video_lut_1d_uniform(2.0f, table, 1024u), 1.0, 1e-5);

   /* 四项的非单调表：线性插值对表值没有单调要求，一次查表跨越两个区间。 */
   {
      const float nm[4] = {0.0f, 1.0f, 0.0f, 1.0f};

      EXPECT_NEAR(d3d12_video_lut_1d_uniform(1.0f / 6.0f, nm, 4u), 0.5, 1e-6);
      EXPECT_NEAR(d3d12_video_lut_1d_uniform(0.5f, nm, 4u), 0.5, 1e-6);
   }

   /* 十六位浮点表的表值可以大于 1（应用的 HDR 表可以存到 1 以上），一维表的输出
    * 钳到 [0, 1]：查到 2.0 的项与在 0.5、2.0 之间插值越过 1 的结果都取 1.0，负的
    * 表值取 0.0。 */
   {
      const float f16[4] = {0.0f, 0.5f, 2.0f, 2.0f};
      const float neg[2] = {-1.0f, -1.0f};

      EXPECT_NEAR(d3d12_video_lut_1d_uniform(2.0f / 3.0f, f16, 4u), 1.0, 1e-6);
      EXPECT_NEAR(d3d12_video_lut_1d_uniform(1.0f, f16, 4u), 1.0, 1e-6);
      EXPECT_NEAR(d3d12_video_lut_1d_uniform(0.5f, f16, 4u), 1.0, 1e-6);
      EXPECT_NEAR(d3d12_video_lut_1d_uniform(0.5f, neg, 2u), 0.0, 1e-6);
   }

   /* 只有一项或空表时的防御。 */
   {
      const float one[1] = {0.25f};

      EXPECT_NEAR(d3d12_video_lut_1d_uniform(0.7f, one, 1u), 0.25, 1e-6);
      EXPECT_NEAR(d3d12_video_lut_1d_uniform(0.7f, NULL, 4u), 0.0, 1e-6);
   }
}

static void
case_1d_spacing(void)
{
   /* 四项的小表：s = (0, 0.1, 0.5, 1)，t = (0, 0.5, 0.75, 1)。 */
   const float t4[4] = {0.0f, 0.5f, 0.75f, 1.0f};
   const float s4[4] = {0.0f, 0.1f, 0.5f, 1.0f};

   EXPECT_NEAR(d3d12_video_lut_1d_spacing(0.05f, t4, s4, 4u), 0.25, 1e-6);
   EXPECT_NEAR(d3d12_video_lut_1d_spacing(0.1f, t4, s4, 4u), 0.5, 1e-6);
   EXPECT_NEAR(d3d12_video_lut_1d_spacing(0.3f, t4, s4, 4u), 0.625, 1e-6);
   EXPECT_NEAR(d3d12_video_lut_1d_spacing(0.75f, t4, s4, 4u), 0.875, 1e-6);

   /* 首项及以下取 t[0]，末项及以上取 t[n-1]。 */
   EXPECT_NEAR(d3d12_video_lut_1d_spacing(0.0f, t4, s4, 4u), 0.0, 1e-6);
   EXPECT_NEAR(d3d12_video_lut_1d_spacing(1.0f, t4, s4, 4u), 1.0, 1e-6);

   /* 1024 项的曲线：s[i] = (i/1023)^2、t[i] = sqrt(s[i])，查到的是 sqrt(x)。 */
   {
      static float s[1024];
      static float t[1024];
      uint32_t i;

      for (i = 0; i < 1024u; ++i) {
         s[i] = ((float)i / 1023.0f) * ((float)i / 1023.0f);
         t[i] = sqrtf(s[i]);
      }
      EXPECT_NEAR(d3d12_video_lut_1d_spacing(0.01f, t, s, 1024u), 0.099999,
                  1e-5);
      EXPECT_NEAR(d3d12_video_lut_1d_spacing(0.5f, t, s, 1024u), 0.707107,
                  1e-5);
      EXPECT_NEAR(d3d12_video_lut_1d_spacing(0.9f, t, s, 1024u), 0.948683,
                  1e-5);
   }

   /* 间隔曲线下的表值同样可以大于 1，输出钳到 [0, 1]：t = (0, 0.5, 2, 1) 在
    * x = 0.3 的区间里线性插值是 1.25，取 1.0。 */
   {
      const float t_hi[4] = {0.0f, 0.5f, 2.0f, 1.0f};

      EXPECT_NEAR(d3d12_video_lut_1d_spacing(0.3f, t_hi, s4, 4u), 1.0, 1e-6);
      EXPECT_NEAR(d3d12_video_lut_1d_spacing(0.05f, t_hi, s4, 4u), 0.25, 1e-6);
   }

   /* 间隔曲线与表值为空的防御。 */
   EXPECT_NEAR(d3d12_video_lut_1d_spacing(0.5f, t4, NULL, 4u), 0.0, 1e-6);
   EXPECT_NEAR(d3d12_video_lut_1d_spacing(0.5f, NULL, s4, 4u), 0.0, 1e-6);
}

/* ---- 三维表 ---------------------------------------------------------------- */

enum cube_kind {
   CUBE_F3 = 0,
   CUBE_LINEAR = 1,
   CUBE_IDENTITY = 2,
};

/* 一张 N×N×N 的表：R 走宽、G 走高、B 走深，每项三个分量按 R、G、B 排。 */
static float *
make_cube(uint32_t n, enum cube_kind kind)
{
   float *cube = malloc(sizeof(float) * 3u * (size_t)n * n * n);
   uint32_t x, y, z;

   if (cube == NULL) {
      fprintf(stderr, "FAIL: cube N=%u allocation\n", n);
      fails++;
      return NULL;
   }
   for (z = 0; z < n; ++z) {
      for (y = 0; y < n; ++y) {
         for (x = 0; x < n; ++x) {
            float r = (float)x / (float)(n - 1u);
            float g = (float)y / (float)(n - 1u);
            float b = (float)z / (float)(n - 1u);
            float *v = &cube[(((size_t)z * n + y) * n + x) * 3u];

            switch (kind) {
            case CUBE_F3:
               v[0] = r * r;
               v[1] = g * b;
               v[2] = (r + g + b) / 3.0f;
               break;
            case CUBE_LINEAR:
               v[0] = 0.2f * r + 0.3f * g + 0.5f * b;
               v[1] = r;
               v[2] = 1.0f - b;
               break;
            default:
               v[0] = r;
               v[1] = g;
               v[2] = b;
               break;
            }
         }
      }
   }
   return cube;
}

static void
apply_3d(uint32_t n, const float *cube, const float rgb[3], int tetrahedral,
         float out[3])
{
   if (tetrahedral)
      d3d12_video_lut_3d_tetrahedral(n, cube, rgb, out);
   else
      d3d12_video_lut_3d_trilinear(n, cube, rgb, out);
}

static void
expect_3d(unsigned line, uint32_t n, const float *cube, const float rgb[3],
          int tetrahedral, double r, double g, double b, double tol)
{
   float out[3];

   apply_3d(n, cube, rgb, tetrahedral, out);
   expect_rgb(line, out, r, g, b, tol);
}

static void
case_3d(void)
{
   static const float samples[7][3] = {{0.0f, 0.0f, 0.0f},
                                       {1.0f, 1.0f, 1.0f},
                                       {0.5f, 0.5f, 0.5f},
                                       {0.3f, 0.6f, 0.9f},
                                       {0.9f, 0.2f, 0.4f},
                                       {0.123f, 0.456f, 0.789f},
                                       {0.75f, 0.75f, 0.25f}};
   float *cube17 = make_cube(17u, CUBE_F3);
   float *cube33 = make_cube(33u, CUBE_F3);
   float *identity65 = make_cube(65u, CUBE_IDENTITY);
   float *linear17 = make_cube(17u, CUBE_LINEAR);
   uint32_t i;

   if (cube17 == NULL || cube33 == NULL || identity65 == NULL ||
       linear17 == NULL) {
      free(cube17);
      free(cube33);
      free(identity65);
      free(linear17);
      return;
   }

   /* 17×17×17 的 f = (r², g·b, (r+g+b)/3)：两种插值在小数部分上的差别只落在 G。 */
   expect_3d(__LINE__, 17u, cube17, samples[0], 0, 0.0, 0.0, 0.0, 1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[0], 1, 0.0, 0.0, 0.0, 1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[1], 0, 1.0, 1.0, 1.0, 1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[1], 1, 1.0, 1.0, 1.0, 1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[2], 0, 0.25, 0.25, 0.5, 1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[2], 1, 0.25, 0.25, 0.5, 1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[3], 0, 0.090625, 0.54, 0.6, 1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[3], 1, 0.090625, 0.540625, 0.6,
             1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[4], 0, 0.810938, 0.08, 0.5, 1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[4], 1, 0.810938, 0.080469, 0.5,
             1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[5], 0, 0.01525, 0.359784, 0.456,
             1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[5], 1, 0.01525, 0.360219, 0.456,
             1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[6], 0, 0.5625, 0.1875, 0.583333,
             1e-6);
   expect_3d(__LINE__, 17u, cube17, samples[6], 1, 0.5625, 0.1875, 0.583333,
             1e-6);

   /* 33×33×33 的同一函数：3 位小数上的差别更小，容差 2e-6。 */
   expect_3d(__LINE__, 33u, cube33, samples[5], 0, 0.015188, 0.359784, 0.456,
             2e-6);
   expect_3d(__LINE__, 33u, cube33, samples[5], 1, 0.015187, 0.359883, 0.456,
             2e-6);

   /* 线性函数 (0.2r+0.3g+0.5b, r, 1-b) 上两种插值都精确，七个样本点各核一遍。 */
   for (i = 0; i < 7u; ++i) {
      double er = 0.2 * (double)samples[i][0] + 0.3 * (double)samples[i][1] +
                  0.5 * (double)samples[i][2];
      double eg = (double)samples[i][0];
      double eb = 1.0 - (double)samples[i][2];

      expect_3d(__LINE__, 17u, linear17, samples[i], 0, er, eg, eb, 1e-6);
      expect_3d(__LINE__, 17u, linear17, samples[i], 1, er, eg, eb, 1e-6);
   }

   /* 恒等表在 65 的维度上两种插值都精确。 */
   {
      const float rgb[3] = {0.3f, 0.6f, 0.9f};

      expect_3d(__LINE__, 65u, identity65, rgb, 0, 0.3, 0.6, 0.9, 1e-6);
      expect_3d(__LINE__, 65u, identity65, rgb, 1, 0.3, 0.6, 0.9, 1e-6);
   }

   /* 越界的输入坐标先钳到 [0, 1]：取两端的顶点。 */
   {
      const float under[3] = {-0.5f, -0.5f, -0.5f};
      const float over[3] = {1.5f, 1.5f, 1.5f};

      expect_3d(__LINE__, 65u, identity65, under, 0, 0.0, 0.0, 0.0, 1e-6);
      expect_3d(__LINE__, 65u, identity65, over, 1, 1.0, 1.0, 1.0, 1e-6);
   }

   /* 维度 0 与空表的防御：三通道都是 0。 */
   {
      float out[3] = {-1.0f, -1.0f, -1.0f};
      const float rgb[3] = {0.3f, 0.6f, 0.9f};

      d3d12_video_lut_3d_trilinear(0u, identity65, rgb, out);
      EXPECT_RGB(out, 0.0, 0.0, 0.0, 1e-6);
      d3d12_video_lut_3d_tetrahedral(17u, NULL, rgb, out);
      EXPECT_RGB(out, 0.0, 0.0, 0.0, 1e-6);
   }

   free(cube17);
   free(cube33);
   free(identity65);
   free(linear17);
}

/* ---- 混合（输出一侧的线性光） ---------------------------------------------- */

static void
case_blend(void)
{
   const float k = 0.5f;

   /* 两路半透明叠加：先画的一路在三个通道上都是 0.2、后画的一路是 0.8（都是
    * 输出一侧传递特性上的值），后画一路的平面 alpha 0.5。BT709 一档按 BT.1886
    * （2.4 次幂）解到线性再加权：(0.5·0.2^2.4 + 0.5·0.8^2.4)^(1/2.4) = 0.6082…，
    * 8 位读数是 155；在全范围 RGB（伽马上）直接加权得 0.5、读数 128。 */
   {
      const float src[3] = {0.8f, 0.8f, 0.8f};
      float dst[3] = {0.2f, 0.2f, 0.2f};
      const double want =
         pow(0.5 * pow(0.2, 2.4) + 0.5 * pow(0.8, 2.4), 1.0 / 2.4);

      d3d12_video_lut_blend_linear(src, dst, k, D3D12_VIDEO_LUT_TRC_BT709);
      EXPECT_RGB(dst, want, want, want, 1e-6);
      EXPECT_NEAR((double)dst[0] * 255.0, 155.0, 0.5);
      EXPECT_NEAR((double)dst[0] - 0.5, 0.1082, 0.001);
   }

   /* 同一组值按 gamma 2.2：(0.5·0.2^2.2 + 0.5·0.8^2.2)^(1/2.2) = 0.6119… */
   {
      const float src[3] = {0.8f, 0.5f, 0.1f};
      float dst[3] = {0.2f, 0.2f, 0.2f};
      const float want[3] = {
         (float)pow(0.5 * pow(0.8, 2.2) + 0.5 * pow(0.2, 2.2), 1.0 / 2.2),
         (float)pow(0.5 * pow(0.5, 2.2) + 0.5 * pow(0.2, 2.2), 1.0 / 2.2),
         (float)pow(0.5 * pow(0.1, 2.2) + 0.5 * pow(0.2, 2.2), 1.0 / 2.2),
      };

      d3d12_video_lut_blend_linear(src, dst, k, D3D12_VIDEO_LUT_TRC_GAMMA22);
      EXPECT_RGB(dst, want[0], want[1], want[2], 1e-6);
   }

   /* 线性输出一侧的值：混合就是加权本身，0.5·0.2 + 0.5·0.8 = 0.5。 */
   {
      const float src[3] = {0.8f, 0.8f, 0.8f};
      float dst[3] = {0.2f, 0.2f, 0.2f};

      d3d12_video_lut_blend_linear(src, dst, k, D3D12_VIDEO_LUT_TRC_LINEAR);
      EXPECT_RGB(dst, 0.5, 0.5, 0.5, 1e-7);
   }

   /* 单路（k 为 1）直接覆盖，不经换算：8 位读数 51 与 204 逐个不变。 */
   {
      const float src[3] = {204.0f / 255.0f, 51.0f / 255.0f, 0.0f};
      float dst[3] = {51.0f / 255.0f, 204.0f / 255.0f, 1.0f};

      d3d12_video_lut_blend_linear(src, dst, 1.0f, D3D12_VIDEO_LUT_TRC_BT709);
      CHECK(memcmp(src, dst, sizeof dst) == 0);
   }

   /* 完全透明（k 为 0）时目的不变。 */
   {
      const float src[3] = {0.9f, 0.9f, 0.9f};
      float dst[3] = {0.25f, 0.5f, 0.75f};
      const float was[3] = {0.25f, 0.5f, 0.75f};

      d3d12_video_lut_blend_linear(src, dst, 0.0f, D3D12_VIDEO_LUT_TRC_BT709);
      CHECK(memcmp(was, dst, sizeof dst) == 0);
   }

   /* PQ 两条曲线互逆：0.4 与 0.6 各走一遍往返，读数回到原值（单精度下差
    * 1.1e-6 以内）。 */
   {
      EXPECT_NEAR((double)d3d12_video_lut_trc_from_linear(
                     d3d12_video_lut_trc_to_linear(0.4f,
                                                   D3D12_VIDEO_LUT_TRC_SMPTE2084),
                     D3D12_VIDEO_LUT_TRC_SMPTE2084),
                  0.4, 1e-5);
      EXPECT_NEAR((double)d3d12_video_lut_trc_from_linear(
                     d3d12_video_lut_trc_to_linear(0.6f,
                                                   D3D12_VIDEO_LUT_TRC_SMPTE2084),
                     D3D12_VIDEO_LUT_TRC_SMPTE2084),
                  0.6, 1e-5);
   }

   /* PQ 一侧的两路叠加：结果落在线性光的两侧值之间，且与在读数上加权不同。 */
   {
      const float src[3] = {0.6f, 0.6f, 0.6f};
      float dst[3] = {0.4f, 0.4f, 0.4f};

      d3d12_video_lut_blend_linear(src, dst, k, D3D12_VIDEO_LUT_TRC_SMPTE2084);
      CHECK(dst[0] > 0.4f && dst[0] < 0.6f);
      CHECK(dst[0] > 0.5f);
   }
}

/* ---- 暂存尺寸 -------------------------------------------------------------- */

static void
case_staging(void)
{
   uint32_t row = 0u, slice = 0u;
   uint64_t total = 0u;

   /* 驱动取 total 的输入：三维表的四种维度。65 的维度、8 字节一项：行 768、
    * 层 49,920、共 3,244,800 字节。 */
   CHECK(d3d12_video_lut_staging(65u, 8u, &row, &slice, &total));
   CHECK(row == 768u);
   CHECK(slice == 49920u);
   CHECK(total == 3244800u);

   /* 33 的维度、4 字节一项：行 256、层 8,448、共 278,784 字节。 */
   CHECK(d3d12_video_lut_staging(33u, 4u, &row, &slice, &total));
   CHECK(row == 256u);
   CHECK(slice == 8448u);
   CHECK(total == 278784u);

   /* 17 与 45 的维度各核一遍（4 字节与 8 字节）。 */
   CHECK(d3d12_video_lut_staging(17u, 4u, &row, &slice, &total));
   CHECK(row == 256u);
   CHECK(slice == 4352u);
   CHECK(total == 73984u);
   CHECK(d3d12_video_lut_staging(45u, 8u, &row, &slice, &total));
   CHECK(row == 512u);
   CHECK(slice == 23040u);
   CHECK(total == 1036800u);

   /* 驱动对一维表与间隔曲线（宽度 1024）只取行距：2 字节一项 2048，8 字节一项
    * 8192。 */
   CHECK(d3d12_video_lut_staging(1024u, 2u, &row, NULL, NULL));
   CHECK(row == 2048u);
   CHECK(d3d12_video_lut_staging(1024u, 8u, &row, NULL, NULL));
   CHECK(row == 8192u);

   /* 以下是范围边界上的算式检查，驱动不会以这组输入取 total：n 与 bpp 都取上限
    * （1024、8）时行 8192、层 8,388,608 = 2^23，总字节数 2^33 超出 32 位无符号
    * 整数的范围，32 位进程里同样不截断。 */
   CHECK(d3d12_video_lut_staging(1024u, 8u, &row, &slice, &total));
   CHECK(row == 8192u);
   CHECK(slice == 8388608u);
   CHECK(total == 8589934592ull);

   /* 超出前提（n 大于 1024 或 bpp 大于 8）时回 0，三个出参都是 0。 */
   row = slice = 1u;
   total = 1u;
   CHECK(!d3d12_video_lut_staging(1025u, 8u, &row, &slice, &total));
   CHECK(row == 0u && slice == 0u && total == 0u);
   row = slice = 1u;
   total = 1u;
   CHECK(!d3d12_video_lut_staging(65u, 9u, &row, &slice, &total));
   CHECK(row == 0u && slice == 0u && total == 0u);
   row = slice = 1u;
   total = 1u;
   CHECK(!d3d12_video_lut_staging(UINT32_MAX, UINT32_MAX, &row, &slice,
                                  &total));
   CHECK(row == 0u && slice == 0u && total == 0u);

   /* 顶点数或每项的字节数为 0 时三个出参都是 0，仍回 1。 */
   CHECK(d3d12_video_lut_staging(0u, 8u, &row, &slice, &total));
   CHECK(row == 0u && slice == 0u && total == 0u);
   CHECK(d3d12_video_lut_staging(33u, 0u, &row, &slice, &total));
   CHECK(row == 0u && slice == 0u && total == 0u);
}

int
main(void)
{
   case_formats();
   case_config();
   case_params();
   case_csc();
   case_map();
   case_1d_uniform();
   case_1d_spacing();
   case_3d();
   case_blend();
   case_staging();

   printf("d3d12_video_lut_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
