/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 光栅化描述翻 Vulkan 光栅化状态的单测（meson test，套件 d3d12，名称
 * D12-PSO-RAST；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测函数是 d3d12_rasterizer_vk.h 的纯函数，不建设备、不写日志。用例与模块文档
 * docs/d3d12/gfx-pipelines/rasterizer/ 的 testing.md 对应：
 *   1. 缺省描述逐字段核对，摘要的原值与输入相同。
 *   2. 线框填充模式；填充模式表外取值拒绝。
 *   3. 剔除模式 NONE/FRONT/BACK 与表外取值。
 *   4. 正面朝向的 0、1、2 三个取值。
 *   5. 深度偏移三项各自非零时的开启规则，深度格式（含无类型母格式、R32_FLOAT
 *      与 R16_UNORM）经 d3d12_format_dsv 换算出的单位原样记下。
 *   6. 深度裁剪的开与关；深度钳制恒开。
 *   7. 线光栅化四种方式、宽线的线宽、表外取值的拒绝；平滑线退回缺省线并记说明。
 *      挂不挂线光栅化结构由图形管线状态定（d3d12_pipeline_gfx_test.c）。
 *   8. 强制采样数 0/1/4/8/16 与表外取值。
 *   9. 保守光栅化 OFF 与 ON 的拒绝，表外取值。
 *  10. 剪刀开关的 BOOL 惯例。
 *
 * 输入说明：限制：开发板上三种状态对象都是桩，光栅化描述的实收取值未取得。
 * 缺省描述按 D3D12 的缺省值与 DDI 的 0102 字段写进用例，属设想值：
 * FillMode=SOLID(3)、CullMode=BACK(3)、FrontCounterClockwise=0、
 * 三个深度偏移项为 0、DepthClipEnable=1、ScissorEnable=0、
 * LineRasterizationMode=ALIASED(0)、ForcedSampleCount=0、
 * ConservativeRasterizationMode=OFF(0)。其中 ScissorEnable 只在 DDI 0102（及旧
 * DDI）里有，公开 API 的 D3D12_RASTERIZER_DESC、DESC1 与 DESC2 都没有，取 0 是
 * 设想值；LineRasterizationMode 只在 DDI 0102 与
 * D3D12_RASTERIZER_DESC2 里有，公开 API 的旧结构用它提升前的两位。表外取值按
 * DDI 的枚举输入 0 与上限加一。
 * 文档：D12-PSO-RAST
 */

#include "d3d12_rasterizer_vk.h"

#include "d3d12_format.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 缺省描述，逐项写 D3D12 的缺省值与 DDI 的 0102 字段。LibraryReference 的两项
 * 为零。ScissorEnable 只在 DDI 0102（及旧 DDI）里有，公开 API 的三个光栅化结构
 * 都没有，取 0 是设想值。 */
static D3D12DDI_RASTERIZER_DESC_0102
default_desc(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc;

   memset(&desc, 0, sizeof(desc));
   desc.FillMode = 3;
   desc.CullMode = 3;
   desc.FrontCounterClockwise = 0;
   desc.DepthBias = 0.0f;
   desc.DepthBiasClamp = 0.0f;
   desc.SlopeScaledDepthBias = 0.0f;
   desc.DepthClipEnable = 1;
   desc.ScissorEnable = 0;
   desc.LineRasterizationMode = 0;
   desc.ForcedSampleCount = 0;
   desc.ConservativeRasterizationMode = 0;
   return desc;
}

/* 能力缺省取 PanVK 在内部设备上启用的一组，缺能力的用例单独改。 */
static struct d3d12_gfx_caps caps = {
   .fill_mode_non_solid = true,
   .depth_clamp = true,
   .depth_clip_enable = true,
   .rectangular_lines = true,
   .bresenham_lines = true,
   .wide_lines = true,
};

/* 深度偏移的单位：与图形管线状态同一条换算（d3d12_format_dsv）。 */
static float
bias_unit(DXGI_FORMAT dsv_format)
{
   struct d3d12_format_dsv_info dsv;

   d3d12_format_dsv(dsv_format, &dsv);
   return dsv.depth_bias_unit;
}

/* 接受一次翻译：返回 NULL，原因串为空，unsupported 为假。 */
static struct d3d12_vk_raster_state
accept(const D3D12DDI_RASTERIZER_DESC_0102 *desc, DXGI_FORMAT dsv_format)
{
   struct d3d12_vk_raster_state out;

   memset(&out, 0xa5, sizeof(out));
   CHECK(d3d12_rasterizer_vk_translate(desc, bias_unit(dsv_format), &caps, &out) ==
         NULL);
   CHECK(out.reason[0] == '\0');
   CHECK(out.unsupported == false);
   return out;
}

/* 拒绝一次翻译：返回原因串的指针，内容与期望逐字相同，unsupported 为假。 */
static void
reject(const D3D12DDI_RASTERIZER_DESC_0102 *desc, DXGI_FORMAT dsv_format,
       const char *expected)
{
   struct d3d12_vk_raster_state out;
   const char *reason;

   memset(&out, 0xa5, sizeof(out));
   reason = d3d12_rasterizer_vk_translate(desc, bias_unit(dsv_format), &caps, &out);
   CHECK(reason != NULL);
   CHECK(reason == out.reason);
   CHECK(strcmp(reason, expected) == 0);
   CHECK(out.unsupported == false);
}

/* 拒绝一次翻译：原因串逐字相同，unsupported 为真（本驱动缺少能力）。 */
static void
reject_unsupported(const D3D12DDI_RASTERIZER_DESC_0102 *desc,
                   DXGI_FORMAT dsv_format, const char *expected)
{
   struct d3d12_vk_raster_state out;
   const char *reason;

   memset(&out, 0xa5, sizeof(out));
   reason = d3d12_rasterizer_vk_translate(desc, bias_unit(dsv_format), &caps, &out);
   CHECK(reason != NULL);
   CHECK(reason == out.reason);
   CHECK(strcmp(reason, expected) == 0);
   CHECK(out.unsupported == true);
}

static void
case_default(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   struct d3d12_vk_raster_state out = accept(&desc, DXGI_FORMAT_UNKNOWN);

   /* 运行时建内部图形管线时 DSVFormat=0（没有深度），这里按同一取值核对。 */
   CHECK(out.polygon_mode == D3D12_VK_POLYGON_MODE_FILL);
   CHECK(out.cull_mode == D3D12_VK_CULL_MODE_BACK_BIT);
   CHECK(out.front_face == D3D12_VK_FRONT_FACE_CLOCKWISE);
   CHECK(out.depth_clamp_enable == true);
   CHECK(out.depth_clip_enable == true);
   CHECK(out.rasterizer_discard_enable == false);
   CHECK(out.rasterization_stream == 0);
   CHECK(out.depth_bias_enable == false);
   CHECK(out.depth_bias_constant_factor == 0.0f);
   CHECK(out.depth_bias_clamp == 0.0f);
   CHECK(out.depth_bias_slope_factor == 0.0f);
   CHECK(out.depth_bias_unit == 0.0f);
   CHECK(out.line_width == 1.0f);
   CHECK(out.line_rasterization_mode ==
         D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT);
   CHECK(out.line_rasterization_state == false);
   CHECK(out.conservative_rasterization_mode ==
         D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_NONE);
   CHECK(out.forced_sample_count == 0);
   CHECK(out.scissor_enable == false);

   CHECK(out.summary.fill_mode == 3);
   CHECK(out.summary.cull_mode == 3);
   CHECK(out.summary.front_counter_clockwise == false);
   CHECK(out.summary.depth_bias == 0.0f);
   CHECK(out.summary.depth_bias_clamp == 0.0f);
   CHECK(out.summary.slope_scaled_depth_bias == 0.0f);
   CHECK(out.summary.line_rasterization_mode == 0);
   CHECK(out.summary.forced_sample_count == 0);

   /* 空指针：描述为空写原因，输出为空返回一句固定原因。 */
   reject(NULL, DXGI_FORMAT_UNKNOWN, "rasterizer: the description is NULL");
   CHECK(strcmp(d3d12_rasterizer_vk_translate(&desc, 0.0f, &caps, NULL),
                "rasterizer: the output structure is NULL") == 0);

   /* 有深度附件时缺省描述仍不偏移，表示与单位已经算出。 */
   out = accept(&desc, DXGI_FORMAT_D32_FLOAT);
   CHECK(out.depth_bias_enable == false);
   CHECK(out.depth_bias_unit == 0.0f);
}

static void
case_wireframe(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   struct d3d12_vk_raster_state out;

   desc.FillMode = 2;
   out = accept(&desc, DXGI_FORMAT_D32_FLOAT);
   CHECK(out.polygon_mode == D3D12_VK_POLYGON_MODE_LINE);
   CHECK(out.summary.fill_mode == 2);

   /* 表外的取值按 vkd3d-proton 取实心，note 写出原值，不拒绝。 */
   {
      static const unsigned outside[] = { 1, 0, 4 };
      unsigned i;

      for (i = 0; i < sizeof(outside) / sizeof(outside[0]); i++) {
         char expected[D3D12_RASTERIZER_VK_REASON_MAX];

         desc.FillMode = (D3D12DDI_FILL_MODE)outside[i];
         out = accept(&desc, DXGI_FORMAT_D32_FLOAT);
         snprintf(expected, sizeof(expected),
                  "rasterizer: FillMode=%u is not WIREFRAME (2) or SOLID (3), "
                  "SOLID is used",
                  outside[i]);
         CHECK(out.polygon_mode == D3D12_VK_POLYGON_MODE_FILL);
         CHECK(strcmp(out.note, expected) == 0);
         CHECK(out.summary.fill_mode == outside[i]);
      }
   }
}

static void
case_cull(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   struct d3d12_vk_raster_state out;

   desc.CullMode = 1;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.cull_mode == D3D12_VK_CULL_MODE_NONE);

   desc.CullMode = 2;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.cull_mode == D3D12_VK_CULL_MODE_FRONT_BIT);

   desc.CullMode = 3;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.cull_mode == D3D12_VK_CULL_MODE_BACK_BIT);

   /* 表外的取值按 vkd3d-proton 不剔除，note 写出原值，不拒绝。 */
   desc.CullMode = 0;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.cull_mode == D3D12_VK_CULL_MODE_NONE);
   CHECK(strcmp(out.note, "rasterizer: CullMode=0 is not NONE (1), FRONT (2) "
                          "or BACK (3), NONE is used") == 0);

   desc.CullMode = (D3D12DDI_CULL_MODE)4;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.cull_mode == D3D12_VK_CULL_MODE_NONE);
   CHECK(strcmp(out.note, "rasterizer: CullMode=4 is not NONE (1), FRONT (2) "
                          "or BACK (3), NONE is used") == 0);
}

static void
case_front_face(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   struct d3d12_vk_raster_state out;

   desc.FrontCounterClockwise = 0;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.front_face == D3D12_VK_FRONT_FACE_CLOCKWISE);
   CHECK(out.summary.front_counter_clockwise == false);

   desc.FrontCounterClockwise = 1;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.front_face == D3D12_VK_FRONT_FACE_COUNTER_CLOCKWISE);
   CHECK(out.summary.front_counter_clockwise == true);

   /* BOOL 惯例：非 0 即真。 */
   desc.FrontCounterClockwise = 2;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.front_face == D3D12_VK_FRONT_FACE_COUNTER_CLOCKWISE);
   CHECK(out.summary.front_counter_clockwise == true);
}

/* 深度偏移三项各自非零时的开启规则：常数与斜率开启偏移，限幅单独不开启。 */
static void
case_depth_bias_enable(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   struct d3d12_vk_raster_state out;

   desc.DepthBias = 1.0f;
   out = accept(&desc, DXGI_FORMAT_D16_UNORM);
   CHECK(out.depth_bias_enable == true);
   CHECK(out.depth_bias_constant_factor == 1.0f);
   CHECK(out.depth_bias_slope_factor == 0.0f);
   CHECK(out.depth_bias_clamp == 0.0f);

   desc = default_desc();
   desc.SlopeScaledDepthBias = -2.5f;
   out = accept(&desc, DXGI_FORMAT_D24_UNORM_S8_UINT);
   CHECK(out.depth_bias_enable == true);
   CHECK(out.depth_bias_slope_factor == -2.5f);

   desc = default_desc();
   desc.DepthBiasClamp = 3.25f;
   out = accept(&desc, DXGI_FORMAT_D32_FLOAT);
   CHECK(out.depth_bias_enable == false);
   CHECK(out.depth_bias_clamp == 3.25f);

   desc = default_desc();
   desc.DepthBias = -1.0f;
   desc.SlopeScaledDepthBias = 2.0f;
   desc.DepthBiasClamp = -0.5f;
   out = accept(&desc, DXGI_FORMAT_D32_FLOAT);
   CHECK(out.depth_bias_enable == true);
   CHECK(out.depth_bias_constant_factor == -1.0f);
   CHECK(out.depth_bias_slope_factor == 2.0f);
   CHECK(out.depth_bias_clamp == -0.5f);
}

/* 四档深度格式与一个带模板的浮点格式：偏移三项原样交出，单位按格式。 */
static void
case_depth_bias_formats(void)
{
   static const struct {
      DXGI_FORMAT format;
      float unit;
   } table[] = {
      { DXGI_FORMAT_UNKNOWN, 0.0f },
      { DXGI_FORMAT_D16_UNORM, 1.0f / 65535.0f },
      { DXGI_FORMAT_D24_UNORM_S8_UINT, 1.0f / 16777215.0f },
      { DXGI_FORMAT_D32_FLOAT, 0.0f },
      { DXGI_FORMAT_D32_FLOAT_S8X24_UINT, 0.0f },
      /* 无类型母格式与 R32_FLOAT、R16_UNORM：校验按四个格式族放行，换算与
       * vkd3d-proton 的 vkd3d_depth_stencil_formats 相同，单位随族。 */
      { DXGI_FORMAT_R16_TYPELESS, 1.0f / 65535.0f },
      { DXGI_FORMAT_R16_UNORM, 1.0f / 65535.0f },
      { DXGI_FORMAT_R24G8_TYPELESS, 1.0f / 16777215.0f },
      { DXGI_FORMAT_R32_TYPELESS, 0.0f },
      { DXGI_FORMAT_R32_FLOAT, 0.0f },
      { DXGI_FORMAT_R32G8X24_TYPELESS, 0.0f },
   };
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   unsigned i;

   desc.DepthBias = 2.0f;
   desc.DepthBiasClamp = 1.5f;
   desc.SlopeScaledDepthBias = 3.75f;
   for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
      struct d3d12_vk_raster_state out = accept(&desc, table[i].format);

      CHECK(out.depth_bias_enable == true);
      CHECK(out.depth_bias_constant_factor == 2.0f);
      CHECK(out.depth_bias_clamp == 1.5f);
      CHECK(out.depth_bias_slope_factor == 3.75f);
      CHECK(out.depth_bias_unit == table[i].unit);
   }

   /* 不能作深度目标的格式：单位为 0，光栅化本身不拒绝（深度格式的取舍在图形
    * 管线状态的深度格式一段）。 */
   {
      struct d3d12_vk_raster_state out =
         accept(&desc, DXGI_FORMAT_R8G8B8A8_UNORM);

      CHECK(out.depth_bias_unit == 0.0f);
   }
}

/* 开发板实测（D3D9On12 把 D3DRS_DEPTHBIAS=-1000 乘 2^24 转 INT32，饱和成 INT_MIN）：
 * pfnCreateRasterizerState 收到 DepthBias=-2.14748365e+09、DepthBiasClamp=0、
 * SlopeScaledDepthBias=0、DepthClipEnable=1，深度格式 D24_UNORM_S8_UINT（DXGI 45）。
 * D3D 的 DepthBias 是 INT，INT_MIN 合法。按 D3D11 功能规范 15.10 的公式
 * Bias = (float)DepthBias * r，r = 2^-24 时恰为 -128，float32 里精确、有限；之后按
 * 17.10 钳制到视口深度范围。翻译要原样交出这个值（不溢出成无穷、不丢开关），
 * 钳制恒开：偏移之后的深度由钳制落回 MinDepth。 */
static void
case_depth_bias_int_min(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   struct d3d12_vk_raster_state out;
   const float int_min = -2147483648.0f;

   desc.DepthBias = int_min;
   desc.DepthBiasClamp = 0.0f;
   desc.SlopeScaledDepthBias = 0.0f;
   desc.DepthClipEnable = 1;
   out = accept(&desc, DXGI_FORMAT_D24_UNORM_S8_UINT);
   CHECK(out.depth_bias_enable == true);
   CHECK(out.depth_bias_constant_factor == int_min);
   CHECK(out.depth_bias_clamp == 0.0f);
   CHECK(out.depth_bias_slope_factor == 0.0f);
   CHECK(out.depth_clamp_enable == true);
   CHECK(out.depth_clip_enable == true);
   /* 规范的 r（2^-24）下偏移恰为 -128：常数项在 float32 里不溢出 */
   CHECK(out.depth_bias_constant_factor * (1.0f / 16777216.0f) == -128.0f);
}

static void
case_depth_clip(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   struct d3d12_vk_raster_state out;

   /* 钳制恒开（D3D 的深度总是钳制到视口的深度范围），裁剪取 DepthClipEnable，
    * 与 vkd3d-proton 的 rs_depth_clip_info_from_d3d12 相同。 */
   desc.DepthClipEnable = 1;
   out = accept(&desc, DXGI_FORMAT_D32_FLOAT);
   CHECK(out.depth_clip_enable == true);
   CHECK(out.depth_clamp_enable == true);

   desc.DepthClipEnable = 0;
   out = accept(&desc, DXGI_FORMAT_D32_FLOAT);
   CHECK(out.depth_clip_enable == false);
   CHECK(out.depth_clamp_enable == true);

   /* BOOL 惯例：非 0 即真。 */
   desc.DepthClipEnable = 2;
   out = accept(&desc, DXGI_FORMAT_D32_FLOAT);
   CHECK(out.depth_clip_enable == true);
   CHECK(out.depth_clamp_enable == true);
}

static void
case_line_modes(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   struct d3d12_vk_raster_state out;

   desc.LineRasterizationMode = 0;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.line_rasterization_mode ==
         D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT);
   CHECK(out.line_width == 1.0f);
   CHECK(out.line_rasterization_state == false);
   CHECK(out.summary.line_rasterization_mode == 0);

   desc.LineRasterizationMode = 2;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.line_rasterization_mode ==
         D3D12_VK_LINE_RASTERIZATION_MODE_RECTANGULAR);
   CHECK(out.line_width == 1.4f);
   CHECK(out.line_rasterization_state == false);
   CHECK(out.summary.line_rasterization_mode == 2);

   desc.LineRasterizationMode = 3;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.line_rasterization_mode ==
         D3D12_VK_LINE_RASTERIZATION_MODE_RECTANGULAR);
   CHECK(out.line_width == 1.0f);
   CHECK(out.line_rasterization_state == false);
   CHECK(out.summary.line_rasterization_mode == 3);

   /* 平滑线：驱动报 smoothLines=false，按 vkd3d-proton 退回缺省线并记说明，
    * 不拒绝。挂不挂线光栅化结构由图形管线状态按拓扑定，本函数恒为假。 */
   desc.LineRasterizationMode = 1;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.line_rasterization_mode ==
         D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT);
   CHECK(out.line_width == 1.0f);
   CHECK(out.line_rasterization_state == false);
   CHECK(strstr(out.note, "ALPHA_ANTIALIASED") != NULL &&
         strstr(out.note, "the default line rasterization is used") != NULL);
   CHECK(out.summary.line_rasterization_mode == 1);

   /* 表外的取值按 vkd3d-proton 留在缺省线与 1 像素，note 写出原值，不拒绝。 */
   desc.LineRasterizationMode = (D3D12DDI_LINE_RASTERIZATION_MODE)4;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.line_rasterization_mode ==
         D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT);
   CHECK(out.line_width == 1.0f);
   CHECK(strcmp(out.note, "rasterizer: LineRasterizationMode=4 is not ALIASED "
                          "(0), ALPHA_ANTIALIASED (1), QUADRILATERAL_WIDE (2) or "
                          "QUADRILATERAL_NARROW (3), the default line "
                          "rasterization is used") == 0);
   CHECK(out.summary.line_rasterization_mode == 4);
}

static void
case_forced_sample_count(void)
{
   static const unsigned accepted[] = { 0, 1, 4, 8, 16 };
   static const unsigned ignored[] = { 2, 3, 5, 32 };
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   struct d3d12_vk_raster_state out;
   unsigned i;

   for (i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
      desc.ForcedSampleCount = accepted[i];
      out = accept(&desc, DXGI_FORMAT_D32_FLOAT);
      CHECK(out.forced_sample_count == accepted[i]);
      CHECK(out.summary.forced_sample_count == accepted[i]);
   }

   /* 其余取值按 vkd3d-proton 忽略：按 0 交出，note 写出原值，不拒绝；摘要里
    * 仍是原值。 */
   for (i = 0; i < sizeof(ignored) / sizeof(ignored[0]); i++) {
      char expected[D3D12_RASTERIZER_VK_REASON_MAX];

      desc.ForcedSampleCount = ignored[i];
      out = accept(&desc, DXGI_FORMAT_D32_FLOAT);
      snprintf(expected, sizeof(expected),
               "rasterizer: ForcedSampleCount=%u is not 0, 1, 4, 8 or 16, it "
               "is ignored",
               ignored[i]);
      CHECK(out.forced_sample_count == 0);
      CHECK(strcmp(out.note, expected) == 0);
      CHECK(out.summary.forced_sample_count == ignored[i]);
   }
}

static void
case_conservative(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   struct d3d12_vk_raster_state out;

   /* 三个镜像取值的数值与 Vulkan 相同；NONE 是唯一的例外（哨兵）。 */
   CHECK(D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED == 0);
   CHECK(D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE == 1);
   CHECK(D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_UNDERESTIMATE == 2);
   CHECK(D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_NONE == -1);

   desc.ConservativeRasterizationMode = 0;
   out = accept(&desc, DXGI_FORMAT_D32_FLOAT);
   CHECK(out.conservative_rasterization_mode ==
         D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_NONE);

   desc.ConservativeRasterizationMode = 1;
   reject_unsupported(&desc, DXGI_FORMAT_D32_FLOAT,
                      "rasterizer: ConservativeRasterizationMode=1 (ON) needs "
                      "conservative rasterization; this driver does not report "
                      "VK_EXT_conservative_rasterization");

   desc.ConservativeRasterizationMode =
      (D3D12DDI_CONSERVATIVE_RASTERIZATION_MODE)2;
   reject(&desc, DXGI_FORMAT_D32_FLOAT,
          "rasterizer: ConservativeRasterizationMode=2 is not OFF (0) or "
          "ON (1)");
}

static void
case_scissor(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   struct d3d12_vk_raster_state out;

   desc.ScissorEnable = 0;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.scissor_enable == false);

   desc.ScissorEnable = 1;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.scissor_enable == true);

   /* BOOL 惯例：非 0 即真。 */
   desc.ScissorEnable = 2;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.scissor_enable == true);
}

/* 内部设备的能力：缺 fillModeNonSolid 时线框拒绝并置 unsupported；缺
 * depthClipEnable 时不挂裁剪结构、裁剪改由钳制的开关表达；缺 depthClamp 时不钳制；
 * 缺 rectangularLines 时四边形线退回缺省线；缺 wideLines 时宽线退回 1 像素。后四种
 * 都记 note、不拒绝。 */
static void
case_caps(void)
{
   D3D12DDI_RASTERIZER_DESC_0102 desc = default_desc();
   struct d3d12_vk_raster_state out;

   caps.fill_mode_non_solid = false;
   desc.FillMode = 2;
   reject_unsupported(&desc, DXGI_FORMAT_UNKNOWN,
                      "rasterizer: FillMode=2 (WIREFRAME) needs the "
                      "fillModeNonSolid feature; the internal device does not "
                      "enable it (PanVK reports it only on v10 with the "
                      "geometry shader switch RK_VK_GS on)");
   desc.FillMode = 3;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.polygon_mode == D3D12_VK_POLYGON_MODE_FILL);
   caps.fill_mode_non_solid = true;

   caps.depth_clip_enable = false;
   desc = default_desc();
   desc.DepthClipEnable = 1;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.depth_clip_state == false && out.depth_clamp_enable == false);
   CHECK(strstr(out.note, "does not enable depthClipEnable") != NULL);
   desc.DepthClipEnable = 0;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.depth_clip_state == false && out.depth_clamp_enable == true);
   caps.depth_clip_enable = true;

   caps.depth_clamp = false;
   desc = default_desc();
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.depth_clamp_enable == false && out.depth_clip_state == true);
   CHECK(strstr(out.note, "does not enable depthClamp") != NULL);
   caps.depth_clamp = true;

   caps.rectangular_lines = false;
   desc = default_desc();
   desc.LineRasterizationMode = 3;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.line_rasterization_mode ==
         D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT);
   CHECK(strstr(out.note, "needs rectangularLines") != NULL);
   caps.rectangular_lines = true;

   caps.wide_lines = false;
   desc = default_desc();
   desc.LineRasterizationMode = 2;
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.line_width == 1.0f);
   CHECK(out.line_rasterization_mode ==
         D3D12_VK_LINE_RASTERIZATION_MODE_RECTANGULAR);
   CHECK(strstr(out.note, "needs wideLines") != NULL);
   caps.wide_lines = true;

   /* 能力全有时不记 note，裁剪结构照挂。 */
   desc = default_desc();
   out = accept(&desc, DXGI_FORMAT_UNKNOWN);
   CHECK(out.note[0] == '\0' && out.depth_clip_state == true);

   /* 能力为空：写原因拒绝。 */
   CHECK(d3d12_rasterizer_vk_translate(&desc, 0.0f, NULL, &out) != NULL);
   CHECK(strcmp(out.reason, "rasterizer: the graphics capabilities are NULL") ==
         0);
}

int
main(void)
{
   case_default();
   case_wireframe();
   case_cull();
   case_front_face();
   case_depth_bias_enable();
   case_depth_bias_formats();
   case_depth_bias_int_min();
   case_depth_clip();
   case_line_modes();
   case_forced_sample_count();
   case_conservative();
   case_scissor();
   case_caps();

   printf("d3d12_rasterizer_vk_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
