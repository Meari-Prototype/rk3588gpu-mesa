/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * MpoPresent_test.cpp --
 *    `MpoPresent.h`（DXGI 1.2 多平面叠加入口的纯逻辑）的 PC 单测。
 *
 *    1. 开关：环境变量恰好 "0"、适配器键的 REG_DWORD、旧固定路径、DLL 同目录
 *       四处的判定与优先次序；开着不等于能用（内核能力另判）。
 *    2. 能力折算：内核答成、答 0 个平面、只报 YUV、超过 8 个平面、开关关；取内核
 *       没答成的各种情况都回 0 个平面。内核报了 YUV 平面时报 2 个能力组：组 0 是
 *       RGB 平面（能力位加 RGB），组 1 是 YUV 平面（能力位加 YUV，内核没报
 *       StretchYUV 时放大倍率 1.0）；没有 YUV 平面时与改动之前逐项相同。
 *    3. 格式能力位：三族九个格式与 NV12、YUY2 报，P010、AYUV 与族外不报；格式值
 *       与 SDK 的 DXGI_FORMAT 逐项同判（Windows 下取 <dxgiformat.h>）；叠加位
 *       0x8000 只在 11.x 设备且开关开时对这些格式报，10.x 设备或开关关时一律不报。
 *    4. 平面换算：旋转、混合与拉伸质量的每个取值都传入一遍（含"未指定"与
 *       "未定"）[SDK: um/dxgiddi.h]；DXGI 与内核两种枚举同值的项逐项核对。
 *    5. 核对结果：开关、内核答成与否、内核结论的八种组合。
 *    6. 叠加颜色空间：0～24 与 CUSTOM 逐个取值按四种格式核对；YCbCrFlags 的 0、1、
 *       2、3、4、5、7 逐个换颜色空间（xvYCC 与未定义的位换不出来）；核对与呈现
 *       共用的换算按平面格式取值（NV12 与 YUY2 按 YCbCrFlags，RGB 平面写 0）。
 *    7. 呈现清单：开关、内核答成与否、开着的平面有没有分配句柄、子资源号；层号
 *       不判，只标出层号与下标不同的平面表；单平面（开发板第 3 版翻页的平面数 1、
 *       层号 0）、两平面、只提叠加层、层号对调各一组；每平面的颜色空间（RGB 写 0，
 *       NV12 与 YUY2 按 YCbCrFlags 换算，1.4 给的颜色空间原样用，xvYCC 整次拒绝）。
 *
 *    真实输入：平面属性按 SDK 把每个枚举的"未定""未指定"取值都输入一遍；平面的
 *    个数与层号取开发板读数：第 3 版单平面翻页（平面数 1、层号 0）；dwm 只换叠加层的呈现（平面数 1、
 *    层号 1、hAllocation=0x40006440）与把应用缓冲放上叠加层的第一帧（层 0 关、层 1
 *    开），开发板实测。其余分配句柄测试里用固定的数。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host）。
 * 文档：D3D-PRES-MPO
 */

#include "MpoPresent.h"

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#  if !defined(WIN32_LEAN_AND_MEAN)
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <dxgiformat.h>
#endif

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

namespace mpo = d3d10umd_mpo;

/* ---- 1. 开关 ------------------------------------------------------------ */

static void
test_switch(void)
{
   namespace pol = d3d10umd_policy;
   const pol::ProcessSwitchSpec &sw = mpo::MPO_SWITCH;

   /* 环境变量先判；恰好 "0" 才算关 */
   CHECK(pol::EvaluateProcessSwitch(sw, NULL, false, false) == pol::SWITCH_SOURCE_DEFAULT);
   CHECK(pol::EvaluateProcessSwitch(sw, "1", false, false) == pol::SWITCH_SOURCE_DEFAULT);
   CHECK(pol::EvaluateProcessSwitch(sw, "00", false, false) == pol::SWITCH_SOURCE_DEFAULT);
   CHECK(pol::EvaluateProcessSwitch(sw, "0 ", false, false) == pol::SWITCH_SOURCE_DEFAULT);
   CHECK(pol::EvaluateProcessSwitch(sw, "", false, false) == pol::SWITCH_SOURCE_DEFAULT);
   CHECK(pol::EvaluateProcessSwitch(sw, "0", false, false) == pol::SWITCH_SOURCE_ENV);
   CHECK(pol::EvaluateProcessSwitch(sw, NULL, true, false) == pol::SWITCH_SOURCE_FIXED_FILE);
   CHECK(pol::EvaluateProcessSwitch(sw, NULL, false, true) == pol::SWITCH_SOURCE_DLL_FILE);

   /* 优先次序：环境变量 → 适配器键 → 旧固定路径 → DLL 同目录 */
   CHECK(pol::EvaluateProcessSwitch(sw, "0", true, true) == pol::SWITCH_SOURCE_ENV);
   /* 适配器键作来源：排在环境变量之后、固定的旧文件之前 */
   CHECK(pol::EvaluateProcessSwitch(sw, NULL, false, false, true) ==
         pol::SWITCH_SOURCE_ADAPTER_KEY);
   CHECK(pol::EvaluateProcessSwitch(sw, NULL, true, false, true) ==
         pol::SWITCH_SOURCE_ADAPTER_KEY);
   CHECK(pol::EvaluateProcessSwitch(sw, "0", true, true, true) ==
         pol::SWITCH_SOURCE_ENV);
   CHECK(pol::EvaluateProcessSwitch(sw, NULL, true, true) == pol::SWITCH_SOURCE_FIXED_FILE);

   /* 缺省开，任一处命中即关 */
   CHECK(pol::ProcessSwitchOn(sw, pol::SWITCH_SOURCE_DEFAULT));
   CHECK(!pol::ProcessSwitchOn(sw, pol::SWITCH_SOURCE_ENV));
   CHECK(!pol::ProcessSwitchOn(sw, pol::SWITCH_SOURCE_FIXED_FILE));
   CHECK(!pol::ProcessSwitchOn(sw, pol::SWITCH_SOURCE_DLL_FILE));

   /* 开关的名字、变量与两处文件 */
   CHECK(strcmp(sw.env, "RK_UMD_MPO") == 0);
   CHECK(strcmp(sw.fixed_path, "C:\\rock5t\\rk_umd_mpo_off.txt") == 0);
   CHECK(strcmp(sw.dll_name, "rk_umd_mpo_off.txt") == 0);
}

/* ---- 2. 能力折算 -------------------------------------------------------- */

static void
test_caps(void)
{
   mpo::KernelCaps kernel;

   /* 缺省（内核 Mpo = 0）：只报 1 个平面、没有 RGB 叠加平面 → 0 个平面 */
   kernel = mpo::KernelCaps();
   kernel.call_ok = true;
   kernel.max_planes = 1;
   kernel.max_rgb_planes = 0;
   CHECK(!mpo::CapsUsable(mpo::CapsFor(true, kernel, 0)));

   /* 内核答成、开关开：按内核的答案（每口 2 个平面，含桌面） */
   kernel = mpo::KernelCaps();
   kernel.call_ok = true;
   kernel.max_planes = 2;
   kernel.max_rgb_planes = 2;
   kernel.overlay_caps = 0x1a1;   /* rotation / vertical flip / stretch RGB / bilinear */
   {
      const mpo::Caps caps = mpo::CapsFor(true, kernel, 0);
      CHECK(caps.max_planes == 2);
      CHECK(caps.num_capability_groups == 1);
      CHECK(mpo::CapsUsable(caps));
   }

   /* 超过 8 个平面时截到 8（D3DKMT_MAX_MULTIPLANE_OVERLAY_PLANES） */
   kernel.max_planes = 12;
   kernel.max_rgb_planes = 12;
   CHECK(mpo::CapsFor(true, kernel, 0).max_planes == mpo::MAX_PLANES);

   /* 本驱动支持 YUV 平面：MaxPlanes 本来就含 YUV 平面，原样报 */
   kernel.max_planes = 4;
   kernel.max_rgb_planes = 2;
   CHECK(mpo::CapsFor(true, kernel, 0).max_planes == 4);
   kernel.max_planes = 2;
   kernel.max_rgb_planes = 4;
   CHECK(mpo::CapsFor(true, kernel, 0).max_planes == 2);

   /* 开关关、内核没答成、内核答 0 个平面：都报 0 个平面 */
   kernel.max_planes = 2;
   CHECK(mpo::CapsFor(false, kernel, 0).max_planes == 0);
   kernel.call_ok = false;
   CHECK(mpo::CapsFor(true, kernel, 0).max_planes == 0);
   CHECK(mpo::CapsFor(true, kernel, 0).num_capability_groups == 0);
   kernel.call_ok = true;
   kernel.max_planes = 0;
   kernel.max_rgb_planes = 0;
   CHECK(mpo::CapsFor(true, kernel, 0).max_planes == 0);

   /* 内核没报 RGB 叠加平面（MaxRGBPlanes = 0）：报 0 个平面，与支持 YUV 平面
    * 之前相同 */
   kernel.max_planes = 3;
   kernel.max_rgb_planes = 0;
   CHECK(!mpo::CapsUsable(mpo::CapsFor(true, kernel, 1)));

   /* 组能力：与能力同一份内核回答。内核文档的缺省档报 3 个平面、能力位 0x54
    * （垂直翻转、拉伸 RGB、双线性滤波）、倍率 8.0 与 1.0：组 0 报 3 个平面、
    * 能力位 0xA2（垂直翻转 0x2、双线性滤波 0x80、RGB 0x20），倍率原值 */
   {
      mpo::GroupCaps group;

      kernel = mpo::KernelCaps();
      kernel.call_ok = true;
      kernel.max_planes = 3;
      kernel.max_rgb_planes = 3;
      kernel.overlay_caps = 0x54;
      kernel.max_stretch_factor = 8.0f;
      kernel.max_shrink_factor = 1.0f;
      CHECK(mpo::GroupCapsFor(true, kernel, 0, 0, &group) == PAN_WDDM_MPO_GROUP_OK);
      CHECK(group.num_planes == 3);
      CHECK(group.overlay_caps == 0xA2u);
      CHECK(group.max_stretch_factor == 8.0f && group.max_shrink_factor == 1.0f);
      CHECK(group.stereo_caps == 0);
      /* 0x1a1 按 D3DKMT_MULTIPLANE_OVERLAY_CAPS 的位是 Rotation（0x1 → 0x200）、
       * StretchYUV（0x20，不进）、HighFilter（0x80 → 0x100）与 Shared
       * （0x100 → 0x1000）[SDK: shared/d3dkmthk.h] */
      kernel.overlay_caps = 0x1a1;
      CHECK(mpo::GroupCapsFor(true, kernel, 0, 0, &group) == PAN_WDDM_MPO_GROUP_OK);
      CHECK(group.overlay_caps == (0x200u | 0x100u | 0x1000u | 0x20u));
      /* 组号越界、开关关、内核没答成：五项为 0 */
      CHECK(mpo::GroupCapsFor(true, kernel, 0, 1, &group) == PAN_WDDM_MPO_GROUP_INDEX);
      CHECK(group.num_planes == 0 && group.overlay_caps == 0);
      CHECK(mpo::GroupCapsFor(false, kernel, 0, 0, &group) == PAN_WDDM_MPO_GROUP_NONE);
      CHECK(group.num_planes == 0);
      kernel.call_ok = false;
      CHECK(mpo::GroupCapsFor(true, kernel, 0, 0, &group) == PAN_WDDM_MPO_GROUP_NONE);
      CHECK(group.max_stretch_factor == 0.0f);
   }

   /* YUV 平面（第一个口 CLUSTER2 桌面的内核改动后的期望值：{3, 3, 1, 0x74}）：平面
    * 数取 MaxPlanes 3，能力组 2 组；组 0 是 3 个 RGB 平面，组 1 是 1 个 YUV 平面 */
   {
      mpo::GroupCaps group;

      kernel = mpo::KernelCaps();
      kernel.call_ok = true;
      kernel.max_planes = 3;
      kernel.max_rgb_planes = 3;
      kernel.overlay_caps = 0x74;   /* vertical flip / stretch RGB / stretch YUV */
      kernel.max_stretch_factor = 8.0f;
      kernel.max_shrink_factor = 1.0f;
      {
         const mpo::Caps caps = mpo::CapsFor(true, kernel, 1);
         CHECK(caps.max_planes == 3);
         CHECK(caps.num_capability_groups == 2);
      }
      CHECK(mpo::GroupCapsFor(true, kernel, 1, 0, &group) == PAN_WDDM_MPO_GROUP_OK);
      CHECK(group.num_planes == 3);
      CHECK(group.overlay_caps == 0xA2u);
      CHECK(group.max_stretch_factor == 8.0f);
      CHECK(mpo::GroupCapsFor(true, kernel, 1, 1, &group) == PAN_WDDM_MPO_GROUP_OK);
      CHECK(group.num_planes == 1);
      CHECK(group.overlay_caps == (0xA2u | PAN_WDDM_DXGI_MPO_YUV));
      CHECK(group.max_stretch_factor == 8.0f);
      CHECK(group.max_shrink_factor == 1.0f);
      CHECK(group.stereo_caps == 0);
      /* 组号 2 越界：只有 2 组 */
      CHECK(mpo::GroupCapsFor(true, kernel, 1, 2, &group) == PAN_WDDM_MPO_GROUP_INDEX);
      CHECK(group.num_planes == 0 && group.overlay_caps == 0);
      /* 内核没有报 YUV 平面时只有 1 组，组 1 越界；能力与 pan_wddm_mpo_caps_for
       * 逐项相同（第二个口的现值 {3, 3, 0, 0x54}） */
      {
         const struct pan_wddm_mpo_caps old = pan_wddm_mpo_caps_for(&kernel);
         const mpo::Caps caps = mpo::CapsFor(true, kernel, 0);

         CHECK(caps.max_planes == old.max_planes);
         CHECK(caps.num_capability_groups == old.num_capability_groups);
         CHECK(mpo::GroupCapsFor(true, kernel, 0, 1, &group) ==
               PAN_WDDM_MPO_GROUP_INDEX);
         CHECK(mpo::GroupCapsFor(true, kernel, 0, 0, &group) ==
               PAN_WDDM_MPO_GROUP_OK);
         CHECK(group.num_planes == 3 && group.overlay_caps == 0xA2u);
      }
      /* 内核没报 StretchYUV（0x54）：组 1 报不出拉伸，放大倍率 1.0 */
      kernel.overlay_caps = 0x54;
      CHECK(mpo::GroupCapsFor(true, kernel, 1, 1, &group) == PAN_WDDM_MPO_GROUP_OK);
      CHECK(group.num_planes == 1);
      CHECK(group.max_stretch_factor == 1.0f);
      CHECK(group.overlay_caps == (0xA2u | PAN_WDDM_DXGI_MPO_YUV));
   }
}

/* ---- 3. 格式能力位 ------------------------------------------------------ */

static void
test_overlay_format(void)
{
#if defined(_WIN32)
   /* 写死的格式值与 SDK 逐项同判 */
   CHECK(mpo::DXGI_FMT_R8G8B8A8_TYPELESS == (unsigned)DXGI_FORMAT_R8G8B8A8_TYPELESS);
   CHECK(mpo::DXGI_FMT_R8G8B8A8_UNORM == (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(mpo::DXGI_FMT_R8G8B8A8_UNORM_SRGB == (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
   CHECK(mpo::DXGI_FMT_B8G8R8A8_UNORM == (unsigned)DXGI_FORMAT_B8G8R8A8_UNORM);
   CHECK(mpo::DXGI_FMT_B8G8R8X8_UNORM == (unsigned)DXGI_FORMAT_B8G8R8X8_UNORM);
   CHECK(mpo::DXGI_FMT_B8G8R8A8_TYPELESS == (unsigned)DXGI_FORMAT_B8G8R8A8_TYPELESS);
   CHECK(mpo::DXGI_FMT_B8G8R8A8_UNORM_SRGB == (unsigned)DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
   CHECK(mpo::DXGI_FMT_B8G8R8X8_TYPELESS == (unsigned)DXGI_FORMAT_B8G8R8X8_TYPELESS);
   CHECK(mpo::DXGI_FMT_B8G8R8X8_UNORM_SRGB == (unsigned)DXGI_FORMAT_B8G8R8X8_UNORM_SRGB);
   CHECK(mpo::DXGI_FMT_AYUV == (unsigned)DXGI_FORMAT_AYUV);
   CHECK(mpo::DXGI_FMT_NV12 == (unsigned)DXGI_FORMAT_NV12);
   CHECK(mpo::DXGI_FMT_P010 == (unsigned)DXGI_FORMAT_P010);
   CHECK(mpo::DXGI_FMT_YUY2 == (unsigned)DXGI_FORMAT_YUY2);

   /* 三族九个格式：逐个按 SDK 的枚举值输入 */
   CHECK(mpo::OverlayFormat((unsigned)DXGI_FORMAT_R8G8B8A8_TYPELESS));
   CHECK(mpo::OverlayFormat((unsigned)DXGI_FORMAT_R8G8B8A8_UNORM));
   CHECK(mpo::OverlayFormat((unsigned)DXGI_FORMAT_R8G8B8A8_UNORM_SRGB));
   CHECK(mpo::OverlayFormat((unsigned)DXGI_FORMAT_B8G8R8A8_TYPELESS));
   CHECK(mpo::OverlayFormat((unsigned)DXGI_FORMAT_B8G8R8A8_UNORM));
   CHECK(mpo::OverlayFormat((unsigned)DXGI_FORMAT_B8G8R8A8_UNORM_SRGB));
   CHECK(mpo::OverlayFormat((unsigned)DXGI_FORMAT_B8G8R8X8_TYPELESS));
   CHECK(mpo::OverlayFormat((unsigned)DXGI_FORMAT_B8G8R8X8_UNORM));
   CHECK(mpo::OverlayFormat((unsigned)DXGI_FORMAT_B8G8R8X8_UNORM_SRGB));

   /* 视频格式：Esmart 叠加窗口能扫的 NV12 与 YUY2 报，P010 与 AYUV 不报 */
   CHECK(mpo::OverlayFormat((unsigned)DXGI_FORMAT_NV12));
   CHECK(mpo::OverlayFormat((unsigned)DXGI_FORMAT_YUY2));
   CHECK(!mpo::OverlayFormat((unsigned)DXGI_FORMAT_P010));
   CHECK(!mpo::OverlayFormat((unsigned)DXGI_FORMAT_AYUV));

   /* 族外：10 位、FP16、未定、越界都不报 */
   CHECK(!mpo::OverlayFormat((unsigned)DXGI_FORMAT_R10G10B10A2_UNORM));
   CHECK(!mpo::OverlayFormat((unsigned)DXGI_FORMAT_R16G16B16A16_FLOAT));
   CHECK(!mpo::OverlayFormat((unsigned)DXGI_FORMAT_R8G8B8A8_SINT));
   CHECK(!mpo::OverlayFormat((unsigned)DXGI_FORMAT_UNKNOWN));
   CHECK(!mpo::OverlayFormat(255));
#else
   CHECK(mpo::OverlayFormat(mpo::DXGI_FMT_B8G8R8A8_UNORM));
   CHECK(mpo::OverlayFormat(mpo::DXGI_FMT_NV12));
   CHECK(mpo::OverlayFormat(mpo::DXGI_FMT_YUY2));
   CHECK(!mpo::OverlayFormat(mpo::DXGI_FMT_P010));
   CHECK(!mpo::OverlayFormat(mpo::DXGI_FMT_AYUV));
   CHECK(!mpo::OverlayFormat(0));
#endif

   CHECK(mpo::FORMAT_SUPPORT_MULTIPLANE_OVERLAY == 0x8000);

   /* CheckFormatSupport 要或上的叠加位：11.x 设备、开关开、叠加格式三条都成立才报
    * 0x8000（D3D11_1DDI_FORMAT_SUPPORT_MULTIPLANE_OVERLAY [SDK: um/d3d10umddi.h]） */
   {
      static const unsigned on[] = {
         mpo::DXGI_FMT_R8G8B8A8_TYPELESS, mpo::DXGI_FMT_R8G8B8A8_UNORM,
         mpo::DXGI_FMT_R8G8B8A8_UNORM_SRGB, mpo::DXGI_FMT_B8G8R8A8_UNORM,
         mpo::DXGI_FMT_B8G8R8X8_UNORM, mpo::DXGI_FMT_B8G8R8A8_TYPELESS,
         mpo::DXGI_FMT_B8G8R8A8_UNORM_SRGB, mpo::DXGI_FMT_B8G8R8X8_TYPELESS,
         mpo::DXGI_FMT_B8G8R8X8_UNORM_SRGB, mpo::DXGI_FMT_NV12, mpo::DXGI_FMT_YUY2,
      };
      /* P010、AYUV、R10G10B10A2_UNORM (24)、R16G16B16A16_FLOAT (10)、
       * R8G8B8A8_SINT (32)、UNKNOWN (0)、越界 255 */
      static const unsigned off[] = {
         mpo::DXGI_FMT_P010, mpo::DXGI_FMT_AYUV, 24u, 10u, 32u, 0u, 255u,
      };
      for (unsigned i = 0; i < sizeof on / sizeof on[0]; i++) {
         CHECK(mpo::OverlayFormatSupportBit(true, true, on[i]) == 0x8000u);
         CHECK(mpo::OverlayFormatSupportBit(false, true, on[i]) == 0u);
         CHECK(mpo::OverlayFormatSupportBit(true, false, on[i]) == 0u);
         CHECK(mpo::OverlayFormatSupportBit(false, false, on[i]) == 0u);
      }
      for (unsigned i = 0; i < sizeof off / sizeof off[0]; i++) {
         CHECK(mpo::OverlayFormatSupportBit(true, true, off[i]) == 0u);
         CHECK(mpo::OverlayFormatSupportBit(false, false, off[i]) == 0u);
      }
#if defined(_WIN32)
      CHECK((unsigned)DXGI_FORMAT_R10G10B10A2_UNORM == 24u &&
            (unsigned)DXGI_FORMAT_R16G16B16A16_FLOAT == 10u &&
            (unsigned)DXGI_FORMAT_R8G8B8A8_SINT == 32u);
#endif
   }
}

/* ---- 4. 平面换算 -------------------------------------------------------- */

static void
test_plane_conversion(void)
{
#if defined(_WIN32)
   /* 旋转：DXGI 的 0 = 未指定，落成内核的恒等；两种枚举 1～4 同值
    * [SDK: um/dxgiddi.h 的 DXGI_DDI_MODE_ROTATION]。DXGI 的 DDI 枚举要 WDK 的 d3d10umddi.h
    * 才带得进来，这里按 SDK 的取值写数字。 */
   CHECK(mpo::KernelRotation(0) == mpo::KMT_ROTATION_IDENTITY);   /* UNSPECIFIED */
   CHECK(mpo::KernelRotation(1) == 1);                            /* IDENTITY */
   CHECK(mpo::KernelRotation(2) == 2);                            /* ROTATE90 */
   CHECK(mpo::KernelRotation(3) == 3);                            /* ROTATE180 */
   CHECK(mpo::KernelRotation(4) == 4);                            /* ROTATE270 */

   /* 混合：不透明 0、预乘 1 [SDK: um/dxgiddi.h 的 DXGI_DDI_MULTIPLANE_OVERLAY_BLEND] */
   CHECK(mpo::KernelBlend(0) == 0);
   CHECK(mpo::KernelBlend(1) == 1);
#else
   CHECK(mpo::KernelRotation(0) == mpo::KMT_ROTATION_IDENTITY);
   CHECK(mpo::KernelRotation(4) == 4);
   CHECK(mpo::KernelBlend(0) == 0);
   CHECK(mpo::KernelBlend(1) == 1);
#endif

   /* 标志：核对与呈现都只带翻转两位；STATIC_CHECK（0x4）只在 WDDM 3.0 起定义，
    * 本驱动报 2.6，不带；DXGI 的高三位丢掉 */
   for (unsigned flags = 0; flags < 0x20; ++flags) {
      const unsigned check = mpo::CheckFlagsFor(flags);
      const unsigned present = mpo::PresentFlagsFor(flags);
      CHECK(check == (flags & 0x3));
      CHECK(present == (flags & 0x3));
   }
   CHECK(mpo::CheckFlagsFor(0x4) == 0);   /* DXGI 的合成后位不落成 STATIC_CHECK */

   /* 拉伸质量：0 未定、1 双线性、2 更高；3 起按未定交内核 */
   CHECK(mpo::KernelStretchQuality(0) == 0);
   CHECK(mpo::KernelStretchQuality(1) == 1);
   CHECK(mpo::KernelStretchQuality(2) == 2);
   CHECK(mpo::KernelStretchQuality(3) == 0);

   /* 颜色空间只用 RGB 全范围 G22 P709（0）；SDR 白电平缺省 1000 */
   CHECK(mpo::RgbColorSpace() == 0);
   CHECK(mpo::SdrWhiteLevelDefault() == 1000);
}

/* ---- 5. 核对与呈现清单 -------------------------------------------------- */

static void
test_check(void)
{
   /* 开关 × 内核调用 × 内核结论，八种组合 */
   for (unsigned i = 0; i < 8; ++i) {
      const bool on = (i & 1) != 0;
      const bool call_ok = (i & 2) != 0;
      const bool supported = (i & 4) != 0;
      CHECK(mpo::CheckSupportedFor(on, call_ok, supported) ==
            (on && call_ok && supported));
   }
}

/* ---- 6. 叠加颜色空间与 YCbCrFlags --------------------------------------- */

static void
test_overlay_color_space(void)
{
   /* 收下集合逐个取值传入一遍：RGB 三族收 0 与 12；NV12、YUY2 收 5、6、7、8、
    * 13、16；P010 不报叠加，任何颜色空间都不收。取值 0～24 与 CUSTOM
    * [SDK: shared/d3dukmdt.h 的 D3DDDI_COLOR_SPACE_TYPE] */
   for (unsigned cs = 0; cs <= 24; ++cs) {
      const bool rgb = cs == 0 || cs == 12;
      const bool yuv =
         cs == 5 || cs == 6 || cs == 7 || cs == 8 || cs == 13 || cs == 16;

      CHECK(mpo::OverlayColorSpaceOk(mpo::DXGI_FMT_B8G8R8A8_UNORM, cs) == rgb);
      CHECK(mpo::OverlayColorSpaceOk(mpo::DXGI_FMT_R8G8B8A8_UNORM, cs) == rgb);
      CHECK(mpo::OverlayColorSpaceOk(mpo::DXGI_FMT_NV12, cs) == yuv);
      CHECK(mpo::OverlayColorSpaceOk(mpo::DXGI_FMT_YUY2, cs) == yuv);
      CHECK(!mpo::OverlayColorSpaceOk(mpo::DXGI_FMT_P010, cs));
   }
   CHECK(!mpo::OverlayColorSpaceOk(mpo::DXGI_FMT_NV12, 0xFFFFFFFFu));
   CHECK(!mpo::OverlayColorSpaceOk(mpo::DXGI_FMT_YUY2, 0xFFFFFFFFu));
   CHECK(!mpo::OverlayColorSpaceOk(mpo::DXGI_FMT_B8G8R8A8_UNORM, 0xFFFFFFFFu));
   CHECK(!mpo::OverlayColorSpaceOk(mpo::DXGI_FMT_P010, 8u));
}

static void
test_ycbcr_flags(void)
{
   unsigned cs = 0xdeadbeef;

   /* DXGI_DDI_MULTIPLANE_OVERLAY_YCbCr_FLAGS：NOMINAL_RANGE = 限幅 16～235，
    * BT709 = 用 BT.709 矩阵（否则 BT.601），xvYCC = 不加限制的 YCbCr
    * [SDK: um/dxgiddi.h] */
   CHECK(mpo::ColorSpaceFromYcbcrFlags(0, &cs) && cs == 7);   /* 全幅 BT.601 */
   CHECK(mpo::ColorSpaceFromYcbcrFlags(1, &cs) && cs == 6);   /* 限幅 BT.601 */
   CHECK(mpo::ColorSpaceFromYcbcrFlags(2, &cs) && cs == 9);   /* 全幅 BT.709 */
   CHECK(mpo::ColorSpaceFromYcbcrFlags(3, &cs) && cs == 8);   /* 限幅 BT.709 */
   /* xvYCC 与 xvYCC 的组合、未定义的位：换不出颜色空间，*cs 不动 */
   cs = 0xdeadbeef;
   CHECK(!mpo::ColorSpaceFromYcbcrFlags(4, &cs));
   CHECK(!mpo::ColorSpaceFromYcbcrFlags(5, &cs));
   CHECK(!mpo::ColorSpaceFromYcbcrFlags(7, &cs));
   CHECK(!mpo::ColorSpaceFromYcbcrFlags(8, &cs));
   CHECK(cs == 0xdeadbeef);
   /* 不关心结果时可以传 NULL */
   CHECK(mpo::ColorSpaceFromYcbcrFlags(3, NULL));
   CHECK(!mpo::ColorSpaceFromYcbcrFlags(7, NULL));

   /* 核对与呈现共用的换算（ColorSpaceFromPlaneAttributes）：NV12 带限幅加 BT.709
    * 得 8、带 xvYCC 换不出来；YUY2 同一张表；RGB 平面不看 YCbCrFlags，写 0
    * （全范围 G22 P709），带 xvYCC 也写 0。 */
   cs = 0;
   CHECK(mpo::ColorSpaceFromPlaneAttributes(mpo::DXGI_FMT_NV12, 0x3, &cs) && cs == 8);
   cs = 0xdeadbeef;
   CHECK(!mpo::ColorSpaceFromPlaneAttributes(mpo::DXGI_FMT_NV12, 0x4, &cs));
   CHECK(cs == 0xdeadbeef);
   CHECK(mpo::ColorSpaceFromPlaneAttributes(mpo::DXGI_FMT_YUY2, 0x3, &cs) && cs == 8);
   CHECK(mpo::ColorSpaceFromPlaneAttributes(mpo::DXGI_FMT_B8G8R8A8_UNORM, 0x3, &cs) &&
         cs == 0);
   CHECK(mpo::ColorSpaceFromPlaneAttributes(mpo::DXGI_FMT_B8G8R8A8_UNORM, 0x4, &cs) &&
         cs == 0);
}

/* ---- 7. 呈现清单 -------------------------------------------------------- */

static void
test_present_list(void)
{
   /* 开发板第 3 版单平面翻页：平面数 1、层号 0、开着（分配句柄是运行时的值，
    * 测试里固定） */
   {
      mpo::PresentPlane plane = { true, true, 0x1a2b3c4d, 0, 0 };
      const mpo::PresentList list = mpo::BuildPresentList(true, &plane, 1);

      CHECK(list.reject == mpo::PRESENT_OK);
      CHECK(list.count == 1);
      CHECK(list.allocation[0] == 0x1a2b3c4d);
      CHECK(list.sub_resource[0] == 0);
   }

   /* 两平面：顺序与平面表相同；没开着的平面给 0，占一个位置 */
   {
      mpo::PresentPlane planes[3] = {
         { true, true, 0x1000, 0, 0 },
         { false, false, 0, 0, 1 },
         { true, true, 0x3000, 0, 2 },
      };
      const mpo::PresentList list = mpo::BuildPresentList(true, planes, 3);

      CHECK(list.reject == mpo::PRESENT_OK);
      CHECK(list.count == 3);
      CHECK(list.allocation[0] == 0x1000);
      CHECK(list.allocation[1] == 0);
      CHECK(list.allocation[2] == 0x3000);
   }

   /* 开关关：一笔都不交 */
   {
      mpo::PresentPlane plane = { true, true, 0x1000, 0, 0 };
      CHECK(mpo::BuildPresentList(false, &plane, 1).reject == mpo::PRESENT_OFF_SWITCH);
   }

   /* 平面数 0、超过 8 */
   {
      mpo::PresentPlane plane = { true, true, 0x1000, 0, 0 };
      CHECK(mpo::BuildPresentList(true, &plane, 0).reject == mpo::PRESENT_BAD_COUNT);
      CHECK(mpo::BuildPresentList(true, &plane, mpo::MAX_PLANES + 1).reject ==
            mpo::PRESENT_BAD_COUNT);
   }

   /* 平面数为正、平面表为空 */
   CHECK(mpo::BuildPresentList(true, NULL, 2).reject == mpo::PRESENT_NULL_PLANES);

   /* 开着的平面没有分配句柄：整次拒绝 */
   {
      mpo::PresentPlane planes[2] = {
         { true, true, 0x1000, 0, 0 },
         { true, false, 0, 0, 1 },
      };
      CHECK(mpo::BuildPresentList(true, planes, 2).reject ==
            mpo::PRESENT_PLANE_NO_ALLOC);
   }

   /* 关着的平面没有分配句柄不算错 */
   {
      mpo::PresentPlane planes[2] = {
         { true, true, 0x1000, 0, 0 },
         { false, false, 0, 0, 1 },
      };
      CHECK(mpo::BuildPresentList(true, planes, 2).reject == mpo::PRESENT_OK);
   }

   /* 子资源号不是 0：本驱动一个资源一个分配 */
   {
      mpo::PresentPlane plane = { true, true, 0x1000, 1, 0 };
      CHECK(mpo::BuildPresentList(true, &plane, 1).reject ==
            mpo::PRESENT_BAD_SUBRESOURCE);
   }

   /* dwm 只换叠加层：平面表一项、层号 1、开着。开发板实测（dwm 的用户态日志）：
    * PresentPlaneCount=1，plane 0 (layer 1) Enabled=1 hAllocation=0x40006440
    * SubResourceIndex=0，VidPnSourceId=1。层号不判：照平面表的次序交一个分配，
    * 标出层号与下标不同 */
   {
      mpo::PresentPlane plane = { true, true, 0x40006440, 0, 1 };
      const mpo::PresentList list = mpo::BuildPresentList(true, &plane, 1);

      CHECK(list.reject == mpo::PRESENT_OK);
      CHECK(list.count == 1);
      CHECK(list.allocation[0] == 0x40006440);
      CHECK(list.sub_resource[0] == 0);
      CHECK(list.layer_order_differs);
   }

   /* dwm 把应用缓冲放上叠加层的第一帧：两项，层 0 关着、层 1 开着。开发板实测（dwm 的
    * 事件记录 OVERLAY_PRESENT cPlanes=2：PlaneIndex=0 Enabled=0 hResource=0x0，PlaneIndex=1
    * Enabled=1；内核同一笔翻页 layer 0 enabled 0、layer 1 enabled 1）。这一帧的分配句柄
    * 没有日志，用同一次运行下一帧的值。层号与下标相同，不标 */
   {
      mpo::PresentPlane planes[2] = {
         { false, false, 0, 0, 0 },
         { true, true, 0x40006440, 0, 1 },
      };
      const mpo::PresentList list = mpo::BuildPresentList(true, planes, 2);

      CHECK(list.reject == mpo::PRESENT_OK);
      CHECK(list.count == 2);
      CHECK(list.allocation[0] == 0);
      CHECK(list.allocation[1] == 0x40006440);
      CHECK(!list.layer_order_differs);
   }

   /* 平面表不按层号排（两层对调）：分配照平面表的次序交，不重排 */
   {
      mpo::PresentPlane planes[2] = {
         { true, true, 0x1000, 0, 1 },
         { true, true, 0x2000, 0, 0 },
      };
      const mpo::PresentList list = mpo::BuildPresentList(true, planes, 2);

      CHECK(list.reject == mpo::PRESENT_OK);
      CHECK(list.allocation[0] == 0x1000);
      CHECK(list.allocation[1] == 0x2000);
      CHECK(list.layer_order_differs);
   }

   /* 只提层 2：同样放行 */
   {
      mpo::PresentPlane plane = { true, true, 0x3000, 0, 2 };
      const mpo::PresentList list = mpo::BuildPresentList(true, &plane, 1);

      CHECK(list.reject == mpo::PRESENT_OK);
      CHECK(list.allocation[0] == 0x3000);
      CHECK(list.layer_order_differs);
   }

   /* 关着的平面层号与下标不同不标：它不交分配 */
   {
      mpo::PresentPlane planes[2] = {
         { true, true, 0x1000, 0, 0 },
         { false, false, 0, 0, 0 },
      };
      const mpo::PresentList list = mpo::BuildPresentList(true, planes, 2);

      CHECK(list.reject == mpo::PRESENT_OK);
      CHECK(!list.layer_order_differs);
   }

   /* 层号与下标不同时，其余判据照旧：没有分配句柄、子资源非 0 仍整次拒绝 */
   {
      mpo::PresentPlane plane = { true, false, 0, 0, 1 };
      CHECK(mpo::BuildPresentList(true, &plane, 1).reject == mpo::PRESENT_PLANE_NO_ALLOC);
   }
   {
      mpo::PresentPlane plane = { true, true, 0x1000, 1, 1 };
      CHECK(mpo::BuildPresentList(true, &plane, 1).reject == mpo::PRESENT_BAD_SUBRESOURCE);
   }

   /* 颜色空间：RGB 平面写 0（全范围 G22 P709），YCbCrFlags 对它无效 */
   {
      mpo::PresentPlane plane = {};

      plane.enabled = true;
      plane.has_allocation = true;
      plane.allocation = 0x1000;
      plane.format = mpo::DXGI_FMT_B8G8R8A8_UNORM;
      plane.ycbcr_flags = 1;
      {
         const mpo::PresentList list = mpo::BuildPresentList(true, &plane, 1);

         CHECK(list.reject == mpo::PRESENT_OK);
         CHECK(list.color_space[0] == 0);
      }
   }

   /* NV12 按 YCbCrFlags 换算：限幅 BT.709 → 8、限幅 BT.601 → 6、全幅 BT.709 →
    * 9、全幅 BT.601 → 7 */
   {
      mpo::PresentPlane plane = {};

      plane.enabled = true;
      plane.has_allocation = true;
      plane.allocation = 0x1000;
      plane.format = mpo::DXGI_FMT_NV12;
      plane.ycbcr_flags = 3;
      CHECK(mpo::BuildPresentList(true, &plane, 1).color_space[0] == 8);
      plane.ycbcr_flags = 1;
      CHECK(mpo::BuildPresentList(true, &plane, 1).color_space[0] == 6);
      plane.ycbcr_flags = 2;
      CHECK(mpo::BuildPresentList(true, &plane, 1).color_space[0] == 9);
      plane.ycbcr_flags = 0;
      CHECK(mpo::BuildPresentList(true, &plane, 1).color_space[0] == 7);
      /* YUY2 同一个换算 */
      plane.format = mpo::DXGI_FMT_YUY2;
      plane.ycbcr_flags = 3;
      CHECK(mpo::BuildPresentList(true, &plane, 1).color_space[0] == 8);
   }

   /* YCbCrFlags 带 xvYCC：换不出颜色空间，整次拒绝（不发一笔） */
   {
      mpo::PresentPlane planes[2] = {
         { true, true, 0x1000, 0, 0, mpo::DXGI_FMT_B8G8R8A8_UNORM, 0, false, 0 },
         { true, true, 0x2000, 0, 1, mpo::DXGI_FMT_NV12, 4, false, 0 },
      };
      const mpo::PresentList list = mpo::BuildPresentList(true, planes, 2);

      CHECK(list.reject == mpo::PRESENT_YCBCR_FLAGS);
      CHECK(list.count == 0);
      /* 拒绝时调用点一笔都不交，清单里的分配不使用 */
   }

   /* 1.4 的平面给了颜色空间：原样用，不按 YCbCrFlags 换算、也不因 xvYCC 拒绝 */
   {
      mpo::PresentPlane plane = {};

      plane.enabled = true;
      plane.has_allocation = true;
      plane.allocation = 0x1000;
      plane.format = mpo::DXGI_FMT_NV12;
      plane.ycbcr_flags = 7;
      plane.color_space_given = true;
      plane.color_space = 13;
      {
         const mpo::PresentList list = mpo::BuildPresentList(true, &plane, 1);

         CHECK(list.reject == mpo::PRESENT_OK);
         CHECK(list.color_space[0] == 13);
      }
   }

   /* 没开着的平面不换算颜色空间，写 0 */
   {
      mpo::PresentPlane plane = {};

      plane.enabled = false;
      plane.format = mpo::DXGI_FMT_NV12;
      plane.ycbcr_flags = 4;
      {
         const mpo::PresentList list = mpo::BuildPresentList(true, &plane, 1);

         CHECK(list.reject == mpo::PRESENT_OK);
         CHECK(list.color_space[0] == 0);
      }
   }

   /* 每个拒绝原因都有英文名字（日志用） */
   CHECK(mpo::PresentRejectName(mpo::PRESENT_OFF_SWITCH) != NULL);
   CHECK(mpo::PresentRejectName(mpo::PRESENT_BAD_COUNT) != NULL);
   CHECK(mpo::PresentRejectName(mpo::PRESENT_NULL_PLANES) != NULL);
   CHECK(mpo::PresentRejectName(mpo::PRESENT_PLANE_NO_ALLOC) != NULL);
   CHECK(mpo::PresentRejectName(mpo::PRESENT_BAD_SUBRESOURCE) != NULL);
   CHECK(mpo::PresentRejectName(mpo::PRESENT_YCBCR_FLAGS) != NULL);
}

/* ---- 8. 核对调用本身的 NTSTATUS ----------------------------------------- */

static void
test_check_nt(void)
{
   /* 两个列出来的码与成功：短名逐项核对，供日志行照原值写出名字
    * [SDK: shared/ntstatus.h 的 STATUS_INVALID_HANDLE、STATUS_INVALID_PARAMETER] */
   CHECK(mpo::KMT_STATUS_INVALID_HANDLE == 0xC0000008ul);
   CHECK(mpo::KMT_STATUS_INVALID_PARAMETER == 0xC000000Dul);
   CHECK(strcmp(mpo::CheckNtName(0), "ok") == 0);
   CHECK(strcmp(mpo::CheckNtName(0xC0000008ul), "STATUS_INVALID_HANDLE") == 0);
   CHECK(strcmp(mpo::CheckNtName(0xC000000Dul), "STATUS_INVALID_PARAMETER") == 0);

   /* 其余码一律写 unknown status：没有列出的码不猜名字 */
   CHECK(strcmp(mpo::CheckNtName(0x80000005ul), "unknown status") == 0);
   CHECK(strcmp(mpo::CheckNtName(0xFFFFFFFFul), "unknown status") == 0);

   /* 提示句：每次都给一句非空的话；句柄类的提示要说出\"现建的设备\"与\"分配句柄\"
    * 两件事（那正是 A3.5 上板要读的两个可能原因），字段类的提示要说出属性与平面数 */
   CHECK(mpo::CheckNtHint(0) != NULL && mpo::CheckNtHint(0)[0] != '\0');
   CHECK(mpo::CheckNtHint(0xC0000008ul) != NULL);
   CHECK(strstr(mpo::CheckNtHint(0xC0000008ul), "KMT device") != NULL);
   CHECK(strstr(mpo::CheckNtHint(0xC0000008ul), "allocation handle") != NULL);
   CHECK(mpo::CheckNtHint(0xC000000Dul) != NULL);
   CHECK(strstr(mpo::CheckNtHint(0xC000000Dul), "plane count") != NULL);
   CHECK(mpo::CheckNtHint(0xFFFFFFFFul) != NULL);
   CHECK(mpo::CheckNtHint(0xFFFFFFFFul)[0] != '\0');
}

int
main(void)
{
   test_switch();
   test_caps();
   test_overlay_format();
   test_plane_conversion();
   test_check();
   test_overlay_color_space();
   test_ycbcr_flags();
   test_present_list();
   test_check_nt();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_mpo_present: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("d3d10umd_mpo_present: all passed\n");
   return 0;
}
