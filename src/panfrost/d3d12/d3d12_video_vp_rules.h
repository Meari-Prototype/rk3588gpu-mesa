/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 视频处理器的纯逻辑头（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 建处理器时按能力逐项核对，不合返回 E_INVALIDARG 并写一行原因；格式对的判定与
 * 能力回答（d3d12_video_caps.c 的 PROCESS_SUPPORT）调同一个函数
 * d3d12_video_process_pair_check（声明在 d3d12_video_vp.h）。本头只有两侧描述
 * 的纯函数与原因短词：
 *   - 输出描述：立体、alpha 填充模式与源流号；
 *   - 每路输入描述：立体格式、去隔行、滤镜位、亮度键、参考帧个数、自动处理；
 *   - 每路的尺寸：源与目标尺寸范围的四项上限取最大值，交格式对判定。
 * 场类型在每帧的输入参数里，建处理器时不核；每帧的核对（资源格式、子资源、
 * 朝向、alpha 混合、场类型、参考帧、立体与目标矩形）也在这里
 * （d3d12_video_vp_check_frame）。
 *
 * 本头另外定义内部计算着色器用的三样东西，C 与 GLSL 两侧由同一组静态断言
 * 锁住成员偏移（GLSL 在 internal_shaders/vp_layer.comp、vp_output.comp）：
 *   - 格式码 enum d3d12_video_vp_fmt：九种输入、六种输出各一个码，DXGI 值与
 *     码的对照只在 d3d12_video_vp_fmt_of_dxgi 一处；
 *   - 每层的参数块 struct d3d12_video_vp_layer_params 与输出参数块
 *     struct d3d12_video_vp_output_params，成员按 std430 对齐；
 *   - 工作组数 d3d12_video_vp_groups 与 d3d12_video_vp_chroma_groups（组
 *     8×8，一个调用一个输出像素）。
 * 末两节是打包与拆包的 C 参照函数，与 GLSL 的算式相同，只给单测核对。
 *
 * 枚举取值与 WDK 头 d3d12umddi.h 同值（本头不包含 DDI 头），d3d12_video_vp.c
 * 用 _Static_assert 逐项核对。
 *
 * 只有静态内联，C 与 C++ 都能包含（单测按 C 包含）。
 *
 * 文档：VID-D12V
 */

#ifndef D3D12_VIDEO_VP_RULES_H
#define D3D12_VIDEO_VP_RULES_H

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* 原因短词：拒绝行里 field=<短词>。pair 的原因由共用判定给出（input-format、
 * output-format、stereo、color-space、size），同样写进 value。 */
#define D3D12_VIDEO_VP_WHY_NODE_MASK "node-mask"
#define D3D12_VIDEO_VP_WHY_PROTECTED_SESSION "protected-session"
#define D3D12_VIDEO_VP_WHY_STREAM_COUNT "stream-count"
#define D3D12_VIDEO_VP_WHY_STEREO "stereo"
#define D3D12_VIDEO_VP_WHY_ALPHA_FILL "alpha-fill"
#define D3D12_VIDEO_VP_WHY_ALPHA_STREAM "alpha-stream"
#define D3D12_VIDEO_VP_WHY_PAIR "pair"
#define D3D12_VIDEO_VP_WHY_DEINTERLACE "deinterlace"
#define D3D12_VIDEO_VP_WHY_FILTER "filter"
#define D3D12_VIDEO_VP_WHY_LUMA_KEY "luma-key"
#define D3D12_VIDEO_VP_WHY_REFERENCE_FRAMES "reference-frames"
#define D3D12_VIDEO_VP_WHY_AUTO_PROCESSING "auto-processing"
/* 每帧核对的原因短词（d3d12_video_vp_check_frame）。 */
#define D3D12_VIDEO_VP_WHY_INPUT_FORMAT "input-format"
#define D3D12_VIDEO_VP_WHY_INPUT_PLANE "input-plane"
#define D3D12_VIDEO_VP_WHY_INPUT_RESOURCE "input-resource"
#define D3D12_VIDEO_VP_WHY_OUTPUT_FORMAT "output-format"
#define D3D12_VIDEO_VP_WHY_OUTPUT_PLANE "output-plane"
#define D3D12_VIDEO_VP_WHY_OUTPUT_RESOURCE "output-resource"
#define D3D12_VIDEO_VP_WHY_ORIENTATION "orientation"
#define D3D12_VIDEO_VP_WHY_ALPHA_BLENDING "alpha-blending"
#define D3D12_VIDEO_VP_WHY_FIELD_TYPE "field-type"
#define D3D12_VIDEO_VP_WHY_TARGET_RECT "target-rect"

/* 枚举取值（与 D3D12DDI_VIDEO_FRAME_STEREO_FORMAT_0020、
 * D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020、
 * D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020 与
 * D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020 同值）。 */
#define D3D12_VIDEO_VP_STEREO_MONO 0u
#define D3D12_VIDEO_VP_ALPHA_FILL_SOURCE_STREAM 3u
#define D3D12_VIDEO_VP_ALPHA_FILL_MAX 4u /* 0～3 四种，其余拒绝 */
#define D3D12_VIDEO_VP_DEINTERLACE_BOB 0x1u
#define D3D12_VIDEO_VP_DEINTERLACE_CUSTOM 0x80000000u

/* 本驱动报的四项滤镜（亮度、对比度、色调、饱和度，下标 0～3），其余四项位不报；
 * FilterLevels 按下标取，没开的填 0。 */
#define D3D12_VIDEO_VP_FILTER_BRIGHTNESS (1u << 0)
#define D3D12_VIDEO_VP_FILTER_CONTRAST (1u << 1)
#define D3D12_VIDEO_VP_FILTER_HUE (1u << 2)
#define D3D12_VIDEO_VP_FILTER_SATURATION (1u << 3)
#define D3D12_VIDEO_VP_FILTER_SUPPORTED_FLAGS                           \
   (D3D12_VIDEO_VP_FILTER_BRIGHTNESS | D3D12_VIDEO_VP_FILTER_CONTRAST | \
    D3D12_VIDEO_VP_FILTER_HUE | D3D12_VIDEO_VP_FILTER_SATURATION)

/* 一路输入描述的核对输入。尺寸两项取源与目标尺寸范围四项上限的最大值：运行时
 * 按它核每帧实际给的矩形，建处理器时按同一个上限核格式对（与 PROCESS_SUPPORT
 * 的样本尺寸同一口径）。 */
struct d3d12_video_vp_stream_view {
   uint32_t format;
   uint32_t color_space;
   uint32_t max_width;
   uint32_t max_height;
   uint32_t stereo;
   uint32_t deinterlace;
   uint32_t filter_flags;
   int luma_key;
   uint32_t past_frames;
   uint32_t future_frames;
   int auto_processing;
};

/* 输出描述的核对输入。alpha_fill 是 D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020
 * 的取值，alpha_stream 是 AlphaFillModeSourceStreamIndex。 */
struct d3d12_video_vp_output_view {
   uint32_t stereo;
   uint32_t alpha_fill;
   uint32_t alpha_stream;
};

/* 输入路数：1～max_streams（上限取 C 外壳的能力回答，与 PROCESS_MAX_INPUT_STREAMS
 * 同一来源）。通过返回 1；拒绝返回 0、*why 置短词。 */
static inline int
d3d12_video_vp_check_stream_count(uint32_t count, uint32_t max_streams,
                                  const char **why)
{
   *why = NULL;
   if (count < 1u || count > max_streams) {
      *why = D3D12_VIDEO_VP_WHY_STREAM_COUNT;
      return 0;
   }
   return 1;
}

/* 输出描述：立体为假、alpha 填充四种之一、SOURCE_STREAM 时流号小于路数。通过回
 * 1；拒绝返回 0、*why 置短词。 */
static inline int
d3d12_video_vp_check_output(const struct d3d12_video_vp_output_view *out,
                            uint32_t stream_count, const char **why)
{
   *why = NULL;
   if (out->stereo != 0u) {
      *why = D3D12_VIDEO_VP_WHY_STEREO;
      return 0;
   }
   if (out->alpha_fill >= D3D12_VIDEO_VP_ALPHA_FILL_MAX) {
      *why = D3D12_VIDEO_VP_WHY_ALPHA_FILL;
      return 0;
   }
   if (out->alpha_fill == D3D12_VIDEO_VP_ALPHA_FILL_SOURCE_STREAM &&
       out->alpha_stream >= stream_count) {
      *why = D3D12_VIDEO_VP_WHY_ALPHA_STREAM;
      return 0;
   }
   return 1;
}

/* 一路输入描述（按调用方传入的去隔行允许掩码校验）：
 * 立体 NONE、去隔行只含 allowed 掩码允许的位、滤镜只含四项、亮度键关、
 * 不带 CUSTOM 时参考帧个数都为 0（带 CUSTOM 时放行）、自动处理关。
 * 通过返回 1；拒绝返回 0、*why 置短词。 */
static inline int
d3d12_video_vp_check_stream_deint(const struct d3d12_video_vp_stream_view *stream,
                                  uint32_t deint_allowed,
                                  const char **why)
{
   const uint32_t allowed =
      deint_allowed &
      (D3D12_VIDEO_VP_DEINTERLACE_BOB | D3D12_VIDEO_VP_DEINTERLACE_CUSTOM);

   *why = NULL;
   if (stream->stereo != D3D12_VIDEO_VP_STEREO_MONO) {
      *why = D3D12_VIDEO_VP_WHY_STEREO;
      return 0;
   }
   if ((stream->deinterlace & ~allowed) != 0u) {
      *why = D3D12_VIDEO_VP_WHY_DEINTERLACE;
      return 0;
   }
   if ((stream->filter_flags & ~D3D12_VIDEO_VP_FILTER_SUPPORTED_FLAGS) != 0u) {
      *why = D3D12_VIDEO_VP_WHY_FILTER;
      return 0;
   }
   if (stream->luma_key) {
      *why = D3D12_VIDEO_VP_WHY_LUMA_KEY;
      return 0;
   }
   if ((stream->deinterlace & D3D12_VIDEO_VP_DEINTERLACE_CUSTOM) == 0u &&
       (stream->past_frames != 0u || stream->future_frames != 0u)) {
      *why = D3D12_VIDEO_VP_WHY_REFERENCE_FRAMES;
      return 0;
   }
   if (stream->auto_processing) {
      *why = D3D12_VIDEO_VP_WHY_AUTO_PROCESSING;
      return 0;
   }
   return 1;
}

/* 一路输入描述：立体 NONE、去隔行只含 BOB、滤镜只含四项、亮度键关、参考帧个数
 * 都为 0、自动处理关。通过返回 1；拒绝返回 0、*why 置短词。 */
static inline int
d3d12_video_vp_check_stream(const struct d3d12_video_vp_stream_view *stream,
                            const char **why)
{
   return d3d12_video_vp_check_stream_deint(
      stream, D3D12_VIDEO_VP_DEINTERLACE_BOB, why);
}

/* 一路的核对尺寸：源与目标尺寸范围的 MaxWidth、MaxHeight 取最大值。两侧都为 0
 * 时返回 0，交格式对判定按尺寸拒绝。 */
static inline void
d3d12_video_vp_stream_size(uint32_t source_max_width,
                           uint32_t source_max_height,
                           uint32_t destination_max_width,
                           uint32_t destination_max_height, uint32_t *out_width,
                           uint32_t *out_height)
{
   *out_width = source_max_width > destination_max_width ? source_max_width
                                                         : destination_max_width;
   *out_height = source_max_height > destination_max_height
                    ? source_max_height
                    : destination_max_height;
}

/* ---- 每帧的核对 ------------------------------------------------------------ */

/* 输出一侧在核对结果里的流号（与 struct d3d12_video_vp_plan 的 bad_stream 同
 * 值）。 */
#define D3D12_VIDEO_VP_STREAM_OUTPUT 0xffffffffu

/* 一帧核对的输入路数上限：与 C 外壳的能力回答同值。规则头不引
 * d3d12_video_vp.h（后者包含本头），两处的关系由 d3d12_video_vp.h 的
 * static_assert 核对。 */
#define D3D12_VIDEO_VP_FRAME_MAX_STREAMS 8u

/* 一路输入在每帧核对中的取值：描述一侧（建处理器时存下的那份）与资源、每帧
 * 参数一侧。resource_present 为假表示这一帧没有给出输入资源；资源一侧的
 * format、mip_levels、array_size 与 subresource 取自资源描述与这一帧的
 * InputStream；past_frames 与 future_frames 是这一帧 ReferenceInfo 的个数。 */
struct d3d12_video_vp_frame_stream_view {
   uint32_t desc_format;
   uint32_t desc_enable_orientation;
   uint32_t desc_enable_alpha_blending;
   int resource_present;
   uint32_t resource_format;
   uint32_t mip_levels;
   uint32_t array_size;
   uint32_t subresource;
   uint32_t field_type;
   uint32_t orientation;
   uint32_t alpha_enable;
   uint32_t past_frames;
   uint32_t future_frames;
   int stereo_stream_present; /* InputStream[1] 非空 */
   uint32_t desc_deinterlace; /* 建处理器时本流记录的 DeinterlaceMode 标志位 */
};

/* 一帧核对的全部取值。stream 指向 n 项；输出一侧的取值取 OutputStream[0] 与
 * 输出资源。target_rect_empty 与 target_rect_reversed 由录制入口从原始的
 * TargetRectangle 判断：整块落在输出面之外不算这两种（那一帧整帧不录，不算
 * 出错，见录制入口）。 */
struct d3d12_video_vp_frame_view {
   uint32_t stream_count;
   uint32_t n;
   const struct d3d12_video_vp_frame_stream_view *stream;
   uint32_t output_desc_format;
   int output_resource_present;
   uint32_t output_resource_format;
   uint32_t output_mip_levels;
   uint32_t output_array_size;
   uint32_t output_subresource;
   int output_stereo_stream_present; /* OutputStream[1] 非空 */
   int target_rect_empty;
   int target_rect_reversed;
};

/* 子资源下标拆成平面、mip 与层（D3D12 的排法：平面在后、mip 次之、层在最内）。
 * mip_levels 或 array_size 为 0 时回假且三个输出都不写；否则回真。 */
static inline int
d3d12_video_vp_subresource_split(uint32_t subresource, uint32_t mip_levels,
                                 uint32_t array_size, uint32_t *out_plane,
                                 uint32_t *out_mip, uint32_t *out_layer)
{
   uint64_t per_plane;

   if (mip_levels == 0u || array_size == 0u)
      return 0;
   per_plane = (uint64_t)mip_levels * array_size;
   *out_plane = (uint32_t)((uint64_t)subresource / per_plane);
   *out_layer = (uint32_t)(((uint64_t)subresource % per_plane) / mip_levels);
   *out_mip = (uint32_t)((uint64_t)subresource % mip_levels);
   return 1;
}

/* 一帧的核对（录制入口在取平面信息之前调用）。次序与原因短词：
 *   1. 本次路数与描述的路数相同、1～8（stream-count）；
 *   2. 每路：这一帧给出输入资源（input-resource）、资源格式等于该路描述的
 *      格式（input-format）、子资源是平面 0 与 mip 0（input-plane）、朝向非
 *      缺省时描述须 EnableOrientation（orientation）、AlphaBlending.Enable 为真
 *      时描述须 EnableAlphaBlending（alpha-blending）、场类型 0～2（field-type）、
 *      自定义去隔行以参考帧做运动补偿，因此该路描述的去隔行（desc_deinterlace）
 *      含 CUSTOM 位时允许参考帧个数非零，其余仍须为 0（reference-frames）、
 *      InputStream[1] 为空（stereo）；
 *   3. 输出：这一帧给出输出资源（output-resource）、资源格式等于输出描述的
 *      格式（output-format）、子资源是平面 0 与 mip 0（output-plane）、
 *      OutputStream[1] 为空（stereo）、目标矩形非空且不反向（target-rect）。
 * 第一处不合即停：返回 0，*out_stream 写所在的流（输出一侧写
 * D3D12_VIDEO_VP_STREAM_OUTPUT），*why 写原因短词。通过返回 1、*why 置 NULL。
 * 源矩形是否在输入面内、滤镜取值的裁剪由换算一侧判定（那里的状态码不同）。 */
static inline int
d3d12_video_vp_check_frame(const struct d3d12_video_vp_frame_view *view,
                           uint32_t *out_stream, const char **why)
{
   uint32_t i;
   uint32_t plane;
   uint32_t mip;
   uint32_t layer;

   *why = NULL;
   *out_stream = 0u;
   if (view == NULL || view->stream == NULL || view->n == 0u ||
       view->n != view->stream_count ||
       view->stream_count > D3D12_VIDEO_VP_FRAME_MAX_STREAMS) {
      *why = D3D12_VIDEO_VP_WHY_STREAM_COUNT;
      *out_stream = view != NULL ? view->n : 0u;
      return 0;
   }

   for (i = 0; i < view->n; ++i) {
      const struct d3d12_video_vp_frame_stream_view *s = &view->stream[i];

      if (!s->resource_present) {
         *why = D3D12_VIDEO_VP_WHY_INPUT_RESOURCE;
         *out_stream = i;
         return 0;
      }
      if (s->resource_format != s->desc_format) {
         *why = D3D12_VIDEO_VP_WHY_INPUT_FORMAT;
         *out_stream = i;
         return 0;
      }
      if (!d3d12_video_vp_subresource_split(s->subresource, s->mip_levels,
                                            s->array_size, &plane, &mip,
                                            &layer) ||
          plane != 0u || mip != 0u) {
         *why = D3D12_VIDEO_VP_WHY_INPUT_PLANE;
         *out_stream = i;
         return 0;
      }
      if (s->orientation != 0u && !s->desc_enable_orientation) {
         *why = D3D12_VIDEO_VP_WHY_ORIENTATION;
         *out_stream = i;
         return 0;
      }
      if (s->alpha_enable && !s->desc_enable_alpha_blending) {
         *why = D3D12_VIDEO_VP_WHY_ALPHA_BLENDING;
         *out_stream = i;
         return 0;
      }
      if (s->field_type > 2u) {
         *why = D3D12_VIDEO_VP_WHY_FIELD_TYPE;
         *out_stream = i;
         return 0;
      }
      if ((s->past_frames != 0u || s->future_frames != 0u) &&
          (s->desc_deinterlace & D3D12_VIDEO_VP_DEINTERLACE_CUSTOM) == 0u) {
         *why = D3D12_VIDEO_VP_WHY_REFERENCE_FRAMES;
         *out_stream = i;
         return 0;
      }
      if (s->stereo_stream_present) {
         *why = D3D12_VIDEO_VP_WHY_STEREO;
         *out_stream = i;
         return 0;
      }
   }

   if (!view->output_resource_present) {
      *why = D3D12_VIDEO_VP_WHY_OUTPUT_RESOURCE;
      *out_stream = D3D12_VIDEO_VP_STREAM_OUTPUT;
      return 0;
   }
   if (view->output_resource_format != view->output_desc_format) {
      *why = D3D12_VIDEO_VP_WHY_OUTPUT_FORMAT;
      *out_stream = D3D12_VIDEO_VP_STREAM_OUTPUT;
      return 0;
   }
   if (!d3d12_video_vp_subresource_split(view->output_subresource,
                                         view->output_mip_levels,
                                         view->output_array_size, &plane,
                                         &mip, &layer) ||
       plane != 0u || mip != 0u) {
      *why = D3D12_VIDEO_VP_WHY_OUTPUT_PLANE;
      *out_stream = D3D12_VIDEO_VP_STREAM_OUTPUT;
      return 0;
   }
   if (view->output_stereo_stream_present) {
      *why = D3D12_VIDEO_VP_WHY_STEREO;
      *out_stream = D3D12_VIDEO_VP_STREAM_OUTPUT;
      return 0;
   }
   if (view->target_rect_empty || view->target_rect_reversed) {
      *why = D3D12_VIDEO_VP_WHY_TARGET_RECT;
      *out_stream = D3D12_VIDEO_VP_STREAM_OUTPUT;
      return 0;
   }
   return 1;
}

/* ---- 格式码、参数块与组数 -------------------------------------------------- */

/* 格式码：视频处理用到的九种格式各一个码（输入九种、输出六种，二者合起来就是
 * 这九种）。着色器按码在一份程序里分支取样与打包（同一趟内码不变，分支一致）。
 * DXGI 值与码的对照只在 d3d12_video_vp_fmt_of_dxgi 一处，GLSL 里的常量取同
 * 值（internal_shaders/vp_layer.comp 与 vp_output.comp 的 VP_FMT_*）。 */
enum d3d12_video_vp_fmt {
   D3D12_VIDEO_VP_FMT_NONE = 0,
   D3D12_VIDEO_VP_FMT_NV12 = 1,
   D3D12_VIDEO_VP_FMT_P010 = 2,
   D3D12_VIDEO_VP_FMT_YUY2 = 3,
   D3D12_VIDEO_VP_FMT_AYUV = 4,
   D3D12_VIDEO_VP_FMT_R8G8B8A8 = 5,
   D3D12_VIDEO_VP_FMT_B8G8R8A8 = 6,
   D3D12_VIDEO_VP_FMT_B8G8R8X8 = 7,
   D3D12_VIDEO_VP_FMT_R10G10B10A2 = 8,
   D3D12_VIDEO_VP_FMT_R16G16B16A16_FLOAT = 9,
   D3D12_VIDEO_VP_FMT_COUNT = 10
};

/* 推常量的趟别：三份着色器共用一个推常量结构，pass 说明这一趟是哪一份工作。
 * 层参数块的 mode 取其中两趟的值，与推常量的 pass 由录制入口填同一个。 */
enum d3d12_video_vp_pass {
   D3D12_VIDEO_VP_PASS_BACKGROUND = 0,
   D3D12_VIDEO_VP_PASS_LAYER_RGB = 1,
   D3D12_VIDEO_VP_PASS_LAYER_ALPHA = 2,
   D3D12_VIDEO_VP_PASS_OUTPUT_RGB = 3,
   D3D12_VIDEO_VP_PASS_OUTPUT_LUMA = 4,
   D3D12_VIDEO_VP_PASS_OUTPUT_CHROMA = 5,
   D3D12_VIDEO_VP_PASS_COUNT = 6
};

/* 层参数块 flags 的位：这一路的像素 alpha 参与混合。 */
#define D3D12_VIDEO_VP_LAYER_FLAG_PIXEL_ALPHA 0x1u

/* 逐行的场号（层参数块的 field）；顶场 0、底场 1。 */
#define D3D12_VIDEO_VP_FIELD_PROGRESSIVE (-1)

/* 中间缓冲的像素格式：RGBA16F，一个像素 8 字节。 */
#define D3D12_VIDEO_VP_INTERMEDIATE_BPP 8u

/* DXGI 值到格式码；表外格式返回 D3D12_VIDEO_VP_FMT_NONE。DXGI_FORMAT 的原值见
 * VideoProcessorState.h 的 enum DxgiFormat。 */
static inline enum d3d12_video_vp_fmt
d3d12_video_vp_fmt_of_dxgi(uint32_t dxgi)
{
   switch (dxgi) {
   case 103u: /* DXGI_FORMAT_NV12 */
      return D3D12_VIDEO_VP_FMT_NV12;
   case 104u: /* DXGI_FORMAT_P010 */
      return D3D12_VIDEO_VP_FMT_P010;
   case 107u: /* DXGI_FORMAT_YUY2 */
      return D3D12_VIDEO_VP_FMT_YUY2;
   case 100u: /* DXGI_FORMAT_AYUV */
      return D3D12_VIDEO_VP_FMT_AYUV;
   case 28u: /* DXGI_FORMAT_R8G8B8A8_UNORM */
      return D3D12_VIDEO_VP_FMT_R8G8B8A8;
   case 87u: /* DXGI_FORMAT_B8G8R8A8_UNORM */
      return D3D12_VIDEO_VP_FMT_B8G8R8A8;
   case 88u: /* DXGI_FORMAT_B8G8R8X8_UNORM */
      return D3D12_VIDEO_VP_FMT_B8G8R8X8;
   case 24u: /* DXGI_FORMAT_R10G10B10A2_UNORM */
      return D3D12_VIDEO_VP_FMT_R10G10B10A2;
   case 10u: /* DXGI_FORMAT_R16G16B16A16_FLOAT */
      return D3D12_VIDEO_VP_FMT_R16G16B16A16_FLOAT;
   default:
      return D3D12_VIDEO_VP_FMT_NONE;
   }
}

/* 格式码有没有 alpha 通道，与 VideoProcessorState.h 的 FormatHasAlpha 对同一组
 * DXGI 值同结果：AYUV、R8G8B8A8、B8G8R8A8、R10G10B10A2、R16G16B16A16_FLOAT
 * 有；NV12、P010、YUY2、B8G8R8X8 没有。录制入口据此决定 SOURCE_STREAM 要不要
 * 多派一趟只写 alpha 的层。 */
static inline int
d3d12_video_vp_fmt_has_alpha(enum d3d12_video_vp_fmt fmt)
{
   switch (fmt) {
   case D3D12_VIDEO_VP_FMT_AYUV:
   case D3D12_VIDEO_VP_FMT_R8G8B8A8:
   case D3D12_VIDEO_VP_FMT_B8G8R8A8:
   case D3D12_VIDEO_VP_FMT_R10G10B10A2:
   case D3D12_VIDEO_VP_FMT_R16G16B16A16_FLOAT:
      return 1;
   default:
      return 0;
   }
}

/* 一层的参数块。由 d3d12_video_vp_state.cpp 按这一路的描述与每帧参数填，录制
 * 入口从命令分配器的临时缓冲分配、经 cmd_update_buffer 上传，着色器按推常量里
 * 的地址读。成员一律按 std430 对齐（vec4 16 字节、uint64 8 字节），下面的
 * 静态断言锁住每个偏移；GLSL 侧的结构逐字段相同。lut_params 是同一层的查找
 * 表参数块（d3d12_video_lut_rules.h 的 struct d3d12_video_vp_lut_params）的地
 * 址，为 0 时这一层不走复合级。 */
struct d3d12_video_vp_layer_params {
   uint32_t format;      /* 输入格式码 */
   uint32_t mode;        /* 趟别：D3D12_VIDEO_VP_PASS_LAYER_RGB 或 _ALPHA */
   int32_t field;        /* 场号；D3D12_VIDEO_VP_FIELD_PROGRESSIVE 为逐行 */
   uint32_t flags;       /* D3D12_VIDEO_VP_LAYER_FLAG_* */

   float plane_alpha;    /* 平面 alpha（Ap） */
   float du;             /* 色度的取样偏移（纹理坐标，平面 0 的归一化口径） */
   float dv;
   uint32_t tone;        /* 是否换算原色与传输特性：1 做，0 不做 */

   uint32_t in_transfer;  /* 输入一侧的传输特性（VlTransfer 的原值） */
   uint32_t out_transfer; /* 输出一侧的传输特性 */
   /* 查找表参数块的 GPU 地址（struct d3d12_video_vp_lut_params 的一份），由录制
    * 入口每帧填；0 表示这一层不走查找表的复合级。 */
   uint64_t lut_params;

   /* 仿射：中间缓冲像素中心 (x + 0.5, y + 0.5) 映到源平面 0 的归一化坐标
    * u = m0·x + m1·y + m2（第四项填 0）。 */
   float affine_u[4];
   float affine_v[4];

   /* 裁剪框：中间缓冲像素坐标，左与上闭、右与下开。 */
   float clip[4];

   /* 颜色管线三段各三行四列（第四列是偏移）：解码半（含滤镜）、原色矩阵、
    * 编码半。不做原色与传输特性的换算时解码半里已合入编码半，编码半是单位阵。 */
   float decode[12];
   float primaries[12];
   float encode[12];

   /* 三个平面各给地址、行距、纹素宽高与有内容的行数（bob 用）。两平面格式
    * 只用一个平面 0 与一个平面 1；其余格式只用平面 0，平面 2 保留。 */
   uint64_t plane0_addr;
   uint32_t plane0_pitch;  /* 一行的字节数 */
   uint32_t plane0_width;  /* 纹素数（宽） */
   uint32_t plane0_height; /* 纹素数（高）；色度平面是亮度的一半 */
   float plane0_rows;      /* 有内容的行数 */
   uint32_t pad2;
   uint32_t pad3;

   uint64_t plane1_addr;
   uint32_t plane1_pitch;
   uint32_t plane1_width;
   uint32_t plane1_height;
   float plane1_rows;
   uint32_t pad4;
   uint32_t pad5;

   uint64_t plane2_addr;
   uint32_t plane2_pitch;
   uint32_t plane2_width;
   uint32_t plane2_height;
   float plane2_rows;
   uint32_t pad6;
   uint32_t pad7;

   /* 中间缓冲：每帧各层相同。 */
   uint64_t inter_addr;
   uint32_t inter_pitch;
   uint32_t pad8;
};

static_assert(offsetof(struct d3d12_video_vp_layer_params, format) == 0 &&
                 offsetof(struct d3d12_video_vp_layer_params, mode) == 4 &&
                 offsetof(struct d3d12_video_vp_layer_params, field) == 8 &&
                 offsetof(struct d3d12_video_vp_layer_params, flags) == 12 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane_alpha) == 16 &&
                 offsetof(struct d3d12_video_vp_layer_params, du) == 20 &&
                 offsetof(struct d3d12_video_vp_layer_params, dv) == 24 &&
                 offsetof(struct d3d12_video_vp_layer_params, tone) == 28 &&
                 offsetof(struct d3d12_video_vp_layer_params, in_transfer) == 32 &&
                 offsetof(struct d3d12_video_vp_layer_params, out_transfer) == 36 &&
                 offsetof(struct d3d12_video_vp_layer_params, lut_params) == 40 &&
                 offsetof(struct d3d12_video_vp_layer_params, affine_u) == 48 &&
                 offsetof(struct d3d12_video_vp_layer_params, affine_v) == 64 &&
                 offsetof(struct d3d12_video_vp_layer_params, clip) == 80 &&
                 offsetof(struct d3d12_video_vp_layer_params, decode) == 96 &&
                 offsetof(struct d3d12_video_vp_layer_params, primaries) == 144 &&
                 offsetof(struct d3d12_video_vp_layer_params, encode) == 192 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane0_addr) == 240 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane0_pitch) == 248 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane0_width) == 252 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane0_height) == 256 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane0_rows) == 260 &&
                 offsetof(struct d3d12_video_vp_layer_params, pad2) == 264 &&
                 offsetof(struct d3d12_video_vp_layer_params, pad3) == 268 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane1_addr) == 272 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane1_pitch) == 280 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane1_width) == 284 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane1_height) == 288 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane1_rows) == 292 &&
                 offsetof(struct d3d12_video_vp_layer_params, pad4) == 296 &&
                 offsetof(struct d3d12_video_vp_layer_params, pad5) == 300 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane2_addr) == 304 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane2_pitch) == 312 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane2_width) == 316 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane2_height) == 320 &&
                 offsetof(struct d3d12_video_vp_layer_params, plane2_rows) == 324 &&
                 offsetof(struct d3d12_video_vp_layer_params, pad6) == 328 &&
                 offsetof(struct d3d12_video_vp_layer_params, pad7) == 332 &&
                 offsetof(struct d3d12_video_vp_layer_params, inter_addr) == 336 &&
                 offsetof(struct d3d12_video_vp_layer_params, inter_pitch) == 344 &&
                 offsetof(struct d3d12_video_vp_layer_params, pad8) == 348,
              "d3d12_video_vp_layer_params must match vp_layer.comp");
static_assert(sizeof(struct d3d12_video_vp_layer_params) == 352,
              "d3d12_video_vp_layer_params must be 352 bytes");

/* 输出参数块：背景一趟、输出一趟（RGB 一趟或亮度、色度两趟）共用。目标矩形
 * 的尺寸就是中间缓冲的尺寸；两个平面各给原点：平面 1 的原点是目标矩形左、
 * 上边界的一半向下取整（origin0_x / 2、origin0_y / 2），由录制入口按这一口径
 * 填 origin1_x 与 origin1_y。色度一趟覆盖的样本数按目标矩形的右、下边界的一半
 * 向上取整算，见 d3d12_video_vp_chroma_groups。 */
struct d3d12_video_vp_output_params {
   uint32_t format;     /* 输出格式码 */
   uint32_t alpha_write; /* 1 写 alpha，0 保留输出面原来的 alpha（DESTINATION 与
                            SOURCE_STREAM 指定的那一路本帧没画时） */
   uint32_t origin0_x;  /* 目标矩形在平面 0 里的原点（像素） */
   uint32_t origin0_y;

   uint32_t width;      /* 目标矩形（中间缓冲）的宽高 */
   uint32_t height;
   float out_du;        /* 输出色度采样位置的偏移（纹理坐标） */
   float out_dv;

   uint64_t inter_addr;
   uint32_t inter_pitch;
   uint32_t pad0;

   uint64_t plane0_addr;
   uint32_t plane0_pitch;
   uint32_t pad1;

   uint64_t plane1_addr;
   uint32_t plane1_pitch;
   uint32_t pad2;

   uint32_t origin1_x;  /* 平面 1 的原点：origin0_x / 2，色度样本下标 */
   uint32_t origin1_y;  /* 平面 1 的原点：origin0_y / 2 */
   uint32_t pad3;
   uint32_t pad4;

   /* 背景色与 alpha（已按输出一侧换算成全范围 RGB，alpha 按填充模式填，
    * 见 d3d12_video_vp_state.cpp）；背景一趟整块写进中间缓冲。 */
   float background[4];

   float encode[12];    /* 编码半的三行 */
};

static_assert(offsetof(struct d3d12_video_vp_output_params, format) == 0 &&
                 offsetof(struct d3d12_video_vp_output_params, alpha_write) == 4 &&
                 offsetof(struct d3d12_video_vp_output_params, origin0_x) == 8 &&
                 offsetof(struct d3d12_video_vp_output_params, origin0_y) == 12 &&
                 offsetof(struct d3d12_video_vp_output_params, width) == 16 &&
                 offsetof(struct d3d12_video_vp_output_params, height) == 20 &&
                 offsetof(struct d3d12_video_vp_output_params, out_du) == 24 &&
                 offsetof(struct d3d12_video_vp_output_params, out_dv) == 28 &&
                 offsetof(struct d3d12_video_vp_output_params, inter_addr) == 32 &&
                 offsetof(struct d3d12_video_vp_output_params, inter_pitch) == 40 &&
                 offsetof(struct d3d12_video_vp_output_params, pad0) == 44 &&
                 offsetof(struct d3d12_video_vp_output_params, plane0_addr) == 48 &&
                 offsetof(struct d3d12_video_vp_output_params, plane0_pitch) == 56 &&
                 offsetof(struct d3d12_video_vp_output_params, pad1) == 60 &&
                 offsetof(struct d3d12_video_vp_output_params, plane1_addr) == 64 &&
                 offsetof(struct d3d12_video_vp_output_params, plane1_pitch) == 72 &&
                 offsetof(struct d3d12_video_vp_output_params, pad2) == 76 &&
                 offsetof(struct d3d12_video_vp_output_params, origin1_x) == 80 &&
                 offsetof(struct d3d12_video_vp_output_params, origin1_y) == 84 &&
                 offsetof(struct d3d12_video_vp_output_params, pad3) == 88 &&
                 offsetof(struct d3d12_video_vp_output_params, pad4) == 92 &&
                 offsetof(struct d3d12_video_vp_output_params, background) == 96 &&
                 offsetof(struct d3d12_video_vp_output_params, encode) == 112,
              "d3d12_video_vp_output_params must match vp_output.comp");
static_assert(sizeof(struct d3d12_video_vp_output_params) == 160,
              "d3d12_video_vp_output_params must be 160 bytes");

/* 一份着色器的工作组数：组 8×8，一个调用一个输出像素，x 维覆盖宽、y 维覆盖
 * 高。宽或高为 0 时两组都为 0。 */
static inline void
d3d12_video_vp_groups(uint32_t width, uint32_t height, uint32_t *groups_x,
                      uint32_t *groups_y)
{
   *groups_x = (width + 7u) / 8u;
   *groups_y = (height + 7u) / 8u;
}

/* 色度一趟的工作组数：4:2:0 的色度平面是半宽半高。目标矩形的左、上边界按半值
 * 向下取整，右、下边界按半值向上取整（边界是奇数时向外取整），样本数是两者的
 * 差；宽或高为 0 时两组都为 0。 */
static inline void
d3d12_video_vp_chroma_groups(uint32_t width, uint32_t height,
                             uint32_t origin0_x, uint32_t origin0_y,
                             uint32_t *groups_x, uint32_t *groups_y)
{
   uint32_t chroma_width = 0u;
   uint32_t chroma_height = 0u;

   if (width != 0u && height != 0u) {
      chroma_width = (origin0_x + width + 1u) / 2u - origin0_x / 2u;
      chroma_height = (origin0_y + height + 1u) / 2u - origin0_y / 2u;
   }
   d3d12_video_vp_groups(chroma_width, chroma_height, groups_x, groups_y);
}

/* ---- 打包与拆包的参照 ------------------------------------------------------ */

/* 定点样值的打包：全范围的分量按位宽取整，四舍五入（加半个最低位再向下取整）。
 * 与 vp_output.comp 的 pack_unorm 同式。 */
static inline uint32_t
d3d12_video_vp_pack_unorm(float value, uint32_t bits)
{
   float scale = (float)((1u << bits) - 1u);
   float clamped = value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);

   return (uint32_t)(clamped * scale + 0.5f);
}

/* R10G10B10A2 的打包：R 在第 0～9 位、G 在 10～19、B 在 20～29、A 在 30～31。 */
static inline uint32_t
d3d12_video_vp_pack_r10g10b10a2(float r, float g, float b, float a)
{
   return d3d12_video_vp_pack_unorm(r, 10u) |
          (d3d12_video_vp_pack_unorm(g, 10u) << 10u) |
          (d3d12_video_vp_pack_unorm(b, 10u) << 20u) |
          (d3d12_video_vp_pack_unorm(a, 2u) << 30u);
}

/* R10G10B10A2 的拆包：四个分量按各自的位宽取出，不换算成浮点。 */
static inline void
d3d12_video_vp_split_r10g10b10a2(uint32_t packed, uint32_t out[4])
{
   out[0] = packed & 0x3ffu;          /* r */
   out[1] = (packed >> 10u) & 0x3ffu; /* g */
   out[2] = (packed >> 20u) & 0x3ffu; /* b */
   out[3] = packed >> 30u;            /* a */
}

/* 半精度的打包：与 packHalf2x16 同式（四舍六入五成双）。只处理规格化数：下溢
 * 按 0、上溢按无穷；单测的取值都在规格化范围。 */
static inline uint16_t
d3d12_video_vp_half_bits(float value)
{
   uint32_t bits;
   uint32_t sign;
   uint32_t mantissa;
   uint32_t half;
   uint32_t rest;
   int32_t exponent;

   memcpy(&bits, &value, sizeof bits);
   sign = (bits >> 16u) & 0x8000u;
   exponent = (int32_t)((bits >> 23u) & 0xffu) - 127 + 15;
   mantissa = bits & 0x7fffffu;
   if (exponent <= 0)
      return (uint16_t)sign;
   if (exponent >= 0x1f)
      return (uint16_t)(sign | 0x7c00u);
   half = sign | ((uint32_t)exponent << 10u) | (mantissa >> 13u);
   rest = mantissa & 0x1fffu;
   if (rest > 0x1000u || (rest == 0x1000u && ((mantissa >> 13u) & 1u) != 0u))
      half++;
   return (uint16_t)half;
}

/* P010 的样本：10 位值左移 6 位放进 16 位的高位；拆包按右移 6 位。与
 * vp_layer.comp 的 p010_sample 同式。 */
static inline uint16_t
d3d12_video_vp_p010_bits(uint16_t value10)
{
   return (uint16_t)(value10 << 6u);
}

static inline uint16_t
d3d12_video_vp_p010_value(uint16_t sample16)
{
   return (uint16_t)(sample16 >> 6u);
}

/* AYUV 一个像素的内存字节（依次 V、U、Y、A）装成小端 32 位字，以及拆成 [0, 1]
 * 的 (Y, U, V, A) 四个分量：对应 R8G8B8A8_UNORM 视图的通道映射 V→R8、U→G8、
 * Y→B8、A→A8，即 B8(字节 2)→Y、G8(字节 1)→U、R8(字节 0)→V、A8(字节 3)→A。
 * 与 vp_layer.comp 的 VP_FMT_AYUV 分支同式。 */
static inline uint32_t
d3d12_video_vp_ayuv_word(const uint8_t bytes[4])
{
   return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8u) |
          ((uint32_t)bytes[2] << 16u) | ((uint32_t)bytes[3] << 24u);
}

static inline void
d3d12_video_vp_unpack_ayuv(uint32_t packed, float out[4])
{
   out[0] = (float)((packed >> 16u) & 0xffu) / 255.0f; /* Y = B8 */
   out[1] = (float)((packed >> 8u) & 0xffu) / 255.0f;  /* U = G8 */
   out[2] = (float)(packed & 0xffu) / 255.0f;          /* V = R8 */
   out[3] = (float)((packed >> 24u) & 0xffu) / 255.0f; /* A = A8 */
}

#endif /* D3D12_VIDEO_VP_RULES_H */
