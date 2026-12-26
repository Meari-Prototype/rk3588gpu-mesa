/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频处理器对象的三个设备视频表项（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 3 个入口：建参大小、建、拆；视频特性版本 37 以上另有两个入口收 _0106 版参数
 * （每路多一项 ConfigurationLUT）。建参核对与能力回答同一来源：格式表、颜色空间
 * 对照与滤镜范围都取公共层的 C 外壳（vcore_c.h），格式对、颜色空间与尺寸的判定
 * 由 d3d12_video_caps.c 的 d3d12_video_process_pair_check 给出，PROCESS_SUPPORT
 * 的回答与这里调同一个函数。核对次序与原因短词在 d3d12_video_vp_rules.h：
 *   1. 节点号只收 0 与 1（本设备只有节点 0）；
 *   2. 不收受保护会话（本驱动不报受保护会话）；
 *   3. 输入 1～能力回答的最大路数，且描述数组非空；
 *   4. 输出：立体为假、alpha 填充四种之一、SOURCE_STREAM 时流号小于路数；
 *   5. 版本 37 以上每路的查找表配置（d3d12_video_vp_lut_stream_check）：
 *      CUSTOM 的流必须开 ENABLE 且配置有效，其余流必须不带任何位。CUSTOM 的流
 *      在格式对判定里以 ColorSpace3DLUTOutput 为输入颜色空间、以 Format3DLUT
 *      为输入格式，该空间是 YCbCr 时输入格式取 AYUV（d3d12video.h 的查找表：定义了
 *      颜色空间的流走既有的颜色管线，不走复合级）；
 *   6. 每路：格式对（共用判定）、立体 NONE、去隔行只含 BOB、滤镜只含四项、
 *      亮度键关、参考帧个数为 0、自动处理关。
 * 场类型在每帧的输入参数里，建处理器时不核。第一处不合即停：返回 E_INVALIDARG
 * 并写一行原因，同一原因只写第一次。
 *
 * 私有区：对象头、8 份输入描述的副本与 8 份查找表配置，一次给足（与
 * PROCESSOR_SIZE 能力的 0 常量一致：处理器只存描述，每帧的参数在录制时换算）。
 *
 * 文档：VID-D12V
 */

#include "d3d12_video_vp.h"

#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_queue_rules.h"
#include "d3d12_video_rules.h"
#include "d3d12_vp_hw.h"

#include "rockchip/vcore/vcore_c.h"

#include <stdio.h>
#include <string.h>

/* 规则头的枚举取值与 WDK 头同值：规则头不包含 DDI 头，取值在这里由编译期核对
 * （与 d3d12_video_dec.c 对解码状态取值的核对同一写法）。 */
_Static_assert((unsigned)D3D12_VIDEO_VP_STEREO_MONO ==
                  (unsigned)D3D12DDI_VIDEO_FRAME_STEREO_FORMAT_0020_MONO,
               "video processor stereo NONE matches the DDI constant");
_Static_assert((unsigned)D3D12_VIDEO_VP_ALPHA_FILL_SOURCE_STREAM ==
                  (unsigned)
                     D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_SOURCE_STREAM,
               "video processor alpha fill SOURCE_STREAM matches the DDI "
               "constant");
_Static_assert((unsigned)D3D12_VIDEO_VP_ALPHA_FILL_MAX ==
                  (unsigned)
                     D3D12DDI_VIDEO_PROCESS_ALPHA_FILL_MODE_0020_SOURCE_STREAM +
                     1u,
               "video processor alpha fill modes 0 to 3");
_Static_assert((unsigned)D3D12_VIDEO_VP_DEINTERLACE_BOB ==
                  (unsigned)D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_BOB,
               "video processor deinterlace BOB matches the DDI constant");
_Static_assert((unsigned)D3D12_VIDEO_VP_DEINTERLACE_CUSTOM ==
                  (unsigned)D3D12DDI_VIDEO_PROCESS_DEINTERLACE_FLAG_0020_CUSTOM,
               "video processor deinterlace CUSTOM matches the DDI constant");
_Static_assert((unsigned)D3D12_VIDEO_VP_FILTER_SUPPORTED_FLAGS ==
                  ((unsigned)D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_BRIGHTNESS |
                   (unsigned)D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_CONTRAST |
                   (unsigned)D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_HUE |
                   (unsigned)D3D12DDI_VIDEO_PROCESS_FILTER_FLAG_0020_SATURATION),
               "video processor filter flags match the four DDI constants");

/* 查找表规则头（d3d12_video_lut_rules.h）的常量与 [H28] 的枚举逐项同值：规则头
 * 不包含 DDI 头，取值在这里由编译期核对。格式码另由 d3d12_video_lut_fmt_code
 * 取 d3d12_video_vp_fmt，DXGI 值同样在这里核。 */
_Static_assert(D3D12_VIDEO_LUT_CUSTOM_COLOR_SPACE ==
                  (uint32_t)DXGI_COLOR_SPACE_CUSTOM,
               "LUT custom color space matches DXGI_COLOR_SPACE_CUSTOM");
_Static_assert(D3D12_VIDEO_LUT_FORMAT_R16G16B16A16_FLOAT ==
                  (uint32_t)DXGI_FORMAT_R16G16B16A16_FLOAT &&
                  D3D12_VIDEO_LUT_FORMAT_R10G10B10A2_UNORM ==
                     (uint32_t)DXGI_FORMAT_R10G10B10A2_UNORM &&
                  D3D12_VIDEO_LUT_FORMAT_R8G8B8A8_UNORM ==
                     (uint32_t)DXGI_FORMAT_R8G8B8A8_UNORM &&
                  D3D12_VIDEO_LUT_FORMAT_R16_FLOAT ==
                     (uint32_t)DXGI_FORMAT_R16_FLOAT &&
                  D3D12_VIDEO_LUT_FORMAT_B8G8R8A8_UNORM ==
                     (uint32_t)DXGI_FORMAT_B8G8R8A8_UNORM &&
                  D3D12_VIDEO_LUT_FORMAT_B8G8R8X8_UNORM ==
                     (uint32_t)DXGI_FORMAT_B8G8R8X8_UNORM,
               "LUT table formats match the DXGI formats");
_Static_assert(D3D12_VIDEO_LUT_CONFIG_ENABLE ==
                  (uint32_t)D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_FLAG_0111_0_ENABLE,
               "LUT configuration ENABLE matches the DDI flag");
_Static_assert(D3D12_VIDEO_LUT_DIMENSION_17 ==
                     (uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_17x17x17 &&
                  D3D12_VIDEO_LUT_DIMENSION_33 ==
                     (uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_33x33x33 &&
                  D3D12_VIDEO_LUT_DIMENSION_45 ==
                     (uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_45x45x45 &&
                  D3D12_VIDEO_LUT_DIMENSION_65 ==
                     (uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_0106_65x65x65,
               "LUT 3D table dimensions match the DDI enumeration");
_Static_assert(D3D12_VIDEO_LUT_MODE_TRILINEAR ==
                     (uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106_TRILINEAR &&
                  D3D12_VIDEO_LUT_MODE_TETRAHEDRAL ==
                     (uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_0106_TETRAHEDRAL,
               "LUT 3D interpolation modes match the DDI enumeration");
_Static_assert(D3D12_VIDEO_LUT_SUPPORT_SUPPORTED ==
                     (uint32_t)D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAG_0111_0_SUPPORTED &&
                  D3D12_VIDEO_LUT_SUPPORT_1D_SPACING_CURVE ==
                     (uint32_t)D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAG_0111_0_1DLUT_SPACING_CURVE &&
                  D3D12_VIDEO_LUT_SUPPORT_1D_NON_MONOTONIC ==
                     (uint32_t)D3D12DDI_VIDEO_PROCESS_LUT_SUPPORT_FLAG_0113_0_1DLUT_NON_MONOTONICALLY_INCREASING_CURVE,
               "LUT support flags match the DDI flags");
_Static_assert(D3D12_VIDEO_LUT_INTERP_FLAGS ==
                  ((uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_SUPPORT_FLAG_0106_TRILINEAR |
                   (uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_INTERPOLATION_MODE_SUPPORT_FLAG_0106_TETRAHEDRAL),
               "LUT interpolation support bits match the DDI flags");
_Static_assert(D3D12_VIDEO_LUT_DIM_FLAGS ==
                  ((uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_SUPPORT_FLAG_0106_17x17x17 |
                   (uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_SUPPORT_FLAG_0106_33x33x33 |
                   (uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_SUPPORT_FLAG_0106_45x45x45 |
                   (uint32_t)D3D12DDI_VIDEO_PROCESS_3DLUT_TABLE_DIMENSION_SUPPORT_FLAG_0106_65x65x65),
               "LUT dimension support bits match the DDI flags");
_Static_assert(D3D12_VIDEO_LUT_RESOURCE_FLAG_3D ==
                     (uint32_t)D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_3DLUT_ONLY &&
                  D3D12_VIDEO_LUT_RESOURCE_FLAG_1D ==
                     (uint32_t)D3D12DDI_RESOURCE_FLAG_0106_VIDEO_PROCESS_1DLUT_ONLY,
               "LUT resource flags match the DDI resource flags");

/* _0106 版的建立参数与输入描述在 _0043 版之上只多出表尾的 ConfigurationLUT：
 * 下面建 _0106 入口时按前缀复制 0043 版，字段偏移在这里由编译期核对。 */
#define VP_0106_ARG_FIELD(field)                                             \
   _Static_assert(                                                           \
      offsetof(D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106, field) ==            \
         offsetof(D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0072, field),           \
      "the 0106 processor description must keep the 0072 prefix: " #field)

VP_0106_ARG_FIELD(NodeMask);
VP_0106_ARG_FIELD(OutputStream);
VP_0106_ARG_FIELD(pInputStreams);
VP_0106_ARG_FIELD(NumInputStreams);
VP_0106_ARG_FIELD(hDrvProtectedResourceSession);

#undef VP_0106_ARG_FIELD

#define VP_0106_STREAM_FIELD(field)                                          \
   _Static_assert(                                                           \
      offsetof(D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106, field) ==    \
         offsetof(D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043, field),   \
      "the 0106 input stream description must keep the 0043 prefix: " #field)

VP_0106_STREAM_FIELD(Format);
VP_0106_STREAM_FIELD(ColorSpace);
VP_0106_STREAM_FIELD(SourceSizeRange);
VP_0106_STREAM_FIELD(DestinationSizeRange);
VP_0106_STREAM_FIELD(FilterFlags);
VP_0106_STREAM_FIELD(StereoFormat);
VP_0106_STREAM_FIELD(DeinterlaceMode);
VP_0106_STREAM_FIELD(LumaKey);
VP_0106_STREAM_FIELD(NumPastFrames);
VP_0106_STREAM_FIELD(NumFutureFrames);
VP_0106_STREAM_FIELD(EnableAutoProcessing);

_Static_assert(sizeof(D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043) <=
                  offsetof(D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0106,
                           ConfigurationLUT),
               "the 0043 input stream description must fit before "
               "ConfigurationLUT of the 0106 description");

#undef VP_0106_STREAM_FIELD

/* 一路输入描述填进核对用的视图。 */
static void
vp_stream_view(const D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 *desc,
               struct d3d12_video_vp_stream_view *view)
{
   memset(view, 0, sizeof *view);
   view->format = (uint32_t)desc->Format;
   view->color_space = (uint32_t)desc->ColorSpace;
   d3d12_video_vp_stream_size(desc->SourceSizeRange.MaxWidth,
                              desc->SourceSizeRange.MaxHeight,
                              desc->DestinationSizeRange.MaxWidth,
                              desc->DestinationSizeRange.MaxHeight,
                              &view->max_width, &view->max_height);
   view->stereo = (uint32_t)desc->StereoFormat;
   view->deinterlace = (uint32_t)desc->DeinterlaceMode;
   view->filter_flags = (uint32_t)desc->FilterFlags;
   view->luma_key = desc->LumaKey.Enable != FALSE;
   view->past_frames = desc->NumPastFrames;
   view->future_frames = desc->NumFutureFrames;
   view->auto_processing = desc->EnableAutoProcessing != FALSE;
}

/* 拒绝行：入口名、原因短词、字段取值与流号。同一个原因（key）只写第一次，此后
 * 只计数。field 与 key 通常相同；格式对的拒绝 field 为 "pair"，key 是共用判定
 * 给出的原因。 */
static void
vp_reject(const char *field, const char *key, const char *value,
          const char *stream)
{
   d3d12_log_once("pfnCreateVideoProcessor", key,
                  "pfnCreateVideoProcessor: reject field=%s value=%s "
                  "stream=%s, return E_INVALIDARG (0x80070057)",
                  field, value, stream);
}

/* 拒绝的取值文字：按原因短词取那个字段的取值。 */
static void
vp_reject_value(const char *why, const struct d3d12_video_vp_output_view *out,
                const struct d3d12_video_vp_stream_view *stream, char *buf,
                size_t cap)
{
   if (why == NULL) {
      snprintf(buf, cap, "%s", "0");
   } else if (strcmp(why, D3D12_VIDEO_VP_WHY_STEREO) == 0) {
      /* 输出与每路的立体都在这一支：调用方按哪一侧填了 view。 */
      snprintf(buf, cap, "%u", out != NULL ? out->stereo : stream->stereo);
   } else if (strcmp(why, D3D12_VIDEO_VP_WHY_ALPHA_FILL) == 0) {
      snprintf(buf, cap, "%u", out->alpha_fill);
   } else if (strcmp(why, D3D12_VIDEO_VP_WHY_ALPHA_STREAM) == 0) {
      snprintf(buf, cap, "%u", out->alpha_stream);
   } else if (strcmp(why, D3D12_VIDEO_VP_WHY_DEINTERLACE) == 0) {
      snprintf(buf, cap, "0x%x", (unsigned)stream->deinterlace);
   } else if (strcmp(why, D3D12_VIDEO_VP_WHY_FILTER) == 0) {
      snprintf(buf, cap, "0x%x", (unsigned)stream->filter_flags);
   } else if (strcmp(why, D3D12_VIDEO_VP_WHY_LUMA_KEY) == 0) {
      snprintf(buf, cap, "%s", "1");
   } else if (strcmp(why, D3D12_VIDEO_VP_WHY_REFERENCE_FRAMES) == 0) {
      snprintf(buf, cap, "past=%u future=%u", stream->past_frames,
               stream->future_frames);
   } else if (strcmp(why, D3D12_VIDEO_VP_WHY_AUTO_PROCESSING) == 0) {
      snprintf(buf, cap, "%s", "1");
   } else {
      snprintf(buf, cap, "%s", why);
   }
}

/* ---- 查找表配置的核对 -------------------------------------------------------- */

void
d3d12_video_vp_lut_view(struct d3d12_video_lut_config_view *view,
                        const D3D12DDI_VIDEO_PROCESS_LUT_TRANSFORM_CONFIGURATION_0111_0
                           *lut)
{
   view->ConfigFlags = (uint32_t)lut->ConfigFlags;
   view->UpsampledChromaInput = (uint32_t)lut->UpsampledChromaInput;
   view->Format1DLUT = (uint32_t)lut->Format1DLUT;
   view->Format3DLUT = (uint32_t)lut->Format3DLUT;
   view->ColorSpace3DLUTOutput = (uint32_t)lut->ColorSpace3DLUTOutput;
   view->Interpolation3DLUT = (uint32_t)lut->Interpolation3DLUT;
   view->Dimension3DLUT = (uint32_t)lut->Dimension3DLUT;
}

/* 复合级之后的一路在共用判定里的输入一侧。表的格式都是 RGB，颜色空间是 YCbCr
 * 时若仍按表的格式判会被判成类型不符，因此输入格式换成 AYUV；其余情况输入格式
 * 原样取表的格式，颜色空间一律取三维表的输出空间。 */
void
d3d12_video_lut_pair_input(uint32_t format3d, uint32_t color_space3d_out,
                           uint32_t *in_format, uint32_t *in_color_space)
{
   struct VcoreCColorSpace cs;

   vcore_c_vp_map_dxgi_color_space(color_space3d_out, &cs);
   *in_format = cs.is_yuv ? (uint32_t)DXGI_FORMAT_AYUV : format3d;
   *in_color_space = color_space3d_out;
}

/* 配置核对拒绝的原因短词对应的取值文字：写那一项的取值，供拒绝行使用。 */
static void
vp_lut_why_value(const char *why, const struct d3d12_video_lut_config_view *lut,
                 char *buf, size_t cap)
{
   if (why != NULL && strcmp(why, D3D12_VIDEO_LUT_WHY_FORMAT_1D) == 0) {
      snprintf(buf, cap, "%u", (unsigned)lut->Format1DLUT);
   } else if (why != NULL && strcmp(why, D3D12_VIDEO_LUT_WHY_FORMAT_3D) == 0) {
      snprintf(buf, cap, "%u", (unsigned)lut->Format3DLUT);
   } else if (why != NULL && strcmp(why, D3D12_VIDEO_LUT_WHY_INTERP) == 0) {
      snprintf(buf, cap, "%u", (unsigned)lut->Interpolation3DLUT);
   } else if (why != NULL && strcmp(why, D3D12_VIDEO_LUT_WHY_DIMENSION) == 0) {
      snprintf(buf, cap, "%u", (unsigned)lut->Dimension3DLUT);
   } else {
      snprintf(buf, cap, "0x%x", (unsigned)lut->ConfigFlags);
   }
}

int
d3d12_video_vp_lut_stream_check(uint32_t color_space,
                                const struct d3d12_video_lut_config_view *lut,
                                const char **why, char *value,
                                size_t value_size)
{
   *why = NULL;
   value[0] = '\0';
   if (color_space == D3D12_VIDEO_LUT_CUSTOM_COLOR_SPACE) {
      /* 输入的颜色空间是 CUSTOM 时只有复合级一条路：没有开 ENABLE 就是这个
       * 颜色空间不能处理，原因写 color-space；开了之后逐项核配置。 */
      if ((lut->ConfigFlags & D3D12_VIDEO_LUT_CONFIG_ENABLE) == 0u) {
         *why = "color-space";
         snprintf(value, value_size, "0x%x ConfigFlags=0x%x",
                  (unsigned)color_space, (unsigned)lut->ConfigFlags);
         return 0;
      }
      if (!d3d12_video_lut_config_check(lut, why)) {
         vp_lut_why_value(*why, lut, value, value_size);
         return 0;
      }
      return 1;
   }
   /* 颜色空间已定义时走既有的颜色管线，查找表一项必须全 0（d3d12video.h 的查找表：
    * with a well defined color space stream input, legacy CSC path is used）。 */
   if (lut->ConfigFlags != 0u) {
      *why = D3D12_VIDEO_LUT_WHY_FLAGS;
      snprintf(value, value_size, "0x%x", (unsigned)lut->ConfigFlags);
      return 0;
   }
   return 1;
}

/* ---- 3 个入口 --------------------------------------------------------------- */

SIZE_T APIENTRY
d3d12_video_vp_calc_private_size(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0072 *pArgs)
{
   (void)hDrvDevice;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null processor desc",
                     "pfnCalcPrivateVideoProcessorSize: invalid argument: "
                     "pArgs is NULL, return 0");
      return 0;
   }
   return sizeof(struct d3d12_video_processor);
}

SIZE_T APIENTRY
d3d12_video_vp_calc_private_size_0106(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 *pArgs)
{
   (void)hDrvDevice;

   if (pArgs == NULL)
      return d3d12_video_vp_calc_private_size(hDrvDevice, NULL);
   /* 私有大小装不下错误码：路数与查找表配置在建立入口与 PROCESSOR_SIZE2 的回答
    * 里核。每路的查找表配置也放进对象，大小因此与版本 30 相同、一次给足。 */
   return sizeof(struct d3d12_video_processor);
}

/* 建处理器的公共核对与构造（_0072 与 _0106 两个入口走这一段）。luts 为 NULL 表示
 * 描述没有查找表一项（版本 30 的 _0072）；非空时与 streams 一一对应。 */
static HRESULT
vp_create_checked(D3D12DDI_HDEVICE hDrvDevice, uint32_t node_mask,
                  const D3D12DDI_VIDEO_PROCESS_OUTPUT_STREAM_DESC_0032 *output,
                  const D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 *streams,
                  const struct d3d12_video_lut_config_view *luts,
                  uint32_t stream_count,
                  D3D12DDI_HPROTECTEDRESOURCESESSION_0030 session,
                  D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor)
{
   const struct d3d12_video_facts *facts;
   struct d3d12_device *dev = (struct d3d12_device *)hDrvDevice.pDrvPrivate;
   struct VcoreCVpCaps caps;
   struct d3d12_video_vp_output_view out;
   struct d3d12_video_vp_stream_view stream;
   struct d3d12_video_processor *proc;
   const char *why = NULL;
   char value[192];
   char stream_text[16];
   uint32_t out_format;
   uint32_t out_color_space;
   uint32_t i;
   uint32_t max_streams;
   int iep2_available;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateVideoProcessor: invalid argument: hDevice is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hDrvVideoProcessor.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null processor private memory",
                     "pfnCreateVideoProcessor: invalid argument: "
                     "hDrvVideoProcessor.pDrvPrivate is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   facts =
      dev->adapter != NULL ? d3d12_adapter_video_facts(dev->adapter) : NULL;
   iep2_available = d3d12_vp_hw_available(facts, D3D12_VIDEO_UNIT_IEP2) ? 1 : 0;
   /* 上限取能力回答（与 PROCESS_MAX_INPUT_STREAMS 同一来源），并收口到私有区
    * 能放的份数：取两者的小者，拷贝不越过对象。 */
   vcore_c_vp_get_caps(&caps);
   max_streams = caps.max_input_streams < D3D12_VIDEO_VP_MAX_STREAMS
                    ? caps.max_input_streams
                    : D3D12_VIDEO_VP_MAX_STREAMS;

   if (node_mask != 0 && node_mask != 1) {
      snprintf(value, sizeof value, "%u", node_mask);
      vp_reject(D3D12_VIDEO_VP_WHY_NODE_MASK,
                D3D12_VIDEO_VP_WHY_NODE_MASK, value, "none");
      return E_INVALIDARG;
   }
   if (session.pDrvPrivate != NULL) {
      vp_reject(D3D12_VIDEO_VP_WHY_PROTECTED_SESSION,
                D3D12_VIDEO_VP_WHY_PROTECTED_SESSION, "1", "none");
      return E_INVALIDARG;
   }
   /* 第 3 步：输入路数 1～能力回答的上限，描述数组非空。两者任一不合即停，
    * 原因同为 stream-count。 */
   if (!d3d12_video_vp_check_stream_count(stream_count, max_streams, &why) ||
       streams == NULL) {
      if (why == NULL)
         snprintf(value, sizeof value, "%s", "null");
      else
         snprintf(value, sizeof value, "%u", stream_count);
      vp_reject(D3D12_VIDEO_VP_WHY_STREAM_COUNT,
                D3D12_VIDEO_VP_WHY_STREAM_COUNT, value, "none");
      return E_INVALIDARG;
   }

   memset(&out, 0, sizeof out);
   out.stereo = output->EnableStereo != FALSE ? 1u : 0u;
   out.alpha_fill = (uint32_t)output->AlphaFillMode;
   out.alpha_stream = output->AlphaFillModeSourceStreamIndex;
   if (!d3d12_video_vp_check_output(&out, stream_count, &why)) {
      vp_reject_value(why, &out, NULL, value, sizeof value);
      vp_reject(why, why, value, "output");
      return E_INVALIDARG;
   }

   out_format = (uint32_t)output->Format;
   out_color_space = (uint32_t)output->ColorSpace;
   for (i = 0; i < stream_count; ++i) {
      const struct d3d12_video_lut_config_view *lut =
         luts != NULL ? &luts[i] : NULL;
      uint32_t pair_format;
      uint32_t pair_color_space;

      vp_stream_view(&streams[i], &stream);
      snprintf(stream_text, sizeof stream_text, "%u", i);
      /* 版本 37 以上先核这一路的查找表配置与颜色空间是否相合：CUSTOM 的流必须
       * 开 ENABLE 且配置有效，其余流必须不带任何位。放在格式对之前，CUSTOM 而
       * 没开 ENABLE 时才按 color-space 拒绝，不会被代入的 Format3DLUT（还是 0）
       * 先报成 input-format。 */
      if (lut != NULL &&
          !d3d12_video_vp_lut_stream_check(stream.color_space, lut, &why,
                                           value, sizeof value)) {
         vp_reject(why, why, value, stream_text);
         return E_INVALIDARG;
      }
      pair_format = stream.format;
      pair_color_space = stream.color_space;
      if (lut != NULL &&
          pair_color_space == D3D12_VIDEO_LUT_CUSTOM_COLOR_SPACE) {
         /* 颜色空间是 CUSTOM 时输入一侧取复合级之后的值：颜色空间
          * ColorSpace3DLUTOutput、格式 Format3DLUT（该空间是 YCbCr 时取 AYUV
          * 判类型，表的格式都是 RGB）。 */
         d3d12_video_lut_pair_input(lut->Format3DLUT, lut->ColorSpace3DLUTOutput,
                                    &pair_format, &pair_color_space);
      }
      /* 格式对：与 PROCESS_SUPPORT 同一个判定。立体在每一路单独核（这一支传
       * 0，拒绝行写 field=stereo），共用判定里的立体一支供能力回答使用。 */
      if (!d3d12_video_process_pair_check(
             pair_format, pair_color_space, out_format, out_color_space,
             stream.max_width, stream.max_height, 0, &why)) {
         snprintf(value, sizeof value, "%s in=%u/%u out=%u/%u %ux%u", why,
                  pair_format, pair_color_space, out_format, out_color_space,
                  stream.max_width, stream.max_height);
         vp_reject(D3D12_VIDEO_VP_WHY_PAIR, why, value, stream_text);
         return E_INVALIDARG;
      }
      {
         /* 只有 IEP2 可用、输入流格式为 NV12 且源尺寸上限不超过 1920x1088 时
          * 允许 CUSTOM 去隔行（与 PROCESS_SUPPORT / PROCESS_SUPPORT1 同一门限）；
          * 否则仅允许 BOB。 */
         uint32_t deint_allowed = D3D12_VIDEO_VP_DEINTERLACE_BOB;

         if (iep2_available && streams[i].Format == DXGI_FORMAT_NV12 &&
             streams[i].SourceSizeRange.MaxWidth <= 1920u &&
             streams[i].SourceSizeRange.MaxHeight <= 1088u) {
            deint_allowed |= D3D12_VIDEO_VP_DEINTERLACE_CUSTOM;
         }
         if (!d3d12_video_vp_check_stream_deint(&stream, deint_allowed,
                                                &why)) {
            vp_reject_value(why, NULL, &stream, value, sizeof value);
            vp_reject(why, why, value, stream_text);
            return E_INVALIDARG;
         }
      }
   }

   proc = (struct d3d12_video_processor *)hDrvVideoProcessor.pDrvPrivate;
   memset(proc, 0, sizeof *proc);
   proc->magic = D3D12_VIDEO_PROCESSOR_MAGIC;
   proc->stream_count = stream_count;
   proc->output = *output;
   memcpy(proc->streams, streams, (size_t)stream_count * sizeof proc->streams[0]);
   if (luts != NULL)
      memcpy(proc->lut, luts, (size_t)stream_count * sizeof proc->lut[0]);

   d3d12_log("pfnCreateVideoProcessor: processor %p created: streams=%u "
             "out=%u/%u alpha-fill=%u",
             (void *)proc, proc->stream_count, (unsigned)proc->output.Format,
             (unsigned)proc->output.ColorSpace,
             (unsigned)proc->output.AlphaFillMode);
   return S_OK;
}

HRESULT APIENTRY
d3d12_video_vp_create(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0072 *pArgs,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor)
{
   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null processor desc",
                     "pfnCreateVideoProcessor: invalid argument: pArgs is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   return vp_create_checked(hDrvDevice, pArgs->NodeMask, &pArgs->OutputStream,
                            pArgs->pInputStreams, NULL, pArgs->NumInputStreams,
                            pArgs->hDrvProtectedResourceSession,
                            hDrvVideoProcessor);
}

HRESULT APIENTRY
d3d12_video_vp_create_0106(
   D3D12DDI_HDEVICE hDrvDevice,
   const D3D12DDIARG_CREATE_VIDEO_PROCESSOR_0106 *pArgs,
   D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor)
{
   D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043
      streams[D3D12_VIDEO_VP_MAX_STREAMS];
   struct d3d12_video_lut_config_view luts[D3D12_VIDEO_VP_MAX_STREAMS];
   uint32_t i;
   uint32_t n;
   HRESULT hr;

   if (pArgs == NULL)
      return d3d12_video_vp_create(hDrvDevice, NULL, hDrvVideoProcessor);
   if (pArgs->pInputStreams != NULL) {
      n = pArgs->NumInputStreams < D3D12_VIDEO_VP_MAX_STREAMS
             ? pArgs->NumInputStreams
             : D3D12_VIDEO_VP_MAX_STREAMS;
      for (i = 0; i < n; i++) {
         /* 0043 版的前缀与 ConfigurationLUT 分开取：前缀给公共核对，配置单独
          * 存进对象（前缀关系由上面的编译期断言核对）。 */
         memset(&streams[i], 0, sizeof streams[i]);
         memcpy(&streams[i], &pArgs->pInputStreams[i], sizeof streams[i]);
         d3d12_video_vp_lut_view(&luts[i],
                                 &pArgs->pInputStreams[i].ConfigurationLUT);
      }
   }
   hr = vp_create_checked(
      hDrvDevice, pArgs->NodeMask, &pArgs->OutputStream,
      pArgs->pInputStreams != NULL ? streams : NULL,
      pArgs->pInputStreams != NULL ? luts : NULL, pArgs->NumInputStreams,
      pArgs->hDrvProtectedResourceSession, hDrvVideoProcessor);
   if (hr != S_OK && hDrvVideoProcessor.pDrvPrivate != NULL) {
      /* 运行时在建失败后调 pfnDestroyVideoProcessor：清零私有区，零魔数让它
       * 什么也不做（与编码器堆入口的失败路径同一口径）。 */
      memset(hDrvVideoProcessor.pDrvPrivate, 0,
             sizeof(struct d3d12_video_processor));
   }
   return hr;
}

void APIENTRY
d3d12_video_vp_destroy(D3D12DDI_HDEVICE hDrvDevice,
                       D3D12DDI_HVIDEOPROCESSOR_0020 hDrvVideoProcessor)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDrvDevice.pDrvPrivate;
   struct d3d12_video_processor *proc;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyVideoProcessor: invalid argument: hDevice is "
                     "NULL, the processor is not destroyed");
      return;
   }
   if (hDrvVideoProcessor.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null processor private memory",
                     "pfnDestroyVideoProcessor: invalid argument: "
                     "hDrvVideoProcessor.pDrvPrivate is NULL, the processor is "
                     "not destroyed");
      return;
   }
   proc = (struct d3d12_video_processor *)hDrvVideoProcessor.pDrvPrivate;
   if (proc->magic != D3D12_VIDEO_PROCESSOR_MAGIC) {
      D3D12_LOG_ONCE("processor not created",
                     "pfnDestroyVideoProcessor: processor %p was not created "
                     "(magic 0x%08x), the processor is not destroyed",
                     (void *)proc, proc->magic);
      return;
   }

   /* IEP2 流会话经视频子表的 iep2_proc_destroy 拆（实现在 PanVK 一侧的库里）；
    * 表项为空（不带 PanVK 的档）时没有会话可拆。 */
   if (dev->backend != NULL && dev->backend->video != NULL &&
       dev->backend->video->iep2_proc_destroy != NULL)
      dev->backend->video->iep2_proc_destroy(proc);

   d3d12_log("pfnDestroyVideoProcessor: processor %p destroyed: streams=%u",
             (void *)proc, proc->stream_count);
   proc->magic = 0;
}
