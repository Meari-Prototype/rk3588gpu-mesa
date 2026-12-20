/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 视频处理的 RGA3 硬件分流实现（模块文档 rk3588gpu-win/docs/video/d3d12-video/）。
 *
 * 两段职责分在同一文件，保证录制期与执行期共享同一套中立描述结构：
 *   1. 录制期预判与打包：检查开关与节点可用性（VideoVpHw = 0 或节点不可用时不调
 *      判定、不写日志，直接交还 PanVK），再检查处理器是否已停用、是否启用了
 *      查找表复合级；以上通过后将本帧参数与平面偏移换算为公共层的
 *      struct vcore_rga3_route_in，用占位基址调 vcore_rga3_route 预判。通过时
 *      把基址清 0 的中立描述与资源句柄、面内偏移存进硬件段记录。
 *   2. 执行期取址、写表与提交：从段记录取回各面的资源句柄与偏移，经 S1 接口
 *      d3d12_video_res_va32 取真实 32 位地址，拼出最终地址后再调 vcore_rga3_route
 *      与 rga3_build 写 48 条寄存器写表，并在 D3D12_VIDEO_ROLE_HW_RGA3 上提交并
 *      接力栅栏。S1 取址失败、最终判定不过或建表不过按处理器每原因首次写日志
 *      后返回 S_FALSE 走后备 PanVK；submit/join 非设备丢失失败时原子置位处理器的
 *      rga3_disabled 并写日志后返回 S_FALSE，设备丢失原码返回停止本批。
 *
 * 文档：VID-D12V
 */

#include "d3d12_video_vp.h"

#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_removed_rules.h"
#include "d3d12_resource.h"
#include "d3d12_video_exec.h"
#include "d3d12_video_facts.h"
#include "d3d12_video_res.h"
#include "d3d12_video_vp_rules.h"
#include "d3d12_vp_hw.h"

#include "rockchip/rga3/rga3.h"
#include "rockchip/vcore/vcore_c.h"
#include "rockchip/vcore/vcore_rga3_route.h"

#include "util/u_atomic.h"

#include <limits.h>
#include <string.h>

/* 录制预判阶段使用的 32 位占位基址：与真实 VA 无关，只需保证在 4 GB 地址线以下
 * 且满足 RGA3 16 字节对齐，使面内偏移与宽高对齐问题在录制期就能暴露。 */
#define VP_RGA3_PROBE_BASE 0x00100000ull

/* 公共层 VideoProcessorState.h 的 VlMatrix / VlRange / VlPrimaries / VlTransfer
 * 常量值（本文件按 C11 编译，不直接包含 C++ 头）。 */
#define VP_VL_MATRIX_RGB        0u
#define VP_VL_MATRIX_BT709      1u
#define VP_VL_MATRIX_BT470BG    5u
#define VP_VL_MATRIX_SMPTE170M  6u
#define VP_VL_MATRIX_BT2020_NCL 9u

#define VP_VL_RANGE_REDUCED     1u
#define VP_VL_RANGE_FULL        2u

#define VP_VL_PRIMARIES_BT709     1u
#define VP_VL_PRIMARIES_SMPTE170M 6u

#define VP_VL_TRANSFER_BT709      1u
#define VP_VL_TRANSFER_GAMMA22    4u

/* 处理器对象上按原因去重日志的槽位（存在 proc->rga3_log_mask，共不超过 30 位）。 */
enum vp_rga3_log_bit {
   VP_RGA3_LOG_DISABLED = 0u,
   VP_RGA3_LOG_LUT_COMPOSITE = 1u,
   VP_RGA3_LOG_INPUT_VA = 2u,
   VP_RGA3_LOG_OUTPUT_VA = 3u,
   VP_RGA3_LOG_SUBMIT_FAIL = 4u,
   VP_RGA3_LOG_JOIN_FAIL = 5u,
   VP_RGA3_LOG_BAD_REC = 6u,
};

struct d3d12_vp_rga3_surf_rec {
   const struct d3d12_resource *res;
   uint32_t subresource;
   uint64_t y_offset;
   uint64_t c_offset;
   uint8_t has_c;
};

struct d3d12_vp_rga3_rec {
   struct vcore_rga3_route_in route_in;
   struct d3d12_vp_rga3_surf_rec in_surf[VCORE_RGA3_ROUTE_MAX_LAYERS];
   struct d3d12_vp_rga3_surf_rec out_surf;
};

struct vp_rga3_cs_info {
   int valid;
   int tone;
   uint32_t primaries;
   uint32_t transfer;
   uint32_t rga_cs;
};

/* 在掩码里原子认领一个日志位：同一位首次返回真，之后返回假。限制在 0..30 位
 * 内，避免 32 位有符号整数移位越界。 */
static bool
vp_rga3_claim_log_bit(int32_t *mask, uint32_t bit_index)
{
   uint32_t bit = 1u << (bit_index < 30u ? bit_index : 30u);
   int32_t old_val, next_val;

   if (mask == NULL)
      return true;
   do {
      old_val = p_atomic_read(mask);
      if (((uint32_t)old_val & bit) != 0u)
         return false;
      next_val = (int32_t)((uint32_t)old_val | bit);
   } while (p_atomic_cmpxchg(mask, old_val, next_val) != old_val);
   return true;
}

static float
vp_rga3_clamp_alpha(float a)
{
   if (!(a >= 0.0f))
      return 0.0f;
   if (a > 1.0f)
      return 1.0f;
   return a;
}

static int
vp_rga3_fmt_is_yuv(enum d3d12_video_vp_fmt fmt)
{
   switch (fmt) {
   case D3D12_VIDEO_VP_FMT_NV12:
   case D3D12_VIDEO_VP_FMT_P010:
   case D3D12_VIDEO_VP_FMT_YUY2:
   case D3D12_VIDEO_VP_FMT_AYUV:
      return 1;
   default:
      return 0;
   }
}

/* 与公共层 VideoRga3Route.h 的 VcoreRga3CsOf 逐分支等价。 */
static uint32_t
vp_rga3_cs_enum_of(uint32_t valid, uint32_t matrix, uint32_t range)
{
   if (!valid)
      return VCORE_RGA3_CS_NONE;

   if (matrix == VP_VL_MATRIX_RGB) {
      if (range == VP_VL_RANGE_FULL)
         return RGA3_CS_RGB_FULL;
      if (range == VP_VL_RANGE_REDUCED)
         return RGA3_CS_RGB_LIMITED;
      return VCORE_RGA3_CS_NONE;
   }

   if (range == VP_VL_RANGE_REDUCED) {
      switch (matrix) {
      case VP_VL_MATRIX_SMPTE170M:
         return RGA3_CS_601_LIMITED;
      case VP_VL_MATRIX_BT709:
         return RGA3_CS_709_LIMITED;
      case VP_VL_MATRIX_BT2020_NCL:
         return RGA3_CS_2020_LIMITED;
      default:
         return VCORE_RGA3_CS_NONE;
      }
   }
   if (range == VP_VL_RANGE_FULL) {
      switch (matrix) {
      case VP_VL_MATRIX_SMPTE170M:
         return RGA3_CS_601_FULL;
      case VP_VL_MATRIX_BT709:
         return RGA3_CS_709_FULL;
      case VP_VL_MATRIX_BT2020_NCL:
         return RGA3_CS_2020_FULL;
      default:
         return VCORE_RGA3_CS_NONE;
      }
   }
   return VCORE_RGA3_CS_NONE;
}

/* 经 C 外壳查 DXGI 色彩空间，并与 VideoProcessorState.h 的 ResolveColorSpace
 * 保持同一套“类型不符时的 11.1 缺省回退”。 */
static void
vp_rga3_resolve_cs(uint32_t dxgi_cs, uint32_t dxgi_fmt,
                   struct vp_rga3_cs_info *out)
{
   struct VcoreCColorSpace cs;
   enum d3d12_video_vp_fmt vp_fmt = d3d12_video_vp_fmt_of_dxgi(dxgi_fmt);
   int is_yuv = vp_rga3_fmt_is_yuv(vp_fmt);

   memset(&cs, 0, sizeof(cs));
   memset(out, 0, sizeof(*out));
   vcore_c_vp_map_dxgi_color_space(dxgi_cs, &cs);

   if (cs.valid != 0 && cs.is_yuv != is_yuv) {
      out->valid = 1;
      out->tone = 0;
      if (is_yuv != 0) {
         out->primaries = VP_VL_PRIMARIES_BT709;
         out->transfer = VP_VL_TRANSFER_BT709;
         out->rga_cs = RGA3_CS_601_LIMITED;
      } else {
         out->primaries = VP_VL_PRIMARIES_BT709;
         out->transfer = VP_VL_TRANSFER_GAMMA22;
         out->rga_cs = RGA3_CS_RGB_FULL;
      }
      return;
   }

   out->valid = cs.valid;
   out->tone = cs.tone;
   out->primaries = cs.primaries;
   out->transfer = cs.transfer;
   out->rga_cs = vp_rga3_cs_enum_of((uint32_t)cs.valid, cs.matrix, cs.range);
}

static uint32_t
vp_rga3_eff_primaries(uint32_t p)
{
   return p == VP_VL_PRIMARIES_SMPTE170M ? VP_VL_PRIMARIES_BT709 : p;
}

static uint32_t
vp_rga3_filter_flags(uint32_t enabled_flags, const INT *levels)
{
   uint32_t flags = 0u;
   uint32_t i;

   for (i = 0u; i < 4u; ++i) {
      struct VcoreCFilterRange range;

      if ((enabled_flags & (1u << i)) == 0u)
         continue;
      memset(&range, 0, sizeof(range));
      vcore_c_vp_get_filter_range(i, &range);
      if (levels[i] != range.def)
         flags |= (1u << i);
   }
   return flags;
}

static void
vp_rga3_clip_rect(const RECT *r, uint32_t bound_w, uint32_t bound_h,
                  int32_t out[4])
{
   int64_t left = (int64_t)r->left;
   int64_t top = (int64_t)r->top;
   int64_t right = (int64_t)r->right;
   int64_t bottom = (int64_t)r->bottom;

   if (left < 0)
      left = 0;
   if (top < 0)
      top = 0;
   if (right > (int64_t)bound_w)
      right = (int64_t)bound_w;
   if (bottom > (int64_t)bound_h)
      bottom = (int64_t)bound_h;
   if (right <= left || bottom <= top) {
      out[0] = 0;
      out[1] = 0;
      out[2] = 0;
      out[3] = 0;
      return;
   }
   out[0] = (int32_t)left;
   out[1] = (int32_t)top;
   out[2] = (int32_t)right;
   out[3] = (int32_t)bottom;
}

static void
vp_rga3_fill_surf(const struct d3d12_resource *res, uint32_t subresource,
                  const struct d3d12_video_vp_planes *planes,
                  struct d3d12_vp_rga3_surf_rec *srec,
                  struct vcore_rga3_surf *surf)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc =
      res != NULL ? d3d12_resource_desc(res) : NULL;
   uint64_t base = res != NULL ? d3d12_resource_address(res) : 0u;
   uint64_t y_va = planes->plane[0].gpu_va;
   uint64_t c_va = planes->plane[1].gpu_va;

   memset(srec, 0, sizeof(*srec));
   memset(surf, 0, sizeof(*surf));
   srec->res = res;
   srec->subresource = subresource;

   if (desc == NULL || base == 0u || y_va == 0u || y_va < base)
      return;
   srec->y_offset = y_va - base;
   if (c_va != 0u) {
      if (c_va < base)
         return;
      srec->c_offset = c_va - base;
      srec->has_c = 1u;
   }

   surf->valid = 1u;
   surf->linear = planes->plane[0].linear;
   surf->pitch = planes->plane[0].pitch;
   surf->width = (uint32_t)desc->Width;
   surf->height = (uint32_t)desc->Height;
}

/* 把基础 VA 与面内偏移合成为 32 位 RGA3 地址；若加法越出 32 位地址空间，钳到
 * >= RGA3_ADDRESS_LIMIT 的 16 字节对齐值，避免 32 位截断后意外绕回。 */
static void
vp_rga3_bind_addr(uint64_t base_va, const struct d3d12_vp_rga3_surf_rec *srec,
                  struct vcore_rga3_surf *surf)
{
   uint64_t y_full;

   if (surf->valid == 0u || base_va == 0u) {
      surf->y_addr = 0u;
      surf->c_addr = 0u;
      return;
   }
   y_full = srec->y_offset > UINT64_MAX - base_va ? UINT64_MAX
                                                  : base_va + srec->y_offset;
   surf->y_addr = y_full >= (uint64_t)RGA3_ADDRESS_LIMIT
                     ? (y_full > 0xFFFFFFFFull ? 0xFFFFFFF0u : (uint32_t)y_full)
                     : (uint32_t)y_full;

   if (srec->has_c != 0u) {
      uint64_t c_full = srec->c_offset > UINT64_MAX - base_va
                           ? UINT64_MAX
                           : base_va + srec->c_offset;
      surf->c_addr = c_full >= (uint64_t)RGA3_ADDRESS_LIMIT
                        ? (c_full > 0xFFFFFFFFull ? 0xFFFFFFF0u
                                                  : (uint32_t)c_full)
                        : (uint32_t)c_full;
   } else {
      surf->c_addr = 0u;
   }
}

/* 按处理器状态、帧参数与平面信息填一份中立描述与记录（其中 y_addr / c_addr
 * 保持为 0，不含录制期虚拟基址）。 */
static void
vp_rga3_prepare_rec(
   const struct d3d12_video_facts *facts,
   const struct d3d12_video_processor *proc,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, UINT n,
   const struct d3d12_video_vp_planes *planes, struct d3d12_vp_rga3_rec *rec)
{
   uint32_t out_dxgi = (uint32_t)proc->output.Format;
   enum d3d12_video_vp_fmt out_vp_fmt = d3d12_video_vp_fmt_of_dxgi(out_dxgi);
   struct vp_rga3_cs_info out_cs;
   const struct d3d12_resource *out_res =
      (const struct d3d12_resource *)out->OutputStream[0].hDrvTexture2D.pDrvPrivate;
   uint32_t layer_cap;
   UINT i;

   memset(rec, 0, sizeof(*rec));
   rec->route_in.allowed = 1u;
   rec->route_in.node =
      facts != NULL ? facts->node_ordinal[D3D12_VIDEO_UNIT_RGA3 - 1u] : 0u;
   rec->route_in.disabled = p_atomic_read(&proc->rga3_disabled) != 0 ? 1u : 0u;
   rec->route_in.layer_count = (uint32_t)n;

   rec->route_in.out_dxgi_format = out_dxgi;
   rec->route_in.out_has_alpha = (uint32_t)d3d12_video_vp_fmt_has_alpha(out_vp_fmt);
   vp_rga3_resolve_cs((uint32_t)proc->output.ColorSpace, out_dxgi, &out_cs);
   rec->route_in.out_cs = out_cs.rga_cs;

   vp_rga3_fill_surf(out_res, out->OutputStream[0].Subresource, &planes[n],
                     &rec->out_surf, &rec->route_in.out_surf);
   vp_rga3_clip_rect(&out->TargetRectangle, rec->route_in.out_surf.width,
                     rec->route_in.out_surf.height, rec->route_in.target);

   rec->route_in.alpha_fill = (uint32_t)proc->output.AlphaFillMode;
   rec->route_in.alpha_stream = proc->output.AlphaFillModeSourceStreamIndex;
   rec->route_in.background_alpha_one =
      (rec->route_in.alpha_fill == VCORE_RGA3_ROUTE_ALPHA_BACKGROUND &&
       !(vp_rga3_clamp_alpha(proc->output.BackgroundColor[3]) >= 1.0f))
         ? 0u
         : 1u;

   layer_cap = (uint32_t)n < VCORE_RGA3_ROUTE_MAX_LAYERS
                  ? (uint32_t)n
                  : VCORE_RGA3_ROUTE_MAX_LAYERS;
   for (i = 0u; i < layer_cap; ++i) {
      const D3D12DDI_VIDEO_PROCESSOR_INPUT_STREAM_DESC_0043 *sdesc =
         &proc->streams[i];
      const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *sarg = &in[i];
      const struct d3d12_resource *in_res =
         (const struct d3d12_resource *)sarg->InputStream[0].hDrvInputTexture.pDrvPrivate;
      uint32_t in_dxgi = (uint32_t)sdesc->Format;
      enum d3d12_video_vp_fmt in_vp_fmt = d3d12_video_vp_fmt_of_dxgi(in_dxgi);
      int has_alpha = d3d12_video_vp_fmt_has_alpha(in_vp_fmt);
      struct vp_rga3_cs_info in_cs;
      struct vcore_rga3_route_layer *l = &rec->route_in.layer[i];
      uint32_t orient = (uint32_t)sarg->Transform.Orientation;

      l->index = (uint32_t)i;
      l->dxgi_format = in_dxgi;
      l->has_alpha = (uint32_t)has_alpha;
      vp_rga3_fill_surf(in_res, sarg->InputStream[0].Subresource, &planes[i],
                        &rec->in_surf[i], &l->surf);

      l->src[0] = (int32_t)sarg->Transform.SourceRectangle.left;
      l->src[1] = (int32_t)sarg->Transform.SourceRectangle.top;
      l->src[2] = (int32_t)sarg->Transform.SourceRectangle.right;
      l->src[3] = (int32_t)sarg->Transform.SourceRectangle.bottom;

      l->dst[0] = (int32_t)sarg->Transform.DestinationRectangle.left;
      l->dst[1] = (int32_t)sarg->Transform.DestinationRectangle.top;
      l->dst[2] = (int32_t)sarg->Transform.DestinationRectangle.right;
      l->dst[3] = (int32_t)sarg->Transform.DestinationRectangle.bottom;

      l->rotation = orient >> 1u;
      l->hflip = orient & 1u;
      l->vflip = 0u;
      l->progressive = sarg->FieldType == 0 ? 1u : 0u;
      l->filters = vp_rga3_filter_flags((uint32_t)sdesc->FilterFlags,
                                        sarg->FilterLevels);

      vp_rga3_resolve_cs((uint32_t)sdesc->ColorSpace, in_dxgi, &in_cs);
      l->cs = in_cs.rga_cs;
      l->transfer = (in_cs.tone != 0 && out_cs.tone != 0 &&
                     in_cs.transfer != out_cs.transfer)
                       ? 1u
                       : 0u;
      l->primaries_differ =
         (in_cs.tone != 0 && out_cs.tone != 0 &&
          vp_rga3_eff_primaries(in_cs.primaries) !=
             vp_rga3_eff_primaries(out_cs.primaries))
            ? 1u
            : 0u;

      if (sarg->AlphaBlending.Enable != FALSE) {
         l->plane_alpha = vp_rga3_clamp_alpha(sarg->AlphaBlending.Alpha);
         l->pixel_alpha = has_alpha != 0 ? 1u : 0u;
      } else {
         l->plane_alpha = 1.0f;
         l->pixel_alpha = 0u;
      }
   }
}

static void
vp_rga3_log_route_reject(struct d3d12_video_processor *proc,
                         const struct vcore_rga3_route_out *out,
                         const char *phase)
{
   const char *field = out->field != NULL ? out->field : "unknown";

   if (out->reason == VCORE_RGA3_ROUTE_LIB) {
      if (proc == NULL ||
          vp_rga3_claim_log_bit(&proc->rga3_build_fail_mask, out->lib_reason)) {
         d3d12_log("d3d12: video-hw proc=%p stream=%u reason=lib-%s "
                   "field=%s value=0x%x, %s=panvk",
                   (const void *)proc, (unsigned)out->stream,
                   rga3_reason_text(out->lib_reason), field,
                   (unsigned)out->value, phase);
      }
      return;
   }

   if (proc == NULL ||
       vp_rga3_claim_log_bit(&proc->rga3_route_fail_mask, out->reason)) {
      d3d12_log("d3d12: video-hw proc=%p stream=%u reason=%s field=%s "
                "value=%u, %s=panvk",
                (const void *)proc, (unsigned)out->stream,
                vcore_rga3_route_text(out->reason), field,
                (unsigned)out->value, phase);
   }
}

enum d3d12_video_vp_route
d3d12_vp_rga3_route_check(
   struct d3d12_device *dev, struct d3d12_video_processor *proc,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, UINT n,
   const struct d3d12_video_vp_planes *planes, bool lut_composite,
   const char **why)
{
   const struct d3d12_video_facts *facts;
   struct d3d12_vp_rga3_rec rec;
   struct vcore_rga3_route_out route_out;
   uint32_t layer_cap;
   uint32_t i;

   if (why != NULL)
      *why = "panvk";
   if (dev == NULL || proc == NULL || out == NULL || in == NULL ||
       planes == NULL)
      return D3D12_VIDEO_VP_ROUTE_PANVK;

   /* VideoVpHw = 0 或 RGA3 单元不可用时：不调判定、不写日志，只录 PanVK。 */
   facts = dev->adapter != NULL ? d3d12_adapter_video_facts(dev->adapter) : NULL;
   if (!d3d12_vp_hw_available(facts, D3D12_VIDEO_UNIT_RGA3))
      return D3D12_VIDEO_VP_ROUTE_PANVK;

   if (p_atomic_read(&proc->rga3_disabled) != 0) {
      if (vp_rga3_claim_log_bit(&proc->rga3_log_mask, VP_RGA3_LOG_DISABLED)) {
         d3d12_log("d3d12: video-hw proc=%p reason=disabled "
                   "field=rga3_disabled value=1, route=panvk",
                   (const void *)proc);
      }
      if (why != NULL)
         *why = "disabled";
      return D3D12_VIDEO_VP_ROUTE_PANVK;
   }

   if (lut_composite) {
      if (vp_rga3_claim_log_bit(&proc->rga3_log_mask,
                                VP_RGA3_LOG_LUT_COMPOSITE)) {
         d3d12_log("d3d12: video-hw proc=%p reason=lut-composite "
                   "field=lut-composite value=1, route=panvk",
                   (const void *)proc);
      }
      if (why != NULL)
         *why = "lut-composite";
      return D3D12_VIDEO_VP_ROUTE_PANVK;
   }

   vp_rga3_prepare_rec(facts, proc, out, in, n, planes, &rec);

   /* 填占位基址 + 面内偏移做预判；不更改 rec 内已清 0 的地址。 */
   vp_rga3_bind_addr(VP_RGA3_PROBE_BASE, &rec.out_surf, &rec.route_in.out_surf);
   layer_cap = rec.route_in.layer_count < VCORE_RGA3_ROUTE_MAX_LAYERS
                  ? rec.route_in.layer_count
                  : VCORE_RGA3_ROUTE_MAX_LAYERS;
   for (i = 0u; i < layer_cap; ++i) {
      vp_rga3_bind_addr(VP_RGA3_PROBE_BASE, &rec.in_surf[i],
                        &rec.route_in.layer[i].surf);
   }

   memset(&route_out, 0, sizeof(route_out));
   if (vcore_rga3_route(&rec.route_in, &route_out) != VCORE_RGA3_ROUTE_OK) {
      vp_rga3_log_route_reject(proc, &route_out, "route");
      if (why != NULL)
         *why = vcore_rga3_route_text(route_out.reason);
      return D3D12_VIDEO_VP_ROUTE_PANVK;
   }

   if (why != NULL)
      *why = "rga3";
   return D3D12_VIDEO_VP_ROUTE_RGA3;
}

HRESULT
d3d12_video_vp_rga3_seg_begin(
   D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_device *dev,
   struct d3d12_video_processor *proc,
   const D3D12DDIARG_VIDEO_PROCESS_OUTPUT_STREAM_ARGUMENTS_0032 *out,
   const D3D12DDIARG_VIDEO_PROCESS_INPUT_STREAM_ARGUMENTS_0043 *in, UINT n,
   const struct d3d12_video_vp_planes *planes, void **out_cmdbuf)
{
   const struct d3d12_video_facts *facts =
      (dev != NULL && dev->adapter != NULL)
         ? d3d12_adapter_video_facts(dev->adapter)
         : NULL;
   struct d3d12_vp_rga3_rec rec;

   vp_rga3_prepare_rec(facts, proc, out, in, n, planes, &rec);
   return d3d12_vp_hw_seg_begin(hCommandList, D3D12_VP_HW_RGA3, proc, &rec,
                                sizeof(rec), out_cmdbuf);
}

HRESULT
d3d12_vp_rga3_run(struct d3d12_video_exec *ex, const struct d3d12_vp_hw_seg *s)
{
   const struct d3d12_vp_rga3_rec *rec;
   struct d3d12_video_processor *proc = NULL;
   struct vcore_rga3_route_in route_in;
   struct vcore_rga3_route_out route_out;
   struct rga3_reject rej;
   RKG_VID_SUB_PRIV priv;
   uint64_t va32 = 0u;
   uint64_t fence = 0u;
   uint32_t i;
   HRESULT hr;

   if (ex == NULL || s == NULL || s->rec == NULL ||
       s->rec_bytes != sizeof(*rec)) {
      D3D12_LOG_ONCE("vp hw rga3 bad seg",
                     "d3d12: video-hw rga3 run rejected: field=seg "
                     "value=%zu, fallback=panvk",
                     s != NULL ? s->rec_bytes : 0u);
      return S_FALSE;
   }

   rec = (const struct d3d12_vp_rga3_rec *)s->rec;
   if (s->proc != NULL) {
      struct d3d12_video_processor *cand =
         (struct d3d12_video_processor *)(uintptr_t)s->proc;
      if (cand->magic == D3D12_VIDEO_PROCESSOR_MAGIC)
         proc = cand;
   }

   /* 前几帧若已在提交阶段停用 RGA3，已经录制进同批的段直接走后备。 */
   if (proc != NULL && p_atomic_read(&proc->rga3_disabled) != 0) {
      if (vp_rga3_claim_log_bit(&proc->rga3_log_mask, VP_RGA3_LOG_DISABLED)) {
         d3d12_log("d3d12: video-hw proc=%p reason=disabled "
                   "field=rga3_disabled value=1, fallback=panvk",
                   (const void *)proc);
      }
      return S_FALSE;
   }

   route_in = rec->route_in;
   if (route_in.layer_count == 0u ||
       route_in.layer_count > VCORE_RGA3_ROUTE_MAX_LAYERS) {
      if (proc == NULL ||
          vp_rga3_claim_log_bit(&proc->rga3_log_mask, VP_RGA3_LOG_BAD_REC)) {
         d3d12_log("d3d12: video-hw proc=%p field=layer_count value=%u, "
                   "fallback=panvk",
                   (const void *)proc, (unsigned)route_in.layer_count);
      }
      return S_FALSE;
   }

   /* 经 S1 取每一层输入与输出的真实 32 位地址，加上录制时保存的面内偏移。 */
   for (i = 0u; i < route_in.layer_count; ++i) {
      va32 = 0u;
      hr = d3d12_video_res_va32(ex->dev, rec->in_surf[i].res, &va32);
      if (FAILED(hr) || va32 == 0u) {
         if (proc == NULL ||
             vp_rga3_claim_log_bit(&proc->rga3_log_mask, VP_RGA3_LOG_INPUT_VA)) {
            d3d12_log("d3d12: video-hw proc=%p stream=%u reason=s1-va32 "
                      "field=input-va value=0x%08lx, fallback=panvk",
                      (const void *)proc, (unsigned)i, (unsigned long)hr);
         }
         return S_FALSE;
      }
      vp_rga3_bind_addr(va32, &rec->in_surf[i], &route_in.layer[i].surf);
   }

   va32 = 0u;
   hr = d3d12_video_res_va32(ex->dev, rec->out_surf.res, &va32);
   if (FAILED(hr) || va32 == 0u) {
      if (proc == NULL ||
          vp_rga3_claim_log_bit(&proc->rga3_log_mask, VP_RGA3_LOG_OUTPUT_VA)) {
         d3d12_log("d3d12: video-hw proc=%p reason=s1-va32 field=output-va "
                   "value=0x%08lx, fallback=panvk",
                   (const void *)proc, (unsigned long)hr);
      }
      return S_FALSE;
   }
   vp_rga3_bind_addr(va32, &rec->out_surf, &route_in.out_surf);

   memset(&route_out, 0, sizeof(route_out));
   if (vcore_rga3_route(&route_in, &route_out) != VCORE_RGA3_ROUTE_OK) {
      vp_rga3_log_route_reject(proc, &route_out, "fallback");
      return S_FALSE;
   }

   memset(&priv, 0, sizeof(priv));
   memset(&rej, 0, sizeof(rej));
   if (rga3_build(&route_out.job, &priv, &rej) != RGA3_OK) {
      if (proc == NULL ||
          vp_rga3_claim_log_bit(&proc->rga3_build_fail_mask, rej.reason)) {
         d3d12_log("d3d12: video-hw proc=%p reason=lib-%s field=%s "
                   "value=0x%x, fallback=panvk",
                   (const void *)proc, rga3_reason_text(rej.reason),
                   rej.field != NULL ? rej.field : "unknown",
                   (unsigned)rej.value);
      }
      return S_FALSE;
   }

   hr = d3d12_video_exec_submit(ex, D3D12_VIDEO_ROLE_HW_RGA3, &priv,
                                (uint32_t)sizeof(priv), ex->segment, "rga3",
                                &fence);
   if (FAILED(hr)) {
      if (d3d12_removed_hr_means_removed(hr))
         return hr;
      if (proc != NULL)
         p_atomic_set(&proc->rga3_disabled, 1);
      if (proc == NULL ||
          vp_rga3_claim_log_bit(&proc->rga3_log_mask,
                                VP_RGA3_LOG_SUBMIT_FAIL)) {
         d3d12_log("d3d12: video-hw proc=%p rga3 context submit failed "
                   "field=hresult value=0x%08lx, disabled=1, fallback=panvk",
                   (const void *)proc, (unsigned long)hr);
      }
      return S_FALSE;
   }

   hr = d3d12_video_exec_join(ex, D3D12_VIDEO_ROLE_HW_RGA3, fence);
   if (FAILED(hr)) {
      if (d3d12_removed_hr_means_removed(hr))
         return hr;
      if (proc != NULL)
         p_atomic_set(&proc->rga3_disabled, 1);
      if (proc == NULL ||
          vp_rga3_claim_log_bit(&proc->rga3_log_mask, VP_RGA3_LOG_JOIN_FAIL)) {
         d3d12_log("d3d12: video-hw proc=%p rga3 context join failed "
                   "field=hresult value=0x%08lx, disabled=1, fallback=panvk",
                   (const void *)proc, (unsigned long)hr);
      }
      return S_FALSE;
   }

   d3d12_vp_hw_note_rga3_seg(ex);
   return S_OK;
}
