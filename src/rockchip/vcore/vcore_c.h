/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_c.h --
 *    视频前端公共层的 C 外壳：D3D12 的 C 前端按 C 用的四组入口——能力（0xE08 的
 *    信封与读数、节点映射、专利开关、profile 计划、按格式的尺寸界与汇总行）、
 *    视频处理（格式表、能力、滤镜范围、颜色空间与转换核对）、解码器（建、拆、选
 *    作业槽、结束帧）与格式布局。
 *
 *    每个函数只转调 C++ 一侧的同名入口（vcore_state.h、VideoCaps.h、
 *    VideoProcessorState.h 与 vcore_decode.h），不加判定：门槛、取舍与次序都在那些
 *    头里，C 一侧与 D3D11、D3D9 走同一条路。出参结构是本层自有的 C 结构，字段与
 *    C++ 一侧同值同序；C++ 一侧在 vcore_c.cpp 里用 static_assert 核对枚举取值，
 *    没改一处转发就不必改这里。
 *
 *    格式布局直接包含 VideoFormat.h：那份头只用标准头与 static inline，按 C 编得过
 *    （vcore_c_test.c 就是 C 文件，直接包含它算布局），本头不再包一层。
 *
 *    解码器一组的入参是不透明指针：VideoCoreDecoder、VideoCoreFrameIn 与
 *    VideoCoreFrameSink 里有 C++ 类型（作业槽环、缓冲集合），由调用方的 C++ 一侧
 *    建好并填好后传进来，本层只转。接点表直接用 vcore_decode.h 的 VideoCoreOps
 *    （已是纯 C 类型），本头不另订一份。
 *
 *    依赖：标准头与 VideoFormat.h。本头按 C 与 C++ 都能包含（VideoFormat.h 之外
 *    不包含任何 vcore 的头）；实现只有 vcore_c.cpp 一份，编进静态库 rkvcore。
 */
// 文档：VID-D11V-CORE
#pragma once

#include <stdint.h>
#include <stddef.h>

#include "VideoFormat.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ================================================================== */
/* 一组：能力                                                          */
/* ================================================================== */

/* 视频单元号（与 VideoCaps.h 的 VideoUnit 同值）。内核按起来了的单元依次编节点序，
 * 单元号不随节点序变。 */
enum VcoreCVideoUnit {
   VCORE_C_UNIT_VDPU381 = 1,  /* H.264、HEVC、VP9 解码（vdec0） */
   VCORE_C_UNIT_VDPU981 = 2,  /* AV1 解码 */
   VCORE_C_UNIT_VEPU580 = 3,  /* 编码核 0 */
   VCORE_C_UNIT_VDPU121 = 4,  /* MPEG-1/2、MPEG-4、H.263、VP8 解码 */
   VCORE_C_UNIT_RKJPEGD = 5,  /* JPEG 解码 */
   VCORE_C_UNIT_VEPU121 = 6,  /* 四核 JPEG 编码：用户态不用，名字表里没有名字 */
   VCORE_C_UNIT_RGA3 = 7,    /* RGA3：两核二维加速，视频处理分流用 */
   VCORE_C_UNIT_IEP2 = 8     /* IEP2：硬件去隔行（I5O2 运动自适应），视频处理用 */
};
enum { VCORE_C_UNIT_COUNT = 8 };

/* 编码格式号（与 VideoCaps.h 的 Codec 同值与同序：profile 表的次序）。 */
enum VcoreCCodec {
   VCORE_C_CODEC_H264 = 0,
   VCORE_C_CODEC_HEVC_MAIN = 1,
   VCORE_C_CODEC_HEVC_MAIN10 = 2,
   VCORE_C_CODEC_VP9_PROFILE0 = 3,
   VCORE_C_CODEC_VP9_PROFILE2 = 4,
   VCORE_C_CODEC_AV1_MAIN = 5,
   VCORE_C_CODEC_MPEG2 = 6,
   VCORE_C_CODEC_MPEG1 = 7,
   VCORE_C_CODEC_MPEG2AND1 = 8,
   VCORE_C_CODEC_MPEG4_SP = 9,
   VCORE_C_CODEC_MPEG4_ASP = 10,
   VCORE_C_CODEC_VP8 = 11,
   VCORE_C_CODEC_MJPEG_420 = 12,
   VCORE_C_CODEC_MJPEG_422 = 13,
   VCORE_C_CODEC_MJPEG_444 = 14,
   VCORE_C_CODEC_JPEG_420 = 15,
   VCORE_C_CODEC_JPEG_422 = 16,
   VCORE_C_CODEC_JPEG_444 = 17,
   VCORE_C_CODEC_COUNT = 18
};

/* profile 计划一行的状态（与 VideoCaps.h 的 RowStatus 同值）。原因短词见
 * vcore_c_build_profile_plan 的 reason 出参。d3d9_unsupported 只出现在按 D3D9 的
 * 表列过滤之后的计划里（D3D12 与 D3D11 的计划不产生它）；d3d12_unsupported 只
 * 出现在 vcore_c_build_profile_plan_d3d12 的计划里（MPEG-1 一行）。 */
enum VcoreCRowStatus {
   VCORE_C_ROW_REPORTED = 0,
   VCORE_C_ROW_LIB_NOT_READY = 1,
   VCORE_C_ROW_OUTPUT_NOT_READY = 2,
   VCORE_C_ROW_NODE_UNAVAILABLE = 3,
   VCORE_C_ROW_SWITCH_OFF = 4,
   VCORE_C_ROW_D3D9_UNSUPPORTED = 5,
   VCORE_C_ROW_D3D12_UNSUPPORTED = 6
};

/* 节点元数据里的引擎类型（与 VideoCaps.h 的同名枚举同值）：加节点时按名字表核对。 */
enum VcoreCEngineType {
   VCORE_C_ENGINE_TYPE_OTHER = 0,
   VCORE_C_ENGINE_TYPE_3D = 1,
   VCORE_C_ENGINE_TYPE_VIDEO_DECODE = 2,
   VCORE_C_ENGINE_TYPE_VIDEO_ENCODE = 3,
   VCORE_C_ENGINE_TYPE_VIDEO_PROCESSING = 4
};

/* 加一个节点的结果（与 VideoCaps.h 的 VideoNodeAddResult 同值）。 */
enum VcoreCNodeAddResult {
   VCORE_C_NODE_ADD_TAKEN = 0,
   VCORE_C_NODE_ADD_ORDINAL_ZERO = 1,
   VCORE_C_NODE_ADD_UNKNOWN = 2,
   VCORE_C_NODE_ADD_TYPE_MISMATCH = 3,
   VCORE_C_NODE_ADD_DUPLICATE = 4
};

/* 两个专利开关的下标（与 VideoCaps.h 的 SWITCH_NAME_*_IDX 同值）。 */
enum { VCORE_C_SWITCH_H264_IDX = 0, VCORE_C_SWITCH_HEVC_IDX = 1 };

/* 0xE08 请求缓冲的字节数与 64 位字数。缓冲是信封头（32 字节）加契约头当前版本
 * （版本 10）的出参（1400 字节），按 8 字节取整。内核按缓冲容量回能放下的最高版本，
 * 缓冲按当前版本开才能收到整份；读数只取前五项，回较早的版本（例如版本 9 的 1352
 * 字节）时照样能读。
 * 这里写数值而不按 sizeof(rkgpu_video_state) 算：本头只依赖标准头与 VideoFormat.h，
 * D3D12 的 C 前端与单测包含它时不必带上契约头。vcore_c.cpp 用 static_assert 与
 * vcore_state.h 的 VIDEO_CORE_E08_BUF_WORDS（按契约头 sizeof 算出）核对，契约头加
 * 版本时那里编不过，两处一起改。 */
enum { VCORE_C_E08_BUF_BYTES = 1432, VCORE_C_E08_BUF_WORDS = 179 };

/* 节点映射：ordinal[单元号 - 1] 是该单元的节点序，0 表示没有该单元的节点。 */
struct VcoreCNodeMap
{
   uint32_t ordinal[VCORE_C_UNIT_COUNT];
};

/* 一次 0xE08 读回的读数。ok 表示通道与信封都成功且内核回填不少于版本 1 的出参
 * 长度；ok 时五项是读数，否则全 0。nt、status 与 backfill 是读回时的原值。 */
struct VcoreCVideoState
{
   int      ok;
   uint32_t nt;
   uint32_t status;
   uint32_t backfill;
   uint32_t size;
   uint32_t version;
   uint32_t nodes;
   uint32_t video_enable;
   uint32_t running;
};

/* 填 0xE08 VIDEO_STATE 的请求：buf 是 VCORE_C_E08_BUF_WORDS 个 64 位字（清零后写
 * 信封头）。通道返回之后用下面的函数取读数。 */
void
vcore_c_e08_request(uint64_t *buf);

/* 从同一块缓冲取读数（门槛见 vcore_state.h 的 VideoCoreParseVideoState）。nt 是
 * 转义通道的返回值，成功记 0。 */
void
vcore_c_e08_reply(const uint64_t *buf, uint32_t nt, struct VcoreCVideoState *out);

/* 加一个节点（判定次序见 VideoCaps.h 的 VideoNodeMapAdd；只有
 * VCORE_C_NODE_ADD_TAKEN 改 *map）。 */
int
vcore_c_node_map_add(struct VcoreCNodeMap *map, const char *name,
                     uint32_t engine_type, uint32_t ordinal);

/* 一个编码格式所在单元的节点序；没有该单元的节点回 0。 */
uint32_t
vcore_c_codec_node_ordinal(const struct VcoreCNodeMap *map, uint32_t codec);

/* 专利开关的值名（idx 取 VCORE_C_SWITCH_*_IDX）。 */
const char *
vcore_c_switch_name(int idx);

/* 开关"存在且为 1 才开"的判定：present 为 0 时为关。 */
int
vcore_c_switch_on(int present, uint32_t value);

/* 视频处理能否交给 RGA3：节点映射里单元 7（VCORE_C_UNIT_RGA3）有节点序、且
 * VideoVpHw 的读数允许（VideoCaps.h 的 VpHwAllowed：只有读到 DWORD 且值为 0 时
 * 不允许）时回 1，否则回 0。kind 取 VideoCaps.h 的 SWITCH_KIND_*，value 是读到的
 * DWORD。map 为空时回 0。 */
int
vcore_c_rga3_available(const struct VcoreCNodeMap *map, int kind, uint32_t value);

/* IEP2 能否用于自适应去隔行：0xE08 读数被认、节点映射里单元 8
 * （VCORE_C_UNIT_IEP2）有节点序、VideoVpHw 的读数允许（同 VpHwAllowed 的口径）
 * 时回 1，否则回 0（判定见 VideoCaps.h 的 Iep2Available）。state 或 map 为空时
 * 回 0。kind 取 VideoCaps.h 的 SWITCH_KIND_*，value 是读到的 DWORD。 */
int
vcore_c_iep2_available(const struct VcoreCVideoState *state,
                       const struct VcoreCNodeMap *map, int kind, uint32_t value);

/* profile 计划的一行：GUID 16 字节（与 GUID 同布局）、编码格式名、主输出格式与第二种
 * 输出格式（0 = 只有一种）、解码它的视频单元号、报没报、状态号与原因短词。 */
struct VcoreCProfileRow
{
   uint8_t     guid[16];
   const char *enc;
   uint32_t    output_format;
   uint32_t    output_format_alt;
   uint32_t    unit;
   int         reported;
   uint32_t    status;
   const char *reason;   /* 原因短词（VideoCaps.h 的 ProfileReasonText） */
};

/* 一次 plan：报出的行数与 18 行（次序即 profile 表的次序）。 */
struct VcoreCProfilePlan
{
   uint32_t               reported_count;
   struct VcoreCProfileRow rows[VCORE_C_CODEC_COUNT];
};

/* 按两开关读数、0xE08 读数与节点映射算出要报的 profile 与每行原因（判定次序见
 * VideoCaps.h 的 BuildProfilePlan）。state 与 nodes 可为同一份读数的 C 结构。 */
void
vcore_c_build_profile_plan(int h264_present, uint32_t h264_value,
                           int hevc_present, uint32_t hevc_value,
                           const struct VcoreCVideoState *state,
                           const struct VcoreCNodeMap *nodes,
                           struct VcoreCProfilePlan *out);

/* 同一组入参的 D3D12 计划：在上面的结果里滤掉 D3D12 没有定义的 MPEG-1 一行（见
 * VideoCaps.h 的 ProfilePlanForD3d12）。D3D12 的能力回答、建解码器与建堆都取它。 */
void
vcore_c_build_profile_plan_d3d12(int h264_present, uint32_t h264_value,
                                 int hevc_present, uint32_t hevc_value,
                                 const struct VcoreCVideoState *state,
                                 const struct VcoreCNodeMap *nodes,
                                 struct VcoreCProfilePlan *out);

/* 一个编码格式的解码尺寸界与像素率界。valid 为假表示该格式没有界（一律答不支持）；
 * even_only 为真时宽高必须是偶数。 */
struct VcoreCCodecLimits
{
   int      valid;
   uint32_t min_width;
   uint32_t max_width;
   uint32_t min_height;
   uint32_t max_height;
   int      even_only;
   uint32_t rate_width;
   uint32_t rate_height;
   uint32_t max_frame_rate;
};

/* 按编码格式取尺寸界与像素率界（VideoCaps.h 第 5 块的 LimitsForCodec）。 */
void
vcore_c_codec_limits(uint32_t codec, struct VcoreCCodecLimits *out);

/* 按编码格式核解码尺寸：在界内且满足偶数要求回 1，否则回 0。 */
int
vcore_c_decoder_size_supported(uint32_t codec, uint32_t width, uint32_t height);

/* 汇总行的输入：两开关的短词与取值、0xE08 的五项读数与两个原值、节点映射一段与两个
 * 已经拼好的列表（见下面的 vcore_c_caps_lists）。字符串为 NULL 时按 not-read 写。 */
struct VcoreCCapsSummary
{
   const char *h264_switch;
   unsigned    h264_value;
   const char *hevc_switch;
   unsigned    hevc_value;
   int         e08_ok;
   unsigned    e08_nt;
   unsigned    e08_status;
   unsigned    size;
   unsigned    version;
   unsigned    nodes;
   unsigned    video_enable;
   unsigned    running;
   const char *node_map;
   const char *reported;
   const char *not_reported;
};

/* 按 plan 拼两个列表：报了的行写编码名，没报的行写"编码名:原因"，各项以 ';'
 * 分隔；容量不够时截断（以 0 结尾）。两个容量不为 0。按 18 行取容量：报出的一侧
 * 最多 215 字符（18 个编码名加 17 个分隔号），没报的一侧最多 629 字符（每行都写
 * 最长的原因短词），调用方给 1,024 字节即放得下。 */
void
vcore_c_caps_lists(const struct VcoreCProfilePlan *plan, char *reported,
                   size_t reported_cap, char *not_reported,
                   size_t not_reported_cap);

/* 汇总行正文（不带调用方的前缀与换行）：返回 snprintf 的结果；cap 为 0 时不写。 */
int
vcore_c_caps_summary_line(const struct VcoreCCapsSummary *s, char *buf, size_t cap);

/* ================================================================== */
/* 二组：视频处理                                                      */
/* ================================================================== */

/* 视频处理器的一种格式（与 VideoProcessorState.h 的 FormatInfo 同值）。support 是
 * D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT 的位（0x1 输入、0x2 输出）。 */
struct VcoreCFormatInfo
{
   uint32_t    dxgi;
   const char *name;
   uint32_t    support;
   int         is_yuv;
   int         packed;
   const char *byte_order;
   uint32_t    range_class;
};

/* 查格式；不在表里回 0（此时不改 *out）。 */
int
vcore_c_vp_find_format(uint32_t dxgi, struct VcoreCFormatInfo *out);

/* 格式支持位；未知格式回 0。 */
uint32_t
vcore_c_vp_format_support_bits(uint32_t dxgi);

/* 与 D3D11_1DDI_VIDEO_PROCESSOR_CAPS 同字段、同次序。 */
struct VcoreCVpCaps
{
   uint32_t device_caps;
   uint32_t feature_caps;
   uint32_t filter_caps;
   uint32_t input_format_caps;
   uint32_t auto_stream_caps;
   uint32_t stereo_caps;
   uint32_t rate_conversion_caps_count;
   uint32_t max_input_streams;
   uint32_t max_stream_states;
};

/* 本驱动报的能力（VideoProcessorState.h 的 GetCaps）。 */
void
vcore_c_vp_get_caps(struct VcoreCVpCaps *out);

/* 一个滤镜的范围（与 D3D11_1DDI_VIDEO_PROCESSOR_FILTER_RANGE 同字段，另加 DDI 没有
 * 的 supported）。 */
struct VcoreCFilterRange
{
   int     supported;
   int32_t minimum;
   int32_t maximum;
   int32_t def;
   float   multiplier;
};

/* 一个滤镜的范围；filter 是 VideoProcessorState.h 的 kFilterIndex*。 */
void
vcore_c_vp_get_filter_range(uint32_t filter, struct VcoreCFilterRange *out);

/* 一侧的颜色空间对照到 vl 的读数（与 VideoProcessorState.h 的 VlColorSpace 同值）。 */
struct VcoreCColorSpace
{
   int      valid;
   uint32_t reason;
   int      is_yuv;
   int      tone;
   uint32_t matrix;
   uint32_t range;
   uint32_t primaries;
   uint32_t transfer;
   uint32_t siting;
   int      xvycc;
   int      xvycc_ignored;
   int      type_fallback;
};

/* 2.0 的 DXGI 色彩空间对照到 vl（VideoProcessorState.h 的 MapDxgiColorSpace）。 */
void
vcore_c_vp_map_dxgi_color_space(uint32_t dxgi, struct VcoreCColorSpace *out);

/* 2.0 的格式转换核对：两侧格式的方向、两侧颜色空间与格式的类型都要相符。回 1 支持，
 * 回 0 不支持（原因见 VideoProcessorState.h 的 CheckConversionReason）。 */
int
vcore_c_vp_check_conversion(uint32_t input_format, uint32_t input_color_space,
                            uint32_t output_format, uint32_t output_color_space);

/* 与 D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS 同字段、同次序（与
 * VideoProcessorState.h 的 RateConversionCaps 同值同序）。 */
struct VcoreCRateCaps
{
   uint32_t past_frames;
   uint32_t future_frames;
   uint32_t conversion_caps;
   uint32_t itelecine_caps;
   uint32_t custom_rate_count;
};

/* 本驱动报的能力：hw 非 0（IEP2 可用）时两项速率转换，否则与
 * vcore_c_vp_get_caps 逐字段相同（VideoProcessorState.h 的 GetCapsFor）。 */
void
vcore_c_vp_get_caps_for(int hw, struct VcoreCVpCaps *out);

/* 第 index 项速率转换能力（VideoProcessorState.h 的 GetRateConversionCapsAt）。hw
 * 非 0 时第 0 项是自适应（过去 1 帧、将来 1 帧、bob | 自适应 | 运动补偿）、第 1 项
 * 是 bob；hw 为 0 时只有第 0 项。越界回 0 并把 *out 清零，取到回 1。 */
int
vcore_c_vp_rate_caps_at(uint32_t index, int hw, struct VcoreCRateCaps *out);

/* 速率转换项的做法（与 VideoProcessorState.h 的 RateConversionKind 同值）。调用方建
 * 处理器时记下用的是第几项，判定时经 VcoreCDeintRequest 的 kind 传进来。 */
enum VcoreCDeintKind {
   VCORE_C_DEINT_KIND_BOB = 0,
   VCORE_C_DEINT_KIND_ADAPTIVE = 1
};

/* 一次去隔行判定的输入（与 VideoProcessorState.h 的 DeinterlaceHwRequest 同值同序；
 * 布尔量在 C 一侧是 int）。 */
struct VcoreCDeintRequest
{
   uint32_t kind;
   uint32_t frame_format;
   uint32_t output_index;
   uint32_t past_frames;
   uint32_t future_frames;
   uint32_t input_format;
   uint32_t width;
   uint32_t height;
   int      hw_available;
};

/* 退回 bob 的原因（与 VideoProcessorState.h 的 DeinterlaceFallback 同值）。
 * VCORE_C_FALLBACK_NONE 表示没有退回。 */
enum VcoreCDeintFallback {
   VCORE_C_FALLBACK_NONE = 0,
   VCORE_C_FALLBACK_REFS_MISSING = 1,
   VCORE_C_FALLBACK_HW_UNAVAILABLE = 2,
   VCORE_C_FALLBACK_FORMAT = 3,
   VCORE_C_FALLBACK_SIZE = 4
};

/* 一次去隔行判定的结果（VideoProcessorState.h 的 DeinterlaceHwPlan 的 C 镜像；
 * base 的四个字段平铺）。base_mode 取 VideoProcessorState.h 的 BltDeinterlace；
 * fallback 取 DeinterlaceFallback：0 none、1 refs-missing、2 hw-unavailable、
 * 3 format、4 size。 */
struct VcoreCDeintPlan
{
   int      base_valid;
   uint32_t base_status;
   uint32_t base_mode;
   int      base_interlaced;
   int      use_iep2;
   uint32_t field_order;
   uint32_t use_dst;
   uint32_t past_index;
   uint32_t future_index;
   uint32_t fallback;
};

/* 去隔行判定（VideoProcessorState.h 的 ResolveDeinterlaceHw，判定次序见那里）。
 * in 或 out 为空时什么都不做。 */
void
vcore_c_vp_deint_plan(const struct VcoreCDeintRequest *in,
                      struct VcoreCDeintPlan *out);

/* ================================================================== */
/* 三组：解码器                                                        */
/* ================================================================== */

/* 一帧收尾的结果（与 vcore_decode.h 的 VideoCoreDecOutcome 同值）。 */
enum VcoreCDecResult {
   VCORE_C_DEC_OK = 0,
   VCORE_C_DEC_REJECTED = 1,
   VCORE_C_DEC_FAILED = 2,
   VCORE_C_DEC_OUT_OF_MEMORY = 3,
   VCORE_C_DEC_DEVICE_LOST = 4
};

struct VcoreCDecOutcome
{
   uint32_t    result;
   const char *stage;
   uint64_t    fence;
};

/* 解码器对象的字节数：C 一侧据此分配，字段由 C++ 一侧填（VideoCoreDecoder 的
 * "调用方填"各项里有接点表与日志入口名）。 */
size_t
vcore_c_dec_size(void);

/* 按 codec 建块与跨帧状态（VideoCoreDecBuild）。成功回 0。 */
int
vcore_c_dec_build(void *core);

/* 解码器堆的块大小之和（VideoCoreDecHeapBytes）：按编码格式、样本宽高、输出格式
 * 与 MaxDecodePictureBufferCount 算 D3D12 建解码器堆要建的各块的大小之和（行缓冲、
 * 四个作业槽的码流块与私有表、每个表面号的 colmv、10 位输出两行每个表面号的紧凑
 * 参考面、AV1 的解码器级块与每个纹理号的内部参考面与 CDF 副本）。D3D12 的
 * DECODER_HEAP_SIZE 能力回答与建堆用它，D3D11、D3D9 不调。成功回 0 并写
 * *out_bytes；尺寸或输出格式被布局层拒绝（含 output_dxgi 不是 AV1 收的 NV12、
 * P010）回非 0，不写 *out_bytes。 */
int
vcore_c_dec_heap_bytes(uint32_t codec, uint32_t width, uint32_t height,
                       uint32_t output_dxgi, uint32_t max_dpb, uint64_t *out_bytes);

/* 拆一份解码器（VideoCoreDecDestroy）。 */
void
vcore_c_dec_destroy(void *core);

/* 换解码器绑定的两份上下文句柄或解绑（VideoCoreDecRebind）：回 0 成功，-ENODEV
 * 设备丢失（已上报），其它非 0 是等待的返回值。 */
int
vcore_c_dec_rebind(void *core, void *home, void *job);

/* 另一个解码器堆里表面号 index 的参考（VideoCoreDecVp9Query）：回 0 成功并写出亮度
 * 地址、图像宽高、行距、对齐高度与位深，非 0 表示不是 VP9、没建成或这一号没有记入。 */
int
vcore_c_dec_vp9_query(void *core, uint32_t index, uint64_t *out_luma,
                      uint32_t *out_width, uint32_t *out_height,
                      uint32_t *out_stride, uint32_t *out_height_aligned,
                      uint32_t *out_bit_depth);

/* 把那个堆里表面号 index 的参考记进本堆的 VP9 表（VideoCoreDecVp9Import）：回 0
 * 成功，非 0 表示入参不合或不是 VP9 解码器。 */
int
vcore_c_dec_vp9_import(void *core, uint32_t index, uint64_t luma,
                       uint32_t width, uint32_t height, uint32_t stride,
                       uint32_t height_aligned, uint32_t bit_depth);

#ifdef __cplusplus
} /* extern "C" */
#endif
