/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频处理器的纯逻辑头用例（模块文档 rk3588gpu-win/docs/video/d3d12-video/）：只
 * include d3d12_video_vp_rules.h，不建设备、不建列表。逐项核对输入路数、输出
 * 描述与每路描述三组判定的次序与原因短词、核对尺寸取源与目标尺寸范围四项上限
 * 的最大值，内部计算着色器用的格式码、工作组数与打包拆包的参照，以及层参数块
 * 各成员的偏移与总大小（两个 32 位补字合成一个 64 位的 lut_params）。
 *
 * 单值取 DDI 枚举的原值（d3d12umddi.h 的 DDI 枚举原值）：立体 0～3、alpha
 * 填充 0～3、去隔行 0 与 0x80000000、滤镜位 0～7。限制：这些取值的开发板实测未取得，按 DDI 枚举原值同样输入
 * 一遍：立体 SEPARATE（3）、去隔行的 CUSTOM（0x80000000）、滤镜的
 * STEREO_ADJUSTMENT（第 7 位，本驱动不报）、alpha 填充 0xFFFFFFFF、格式
 * DXGI_FORMAT_UNKNOWN（0）与颜色空间 DXGI_COLOR_SPACE_RESERVED（4）。
 * 文档：VID-D12V
 */

#include "d3d12_video_vp_rules.h"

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

/* 一路描述的缺省值：逐行、无滤镜、亮度键关、参考帧 0、自动处理关。 */
static struct d3d12_video_vp_stream_view
stream_default(void)
{
   struct d3d12_video_vp_stream_view s;

   memset(&s, 0, sizeof s);
   s.format = 103; /* NV12 */
   s.color_space = 8; /* YCBCR_STUDIO_G22_LEFT_P709 */
   s.max_width = 1920;
   s.max_height = 1080;
   s.stereo = D3D12_VIDEO_VP_STEREO_MONO;
   return s;
}

/* 输入路数：1～上限（上限取能力回答的 8）；0 与上限加一都拒。 */
static void
case_stream_count(void)
{
   const char *why = NULL;

   CHECK(d3d12_video_vp_check_stream_count(8u, 8u, &why) == 1);
   CHECK(why == NULL);
   CHECK(d3d12_video_vp_check_stream_count(1u, 8u, &why) == 1);
   CHECK(d3d12_video_vp_check_stream_count(0u, 8u, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_STREAM_COUNT) == 0);
   CHECK(d3d12_video_vp_check_stream_count(9u, 8u, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_STREAM_COUNT) == 0);
   /* 能力回答的上限小于 8 时按能力回答。 */
   CHECK(d3d12_video_vp_check_stream_count(5u, 4u, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_STREAM_COUNT) == 0);
}

/* 输出描述：立体、alpha 填充四种、SOURCE_STREAM 的流号。 */
static void
case_output(void)
{
   struct d3d12_video_vp_output_view o;
   const char *why = NULL;
   unsigned fill;

   memset(&o, 0, sizeof o);
   CHECK(d3d12_video_vp_check_output(&o, 1u, &why) == 1);
   CHECK(why == NULL);

   o.stereo = 1u;
   CHECK(d3d12_video_vp_check_output(&o, 1u, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_STEREO) == 0);
   o.stereo = 0u;

   for (fill = 0; fill < D3D12_VIDEO_VP_ALPHA_FILL_MAX; ++fill) {
      o.alpha_fill = fill;
      o.alpha_stream = 0u;
      CHECK(d3d12_video_vp_check_output(&o, 4u, &why) == 1);
      CHECK(why == NULL);
   }
   o.alpha_fill = D3D12_VIDEO_VP_ALPHA_FILL_MAX;
   CHECK(d3d12_video_vp_check_output(&o, 4u, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_ALPHA_FILL) == 0);
   o.alpha_fill = 0xFFFFFFFFu;
   CHECK(d3d12_video_vp_check_output(&o, 4u, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_ALPHA_FILL) == 0);

   o.alpha_fill = D3D12_VIDEO_VP_ALPHA_FILL_SOURCE_STREAM;
   o.alpha_stream = 3u;
   CHECK(d3d12_video_vp_check_output(&o, 4u, &why) == 1);
   CHECK(why == NULL);
   o.alpha_stream = 4u;
   CHECK(d3d12_video_vp_check_output(&o, 4u, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_ALPHA_STREAM) == 0);
   /* 不是 SOURCE_STREAM 时流号不看。 */
   o.alpha_fill = 0u;
   o.alpha_stream = 9u;
   CHECK(d3d12_video_vp_check_output(&o, 4u, &why) == 1);
   CHECK(why == NULL);
}

/* 每路描述：六项判定的次序与原因短词。没有不合时回 1。 */
static void
case_stream(void)
{
   struct d3d12_video_vp_stream_view s;
   const char *why = NULL;

   s = stream_default();
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 1);
   CHECK(why == NULL);

   /* 立体：MONO 收，HORIZONTAL、VERTICAL、SEPARATE 都拒。 */
   s.stereo = D3D12_VIDEO_VP_STEREO_MONO;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 1);
   s.stereo = 3u;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_STEREO) == 0);
   s.stereo = D3D12_VIDEO_VP_STEREO_MONO;

   /* 去隔行：NONE 与 BOB 收，CUSTOM 与 BOB|CUSTOM 拒。 */
   s.deinterlace = 0u;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 1);
   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_BOB;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 1);
   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_CUSTOM;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_DEINTERLACE) == 0);
   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_CUSTOM | 1u;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   s.deinterlace = 0u;

   /* 滤镜：四项报，其余四位（降噪、边缘增强、变形缩放、立体调整）拒。 */
   s.filter_flags = D3D12_VIDEO_VP_FILTER_SUPPORTED_FLAGS;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 1);
   s.filter_flags = D3D12_VIDEO_VP_FILTER_BRIGHTNESS;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 1);
   s.filter_flags = 1u << 4; /* NOISE_REDUCTION */
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_FILTER) == 0);
   s.filter_flags = 1u << 7; /* STEREO_ADJUSTMENT */
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   s.filter_flags = 0u;

   /* 亮度键、参考帧个数、自动处理。 */
   s.luma_key = 1;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_LUMA_KEY) == 0);
   s.luma_key = 0;
   s.past_frames = 1u;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_REFERENCE_FRAMES) == 0);
   s.past_frames = 0u;
   s.future_frames = 1u;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_REFERENCE_FRAMES) == 0);
   s.future_frames = 0u;
   s.auto_processing = 1;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_AUTO_PROCESSING) == 0);

   /* 次序：第一处不合即停，后面的项不再看。 */
   s = stream_default();
   s.stereo = 1u;
   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_CUSTOM;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_STEREO) == 0);
   s = stream_default();
   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_CUSTOM;
   s.filter_flags = 1u << 4;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_DEINTERLACE) == 0);
   s = stream_default();
   s.filter_flags = 1u << 4;
   s.luma_key = 1;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_FILTER) == 0);
   s = stream_default();
   s.luma_key = 1;
   s.past_frames = 2u;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_LUMA_KEY) == 0);
   s = stream_default();
   s.past_frames = 2u;
   s.auto_processing = 1;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_REFERENCE_FRAMES) == 0);
}

/* 未定/未指定一类的取值：格式 DXGI_FORMAT_UNKNOWN（0）与颜色空间
 * DXGI_COLOR_SPACE_RESERVED（4）。每路字段判定不看这两项（格式对与颜色空间由
 * 共用判定核），其余项的次序与原因短词不变。 */
static void
case_undefined(void)
{
   struct d3d12_video_vp_stream_view s;
   const char *why = NULL;

   s = stream_default();
   s.format = 0u;      /* DXGI_FORMAT_UNKNOWN */
   s.color_space = 4u; /* DXGI_COLOR_SPACE_RESERVED */
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 1);
   CHECK(why == NULL);

   /* 两项取保留值时，第一处不合仍按字段给出原因。 */
   s.stereo = 1u;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_STEREO) == 0);
   s.stereo = D3D12_VIDEO_VP_STEREO_MONO;

   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_CUSTOM;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_DEINTERLACE) == 0);
   s.deinterlace = 0u;

   s.filter_flags = 1u << 4; /* NOISE_REDUCTION */
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_FILTER) == 0);
   s.filter_flags = 0u;

   s.luma_key = 1;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_LUMA_KEY) == 0);
}

/* 核对尺寸：源与目标尺寸范围四项上限取最大值。 */
static void
case_size(void)
{
   uint32_t w = 0, h = 0;

   d3d12_video_vp_stream_size(1920u, 1080u, 1280u, 720u, &w, &h);
   CHECK(w == 1920u && h == 1080u);
   d3d12_video_vp_stream_size(64u, 64u, 128u, 128u, &w, &h);
   CHECK(w == 128u && h == 128u);
   d3d12_video_vp_stream_size(64u, 128u, 128u, 64u, &w, &h);
   CHECK(w == 128u && h == 128u);
   d3d12_video_vp_stream_size(0u, 0u, 0u, 0u, &w, &h);
   CHECK(w == 0u && h == 0u);
}

/* 格式码：输入九种、输出六种合起来是九种格式，各一个码；DXGI 值与码的对照在
 * d3d12_video_vp_fmt_of_dxgi 一处。表外的格式回无码。 */
static void
case_formats(void)
{
   static const struct {
      uint32_t dxgi;
      enum d3d12_video_vp_fmt fmt;
   } table[] = {
      { 103u, D3D12_VIDEO_VP_FMT_NV12 },
      { 104u, D3D12_VIDEO_VP_FMT_P010 },
      { 107u, D3D12_VIDEO_VP_FMT_YUY2 },
      { 100u, D3D12_VIDEO_VP_FMT_AYUV },
      { 28u, D3D12_VIDEO_VP_FMT_R8G8B8A8 },
      { 87u, D3D12_VIDEO_VP_FMT_B8G8R8A8 },
      { 88u, D3D12_VIDEO_VP_FMT_B8G8R8X8 },
      { 24u, D3D12_VIDEO_VP_FMT_R10G10B10A2 },
      { 10u, D3D12_VIDEO_VP_FMT_R16G16B16A16_FLOAT },
   };
   size_t i;
   size_t j;

   CHECK(sizeof(table) / sizeof(table[0]) == 9u);
   for (i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
      CHECK(d3d12_video_vp_fmt_of_dxgi(table[i].dxgi) == table[i].fmt);
      CHECK(table[i].fmt != D3D12_VIDEO_VP_FMT_NONE);
      /* 各码互不相同。 */
      for (j = 0; j < i; ++j)
         CHECK(table[j].fmt != table[i].fmt);
   }
   /* 表外格式回无码：DXGI_FORMAT_UNKNOWN、R32G32B32A32_FLOAT 与两个越界值。 */
   CHECK(d3d12_video_vp_fmt_of_dxgi(0u) == D3D12_VIDEO_VP_FMT_NONE);
   CHECK(d3d12_video_vp_fmt_of_dxgi(2u) == D3D12_VIDEO_VP_FMT_NONE);
   CHECK(d3d12_video_vp_fmt_of_dxgi(115u) == D3D12_VIDEO_VP_FMT_NONE);
   CHECK(d3d12_video_vp_fmt_of_dxgi(0xFFFFFFFFu) == D3D12_VIDEO_VP_FMT_NONE);
}

/* 工作组数：组 8×8，一个调用一个输出像素；色度一趟按目标原点与目标矩形算
 * 半宽半高的样本数，边界为奇数时向外取整。期望值按样本尺寸与取整规则推得，色度
 * 的样本数与组数另按"目标原点的一半向下取整到右、下边界的一半向上取整"算过。 */
static void
case_groups(void)
{
   uint32_t gx = 0, gy = 0;

   d3d12_video_vp_groups(64u, 64u, &gx, &gy);
   CHECK(gx == 8u && gy == 8u);
   d3d12_video_vp_chroma_groups(64u, 64u, 0u, 0u, &gx, &gy);
   CHECK(gx == 4u && gy == 4u);

   d3d12_video_vp_groups(1920u, 1080u, &gx, &gy);
   CHECK(gx == 240u && gy == 135u);
   d3d12_video_vp_chroma_groups(1920u, 1080u, 0u, 0u, &gx, &gy);
   CHECK(gx == 120u && gy == 68u);

   d3d12_video_vp_groups(1280u, 720u, &gx, &gy);
   CHECK(gx == 160u && gy == 90u);
   d3d12_video_vp_chroma_groups(1280u, 720u, 0u, 0u, &gx, &gy);
   CHECK(gx == 80u && gy == 45u);

   d3d12_video_vp_groups(65u, 33u, &gx, &gy);
   CHECK(gx == 9u && gy == 5u);
   d3d12_video_vp_chroma_groups(65u, 33u, 0u, 0u, &gx, &gy);
   CHECK(gx == 5u && gy == 3u);

   /* 目标原点为奇数、宽高为偶数：16×16 的原点 (0,0) 色度 8×8、组数 (1,1)；
    * 原点 (1,1) 时色度矩形 1 到 17 向外取整为 0 到 9，色度 9×9、组数 (2,2)。 */
   d3d12_video_vp_chroma_groups(16u, 16u, 0u, 0u, &gx, &gy);
   CHECK(gx == 1u && gy == 1u);
   d3d12_video_vp_chroma_groups(16u, 16u, 1u, 1u, &gx, &gy);
   CHECK(gx == 2u && gy == 2u);

   /* 65×33 的奇数边界：原点 (0,0) 与 (1,1) 的色度样本数都是 33×17（右边界
    * 66 与 67 的半值都是 33），组数都是 (5,3)。 */
   d3d12_video_vp_chroma_groups(65u, 33u, 1u, 1u, &gx, &gy);
   CHECK(gx == 5u && gy == 3u);

   /* 宽或高为 0 时两组都为 0。 */
   d3d12_video_vp_groups(0u, 0u, &gx, &gy);
   CHECK(gx == 0u && gy == 0u);
   d3d12_video_vp_chroma_groups(0u, 0u, 0u, 0u, &gx, &gy);
   CHECK(gx == 0u && gy == 0u);
}

/* 打包与拆包的参照：与 GLSL 的算式相同，期望值按 GLSL 算式推得。 */
static void
case_pack(void)
{
   uint32_t split[4];

   /* R10G10B10A2：(1,0,0,1) 与 (0,1,0,0.5)。 */
   CHECK(d3d12_video_vp_pack_r10g10b10a2(1.0f, 0.0f, 0.0f, 1.0f) == 0xC00003FFu);
   CHECK(d3d12_video_vp_pack_r10g10b10a2(0.0f, 1.0f, 0.0f, 0.5f) == 0x800FFC00u);
   d3d12_video_vp_split_r10g10b10a2(0xC00003FFu, split);
   CHECK(split[0] == 1023u && split[1] == 0u && split[2] == 0u &&
         split[3] == 3u);
   d3d12_video_vp_split_r10g10b10a2(0x800FFC00u, split);
   CHECK(split[0] == 0u && split[1] == 1023u && split[2] == 0u &&
         split[3] == 2u);

   /* 半精度 1.0、0.5、0.25。 */
   CHECK(d3d12_video_vp_half_bits(1.0f) == 0x3C00u);
   CHECK(d3d12_video_vp_half_bits(0.5f) == 0x3800u);
   CHECK(d3d12_video_vp_half_bits(0.25f) == 0x3400u);

   /* 8 位的定点：两个半途值。 */
   CHECK(d3d12_video_vp_pack_unorm(1.0f, 8u) == 255u);
   CHECK(d3d12_video_vp_pack_unorm(0.5f, 8u) == 128u);
   CHECK(d3d12_video_vp_pack_unorm(0.0f, 8u) == 0u);

   /* P010 的 10 位样值 940 与 64：左移 6 位，拆包按右移 6 位。 */
   CHECK(d3d12_video_vp_p010_bits(940u) == 0xEB00u);
   CHECK(d3d12_video_vp_p010_bits(64u) == 0x1000u);
   CHECK(d3d12_video_vp_p010_value(0xEB00u) == 940u);
   CHECK(d3d12_video_vp_p010_value(0x1000u) == 64u);

   /* AYUV 内存字节序 V、U、Y、A（对应 R8G8B8A8_UNORM 视图的 R=V、G=U、B=Y、
    * A=A）：拆出 (Y, U, V, A)。黑色有限范围像素 (128,128,16,255) 与四字节互不
    * 相等的非对称像素 (182,83,121,200) 各测一例。 */
   {
      static const uint8_t black_bytes[4] = { 128u, 128u, 16u, 255u };
      static const uint8_t asym_bytes[4] = { 182u, 83u, 121u, 200u };
      float yuva[4];
      uint32_t word;

      word = d3d12_video_vp_ayuv_word(black_bytes);
      CHECK(word == 0xFF108080u);
      d3d12_video_vp_unpack_ayuv(word, yuva);
      CHECK(d3d12_video_vp_pack_unorm(yuva[0], 8u) == 16u);
      CHECK(d3d12_video_vp_pack_unorm(yuva[1], 8u) == 128u);
      CHECK(d3d12_video_vp_pack_unorm(yuva[2], 8u) == 128u);
      CHECK(d3d12_video_vp_pack_unorm(yuva[3], 8u) == 255u);

      word = d3d12_video_vp_ayuv_word(asym_bytes);
      CHECK(word == 0xC87953B6u);
      d3d12_video_vp_unpack_ayuv(word, yuva);
      CHECK(d3d12_video_vp_pack_unorm(yuva[0], 8u) == 121u);
      CHECK(d3d12_video_vp_pack_unorm(yuva[1], 8u) == 83u);
      CHECK(d3d12_video_vp_pack_unorm(yuva[2], 8u) == 182u);
      CHECK(d3d12_video_vp_pack_unorm(yuva[3], 8u) == 200u);
   }
}

/* 每帧核对：一路 NV12 → B8G8R8A8 的缺省视图通过；逐项改一个取值，核对按次序
 * 给出原因短词与所在的流（输出一侧是 D3D12_VIDEO_VP_STREAM_OUTPUT）。 */
static void
case_frame_check(void)
{
   struct d3d12_video_vp_frame_view view;
   struct d3d12_video_vp_frame_stream_view stream;
   const char *why = NULL;
   uint32_t at = 0;
   uint32_t plane;
   uint32_t mip;
   uint32_t layer;

   memset(&view, 0, sizeof view);
   memset(&stream, 0, sizeof stream);
   stream.desc_format = 103u; /* NV12 */
   stream.resource_present = 1;
   stream.resource_format = 103u;
   stream.mip_levels = 1u;
   stream.array_size = 1u;
   stream.subresource = 0u;
   stream.field_type = 0u;
   view.stream_count = 1u;
   view.n = 1u;
   view.stream = &stream;
   view.output_desc_format = 87u; /* B8G8R8A8 */
   view.output_resource_present = 1;
   view.output_resource_format = 87u;
   view.output_mip_levels = 1u;
   view.output_array_size = 1u;
   view.output_subresource = 0u;

   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 1);
   CHECK(why == NULL);

   /* 子资源拆平面、mip 与层：1 mip 1 层时 0 是平面 0，1 是平面 1。 */
   CHECK(d3d12_video_vp_subresource_split(0u, 1u, 1u, &plane, &mip, &layer) ==
         1);
   CHECK(plane == 0u && mip == 0u && layer == 0u);
   CHECK(d3d12_video_vp_subresource_split(1u, 1u, 1u, &plane, &mip, &layer) ==
         1);
   CHECK(plane == 1u && mip == 0u && layer == 0u);
   CHECK(d3d12_video_vp_subresource_split(1u, 2u, 1u, &plane, &mip, &layer) ==
         1);
   CHECK(plane == 0u && mip == 1u && layer == 0u);
   CHECK(d3d12_video_vp_subresource_split(1u, 1u, 0u, &plane, &mip, &layer) ==
         0);

   /* 输入一侧的五项。 */
   stream.resource_present = 0;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_INPUT_RESOURCE) == 0 && at == 0u);
   stream.resource_present = 1;

   stream.resource_format = 87u;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_INPUT_FORMAT) == 0 && at == 0u);
   stream.resource_format = 103u;

   stream.subresource = 1u;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_INPUT_PLANE) == 0 && at == 0u);
   stream.subresource = 0u;

   stream.orientation = 2u;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_ORIENTATION) == 0 && at == 0u);
   stream.desc_enable_orientation = 1u;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 1);
   stream.orientation = 0u;
   stream.desc_enable_orientation = 0u;

   stream.alpha_enable = 1u;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_ALPHA_BLENDING) == 0 && at == 0u);
   stream.desc_enable_alpha_blending = 1u;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 1);
   stream.alpha_enable = 0u;
   stream.desc_enable_alpha_blending = 0u;

   stream.field_type = 3u;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_FIELD_TYPE) == 0 && at == 0u);
   stream.field_type = 0u;
   stream.past_frames = 1u;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_REFERENCE_FRAMES) == 0 && at == 0u);
   stream.past_frames = 0u;
   stream.stereo_stream_present = 1;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_STEREO) == 0 && at == 0u);
   stream.stereo_stream_present = 0;

   /* 输出一侧：资源缺失、格式、平面、立体、目标矩形。 */
   view.output_resource_present = 0;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_OUTPUT_RESOURCE) == 0 &&
         at == D3D12_VIDEO_VP_STREAM_OUTPUT);
   view.output_resource_present = 1;
   view.output_resource_format = 103u;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_OUTPUT_FORMAT) == 0 &&
         at == D3D12_VIDEO_VP_STREAM_OUTPUT);
   view.output_resource_format = 87u;
   view.output_subresource = 1u;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_OUTPUT_PLANE) == 0 &&
         at == D3D12_VIDEO_VP_STREAM_OUTPUT);
   view.output_subresource = 0u;
   view.output_stereo_stream_present = 1;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_STEREO) == 0 &&
         at == D3D12_VIDEO_VP_STREAM_OUTPUT);
   view.output_stereo_stream_present = 0;
   view.target_rect_empty = 1;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_TARGET_RECT) == 0 &&
         at == D3D12_VIDEO_VP_STREAM_OUTPUT);
   view.target_rect_empty = 0;
   view.target_rect_reversed = 1;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_TARGET_RECT) == 0 &&
         at == D3D12_VIDEO_VP_STREAM_OUTPUT);
   view.target_rect_reversed = 0;

   /* 路数不同与两路的次序：第 1 路不合时 at 是 1。 */
   view.n = 2u;
   CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_STREAM_COUNT) == 0 && at == 2u);
   view.stream_count = 2u;
   {
      struct d3d12_video_vp_frame_stream_view two[2];

      two[0] = stream;
      two[1] = stream;
      two[1].field_type = 3u;
      view.stream = two;
      CHECK(d3d12_video_vp_check_frame(&view, &at, &why) == 0);
      CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_FIELD_TYPE) == 0 && at == 1u);
   }
}

/* 层参数块的偏移与大小：原来的两个 32 位补字合成一个 64 位的 lut_params（偏移
 * 40），其后各成员的偏移不变，总大小仍 352 字节。GLSL 侧的结构逐字段相同，码流
 * 里的成员偏移另由 d3d12_internal_shader_test 对照。 */
static void
case_layer_params(void)
{
   CHECK(offsetof(struct d3d12_video_vp_layer_params, format) == 0u);
   CHECK(offsetof(struct d3d12_video_vp_layer_params, mode) == 4u);
   CHECK(offsetof(struct d3d12_video_vp_layer_params, in_transfer) == 32u);
   CHECK(offsetof(struct d3d12_video_vp_layer_params, out_transfer) == 36u);
   CHECK(offsetof(struct d3d12_video_vp_layer_params, lut_params) == 40u);
   CHECK(offsetof(struct d3d12_video_vp_layer_params, affine_u) == 48u);
   CHECK(offsetof(struct d3d12_video_vp_layer_params, decode) == 96u);
   CHECK(offsetof(struct d3d12_video_vp_layer_params, encode) == 192u);
   CHECK(offsetof(struct d3d12_video_vp_layer_params, plane0_addr) == 240u);
   CHECK(offsetof(struct d3d12_video_vp_layer_params, inter_addr) == 336u);
   CHECK(offsetof(struct d3d12_video_vp_layer_params, pad8) == 348u);
   CHECK(sizeof(struct d3d12_video_vp_layer_params) == 352u);
}

/* 自定义去隔行与参考帧放行规则：允许掩码只放开到 BOB | CUSTOM、带 CUSTOM 时
 * 允许任意参考帧数且保留原 d3d12_video_vp_check_stream 对 CUSTOM 的拒绝行为，
 * 帧核对里仅在 desc_deinterlace 含 CUSTOM 时放行参考帧数。 */
static void
case_stream_deint_and_custom_refs(void)
{
   struct d3d12_video_vp_stream_view s;
   struct d3d12_video_vp_frame_stream_view fs;
   struct d3d12_video_vp_frame_view fv;
   const char *why = NULL;
   uint32_t at = 0u;
   const uint32_t allow_custom =
      D3D12_VIDEO_VP_DEINTERLACE_BOB | D3D12_VIDEO_VP_DEINTERLACE_CUSTOM;

   /* 允许 BOB | CUSTOM 时收 NONE、BOB、CUSTOM 与 BOB | CUSTOM。 */
   s = stream_default();
   s.deinterlace = 0u;
   CHECK(d3d12_video_vp_check_stream_deint(&s, allow_custom, &why) == 1 &&
         why == NULL);
   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_BOB;
   CHECK(d3d12_video_vp_check_stream_deint(&s, allow_custom, &why) == 1 &&
         why == NULL);
   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_CUSTOM;
   CHECK(d3d12_video_vp_check_stream_deint(&s, allow_custom, &why) == 1 &&
         why == NULL);
   s.deinterlace = allow_custom;
   CHECK(d3d12_video_vp_check_stream_deint(&s, allow_custom, &why) == 1 &&
         why == NULL);

   /* 允许 BOB 时拒 CUSTOM 与 BOB | CUSTOM，短词为 deinterlace。 */
   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_CUSTOM;
   CHECK(d3d12_video_vp_check_stream_deint(
            &s, D3D12_VIDEO_VP_DEINTERLACE_BOB, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_DEINTERLACE) == 0);
   s.deinterlace = allow_custom;
   CHECK(d3d12_video_vp_check_stream_deint(
            &s, D3D12_VIDEO_VP_DEINTERLACE_BOB, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_DEINTERLACE) == 0);

   /* 参考帧：CUSTOM 过去 2 将来 1（及 BOB | CUSTOM）收，BOB 过去 1 与 NONE 将来
    * 1 都拒，短词为 reference-frames。 */
   s = stream_default();
   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_CUSTOM;
   s.past_frames = 2u;
   s.future_frames = 1u;
   CHECK(d3d12_video_vp_check_stream_deint(&s, allow_custom, &why) == 1 &&
         why == NULL);
   s.deinterlace = allow_custom;
   s.past_frames = 1u;
   s.future_frames = 1u;
   CHECK(d3d12_video_vp_check_stream_deint(&s, allow_custom, &why) == 1 &&
         why == NULL);
   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_BOB;
   s.past_frames = 1u;
   s.future_frames = 0u;
   CHECK(d3d12_video_vp_check_stream_deint(&s, allow_custom, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_REFERENCE_FRAMES) == 0);
   s.deinterlace = 0u;
   s.past_frames = 0u;
   s.future_frames = 1u;
   CHECK(d3d12_video_vp_check_stream_deint(&s, allow_custom, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_REFERENCE_FRAMES) == 0);

   /* 其它去隔行位（如 0x2、CUSTOM|0x2 或调用方误传含 0x2 的掩码）都拒。 */
   s = stream_default();
   s.deinterlace = 0x2u;
   CHECK(d3d12_video_vp_check_stream_deint(&s, allow_custom, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_DEINTERLACE) == 0);
   CHECK(d3d12_video_vp_check_stream_deint(&s, allow_custom | 0x2u, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_DEINTERLACE) == 0);
   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_CUSTOM | 0x2u;
   CHECK(d3d12_video_vp_check_stream_deint(&s, allow_custom, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_DEINTERLACE) == 0);

   /* 原函数 d3d12_video_vp_check_stream 保持不变：仍拒 CUSTOM。 */
   s = stream_default();
   s.deinterlace = D3D12_VIDEO_VP_DEINTERLACE_CUSTOM;
   CHECK(d3d12_video_vp_check_stream(&s, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_DEINTERLACE) == 0);

   /* 帧核对：默认（desc_deinterlace 为 0 或 BOB）拒非零参考帧；带 CUSTOM 时
    * 放行过去/将来参考帧。 */
   memset(&fv, 0, sizeof fv);
   memset(&fs, 0, sizeof fs);
   fs.desc_format = 103u;
   fs.resource_present = 1;
   fs.resource_format = 103u;
   fs.mip_levels = 1u;
   fs.array_size = 1u;
   fs.subresource = 0u;
   fs.field_type = 0u;
   fv.stream_count = 1u;
   fv.n = 1u;
   fv.stream = &fs;
   fv.output_desc_format = 87u;
   fv.output_resource_present = 1;
   fv.output_resource_format = 87u;
   fv.output_mip_levels = 1u;
   fv.output_array_size = 1u;
   fv.output_subresource = 0u;

   fs.past_frames = 1u;
   fs.future_frames = 1u;
   fs.desc_deinterlace = D3D12_VIDEO_VP_DEINTERLACE_BOB;
   CHECK(d3d12_video_vp_check_frame(&fv, &at, &why) == 0);
   CHECK(strcmp(why, D3D12_VIDEO_VP_WHY_REFERENCE_FRAMES) == 0 && at == 0u);

   fs.desc_deinterlace = D3D12_VIDEO_VP_DEINTERLACE_CUSTOM;
   CHECK(d3d12_video_vp_check_frame(&fv, &at, &why) == 1 && why == NULL);

   fs.desc_deinterlace = allow_custom;
   fs.past_frames = 2u;
   fs.future_frames = 0u;
   CHECK(d3d12_video_vp_check_frame(&fv, &at, &why) == 1 && why == NULL);
}

int
main(void)
{
   case_stream_count();
   case_output();
   case_stream();
   case_size();
   case_undefined();
   case_formats();
   case_groups();
   case_pack();
   case_frame_check();
   case_layer_params();
   case_stream_deint_and_custom_refs();

   printf("d3d12_video_vp_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
