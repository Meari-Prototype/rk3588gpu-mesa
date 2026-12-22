/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * vcore_c.cpp --
 *    vcore_c.h 的实现：每组函数只转调 C++ 一侧的同名入口，判定都在那些头里，这里
 *    只做 C 结构与 vcore 结构之间的搬字段。C 结构的取值由 static_assert 与 C++ 一侧
 *    对齐（枚举、节点映射的布局、0xE08 缓冲的字数），对不上就编不过。
 *
 *    包含次序：先 <windows.h>（VideoCaps.h 的 dxva.h 要它的基本类型），再本层的头。
 */
// 文档：VID-D11V-CORE
#include <windows.h>

#include "vcore_c.h"

#include "vcore_state.h"
#include "VideoCaps.h"
#include "VideoProcessorState.h"
#include "vcore_decode.h"

#include <stddef.h>
#include <string.h>

/* ---- C 结构与本层的对应关系 ---- */

static_assert(sizeof(d3d10umd_vidcaps::CapsGuid) == 16,
              "profile GUID is 16 bytes, the C row carries it as uint8_t[16]");
static_assert((uint32_t)VCORE_C_UNIT_COUNT == (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_COUNT,
              "unit count matches VideoCaps.h");
static_assert((uint32_t)VCORE_C_CODEC_COUNT == (uint32_t)d3d10umd_vidcaps::CODEC_COUNT,
              "codec count matches VideoCaps.h");
static_assert((uint32_t)VCORE_C_E08_BUF_WORDS == (uint32_t)VIDEO_CORE_E08_BUF_WORDS,
              "0xE08 request buffer words match vcore_state.h");
static_assert((uint32_t)VCORE_C_E08_BUF_BYTES ==
                 (uint32_t)(VIDEO_CORE_E08_BUF_WORDS * sizeof(uint64_t)),
              "0xE08 request buffer bytes match vcore_state.h");

#define VCORE_C_CHECK_ENUM(c, cpp) \
   static_assert((int)(c) == (int)(cpp), #c " matches " #cpp)

VCORE_C_CHECK_ENUM(VCORE_C_CODEC_H264, d3d10umd_vidcaps::CODEC_H264);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_HEVC_MAIN, d3d10umd_vidcaps::CODEC_HEVC_MAIN);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_HEVC_MAIN10, d3d10umd_vidcaps::CODEC_HEVC_MAIN10);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_VP9_PROFILE0, d3d10umd_vidcaps::CODEC_VP9_PROFILE0);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_VP9_PROFILE2, d3d10umd_vidcaps::CODEC_VP9_PROFILE2);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_AV1_MAIN, d3d10umd_vidcaps::CODEC_AV1_MAIN);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_MPEG2, d3d10umd_vidcaps::CODEC_MPEG2);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_MPEG1, d3d10umd_vidcaps::CODEC_MPEG1);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_MPEG2AND1, d3d10umd_vidcaps::CODEC_MPEG2AND1);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_MPEG4_SP, d3d10umd_vidcaps::CODEC_MPEG4_SP);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_MPEG4_ASP, d3d10umd_vidcaps::CODEC_MPEG4_ASP);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_VP8, d3d10umd_vidcaps::CODEC_VP8);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_MJPEG_420, d3d10umd_vidcaps::CODEC_MJPEG_420);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_MJPEG_422, d3d10umd_vidcaps::CODEC_MJPEG_422);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_MJPEG_444, d3d10umd_vidcaps::CODEC_MJPEG_444);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_JPEG_420, d3d10umd_vidcaps::CODEC_JPEG_420);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_JPEG_422, d3d10umd_vidcaps::CODEC_JPEG_422);
VCORE_C_CHECK_ENUM(VCORE_C_CODEC_JPEG_444, d3d10umd_vidcaps::CODEC_JPEG_444);

VCORE_C_CHECK_ENUM(VCORE_C_UNIT_VDPU381, d3d10umd_vidcaps::VIDEO_UNIT_VDPU381);
VCORE_C_CHECK_ENUM(VCORE_C_UNIT_VDPU981, d3d10umd_vidcaps::VIDEO_UNIT_VDPU981);
VCORE_C_CHECK_ENUM(VCORE_C_UNIT_VEPU580, d3d10umd_vidcaps::VIDEO_UNIT_VEPU580);
VCORE_C_CHECK_ENUM(VCORE_C_UNIT_VDPU121, d3d10umd_vidcaps::VIDEO_UNIT_VDPU121);
VCORE_C_CHECK_ENUM(VCORE_C_UNIT_RKJPEGD, d3d10umd_vidcaps::VIDEO_UNIT_RKJPEGD);
VCORE_C_CHECK_ENUM(VCORE_C_UNIT_VEPU121, d3d10umd_vidcaps::VIDEO_UNIT_VEPU121);
VCORE_C_CHECK_ENUM(VCORE_C_UNIT_RGA3, d3d10umd_vidcaps::VIDEO_UNIT_RGA3);
VCORE_C_CHECK_ENUM(VCORE_C_UNIT_IEP2, d3d10umd_vidcaps::VIDEO_UNIT_IEP2);

VCORE_C_CHECK_ENUM(VCORE_C_ROW_REPORTED, d3d10umd_vidcaps::ROW_REPORTED);
VCORE_C_CHECK_ENUM(VCORE_C_ROW_LIB_NOT_READY, d3d10umd_vidcaps::ROW_LIB_NOT_READY);
VCORE_C_CHECK_ENUM(VCORE_C_ROW_OUTPUT_NOT_READY, d3d10umd_vidcaps::ROW_OUTPUT_NOT_READY);
VCORE_C_CHECK_ENUM(VCORE_C_ROW_NODE_UNAVAILABLE, d3d10umd_vidcaps::ROW_NODE_UNAVAILABLE);
VCORE_C_CHECK_ENUM(VCORE_C_ROW_SWITCH_OFF, d3d10umd_vidcaps::ROW_SWITCH_OFF);
VCORE_C_CHECK_ENUM(VCORE_C_ROW_D3D9_UNSUPPORTED, d3d10umd_vidcaps::ROW_D3D9_UNSUPPORTED);
VCORE_C_CHECK_ENUM(VCORE_C_ROW_D3D12_UNSUPPORTED, d3d10umd_vidcaps::ROW_D3D12_UNSUPPORTED);

VCORE_C_CHECK_ENUM(VCORE_C_SWITCH_H264_IDX, d3d10umd_vidcaps::SWITCH_NAME_H264_IDX);
VCORE_C_CHECK_ENUM(VCORE_C_SWITCH_HEVC_IDX, d3d10umd_vidcaps::SWITCH_NAME_HEVC_IDX);

VCORE_C_CHECK_ENUM(VCORE_C_ENGINE_TYPE_OTHER, d3d10umd_vidcaps::NODE_ENGINE_TYPE_OTHER);
VCORE_C_CHECK_ENUM(VCORE_C_ENGINE_TYPE_3D, d3d10umd_vidcaps::NODE_ENGINE_TYPE_3D);
VCORE_C_CHECK_ENUM(VCORE_C_ENGINE_TYPE_VIDEO_DECODE,
                   d3d10umd_vidcaps::NODE_ENGINE_TYPE_VIDEO_DECODE);
VCORE_C_CHECK_ENUM(VCORE_C_ENGINE_TYPE_VIDEO_ENCODE,
                   d3d10umd_vidcaps::NODE_ENGINE_TYPE_VIDEO_ENCODE);
VCORE_C_CHECK_ENUM(VCORE_C_ENGINE_TYPE_VIDEO_PROCESSING,
                   d3d10umd_vidcaps::NODE_ENGINE_TYPE_VIDEO_PROCESSING);

VCORE_C_CHECK_ENUM(VCORE_C_NODE_ADD_TAKEN, d3d10umd_vidcaps::VIDEO_NODE_ADD_TAKEN);
VCORE_C_CHECK_ENUM(VCORE_C_NODE_ADD_ORDINAL_ZERO,
                   d3d10umd_vidcaps::VIDEO_NODE_ADD_ORDINAL_ZERO);
VCORE_C_CHECK_ENUM(VCORE_C_NODE_ADD_UNKNOWN, d3d10umd_vidcaps::VIDEO_NODE_ADD_UNKNOWN);
VCORE_C_CHECK_ENUM(VCORE_C_NODE_ADD_TYPE_MISMATCH,
                   d3d10umd_vidcaps::VIDEO_NODE_ADD_TYPE_MISMATCH);
VCORE_C_CHECK_ENUM(VCORE_C_NODE_ADD_DUPLICATE, d3d10umd_vidcaps::VIDEO_NODE_ADD_DUPLICATE);

VCORE_C_CHECK_ENUM(VCORE_C_DEC_OK, VIDEO_DEC_OK);
VCORE_C_CHECK_ENUM(VCORE_C_DEC_REJECTED, VIDEO_DEC_REJECTED);
VCORE_C_CHECK_ENUM(VCORE_C_DEC_FAILED, VIDEO_DEC_FAILED);
VCORE_C_CHECK_ENUM(VCORE_C_DEC_OUT_OF_MEMORY, VIDEO_DEC_OUT_OF_MEMORY);
VCORE_C_CHECK_ENUM(VCORE_C_DEC_DEVICE_LOST, VIDEO_DEC_DEVICE_LOST);

VCORE_C_CHECK_ENUM(VCORE_C_FALLBACK_NONE, d3d10umd_vidvp::kFallbackNone);
VCORE_C_CHECK_ENUM(VCORE_C_FALLBACK_REFS_MISSING, d3d10umd_vidvp::kFallbackRefsMissing);
VCORE_C_CHECK_ENUM(VCORE_C_FALLBACK_HW_UNAVAILABLE,
                   d3d10umd_vidvp::kFallbackHwUnavailable);
VCORE_C_CHECK_ENUM(VCORE_C_FALLBACK_FORMAT, d3d10umd_vidvp::kFallbackFormat);
VCORE_C_CHECK_ENUM(VCORE_C_FALLBACK_SIZE, d3d10umd_vidvp::kFallbackSize);

VCORE_C_CHECK_ENUM(VCORE_C_DEINT_KIND_BOB, d3d10umd_vidvp::kRateKindBob);
VCORE_C_CHECK_ENUM(VCORE_C_DEINT_KIND_ADAPTIVE, d3d10umd_vidvp::kRateKindAdaptive);

#undef VCORE_C_CHECK_ENUM

/* 节点映射的 C 结构与 VideoCaps.h 的 VideoNodeMap 是同一块内存：三个入口按指针
 * 互传，布局不一致就会写错单元。 */
static_assert(sizeof(struct VcoreCNodeMap) == sizeof(d3d10umd_vidcaps::VideoNodeMap),
              "VcoreCNodeMap is the same memory as VideoNodeMap");
static_assert(offsetof(struct VcoreCNodeMap, ordinal) ==
                 offsetof(d3d10umd_vidcaps::VideoNodeMap, ordinal),
              "VcoreCNodeMap ordinal offset matches VideoNodeMap");

/* ================================================================== */
/* 一组：能力                                                          */
/* ================================================================== */

/* 五项读数按字段搬：C 结构把 ok 与四项原值放在前面，读数的五项跟在后面。 */
static void
StateToC(const d3d10umd_vidcaps::VideoState &s, struct VcoreCVideoState *out)
{
   out->size = s.Size;
   out->version = s.Version;
   out->nodes = s.Nodes;
   out->video_enable = s.VideoEnable;
   out->running = s.Running;
}

static void
StateFromC(const struct VcoreCVideoState *s, d3d10umd_vidcaps::VideoState *out)
{
   out->Size = s->size;
   out->Version = s->version;
   out->Nodes = s->nodes;
   out->VideoEnable = s->video_enable;
   out->Running = s->running;
}

void
vcore_c_e08_request(uint64_t *buf)
{
   VideoCoreVideoStateRequest(buf);
}

void
vcore_c_e08_reply(const uint64_t *buf, uint32_t nt, struct VcoreCVideoState *out)
{
   struct VideoCoreVideoState st;

   VideoCoreVideoStateReply(buf, nt, &st);
   out->ok = st.ok ? 1 : 0;
   out->nt = st.nt;
   out->status = st.status;
   out->backfill = st.backfill;
   StateToC(st.state, out);
}

int
vcore_c_node_map_add(struct VcoreCNodeMap *map, const char *name,
                     uint32_t engine_type, uint32_t ordinal)
{
   return (int)d3d10umd_vidcaps::VideoNodeMapAdd((d3d10umd_vidcaps::VideoNodeMap *)map, name,
                               engine_type, ordinal);
}

uint32_t
vcore_c_codec_node_ordinal(const struct VcoreCNodeMap *map, uint32_t codec)
{
   return d3d10umd_vidcaps::CodecNodeOrdinal(
      *(const d3d10umd_vidcaps::VideoNodeMap *)map, (d3d10umd_vidcaps::Codec)codec);
}

const char *
vcore_c_switch_name(int idx)
{
   return d3d10umd_vidcaps::SwitchName(idx);
}

int
vcore_c_switch_on(int present, uint32_t value)
{
   return d3d10umd_vidcaps::SwitchOn(present != 0, value) ? 1 : 0;
}

int
vcore_c_rga3_available(const struct VcoreCNodeMap *map, int kind, uint32_t value)
{
   if (map == 0)
      return 0;
   return d3d10umd_vidcaps::VideoNodeOrdinal(
             *(const d3d10umd_vidcaps::VideoNodeMap *)map,
             (uint32_t)d3d10umd_vidcaps::VIDEO_UNIT_RGA3) != 0u &&
             d3d10umd_vidcaps::VpHwAllowed(kind, value)
          ? 1
          : 0;
}

int
vcore_c_iep2_available(const struct VcoreCVideoState *state,
                       const struct VcoreCNodeMap *map, int kind, uint32_t value)
{
   if (state == 0 || map == 0)
      return 0;
   d3d10umd_vidcaps::VideoState st;
   StateFromC(state, &st);
   return d3d10umd_vidcaps::Iep2Available(
             st, *(const d3d10umd_vidcaps::VideoNodeMap *)map, kind, value)
          ? 1
          : 0;
}

static d3d10umd_vidcaps::ProfilePlan
PlanFromC(int h264_present, uint32_t h264_value, int hevc_present,
          uint32_t hevc_value, const struct VcoreCVideoState *state,
          const struct VcoreCNodeMap *nodes)
{
   d3d10umd_vidcaps::VideoState st;

   StateFromC(state, &st);
   return d3d10umd_vidcaps::BuildProfilePlan(
      h264_present != 0, h264_value, hevc_present != 0, hevc_value, st,
      *(const d3d10umd_vidcaps::VideoNodeMap *)nodes);
}

static void
PlanToC(const d3d10umd_vidcaps::ProfilePlan &plan, struct VcoreCProfilePlan *out)
{
   out->reported_count = plan.reportedCount;
   for (int i = 0; i < (int)d3d10umd_vidcaps::CODEC_COUNT; ++i) {
      const d3d10umd_vidcaps::ProfileRow &row = d3d10umd_vidcaps::PROFILE_TABLE[i];
      const d3d10umd_vidcaps::RowDecision &dec = plan.rows[i];

      memcpy(out->rows[i].guid, &row.guid, sizeof out->rows[i].guid);
      out->rows[i].enc = row.enc;
      out->rows[i].output_format = row.outputFormat;
      out->rows[i].output_format_alt = row.outputFormatAlt;
      out->rows[i].unit = row.unit;
      out->rows[i].reported = dec.reported ? 1 : 0;
      out->rows[i].status = (uint32_t)dec.status;
      out->rows[i].reason = d3d10umd_vidcaps::ProfileReasonText(dec.status);
   }
}

void
vcore_c_build_profile_plan(int h264_present, uint32_t h264_value,
                           int hevc_present, uint32_t hevc_value,
                           const struct VcoreCVideoState *state,
                           const struct VcoreCNodeMap *nodes,
                           struct VcoreCProfilePlan *out)
{
   PlanToC(PlanFromC(h264_present, h264_value, hevc_present, hevc_value, state,
                     nodes),
           out);
}

void
vcore_c_build_profile_plan_d3d12(int h264_present, uint32_t h264_value,
                                 int hevc_present, uint32_t hevc_value,
                                 const struct VcoreCVideoState *state,
                                 const struct VcoreCNodeMap *nodes,
                                 struct VcoreCProfilePlan *out)
{
   PlanToC(d3d10umd_vidcaps::ProfilePlanForD3d12(
              PlanFromC(h264_present, h264_value, hevc_present, hevc_value,
                        state, nodes)),
           out);
}

void
vcore_c_codec_limits(uint32_t codec, struct VcoreCCodecLimits *out)
{
   const d3d10umd_vidcaps::CodecLimits l =
      d3d10umd_vidcaps::LimitsForCodec((d3d10umd_vidcaps::Codec)codec);

   out->valid = l.valid ? 1 : 0;
   out->min_width = l.minWidth;
   out->max_width = l.maxWidth;
   out->min_height = l.minHeight;
   out->max_height = l.maxHeight;
   out->even_only = l.evenOnly ? 1 : 0;
   out->rate_width = l.rateWidth;
   out->rate_height = l.rateHeight;
   out->max_frame_rate = l.maxFrameRate;
}

int
vcore_c_decoder_size_supported(uint32_t codec, uint32_t width, uint32_t height)
{
   return d3d10umd_vidcaps::DecoderSizeSupportedFor((d3d10umd_vidcaps::Codec)codec,
                                                    width, height) ? 1 : 0;
}

void
vcore_c_caps_lists(const struct VcoreCProfilePlan *plan, char *reported,
                   size_t reported_cap, char *not_reported,
                   size_t not_reported_cap)
{
   d3d10umd_vidcaps::ProfilePlan p;

   /* VideoCoreCapsLists 只读每行的报没报与状态，编码名取 profile 表；C 结构里的行与
    * profile 表的行同序，按序搬回即可。 */
   p.reportedCount = plan->reported_count;
   for (int i = 0; i < (int)d3d10umd_vidcaps::CODEC_COUNT; ++i) {
      p.reportedGuids[i] = d3d10umd_vidcaps::PROFILE_TABLE[i].guid;
      p.rows[i].codec = d3d10umd_vidcaps::PROFILE_TABLE[i].codec;
      p.rows[i].guid = d3d10umd_vidcaps::PROFILE_TABLE[i].guid;
      p.rows[i].reported = plan->rows[i].reported != 0;
      p.rows[i].status = (d3d10umd_vidcaps::RowStatus)plan->rows[i].status;
   }
   VideoCoreCapsLists(p, reported, reported_cap, not_reported, not_reported_cap);
}

int
vcore_c_caps_summary_line(const struct VcoreCCapsSummary *s, char *buf, size_t cap)
{
   VideoCoreCapsSummary sum;

   sum.h264_switch = s->h264_switch;
   sum.h264_value = s->h264_value;
   sum.hevc_switch = s->hevc_switch;
   sum.hevc_value = s->hevc_value;
   sum.e08_ok = s->e08_ok != 0;
   sum.e08_nt = s->e08_nt;
   sum.e08_status = s->e08_status;
   sum.size = s->size;
   sum.version = s->version;
   sum.nodes = s->nodes;
   sum.video_enable = s->video_enable;
   sum.running = s->running;
   sum.node_map = s->node_map;
   sum.reported = s->reported;
   sum.not_reported = s->not_reported;
   return VideoCoreCapsSummaryLine(sum, buf, cap);
}

/* ================================================================== */
/* 二组：视频处理                                                      */
/* ================================================================== */

int
vcore_c_vp_find_format(uint32_t dxgi, struct VcoreCFormatInfo *out)
{
   const d3d10umd_vidvp::FormatInfo *info = d3d10umd_vidvp::FindFormat(dxgi);

   if (!info)
      return 0;
   out->dxgi = info->dxgi;
   out->name = info->name;
   out->support = info->support;
   out->is_yuv = info->is_yuv ? 1 : 0;
   out->packed = info->packed ? 1 : 0;
   out->byte_order = info->byte_order;
   out->range_class = info->range_class;
   return 1;
}

uint32_t
vcore_c_vp_format_support_bits(uint32_t dxgi)
{
   return d3d10umd_vidvp::FormatSupportBits(dxgi);
}

void
vcore_c_vp_get_caps(struct VcoreCVpCaps *out)
{
   const d3d10umd_vidvp::Caps caps = d3d10umd_vidvp::GetCaps();

   out->device_caps = caps.device_caps;
   out->feature_caps = caps.feature_caps;
   out->filter_caps = caps.filter_caps;
   out->input_format_caps = caps.input_format_caps;
   out->auto_stream_caps = caps.auto_stream_caps;
   out->stereo_caps = caps.stereo_caps;
   out->rate_conversion_caps_count = caps.rate_conversion_caps_count;
   out->max_input_streams = caps.max_input_streams;
   out->max_stream_states = caps.max_stream_states;
}

void
vcore_c_vp_get_filter_range(uint32_t filter, struct VcoreCFilterRange *out)
{
   const d3d10umd_vidvp::FilterRange r = d3d10umd_vidvp::GetFilterRange(filter);

   out->supported = r.supported ? 1 : 0;
   out->minimum = r.minimum;
   out->maximum = r.maximum;
   out->def = r.def;
   out->multiplier = r.multiplier;
}

void
vcore_c_vp_map_dxgi_color_space(uint32_t dxgi, struct VcoreCColorSpace *out)
{
   const d3d10umd_vidvp::VlColorSpace cs = d3d10umd_vidvp::MapDxgiColorSpace(dxgi);

   out->valid = cs.valid ? 1 : 0;
   out->reason = cs.reason;
   out->is_yuv = cs.is_yuv ? 1 : 0;
   out->tone = cs.tone ? 1 : 0;
   out->matrix = cs.matrix;
   out->range = cs.range;
   out->primaries = cs.primaries;
   out->transfer = cs.transfer;
   out->siting = cs.siting;
   out->xvycc = cs.xvycc ? 1 : 0;
   out->xvycc_ignored = cs.xvycc_ignored ? 1 : 0;
   out->type_fallback = cs.type_fallback ? 1 : 0;
}

int
vcore_c_vp_check_conversion(uint32_t input_format, uint32_t input_color_space,
                            uint32_t output_format, uint32_t output_color_space)
{
   return d3d10umd_vidvp::CheckConversion(input_format, input_color_space,
                                         output_format, output_color_space) ? 1 : 0;
}

void
vcore_c_vp_get_caps_for(int hw, struct VcoreCVpCaps *out)
{
   if (out == 0)
      return;
   const d3d10umd_vidvp::Caps caps = d3d10umd_vidvp::GetCapsFor(hw != 0);

   out->device_caps = caps.device_caps;
   out->feature_caps = caps.feature_caps;
   out->filter_caps = caps.filter_caps;
   out->input_format_caps = caps.input_format_caps;
   out->auto_stream_caps = caps.auto_stream_caps;
   out->stereo_caps = caps.stereo_caps;
   out->rate_conversion_caps_count = caps.rate_conversion_caps_count;
   out->max_input_streams = caps.max_input_streams;
   out->max_stream_states = caps.max_stream_states;
}

int
vcore_c_vp_rate_caps_at(uint32_t index, int hw, struct VcoreCRateCaps *out)
{
   if (out == 0)
      return 0;
   d3d10umd_vidvp::RateConversionCaps caps;
   if (!d3d10umd_vidvp::GetRateConversionCapsAt(index, hw != 0, &caps)) {
      memset(out, 0, sizeof(*out));
      return 0;
   }
   out->past_frames = caps.past_frames;
   out->future_frames = caps.future_frames;
   out->conversion_caps = caps.conversion_caps;
   out->itelecine_caps = caps.itelecine_caps;
   out->custom_rate_count = caps.custom_rate_count;
   return 1;
}

void
vcore_c_vp_deint_plan(const struct VcoreCDeintRequest *in,
                      struct VcoreCDeintPlan *out)
{
   if (in == 0 || out == 0)
      return;
   d3d10umd_vidvp::DeinterlaceHwRequest req;
   req.kind = in->kind;
   req.frame_format = in->frame_format;
   req.output_index = in->output_index;
   req.past_frames = in->past_frames;
   req.future_frames = in->future_frames;
   req.input_format = in->input_format;
   req.width = in->width;
   req.height = in->height;
   req.hw_available = in->hw_available != 0;

   const d3d10umd_vidvp::DeinterlaceHwPlan plan =
      d3d10umd_vidvp::ResolveDeinterlaceHw(req);
   out->base_valid = plan.base.valid ? 1 : 0;
   out->base_status = plan.base.status;
   out->base_mode = plan.base.mode;
   out->base_interlaced = plan.base.interlaced ? 1 : 0;
   out->use_iep2 = plan.use_iep2 ? 1 : 0;
   out->field_order = plan.field_order;
   out->use_dst = plan.use_dst;
   out->past_index = plan.past_index;
   out->future_index = plan.future_index;
   out->fallback = plan.fallback;
}

/* ================================================================== */
/* 三组：解码器                                                        */
/* ================================================================== */

size_t
vcore_c_dec_size(void)
{
   return sizeof(struct VideoCoreDecoder);
}

int
vcore_c_dec_build(void *core)
{
   return VideoCoreDecBuild((struct VideoCoreDecoder *)core);
}

int
vcore_c_dec_heap_bytes(uint32_t codec, uint32_t width, uint32_t height,
                       uint32_t output_dxgi, uint32_t max_dpb, uint64_t *out_bytes)
{
   return VideoCoreDecHeapBytes(codec, width, height, output_dxgi, max_dpb,
                                out_bytes);
}

void
vcore_c_dec_destroy(void *core)
{
   VideoCoreDecDestroy((struct VideoCoreDecoder *)core);
}

int
vcore_c_dec_rebind(void *core, void *home, void *job)
{
   return VideoCoreDecRebind((struct VideoCoreDecoder *)core, home, job);
}

int
vcore_c_dec_vp9_query(void *core, uint32_t index, uint64_t *out_luma,
                      uint32_t *out_width, uint32_t *out_height,
                      uint32_t *out_stride, uint32_t *out_height_aligned,
                      uint32_t *out_bit_depth)
{
   return VideoCoreDecVp9Query((struct VideoCoreDecoder *)core, index, out_luma,
                               out_width, out_height, out_stride,
                               out_height_aligned, out_bit_depth);
}

int
vcore_c_dec_vp9_import(void *core, uint32_t index, uint64_t luma,
                       uint32_t width, uint32_t height, uint32_t stride,
                       uint32_t height_aligned, uint32_t bit_depth)
{
   return VideoCoreDecVp9Import((struct VideoCoreDecoder *)core, index, luma,
                                width, height, stride, height_aligned,
                                bit_depth);
}
