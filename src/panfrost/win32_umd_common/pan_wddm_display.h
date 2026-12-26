/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D3D-PRES

/*
 * 两个 Windows 前端（D3D10/11 的 D3D 用户态驱动与 D3D12 用户态驱动）共用的显示
 * 规则：哪些格式在哪种布局下能交给显示控制器扫描、dwm 的直接翻转询问怎样回答、
 * 多平面叠加的能力怎样由内核的回答折算成 DXGI 的回答。两个前端都包含本头，规则
 * 只有这一份。
 *
 * 纯函数，只依赖标准头，C 与 C++ 都能包含：D3D 用户态驱动的规则在 C++ 名字空间
 * 里经别名使用本头的类型与函数，D3D12 用户态驱动直接调用。不包含 Windows、DDI 与
 * gallium 的头，所用的 SDK 枚举值在本头写成数值并注明出处，包含方可以用
 * static_assert 与 SDK 头核对。
 *
 * 一、能扫描的格式
 * 依据是内核显示一侧的段选择：可显示分配的换算格式（D3DDDIFORMAT）是 A8R8G8B8、
 * X8R8G8B8、A8B8G8R8 三种 32 位 RGB 时线性与 AFBC 都放进可扫描段；A2B10G10R10
 * 只在 AFBC 布局时放进可扫描段；其余格式降回普通共享段，不能被直接翻到屏上
 * （内核 driver/dispout_calc.c 的 RkgDispSegFormatScannable）。RK3588 的 VOP2 上
 * 10 位 RGB 只能按 AFBC 扫 [参考: ext-src/linux-mainline-vop2/rockchip_drm_vop2.c:
 * 392-397]。DXGI 格式到 D3DDDIFORMAT 的换算按内核的 driver/surfdesc.h 的
 * RkgSurfDxgiToD3dddi：B8G8R8A8 与它的 _SRGB 是 A8R8G8B8，B8G8R8X8 与 _SRGB 是
 * X8R8G8B8，R8G8B8A8 与 _SRGB 是 A8B8G8R8，R10G10B10A2_UNORM 是 A2B10G10R10。
 *
 * 二、直接翻转询问
 * dwm 经 11.1 表的 pfnCheckDirectFlipSupport 拿应用的缓冲与自己的缓冲问"能否不
 * 拷贝直接翻页"。条件按 rosumd 的 CheckDirectFlipSupport [参考: ext-src/
 * graphics-driver-samples/render-only-sample/rosumd/RosUmdDevice.cpp]：
 * 同 mip0 尺寸、同格式、同硬件布局（修饰符）、同行距。本驱动另加：两份都有 KMT
 * 分配、都是单级单层单采样的二维纹理（内核只翻这种表面）、格式在这种布局下能扫描
 * （第一节）、不要求立即翻页（内核不报 FlipImmediateMmIo）。D3D12 用户态驱动建
 * 交换链缓冲时用同一个判定回答"这份计划交给 dwm 询问时能不能通过"。
 *
 * 三、多平面能力
 * 能力：内核 D3DKMTGetMultiPlaneOverlayCaps 答成时报 MaxPlanes，上限 8；内核的
 * MaxYUVPlanes 大于 0 时报 2 个能力组（组 0 是 RGB 平面、组 1 是 YUV 平面），
 * 否则报 1 组。其余情况报 0 个平面、0 个能力组。
 * 组能力：组 0 的平面数取 min(MaxRGBPlanes, 8)；组 1 的平面数取
 * min(MaxYUVPlanes, 8)。两个倍率取内核原值，能力位由内核的
 * D3DKMT_MULTIPLANE_OVERLAY_CAPS 按位换成
 * DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS 并加组类型的一位（组 0 加 RGB、组 1
 * 加 YUV）。内核没报 StretchYUV 时组 1 报不出拉伸，放大倍率写 1.0
 * [SDK: shared/d3dkmthk.h 的 D3DKMT_MULTIPLANE_OVERLAY_CAPS；SDK: um/dxgiddi.h 的
 * DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS]。
 *
 * 叠加平面收的格式与颜色空间：RGB 三族九个格式收；视频格式只收 NV12 与 YUY2
 * （Esmart 叠加窗口能扫的两种线性 YUV；P010 的 16 位样本与 AYUV 的打包 4:4:4
 * 这个窗口读不了，内核的叠加格式表与核对理由见主仓库 driver/dispout_mpo_calc.c
 * RkgDispCalcMpoYuvFormat）。叠加颜色空间的收下集合：RGB 平面收 0 与 12
 * （全范围 G22 与 G2084 的 RGB 颜色空间）NV12、YUY2 收 5、6、7、8、13、16
 * （SDR 输出与 HDR 输出各有的 YUV 颜色空间，本次输出是 SDR 还是 HDR 由内核按
 * 当前输出判）。1.2 平面属性的 YCbCrFlags 换成颜色空间：限幅加 BT.709 是 8、
 * 限幅是 6、BT.709 是 9、两位都不带是 7；带 xvYCC 或未定义的位时没有对应的
 * 颜色空间，不收。
 *
 * 四、主表面分配的源号
 * 带 Primary 位的分配要一个有效的显示源号；运行时给的源号无效时两个前端都改填 0
 * （pan_wddm_display_primary_source_id）。
 *
 * 五、线性行距的对齐
 * 共享与可显示线性表面第 0 级行距按 256 字节对齐，与内核标准分配同口径
 * （PAN_WDDM_DISPLAY_PITCH_ALIGN）。
 *
 * 六、内核是否允许 AFBC 主表面
 * VOP2 只在 Cluster 窗口解 AFBC。内核在适配器私有信息的硬件事实里报告两件事：
 * 每个口的桌面窗口是否都是 Cluster 窗口（管 dwm 主表面，桌面窗口扫描它）每个
 * 有叠加池的口，池的第一层叠加窗口是否都是 Cluster 窗口（管应用的可显示缓冲与
 * dwm 自己的交换链缓冲，dwm 把应用的全屏缓冲先放到叠加平面）。dwm 主表面按前一件
 * 判（pan_wddm_afbc_primary_kernel_allows）应用的可显示缓冲两件都要满足
 * （pan_wddm_afbc_app_kernel_allows：这类缓冲也可能在层 0 由桌面窗口扫描）。内核
 * 没有报告后一件（旧内核）时，所有可显示资源都按前一件判。
 */

#ifndef PAN_WDDM_DISPLAY_H
#define PAN_WDDM_DISPLAY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 一、能扫描的格式 ----------------------------------------------------- */

/* 用到的 DXGI_FORMAT 数值 [SDK: shared/dxgiformat.h]。 */
#define PAN_WDDM_DXGI_R10G10B10A2_UNORM 24u
#define PAN_WDDM_DXGI_R8G8B8A8_TYPELESS 27u
#define PAN_WDDM_DXGI_R8G8B8A8_UNORM 28u
#define PAN_WDDM_DXGI_R8G8B8A8_UNORM_SRGB 29u
#define PAN_WDDM_DXGI_B8G8R8A8_UNORM 87u
#define PAN_WDDM_DXGI_B8G8R8X8_UNORM 88u
#define PAN_WDDM_DXGI_B8G8R8A8_TYPELESS 90u
#define PAN_WDDM_DXGI_B8G8R8A8_UNORM_SRGB 91u
#define PAN_WDDM_DXGI_B8G8R8X8_TYPELESS 92u
#define PAN_WDDM_DXGI_B8G8R8X8_UNORM_SRGB 93u

/* 修饰符：线性 0，AFBC 只认 16×16 | YTR | SPARSE 这一种
 * [参考: mesa include/drm-uapi/drm_fourcc.h 的 DRM_FORMAT_MOD_ARM_AFBC]，与内核的
 * RKG_SURF_MOD_LINEAR、RKG_SURF_MOD_AFBC 同值。 */
#define PAN_WDDM_MODIFIER_LINEAR 0ull
#define PAN_WDDM_MODIFIER_AFBC 0x0800000000000051ull

/* 线性即可扫描的格式：换算成 A8R8G8B8、X8R8G8B8 或 A8B8G8R8 的六个 DXGI 格式。 */
static inline bool
pan_wddm_display_format_scannable_linear(unsigned dxgi_format)
{
   switch (dxgi_format) {
   case PAN_WDDM_DXGI_B8G8R8A8_UNORM:
   case PAN_WDDM_DXGI_B8G8R8A8_UNORM_SRGB:
   case PAN_WDDM_DXGI_B8G8R8X8_UNORM:
   case PAN_WDDM_DXGI_B8G8R8X8_UNORM_SRGB:
   case PAN_WDDM_DXGI_R8G8B8A8_UNORM:
   case PAN_WDDM_DXGI_R8G8B8A8_UNORM_SRGB:
      return true;
   default:
      return false;
   }
}

/* 格式在这种布局下能不能扫描（文件头第一节）六个 32 位 RGB 格式线性与 AFBC 都
 * 能扫描，R10G10B10A2_UNORM 只在 AFBC 时能扫描，其余一律不能（含 UNKNOWN 0）。 */
static inline bool
pan_wddm_display_format_scannable(unsigned dxgi_format, bool afbc)
{
   return pan_wddm_display_format_scannable_linear(dxgi_format) ||
          (afbc && dxgi_format == PAN_WDDM_DXGI_R10G10B10A2_UNORM);
}

/* ---- 二、直接翻转询问 ----------------------------------------------------- */

/* gallium 的 PIPE_TEXTURE_2D：询问只收二维纹理。 */
#define PAN_WDDM_DFLIP_TARGET_2D 2u

/* 询问标志 D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE（立即翻页，不跟垂直同步）
 * [SDK: um/d3d10umddi.h 的 D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE]。 */
#define PAN_WDDM_DFLIP_CHECK_IMMEDIATE 0x00000001u

/* 询问里一份资源的事实。present：句柄的驱动私有指针非空；has_allocation：资源
 * 有 KMT 分配（内核按它翻页）format：DXGI 格式；width、height：mip0 的宽高；
 * pitch：mip0 的行距（AFBC 是布局给出的 WSI 行距），取不到时为 0；mip_levels、
 * array_size、samples：级数、层数与采样数（采样数 0 表示没有标记，按单采样）
 * target：gallium 的纹理类型；modifier：修饰符。 */
struct pan_wddm_dflip_resource {
   bool present;
   bool has_allocation;
   unsigned format;
   unsigned width;
   unsigned height;
   unsigned pitch;
   unsigned mip_levels;
   unsigned array_size;
   unsigned samples;
   unsigned target;
   uint64_t modifier;
};

/* 询问的结果原因：第一个不满足的条件，次序与判定次序相同。 */
enum pan_wddm_dflip_reason {
   PAN_WDDM_DFLIP_OK = 0,
   PAN_WDDM_DFLIP_NO_RESOURCE,     /* 句柄为空 */
   PAN_WDDM_DFLIP_NO_ALLOCATION,   /* 资源没有 KMT 分配 */
   PAN_WDDM_DFLIP_NOT_2D,          /* 不是二维纹理 */
   PAN_WDDM_DFLIP_MIP,             /* mip 级数不是 1 */
   PAN_WDDM_DFLIP_ARRAY,           /* 层数不是 1 */
   PAN_WDDM_DFLIP_SAMPLES,         /* 多重采样 */
   PAN_WDDM_DFLIP_SIZE,            /* 宽高不同 */
   PAN_WDDM_DFLIP_FORMAT,          /* 格式不同 */
   PAN_WDDM_DFLIP_MODIFIER,        /* 修饰符不同（线性与 AFBC） */
   PAN_WDDM_DFLIP_PITCH,           /* 行距不同或取不到 */
   PAN_WDDM_DFLIP_NOT_SCANNABLE,   /* 格式在这种布局下不能扫描 */
   PAN_WDDM_DFLIP_IMMEDIATE,       /* 要求立即翻页，本驱动没有 */
   PAN_WDDM_DFLIP_REASON_COUNT
};

struct pan_wddm_dflip_decision {
   bool supported;
   enum pan_wddm_dflip_reason reason;
};

/* 原因串（英文，直接写进日志行）。 */
static inline const char *
pan_wddm_dflip_reason_name(enum pan_wddm_dflip_reason reason)
{
   switch (reason) {
   case PAN_WDDM_DFLIP_OK: return "compatible";
   case PAN_WDDM_DFLIP_NO_RESOURCE: return "no resource handle";
   case PAN_WDDM_DFLIP_NO_ALLOCATION: return "resource carries no KMT allocation";
   case PAN_WDDM_DFLIP_NOT_2D: return "not a 2D texture";
   case PAN_WDDM_DFLIP_MIP: return "mip levels != 1";
   case PAN_WDDM_DFLIP_ARRAY: return "array size != 1";
   case PAN_WDDM_DFLIP_SAMPLES: return "multisampled";
   case PAN_WDDM_DFLIP_SIZE: return "width/height differ";
   case PAN_WDDM_DFLIP_FORMAT: return "format differs";
   case PAN_WDDM_DFLIP_MODIFIER: return "modifier differs (linear vs AFBC)";
   case PAN_WDDM_DFLIP_PITCH: return "pitch differs or is unknown";
   case PAN_WDDM_DFLIP_NOT_SCANNABLE:
      return "format is not scannable with this layout (10-bit needs AFBC)";
   case PAN_WDDM_DFLIP_IMMEDIATE:
      return "immediate flip requested (this driver has no immediate flip)";
   case PAN_WDDM_DFLIP_REASON_COUNT: break;
   }
   return "?";
}

/* 直接翻转询问（文件头第二节）两份资源能不能不拷贝直接翻页。同尺寸、同格式、
 * 同修饰符、同行距的单级单层资源总大小也相同，rosumd 的总大小一项不另判。不判
 * 资源的主表面身份：rosumd 不判，运行时只拿交换链缓冲来问。单采样的
 * SampleDesc.Quality 不参与。 */
static inline struct pan_wddm_dflip_decision
pan_wddm_dflip_check(const struct pan_wddm_dflip_resource *app,
                     const struct pan_wddm_dflip_resource *dwm,
                     unsigned check_flags)
{
   struct pan_wddm_dflip_decision d = { false, PAN_WDDM_DFLIP_OK };

   if (app == NULL || dwm == NULL || !app->present || !dwm->present)
      d.reason = PAN_WDDM_DFLIP_NO_RESOURCE;
   else if (!app->has_allocation || !dwm->has_allocation)
      d.reason = PAN_WDDM_DFLIP_NO_ALLOCATION;
   else if (app->target != PAN_WDDM_DFLIP_TARGET_2D ||
            dwm->target != PAN_WDDM_DFLIP_TARGET_2D)
      d.reason = PAN_WDDM_DFLIP_NOT_2D;
   else if (app->mip_levels != 1 || dwm->mip_levels != 1)
      d.reason = PAN_WDDM_DFLIP_MIP;
   else if (app->array_size != 1 || dwm->array_size != 1)
      d.reason = PAN_WDDM_DFLIP_ARRAY;
   else if (app->samples > 1 || dwm->samples > 1)
      d.reason = PAN_WDDM_DFLIP_SAMPLES;
   else if (app->width != dwm->width || app->height != dwm->height)
      d.reason = PAN_WDDM_DFLIP_SIZE;
   else if (app->format != dwm->format)
      d.reason = PAN_WDDM_DFLIP_FORMAT;
   else if (app->modifier != dwm->modifier)
      d.reason = PAN_WDDM_DFLIP_MODIFIER;
   else if (app->pitch == 0 || app->pitch != dwm->pitch)
      d.reason = PAN_WDDM_DFLIP_PITCH;
   else if (!pan_wddm_display_format_scannable(
               app->format, app->modifier == PAN_WDDM_MODIFIER_AFBC))
      d.reason = PAN_WDDM_DFLIP_NOT_SCANNABLE;
   else if ((check_flags & PAN_WDDM_DFLIP_CHECK_IMMEDIATE) != 0)
      d.reason = PAN_WDDM_DFLIP_IMMEDIATE;
   else
      d.supported = true;
   return d;
}

/* ---- 三、多平面能力 ------------------------------------------------------- */

/* 每个源最多报几个平面：D3DKMT_MAX_MULTIPLANE_OVERLAY_PLANES
 * [SDK: shared/d3dkmthk.h 的 D3DKMT_MAX_MULTIPLANE_OVERLAY_PLANES]。系统按这个上限分配平面表，报得比它大没有意义。 */
#define PAN_WDDM_MPO_MAX_PLANES 8u

/* 内核 D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS 里折算用到的字段
 * [SDK: shared/d3dkmthk.h 的 D3DKMT_GET_MULTIPLANE_OVERLAY_CAPS]。call_ok：查询的 NTSTATUS 为 0；
 * overlay_caps：D3DKMT_MULTIPLANE_OVERLAY_CAPS.Value。 */
struct pan_wddm_mpo_kernel_caps {
   bool call_ok;
   unsigned max_planes;
   unsigned max_rgb_planes;
   unsigned overlay_caps;
   float max_stretch_factor;
   float max_shrink_factor;
};

/* DXGI_DDI_MULTIPLANE_OVERLAY_CAPS 的两个字段 [SDK: um/dxgiddi.h]。 */
struct pan_wddm_mpo_caps {
   unsigned max_planes;
   unsigned num_capability_groups;
};

/* 能力折算（文件头第三节）内核没有答成、或两个平面数有一项为 0 时报 0 个平面
 * 与 0 个能力组；否则报 min(MaxPlanes, MaxRGBPlanes)，超过 8 截到 8，能力组报
 * 1 组。 */
static inline struct pan_wddm_mpo_caps
pan_wddm_mpo_caps_for(const struct pan_wddm_mpo_kernel_caps *kernel)
{
   struct pan_wddm_mpo_caps caps = { 0, 0 };
   unsigned planes;

   if (kernel == NULL || !kernel->call_ok || kernel->max_planes == 0 ||
       kernel->max_rgb_planes == 0)
      return caps;
   planes = kernel->max_planes < kernel->max_rgb_planes ? kernel->max_planes
                                                        : kernel->max_rgb_planes;
   caps.max_planes =
      planes > PAN_WDDM_MPO_MAX_PLANES ? PAN_WDDM_MPO_MAX_PLANES : planes;
   caps.num_capability_groups = 1;
   return caps;
}

/* D3DKMT_MULTIPLANE_OVERLAY_CAPS 的位 [SDK: shared/d3dkmthk.h]。 */
#define PAN_WDDM_KMT_MPO_ROTATION 0x001u
#define PAN_WDDM_KMT_MPO_ROTATION_WITHOUT_INDEPENDENT_FLIP 0x002u
#define PAN_WDDM_KMT_MPO_VERTICAL_FLIP 0x004u
#define PAN_WDDM_KMT_MPO_HORIZONTAL_FLIP 0x008u
#define PAN_WDDM_KMT_MPO_STRETCH_RGB 0x010u
#define PAN_WDDM_KMT_MPO_STRETCH_YUV 0x020u
#define PAN_WDDM_KMT_MPO_BILINEAR_FILTER 0x040u
#define PAN_WDDM_KMT_MPO_HIGH_FILTER 0x080u
#define PAN_WDDM_KMT_MPO_SHARED 0x100u
#define PAN_WDDM_KMT_MPO_IMMEDIATE 0x200u
#define PAN_WDDM_KMT_MPO_PLANE0_FOR_VIRTUAL_MODE_ONLY 0x400u
#define PAN_WDDM_KMT_MPO_VERSION3_DDI_SUPPORT 0x800u

/* DXGI_DDI_MULTIPLANE_OVERLAY_FEATURE_CAPS 的位 [SDK: um/dxgiddi.h]。 */
#define PAN_WDDM_DXGI_MPO_ROTATION_WITHOUT_INDEPENDENT_FLIP 0x0001u
#define PAN_WDDM_DXGI_MPO_VERTICAL_FLIP 0x0002u
#define PAN_WDDM_DXGI_MPO_HORIZONTAL_FLIP 0x0004u
#define PAN_WDDM_DXGI_MPO_RGB 0x0020u
#define PAN_WDDM_DXGI_MPO_YUV 0x0040u
#define PAN_WDDM_DXGI_MPO_BILINEAR_FILTER 0x0080u
#define PAN_WDDM_DXGI_MPO_HIGH_FILTER 0x0100u
#define PAN_WDDM_DXGI_MPO_ROTATION 0x0200u
#define PAN_WDDM_DXGI_MPO_SHARED 0x1000u
#define PAN_WDDM_DXGI_MPO_IMMEDIATE 0x2000u
#define PAN_WDDM_DXGI_MPO_PLANE0_FOR_VIRTUAL_MODE_ONLY 0x4000u

/* 内核能力位换成 DXGI 能力位：九个同义的位逐个换。返回值已含 RGB；组 0 再加 RGB
 * 无变化，组 1 另加 YUV。StretchRGB、StretchYUV 在 DXGI 一侧没有对应位（能否拉伸
 * 由两个倍率表达），Version3DDISupport 是内核接口版本，不是平面能力，三者都不进。
 * 内核报 0x54（垂直翻转、拉伸 RGB、双线性滤波）时换成 0xA2（垂直翻转、双线性滤波、
 * RGB），组 1 另加 YUV 得 0xE2。 */
static inline unsigned
pan_wddm_mpo_feature_caps_from_kmt(unsigned kmt_caps)
{
   static const struct {
      unsigned kmt;
      unsigned dxgi;
   } map[] = {
      { PAN_WDDM_KMT_MPO_ROTATION, PAN_WDDM_DXGI_MPO_ROTATION },
      { PAN_WDDM_KMT_MPO_ROTATION_WITHOUT_INDEPENDENT_FLIP,
        PAN_WDDM_DXGI_MPO_ROTATION_WITHOUT_INDEPENDENT_FLIP },
      { PAN_WDDM_KMT_MPO_VERTICAL_FLIP, PAN_WDDM_DXGI_MPO_VERTICAL_FLIP },
      { PAN_WDDM_KMT_MPO_HORIZONTAL_FLIP, PAN_WDDM_DXGI_MPO_HORIZONTAL_FLIP },
      { PAN_WDDM_KMT_MPO_BILINEAR_FILTER, PAN_WDDM_DXGI_MPO_BILINEAR_FILTER },
      { PAN_WDDM_KMT_MPO_HIGH_FILTER, PAN_WDDM_DXGI_MPO_HIGH_FILTER },
      { PAN_WDDM_KMT_MPO_SHARED, PAN_WDDM_DXGI_MPO_SHARED },
      { PAN_WDDM_KMT_MPO_IMMEDIATE, PAN_WDDM_DXGI_MPO_IMMEDIATE },
      { PAN_WDDM_KMT_MPO_PLANE0_FOR_VIRTUAL_MODE_ONLY,
        PAN_WDDM_DXGI_MPO_PLANE0_FOR_VIRTUAL_MODE_ONLY },
   };
   unsigned dxgi = PAN_WDDM_DXGI_MPO_RGB;
   unsigned i;

   for (i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
      if ((kmt_caps & map[i].kmt) != 0)
         dxgi |= map[i].dxgi;
   }
   return dxgi;
}

/* DXGI_DDI_MULTIPLANE_OVERLAY_GROUP_CAPS 的五个字段 [SDK: um/dxgiddi.h]。 */
struct pan_wddm_mpo_group_caps {
   unsigned num_planes;
   float max_stretch_factor;
   float max_shrink_factor;
   unsigned overlay_caps;
   unsigned stereo_caps;
};

/* 组能力的结论：答出组 0、组号越界、没有能力组（能力查询报 0 组）三种。后两种的
 * 五个字段全为 0，调用方写原因。 */
enum pan_wddm_mpo_group_result {
   PAN_WDDM_MPO_GROUP_OK = 0,
   PAN_WDDM_MPO_GROUP_INDEX,
   PAN_WDDM_MPO_GROUP_NONE,
};

/* 组能力折算（文件头第三节）与能力查询用同一份内核回答。组号不小于能力组个数
 * 时不答。立体能力恒 0：内核与本驱动都不做立体叠加。 */
static inline enum pan_wddm_mpo_group_result
pan_wddm_mpo_group_caps_for(const struct pan_wddm_mpo_kernel_caps *kernel,
                            unsigned group_index,
                            struct pan_wddm_mpo_group_caps *out)
{
   const struct pan_wddm_mpo_caps caps = pan_wddm_mpo_caps_for(kernel);

   out->num_planes = 0;
   out->max_stretch_factor = 0.0f;
   out->max_shrink_factor = 0.0f;
   out->overlay_caps = 0;
   out->stereo_caps = 0;
   if (caps.num_capability_groups == 0)
      return PAN_WDDM_MPO_GROUP_NONE;
   if (group_index >= caps.num_capability_groups)
      return PAN_WDDM_MPO_GROUP_INDEX;
   out->num_planes = caps.max_planes;
   out->max_stretch_factor = kernel->max_stretch_factor;
   out->max_shrink_factor = kernel->max_shrink_factor;
   out->overlay_caps = pan_wddm_mpo_feature_caps_from_kmt(kernel->overlay_caps);
   return PAN_WDDM_MPO_GROUP_OK;
}

/* 带 YUV 平面的能力折算（文件头第三节）内核没有答成、MaxPlanes 或
 * MaxRGBPlanes 为 0 时与 pan_wddm_mpo_caps_for 逐项相同；否则平面数取
 * MaxPlanes（上限 8），能力组报 1 + (max_yuv_planes > 0) 组。
 * MaxYUVPlanes 不在 pan_wddm_mpo_kernel_caps 里（D3D12 用户态驱动不用它，结构体
 * 保持原样），由调用方单独传入。 */
static inline struct pan_wddm_mpo_caps
pan_wddm_mpo_caps_for_yuv(const struct pan_wddm_mpo_kernel_caps *kernel,
                          unsigned max_yuv_planes)
{
   struct pan_wddm_mpo_caps caps = pan_wddm_mpo_caps_for(kernel);

   if (caps.max_planes == 0)
      return caps;
   caps.max_planes = kernel->max_planes > PAN_WDDM_MPO_MAX_PLANES
                        ? PAN_WDDM_MPO_MAX_PLANES
                        : kernel->max_planes;
   caps.num_capability_groups = max_yuv_planes > 0 ? 2 : 1;
   return caps;
}

/* 组能力折算（含 YUV 组，文件头第三节）组的个数与 pan_wddm_mpo_caps_for_yuv
 * 相同。组 0 是 RGB 平面，平面数取 min(MaxRGBPlanes, 8)；组 1 是 YUV 平面，平面
 * 数取 min(max_yuv_planes, 8)，能力位是同一份内核位换算再加 YUV，内核没有报
 * StretchYUV 时放大倍率写 1.0。两个倍率与其余能力位取内核原值。组号越界、没有
 * 能力组时五个字段全为 0。 */
static inline enum pan_wddm_mpo_group_result
pan_wddm_mpo_group_caps_for_yuv(const struct pan_wddm_mpo_kernel_caps *kernel,
                                unsigned max_yuv_planes, unsigned group_index,
                                struct pan_wddm_mpo_group_caps *out)
{
   const struct pan_wddm_mpo_caps caps =
      pan_wddm_mpo_caps_for_yuv(kernel, max_yuv_planes);

   out->num_planes = 0;
   out->max_stretch_factor = 0.0f;
   out->max_shrink_factor = 0.0f;
   out->overlay_caps = 0;
   out->stereo_caps = 0;
   if (caps.num_capability_groups == 0)
      return PAN_WDDM_MPO_GROUP_NONE;
   if (group_index >= caps.num_capability_groups)
      return PAN_WDDM_MPO_GROUP_INDEX;

   out->max_shrink_factor = kernel->max_shrink_factor;
   out->overlay_caps = pan_wddm_mpo_feature_caps_from_kmt(kernel->overlay_caps);
   if (group_index == 0) {
      out->num_planes = kernel->max_rgb_planes > PAN_WDDM_MPO_MAX_PLANES
                           ? PAN_WDDM_MPO_MAX_PLANES
                           : kernel->max_rgb_planes;
      out->overlay_caps |= PAN_WDDM_DXGI_MPO_RGB;
      out->max_stretch_factor = kernel->max_stretch_factor;
   } else {
      out->num_planes = max_yuv_planes > PAN_WDDM_MPO_MAX_PLANES
                           ? PAN_WDDM_MPO_MAX_PLANES
                           : max_yuv_planes;
      out->overlay_caps |= PAN_WDDM_DXGI_MPO_YUV;
      /* 没报 StretchYUV 时这个组的平面不能拉伸，倍率报 1.0 */
      out->max_stretch_factor =
         (kernel->overlay_caps & PAN_WDDM_KMT_MPO_STRETCH_YUV) != 0
            ? kernel->max_stretch_factor
            : 1.0f;
   }
   return PAN_WDDM_MPO_GROUP_OK;
}

/* 格式能力位 MULTIPLANE_OVERLAY 的格式表：B8G8R8A8、B8G8R8X8、R8G8B8A8 三族的
 * 九个成员（TYPELESS、UNORM 与 _SRGB）。VOP2 的叠加窗口只收线性 RGB，内核的叠加
 * 核对只收换算成 A8R8G8B8、X8R8G8B8、A8B8G8R8 的格式。这一位只说格式本身，能不能
 * 叠由内核的叠加能力与逐平面核对回答。 */
static inline bool
pan_wddm_mpo_overlay_format(unsigned dxgi_format)
{
   switch (dxgi_format) {
   case PAN_WDDM_DXGI_R8G8B8A8_TYPELESS:
   case PAN_WDDM_DXGI_R8G8B8A8_UNORM:
   case PAN_WDDM_DXGI_R8G8B8A8_UNORM_SRGB:
   case PAN_WDDM_DXGI_B8G8R8A8_TYPELESS:
   case PAN_WDDM_DXGI_B8G8R8A8_UNORM:
   case PAN_WDDM_DXGI_B8G8R8A8_UNORM_SRGB:
   case PAN_WDDM_DXGI_B8G8R8X8_TYPELESS:
   case PAN_WDDM_DXGI_B8G8R8X8_UNORM:
   case PAN_WDDM_DXGI_B8G8R8X8_UNORM_SRGB:
      return true;
   default:
      return false;
   }
}

/* 叠加窗口收的两个视频格式的 DXGI 格式值 [SDK: shared/dxgiformat.h]。P010 与
 * AYUV 的取值为核对与日志分档用，不入叠加格式表（文件头第三节）。 */
#define PAN_WDDM_DXGI_AYUV 100u
#define PAN_WDDM_DXGI_NV12 103u
#define PAN_WDDM_DXGI_P010 104u
#define PAN_WDDM_DXGI_YUY2 107u

/* 格式能力位 MULTIPLANE_OVERLAY 的视频格式表：Esmart 叠加窗口能扫的两种线性
 * YUV。NV12 是 4:2:0 半平面，YUY2 是打包 4:2:2；两者的分配与内核描述见主仓库
 * driver/surfdesc.h 与 driver/dispout_mpo_calc.c 的 RkgDispCalcMpoYuvFormat。 */
static inline bool
pan_wddm_mpo_overlay_format_yuv(unsigned dxgi_format)
{
   return dxgi_format == PAN_WDDM_DXGI_NV12 || dxgi_format == PAN_WDDM_DXGI_YUY2;
}

/* 叠加颜色空间的收下集合（文件头第三节）RGB 三族收 0 与 12；NV12、YUY2 收
 * 5、6、7、8、13、16。其余格式不报叠加，一律不收；取值不在上面的表里也不收
 * （含 4 RESERVED 与 CUSTOM 0xFFFFFFFF）
 * [SDK: shared/d3dukmdt.h 的 D3DDDI_COLOR_SPACE_TYPE]。 */
static inline bool
pan_wddm_mpo_overlay_color_space_ok(unsigned dxgi_format, unsigned color_space)
{
   if (pan_wddm_mpo_overlay_format_yuv(dxgi_format)) {
      switch (color_space) {
      case 5:  /* YCBCR_FULL_G22_NONE_P709_X601 */
      case 6:  /* YCBCR_STUDIO_G22_LEFT_P601 */
      case 7:  /* YCBCR_FULL_G22_LEFT_P601 */
      case 8:  /* YCBCR_STUDIO_G22_LEFT_P709 */
      case 13: /* YCBCR_STUDIO_G2084_LEFT_P2020 */
      case 16: /* YCBCR_STUDIO_G2084_TOPLEFT_P2020 */
         return true;
      default:
         return false;
      }
   }
   if (pan_wddm_mpo_overlay_format(dxgi_format))
      return color_space == 0u ||    /* RGB_FULL_G22_NONE_P709 */
             color_space == 12u;     /* RGB_FULL_G2084_NONE_P2020 */
   return false;
}

/* 1.2 平面属性的 YCbCrFlags 换成 D3DDDI_COLOR_SPACE_TYPE（文件头第三节）
 * [SDK: um/dxgiddi.h 的 DXGI_DDI_MULTIPLANE_OVERLAY_YCbCr_FLAGS]。限幅
 * （NOMINAL_RANGE）与 BT.709 两位组合出四种 SDR 颜色空间；xvYCC（0x4）与未定义
 * 位没有对应的颜色空间，返回假且不写 *color_space。color_space 可以为 NULL。 */
static inline bool
pan_wddm_mpo_color_space_from_ycbcr_flags(unsigned flags, unsigned *color_space)
{
   unsigned cs;

   if ((flags & ~0x7u) != 0u || (flags & 0x4u) != 0u)
      return false;
   if ((flags & 0x1u) != 0u)
      cs = (flags & 0x2u) != 0u ? 8u : 6u;
   else
      cs = (flags & 0x2u) != 0u ? 9u : 7u;
   if (color_space != NULL)
      *color_space = cs;
   return true;
}

/* ---- 四、主表面分配的源号 ------------------------------------------------- */

/* 没有源号可给时运行时写的值 D3DDDI_ID_UNINITIALIZED
 * [SDK: shared/d3dukmdt.h]。 */
#define PAN_WDDM_DDI_ID_UNINITIALIZED 0xFFFFFFFFu

/* 带 Primary 位的分配填进 D3DDDI_ALLOCATIONINFO2.VidPnSourceId 的源号。
 * desc_source_id 是主表面描述里运行时给的源号；没有描述可取时（D3D12 的建堆 DDI
 * 不带主表面描述）传 PAN_WDDM_DDI_ID_UNINITIALIZED。有效源号照抄：直接翻转要求两份
 * 托管主表面同一个源。无效源号改填 0：dxgkrnl 对带 Primary 的分配要求源号小于设备
 * 显示源个数，0xFFFFFFFF 恒不满足，建分配回 STATUS_INVALID_PARAMETER、内核驱动
 * 收不到（D3D 用户态驱动开发板实测）0 是适配器的第一个显示源，任何设备都认
 * [参考: ext-src/graphics-driver-samples/render-only-sample/rosumd/
 * RosUmdDevice.cpp 恒填 0]。 */
static inline unsigned
pan_wddm_display_primary_source_id(unsigned desc_source_id)
{
   return desc_source_id == PAN_WDDM_DDI_ID_UNINITIALIZED ? 0u : desc_source_id;
}

/* ---- 五、线性行距的对齐 --------------------------------------------------- */

/* 共享与可显示线性表面第 0 级行距的对齐字节数，出处是主仓库契约头
 * driver/rk3588gpu_wddm.h §15 的 RKG_SURF_PITCH_ALIGN（创建口径 256）：内核的标准
 * 分配按它对齐行距（driver/stdalloc.h 的 RKG_STD_PITCH_ALIGN），显示路径按同一值
 * 核对扫描缓冲行距（driver/dispout_calc.c 的 RkgDispCalcPrimaryPitch）。两个前端
 * 都用这一个值：D3D 用户态驱动的共享资源把它交给 panfrost 的布局函数，D3D12 用户态
 * 驱动的可显示资源按它算行距。本头只含标准头，PanVK 与两个前端的纯逻辑头都包含它，
 * 所以不引契约头，值由 d3d12_shared_rules.h 的 static_assert 核对。 */
#define PAN_WDDM_DISPLAY_PITCH_ALIGN 256u

/* ---- 六、内核是否允许 AFBC 主表面 ----------------------------------------- */

/* 适配器私有信息 VERSION 应答里硬件事实 hw.flags 的两位，与主仓库契约头
 * driver/rk3588gpu_uapi.h 的 RKGPU_ADAPTER_HW_F_AFBC_KNOWN、_AFBC_SCANOUT 同值
 * （包含方用 static_assert 核对）。KNOWN：驱动报告了 SCANOUT 一位；SCANOUT：每个
 * 口的桌面窗口都是 Cluster 窗口。 */
#define PAN_WDDM_ADAPTER_HW_F_AFBC_KNOWN 0x4u
#define PAN_WDDM_ADAPTER_HW_F_AFBC_SCANOUT 0x8u

/* 载荷含硬件事实时的字节数（struct rkgpu_version 152 字节加 struct
 * rkgpu_adapter_hw 16 字节），与契约头 driver/rk3588gpu_wddm.h 的
 * RKG_QAI_VERSION_BYTES_HW 同值。载荷短于它时应答里没有 hw.flags。 */
#define PAN_WDDM_QAI_VERSION_BYTES_HW 168u

/* 内核的报告是否允许把 dwm 主表面按 AFBC 建；内核没有报告叠加窗口一件（旧内核）时
 * 也用于所有可显示资源（经 pan_wddm_afbc_app_kernel_allows）。判定次序固定：
 *   应答不可用（qai_ok 为假）、载荷不足 168 字节或 hw_flags 没有 KNOWN → 真：
 *   内核没有报告这一项，按 AFBC 的缺省，*why 不写；
 *   有 KNOWN 没有 SCANOUT → 假，*why 给原因串（以 "kernel: " 开头，D3D 用户态驱动
 *   按这个前缀拼日志行）
 *   其余 → 真，*why 不写。
 * 应答根本读不到时怎样处理由前端决定：D3D 用户态驱动按真，D3D12 用户态驱动在调用
 * 本函数之前按线性处理。why 可以为 NULL。 */
static inline bool
pan_wddm_afbc_primary_kernel_allows(bool qai_ok, unsigned payload,
                                    unsigned hw_flags, const char **why)
{
   const char *unused;
   const char **out = (why != NULL) ? why : &unused;

   *out = NULL;
   if (!qai_ok || payload < PAN_WDDM_QAI_VERSION_BYTES_HW ||
       (hw_flags & PAN_WDDM_ADAPTER_HW_F_AFBC_KNOWN) == 0u)
      return true;
   if ((hw_flags & PAN_WDDM_ADAPTER_HW_F_AFBC_SCANOUT) == 0u) {
      *out = "kernel: a port's desktop window is not a cluster window";
      return false;
   }
   return true;
}

/* 应用可显示缓冲的两位与两个字段，与契约头 driver/rk3588gpu_uapi.h 的
 * RKGPU_ADAPTER_HW_F_AFBC_OVL_KNOWN、_AFBC_OVL_SCANOUT 与 RKGPU_ADAPTER_HW_AFBC_OVL_*
 * 同值（包含方用 static_assert 核对）。OVL_KNOWN：驱动报告了下一位与两个字段；
 * OVL_SCANOUT：每个有叠加池的口，池的第一层叠加窗口都是 Cluster 窗口（没有池的口
 * 不设条件）。有 OVL_KNOWN 没有 OVL_SCANOUT 时 PORT 字段（bit 7..6）是第一个不
 * 满足的口号，WIN 字段（bit 11..8）是它的第一层叠加窗口编号；其余情况两个字段为
 * 0、不读。 */
#define PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_KNOWN 0x10u
#define PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_SCANOUT 0x20u
#define PAN_WDDM_ADAPTER_HW_AFBC_OVL_PORT_SHIFT 6u
#define PAN_WDDM_ADAPTER_HW_AFBC_OVL_PORT_MASK 0x3u
#define PAN_WDDM_ADAPTER_HW_AFBC_OVL_WIN_SHIFT 8u
#define PAN_WDDM_ADAPTER_HW_AFBC_OVL_WIN_MASK 0xFu

/* 内核的窗口编号与名字，与主仓库 driver/dispout_regs.h 的 RKG_DISP_WIN_* 同值
 * （编号 = 设备树 plane-mask 的位号；4、5 没有窗口）。X(编号, 名字)。 */
#define PAN_WDDM_DISPLAY_WINDOWS(X) \
   X(0, "CLUSTER0") X(1, "CLUSTER1") X(2, "ESMART0") X(3, "ESMART1") \
   X(6, "CLUSTER2") X(7, "CLUSTER3") X(8, "ESMART2") X(9, "ESMART3")

/* 窗口编号的名字（日志用）表外的编号回 "unknown"。 */
static inline const char *
pan_wddm_display_window_name(unsigned win)
{
   switch (win) {
#define PAN_WDDM_WIN_NAME_CASE(n, s) case n: return s;
   PAN_WDDM_DISPLAY_WINDOWS(PAN_WDDM_WIN_NAME_CASE)
#undef PAN_WDDM_WIN_NAME_CASE
   default:
      return "unknown";
   }
}

/* 有 OVL_KNOWN 没有 OVL_SCANOUT 时的原因串：写出两个字段里的口号与窗口名，格式照
 * dwm 主表面那一条（以 "kernel: " 开头）。串是常量，调用方可以长期持有指针。 */
static inline const char *
pan_wddm_afbc_overlay_why(unsigned hw_flags)
{
   const unsigned port = (hw_flags >> PAN_WDDM_ADAPTER_HW_AFBC_OVL_PORT_SHIFT) &
                         PAN_WDDM_ADAPTER_HW_AFBC_OVL_PORT_MASK;
   const unsigned win = (hw_flags >> PAN_WDDM_ADAPTER_HW_AFBC_OVL_WIN_SHIFT) &
                        PAN_WDDM_ADAPTER_HW_AFBC_OVL_WIN_MASK;
#define PAN_WDDM_OVL_WHY(p, s) \
   "kernel: port " #p " overlay window " s " is not a cluster window"
#define PAN_WDDM_OVL_WHY_CASE0(n, s) case n: return PAN_WDDM_OVL_WHY(0, s);
#define PAN_WDDM_OVL_WHY_CASE1(n, s) case n: return PAN_WDDM_OVL_WHY(1, s);
   if (port == 0u) {
      switch (win) {
      PAN_WDDM_DISPLAY_WINDOWS(PAN_WDDM_OVL_WHY_CASE0)
      default:
         return PAN_WDDM_OVL_WHY(0, "unknown");
      }
   }
   if (port == 1u) {
      switch (win) {
      PAN_WDDM_DISPLAY_WINDOWS(PAN_WDDM_OVL_WHY_CASE1)
      default:
         return PAN_WDDM_OVL_WHY(1, "unknown");
      }
   }
#undef PAN_WDDM_OVL_WHY_CASE1
#undef PAN_WDDM_OVL_WHY_CASE0
#undef PAN_WDDM_OVL_WHY
   return "kernel: a port's first overlay window is not a cluster window";
}

/* 内核的报告是否允许把应用的可显示缓冲（含 dwm 自己的交换链缓冲）按 AFBC 建。这类
 * 缓冲可能由叠加窗口扫描，也可能在层 0 由桌面窗口扫描，两件都要满足。判定次序固定：
 *   先按 pan_wddm_afbc_primary_kernel_allows 判桌面窗口一件，假时照它回假，*why
 *   给它的原因串；
 *   应答不可用、载荷不足 168 字节或 hw_flags 没有 OVL_KNOWN → 真（内核没有报告
 *   叠加窗口一件，与改前相同），*why 不写；
 *   有 OVL_KNOWN 没有 OVL_SCANOUT → 假，*why 给 pan_wddm_afbc_overlay_why 的串；
 *   其余 → 真，*why 不写。
 * why 可以为 NULL。 */
static inline bool
pan_wddm_afbc_app_kernel_allows(bool qai_ok, unsigned payload,
                                unsigned hw_flags, const char **why)
{
   const char *unused;
   const char **out = (why != NULL) ? why : &unused;

   if (!pan_wddm_afbc_primary_kernel_allows(qai_ok, payload, hw_flags, out))
      return false;
   if (!qai_ok || payload < PAN_WDDM_QAI_VERSION_BYTES_HW ||
       (hw_flags & PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_KNOWN) == 0u)
      return true;
   if ((hw_flags & PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_SCANOUT) == 0u) {
      *out = pan_wddm_afbc_overlay_why(hw_flags);
      return false;
   }
   return true;
}

#ifdef __cplusplus
}
#endif

#endif /* PAN_WDDM_DISPLAY_H */
