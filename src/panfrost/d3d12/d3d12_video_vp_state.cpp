/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频处理的颜色与几何换算（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 把一个处理器描述与一帧的 D3D12 参数换成 VideoProcessorState.h 的 State（输出
 * 一份、每路一份），再调该头的函数填两份参数块：
 *   - 每层一份 struct d3d12_video_vp_layer_params：格式码、场号、平面地址与行距、
 *     中间缓冲像素中心到源平面归一化坐标的仿射、裁剪框、颜色管线的三段矩阵与
 *     两侧传输特性、色度取样偏移、平面 alpha 与像素 alpha；
 *   - 输出一份 struct d3d12_video_vp_output_params：格式码、目标矩形在输出面里的
 *     原点与尺寸、中间缓冲、两个输出平面、背景色与 alpha、编码半矩阵。
 * 走查找表复合级的一路（lut 入参的 enabled 非 0）在颜色空间上取三处替换：解码半
 * 按 ColorSpace3DLUTOutput 构造（复合级的输出空间）；这个空间的类型核对用复合级
 * 之后的格式（Format3DLUT，该空间是 YCbCr 时取 AYUV）；色度的取样位置取
 * UpsampledChromaInput。层参数块的 lut_params 由录制入口在分配参数块之后填。
 * 两份结构由 d3d12_video_vp_rules.h 定义，成员偏移由那里的静态断言锁住；本文件
 * 只填值，不复制任何一处算式。颜色空间、矩形、朝向、色度位置、bob、alpha 与滤镜
 * 的每个数都取 VideoProcessorState.h 的同名函数。
 *
 * 仿射：中间缓冲像素中心 (x + 0.5, y + 0.5) 先按目标矩形（这一路的
 * geom.dst，输出坐标）化成 [0, 1] 的 sx、sy，再按朝向、缩放与镜像映到
 * NormalizeSourceRect 给出的 [u0, u1] × [v0, v1]。朝向的四个角与
 * D3D11 一侧的四边形摆法相同（顺时针 90 度、180 度、270 度各把 s 轴换一次），
 * 镜像已由 PlanLayer 换过源矩形的两端。
 *
 * 两处例外：原色矩阵在 D3D11 一侧取 gallium 的 vl_csc_get_primaries_matrix，本
 * 模块不链接 gallium，因此把那张表照 vl_csc.c 逐值抄在这里（同一组系数，没有另
 * 一套算式）；中间缓冲与输出参数里的三个地址、行距由录制入口在分配缓冲之后补，
 * 本文件把它们清成 0。
 *
 * 日志：颜色空间的类型与格式不符时按该格式缺省画（不拒绝），每个处理器写一行；
 * 平面 alpha 越界时裁到 [0, 1]，每种越界每个处理器写一行；输出没有 alpha 通道
 * 而要写的 alpha 小于 1 时写一行说明（AlphaFillNotApplied）；描述没有开 BOB 而
 * 本帧是隔行时按逐行画，每个处理器写一行；描述开了的滤镜本帧取值越界时裁到范围，
 * 每个处理器每个滤镜下标写一行。其余拒绝由录制入口按 plan 的 status 与
 * bad_stream 写。
 *
 * 文档：VID-D12V
 */

#include "d3d12_video_vp.h"

#include "d3d12_log.h"

#include "VideoProcessorState.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

using namespace d3d10umd_vidvp;

/* ---- 小工具 ----------------------------------------------------------------- */

/* 3×4 的矩阵按行主序写进参数块（第四列是偏移）。 */
static void
vp_matrix_rows(float rows[12], const ColorMatrix &m)
{
   for (int i = 0; i < 3; ++i)
      memcpy(&rows[i * 4], m.m[i], 4 * sizeof(float));
}

/* 原色矩阵：与 vl_csc_get_primaries_matrix 的表逐值相同。D3D11 一侧经 gallium
 * 的 vl 库取这张表，D3D12 前端不链接 gallium；系数是同一份（SMPTE170M 与
 * BT.709 的差别不到 1%，BuildColorPipeline 已把 SMPTE170M 按 BT.709 取，
 * 实际只有 BT.709 与 BT.2020 之间的两种组合）。 */
static ColorMatrix
vp_primaries_matrix(uint32_t in_primaries, uint32_t out_primaries)
{
   static const float smpte_to_2020[3][4] = {
      { 0.595254f, 0.349314f, 0.055432f, 0.0f },
      { 0.081244f, 0.891503f, 0.027253f, 0.0f },
      { 0.015512f, 0.081912f, 0.902576f, 0.0f },
   };
   static const float smpte_to_709[3][4] = {
      { 0.939543f, 0.050181f, 0.010276f, 0.0f },
      { 0.017772f, 0.965793f, 0.016435f, 0.0f },
      { -0.001622f, -0.004370f, 1.005991f, 0.0f },
   };
   static const float p2020_to_smpte[3][4] = {
      { 1.776133f, -0.687820f, -0.088313f, 0.0f },
      { -0.161375f, 1.187315f, -0.025940f, 0.0f },
      { -0.015881f, -0.095931f, 1.111812f, 0.0f },
   };
   static const float p2020_to_709[3][4] = {
      { 1.660491f, -0.587641f, -0.072850f, 0.0f },
      { -0.124550f, 1.132900f, -0.008349f, 0.0f },
      { -0.018151f, -0.100579f, 1.118729f, 0.0f },
   };
   static const float p709_to_smpte[3][4] = {
      { 1.065379f, -0.055401f, -0.009978f, 0.0f },
      { -0.019633f, 1.036363f, -0.016731f, 0.0f },
      { 0.001632f, 0.004412f, 0.993956f, 0.0f },
   };
   static const float p709_to_2020[3][4] = {
      { 0.627404f, 0.329283f, 0.043313f, 0.0f },
      { 0.069097f, 0.919540f, 0.011362f, 0.0f },
      { 0.016391f, 0.088013f, 0.895595f, 0.0f },
   };
   const float (*table)[4] = NULL;

   if (in_primaries == out_primaries)
      return IdentityColorMatrix();

   switch (in_primaries) {
   case kVlPrimariesSmpte170m:
      table = out_primaries == kVlPrimariesBt2020 ? smpte_to_2020
                                                  : smpte_to_709;
      break;
   case kVlPrimariesBt2020:
      table = out_primaries == kVlPrimariesSmpte170m ? p2020_to_smpte
                                                     : p2020_to_709;
      break;
   default:
      table = out_primaries == kVlPrimariesSmpte170m ? p709_to_smpte
                                                     : p709_to_2020;
      break;
   }
   ColorMatrix m;
   for (int i = 0; i < 3; ++i)
      memcpy(m.m[i], table[i], sizeof m.m[i]);
   return m;
}

/* 绘制目标一侧的颜色空间与分量位宽：RGB 输出就是输出本身；NV12 输出是与输出
 * 同原色、同传输特性的全范围 RGB（中间缓冲，RGBA16F）。与 D3D11 一侧
 * VideoCoreVp.cpp 的 VpTargetSpace 同一口径。 */
static void
vp_target_space(const VlColorSpace &out_cs, uint32_t out_dxgi, VlColorSpace *target,
                uint32_t *target_bpc)
{
   if (FormatIsYuv(out_dxgi)) {
      *target = RgbTargetOf(out_cs);
      *target_bpc = FormatBitsPerChannel(DxgiR16G16B16A16Float);
   } else {
      *target = out_cs;
      *target_bpc = FormatBitsPerChannel(out_dxgi);
   }
}

/* 有内容的行数：录制入口给 0 时按纹理的行数（RGB 纹理没有对齐出来的行）。 */
static float
vp_plane_rows(const struct d3d12_video_vp_plane *p)
{
   return p->rows > 0.0f ? p->rows : (float)p->height;
}

/* ---- 日志 ------------------------------------------------------------------- */

/* 颜色空间的类型与格式不符（按该格式缺省画）：每个处理器写一行，此后只计数。
 * key 带处理器地址，同一处理器换哪一路都只写一行。 */
static void
vp_log_color_space_fallback(const struct d3d12_video_processor *proc,
                            uint32_t stream, uint32_t color_space, uint32_t dxgi)
{
   char key[96];

   snprintf(key, sizeof key, "vp-color-space-fallback %p", (const void *)proc);
   d3d12_log_once("pfnProcessFrame", key,
                  "video: ProcessFrame not-applied field=color-space "
                  "value=0x%08x stream=%u (the color space type does not match "
                  "format %u; drawn with the format default)",
                  color_space, stream, dxgi);
}

/* 平面 alpha 越界：裁到 [0, 1]，每种越界每个处理器写一行。 */
static void
vp_log_alpha_clamp(const struct d3d12_video_processor *proc, uint32_t stream,
                   float alpha, float clamped, const char *reason)
{
   char key[96];

   snprintf(key, sizeof key, "vp-alpha-%s %p", reason, (const void *)proc);
   d3d12_log_once("pfnProcessFrame", key,
                  "video: ProcessFrame clamp field=stream-alpha value=%f "
                  "stream=%u (the plane alpha is outside [0, 1]; clamped to %f)",
                  alpha, stream, clamped);
}

/* alpha 填充没有生效：输出没有 alpha 通道（NV12、P010）而要写的 alpha 小于 1。
 * 每个处理器的每种模式写一行，此后只计数。 */
static void
vp_log_alpha_fill_not_applied(const struct d3d12_video_processor *proc,
                              const AlphaPlan &plan)
{
   char key[96];

   snprintf(key, sizeof key, "vp-alpha-fill-not-applied %u %p", plan.mode,
            (const void *)proc);
   d3d12_log_once("pfnProcessFrame", key,
                  "video: ProcessFrame not-applied field=AlphaFillMode value=%u "
                  "stream=%u alpha=%f (an NV12 output has no alpha channel)",
                  plan.mode, plan.stream_index, (double)plan.alpha);
}

/* 处理器描述没有开 BOB 而本帧是隔行：按逐行画，每个处理器写一行说明。 */
static void
vp_log_deinterlace_off(const struct d3d12_video_processor *proc, uint32_t stream,
                       uint32_t field_type, uint32_t mode)
{
   char key[96];

   snprintf(key, sizeof key, "vp-deinterlace-off %p", (const void *)proc);
   d3d12_log_once("pfnProcessFrame", key,
                  "video: ProcessFrame not-applied field=DeinterlaceMode "
                  "value=0x%x stream=%u (field type %u is interlaced and the "
                  "processor does not enable BOB; drawn as progressive)",
                  mode, stream, field_type);
}

/* 描述开了的滤镜本帧取值越界：裁到范围（ResolveFilters 做），每个处理器每个
 * 滤镜下标写一行。 */
static void
vp_log_filter_clamp(const struct d3d12_video_processor *proc, uint32_t stream,
                    uint32_t filter, int32_t level, const FilterRange &range)
{
   char key[96];

   snprintf(key, sizeof key, "vp-filter-clamp %p %u", (const void *)proc,
            filter);
   d3d12_log_once("pfnProcessFrame", key,
                  "video: ProcessFrame clamp field=FilterLevels value=%d index=%u "
                  "stream=%u range=%d..%d (clamped to the range)",
                  level, filter, stream, range.minimum, range.maximum);
}

/* ---- 换算主体 ----------------------------------------------------------------- */

int
d3d12_video_vp_build_params_lut(
   const struct d3d12_video_processor *proc,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, uint32_t n,
   const struct d3d12_video_vp_lut_frame *lut,
   const struct d3d12_video_vp_planes *planes,
   struct d3d12_video_vp_layer_params *layer,
   struct d3d12_video_vp_output_params *output,
   struct d3d12_video_vp_plan *plan)
{
   State st;
   VlColorSpace out_cs;
   VlColorSpace target;
   AlphaPlan alpha_fill;
   RectResult target_rect;
   enum d3d12_video_vp_fmt out_fmt;
   uint32_t target_bpc = 8;
   uint32_t out_dxgi;
   uint32_t out_width;
   uint32_t out_height;
   uint32_t i;

   if (plan == NULL)
      return 0;
   memset(plan, 0, sizeof *plan);
   plan->alpha_stream = -1;

   if (proc == NULL || out == NULL || in == NULL || planes == NULL ||
       layer == NULL || output == NULL) {
      plan->status = D3D12_VIDEO_VP_BUILD_STREAM_COUNT;
      plan->bad_stream = D3D12_VIDEO_VP_STREAM_OUTPUT;
      return 0;
   }
   if (n == 0 || n > D3D12_VIDEO_VP_MAX_STREAMS || n != proc->stream_count) {
      plan->status = D3D12_VIDEO_VP_BUILD_STREAM_COUNT;
      plan->bad_stream = n;
      return 0;
   }

   /* 层参数块的 lut_params 由录制入口在分配参数块之后填（每路的查找表参数块的
    * 地址），两份参数块先清成 0。 */
   memset(layer, 0, n * sizeof layer[0]);
   memset(output, 0, sizeof *output);

   out_dxgi = (uint32_t)proc->output.Format;
   out_fmt = d3d12_video_vp_fmt_of_dxgi(out_dxgi);
   if (out_fmt == D3D12_VIDEO_VP_FMT_NONE) {
      plan->status = D3D12_VIDEO_VP_BUILD_FORMAT;
      plan->bad_stream = D3D12_VIDEO_VP_STREAM_OUTPUT;
      return 0;
   }
   /* 输出面的尺寸取输出平面 0 的纹素宽高（录制入口按这一面填）。 */
   out_width = planes[n].plane[0].width;
   out_height = planes[n].plane[0].height;

   /* 输出状态：D3D12 没有"未设置"的目标矩形与背景色，两者都按描述里的值启用；
   * 背景色一律按 RGBA 解释（D3D12 的输出描述没有 YCbCr 背景色）。 */
   InitState(&st);
   st.output.target_rect_enable = true;
   st.output.target_rect.left = out->TargetRectangle.left;
   st.output.target_rect.top = out->TargetRectangle.top;
   st.output.target_rect.right = out->TargetRectangle.right;
   st.output.target_rect.bottom = out->TargetRectangle.bottom;
   st.output.background_valid = true;
   st.output.background_ycbcr = false;
   st.output.background_color.r = proc->output.BackgroundColor[0];
   st.output.background_color.g = proc->output.BackgroundColor[1];
   st.output.background_color.b = proc->output.BackgroundColor[2];
   st.output.background_color.a = proc->output.BackgroundColor[3];
   st.output.color_space = 0;
   st.output.color_space1 = (uint32_t)proc->output.ColorSpace;
   /* D3D12 只有 2.0 版色彩空间。 */
   st.output.color_space_version = kColorSpaceVersion1;
   st.output.alpha_fill_mode = (uint32_t)proc->output.AlphaFillMode;
   st.output.alpha_fill_stream = proc->output.AlphaFillModeSourceStreamIndex;

   /* 输出一侧的颜色空间：与建参用的同一份对照。保留值与表外值拒绝（T4 按
    * plan 的 status 写原因行）。 */
   out_cs = ResolveColorSpace(0, (uint32_t)proc->output.ColorSpace,
                              kColorSpaceVersion1, out_dxgi);
   if (!out_cs.valid) {
      plan->status = D3D12_VIDEO_VP_BUILD_COLOR_SPACE;
      plan->bad_stream = D3D12_VIDEO_VP_STREAM_OUTPUT;
      return 0;
   }
   vp_target_space(out_cs, out_dxgi, &target, &target_bpc);

   /* 每路的状态：场类型、颜色空间、两个矩形、alpha 混合、滤镜与朝向都取自这一
    * 帧的参数与描述；D3D12 没有"不启用源矩形/目标矩形"这一说，一律按启用。 */
   for (i = 0; i < n; ++i) {
      const D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 *desc =
         &proc->streams[i];
      const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *args = &in[i];
      StreamState &ss = st.streams[i];
      uint32_t f;

      ss.frame_format = (uint32_t)args->FieldType;
      ss.color_space = 0;
      ss.color_space1 = (uint32_t)desc->ColorSpace;
      ss.color_space_version = kColorSpaceVersion1;
      ss.source_rect_enable = true;
      ss.source_rect.left = args->Transform.SourceRectangle.left;
      ss.source_rect.top = args->Transform.SourceRectangle.top;
      ss.source_rect.right = args->Transform.SourceRectangle.right;
      ss.source_rect.bottom = args->Transform.SourceRectangle.bottom;
      ss.dest_rect_enable = true;
      ss.dest_rect.left = args->Transform.DestinationRectangle.left;
      ss.dest_rect.top = args->Transform.DestinationRectangle.top;
      ss.dest_rect.right = args->Transform.DestinationRectangle.right;
      ss.dest_rect.bottom = args->Transform.DestinationRectangle.bottom;
      ss.alpha_enable = args->AlphaBlending.Enable != FALSE;
      ss.alpha = args->AlphaBlending.Alpha;
      /* 开了的滤镜取这一帧的取值；未开的滤镜取值不起作用。 */
      for (f = 0; f < kFilterIndexCount; ++f) {
         ss.filters[f].enable = ((uint32_t)desc->FilterFlags & (1u << f)) != 0u;
         ss.filters[f].level = args->FilterLevels[f];
      }
      /* 朝向：取值 k 是顺时针 (k >> 1) × 90 度再按 k 的最低位做输出坐标下的
       * 水平翻转（镜像在旋转之后施加，与 D3D11 一侧相同）。 */
      ss.rotation_enable = (uint32_t)args->Transform.Orientation != 0u;
      ss.rotation = (uint32_t)args->Transform.Orientation >> 1u;
      ss.mirror_enable = ((uint32_t)args->Transform.Orientation & 1u) != 0u;
      ss.mirror_horizontal = ((uint32_t)args->Transform.Orientation & 1u) != 0u;
      ss.mirror_vertical = false;
   }

   if (out->TargetRectangle.right < out->TargetRectangle.left ||
       out->TargetRectangle.bottom < out->TargetRectangle.top) {
      plan->status = D3D12_VIDEO_VP_BUILD_TARGET_RECT;
      plan->bad_stream = D3D12_VIDEO_VP_STREAM_OUTPUT;
      return 0;
   }
   target_rect = TargetRect(true, st.output.target_rect, out_width, out_height);
   if (!target_rect.valid || !target_rect.draw ||
       RectEmpty(target_rect.rect)) {
      plan->status = D3D12_VIDEO_VP_BUILD_TARGET_RECT;
      plan->bad_stream = D3D12_VIDEO_VP_STREAM_OUTPUT;
      return 0;
   }

   alpha_fill = ResolveAlphaFill(st.output, st.streams);
   if (!alpha_fill.valid) {
      plan->status = D3D12_VIDEO_VP_BUILD_ALPHA_FILL;
      plan->bad_stream = D3D12_VIDEO_VP_STREAM_OUTPUT;
      return 0;
   }
   if (alpha_fill.use_pixel_alpha)
      plan->alpha_stream = (int32_t)alpha_fill.stream_index;
   /* 输出没有 alpha 通道而要写的 alpha 小于 1：这一项不生效，每个处理器写一次
    * 模式、流号与取值（SOURCE_STREAM 的逐像素 alpha 在这里看不到，不算）。 */
   if (AlphaFillNotApplied(alpha_fill, FormatHasAlpha(out_dxgi)))
      vp_log_alpha_fill_not_applied(proc, alpha_fill);

   /* 输出参数块：中间缓冲的两个地址与行距留到录制入口分配之后补。 */
   plan->target_x = (uint32_t)target_rect.rect.left;
   plan->target_y = (uint32_t)target_rect.rect.top;
   plan->target_width = (uint32_t)RectWidth(target_rect.rect);
   plan->target_height = (uint32_t)RectHeight(target_rect.rect);

   output->format = (uint32_t)out_fmt;
   output->alpha_write = alpha_fill.write_alpha ? 1u : 0u;
   output->origin0_x = plan->target_x;
   output->origin0_y = plan->target_y;
   output->width = plan->target_width;
   output->height = plan->target_height;
   if (FormatIsYuv(out_dxgi)) {
      const ChromaSampling out_chroma =
         OutputChromaSampling(out_cs.siting, output->width, output->height);
      output->out_du = out_chroma.du;
      output->out_dv = out_chroma.dv;
   }
   output->plane0_addr = planes[n].plane[0].gpu_va;
   output->plane0_pitch = planes[n].plane[0].pitch;
   if (out_dxgi == DxgiNv12) {
      output->plane1_addr = planes[n].plane[1].gpu_va;
      output->plane1_pitch = planes[n].plane[1].pitch;
   }
   /* 色度平面的原点是目标矩形左、上边界的一半向下取整（与
    * d3d12_video_vp_output_params 的头注释同一口径）。 */
   output->origin1_x = output->origin0_x / 2u;
   output->origin1_y = output->origin0_y / 2u;

   {
      /* 背景色与 alpha：alpha 按填充模式填（要写的模式取填充值，不写的取
       * 1.0）。背景一趟整块写进中间缓冲；输出面是否写 alpha 由输出参数块的
       * alpha_write 与输出各趟覆盖的范围决定（SOURCE_STREAM 的 alpha 流画了
       * 时输出第一趟整块只写 RGB、第二趟只在这一路的矩形内写 alpha）。背景
       * 不做原色与传输特性的换算。 */
      Color bg = ResolveBackgroundColor(st.output);
      Color bg_target;
      ColorSpace11 zero;

      zero.bits = 0;
      bg.a = alpha_fill.write_alpha ? alpha_fill.alpha : 1.0f;
      bg_target = BackgroundTargetColor(bg, st.output.background_ycbcr,
                                        MapColorSpace11(zero, DxgiNv12), target,
                                        target_bpc);
      output->background[0] = bg_target.r;
      output->background[1] = bg_target.g;
      output->background[2] = bg_target.b;
      output->background[3] = bg_target.a;
   }

   /* 输出一趟的编码半：RGB 输出的取样值已由各层的编码半写好，本趟不再换算；
    * NV12 输出的编码半把全范围 RGB 换成输出的 YCbCr 取样值（亮度、色度）。 */
   {
      ColorMatrix encode = IdentityColorMatrix();
      if (FormatIsYuv(out_dxgi))
         encode = EncodeFromFullRgb(out_cs, FormatBitsPerChannel(out_dxgi));
      vp_matrix_rows(output->encode, encode);
   }

   /* 每路的参数块与绘制计划。 */
   for (i = 0; i < n; ++i) {
      const D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 *desc =
         &proc->streams[i];
      const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *args = &in[i];
      const struct d3d12_video_vp_plane *p0 = &planes[i].plane[0];
      const struct d3d12_video_vp_plane *p1 = &planes[i].plane[1];
      const struct d3d12_video_vp_lut_frame *lut_stream =
         lut != NULL ? &lut[i] : NULL;
      const bool lut_enabled = lut_stream != NULL && lut_stream->enabled != 0u;
      struct d3d12_video_vp_layer_plan *lp = &plan->layer[i];
      struct d3d12_video_vp_layer_params *params = &layer[i];
      StreamState &ss = st.streams[i];
      const uint32_t dxgi = (uint32_t)desc->Format;
      const enum d3d12_video_vp_fmt fmt = d3d12_video_vp_fmt_of_dxgi(dxgi);
      const bool two_planes = dxgi == DxgiNv12 || dxgi == DxgiP010;
      VlColorSpace in_cs;
      ColorPipeline cp;
      ColorMatrix primaries;
      ChromaSampling chroma;
      LayerPlan geom;
      DeinterlacePlan deint;
      SampleRect sample;
      Rect clip;
      float content_rows;
      float du;
      float dv;
      uint32_t f;
      float m00;
      float m01;
      float m10;
      float m11;
      float tu;
      float tv;
      float width;
      float height;
      float left;
      float top;

      lp->status = D3D12_VIDEO_VP_LAYER_DRAWN;
      params->mode = D3D12_VIDEO_VP_PASS_LAYER_RGB;

      if (fmt == D3D12_VIDEO_VP_FMT_NONE) {
         plan->status = D3D12_VIDEO_VP_BUILD_FORMAT;
         plan->bad_stream = i;
         return 0;
      }
      if (p0->width == 0u || p0->height == 0u) {
         plan->status = D3D12_VIDEO_VP_BUILD_SOURCE_RECT;
         plan->bad_stream = i;
         return 0;
      }
      content_rows = vp_plane_rows(p0);

      /* 一路的颜色空间：D3D12 只有 2.0 版；类型与格式不符时按格式缺省画并写
       * 一行。原色与传输特性要换算而有一侧不能换算（HLG）时拒绝。走查找表复合
       * 级的一路，取样值在解码半之前已由复合级换成 ColorSpace3DLUTOutput 的空
       * 间，解码半按这个空间构造（输入流自己的颜色空间是 CUSTOM，不能用来构造
       * 解码半）。类型核对的格式同样取复合级之后的格式（Format3DLUT，该空间是
       * YCbCr 时取 AYUV），与建处理器的格式对判定同一来源；取输入流的格式时，
       * NV12 配 RGB 的输出空间会被判成类型不符，退回 NV12 缺省的 YCbCr 解码。 */
      {
         uint32_t cs_value = (uint32_t)desc->ColorSpace;
         uint32_t cs_format = dxgi;

         if (lut_enabled)
            d3d12_video_lut_pair_input(lut_stream->format_3d,
                                       lut_stream->color_space_out, &cs_format,
                                       &cs_value);
         in_cs = ResolveColorSpace(0, cs_value, kColorSpaceVersion1, cs_format);
         if (!in_cs.valid) {
            plan->status = D3D12_VIDEO_VP_BUILD_COLOR_SPACE;
            plan->bad_stream = i;
            return 0;
         }
         if (in_cs.type_fallback)
            vp_log_color_space_fallback(proc, i, cs_value, cs_format);
      }
      if (ToneConversionReason(in_cs, target) != kColorSpaceOk) {
         plan->status = D3D12_VIDEO_VP_BUILD_COLOR_SPACE;
         plan->bad_stream = i;
         return 0;
      }

      /* 源矩形：反向与超出输入面拒绝；为空时这一路不画（与 D3D11 一致）。 */
      if (ss.source_rect.right < ss.source_rect.left ||
          ss.source_rect.bottom < ss.source_rect.top) {
         plan->status = D3D12_VIDEO_VP_BUILD_SOURCE_RECT;
         plan->bad_stream = i;
         return 0;
      }
      if (RectEmpty(ss.source_rect)) {
         lp->status = D3D12_VIDEO_VP_LAYER_SOURCE_RECT_EMPTY;
         continue;
      }
      if (ss.source_rect.left < 0 || ss.source_rect.top < 0 ||
          ss.source_rect.right > (int32_t)p0->width ||
          (float)ss.source_rect.bottom > content_rows ||
          ss.source_rect.bottom < 0) {
         plan->status = D3D12_VIDEO_VP_BUILD_SOURCE_RECT;
         plan->bad_stream = i;
         return 0;
      }
      /* 目标矩形：反向与为空拒绝（D3D12 没有"不向输出写"这一说）。 */
      if (ss.dest_rect.right < ss.dest_rect.left ||
          ss.dest_rect.bottom < ss.dest_rect.top ||
          RectEmpty(ss.dest_rect)) {
         plan->status = D3D12_VIDEO_VP_BUILD_DEST_RECT;
         plan->bad_stream = i;
         return 0;
      }
      if ((uint32_t)args->Transform.Orientation > 7u) {
         plan->status = D3D12_VIDEO_VP_BUILD_ORIENTATION;
         plan->bad_stream = i;
         return 0;
      }

      geom = PlanLayer(true, ss.source_rect, p0->width,
                       (uint32_t)content_rows, true, ss.dest_rect, out_width,
                       out_height, ss.rotation_enable, ss.rotation,
                       ss.mirror_enable, ss.mirror_horizontal,
                       ss.mirror_vertical);
      if (!geom.valid) {
         plan->status = geom.status == kRectBadRotation
                           ? D3D12_VIDEO_VP_BUILD_ORIENTATION
                           : D3D12_VIDEO_VP_BUILD_SOURCE_RECT;
         plan->bad_stream = i;
         return 0;
      }
      if (!geom.draw) {
         lp->status = D3D12_VIDEO_VP_LAYER_OFF_OUTPUT;
         continue;
      }

      /* 去隔行：场类型与这一帧的输出帧号定场；能力报的过去与将来帧为 0。描述
       * 没有开 BOB 时不做按场取行，按逐行画并写一次说明。 */
      deint = ResolveDeinterlace(ss.frame_format, args->RateInfo.OutputIndex,
                                 DeinterlaceRefFrames(desc->NumPastFrames,
                                                      desc->NumFutureFrames));
      if (!deint.valid) {
         plan->status = D3D12_VIDEO_VP_BUILD_DEINTERLACE;
         plan->bad_stream = i;
         return 0;
      }
      if (deint.interlaced &&
          ((uint32_t)desc->DeinterlaceMode & D3D12_VIDEO_VP_DEINTERLACE_BOB) ==
             0u) {
         vp_log_deinterlace_off(proc, i, (uint32_t)args->FieldType,
                                (uint32_t)desc->DeinterlaceMode);
         deint.interlaced = false;
         deint.mode = kBltDeinterlaceNone;
      }

      /* 裁剪框：这一路的目标矩形与输出目标矩形的交，转到中间缓冲坐标。 */
      clip = IntersectRect(geom.dst, target_rect.rect);
      if (RectEmpty(clip)) {
         lp->status = D3D12_VIDEO_VP_LAYER_NO_OVERLAP;
         continue;
      }
      lp->clip[0] = (uint32_t)(clip.left - target_rect.rect.left);
      lp->clip[1] = (uint32_t)(clip.top - target_rect.rect.top);
      lp->clip[2] = (uint32_t)(clip.right - target_rect.rect.left);
      lp->clip[3] = (uint32_t)(clip.bottom - target_rect.rect.top);

      /* 平面 alpha：越界裁到 [0, 1] 并写一行（每种越界每个处理器一次）。 */
      if (ss.alpha_enable) {
         const uint32_t check = CheckAlpha(ss.alpha);
         if (check == kAlphaNan)
            vp_log_alpha_clamp(proc, i, ss.alpha, 1.0f, "nan");
         else if (check == kAlphaBelow)
            vp_log_alpha_clamp(proc, i, ss.alpha, 0.0f, "below");
         else if (check == kAlphaAbove)
            vp_log_alpha_clamp(proc, i, ss.alpha, 1.0f, "above");
      }

      /* 描述开了的滤镜本帧取值越界时裁到范围（ResolveFilters 做）；每个处理器
       * 每个滤镜下标写一行原因。 */
      for (f = 0; f < kFilterIndexCount; ++f) {
         const uint32_t check = CheckFilterLevel(f, ss.filters[f].level);

         if (ss.filters[f].enable &&
             (check == kFilterCheckBelow || check == kFilterCheckAbove))
            vp_log_filter_clamp(proc, i, f, ss.filters[f].level,
                                GetFilterRange(f));
      }

      /* 位宽只决定有限范围空间的端点（8 位 16/235 对 10 位 64/940 一类）。走复合级
       * 的一路仍取输入流格式的位宽：规范没有规定复合级输出的有限范围按哪个位宽
       * 解释，RGB 全范围的输出不受影响。 */
      cp = BuildColorPipeline(in_cs, FormatBitsPerChannel(dxgi), target,
                              target_bpc, ResolveFilters(ss.filters));
      primaries = cp.convert
                     ? vp_primaries_matrix(cp.in_primaries, cp.out_primaries)
                     : IdentityColorMatrix();
      /* 色度的取样位置：走复合级的一路取 UpsampledChromaInput 的取样位置（规范
       * 说这一项只用于上采样，其余属性不看），其余一路取输入颜色空间的。 */
      {
         uint32_t siting = in_cs.siting;

         if (lut_enabled) {
            const VlColorSpace up = ResolveColorSpace(
               0, lut_stream->upsampled_chroma, kColorSpaceVersion1, dxgi);

            siting = up.valid ? up.siting : 0u;
         }
         chroma = ChromaSamplingOf(dxgi, siting, p0->width, p0->height);
      }
      sample = NormalizeSourceRect(geom.src, p0->width, p0->height);
      if (!sample.valid) {
         plan->status = D3D12_VIDEO_VP_BUILD_SOURCE_RECT;
         plan->bad_stream = i;
         return 0;
      }

      /* 仿射：中间缓冲像素中心 (x + 0.5, y + 0.5) 先按这一路的目标矩形化成
       * sx、sy，再按朝向映到取样矩形。四个角与 D3D11 一侧的四边形摆法相同。 */
      width = (float)RectWidth(geom.dst);
      height = (float)RectHeight(geom.dst);
      left = (float)(geom.dst.left - (int32_t)plan->target_x);
      top = (float)(geom.dst.top - (int32_t)plan->target_y);
      du = sample.right - sample.left;
      dv = sample.bottom - sample.top;
      switch (geom.rotation) {
      case kRotation90:
         m00 = 0.0f;
         m01 = du;
         m10 = -dv;
         m11 = 0.0f;
         tu = sample.left;
         tv = sample.top + dv;
         break;
      case kRotation180:
         m00 = -du;
         m01 = 0.0f;
         m10 = 0.0f;
         m11 = -dv;
         tu = sample.left + du;
         tv = sample.top + dv;
         break;
      case kRotation270:
         m00 = 0.0f;
         m01 = -du;
         m10 = dv;
         m11 = 0.0f;
         tu = sample.left + du;
         tv = sample.top;
         break;
      default:
         m00 = du;
         m01 = 0.0f;
         m10 = 0.0f;
         m11 = dv;
         tu = sample.left;
         tv = sample.top;
         break;
      }
      params->affine_u[0] = m00 / width;
      params->affine_u[1] = m01 / height;
      params->affine_u[2] = tu - m00 * left / width - m01 * top / height;
      params->affine_u[3] = 0.0f;
      params->affine_v[0] = m10 / width;
      params->affine_v[1] = m11 / height;
      params->affine_v[2] = tv - m10 * left / width - m11 * top / height;
      params->affine_v[3] = 0.0f;
      params->clip[0] = (float)lp->clip[0];
      params->clip[1] = (float)lp->clip[1];
      params->clip[2] = (float)lp->clip[2];
      params->clip[3] = (float)lp->clip[3];

      params->format = (uint32_t)fmt;
      params->field = deint.interlaced ? (int32_t)BobField(deint.mode)
                                       : D3D12_VIDEO_VP_FIELD_PROGRESSIVE;
      params->flags =
         StreamPixelAlpha(ss, dxgi, false) ? D3D12_VIDEO_VP_LAYER_FLAG_PIXEL_ALPHA
                                           : 0u;
      params->plane_alpha = StreamPlanarAlpha(ss);
      params->du = chroma.du;
      params->dv = chroma.dv;
      params->tone = cp.convert ? 1u : 0u;
      params->in_transfer = cp.in_transfer;
      params->out_transfer = cp.out_transfer;
      vp_matrix_rows(params->decode, cp.pre);
      vp_matrix_rows(params->primaries, primaries);
      vp_matrix_rows(params->encode, cp.post);
      params->plane0_addr = p0->gpu_va;
      params->plane0_pitch = p0->pitch;
      params->plane0_width = p0->width;
      params->plane0_height = p0->height;
      params->plane0_rows = content_rows;
      if (two_planes) {
         params->plane1_addr = p1->gpu_va;
         params->plane1_pitch = p1->pitch;
         params->plane1_width = p1->width;
         params->plane1_height = p1->height;
         params->plane1_rows = vp_plane_rows(p1);
      }
   }

   /* SOURCE_STREAM：指定的那一路本帧画了时输出写 alpha。格式带 alpha 的一路由
    * 录制入口在各层之后多派一趟只写 alpha（平面 alpha 不参与），输出面再由两趟
    * 写入：第一趟整块只写 RGB，第二趟只在这一路的目标矩形内写 alpha，矩形之外
    * 的目标 alpha 不改；格式不带 alpha 的一路由背景连同 1.0 写满输出目标矩形。
    * 这一路本帧没画时与 DESTINATION 一样保留目标表面原来的 alpha。 */
   if (alpha_fill.use_pixel_alpha && plan->alpha_stream >= 0) {
      const uint32_t s = (uint32_t)plan->alpha_stream;

      if (s < n && plan->layer[s].status == D3D12_VIDEO_VP_LAYER_DRAWN)
         output->alpha_write = 1u;
   }

   plan->status = D3D12_VIDEO_VP_BUILD_OK;
   plan->bad_stream = 0;
   return 1;
}

int
d3d12_video_vp_build_params(
   const struct d3d12_video_processor *proc,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, uint32_t n,
   const struct d3d12_video_vp_planes *planes,
   struct d3d12_video_vp_layer_params *layer,
   struct d3d12_video_vp_output_params *output,
   struct d3d12_video_vp_plan *plan)
{
   return d3d12_video_vp_build_params_lut(proc, out, in, n, NULL, planes, layer,
                                          output, plan);
}
