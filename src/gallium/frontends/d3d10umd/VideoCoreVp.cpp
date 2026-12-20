/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoCoreVp.cpp --
 *    D3D11 与 D3D9 共用的视频处理绘制层的实现（接口与入参口径见 VideoCoreVp.h）。
 *
 *    内容：
 *      · 分量视图：一路输入的三个分量各建一张把一个通道铺满的采样视图；
 *      · 逐层准备：几何、去隔行、平面 alpha 与像素 alpha、颜色管线与色度取样；
 *      · 合成器：一个顶点着色器（位置与取样坐标的直通程序，u_blitter 画矩形用的
 *        同一种）、背景着色器、按（逐行或按场取行、是否换算原色与传输特性、两侧
 *        传输特性）缓存的图层片元着色器、三个混合状态、光栅化、深度模板、顶点
 *        元素与采样器状态，以及 NV12 输出的 RGBA16F 中间表面；
 *      · 绘制：每一趟一个四边形，顶点与常量各上传一次（写法照 u_blitter 的
 *        blitter_draw 与本模块 10 位转换的 B10DrawPlane），画前画后保存与还原
 *        应用的 pipe 状态。
 *
 *    片元着色器用 TGSI 的 ureg 写，与 vl 合成器自建着色器的写法相同
 *    [参考: src/gallium/auxiliary/vl/vl_compositor_gfx.c]；原色与传输特性的换算照
 *    vl 计算路径的曲线 [参考: src/gallium/auxiliary/vl/vl_compositor_cs.c:259-353]，
 *    原色矩阵取 vl_csc_get_primaries_matrix。
 * 文档：VID-D11V-VP
 */

#include "Debug.h"

#include "VideoCoreVp.h"
#include "VideoCore.h"

#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/format/u_format.h"
#include "util/simple_mtx.h"
#include "util/u_draw.h"
#include "util/u_inlines.h"
#include "util/u_sampler.h"
#include "util/u_simple_shaders.h"
#include "util/u_upload_mgr.h"

#include "tgsi/tgsi_ureg.h"

/* vl 的头没有 C++ 的链接声明，包在 extern "C" 里取 C 链接。 */
extern "C" {
#include "vl/vl_csc.h"
}

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

using namespace d3d10umd_vidvp;

/* ---- 计数与日志 ---- */

/* 绘制组合表的锁：D3D11 一侧的计数被多台设备共用，表的"判满、追加"要成一步，
 * 否则两台设备同时追加可写到表外。 */
static simple_mtx_t vp_draw_seen_lock = SIMPLE_MTX_INITIALIZER;

/* 每种（输入格式，输出格式，哪一趟，着色器）的组合第一次绘制时返回 true（写一行），
 * 之后返回 false。表满之后的新组合不写。 */
static bool
VpDrawFirstTime(struct VideoCoreVpCounters *c, const struct VideoCoreVpDrawKey &key)
{
   bool first = false;
   simple_mtx_lock(&vp_draw_seen_lock);
   unsigned i = 0;
   for (; i < c->drawn_seen_count; i++) {
      const struct VideoCoreVpDrawKey &k = c->drawn_seen[i];
      if (k.in_format == key.in_format && k.out_format == key.out_format &&
          k.shader == key.shader && k.pass == key.pass)
         break;
   }
   if (i == c->drawn_seen_count && c->drawn_seen_count < VIDEO_VP_DRAW_KEYS) {
      c->drawn_seen[c->drawn_seen_count++] = key;
      first = true;
   }
   simple_mtx_unlock(&vp_draw_seen_lock);
   return first;
}

void
VideoCoreVpRga3TotalsText(const struct VideoCoreVpCounters *c, char *out,
                          size_t size)
{
   if (out == NULL || size == 0)
      return;

   size_t used = 0;
   const unsigned jobs = c ? c->rga3_jobs : 0u;
   used += snprintf(out + used, size - used, " rga3-jobs=%u", jobs);

   /* 原因码 0 是"通过"，不是交 GPU 的原因，不写。原因码的短词在判定库
    * （vcore_rga3_route_text）里，软件档不编进来：那一档没有交 RGA3 的路径，计数
    * 恒 0，这一圈不写任何一项。 */
#ifdef D3D10UMD_HAVE_VCODEC
   for (uint32_t r = VCORE_RGA3_ROUTE_OK + 1u;
        c != NULL && r < (uint32_t)VCORE_RGA3_ROUTE_REASON_COUNT && used < size;
        r++) {
      if (c->rga3_route[r] != 0u)
         used += snprintf(out + used, size - used, " rga3-%s=%u",
                          vcore_rga3_route_text(r), c->rga3_route[r]);
   }
#endif

   if (c != NULL && c->rga3_submit_failed != 0u && used < size)
      used += snprintf(out + used, size - used, " rga3-submit-failed=%u",
                       c->rga3_submit_failed);
}

void
VideoCoreVpLogTotals(const struct VideoCoreVpCounters *c)
{
   char rga3[256];

   VideoCoreVpRga3TotalsText(c, rga3, sizeof rga3);
   DebugPrintf("video: VideoProcessorBlt totals graphics=%u save=%u "
               "compositor=%u output=%u output-format=%u output-colorspace=%u "
               "alpha-fill=%u input=%u input-format=%u input-layers=%u "
               "deinterlace=%u colorspace=%u intermediate=%u layer=%u "
               "layer-shader=%u not-applied-alpha-fill=%u "
               "not-applied-bg-colorspace=%u drawn-backgrounds=%u "
               "drawn-layers=%u%s\n",
               c->reject_graphics, c->reject_save, c->reject_compositor,
               c->reject_output, c->reject_output_format,
               c->reject_output_colorspace, c->reject_alpha_fill,
               c->reject_input, c->reject_input_format, c->reject_input_layers,
               c->reject_deinterlace, c->reject_colorspace,
               c->reject_intermediate, c->reject_layer, c->reject_layer_shader,
               c->not_applied_alpha_fill, c->not_applied_bg_colorspace,
               c->drawn_backgrounds, c->drawn_layers, rga3);
}

/* ---- 分量视图 ---- */

enum VideoCoreVpChannelsResult
VideoCoreVpChannelsCreate(struct pipe_context *pipe, uint32_t format,
                          struct pipe_resource *const planes[2], uint32_t layer,
                          uint32_t level, struct VideoCoreVpChannels *out,
                          uint32_t *failed)
{
   memset(out, 0, sizeof *out);
   *failed = 0;

   const YuvChannels ch = InputChannelsOf(format);
   /* 带 alpha 的格式（四种 RGB 与 AYUV）只有一个平面，alpha 在 w。 */
   const bool alpha = FormatHasAlpha(format) && ch.plane[0] == 0;
   for (uint32_t i = 0; i < 3; i++) {
      struct pipe_resource *tex = ch.plane[i] < 2 ? planes[ch.plane[i]] : NULL;
      if (tex == NULL || pipe->create_sampler_view == NULL) {
         *failed = i;
         VideoCoreVpChannelsRelease(pipe, out);
         return VIDEO_VP_CHANNELS_NO_PLANE;
      }
      struct pipe_sampler_view tmpl;
      u_sampler_view_default_template(&tmpl, tex, tex->format);
      /* 着色器按二维数组取样（层坐标 0）：二维纹理同样以一层的二维数组视图
       * 交出，取样指令与视图的目标一致。 */
      tmpl.target = PIPE_TEXTURE_2D_ARRAY;
      tmpl.u.tex.first_level = level;
      tmpl.u.tex.last_level = level;
      tmpl.u.tex.first_layer = layer;
      tmpl.u.tex.last_layer = layer;
      tmpl.swizzle_r = (unsigned char)ch.channel[i];
      tmpl.swizzle_g = (unsigned char)ch.channel[i];
      tmpl.swizzle_b = (unsigned char)ch.channel[i];
      tmpl.swizzle_a = alpha && i == 0 ? PIPE_SWIZZLE_W : PIPE_SWIZZLE_1;
      out->view[i] = pipe->create_sampler_view(pipe, tex, &tmpl);
      if (out->view[i] == NULL) {
         *failed = i;
         VideoCoreVpChannelsRelease(pipe, out);
         return VIDEO_VP_CHANNELS_NO_VIEW;
      }
      if (i == 0) {
         out->tex_width = u_minify(tex->width0, level);
         out->tex_height = u_minify(tex->height0, level);
      }
   }
   return VIDEO_VP_CHANNELS_OK;
}

void
VideoCoreVpChannelsRelease(struct pipe_context *pipe, struct VideoCoreVpChannels *c)
{
   if (c == NULL)
      return;
   for (uint32_t i = 0; i < 3; i++) {
      if (c->view[i] != NULL && pipe != NULL)
         pipe->sampler_view_release(pipe, c->view[i]);
      c->view[i] = NULL;
   }
   c->tex_width = 0;
   c->tex_height = 0;
}

/* ---- 逐层准备 ---- */

/* 原色矩阵：vl 的原色表（三种原色两两之间的 3×3 矩阵，同原色为单位阵）。 */
static ColorMatrix
VpPrimariesMatrix(uint32_t in_primaries, uint32_t out_primaries)
{
   vl_csc_matrix m;
   vl_csc_get_primaries_matrix((enum pipe_video_vpp_color_primaries)in_primaries,
                               (enum pipe_video_vpp_color_primaries)out_primaries,
                               &m);
   ColorMatrix out;
   memcpy(out.m, m, sizeof out.m);
   return out;
}

/* 绘制目标一侧的颜色空间与分量位宽：RGB 输出就是输出本身；NV12 输出是与输出
 * 同原色、同传输特性的全范围 RGB（中间表面，RGBA16F）。 */
static void
VpTargetSpace(const VlColorSpace &out_cs, uint32_t out_format, VlColorSpace *target,
              uint32_t *target_bpc)
{
   if (FormatIsYuv(out_format)) {
      *target = RgbTargetOf(out_cs);
      *target_bpc = FormatBitsPerChannel(DxgiR16G16B16A16Float);
   } else {
      *target = out_cs;
      *target_bpc = FormatBitsPerChannel(out_format);
   }
}

enum VideoCoreVpLayerVerdict
VideoCoreVpPrepareLayer(const struct VideoCoreVpLayerArgs *a,
                        struct VideoCoreVpLayer *out, uint32_t *status,
                        struct VideoCoreVpCounters *counters)
{
   const VideoCoreVpInput *in = a->in;
   const StreamState &ss = *a->ss;

   memset(out, 0, sizeof *out);
   *status = 0;
   out->in = in;
   out->ss = a->ss;
   out->index = a->index;

   if (in->channels == NULL || in->channels->tex_width == 0 ||
       in->channels->tex_height == 0)
      return VIDEO_VP_LAYER_NO_SIZE;

   out->geom = PlanLayer(ss.source_rect_enable, ss.source_rect, in->width, in->height,
                         ss.dest_rect_enable, ss.dest_rect, a->out_width,
                         a->out_height, ss.rotation_enable, ss.rotation,
                         ss.mirror_enable, ss.mirror_horizontal, ss.mirror_vertical);
   if (!out->geom.valid) {
      *status = out->geom.status;
      return VIDEO_VP_LAYER_GEOMETRY;
   }
   if (!out->geom.draw)
      return VIDEO_VP_LAYER_SKIP;

   out->deint = ResolveDeinterlace(ss.frame_format, a->output_index, a->extra_frames);
   if (!out->deint.valid) {
      *status = out->deint.status;
      return VIDEO_VP_LAYER_DEINTERLACE;
   }

   out->alpha = StreamPlanarAlpha(ss);
   out->pixel_alpha = StreamPixelAlpha(ss, in->format, a->opaque);
   out->source_alpha = !a->opaque && FormatHasAlpha(in->format);

   /* 颜色空间：两侧各按最后设置的版本取一版；2.0 版色彩空间的类型与所在侧
    * 格式不符时按 11.1 版缺省画（type_fallback，不拒绝）；要换算原色与传输
    * 特性时两侧的传输特性都要能换算。 */
   const VlColorSpace in_cs = ResolveColorSpace(ss.color_space, ss.color_space1,
                                                ss.color_space_version, in->format);
   const VlColorSpace out_cs =
      ResolveColorSpace(a->output->color_space, a->output->color_space1,
                        a->output->color_space_version, a->out_format);
   VlColorSpace target;
   uint32_t target_bpc = 8;
   if (out_cs.valid)
      VpTargetSpace(out_cs, a->out_format, &target, &target_bpc);
   const uint32_t tone = in_cs.valid && out_cs.valid
      ? ToneConversionReason(in_cs, target) : (uint32_t)kColorSpaceOk;
   if (!in_cs.valid || !out_cs.valid || tone != kColorSpaceOk) {
      if (d3d10umd_log_slot(&counters->reject_colorspace)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=input stream=%u "
                     "field=ColorSpace value=0x%08x/0x%08x version=%u "
                     "output=0x%08x/0x%08x version=%u format=%u/%u "
                     "reason=%u/%u/%u transfer=%u/%u (the color space type must "
                     "match the format; HLG is not converted)\n",
                     (unsigned)a->index, (unsigned)ss.color_space,
                     (unsigned)ss.color_space1, (unsigned)ss.color_space_version,
                     (unsigned)a->output->color_space,
                     (unsigned)a->output->color_space1,
                     (unsigned)a->output->color_space_version,
                     (unsigned)in->format, (unsigned)a->out_format,
                     (unsigned)in_cs.reason, (unsigned)out_cs.reason,
                     (unsigned)tone, (unsigned)in_cs.transfer,
                     (unsigned)out_cs.transfer);
      }
      return VIDEO_VP_LAYER_COLORSPACE;
   }

   /* 类型回落每个进程只各写一行（流与输出），此后只计数：回落侧记下的类型是
    * 所在格式的反面，应用设的色彩空间类型在说明里写出。 */
   static unsigned fb_stream_count = 0;
   static unsigned fb_output_count = 0;
   if (in_cs.type_fallback) {
      fb_stream_count++;
      if (fb_stream_count == 1) {
         DebugPrintf("video: VideoProcessorBlt stream=%u ColorSpace1 0x%08x is an "
                     "%s type on format %u: drawn with the 11.1 default of the "
                     "format\n",
                     (unsigned)a->index, (unsigned)ss.color_space1,
                     in_cs.is_yuv ? "RGB" : "YCbCr", (unsigned)in->format);
      }
   }
   if (out_cs.type_fallback) {
      fb_output_count++;
      if (fb_output_count == 1) {
         DebugPrintf("video: VideoProcessorBlt output ColorSpace1 0x%08x is an "
                     "%s type on format %u: drawn with the 11.1 default of the "
                     "format\n",
                     (unsigned)a->output->color_space1,
                     out_cs.is_yuv ? "RGB" : "YCbCr", (unsigned)a->out_format);
      }
   }

   out->color = BuildColorPipeline(in_cs, FormatBitsPerChannel(in->format), target,
                                   target_bpc, ResolveFilters(ss.filters));
   out->primaries = out->color.convert
      ? VpPrimariesMatrix(out->color.in_primaries, out->color.out_primaries)
      : IdentityColorMatrix();
   out->chroma = ChromaSamplingOf(in->format, in_cs.siting, in->channels->tex_width,
                                  in->channels->tex_height);
   return VIDEO_VP_LAYER_DRAW;
}

/* ---- 片元着色器 ---- */

/* 常量缓冲的布局（片元阶段 0 号槽，每项一个 vec4）：
 *   0～2   pre 的三行（不换算原色与传输特性时是整条换算）；背景着色器只用 0
 *          号（颜色）；
 *   3～5   原色矩阵的三行；
 *   6～8   post 的三行；
 *   9      (du, dv, 场号, 色度平面与第一个平面的行数之比)；
 *   10     (第一个平面有内容的行数, 第一个平面的纹理行数, 平面 alpha,
 *          每像素 alpha 参与时为 1、否则为 0)；
 *   11     取样坐标的下界 (u, v, 0, 0)；
 *   12     取样坐标的上界 (u, v, 0, 0)。两界的取值见 VideoFormat.h 的
 *          vfmtSampleClampOf：源矩形内缩半个纹素。图层取样夹在这个范围内，放大
 *          解码表面时最后一行取不到对齐行；NV12 输出的中间表面铺满整个纹理，
 *          两界设成 -1～2，等于不夹。 */
enum {
   VP_CONST_PRE = 0,
   VP_CONST_PRIMARIES = 3,
   VP_CONST_POST = 6,
   VP_CONST_CHROMA = 9,
   VP_CONST_ROWS = 10,
   VP_CONST_CLAMP_LO = 11,
   VP_CONST_CLAMP_HI = 12,
   VP_CONST_COUNT = 13,
};

/* ST 2084 的五个常数 [参考: src/gallium/auxiliary/vl/vl_compositor_cs.c:260-264]；
 * 线性 1.0 对应 203 cd/m²（同一处的 SDR_WHITE）。 */
static const float kPqC1 = 3424.0f / 4096.0f;
static const float kPqC2 = 2413.0f / 4096.0f * 32.0f;
static const float kPqC3 = 2392.0f / 4096.0f * 32.0f;
static const float kPqM1 = 2610.0f / 4096.0f * 0.25f;
static const float kPqM2 = 2523.0f / 4096.0f * 128.0f;
static const float kSdrWhite = 203.0f;

/* 图层着色器的键：是否按场取行、是否换算原色与传输特性、两侧传输特性。 */
static uint32_t
VpShaderKey(bool bob, bool convert, uint32_t in_transfer, uint32_t out_transfer)
{
   return (bob ? 1u : 0u) | (convert ? 2u : 0u) |
          (convert ? ((in_transfer & 0x1fu) << 2) | ((out_transfer & 0x1fu) << 7) : 0u);
}

/* 三个分量各对 t 的一个分量做一次 POW（TGSI 的 POW 是标量指令）。 */
static void
VpEmitPow(struct ureg_program *sh, struct ureg_dst dst, struct ureg_src src, float e)
{
   for (unsigned i = 0; i < 3; i++) {
      ureg_POW(sh, ureg_writemask(dst, TGSI_WRITEMASK_X << i),
               ureg_scalar(src, TGSI_SWIZZLE_X + i), ureg_imm1f(sh, e));
   }
}

/* 一个寄存器的 x、y、z 按传输特性解码到线性光（decode）或从线性光编码。先夹到
 * 不小于 0，曲线逐档照 vl 的计算路径（见 VlTransfer）。 */
static void
VpEmitTransfer(struct ureg_program *sh, struct ureg_dst t, uint32_t transfer,
               bool decode)
{
   const struct ureg_dst t3 = ureg_writemask(t, TGSI_WRITEMASK_XYZ);
   ureg_MAX(sh, t3, ureg_src(t), ureg_imm1f(sh, 0.0f));
   switch (transfer) {
   case kVlTransferLinear:
      return;
   case kVlTransferGamma22:
      VpEmitPow(sh, t, ureg_src(t), decode ? 2.2f : 1.0f / 2.2f);
      return;
   case kVlTransferGamma28:
      VpEmitPow(sh, t, ureg_src(t), decode ? 2.8f : 1.0f / 2.8f);
      return;
   case kVlTransferSmpte2084: {
      struct ureg_dst d1 = ureg_DECL_temporary(sh);
      struct ureg_dst d2 = ureg_DECL_temporary(sh);
      const struct ureg_dst d1_3 = ureg_writemask(d1, TGSI_WRITEMASK_XYZ);
      const struct ureg_dst d2_3 = ureg_writemask(d2, TGSI_WRITEMASK_XYZ);
      if (decode) {
         /* c = c^(1/m2)；L = (max(c − c1, 0) / (c2 − c3·c))^(1/m1) × 10000 / 203。 */
         VpEmitPow(sh, t, ureg_src(t), 1.0f / kPqM2);
         ureg_ADD(sh, d1_3, ureg_src(t), ureg_imm1f(sh, -kPqC1));
         ureg_MAX(sh, d1_3, ureg_src(d1), ureg_imm1f(sh, 0.0f));
         ureg_MAD(sh, d2_3, ureg_src(t), ureg_imm1f(sh, -kPqC3), ureg_imm1f(sh, kPqC2));
      } else {
         /* c = (L × 203 / 10000)^m1；E = ((c1 + c2·c) / (1 + c3·c))^m2。 */
         ureg_MUL(sh, t3, ureg_src(t), ureg_imm1f(sh, kSdrWhite / 10000.0f));
         VpEmitPow(sh, t, ureg_src(t), kPqM1);
         ureg_MAD(sh, d1_3, ureg_src(t), ureg_imm1f(sh, kPqC2), ureg_imm1f(sh, kPqC1));
         ureg_MAD(sh, d2_3, ureg_src(t), ureg_imm1f(sh, kPqC3), ureg_imm1f(sh, 1.0f));
      }
      for (unsigned i = 0; i < 3; i++) {
         ureg_RCP(sh, ureg_writemask(d2, TGSI_WRITEMASK_X << i),
                  ureg_scalar(ureg_src(d2), TGSI_SWIZZLE_X + i));
      }
      ureg_MUL(sh, d1_3, ureg_src(d1), ureg_src(d2));
      VpEmitPow(sh, t, ureg_src(d1), decode ? 1.0f / kPqM1 : kPqM2);
      if (decode)
         ureg_MUL(sh, t3, ureg_src(t), ureg_imm1f(sh, 10000.0f / kSdrWhite));
      ureg_release_temporary(sh, d1);
      ureg_release_temporary(sh, d2);
      return;
   }
   case kVlTransferBt709:
   default:
      /* BT.1886（Lb = 0、Lw = 1）：2.4 次幂。 */
      VpEmitPow(sh, t, ureg_src(t), decode ? 2.4f : 1.0f / 2.4f);
      return;
   }
}

/* 颜色管线：texel 的前三个分量是 Y、U、V（或 R、G、B），第四个分量是采样到的
 * 像素 alpha（没有 alpha 的格式为 1）。不换算原色与传输特性时三行 pre 各对
 * (x, y, z, 1) 做一次点积；换算时依次 pre、解码、原色矩阵、编码、post。片段
 * alpha 写混合系数：平面 alpha（常量 10 的 z）乘像素 alpha，常量 10 的 w 为 0 时
 * 像素 alpha 按 1 计（a = 1 + (As − 1)·w）。图层的混合状态按它混合，只写 RGB 的
 * 状态不让它进目标。 */
static void
VpEmitColor(struct ureg_program *sh, struct ureg_dst texel, struct ureg_dst fragment,
            bool convert, uint32_t in_transfer, uint32_t out_transfer)
{
   const struct ureg_src rows = ureg_DECL_constant(sh, VP_CONST_ROWS);
   struct ureg_dst pixel_a = ureg_DECL_temporary(sh);
   const struct ureg_dst pixel_a_x = ureg_writemask(pixel_a, TGSI_WRITEMASK_X);
   ureg_ADD(sh, pixel_a_x, ureg_scalar(ureg_src(texel), TGSI_SWIZZLE_W),
            ureg_imm1f(sh, -1.0f));
   ureg_MAD(sh, pixel_a_x, ureg_scalar(ureg_src(pixel_a), TGSI_SWIZZLE_X),
            ureg_scalar(rows, TGSI_SWIZZLE_W), ureg_imm1f(sh, 1.0f));

   ureg_MOV(sh, ureg_writemask(texel, TGSI_WRITEMASK_W), ureg_imm1f(sh, 1.0f));
   if (!convert) {
      for (unsigned i = 0; i < 3; i++) {
         ureg_DP4(sh, ureg_writemask(fragment, TGSI_WRITEMASK_X << i),
                  ureg_DECL_constant(sh, VP_CONST_PRE + i), ureg_src(texel));
      }
   } else {
      struct ureg_dst lin = ureg_DECL_temporary(sh);
      struct ureg_dst mapped = ureg_DECL_temporary(sh);
      for (unsigned i = 0; i < 3; i++) {
         ureg_DP4(sh, ureg_writemask(lin, TGSI_WRITEMASK_X << i),
                  ureg_DECL_constant(sh, VP_CONST_PRE + i), ureg_src(texel));
      }
      VpEmitTransfer(sh, lin, in_transfer, true);
      ureg_MOV(sh, ureg_writemask(lin, TGSI_WRITEMASK_W), ureg_imm1f(sh, 1.0f));
      for (unsigned i = 0; i < 3; i++) {
         ureg_DP4(sh, ureg_writemask(mapped, TGSI_WRITEMASK_X << i),
                  ureg_DECL_constant(sh, VP_CONST_PRIMARIES + i), ureg_src(lin));
      }
      VpEmitTransfer(sh, mapped, out_transfer, false);
      ureg_MOV(sh, ureg_writemask(mapped, TGSI_WRITEMASK_W), ureg_imm1f(sh, 1.0f));
      for (unsigned i = 0; i < 3; i++) {
         ureg_DP4(sh, ureg_writemask(fragment, TGSI_WRITEMASK_X << i),
                  ureg_DECL_constant(sh, VP_CONST_POST + i), ureg_src(mapped));
      }
      ureg_release_temporary(sh, lin);
      ureg_release_temporary(sh, mapped);
   }
   ureg_MUL(sh, ureg_writemask(fragment, TGSI_WRITEMASK_W),
            ureg_scalar(ureg_src(pixel_a), TGSI_SWIZZLE_X),
            ureg_scalar(rows, TGSI_SWIZZLE_Z));
   ureg_release_temporary(sh, pixel_a);
}

static void
VpDeclSamplers(struct ureg_program *sh, struct ureg_src sampler[3])
{
   for (unsigned i = 0; i < 3; i++) {
      sampler[i] = ureg_DECL_sampler(sh, i);
      ureg_DECL_sampler_view(sh, i, TGSI_TEXTURE_2D_ARRAY, TGSI_RETURN_TYPE_FLOAT,
                             TGSI_RETURN_TYPE_FLOAT, TGSI_RETURN_TYPE_FLOAT,
                             TGSI_RETURN_TYPE_FLOAT);
   }
}

/* 把取样坐标的 x、y 夹进常量 11、12 给的范围内（源矩形内缩半个纹素，取值见
 * VideoFormat.h 的 vfmtSampleClampOf）。dst 的 z 不动，它带着层坐标。 */
static void
VpEmitClamp(struct ureg_program *sh, struct ureg_dst dst, struct ureg_src src)
{
   ureg_MAX(sh, ureg_writemask(dst, TGSI_WRITEMASK_XY), src,
            ureg_DECL_constant(sh, VP_CONST_CLAMP_LO));
   ureg_MIN(sh, ureg_writemask(dst, TGSI_WRITEMASK_XY), ureg_src(dst),
            ureg_DECL_constant(sh, VP_CONST_CLAMP_HI));
}

/* 逐行输入的图层着色器。取样坐标 tc 的 x、y 是源矩形插值出的纹理坐标，z 是层
 * 坐标 0。Y 在 tc 处取，U、V 在 tc 加 (du, dv) 处取；偏移为 0 时三个分量同一组
 * 坐标（打包的 YUV、RGB 与中间表面都是这样）。像素 alpha 随第一个分量取进 w。
 * 两组坐标都先夹进源矩形内缩半个纹素的范围：放大解码表面时最后一个输出像素的
 * 取样会落到对齐行（列）上，见 VideoFormat.h 的 vfmtSampleClampOf。 */
static void
VpEmitFrameSamples(struct ureg_program *sh, struct ureg_src tc,
                   struct ureg_src sampler[3], struct ureg_dst texel)
{
   struct ureg_dst ptc = ureg_DECL_temporary(sh);
   struct ureg_dst ctc = ureg_DECL_temporary(sh);
   ureg_MOV(sh, ptc, tc);
   VpEmitClamp(sh, ptc, tc);
   ureg_MOV(sh, ctc, ureg_src(ptc));
   ureg_ADD(sh, ureg_writemask(ctc, TGSI_WRITEMASK_XY), ureg_src(ptc),
            ureg_DECL_constant(sh, VP_CONST_CHROMA));
   VpEmitClamp(sh, ctc, ureg_src(ctc));
   ureg_TEX(sh, ureg_writemask(texel, TGSI_WRITEMASK_X | TGSI_WRITEMASK_W),
            TGSI_TEXTURE_2D_ARRAY, ureg_src(ptc), sampler[0]);
   ureg_TEX(sh, ureg_writemask(texel, TGSI_WRITEMASK_Y), TGSI_TEXTURE_2D_ARRAY,
            ureg_src(ctc), sampler[1]);
   ureg_TEX(sh, ureg_writemask(texel, TGSI_WRITEMASK_Z), TGSI_TEXTURE_2D_ARRAY,
            ureg_src(ctc), sampler[2]);
   ureg_release_temporary(sh, ptc);
   ureg_release_temporary(sh, ctc);
}

/* bob 着色器里一组分量（亮度，或两个色度）的两行取样坐标。算式与
 * VideoProcessorState.h 的 BobRowsAt 相同，逐像素算。
 *   tc    取样坐标：x 横坐标，y 帧的纵坐标 v；
 *   chr   常量 9：x 色度的水平偏移 du，z 场号（0 顶场、1 底场），w 色度平面与
 *         第一个平面的行数之比；
 *   rows_c 常量 10：x 第一个平面有内容的行数，y 第一个平面的纹理行数。
 * 结果写进 c0、c1：两行的取样坐标（x 横坐标，y 行中心的纵坐标，z 层坐标 0）；
 * rows 的 z 是第二行的权重。a 是草稿。行中心的纵坐标落在纹素中心上，线性过滤
 * 在垂直方向只取到这一行，水平方向仍然插值。 */
static void
VpEmitFieldRows(struct ureg_program *sh, struct ureg_src tc, struct ureg_src chr,
                struct ureg_src rows_c, bool chroma, struct ureg_dst a,
                struct ureg_dst rows, struct ureg_dst c0, struct ureg_dst c1)
{
   const struct ureg_src field = ureg_scalar(chr, TGSI_SWIZZLE_Z);
   const struct ureg_src a_x = ureg_scalar(ureg_src(a), TGSI_SWIZZLE_X);
   const struct ureg_src a_y = ureg_scalar(ureg_src(a), TGSI_SWIZZLE_Y);
   const struct ureg_src a_z = ureg_scalar(ureg_src(a), TGSI_SWIZZLE_Z);
   const struct ureg_src a_w = ureg_scalar(ureg_src(a), TGSI_SWIZZLE_W);
   const struct ureg_src rows_x = ureg_scalar(ureg_src(rows), TGSI_SWIZZLE_X);
   const struct ureg_dst rows_xy = ureg_writemask(rows, TGSI_WRITEMASK_XY);

   /* a.x = 这个平面的纹理行数；a.y = 这个平面有内容的行数。 */
   if (chroma) {
      ureg_MUL(sh, ureg_writemask(a, TGSI_WRITEMASK_X),
               ureg_scalar(rows_c, TGSI_SWIZZLE_Y), ureg_scalar(chr, TGSI_SWIZZLE_W));
      ureg_MUL(sh, ureg_writemask(a, TGSI_WRITEMASK_Y),
               ureg_scalar(rows_c, TGSI_SWIZZLE_X), ureg_scalar(chr, TGSI_SWIZZLE_W));
   } else {
      ureg_MOV(sh, ureg_writemask(a, TGSI_WRITEMASK_X),
               ureg_scalar(rows_c, TGSI_SWIZZLE_Y));
      ureg_MOV(sh, ureg_writemask(a, TGSI_WRITEMASK_Y),
               ureg_scalar(rows_c, TGSI_SWIZZLE_X));
   }

   /* a.z = q = (v × 行数 − 场号 − 0.5) / 2：这一点在场里的连续位置。 */
   ureg_MAD(sh, ureg_writemask(a, TGSI_WRITEMASK_Z), ureg_scalar(tc, TGSI_SWIZZLE_Y),
            a_x, ureg_negate(field));
   ureg_MAD(sh, ureg_writemask(a, TGSI_WRITEMASK_Z), a_z, ureg_imm1f(sh, 0.5f),
            ureg_imm1f(sh, -0.25f));

   /* a.w = 这一场最后一行的序号 = max(floor((内容行数 − 1 − 场号) / 2 + 0.25), 0)
    * （BobLastIndex）。 */
   ureg_ADD(sh, ureg_writemask(a, TGSI_WRITEMASK_W), a_y, ureg_negate(field));
   ureg_MAD(sh, ureg_writemask(a, TGSI_WRITEMASK_W), a_w, ureg_imm1f(sh, 0.5f),
            ureg_imm1f(sh, -0.25f));
   ureg_FLR(sh, ureg_writemask(a, TGSI_WRITEMASK_W), a_w);
   ureg_MAX(sh, ureg_writemask(a, TGSI_WRITEMASK_W), a_w, ureg_imm1f(sh, 0.0f));

   /* rows.x = k0 = floor(q)，rows.y = k0 + 1，rows.z = q − k0。 */
   ureg_FLR(sh, ureg_writemask(rows, TGSI_WRITEMASK_X), a_z);
   ureg_ADD(sh, ureg_writemask(rows, TGSI_WRITEMASK_Z), a_z, ureg_negate(rows_x));
   ureg_ADD(sh, ureg_writemask(rows, TGSI_WRITEMASK_Y), rows_x, ureg_imm1f(sh, 1.0f));

   /* 两个序号夹在 [0, 最后一行] 内，再换成行中心的纵坐标：
    * (2k + 场号 + 0.5) / 行数。 */
   ureg_MIN(sh, rows_xy, ureg_src(rows), a_w);
   ureg_MAX(sh, rows_xy, ureg_src(rows), ureg_imm1f(sh, 0.0f));
   ureg_MAD(sh, rows_xy, ureg_src(rows), ureg_imm1f(sh, 2.0f), field);
   ureg_ADD(sh, rows_xy, ureg_src(rows), ureg_imm1f(sh, 0.5f));
   ureg_RCP(sh, ureg_writemask(a, TGSI_WRITEMASK_X), a_x);
   ureg_MUL(sh, rows_xy, ureg_src(rows), a_x);

   /* 横坐标：色度加水平偏移，再夹进源矩形内缩半个纹素的范围（纵坐标已按内容行数
    * 夹在 [0, 最后一行] 内，见上面 a.w）。层坐标 0。 */
   if (chroma) {
      ureg_ADD(sh, ureg_writemask(c0, TGSI_WRITEMASK_X), ureg_scalar(tc, TGSI_SWIZZLE_X),
               ureg_scalar(chr, TGSI_SWIZZLE_X));
   } else {
      ureg_MOV(sh, ureg_writemask(c0, TGSI_WRITEMASK_X), ureg_scalar(tc, TGSI_SWIZZLE_X));
   }
   ureg_MAX(sh, ureg_writemask(c0, TGSI_WRITEMASK_X),
            ureg_scalar(ureg_src(c0), TGSI_SWIZZLE_X),
            ureg_scalar(ureg_DECL_constant(sh, VP_CONST_CLAMP_LO), TGSI_SWIZZLE_X));
   ureg_MIN(sh, ureg_writemask(c0, TGSI_WRITEMASK_X),
            ureg_scalar(ureg_src(c0), TGSI_SWIZZLE_X),
            ureg_scalar(ureg_DECL_constant(sh, VP_CONST_CLAMP_HI), TGSI_SWIZZLE_X));
   ureg_MOV(sh, ureg_writemask(c0, TGSI_WRITEMASK_Y), rows_x);
   ureg_MOV(sh, ureg_writemask(c0, TGSI_WRITEMASK_ZW), ureg_imm1f(sh, 0.0f));
   ureg_MOV(sh, c1, ureg_src(c0));
   ureg_MOV(sh, ureg_writemask(c1, TGSI_WRITEMASK_Y),
            ureg_scalar(ureg_src(rows), TGSI_SWIZZLE_Y));
}

/* 按场取行：每个分量在所选一场里取上下两行，按场内的位置线性插值，不取另一场
 * 的行。色度的两个分量用色度平面自己的行数算（4:2:0 的色度平面是半高，色度行
 * 同样按场排）。像素 alpha 随第一个分量按同两行插值进 w。 */
static void
VpEmitBobSamples(struct ureg_program *sh, struct ureg_src tc,
                 struct ureg_src sampler[3], struct ureg_dst texel)
{
   const struct ureg_src chr = ureg_DECL_constant(sh, VP_CONST_CHROMA);
   const struct ureg_src rows_c = ureg_DECL_constant(sh, VP_CONST_ROWS);
   struct ureg_dst a = ureg_DECL_temporary(sh);
   struct ureg_dst rows = ureg_DECL_temporary(sh);
   struct ureg_dst c0 = ureg_DECL_temporary(sh);
   struct ureg_dst c1 = ureg_DECL_temporary(sh);
   struct ureg_dst t0 = ureg_DECL_temporary(sh);
   struct ureg_dst t1 = ureg_DECL_temporary(sh);
   for (unsigned i = 0; i < 3; i++) {
      /* 亮度一组坐标，两个色度分量共用另一组。 */
      if (i < 2)
         VpEmitFieldRows(sh, tc, chr, rows_c, i == 1, a, rows, c0, c1);
      ureg_TEX(sh, t0, TGSI_TEXTURE_2D_ARRAY, ureg_src(c0), sampler[i]);
      ureg_TEX(sh, t1, TGSI_TEXTURE_2D_ARRAY, ureg_src(c1), sampler[i]);
      const unsigned mask = i == 0 ? (TGSI_WRITEMASK_X | TGSI_WRITEMASK_W)
                                   : (TGSI_WRITEMASK_X << i);
      ureg_LRP(sh, ureg_writemask(texel, mask),
               ureg_scalar(ureg_src(rows), TGSI_SWIZZLE_Z), ureg_src(t1), ureg_src(t0));
   }
}

/* 建一个图层片元着色器。 */
static void *
VpCreateLayerShader(struct pipe_context *pipe, bool bob, bool convert,
                    uint32_t in_transfer, uint32_t out_transfer)
{
   struct ureg_program *sh = ureg_create(MESA_SHADER_FRAGMENT);
   if (sh == NULL)
      return NULL;

   struct ureg_src tc = ureg_DECL_fs_input(sh, TGSI_SEMANTIC_GENERIC, 0,
                                           TGSI_INTERPOLATE_LINEAR);
   struct ureg_src sampler[3];
   VpDeclSamplers(sh, sampler);
   struct ureg_dst texel = ureg_DECL_temporary(sh);
   struct ureg_dst fragment = ureg_DECL_output(sh, TGSI_SEMANTIC_COLOR, 0);

   if (bob)
      VpEmitBobSamples(sh, tc, sampler, texel);
   else
      VpEmitFrameSamples(sh, tc, sampler, texel);
   VpEmitColor(sh, texel, fragment, convert, in_transfer, out_transfer);

   ureg_END(sh);
   return ureg_create_shader_and_destroy(sh, pipe);
}

/* 背景着色器：片段颜色取常量 0。 */
static void *
VpCreateSolidShader(struct pipe_context *pipe)
{
   struct ureg_program *sh = ureg_create(MESA_SHADER_FRAGMENT);
   if (sh == NULL)
      return NULL;
   struct ureg_dst fragment = ureg_DECL_output(sh, TGSI_SEMANTIC_COLOR, 0);
   ureg_MOV(sh, fragment, ureg_DECL_constant(sh, 0));
   ureg_END(sh);
   return ureg_create_shader_and_destroy(sh, pipe);
}

/* ---- 合成器 ---- */

enum { VP_FS_CACHE = 16u };

struct VpShaderEntry
{
   uint32_t key;
   void    *fs;
};

/* 合成器：状态对象与着色器在设备的 pipe 上建，只在绘制时绑定。中间表面给 NV12
 * 输出用：与输出目标矩形同尺寸的 RGBA16F，尺寸变了重建。 */
struct VideoCoreCompositor
{
   void *vs;
   void *velems;
   void *rast;
   void *dsa;
   void *sampler;
   void *blend_replace_rgb;   /* 不混合，只写 RGB */
   void *blend_replace_rgba;  /* 不混合，写 RGBA */
   void *blend_alpha_rgb;     /* 按片段 alpha 混合，只写 RGB */
   void *blend_replace_a;     /* 不混合，只写 A（alpha 填充 SOURCE_STREAM 的一遍） */
   void *fs_solid;

   struct VpShaderEntry fs[VP_FS_CACHE];
   unsigned             fs_count;

   struct pipe_resource      *mid;
   struct VideoCoreVpChannels mid_channels;
   uint32_t                   mid_width;
   uint32_t                   mid_height;

   struct VideoCoreVpCounters *counters;
};

static void
VpReleaseObjects(struct pipe_context *pipe, struct VideoCoreCompositor *c)
{
   for (unsigned i = 0; i < c->fs_count; i++)
      pipe->delete_fs_state(pipe, c->fs[i].fs);
   c->fs_count = 0;
   VideoCoreVpChannelsRelease(pipe, &c->mid_channels);
   pipe_resource_reference(&c->mid, NULL);
   if (c->fs_solid)
      pipe->delete_fs_state(pipe, c->fs_solid);
   if (c->vs)
      pipe->delete_vs_state(pipe, c->vs);
   if (c->velems)
      pipe->delete_vertex_elements_state(pipe, c->velems);
   if (c->rast)
      pipe->delete_rasterizer_state(pipe, c->rast);
   if (c->dsa)
      pipe->delete_depth_stencil_alpha_state(pipe, c->dsa);
   if (c->sampler)
      pipe->delete_sampler_state(pipe, c->sampler);
   if (c->blend_replace_rgb)
      pipe->delete_blend_state(pipe, c->blend_replace_rgb);
   if (c->blend_replace_rgba)
      pipe->delete_blend_state(pipe, c->blend_replace_rgba);
   if (c->blend_alpha_rgb)
      pipe->delete_blend_state(pipe, c->blend_alpha_rgb);
   if (c->blend_replace_a)
      pipe->delete_blend_state(pipe, c->blend_replace_a);
}

/* 建状态对象与顶点、背景着色器。状态对象的取值照 u_blitter 画矩形的那一套：
 * 光栅化不剔除、像素中心在半格、开裁剪框；深度模板全关；顶点每个 8 个 float
 * （位置 4 个、取样坐标 4 个）；采样器线性过滤、钳边。回缺的那一项的名字，
 * 都建成返回 NULL。 */
static const char *
VpBuildObjects(struct pipe_context *pipe, struct VideoCoreCompositor *c)
{
   static const enum tgsi_semantic names[] = { TGSI_SEMANTIC_POSITION,
                                               TGSI_SEMANTIC_GENERIC };
   static const unsigned indices[] = { 0, 0 };
   c->vs = util_make_vertex_passthrough_shader(pipe, 2, names, indices, false);
   if (!c->vs)
      return "vs";

   struct pipe_vertex_element ve[2];
   memset(ve, 0, sizeof ve);
   for (unsigned i = 0; i < 2; i++) {
      ve[i].src_offset = i * 4 * sizeof(float);
      ve[i].src_stride = 8 * sizeof(float);
      ve[i].src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
      ve[i].vertex_buffer_index = 0;
   }
   c->velems = pipe->create_vertex_elements_state(pipe, 2, ve);
   if (!c->velems)
      return "velems";

   struct pipe_rasterizer_state rs;
   memset(&rs, 0, sizeof rs);
   rs.cull_face = PIPE_FACE_NONE;
   rs.half_pixel_center = 1;
   rs.bottom_edge_rule = 1;
   rs.scissor = 1;
   rs.depth_clip_near = 1;
   rs.depth_clip_far = 1;
   c->rast = pipe->create_rasterizer_state(pipe, &rs);
   if (!c->rast)
      return "rasterizer";

   struct pipe_depth_stencil_alpha_state dsa;
   memset(&dsa, 0, sizeof dsa);
   c->dsa = pipe->create_depth_stencil_alpha_state(pipe, &dsa);
   if (!c->dsa)
      return "dsa";

   struct pipe_sampler_state ss;
   memset(&ss, 0, sizeof ss);
   ss.wrap_s = ss.wrap_t = ss.wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE;
   ss.min_img_filter = ss.mag_img_filter = PIPE_TEX_FILTER_LINEAR;
   ss.min_mip_filter = PIPE_TEX_MIPFILTER_NONE;
   c->sampler = pipe->create_sampler_state(pipe, &ss);
   if (!c->sampler)
      return "sampler";

   struct pipe_blend_state blend;
   memset(&blend, 0, sizeof blend);
   blend.rt[0].colormask = PIPE_MASK_RGB;
   c->blend_replace_rgb = pipe->create_blend_state(pipe, &blend);
   memset(&blend, 0, sizeof blend);
   blend.rt[0].colormask = PIPE_MASK_RGBA;
   c->blend_replace_rgba = pipe->create_blend_state(pipe, &blend);
   memset(&blend, 0, sizeof blend);
   blend.rt[0].colormask = PIPE_MASK_RGB;
   blend.rt[0].blend_enable = 1;
   blend.rt[0].rgb_func = PIPE_BLEND_ADD;
   blend.rt[0].rgb_src_factor = PIPE_BLENDFACTOR_SRC_ALPHA;
   blend.rt[0].rgb_dst_factor = PIPE_BLENDFACTOR_INV_SRC_ALPHA;
   blend.rt[0].alpha_func = PIPE_BLEND_ADD;
   blend.rt[0].alpha_src_factor = PIPE_BLENDFACTOR_ONE;
   blend.rt[0].alpha_dst_factor = PIPE_BLENDFACTOR_ZERO;
   c->blend_alpha_rgb = pipe->create_blend_state(pipe, &blend);
   memset(&blend, 0, sizeof blend);
   blend.rt[0].colormask = PIPE_MASK_A;
   c->blend_replace_a = pipe->create_blend_state(pipe, &blend);
   if (!c->blend_replace_rgb || !c->blend_replace_rgba || !c->blend_alpha_rgb ||
       !c->blend_replace_a)
      return "blend";

   c->fs_solid = VpCreateSolidShader(pipe);
   if (!c->fs_solid)
      return "fs-solid";
   return NULL;
}

bool
VideoCoreVpScreenOk(const struct pipe_screen *screen,
                    struct VideoCoreVpCounters *counters)
{
   if (screen == NULL || screen->caps.graphics)
      return true;
   if (d3d10umd_log_slot(&counters->reject_graphics)) {
      DebugPrintf("video: VideoProcessorBlt REJECT object=screen field=graphics "
                  "value=0 (video processing draws on the graphics path)\n");
   }
   return false;
}

bool
VideoCoreVpEnsureCompositor(struct pipe_context *pipe,
                            struct VideoCoreVpCounters *counters,
                            struct VideoCoreCompositor **io)
{
   if (*io != NULL)
      return true;
   struct VideoCoreCompositor *c =
      (struct VideoCoreCompositor *)calloc(1, sizeof *c);
   const char *missing = c == NULL ? "memory" : VpBuildObjects(pipe, c);
   if (missing != NULL) {
      if (d3d10umd_log_slot(&counters->reject_compositor)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=device "
                     "field=compositor value=%s (a shader or state object of the "
                     "video processing compositor could not be created)\n",
                     missing);
      }
      if (c != NULL) {
         VpReleaseObjects(pipe, c);
         free(c);
      }
      return false;
   }
   c->counters = counters;
   *io = c;
   return true;
}

void
VideoCoreVpDestroyCompositor(struct pipe_context *pipe,
                             struct VideoCoreCompositor **io)
{
   if (pipe == NULL || io == NULL || *io == NULL)
      return;
   VpReleaseObjects(pipe, *io);
   free(*io);
   *io = NULL;
}

/* 这一层的图层着色器：按键在缓存里找，没有就建（只建对象、不绑定）。缓存满时
 * 返回 NULL（调用方按着色器无法创建写原因）。*name 是写进日志的名字。 */
static void *
VpLayerShader(struct pipe_context *pipe, struct VideoCoreCompositor *c, bool bob,
              const ColorPipeline &cp, const char **name)
{
   *name = bob ? (cp.convert ? "bob-tone" : "bob") : (cp.convert ? "frame-tone" : "frame");
   const uint32_t key = VpShaderKey(bob, cp.convert, cp.in_transfer, cp.out_transfer);
   for (unsigned i = 0; i < c->fs_count; i++) {
      if (c->fs[i].key == key)
         return c->fs[i].fs;
   }
   if (c->fs_count >= VP_FS_CACHE)
      return NULL;
   void *fs = VpCreateLayerShader(pipe, bob, cp.convert, cp.in_transfer, cp.out_transfer);
   if (fs != NULL) {
      c->fs[c->fs_count].key = key;
      c->fs[c->fs_count].fs = fs;
      c->fs_count++;
   }
   return fs;
}

/* NV12 输出的中间表面：宽高等于输出目标矩形，RGBA16F，可渲染、可取样。尺寸
 * 不同时重建；中途失败时不留下建了一半的表面。 */
static bool
VpEnsureIntermediate(struct pipe_context *pipe, struct VideoCoreCompositor *c,
                     uint32_t width, uint32_t height)
{
   if (c->mid != NULL && c->mid_width == width && c->mid_height == height)
      return true;
   VideoCoreVpChannelsRelease(pipe, &c->mid_channels);
   pipe_resource_reference(&c->mid, NULL);
   c->mid_width = 0;
   c->mid_height = 0;

   struct pipe_resource templ;
   memset(&templ, 0, sizeof templ);
   templ.target = PIPE_TEXTURE_2D;
   templ.format = PIPE_FORMAT_R16G16B16A16_FLOAT;
   templ.width0 = width;
   templ.height0 = height;
   templ.depth0 = 1;
   templ.array_size = 1;
   templ.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
   templ.usage = PIPE_USAGE_DEFAULT;
   c->mid = pipe->screen->resource_create(pipe->screen, &templ);
   if (c->mid == NULL)
      return false;
   struct pipe_resource *planes[2] = { c->mid, NULL };
   uint32_t failed = 0;
   if (VideoCoreVpChannelsCreate(pipe, DxgiR16G16B16A16Float, planes, 0, 0,
                                 &c->mid_channels, &failed) != VIDEO_VP_CHANNELS_OK) {
      pipe_resource_reference(&c->mid, NULL);
      return false;
   }
   c->mid_width = width;
   c->mid_height = height;
   return true;
}

/* ---- 绘制 ---- */

/* 一趟绘制的目标：渲染目标面与帧缓冲的宽高（这个面所在级的宽高）。 */
struct VpTarget
{
   struct pipe_surface surface;
   uint32_t            width;
   uint32_t            height;
};

static VpTarget
VpTargetOf(const struct pipe_surface &surface)
{
   VpTarget t;
   t.surface = surface;
   t.width = u_minify(surface.texture->width0, surface.level);
   t.height = u_minify(surface.texture->height0, surface.level);
   return t;
}

/* 一个四边形：dst 是目标上的缩放区域（像素），clip 是裁剪框，src 是取样坐标
 * （左、上、右、下），rotation 是顺时针 90 度的步数。四个顶点按左上、右上、
 * 右下、左下的环绕次序给出（与 vl 合成器的 gen_rect_verts 相同的旋转摆法），
 * 取样坐标固定按源矩形的四角，按三角形扇绘制。 */
struct VpQuad
{
   Rect     dst;
   Rect     clip;
   float    src[4];
   uint32_t rotation;
};

/* 画一趟。consts 是常量缓冲的 VP_CONST_COUNT 项；views 为 NULL 时不改采样视图
 * （背景着色器不取样）。顶点或常量上传失败返回 false。 */
static bool
VpDrawQuad(struct pipe_context *pipe, struct VideoCoreCompositor *c,
           const VpTarget &target, void *fs, void *blend,
           struct pipe_sampler_view *const *views, const float consts[][4],
           const VpQuad &q)
{
   struct pipe_framebuffer_state fb;
   memset(&fb, 0, sizeof fb);
   fb.width = target.width;
   fb.height = target.height;
   fb.nr_cbufs = 1;
   fb.cbufs[0] = target.surface;
   pipe->set_framebuffer_state(pipe, &fb);

   struct pipe_viewport_state vp;
   memset(&vp, 0, sizeof vp);
   vp.scale[0] = 0.5f * (float)target.width;
   vp.scale[1] = 0.5f * (float)target.height;
   vp.scale[2] = 1.0f;
   vp.translate[0] = 0.5f * (float)target.width;
   vp.translate[1] = 0.5f * (float)target.height;
   vp.swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X;
   vp.swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y;
   vp.swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z;
   vp.swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W;
   pipe->set_viewport_states(pipe, 0, 1, &vp);

   const Rect clip = IntersectRect(q.clip, MakeRect(0, 0, (int32_t)target.width,
                                                    (int32_t)target.height));
   if (RectEmpty(clip))
      return true;
   struct pipe_scissor_state sc;
   sc.minx = (unsigned)clip.left;
   sc.miny = (unsigned)clip.top;
   sc.maxx = (unsigned)clip.right;
   sc.maxy = (unsigned)clip.bottom;
   pipe->set_scissor_states(pipe, 0, 1, &sc);

   pipe->bind_blend_state(pipe, blend);
   pipe->bind_fs_state(pipe, fs);
   if (views != NULL) {
      struct pipe_sampler_view *v[3] = { views[0], views[1], views[2] };
      void *samplers[3] = { c->sampler, c->sampler, c->sampler };
      pipe->bind_sampler_states(pipe, MESA_SHADER_FRAGMENT, 0, 3, samplers);
      pipe->set_sampler_views(pipe, MESA_SHADER_FRAGMENT, 0, 3, 0, v);
   }

   struct pipe_constant_buffer cb;
   struct pipe_resource *cb_release = NULL;
   memset(&cb, 0, sizeof cb);
   u_upload_data(pipe->const_uploader, 0, VP_CONST_COUNT * 4 * sizeof(float), 256,
                 consts, &cb.buffer_offset, &cb.buffer, &cb_release);
   if (cb.buffer == NULL)
      return false;
   cb.buffer_size = VP_CONST_COUNT * 4 * sizeof(float);
   u_upload_unmap(pipe->const_uploader);
   pipe->set_constant_buffer(pipe, MESA_SHADER_FRAGMENT, 0, &cb);

   /* 像素坐标换成规范化设备坐标：视口铺满帧缓冲，y 向下。 */
   const float fx = 2.0f / (float)target.width;
   const float fy = 2.0f / (float)target.height;
   const float l = (float)q.dst.left * fx - 1.0f;
   const float r = (float)q.dst.right * fx - 1.0f;
   const float t = (float)q.dst.top * fy - 1.0f;
   const float b = (float)q.dst.bottom * fy - 1.0f;
   float corner[4][2];
   switch (q.rotation) {
   case kRotation90:
      corner[0][0] = r; corner[0][1] = t; corner[1][0] = r; corner[1][1] = b;
      corner[2][0] = l; corner[2][1] = b; corner[3][0] = l; corner[3][1] = t;
      break;
   case kRotation180:
      corner[0][0] = r; corner[0][1] = b; corner[1][0] = l; corner[1][1] = b;
      corner[2][0] = l; corner[2][1] = t; corner[3][0] = r; corner[3][1] = t;
      break;
   case kRotation270:
      corner[0][0] = l; corner[0][1] = b; corner[1][0] = l; corner[1][1] = t;
      corner[2][0] = r; corner[2][1] = t; corner[3][0] = r; corner[3][1] = b;
      break;
   default:
      corner[0][0] = l; corner[0][1] = t; corner[1][0] = r; corner[1][1] = t;
      corner[2][0] = r; corner[2][1] = b; corner[3][0] = l; corner[3][1] = b;
      break;
   }
   const float tex[4][2] = { { q.src[0], q.src[1] }, { q.src[2], q.src[1] },
                             { q.src[2], q.src[3] }, { q.src[0], q.src[3] } };
   float verts[4][8];
   for (unsigned i = 0; i < 4; i++) {
      verts[i][0] = corner[i][0];
      verts[i][1] = corner[i][1];
      verts[i][2] = 0.0f;
      verts[i][3] = 1.0f;
      verts[i][4] = tex[i][0];
      verts[i][5] = tex[i][1];
      verts[i][6] = 0.0f;
      verts[i][7] = 0.0f;
   }

   struct pipe_vertex_buffer vb;
   struct pipe_resource *vb_release = NULL;
   memset(&vb, 0, sizeof vb);
   u_upload_data(pipe->stream_uploader, 0, sizeof verts, 4, verts, &vb.buffer_offset,
                 &vb.buffer.resource, &vb_release);
   if (vb.buffer.resource == NULL) {
      pipe_resource_release(pipe, cb_release);
      return false;
   }
   u_upload_unmap(pipe->stream_uploader);
   pipe->set_vertex_buffers(pipe, 1, &vb);
   util_draw_arrays(pipe, MESA_PRIM_TRIANGLE_FAN, 0, 4);
   pipe_resource_release(pipe, vb_release);
   pipe_resource_release(pipe, cb_release);
   return true;
}

static void
VpPutMatrix(float consts[][4], unsigned at, const ColorMatrix &m)
{
   for (unsigned i = 0; i < 3; i++)
      memcpy(consts[at + i], m.m[i], sizeof consts[0]);
}

/* 画背景：一整块纯色铺满 rect。write_alpha 为真时写 RGBA，否则只写 RGB（保留
 * 目标已有的 alpha）。 */
static bool
VpDrawBackground(struct pipe_context *pipe, struct VideoCoreCompositor *c,
                 const VpTarget &target, const Rect &rect, const Color &color,
                 bool write_alpha)
{
   float consts[VP_CONST_COUNT][4];
   memset(consts, 0, sizeof consts);
   consts[0][0] = color.r;
   consts[0][1] = color.g;
   consts[0][2] = color.b;
   consts[0][3] = color.a;
   VpQuad q;
   q.dst = rect;
   q.clip = rect;
   q.src[0] = q.src[1] = 0.0f;
   q.src[2] = q.src[3] = 1.0f;
   q.rotation = kRotationIdentity;
   if (!VpDrawQuad(pipe, c, target, c->fs_solid,
                   write_alpha ? c->blend_replace_rgba : c->blend_replace_rgb, NULL,
                   consts, q))
      return false;
   c->counters->drawn_backgrounds++;
   return true;
}

/* 画一层。offset_x、offset_y 是绘制目标相对输出表面的原点（中间表面在输出
 * 目标矩形的左上角，其余为 0），clip 是输出坐标下的裁剪框。alpha_only 为真时是
 * alpha 填充 SOURCE_STREAM 的那一遍：几何与取样仍然，片段 alpha 只取像素 alpha
 * （平面 alpha 按 1 计；这一遍只在格式带 alpha 时画），只写 A、不混合。 */
static bool
VpDrawLayer(struct pipe_context *pipe, struct VideoCoreCompositor *c,
            const VpTarget &target, const VideoCoreVpLayer &s, const Rect &clip,
            int32_t offset_x, int32_t offset_y, uint32_t out_format, const char *pass,
            bool alpha_only)
{
   const bool bob = s.deint.interlaced;
   const char *fs_name = "none";
   void *fs = VpLayerShader(pipe, c, bob, s.color, &fs_name);
   if (fs == NULL) {
      if (d3d10umd_log_slot(&c->counters->reject_layer_shader)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=input stream=%u "
                     "field=fragment-shader value=NULL shader=%s format=%u "
                     "transfer=%u/%u cached=%u (the layer shader could not be "
                     "created)\n", (unsigned)s.index, fs_name,
                     (unsigned)s.in->format, (unsigned)s.color.in_transfer,
                     (unsigned)s.color.out_transfer, c->fs_count);
      }
      return false;
   }

   const VideoCoreVpChannels *ch = s.in->channels;
   const SampleRect src = NormalizeSourceRect(s.geom.src, ch->tex_width, ch->tex_height);

   float consts[VP_CONST_COUNT][4];
   memset(consts, 0, sizeof consts);
   VpPutMatrix(consts, VP_CONST_PRE, s.color.pre);
   VpPutMatrix(consts, VP_CONST_PRIMARIES, s.primaries);
   VpPutMatrix(consts, VP_CONST_POST, s.color.post);
   consts[VP_CONST_CHROMA][0] = s.chroma.du;
   consts[VP_CONST_CHROMA][1] = s.chroma.dv;
   consts[VP_CONST_CHROMA][2] = (float)BobField(s.deint.mode);
   consts[VP_CONST_CHROMA][3] = s.chroma.rows_scale;
   /* 有内容的行数取输入视图的高（解码表面上比纹理的行数少），纹理行数取第一个
    * 分量所在纹理这一级的高。 */
   consts[VP_CONST_ROWS][0] = (float)s.in->height;
   consts[VP_CONST_ROWS][1] = (float)ch->tex_height;
   consts[VP_CONST_ROWS][2] = alpha_only ? 1.0f : s.alpha;
   consts[VP_CONST_ROWS][3] = (alpha_only ? s.source_alpha : s.pixel_alpha) ? 1.0f : 0.0f;
   /* 取样坐标的夹取范围：源矩形内缩半个纹素，放大解码表面时最后一行取不到对齐
    * 出来的那一行（VideoFormat.h 的 vfmtSampleClampOf；镜像时两端要对调，见
    * VideoCoreVpSampleClampOf）。 */
   const struct VfmtSampleClamp clamp =
      VideoCoreVpSampleClampOf(src, ch->tex_width, ch->tex_height);
   consts[VP_CONST_CLAMP_LO][0] = clamp.u_lo;
   consts[VP_CONST_CLAMP_LO][1] = clamp.v_lo;
   consts[VP_CONST_CLAMP_HI][0] = clamp.u_hi;
   consts[VP_CONST_CLAMP_HI][1] = clamp.v_hi;

   VpQuad q;
   q.dst = MakeRect(s.geom.dst.left - offset_x, s.geom.dst.top - offset_y,
                    s.geom.dst.right - offset_x, s.geom.dst.bottom - offset_y);
   q.clip = MakeRect(clip.left - offset_x, clip.top - offset_y,
                     clip.right - offset_x, clip.bottom - offset_y);
   q.src[0] = src.left;
   q.src[1] = src.top;
   q.src[2] = src.right;
   q.src[3] = src.bottom;
   q.rotation = s.geom.rotation;
   /* 混合系数恒为 1 的一层直接覆盖；否则按片段 alpha（平面 alpha 乘像素 alpha）
    * 与目标混合。 */
   void *blend = alpha_only ? c->blend_replace_a
                 : s.alpha < 1.0f || s.pixel_alpha ? c->blend_alpha_rgb
                                                   : c->blend_replace_rgb;
   if (!VpDrawQuad(pipe, c, target, fs, blend, ch->view, consts, q)) {
      if (d3d10umd_log_slot(&c->counters->reject_layer)) {
         DebugPrintf("video: VideoProcessorBlt FAIL object=input stream=%u "
                     "field=upload value=NULL pass=%s (the vertex or constant "
                     "upload failed)\n", (unsigned)s.index, pass);
      }
      return false;
   }
   c->counters->drawn_layers++;

   /* 每种组合第一次绘制写一行：取样纹理、取样坐标、目标与着色器，开发板的输出不
    * 对时从这一行看得出是哪一步的取值不符。 */
   const struct VideoCoreVpDrawKey key = { s.in->format, out_format,
                                           VpShaderKey(bob, s.color.convert,
                                                       s.color.in_transfer,
                                                       s.color.out_transfer),
                                           pass };
   if (VpDrawFirstTime(c->counters, key)) {
      DebugPrintf("video: VideoProcessorBlt draw stream=%u pass=%s in-format=%u "
                  "view=%ux%u sample-extent=%ux%u y=%s out-format=%u "
                  "target=%ux%u shader=%s src=%f,%f,%f,%f dst=%d,%d,%d,%d "
                  "clip=%d,%d,%d,%d rotation=%u chroma-offset=%f,%f alpha=%f "
                  "pixel-alpha=%u pre-row0=%f,%f,%f,%f\n", (unsigned)s.index, pass,
                  (unsigned)s.in->format, (unsigned)s.in->width,
                  (unsigned)s.in->height, (unsigned)ch->tex_width,
                  (unsigned)ch->tex_height,
                  util_format_short_name(ch->view[0]->format), (unsigned)out_format,
                  (unsigned)target.width, (unsigned)target.height, fs_name,
                  (double)src.left, (double)src.top, (double)src.right,
                  (double)src.bottom, (int)q.dst.left, (int)q.dst.top,
                  (int)q.dst.right, (int)q.dst.bottom, (int)q.clip.left,
                  (int)q.clip.top, (int)q.clip.right, (int)q.clip.bottom,
                  (unsigned)q.rotation, (double)s.chroma.du, (double)s.chroma.dv,
                  (double)s.alpha, (unsigned)s.pixel_alpha,
                  (double)s.color.pre.m[0][0],
                  (double)s.color.pre.m[0][1], (double)s.color.pre.m[0][2],
                  (double)s.color.pre.m[0][3]);
   }
   return true;
}

/* NV12 输出的最后两趟：从中间表面按输出的 YCbCr 矩阵与范围写亮度与色度平面。
 * 中间表面与输出目标矩形同尺寸，取样坐标 0～1 铺满它。亮度一趟按像素中心取样；
 * 色度一趟画半宽半高的矩形，线性过滤取到两列两行的平均，再按输出颜色空间的
 * 采样位置偏移（OutputChromaSampling）。 */
static bool
VpDrawNv12Planes(struct pipe_context *pipe, struct VideoCoreCompositor *c,
                 struct pipe_surface *out_surfaces, const Rect &target_rect,
                 const VlColorSpace &out_cs)
{
   ColorPipeline cp;
   memset(&cp, 0, sizeof cp);
   cp.pre = EncodeFromFullRgb(out_cs, FormatBitsPerChannel(DxgiNv12));
   cp.post = IdentityColorMatrix();
   const char *fs_name = "none";
   void *fs = VpLayerShader(pipe, c, false, cp, &fs_name);
   if (fs == NULL) {
      if (d3d10umd_log_slot(&c->counters->reject_layer_shader)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=output "
                     "field=fragment-shader value=NULL shader=%s pass=nv12 "
                     "cached=%u (the plane shader could not be created)\n",
                     fs_name, c->fs_count);
      }
      return false;
   }

   const float mw = (float)c->mid_width;
   const float mh = (float)c->mid_height;
   float consts[VP_CONST_COUNT][4];
   memset(consts, 0, sizeof consts);
   consts[VP_CONST_ROWS][2] = 1.0f;
   /* 这两趟取样的是与输出目标矩形同尺寸的中间表面，取样坐标铺满整张纹理，本来
    * 就不会越出内容：夹取范围设成 -1～2，等于不夹（图层的夹取见 VpDrawLayer）。 */
   consts[VP_CONST_CLAMP_LO][0] = -1.0f;
   consts[VP_CONST_CLAMP_LO][1] = -1.0f;
   consts[VP_CONST_CLAMP_HI][0] = 2.0f;
   consts[VP_CONST_CLAMP_HI][1] = 2.0f;

   /* 亮度：矩阵第一行给出 Y。 */
   VpPutMatrix(consts, VP_CONST_PRE, cp.pre);
   VpQuad q;
   q.dst = target_rect;
   q.clip = target_rect;
   q.src[0] = 0.0f;
   q.src[1] = 0.0f;
   q.src[2] = 1.0f;
   q.src[3] = 1.0f;
   q.rotation = kRotationIdentity;
   if (!VpDrawQuad(pipe, c, VpTargetOf(out_surfaces[0]), fs, c->blend_replace_rgb,
                   c->mid_channels.view, consts, q))
      return false;

   /* 色度：U、V 两行挪到前两行；矩形换到色度平面的坐标，取样坐标按这个矩形在
    * 亮度坐标下的位置（2 倍）换到中间表面上。 */
   VpPutMatrix(consts, VP_CONST_PRE, ChromaPlaneMatrix(cp.pre));
   const Rect cr = ChromaRect(target_rect);
   const ChromaSampling off = OutputChromaSampling(out_cs.siting, c->mid_width,
                                                   c->mid_height);
   q.dst = cr;
   q.clip = cr;
   q.src[0] = (float)(2 * cr.left - target_rect.left) / mw + off.du;
   q.src[1] = (float)(2 * cr.top - target_rect.top) / mh + off.dv;
   q.src[2] = (float)(2 * cr.right - target_rect.left) / mw + off.du;
   q.src[3] = (float)(2 * cr.bottom - target_rect.top) / mh + off.dv;
   if (!VpDrawQuad(pipe, c, VpTargetOf(out_surfaces[1]), fs, c->blend_replace_rgb,
                   c->mid_channels.view, consts, q))
      return false;
   c->counters->drawn_layers += 2;
   return true;
}

/* SOURCE_STREAM 的三种情况见 VideoProcessorState.h 的 ResolveAlphaFill：指定的
 * 一路本次画了且带 alpha 时叠完各层再画一遍只写 alpha；画了而不带 alpha 时背景
 * 连同 alpha 1.0 写满输出目标矩形；没有画时背景只写颜色。其余模式照计划的
 * write_alpha。 */
struct VideoCoreVpAlphaDraw
VideoCoreVpAlphaDrawOf(const AlphaPlan &plan, const struct VideoCoreVpLayer *layers,
                       uint32_t layer_count)
{
   struct VideoCoreVpAlphaDraw out;
   out.bg_alpha = plan.write_alpha;
   out.fill_layer = NULL;
   if (!plan.use_pixel_alpha)
      return out;
   const VideoCoreVpLayer *drawn = NULL;
   for (uint32_t n = 0; n < layer_count; n++) {
      if (layers[n].index == plan.stream_index)
         drawn = &layers[n];
   }
   if (drawn == NULL)
      return out;
   if (drawn->source_alpha)
      out.fill_layer = drawn;
   else
      out.bg_alpha = true;
   return out;
}

enum VideoCoreVpBltResult
VideoCoreVpBlt(struct pipe_context *pipe, struct VideoCoreCompositor *comp,
               const struct VideoCoreVpBltDesc *desc)
{
   const OutputState &output = *desc->output;
   struct VideoCoreVpCounters *counters = comp->counters;
   const uint32_t out_format = desc->out_format;
   const bool out_yuv = FormatIsYuv(out_format);
   const Rect target = desc->target;

   /* 输出颜色空间不可用时不论有没有启用的输入都拒绝。 */
   const VlColorSpace out_cs = ResolveColorSpace(output.color_space,
                                                 output.color_space1,
                                                 output.color_space_version,
                                                 out_format);
   if (!out_cs.valid) {
      if (d3d10umd_log_slot(&counters->reject_output_colorspace)) {
         DebugPrintf("video: VideoProcessorBlt REJECT object=output "
                     "field=ColorSpace value=0x%08x/0x%08x version=%u format=%u "
                     "reason=%u (the output color space type must match the "
                     "output format)\n", (unsigned)output.color_space,
                     (unsigned)output.color_space1,
                     (unsigned)output.color_space_version, (unsigned)out_format,
                     (unsigned)out_cs.reason);
      }
      return VIDEO_VP_BLT_INVALID;
   }
   VlColorSpace target_space;
   uint32_t target_bpc = 8;
   VpTargetSpace(out_cs, out_format, &target_space, &target_bpc);

   /* 背景色：alpha 按填充模式（DESTINATION 不写 alpha），颜色按输出一侧换算。 */
   bool bg_defaulted = false;
   const VlColorSpace bg_space =
      BackgroundYcbcrSpace(output.color_space, output.color_space1,
                           output.color_space_version, &bg_defaulted);
   if (output.background_ycbcr && bg_defaulted &&
       d3d10umd_log_slot(&counters->not_applied_bg_colorspace)) {
      DebugPrintf("video: VideoProcessorBlt NOT-APPLIED object=output "
                  "field=Background/ColorSpace value=0x%08x/0x%08x version=%u "
                  "(the color space carries no YCbCr matrix; the YCbCr "
                  "background uses the default BT.601 limited range)\n",
                  (unsigned)output.color_space, (unsigned)output.color_space1,
                  (unsigned)output.color_space_version);
   }
   const struct VideoCoreVpAlphaDraw alpha_draw =
      VideoCoreVpAlphaDrawOf(*desc->alpha_fill, desc->layers, desc->layer_count);
   const VideoCoreVpLayer *fill_layer = alpha_draw.fill_layer;
   const bool fill_pass = fill_layer != NULL;
   const bool write_alpha = alpha_draw.bg_alpha;
   Color bg = desc->background;
   bg.a = write_alpha ? desc->alpha_fill->alpha : 1.0f;
   const Color bg_target = BackgroundTargetColor(bg, output.background_ycbcr, bg_space,
                                                 target_space, target_bpc);

   /* 绘制目标：RGB 输出直接画输出表面；NV12 输出先画中间表面（原点在输出目标
    * 矩形的左上角）。中间表面的建与重建不改绑定，放在保存之前。 */
   VpTarget dst;
   int32_t ox = 0, oy = 0;
   if (out_yuv) {
      const uint32_t w = (uint32_t)RectWidth(target);
      const uint32_t h = (uint32_t)RectHeight(target);
      if (!VpEnsureIntermediate(pipe, comp, w, h)) {
         if (d3d10umd_log_slot(&counters->reject_intermediate)) {
            DebugPrintf("video: VideoProcessorBlt REJECT object=device "
                        "field=intermediate value=NULL %ux%u format=%s (the NV12 "
                        "output composes into an RGBA16F surface that could not "
                        "be created)\n", w, h,
                        util_format_short_name(PIPE_FORMAT_R16G16B16A16_FLOAT));
         }
         return VIDEO_VP_BLT_FAILED;
      }
      struct pipe_surface mid;
      memset(&mid, 0, sizeof mid);
      mid.texture = comp->mid;
      mid.format = comp->mid->format;
      dst = VpTargetOf(mid);
      ox = target.left;
      oy = target.top;
   } else {
      dst = VpTargetOf(desc->out_surfaces[0]);
   }

   if (!VideoPipeStateSave(pipe)) {
      if (d3d10umd_log_slot(&counters->reject_save)) {
         DebugPrintf("video: VideoProcessorBlt FAIL object=device "
                     "field=VideoPipeStateSave value=failed (the pipe state cannot "
                     "be saved; drawing is skipped)\n");
      }
      return VIDEO_VP_BLT_FAILED;
   }
   pipe->bind_rasterizer_state(pipe, comp->rast);
   pipe->bind_depth_stencil_alpha_state(pipe, comp->dsa);
   pipe->bind_vertex_elements_state(pipe, comp->velems);
   pipe->bind_vs_state(pipe, comp->vs);

   uint32_t failed = 0;
   const Rect bg_rect = MakeRect(target.left - ox, target.top - oy,
                                 target.right - ox, target.bottom - oy);
   /* 中间表面的 alpha 不进输出，背景按 RGBA 写满。 */
   if (!VpDrawBackground(pipe, comp, dst, bg_rect, bg_target,
                         out_yuv ? true : write_alpha)) {
      failed++;
      if (d3d10umd_log_slot(&counters->reject_layer)) {
         DebugPrintf("video: VideoProcessorBlt FAIL object=output "
                     "field=background-upload value=NULL (the vertex or constant "
                     "upload failed)\n");
      }
   }

   /* 逐层叠加：没画成的一层各自写了原因，有一层没画成就按失败回，调用方不能把
    * 缺了一层的帧当成成功。目标矩形与输出目标矩形不相交的一层没有可画的内容，
    * 不算失败。 */
   for (uint32_t n = 0; n < desc->layer_count && failed == 0; n++) {
      const VideoCoreVpLayer &s = desc->layers[n];
      const Rect clip = IntersectRect(s.geom.dst, target);
      if (RectEmpty(clip))
         continue;
      if (!VpDrawLayer(pipe, comp, dst, s, clip, ox, oy, out_format,
                       out_yuv ? "intermediate" : "rgb", false))
         failed++;
   }

   /* SOURCE_STREAM 的 alpha 一遍：只在 RGB 输出上画（NV12 输出没有 alpha 通道，
    * 中间表面的 alpha 不进输出）。 */
   if (fill_pass && !out_yuv && failed == 0) {
      const Rect clip = IntersectRect(fill_layer->geom.dst, target);
      if (!RectEmpty(clip) &&
          !VpDrawLayer(pipe, comp, dst, *fill_layer, clip, ox, oy, out_format,
                       "alpha", true))
         failed++;
   }

   if (out_yuv && failed == 0 &&
       !VpDrawNv12Planes(pipe, comp, desc->out_surfaces, target, out_cs))
      failed++;

   /* 先解绑本层的顶点缓冲再还原：应用一个顶点缓冲都没绑时，上传的那块不留在
    * 0 号槽。 */
   pipe->set_vertex_buffers(pipe, 0, NULL);
   VideoPipeStateRestore(pipe);
   return failed == 0 ? VIDEO_VP_BLT_OK : VIDEO_VP_BLT_FAILED;
}
