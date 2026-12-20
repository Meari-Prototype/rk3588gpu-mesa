/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoProcessor.cpp --
 *    D3D11 视频处理器的枚举器与能力入口。
 *
 *    内容：建与拆视频处理器枚举器；按格式查输入输出支持；报设备能力、速率
 *    转换能力与滤镜范围；自定义速率（本驱动没有）；2.0 的格式转换核对与行为
 *    提示。处理器对象的建与拆、输出与每路输入的状态入口也在这里：状态入口
 *    只把值记进 VideoProcessorState.h 的结构并核对入参，绘制在
 *    VideoProcessorBlt.cpp 与公共层 VideoCoreVp.cpp 里。输入输出视图也在本文件
 *    后段：输入视图建三个分量的采样视图，输出视图给每个平面建渲染目标面；
 *    这些 pipe 对象按资源当前身份缓存，绘制取用前检查并在身份变化时重建。
 *
 *    几处口径：
 *      - 取值与判定一律取 VideoProcessorState.h（格式表与支持位、能力结构、
 *        速率转换、滤镜范围、颜色空间转换的核对），本文件只做参数核对、结构
 *        填写与日志，不另写第二份表。
 *      - 枚举器只保存运行时给的内容描述：CalcPrivateVideoProcessorEnumSize 回
 *        这块私有区的大小，CreateVideoProcessorEnum 把核对过的描述写进来。
 *        处理器对象与输入输出视图从它取输入输出的格式、尺寸、帧率与用法。
 *      - 拒绝写对象、字段与取值；同一原因只在首次与采样点写出
 *        （d3d10umd_log_slot）。无返回值的入口用 pfnSetErrorCb 交 E_INVALIDARG。
 *      - 软件屏不建 VideoDevice、拿不到视频函数表，走不到这些入口；这里对
 *        设备上缺 VideoDevice 的情形仍写一行原因并拒绝。
 *      - 程序输出的字符串用英文（开发板经 ssh 取回）。
 *
 *    原型逐参数对照 WDK 头 d3d10umddi.h 的视频处理器 typedef；能力、速率转换、
 *    滤镜范围、自定义速率与内容描述的结构对照同头的 D3D11_1DDI_*；DXGI 格式
 *    与色彩空间的原值对照 SDK 头的 dxgiformat.h 与 d3dukmdt.h。下面这组
 *    static_assert 在编译期核对这些值与布局。
 * 文档：VID-D11V-VP
 */

#include "State.h"
#include "Debug.h"
#include "Video.h"
#include "VideoCaps.h"
#include "VideoProcessorState.h"
#include "VideoCoreVp.h"

#include "util/u_inlines.h"
#include "util/u_sampler.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

using namespace d3d10umd_vidvp;

/* 设备的视频读数初始化（VideoCaps.cpp 的 InitPlanFor 的导出入口，声明方式同
 * VideoDecoder.cpp）：读三项开关、0xE08 并写一次汇总行。创建视频处理器时补一次，
 * 使只做视频处理、从不查解码 profile 的进程也读 `VideoVpHw` 与节点状态。 */
bool VideoCapsPlanFor(VideoDevice *vid, d3d10umd_vidcaps::ProfilePlan *out);

/* 视频设备丢失的上报口（VideoSubmit.cpp 的 submit_lost_report），声明方式同
 * VideoDecoder.cpp 与 VideoProcessorBlt.cpp：拆处理器时销毁 IEP2 会话要用它。 */
VideoCoreLostSink VideoSubmitLostSink(Device *pDevice);

/* ---- 与 DDI、SDK 头的编译期核对 ---- */

/* 能力结构：九个 UINT，次序与 VideoProcessorState.h 的 Caps 相同。 */
static_assert(sizeof(D3D11_1DDI_VIDEO_PROCESSOR_CAPS) == 9 * sizeof(UINT),
              "video processor caps: nine UINT members");
static_assert(offsetof(D3D11_1DDI_VIDEO_PROCESSOR_CAPS, DeviceCaps) == 0,
              "video processor caps: DeviceCaps first");
static_assert(offsetof(D3D11_1DDI_VIDEO_PROCESSOR_CAPS, MaxInputStreams) == 7 * sizeof(UINT),
              "video processor caps: MaxInputStreams seventh");
static_assert(offsetof(D3D11_1DDI_VIDEO_PROCESSOR_CAPS, MaxStreamStates) == 8 * sizeof(UINT),
              "video processor caps: MaxStreamStates eighth");

/* 速率转换能力：五个 UINT。 */
static_assert(sizeof(D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS) == 5 * sizeof(UINT),
              "rate conversion caps: five UINT members");
static_assert(offsetof(D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS, CustomRateCount) ==
              4 * sizeof(UINT),
              "rate conversion caps: CustomRateCount fifth");

/* 自定义速率：一个 DXGI_RATIONAL 加三个 UINT（BOOL 占一个 UINT）。 */
static_assert(sizeof(D3D11_1DDI_VIDEO_PROCESSOR_CUSTOM_RATE) == sizeof(DXGI_RATIONAL) + 3 * sizeof(UINT),
              "custom rate: rational plus three UINT members");
static_assert(offsetof(D3D11_1DDI_VIDEO_PROCESSOR_CUSTOM_RATE, OutputFrames) ==
              sizeof(DXGI_RATIONAL),
              "custom rate: OutputFrames after the rational");

/* 滤镜范围：三个 int 加一个 float。 */
static_assert(sizeof(D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE) == 3 * sizeof(int) + sizeof(float),
              "filter range: three int members and a float");
static_assert(offsetof(D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE, Multiplier) == 3 * sizeof(int),
              "filter range: Multiplier last");

/* 内容描述：帧格式、两个帧率、四个边长与用法；枚举器的入参就是它。 */
static_assert(sizeof(D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC) ==
              4 * sizeof(UINT) + 2 * sizeof(DXGI_RATIONAL) + 2 * sizeof(UINT),
              "content desc: frame format, four edges, two rationals, usage");
static_assert(offsetof(D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC, InputWidth) ==
              sizeof(UINT) + sizeof(DXGI_RATIONAL),
              "content desc: InputWidth after frame format and rate");
static_assert(offsetof(D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC, OutputFrameRate) ==
              3 * sizeof(UINT) + sizeof(DXGI_RATIONAL),
              "content desc: OutputFrameRate after the input edges");
static_assert(offsetof(D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC, Usage) ==
              sizeof(D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC) - sizeof(UINT),
              "content desc: Usage last");
static_assert(sizeof(D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM) ==
              sizeof(D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC),
              "create enumerator arg: the content desc only");

/* 2.0 的格式转换核对：两个格式、两个色彩空间、一个 BOOL。 */
static_assert(sizeof(D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION) ==
              4 * sizeof(UINT) + sizeof(BOOL),
              "format conversion: two formats, two color spaces, one BOOL");
static_assert(offsetof(D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION, OutputFormat) ==
              2 * sizeof(UINT),
              "format conversion: OutputFormat third");
static_assert(offsetof(D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION, Supported) ==
              4 * sizeof(UINT),
              "format conversion: Supported last");

/* 行为提示的每路输入：BOOL、两个 UINT、一个格式。 */
static_assert(sizeof(D3DWDDM2_0DDI_VIDEO_PROCESSOR_STREAM_BEHAVIOR_HINT) == 4 * sizeof(UINT),
              "behavior hint: BOOL, two UINT sizes, one format");

/* 11.1 版颜色空间是一个 32 位字（六段位域）。 */
static_assert(sizeof(D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE) == sizeof(UINT),
              "color space: one 32-bit word");

/* 格式支持位、设备能力、特性、滤镜、转换能力与滤镜序号的原值。 */
static_assert((unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT == kFormatInput &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT == kFormatOutput,
              "format support bits match");
static_assert((unsigned)D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_RGB_RANGE_CONVERSION == kDeviceCapsRgbRange &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_YCbCr_MATRIX_CONVERSION == kDeviceCapsYcbcrMatrix &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_NOMINAL_RANGE == kDeviceCapsNominalRange,
              "device caps bits match");
static_assert((unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FEATURE_CAPS_ALPHA_FILL == kFeatureCapsAlphaFill &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FEATURE_CAPS_ROTATION == kFeatureCapsRotation &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FEATURE_CAPS_ALPHA_STREAM == kFeatureCapsAlphaStream &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FEATURE_CAPS_MIRROR == kFeatureCapsMirror,
              "feature caps bits match");
static_assert((unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FILTER_CAPS_BRIGHTNESS == kFilterBrightness &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FILTER_CAPS_CONTRAST == kFilterContrast &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FILTER_CAPS_HUE == kFilterHue &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FILTER_CAPS_SATURATION == kFilterSaturation,
              "filter caps bits match");
static_assert((unsigned)D3D11_1DDI_VIDEO_PROCESSOR_CONVERSION_CAPS_DEINTERLACE_BOB == kConversionBob,
              "conversion caps bob bit matches");
static_assert((unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FILTER_BRIGHTNESS == kFilterIndexBrightness &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FILTER_CONTRAST == kFilterIndexContrast &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FILTER_HUE == kFilterIndexHue &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FILTER_SATURATION == kFilterIndexSaturation &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FILTER_NOISE_REDUCTION == kFilterIndexNoiseReduction &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FILTER_EDGE_ENHANCEMENT == kFilterIndexEdgeEnhancement &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FILTER_ANAMORPHIC_SCALING == kFilterIndexAnamorphic &&
              (unsigned)D3D11_1DDI_VIDEO_PROCESSOR_FILTER_STEREO_ADJUSTMENT == kFilterIndexStereoAdjustment,
              "filter indices match");

/* 内容描述里的帧格式与用法。 */
static_assert((unsigned)D3D11_1DDI_VIDEO_FRAME_FORMAT_PROGRESSIVE == kFrameFormatProgressive &&
              (unsigned)D3D11_1DDI_VIDEO_FRAME_FORMAT_INTERLACED_TOP_FIELD_FIRST == kFrameFormatInterlacedTopFieldFirst &&
              (unsigned)D3D11_1DDI_VIDEO_FRAME_FORMAT_INTERLACED_BOTTOM_FIELD_FIRST == kFrameFormatInterlacedBottomFieldFirst,
              "frame format values match");
static_assert((unsigned)D3D11_1DDI_VIDEO_USAGE_PLAYBACK_NORMAL == 0 &&
              (unsigned)D3D11_1DDI_VIDEO_USAGE_OPTIMAL_SPEED == 1 &&
              (unsigned)D3D11_1DDI_VIDEO_USAGE_OPTIMAL_QUALITY == 2,
              "video usage values match");

/* 2.0 的色彩空间枚举与 VideoProcessorState.h 的表逐项一致。 */
static_assert((unsigned)D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 == kDxgiColorSpaceRgbFullG22NoneP709 &&
              (unsigned)D3DDDI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 == kDxgiColorSpaceRgbFullG10NoneP709 &&
              (unsigned)D3DDDI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709 == kDxgiColorSpaceRgbStudioG22NoneP709 &&
              (unsigned)D3DDDI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P2020 == kDxgiColorSpaceRgbStudioG22NoneP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_RESERVED == kDxgiColorSpaceReserved &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_NONE_P709_X601 == kDxgiColorSpaceYcbcrFullG22NoneP709X601 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601 == kDxgiColorSpaceYcbcrStudioG22LeftP601 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601 == kDxgiColorSpaceYcbcrFullG22LeftP601 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709 == kDxgiColorSpaceYcbcrStudioG22LeftP709 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709 == kDxgiColorSpaceYcbcrFullG22LeftP709 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P2020 == kDxgiColorSpaceYcbcrStudioG22LeftP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P2020 == kDxgiColorSpaceYcbcrFullG22LeftP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 == kDxgiColorSpaceRgbFullG2084NoneP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020 == kDxgiColorSpaceYcbcrStudioG2084LeftP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020 == kDxgiColorSpaceRgbStudioG2084NoneP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G22_TOPLEFT_P2020 == kDxgiColorSpaceYcbcrStudioG22TopLeftP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G2084_TOPLEFT_P2020 == kDxgiColorSpaceYcbcrStudioG2084TopLeftP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020 == kDxgiColorSpaceRgbFullG22NoneP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_STUDIO_GHLG_TOPLEFT_P2020 == kDxgiColorSpaceYcbcrStudioGhlgTopLeftP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_FULL_GHLG_TOPLEFT_P2020 == kDxgiColorSpaceYcbcrFullGhlgTopLeftP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_RGB_STUDIO_G24_NONE_P709 == kDxgiColorSpaceRgbStudioG24NoneP709 &&
              (unsigned)D3DDDI_COLOR_SPACE_RGB_STUDIO_G24_NONE_P2020 == kDxgiColorSpaceRgbStudioG24NoneP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G24_LEFT_P709 == kDxgiColorSpaceYcbcrStudioG24LeftP709 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G24_LEFT_P2020 == kDxgiColorSpaceYcbcrStudioG24LeftP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_YCBCR_STUDIO_G24_TOPLEFT_P2020 == kDxgiColorSpaceYcbcrStudioG24TopLeftP2020 &&
              (unsigned)D3DDDI_COLOR_SPACE_CUSTOM == kDxgiColorSpaceCustom,
              "2.0 color space values match");

/* DXGI 格式的原值：格式表直接按这些值查。 */
static_assert(DXGI_FORMAT_R16G16B16A16_FLOAT == (DXGI_FORMAT)DxgiR16G16B16A16Float &&
              DXGI_FORMAT_R10G10B10A2_UNORM == (DXGI_FORMAT)DxgiR10G10B10A2Unorm &&
              DXGI_FORMAT_R8G8B8A8_UNORM == (DXGI_FORMAT)DxgiR8G8B8A8Unorm &&
              DXGI_FORMAT_B8G8R8A8_UNORM == (DXGI_FORMAT)DxgiB8G8R8A8Unorm &&
              DXGI_FORMAT_B8G8R8X8_UNORM == (DXGI_FORMAT)DxgiB8G8R8X8Unorm &&
              DXGI_FORMAT_AYUV == (DXGI_FORMAT)DxgiAyuv &&
              DXGI_FORMAT_NV12 == (DXGI_FORMAT)DxgiNv12 &&
              DXGI_FORMAT_P010 == (DXGI_FORMAT)DxgiP010 &&
              DXGI_FORMAT_YUY2 == (DXGI_FORMAT)DxgiYuy2,
              "format values match");


/* ---- 枚举器的私有区 ---- */

/* 运行时按 CalcPrivateVideoProcessorEnumSize 回的字节数分配这块私有区。
 * CreateVideoProcessorEnum 把核对过的内容描述写进来；处理器对象与输入输出视图
 * 从这里取输入输出的格式、尺寸、帧率与用法，不再问运行时。 */
struct VideoProcessorEnum
{
   D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC desc;
};

static inline VideoProcessorEnum *
EnumOf(D3D11_1DDI_HVIDEOPROCESSORENUM hEnum)
{
   return (VideoProcessorEnum *) hEnum.pDrvPrivate;
}


/* ---- 日志 ---- */

/* 一个拒绝点一行：写入口、对象、字段与取值。同一原因（同一调用点）只在首次与
 * 采样点写出，之后由 d3d10umd_log_slot 计数。
 * 每个展开点自带一个 static 计数。 */
#define VP_REJECT(ENTRY, FMT, ...)                                          \
   do {                                                                    \
      static unsigned vp_reject_cnt = 0;                                   \
      if (d3d10umd_log_slot(&vp_reject_cnt))                               \
         DebugPrintf("video: " ENTRY " REJECT " FMT "\n", __VA_ARGS__);     \
   } while (0)

/* 颜色空间转换的拒绝原因名，与 VideoProcessorState.h 的 ColorSpaceReason 一一
 * 对应（日志用，不参与判定）。 */
static const char *
ColorSpaceReasonText(uint32_t reason)
{
   switch (reason) {
   case kColorSpaceBadFormat:     return "format-not-supported-in-direction";
   case kColorSpaceBadNominal:    return "nominal-range-reserved";
   case kColorSpaceReserved:      return "color-space-reserved";
   case kColorSpaceCustom:        return "color-space-custom";
   case kColorSpaceUnknown:       return "color-space-unknown";
   case kColorSpaceFormatMismatch: return "color-space-type-mismatch";
   case kColorSpaceTransferUnsupported: return "transfer-not-converted";
   default:                       return "ok";
   }
}

/* GUID 的文本形式，日志用；buf 至少 37 字节。扩展的拒绝与未生效行要写出
 * 应用给的那个扩展号，否则开发板一轮看不出是哪个扩展。 */
static const char *
GuidText(const GUID *guid, char *buf, size_t size)
{
   if (guid == NULL) {
      snprintf(buf, size, "none");
      return buf;
   }
   snprintf(buf, size,
            "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
            (unsigned)guid->Data1, (unsigned)guid->Data2,
            (unsigned)guid->Data3, (unsigned)guid->Data4[0],
            (unsigned)guid->Data4[1], (unsigned)guid->Data4[2],
            (unsigned)guid->Data4[3], (unsigned)guid->Data4[4],
            (unsigned)guid->Data4[5], (unsigned)guid->Data4[6],
            (unsigned)guid->Data4[7]);
   return buf;
}

/* 无返回值的入口报错。设备没建 VideoDevice 时 SetError 没有设备可报，跳过。 */
static inline void
RejectError(D3D10DDI_HDEVICE hDevice, HRESULT hr)
{
   if (CastDevice(hDevice) != NULL)
      SetError(hDevice, hr);
}


/* ---- 内容描述的核对 ---- */

struct DescReject
{
   const char *field;
   unsigned    value;
   unsigned    limit;
};

/* 一个边长：非零，且不超过设备的两维纹理上限（输入与输出都是纹理，处理器只在
 * 纹理上绘制）。max_size 为 0 表示屏没有给出上限，只核非零。 */
static bool
CheckEdge(const char *field, unsigned value, unsigned max_size, DescReject *reject)
{
   if (value == 0 || (max_size != 0 && value > max_size)) {
      reject->field = field;
      reject->value = value;
      reject->limit = max_size;
      return false;
   }
   return true;
}

/* 内容描述的核对：帧格式与用法在枚举值之内，四个边长非零且不超上限，两个帧率
 * 的分子与分母都非零（运行时要求非零）。返回假时 reject 写字段、读数与限值。 */
static bool
CheckContentDesc(const D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC &desc, unsigned max_size,
                 DescReject *reject)
{
   reject->field = NULL;
   reject->value = 0;
   reject->limit = 0;

   if ((unsigned)desc.InputFrameFormat >
       (unsigned)D3D11_1DDI_VIDEO_FRAME_FORMAT_INTERLACED_BOTTOM_FIELD_FIRST) {
      reject->field = "InputFrameFormat";
      reject->value = (unsigned)desc.InputFrameFormat;
      reject->limit = (unsigned)D3D11_1DDI_VIDEO_FRAME_FORMAT_INTERLACED_BOTTOM_FIELD_FIRST;
      return false;
   }
   if (!CheckEdge("InputWidth", desc.InputWidth, max_size, reject) ||
       !CheckEdge("InputHeight", desc.InputHeight, max_size, reject) ||
       !CheckEdge("OutputWidth", desc.OutputWidth, max_size, reject) ||
       !CheckEdge("OutputHeight", desc.OutputHeight, max_size, reject))
      return false;
   if (desc.InputFrameRate.Numerator == 0) {
      reject->field = "InputFrameRate.Numerator";
      reject->value = 0;
      reject->limit = 0;
      return false;
   }
   if (desc.InputFrameRate.Denominator == 0) {
      reject->field = "InputFrameRate.Denominator";
      reject->value = 0;
      reject->limit = 0;
      return false;
   }
   if (desc.OutputFrameRate.Numerator == 0) {
      reject->field = "OutputFrameRate.Numerator";
      reject->value = 0;
      reject->limit = 0;
      return false;
   }
   if (desc.OutputFrameRate.Denominator == 0) {
      reject->field = "OutputFrameRate.Denominator";
      reject->value = 0;
      reject->limit = 0;
      return false;
   }
   if ((unsigned)desc.Usage > (unsigned)D3D11_1DDI_VIDEO_USAGE_OPTIMAL_QUALITY) {
      reject->field = "Usage";
      reject->value = (unsigned)desc.Usage;
      reject->limit = (unsigned)D3D11_1DDI_VIDEO_USAGE_OPTIMAL_QUALITY;
      return false;
   }
   return true;
}


/* ---- 枚举器的建与拆 ---- */

SIZE_T APIENTRY
VideoVpCalcEnumSize(D3D10DDI_HDEVICE hDevice,
                    CONST D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *pCreateEnum)
{
   (void)hDevice;
   (void)pCreateEnum;
   /* 私有区只放内容描述；创建入口在描述不符时拒绝，这块不会被用到。 */
   return sizeof(VideoProcessorEnum);
}

HRESULT APIENTRY
VideoVpCreateEnum(D3D10DDI_HDEVICE hDevice,
                  CONST D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *pCreateEnum,
                  D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
                  D3D11_1DDI_HRTVIDEOPROCESSORENUM hRTEnum)
{
   (void)hRTEnum;
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (pDevice == NULL || pDevice->video == NULL) {
      VP_REJECT("CreateVideoProcessorEnum",
                "object=video processor enum field=device value=none "
                "(entry handed out only for panfrost D3D11.1+ devices)");
      return E_INVALIDARG;
   }
   if (pCreateEnum == NULL || hEnum.pDrvPrivate == NULL) {
      VP_REJECT("CreateVideoProcessorEnum",
                "object=video processor enum field=%s value=NULL",
                pCreateEnum == NULL ? "pCreateEnum" : "hEnum.pDrvPrivate");
      return E_INVALIDARG;
   }

   VideoProcessorEnum *pEnum = EnumOf(hEnum);
   memset(pEnum, 0, sizeof *pEnum);

   const D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC &desc = pCreateEnum->Desc;
   const unsigned max_size = pDevice->screen != NULL
                                ? pDevice->screen->caps.max_texture_2d_size
                                : 0;
   DescReject reject;
   if (!CheckContentDesc(desc, max_size, &reject)) {
      VP_REJECT("CreateVideoProcessorEnum",
                "object=video processor enum field=%s value=%u limit=%u",
                reject.field, reject.value, reject.limit);
      return E_INVALIDARG;
   }

   pEnum->desc = desc;

   /* 建成一行：三个尺寸与两个帧率在开发板核对运行时实际送来的描述。 */
   static unsigned created_cnt = 0;
   if (d3d10umd_log_slot(&created_cnt)) {
      DebugPrintf("video: CreateVideoProcessorEnum in=%ux%u@%u/%u out=%ux%u@%u/%u "
                  "usage=%u frame-format=%u\n",
                  (unsigned)desc.InputWidth, (unsigned)desc.InputHeight,
                  (unsigned)desc.InputFrameRate.Numerator,
                  (unsigned)desc.InputFrameRate.Denominator,
                  (unsigned)desc.OutputWidth, (unsigned)desc.OutputHeight,
                  (unsigned)desc.OutputFrameRate.Numerator,
                  (unsigned)desc.OutputFrameRate.Denominator,
                  (unsigned)desc.Usage, (unsigned)desc.InputFrameFormat);
   }
   return S_OK;
}

VOID APIENTRY
VideoVpDestroyEnum(D3D10DDI_HDEVICE hDevice,
                   D3D11_1DDI_HVIDEOPROCESSORENUM hEnum)
{
   (void)hDevice;
   LOG_ENTRYPOINT();

   VideoProcessorEnum *pEnum = EnumOf(hEnum);
   if (pEnum != NULL)
      memset(pEnum, 0, sizeof *pEnum);
}


/* ---- 格式查询 ---- */

VOID APIENTRY
VideoVpCheckFormat(D3D10DDI_HDEVICE hDevice,
                   D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
                   DXGI_FORMAT Format, UINT *pSupport)
{
   (void)hDevice;
   (void)hEnum;
   LOG_ENTRYPOINT();

   if (pSupport == NULL) {
      VP_REJECT("CheckVideoProcessorFormat",
                "object=video processor enum field=pSupport value=NULL");
      return;
   }
   const uint32_t bits = FormatSupportBits((uint32_t)Format);
   *pSupport = (UINT)bits;
   if (bits == 0) {
      VP_REJECT("CheckVideoProcessorFormat",
                "object=video processor enum field=Format value=%u "
                "supported=0 (not in the input/output format table)",
                (unsigned)Format);
   }
}


/* 本设备的 IEP2 可用判定（Video.h）：把 VideoDevice 上记着的 0xE08 读数与适配器的
 * 节点映射换成 VideoCaps.h 的 VideoState 与 VideoNodeMap，交给那里唯一的判定
 * Iep2Available。读数由 VideoCaps.cpp 的 InitPlanFor 每设备读一次；本入口在读数还
 * 没读过时先补一次同一初始化——能力答复、建处理器与绘制都经本入口，所以三者看到
 * 的是同一份读数与同一个计数（不补这一步时，只做视频处理、先查能力的进程会把项数
 * 报成 1，随后建处理器却按自适应记速率转换项）。设备没有视频对象或适配器没认出本
 * GPU 时按不可用（e08_ok 为假时判定本身也为假）。 */
bool
VideoProcessorIep2Available(struct VideoDevice *vid)
{
   if (vid == NULL)
      return false;

   if (!vid->caps_init_done) {
      d3d10umd_vidcaps::ProfilePlan plan;

      VideoCapsPlanFor(vid, &plan);
   }

   const d3d10umd_vidcaps::VideoState state =
      d3d10umd_vidcaps::VideoStateFromE08(vid->e08_ok, vid->e08_size,
                                          vid->e08_version, vid->e08_nodes,
                                          vid->e08_video_enable,
                                          vid->e08_running, vid->e08_backfill);
   d3d10umd_vidcaps::VideoNodeMap map = d3d10umd_vidcaps::VideoNodeMapEmpty();
   const Adapter *adapter = vid->adapter;
   if (adapter != NULL && adapter->video_nodes_read) {
      static_assert(sizeof adapter->video_node_ordinal /
                       sizeof adapter->video_node_ordinal[0] ==
                    (size_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT,
                    "one ordinal per video unit");
      for (int u = 0; u < d3d10umd_vidcaps::VIDEO_UNIT_COUNT; ++u)
         map.ordinal[u] = adapter->video_node_ordinal[u];
   }
   return d3d10umd_vidcaps::Iep2Available(state, map, vid->vp_hw_kind,
                                          vid->vp_hw_value);
}

/* ---- 能力查询 ---- */

VOID APIENTRY
VideoVpGetCaps(D3D10DDI_HDEVICE hDevice,
               D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
               D3D11_1DDI_VIDEO_PROCESSOR_CAPS *pCaps)
{
   (void)hEnum;
   LOG_ENTRYPOINT();

   if (pCaps == NULL) {
      VP_REJECT("GetVideoProcessorCaps",
                "object=video processor enum field=pCaps value=NULL");
      return;
   }
   /* IEP2 可用时多一项速率转换（第 0 项自适应、第 1 项 bob）；不可用时与起点逐
    * 字段相同（一项 bob）。可用判定读本设备的 0xE08 读数、节点映射与 VideoVpHw。 */
   const Device *pDevice = CastDevice(hDevice);
   const bool hw = pDevice != NULL && pDevice->video != NULL &&
                   VideoProcessorIep2Available(pDevice->video);
   const Caps caps = GetCapsFor(hw);
   memset(pCaps, 0, sizeof *pCaps);
   pCaps->DeviceCaps = caps.device_caps;
   pCaps->FeatureCaps = caps.feature_caps;
   pCaps->FilterCaps = caps.filter_caps;
   pCaps->InputFormatCaps = caps.input_format_caps;
   pCaps->AutoStreamCaps = caps.auto_stream_caps;
   pCaps->StereoCaps = caps.stereo_caps;
   pCaps->RateConversionCapsCount = caps.rate_conversion_caps_count;
   pCaps->MaxInputStreams = caps.max_input_streams;
   pCaps->MaxStreamStates = caps.max_stream_states;
}

VOID APIENTRY
VideoVpGetRateConversionCaps(D3D10DDI_HDEVICE hDevice,
                             D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
                             UINT Index,
                             D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS *pCaps)
{
   (void)hEnum;
   LOG_ENTRYPOINT();

   if (pCaps == NULL) {
      VP_REJECT("GetVideoProcessorRateConversionCaps",
                "object=video processor enum field=pCaps value=NULL");
      return;
   }
   const Device *pDevice = CastDevice(hDevice);
   const bool hw = pDevice != NULL && pDevice->video != NULL &&
                   VideoProcessorIep2Available(pDevice->video);
   const uint32_t count = GetCapsFor(hw).rate_conversion_caps_count;
   if (Index >= count) {
      VP_REJECT("GetVideoProcessorRateConversionCaps",
                "object=video processor enum field=Index value=%u limit=%u",
                (unsigned)Index, (unsigned)count);
      memset(pCaps, 0, sizeof *pCaps);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   RateConversionCaps caps;
   if (!GetRateConversionCapsAt((uint32_t)Index, hw, &caps)) {
      /* 下标已按计数核过，这里只可能是 hw 与计数不一致（不会发生）：按拒绝处理。 */
      VP_REJECT("GetVideoProcessorRateConversionCaps",
                "object=video processor enum field=Index value=%u hw=%d",
                (unsigned)Index, hw ? 1 : 0);
      memset(pCaps, 0, sizeof *pCaps);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   memset(pCaps, 0, sizeof *pCaps);
   pCaps->PastFrames = caps.past_frames;
   pCaps->FutureFrames = caps.future_frames;
   pCaps->ConversionCaps = caps.conversion_caps;
   pCaps->ITelecineCaps = caps.itelecine_caps;
   pCaps->CustomRateCount = caps.custom_rate_count;
}

VOID APIENTRY
VideoVpGetCustomRate(D3D10DDI_HDEVICE hDevice,
                     D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
                     UINT RateConversionIndex, UINT CustomRateIndex,
                     D3D11_1DDI_VIDEO_PROCESSOR_CUSTOM_RATE *pCustomRate)
{
   (void)hEnum;
   LOG_ENTRYPOINT();

   if (pCustomRate == NULL) {
      VP_REJECT("GetVideoProcessorCustomRate",
                "object=video processor enum field=pCustomRate value=NULL");
      return;
   }
   memset(pCustomRate, 0, sizeof *pCustomRate);

   /* 速率转换下标与 GetVideoProcessorCaps 的计数用同一份判定（同一个 hw），自定义
    * 速率的下标再按该项的 CustomRateCount 核。 */
   const Device *pDevice = CastDevice(hDevice);
   const bool hw = pDevice != NULL && pDevice->video != NULL &&
                   VideoProcessorIep2Available(pDevice->video);
   const uint32_t rate_count = GetCapsFor(hw).rate_conversion_caps_count;
   RateConversionCaps caps;
   memset(&caps, 0, sizeof caps);
   if (RateConversionIndex >= rate_count) {
      VP_REJECT("GetVideoProcessorCustomRate",
                "object=video processor enum field=RateConversionIndex value=%u "
                "limit=%u",
                (unsigned)RateConversionIndex, (unsigned)rate_count);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   (void)GetRateConversionCapsAt((uint32_t)RateConversionIndex, hw, &caps);
   /* 本驱动没有自定义速率（CustomRateCount = 0），速率转换下标合法时自定义速率
    * 下标也一律越界：出参保持清零，写原因并交 E_INVALIDARG。 */
   if (CustomRateIndex >= caps.custom_rate_count) {
      VP_REJECT("GetVideoProcessorCustomRate",
                "object=video processor enum field=CustomRateIndex value=%u "
                "custom-rate-count=%u (driver has no custom rates)",
                (unsigned)CustomRateIndex, (unsigned)caps.custom_rate_count);
      RejectError(hDevice, E_INVALIDARG);
   }
}

VOID APIENTRY
VideoVpGetFilterRange(D3D10DDI_HDEVICE hDevice,
                      D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
                      D3D11_1DDI_VIDEO_PROCESSOR_FILTER Filter,
                      D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE *pRange)
{
   (void)hEnum;
   LOG_ENTRYPOINT();

   if (pRange == NULL) {
      VP_REJECT("GetVideoProcessorFilterRange",
                "object=video processor enum field=pRange value=NULL");
      return;
   }
   memset(pRange, 0, sizeof *pRange);

   if ((uint32_t)Filter >= (uint32_t)kFilterIndexCount) {
      VP_REJECT("GetVideoProcessorFilterRange",
                "object=video processor enum field=Filter value=%u limit=%u",
                (unsigned)Filter, (unsigned)kFilterIndexCount);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   const FilterRange range = GetFilterRange((uint32_t)Filter);
   if (!range.supported) {
      VP_REJECT("GetVideoProcessorFilterRange",
                "object=video processor enum field=Filter value=%u "
                "supported=0 (only brightness, contrast, hue and saturation)",
                (unsigned)Filter);
      return;
   }
   pRange->Minimum = range.minimum;
   pRange->Maximum = range.maximum;
   pRange->Default = range.def;
   pRange->Multiplier = range.multiplier;
}


/* ---- 2.0 的格式转换核对与行为提示 ---- */

VOID APIENTRY
VideoVpCheckFormatConversion(D3D10DDI_HDEVICE hDevice,
                             D3D11_1DDI_HVIDEOPROCESSORENUM hEnum,
                             D3DWDDM2_0DDI_CHECK_VIDEO_PROCESSOR_FORMAT_CONVERSION *pConversion)
{
   (void)hDevice;
   (void)hEnum;
   LOG_ENTRYPOINT();

   if (pConversion == NULL) {
      VP_REJECT("CheckVideoProcessorFormatConversion",
                "object=video processor enum field=pConversion value=NULL");
      return;
   }
   pConversion->Supported = FALSE;

   const uint32_t reason =
      CheckConversionReason((uint32_t)pConversion->InputFormat,
                            (uint32_t)pConversion->InputColorSpace,
                            (uint32_t)pConversion->OutputFormat,
                            (uint32_t)pConversion->OutputColorSpace);
   if (reason != kColorSpaceOk) {
      VP_REJECT("CheckVideoProcessorFormatConversion",
                "object=video processor enum field=conversion value=%s "
                "in-format=%u in-color-space=%u out-format=%u out-color-space=%u",
                ColorSpaceReasonText(reason),
                (unsigned)pConversion->InputFormat,
                (unsigned)pConversion->InputColorSpace,
                (unsigned)pConversion->OutputFormat,
                (unsigned)pConversion->OutputColorSpace);
      return;
   }
   pConversion->Supported = TRUE;
}

HRESULT APIENTRY
VideoVpGetBehaviorHints(D3D10DDI_HDEVICE hDevice,
                        D3D11_1DDI_HVIDEOPROCESSOR hVideoProcessor,
                        UINT OutputWidth, UINT OutputHeight,
                        DXGI_FORMAT OutputFormat, UINT StreamCount,
                        CONST D3DWDDM2_0DDI_VIDEO_PROCESSOR_STREAM_BEHAVIOR_HINT *pStreams,
                        UINT *pBehaviorHints)
{
   (void)hDevice;
   (void)hVideoProcessor;
   LOG_ENTRYPOINT();

   if (pBehaviorHints == NULL || (StreamCount != 0 && pStreams == NULL)) {
      VP_REJECT("VideoProcessorGetBehaviorHints",
                "object=video processor field=%s value=NULL streams=%u",
                pBehaviorHints == NULL ? "pBehaviorHints" : "pStreams",
                (unsigned)StreamCount);
      return E_INVALIDARG;
   }
   /* 本驱动不做多平面叠加的旋转、缩放与颜色空间转换提示。 */
   *pBehaviorHints = 0;

   static unsigned hint_cnt = 0;
   if (d3d10umd_log_slot(&hint_cnt)) {
      DebugPrintf("video: GetBehaviorHints out=%ux%u format=%u streams=%u hints=0\n",
                  (unsigned)OutputWidth, (unsigned)OutputHeight,
                  (unsigned)OutputFormat, (unsigned)StreamCount);
   }
   return S_OK;
}


/* ---- 处理器对象与状态入口 ---- */

/* 与 DDI、SDK 头的补充核对：背景色是四个 float 的联合，HDR 元数据类型
 * 与视频处理器的几个枚举取原值 [SDK: um/d3d10umddi.h、shared/d3dukmdt.h]。 */
static_assert(sizeof(D3D11_1DDI_VIDEO_COLOR) == 4 * sizeof(float),
              "video color: four float components");
static_assert((unsigned)D3DDDI_HDR_METADATA_TYPE_NONE == 0 &&
              (unsigned)D3DDDI_HDR_METADATA_TYPE_HDR10 == 1 &&
              (unsigned)D3DDDI_HDR_METADATA_TYPE_HDR10PLUS == 2,
              "HDR metadata type values match");
static_assert((unsigned)D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE_SOURCE_STREAM ==
              kAlphaFillSourceStream,
              "alpha fill mode values match");
static_assert((unsigned)D3D11_1DDI_VIDEO_PROCESSOR_OUTPUT_RATE_CUSTOM ==
              kOutputRateCustom,
              "output rate values match");
static_assert((unsigned)D3D11_1DDI_VIDEO_PROCESSOR_ROTATION_270 == kRotation270,
              "rotation values match");
static_assert((unsigned)D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FORMAT_CHECKERBOARD ==
              kStereoFormatCheckerboard,
              "stereo format values match");
static_assert((unsigned)D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FLIP_FRAME1 ==
              kStereoFlipFrame1,
              "stereo flip mode values match");

/* 一个处理器对象的私有区：创建时从枚举器拷来的内容描述、当前状态，以及
 * 已写过的"能力不报、只记录"原因位。位按对象计，使每种原因每个对象只写
 * 一行。 */
struct VideoProcessor
{
   D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC desc;
   State                                   state;
   uint32_t                                logged;

   /* 建处理器时用的速率转换项（VideoProcessorState.h 的 RateConversionKind）：
   * 有 IEP2 时第 0 项是自适应、第 1 项是 bob，没有 IEP2 时只有第 0 项 bob。
   * VideoProcessorBlt 按它填去隔行判定的请求。 */
   uint32_t                                rate_kind;

   /* 每路输入一份的 IEP2 去隔行会话（按流号）：执行层在第一次判定为 IEP2 时建，
   * 尺寸变化时自己换，拆处理器时逐个销毁。多路输入各有一份，因为 MD 与 MV 两块
   * 缓冲记的是这一路的运动历史。 */
   struct VideoCoreDeintSession            *deint_sessions[kMaxStreams];
};

enum LoggedItem {
   kLoggedOutputStereo      = 1u << 0,
   kLoggedOutputHdr         = 1u << 1,
   kLoggedOutputExtension   = 1u << 2,
   kLoggedStreamPalette     = 1u << 3,
   kLoggedStreamLumaKey     = 1u << 4,
   kLoggedStreamStereo      = 1u << 5,
   kLoggedStreamHdr         = 1u << 6,
   kLoggedStreamExtension   = 1u << 7,
   kLoggedStreamOutputRate  = 1u << 8,
   kLoggedStreamAlpha       = 1u << 9,
   /* 滤镜 0～7 各占一位：kLoggedFilterBase << 滤镜序号（位 10～17）。 */
   kLoggedFilterBase        = 1u << 10
};

static inline VideoProcessor *
ProcessorOf(D3D11_1DDI_HVIDEOPROCESSOR hProcessor)
{
   return (VideoProcessor *) hProcessor.pDrvPrivate;
}

/* 本对象第一次写这一原因时返回真。 */
static inline bool
FirstTime(uint32_t *logged, uint32_t item)
{
   if ((*logged & item) != 0)
      return false;
   *logged |= item;
   return true;
}

static inline Rect
RectFromDdi(const RECT &r)
{
   return MakeRect((int32_t)r.left, (int32_t)r.top,
                   (int32_t)r.right, (int32_t)r.bottom);
}

static inline Rational
RationalFromDdi(const DXGI_RATIONAL &r)
{
   Rational out;
   out.numerator = (uint32_t)r.Numerator;
   out.denominator = (uint32_t)r.Denominator;
   return out;
}

/* 11.1 版颜色空间结构按一个 32 位字保存（大小由上面的 static_assert 核）。 */
static inline uint32_t
ColorSpaceBits11(const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *pColorSpace)
{
   uint32_t bits = 0;
   memcpy(&bits, pColorSpace, sizeof bits);
   return bits;
}

/* Nominal_Range 的保留值 3 对任何格式都无效；RGB 格式同样拒绝。 */
static inline bool
ColorSpace11Reserved(const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *pColorSpace)
{
   const uint32_t nominal =
      (ColorSpaceBits11(pColorSpace) & kColorSpace11NominalMask) >>
      kColorSpace11NominalShift;
   return nominal == 3;
}

/* 取处理器对象。设备没有视频对象或私有区为空时写一行并返回空指针；
 * 调用方按自己的返回类型决定交 E_INVALIDARG 还是经错误回调报。 */
static inline VideoProcessor *
LookupProcessor(D3D10DDI_HDEVICE hDevice, D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                const char *entry)
{
   Device *pDevice = CastDevice(hDevice);
   VideoProcessor *p = ProcessorOf(hProcessor);
   if (pDevice == NULL || pDevice->video == NULL || p == NULL) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: %s REJECT object=video processor field=%s value=none "
                     "(entry only for a processor object on a panfrost D3D11.1+ "
                     "device)\n", entry,
                     pDevice == NULL ? "hDevice" :
                     (pDevice->video == NULL ? "VideoDevice" :
                      "hVideoProcessor.pDrvPrivate"));
      }
      return NULL;
   }
   return p;
}

/* 取一路输入的状态。流号不小于 8 时写对象、字段与取值，返回空指针。 */
static inline StreamState *
LookupStream(VideoProcessor *p, UINT StreamIndex, const char *entry)
{
   if ((uint32_t)StreamIndex >= (uint32_t)kMaxStreams) {
      static unsigned cnt = 0;
      if (d3d10umd_log_slot(&cnt)) {
         DebugPrintf("video: %s REJECT object=video processor stream=%u limit=%u\n",
                     entry, (unsigned)StreamIndex, (unsigned)kMaxStreams);
      }
      return NULL;
   }
   return &p->state.streams[StreamIndex];
}


/* ---- 处理器对象的建与拆 ---- */

SIZE_T APIENTRY
VideoVpCalcProcessorSize(D3D10DDI_HDEVICE hDevice,
                         CONST D3D11_1DDIARG_CREATEVIDEOPROCESSOR *pCreateProcessor)
{
   (void)hDevice;
   (void)pCreateProcessor;
   /* 私有区放内容描述的副本与全部状态；创建入口核对失败时不会用到。 */
   return sizeof(VideoProcessor);
}

HRESULT APIENTRY
VideoVpCreateProcessor(D3D10DDI_HDEVICE hDevice,
                       CONST D3D11_1DDIARG_CREATEVIDEOPROCESSOR *pCreateProcessor,
                       D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                       D3D11_1DDI_HRTVIDEOPROCESSOR hRTProcessor)
{
   (void)hRTProcessor;
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (pDevice == NULL || pDevice->video == NULL) {
      VP_REJECT("CreateVideoProcessor",
                "object=video processor field=VideoDevice value=none "
                "(entry handed out only for panfrost D3D11.1+ devices)");
      return E_INVALIDARG;
   }
   if (pCreateProcessor == NULL ||
       pCreateProcessor->hVideoProcessorEnum.pDrvPrivate == NULL ||
       hProcessor.pDrvPrivate == NULL) {
      VP_REJECT("CreateVideoProcessor",
                "object=video processor field=%s value=NULL",
                pCreateProcessor == NULL ? "pCreateProcessor" :
                (pCreateProcessor->hVideoProcessorEnum.pDrvPrivate == NULL ?
                 "hVideoProcessorEnum.pDrvPrivate" : "hProcessor.pDrvPrivate"));
      return E_INVALIDARG;
   }

   /* 下标按本设备报的速率转换项核（有 IEP2 时两项：第 0 项自适应、第 1 项 bob；
    * 没有 IEP2 时只第 0 项 bob）。这一项记进私有区，绘制时按它填去隔行判定。
    * 可用判定经 VideoProcessorIep2Available，它在读数还没读过时补一次同一初始化：
    * 与上面三个能力入口的答复用同一份读数与同一个计数。 */
   const bool hw = VideoProcessorIep2Available(pDevice->video);
   const uint32_t rate_count = GetCapsFor(hw).rate_conversion_caps_count;
   if ((uint32_t)pCreateProcessor->RateConversionCapsIndex >= rate_count) {
      VP_REJECT("CreateVideoProcessor",
                "object=video processor field=RateConversionCapsIndex value=%u "
                "limit=%u hw=%d", (unsigned)pCreateProcessor->RateConversionCapsIndex,
                (unsigned)rate_count, hw ? 1 : 0);
      return E_INVALIDARG;
   }

   VideoProcessor *p = ProcessorOf(hProcessor);
   memset(p, 0, sizeof *p);
   p->desc = EnumOf(pCreateProcessor->hVideoProcessorEnum)->desc;
   InitState(&p->state);
   p->rate_kind = (uint32_t)RateConversionKindAt(
      (uint32_t)pCreateProcessor->RateConversionCapsIndex, hw);

   /* 视频处理开关与 0xE08 的读数在设备的视频读数初始化（VideoCaps.cpp 的
    * InitPlanFor）里读一次。只做视频处理、从不查解码 profile 的进程还没经过那
    * 一步，上面已补一次同一初始化：分流判定与 IEP2 的可用判定都读
    * VideoDevice::vp_hw_kind、vp_hw_value 与节点映射。 */
   static unsigned created_cnt = 0;
   if (d3d10umd_log_slot(&created_cnt)) {
      DebugPrintf("video: CreateVideoProcessor in=%ux%u out=%ux%u rate-index=%u "
                  "rate-kind=%s iep2=%d\n",
                  (unsigned)p->desc.InputWidth, (unsigned)p->desc.InputHeight,
                  (unsigned)p->desc.OutputWidth, (unsigned)p->desc.OutputHeight,
                  (unsigned)pCreateProcessor->RateConversionCapsIndex,
                  p->rate_kind == (uint32_t)kRateKindAdaptive ? "adaptive" : "bob",
                  hw ? 1 : 0);
   }
   return S_OK;
}

VOID APIENTRY
VideoVpDestroyProcessor(D3D10DDI_HDEVICE hDevice,
                        D3D11_1DDI_HVIDEOPROCESSOR hProcessor)
{
   LOG_ENTRYPOINT();

   VideoProcessor *p = ProcessorOf(hProcessor);
   if (p != NULL) {
      /* 每路输入的 IEP2 会话：按流号逐个交给执行层的销毁入口（它先 CPU 等该会话
       * 最后一个作业与最后一个读输出的作业，再解映射、放缓冲）。pipe 取本设备的，
       * 会话的分量视图建在这个 pipe 上；设备丢失上报口与执行层其余调用同一份。 */
      Device *pDevice = CastDevice(hDevice);
      struct pipe_context *pipe =
         pDevice != NULL && pDevice->video != NULL ? pDevice->video->pipe : NULL;
      if (pipe != NULL) {
         const VideoCoreLostSink lost = VideoSubmitLostSink(pDevice);
         for (uint32_t i = 0; i < (uint32_t)kMaxStreams; i++) {
            if (p->deint_sessions[i] != NULL)
               VideoCoreDeintSessionDestroy(pipe, &lost, NULL,
                                            &p->deint_sessions[i]);
         }
      }
      memset(p, 0, sizeof *p);
   }
}


/* ---- 输出的状态入口 ---- */

VOID APIENTRY
VideoVpSetOutputTargetRect(D3D10DDI_HDEVICE hDevice,
                           D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                           BOOL Enable, CONST RECT *pRect)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetOutputTargetRect");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }

   if (!Enable) {
      p->state.output.target_rect_enable = false;
      return;
   }
   if (pRect == NULL) {
      VP_REJECT("VideoProcessorSetOutputTargetRect",
                "object=video processor field=TargetRect value=NULL");
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   const Rect rect = RectFromDdi(*pRect);
   const RectResult check = TargetRect(true, rect, p->desc.OutputWidth,
                                       p->desc.OutputHeight);
   if (!check.valid) {
      VP_REJECT("VideoProcessorSetOutputTargetRect",
                "object=video processor field=TargetRect value=%d,%d,%d,%d "
                "output=%ux%u status=%u",
                (int)rect.left, (int)rect.top, (int)rect.right, (int)rect.bottom,
                (unsigned)p->desc.OutputWidth, (unsigned)p->desc.OutputHeight,
                (unsigned)check.status);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   p->state.output.target_rect_enable = true;
   p->state.output.target_rect = rect;
}

VOID APIENTRY
VideoVpSetOutputBackgroundColor(D3D10DDI_HDEVICE hDevice,
                                D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                                BOOL YCbCr, CONST D3D11_1DDI_VIDEO_COLOR *pColor)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetOutputBackgroundColor");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (pColor == NULL) {
      VP_REJECT("VideoProcessorSetOutputBackgroundColor",
                "object=video processor field=pColor value=NULL ycbcr=%u",
                (unsigned)YCbCr);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }

   OutputState &o = p->state.output;
   o.background_valid = true;
   o.background_ycbcr = YCbCr != FALSE;
   if (o.background_ycbcr) {
      o.background_color.r = pColor->YCbCr.Y;
      o.background_color.g = pColor->YCbCr.Cb;
      o.background_color.b = pColor->YCbCr.Cr;
      o.background_color.a = pColor->YCbCr.A;
   } else {
      o.background_color.r = pColor->RGBA.R;
      o.background_color.g = pColor->RGBA.G;
      o.background_color.b = pColor->RGBA.B;
      o.background_color.a = pColor->RGBA.A;
   }
}

VOID APIENTRY
VideoVpSetOutputColorSpace(D3D10DDI_HDEVICE hDevice,
                           D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                           CONST D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *pColorSpace)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetOutputColorSpace");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (pColorSpace == NULL) {
      VP_REJECT("VideoProcessorSetOutputColorSpace",
                "object=video processor field=pColorSpace value=NULL");
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (ColorSpace11Reserved(pColorSpace)) {
      VP_REJECT("VideoProcessorSetOutputColorSpace",
                "object=video processor field=Nominal_Range value=3 "
                "(reserved for every format)");
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   p->state.output.color_space = ColorSpaceBits11(pColorSpace);
   /* 两版接口设的是同一项状态：记下最后设的是 11.1 版（ResolveColorSpace）。 */
   p->state.output.color_space_version = kColorSpaceVersion11;
}

VOID APIENTRY
VideoVpSetOutputAlphaFillMode(D3D10DDI_HDEVICE hDevice,
                              D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                              D3D11_1DDI_VIDEO_PROCESSOR_ALPHA_FILL_MODE Mode,
                              UINT StreamIndex)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetOutputAlphaFillMode");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if ((uint32_t)Mode > (uint32_t)kAlphaFillSourceStream) {
      VP_REJECT("VideoProcessorSetOutputAlphaFillMode",
                "object=video processor field=Mode value=%u limit=%u",
                (unsigned)Mode, (unsigned)kAlphaFillSourceStream);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if ((uint32_t)Mode == (uint32_t)kAlphaFillSourceStream &&
       (uint32_t)StreamIndex >= (uint32_t)kMaxStreams) {
      VP_REJECT("VideoProcessorSetOutputAlphaFillMode",
                "object=video processor field=StreamIndex value=%u limit=%u "
                "(source-stream mode)", (unsigned)StreamIndex,
                (unsigned)kMaxStreams);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   p->state.output.alpha_fill_mode = (uint32_t)Mode;
   p->state.output.alpha_fill_stream = (uint32_t)StreamIndex;
}

VOID APIENTRY
VideoVpSetOutputConstriction(D3D10DDI_HDEVICE hDevice,
                             D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                             BOOL Enable, SIZE Size)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetOutputConstriction");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (Enable && (Size.cx <= 0 || Size.cy <= 0)) {
      VP_REJECT("VideoProcessorSetOutputConstriction",
                "object=video processor field=Size value=%ldx%ld "
                "(a non-empty size is required when enabled)",
                (long)Size.cx, (long)Size.cy);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   p->state.output.constriction_enable = Enable != FALSE;
   p->state.output.constriction_width =
      Enable && Size.cx > 0 ? (uint32_t)Size.cx : 0;
   p->state.output.constriction_height =
      Enable && Size.cy > 0 ? (uint32_t)Size.cy : 0;
}

VOID APIENTRY
VideoVpSetOutputStereoMode(D3D10DDI_HDEVICE hDevice,
                           D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                           BOOL Enable)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetOutputStereoMode");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   p->state.output.stereo_enable = Enable != FALSE;
   if (FirstTime(&p->logged, kLoggedOutputStereo)) {
      DebugPrintf("video: VideoProcessorSetOutputStereoMode NOT-APPLIED "
                  "object=video processor field=StereoMode value=%u "
                  "(stereo is not reported; stored, not used in drawing)\n",
                  (unsigned)Enable);
   }
}

HRESULT APIENTRY
VideoVpSetOutputExtension(D3D10DDI_HDEVICE hDevice,
                          D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                          CONST GUID *pGuid, UINT DataSize, void *pData)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetOutputExtension");
   if (p == NULL)
      return E_INVALIDARG;
   if (pGuid == NULL || (DataSize != 0 && pData == NULL)) {
      VP_REJECT("VideoProcessorSetOutputExtension",
                "object=video processor field=%s value=NULL size=%u",
                pGuid == NULL ? "pGuid" : "pData", (unsigned)DataSize);
      return E_INVALIDARG;
   }

   /* 不实现任何扩展：记下"应用设置过"，绘制不使用；同一对象只写一次。 */
   p->state.output.extension_set = true;
   if (FirstTime(&p->logged, kLoggedOutputExtension)) {
      char guid_text[40];
      DebugPrintf("video: VideoProcessorSetOutputExtension NOT-APPLIED "
                  "object=video processor field=ExtensionGuid value=%s size=%u "
                  "(no extensions are supported; stored as set)\n",
                  GuidText(pGuid, guid_text, sizeof guid_text),
                  (unsigned)DataSize);
   }
   return S_OK;
}

HRESULT APIENTRY
VideoVpGetOutputExtension(D3D10DDI_HDEVICE hDevice,
                          D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                          CONST GUID *pGuid, UINT DataSize, void *pData)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorGetOutputExtension");
   if (p == NULL)
      return E_INVALIDARG;
   if (pGuid == NULL || (DataSize != 0 && pData == NULL)) {
      VP_REJECT("VideoProcessorGetOutputExtension",
                "object=video processor field=%s value=NULL size=%u",
                pGuid == NULL ? "pGuid" : "pData", (unsigned)DataSize);
      return E_INVALIDARG;
   }

   if (DataSize != 0)
      memset(pData, 0, DataSize);
   if (FirstTime(&p->logged, kLoggedOutputExtension)) {
      char guid_text[40];
      DebugPrintf("video: VideoProcessorGetOutputExtension NOT-APPLIED "
                  "object=video processor field=ExtensionGuid value=%s size=%u "
                  "(no extensions are supported)\n",
                  GuidText(pGuid, guid_text, sizeof guid_text),
                  (unsigned)DataSize);
   }
   return E_NOTIMPL;
}

VOID APIENTRY
VideoVpSetOutputColorSpace1(D3D10DDI_HDEVICE hDevice,
                            D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                            D3DDDI_COLOR_SPACE_TYPE ColorSpace)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetOutputColorSpace1");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   const VlColorSpace cs = MapDxgiColorSpace((uint32_t)ColorSpace);
   if (!cs.valid) {
      VP_REJECT("VideoProcessorSetOutputColorSpace1",
                "object=video processor field=ColorSpace value=%u reason=%s",
                (unsigned)ColorSpace, ColorSpaceReasonText(cs.reason));
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   p->state.output.color_space1 = (uint32_t)ColorSpace;
   p->state.output.color_space_version = kColorSpaceVersion1;
}

VOID APIENTRY
VideoVpSetOutputShaderUsage(D3D10DDI_HDEVICE hDevice,
                            D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                            BOOL ShaderUsage)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetOutputShaderUsage");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   p->state.output.shader_usage = ShaderUsage != FALSE;
}

VOID APIENTRY
VideoVpSetOutputHdrMetadata(D3D10DDI_HDEVICE hDevice,
                            D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                            D3DDDI_HDR_METADATA_TYPE Type, UINT Size,
                            CONST VOID *pMetaData)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetOutputHDRMetaData");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if ((uint32_t)Type > (uint32_t)D3DDDI_HDR_METADATA_TYPE_HDR10PLUS) {
      VP_REJECT("VideoProcessorSetOutputHDRMetaData",
                "object=video processor field=Type value=%u limit=%u",
                (unsigned)Type, (unsigned)D3DDDI_HDR_METADATA_TYPE_HDR10PLUS);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (Size != 0 && pMetaData == NULL) {
      VP_REJECT("VideoProcessorSetOutputHDRMetaData",
                "object=video processor field=pMetaData value=NULL type=%u "
                "size=%u", (unsigned)Type, (unsigned)Size);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }

   p->state.output.hdr_metadata_set =
      Type != D3DDDI_HDR_METADATA_TYPE_NONE;
   if (Type != D3DDDI_HDR_METADATA_TYPE_NONE &&
       FirstTime(&p->logged, kLoggedOutputHdr)) {
      DebugPrintf("video: VideoProcessorSetOutputHDRMetaData NOT-APPLIED "
                  "object=video processor field=Type value=%u size=%u "
                  "(HDR metadata is not reported; stored as set, not used in "
                  "drawing)\n", (unsigned)Type, (unsigned)Size);
   }
}


/* ---- 每路输入的状态入口 ---- */

VOID APIENTRY
VideoVpSetStreamFrameFormat(D3D10DDI_HDEVICE hDevice,
                            D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                            UINT StreamIndex,
                            D3D11_1DDI_VIDEO_FRAME_FORMAT Format)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamFrameFormat");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamFrameFormat");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if ((uint32_t)Format > (uint32_t)kFrameFormatInterlacedBottomFieldFirst) {
      VP_REJECT("VideoProcessorSetStreamFrameFormat",
                "object=video processor stream=%u field=Format value=%u "
                "limit=%u", (unsigned)StreamIndex, (unsigned)Format,
                (unsigned)kFrameFormatInterlacedBottomFieldFirst);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   s->frame_format = (uint32_t)Format;
}

VOID APIENTRY
VideoVpSetStreamColorSpace(D3D10DDI_HDEVICE hDevice,
                           D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                           UINT StreamIndex,
                           CONST D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *pColorSpace)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamColorSpace");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamColorSpace");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (pColorSpace == NULL) {
      VP_REJECT("VideoProcessorSetStreamColorSpace",
                "object=video processor stream=%u field=pColorSpace value=NULL",
                (unsigned)StreamIndex);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (ColorSpace11Reserved(pColorSpace)) {
      VP_REJECT("VideoProcessorSetStreamColorSpace",
                "object=video processor stream=%u field=Nominal_Range value=3 "
                "(reserved for every format)", (unsigned)StreamIndex);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   s->color_space = ColorSpaceBits11(pColorSpace);
   s->color_space_version = kColorSpaceVersion11;
}

VOID APIENTRY
VideoVpSetStreamOutputRate(D3D10DDI_HDEVICE hDevice,
                           D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                           UINT StreamIndex,
                           D3D11_1DDI_VIDEO_PROCESSOR_OUTPUT_RATE Rate,
                           BOOL RepeatFrame, CONST DXGI_RATIONAL *pCustomRate)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamOutputRate");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamOutputRate");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if ((uint32_t)Rate > (uint32_t)kOutputRateCustom) {
      VP_REJECT("VideoProcessorSetStreamOutputRate",
                "object=video processor stream=%u field=Rate value=%u limit=%u",
                (unsigned)StreamIndex, (unsigned)Rate,
                (unsigned)kOutputRateCustom);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if ((uint32_t)Rate == (uint32_t)kOutputRateCustom && pCustomRate == NULL) {
      VP_REJECT("VideoProcessorSetStreamOutputRate",
                "object=video processor stream=%u field=pCustomRate value=NULL "
                "rate=custom", (unsigned)StreamIndex);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }

   s->output_rate = (uint32_t)Rate;
   s->repeat_frame = RepeatFrame != FALSE;
   if ((uint32_t)Rate == (uint32_t)kOutputRateCustom)
      s->custom_rate = RationalFromDdi(*pCustomRate);
   else
      s->custom_rate = Rational{ 0, 0 };

   if ((uint32_t)Rate != (uint32_t)kOutputRateNormal &&
       FirstTime(&p->logged, kLoggedStreamOutputRate)) {
      DebugPrintf("video: VideoProcessorSetStreamOutputRate NOT-APPLIED "
                  "object=video processor stream=%u field=Rate value=%u "
                  "(frame rate conversion is not reported; stored, not used in "
                  "drawing)\n", (unsigned)StreamIndex, (unsigned)Rate);
   }
}

VOID APIENTRY
VideoVpSetStreamSourceRect(D3D10DDI_HDEVICE hDevice,
                           D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                           UINT StreamIndex, BOOL Enable, CONST RECT *pRect)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamSourceRect");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamSourceRect");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (!Enable) {
      s->source_rect_enable = false;
      return;
   }
   if (pRect == NULL) {
      VP_REJECT("VideoProcessorSetStreamSourceRect",
                "object=video processor stream=%u field=SourceRect value=NULL",
                (unsigned)StreamIndex);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   /* 设值时只拒空与反向；是否越过输入表面在绘制时按真实的输入视图核
    * （SourceRectSetVerdict 的说明）。 */
   const Rect rect = RectFromDdi(*pRect);
   const uint32_t verdict = SourceRectSetVerdict(rect);
   if (verdict != kRectOk) {
      VP_REJECT("VideoProcessorSetStreamSourceRect",
                "object=video processor stream=%u field=SourceRect "
                "value=%d,%d,%d,%d status=%u (an empty or inverted rectangle)",
                (unsigned)StreamIndex, (int)rect.left, (int)rect.top,
                (int)rect.right, (int)rect.bottom, (unsigned)verdict);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   s->source_rect_enable = true;
   s->source_rect = rect;
}

VOID APIENTRY
VideoVpSetStreamDestRect(D3D10DDI_HDEVICE hDevice,
                         D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                         UINT StreamIndex, BOOL Enable, CONST RECT *pRect)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamDestRect");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamDestRect");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (!Enable) {
      s->dest_rect_enable = false;
      return;
   }
   if (pRect == NULL) {
      VP_REJECT("VideoProcessorSetStreamDestRect",
                "object=video processor stream=%u field=DestRect value=NULL",
                (unsigned)StreamIndex);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   const Rect rect = RectFromDdi(*pRect);
   const RectResult check = DestRect(true, rect, p->desc.OutputWidth,
                                     p->desc.OutputHeight);
   if (!check.valid) {
      VP_REJECT("VideoProcessorSetStreamDestRect",
                "object=video processor stream=%u field=DestRect "
                "value=%d,%d,%d,%d output=%ux%u status=%u",
                (unsigned)StreamIndex, (int)rect.left, (int)rect.top,
                (int)rect.right, (int)rect.bottom,
                (unsigned)p->desc.OutputWidth, (unsigned)p->desc.OutputHeight,
                (unsigned)check.status);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   s->dest_rect_enable = true;
   s->dest_rect = rect;
}

VOID APIENTRY
VideoVpSetStreamAlpha(D3D10DDI_HDEVICE hDevice,
                      D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                      UINT StreamIndex, BOOL Enable, FLOAT Alpha)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamAlpha");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamAlpha");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }

   const uint32_t check = CheckAlpha(Alpha);
   s->alpha_enable = Enable != FALSE;
   s->alpha = ClampAlpha(Alpha);
   if (check != kAlphaInRange && FirstTime(&p->logged, kLoggedStreamAlpha)) {
      DebugPrintf("video: VideoProcessorSetStreamAlpha CLAMP object=video "
                  "processor stream=%u field=Alpha value=%f clamped=%f\n",
                  (unsigned)StreamIndex, (double)Alpha, (double)s->alpha);
   }
}

VOID APIENTRY
VideoVpSetStreamPalette(D3D10DDI_HDEVICE hDevice,
                        D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                        UINT StreamIndex, UINT Count, CONST UINT *pEntries)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamPalette");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamPalette");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (Count > (UINT)kPaletteEntries) {
      VP_REJECT("VideoProcessorSetStreamPalette",
                "object=video processor stream=%u field=Count value=%u "
                "limit=%u", (unsigned)StreamIndex, (unsigned)Count,
                (unsigned)kPaletteEntries);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (Count != 0 && pEntries == NULL) {
      VP_REJECT("VideoProcessorSetStreamPalette",
                "object=video processor stream=%u field=pEntries value=NULL "
                "count=%u", (unsigned)StreamIndex, (unsigned)Count);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }

   s->palette_count = (uint32_t)Count;
   for (uint32_t i = 0; i < s->palette_count; i++)
      s->palette[i] = (uint32_t)pEntries[i];
   if (FirstTime(&p->logged, kLoggedStreamPalette)) {
      DebugPrintf("video: VideoProcessorSetStreamPalette NOT-APPLIED "
                  "object=video processor stream=%u field=Count value=%u "
                  "(palette is not reported; stored, not used in drawing)\n",
                  (unsigned)StreamIndex, (unsigned)Count);
   }
}

VOID APIENTRY
VideoVpSetStreamPixelAspectRatio(D3D10DDI_HDEVICE hDevice,
                                 D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                                 UINT StreamIndex, BOOL Enable,
                                 CONST DXGI_RATIONAL *pSourceAspect,
                                 CONST DXGI_RATIONAL *pDestAspect)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamPixelAspectRatio");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamPixelAspectRatio");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (!Enable) {
      s->pixel_aspect_enable = false;
      return;
   }
   if (pSourceAspect == NULL || pDestAspect == NULL) {
      VP_REJECT("VideoProcessorSetStreamPixelAspectRatio",
                "object=video processor stream=%u field=%s value=NULL",
                (unsigned)StreamIndex,
                pSourceAspect == NULL ? "pSourceAspect" : "pDestAspect");
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (pSourceAspect->Numerator == 0 || pSourceAspect->Denominator == 0 ||
       pDestAspect->Numerator == 0 || pDestAspect->Denominator == 0) {
      VP_REJECT("VideoProcessorSetStreamPixelAspectRatio",
                "object=video processor stream=%u field=Ratio value="
                "%u/%u,%u/%u (both terms must be non-zero)",
                (unsigned)StreamIndex, (unsigned)pSourceAspect->Numerator,
                (unsigned)pSourceAspect->Denominator,
                (unsigned)pDestAspect->Numerator,
                (unsigned)pDestAspect->Denominator);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   s->pixel_aspect_enable = true;
   s->source_aspect = RationalFromDdi(*pSourceAspect);
   s->dest_aspect = RationalFromDdi(*pDestAspect);
}

VOID APIENTRY
VideoVpSetStreamLumaKey(D3D10DDI_HDEVICE hDevice,
                        D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                        UINT StreamIndex, BOOL Enable, FLOAT Lower, FLOAT Upper)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamLumaKey");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamLumaKey");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (Enable && !(Lower <= Upper)) {
      VP_REJECT("VideoProcessorSetStreamLumaKey",
                "object=video processor stream=%u field=Lower/Upper "
                "value=%f/%f (lower must not exceed upper)",
                (unsigned)StreamIndex, (double)Lower, (double)Upper);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }

   s->luma_key_enable = Enable != FALSE;
   s->luma_lower = Lower;
   s->luma_upper = Upper;
   if (s->luma_key_enable &&
       FirstTime(&p->logged, kLoggedStreamLumaKey)) {
      DebugPrintf("video: VideoProcessorSetStreamLumaKey NOT-APPLIED "
                  "object=video processor stream=%u field=Lower/Upper "
                  "value=%f/%f (luma key is not reported; stored, not used in "
                  "drawing)\n", (unsigned)StreamIndex, (double)Lower,
                  (double)Upper);
   }
}

VOID APIENTRY
VideoVpSetStreamStereoFormat(D3D10DDI_HDEVICE hDevice,
                             D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                             UINT StreamIndex, BOOL Enable,
                             D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FORMAT Format,
                             BOOL LeftViewFrame0, BOOL BaseViewFrame0,
                             D3D11_1DDI_VIDEO_PROCESSOR_STEREO_FLIP_MODE FlipMode,
                             int MonoOffset)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamStereoFormat");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamStereoFormat");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if ((uint32_t)Format > (uint32_t)kStereoFormatCheckerboard) {
      VP_REJECT("VideoProcessorSetStreamStereoFormat",
                "object=video processor stream=%u field=Format value=%u "
                "limit=%u", (unsigned)StreamIndex, (unsigned)Format,
                (unsigned)kStereoFormatCheckerboard);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if ((uint32_t)FlipMode > (uint32_t)kStereoFlipFrame1) {
      VP_REJECT("VideoProcessorSetStreamStereoFormat",
                "object=video processor stream=%u field=FlipMode value=%u "
                "limit=%u", (unsigned)StreamIndex, (unsigned)FlipMode,
                (unsigned)kStereoFlipFrame1);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }

   s->stereo_enable = Enable != FALSE;
   s->stereo_format = (uint32_t)Format;
   s->stereo_left_view_frame0 = LeftViewFrame0 != FALSE;
   s->stereo_base_view_frame0 = BaseViewFrame0 != FALSE;
   s->stereo_flip_mode = (uint32_t)FlipMode;
   s->mono_offset = MonoOffset;
   if (s->stereo_enable &&
       FirstTime(&p->logged, kLoggedStreamStereo)) {
      DebugPrintf("video: VideoProcessorSetStreamStereoFormat NOT-APPLIED "
                  "object=video processor stream=%u field=Format value=%u "
                  "(stereo is not reported; stored, not used in drawing)\n",
                  (unsigned)StreamIndex, (unsigned)Format);
   }
}

VOID APIENTRY
VideoVpSetStreamAutoProcessingMode(D3D10DDI_HDEVICE hDevice,
                                   D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                                   UINT StreamIndex, BOOL Enable)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamAutoProcessingMode");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamAutoProcessingMode");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   s->auto_processing = Enable != FALSE;
}

VOID APIENTRY
VideoVpSetStreamFilter(D3D10DDI_HDEVICE hDevice,
                       D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                       UINT StreamIndex, D3D11_1DDI_VIDEO_PROCESSOR_FILTER Filter,
                       BOOL Enable, int Level)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamFilter");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamFilter");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if ((uint32_t)Filter >= (uint32_t)kFilterIndexCount) {
      VP_REJECT("VideoProcessorSetStreamFilter",
                "object=video processor stream=%u field=Filter value=%u "
                "limit=%u", (unsigned)StreamIndex, (unsigned)Filter,
                (unsigned)kFilterIndexCount);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }

   /* 关闭滤镜：只清启用位。运行时的文档写明此时 Level 被忽略，因此不核对、
    * 不记入状态，也不写越界原因。 */
   if (!Enable) {
      s->filters[Filter].enable = false;
      return;
   }

   const uint32_t check = CheckFilterLevel((uint32_t)Filter, Level);
   s->filters[Filter].enable = true;
   s->filters[Filter].level = Level;
   if (check == kFilterCheckUnsupported) {
      if (FirstTime(&p->logged, kLoggedFilterBase << (uint32_t)Filter)) {
         DebugPrintf("video: VideoProcessorSetStreamFilter NOT-APPLIED "
                     "object=video processor stream=%u field=Filter value=%u "
                     "level=%d (filter is not reported; stored, not used in "
                     "drawing)\n", (unsigned)StreamIndex, (unsigned)Filter,
                     Level);
      }
   } else if (check == kFilterCheckBelow || check == kFilterCheckAbove) {
      /* 取值照收，绘制时裁到范围内（ResolveFilters），不是拒绝。 */
      const FilterRange range = GetFilterRange((uint32_t)Filter);
      static unsigned clamp_cnt = 0;
      if (d3d10umd_log_slot(&clamp_cnt)) {
         DebugPrintf("video: VideoProcessorSetStreamFilter CLAMP object=video "
                     "processor stream=%u filter=%u field=Level value=%d "
                     "range=%d..%d (stored; clamped to the range when drawn)\n",
                     (unsigned)StreamIndex, (unsigned)Filter, Level,
                     range.minimum, range.maximum);
      }
   }
}

HRESULT APIENTRY
VideoVpSetStreamExtension(D3D10DDI_HDEVICE hDevice,
                          D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                          UINT StreamIndex, CONST GUID *pGuid, UINT DataSize,
                          void *pData)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamExtension");
   if (p == NULL)
      return E_INVALIDARG;
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamExtension");
   if (s == NULL)
      return E_INVALIDARG;
   if (pGuid == NULL || (DataSize != 0 && pData == NULL)) {
      VP_REJECT("VideoProcessorSetStreamExtension",
                "object=video processor stream=%u field=%s value=NULL size=%u",
                (unsigned)StreamIndex,
                pGuid == NULL ? "pGuid" : "pData", (unsigned)DataSize);
      return E_INVALIDARG;
   }

   s->extension_set = true;
   if (FirstTime(&p->logged, kLoggedStreamExtension)) {
      char guid_text[40];
      DebugPrintf("video: VideoProcessorSetStreamExtension NOT-APPLIED "
                  "object=video processor stream=%u field=ExtensionGuid "
                  "value=%s size=%u (no extensions are supported; stored as "
                  "set)\n", (unsigned)StreamIndex,
                  GuidText(pGuid, guid_text, sizeof guid_text),
                  (unsigned)DataSize);
   }
   return S_OK;
}

HRESULT APIENTRY
VideoVpGetStreamExtension(D3D10DDI_HDEVICE hDevice,
                          D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                          UINT StreamIndex, CONST GUID *pGuid, UINT DataSize,
                          void *pData)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorGetStreamExtension");
   if (p == NULL)
      return E_INVALIDARG;
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorGetStreamExtension");
   if (s == NULL)
      return E_INVALIDARG;
   if (pGuid == NULL || (DataSize != 0 && pData == NULL)) {
      VP_REJECT("VideoProcessorGetStreamExtension",
                "object=video processor stream=%u field=%s value=NULL size=%u",
                (unsigned)StreamIndex,
                pGuid == NULL ? "pGuid" : "pData", (unsigned)DataSize);
      return E_INVALIDARG;
   }

   if (DataSize != 0)
      memset(pData, 0, DataSize);
   if (FirstTime(&p->logged, kLoggedStreamExtension)) {
      char guid_text[40];
      DebugPrintf("video: VideoProcessorGetStreamExtension NOT-APPLIED "
                  "object=video processor stream=%u field=ExtensionGuid "
                  "value=%s size=%u (no extensions are supported)\n",
                  (unsigned)StreamIndex,
                  GuidText(pGuid, guid_text, sizeof guid_text),
                  (unsigned)DataSize);
   }
   return E_NOTIMPL;
}

VOID APIENTRY
VideoVpSetStreamRotation(D3D10DDI_HDEVICE hDevice,
                         D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                         UINT StreamIndex, BOOL Enable,
                         D3D11_1DDI_VIDEO_PROCESSOR_ROTATION Rotation)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamRotation");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamRotation");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if ((uint32_t)Rotation > (uint32_t)kRotation270) {
      VP_REJECT("VideoProcessorSetStreamRotation",
                "object=video processor stream=%u field=Rotation value=%u "
                "limit=%u", (unsigned)StreamIndex, (unsigned)Rotation,
                (unsigned)kRotation270);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   s->rotation_enable = Enable != FALSE;
   s->rotation = (uint32_t)Rotation;
}

VOID APIENTRY
VideoVpSetStreamMirror(D3D10DDI_HDEVICE hDevice,
                       D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                       UINT StreamIndex, BOOL Enable, BOOL FlipHorizontal,
                       BOOL FlipVertical)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamMirror");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamMirror");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   s->mirror_enable = Enable != FALSE;
   s->mirror_horizontal = FlipHorizontal != FALSE;
   s->mirror_vertical = FlipVertical != FALSE;
}

VOID APIENTRY
VideoVpSetStreamColorSpace1(D3D10DDI_HDEVICE hDevice,
                            D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                            UINT StreamIndex,
                            D3DDDI_COLOR_SPACE_TYPE ColorSpace)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamColorSpace1");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamColorSpace1");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   const VlColorSpace cs = MapDxgiColorSpace((uint32_t)ColorSpace);
   if (!cs.valid) {
      VP_REJECT("VideoProcessorSetStreamColorSpace1",
                "object=video processor stream=%u field=ColorSpace value=%u "
                "reason=%s", (unsigned)StreamIndex, (unsigned)ColorSpace,
                ColorSpaceReasonText(cs.reason));
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   s->color_space1 = (uint32_t)ColorSpace;
   s->color_space_version = kColorSpaceVersion1;
}

VOID APIENTRY
VideoVpSetStreamHdrMetadata(D3D10DDI_HDEVICE hDevice,
                            D3D11_1DDI_HVIDEOPROCESSOR hProcessor,
                            UINT StreamIndex, D3DDDI_HDR_METADATA_TYPE Type,
                            UINT Size, CONST VOID *pMetaData)
{
   LOG_ENTRYPOINT();
   VideoProcessor *p = LookupProcessor(hDevice, hProcessor,
                                       "VideoProcessorSetStreamHDRMetaData");
   if (p == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   StreamState *s = LookupStream(p, StreamIndex,
                                 "VideoProcessorSetStreamHDRMetaData");
   if (s == NULL) {
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if ((uint32_t)Type > (uint32_t)D3DDDI_HDR_METADATA_TYPE_HDR10PLUS) {
      VP_REJECT("VideoProcessorSetStreamHDRMetaData",
                "object=video processor stream=%u field=Type value=%u "
                "limit=%u", (unsigned)StreamIndex, (unsigned)Type,
                (unsigned)D3DDDI_HDR_METADATA_TYPE_HDR10PLUS);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }
   if (Size != 0 && pMetaData == NULL) {
      VP_REJECT("VideoProcessorSetStreamHDRMetaData",
                "object=video processor stream=%u field=pMetaData value=NULL "
                "type=%u size=%u", (unsigned)StreamIndex, (unsigned)Type,
                (unsigned)Size);
      RejectError(hDevice, E_INVALIDARG);
      return;
   }

   s->hdr_metadata_set = Type != D3DDDI_HDR_METADATA_TYPE_NONE;
   if (Type != D3DDDI_HDR_METADATA_TYPE_NONE &&
       FirstTime(&p->logged, kLoggedStreamHdr)) {
      DebugPrintf("video: VideoProcessorSetStreamHDRMetaData NOT-APPLIED "
                  "object=video processor stream=%u field=Type value=%u "
                  "size=%u (HDR metadata is not reported; stored as set, not "
                  "used in drawing)\n", (unsigned)StreamIndex,
                  (unsigned)Type, (unsigned)Size);
   }
}


/* ============================================================================
 * 输入与输出视图
 *
 * 视图描述的是"视频处理器怎样看一块表面"，不是 D3D 的 SRV/RTV/UAV：输入视图
 * 按格式、平面、层与级建三个分量的采样视图，输出视图给每个平面建渲染目标面。
 * 派生对象按平面身份缓存，每次绘制取用前检查当前身份，变化时重建并放掉旧的。
 * 平面构成从 VideoFormat.h 取（NV12、P010 各两个平面，YUY2 取全宽取样别名，
 * AYUV 一个打包平面，普通二维纹理一个），平面尺寸与逻辑尺寸取资源的宽高与布局，
 * 不在这里另算。带 mip 链的 RGB 纹理按 MipSlice 取一级，逻辑尺寸按这一级换算。
 *
 * 视图维度只收二维与二维数组：视频表面在 D3D 里就是 Texture2D 或
 * Texture2DArray（D3D11.3 §5.3.11）。输出视图必须只有一层——两层的输出视图
 * 是立体输出，本驱动不报立体能力，写原因拒绝。
 *
 * 原型与结构逐项对照 WDK 头：输入视图的参数有 FourCC，输出视图没有；两者都有
 * MipSlice、FirstArraySlice 与 ArraySize（[SDK: um/d3d10umddi.h] 的输入视图与
 * 输出视图参数结构）。
 * ========================================================================== */

/* 两个视图参数结构的布局核对。 */
static_assert(sizeof(D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW) ==
              2 * sizeof(void *) + 4 * sizeof(UINT),
              "create input view arg: resource, enum, fourcc, mip, first slice, "
              "slice count");
static_assert(offsetof(D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW, FourCC) ==
              2 * sizeof(void *),
              "create input view arg: FourCC after the two handles");
static_assert(sizeof(D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW) ==
              ((2 * sizeof(void *) + 3 * sizeof(UINT) + (sizeof(void *) - 1)) &
               ~(sizeof(void *) - 1)),
              "create output view arg: resource, enum, mip, first slice and "
              "slice count, padded to the pointer size");
static_assert(offsetof(D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW, MipSlice) ==
              2 * sizeof(void *),
              "create output view arg: MipSlice after the two handles");

struct VideoProcessorSurfaces
{
   struct pipe_surface plane[2];
};

/* 视频处理器视图持有稳定的 D3D 资源槽，不持有槽的当前身份。输入视图的
 * channels 与输出视图的 surfaces 按 identity 缓存；资源轮换后第一次使用时重建。
 * ref.owner 被 ResourceDetachViews 摘空后不得再取资源或沿用缓存。 */
struct VideoProcessorView
{
   ViewRef   ref;
   uint32_t  view_format;     /* 资源的 DXGI 格式 */
   uint32_t  first_layer;     /* 视图的层范围（输出视图恒为一层） */
   uint32_t  array_size;
   uint32_t  mip_slice;       /* 视图取的一级 */
   uint32_t  width;           /* 这一级的逻辑宽高 */
   uint32_t  height;
   uint32_t  plane_count;
   bool      input;
   struct pipe_context      *pipe;         /* 建分量视图的上下文（拆视图时放） */
   ViewResourceIdentity       identity;
   struct VideoCoreVpChannels channels;    /* 输入视图：三个分量的采样视图 */
   VideoProcessorSurfaces     surfaces;    /* 输出视图：每个平面一个渲染目标面 */
};

static inline VideoProcessorView *
ViewOf(void *pDrvPrivate)
{
   return (VideoProcessorView *)pDrvPrivate;
}

/* 放掉视图建过的 pipe 对象并清私有区。渲染目标面按前端其余视图的写法直接存
 * pipe_surface，只持纹理引用，不建可销毁的 surface 对象。 */
static void
ReleaseView(VideoProcessorView *view)
{
   if (view == NULL)
      return;
   ViewRefUnlink(&view->ref);
   VideoCoreVpChannelsRelease(view->pipe, &view->channels);
   for (uint32_t p = 0; p < 2; p++)
      pipe_resource_reference(&view->surfaces.plane[p].texture, NULL);
   memset(view, 0, sizeof *view);
}

/* 资源第 0 级的逻辑宽高与层数：视频格式资源取建资源时记下的（原始宽高与层数），
 * 其余取 pipe 资源。 */
static void
ViewResourceShape(const Resource *pRes, uint32_t *out_width,
                  uint32_t *out_height)
{
   const struct VideoResource *v = pRes->video;
   if (v != NULL && !v->is_buffer) {
      *out_width = v->width;
      *out_height = v->height;
      return;
   }
   *out_width = pRes->resource->width0;
   *out_height = pRes->resource->height0;
}

static uint32_t
ViewResourceLayers(const Resource *pRes)
{
   const struct VideoResource *v = pRes->video;
   if (v != NULL && !v->is_buffer)
      return v->array_size;
   return pRes->resource->array_size;
}

/* 两个视图入口共同的资源核对：缓冲区、软件屏与缺二维纹理的都给原因；
 * MipSlice 要小于资源的级数（D3D11_TEX2D_VPIV 与 _VPOV 带 MipSlice
 * [SDK: um/d3d11.h D3D11_TEX2D_VPIV、D3D11_TEX2D_VPOV]）；层范围要落在资源内。失败返回 NULL。 */
static Resource *
ResolveViewResource(Device *pDevice, D3D10DDI_HRESOURCE hResource,
                    uint32_t mip_slice, uint32_t first_layer,
                    uint32_t array_size, const char *entry,
                    uint32_t *out_layers)
{
   static unsigned rej_device, rej_resource, rej_dimension, rej_mip, rej_layer;
   Resource *pRes = CastResource(hResource);

   *out_layers = 0;
   if (pDevice == NULL || pDevice->video == NULL || pDevice->pipe == NULL) {
      if (d3d10umd_log_slot(&rej_device)) {
         DebugPrintf("video: %s REJECT object=view field=VideoDevice value=none "
                     "(entry handed out only for panfrost D3D11.1+ devices)\n",
                     entry);
      }
      return NULL;
   }
   if (pRes == NULL || pRes->buffer || pRes->resource == NULL) {
      if (d3d10umd_log_slot(&rej_resource)) {
         DebugPrintf("video: %s REJECT object=view field=hDrvResource value=%p "
                     "(a two-dimensional texture is required)\n", entry,
                     hResource.pDrvPrivate);
      }
      return NULL;
   }
   const enum pipe_texture_target target = pRes->resource->target;
   if (target != PIPE_TEXTURE_2D && target != PIPE_TEXTURE_2D_ARRAY) {
      if (d3d10umd_log_slot(&rej_dimension)) {
         DebugPrintf("video: %s REJECT object=view field=resource-dimension "
                     "value=%u (a 2D or 2D array texture is required)\n",
                     entry, (unsigned)target);
      }
      return NULL;
   }
   const uint32_t levels = pRes->MipLevels ? pRes->MipLevels : 1u;
   if (mip_slice >= levels) {
      if (d3d10umd_log_slot(&rej_mip)) {
         DebugPrintf("video: %s REJECT object=view field=MipSlice value=%u "
                     "mip-levels=%u (the slice must be below the level count)\n",
                     entry, mip_slice, levels);
      }
      return NULL;
   }

   const uint32_t layers = ViewResourceLayers(pRes);
   if (array_size == 0 || first_layer >= layers ||
       array_size > layers - first_layer) {
      if (d3d10umd_log_slot(&rej_layer)) {
         DebugPrintf("video: %s REJECT object=view field=FirstArraySlice value=%u "
                     "slice-count=%u layers=%u\n", entry, first_layer,
                     array_size, layers);
      }
      return NULL;
   }
   *out_layers = layers;
   return pRes;
}

/* 视图在资源平面上的 pipe 对象。视频格式资源按 VideoFormat.h 的平面别名，
 * 其余用资源的 pipe 资源本身。 */
static struct pipe_resource *
ViewPlaneResource(Resource *pRes, uint32_t plane)
{
   const struct VideoResource *v = pRes->video;
   if (v != NULL && !v->is_buffer)
      return v->alias[plane];
   return plane == 0 ? pRes->resource : NULL;
}

static uint32_t
ViewPlaneCount(Resource *pRes)
{
   const struct VideoResource *v = pRes->video;
   if (v != NULL && !v->is_buffer)
      return v->info.num_planes;
   return 1;
}

/* 输入视图取样的两个平面：YUY2 取全宽取样别名（一个纹素一个像素，纹理单元
 * 按 4:2:2 还原色度），其余同 ViewPlaneResource。 */
static void
ViewSamplePlanes(Resource *pRes, struct pipe_resource *planes[2])
{
   const struct VideoResource *v = pRes->video;
   if (v != NULL && !v->is_buffer && v->dxgi_format == DXGIF_YUY2) {
      planes[0] = v->packed422;
      planes[1] = NULL;
      return;
   }
   planes[0] = ViewPlaneResource(pRes, 0);
   planes[1] = ViewPlaneCount(pRes) > 1 ? ViewPlaneResource(pRes, 1) : NULL;
}

/* 每次绘制取视图时同步派生对象。刷新失败保留旧缓存以便销毁，但本次调用返回
 * 错误，绝不能把旧身份继续交给绘制。 */
static HRESULT
RefreshView(VideoProcessorView *view)
{
   Resource *res = view->ref.owner;
   if (res == NULL || res->resource == NULL) {
      static unsigned rej_detached = 0;
      if (d3d10umd_log_slot(&rej_detached)) {
         DebugPrintf("video: VideoProcessorViewRefresh REJECT object=%s view=%p "
                     "field=resource value=%p pipe-resource=%p (the resource was "
                     "detached or has no current identity)\n",
                     view->input ? "input" : "output", (void *)view,
                     (void *)res, res ? (void *)res->resource : NULL);
      }
      return E_INVALIDARG;
   }

   ViewResourceIdentity current = {};
   const ViewResourceIdentity previous = view->identity;
   HRESULT build_hr = E_INVALIDARG;
   uint32_t failed = 0;
   enum VideoCoreVpChannelsResult cr = VIDEO_VP_CHANNELS_NO_PLANE;
   ViewDerivedRefresh refreshed;

   if (view->input) {
      struct pipe_resource *planes[2];
      ViewSamplePlanes(res, planes);
      current.plane[0] = planes[0];
      current.plane[1] = planes[1];
      refreshed = RefreshViewDerived(
         current, &view->identity, &view->channels,
         [&](struct VideoCoreVpChannels *next) {
            cr = VideoCoreVpChannelsCreate(view->pipe, view->view_format, planes,
                                           view->first_layer, view->mip_slice,
                                           next, &failed);
            if (cr == VIDEO_VP_CHANNELS_OK)
               return true;
            build_hr = cr == VIDEO_VP_CHANNELS_NO_VIEW ? E_OUTOFMEMORY : E_INVALIDARG;
            return false;
         },
         [&](struct VideoCoreVpChannels *old) {
            VideoCoreVpChannelsRelease(view->pipe, old);
         });
   } else {
      for (uint32_t p = 0; p < view->plane_count && p < 2; p++)
         current.plane[p] = ViewPlaneResource(res, p);
      refreshed = RefreshViewDerived(
         current, &view->identity, &view->surfaces,
         [&](VideoProcessorSurfaces *next) {
            for (uint32_t p = 0; p < view->plane_count && p < 2; p++) {
               struct pipe_resource *alias =
                  (struct pipe_resource *)current.plane[p];
               if (alias == NULL) {
                  failed = p;
                  for (uint32_t i = 0; i < 2; i++)
                     pipe_resource_reference(&next->plane[i].texture, NULL);
                  return false;
               }
               struct pipe_surface *surface = &next->plane[p];
               pipe_resource_reference(&surface->texture, alias);
               surface->format = alias->format;
               surface->level = view->mip_slice;
               surface->first_layer = view->first_layer;
               surface->last_layer = view->first_layer;
            }
            return true;
         },
         [&](VideoProcessorSurfaces *old) {
            for (uint32_t p = 0; p < 2; p++)
               pipe_resource_reference(&old->plane[p].texture, NULL);
         });
   }

   if (refreshed == kViewDerivedError) {
      static unsigned rej_build = 0;
      if (d3d10umd_log_slot(&rej_build)) {
         DebugPrintf("video: VideoProcessorViewRefresh REJECT object=%s view=%p "
                     "field=component value=%u format=%u plane0=%p plane1=%p "
                     "reason=%s\n", view->input ? "input" : "output",
                     (void *)view, failed, view->view_format, current.plane[0],
                     current.plane[1],
                     cr == VIDEO_VP_CHANNELS_NO_VIEW
                        ? "sampler-view-creation-failed" : "no-current-plane");
      }
      return build_hr;
   }

   if (refreshed == kViewDerivedRebuilt && previous.plane[0] != NULL) {
      static unsigned rebuilt = 0;
      const unsigned n = ++rebuilt;
      if (n == 1 || n % 1000 == 0) {
         DebugPrintf("video: VideoProcessorViewRefresh rebuilt=%u object=%s "
                     "view=%p old-plane0=%p old-plane1=%p plane0=%p plane1=%p\n",
                     n, view->input ? "input" : "output", (void *)view,
                     previous.plane[0], previous.plane[1], current.plane[0],
                     current.plane[1]);
      }
   }
   return S_OK;
}

/* 输入视图的 FourCC 与资源格式是否相符。0 表示按资源自身的格式（9_x 接口档
 * 要求 0）；非 0 时收 FOURCC 码（MAKEFOURCC('N','V','1','2') 一类，D3D9 与 DXVA
 * 表示表面格式的写法 （SDK 只给类型 UINT，本机没有取值说明）[推断]），也收与资源
 * 格式相同的 DXGI 值。 */
static bool
FourCcMatches(uint32_t fourcc, uint32_t dxgi)
{
   if (fourcc == 0 || fourcc == dxgi)
      return true;
   switch (dxgi) {
   case DxgiNv12: return fourcc == 0x3231564Eu;  /* 'N','V','1','2' */
   case DxgiP010: return fourcc == 0x30313050u;  /* 'P','0','1','0' */
   case DxgiYuy2: return fourcc == 0x32595559u;  /* 'Y','U','Y','2' */
   case DxgiAyuv: return fourcc == 0x56555941u;  /* 'A','Y','U','V' */
   default:       return false;
   }
}


/* ---- 输入视图 ---- */

SIZE_T APIENTRY
VideoVpCalcInputViewSize(
   D3D10DDI_HDEVICE hDevice,
   CONST D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *pCreateView)
{
   (void)hDevice;
   (void)pCreateView;
   return sizeof(VideoProcessorView);
}

HRESULT APIENTRY
VideoVpCreateInputView(
   D3D10DDI_HDEVICE hDevice,
   CONST D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *pCreateView,
   D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW hView,
   D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW hRTView)
{
   (void)hRTView;
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   VideoProcessorView *view = ViewOf(hView.pDrvPrivate);
   if (view != NULL)
      memset(view, 0, sizeof *view);
   if (pCreateView == NULL || view == NULL) {
      VP_REJECT("CreateVideoProcessorInputView",
                "object=input view field=%s value=NULL",
                pCreateView == NULL ? "pCreateView" : "hView.pDrvPrivate");
      return E_INVALIDARG;
   }

   uint32_t layers = 0;
   Resource *pRes = ResolveViewResource(pDevice, pCreateView->hDrvResource,
                                       pCreateView->MipSlice,
                                       pCreateView->FirstArraySlice,
                                       pCreateView->ArraySize,
                                       "CreateVideoProcessorInputView", &layers);
   if (pRes == NULL)
      return E_INVALIDARG;

   const uint32_t fmt = (uint32_t)pRes->Format;
   if (!FourCcMatches(pCreateView->FourCC, fmt)) {
      const uint32_t f = pCreateView->FourCC;
      VP_REJECT("CreateVideoProcessorInputView",
                "object=input view field=FourCC value=0x%08x (%c%c%c%c) "
                "resource-format=%u (0, the resource format or its FOURCC code "
                "is required)", (unsigned)f, (char)(f & 0x7f),
                (char)((f >> 8) & 0x7f), (char)((f >> 16) & 0x7f),
                (char)((f >> 24) & 0x7f), fmt);
      return E_INVALIDARG;
   }

   const VideoProcessorEnum *pEnum =
      EnumOf(pCreateView->hDrvVideoProcessorEnum);
   if (pEnum == NULL) {
      VP_REJECT("CreateVideoProcessorInputView",
                "object=input view field=hDrvVideoProcessorEnum value=NULL");
      return E_INVALIDARG;
   }
   /* 枚举器内容描述的 InputWidth/InputHeight 只描述送进枚举器的那一路内容
    * （CreateVideoProcessorEnumerator 的页面：describes the video content），
    * D3D11 对输入视图资源尺寸与它没有关系：CreateVideoProcessorInputView 的
    * 页面只列 FourCC、绑定标志、不开多重采样与 DEFAULT 用法四条，源矩形一节
    * 明说按输入表面的像素坐标给、未设置时读整幅输入表面；多路输入各自的尺寸
    * 由每路的源矩形与输入表面决定。绘制时源矩形按输入视图资源的尺寸裁剪
    * （VideoCoreVpPrepareLayer → PlanLayer → SourceRect），资源比内容描述小
    * 的输入仍然画，不在这里拒。 */
   uint32_t width, height;
   ViewResourceShape(pRes, &width, &height);
   width = u_minify(width, pCreateView->MipSlice);
   height = u_minify(height, pCreateView->MipSlice);

   view->pipe = pDevice->pipe;
   view->input = true;
   view->view_format = fmt;
   view->first_layer = pCreateView->FirstArraySlice;
   view->array_size = pCreateView->ArraySize;
   view->mip_slice = pCreateView->MipSlice;
   view->width = width;
   view->height = height;
   view->plane_count = ViewPlaneCount(pRes);
   ViewRefLink(&view->ref, pRes, VIEW_VIDEO, view);
   const HRESULT refresh_hr = RefreshView(view);
   if (FAILED(refresh_hr)) {
      ReleaseView(view);
      return refresh_hr;
   }

   static unsigned created_cnt = 0;
   if (d3d10umd_log_slot(&created_cnt)) {
      DebugPrintf("video: CreateVideoProcessorInputView format=%u %ux%u "
                  "plane=%u layers=%u+%u mip=%u fourcc=0x%08x sample=%ux%u\n",
                  fmt, width, height, view->plane_count,
                  (unsigned)pCreateView->FirstArraySlice,
                  (unsigned)pCreateView->ArraySize,
                  (unsigned)pCreateView->MipSlice,
                  (unsigned)pCreateView->FourCC,
                  (unsigned)view->channels.tex_width,
                  (unsigned)view->channels.tex_height);
   }
   return S_OK;
}

VOID APIENTRY
VideoVpDestroyInputView(D3D10DDI_HDEVICE hDevice,
                        D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW hView)
{
   (void)hDevice;
   LOG_ENTRYPOINT();
   ReleaseView(ViewOf(hView.pDrvPrivate));
}


/* ---- 输出视图 ---- */

SIZE_T APIENTRY
VideoVpCalcOutputViewSize(
   D3D10DDI_HDEVICE hDevice,
   CONST D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *pCreateView)
{
   (void)hDevice;
   (void)pCreateView;
   return sizeof(VideoProcessorView);
}

HRESULT APIENTRY
VideoVpCreateOutputView(
   D3D10DDI_HDEVICE hDevice,
   CONST D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *pCreateView,
   D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hView,
   D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW hRTView)
{
   (void)hRTView;
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   VideoProcessorView *view = ViewOf(hView.pDrvPrivate);
   if (view != NULL)
      memset(view, 0, sizeof *view);
   if (pCreateView == NULL || view == NULL) {
      VP_REJECT("CreateVideoProcessorOutputView",
                "object=output view field=%s value=NULL",
                pCreateView == NULL ? "pCreateView" : "hView.pDrvPrivate");
      return E_INVALIDARG;
   }

   /* 输出视图只收一层：两层的输出视图是立体输出，本驱动不报立体能力
    * （能力表的 StereoCaps 为 0），写原因拒绝。 */
   if (pCreateView->ArraySize != 1) {
      VP_REJECT("CreateVideoProcessorOutputView",
                "object=output view field=ArraySize value=%u expected=1 "
                "(two slices would be a stereo output, which is not reported)",
                (unsigned)pCreateView->ArraySize);
      return E_INVALIDARG;
   }

   uint32_t layers = 0;
   Resource *pRes = ResolveViewResource(pDevice, pCreateView->hDrvResource,
                                       pCreateView->MipSlice,
                                       pCreateView->FirstArraySlice,
                                       pCreateView->ArraySize,
                                       "CreateVideoProcessorOutputView", &layers);
   if (pRes == NULL)
      return E_INVALIDARG;

   if (pCreateView->hDrvVideoProcessorEnum.pDrvPrivate == NULL) {
      VP_REJECT("CreateVideoProcessorOutputView",
                "object=output view field=hDrvVideoProcessorEnum value=NULL");
      return E_INVALIDARG;
   }

   const uint32_t fmt = (uint32_t)pRes->Format;
   const uint32_t planes = ViewPlaneCount(pRes);
   uint32_t width, height;
   ViewResourceShape(pRes, &width, &height);
   view->pipe = pDevice->pipe;
   view->input = false;
   view->view_format = fmt;
   view->first_layer = pCreateView->FirstArraySlice;
   view->array_size = pCreateView->ArraySize;
   view->mip_slice = pCreateView->MipSlice;
   view->width = u_minify(width, pCreateView->MipSlice);
   view->height = u_minify(height, pCreateView->MipSlice);
   view->plane_count = planes;
   ViewRefLink(&view->ref, pRes, VIEW_VIDEO, view);
   const HRESULT refresh_hr = RefreshView(view);
   if (FAILED(refresh_hr)) {
      ReleaseView(view);
      return refresh_hr;
   }

   static unsigned created_cnt = 0;
   if (d3d10umd_log_slot(&created_cnt)) {
      DebugPrintf("video: CreateVideoProcessorOutputView format=%u %ux%u "
                  "plane=%u layer=%u mip=%u\n", fmt, view->width, view->height,
                  planes, (unsigned)pCreateView->FirstArraySlice,
                  (unsigned)pCreateView->MipSlice);
   }
   return S_OK;
}

VOID APIENTRY
VideoVpDestroyOutputView(D3D10DDI_HDEVICE hDevice,
                         D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW hView)
{
   (void)hDevice;
   LOG_ENTRYPOINT();
   ReleaseView(ViewOf(hView.pDrvPrivate));
}


/* ---- 视图的读写危险 ---- */

/* 输入视图刚被渲染目标写过时，运行时在这里要求驱动保证之后的采样读到写完的
 * 内容。本驱动的视频处理器在设备自己的 pipe 上下文上按序绘制，渲染与采样同属
 * 一个上下文、按提交次序执行，无需另发屏障或等待；这里只记一次（首因），开发板
 * 用来核对运行时确实调过这个入口。 */
VOID APIENTRY
VideoVpInputViewReadAfterWriteHazard(
   D3D10DDI_HDEVICE hDevice,
   D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW hView,
   D3D10DDI_HRESOURCE hResource)
{
   (void)hDevice;
   LOG_ENTRYPOINT();

   static unsigned cnt = 0;
   if (d3d10umd_log_slot(&cnt)) {
      DebugPrintf("video: VideoProcessorInputViewReadAfterWriteHazard no-op "
                  "object=input view hView=%p resource=%p (drawing is ordered on "
                  "the device pipe context)\n", hView.pDrvPrivate,
                  hResource.pDrvPrivate);
   }
}

/* ClearView 用：取视频处理器视图的资源与层范围。返回 0 成功，视图没建好回 -1。
 * 三种视频视图的清在 VideoResource.cpp 按资源的平面逐面做（颜色分量按格式
 * 映射到平面），这里只交所需的值。 */
extern "C" int
VideoProcessorViewSurface(void *pDrvPrivate, Resource **out_res,
                          uint32_t *out_first_layer, uint32_t *out_layer_count)
{
   if (out_res != NULL)
      *out_res = NULL;
   if (out_first_layer != NULL)
      *out_first_layer = 0;
   if (out_layer_count != NULL)
      *out_layer_count = 0;

   const VideoProcessorView *view = ViewOf(pDrvPrivate);
   Resource *res = view != NULL ? view->ref.owner : NULL;
   if (view == NULL || res == NULL || res->resource == NULL) {
      static unsigned rej_detached = 0;
      if (d3d10umd_log_slot(&rej_detached)) {
         DebugPrintf("video: VideoProcessorViewSurface REJECT object=view view=%p "
                     "field=resource value=%p pipe-resource=%p (the resource was "
                     "detached or has no current identity)\n", (void *)view,
                     (void *)res, res ? (void *)res->resource : NULL);
      }
      return -1;
   }
   if (out_res != NULL)
      *out_res = res;
   if (out_first_layer != NULL)
      *out_first_layer = view->first_layer;
   if (out_layer_count != NULL)
      *out_layer_count = view->array_size;
   return 0;
}

/* 绘制侧取对象状态：处理器对象的私有区为空时返回 NULL，否则交出 State。
 * 绘制实现（VideoProcessorBlt.cpp）按 VideoProcessorState.h 的类型解释它，
 * 只读不改。 */
extern "C" const void *
VideoProcessorBltState(void *pProcessor)
{
   const VideoProcessor *p = (const VideoProcessor *)pProcessor;
   if (p == NULL)
      return NULL;
   return &p->state;
}

/* 绘制侧取去隔行的会话槽与建处理器时用的速率转换项。槽交出私有区里的地址：执行层
 * 建会话时按它写，拆处理器时由本文件逐个销毁。 */
extern "C" int
VideoProcessorRateKind(const void *pProcessor, uint32_t *out)
{
   const VideoProcessor *p = (const VideoProcessor *)pProcessor;
   if (p == NULL || out == NULL)
      return -1;
   *out = p->rate_kind;
   return 0;
}

extern "C" struct VideoCoreDeintSession **
VideoProcessorDeintSlot(void *pProcessor, uint32_t stream)
{
   VideoProcessor *p = (VideoProcessor *)pProcessor;
   if (p == NULL || stream >= (uint32_t)kMaxStreams)
      return NULL;
   return &p->deint_sessions[stream];
}

/* 去隔行退回原因各占一位（位 18～21；位 10～17 是八个滤镜）。 */
enum { kLoggedDeintBase = 1u << 18 };

extern "C" int
VideoProcessorLogDeintOnce(void *pProcessor, uint32_t slot)
{
   VideoProcessor *p = (VideoProcessor *)pProcessor;
   if (p == NULL || slot >= (uint32_t)kVideoProcessorDeintLogSlotCount)
      return 0;
   const uint32_t bit = kLoggedDeintBase << slot;
   if ((p->logged & bit) != 0)
      return 0;
   p->logged |= bit;
   return 1;
}

/* 绘制侧取视图的平面、层范围与尺寸。输入视图交出建好的分量视图（输出视图交
 * NULL），输出视图交出每个平面的渲染目标面（数组补到 2 项，用不到的一项为零）；
 * 视图没建好时回 -1。 */
extern "C" int
VideoProcessorViewInfo(void *pView, uint32_t *out_format, uint32_t *out_width,
                       uint32_t *out_height, uint32_t *out_first_layer,
                       uint32_t *out_array_size, uint32_t *out_plane_count,
                       const struct VideoCoreVpChannels **out_channels,
                       struct pipe_surface *out_surface,
                       Resource **out_res, uint32_t *out_mip_slice)
{
   if (out_format != NULL)
      *out_format = 0;
   if (out_width != NULL)
      *out_width = 0;
   if (out_height != NULL)
      *out_height = 0;
   if (out_first_layer != NULL)
      *out_first_layer = 0;
   if (out_array_size != NULL)
      *out_array_size = 0;
   if (out_plane_count != NULL)
      *out_plane_count = 0;
   if (out_channels != NULL)
      *out_channels = NULL;
   if (out_res != NULL)
      *out_res = NULL;
   if (out_mip_slice != NULL)
      *out_mip_slice = 0;
   for (uint32_t i = 0; i < 2; i++) {
      if (out_surface != NULL)
         memset(&out_surface[i], 0, sizeof out_surface[i]);
   }

   VideoProcessorView *view = ViewOf(pView);
   if (view == NULL || FAILED(RefreshView(view)))
      return -1;

   if (out_format != NULL)
      *out_format = view->view_format;
   if (out_width != NULL)
      *out_width = view->width;
   if (out_height != NULL)
      *out_height = view->height;
   if (out_first_layer != NULL)
      *out_first_layer = view->first_layer;
   if (out_array_size != NULL)
      *out_array_size = view->array_size;
   if (out_plane_count != NULL)
      *out_plane_count = view->plane_count;
   if (out_channels != NULL && view->channels.view[0] != NULL)
      *out_channels = &view->channels;
   if (out_res != NULL)
      *out_res = view->ref.owner;
   if (out_mip_slice != NULL)
      *out_mip_slice = view->mip_slice;
   for (uint32_t i = 0; i < view->plane_count && i < 2; i++) {
      if (out_surface != NULL)
         out_surface[i] = view->surfaces.plane[i];
   }
   return 0;
}
