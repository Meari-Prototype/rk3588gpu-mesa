/*
 * Copyright (C) 2008 VMware, Inc.
 * Copyright (C) 2014 Broadcom
 * Copyright (C) 2018 Alyssa Rosenzweig
 * Copyright (C) 2019 Collabora, Ltd.
 * Copyright (C) 2012 Rob Clark <robclark@freedesktop.org>
 * SPDX-License-Identifier: MIT
 */

#include "draw/draw_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "util/format/u_format.h"
#include "util/format/u_format_s3tc.h"
#include "util/os_time.h"
#include "util/u_debug.h"
#include "util/u_memory.h"
#include "util/u_process.h"
#include "util/u_screen.h"
#include "util/u_video.h"
#include "util/xmlconfig.h"
#include "util/mesa-sha1.h"
#include "util/perf/cpu_trace.h"
#include "git_sha1.h" /* For MESA_GIT_SHA1: 驱动 UUID 里带提交号 */

#include <fcntl.h>

#include "drm-uapi/drm_fourcc.h"
#include "drm-uapi/panfrost_drm.h"

#include "decode.h"
#include "pan_afbc.h"
#include "pan_afrc.h"
#include "pan_bo.h"
#include "pan_compute_caps.h"
#include "pan_device_id.h"
#include "pan_fence.h"
#include "pan_public.h"
#include "pan_resource.h"
#include "pan_screen.h"
#include "pan_viewport_array.h"
#include "pan_subgroup_caps.h"
#include "pan_tess_caps.h" /* 外壳与域的能力判定与取值 */
#include "pan_tess.h"      /* panfrost_tess_enabled */
#include "pan_compiler.h"
#include "pan_util.h"

#include "pan_context.h"

#ifdef _WIN32
#include "compiler/glsl_types.h"
#include "lib/kmod/pan_wddm_kmod.h"
#endif
#define DEFAULT_MAX_AFBC_PACKING_RATIO 90

/* clang-format off */
static const struct debug_named_value panfrost_debug_options[] = {
   {"perf",       PAN_DBG_PERF,       "Enable performance warnings"},
   {"trace",      PAN_DBG_TRACE,      "Trace the command stream"},
   {"dirty",      PAN_DBG_DIRTY,      "Always re-emit all state"},
   {"sync",       PAN_DBG_SYNC,       "Wait for each job's completion and abort on GPU faults"},
   {"nofp16",     PAN_DBG_NOFP16,     "Disable 16-bit support"},
   {"gl3",        PAN_DBG_GL3,        "Enable experimental GL 3.x implementation, up to 3.3"},
   {"noafbc",     PAN_DBG_NO_AFBC,    "Disable AFBC support"},
   {"nocrc",      PAN_DBG_NO_CRC,     "Disable transaction elimination"},
   {"linear",     PAN_DBG_LINEAR,     "Force linear textures"},
   {"strict_import", PAN_DBG_STRICT_IMPORT, "Use the explicit WSI stride and fail if it's not properly aligned"},
   {"nocache",    PAN_DBG_NO_CACHE,   "Disable BO cache"},
   {"dump",       PAN_DBG_DUMP,       "Dump all graphics memory"},
#ifdef PAN_DBG_OVERFLOW
   {"overflow",   PAN_DBG_OVERFLOW,   "Check for buffer overflows in pool uploads"},
#endif
   {"yuv",        PAN_DBG_YUV,        "Tint YUV textures with blue for 1-plane and green for 2-plane"},
   {"forcepack",  PAN_DBG_FORCE_PACK, "Pack AFBC textures progressively in the background"},
   {"cs",         PAN_DBG_CS,         "Enable extra checks in command stream"},
   DEBUG_NAMED_VALUE_END
};
/* clang-format on */

static const char *
panfrost_get_name(struct pipe_screen *screen)
{
   return pan_screen(screen)->renderer_string;
}

static const char *
panfrost_get_vendor(struct pipe_screen *screen)
{
   return "Mesa";
}

static const char *
panfrost_get_device_vendor(struct pipe_screen *screen)
{
   return "Arm";
}

static int
from_kmod_group_allow_priority_flags(
   enum pan_kmod_group_allow_priority_flags kmod_flags)
{
   int flags = 0;

   if (kmod_flags & PAN_KMOD_GROUP_ALLOW_PRIORITY_REALTIME)
      flags |= PIPE_CONTEXT_PRIORITY_REALTIME;

   if (kmod_flags & PAN_KMOD_GROUP_ALLOW_PRIORITY_HIGH)
      flags |= PIPE_CONTEXT_PRIORITY_HIGH;

   if (kmod_flags & PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM)
      flags |= PIPE_CONTEXT_PRIORITY_MEDIUM;

   if (kmod_flags & PAN_KMOD_GROUP_ALLOW_PRIORITY_LOW)
      flags |= PIPE_CONTEXT_PRIORITY_LOW;

   return flags;
}

static uint32_t
pipe_to_pan_bind_flags(uint32_t pipe_bind_flags)
{
   uint32_t pan_bind_flags = 0;

   if (pipe_bind_flags & PIPE_BIND_DEPTH_STENCIL)
      pan_bind_flags |= PAN_BIND_DEPTH_STENCIL;
   if (pipe_bind_flags & PIPE_BIND_RENDER_TARGET)
      pan_bind_flags |= PAN_BIND_RENDER_TARGET;
   if (pipe_bind_flags & PIPE_BIND_VERTEX_BUFFER)
      pan_bind_flags |= PAN_BIND_VERTEX_BUFFER;
   if (pipe_bind_flags & PIPE_BIND_SAMPLER_VIEW)
      pan_bind_flags |= PAN_BIND_SAMPLER_VIEW;
   if (pipe_bind_flags & PIPE_BIND_SHADER_IMAGE)
      pan_bind_flags |= PAN_BIND_STORAGE_IMAGE;

   return pan_bind_flags;
}

static unsigned
get_max_msaa(struct panfrost_device *dev, enum pipe_format format)
{
   unsigned max_tib_size = pan_query_tib_size(dev->model);
   unsigned max_cbuf_atts = pan_get_max_cbufs(dev->arch, max_tib_size);

   unsigned format_size =
      pan_format_tib_size(format, dev->blendable_formats[format].internal);

   unsigned max_msaa = pan_get_max_msaa(dev->arch, max_tib_size,
                                        max_cbuf_atts, format_size);
   assert(format_size > 16 || max_msaa >= 4);

   /* t760 (GPU ID 0x750 - not a typo) has a HW issue in versions before
    * the r1p0 version, which prevents 16x MSAA from working properly.
    */
   if (panfrost_device_gpu_prod_id(dev) == 0x750 &&
       panfrost_device_gpu_rev(dev) < 0x1000)
      max_msaa = MIN2(max_msaa, 8);

   if (dev->model->quirks.max_4x_msaa)
      max_msaa = MIN2(max_msaa, 4);

   return max_msaa;
}

/**
 * Query format support for creating a texture, drawing surface, etc.
 * \param format  the format to test
 * \param type  one of PIPE_TEXTURE, PIPE_SURFACE
 */
static bool
panfrost_is_format_supported(struct pipe_screen *screen,
                             enum pipe_format format,
                             enum pipe_texture_target target,
                             unsigned sample_count,
                             unsigned storage_sample_count, unsigned bind)
{
   struct panfrost_device *dev = pan_device(screen);

   unsigned max_msaa = get_max_msaa(dev, format);
   if (!util_is_power_of_two_or_zero(sample_count) ||
       MAX2(sample_count, 1) > max_msaa)
      return false;

   if (sample_count == 2 && dev->arch < 12)
      return false;

   if (MAX2(sample_count, 1) != MAX2(storage_sample_count, 1))
      return false;

   /* Z16 causes dEQP failures on t720 */
   if (format == PIPE_FORMAT_Z16_UNORM && dev->arch <= 4)
      return false;

   /* Check we support the format with the given bind */

   unsigned pan_bind_flags = pipe_to_pan_bind_flags(bind);
   struct pan_format fmt = dev->formats[format];
   unsigned fmt_bind_flags = fmt.bind;

   /* Also check that compressed texture formats are supported on this
    * particular chip. They may not be depending on system integration
    * differences. */

   bool supported =
      !util_format_is_compressed(format) ||
      panfrost_supports_compressed_format(dev, fmt.texfeat_bit);

   if (!supported)
      return false;

   if (bind & PIPE_BIND_DEPTH_STENCIL) {
      /* On panfrost, S8_UINT is actually stored as X8S8_UINT, which
       * causes us headaches when we try to bind it as DEPTH_STENCIL;
       * the gallium driver doesn't handle this correctly. So reject
       * it for now.
       */
      switch (format) {
      case PIPE_FORMAT_S8_UINT:
         fmt_bind_flags &= ~PAN_BIND_DEPTH_STENCIL;
         break;
      default:
         /* no other special handling required yet */
         break;
      }
   }

   return MALI_EXTRACT_INDEX(fmt.hw) &&
      ((pan_bind_flags & ~fmt_bind_flags) == 0);
}

static void
panfrost_query_compression_rates(struct pipe_screen *screen,
                                 enum pipe_format format, int max,
                                 uint32_t *rates, int *count)
{
   struct panfrost_device *dev = pan_device(screen);

   if (!dev->has_afrc) {
      *count = 0;
      return;
   }

   *count = pan_afrc_query_rates(format, max, rates);
}

struct panfrost_yuv_format_lowering {
   unsigned nres;
   enum pipe_format res_formats[3];
};

static struct panfrost_yuv_format_lowering
panfrost_lower_yuv_format(struct panfrost_device *dev,
                          enum pipe_format format)
{
   assert(util_format_is_yuv(format));

   switch (format) {
#define TRY_LOWERING(...)                                                      \
   do {                                                                        \
      const enum pipe_format out_fmts__[] = {__VA_ARGS__};                     \
      bool supported__ = true;                                                 \
      for (unsigned r__ = 0; r__ < ARRAY_SIZE(out_fmts__); r__++) {            \
         supported__ &=                                                        \
            !!(dev->formats[out_fmts__[r__]].bind & PAN_BIND_SAMPLER_VIEW);    \
      }                                                                        \
      if (supported__) {                                                       \
         return (struct panfrost_yuv_format_lowering){                         \
            .nres = ARRAY_SIZE(out_fmts__),                                    \
            .res_formats = {__VA_ARGS__},                                      \
         };                                                                    \
      }                                                                        \
   } while (0)

   case PIPE_FORMAT_AYUV:
      TRY_LOWERING(PIPE_FORMAT_RGBA8888_UNORM);
      break;
   case PIPE_FORMAT_XYUV:
      TRY_LOWERING(PIPE_FORMAT_RGBX8888_UNORM);
      break;
   case PIPE_FORMAT_Y410:
      TRY_LOWERING(PIPE_FORMAT_R10G10B10A2_UNORM);
      break;
   case PIPE_FORMAT_Y412:
   case PIPE_FORMAT_Y416:
      TRY_LOWERING(PIPE_FORMAT_R16G16B16A16_UNORM);
      break;
   case PIPE_FORMAT_YUYV:
      TRY_LOWERING(PIPE_FORMAT_R8G8_R8B8_UNORM);
      TRY_LOWERING(PIPE_FORMAT_RG88_UNORM, PIPE_FORMAT_BGRA8888_UNORM);
      break;
   case PIPE_FORMAT_UYVY:
      TRY_LOWERING(PIPE_FORMAT_G8R8_B8R8_UNORM);
      TRY_LOWERING(PIPE_FORMAT_RG88_UNORM, PIPE_FORMAT_RGBA8888_UNORM);
      break;
   case PIPE_FORMAT_YVYU:
      TRY_LOWERING(PIPE_FORMAT_R8B8_R8G8_UNORM);
      TRY_LOWERING(PIPE_FORMAT_RG88_UNORM, PIPE_FORMAT_BGRA8888_UNORM);
      break;
   case PIPE_FORMAT_VYUY:
      TRY_LOWERING(PIPE_FORMAT_B8R8_G8R8_UNORM);
      TRY_LOWERING(PIPE_FORMAT_RG88_UNORM, PIPE_FORMAT_RGBA8888_UNORM);
      break;
   case PIPE_FORMAT_NV12:
      TRY_LOWERING(PIPE_FORMAT_R8_G8B8_420_UNORM);
      TRY_LOWERING(PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_RG88_UNORM);
      break;
   case PIPE_FORMAT_NV21:
      TRY_LOWERING(PIPE_FORMAT_R8_B8G8_420_UNORM);
      TRY_LOWERING(PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_RG88_UNORM);
      break;
   case PIPE_FORMAT_NV16:
      TRY_LOWERING(PIPE_FORMAT_R8_G8B8_422_UNORM);
      TRY_LOWERING(PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_RG88_UNORM);
      break;
   case PIPE_FORMAT_NV61:
      TRY_LOWERING(PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_RG88_UNORM);
      break;
   case PIPE_FORMAT_NV24:
      TRY_LOWERING(PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_RG88_UNORM);
      break;
   case PIPE_FORMAT_NV42:
      TRY_LOWERING(PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_RG88_UNORM);
      break;
   case PIPE_FORMAT_NV15:
      TRY_LOWERING(PIPE_FORMAT_R10_G10B10_420_UNORM);
      break;
   case PIPE_FORMAT_NV20:
      TRY_LOWERING(PIPE_FORMAT_R10_G10B10_422_UNORM);
      break;
   case PIPE_FORMAT_IYUV:
      TRY_LOWERING(PIPE_FORMAT_R8_G8_B8_420_UNORM);
      TRY_LOWERING(PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_R8_UNORM);
      break;
   case PIPE_FORMAT_YV12:
      TRY_LOWERING(PIPE_FORMAT_R8_B8_G8_420_UNORM);
      TRY_LOWERING(PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_R8_UNORM);
      break;
   case PIPE_FORMAT_Y8U8V8_420_UNORM_PACKED:
      TRY_LOWERING(PIPE_FORMAT_R8G8B8_420_UNORM_PACKED);
      break;
   case PIPE_FORMAT_Y10U10V10_420_UNORM_PACKED:
      TRY_LOWERING(PIPE_FORMAT_R10G10B10_420_UNORM_PACKED);
      break;
   case PIPE_FORMAT_Y210:
      TRY_LOWERING(PIPE_FORMAT_X6R10X6G10_X6R10X6B10_422_UNORM);
      TRY_LOWERING(PIPE_FORMAT_RG1616_UNORM, PIPE_FORMAT_R16G16B16A16_UNORM);
      break;
   case PIPE_FORMAT_Y212:
   case PIPE_FORMAT_Y216:
      TRY_LOWERING(PIPE_FORMAT_R16G16_R16B16_422_UNORM);
      TRY_LOWERING(PIPE_FORMAT_RG1616_UNORM, PIPE_FORMAT_R16G16B16A16_UNORM);
      break;
   case PIPE_FORMAT_P010:
   case PIPE_FORMAT_P012:
   case PIPE_FORMAT_P016:
   case PIPE_FORMAT_P030:
      TRY_LOWERING(PIPE_FORMAT_R16_UNORM, PIPE_FORMAT_RG1616_UNORM);
      break;

   case PIPE_FORMAT_Y10X6_U10X6_V10X6_420_UNORM:
   case PIPE_FORMAT_Y10X6_U10X6_V10X6_422_UNORM:
   case PIPE_FORMAT_Y10X6_U10X6_V10X6_444_UNORM:
   case PIPE_FORMAT_Y12X4_U12X4_V12X4_420_UNORM:
   case PIPE_FORMAT_Y12X4_U12X4_V12X4_422_UNORM:
   case PIPE_FORMAT_Y12X4_U12X4_V12X4_444_UNORM:
   case PIPE_FORMAT_Y16_U16_V16_420_UNORM:
   case PIPE_FORMAT_Y16_U16_V16_422_UNORM:
   case PIPE_FORMAT_Y16_U16_V16_444_UNORM:
      TRY_LOWERING(PIPE_FORMAT_R16_UNORM, PIPE_FORMAT_R16_UNORM,
                   PIPE_FORMAT_R16_UNORM);
      break;

#undef TRY_LOWERING

   default:
      break;
   }

   mesa_loge("%s is not supported\n", util_format_name(format));
   return (struct panfrost_yuv_format_lowering){0};
}

/* We always support linear and tiled operations, both external and internal.
 * We support AFBC for a subset of formats, and colourspace transform for a
 * subset of those. */

static void
panfrost_walk_dmabuf_modifiers(struct pipe_screen *screen,
                               enum pipe_format format, int max,
                               uint64_t *modifiers, unsigned int *external_only,
                               int *out_count, uint64_t test_modifier, bool allow_afrc)
{
   struct panfrost_device *dev = pan_device(screen);
   bool is_yuv = util_format_is_yuv(format);
   struct panfrost_yuv_format_lowering yuv_lowering = {0};

   if (is_yuv) {
      yuv_lowering =
         panfrost_lower_yuv_format(dev, format);

      /* If we get there, format support must have been validated beforehand,
       * and the lowering can't return 0 resouces. Similarly, it can't be a YUV
       * format either. */
      assert(yuv_lowering.nres >= 1);
      for (unsigned i = 0; i < yuv_lowering.nres; i++)
         assert(!util_format_is_yuv(yuv_lowering.res_formats[i]));

      if (yuv_lowering.nres == 1)
         format = yuv_lowering.res_formats[0];
   }

   PANFROST_EMULATED_MODIFIERS(emulated_mods);
   PAN_SUPPORTED_MODIFIERS(native_mods);
   unsigned count = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(native_mods); ++i) {
      uint64_t mod =  native_mods[i];

      /* 64 KiB 交错布局没有实现 WSI 与显式修饰符的导出，不对外报，WSI 因此也
       * 不会用到它（照上游） */
      if (mod == DRM_FORMAT_MOD_ARM_INTERLEAVED_64K)
         continue;

      if ((dev->debug & PAN_DBG_NO_AFBC) && drm_is_afbc(mod))
         continue;

      if (!allow_afrc && drm_is_afrc(mod))
         continue;

      /* Some single-plane subsampled YUV formats need to be lowered to two
       * resources pointing to the same image. Such aliasing only works with
       * linear images, so bail out early if that's the case and the modifier is
       * not linear. */
      if (yuv_lowering.nres > util_format_get_num_planes(format) &&
          mod != DRM_FORMAT_MOD_LINEAR)
         continue;

      /* Defer the <modifier,format> test to the mod handler. */
      bool supported;
      if (is_yuv && yuv_lowering.nres > 1) {
         supported = true;
         for (unsigned r = 0; r < yuv_lowering.nres; r++) {
            enum pipe_format res_format = yuv_lowering.res_formats[r];

            supported &= pan_image_test_modifier_with_format(
               &dev->kmod.dev->props, mod, res_format);
         }
      } else {
         supported = pan_image_test_modifier_with_format(&dev->kmod.dev->props,
                                                         mod, format);
      }

      if (!supported)
         continue;

      if (test_modifier != DRM_FORMAT_MOD_INVALID && test_modifier != mod)
         continue;

      if (max > (int)count) {
         modifiers[count] = mod;

         if (external_only)
            external_only[count] = is_yuv;
      }
      count++;
   }

   for (unsigned i = 0; i < ARRAY_SIZE(emulated_mods); ++i) {
      if (drm_is_mtk_tiled(emulated_mods[i]) &&
          !panfrost_format_supports_mtk_tiled(format))
         continue;

      if (test_modifier != DRM_FORMAT_MOD_INVALID &&
          test_modifier != emulated_mods[i])
         continue;

      if (max > (int)count) {
         modifiers[count] = emulated_mods[i];

         if (external_only)
            external_only[count] = true;
      }
      count++;
   }

   *out_count = count;
}

static void
panfrost_query_dmabuf_modifiers(struct pipe_screen *screen,
                                enum pipe_format format, int max,
                                uint64_t *modifiers,
                                unsigned int *external_only, int *out_count)
{
   panfrost_walk_dmabuf_modifiers(screen, format, max, modifiers, external_only,
                                  out_count, DRM_FORMAT_MOD_INVALID, true);
}

static void
panfrost_query_compression_modifiers(struct pipe_screen *screen,
                                     enum pipe_format format, uint32_t rate,
                                     int max, uint64_t *modifiers, int *count)
{
   struct panfrost_device *dev = pan_device(screen);

   if (rate == PIPE_COMPRESSION_FIXED_RATE_NONE)
      /* no compression requested, return all non-afrc formats */
      panfrost_walk_dmabuf_modifiers(screen, format, max, modifiers,
                                     NULL, /* external_only */
                                     count,
                                     DRM_FORMAT_MOD_INVALID,
                                     false /* disallow afrc */);
   else if (dev->has_afrc)
      *count = pan_afrc_get_modifiers(format, rate, max, modifiers);
   else
      *count = 0;  /* compression requested but not supported */
}

static bool
panfrost_is_dmabuf_modifier_supported(struct pipe_screen *screen,
                                      uint64_t modifier,
                                      enum pipe_format format,
                                      bool *external_only)
{
   uint64_t unused;
   unsigned int uint_extern_only = 0;
   int count;

   if (format_requires_afbc(format) && !drm_is_afbc(modifier))
      return false;

   panfrost_walk_dmabuf_modifiers(screen, format, 1, &unused, &uint_extern_only,
                                  &count, modifier, true);

   if (external_only)
      *external_only = uint_extern_only ? true : false;


   return count > 0;
}

static unsigned int
panfrost_get_dmabuf_modifier_planes(struct pipe_screen *pscreen, uint64_t modifier,
                                    enum pipe_format format)
{
   unsigned int planes = util_format_get_num_planes(format);

   return planes;
}

static void
panfrost_init_shader_caps(struct panfrost_screen *screen)
{
   struct panfrost_device *dev = &screen->dev;
   bool is_nofp16 = dev->debug & PAN_DBG_NOFP16;
   /* 外壳与域两个阶段的开关（v10 且 RK_GS 不为 0）。判定与
    * pan_tess.c 挂钩子用的是同一个函数，不会出现"报了能力位但钩子是空的" */
   const bool tess_enabled = panfrost_tess_enabled(&screen->base);

   /* 与 asahi 的 agx_init_shader_caps 对照要用到的两个数：那边 max_inputs 非顶点阶段
    * 是 32、max_outputs 非片元阶段是 32。这里报的是 PIPE_MAX_ATTRIBS，取值相同 */
   STATIC_ASSERT(PIPE_MAX_ATTRIBS == 32);
   STATIC_ASSERT(PAN_MAX_CONST_BUFFERS == 16);

   for (unsigned i = 0; i <= MESA_SHADER_COMPUTE; i++) {
      struct pipe_shader_caps *caps =
         (struct pipe_shader_caps *)&screen->base.shader_caps[i];

      switch (i) {
      case MESA_SHADER_VERTEX:
      case MESA_SHADER_FRAGMENT:
      case MESA_SHADER_COMPUTE:
         break;
      case MESA_SHADER_GEOMETRY:
         /* 与 VS 同样的能力位（tgsi_to_nir 按
          * shader_caps[GEOMETRY].integers 决定整数指令，u_blitter 按
          * max_instructions 判断要不要存取 GS）；缺省打开，RK_GS=0 时保持全 0 */
         if (!screen->gs_enabled)
            continue;
         break;
      case MESA_SHADER_TESS_CTRL:
      case MESA_SHADER_TESS_EVAL:
         /* 外壳与域两个阶段报与其它阶段同一组能力位（对照 asahi
          * 的 agx_init_shader_caps：那边六个阶段用同一组数，逐项对照与两处不同值的
          * 理由见 rk3588gpu-win/docs/d3d11/tessellation/pan-stages/reference.md）。
          * max_instructions 为 0 就是"屏没有这个阶段"，前端的建入口据此拒绝
          *（Shader.cpp 的阶段能力判定）；RK_GS=0 或不到 v10 时保持全 0 */
         if (!tess_enabled)
            continue;
         break;
      default:
         continue;
      }

      /* We only allow observable side effects (memory writes) in compute and
       * fragment shaders. Side effects in the geometry pipeline cause
       * trouble with IDVS and conflict with our transform feedback lowering.
       *
       * 域与顶点、几何阶段同一待遇：写外部内存的域由绘制选路改走细分链之后
       * 的几何链，域的软件变体作几何链第一步，一个索引一次调用、写每个域点
       * 一次（pan_cmdstream_tess.c 的 panfrost_tess_draw_vbo 与 pan_sidefx.h）；写
       * 内存的顶点阶段同样改走几何链。外壳改写成计算程序，与计算同一待遇。
       * 几何着色器模拟关着时三段都报 0：那时没有几何链可走。
       *
       * rk3588gpu-win：几何着色器模拟开着时（缺省，RK_GS=0 关闭），顶点、几何与域
       * 阶段经几何链运行——软件顶点着色器当计算程序派发，几何着色器拆成 poly
       * 的几个程序，域走域的软件变体，三者都能写外部内存，因此按像素阶段的口径
       * 报图像与着色器缓冲槽。
       */
      bool allow_side_effects =
         (i != MESA_SHADER_VERTEX && i != MESA_SHADER_GEOMETRY &&
          i != MESA_SHADER_TESS_CTRL && i != MESA_SHADER_TESS_EVAL) ||
         (screen->gs_enabled &&
          (i == MESA_SHADER_VERTEX || i == MESA_SHADER_GEOMETRY ||
           i == MESA_SHADER_TESS_CTRL || i == MESA_SHADER_TESS_EVAL));

      caps->max_instructions =
      caps->max_alu_instructions =
      caps->max_tex_instructions =
      caps->max_tex_indirections = 16384; /* arbitrary */
      caps->max_control_flow_depth = 1024; /* arbitrary */
      /* Used as ABI on Midgard */
      caps->max_inputs = dev->arch >= 9 ? 32 : 16;
      caps->max_outputs = i == MESA_SHADER_FRAGMENT ? 8 : PIPE_MAX_ATTRIBS;
      caps->max_temps = 256; /* arbitrary */
      caps->max_const_buffer0_size = 16 * 1024 * sizeof(float);
      STATIC_ASSERT(PAN_MAX_CONST_BUFFERS < 0x100);
      caps->max_const_buffers = PAN_MAX_CONST_BUFFERS;
      caps->indirect_temp_addr = dev->arch >= 6;
      caps->indirect_const_addr = true;
      caps->integers = true;
      /* The Bifrost compiler supports full 16-bit. Midgard could but int16
       * support is untested, so restrict INT16 to Bifrost. Midgard
       * architecturally cannot support fp16 derivatives. */
      caps->fp16 =
      caps->glsl_16bit_consts = !is_nofp16;
      caps->fp16_derivatives =
      caps->fp16_const_buffers = dev->arch >= 6 && !is_nofp16;
      caps->glsl_16bit_load_dst = true;
      /* Blocked on https://gitlab.freedesktop.org/mesa/mesa/-/issues/6075 */
      caps->int16 = false;
      STATIC_ASSERT(PIPE_MAX_SAMPLERS < 0x10000);
      caps->max_texture_samplers = PIPE_MAX_SAMPLERS;
      STATIC_ASSERT(PIPE_MAX_SHADER_SAMPLER_VIEWS < 0x10000);
      caps->max_sampler_views = PIPE_MAX_SHADER_SAMPLER_VIEWS;
      caps->supported_irs = (1 << PIPE_SHADER_IR_NIR);
      caps->max_shader_buffers = allow_side_effects ? PIPE_MAX_SHADER_BUFFERS : 0;
      caps->max_shader_images = allow_side_effects ? PIPE_MAX_SHADER_IMAGES : 0;
   }
}

static void
panfrost_init_compute_caps(struct panfrost_screen *screen)
{
   struct panfrost_device *dev = &screen->dev;

   struct pipe_compute_caps *caps =
      (struct pipe_compute_caps *)&screen->base.compute_caps;

   caps->address_bits = 64;

   caps->grid_dimension = 3;

   caps->max_grid_size[0] =
   caps->max_grid_size[1] =
   caps->max_grid_size[2] = 65535;

   /* 工作组上限按架构算，取值与理由见 pan_compute_caps.h 的文件头注：
    * arch >= 6 报每组 1024 个线程（Mali-G610 的硬件上限，与开发板 Vulkan 驱动
    * 的报值一致）；Midgard 报 128（寄存器用满时硬件只支持 64 个线程，
    * 管线规范的最小值是 128）。单测按开发板报值核对这三个数。
    *
    * 1024 个线程的组不会超配寄存器：Bifrost 与更新的架构把每线程寄存器压到
    * 32 或 64 个（BI_MAX_REGS），放不下的临时值溢出到每线程 TLS，每线程寄存器
    * 因此不超过 64 个，不存在"每线程超过 64 个寄存器"的运行状态。
    * Mali-G610 每核 65536 个寄存器、2048 个线程：1024 x 64 正好用满一核，
    * 32 个寄存器一档可同驻两组。pan_compute_max_thread_count 按这两档算上限，
    * 寄存器压力大的内核只是变慢，能运行的线程数不受影响。三个方向的上限与总数
    * 同报 1024。 */
   const struct pan_compute_limits limits =
      pan_compute_limits_for_arch(dev->arch);

   caps->max_block_size[0] = limits.max_block_size[0];
   caps->max_block_size[1] = limits.max_block_size[1];
   caps->max_block_size[2] = limits.max_block_size[2];

   caps->max_threads_per_block = limits.max_threads_per_block;

   uint64_t total_ram;
   if (!os_get_total_physical_memory(&total_ram))
      total_ram = 0;

   /* We don't want to burn too much ram with the GPU. If the user has 4GiB
    * or less, we use at most half. If they have more than 4GiB, we use 3/4.
    */
   uint64_t available_ram;
   if (total_ram <= 4ull * 1024 * 1024 * 1024)
      available_ram = total_ram / 2;
   else
      available_ram = total_ram * 3 / 4;

   /* 48bit address space max, with the lower 32MB reserved. We clamp
    * things so it matches kmod VA range limitations.
    */
   uint64_t user_va_start =
      pan_clamp_to_usable_va_range(dev->kmod.dev, PAN_VA_USER_START);
   uint64_t user_va_end =
      pan_clamp_to_usable_va_range(dev->kmod.dev, PAN_VA_USER_END);

   /* We cannot support more than the VA limit */
   caps->max_global_size =
   caps->max_mem_alloc_size = MIN2(available_ram, user_va_end - user_va_start);

   caps->max_local_size = limits.max_local_size;
   caps->max_clock_frequency = 800; /* MHz -- TODO */
   caps->max_compute_units = dev->core_count;

   /* 子组：子组宽与每组最多几个子组。取值与依据见 pan_subgroup_caps.h 的文件头注。
    * 四个字段全都来自 pan_subgroup_caps_for_arch，rusticl 据此报 __opencl_c_subgroups
    * 与两个 shuffle 扩展；Midgard（arch < 6）上 max_subgroups 为 0，开关仍为假。 */
   const struct pan_subgroup_caps subgroup =
      pan_subgroup_caps_for_arch(dev->arch, pan_subgroup_size(dev->arch));

   caps->subgroup_sizes = subgroup.subgroup_sizes;
   caps->max_subgroups = subgroup.max_subgroups;

   caps->max_variable_threads_per_block = 1024; // TODO
}

static void
panfrost_init_screen_caps(struct panfrost_screen *screen)
{
   struct pipe_caps *caps = (struct pipe_caps *)&screen->base.caps;

   /* 细分的两项屏能力与补丁拓扑用同一个开关 */
   const bool tess_enabled = panfrost_tess_enabled(&screen->base);

   /* 子组能力的两套位值同值核对：pan_subgroup_caps.h 自带一份，驱动填的是 pipe 的
    * 那一套，两边同值才不会报错一位。位值改一边不改另一边时这里编不过。 */
   STATIC_ASSERT(PAN_SUBGROUP_FEATURE_BASIC == PIPE_SHADER_SUBGROUP_FEATURE_BASIC);
   STATIC_ASSERT(PAN_SUBGROUP_FEATURE_VOTE == PIPE_SHADER_SUBGROUP_FEATURE_VOTE);
   STATIC_ASSERT(PAN_SUBGROUP_FEATURE_ARITHMETIC ==
                 PIPE_SHADER_SUBGROUP_FEATURE_ARITHMETIC);
   STATIC_ASSERT(PAN_SUBGROUP_FEATURE_BALLOT == PIPE_SHADER_SUBGROUP_FEATURE_BALLOT);
   STATIC_ASSERT(PAN_SUBGROUP_FEATURE_SHUFFLE ==
                 PIPE_SHADER_SUBGROUP_FEATURE_SHUFFLE);
   STATIC_ASSERT(PAN_SUBGROUP_FEATURE_SHUFFLE_RELATIVE ==
                 PIPE_SHADER_SUBGROUP_FEATURE_SHUFFLE_RELATIVE);
   STATIC_ASSERT(PAN_SUBGROUP_FEATURE_CLUSTERED ==
                 PIPE_SHADER_SUBGROUP_FEATURE_CLUSTERED);
   STATIC_ASSERT(PAN_SUBGROUP_FEATURE_QUAD == PIPE_SHADER_SUBGROUP_FEATURE_QUAD);
   STATIC_ASSERT(PAN_SUBGROUP_FEATURE_ROTATE == PIPE_SHADER_SUBGROUP_FEATURE_ROTATE);
   STATIC_ASSERT(PAN_SUBGROUP_FEATURE_ROTATE_CLUSTERED ==
                 PIPE_SHADER_SUBGROUP_FEATURE_ROTATE_CLUSTERED);
   STATIC_ASSERT(PAN_SUBGROUP_STAGE_COMPUTE == BITFIELD_BIT(MESA_SHADER_COMPUTE));

   u_init_pipe_screen_caps(&screen->base, 1);

   caps->vendor_id = ARM_VENDOR_ID;

   struct panfrost_device *dev = &screen->dev;

   /* Our GL 3.x implementation is WIP */
   bool is_gl3 = dev->debug & PAN_DBG_GL3;

   unsigned max_tib_size =
      pan_query_tib_size(dev->model);

   caps->npot_textures = true;
   caps->mixed_color_depth_bits = true;
   caps->fragment_shader_texture_lod = true;
   caps->vertex_color_unclamped = true;
   caps->depth_clip_disable = true;
   caps->mixed_framebuffer_sizes = true;
   caps->frontend_noop = true;
   caps->sample_shading = dev->arch >= 6;
   caps->fragment_shader_derivatives = true;
   caps->framebuffer_no_attachment = true;
   caps->quads_follow_provoking_vertex_convention = true;
   caps->shader_pack_half_float = true;
   caps->has_const_bw = true;

   /* Removed in v9 (Valhall) */
   caps->depth_clip_disable_separate = dev->arch < 9;

   /* On v13+, point size cannot be set in the command stream anymore. */
   caps->point_size_fixed = dev->arch >= 13 ? PIPE_POINT_SIZE_LOWER_USER_ONLY
                                            : PIPE_POINT_SIZE_LOWER_NEVER;

   caps->max_render_targets =
   caps->fbfetch = pan_get_max_cbufs(dev->arch, max_tib_size);
   caps->fbfetch_coherent = true;

   caps->max_dual_source_render_targets = 1;

   caps->occlusion_query = true;
   caps->primitive_restart = true;
   caps->primitive_restart_fixed_index = true;

   caps->anisotropic_filter =
      panfrost_device_gpu_rev(dev) >= dev->model->min_rev_anisotropic;

   /* Compile side is TODO for Midgard. */
   caps->shader_clock = dev->arch >= 6 &&
      dev->kmod.dev->props.gpu_can_query_timestamp;
   caps->shader_realtime_clock = dev->arch >= 6 &&
      dev->kmod.dev->props.gpu_can_query_timestamp &&
      dev->kmod.dev->props.timestamp_device_coherent;

   /* pixel_local_storage is initially for valhall and bifrost only */
   caps->shader_pixel_local_storage_fast_size =
      caps->shader_pixel_local_storage_size = (dev->arch >= 6) ? 16 : 0;

   caps->vs_instanceid = true;
   caps->texture_multisample = true;
   caps->surface_sample_count = true;

   caps->device_reset_status_query = dev->arch >= 10;
   caps->robust_buffer_access_behavior = dev->arch >= 6;

   caps->sampler_view_target = true;
   caps->clip_halfz = true;
   caps->polygon_offset_clamp = true;
   caps->texture_swizzle = true;
   caps->texture_mirror_clamp_to_edge = true;
   caps->vertex_element_instance_divisor = true;
   caps->blend_equation_separate = true;
   caps->indep_blend_enable = true;
   caps->indep_blend_func = true;
   caps->generate_mipmap = true;
   caps->uma = true;
   caps->texture_float_linear = true;
   caps->texture_half_float_linear = true;
   caps->shader_array_components = true;
   caps->texture_buffer_objects = true;
   caps->buffer_sampler_view_rgba_only = true;
   caps->packed_uniforms = true;
   caps->image_load_formatted = true;
   caps->cube_map_array = true;
   caps->compute = true;
   caps->int64 = true;

   /* 子组：支持子组的阶段与运算。rusticl 的 subgroups_supported 看这里的 BASIC 位、
    * compute_caps 的 max_subgroups 与子组宽三项
    *（src/gallium/frontends/rusticl/core/device.rs 的 subgroups_supported），所以这四个字段
    * 由同一个函数给。
    *
    * 不设 caps->shader_subgroup_size：OpenGL 一侧用它决定报不报
    * GL_KHR_shader_subgroup（src/mesa/state_tracker/st_extensions.c 的
    * st_init_extensions），这里只让 OpenCL 报子组，OpenGL 一侧不报。 */
   const struct pan_subgroup_caps subgroup =
      pan_subgroup_caps_for_arch(dev->arch, pan_subgroup_size(dev->arch));

   caps->shader_subgroup_supported_stages = subgroup.supported_stages;
   caps->shader_subgroup_supported_features = subgroup.supported_features;

   caps->copy_between_compressed_and_plain_formats = true;

   caps->max_stream_output_buffers = PIPE_MAX_SO_BUFFERS;

   caps->max_stream_output_separate_components =
   caps->max_stream_output_interleaved_components = PIPE_MAX_SO_OUTPUTS;

   caps->stream_output_pause_resume = true;
   caps->stream_output_interleave_buffers = true;

   /* 几何着色器（GS 默认打开，RK_GS=0 关闭）。D3D10 要求一个 GS 最多输出 1024 个顶点、
    * 合计 1024 个标量分量；只有流 0（tgsi_to_nir 拒收别的流） */
   if (screen->gs_enabled) {
      caps->max_geometry_output_vertices = 1024;
      caps->max_geometry_total_output_components = 1024;
      caps->max_vertex_streams = 1;
   }

   /* Mali 没有视口结构，视口变换由顶点着色器按视口号选参数（pan_viewport_array.h、
    * pan_cmdstream.c）。D3D 功能等级 10_0 起要求 16 个视口与裁剪框，前提是几何模拟
    * 链能搬 SV_ViewportArrayIndex：架构是 v10 且几何模拟开着（gs_enabled）时报 16，
    * 与 PanVK 的 VK_RAST_VPORT 同一条件；几何模拟关闭（RK_GS=0）或其它架构时照
    * gallium 的缺省值 1。多视口那一支代码只在 PAN_ARCH < 12 的分支里。 */
   caps->max_viewports = (dev->arch == 10 && screen->gs_enabled) ? PAN_MAX_VIEWPORTS : 1;

   /* 顶点与域着色器写 SV_RenderTargetArrayIndex / SV_ViewportArrayIndex：层号由编译器
    * 写进扩展位置 FIFO（bifrost_compile.c 的 VARYING_SLOT_LAYER 一支），视口号由
    * pan_shader.c 的 panfrost_nir_lower_vs_viewport_sysvals 按号取值（编译器的
    * pan_nir_lower_viewport_index）。域改写成硬件顶点程序
    * 后走同一条路；带流输出时由 pan_gs.c 的内部直通几何着色器补搬这两个输出。与
    * max_viewports 同一条件：v10 且几何模拟开着（细分链与多视口都在这个条件下）。 */
   caps->vs_layer_viewport = caps->tes_layer_viewport =
      (dev->arch == 10 && screen->gs_enabled);

   /* 细分相关的屏能力，与两个阶段同一开关（v10 且 RK_GS 不为 0）。
    * 三项都照 asahi 的 agx_init_screen_caps（agx_pipe.c）：
    *   - max_shader_patch_varyings = 32（asahi 同值）：补丁常量（外壳输出给域的
    *     o0～o31）的个数，两边都是 D3D11 的补丁常量寄存器数。
    *   - glsl_tess_levels_as_inputs = true（asahi 同值）：细分因子与补丁常量按输入读，
    *     与 poly 的改法一致（外壳写的因子槽、域从 tess 参数缓冲的因子槽读，见
    *     rk3588gpu-win/docs/d3d11/sm5/domain/design.md 的"整链"一节）。
    * asahi 的 tes_layer_viewport（同文件）与同一处的 vs_layer_viewport 是一对（域改写
    * 成顶点程序后走 VS 的那条输出路），本驱动在 v10 且几何模拟开着时两项都报（见上面
    * max_viewports 之后的一段）。 */
   if (tess_enabled) {
      caps->max_shader_patch_varyings = PAN_TESS_MAX_SHADER_PATCH_VARYINGS;
      caps->glsl_tess_levels_as_inputs = true;
   }

   caps->max_texture_array_layers = 2048;

   caps->glsl_feature_level =
   caps->glsl_feature_level_compatibility = is_gl3 ? 330 : 140;
   caps->essl_feature_level = dev->arch >= 6 ? 320 : 310;

   caps->constant_buffer_offset_alignment = 16;

   /* v7 (only) restricts component orders with AFBC. To workaround, we
    * compose format swizzles with texture swizzles. pan_texture.c motsly
    * handles this but we need to fix up the border colour.
    */
   caps->texture_border_color_quirk = dev->arch == 7 || dev->arch >= 10 ?
      PIPE_QUIRK_TEXTURE_BORDER_COLOR_SWIZZLE_FREEDRENO : 0;

   caps->max_texel_buffer_elements =
      pan_get_max_texel_buffer_elements(dev->arch);

   /* Must be at least 64 for correct behaviour */
   caps->texture_buffer_offset_alignment = 64;

   /* 线性图像的两种对齐，rusticl 用非 0 报 cl_khr_image2d_from_buffer（见
    * src/gallium/frontends/rusticl/core/device.rs 的 image2d_from_buffer_supported）。
    *
    * 两项的单位都是像素，不是字节（见 docs/gallium/screen.rst 的
    * linear_image_pitch_alignment 与 linear_image_base_address_alignment）。
    *
    * 行距取 64 像素：rusticl 要求行距（字节）是 64 × 每像素字节数的整数倍，每像素
    * 至少 1 字节，因此行距恒是 64 字节的整数倍，满足 Mali v7 起线性布局 64 字节的
    * 行距对齐（src/panfrost/lib/pan_layout.h 的行距对齐），也满足 Vulkan 驱动按
    * NT 句柄导入线性纹理时只收 64 字节整数倍行距的要求
    * （src/panfrost/vulkan/panvk_ext_mem_win32.h）。每像素多于 1 字节的格式比硬件
    * 要求严（16 字节像素的格式要求行距是 1024 字节的整数倍），结果仍正确；按字节
    * 核对硬件要求的是 pan_tex2d_from_buf_layout_init。
    *
    * 基址取 64 像素：rusticl 只在 CL_MEM_USE_HOST_PTR 时把这个值当字节数核
    * host_ptr 的对齐（src/gallium/frontends/rusticl/api/memory.rs）。64 字节与
    * Vulkan 驱动报的缓冲内存对齐（src/panfrost/vulkan/panvk_buffer.c）及线性图像
    * 切片对齐（src/panfrost/lib/pan_layout.h）同值；驱动自建的缓冲由 WDDM 按页
    * 分配与映射，起点恒满足这个对齐 */
   caps->linear_image_pitch_alignment = 64;
   caps->linear_image_base_address_alignment = 64;

   caps->query_time_elapsed = caps->query_timestamp =
      dev->kmod.dev->props.gpu_can_query_timestamp &&
      dev->kmod.dev->props.timestamp_frequency != 0;

   if (caps->query_timestamp)
      caps->timer_resolution = pan_gpu_time_to_ns(dev, 1);

   /* The hardware requires element alignment for data conversion to work
    * as expected. If data conversion is not required, this restriction is
    * lifted on Midgard at a performance penalty. We conservatively
    * require element alignment for vertex buffers, using u_vbuf to
    * translate to match the hardware requirement.
    *
    * This is less heavy-handed than PIPE_VERTEX_INPUT_ALIGNMENT_4BYTE, which
    * would needlessly require alignment even for 8-bit formats.
    */
   caps->vertex_input_alignment = PIPE_VERTEX_INPUT_ALIGNMENT_ELEMENT;

   caps->max_texture_2d_size = 1 << (PAN_MAX_MIP_LEVELS - 1);

   caps->max_texture_3d_levels =
   caps->max_texture_cube_levels = PAN_MAX_MIP_LEVELS;

   /* pixel coord is in integer sysval on bifrost. */
   caps->fs_coord_pixel_center_integer = dev->arch >= 6;
   caps->fs_coord_pixel_center_half_integer = dev->arch < 6;

   /* Hardware is upper left */
   caps->fs_coord_origin_lower_left = false;

   caps->fs_coord_origin_upper_left = true;
   caps->tgsi_texcoord = true;

   /* We would prefer varyings on Midgard, but proper sysvals on Bifrost */
   caps->fs_face_is_integer_sysval =
   caps->fs_position_is_sysval =
   caps->fs_point_is_sysval = dev->arch >= 6;

   caps->seamless_cube_map = true;
   caps->seamless_cube_map_per_texture = true;

   caps->max_vertex_element_src_offset = 0xffff;

   caps->texture_transfer_modes = 0;

   caps->endianness = PIPE_ENDIAN_NATIVE;

   caps->max_texture_gather_components = 4;

   caps->min_texture_gather_offset = -8;

   caps->max_texture_gather_offset = 7;

   uint64_t system_memory;
   caps->video_memory = os_get_total_physical_memory(&system_memory) ?
      system_memory >> 20 : 0;

   caps->shader_stencil_export = true;
   caps->conditional_render = true;
   caps->conditional_render_inverted = true;

   caps->shader_buffer_offset_alignment = 4;

   caps->max_varyings = 32;

   /* Removed in v6 (Bifrost) */
   caps->gl_clamp =
   caps->texture_mirror_clamp =
   caps->alpha_test = dev->arch <= 5;

   /* Removed in v9 (Valhall). PRIMTIIVE_RESTART_FIXED_INDEX is of course
    * still supported as it is core GLES3.0 functionality
    */
   caps->emulate_nonfixed_primitive_restart = dev->arch >= 9;

   caps->flatshade = false;
   caps->two_sided_color = false;
   caps->clip_planes = 0;

   caps->packed_stream_output = false;

   caps->viewport_transform_lowered = true;
   caps->psiz_clamped = true;

   caps->nir_images_as_deref = false;

   caps->draw_indirect = true;

   caps->multi_draw_indirect = dev->arch >= 10;

   caps->start_instance =
   caps->draw_parameters = pan_is_bifrost(dev);

   /* Mali supports GLES and QUADS. Midgard and v6 Bifrost
    * support more */
   uint32_t modes = BITFIELD_MASK(MESA_PRIM_QUADS + 1);

   if (dev->arch <= 6) {
      modes |= BITFIELD_BIT(MESA_PRIM_QUAD_STRIP);
      modes |= BITFIELD_BIT(MESA_PRIM_POLYGON);
   }

   if (dev->arch >= 9) {
      /* Although Valhall is supposed to support quads, they
       * don't seem to work correctly. Disable to fix
       * arb-provoking-vertex-render.
       */
      modes &= ~BITFIELD_BIT(MESA_PRIM_QUADS);
   }

   /* 补丁拓扑（MESA_PRIM_PATCHES）随两个阶段一起报，对照 asahi 的
    * agx_init_screen_caps（同一段里 supported_prim_modes 与 _with_restart 都带上
    * MESA_PRIM_PATCHES，agx_pipe.c）。with_restart 也带上：图元重启对补丁没有意义
    *（前端在补丁拓扑下按控制点数整除，重启索引由绘制前的检查处理），与 asahi 同值。
    * 开关关时不报，逐位不变 */
   if (tess_enabled)
      modes |= BITFIELD_BIT(MESA_PRIM_PATCHES);

   caps->supported_prim_modes =
   caps->supported_prim_modes_with_restart = modes;

   caps->image_store_formatted = true;

#ifdef _WIN32
   /* Windows 没有 sync_file；fence_get_fd / fence_from_fd 在 Windows 上返回失败 */
   caps->native_fence_fd = false;
   /* GPU 能信号一个栅栏（panfrost_fence_server_signal 装的是
    * signal_from_gpu）。rusticl 的 cl_khr_semaphore 看这一位
    *（src/gallium/frontends/rusticl/core/device.rs 的 are_external_semaphores_supported） */
   caps->fence_signal = true;
#else
   caps->native_fence_fd = true;
#endif

   caps->context_priority_mask = from_kmod_group_allow_priority_flags(
      dev->kmod.dev->props.allowed_group_priorities_mask);

   caps->astc_decode_mode = dev->arch >= 9 && (dev->compressed_formats & (1 << 30));

   caps->min_line_width =
   caps->min_line_width_aa =
   caps->min_point_size =
   caps->min_point_size_aa = 1;

   caps->point_size_granularity =
   caps->line_width_granularity = 0.0625;

   caps->max_line_width =
   caps->max_line_width_aa =
   caps->max_point_size =
   caps->max_point_size_aa = 4095.9375;

   caps->max_texture_anisotropy = 16.0;

   caps->max_texture_lod_bias = 16.0; /* arbitrary */

   caps->shader_atomic_int64 = dev->arch >= 9;

   /* We hard-code this value as it is dictated by driver uAPI */
   caps->max_label_length = 4096;
}

static void
panfrost_destroy_screen(struct pipe_screen *pscreen)
{
   struct panfrost_device *dev = pan_device(pscreen);
   struct panfrost_screen *screen = pan_screen(pscreen);

   /* 只清本屏的运行时着色器缓存钩子（钩子按屏登记，见 pan_disk_cache.c），
    * 同进程别的设备的屏不受影响；登记项在这里释放。 */
   panfrost_screen_set_shader_cache_hooks(pscreen, NULL, NULL, NULL);

   panfrost_resource_screen_destroy(pscreen);
   panfrost_pool_cleanup(&screen->mempools.bin);
   panfrost_pool_cleanup(&screen->mempools.desc);

   if (screen->vtbl.screen_destroy)
      screen->vtbl.screen_destroy(pscreen);

   if (dev->ro)
      dev->ro->destroy(dev->ro);
   panfrost_close_device(dev);

   disk_cache_destroy(screen->disk_cache);
   ralloc_free(pscreen);
#ifdef _WIN32
   /* 与 panfrost_create_screen 中的引用配对（每个屏一份） */
   glsl_type_singleton_decref();
#endif
}

static struct disk_cache *
panfrost_get_disk_shader_cache(struct pipe_screen *pscreen)
{
   return pan_screen(pscreen)->disk_cache;
}

/* OpenCL 的设备标识要与 Vulkan 驱动给的一致，应用靠它们把同一个
 * GPU 上的 OpenCL 设备与 Vulkan、D3D 设备对上。拼法在 pan_device_id.h，那里是
 * 纯函数，主机单测按开发板的真实值逐字节比对。 */

static void
panfrost_get_device_uuid(struct pipe_screen *pscreen, char *uuid)
{
   struct panfrost_device *dev = pan_device(pscreen);

   /* 厂商号与设备号同 PanVK：Arm 厂商号 + props.gpu_id
    *（src/panfrost/vulkan/panvk_vX_physical_device.c 的 get_physical_device_properties）。
    * GPU ID 取 kmod 报的原值，不取 dev->model，PanVK 那一侧用的也是原值 */
   panfrost_device_uuid_fill(PAN_DEVICE_ARM_VENDOR_ID,
                             dev->kmod.dev->props.gpu_id, (uint8_t *)uuid);
}

static void
panfrost_get_driver_uuid(struct pipe_screen *pscreen, char *uuid)
{
   char id[PAN_DRIVER_ID_STRING_SIZE];

   /* OpenCL 与 Vulkan 是两个 DLL，驱动 UUID 必须两边同值：应用靠它把 OpenCL
    * 设备与 Vulkan 设备配成一对。串与取法只有一份实现，在
    * src/panfrost/lib/pan_driver_uuid.h：串是 PACKAGE_VERSION 与 MESA_GIT_SHA1
    * 直接相接（不含编译时刻、构建目录与着色器布局快照），取摘要的前 16 字节。
    * PanVK 一侧（src/panfrost/vulkan/panvk_vX_physical_device.c 填的
    * properties->driverUUID）调同一个函数。文档：
    * rk3588gpu-win/docs/compute/opencl-features/external/design.md 与
    * rk3588gpu-win/docs/vulkan/device-memory/win32-external/README.md */
   (void)pscreen;
   pan_driver_uuid(id, sizeof(id), PACKAGE_VERSION, MESA_GIT_SHA1,
                   (uint8_t *)uuid);
}

#ifdef _WIN32
static void
panfrost_get_device_luid(struct pipe_screen *pscreen, char *luid)
{
   struct panfrost_device *dev = pan_device(pscreen);
   uint64_t luid64 = pan_wddm_kmod_dev_get_luid64(dev->kmod.dev);

   /* 打开适配器用的 LUID 按内存序原样拷，与 PanVK 的 deviceLUID 同一份 8 字节
    *（src/panfrost/vulkan/panvk_physical_device.c 的 panvk_physical_device_init） */
   panfrost_luid_fill(luid64, (uint8_t *)luid);
}

/* rusticl 把这个回调的返回值原样报成 CL_DEVICE_NODE_MASK_KHR，没有回调时报 0。
 * LUID 有效而掩码为 0 不合 cl_khr_device_uuid 的规定，所以掩码与 LUID 是否有效
 * 用同一个判定（pan_device_id.h） */
static uint32_t
panfrost_get_device_node_mask(struct pipe_screen *pscreen)
{
   struct panfrost_device *dev = pan_device(pscreen);

   return panfrost_device_node_mask(
      pan_wddm_kmod_dev_get_luid64(dev->kmod.dev));
}
#endif

static int
panfrost_get_screen_fd(struct pipe_screen *pscreen)
{
   return panfrost_device_fd(pan_device(pscreen));
}

int
panfrost_get_driver_query_info(struct pipe_screen *pscreen, unsigned index,
                               struct pipe_driver_query_info *info)
{
   int num_queries = ARRAY_SIZE(panfrost_driver_query_list);

   if (!info)
      return num_queries;

   if (index >= num_queries)
      return 0;

   *info = panfrost_driver_query_list[index];

   return 1;
}

static uint64_t
panfrost_get_timestamp(struct pipe_screen *pscreen)
{
   struct panfrost_device *dev = pan_device(pscreen);

   return pan_gpu_time_to_ns(dev, pan_kmod_query_timestamp(dev->kmod.dev));
}

static int
get_core_mask(const struct panfrost_device *dev,
              const struct pipe_screen_config *config,
              const char *option_name, uint64_t *mask)
{
   uint64_t present = dev->kmod.dev->props.shader_present;
   *mask = driQueryOptionu64(config->options, option_name) & present;

   if (!*mask) {
      debug_printf("panfrost: None of the cores specified in %s are present. "
                   "Available shader cores are 0x%" PRIx64 ".\n",
                   option_name, present);
      return -1;
   }

   return 0;
}

struct pipe_screen *
#ifdef _WIN32
panfrost_create_screen(struct pan_kmod_dev *kmod_dev,
                       const struct pipe_screen_config *config,
                       struct renderonly *ro)
#else
panfrost_create_screen(int fd, const struct pipe_screen_config *config,
                       struct renderonly *ro)
#endif
{
   /* Create the screen */
   struct panfrost_screen *screen = rzalloc(NULL, struct panfrost_screen);

#ifdef _WIN32
   /* kmod dev 已交进来，OOM 时也由这里毁掉（同 panfrost_open_device 的所有权规则） */
   if (!screen && kmod_dev)
      pan_kmod_dev_destroy(kmod_dev);
#endif
   if (!screen)
      return NULL;

#ifdef _WIN32
   /* Linux 上由 GL 前端持有 GLSL 类型缓存；Windows 上（d3d10umd / galsmoke）没有
    * 组件持有它，tgsi_to_nir 与 blitter 的着色器会在 glsl_array_type 中断言失败。
    * 因此与 iris / zink / d3d12 一样每个屏取一次引用。此后的失败路径都经过
    * panfrost_destroy_screen 释放引用；下面 open_device 失败的那一支自己释放。
    */
   glsl_type_singleton_init_or_ref();
#endif
   struct panfrost_device *dev = pan_device(&screen->base);

   driParseConfigFiles(config->options, config->options_info, 0,
                       "panfrost", NULL, NULL, NULL, 0, NULL, 0);

   /* Debug must be set first for pandecode to work correctly */
   dev->debug =
      debug_get_flags_option("PAN_MESA_DEBUG", panfrost_debug_options, 0);
   dev->fault_injection_rate =
      debug_get_num_option("PAN_FAULT_INJECTION_RATE", 0);
   screen->max_afbc_packing_ratio = debug_get_num_option(
      "PAN_MAX_AFBC_PACKING_RATIO", DEFAULT_MAX_AFBC_PACKING_RATIO);

#ifdef _WIN32
   if (panfrost_open_device(screen, kmod_dev, dev)) {
#else
   if (panfrost_open_device(screen, fd, dev)) {
#endif
#ifdef _WIN32
      glsl_type_singleton_decref();
#endif
      ralloc_free(screen);
      return NULL;
   }

   if (dev->debug & PAN_DBG_NO_AFBC)
      dev->has_afbc = false;

   dev->relaxed_afbc_yuv_imports =
      driQueryOptionb(config->options, "pan_relax_afbc_yuv_imports");

   /* Bail early on unsupported hardware */
   if (dev->model == NULL) {
      debug_printf("panfrost: Unsupported model %X",
                   panfrost_device_gpu_prod_id(dev));
      panfrost_destroy_screen(&(screen->base));
      return NULL;
   }

   unsigned core_id_range;
   unsigned core_count =
      pan_query_core_count(&dev->kmod.dev->props, &core_id_range);

   snprintf(screen->renderer_string, sizeof(screen->renderer_string),
            "%s MC%u (Panfrost)", dev->model->name, core_count);

   screen->afbc_tiled = driQueryOptionb(config->options, "pan_afbc_tiled");

   screen->force_afbc_packing = dev->debug & PAN_DBG_FORCE_PACK;
   if (!screen->force_afbc_packing)
      screen->force_afbc_packing = driQueryOptionb(config->options,
                                                   "pan_force_afbc_packing");
   screen->afbcp_reads_threshold = driQueryOptioni(config->options,
                                                   "pan_afbcp_reads_threshold");
   screen->afbcp_gpu_payload_sizes = driQueryOptionb(config->options,
                                                     "pan_afbcp_gpu_payload_sizes");

   const char *option = debug_get_option("PAN_AFRC_RATE", NULL);
   if (!option) {
      screen->force_afrc_rate = -1;
   } else if (strcmp(option, "default") == 0) {
      screen->force_afrc_rate = PIPE_COMPRESSION_FIXED_RATE_DEFAULT;
   } else {
      int64_t rate =
         debug_parse_num_option(option, PIPE_COMPRESSION_FIXED_RATE_NONE);
      screen->force_afrc_rate = rate;
   }

   int result = get_core_mask(dev, config, "pan_compute_core_mask",
                              &screen->compute_core_mask);
   if (result) {
      panfrost_destroy_screen(&(screen->base));
      return NULL;
   }
   result = get_core_mask(dev, config, "pan_fragment_core_mask",
                          &screen->fragment_core_mask);
   if (result) {
      panfrost_destroy_screen(&(screen->base));
      return NULL;
   }

   screen->csf_tiler_heap.chunk_size = driQueryOptioni(config->options,
                                                       "pan_csf_chunk_size");
   screen->csf_tiler_heap.initial_chunks = driQueryOptioni(config->options,
                                                           "pan_csf_initial_chunks");
   screen->csf_tiler_heap.max_chunks = driQueryOptioni(config->options,
                                                       "pan_csf_max_chunks");

   dev->ro = ro;

   screen->base.destroy = panfrost_destroy_screen;

   screen->base.get_screen_fd = panfrost_get_screen_fd;
   screen->base.get_name = panfrost_get_name;
   screen->base.get_vendor = panfrost_get_vendor;
   screen->base.get_device_vendor = panfrost_get_device_vendor;
   /* CL_DEVICE_UUID_KHR、CL_DEVICE_DRIVER_UUID_KHR 与 CL_DEVICE_LUID_KHR。
    * LUID 只在 Windows 上有：Linux 上没有适配器 LUID 可报 */
   screen->base.get_device_uuid = panfrost_get_device_uuid;
   screen->base.get_driver_uuid = panfrost_get_driver_uuid;
#ifdef _WIN32
   /* rusticl 把"有没有这个回调"当成 CL_DEVICE_LUID_VALID_KHR
    *（src/gallium/frontends/rusticl/api/device.rs 的 CL_DEVICE_LUID_VALID_KHR 一支），
    * 所以 LUID 为 0
    * （这个 kmod dev 不走 WDDM 后端）时不装回调，报"LUID 无效"而不是报全 0 的
    * 有效 LUID。真正的适配器 LUID 不会是全零
    *（src/panfrost/lib/kmod/pan_wddm_kmod.h 的 pan_wddm_kmod_dev_create） */
   if (panfrost_luid_valid(pan_wddm_kmod_dev_get_luid64(dev->kmod.dev)))
      screen->base.get_device_luid = panfrost_get_device_luid;
   /* 节点掩码的回调总是装：LUID 有效时报 1，无效时报 0，取值跟着 LUID 走 */
   screen->base.get_device_node_mask = panfrost_get_device_node_mask;
#endif
   screen->base.get_driver_query_info = panfrost_get_driver_query_info;
   screen->base.get_timestamp = panfrost_get_timestamp;
   screen->base.is_format_supported = panfrost_is_format_supported;
   screen->base.query_dmabuf_modifiers = panfrost_query_dmabuf_modifiers;
   screen->base.is_dmabuf_modifier_supported =
      panfrost_is_dmabuf_modifier_supported;
   screen->base.context_create = panfrost_create_context;
   screen->base.get_disk_shader_cache = panfrost_get_disk_shader_cache;
   screen->base.fence_reference = panfrost_fence_reference;
   screen->base.fence_finish = panfrost_fence_finish;
   screen->base.fence_get_fd = panfrost_fence_get_fd;
#ifdef _WIN32
   /* 信号量与共享栅栏（NT 句柄导入导出）。只在 Windows 上有：
    * Linux 的这条路是 syncobj + sync_file（上面两个回调） */
   screen->base.semaphore_create = panfrost_semaphore_create;
   screen->base.create_fence_win32 = panfrost_create_fence_win32;
   screen->base.fence_get_win32_handle = panfrost_fence_get_win32_handle;
#endif
   screen->base.set_damage_region = panfrost_resource_set_damage_region;
   screen->base.query_compression_rates = panfrost_query_compression_rates;
   screen->base.query_compression_modifiers =
      panfrost_query_compression_modifiers;
   screen->base.get_dmabuf_modifier_planes =
      panfrost_get_dmabuf_modifier_planes;
   panfrost_resource_screen_init(&screen->base);

   /* 几何着色器开关，缺省打开（v10+）；只有 RK_GS=0 关闭，
    * 供出问题时回退。os_get_option 在 Windows 上走 GetEnvironmentVariableA。
    * 要在填能力位之前定 */
   const char *rk_gs = os_get_option("RK_GS");
   /* 判定放在 pan_tess_caps.h 的纯函数里（单测逐值核）：几何着色器与细分共用
    * 同一条关闭口径 */
   bool gs_off = pan_rk_gs_off(rk_gs);
   screen->gs_enabled = dev->arch >= 10 && !gs_off;
   /* 几何着色器绘制的排障开关，只在打开 GS 时读 */
   if (screen->gs_enabled) {
      const char *rk_gs_debug = os_get_option("RK_GS_DEBUG");
      screen->gs_debug = rk_gs_debug ? (unsigned)strtoul(rk_gs_debug, NULL, 0) : 0;
   }

   panfrost_init_shader_caps(screen);
   panfrost_init_compute_caps(screen);
   panfrost_init_screen_caps(screen);

#ifdef _WIN32
   /* Windows 上建屏时不打开盘上缓存，由前端在需要时打开：D3D9 的建屏
    *（d3d10umd target 的 d3d10_panfrost.c）与 OpenCL 的建屏（pipe-loader 的
    * WDDM 后端）在屏建好之后、调试包装之前调 panfrost_screen_open_disk_cache；D3D10/11 的建设备走运行时会话的钩子，不打开
    * 盘上缓存。 */
#else
   panfrost_disk_cache_init(screen);
#endif

   if (panfrost_pool_init(&screen->mempools.bin, NULL, dev, PAN_BO_EXECUTE,
                          4096, "Preload shaders", false, true) ||
       panfrost_pool_init(&screen->mempools.desc, NULL, dev, 0, 65536,
                          "Preload RSDs", false, true)) {
      panfrost_destroy_screen(&(screen->base));
      return NULL;
   }

   for (unsigned i = 0; i <= MESA_SHADER_COMPUTE; i++)
      screen->base.nir_options[i] =
         pan_get_nir_shader_compiler_options(dev->arch);

   switch (dev->arch) {
#if !defined(_WIN32) && !defined(PAN_V10_ONLY)
   /* Windows 只构建 v10/12/13（meson.build 的 panfrost_versions），v4~9 的入口
    * 在那里不存在，这些 GPU 落到 default 分支。
    */
   case 4:
      panfrost_cmdstream_screen_init_v4(screen);
      break;
   case 5:
      panfrost_cmdstream_screen_init_v5(screen);
      break;
   case 6:
      panfrost_cmdstream_screen_init_v6(screen);
      break;
   case 7:
      panfrost_cmdstream_screen_init_v7(screen);
      break;
   case 9:
      panfrost_cmdstream_screen_init_v9(screen);
      break;
#endif
   case 10:
      panfrost_cmdstream_screen_init_v10(screen);
      break;
#ifndef PAN_V10_ONLY
   case 12:
      panfrost_cmdstream_screen_init_v12(screen);
      break;
   case 13:
      panfrost_cmdstream_screen_init_v13(screen);
      break;
#endif
   default:
      debug_printf("panfrost: Unhandled architecture major %d", dev->arch);
      panfrost_destroy_screen(&(screen->base));
      return NULL;
   }

   return &screen->base;
}
