/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Mpo_test.cpp --
 *    D3D9Mpo.h 纯逻辑的 PC 单测——平面属性的换算、核对与呈现之前的资源检查、
 *    呈现清单、能力类型 47 与 49 的答案、直接翻转快照。六组输入：
 *      1. 平面属性：标志 0x0～0x7 与全 1（只有两位翻转留下）；旋转 0～5 与全 1
 *         （0 是头里没有的"未定"，落成恒等；5 起落成恒等并置越界标记）；混合
 *         0～2 与全 1；拉伸质量 0～3 与全 1（0 是"未定"，与其余越界值一样落成
 *         双线性）；RGB 与 NV12、YUY2 平面的 YCbCrFlags 逐值（0、1、2、3、4、7、
 *         8 与全 1）；视频帧格式 0、1、2 与全 1 逐值核对"这个字段不影响换算"。
 *         同一输入的合法取值与 MpoPresent.h 的同名换算逐项相同。
 *      2. 能力类型 47：内核 MaxPlanes/MaxRGBPlanes 3/3、1/1、0/0、5/3、9/9
 *         （MaxYUVPlanes 0 与 2），调用失败（NTSTATUS 0xC0000001，调用点记这个
 *         码，纯函数只收"没答成"）、开关关；DataSize 8、4、16。答案与
 *         MpoPresent.h 的 CapsFor 对同一输入逐项相同。
 *      3. 能力类型 49：组号 0、1、2（2 越界）、开关关、调用失败、DataSize 17；
 *         内核能力位 0x54（D3D11 一侧单测里换成 0xA2 的那一例）。三个数值字段与
 *         pan_wddm_mpo_group_caps_for_yuv 相同，能力位换成 D3DDDI 的位后按项与它
 *         相同（D3DDDI 的 RGB、双线性、旋转取值与 DXGI 不同）。
 *      4. 核对平面表：一个平面子资源 0 有分配（合格）；子资源号 2、子资源数 2
 *         （越界）；资源在但该资源没有分配；资源句柄为空；平面数 0 与 9；平面表
 *         为空；第二个平面不合格（第一个平面的结论仍为合格）；YUV 平面的
 *         YCbCrFlags 带 xvYCC。
 *      5. 呈现清单：dwm 只换叠加层的形态（一项、层号 1，开发板上 dwm 的平面表
 *         形态）→ 合格且 layer_order_differs 为真；两项层号 0、1；一项关着；
 *         一项开着而分配为 0（整次拒绝）；开关关；平面数 0 与 9；平面表为空；
 *         子资源号 1（检查已核过，清单照原值带出）；YUV 平面的 YCbCrFlags 带
 *         xvYCC。同一输入的合格项与 MpoPresent.h 的 BuildPresentList 逐项相同。
 *      6. 直接翻转：D3D9 格式 21、22、32、113、0、118（113 换成 DXGI 10，
 *         后两个换不出 DXGI 值），配 1920x1080、行距 7680、单级单层单采样、线性
 *         布局的二维快照；答案与 pan_wddm_dflip_check 对换出的 DXGI 格式逐项相同
 *         （21、22、32 合格，113 与换不出值的那两个按格式不能扫描拒绝）。另核对
 *         两份不同格式按格式不同拒绝、句柄为空按没有资源拒绝、多采样与多级多层的
 *         拒绝。
 *
 *    D3D9 一侧的叠加入口尚未上板，取值按 SDK 头与 WDK 头逐个输入；上板后再把
 *    实收值补进本文件。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 D3D9Present_test.cpp）。
 * 文档：D9-PRES-MPO
 */

#include "D3D9Mpo.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_d9mpo;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* DXGI 格式值 [SDK: shared/dxgiformat.h]，与 D3D9Alloc.h 的映射对照用 */
static const unsigned DXGI_B8G8R8A8_UNORM = 87u;
static const unsigned DXGI_B8G8R8X8_UNORM = 88u;
static const unsigned DXGI_R8G8B8A8_UNORM = 28u;
static const unsigned DXGI_R16G16B16A16_FLOAT = 10u;

/* D3DDDIFORMAT 值 [SDK: shared/d3dukmdt.h] */
static const unsigned D3D9_FMT_A8R8G8B8 = 21u;
static const unsigned D3D9_FMT_X8R8G8B8 = 22u;
static const unsigned D3D9_FMT_A8B8G8R8 = 32u;
static const unsigned D3D9_FMT_A16B16G16R16F = 113u;
static const unsigned D3D9_FMT_UNKNOWN = 0u;
static const unsigned D3D9_FMT_A1 = 118u;

/* 视频格式的 DXGI 值 [SDK: shared/dxgiformat.h] */
static const unsigned DXGI_FMT_NV12 = 103u;
static const unsigned DXGI_FMT_YUY2 = 107u;

/* 平面属性的底稿：一个 1920x1080 的 B8G8R8A8 不透明平面，单级单层单采样。 */
static D3D9MpoAttrIn
BaseAttr(void)
{
   D3D9MpoAttrIn in = {};

   in.dxgi_format = DXGI_B8G8R8A8_UNORM;
   in.flags = 0;
   in.rotation = 1;
   in.blend = 0;
   in.stretch_quality = 1;
   in.ycbcr_flags = 0;
   in.video_frame_format = 0;
   return in;
}

/* ------------------------------------------------------------------ */
/* 1. 平面属性 */
/* ------------------------------------------------------------------ */

static void
test_attr_flags(void)
{
   /* D3DDDI_MULTIPLANE_OVERLAY_FLAGS 的两个位（1、2）[SDK: um/d3dumddi.h]；
    * 0x4 起未定义，DXGI 的"合成后"一类三位本驱动没有对应写法，丢掉。 */
   for (unsigned flags = 0; flags <= 7u; ++flags) {
      D3D9MpoAttrIn in = BaseAttr();
      in.flags = flags;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.flags == (flags & 0x3u));
      CHECK(out.flags == d3d10umd_mpo::CheckFlagsFor(flags));
   }
   {
      D3D9MpoAttrIn in = BaseAttr();
      in.flags = 0xffffffffu;
      CHECK(D3D9MpoAttrToShared(in).flags == 0x3u);
   }
}

static void
test_attr_rotation(void)
{
   /* D3DDDI_ROTATION 1～4 [SDK: shared/d3dukmdt.h]；0 是头里没有的"未定"，
    * 5 起越界。D3D11 一侧把 0 落成恒等，本文件同一口径。 */
   for (unsigned rotation = 0; rotation <= 4u; ++rotation) {
      D3D9MpoAttrIn in = BaseAttr();
      in.rotation = rotation;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.rotation == (rotation == 0 ? 1u : rotation));
      CHECK(out.rotation == d3d10umd_mpo::KernelRotation(rotation));
      CHECK(!out.rotation_clamped);
   }
   for (unsigned rotation = 5u; rotation <= 8u; ++rotation) {
      D3D9MpoAttrIn in = BaseAttr();
      in.rotation = rotation;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.rotation == 1u);
      CHECK(out.rotation_clamped);
   }
   {
      D3D9MpoAttrIn in = BaseAttr();
      in.rotation = 0xffffffffu;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.rotation == 1u);
      CHECK(out.rotation_clamped);
   }
}

static void
test_attr_blend(void)
{
   /* D3DDDI_MULTIPLANE_OVERLAY_BLEND_OPAQUE 0、ALPHABLEND 1
    * [SDK: um/d3dumddi.h]；其余落成不透明。 */
   {
      D3D9MpoAttrIn in = BaseAttr();
      in.blend = 0;
      D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.blend == 0u);
      CHECK(!out.blend_clamped);
      in.blend = 1;
      out = D3D9MpoAttrToShared(in);
      CHECK(out.blend == 1u);
      CHECK(!out.blend_clamped);
   }
   for (unsigned blend = 2u; blend <= 3u; ++blend) {
      D3D9MpoAttrIn in = BaseAttr();
      in.blend = blend;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.blend == d3d10umd_mpo::KernelBlend(blend));
      CHECK(out.blend == 0u);
      CHECK(out.blend_clamped);
   }
   {
      D3D9MpoAttrIn in = BaseAttr();
      in.blend = 0xffffffffu;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.blend == 0u);
      CHECK(out.blend_clamped);
   }
}

static void
test_attr_stretch(void)
{
   /* D3DDDI_MULTIPLANE_OVERLAY_STRETCH_QUALITY_BILINEAR 1、HIGH 2
    * [SDK: um/d3dumddi.h]；0 是"未定"，头里没有这个取值。 */
   for (unsigned quality = 1u; quality <= 2u; ++quality) {
      D3D9MpoAttrIn in = BaseAttr();
      in.stretch_quality = quality;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.stretch_quality == quality);
      CHECK(out.stretch_quality == d3d10umd_mpo::KernelStretchQuality(quality));
      CHECK(!out.stretch_clamped);
   }
   for (unsigned quality = 0u; quality <= 3u; quality += 3u) {
      D3D9MpoAttrIn in = BaseAttr();
      in.stretch_quality = quality;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.stretch_quality == 1u);
      CHECK(out.stretch_clamped);
   }
   {
      D3D9MpoAttrIn in = BaseAttr();
      in.stretch_quality = 0xffffffffu;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.stretch_quality == 1u);
      CHECK(out.stretch_clamped);
   }
}

static void
test_attr_color_space(void)
{
   /* RGB 平面的颜色空间恒为全范围 G22 P709（0）[SDK: shared/d3dukmdt.h 的
    * D3DDDI_COLOR_SPACE_TYPE]，YCbCrFlags 不参与。 */
   for (unsigned flags = 0; flags <= 8u; ++flags) {
      D3D9MpoAttrIn in = BaseAttr();
      in.ycbcr_flags = flags;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.color_space_ok);
      CHECK(out.color_space == 0u);
   }
   {
      D3D9MpoAttrIn in = BaseAttr();
      in.ycbcr_flags = 0xffffffffu;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.color_space_ok);
      CHECK(out.color_space == 0u);
   }

   /* YUV 平面按 YCbCrFlags 换算（MpoPresent.h 文件头第七节）：两位都不带 7、
    * 只带 BT.709 9、只带限幅 6、两位都带 8；xvYCC（0x4）与未定义的位换不出。 */
   for (unsigned flags = 0; flags <= 8u; ++flags) {
      D3D9MpoAttrIn in = BaseAttr();
      in.dxgi_format = DXGI_FMT_NV12;
      in.ycbcr_flags = flags;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      unsigned expected = 0;

      const bool shared_ok =
         d3d10umd_mpo::ColorSpaceFromYcbcrFlags(flags, &expected);
      CHECK(out.color_space_ok == shared_ok);
      if (shared_ok) {
         CHECK(out.color_space == expected);
      }
   }
   {
      D3D9MpoAttrIn in = BaseAttr();
      in.dxgi_format = DXGI_FMT_NV12;
      in.ycbcr_flags = 0;
      CHECK(D3D9MpoAttrToShared(in).color_space == 7u);
      in.ycbcr_flags = 1;
      CHECK(D3D9MpoAttrToShared(in).color_space == 6u);
      in.ycbcr_flags = 2;
      CHECK(D3D9MpoAttrToShared(in).color_space == 9u);
      in.ycbcr_flags = 3;
      CHECK(D3D9MpoAttrToShared(in).color_space == 8u);
      in.ycbcr_flags = 4;
      CHECK(!D3D9MpoAttrToShared(in).color_space_ok);
      in.ycbcr_flags = 7;
      CHECK(!D3D9MpoAttrToShared(in).color_space_ok);
      in.ycbcr_flags = 8;
      CHECK(!D3D9MpoAttrToShared(in).color_space_ok);
   }
   {
      /* YUY2 与 NV12 同一张收下集合 */
      D3D9MpoAttrIn in = BaseAttr();
      in.dxgi_format = DXGI_FMT_YUY2;
      in.ycbcr_flags = 3;
      CHECK(D3D9MpoAttrToShared(in).color_space == 8u);
      in.ycbcr_flags = 4;
      CHECK(!D3D9MpoAttrToShared(in).color_space_ok);
   }

   /* 格式换不出（0）时按 RGB 平面处理，与 D3D11 一侧同一口径 */
   {
      D3D9MpoAttrIn in = BaseAttr();
      in.dxgi_format = 0;
      const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(in);
      CHECK(out.color_space_ok);
      CHECK(out.color_space == 0u);
   }

   /* 视频帧格式不进第 3 版属性：0（逐行）、1、2 与全 1 逐值换算结果相同 */
   {
      D3D9MpoAttrIn in = BaseAttr();
      in.dxgi_format = DXGI_FMT_NV12;
      in.ycbcr_flags = 1;
      const D3D9MpoKernelAttr zero = D3D9MpoAttrToShared(in);

      for (unsigned format = 0; format <= 3u; ++format) {
         D3D9MpoAttrIn other = in;
         other.video_frame_format = format;
         const D3D9MpoKernelAttr out = D3D9MpoAttrToShared(other);
         CHECK(memcmp(&out, &zero, sizeof out) == 0);
      }
      in.video_frame_format = 0xffffffffu;
      const D3D9MpoKernelAttr all = D3D9MpoAttrToShared(in);
      CHECK(memcmp(&all, &zero, sizeof all) == 0);
   }
}

/* ------------------------------------------------------------------ */
/* 2. 能力类型 47                                                       */
/* ------------------------------------------------------------------ */

static D3D9MpoKernel
KernelCaps(unsigned max_planes, unsigned max_rgb, unsigned max_yuv,
           unsigned overlay_caps, float stretch, float shrink)
{
   D3D9MpoKernel kernel = {};

   kernel.call_ok = true;
   kernel.max_planes = max_planes;
   kernel.max_rgb_planes = max_rgb;
   kernel.max_yuv_planes = max_yuv;
   kernel.overlay_caps = overlay_caps;
   kernel.max_stretch_factor = stretch;
   kernel.max_shrink_factor = shrink;
   return kernel;
}

static void
test_caps_answer(void)
{
   struct Case {
      unsigned max_planes;
      unsigned max_rgb;
      unsigned max_yuv;
      unsigned overlay_caps;
      D3D9MpoAnswer expect;
   };
   static const Case cases[] = {
      { 3, 3, 0, 0x54, D3D9_MPO_ANSWER_OK },
      { 1, 1, 0, 0x54, D3D9_MPO_ANSWER_OK },
      { 0, 0, 0, 0x54, D3D9_MPO_ANSWER_NOTIMPL },
      { 5, 3, 0, 0x54, D3D9_MPO_ANSWER_OK },
      { 5, 3, 2, 0x54, D3D9_MPO_ANSWER_OK },
      { 9, 9, 2, 0x54, D3D9_MPO_ANSWER_OK },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
      const Case &c = cases[i];
      const D3D9MpoKernel kernel =
         KernelCaps(c.max_planes, c.max_rgb, c.max_yuv, c.overlay_caps, 2.0f, 0.5f);
      const D3D9MpoCapsResult r = D3D9MpoCapsAnswer(true, kernel, CAPS_SIZE);

      CHECK(r.answer == c.expect);
      CHECK(r.why != nullptr);
      if (r.answer == D3D9_MPO_ANSWER_OK) {
         CHECK(r.why[0] == '\0');
         const d3d10umd_mpo::Caps shared = d3d10umd_mpo::CapsFor(
            true, D3D9MpoSharedKernel(kernel), kernel.max_yuv_planes);
         CHECK(r.max_planes == shared.max_planes);
         CHECK(r.num_capability_groups == shared.num_capability_groups);
      } else {
         CHECK(r.why[0] != '\0');
         CHECK(r.max_planes == 0u);
         CHECK(r.num_capability_groups == 0u);
      }
   }

   /* 逐项核对几个边界答案：平面数取 MaxPlanes，上限 8；MaxYUVPlanes 大于 0 时
    * 两个能力组。 */
   {
      const D3D9MpoCapsResult r =
         D3D9MpoCapsAnswer(true, KernelCaps(5, 3, 0, 0x54, 2.0f, 0.5f), CAPS_SIZE);
      CHECK(r.answer == D3D9_MPO_ANSWER_OK);
      CHECK(r.max_planes == 5u);
      CHECK(r.num_capability_groups == 1u);
   }
   {
      const D3D9MpoCapsResult r =
         D3D9MpoCapsAnswer(true, KernelCaps(5, 3, 2, 0x54, 2.0f, 0.5f), CAPS_SIZE);
      CHECK(r.answer == D3D9_MPO_ANSWER_OK);
      CHECK(r.max_planes == 5u);
      CHECK(r.num_capability_groups == 2u);
   }
   {
      const D3D9MpoCapsResult r =
         D3D9MpoCapsAnswer(true, KernelCaps(9, 9, 2, 0x54, 2.0f, 0.5f), CAPS_SIZE);
      CHECK(r.answer == D3D9_MPO_ANSWER_OK);
      CHECK(r.max_planes == 8u);
      CHECK(r.num_capability_groups == 2u);
   }

   /* 调用失败（开发板上可能见到的 NTSTATUS 0xC0000001，调用点记这个码）；
    * 内核回 0 个平面；开关关。三种都不支持。 */
   {
      D3D9MpoKernel kernel = KernelCaps(3, 3, 0, 0x54, 2.0f, 0.5f);
      kernel.call_ok = false;
      const D3D9MpoCapsResult failed = D3D9MpoCapsAnswer(true, kernel, CAPS_SIZE);
      CHECK(failed.answer == D3D9_MPO_ANSWER_NOTIMPL);
      CHECK(strstr(failed.why, "query failed") != nullptr);

      const D3D9MpoCapsResult zeros =
         D3D9MpoCapsAnswer(true, KernelCaps(0, 0, 0, 0x54, 2.0f, 0.5f), CAPS_SIZE);
      CHECK(zeros.answer == D3D9_MPO_ANSWER_NOTIMPL);
      CHECK(strstr(zeros.why, "no overlay plane") != nullptr);

      const D3D9MpoCapsResult off = D3D9MpoCapsAnswer(
         false, KernelCaps(3, 3, 0, 0x54, 2.0f, 0.5f), CAPS_SIZE);
      CHECK(off.answer == D3D9_MPO_ANSWER_NOTIMPL);
      CHECK(strstr(off.why, "switch") != nullptr);
   }

   /* DataSize 与出参结构大小不符：8 正确，4 与 16 都回参数无效 */
   {
      const D3D9MpoKernel kernel = KernelCaps(3, 3, 0, 0x54, 2.0f, 0.5f);

      CHECK(D3D9MpoCapsAnswer(true, kernel, 8).answer == D3D9_MPO_ANSWER_OK);
      for (unsigned size = 0; size <= 32u; size += 4u) {
         const D3D9MpoCapsResult r = D3D9MpoCapsAnswer(true, kernel, size);
         if (size == 8) {
            CHECK(r.answer == D3D9_MPO_ANSWER_OK);
         } else {
            CHECK(r.answer == D3D9_MPO_ANSWER_INVALIDARG);
            CHECK(strstr(r.why, "DataSize") != nullptr);
         }
      }
   }
}

/* ------------------------------------------------------------------ */
/* 3. 能力类型 49                                                       */
/* ------------------------------------------------------------------ */

/* 能力位按项摊平：D3DDDI 与 DXGI 的位取值不同，逐项比较用表。 */
enum Item {
   ITEM_ROTATION = 1u << 0,
   ITEM_ROTATION_WITHOUT_INDEPENDENT_FLIP = 1u << 1,
   ITEM_VERTICAL_FLIP = 1u << 2,
   ITEM_HORIZONTAL_FLIP = 1u << 3,
   ITEM_RGB = 1u << 4,
   ITEM_YUV = 1u << 5,
   ITEM_BILINEAR_FILTER = 1u << 6,
   ITEM_HIGH_FILTER = 1u << 7,
   ITEM_DEINTERLACE = 1u << 8,
};

static unsigned
DxgiItems(unsigned caps)
{
   unsigned items = 0;

   if (caps & PAN_WDDM_DXGI_MPO_ROTATION)
      items |= ITEM_ROTATION;
   if (caps & PAN_WDDM_DXGI_MPO_ROTATION_WITHOUT_INDEPENDENT_FLIP)
      items |= ITEM_ROTATION_WITHOUT_INDEPENDENT_FLIP;
   if (caps & PAN_WDDM_DXGI_MPO_VERTICAL_FLIP)
      items |= ITEM_VERTICAL_FLIP;
   if (caps & PAN_WDDM_DXGI_MPO_HORIZONTAL_FLIP)
      items |= ITEM_HORIZONTAL_FLIP;
   if (caps & PAN_WDDM_DXGI_MPO_RGB)
      items |= ITEM_RGB;
   if (caps & PAN_WDDM_DXGI_MPO_YUV)
      items |= ITEM_YUV;
   if (caps & PAN_WDDM_DXGI_MPO_BILINEAR_FILTER)
      items |= ITEM_BILINEAR_FILTER;
   if (caps & PAN_WDDM_DXGI_MPO_HIGH_FILTER)
      items |= ITEM_HIGH_FILTER;
   return items;
}

static unsigned
D3D9Items(unsigned caps)
{
   unsigned items = 0;

   if (caps & CAPS_ROTATION)
      items |= ITEM_ROTATION;
   if (caps & CAPS_VERTICAL_FLIP)
      items |= ITEM_VERTICAL_FLIP;
   if (caps & CAPS_HORIZONTAL_FLIP)
      items |= ITEM_HORIZONTAL_FLIP;
   if (caps & CAPS_RGB)
      items |= ITEM_RGB;
   if (caps & CAPS_YUV)
      items |= ITEM_YUV;
   if (caps & CAPS_BILINEAR_FILTER)
      items |= ITEM_BILINEAR_FILTER;
   if (caps & CAPS_HIGH_FILTER)
      items |= ITEM_HIGH_FILTER;
   if (caps & CAPS_DEINTERLACE)
      items |= ITEM_DEINTERLACE;
   return items;
}

static void
test_group_caps_answer(void)
{
   /* 内核能力位 0x54：垂直翻转、拉伸 RGB、双线性滤波。D3D11 一侧对组 0
    * 换成 0xA2（垂直翻转、双线性、RGB）、组 1 换成 0xE2；D3DDI 的位取值不同，
    * 组 0 是 0x52、组 1 是 0x72，按项相同。 */
   static const unsigned KMT_CAPS = 0x54u;
   const D3D9MpoKernel kernel = KernelCaps(3, 3, 2, KMT_CAPS, 2.0f, 0.5f);

   for (unsigned group = 0; group < 2u; ++group) {
      const D3D9MpoGroupCapsResult r =
         D3D9MpoGroupCapsAnswer(true, kernel, GROUP_CAPS_SIZE, group);

      CHECK(r.answer == D3D9_MPO_ANSWER_OK);
      CHECK(r.why != nullptr);
      CHECK(r.why[0] == '\0');

      const d3d10umd_mpo::KernelCaps shared_kernel = D3D9MpoSharedKernel(kernel);
      d3d10umd_mpo::GroupCaps shared = d3d10umd_mpo::GroupCaps();
      CHECK(pan_wddm_mpo_group_caps_for_yuv(
               &shared_kernel, kernel.max_yuv_planes, group,
               &shared) == PAN_WDDM_MPO_GROUP_OK);
      CHECK(r.num_planes == shared.num_planes);
      CHECK(r.max_stretch_factor == shared.max_stretch_factor);
      CHECK(r.max_shrink_factor == shared.max_shrink_factor);
      CHECK(D3D9Items(r.overlay_caps) == DxgiItems(shared.overlay_caps));
   }
   {
      const D3D9MpoGroupCapsResult group0 =
         D3D9MpoGroupCapsAnswer(true, kernel, GROUP_CAPS_SIZE, 0);
      CHECK(group0.num_planes == 3u);
      CHECK(group0.overlay_caps == 0x52u);
      CHECK(group0.max_stretch_factor == 2.0f);

      const D3D9MpoGroupCapsResult group1 =
         D3D9MpoGroupCapsAnswer(true, kernel, GROUP_CAPS_SIZE, 1);
      CHECK(group1.num_planes == 2u);
      CHECK(group1.overlay_caps == 0x72u);
      /* 内核没有报 StretchYUV：YUV 组的放大倍率写 1.0 */
      CHECK(group1.max_stretch_factor == 1.0f);
      CHECK(group1.max_shrink_factor == 0.5f);
   }

   /* 组号不小于能力组数（两组时是 2 起） */
   {
      const D3D9MpoGroupCapsResult r =
         D3D9MpoGroupCapsAnswer(true, kernel, GROUP_CAPS_SIZE, 2);
      CHECK(r.answer == D3D9_MPO_ANSWER_INVALIDARG);
      CHECK(strstr(r.why, "GroupIndex") != nullptr);
      CHECK(r.num_planes == 0u);
      CHECK(r.overlay_caps == 0u);
   }
   /* 只有一组时组 1 越界 */
   {
      const D3D9MpoGroupCapsResult r = D3D9MpoGroupCapsAnswer(
         true, KernelCaps(3, 3, 0, KMT_CAPS, 2.0f, 0.5f), GROUP_CAPS_SIZE, 1);
      CHECK(r.answer == D3D9_MPO_ANSWER_INVALIDARG);
   }
   /* 开关关与调用失败：不支持（没有能力组可比，不报组号越界） */
   {
      const D3D9MpoGroupCapsResult off =
         D3D9MpoGroupCapsAnswer(false, kernel, GROUP_CAPS_SIZE, 0);
      CHECK(off.answer == D3D9_MPO_ANSWER_NOTIMPL);
      CHECK(strstr(off.why, "switch") != nullptr);

      D3D9MpoKernel failed = kernel;
      failed.call_ok = false;
      const D3D9MpoGroupCapsResult r =
         D3D9MpoGroupCapsAnswer(true, failed, GROUP_CAPS_SIZE, 0);
      CHECK(r.answer == D3D9_MPO_ANSWER_NOTIMPL);
      CHECK(strstr(r.why, "query failed") != nullptr);
   }
   /* DataSize 与出参结构大小不符 */
   {
      for (unsigned size = 0; size <= 32u; size += 4u) {
         const D3D9MpoGroupCapsResult r =
            D3D9MpoGroupCapsAnswer(true, kernel, size, 0);
         if (size == GROUP_CAPS_SIZE) {
            CHECK(r.answer == D3D9_MPO_ANSWER_OK);
         } else {
            CHECK(r.answer == D3D9_MPO_ANSWER_INVALIDARG);
            CHECK(strstr(r.why, "DataSize") != nullptr);
         }
      }
   }
}

/* ------------------------------------------------------------------ */
/* 4. 核对平面表 */
/* ------------------------------------------------------------------ */

static D3D9MpoCheckPlane
BaseCheckPlane(void)
{
   D3D9MpoCheckPlane plane = {};

   plane.resource_present = true;
   plane.subresource_index = 0;
   plane.subresource_count = 1;
   plane.has_allocation = true;
   plane.attr = BaseAttr();
   return plane;
}

static void
test_check_planes(void)
{
   {
      const D3D9MpoCheckPlane plane = BaseCheckPlane();
      const D3D9MpoCheckList r = D3D9MpoCheckPlanes(&plane, 1);
      CHECK(r.reject == D3D9_MPO_OK);
      CHECK(r.ok[0]);
      CHECK(r.attr[0].flags == 0u);
      CHECK(r.attr[0].rotation == 1u);
   }

   /* 子资源号不小于子资源数 */
   {
      D3D9MpoCheckPlane plane = BaseCheckPlane();
      plane.subresource_count = 2;
      plane.subresource_index = 2;
      const D3D9MpoCheckList r = D3D9MpoCheckPlanes(&plane, 1);
      CHECK(r.reject == D3D9_MPO_SUBRESOURCE_RANGE);
      CHECK(r.bad_plane == 0u);
      CHECK(!r.ok[0]);
      CHECK(strcmp(D3D9MpoRejectName(r.reject), "subresource-out-of-range") == 0);
   }
   /* 子资源在范围内（1 / 2）与后半资源的一层：合格 */
   {
      D3D9MpoCheckPlane plane = BaseCheckPlane();
      plane.subresource_count = 2;
      plane.subresource_index = 1;
      CHECK(D3D9MpoCheckPlanes(&plane, 1).reject == D3D9_MPO_OK);
   }

   /* 该子资源所在的资源没有分配 */
   {
      D3D9MpoCheckPlane plane = BaseCheckPlane();
      plane.has_allocation = false;
      const D3D9MpoCheckList r = D3D9MpoCheckPlanes(&plane, 1);
      CHECK(r.reject == D3D9_MPO_NO_ALLOCATION);
      CHECK(strcmp(D3D9MpoRejectName(r.reject), "no-allocation") == 0);
   }
   /* 资源句柄为空（调用点取不到资源） */
   {
      D3D9MpoCheckPlane plane = BaseCheckPlane();
      plane.resource_present = false;
      const D3D9MpoCheckList r = D3D9MpoCheckPlanes(&plane, 1);
      CHECK(r.reject == D3D9_MPO_NO_RESOURCE);
      CHECK(strcmp(D3D9MpoRejectName(r.reject), "no-resource") == 0);
   }
   /* YUV 平面的 YCbCrFlags 带 xvYCC：换算不出颜色空间 */
   {
      D3D9MpoCheckPlane plane = BaseCheckPlane();
      plane.attr.dxgi_format = DXGI_FMT_NV12;
      plane.attr.ycbcr_flags = 4;
      const D3D9MpoCheckList r = D3D9MpoCheckPlanes(&plane, 1);
      CHECK(r.reject == D3D9_MPO_YCBCR_FLAGS);
      CHECK(strcmp(D3D9MpoRejectName(r.reject), "ycbcr-flags") == 0);
   }

   /* 平面数 0 与 9（上限 8） */
   {
      D3D9MpoCheckPlane plane = BaseCheckPlane();
      const D3D9MpoCheckList zero = D3D9MpoCheckPlanes(&plane, 0);
      CHECK(zero.reject == D3D9_MPO_PLANE_COUNT);
      CHECK(strcmp(D3D9MpoRejectName(zero.reject), "plane-count") == 0);

      D3D9MpoCheckPlane many[9];
      for (unsigned i = 0; i < 9u; ++i)
         many[i] = BaseCheckPlane();
      CHECK(D3D9MpoCheckPlanes(many, 9).reject == D3D9_MPO_PLANE_COUNT);
      CHECK(D3D9MpoCheckPlanes(many, 8).reject == D3D9_MPO_OK);
   }
   /* 平面数为正而平面表为空 */
   {
      const D3D9MpoCheckList r = D3D9MpoCheckPlanes(nullptr, 1);
      CHECK(r.reject == D3D9_MPO_NO_PLANES);
      CHECK(strcmp(D3D9MpoRejectName(r.reject), "no-planes") == 0);
   }

   /* 第二个平面不合格：第一个平面的结论仍为合格，原因写在第二个 */
   {
      D3D9MpoCheckPlane planes[2];
      planes[0] = BaseCheckPlane();
      planes[1] = BaseCheckPlane();
      planes[1].has_allocation = false;
      const D3D9MpoCheckList r = D3D9MpoCheckPlanes(planes, 2);
      CHECK(r.reject == D3D9_MPO_NO_ALLOCATION);
      CHECK(r.bad_plane == 1u);
      CHECK(r.ok[0]);
      CHECK(!r.ok[1]);
   }

   /* 原因串逐值非空、互不相同（日志按它写 reason= 一项） */
   {
      for (int rej = (int)D3D9_MPO_OK; rej <= (int)D3D9_MPO_SUBRESOURCE; ++rej) {
         const char *name = D3D9MpoRejectName((D3D9MpoReject)rej);
         CHECK(name != nullptr && name[0] != '?' && name[0] != '\0');
         for (int other = (int)D3D9_MPO_OK; other < rej; ++other)
            CHECK(strcmp(name, D3D9MpoRejectName((D3D9MpoReject)other)) != 0);
      }
   }
}

/* ------------------------------------------------------------------ */
/* 5. 呈现清单 */
/* ------------------------------------------------------------------ */

static D3D9MpoPresentPlane
BasePresentPlane(void)
{
   D3D9MpoPresentPlane plane = {};

   plane.layer = 0;
   plane.enabled = true;
   plane.allocation = 0x1234u;
   plane.sub_resource = 0;
   plane.dxgi_format = DXGI_B8G8R8A8_UNORM;
   plane.ycbcr_flags = 0;
   return plane;
}

static void
test_present_list(void)
{
   /* dwm 只换叠加层时的平面表形态：一项、层号 1 */
   {
      D3D9MpoPresentPlane plane = BasePresentPlane();
      plane.layer = 1;
      const D3D9MpoPresentPlan plan = D3D9MpoPresentList(true, &plane, 1);
      CHECK(plan.reject == D3D9_MPO_OK);
      CHECK(plan.count == 1u);
      CHECK(plan.allocation[0] == 0x1234u);
      CHECK(plan.sub_resource[0] == 0u);
      CHECK(plan.layer_order_differs);
   }
   /* 两项层号 0、1：按平面表次序交，顺序与层号相同 */
   {
      D3D9MpoPresentPlane planes[2];
      planes[0] = BasePresentPlane();
      planes[1] = BasePresentPlane();
      planes[1].layer = 1;
      planes[1].allocation = 0x5678u;
      const D3D9MpoPresentPlan plan = D3D9MpoPresentList(true, planes, 2);
      CHECK(plan.reject == D3D9_MPO_OK);
      CHECK(plan.count == 2u);
      CHECK(plan.allocation[0] == 0x1234u);
      CHECK(plan.allocation[1] == 0x5678u);
      CHECK(!plan.layer_order_differs);
   }
   /* 一项关着：分配与子资源号写 0，不拒绝 */
   {
      D3D9MpoPresentPlane planes[2];
      planes[0] = BasePresentPlane();
      planes[1] = BasePresentPlane();
      planes[0].enabled = false;
      planes[0].allocation = 0;
      planes[0].sub_resource = 1;
      planes[1].layer = 1;
      planes[1].allocation = 0x9abcu;
      const D3D9MpoPresentPlan plan = D3D9MpoPresentList(true, planes, 2);
      CHECK(plan.reject == D3D9_MPO_OK);
      CHECK(plan.count == 2u);
      CHECK(plan.allocation[0] == 0u);
      CHECK(plan.sub_resource[0] == 0u);
      CHECK(plan.allocation[1] == 0x9abcu);
   }
   /* 开着而分配为 0：整次拒绝 */
   {
      D3D9MpoPresentPlane planes[2];
      planes[0] = BasePresentPlane();
      planes[1] = BasePresentPlane();
      planes[1].allocation = 0;
      const D3D9MpoPresentPlan plan = D3D9MpoPresentList(true, planes, 2);
      CHECK(plan.reject == D3D9_MPO_NO_ALLOCATION);
      CHECK(plan.bad_plane == 1u);
      CHECK(plan.count == 0u);
   }
   /* 子资源号不是 0：检查已核过范围，清单照原值带出（共用的清单只收 0 号） */
   {
      D3D9MpoPresentPlane plane = BasePresentPlane();
      plane.sub_resource = 1;
      const D3D9MpoPresentPlan plan = D3D9MpoPresentList(true, &plane, 1);
      CHECK(plan.reject == D3D9_MPO_OK);
      CHECK(plan.sub_resource[0] == 1u);
   }
   /* 开关关 */
   {
      D3D9MpoPresentPlane plane = BasePresentPlane();
      const D3D9MpoPresentPlan plan = D3D9MpoPresentList(false, &plane, 1);
      CHECK(plan.reject == D3D9_MPO_OFF_SWITCH);
      CHECK(plan.count == 0u);
   }
   /* 平面数 0 与 9 */
   {
      D3D9MpoPresentPlane plane = BasePresentPlane();
      CHECK(D3D9MpoPresentList(true, &plane, 0).reject == D3D9_MPO_PLANE_COUNT);

      D3D9MpoPresentPlane many[9];
      for (unsigned i = 0; i < 9u; ++i) {
         many[i] = BasePresentPlane();
         many[i].layer = i;
      }
      CHECK(D3D9MpoPresentList(true, many, 9).reject == D3D9_MPO_PLANE_COUNT);
   }
   /* 平面表为空 */
   {
      CHECK(D3D9MpoPresentList(true, nullptr, 1).reject == D3D9_MPO_NO_PLANES);
   }
   /* YUV 平面的 YCbCrFlags 带 xvYCC */
   {
      D3D9MpoPresentPlane plane = BasePresentPlane();
      plane.dxgi_format = DXGI_FMT_NV12;
      plane.ycbcr_flags = 4;
      const D3D9MpoPresentPlan plan = D3D9MpoPresentList(true, &plane, 1);
      CHECK(plan.reject == D3D9_MPO_YCBCR_FLAGS);
      CHECK(plan.bad_plane == 0u);
   }
   /* YUV 平面的颜色空间按 YCbCrFlags 带出 */
   {
      D3D9MpoPresentPlane plane = BasePresentPlane();
      plane.dxgi_format = DXGI_FMT_NV12;
      plane.ycbcr_flags = 3;
      const D3D9MpoPresentPlan plan = D3D9MpoPresentList(true, &plane, 1);
      CHECK(plan.reject == D3D9_MPO_OK);
      CHECK(plan.color_space[0] == 8u);
   }

   /* 同一输入与 MpoPresent.h 的 BuildPresentList 逐项相同 */
   {
      D3D9MpoPresentPlane planes[2];
      d3d10umd_mpo::PresentPlane shared[2] = {};

      planes[0] = BasePresentPlane();
      planes[1] = BasePresentPlane();
      planes[1].layer = 1;
      planes[1].allocation = 0x5678u;
      for (unsigned i = 0; i < 2u; ++i) {
         shared[i].enabled = planes[i].enabled;
         shared[i].has_allocation = planes[i].allocation != 0;
         shared[i].allocation = planes[i].allocation;
         shared[i].sub_resource = 0;
         shared[i].layer = planes[i].layer;
         shared[i].format = planes[i].dxgi_format;
         shared[i].ycbcr_flags = planes[i].ycbcr_flags;
      }
      const d3d10umd_mpo::PresentList list =
         d3d10umd_mpo::BuildPresentList(true, shared, 2);
      const D3D9MpoPresentPlan plan = D3D9MpoPresentList(true, planes, 2);
      CHECK(plan.count == list.count);
      CHECK(plan.layer_order_differs == list.layer_order_differs);
      for (unsigned i = 0; i < plan.count; ++i) {
         CHECK(plan.allocation[i] == list.allocation[i]);
         CHECK(plan.color_space[i] == list.color_space[i]);
      }
   }
}

/* ------------------------------------------------------------------ */
/* 6. 直接翻转 */
/* ------------------------------------------------------------------ */

static D3D9MpoDirectFlipSource
BaseFlipSource(unsigned format)
{
   D3D9MpoDirectFlipSource src = {};

   src.d3d9_format = format;
   src.has_allocation = true;
   src.width = 1920;
   src.height = 1080;
   src.pitch = 7680;
   src.mip_levels = 1;
   src.array_size = 1;
   src.samples = 1;
   /* gallium 的 PIPE_TEXTURE_2D（[参考: src/gallium/include/pipe/p_defines.h]） */
   src.target = 2;
   src.modifier = PAN_WDDM_MODIFIER_LINEAR;
   return src;
}

/* D3D11 一侧对同一份事实的快照：格式已是 DXGI 值，其余字段相同。 */
static pan_wddm_dflip_resource
DxgiFlipSnapshot(unsigned dxgi_format)
{
   pan_wddm_dflip_resource res = {};

   res.present = true;
   res.has_allocation = true;
   res.format = dxgi_format;
   res.width = 1920;
   res.height = 1080;
   res.pitch = 7680;
   res.mip_levels = 1;
   res.array_size = 1;
   res.samples = 1;
   res.target = 2;
   res.modifier = PAN_WDDM_MODIFIER_LINEAR;
   return res;
}

static void
test_direct_flip(void)
{
   struct Case {
      unsigned d3d9_format;
      unsigned dxgi_format;
      bool supported;
      pan_wddm_dflip_reason reason;
   };
   static const Case cases[] = {
      { D3D9_FMT_A8R8G8B8, DXGI_B8G8R8A8_UNORM, true, PAN_WDDM_DFLIP_OK },
      { D3D9_FMT_X8R8G8B8, DXGI_B8G8R8X8_UNORM, true, PAN_WDDM_DFLIP_OK },
      { D3D9_FMT_A8B8G8R8, DXGI_R8G8B8A8_UNORM, true, PAN_WDDM_DFLIP_OK },
      /* 换得出 DXGI 值（10），但不在可扫描的 32 位 RGB 与 R10G10B10A2 里 */
      { D3D9_FMT_A16B16G16R16F, DXGI_R16G16B16A16_FLOAT, false,
        PAN_WDDM_DFLIP_NOT_SCANNABLE },
      /* 换不出 DXGI 值（换成 0）：共用函数按格式不能扫描拒绝 */
      { D3D9_FMT_UNKNOWN, 0u, false, PAN_WDDM_DFLIP_NOT_SCANNABLE },
      { D3D9_FMT_A1, 0u, false, PAN_WDDM_DFLIP_NOT_SCANNABLE },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
      const Case &c = cases[i];
      const pan_wddm_dflip_resource app =
         D3D9DirectFlipFill(true, BaseFlipSource(c.d3d9_format));

      /* 快照的格式与 D3D9Alloc.h 的映射同一张表 */
      CHECK(app.format == d3d10umd_d9alloc::format_to_dxgi(c.d3d9_format));
      CHECK(app.format == c.dxgi_format);

      /* 对面（dwm 的缓冲）按 D3D11 一侧的 DXGI 快照传入：同一份事实两边答案相同 */
      const pan_wddm_dflip_resource dwm11 = DxgiFlipSnapshot(c.dxgi_format);
      const pan_wddm_dflip_decision d = pan_wddm_dflip_check(&app, &dwm11, 0);
      CHECK(d.supported == c.supported);
      CHECK(d.reason == c.reason);

      /* 两边都是 D3D9 资源时同一答案 */
      const pan_wddm_dflip_resource dwm = app;
      const pan_wddm_dflip_decision both = pan_wddm_dflip_check(&app, &dwm, 0);
      CHECK(both.supported == c.supported);
      CHECK(both.reason == c.reason);
   }

   /* 两份不同格式（21 与 22）：按格式不同拒绝 */
   {
      const pan_wddm_dflip_resource app =
         D3D9DirectFlipFill(true, BaseFlipSource(D3D9_FMT_A8R8G8B8));
      const pan_wddm_dflip_resource dwm =
         D3D9DirectFlipFill(true, BaseFlipSource(D3D9_FMT_X8R8G8B8));
      CHECK(pan_wddm_dflip_check(&app, &dwm, 0).reason == PAN_WDDM_DFLIP_FORMAT);
   }
   /* 句柄为空：按没有资源拒绝 */
   {
      const D3D9MpoDirectFlipSource src = BaseFlipSource(D3D9_FMT_A8R8G8B8);
      const pan_wddm_dflip_resource app = D3D9DirectFlipFill(false, src);
      const pan_wddm_dflip_resource dwm = D3D9DirectFlipFill(true, src);
      CHECK(!app.present);
      CHECK(pan_wddm_dflip_check(&app, &dwm, 0).reason ==
            PAN_WDDM_DFLIP_NO_RESOURCE);
   }
   /* 没有分配、多采样、多级、多层：交给共用函数按各自条件拒绝 */
   {
      const D3D9MpoDirectFlipSource base = BaseFlipSource(D3D9_FMT_A8R8G8B8);
      const pan_wddm_dflip_resource dwm = D3D9DirectFlipFill(true, base);
      D3D9MpoDirectFlipSource src;

      src = base;
      src.has_allocation = false;
      const pan_wddm_dflip_resource no_alloc = D3D9DirectFlipFill(true, src);
      CHECK(pan_wddm_dflip_check(&no_alloc, &dwm, 0).reason ==
            PAN_WDDM_DFLIP_NO_ALLOCATION);

      src = base;
      src.samples = 4;
      const pan_wddm_dflip_resource msaa = D3D9DirectFlipFill(true, src);
      CHECK(pan_wddm_dflip_check(&msaa, &dwm, 0).reason ==
            PAN_WDDM_DFLIP_SAMPLES);

      src = base;
      src.mip_levels = 2;
      const pan_wddm_dflip_resource mips = D3D9DirectFlipFill(true, src);
      CHECK(pan_wddm_dflip_check(&mips, &dwm, 0).reason == PAN_WDDM_DFLIP_MIP);

      src = base;
      src.array_size = 2;
      const pan_wddm_dflip_resource array = D3D9DirectFlipFill(true, src);
      CHECK(pan_wddm_dflip_check(&array, &dwm, 0).reason ==
            PAN_WDDM_DFLIP_ARRAY);

      /* 采样数 0 是"没有标记"，按单采样（与 D3D11 一侧同一口径） */
      src = base;
      src.samples = 0;
      const pan_wddm_dflip_resource unmarked = D3D9DirectFlipFill(true, src);
      CHECK(pan_wddm_dflip_check(&unmarked, &dwm, 0).supported);
   }
   /* 要求立即翻页：本驱动没有 */
   {
      const pan_wddm_dflip_resource app =
         D3D9DirectFlipFill(true, BaseFlipSource(D3D9_FMT_A8R8G8B8));
      const pan_wddm_dflip_resource dwm = app;
      CHECK(pan_wddm_dflip_check(&app, &dwm, PAN_WDDM_DFLIP_CHECK_IMMEDIATE).reason ==
            PAN_WDDM_DFLIP_IMMEDIATE);
      CHECK(pan_wddm_dflip_check(&app, &dwm, 0x2u).supported);
   }
}

int
main(void)
{
   test_attr_flags();
   test_attr_rotation();
   test_attr_blend();
   test_attr_stretch();
   test_attr_color_space();
   test_caps_answer();
   test_group_caps_answer();
   test_check_planes();
   test_present_list();
   test_direct_flip();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_d3d9_mpo_test: FAIL (%d checks failed)\n",
              g_failures);
      return 1;
   }
   printf("d3d10umd_d3d9_mpo_test: PASS (0 checks failed)\n");
   return 0;
}
