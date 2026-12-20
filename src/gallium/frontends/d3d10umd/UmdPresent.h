/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdPresent.h --
 *    职责：DXGI 表与应答、直接翻转、呈现路线、Present1 核对与呈现时长转发。
 */
#pragma once

#ifndef D3D10UMD_UMD_PRESENT_H
#define D3D10UMD_UMD_PRESENT_H

#include <stdint.h>

#include "AfbcPrimary.h"
#include "UmdDeny.h"

namespace d3d10umd_policy {

/* ---- DXGI 基础函数表的版本（DxgiFns.cpp / Device.cpp 调用，
 *      文件头第十节） -------------------------------------------------------- */

/* WDK 判版本宏用到的常量，写死避免单测要 WDK 头（DxgiFns.cpp 用 static_assert
 * 对齐 WDK 头，做法同 DDI_MISC_*）：
 *   VISTA_GOLD_PRODUCT_VER = 6000 [SDK: um/d3d10umddi.h]
 *   DXGI_RESOLVE_SHARED_RESOURCE = 9 [SDK: um/d3d10umddi.h]
 *   D3D10_DDI_MAJOR_VERSION = 10 [SDK: um/d3d10umddi.h]
 *   D3D11_DDI_MAJOR_VERSION = 11 [SDK: um/d3d10umddi.h]
 *   D3D11_1_DDI_MINOR_VERSION_RC = 14 [SDK: um/d3d10umddi.h]
 *   WDDM 1.3 的接口值 = (11 << 16) | 16 [SDK: um/d3d10umddi.h]
 * 16 位抽取宏：接口高 16 位 = major、低 16 位 = minor；Version 低 16 位 =
 * 运行时产品版本（开发板实测 dwm 为 0x177a）[SDK: um/d3dumddi.h] */
static const unsigned DXGI_MAJOR_D3D10 = 10;
static const unsigned DXGI_MAJOR_D3D11 = 11;
static const unsigned DXGI_MIN_VERSLOW_1_1_10X = 6000 + 9;  /* VISTA_GOLD | RESOLVE_SHARED */
static const unsigned DXGI_MIN_VERSLOW_1_1_11X = 9;
static const unsigned DXGI_MIN_MINOR_1_2 = 14;              /* D3D11_1_DDI_MINOR_VERSION_RC */
static const unsigned DXGI_MIN_INTERFACE_1_3 = 0x000b0010u; /* WDDM 1.3 起的接口 */
static const unsigned DXGI_MIN_INTERFACE_1_4 = 0x000b0020u; /* WDDM 2.0 起的接口 */
static const unsigned DXGI_MIN_INTERFACE_1_5 = 0x000b0022u; /* WDDM 2.1 起的接口（minor 34） */
static const unsigned DXGI_INTERFACE_WDDM2_2 = 0x000b0023u; /* WDDM 2.2 的接口（minor 35） */
static const unsigned DXGI_MIN_BUILD_1_6_1 = 5;            /* 2.2 接口上 Version 高 16 位的门槛 */

/* 六张 DXGI 基础函数表（dxgiddi.h 的结构体与项数）：
 *   1.0 DXGI_DDI_BASE_FUNCTIONS 7 项 [SDK: um/dxgiddi.h]
 *   1.1 +pfnResolveSharedResource，8 项 [SDK: um/dxgiddi.h]
 *   1.2 +Blt1 / 让出与收回 / 多平面叠加四槽，15 项 [SDK: um/dxgiddi.h]
 *   1.3 +Present1 / CheckPresentDurationSupport，18 项 [SDK: um/dxgiddi.h]
 *   1.4 +TrimResidencySet / 叠加颜色空间核对 / PresentMultiplaneOverlay1，
 *       21 项 [SDK: um/dxgiddi.h]
 *   1.5 让出槽换成 OfferResources1，尾部加 ReclaimResources1，22 项
 *       [SDK: um/dxgiddi.h]
 *   1.6.1 与 1.5 同为 22 项、次序相同，Present1 与 PresentMultiplaneOverlay1 的
 *       参数换成带旋转提示的 1.6.1 结构 [SDK: um/dxgiddi.h]
 * 1.3 起第 13～16 项是 GroupCaps、Reserved1、PresentMultiplaneOverlay、Reserved2，
 * 与 1.2 表同位置的 FilterRange、CheckSupport 不同，各版按自己的类型整表填。
 * 枚举值当等级用（1.6.1 > 1.5 > 1.4 > …），可比较。 */
enum DxgiTableVersion {
   DXGI_TABLE_1_0 = 0,
   DXGI_TABLE_1_1,
   DXGI_TABLE_1_2,
   DXGI_TABLE_1_3,
   DXGI_TABLE_1_4,
   DXGI_TABLE_1_5,
   DXGI_TABLE_1_6_1,
};

static const unsigned DXGI_TABLE_ITEMS_1_0 = 7;
static const unsigned DXGI_TABLE_ITEMS_1_1 = 8;
static const unsigned DXGI_TABLE_ITEMS_1_2 = 15;
static const unsigned DXGI_TABLE_ITEMS_1_3 = 18;
static const unsigned DXGI_TABLE_ITEMS_1_4 = 21;
static const unsigned DXGI_TABLE_ITEMS_1_5 = 22;
static const unsigned DXGI_TABLE_ITEMS_1_6_1 = 22;

/* D3D10DDIARG_CREATEDEVICE 的 Interface / Version → 运行时给了哪一版 DXGI 表，
 * 即 IS_DXGI1_6_1 → 1.6.1，否则 IS_DXGI1_5 → 1.5，否则 IS_DXGI1_4 → 1.4，否则
 * IS_DXGI1_3 → 1.3，否则
 * IS_DXGI1_2 → 1.2，否则 IS_DXGI1_1 → 1.1，否则 1.0（取判真的最高一版；判据
 * 是 WDK 宏的原文 [SDK: um/d3d10umddi.h]）：
 *   1.1：10.x 接口看 Version 低 16 位 ≥ 6009；11.x ≥ 9；major > 11 一直真
 *   1.2：接口 11 且 minor ≥ 14（11.1 RC 起），或 major > 11。本驱动报告的
 *        11.x 接口中，0x000b000a、0x000b000b 按 Version 判 1.1 或 1.0，
 *        0x000b000f（D3D11.1）判 1.2；0x000b0010 及以上的 WDDM 接口也满足
 *        这一条，但先由下面三条判为 1.3～1.5（缺省 2.6 接口为 1.5）
 *   1.3：Interface ≥ 0x000b0010（WDDM 1.3 起的接口）
 *   1.4：Interface ≥ 0x000b0020（WDDM 2.0 的接口，minor 32）
 *   1.5：Interface ≥ 0x000b0022（WDDM 2.1 的接口，minor 34）
 *   1.6.1：Interface > 0x000b0023（WDDM 2.2 的接口），或等于它且 Version 高 16 位
 *        ≥ 5 [SDK: um/d3d10umddi.h]；缺省 2.6 接口（0x000b0027）为 1.6.1
 * constexpr：DxgiFns.cpp 的 static_assert 要在编译期调它。 */
constexpr DxgiTableVersion
DxgiTableFor(unsigned interface32, unsigned version32)
{
   if (interface32 > DXGI_INTERFACE_WDDM2_2 ||
       (interface32 == DXGI_INTERFACE_WDDM2_2 &&
        (unsigned short)(version32 >> 16) >= DXGI_MIN_BUILD_1_6_1))
      return DXGI_TABLE_1_6_1;
   if (interface32 >= DXGI_MIN_INTERFACE_1_5)
      return DXGI_TABLE_1_5;
   if (interface32 >= DXGI_MIN_INTERFACE_1_4)
      return DXGI_TABLE_1_4;
   if (interface32 >= DXGI_MIN_INTERFACE_1_3)
      return DXGI_TABLE_1_3;

   const unsigned major = (unsigned short)(interface32 >> 16);
   const unsigned minor = (unsigned short)(interface32 & 0xffffu);
   if ((major == DXGI_MAJOR_D3D11 && minor >= DXGI_MIN_MINOR_1_2) ||
       major > DXGI_MAJOR_D3D11)
      return DXGI_TABLE_1_2;

   const unsigned verslow = version32 & 0xffffu;
   if ((major == DXGI_MAJOR_D3D10 && verslow >= DXGI_MIN_VERSLOW_1_1_10X) ||
       (major == DXGI_MAJOR_D3D11 && verslow >= DXGI_MIN_VERSLOW_1_1_11X) ||
       major > DXGI_MAJOR_D3D11)
      return DXGI_TABLE_1_1;

   return DXGI_TABLE_1_0;
}

/* 日志行的表版本串（DxgiFns.cpp 的 FillDxgiBaseFunctions 与呈现日志用），以版本号
 * 开头。 */
inline const char *
DxgiTableName(DxgiTableVersion v)
{
   switch (v) {
   case DXGI_TABLE_1_0: return "1.0";
   case DXGI_TABLE_1_1: return "1.1 (pfnResolveSharedResource filled)";
   case DXGI_TABLE_1_2: return "1.2 (Blt1, offer/reclaim, multiplane overlay entries)";
   case DXGI_TABLE_1_3: return "1.3 (1.2 entries + overlay group caps, Present1, CheckPresentDurationSupport)";
   case DXGI_TABLE_1_4: return "1.4 (1.3 entries + TrimResidencySet/overlay color space check/PresentMultiplaneOverlay1)";
   case DXGI_TABLE_1_5: return "1.5 (1.4 entries + OfferResources1/ReclaimResources1)";
   case DXGI_TABLE_1_6_1: return "1.6.1 (1.5 entries, Present1/PresentMultiplaneOverlay1 with rotation hints)";
   }
   return "?";
}

/* ---- 让出与收回没有资源级路径时的应答（DxgiFns.cpp 调用） ------ */

/* DXGI 1.2 的资源级让出与收回（pfnOfferResources / pfnReclaimResources）在
 * panfrost 没编入的构建与软件屏没有资源级入口，先收下不动内容：返回 S_OK，收回
 * 的 pDiscarded 逐个 FALSE（FALSE = 内容完好，运行时不会把资源当失效重建）。
 * 这条路径的应答抽成纯函数，DxgiFns.cpp 的 _OfferResources / _ReclaimResources
 * 照它回（PC 单测第 20 节）；回执值写死避免单测要 WDK 头，与真实宏同判在
 * DxgiFns.cpp 用 static_assert（做法同判版常量）：S_OK = 0 [SDK: shared/winerror.h]、E_INVALIDARG =
 * 0x80070057 [SDK: shared/winerror.h]。 */
static const long DXGI_REPLY_S_OK = 0;
static const long DXGI_REPLY_E_INVALIDARG = (long)0x80070057;

/* 参数指针（DXGI_DDI_ARG_OFFERRESOURCES / _RECLAIMRESOURCES）给没给 → 回执。
 * 给了就是收下：这条路径没有资源级让出，分配的内容不动。 */
constexpr long
DxgiOfferReclaimReplyFor(bool has_arg)
{
   return has_arg ? DXGI_REPLY_S_OK : DXGI_REPLY_E_INVALIDARG;
}

/* 收回的第 i 项 pDiscarded：没让出过就没有内容被丢弃，恒 FALSE。i 超出
 * Resources 不该发生（运行时按 Resources 的个数给数组），真发生也是 FALSE。 */
constexpr bool
DxgiReclaimDiscardedFor(unsigned index, unsigned resources)
{
   (void)index;
   (void)resources;
   return false;
}

/* ---- 11.1 光栅状态的强制采样数（Rasterizer.cpp 与 OutputMerger.cpp 调用，
 *      文件头第十一节） --------------------------------------------------- */

/* D3D11_1_DDI_RASTERIZER_DESC.ForcedSampleCount 的收与拒
 * [SDK: um/d3d10umddi.h]。合法值按功能规范 3.5.6.1 节是 0、1、4、8、16
 * [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:1197-1199]；
 * 2 不在其中，WARP 对 2 同样返回 0x80070057（rk3588gpu-win/docs/d3d11/validation/probe-fl/
 * reference.md）。软件屏没有 panfrost 的私有入口，大于 1 的取值做不出与目标
 * 无关的光栅化，在那里拒绝；1 在软件屏上收下（软件屏只有单采样目标与无附件
 * 帧缓冲，1 与 0 结果相同）。 */
enum ForcedSampleCountVerdict {
   FSC_ACCEPT = 0,        /* 0：不强制，10.x 的行为 */
   FSC_ACCEPT_FORCED,     /* 1、4、8、16：按该采样数的标准图样光栅化，取值记在状态上 */
   FSC_REJECT,            /* 其它值（含 2），或软件屏上大于 1：调用点拒绝并记值 */
};

constexpr ForcedSampleCountVerdict
ForcedSampleCountVerdictFor(unsigned forced_sample_count, bool software_screen)
{
   if (forced_sample_count == 0)
      return FSC_ACCEPT;
   if (forced_sample_count == 1)
      return FSC_ACCEPT_FORCED;
   if (software_screen)
      return FSC_REJECT;
   if (forced_sample_count == 4 || forced_sample_count == 8 ||
       forced_sample_count == 16)
      return FSC_ACCEPT_FORCED;
   return FSC_REJECT;
}

/* 强制采样数与深度模板状态的组合判定（Rasterizer.cpp 与
 * OutputMerger.cpp 调用）。D3D11.1 规定 ForcedSampleCount 不为 0 时不能绑深度
 * 模板视图、不能开深度测试 [网页: https://learn.microsoft.com/en-us/windows/win32/api/d3d11_1/ns-d3d11_1-d3d11_rasterizer_desc1]；
 * 运行时不挡应用，驱动照画，调用点每进程写一行。
 *
 * depth_test_enabled 由调用点按 D3D 深度模板状态给（State.h 的
 * DepthStencilState::test_enabled：开了深度测试或模板测试）；模板测试同样按采样
 * 执行，同属这个组合。深度或模板测试开着本身就计入这个组合，与是否绑深度模板
 * 视图无关；日志两项分别记。 */
constexpr bool
ForceSampleCountDepthConflictFor(unsigned forced_sample_count, bool dsv_bound,
                                 bool depth_test_enabled)
{
   if (forced_sample_count == 0)
      return false;
   return dsv_bound || depth_test_enabled;
}

/* ---- 深度模板状态的变体（OutputMerger.cpp 的 BindDepthStencilState 调用） ---- */

/* D3D11_DDI_CREATEDEPTHSTENCILVIEW_FLAG 的两位 [SDK: um/d3d10umddi.h]，
 * 写死避免单测要 WDK 头（OutputMerger.cpp 用 static_assert 对齐）。 */
static const unsigned DSV_READ_ONLY_DEPTH = 0x1u;
static const unsigned DSV_READ_ONLY_STENCIL = 0x2u;

/* 同一份 D3D 深度模板状态按当前深度模板视图改出的变体，按位编号：
 *   DSA_STRIP_DEPTH       关深度测试与深度写：没绑深度模板视图。gallium 驱动不一定
 *                         自己屏蔽（panfrost 照样把比较函数写进绘制描述符），D3D
 *                         规定没绑 DSV 时深度测试不起作用。
 *   DSA_STRIP_STENCIL     关模板：没绑 DSV，或 DSV 的格式没有模板分量。
 *   DSA_DEPTH_READ_ONLY   深度照测、不写：DSV 带 READ_ONLY_DEPTH。
 *   DSA_STENCIL_READ_ONLY 模板照测、不写：DSV 带 READ_ONLY_STENCIL 且格式有模板。
 * 只读 DSV 是 11_0 起的必备功能（d3d10umddi.h 的 D3D11_DDI_CREATE_DSV_FLAG）：同一
 * 深度面既作深度附件又作着色器资源时，只读的面不能被写。没绑 DSV 时只读标志不
 * 适用（变体已关掉深度与模板）。 */
enum DsaVariantBit {
   DSA_STRIP_DEPTH = 0x1u,
   DSA_STRIP_STENCIL = 0x2u,
   DSA_DEPTH_READ_ONLY = 0x4u,
   DSA_STENCIL_READ_ONLY = 0x8u,
   DSA_VARIANT_COUNT = 0x10u,
};

constexpr unsigned
DsaVariantFor(bool zs_bound, bool zs_has_stencil, unsigned dsv_read_only)
{
   return !zs_bound ? (unsigned)(DSA_STRIP_DEPTH | DSA_STRIP_STENCIL)
                    : ((zs_has_stencil ? 0u : (unsigned)DSA_STRIP_STENCIL) |
                       ((dsv_read_only & DSV_READ_ONLY_DEPTH)
                           ? (unsigned)DSA_DEPTH_READ_ONLY : 0u) |
                       (zs_has_stencil && (dsv_read_only & DSV_READ_ONLY_STENCIL)
                           ? (unsigned)DSA_STENCIL_READ_ONLY : 0u));
}

/* 3D 管线等级是不是 11_0 或 11_1（数值与 D3D11DDI_3DPIPELINELEVEL_* 相同）。
 * 9_x 与 12_x 的枚举值比 11_0 大，逐值判断，不比较大小。只绑可读写资源的绘制
 * 从 11_0 起才有，软件屏的无附件判定（SoftwareRasterRejectFor）按它决定。 */
constexpr bool
Is11PipelineLevel(unsigned level)
{
   return level == 2u || level == 3u;
}

/* 绑哪一份光栅 CSO：true = multisample = 1 的变体。
 *
 * 帧缓冲采样数大于 1 时用多重采样变体（MSAA 目标上三角形恒按多重采样光栅化）。
 * 强制采样数大于 1 时也用它：panfrost 的绘制描述符只在 multisample 为 1 时打开
 * multisample_enable、取应用的采样掩码（pan_csf.c 的绘制标志），否则把
 * sample_mask 填成 0xFFFF。功能规范 3.5.6.2 节要求强制采样数大于 0 时按
 * SampleMask 决定是否调用着色器、写哪些输出采样
 * [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:1225-1229]，
 * 所以 1 配多重采样目标同样用多重采样变体（帧缓冲采样数大于 1 那一条已覆盖）。
 * 1 配单采样目标与只绑可读写资源（无附件帧缓冲 1 个采样）时用另一份：
 * 单采样输出只有一个采样，与 0 同判，dwm 送 1 时命令流不变。
 * 强制采样数本身经 panfrost_rasterizer_set_force_samples 记在两个变体上，不由
 * 这里决定。 */
constexpr bool
RasterizerUsesMultisampleVariant(unsigned forced_sample_count,
                                 unsigned framebuffer_samples)
{
   return forced_sample_count > 1 || framebuffer_samples > 1;
}

/* 无附件帧缓冲（只绑可读写资源、不绑渲染目标与深度模板视图）的采样数。
 * gallium 的 pipe_framebuffer_state.samples 就是无附件帧缓冲的光栅化采样数
 *（p_state.h 的注释；util_framebuffer_get_num_samples 在无附件时取它）。功能规范
 * 3.5.6.4 节：只绑可读写资源时的光栅化采样数来自 ForcedSampleCount，0 与 1 相同，
 * 都是单采样 [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:1262-1273]。
 * 这里只收建状态时已收下的取值（0、1、4、8、16）。 */
constexpr unsigned
NoAttachmentSamplesFor(unsigned forced_sample_count)
{
   return forced_sample_count > 1 ? forced_sample_count : 1u;
}

/* 无附件帧缓冲的宽高（宽与高相同）：该等级的最大渲染目标尺寸。
 * 无附件时 util_framebuffer_min_size 取到 0×0，片元任务没有范围可画；宽高只把
 * 视口截在这个范围内，片元任务的范围由视口与剪刀决定，取大不增加片元开销。
 * 各等级同一形态：非零宽高、1 层、采样数取 NoAttachmentSamplesFor，驱动不另作
 * 0×0 的特例。取值：
 *   11_0、11_1、12_0、12_1：16384 = D3D11_REQ_RENDER_TO_BUFFER_WINDOW_WIDTH
 *     [SDK: um/d3d11.h]；
 *   10_0、10_1：8192 = D3D10_REQ_RENDER_TO_BUFFER_WINDOW_WIDTH [SDK: um/d3d10.h]；
 *   9_1、9_2：2048、9_3：4096 = D3D_FL9_1 / D3D_FL9_3_REQ_TEXTURE2D_U_OR_V_DIMENSION
 *     [SDK: um/d3dcommon.h]；
 *   表外值按 10_x 的 8192（本驱动建设备时不会给出表外等级）。
 * 等级的枚举值见 Extract3DPipelineLevel。 */
constexpr unsigned
NoAttachmentFramebufferExtentFor(unsigned pipeline_level)
{
   return pipeline_level == 2u || pipeline_level == 3u ||
                pipeline_level == 7u || pipeline_level == 8u
             ? 16384u
          : pipeline_level == 4u || pipeline_level == 5u ? 2048u
          : pipeline_level == 6u                         ? 4096u
                                                         : 8192u;
}

/* 软件屏上做不到的两种光栅化，结论只用于写日志。
 * 无附件：不绑渲染目标与深度模板，并且这次调用绑了至少一个可读写资源。
 * 软件光栅的片元执行器不写覆盖系统值，读 SV_Coverage 得到 0。
 * 只解开渲染目标（可读写资源也是空）不是这一结果。
 * 多重采样：softpipe 的 is_format_supported 在 sample_count 大于 1 时直接
 * 返回 false，建资源已返回 E_OUTOFMEMORY；绑定入口再遇到时写采样数。两者同时
 * 成立时先报多重采样。panfrost 屏不报。
 * 两种结论都不回错误：SetRenderTargets 属于不允许报错的绑定入口，在其中调
 * pfnSetErrorCb 会被运行时判为致命错误而丢设备
 *（windows-driver-docs-pr/display/handling-errors.md 的 NoErrors 一类）。 */
enum SoftwareRasterReject {
   SW_RASTER_OK = 0,
   SW_RASTER_NO_ATTACHMENT = 1,
   SW_RASTER_MULTISAMPLE = 2,
};

constexpr SoftwareRasterReject
SoftwareRasterRejectFor(bool software_screen, bool level_11,
                        unsigned color_targets, bool depth_stencil_bound,
                        unsigned sample_count, bool uav_bound)
{
   if (!software_screen)
      return SW_RASTER_OK;
   if (sample_count > 1)
      return SW_RASTER_MULTISAMPLE;
   if (level_11 && color_targets == 0 && !depth_stencil_bound && uav_bound)
      return SW_RASTER_NO_ATTACHMENT;
   return SW_RASTER_OK;
}

/* ---- 直接翻转的用户态询问（Resource.cpp 的
 *      CheckDirectFlipSupport11_1 调用，文件头第十三节） ------------------ */

/* d3d10umddi.h 的位值，写死避免单测要 WDK 头（Resource.cpp / DxgiFns.cpp 用
 * static_assert 对齐）。第五节的 flip 模型判据与本节的可显示判据共用。 */
static const unsigned DDI_MISC_SHARED = 0x00000002u;              /* D3D10_DDI_RESOURCE_MISC_SHARED */
static const unsigned DDI_MISC_DISPLAYABLE_SURFACE = 0x00020000u; /* D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE */
static const unsigned DDI_BIND_PRESENT = 0x00000080u;             /* D3D10_DDI_BIND_PRESENT */
static const unsigned DDI_PRIMARY_INDIRECT = 0x00000008u;         /* DXGI_DDI_PRIMARY_INDIRECT */

/* 查问标志 D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE（立即翻页，不跟垂直同步）
 * [SDK: um/d3d10umddi.h] */
static const unsigned DDI_CHECK_DIRECT_FLIP_IMMEDIATE = PAN_WDDM_DFLIP_CHECK_IMMEDIATE;

/* 可显示表面：MISC_SHARED 与 MISC_DISPLAYABLE_SURFACE 都带（翻页模型 / 合成
 * 交换链的缓冲，第五节）。 */
inline bool
IsDisplayableResource(unsigned misc_flags)
{
   return (misc_flags & (DDI_MISC_SHARED | DDI_MISC_DISPLAYABLE_SURFACE)) ==
          (DDI_MISC_SHARED | DDI_MISC_DISPLAYABLE_SURFACE);
}

/* 写它的提交要把分配填进 WrittenPrimaries 的资源：带 MISC_DISPLAYABLE_SURFACE，
 * 且分配建立时置了 D3DDDI_ALLOCATIONINFO2.Flags.Primary。运行时对建成翻页模型
 * （FlipEx）交换链缓冲或主表面的资源给这一位，D3D11 的用户态驱动据此判定，每次写
 * 这块表面的提交都把它的分配填进去 [SDK: um/d3dumddi.h 的
 * D3DDDICB_SUBMITCOMMAND.WrittenPrimaries 一节]。与上面的 IsDisplayableResource
 * 不同，不要求 MISC_SHARED。
 * 第二个条件来自系统的核对：dxgmms2 的 VIDMM_GLOBAL::VidMmReferenceWrittenPrimaries
 * 逐项查 WrittenPrimaries，句柄必须是提交设备自己的分配，且分配带系统的主表面
 * 内部位（Primary / ManagedPrimary，由建分配时的 Flags.Primary 而来）；不带的整次
 * 提交返回 STATUS_INVALID_PARAMETER（rk3588gpu-win/docs/external/dxgkrnl/displayable.md）。
 * 间接呈现的主表面（DXGI_DDI_PRIMARY_INDIRECT，dwm 为投屏等间接显示器合成用的
 * 交换链缓冲）带可显示位，但本驱动不给它置 Primary（SharedAllocPlanFromScanout），
 * 所以不填：开发板实测填了之后 dwm 写这三块缓冲的提交全部被拒，投屏画面全黑。
 * allocation_primary 取 CreateSharedResource 实际
 * 写进 ai.Flags.Primary 的值；不经共享路径建的资源没有自建分配，传 false。 */
inline bool
IsWrittenPrimaryResource(unsigned misc_flags, bool allocation_primary)
{
   return (misc_flags & DDI_MISC_DISPLAYABLE_SURFACE) != 0 && allocation_primary;
}

/* gallium 的 PIPE_TEXTURE_2D（Resource.cpp 用 static_assert 对齐） */
static const unsigned DFLIP_TARGET_2D = PAN_WDDM_DFLIP_TARGET_2D;

/* 直接翻转询问的条件、次序与原因串是两个 Windows 前端共用的显示规则，只写在
 * pan_wddm_display.h（经 AfbcPrimary.h 包含）的 pan_wddm_dflip_check 一处：同
 * mip0 尺寸、同格式、同修饰符、同行距（rosumd 的 CheckDirectFlipSupport），另加
 * 两份都有 KMT 分配、单级单层单采样的二维纹理、格式在这种布局下能扫描、不要求
 * 立即翻页。这里只给名字空间里的别名，Resource.cpp 与单测按这些名字使用。
 *
 * 询问的两份资源的快照由 Resource.cpp 的 DirectFlipSnapshot 填：present = 句柄的
 * 驱动私有指针非空；has_allocation = Resource::hAllocation 非 0（内核按它翻页）；
 * format / mip_levels = Resource::Format / MipLevels；width / height / array_size /
 * samples / target = pipe_resource 的同名字段；modifier 与 pitch =
 * resource_get_param 的 MODIFIER 与 STRIDE（取不到时为 0）。 */
typedef struct pan_wddm_dflip_resource DirectFlipResource;
typedef enum pan_wddm_dflip_reason DirectFlipReason;
typedef struct pan_wddm_dflip_decision DirectFlipDecision;

static const DirectFlipReason DFLIP_OK = PAN_WDDM_DFLIP_OK;
static const DirectFlipReason DFLIP_NO_RESOURCE = PAN_WDDM_DFLIP_NO_RESOURCE;
static const DirectFlipReason DFLIP_NO_ALLOCATION = PAN_WDDM_DFLIP_NO_ALLOCATION;
static const DirectFlipReason DFLIP_NOT_2D = PAN_WDDM_DFLIP_NOT_2D;
static const DirectFlipReason DFLIP_MIP = PAN_WDDM_DFLIP_MIP;
static const DirectFlipReason DFLIP_ARRAY = PAN_WDDM_DFLIP_ARRAY;
static const DirectFlipReason DFLIP_SAMPLES = PAN_WDDM_DFLIP_SAMPLES;
static const DirectFlipReason DFLIP_SIZE = PAN_WDDM_DFLIP_SIZE;
static const DirectFlipReason DFLIP_FORMAT = PAN_WDDM_DFLIP_FORMAT;
static const DirectFlipReason DFLIP_MODIFIER = PAN_WDDM_DFLIP_MODIFIER;
static const DirectFlipReason DFLIP_PITCH = PAN_WDDM_DFLIP_PITCH;
static const DirectFlipReason DFLIP_NOT_SCANNABLE = PAN_WDDM_DFLIP_NOT_SCANNABLE;
static const DirectFlipReason DFLIP_IMMEDIATE = PAN_WDDM_DFLIP_IMMEDIATE;
static const DirectFlipReason DFLIP_REASON_COUNT = PAN_WDDM_DFLIP_REASON_COUNT;

/* 原因串（日志用，英文）。 */
inline const char *
DirectFlipReasonName(DirectFlipReason r)
{
   return pan_wddm_dflip_reason_name(r);
}

/* 直接翻转询问：两份资源能不能不拷贝直接翻页。 */
inline DirectFlipDecision
CheckDirectFlipSupportFor(const DirectFlipResource &app,
                          const DirectFlipResource &dwm,
                          unsigned check_flags)
{
   return pan_wddm_dflip_check(&app, &dwm, check_flags);
}

/* ---- 呈现路线 ------------------------------------- */

#define D3D10UMD_NOCOMP_SWITCH_PATH "C:\\rock5t\\rk_umd_nocomp.txt"
#define D3D10UMD_NOCOMP_SWITCH_NAME "rk_umd_nocomp.txt"
#define D3D10UMD_NOCOMP_SWITCH_ENV "RK_UMD_NOCOMP"

/* 合成交换链的回退开关：缺省关，环境变量写 "1"、适配器键 RK_UMD_NOCOMP=1
 * 或两处文件任一在即开 */
static const ProcessSwitchSpec NOCOMP_SWITCH = {
   "nocomp", D3D10UMD_NOCOMP_SWITCH_ENV, '1', D3D10UMD_NOCOMP_SWITCH_PATH,
   L"RK_UMD_NOCOMP", D3D10UMD_NOCOMP_SWITCH_NAME, false,
};

/* BitBlt 模型交换链 GPU 交帧的关闭开关：缺省开，环境变量写 "0"、适配器键
 * RK_UMD_BLTGPU=1 或两处文件任一在即关 */
#define D3D10UMD_BLTGPU_SWITCH_ENV "RK_UMD_BLTGPU"
#define D3D10UMD_BLTGPU_OFF_SWITCH_PATH "C:\\rock5t\\rk_umd_bltgpu_off.txt"
#define D3D10UMD_BLTGPU_OFF_SWITCH_NAME "rk_umd_bltgpu_off.txt"

static const ProcessSwitchSpec BLTGPU_SWITCH = {
   "bltgpu", D3D10UMD_BLTGPU_SWITCH_ENV, '0', D3D10UMD_BLTGPU_OFF_SWITCH_PATH,
   L"RK_UMD_BLTGPU", D3D10UMD_BLTGPU_OFF_SWITCH_NAME, true,
};

enum PresentRoute {
   PRESENT_ROUTE_SW_FLUSH = 0,   /* 软件档：flush_frontbuffer（不变） */
   PRESENT_ROUTE_DST_COPY,       /* hDst ≠ 0：GPU 拷到 hDst，不交 pfnPresentCb（不变） */
   PRESENT_ROUTE_GPU_COPY_CB,    /* BitBlt 后备缓冲、条件全满足：交 pfnPresentCb，内核按登记跑 GPU 拷贝 */
   PRESENT_ROUTE_FLIP_CB,        /* Flip、hDst = 0：交 pfnPresentCb，结果原样返回；条件不具备退 GDI 读回 */
   PRESENT_ROUTE_GDI_READBACK,   /* Blt、hDst = 0：GDI 读回（GPU 路线条件不满足时也落这里） */
   PRESENT_ROUTE_COMPOSE_CB,     /* Blt、hDst = 0、源是 flip 模型 / 合成交换链缓冲：交 pfnPresentCb，
                                  * 交不出去时有窗口退 GDI 读回、没窗口回错 */
   PRESENT_ROUTE_SHARED_CB,      /* 非 Flip、hDst = 0、源是共享面、pDXGIContext 不透明（DXGI 1.4 / 1.5 表）：
                                  * 交 pfnPresentCb（与合成帧同一个交帧函数），窗口与合成由运行时与
                                  * DWM 负责；回调回错就回那个错，条件不具备时按共享面返回 S_OK */
   PRESENT_ROUTE_RESOLVE_CB,     /* BitBlt 后备缓冲多采样（没有 KMT 分配句柄）、AFBC 或格式要换算：先把
                                  * 源 blit 进驱动自己的线性中转分配，再交那份分配的句柄（DxgiFns.cpp 的
                                  * PresentResolve，原因见 PresentStageCause）；解析或建中转分配失败时落
                                  * GDI 读回 */
};

/* 走中转路线（PRESENT_ROUTE_RESOLVE_CB）的原因，次序同 DecidePresentRoute 的判定次序；
 * 不走中转的帧是 NONE。只给日志与单测用，交帧怎么做只看路线。 */
enum PresentStageCause {
   PRESENT_STAGE_NONE = 0,
   PRESENT_STAGE_FORMAT,        /* 格式不在三族，按 PresentStageFormatFor 换算 */
   PRESENT_STAGE_MULTISAMPLE,   /* 多采样、没有 KMT 分配句柄：解析 */
   PRESENT_STAGE_AFBC,          /* AFBC 源：拷贝程序按线性读，先解压进线性中转 */
};

inline const char *
PresentStageCauseName(PresentStageCause c)
{
   switch (c) {
   case PRESENT_STAGE_NONE: return "none";
   case PRESENT_STAGE_FORMAT: return "format converted for the copy program";
   case PRESENT_STAGE_MULTISAMPLE: return "multisampled source resolved";
   case PRESENT_STAGE_AFBC: return "AFBC source decompressed to linear";
   }
   return "?";
}

/* 没选 GPU 交帧的原因（日志与总数行）。次序 = DecidePresentRoute 的判定次序；
 * NOT_CANDIDATE 表示这一帧根本不在该路线考虑的范围（软件档、有目的、Flip 或
 * 合成交换链的帧），不写原因日志。 */
enum PresentGpuReason {
   PRESENT_GPU_OK = 0,
   PRESENT_GPU_REASON_NOT_CANDIDATE,
   PRESENT_GPU_REASON_NOT_BLT_MODEL,
   PRESENT_GPU_REASON_NO_WINDOW,
   PRESENT_GPU_REASON_CLIENT_SIZE,
   PRESENT_GPU_REASON_FORMAT,
   PRESENT_GPU_REASON_AFBC_SOURCE,   /* 不再由选路给出：AFBC 源改走中转（PRESENT_STAGE_AFBC）。
                                      * 留着这一格，旧日志的总数行与原因名照旧对得上 */
   PRESENT_GPU_REASON_SWITCH,
   PRESENT_GPU_REASON_KIT,
   PRESENT_GPU_REASON_COUNT
};

inline const char *
PresentGpuReasonName(PresentGpuReason r)
{
   switch (r) {
   case PRESENT_GPU_OK: return "gpu copy";
   case PRESENT_GPU_REASON_NOT_CANDIDATE: return "not a candidate for the gpu copy route";
   case PRESENT_GPU_REASON_NOT_BLT_MODEL: return "not a bitblt-model back buffer";
   case PRESENT_GPU_REASON_NO_WINDOW: return "no window";
   case PRESENT_GPU_REASON_CLIENT_SIZE: return "back buffer size != client size";
   case PRESENT_GPU_REASON_FORMAT: return "format is not a B8G8R8A8/R8G8B8A8/R10G10B10A2 family";
   case PRESENT_GPU_REASON_AFBC_SOURCE: return "source is AFBC, the copy program reads linear memory";
   case PRESENT_GPU_REASON_SWITCH: return "RK_UMD_BLTGPU switch off";
   case PRESENT_GPU_REASON_KIT: return "present kit not ready";
   case PRESENT_GPU_REASON_COUNT: break;   /* 不是原因，占位让 -Wswitch 替新枚举把关 */
   }
   return "?";
}

/* 建资源时的 MiscFlags / BindFlags（DDI 值）→ 是不是 flip 模型 / 合成交换链的后备缓冲。
 * 开发板：probe 的 hwnd flip 窗口与 Edge 的合成交换链都是 0x20002 / 0xa8，BitBlt 模型
 * 0x8 / 0xa0，dwm 与开始菜单 Blt 帧的源 0x2 / 0xa8。
 * 位值常量 DDI_MISC_* / DDI_BIND_* / DDI_PRIMARY_INDIRECT 在第十三节的文件头
 * 位置（本节与那个判据共用，见上面的注释）。 */
inline bool
IsFlipModelBuffer(unsigned misc_flags, unsigned bind_flags)
{
   return (misc_flags & DDI_MISC_SHARED) != 0 && (misc_flags & DDI_MISC_DISPLAYABLE_SURFACE) != 0 &&
          (bind_flags & DDI_BIND_PRESENT) != 0;
}

/* BitBlt 模型的后备缓冲——不共享、带 BIND_PRESENT。开发板实测：应用的窗口交换链
 * 是 0x8 / 0xa0；dwm 的共享面（0x2 / 0xa8）与 flip 模型 / 合成交换链（0x20002 /
 * 0xa8）都不算。 */
inline bool
IsBltModelBuffer(unsigned misc_flags, unsigned bind_flags)
{
   return (misc_flags & DDI_MISC_SHARED) == 0 && (bind_flags & DDI_BIND_PRESENT) != 0;
}

/* GPU 交帧接的源格式（纯逻辑，进单测；系统侧取输入在 DxgiFns.cpp）。
 * gallium 的格式号写死避免单测要 gallium 头（DxgiFns.cpp 用 static_assert 对齐，
 * 同上面 DDI_MISC_* 对 WDK 头的做法）。8 位两族之外还有 R10G10B10A2_UNORM：
 * 拷贝程序的第三个变体把 10 位缩成 8 位，条件是变体建好、登记成功——登记失败时
 * d3d10umd_present_kit 返回 NULL，第 6 项条件（kit_ready）把这一帧落返回 GDI 读回。 */
static const unsigned PRESENT_GPU_FMT_R8G8B8A8_UNORM = 84u;   /* PIPE_FORMAT_R8G8B8A8_UNORM */
static const unsigned PRESENT_GPU_FMT_B8G8R8A8_UNORM = 105u;  /* PIPE_FORMAT_B8G8R8A8_UNORM */
static const unsigned PRESENT_GPU_FMT_R10G10B10A2_UNORM = 114u; /* PIPE_FORMAT_R10G10B10A2_UNORM */
static const unsigned PRESENT_GPU_FMT_R8G8B8A8_SRGB = 346u;   /* PIPE_FORMAT_R8G8B8A8_SRGB */
static const unsigned PRESENT_GPU_FMT_B8G8R8A8_SRGB = 349u;   /* PIPE_FORMAT_B8G8R8A8_SRGB */

inline bool
PresentBltGpuFormatOk(unsigned format)
{
   switch (format) {
   case PRESENT_GPU_FMT_B8G8R8A8_UNORM:
   case PRESENT_GPU_FMT_B8G8R8A8_SRGB:
   case PRESENT_GPU_FMT_R8G8B8A8_UNORM:
   case PRESENT_GPU_FMT_R8G8B8A8_SRGB:
   case PRESENT_GPU_FMT_R10G10B10A2_UNORM:
      return true;
   default:
      return false;
   }
}

/* 中转路线（PRESENT_ROUTE_RESOLVE_CB）的落点格式：源格式在三族里时就是源格式（解析与
 * AFBC 解压不换格式）；R16G16B16A16_FLOAT 换成 R10G10B10A2_UNORM——内核的 Blt 只收
 * 32 位一像素的格式（RKG_DISP_PBLT_E_FORMAT），10 位落点配 10 位目的按原字、配 8 位目的
 * 由拷贝程序的转换变体缩位（driver/dispout_calc.c 的 RkgDispCalcPBltSwap），两种目的都
 * 收；8 位落点配 10 位目的内核返回 BAD。开发板实测：HDR 开着时 dwm 的桌面复制交换链是
 * DXGI 10（FP16），复制会话的表面是 DXGI 24（R10G10B10A2）。换算是 GPU blit 的数值换算
 * （截到 0～1），不做色彩空间换算：位块呈现本来就只换格式 [推断]。
 * 其余格式返回 0（没有落点，照旧按格式不符落 GDI 读回）。纯函数。 */
static const unsigned PRESENT_GPU_FMT_R16G16B16A16_FLOAT = 56u;   /* PIPE_FORMAT_R16G16B16A16_FLOAT */
static const unsigned PRESENT_STAGE_DXGI_R10G10B10A2_UNORM = 24u; /* DXGI_FORMAT_R10G10B10A2_UNORM */

inline unsigned
PresentStageFormatFor(unsigned format)
{
   if (PresentBltGpuFormatOk(format))
      return format;
   if (format == PRESENT_GPU_FMT_R16G16B16A16_FLOAT)
      return PRESENT_GPU_FMT_R10G10B10A2_UNORM;
   return 0u;
}

/* 中转分配的表面记录写哪个 DXGI 格式（内核的 RkgAllocNoteSurf 按它记格式）：不换格式时照抄
 * 源资源的 DXGI 格式（SRGB 与 UNORM 两种写法都保留），换成 R10G10B10A2_UNORM 时写 24。纯函数。 */
inline unsigned
PresentStageDxgiFormatFor(unsigned src_format, unsigned src_dxgi_format)
{
   const unsigned stage = PresentStageFormatFor(src_format);
   if (stage == 0u || stage == src_format)
      return src_dxgi_format;
   return PRESENT_STAGE_DXGI_R10G10B10A2_UNORM;
}

/* DXGI_DDI_ARG_PRESENT 与 DXGI_DDI_ARG_PRESENT1 的 pDXGIContext 是什么。头文件只写
 * "不透明，原样交给交帧回调" [SDK: um/dxgiddi.h]。
 *   - DXGI 1.0～1.3 表：运行时传它填好的 D3DKMT_PRESENT 的地址，驱动从中读 hWindow，
 *     作为 GDI 读回的落点与 GPU 交帧的客户区尺寸来源。开发板实测 1.2 表（11.1 接口）：
 *     dwm 收到 0x000000FD70CFD0E8 一类的栈地址，窗口应用按它取到窗口。1.3 表的同一读法
 *     见 [参考: ref/virtio-win-mesa/src/gallium/frontends/d3d10umd/DxgiFns.cpp:332-334、
 *     :1013]，该实现报到 WDDM 1.3 接口 [参考: 同目录 Adapter.cpp:142]。
 *   - DXGI 1.4 / 1.5 表（WDDM 2.0 起的接口）：运行时传一个序号，不是地址。开发板实测
 *     1.5 表（2.6 接口）：dwm 的叠加呈现依次收到 1、2、3；LogonUI 的 Present1 把它当地址
 *     读 hWindow（偏移 8）即访问冲突。
 *   - 小于用户态最低地址 0x10000 [SDK: km/ntddk.h] 的非零值在任何表上都不是地址。
 * KMT_PRESENT 之外的两种形态一律不解引用：NONE 表示运行时没给，OPAQUE 表示驱动无从
 * 知道窗口（交帧回调仍原样交这个值）。
 * OPAQUE 时驱动没有 GDI 读回的落点，这一帧只能经交帧回调交给运行时："原样交给交帧
 * 回调" [SDK: um/dxgiddi.h]，目的分配为 0 时目的与合成由运行时与 DWM 定
 * [SDK: um/dxgiddi.h]。1.5 表下共享面的 Blt 帧不交回调时，任务栏不出、新窗口不
 * 上屏、桌面停在上一帧（开发板实测）；1.2 表下同样不交回调而屏幕正常（开发板实测）。
 * 两档的差别在运行时：1.5 表下 DWM 只从交帧回调得知这一帧 [推断]。 */
enum PresentContextForm {
   PRESENT_CONTEXT_NONE = 0,
   PRESENT_CONTEXT_KMT_PRESENT,
   PRESENT_CONTEXT_OPAQUE,
};

static const uint64_t PRESENT_CONTEXT_MIN_ADDRESS = 0x10000u;

inline PresentContextForm
ClassifyPresentContext(DxgiTableVersion table, uint64_t value)
{
   if (value == 0)
      return PRESENT_CONTEXT_NONE;
   if (table >= DXGI_TABLE_1_4 || value < PRESENT_CONTEXT_MIN_ADDRESS)
      return PRESENT_CONTEXT_OPAQUE;
   return PRESENT_CONTEXT_KMT_PRESENT;
}

inline const char *
PresentContextFormName(PresentContextForm f)
{
   switch (f) {
   case PRESENT_CONTEXT_NONE: return "NULL";
   case PRESENT_CONTEXT_KMT_PRESENT: return "D3DKMT_PRESENT address";
   case PRESENT_CONTEXT_OPAQUE: return "opaque runtime value";
   }
   return "?";
}

/* pfnPresent1 的入参核对。DXGI 的 DXGI_DDI_ARG_PRESENT1 与 D3D9 的
 * D3DDDIARG_PRESENT1 形状相同：面（源）数组加个数、脏矩形数组加个数
 * [SDK: um/dxgiddi.h；um/d3dumddi.h]，两个前端共用这一个函数。
 * 交帧回调一次只带一个源分配 [SDK: um/dxgiddi.h；um/d3dumddi.h]，
 * 驱动只交第 0 个面（SubmitPresent1Surfaces）。交之前先核对整个入参，每个面都核对，
 * 有一项无效就一个面都不交。
 * 开发板实测：2.6 接口下 dwm 每次带 1 个面，LogonUI 一次带 2 个或 3 个面。
 * 核对次序：面数组为空 → 面数为 0 → 某个面的句柄为空 → 脏矩形个数非零而数组为空。
 * 脏矩形只核对、不交出：两个交帧回调都没有脏矩形字段。
 * 两个前端的数组元素类型不同，句柄是否为空由调用方给的函数读。DXGI 的面句柄
 * 为空是无效调用；D3D9 的源句柄为 0 表示当前渲染目标 0（与 pfnPresent 相同），
 * 不算无效，D3D9 前端不给这个函数（传 NULL），句柄一项不核对。 */
enum Present1ArgVerdict {
   PRESENT1_ARGS_OK = 0,
   PRESENT1_ARGS_NO_SURFACE_ARRAY,
   PRESENT1_ARGS_NO_SURFACES,
   PRESENT1_ARGS_NULL_SURFACE,
   PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY,
};

struct Present1ArgCheck {
   Present1ArgVerdict verdict;
   unsigned surface;   /* NULL_SURFACE 时是第一个空句柄的下标，其余为 0 */
};

typedef bool (*Present1SurfaceIsNullFn)(const void *surfaces, unsigned index);

inline Present1ArgCheck
CheckPresent1Args(const void *surfaces, unsigned surface_count,
                  Present1SurfaceIsNullFn surface_is_null,
                  bool has_dirty_rect_array, unsigned dirty_rect_count)
{
   Present1ArgCheck out;
   out.verdict = PRESENT1_ARGS_OK;
   out.surface = 0;

   if (!surfaces) {
      out.verdict = PRESENT1_ARGS_NO_SURFACE_ARRAY;
      return out;
   }
   if (surface_count == 0) {
      out.verdict = PRESENT1_ARGS_NO_SURFACES;
      return out;
   }
   for (unsigned i = 0; surface_is_null && i < surface_count; ++i) {
      if (surface_is_null(surfaces, i)) {
         out.verdict = PRESENT1_ARGS_NULL_SURFACE;
         out.surface = i;
         return out;
      }
   }
   if (dirty_rect_count != 0 && !has_dirty_rect_array)
      out.verdict = PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY;
   return out;
}

/* 拒绝行里 reason= 的取值。 */
inline const char *
Present1ArgVerdictName(Present1ArgVerdict v)
{
   switch (v) {
   case PRESENT1_ARGS_OK: return "ok";
   case PRESENT1_ARGS_NO_SURFACE_ARRAY: return "no-surface-array";
   case PRESENT1_ARGS_NO_SURFACES: return "zero-surfaces";
   case PRESENT1_ARGS_NULL_SURFACE: return "null-surface";
   case PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY: return "dirty-rects-without-array";
   }
   return "?";
}

/* pfnPresent1 的每面日志（每面一行加一行汇总）这一次调用写不写，两个前端共用。
 * dwm 每帧调一次，不能每次都写。写的情形：
 *   - 按采样口径轮到（前 3 次调用全写，之后按 SampleHit 的间隔）；
 *   - 面数与上一次调用不同（LogonUI 从 1 个面变成 2 个面这一类），变化本身也按
 *     采样口径限次，两条交换链交替调用时不会每帧都写；
 *   - 某个面交失败（Present1LogFailureDue），同样按采样口径限次。
 * 状态由调用方按调用点各放一份（进程内累计）。 */
struct Present1LogState {
   unsigned calls;           /* 调用次数，日志行里的序号 */
   unsigned changes;         /* 面数变化的次数 */
   unsigned failures;        /* 不在上面两种情形里而有面交失败的次数 */
   unsigned last_surfaces;   /* 上一次调用的面数 */
};

inline bool
Present1LogDue(Present1LogState *state, unsigned surfaces, bool verbose)
{
   bool due = SampleSlot(&state->calls, verbose);

   if (state->calls > 1 && surfaces != state->last_surfaces &&
       SampleSlot(&state->changes, verbose))
      due = true;
   state->last_surfaces = surfaces;
   return due;
}

inline bool
Present1LogFailureDue(Present1LogState *state, bool verbose)
{
   return SampleSlot(&state->failures, verbose);
}

/* pfnPresent1 的面（D3D9 叫源）怎样交，两个前端共用：只把第 0 个面交给交帧回调，
 * pfnPresent1 返回它的结果；第 1 个面起只记录、不交。面数为 1 时就是交这一个面。
 * 依据：
 *   - 开发板实测（2.6 接口，DXGI 1.5 表）：LogonUI 的一次 pfnPresent1 带 2 个或
 *     3 个共享面（源 0x2 / 0xa8，hDst=0，Flags=0x1，pDXGIContext=1）。每面调一次
 *     pfnPresentCb 时，第 0 个面的回调成功，第 1 个面的回调每次都返回 E_INVALIDARG
 *     （0x80070057）；两次回调的字段只有 hSrcAllocation 不同，失败的面有线性的
 *     A8_UNORM，也有 AFBC 的 B8G8R8A8。LogonUI 收到这个码后销毁设备重建，停在
 *     登录界面。只交第 0 个面时 LogonUI 正常，自动登录出桌面。
 *   - 一次调用只有一份 pDXGIContext，交帧回调一次只带一个源分配，头文件没有写多个
 *     面怎样交 [SDK: um/dxgiddi.h]；内核的一次呈现只带一个源与一个
 *     呈现令牌 [SDK: shared/d3dkmthk.h]。运行时把一次 pfnPresent1
 *     当作一次呈现，第一次交帧回调就用掉了它，其余的面是这次呈现里一并更新的共享面，
 *     DWM 经共享句柄读取 [推断]。
 *   - 微软的 render-only 样例驱动每面调一次交帧回调 [参考: ext-src/graphics-driver-
 *     samples/render-only-sample/rosumd/RosUmdDevice.cpp:819-882]，但它只报 WDDM 1.3
 *     接口（同文件 :88）：那一档的 pDXGIContext 是运行时填好的 D3DKMT_PRESENT 的地址
 *     （ClassifyPresentContext 的注释），与本驱动 2.6 接口下的序号不是同一种形态。
 *   - D3D9 的 pfnPresent1 与 DXGI 的同为 WDDM 1.3 加入的呈现 DDI，入参形状相同，
 *     按同一结论只交第 0 个源 （开发板没有 D3D9 多源的用例）[推断]。
 * submit 交第 index 个面并返回交帧的 HRESULT 原值；skip 给只记录、不交的面写日志，
 * 可以为 NULL。面数为 0（入参核对已拒，调用方不会传）时两个都不调。 */
struct Present1Outcome {
   uint32_t hr;              /* pfnPresent1 的返回值，即第 0 个面的 HRESULT */
   unsigned presented;       /* 交出的面数：第 0 个面成功为 1，失败为 0 */
   unsigned not_presented;   /* 只记录、不交的面数：面数减 1 */
};

typedef uint32_t (*Present1SubmitFn)(void *context, unsigned index);
typedef void (*Present1SkipFn)(void *context, unsigned index);

inline Present1Outcome
SubmitPresent1Surfaces(unsigned surface_count, Present1SubmitFn submit,
                       Present1SkipFn skip, void *context)
{
   Present1Outcome out;
   out.hr = 0;
   out.presented = 0;
   out.not_presented = 0;

   if (surface_count == 0)
      return out;
   out.hr = submit(context, 0);
   if ((out.hr & 0x80000000u) == 0)
      out.presented = 1;
   for (unsigned i = 1; i < surface_count; ++i) {
      if (skip)
         skip(context, i);
      out.not_presented++;
   }
   return out;
}

/* 一帧的选路输入里不用调系统就有的部分。hw = 硬件档（screen_cookie 非空）；
 * has_dst = hDstResource 非零；flip = Flags.Flip；flipmodel_src = 源是
 * IsFlipModelBuffer；blt_model_src = 源是 IsBltModelBuffer；window_unknown =
 * pDXGIContext 是不透明的值（ClassifyPresentContext 返回 OPAQUE），驱动无从知道有
 * 没有窗口；shared_src = 源带 MISC_SHARED（dwm、开始菜单与 DComp 表面的 0x2 /
 * 0xa8 就是这一种）；src_samples = 源后备缓冲的采样数（0 与 1 都按单采样，开发板
 * 4 倍多重采样的窗口交换链是 4）；src_has_allocation = 源有 KMT 分配句柄（共享、
 * 呈现与主表面路线建的资源有，设备分配没有）——多采样的资源照旧是设备分配
 * （共享路线只收单采样，见 SharedAllocShapeOk），这一项与采样数一起定走不走解析
 * 路线。 */
struct PresentRouteInputs {
   bool hw;
   bool has_dst;
   bool flip;
   bool flipmodel_src;
   bool blt_model_src;
   bool window_unknown;
   bool shared_src;
   unsigned src_samples;
   bool src_has_allocation;
};

/* 选路要用、但取值要调系统或有副作用的输入，由 DecidePresentRoute 按判定次序
 * 查询，前面的条件已定出路线时不再查询后面的：读开关要写一行日志，查拷贝程序会
 * 懒建并登记它，开关关着时就不建。
 *   NocompSwitchOn  = 合成路线的回退开关开着（NOCOMP_SWITCH）；
 *   HasWindow       = pDXGIContext 里有有效窗口（只在 window_unknown 为假时问）；
 *   ClientSizeMatch = 后备缓冲尺寸等于窗口客户区（只在 HasWindow 为真时问）；
 *   FormatOk        = 格式在 PresentBltGpuFormatOk 接的三族里；
 *   FormatStageable = 格式不在三族、但中转路线能换进其中一族（PresentStageFormatFor
 *                     非 0；只在 FormatOk 为假时问）；
 *   SourceLinear    = 源不是 AFBC（PresentBltGpuSourceOk），拷贝程序按线性内存读写；
 *   GpuSwitchOn     = GPU 交帧的关闭开关没关（BLTGPU_SWITCH）；
 *   KitReady        = 拷贝程序已建好并登记（d3d10umd_present_kit 非空；10 位帧的
 *                     前提"第三个变体建好、登记成功"也在这一项：任一变体建不成或
 *                     登记被拒时 kit 整个返回 NULL）。 */
class PresentRouteProbe {
public:
   virtual bool NocompSwitchOn() = 0;
   virtual bool HasWindow() = 0;
   virtual bool ClientSizeMatch() = 0;
   virtual bool FormatOk() = 0;
   virtual bool FormatStageable() = 0;
   virtual bool SourceLinear() = 0;
   virtual bool GpuSwitchOn() = 0;
   virtual bool KitReady() = 0;

protected:
   ~PresentRouteProbe() {}
};

struct PresentRouteDecision {
   PresentRoute route;
   PresentGpuReason reason;   /* 没选 GPU 时的第一个原因；选了就是 OK */
   PresentStageCause stage;   /* 选 RESOLVE_CB 时为什么要中转；其余路线是 NONE */
};

/* 选路，全部条件只在这里判。次序：软件档 → 有目的 → Flip → 合成交换链 → 不透明
 * 上下文的共享面 → 其余（Blt）。不透明上下文的共享面交 pfnPresentCb（SHARED_CB），
 * 见 ClassifyPresentContext 的注释；回退开关开着的 flip 模型帧不改道，照旧落 GDI
 * 读回。其余里只有 BitBlt 模型后备缓冲才继续看 GPU 交帧的条件，按窗口 → 尺寸 →
 * 格式 → 开关 → 拷贝程序判；任一不满足就 GDI 读回，reason 写第一个不满足的。
 * 拷贝程序不能直接读的三种源改走中转（RESOLVE_CB，原因记在 stage，次序即判定
 * 次序）：格式不在三族但能换算（FormatStageable）；多采样、没有分配句柄；AFBC。
 * 前一种成立时不再问后面的（中转的 blit 一并解析、解压），所以多采样与换算格式的
 * 源不查修饰符。格式既不在三族、又换算不了时照旧按格式落 GDI 读回。中转与直接
 * 交帧同样要开关开着、拷贝程序就绪。
 * Flip 帧与合成交换链的帧在更前面就返回，不读 GPU 交帧的关闭开关；回退开关
 * 只在源是 flip 模型缓冲时读，不透明上下文的共享面不看它。
 * window_unknown 时不判窗口与尺寸两项：驱动拿不到窗口，GDI 读回也没有落点，GPU
 * 交帧是这一帧唯一能交出去的路；目的由内核按运行时的呈现结构定，后备缓冲与目的
 * 尺寸不同（要拉伸）时内核返回 STATUS_NOT_SUPPORTED（driver/dispout_pblt.c 的
 * RKG_DISP_PBLT_E_STRETCH），交帧回调回错后照旧落 GDI 读回。 */
inline PresentRouteDecision
DecidePresentRoute(const PresentRouteInputs &in, PresentRouteProbe &probe)
{
   PresentRouteDecision d = { PRESENT_ROUTE_SW_FLUSH, PRESENT_GPU_REASON_NOT_CANDIDATE,
                              PRESENT_STAGE_NONE };

   if (!in.hw)
      return d;
   if (in.has_dst) {
      d.route = PRESENT_ROUTE_DST_COPY;
      return d;
   }
   if (in.flip) {
      d.route = PRESENT_ROUTE_FLIP_CB;
      return d;
   }
   if (in.flipmodel_src && !probe.NocompSwitchOn()) {
      d.route = PRESENT_ROUTE_COMPOSE_CB;
      return d;
   }
   /* 走到这里的 flip 模型缓冲都是回退开关开着的，不改道到 SHARED_CB */
   if (in.shared_src && in.window_unknown && !in.flipmodel_src) {
      d.route = PRESENT_ROUTE_SHARED_CB;
      return d;
   }

   d.route = PRESENT_ROUTE_GDI_READBACK;
   if (!in.blt_model_src) {
      d.reason = PRESENT_GPU_REASON_NOT_BLT_MODEL;
      return d;
   }
   if (!in.window_unknown) {
      d.reason = PRESENT_GPU_REASON_NO_WINDOW;
      if (!probe.HasWindow())
         return d;
      d.reason = PRESENT_GPU_REASON_CLIENT_SIZE;
      if (!probe.ClientSizeMatch())
         return d;
   }
   d.reason = PRESENT_GPU_REASON_FORMAT;
   PresentStageCause stage = PRESENT_STAGE_NONE;
   /* 格式不在三族：能换算的（HDR 开着时 dwm 桌面复制交换链的 FP16）改走中转，
    * 换算不了的照旧落 GDI 读回 */
   if (!probe.FormatOk()) {
      if (!probe.FormatStageable())
         return d;
      stage = PRESENT_STAGE_FORMAT;
   }
   /* 多采样的源（开发板 4 倍多重采样的窗口交换链）：先解析进驱动自己的线性中转
    * 分配，再交那份分配的句柄。这类源既拿不到 KMT 分配句柄（共享路线只收单采样），
    * 也不能让内核的拷贝程序按线性读（样本交错），交帧回调交不出去。源是不是 AFBC
    * 不必判：交给内核的是中转分配，解析走 GPU blit。 */
   if (stage == PRESENT_STAGE_NONE && in.src_samples > 1 && !in.src_has_allocation)
      stage = PRESENT_STAGE_MULTISAMPLE;
   /* AFBC 的源（dwm 的交换链缓冲在内核报告 AFBC_OVL_SCANOUT 时按 AFBC 建）：内核
    * 按线性写像素、对 AFBC 表面返回 RKG_DISP_PBLT_E_TILED，先解压进线性中转 */
   if (stage == PRESENT_STAGE_NONE && !probe.SourceLinear())
      stage = PRESENT_STAGE_AFBC;
   d.reason = PRESENT_GPU_REASON_SWITCH;
   if (!probe.GpuSwitchOn())
      return d;
   d.reason = PRESENT_GPU_REASON_KIT;
   if (!probe.KitReady())
      return d;

   d.route = stage != PRESENT_STAGE_NONE ? PRESENT_ROUTE_RESOLVE_CB : PRESENT_ROUTE_GPU_COPY_CB;
   d.reason = PRESENT_GPU_OK;
   d.stage = stage;
   return d;
}

/* GDI_READBACK（含 GPU 路线没交出去）的帧最后 GDI 读回也交不出去时（no_window =
 * pDXGIContext 里取不到 hWindow；否则是格式不支持），这一帧怎么交代。src_shared =
 * 源带 MISC_SHARED；回退开关只在结果取决于它时才问 probe。
 * 读回 / GDI 的一次性失败（map / GetDC / StretchDIBits）不走这里，照旧只记日志、返回 S_OK。
 * COMPOSE_CB 的作为最后的处理与 FLIP_CB 的结果不走这里，见 DxgiFns.cpp 的 PresentSurface。
 * pDXGIContext 不透明时共享面在选路时就走 SHARED_CB；回退开关开着时它照旧落到这里。 */
enum GdiMissAction {
   GDIMISS_OK_SHARED = 0,   /* 没窗口的共享面（dwm / DComp 表面的 Blt 帧，内容由 DWM 经共享句柄读）：S_OK */
   GDIMISS_OK_LEGACY,       /* 回退开关开：跳过、返回 S_OK */
   GDIMISS_ERROR,           /* 交不出去：返回 DXGI_DDI_ERR_UNSUPPORTED */
};

inline GdiMissAction
DecideGdiMiss(bool no_window, bool src_shared, PresentRouteProbe &probe)
{
   if (no_window && src_shared)
      return GDIMISS_OK_SHARED;
   return probe.NocompSwitchOn() ? GDIMISS_OK_LEGACY : GDIMISS_ERROR;
}

/* Present 观测行的 path= 串（前几种沿用旧日志的串，便于对照） */
inline const char *
PresentRouteName(PresentRoute r)
{
   switch (r) {
   case PRESENT_ROUTE_SW_FLUSH: return "sw_flush_frontbuffer";
   case PRESENT_ROUTE_DST_COPY: return "gpu_blt";
   case PRESENT_ROUTE_GPU_COPY_CB: return "gpu_copy_present_cb";
   case PRESENT_ROUTE_FLIP_CB: return "flip_present_cb";
   case PRESENT_ROUTE_GDI_READBACK: return "gdi_readback";
   case PRESENT_ROUTE_COMPOSE_CB: return "compose_present_cb";
   case PRESENT_ROUTE_SHARED_CB: return "shared_present_cb";
   case PRESENT_ROUTE_RESOLVE_CB: return "resolve_present_cb";
   }
   return "?";
}

/* ---- GDI 读回的 10 位像素（DxgiFns.cpp 调用，文件头第三节） --------
 * GDI 读回接 B8G8R8A8 / R8G8B8A8 两族与 R10G10B10A2。ANGLE 经本驱动建窗口交换链时，
 * 后台缓冲是 DXGI_FORMAT_R10G10B10A2_UNORM；不接这一格式时这一帧回
 * DXGI_DDI_ERR_UNSUPPORTED，运行时随即把设备标成 DRIVER_INTERNAL_ERROR
 * 0x887a0020（开发板实测 Godot 兼容模式）。10 位通道按 round(v * 255 / 1023)
 * 缩到 8 位，重打包成 GDI 的 32bpp BI_RGB 像素。
 * 纯函数，不依赖 windows.h / gallium（PC 单测第 23 节）。 */

/* 10 位通道缩到 8 位：round(v * 255 / 1023)。v = 0 得 0，v = 1023 得 255。 */
inline unsigned
Rgb10A2ChannelTo8(unsigned v)
{
   return (v * 255u + 511u) / 1023u;
}

/* 一个 DXGI R10G10B10A2 像素（小端 32 位字：位 0-9 R、10-19 G、20-29 B、
 * 30-31 A）转成 GDI 32bpp BI_RGB 的像素。返回值在小端机器上的字节序是
 * B,G,R,A：低字节写进 DIB 的第一个字节，即蓝色。A2 乘 85 扩到 A8。 */
inline unsigned
Rgb10A2ToBgrx(unsigned pixel)
{
   const unsigned r = Rgb10A2ChannelTo8(pixel & 0x3ffu);
   const unsigned g = Rgb10A2ChannelTo8((pixel >> 10) & 0x3ffu);
   const unsigned b = Rgb10A2ChannelTo8((pixel >> 20) & 0x3ffu);
   const unsigned a = ((pixel >> 30) & 0x3u) * 85u;

   return b | (g << 8) | (r << 16) | (a << 24);
}

/* ---- 呈现时长查询的转发（D3D11 与 D3D9 共用） ------------------------------
 * 自定义呈现时长（48 Hz 一类）的答案在 GPU 内核驱动：只有内核知道本显示源的链路
 * 能力与正在扫描的时序。用户态驱动经渲染类 Escape 0xC42 取内核的回答，只转发源号
 * 与请求的时长，两个最接近值与原因码原样交给运行时（做法见模块文档
 * d3d-umd/loading/d3d11-1/design.md 与 d3d9/present/mpo/design.md）。
 *
 * 本块只做两件纯逻辑：把内核的回答（或通道失败）换成本驱动的两个出参与一行日志
 * 的原因串，以及原因码的英文名。取回答本身在 DxgiFns.cpp（D3D11）与 D3D9Mpo.cpp
 * （D3D9）。 */

/* 通道状态：内核回答之外，还有三种取不到的情况。 */
enum PresentDurationChannel
{
   /* Escape 发出且内核收下，两个最接近值与原因码有效。 */
   PRESENT_DURATION_OK = 0,
   /* 屏上没有 WDDM kmod 设备（软件屏），发不出 Escape。 */
   PRESENT_DURATION_NO_DEVICE,
   /* 通道回失败（运行时回调或 D3DKMTEscape），nt 是返回码原值。 */
   PRESENT_DURATION_SEND_FAILED,
   /* 通道成功而信封被内核拒绝（版本、源号越界、没有显示上下文），status 是信封
    * 里的原值。 */
   PRESENT_DURATION_REFUSED,
};

/* 后端回答。前四项由调用点按通道填，后三项是内核的原始答案（通道失败时不看）。 */
struct PresentDurationReply
{
   PresentDurationChannel channel;
   unsigned nt;
   unsigned status;
   unsigned closest_smaller;
   unsigned closest_larger;
   unsigned reason;
};

/* 系统传来的两个入参，原样转交（不在用户态判源号与时长）。 */
struct PresentDurationRequest
{
   int vidpn_source_id;
   unsigned desired;
};

/* 交给 DDI 的出参与日志用的原因串。source 与 desired 原样带回，日志行从它们
 * 拼出，证明两个入参没有被本层改动。 */
struct PresentDurationAnswer
{
   unsigned closest_smaller;
   unsigned closest_larger;
   const char *reason_name;
   int source;
   unsigned desired;
   unsigned nt;
   unsigned status;
};

/* 原因码的英文名。数值与名称照内核 driver/dispout_vrr.h 的 RKG_PDUR_REASON_* 与
 * driver/dispout_vrr_calc.c 的 RkgVrrCalcPdurReasonName（用户态不引内核头，这里是
 * 同值镜像）；不认识的值回 "unknown"。日志行只写这个名字。 */
inline const char *
PresentDurationReasonName(unsigned reason)
{
   switch (reason) {
   case 0u: return "ok";
   case 1u: return "duration max";
   case 2u: return "target not capable";
   case 3u: return "clone timings differ";
   case 4u: return "no nominal timing";
   case 5u: return "no reachable duration";
   default: return "unknown";
   }
}

/* 内核的回答换成本驱动的两个出参与原因串：内核收下时两个时长原样写出（都为 0
 * 表示不支持，原因码说明为什么），其余三种通道失败时两个时长都写 0 并给出通道
 * 的原因串——运行时的约定是两个最接近值都为 0 时改走常规 Present
 * [SDK: um/dxgiddi.h]。源号与请求的时长原样带回供日志。纯函数。 */
inline PresentDurationAnswer
PresentDurationAnswerFor(const PresentDurationRequest &request,
                         const PresentDurationReply &reply)
{
   PresentDurationAnswer answer;

   answer.source = request.vidpn_source_id;
   answer.desired = request.desired;
   answer.nt = reply.nt;
   answer.status = reply.status;
   if (reply.channel == PRESENT_DURATION_OK) {
      answer.closest_smaller = reply.closest_smaller;
      answer.closest_larger = reply.closest_larger;
      answer.reason_name = PresentDurationReasonName(reply.reason);
      return answer;
   }
   answer.closest_smaller = 0;
   answer.closest_larger = 0;
   switch (reply.channel) {
   case PRESENT_DURATION_OK: break;   /* 上面已返回 */
   case PRESENT_DURATION_NO_DEVICE: answer.reason_name = "no wddm kmod device"; break;
   case PRESENT_DURATION_SEND_FAILED: answer.reason_name = "escape send failed"; break;
   case PRESENT_DURATION_REFUSED: answer.reason_name = "escape refused"; break;
   default: answer.reason_name = "unknown channel"; break;
   }
   return answer;
}

/* 交帧回调能不能表达这一帧的子资源号（纯逻辑，进单测；DxgiFns.cpp 的 PresentCbSubmit
 * 取输入）。DXGIDDICB_PRESENT 只有分配句柄，没有子资源字段 [SDK: um/dxgiddi.h 的
 * DXGIDDICB_PRESENT]，所以子资源号不为 0 的帧一般不能交。例外是解码交换链：
 * IDXGIDecodeSwapChain::PresentBuffer(k) 到驱动时源是视频格式的纹理数组，
 * SrcSubResourceIndex 为层号 k，整个数组是一份分配。这时仍然交整份分配：层号是运行时
 * 交给驱动的，运行时自己留有它，合成一侧从运行时的呈现记录取层号 [推断]。
 * 立体主表面的两个视图另有判定（StereoPrimary.h），不经本函数。
 * 判定次序：
 *   1. 源子资源号为 0，且没有目的或目的子资源号为 0：能交。
 *   2. 有目的且目的子资源号不为 0：不能交。
 *   3. 不是合成路线：不能交。
 *   4. 源不是视频格式的纹理数组：不能交。
 *   5. 源子资源号不小于层数 × mip 级数：不能交。
 *   6. 其余：能交，交整份分配。
 * 返回 NULL 表示能交；否则返回写进日志的原因。 */
static const char *const PRESENT_SUBRESOURCE_WHY_NO_FIELD =
   "sub-resource index cannot be expressed by DXGIDDICB_PRESENT";
static const char *const PRESENT_SUBRESOURCE_WHY_NOT_VIDEO_ARRAY =
   "sub-resource index != 0 and the source is not a video texture array";
static const char *const PRESENT_SUBRESOURCE_WHY_RANGE =
   "sub-resource index out of range";

inline const char *
PresentSubresourceOkFor(bool compose_path, unsigned src_sub, unsigned dst_sub, bool has_dst,
                        bool src_is_video_array, unsigned src_layers, unsigned src_mips)
{
   const bool dst_ok = !has_dst || dst_sub == 0u;

   if (src_sub == 0u && dst_ok)
      return NULL;
   if (!dst_ok)
      return PRESENT_SUBRESOURCE_WHY_NO_FIELD;
   if (!compose_path)
      return PRESENT_SUBRESOURCE_WHY_NO_FIELD;
   if (!src_is_video_array)
      return PRESENT_SUBRESOURCE_WHY_NOT_VIDEO_ARRAY;
   if ((unsigned long long)src_sub >= (unsigned long long)src_layers * src_mips)
      return PRESENT_SUBRESOURCE_WHY_RANGE;
   return NULL;
}

} /* namespace d3d10umd_policy */

/* ---- GPU 交帧路线的带设备部分（DxgiFns.cpp 定义） ----------
 * 设备销毁时的各原因总数行。计数在 _Present 的选路后累加；UmdPolicy_test.cpp
 * 不引用这个入口。 */
void d3d10umd_present_gpu_report_totals(const char *where);

#endif /* D3D10UMD_UMD_PRESENT_H */
