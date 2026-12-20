/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdResPolicy.h --
 *    职责：共享分配分类、UMA/平铺、打开方还原、映射失败与拷贝拆分及 AFBC 资源策略。
 */
#pragma once

#ifndef D3D10UMD_UMD_RES_POLICY_H
#define D3D10UMD_UMD_RES_POLICY_H

#include <stdint.h>
#include <stdio.h>
#include <type_traits>

#include "AfbcPrimary.h"
#include "TileLayout.h"
#include "UmdCaps.h"
#include "UmdPresent.h"

namespace d3d10umd_policy {

/* ---- 共享与主表面分配的分类 ---------------------------------
 *
 * CreateResource 走自建共享分配时，D3DDDI_ALLOCATIONINFO2 的 Primary 位、
 * VidPnSourceId、分配私有标志（RKG_ALLOC_PRIV2.Base.Flags）与主表面描述的
 * NO_SCANOUT 回写由一个纯函数 SharedAllocPlanFor 一次给出（PC 单测第 24 节）。
 * 依据与每条规则的来源：
 *   1. Primary 位：带主表面描述（pPrimaryDesc 非空）即置，与是否共享无关
 *      [参考: ext-src/graphics-driver-samples/render-only-sample/rosumd/
 *      RosUmdDevice.cpp:259-260 的 `Flags.Primary = pCreateResource->pPrimaryDesc
 *      != nullptr`；RosUmdResource.cpp:57-65 把带描述的资源都记成主表面]。
 *      本驱动另外排除间接呈现（DXGI_DDI_PRIMARY_INDIRECT）：这类主表面不经扫描，
 *      由运行时经 pfnPresentCb 合成 [SDK: um/dxgiddi.h]，rosumd 不处理间接
 *      呈现。带可显示杂项位的资源，运行库建分配时恒置 SharedDisplayable，
 *      dxgkrnl 见到它就要求 Primary 位（rk3588gpu-win/docs/external/dxgkrnl/displayable.md 的
 *      "建分配的合取检查"），这一类资源都带主表面描述，与规则 1 一致。
 *   2. VidPnSourceId：只在置 Primary 时填。描述里的源号有效时照抄（直接翻转要求
 *      两份托管主表面同一个源）；运行库给 0xFFFFFFFF（它的"适配器主源"查询没有
 *      答案时的取值）时改填 0——dxgkrnl 对带 Primary 的分配要求源号小于设备的
 *      源数，0xFFFFFFFF 必被拒，0 是第一个源，任何设备都认（同一文档的
 *      VidPnSourceId 一行；rosumd 恒填 0）。改写规则与 D3D12 用户态驱动共用
 *      pan_wddm_display.h 的 pan_wddm_display_primary_source_id。
 *   3. 分配私有标志按"是否共享 × 是否显示候选 × 格式能否扫描"一张表给出：
 *        不共享、带非间接主表面描述          F_SCANOUT（0x8）：内核只放可扫描段
 *        共享、显示候选、格式能扫描          F_DISPLAYABLE | F_NO_CPU_VISIBLE（0x21）
 *        其余                                0：普通共享，内核放段 1
 *      显示候选 = 带可显示杂项位（MISC_SHARED | MISC_DISPLAYABLE_SURFACE），或带
 *      非间接主表面描述。共享分配在 dxgkrnl 里恒带 Shareable 内部位；dxgmms2 对
 *      Shareable + CpuVisible 的分配要求段集合全是光圈段，所以共享的显示候选
 *      不打 F_SCANOUT（内核会报 CpuVisible 并放非光圈的第 2 段），打 0x21：内核
 *      只放第 2 段且不报 CpuVisible（rk3588gpu-win/docs/display/present/independent-flip/
 *      README.md 的"系统为什么拒绝共享分配带 Primary 位"）。
 *      格式能否扫描按 FormatScanoutOkFor：六个 32 位 RGB 线性即可扫描，
 *      R10G10B10A2_UNORM 只有按 AFBC 建时可扫描。内核对可显示候选的换算格式只
 *      保持这几种的选段，其余降回段 1（driver/dispout_calc.c 的
 *      RkgDispCalcAllocSegPlan），用户态先按同一口径分类，分配一次建成。
 *      视频格式资源的两平面格式走 VideoAllocPlanFor：NV12、YUY2 线性可扫描，
 *      P010、AYUV 与其余视频格式不能（VideoFormatScanoutOk）。
 *      不共享的主表面不看格式：格式不能扫描时由规则 4 返回 NO_SCANOUT，运行时不再
 *      对它用翻页式呈现。
 *   4. NO_SCANOUT：带主表面描述且格式不能扫描时在描述的 DriverFlags 置
 *      DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT [SDK: um/dxgiddi.h]；只置位，
 *      不回错。
 * 不走共享路线的资源（软件档、形状不合格、回调缺失时退回设备分配）只用规则 4。 */

/* 分配私有标志的值（主仓库 driver/rk3588gpu_wddm.h 的 RKG_ALLOC_PRIV_F_*；
 * Resource.cpp 用 static_assert 对齐）。 */
static const unsigned DDI_PRIV_F_NO_CPU_VISIBLE = 0x0001u;
static const unsigned DDI_PRIV_F_SCANOUT        = 0x0008u;
static const unsigned DDI_PRIV_F_DISPLAYABLE    = 0x0020u;

/* 能扫描的 32 位 RGB 格式（DXGI 原值，含 _SRGB）[SDK: shared/dxgiformat.h]，
 * 与可显示分配必须支持的另外两个格式 [SDK: shared/dxgiformat.h]。 */
static const unsigned DXGI_FMT_R8G8B8A8_UNORM      = 28u;
static const unsigned DXGI_FMT_R8G8B8A8_UNORM_SRGB = 29u;
static const unsigned DXGI_FMT_B8G8R8A8_UNORM      = 87u;
static const unsigned DXGI_FMT_B8G8R8X8_UNORM      = 88u;
static const unsigned DXGI_FMT_B8G8R8A8_UNORM_SRGB = 91u;
static const unsigned DXGI_FMT_B8G8R8X8_UNORM_SRGB = 93u;
static const unsigned DXGI_FMT_R16G16B16A16_FLOAT  = 10u;
static const unsigned DXGI_FMT_R10G10B10A2_UNORM   = 24u;
/* 视频格式里能进可显示分配的两种 [SDK: shared/dxgiformat.h]。其余视频
 * 格式的 DXGI 常量在第十一节。 */
static const unsigned DXGI_FMT_NV12 = 103u;
static const unsigned DXGI_FMT_YUY2 = 107u;

/* 格式在给定布局下能否扫描。分配分类、主表面的 NO_SCANOUT 与直接翻转询问共用
 * 这一份判定。 */
inline bool
FormatScanoutOkFor(unsigned format, bool afbc)
{
   return d3d10umd_afbc_primary::ScannableWithAfbcFormat(format, afbc);
}

/* 格式能力应答里的"可显示"位（D3DWDDM3_0DDI_FORMAT_SUPPORT_DISPLAYABLE）
 * [SDK: um/d3d10umddi.h]。应用带 MISC_SHARED_DISPLAYABLE 建纹理时，运行库在
 * 调本驱动的 CreateResource 之前按格式能力里的这一位判这个格式能不能建；不报时
 * 请求在校验层按 E_OUTOFMEMORY（0x8007000e）拒，B8G8R8A8_UNORM 例外（经典翻页
 * 格式，运行库不查这一位）。参照驱动（NVIDIA、Intel）在 11_1 与 10_1 下都对
 * 必须支持的格式报这一位（PC 实测 D3D11_FORMAT_SUPPORT2_DISPLAYABLE）。 */
static const unsigned DDI_FORMAT_SUPPORT_DISPLAYABLE = 0x00100000u;

/* CheckFormatSupport 报可显示位的判据（Device.cpp 与单测共用）：规范"必须支持"
 * 的可显示格式里本驱动能建的六种——四种 RGB 与两种视频格式（NV12、YUY2）。
 * 视频格式报位的前提是本驱动能建可显示分类的它们（VideoResource.cpp 的建法、
 * VideoAllocPlanFor 的分类、内核的扫描段规则三处齐全）。P010 与 AYUV 不报：
 * P010 是 16 位样本、AYUV 是打包 4:4:4，内核的"格式可扫描"都不收；能扫描的
 * B8G8R8X8 与三个 _SRGB 也不报，与参照驱动同口径。这一位描述驱动本身的格式
 * 能力，功能等级无关。 */
inline bool
DisplayableFormatOk(unsigned format)
{
   return format == DXGI_FMT_B8G8R8A8_UNORM ||
          format == DXGI_FMT_R8G8B8A8_UNORM ||
          format == DXGI_FMT_R16G16B16A16_FLOAT ||
          format == DXGI_FMT_R10G10B10A2_UNORM ||
          format == DXGI_FMT_NV12 ||
          format == DXGI_FMT_YUY2;
}

/* 主表面描述 DriverFlags 的驱动回写位 [SDK: um/dxgiddi.h] */
static const unsigned DDI_PRIMARY_NO_SCANOUT = 0x00000001u;

/* 运行库的主表面描述在没有主源可答时给的源号（不是合法源号）；值与改写规则在
 * 两个前端共用的 pan_wddm_display.h（经 AfbcPrimary.h 包含）。 */
static const unsigned DDI_PRIMARY_SRC_ID_INVALID = PAN_WDDM_DDI_ID_UNINITIALIZED;

enum SharedAllocClass {
   SHARED_ALLOC_PLAIN = 0,      /* 普通共享：私有标志 0，段 1 */
   SHARED_ALLOC_PRIMARY,        /* 不共享的主表面：F_SCANOUT */
   SHARED_ALLOC_DISPLAYABLE,    /* 共享的显示候选：F_DISPLAYABLE | F_NO_CPU_VISIBLE */
};

inline const char *
SharedAllocClassName(SharedAllocClass c)
{
   switch (c) {
   case SHARED_ALLOC_PLAIN: return "plain";
   case SHARED_ALLOC_PRIMARY: return "primary";
   case SHARED_ALLOC_DISPLAYABLE: return "displayable";
   }
   return "?";
}

/* 分类的输入，全部是运行时原样传来的值与建资源计划的结论。 */
struct SharedAllocInput {
   bool has_primary_desc;        /* pPrimaryDesc 非空 */
   unsigned primary_flags;       /* pPrimaryDesc->Flags（没有描述时 0） */
   unsigned primary_source_id;   /* pPrimaryDesc->VidPnSourceId（没有描述时 0） */
   unsigned misc_flags;          /* DDI MiscFlags */
   unsigned format;              /* DXGI 格式原值 */
   bool afbc;                    /* 按 AFBC 建（建资源计划的结论） */
};

struct SharedAllocPlan {
   SharedAllocClass cls;
   unsigned priv_flags;          /* RKG_ALLOC_PRIV2.Base.Flags */
   bool primary;                 /* D3DDDI_ALLOCATIONINFO2.Flags.Primary */
   unsigned vidpn_source_id;     /* D3DDDI_ALLOCATIONINFO2.VidPnSourceId */
   bool source_id_replaced;      /* 描述源号无效、改填了 0（日志写原因） */
   bool display_candidate;       /* 显示候选（规则 3） */
   bool no_scanout;              /* 在 pPrimaryDesc->DriverFlags 置 NO_SCANOUT */
};

/* 主表面类（私有标志 F_SCANOUT）的判定：不共享、带非间接主表面描述。开发板实测落在这一类的是 dwm 的主表面
 * （MiscFlags 0x20000、带描述）；独占全屏应用的主表面同样如此。内核把带 F_SCANOUT 的分配记成 dwm 主表面，由各口的
 * 桌面窗口扫描（主仓库 driver/dispout_calc.c 的 RkgDispCalcFlipClass）。应用的翻页模型交换链缓冲也带主表面描述
 * （开发板实测 Flags 0x1），但它是共享的（MiscFlags 0x20002），不在这一类。分配分类（下一个函数）与 AFBC 的资源种类
 * （AfbcResourceKindFor）共用这一条，两处的分法不会分叉。纯函数。 */
inline bool
IsScanoutPrimary(unsigned misc_flags, bool has_primary_desc, unsigned primary_flags)
{
   return (misc_flags & DDI_MISC_SHARED) == 0 && has_primary_desc &&
          (primary_flags & DDI_PRIMARY_INDIRECT) == 0;
}

inline SharedAllocPlan
SharedAllocPlanFromScanout(const SharedAllocInput &in, bool scanout_format)
{
   SharedAllocPlan p = { SHARED_ALLOC_PLAIN, 0u, false, 0u, false, false, false };
   const bool shared = (in.misc_flags & DDI_MISC_SHARED) != 0;
   const bool direct_primary =
      in.has_primary_desc && (in.primary_flags & DDI_PRIMARY_INDIRECT) == 0;

   p.display_candidate = IsDisplayableResource(in.misc_flags) || direct_primary;
   if (IsScanoutPrimary(in.misc_flags, in.has_primary_desc, in.primary_flags))
      p.cls = SHARED_ALLOC_PRIMARY;
   else if (shared && p.display_candidate && scanout_format)
      p.cls = SHARED_ALLOC_DISPLAYABLE;

   switch (p.cls) {
   case SHARED_ALLOC_PRIMARY:
      p.priv_flags = DDI_PRIV_F_SCANOUT;
      break;
   case SHARED_ALLOC_DISPLAYABLE:
      p.priv_flags = DDI_PRIV_F_DISPLAYABLE | DDI_PRIV_F_NO_CPU_VISIBLE;
      break;
   default:
      break;
   }

   p.primary = direct_primary;
   if (p.primary) {
      p.vidpn_source_id = pan_wddm_display_primary_source_id(in.primary_source_id);
      p.source_id_replaced = p.vidpn_source_id != in.primary_source_id;
   }
   p.no_scanout = in.has_primary_desc && !scanout_format;
   return p;
}

inline SharedAllocPlan
SharedAllocPlanFor(const SharedAllocInput &in)
{
   return SharedAllocPlanFromScanout(in,
                                     FormatScanoutOkFor(in.format, in.afbc));
}

/* 视频格式的表面能不能扫描。视频表面只有线性一种建法（VideoResource.cpp 写
 * RKG_SURF_MOD_LINEAR），内核的"格式可扫描"按四字符码只收 NV12 与 YUY2 的线性
 * （driver/dispout_calc.c 的 RkgDispSegFormatScannable）；P010 的 16 位样本、
 * AYUV 的打包 4:4:4 与其余六种 YUV 都不收。RGB 不经过这里，走 FormatScanoutOkFor。 */
inline bool
VideoFormatScanoutOk(unsigned format)
{
   return format == DXGI_FMT_NV12 || format == DXGI_FMT_YUY2;
}

/* 视频格式资源（VideoResource.cpp 建的那四种）的分配分类。输入、输出与
 * SharedAllocPlanFor 相同，只有"格式能否扫描"一条换成视频格式的表；四条规则的
 * 其余部分逐条相同（见本节开头）：
 *   共享的显示候选 + 格式能扫描       F_DISPLAYABLE | F_NO_CPU_VISIBLE（0x21）
 *   不共享、带非间接主表面描述        F_SCANOUT（0x8）
 *   其余                              0，内核放段 1
 * 显示候选而格式不能扫描（P010、AYUV）在描述上返回 NO_SCANOUT，与 RGB 的两种换算
 * 格式同一条路。0x21 档的分配 CPU 映射不了，调用点按 AllocPrivCpuInvisible 给导入
 * 的 pipe 资源置 PIPE_RESOURCE_FLAG_UNMAPPABLE；要 CPU 访问的用法由调用点改按
 * 普通共享建（VideoResource.cpp 的 CreateResource）。 */
inline SharedAllocPlan
VideoAllocPlanFor(const SharedAllocInput &in)
{
   return SharedAllocPlanFromScanout(in, VideoFormatScanoutOk(in.format));
}

/* 共享路线的形状判定（CreateResource 的分流条件；回调齐全与硬件档
 * 两个环境条件不在这里，留在调用点）。D3D11.1 扩展资源共享（ExtendedResourceSharing，
 * Microsoft Learn "Direct3D 11.1 Features" 的 "Extended support for shared Texture2D
 * resources"）允许多个 mip、多层的二维纹理，panfrost 的线性隐式布局也算得出
 * （pan_layout.c / pan_mod.c：nr_slices 逐级累加、array_stride × array_size，纯函数），
 * 所以形状放宽到：二维（gallium 对二维数组另编 PIPE_TEXTURE_2D_ARRAY，两个都算）、
 * 单采样、mip 1..15、层数 1..2048。上限取 D3D11 的能力值 [SDK: um/d3d11.h]；
 * 私有数据是跨进程来的，打开方同样拿这两个数当不可信输入的上限。
 * 多重采样与别的维度不收（任务单"起点"第 4 条"即使 ExtendedResourceSharing=1 也
 * 不能共享"）。带共享标志但驱动做不到的组合（深度模板、RESOURCE_CLAMP、可映射
 * 用法、TEXTURECUBE）按 DDI 回错；本函数只定"走不走自建分配"，
 * 不收的组合照旧退回设备分配。单测第 27 节。 */
static const unsigned SHARED_TARGET_2D = 2;        /* PIPE_TEXTURE_2D */
static const unsigned SHARED_TARGET_2D_ARRAY = 7;  /* PIPE_TEXTURE_2D_ARRAY */
static const unsigned SHARED_MAX_MIP_LEVELS = 15u;   /* D3D11_REQ_MIP_LEVELS */
static const unsigned SHARED_MAX_ARRAY_SIZE = 2048u; /* D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION */

inline bool
SharedAllocShapeOk(unsigned target, unsigned mip_levels,
                   unsigned array_size, unsigned sample_count)
{
   return (target == SHARED_TARGET_2D || target == SHARED_TARGET_2D_ARRAY) &&
          mip_levels >= 1 && mip_levels <= SHARED_MAX_MIP_LEVELS &&
          array_size >= 1 && array_size <= SHARED_MAX_ARRAY_SIZE &&
          sample_count <= 1;
}

/* ---- 共享请求的不可共享组合判定（CreateResource 与
 *      CreateResource11 调用，文件头第十六节） ---------------------------- */

/* d3d10umddi.h 的位值与取值，写死避免单测要 WDK 头（Resource.cpp 用
 * static_assert 对齐，做法同上面 DDI_MISC_SHARED）。[SDK: um/d3d10umddi.h]
 * TEXTURECUBE（0x4）与 SHARED_KEYEDMUTEX（0x100）在 DDI 枚举里是保留位——运行时
 * 原样把这两位传给驱动（API 的 MISC_TEXTURECUBE / MISC_SHARED_KEYEDMUTEX），
 * CreateResource11 的杂项位检查单独放行 KEYEDMUTEX 再折叠。 */
static const unsigned DDI_MISC_AUTO_GEN_MIP_MAP    = 0x00000001u;
static const unsigned DDI_MISC_TEXTURECUBE         = 0x00000004u;  /* 枚举保留位 */
static const unsigned DDI_MISC_DISCARD_ON_PRESENT  = 0x00000008u;
static const unsigned DDI_MISC_RESOURCE_CLAMP      = 0x00000080u;
static const unsigned DDI_MISC_SHARED_KEYEDMUTEX   = 0x00000100u;  /* 枚举保留位 */
static const unsigned DDI_MISC_REMOTE              = 0x00000400u;
static const unsigned DDI_MISC_RESTRICTED_CONTENT  = 0x00000800u;
static const unsigned DDI_MISC_RESTRICT_SHARED_RESOURCE_DRIVER = 0x00001000u;
static const unsigned DDI_MISC_CROSS_ADAPTER       = 0x00002000u;
static const unsigned DDI_MISC_HW_PROTECTED        = 0x00010000u;
static const unsigned DDI_MISC_CONTAINS_HW_PROTECTED = 0x00040000u;
static const unsigned DDI_BIND_DEPTH_STENCIL       = 0x00000040u;
static const unsigned DDI_BIND_DECODER             = 0x00000200u;
static const unsigned DDI_DIMENSION_TEXTURECUBE    = 5u;   /* D3D10DDIRESOURCE_TEXTURECUBE */
static const unsigned DDI_USAGE_DEFAULT            = 0u;   /* D3D10_DDI_USAGE_DEFAULT */
static const unsigned DDI_USAGE_IMMUTABLE          = 1u;
static const unsigned DDI_USAGE_DYNAMIC            = 2u;
static const unsigned DDI_USAGE_STAGING            = 3u;

/* 视频格式的 DXGI 常量（10 个）[SDK: shared/dxgiformat.h]。
 * 四种视频格式（NV12、P010、YUY2、AYUV）由 VideoResource.cpp
 * 建单份分配与平面别名，可共享，不再拒；其余六种（Y410、Y416、P016、Y210、
 * Y216、NV11）本工作流没有对应路径，带共享标志仍按不支持回错。NV12 与 YUY2
 * 两个常量在第六节（可显示格式与视频表面的分配分类要用）。 */
static const unsigned DXGI_FMT_AYUV = 100u;
static const unsigned DXGI_FMT_Y410 = 101u;
static const unsigned DXGI_FMT_Y416 = 102u;
static const unsigned DXGI_FMT_P010 = 104u;
static const unsigned DXGI_FMT_P016 = 105u;
static const unsigned DXGI_FMT_Y210 = 108u;
static const unsigned DXGI_FMT_Y216 = 109u;
static const unsigned DXGI_FMT_NV11 = 110u;
/* 仍拒绝的六种 YUV：四种视频格式之外的、没有对应建资源与打开路径的。 */
static const unsigned DDI_FMT_YUV[] = {
   DXGI_FMT_Y410, DXGI_FMT_Y416, DXGI_FMT_P016,
   DXGI_FMT_Y210, DXGI_FMT_Y216, DXGI_FMT_NV11,
};

/* 两个 CreateResource 入口的公共字段（D3D10DDIARG_CREATERESOURCE 与
 * D3D11DDIARG_CREATERESOURCE 同名同型）。格式与标志都取 DDI 原值。 */
struct SharedRejectInput {
   unsigned misc_flags;    /* D3D10_DDI_RESOURCE_MISC_FLAG */
   unsigned bind_flags;    /* D3D10_DDI_RESOURCE_BIND_FLAG */
   unsigned usage;         /* D3D10_DDI_RESOURCE_USAGE */
   unsigned sample_count;  /* SampleDesc.Count */
   unsigned dimension;     /* D3D10DDIRESOURCE_TYPE */
   unsigned format;        /* DXGI_FORMAT */
};

/* 拒绝原因。次序即判定的优先次序：一个请求命中几条时，日志写排在前面的那条。
 * 拒绝集 = 任务单"起点"第 4 条第三点（即使 ExtendedResourceSharing = 1 也不能
 * 共享）+ 第 5 条（范围外：六种 YUV、受保护内容）。四种视频格式与 BIND_DECODER
 * 可共享、不拒（VideoResource.cpp 建单份分配、两侧同一布局）。
 * 其余位（AUTO_GEN_MIP_MAP、DISCARD_ON_PRESENT、CROSS_ADAPTER、TILED 一类）不在
 * 这两组清单里，不在这里判——TILED / TILE_POOL 等位由 CreateResource11 的杂项位
 * 检查按旧口径拒（E_OUTOFMEMORY），行为与改前一致。 */
enum SharedRejectReason {
   SHARED_REJECT_NONE = 0,          /* 不拒：没带共享标志，或组合做得到 */
   SHARED_REJECT_DEPTH_STENCIL,     /* BIND_DEPTH_STENCIL（第 4 条第三点） */
   SHARED_REJECT_MULTISAMPLE,       /* SampleDesc.Count > 1（第 4 条第三点） */
   SHARED_REJECT_RESOURCE_CLAMP,    /* MISC_RESOURCE_CLAMP（第 4 条第三点） */
   SHARED_REJECT_USAGE_MAPPABLE,    /* 可映射用法：IMMUTABLE / DYNAMIC / STAGING（第 4 条第三点） */
   SHARED_REJECT_TEXTURECUBE,       /* MISC_TEXTURECUBE 或 TEXTURECUBE 维度（第 4 条第三点） */
   SHARED_REJECT_YUV_FORMAT,        /* 六种 YUV（第 5 条，无对应建资源与打开路径） */
   SHARED_REJECT_PROTECTED_CONTENT, /* 受保护内容一组（第 5 条）：RESTRICTED_CONTENT /
                                       RESTRICT_SHARED_RESOURCE_DRIVER / HW_PROTECTED /
                                       CONTAINS_HW_PROTECTED */
};

inline SharedRejectReason
SharedRejectFor(const SharedRejectInput &in)
{
   /* 只判带共享标志的请求。KEYEDMUTEX 位含共享语义（CreateResource11 折叠成
    * SHARED 前先到这里），一起当共享请求。不带共享标志的资源行为不变。 */
   if ((in.misc_flags & (DDI_MISC_SHARED | DDI_MISC_SHARED_KEYEDMUTEX)) == 0)
      return SHARED_REJECT_NONE;
   if (in.bind_flags & DDI_BIND_DEPTH_STENCIL)
      return SHARED_REJECT_DEPTH_STENCIL;
   if (in.sample_count > 1)
      return SHARED_REJECT_MULTISAMPLE;
   if (in.misc_flags & DDI_MISC_RESOURCE_CLAMP)
      return SHARED_REJECT_RESOURCE_CLAMP;
   if (in.usage != DDI_USAGE_DEFAULT)
      return SHARED_REJECT_USAGE_MAPPABLE;
   if ((in.misc_flags & DDI_MISC_TEXTURECUBE) ||
       in.dimension == DDI_DIMENSION_TEXTURECUBE)
      return SHARED_REJECT_TEXTURECUBE;
   for (unsigned i = 0; i < sizeof(DDI_FMT_YUV) / sizeof(DDI_FMT_YUV[0]); i++) {
      if (in.format == DDI_FMT_YUV[i])
         return SHARED_REJECT_YUV_FORMAT;
   }
   if (in.misc_flags & (DDI_MISC_RESTRICTED_CONTENT |
                        DDI_MISC_RESTRICT_SHARED_RESOURCE_DRIVER |
                        DDI_MISC_HW_PROTECTED |
                        DDI_MISC_CONTAINS_HW_PROTECTED))
      return SHARED_REJECT_PROTECTED_CONTENT;
   return SHARED_REJECT_NONE;
}

/* DXGI_DDI_ERR_UNSUPPORTED [SDK: shared/winerror.h]，写死避免单测要 SDK
 * 头（Resource.cpp 用 static_assert 对齐） */
static const unsigned DDI_ERR_UNSUPPORTED = 0x887B0002u;

/* E_OUTOFMEMORY [SDK: shared/winerror.h]，写死避免单测要 SDK 头 */
static const unsigned DDI_E_OUTOFMEMORY = 0x8007000Eu;

/* 拒绝时经 pfnSetErrorCb 交给运行时的错误码；NONE 返回 0（不回错）。每一类拒绝
 * 都返回 E_OUTOFMEMORY：CreateResource 无条件允许的拒绝码，运行时让建资源失败、
 * 设备不被移除。DXGI_DDI_ERR_UNSUPPORTED 在开发板被当作致命错误（共享深度纹理
 * 之后设备移除）。依据见文件头第十六节 */
inline unsigned
SharedRejectDdiError(SharedRejectReason reason)
{
   return reason == SHARED_REJECT_NONE ? 0u : DDI_E_OUTOFMEMORY;
}

/* 拒绝原因的文本（日志与单测共用；程序输出用英文，写法见 SharedSync.h）。 */
inline void
SharedRejectText(char *buf, size_t len, SharedRejectReason reason)
{
   switch (reason) {
   case SHARED_REJECT_DEPTH_STENCIL:
      snprintf(buf, len, "BindFlags has DEPTH_STENCIL "
               "(not shareable even with ExtendedResourceSharing=1)");
      break;
   case SHARED_REJECT_MULTISAMPLE:
      snprintf(buf, len, "SampleDesc.Count > 1 "
               "(multisample not shareable even with ExtendedResourceSharing=1)");
      break;
   case SHARED_REJECT_RESOURCE_CLAMP:
      snprintf(buf, len, "MiscFlags has RESOURCE_CLAMP "
               "(not shareable even with ExtendedResourceSharing=1)");
      break;
   case SHARED_REJECT_USAGE_MAPPABLE:
      snprintf(buf, len, "Usage is mappable (IMMUTABLE/DYNAMIC/STAGING) "
               "(not shareable even with ExtendedResourceSharing=1)");
      break;
   case SHARED_REJECT_TEXTURECUBE:
      snprintf(buf, len, "TEXTURECUBE "
               "(not shareable even with ExtendedResourceSharing=1)");
      break;
   case SHARED_REJECT_YUV_FORMAT:
      snprintf(buf, len, "YUV format without a video path "
               "(six of the ten YUV formats, not buildable in this driver)");
      break;
   case SHARED_REJECT_PROTECTED_CONTENT:
      snprintf(buf, len, "protected-content MiscFlags "
               "(RESTRICTED_CONTENT/RESTRICT_SHARED_RESOURCE_DRIVER/"
               "HW_PROTECTED/CONTAINS_HW_PROTECTED)");
      break;
   case SHARED_REJECT_NONE:
   default:
      snprintf(buf, len, "none");
      break;
   }
}

/* ---- D11-OPT-UMA：带 CPU 访问标志的默认资源 -------- */

/* D3D10_DDI_CPU_ACCESS 与两个绑定位、缓冲维度的值 [SDK: um/d3d10umddi.h:
 * 316-322、:340-352、:324-330]，写死避免单测要 WDK 头（Resource.cpp 用
 * static_assert 对齐）。 */
static const unsigned DDI_MAP_CPU_ACCESS_WRITE = 0x00000001u;
static const unsigned DDI_MAP_CPU_ACCESS_READ  = 0x00000002u;
static const unsigned DDI_MAP_CPU_ACCESS_MASK  = 0x00000003u;
static const unsigned DDI_BIND_SHADER_RESOURCE = 0x00000008u;
static const unsigned DDI_BIND_UNORDERED_ACCESS = 0x00000100u;
static const unsigned DDI_DIMENSION_BUFFER     = 1u;

/* 带 CPU 访问标志的默认资源的判定结果。NONE 表示不是这一类资源（MapFlags 没有
 * CPU 访问位，或 Usage 不是 DEFAULT），调用方照原路径建；OK 表示收下，映射走
 * ResourceMap；其余是拒绝原因。 */
enum MappableDefaultVerdict {
   MAPPABLE_DEFAULT_NONE = 0,
   MAPPABLE_DEFAULT_OK,
   MAPPABLE_DEFAULT_REJECT_DIMENSION,  /* 不是缓冲（默认纹理是另一项能力） */
   MAPPABLE_DEFAULT_REJECT_BIND,       /* 绑定位超出 SHADER_RESOURCE / UNORDERED_ACCESS */
   MAPPABLE_DEFAULT_REJECT_MISC,       /* MISC 位超出允许的两位 */
   MAPPABLE_DEFAULT_REJECT_SAMPLES,    /* 多重采样 */
};

/* 规则见 D3D11.3 功能规格 5.6.1.3 "Map on DEFAULT Buffers used as SRVs or
 * UAVs" [参考: ext-src/d3d11-functional-spec/D3D11_3_FunctionalSpec.htm:4044]
 * 与微软文档的 "Mappable default buffers" [网页: https://learn.microsoft.com/
 * en-us/windows/win32/api/d3d11/ns-d3d11-d3d11_feature_data_d3d11_options1]：
 *   - 只有 D3D11_BIND_SHADER_RESOURCE 与 D3D11_BIND_UNORDERED_ACCESS 可用；
 *   - MiscFlags 只放行 BUFFER_ALLOW_RAW_VIEWS（0x20）与 BUFFER_STRUCTURED
 *     （0x40），其余位拒绝。功能规格写明缓冲可以带这两位或都不带；文档写的是
 *     "不能带任何 MISC 位"，比功能规格与运行库的实际放行范围窄，以功能规格与
 *     开发板实测为准（Edge 的 D3D11 后端建的缓冲带 0x20，见
 *     rk3588gpu-win/docs/d3d11/optional/uma-map-default/design.md）。
 *   - 本函数只判缓冲。默认纹理由 TextureLayoutVerdictFor 判（纹理还多一道
 *     TextureLayout，见文件头第二十六节），调用方只对缓冲调本函数。
 * 单采样是 D3D11 对缓冲的既有要求，一并核。 */
inline MappableDefaultVerdict
MappableDefaultVerdictFor(unsigned usage, unsigned bind_flags, unsigned misc_flags,
                          unsigned dimension, unsigned sample_count,
                          unsigned map_flags)
{
   if ((map_flags & DDI_MAP_CPU_ACCESS_MASK) == 0)
      return MAPPABLE_DEFAULT_NONE;
   /* DYNAMIC / STAGING 本来就可映射，CPU 访问位是它们的正常用法。 */
   if (usage != DDI_USAGE_DEFAULT)
      return MAPPABLE_DEFAULT_NONE;
   /* 功能规格放行的两位：D3D11_DDI_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS 与
    * _BUFFER_STRUCTURED [SDK: um/d3d10umddi.h]。 */
   const unsigned misc_allowed = 0x00000020u | 0x00000040u;

   if (dimension != DDI_DIMENSION_BUFFER)
      return MAPPABLE_DEFAULT_REJECT_DIMENSION;
   if ((misc_flags & ~misc_allowed) != 0)
      return MAPPABLE_DEFAULT_REJECT_MISC;
   if ((bind_flags & ~(DDI_BIND_SHADER_RESOURCE | DDI_BIND_UNORDERED_ACCESS)) != 0)
      return MAPPABLE_DEFAULT_REJECT_BIND;
   if (sample_count > 1)
      return MAPPABLE_DEFAULT_REJECT_SAMPLES;
   return MAPPABLE_DEFAULT_OK;
}

/* 拒绝原因的文本（日志与单测共用；程序输出用英文）。 */
inline void
MappableDefaultVerdictText(char *buf, size_t len, MappableDefaultVerdict v)
{
   switch (v) {
   case MAPPABLE_DEFAULT_REJECT_DIMENSION:
      snprintf(buf, len, "not a buffer (default textures are judged by "
               "TextureLayoutVerdictFor)");
      break;
   case MAPPABLE_DEFAULT_REJECT_BIND:
      snprintf(buf, len, "BindFlags other than SHADER_RESOURCE / "
               "UNORDERED_ACCESS cannot be used with CPU access on a default buffer");
      break;
   case MAPPABLE_DEFAULT_REJECT_MISC:
      snprintf(buf, len, "MiscFlags other than BUFFER_ALLOW_RAW_VIEWS / "
               "BUFFER_STRUCTURED cannot be used with CPU access on a default "
               "buffer");
      break;
   case MAPPABLE_DEFAULT_REJECT_SAMPLES:
      snprintf(buf, len, "a mappable default buffer must be single-sampled");
      break;
   case MAPPABLE_DEFAULT_OK:
      snprintf(buf, len, "ok");
      break;
   case MAPPABLE_DEFAULT_NONE:
   default:
      snprintf(buf, len, "not a mappable default resource");
      break;
   }
}

/* ---- D11-OPT-UMA：默认纹理的布局 -------------------- */

/* D3DWDDM2_0DDI_TEXTURE_LAYOUT 的取值 [SDK: um/d3d10umddi.h]，写死
 * 避免单测要 WDK 头（Resource.cpp 用 static_assert 对齐）。 */
static const unsigned DDI_TL_UNDEFINED = 0u;
static const unsigned DDI_TL_ROW_MAJOR = 1u;
static const unsigned DDI_TL_STANDARD_SWIZZLE_64K_TILE = 3u;
static const unsigned DDI_TL_DEVICE_DEPENDENT_0 = 0x100u;
/* 接口低于 2.0 时 D3D11DDIARG_CREATERESOURCE 里没有 TextureLayout 字段
 * [SDK: um/d3d10umddi.h]：调用方用这个值表示"结构里没有这一项"，
 * 不按布局分流。表外值，运行时的取值不会撞上。 */
static const unsigned DDI_TL_NOT_PRESENT = 0xFFFFFFFFu;

/* 默认纹理按 TextureLayout 分流的判定结果。NONE 表示不是默认纹理、接口低于
 * 2.0（没有这个字段）或布局是 UNDEFINED 且不带 CPU 访问标志：照原路径建，
 * 由 panfrost 按格式与绑定选布局。 */
enum TextureLayoutVerdict {
   TEXTURE_LAYOUT_NONE = 0,
   TEXTURE_LAYOUT_LINEAR,               /* ROW_MAJOR：建线性布局 */
   TEXTURE_LAYOUT_STAGING,              /* UNDEFINED + CPU 访问：panfrost 暂存副本 */
   TEXTURE_LAYOUT_REJECT_SWIZZLE,       /* 标准交错或设备相关布局 */
   TEXTURE_LAYOUT_REJECT_CPU_MISC,      /* 带 CPU 访问的默认纹理带了 MISC 位 */
   TEXTURE_LAYOUT_REJECT_CPU_BIND,      /* 带 CPU 访问的默认纹理带了绑定位 */
   TEXTURE_LAYOUT_REJECT_CPU_SAMPLES,   /* 带 CPU 访问的默认纹理是多采样 */
};

/* 规则：
 *   - 接口低于 2.0：结构里没有 TextureLayout 字段，不读（TEXTURE_LAYOUT_NONE）。
 *   - 缓冲：布局字段对缓冲没有意义，走默认缓冲的判定（MappableDefaultVerdictFor）。
 *   - ROW_MAJOR：建线性布局（resource_create_with_modifiers 指定 LINEAR）。
 *   - UNDEFINED 带 CPU 访问标志：照原路径建，映射走 panfrost 的暂存副本
 *     （panfrost_ptr_map 对平铺与压缩布局建线性暂存资源再 blit）。
 *   - 标准 64 KiB 交错与设备相关布局：本驱动不报（类型 156 回全 0），回
 *     E_OUTOFMEMORY 并写原因。
 *   - 带 CPU 访问标志的默认纹理只收不带绑定标志、不带 MISC 位、单采样的请求。
 *     电脑实测：CreateTexture2D1 上带任一绑定标志都返回 0x80070057（运行时自己
 *     拒绝，见 rk3588gpu-win/docs/d3d11/optional/uma-map-default/testing.md）。
 */
inline TextureLayoutVerdict
TextureLayoutVerdictFor(unsigned layout, unsigned usage, unsigned bind_flags,
                        unsigned misc_flags, unsigned dimension,
                        unsigned sample_count, unsigned map_flags)
{
   const bool cpu_access =
      (map_flags & DDI_MAP_CPU_ACCESS_MASK) != 0 && usage == DDI_USAGE_DEFAULT;

   if (layout == DDI_TL_NOT_PRESENT)
      return TEXTURE_LAYOUT_NONE;
   if (dimension == DDI_DIMENSION_BUFFER)
      return TEXTURE_LAYOUT_NONE;
   if (layout == DDI_TL_STANDARD_SWIZZLE_64K_TILE ||
       layout >= DDI_TL_DEVICE_DEPENDENT_0)
      return TEXTURE_LAYOUT_REJECT_SWIZZLE;
   if (layout != DDI_TL_UNDEFINED && layout != DDI_TL_ROW_MAJOR)
      return TEXTURE_LAYOUT_REJECT_SWIZZLE;   /* 表外取值 */
   if (cpu_access) {
      if (misc_flags != 0)
         return TEXTURE_LAYOUT_REJECT_CPU_MISC;
      if (bind_flags != 0)
         return TEXTURE_LAYOUT_REJECT_CPU_BIND;
      if (sample_count > 1)
         return TEXTURE_LAYOUT_REJECT_CPU_SAMPLES;
   }
   return layout == DDI_TL_ROW_MAJOR
             ? TEXTURE_LAYOUT_LINEAR
             : (cpu_access ? TEXTURE_LAYOUT_STAGING : TEXTURE_LAYOUT_NONE);
}

/* 判定结果的文本（日志与单测共用；程序输出用英文）。 */
inline void
TextureLayoutVerdictText(char *buf, size_t len, TextureLayoutVerdict v)
{
   switch (v) {
   case TEXTURE_LAYOUT_REJECT_SWIZZLE:
      snprintf(buf, len, "TextureLayout is a standard 64 KiB swizzle or a "
               "device-dependent layout (type 156 reports none)");
      break;
   case TEXTURE_LAYOUT_REJECT_CPU_MISC:
      snprintf(buf, len, "MiscFlags cannot be used with CPU access on a default "
               "texture");
      break;
   case TEXTURE_LAYOUT_REJECT_CPU_BIND:
      snprintf(buf, len, "BindFlags cannot be used with CPU access on a default "
               "texture (the runtime rejects it with E_INVALIDARG)");
      break;
   case TEXTURE_LAYOUT_REJECT_CPU_SAMPLES:
      snprintf(buf, len, "a mappable default texture must be single-sampled");
      break;
   case TEXTURE_LAYOUT_LINEAR:
      snprintf(buf, len, "row-major: linear layout");
      break;
   case TEXTURE_LAYOUT_STAGING:
      snprintf(buf, len, "undefined layout with CPU access: panfrost staging copy");
      break;
   case TEXTURE_LAYOUT_NONE:
   default:
      snprintf(buf, len, "not a default texture with a layout request");
      break;
   }
}

/* pfnGetResourceLayout 的一个子资源出参（D3DWDDM2_0DDI_SUBRESOURCE_LAYOUT 的
 * 三个字段 [SDK: um/d3d10umddi.h]）。 */
struct SubresourceLayout {
   uint64_t base_offset;
   uint64_t row_pitch;
   uint64_t depth_pitch;
};

/* 线性布局的一个子资源：子资源号 = 层 × 级数 + 级。层内偏移取该级的偏移，
 * 层间再加 layer × 层步长（panfrost 的 resource_get_param 给出的
 * PIPE_RESOURCE_PARAM_LAYER_STRIDE，前端不重算布局）。行距是该级的行距；
 * 深度步长是行距 × 该级的高
 * （2D 的整级大小、3D 的 Z 步长）。高按块高传：压缩格式由调用方按
 * util_format_get_blockheight 折算，与 panfrost 的 mip_extent_el.height 同口径。 */
inline SubresourceLayout
LinearSubresourceLayout(unsigned layer, uint64_t level_offset,
                        uint64_t level_row_pitch, unsigned level_height,
                        uint64_t layer_stride)
{
   SubresourceLayout l;

   l.base_offset = level_offset + (uint64_t)layer * layer_stride;
   l.row_pitch = level_row_pitch;
   l.depth_pitch = level_row_pitch * level_height;
   return l;
}

/* ---- D11-OPT-TILE：平铺池与平铺资源的建立判定（Resource.cpp 与 Tiled.cpp
 *      调用，文件头第二十九节；单测在 UmdPolicy_test.cpp 末尾） ---- */

/* 3D 管线等级能不能建平铺资源。Tier 1 从 11_0 起才有，9_x 的枚举值反而比
 * 11_x 大，逐值判断。12_x 是 12_0 = 7、12_1 = 8
 * （D3DWDDM2_0DDI_3DPIPELINELEVEL_12_0/12_1）。 */
inline bool
TiledResourcePipelineSupported(unsigned level)
{
   return level == 2u || level == 3u || level == 7u || level == 8u;
}

/* CheckMultisampleQualityLevels 的 Flags（1.3 签名）。0 是普通查询；恰好带
 * TILED_RESOURCE 位（0x1）是平铺资源的查询；其余（平铺位加别的位、或只有
 * 别的位）是未定义取值。值取自 WDK 头，Resource.cpp 用 static_assert 对齐。 */
static const unsigned DDI_MSAA_FLAGS_TILED = 0x00000001u;

enum MsaaFlagsVerdict {
   MSAA_FLAGS_PLAIN = 0,
   MSAA_FLAGS_TILED,
   MSAA_FLAGS_REJECT_UNDEFINED,
};

inline MsaaFlagsVerdict
MultisampleFlagsVerdictFor(unsigned flags)
{
   if (flags == 0)
      return MSAA_FLAGS_PLAIN;
   if (flags == DDI_MSAA_FLAGS_TILED)
      return MSAA_FLAGS_TILED;
   return MSAA_FLAGS_REJECT_UNDEFINED;
}

/* `CheckFormatSupport` 的 `FORMAT_SUPPORT_TILED`（`D3DWDDM1_3DDI_FORMAT_SUPPORT_
 * TILED`，0x10000）的报位判据。格式在给定的采样数下要有标准块形状、块的地址段
 * 是整 4 KiB 页；`TileBlockFitsPoolBlock` 已排除模板、96 位、视频、
 * R1 与表外格式，也排除 8 位格式的 4 个采样（每段 2 KiB）。屏能不能
 * 建这个格式由调用点问 `is_format_supported`，结果从 `screen_supports` 传入。
 * Tier 1 只允许 1 与 4 个采样，`Device.cpp` 对两个采样数各问一次，任一可用就报
 * 格式位；4 个采样的组合另由 `CheckMultisampleQualityLevels` 的 TILED 位回答。 */
inline bool
TiledFormatSupportBit(const d3d10umd_tile::FormatDesc &format,
                      uint32_t sample_count, bool screen_supports)
{
   return screen_supports &&
          d3d10umd_tile::TileBlockFitsPoolBlock(format, sample_count);
}

/* 位值与取值写死，单测不包含 WDK 头；Resource.cpp 用 static_assert 与
 * d3d10umddi.h / dxgiformat.h 逐个对齐。 */
static const unsigned DDI_MISC_DRAWINDIRECT_ARGS   = 0x00000010u;
static const unsigned DDI_MISC_BUFFER_ALLOW_RAW_VIEWS = 0x00000020u;
static const unsigned DDI_MISC_BUFFER_STRUCTURED   = 0x00000040u;
static const unsigned DDI_MISC_TILED               = 0x00004000u;
static const unsigned DDI_MISC_TILE_POOL           = 0x00008000u;
static const unsigned DDI_BIND_VERTEX_BUFFER       = 0x00000001u;
static const unsigned DDI_BIND_INDEX_BUFFER        = 0x00000002u;
static const unsigned DDI_BIND_CONSTANT_BUFFER     = 0x00000004u;
static const unsigned DDI_BIND_STREAM_OUTPUT       = 0x00000010u;
static const unsigned DDI_BIND_RENDER_TARGET       = 0x00000020u;
static const unsigned DDI_BIND_VIDEO_ENCODER       = 0x00000400u;
static const unsigned DDI_DIMENSION_TEXTURE1D      = 2u;
static const unsigned DDI_DIMENSION_TEXTURE2D      = 3u;
static const unsigned DDI_DIMENSION_TEXTURE3D      = 4u;

/* 平铺资源的参数限制 [规格 5.9.2.3]。一个请求命中几条时返回排在前面的那条，
 * 日志按返回的原因写对象、字段与取值。
 *   - 类型：Texture2D[Array]（含立方）与缓冲；一维、三维不支持。
 *   - 用法：只有 DEFAULT。
 *   - 杂项位：TILED、TEXTURECUBE、DRAWINDIRECT_ARGS、BUFFER_ALLOW_RAW_VIEWS、
 *     BUFFER_STRUCTURED、RESOURCE_CLAMP、GENERATE_MIPS；共享、GDI、受保护
 *     内容、CROSS_ADAPTER、TILE_POOL 都不许。
 *   - 绑定位：SRV、RTV、DSV、UAV；顶点、索引、常量、流输出、解码、视频编码
 *     都不许。
 *   - 采样数：只有 1 与 4 [网页: https://learn.microsoft.com/en-us/windows/win32/direct3d11/tier-1]。
 *   - 不能带初始数据：平铺资源建时没有存储。
 * 格式、mip 级数、数组大小、打包 mip 的限制由 TileLayout.h 判。 */
static const unsigned DDI_TILED_MISC_ALLOWED =
   DDI_MISC_AUTO_GEN_MIP_MAP | DDI_MISC_TEXTURECUBE | DDI_MISC_DRAWINDIRECT_ARGS |
   DDI_MISC_BUFFER_ALLOW_RAW_VIEWS | DDI_MISC_BUFFER_STRUCTURED |
   DDI_MISC_RESOURCE_CLAMP | DDI_MISC_TILED;
static const unsigned DDI_TILED_BIND_ALLOWED =
   DDI_BIND_SHADER_RESOURCE | DDI_BIND_RENDER_TARGET |
   DDI_BIND_DEPTH_STENCIL | DDI_BIND_UNORDERED_ACCESS;

enum TiledCreateVerdict {
   TILED_CREATE_OK = 0,
   TILED_CREATE_REJECT_DIMENSION,
   TILED_CREATE_REJECT_USAGE,
   TILED_CREATE_REJECT_MISC,
   TILED_CREATE_REJECT_BIND,
   TILED_CREATE_REJECT_SAMPLES,
   TILED_CREATE_REJECT_INITIAL_DATA,
};

inline TiledCreateVerdict
TiledResourceVerdictFor(unsigned dimension, unsigned usage,
                        unsigned misc_flags, unsigned bind_flags,
                        unsigned sample_count, bool has_initial_data)
{
   if (dimension != DDI_DIMENSION_BUFFER && dimension != DDI_DIMENSION_TEXTURE2D &&
       dimension != DDI_DIMENSION_TEXTURECUBE)
      return TILED_CREATE_REJECT_DIMENSION;
   if (usage != DDI_USAGE_DEFAULT)
      return TILED_CREATE_REJECT_USAGE;
   if ((misc_flags & ~DDI_TILED_MISC_ALLOWED) != 0 ||
       (misc_flags & DDI_MISC_TILED) == 0)
      return TILED_CREATE_REJECT_MISC;
   if ((bind_flags & ~DDI_TILED_BIND_ALLOWED) != 0)
      return TILED_CREATE_REJECT_BIND;
   if (sample_count != 1 && sample_count != 4)
      return TILED_CREATE_REJECT_SAMPLES;
   if (has_initial_data)
      return TILED_CREATE_REJECT_INITIAL_DATA;
   return TILED_CREATE_OK;
}

inline void
TiledCreateVerdictText(char *buf, size_t len, TiledCreateVerdict v)
{
   switch (v) {
   case TILED_CREATE_REJECT_DIMENSION:
      snprintf(buf, len, "only Texture2D[Array], cubes and buffers can be tiled "
               "(not Texture1D or Texture3D)");
      break;
   case TILED_CREATE_REJECT_USAGE:
      snprintf(buf, len, "a tiled resource must be D3D11_USAGE_DEFAULT");
      break;
   case TILED_CREATE_REJECT_MISC:
      snprintf(buf, len, "MiscFlags has a bit that is not allowed on a tiled "
               "resource, or the TILED bit is missing");
      break;
   case TILED_CREATE_REJECT_BIND:
      snprintf(buf, len, "BindFlags has a bit that is not allowed on a tiled "
               "resource (only SRV, RTV, DSV and UAV)");
      break;
   case TILED_CREATE_REJECT_SAMPLES:
      snprintf(buf, len, "tier 1 allows only 1 or 4 samples");
      break;
   case TILED_CREATE_REJECT_INITIAL_DATA:
      snprintf(buf, len, "a tiled resource starts without storage and cannot "
               "take initial data");
      break;
   case TILED_CREATE_OK:
   default:
      snprintf(buf, len, "tiled resource parameters are valid");
      break;
   }
}

/* 平铺池的参数限制 [规格 5.9.2.4]：缓冲、DEFAULT、TILE_POOL 位（共享池尚未
 * 实现，带共享位按不支持写原因）、不带绑定位、大小是 64 KiB 的整数倍（0 也
 * 合法）。 */
enum TilePoolVerdict {
   TILE_POOL_OK = 0,
   TILE_POOL_REJECT_DIMENSION,
   TILE_POOL_REJECT_USAGE,
   TILE_POOL_REJECT_MISC,
   TILE_POOL_REJECT_SHARED,
   TILE_POOL_REJECT_BIND,
   TILE_POOL_REJECT_SIZE,
};

static const unsigned DDI_TILE_POOL_MISC_SHARED =
   DDI_MISC_SHARED | DDI_MISC_SHARED_KEYEDMUTEX;

inline TilePoolVerdict
TilePoolVerdictFor(unsigned dimension, unsigned usage, unsigned misc_flags,
                   unsigned bind_flags, uint64_t size_bytes)
{
   if (dimension != DDI_DIMENSION_BUFFER)
      return TILE_POOL_REJECT_DIMENSION;
   if (usage != DDI_USAGE_DEFAULT)
      return TILE_POOL_REJECT_USAGE;
   if ((misc_flags & DDI_MISC_TILE_POOL) == 0 ||
       (misc_flags & ~(DDI_MISC_TILE_POOL | DDI_TILE_POOL_MISC_SHARED)) != 0)
      return TILE_POOL_REJECT_MISC;
   if ((misc_flags & DDI_TILE_POOL_MISC_SHARED) != 0)
      return TILE_POOL_REJECT_SHARED;
   if (bind_flags != 0)
      return TILE_POOL_REJECT_BIND;
   if (size_bytes % 65536u != 0)
      return TILE_POOL_REJECT_SIZE;
   return TILE_POOL_OK;
}

inline void
TilePoolVerdictText(char *buf, size_t len, TilePoolVerdict v)
{
   switch (v) {
   case TILE_POOL_REJECT_DIMENSION:
      snprintf(buf, len, "a tile pool is a buffer");
      break;
   case TILE_POOL_REJECT_USAGE:
      snprintf(buf, len, "a tile pool must be D3D11_USAGE_DEFAULT");
      break;
   case TILE_POOL_REJECT_MISC:
      snprintf(buf, len, "MiscFlags must be the TILE_POOL bit, optionally with "
               "a shared bit");
      break;
   case TILE_POOL_REJECT_SHARED:
      snprintf(buf, len, "shared tile pools are not implemented");
      break;
   case TILE_POOL_REJECT_BIND:
      snprintf(buf, len, "a tile pool cannot be bound to the pipeline");
      break;
   case TILE_POOL_REJECT_SIZE:
      snprintf(buf, len, "the tile pool size must be a multiple of 64 KiB");
      break;
   case TILE_POOL_OK:
   default:
      snprintf(buf, len, "tile pool parameters are valid");
      break;
   }
}

/* 平铺池调整大小的参数限制 [规格 5.9.2.2.2]：0 与 64 KiB 的整数倍合法；
 * 可用大小记在 UINT 里，不能超过 4 GiB - 1。 */
enum TilePoolResizeVerdict {
   TILE_POOL_RESIZE_OK = 0,
   TILE_POOL_RESIZE_REJECT_ALIGNMENT,
   TILE_POOL_RESIZE_REJECT_RANGE,
};

inline TilePoolResizeVerdict
TilePoolResizeVerdictFor(uint64_t new_size_bytes)
{
   if (new_size_bytes % 65536u != 0)
      return TILE_POOL_RESIZE_REJECT_ALIGNMENT;
   if (new_size_bytes > 0xffffffffu)
      return TILE_POOL_RESIZE_REJECT_RANGE;
   return TILE_POOL_RESIZE_OK;
}

inline void
TilePoolResizeVerdictText(char *buf, size_t len, TilePoolResizeVerdict v)
{
   switch (v) {
   case TILE_POOL_RESIZE_REJECT_ALIGNMENT:
      snprintf(buf, len, "the tile pool size must be a multiple of 64 KiB");
      break;
   case TILE_POOL_RESIZE_REJECT_RANGE:
      snprintf(buf, len, "the tile pool size must fit the 32-bit available "
               "size (at most 4 GiB - 1)");
      break;
   case TILE_POOL_RESIZE_OK:
   default:
      snprintf(buf, len, "the tile pool size is valid");
      break;
   }
}

/* ---- 共享纹理的打开方目标还原 -------- */

/* 打开方（OpenResource）照资源级私有数据 RKG_SURF_PRIV 还原模板的三样：目标
 * （gallium 的 pipe_texture_target）、层数、mip 级数（last_level = 级数 - 1）。
 * 目标照层数还原，与创建方（CreateResource 的 translate_texture_target：
 * D3D10DDIRESOURCE_TEXTURE2D 且 ArraySize > 1 → PIPE_TEXTURE_2D_ARRAY）同口径；
 * 改前打开方写死 PIPE_TEXTURE_2D，两边类型不一致，ResourceCopy 的目标断言触发
 * （开发板实测）。
 * 单 mip、单层还原出的三个值与改前逐位相同（目标 PIPE_TEXTURE_2D、层数 1、
 * 级数 0），布局仍走显式路线。 */
struct SharedOpenShape {
   unsigned target;       /* gallium 目标：SHARED_TARGET_2D 或 SHARED_TARGET_2D_ARRAY */
   unsigned array_size;   /* 层数 */
   unsigned last_level;   /* mip 级数 - 1 */
};

inline struct SharedOpenShape
SharedOpenShapeOf(unsigned array_size, unsigned mip_levels)
{
   struct SharedOpenShape s;

   s.target = (array_size > 1) ? SHARED_TARGET_2D_ARRAY : SHARED_TARGET_2D;
   s.array_size = array_size;
   /* mip 级数 0 到不了打开路径（kmod 的打开档已核 1..15），这里给 0 作为最后的处理 */
   s.last_level = (mip_levels > 0) ? (mip_levels - 1) : 0;
   return s;
}

/* ---- 映射失败的上报（Resource.cpp） --------------------------------
 * GPU 内核驱动 restart-device 时，本驱动在 dwm 里的 UpdateSubresourceUP 映射会撞上
 * D3DKMTLock2 返回 STATUS_DEVICE_REMOVED，map = NULL。
 * 映射失败一律不 assert：调用方先查设备丢失（CheckDeviceLost，poll），
 * 再按下表决定还要经 pfnSetErrorCb 报什么。lost_before = 查之前粘滞位已置（此前已报过
 * 一次 DEVICEREMOVED），lost_after = 查之后。 */
enum MapCaller {
   MAPCALL_RESOURCE_MAP,      /* ResourceMap：调用方要拿映射指针，必须报错，不能让运行时以为成功 */
   MAPCALL_UPDATE_UP,         /* ResourceUpdateSubResourceUP（void） */
   MAPCALL_INITIAL_DATA,      /* CreateResource 的初始数据上传：失败即建资源失败 */
};

enum MapFailReport {
   MAPFAIL_REPORT_NOTHING = 0,      /* 不再报（刚由 CheckDeviceLost 报过，或 void 入口只记日志） */
   MAPFAIL_REPORT_DEVICE_REMOVED,   /* D3DDDIERR_DEVICEREMOVED */
   MAPFAIL_REPORT_STILL_DRAWING,    /* DXGI_DDI_ERR_WASSTILLDRAWING（只 DONOTWAIT） */
   MAPFAIL_REPORT_E_FAIL,           /* E_FAIL（ResourceMap 既有口径） */
   MAPFAIL_REPORT_OUT_OF_MEMORY,    /* E_OUTOFMEMORY（建资源入口只报这一个码与 DEVICEREMOVED） */
};

inline MapFailReport
DecideMapFailReport(MapCaller caller, bool dontwait, bool lost_before, bool lost_after)
{
   if (lost_after && !lost_before)
      return MAPFAIL_REPORT_NOTHING;   /* CheckDeviceLost 本次已报 DEVICEREMOVED（只报一次） */
   /* 初始数据写不进去时建资源失败（调用方回滚）：设备早已丢失报 DEVICEREMOVED，
    * 没丢报 E_OUTOFMEMORY——建资源入口经 pfnSetErrorCb 只报这两个码，运行时把
    * 别的码当致命错误。 */
   if (caller == MAPCALL_INITIAL_DATA)
      return lost_before ? MAPFAIL_REPORT_DEVICE_REMOVED : MAPFAIL_REPORT_OUT_OF_MEMORY;
   if (caller != MAPCALL_RESOURCE_MAP)
      return MAPFAIL_REPORT_NOTHING;   /* void 入口：丢失后运行时已知，未丢失只记日志、内容不更新 */
   if (lost_before || lost_after)
      return MAPFAIL_REPORT_DEVICE_REMOVED;   /* Map 必须回错，否则运行时拿未填的 pData */
   return dontwait ? MAPFAIL_REPORT_STILL_DRAWING : MAPFAIL_REPORT_E_FAIL;
}

/* ---- 拷贝的子资源拆分（Resource.cpp 调用，PC 单测第 17 节） --------------- */

/* 子资源号拆成级与层（mip_levels = last_level + 1）。 */
inline void
CopySplitSubresource(unsigned subresource, unsigned mip_levels,
                     unsigned *level, unsigned *layer)
{
   *level = subresource % mip_levels;
   *layer = subresource / mip_levels;
}

/* ---- DXGI Blt、拷贝式轮换与 hDst 呈现的子资源拷贝 -------- */

/* 一次子资源拷贝选哪条 gallium 入口。 */
enum SubresourceCopyRoute {
   SUBCOPY_COPY_REGION = 0,   /* 同格式、同采样数、不拉伸：resource_copy_region 原样拷 */
   SUBCOPY_BLIT,              /* 格式不同或拉伸：pipe->blit 做转换与缩放 */
   SUBCOPY_RESOLVE,           /* 源多采样、目的单采样：pipe->blit 解析 */
   SUBCOPY_REFUSE_SAMPLES,    /* 目的多采样而源的采样数不同，或两边多采样又要转换 / 拉伸 */
};

/* same_format = 两边 pipe 格式相同；src_samples / dst_samples 收 nr_samples（0 按
 * 1）；stretch = 源矩形与目的矩形尺寸不同且调用方要拉伸（DXGI_DDI_ARG_BLT_FLAGS.
 * Stretch）。Flags.Resolve [SDK: um/dxgiddi.h] 只说明调用方要的是解析，源多采样
 * 而目的单采样时解析，与该位是否置上无关；源单采样时该位不改变拷法。gallium 的
 * blit 能做解析、格式转换与缩放，resource_copy_region 只做原样拷贝。 */
inline SubresourceCopyRoute
SubresourceCopyRouteFor(bool same_format, unsigned src_samples, unsigned dst_samples,
                        bool stretch)
{
   const unsigned s = src_samples > 1 ? src_samples : 1;
   const unsigned d = dst_samples > 1 ? dst_samples : 1;

   if (d > 1 && s != d)
      return SUBCOPY_REFUSE_SAMPLES;
   if (s > 1 && d == 1)
      return SUBCOPY_RESOLVE;
   if (same_format && !stretch)
      return SUBCOPY_COPY_REGION;
   if (s > 1)
      return SUBCOPY_REFUSE_SAMPLES;
   return SUBCOPY_BLIT;
}

inline const char *
SubresourceCopyRouteName(SubresourceCopyRoute r)
{
   switch (r) {
   case SUBCOPY_COPY_REGION: return "copy_region";
   case SUBCOPY_BLIT: return "blit";
   case SUBCOPY_RESOLVE: return "blit(resolve)";
   case SUBCOPY_REFUSE_SAMPLES: return "refused(samples)";
   }
   return "?";
}

/* 一条边上的矩形 [x0, x1)。全零的矩形表示整个子资源（DXGI_DDI_ARG_BLT 的目的矩形
 * 与 DXGI_DDI_ARG_BLT1 的源矩形同一约定 [推断：SDK 未写全零的含义，运行时对
 * 整幅拷贝给全零]）；其余截到 [0, extent)。截后为空时 empty 为真。 */
struct CopySpan {
   unsigned x0, x1;
   unsigned y0, y1;
   bool empty;
};

inline CopySpan
CopyClipRect(unsigned left, unsigned top, unsigned right, unsigned bottom,
             unsigned width, unsigned height)
{
   CopySpan r;
   if (left == 0 && top == 0 && right == 0 && bottom == 0) {
      right = width;
      bottom = height;
   }
   r.x0 = left;
   r.y0 = top;
   r.x1 = right < width ? right : width;
   r.y1 = bottom < height ? bottom : height;
   r.empty = r.x0 >= r.x1 || r.y0 >= r.y1;
   return r;
}

/* 分配私有标志对应的分配能不能被 CPU 映射。两条并列：
 *   - 带 F_NO_CPU_VISIBLE（0x1）：创建方声明不映射这块分配。共享可显示缓冲的
 *     seg2 档（0x21）就是这一类，内核对它只放第 2 段、不报 CpuVisible。
 *   - 带 F_SCANOUT（0x8）：主表面。独占全屏时运行时让用户态驱动建的主表面带
 *     这一位；显示打开且第 2 段存在时内核只放第 2 段，WDDM 3.0 起的编译档不报
 *     CpuVisible（主仓库 driver/ddilevel.h 的 RkgDdiLevelAllocCpuVisible：段集合
 *     里没有光圈段时不报，dxgmms2 拒绝"CpuVisible 而段集合没有光圈段"的分配）。
 * 显示开关、第 2 段与内核编译档是内核的运行状态，用户态查不到（适配器私有查询
 * 的应答头里没有这几项），所以判定只看私有标志：带这两位的一律按映射不了处理。
 * 编译档低于 3.0 时内核仍报 CpuVisible，此时判成映射不了只多一次 GPU 中转，
 * 像素结果与 CPU 拷贝相同（D3D9 前端 D3D9Alloc.h 的 alloc_flags_cpu_invisible
 * 是同一条规则的一份实现）。D3DKMTLock2 对不报 CpuVisible 的分配返回 0xC000000D；
 * 这类资源建 pipe 资源时带 PIPE_RESOURCE_FLAG_UNMAPPABLE，CPU 映射由驱动经暂存
 * 资源完成。 */
inline bool
AllocPrivCpuInvisible(unsigned priv_flags)
{
   return (priv_flags & (DDI_PRIV_F_NO_CPU_VISIBLE | DDI_PRIV_F_SCANOUT)) != 0;
}

/* 分配按内核段规则只能放在扫描段。两种：可显示与不可 CPU 访问两位都带的
 * （私有标志 0x21，共享可显示缓冲），以及带 F_SCANOUT 的主表面（0x8）。内核
 * 只把这两类放进可扫描段，因此它们的驻留宽限期固定取 1 s，不看本地段组的
 * 显存压力。打开方（D3D11、D3D9 与自有导入改为借来的路径）在导入这块分配时
 * 把这个判定经 winsys_handle 交到 kmod 的驻留管理；单独带 F_NO_CPU_VISIBLE
 * 的分配（例如 D3D12 建的 CPU 不可访问堆）可放段 1，不在此列。 */
inline bool
AllocPrivScanoutOnly(unsigned priv_flags)
{
   return (priv_flags & (DDI_PRIV_F_DISPLAYABLE | DDI_PRIV_F_NO_CPU_VISIBLE)) ==
             (DDI_PRIV_F_DISPLAYABLE | DDI_PRIV_F_NO_CPU_VISIBLE) ||
          (priv_flags & DDI_PRIV_F_SCANOUT) != 0;
}

/* ---- AFBC 主表面在拷贝、交帧与直接翻转上的规则 --------------------
 * 新规则集中在这里，不改本文件前面的判定，便于与并行工作流合并。修饰符常量
 * 与资格判定在 AfbcPrimary.h；本块只做纯判定，取资源修饰符在调用点。
 * 单测在 AfbcPrimary_test.cpp（d3d10umd_afbc_primary）。 */

/* AFBC 主表面的开关：缺省开，只有一种关闭写法——进程环境变量 RK_UMD_AFBC_PRIMARY
 * 恰好为 "0"。其它取值（含 "1"、空串）按缺省开，写错的值不会把 AFBC 悄悄关掉。
 * 关着时可显示的二维资源一律按线性建。env_value 是环境变量原文，没设、空串或
 * 超长时给 NULL。 */
#define D3D10UMD_AFBC_PRIMARY_SWITCH_ENV "RK_UMD_AFBC_PRIMARY"

inline bool
AfbcPrimarySwitchOn(const char *env_value)
{
   return !EnvFlagIsZero(env_value);
}

/* 内核报告的 AFBC 扫描能力两位（driver/rk3588gpu_uapi.h 的
 * RKGPU_ADAPTER_HW_F_AFBC_KNOWN / _AFBC_SCANOUT；数值与契约头的对齐由
 * Adapter.cpp 的 static_assert 核）。KNOWN：驱动报告了下一位；SCANOUT：每个口的
 * 桌面窗口都是 Cluster 窗口，可显示资源可以按 AFBC 建。VOP2 只在 Cluster 窗口
 * 解 AFBC，桌面不在 Cluster 上时按 AFBC 建的主表面扫不出来。 */
static const unsigned PV_QAI_HW_F_AFBC_KNOWN = PAN_WDDM_ADAPTER_HW_F_AFBC_KNOWN;
static const unsigned PV_QAI_HW_F_AFBC_SCANOUT = PAN_WDDM_ADAPTER_HW_F_AFBC_SCANOUT;
/* 应用可显示缓冲的两位（RKGPU_ADAPTER_HW_F_AFBC_OVL_KNOWN / _AFBC_OVL_SCANOUT）：
 * OVL_SCANOUT = 每个有叠加池的口，池的第一层叠加窗口都是 Cluster 窗口。dwm 把应用
 * 的全屏缓冲先放到叠加平面，由这个窗口扫描。 */
static const unsigned PV_QAI_HW_F_AFBC_OVL_KNOWN = PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_KNOWN;
static const unsigned PV_QAI_HW_F_AFBC_OVL_SCANOUT = PAN_WDDM_ADAPTER_HW_F_AFBC_OVL_SCANOUT;

/* 建主表面类的资源（dwm 主表面：不共享、带非间接主表面描述，见下文 AfbcResourceKind）要不要按 AFBC 建：环境变量一半（env_on）
 * 与内核报告一半（qai_ok、payload、hw_flags，OpenAdapter 写进的进程内状态）合出。
 * 内核没有报告叠加窗口一件（旧内核）时其它可显示资源也按本函数的内核一半判（经
 * AfbcDisplayableWanted）。判定次序固定：
 *   env_on 为假 → 假（环境变量关），*why 给环境变量的原因串；
 *   其余按内核报告一半判，规则与 D3D12 用户态驱动共用 pan_wddm_display.h 的
 *   pan_wddm_afbc_primary_kernel_allows：qai_ok 为假、payload 不足 168（载荷里
 *   没有 hw）或没有 KNOWN → 真（内核没有报告，按缺省处理，旧内核同样如此），*why
 *   不写；有 KNOWN 没有 SCANOUT → 假，*why 给内核的原因串；其余 → 真，*why 不写。
 * why 可以为 NULL（不要原因串）。纯函数。 */
inline bool
AfbcPrimaryWanted(bool env_on, bool qai_ok, unsigned payload, unsigned hw_flags,
                  const char **why)
{
   const char *unused;
   const char **out = (why != NULL) ? why : &unused;

   *out = NULL;
   if (!env_on) {
      *out = "env " D3D10UMD_AFBC_PRIMARY_SWITCH_ENV "=0";
      return false;
   }
   return pan_wddm_afbc_primary_kernel_allows(qai_ok, payload, hw_flags, out);
}

/* 建其余可显示资源（应用的可显示缓冲与 dwm 自己的交换链缓冲，见下文 AfbcResourceKind 的 DISPLAYABLE）要不要
 * 按 AFBC 建。dwm 的交换链缓冲要与应用的可显示缓冲同一修饰符（直接翻转询问比
 * 修饰符，见 AfbcPrimary.h 的 WindowedBltBackBufferFor），所以同归这一判定。判定
 * 次序固定：
 *   env_on 为假 → 假，*why 给环境变量的原因串（与 AfbcPrimaryWanted 相同）；
 *   其余按 pan_wddm_display.h 的 pan_wddm_afbc_app_kernel_allows：桌面窗口一件不
 *   满足 → 假，*why 同 AfbcPrimaryWanted；内核没有报告叠加窗口一件（没有
 *   OVL_KNOWN，旧内核）→ 与 AfbcPrimaryWanted 相同；有 OVL_KNOWN 没有
 *   OVL_SCANOUT → 假，*why 写出第一个不满足的口与窗口名（以 "kernel: " 开头）；
 *   其余 → 真。
 * why 可以为 NULL。纯函数。 */
inline bool
AfbcDisplayableWanted(bool env_on, bool qai_ok, unsigned payload, unsigned hw_flags,
                      const char **why)
{
   const char *unused;
   const char **out = (why != NULL) ? why : &unused;

   *out = NULL;
   if (!env_on) {
      *out = "env " D3D10UMD_AFBC_PRIMARY_SWITCH_ENV "=0";
      return false;
   }
   return pan_wddm_afbc_app_kernel_allows(qai_ok, payload, hw_flags, out);
}

/* 可显示资源按哪一组位判 AFBC。分法就是分配私有标志的分类（IsScanoutPrimary，即 SharedAllocPlanFor 的主表面类），
 * 也就是内核记这块分配时的种类：
 *   SCANOUT_PRIMARY  不共享、带非间接主表面描述，私有标志 F_SCANOUT：dwm 的主表面（开发板实测 MiscFlags 0x20000、
 *                    带描述）与独占全屏应用的主表面。由各口的桌面窗口扫描，按 AfbcPrimaryWanted 判。
 *   DISPLAYABLE      其余可显示资源：应用的翻页模型交换链缓冲（开发板实测 MiscFlags 0x20002、BindFlags 0xa8，带主表面
 *                    描述 Flags 0x1，私有标志 F_DISPLAYABLE | F_NO_CPU_VISIBLE）、合成交换链缓冲与共享可显示纹理、dwm
 *                    自己的交换链缓冲（0x0、0xa8、没有描述）。dwm 把它们放到叠加平面，由池的第一层叠加窗口扫描，也可能
 *                    在层 0 由桌面窗口扫描，按 AfbcDisplayableWanted 判。
 * 用 enum class：有没有主表面描述这个布尔量不能直接当种类传进来。应用的翻页模型交换链缓冲同样带主表面描述，只按
 * 描述分会把它当成 dwm 主表面，在第一层叠加窗口是 Esmart 窗口的口上按 AFBC 建，叠加核对随即拒绝这个平面。 */
enum class AfbcResourceKind : unsigned {
   SCANOUT_PRIMARY = 0,
   DISPLAYABLE = 1,
};
/* 种类必须是不能由 bool 隐式换来的类型：普通 enum 或整数会让 pPrimaryDesc != NULL 这样的布尔量直接传进 AfbcWantedFor。 */
static_assert(!std::is_convertible<bool, AfbcResourceKind>::value,
              "AfbcResourceKind must not be implicitly convertible from bool");

/* 建资源请求的三个字段（MiscFlags、pPrimaryDesc 是否为空、pPrimaryDesc->Flags）→ 资源种类。纯函数。 */
inline AfbcResourceKind
AfbcResourceKindFor(unsigned misc_flags, bool has_primary_desc, unsigned primary_flags)
{
   return IsScanoutPrimary(misc_flags, has_primary_desc, primary_flags)
             ? AfbcResourceKind::SCANOUT_PRIMARY
             : AfbcResourceKind::DISPLAYABLE;
}

/* 按资源种类挑判定：主表面类按 AfbcPrimaryWanted，其余可显示资源按 AfbcDisplayableWanted。纯函数。 */
inline bool
AfbcWantedFor(AfbcResourceKind kind, bool env_on, bool qai_ok, unsigned payload,
              unsigned hw_flags, const char **why)
{
   switch (kind) {
   case AfbcResourceKind::SCANOUT_PRIMARY:
      return AfbcPrimaryWanted(env_on, qai_ok, payload, hw_flags, why);
   case AfbcResourceKind::DISPLAYABLE:
      break;
   }
   return AfbcDisplayableWanted(env_on, qai_ok, payload, hw_flags, why);
}

/* 两种答案的日志记在哪一格：内核报告了叠加窗口一件（应答可用、载荷含 hw、有
 * OVL_KNOWN）时主表面类记 0、其余可显示资源记 1，各写各的行；没有报告（旧内核）
 * 时两种资源的答案相同，共用第 0 格，只写一行，与只有一组位时的日志相同。纯函数。 */
inline unsigned
AfbcLogSlotFor(AfbcResourceKind kind, bool qai_ok, unsigned payload, unsigned hw_flags)
{
   const bool split = qai_ok && payload >= PAN_WDDM_QAI_VERSION_BYTES_HW &&
                      (hw_flags & PV_QAI_HW_F_AFBC_OVL_KNOWN) != 0u;

   return (split && kind == AfbcResourceKind::DISPLAYABLE) ? 1u : 0u;
}

/* GPU 交帧的拷贝程序按线性内存读写，源是 AFBC 时不能选它（否则读到压缩
 * 数据）。源是线性（含线性 10 位）才放行。 */
inline bool
PresentBltGpuSourceOk(bool src_afbc)
{
   return !src_afbc;
}

} /* namespace d3d10umd_policy */

#endif /* D3D10UMD_UMD_RES_POLICY_H */
