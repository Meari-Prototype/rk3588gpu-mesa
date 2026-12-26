/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * AfbcPrimary.h --
 *    AFBC 主表面与可显示资源的资格判定和修饰符常量（纯逻辑，PC 单测见
 *    AfbcPrimary_test.cpp；不依赖 windows.h、D3D DDI 头与 gallium）。
 *
 *    前端建资源时，只有"可显示的 2D 资源"按 AFBC 建：单 mip、单层、单采样，
 *    绑定里带 BIND_PRESENT、不带 UAV，格式是六种 32 位 RGB（含 _SRGB）或
 *    R10G10B10A2_UNORM；GDI 兼容、STAGING、DYNAMIC、CPU 可读写的一律线性，
 *    窗口 BitBlt 交换链的后备缓冲也按线性建。
 *    判定只收运行时传来的字段，不查硬件状态，同一份输入在两个进程里结果相同。
 *
 *    修饰符：内核与前端只认 DRM_FORMAT_MOD_ARM_AFBC(16x16 | YTR | SPARSE)
 *    = 0x0800000000000051，线性为 0。panfrost 自选修饰符时宽高不小于 128
 *    会加 TILED 与 SC，那样的分配不能交给 VOP2 扫描，所以扫描用的分配显式给
 *    这一种修饰符，不交给 panfrost 自选。
 *
 *    拒绝原因：EligibilityFor 给出第一条不满足的条件，供 CreateSharedResource
 *    写带对象、字段与取值的日志（同一原因只在第一次写出，之后计数）。
 * 文档：D3D-PRES-AFBC
 */
#ifndef D3D10UMD_AFBC_PRIMARY_H
#define D3D10UMD_AFBC_PRIMARY_H

#include <stdint.h>

/* 能扫描的格式与修饰符常量是两个 Windows 前端共用的显示规则，只在这个头里写
 * 一份。相对路径包含：本头也被只给本目录作包含目录的纯逻辑单测包含。 */
#include "../../../../panfrost/win32_umd_common/pan_wddm_display.h"

namespace d3d10umd_afbc_primary {

/* 修饰符常量。[参考: mesa include/drm-uapi/drm_fourcc.h 的
 * DRM_FORMAT_MOD_VENDOR_ARM(0x08)、fourcc_mod_code、
 * AFBC_FORMAT_MOD_BLOCK_SIZE_16x16(1)、AFBC_FORMAT_MOD_YTR(1<<4)、
 * AFBC_FORMAT_MOD_SPARSE(1<<6)]；数值与内核 RKG_SURF_PRIV.Modifier 一致。 */
static const uint64_t MODIFIER_LINEAR = PAN_WDDM_MODIFIER_LINEAR;
static const uint64_t MODIFIER_AFBC = PAN_WDDM_MODIFIER_AFBC;

/* AFBC 修饰符族：高 12 位是 ARM 厂商号（0x08，第 56～63 位）与 AFBC 类别（0，第
 * 52～55 位）[参考: mesa include/drm-uapi/drm_fourcc.h 的 DRM_FORMAT_MOD_ARM_CODE、
 * DRM_FORMAT_MOD_ARM_TYPE_AFBC；src/panfrost/lib/pan_format.h 的 drm_is_afbc]。
 * 低 52 位是块大小与 YTR、SPARSE、SPLIT、TILED 等可选位，不论取值都是 AFBC。 */
static const uint64_t MODIFIER_AFBC_FAMILY_TOP12 = 0x080ull;

constexpr bool
ModifierIsAfbcFamily(uint64_t modifier)
{
   return (modifier >> 52) == MODIFIER_AFBC_FAMILY_TOP12;
}

/* 能按 AFBC 建的 DXGI 格式数值。[SDK: shared/dxgiformat.h] 六种 32 位 RGB
 * 与 10 位的 R10G10B10A2_UNORM；UNKNOWN(0) 是格式枚举里"未指定"的取值。 */
static const unsigned FMT_UNKNOWN = 0u;
static const unsigned FMT_R10G10B10A2_UNORM = 24u;
static const unsigned FMT_R8G8B8A8_UNORM = 28u;
static const unsigned FMT_R8G8B8A8_UNORM_SRGB = 29u;
static const unsigned FMT_B8G8R8A8_UNORM = 87u;
static const unsigned FMT_B8G8R8X8_UNORM = 88u;
static const unsigned FMT_B8G8R8A8_UNORM_SRGB = 91u;
static const unsigned FMT_B8G8R8X8_UNORM_SRGB = 93u;

static_assert(FMT_R10G10B10A2_UNORM == PAN_WDDM_DXGI_R10G10B10A2_UNORM &&
                 FMT_R8G8B8A8_UNORM == PAN_WDDM_DXGI_R8G8B8A8_UNORM &&
                 FMT_B8G8R8A8_UNORM == PAN_WDDM_DXGI_B8G8R8A8_UNORM &&
                 FMT_B8G8R8X8_UNORM_SRGB == PAN_WDDM_DXGI_B8G8R8X8_UNORM_SRGB,
              "DXGI format values match the shared display rules");

inline bool
FormatOk(unsigned format)
{
   return format == FMT_B8G8R8A8_UNORM ||
          format == FMT_B8G8R8X8_UNORM ||
          format == FMT_R8G8B8A8_UNORM ||
          format == FMT_B8G8R8A8_UNORM_SRGB ||
          format == FMT_B8G8R8X8_UNORM_SRGB ||
          format == FMT_R8G8B8A8_UNORM_SRGB ||
          format == FMT_R10G10B10A2_UNORM;
}

/* 六个 32 位 RGB 格式（含 _SRGB）线性即可扫描；R10G10B10A2_UNORM 只有按 AFBC
 * 建才可扫描。规则按内核显示一侧的段选择，写在 pan_wddm_display.h（D3D12 用户态
 * 驱动用同一份）。UmdPolicy.h 的 FormatScanoutOkFor 与分配分类按它判。 */
inline bool
ScannableLinearFormat(unsigned format)
{
   return pan_wddm_display_format_scannable_linear(format);
}

inline bool
ScannableWithAfbcFormat(unsigned format, bool afbc)
{
   return pan_wddm_display_format_scannable(format, afbc);
}

/* 内核核对口径要求 RKG_SURF_PRIV.SampleCount == 1；DDI 的 SampleDesc.Count 在
 * "未指定"时是 0，按单采样算。建资源时写进私有数据的是这个值。 */
inline unsigned
SampleCountFor(unsigned samples)
{
   return samples == 0u ? 1u : samples;
}

/* 打开方对 AFBC 资源级私有数据的核对（OpenResource 与单测共用）：修饰符只认
 * 这一种，行距等于布局给出的 WSI 行距，分配长度不小于总长。 */
enum OpenCheck {
   OPEN_OK = 0,
   OPEN_REJECT_MODIFIER,
   OPEN_REJECT_PITCH,
   OPEN_REJECT_SIZE,
};

inline OpenCheck
OpenCheckFor(uint64_t modifier, uint32_t pitch, uint32_t expected_pitch,
             uint64_t alloc_size, uint64_t required_size)
{
   if (modifier != MODIFIER_AFBC)
      return OPEN_REJECT_MODIFIER;
   if (pitch != expected_pitch)
      return OPEN_REJECT_PITCH;
   if (alloc_size < required_size)
      return OPEN_REJECT_SIZE;
   return OPEN_OK;
}

inline const char *
OpenCheckName(OpenCheck c)
{
   switch (c) {
   case OPEN_OK: return "ok";
   case OPEN_REJECT_MODIFIER: return "modifier is not 0x0800000000000051";
   case OPEN_REJECT_PITCH: return "pitch does not match the AFBC layout";
   case OPEN_REJECT_SIZE: return "allocation is shorter than the AFBC layout";
   default: return "unknown open check";
   }
}

/* D3D10 DDI 的枚举值，写死避免单测要 WDK 头。[SDK: um/d3d10umddi.h]
 * 用法、CPU 访问、绑定与杂项四个枚举的"未定/未指定"取值都是 0。 */
static const unsigned USAGE_DEFAULT = 0u;
static const unsigned USAGE_IMMUTABLE = 1u;
static const unsigned USAGE_DYNAMIC = 2u;
static const unsigned USAGE_STAGING = 3u;

static const unsigned CPU_ACCESS_WRITE = 0x00000001u;
static const unsigned CPU_ACCESS_READ = 0x00000002u;
static const unsigned CPU_ACCESS_MASK = 0x00000003u;

static const unsigned BIND_VERTEX_BUFFER = 0x00000001u;
static const unsigned BIND_INDEX_BUFFER = 0x00000002u;
static const unsigned BIND_CONSTANT_BUFFER = 0x00000004u;
static const unsigned BIND_SHADER_RESOURCE = 0x00000008u;
static const unsigned BIND_STREAM_OUTPUT = 0x00000010u;
static const unsigned BIND_RENDER_TARGET = 0x00000020u;
static const unsigned BIND_DEPTH_STENCIL = 0x00000040u;
static const unsigned BIND_PRESENT = 0x00000080u;
static const unsigned BIND_UNORDERED_ACCESS = 0x00000100u;

/* GDI 兼容是 DDI 枚举的保留位（D3D11_RESOURCE_MISC_GDI_COMPATIBLE = 0x200）。
 * [SDK: um/d3d10umddi.h 的 D3D10_DDI_RESOURCE_MISC_FLAG] */
static const unsigned MISC_GDI_COMPATIBLE = 0x00000200u;

/* 建资源描述里与资格判定有关的字段，全部是运行时原样传来的值。 */
struct Desc {
   unsigned format;       /* DXGI_FORMAT */
   unsigned width;
   unsigned height;
   unsigned mip_levels;   /* MipLevels */
   unsigned array_size;   /* ArraySize */
   unsigned samples;      /* SampleDesc.Count，0 表示单采样 */
   unsigned usage;        /* D3D10_DDI_USAGE */
   unsigned bind_flags;   /* D3D10_DDI_RESOURCE_BIND_FLAG */
   unsigned cpu_access;   /* D3D10_DDI_CPU_ACCESS（MapFlags） */
   unsigned misc_flags;   /* D3D10_DDI_RESOURCE_MISC_FLAG */
   /* 窗口 BitBlt 交换链的后备缓冲，由调用方按 WindowedBltBackBufferFor 填。 */
   bool windowed_blt_back_buffer;
};

/* 窗口 BitBlt 交换链的后备缓冲：BitBlt 模型（不共享、带 BIND_PRESENT）、没有
 * 主表面描述，也没有被记成主表面。这类缓冲不扫描，内容只经 GPU 交帧的拷贝
 * 程序或 GDI 读回读出，两条路都按线性内存读，按 AFBC 建省不下带宽，还会失去
 * GPU 交帧。
 * 三个输入由调用方计算（本头不能包含 UmdPolicy.h）：
 *   blt_model_buffer      UmdPolicy.h 的 IsBltModelBuffer(MiscFlags, BindFlags)
 *   has_primary_desc      pPrimaryDesc 非空
 *   dwm_swapchain_buffer  走共享路径且 MiscFlags 为 0。dwm 的交换链缓冲（开发板
 *                         实测 MiscFlags 0x0、BindFlags 0xa8、没有主表面描述）
 *                         同样满足前两项，它是直接翻转询问里的一方，修饰符要与
 *                         应用的可显示缓冲相同，不算窗口 BitBlt 后备缓冲；应用的
 *                         BitBlt 后备缓冲带 DISCARD_ON_PRESENT（开发板实测 0x8）。 */
inline bool
WindowedBltBackBufferFor(bool blt_model_buffer, bool has_primary_desc,
                         bool dwm_swapchain_buffer)
{
   return blt_model_buffer && !has_primary_desc && !dwm_swapchain_buffer;
}

enum Eligibility {
   ELIGIBLE_OK = 0,
   ELIGIBLE_REJECT_NULL,
   ELIGIBLE_REJECT_SIZE,
   ELIGIBLE_REJECT_MIP,
   ELIGIBLE_REJECT_ARRAY,
   ELIGIBLE_REJECT_SAMPLES,
   ELIGIBLE_REJECT_FORMAT,
   ELIGIBLE_REJECT_BIND,
   ELIGIBLE_REJECT_USAGE,
   ELIGIBLE_REJECT_CPU_ACCESS,
   ELIGIBLE_REJECT_GDI_COMPATIBLE,
   /* 最后一项：Resource.cpp 的拒绝计数数组按它定长，新原因加在它前面。 */
   ELIGIBLE_REJECT_WINDOWED_BLT,
};

/* 判定次序固定，先便宜的先判。返回第一条不满足的条件；OK 才按 AFBC 建。 */
inline Eligibility
EligibilityFor(const Desc *d)
{
   if (!d)
      return ELIGIBLE_REJECT_NULL;
   if (d->width == 0 || d->height == 0)
      return ELIGIBLE_REJECT_SIZE;
   if (d->mip_levels != 1)
      return ELIGIBLE_REJECT_MIP;
   if (d->array_size != 1)
      return ELIGIBLE_REJECT_ARRAY;
   if (d->samples > 1)
      return ELIGIBLE_REJECT_SAMPLES;
   if (!FormatOk(d->format))
      return ELIGIBLE_REJECT_FORMAT;
   /* 可显示的 2D 颜色表面：带 BIND_PRESENT，且不带缓冲、深度模板与 UAV 绑定。
    * UAV 与 panfrost 自选 AFBC 的规则一致：绑定里有允许集合以外的位（含
    * PIPE_BIND_SHADER_IMAGE）就不选 AFBC [参考: src/gallium/drivers/panfrost/
    * pan_resource.c 的 panfrost_should_afbc 的 valid_binding]；显式修饰符建的
    * AFBC 资源绑成图像时 UAV 写进影子副本，扫描读的原 BO 看不到这些写入。 */
   if ((d->bind_flags & BIND_PRESENT) == 0 ||
       (d->bind_flags & (BIND_VERTEX_BUFFER | BIND_INDEX_BUFFER |
                         BIND_CONSTANT_BUFFER | BIND_STREAM_OUTPUT |
                         BIND_DEPTH_STENCIL | BIND_UNORDERED_ACCESS)) != 0)
      return ELIGIBLE_REJECT_BIND;
   /* 只有 DEFAULT 与 IMMUTABLE 不可映射；DYNAMIC、STAGING 与表外取值一律线性。 */
   if (d->usage != USAGE_DEFAULT && d->usage != USAGE_IMMUTABLE)
      return ELIGIBLE_REJECT_USAGE;
   if ((d->cpu_access & CPU_ACCESS_MASK) != 0)
      return ELIGIBLE_REJECT_CPU_ACCESS;
   if ((d->misc_flags & MISC_GDI_COMPATIBLE) != 0)
      return ELIGIBLE_REJECT_GDI_COMPATIBLE;
   if (d->windowed_blt_back_buffer)
      return ELIGIBLE_REJECT_WINDOWED_BLT;
   return ELIGIBLE_OK;
}

inline bool
Eligible(const Desc *d)
{
   return EligibilityFor(d) == ELIGIBLE_OK;
}

/* 日志用的英文原因串；程序输出的字符串一律英文。 */
inline const char *
EligibilityName(Eligibility e)
{
   switch (e) {
   case ELIGIBLE_OK: return "eligible";
   case ELIGIBLE_REJECT_NULL: return "null descriptor";
   case ELIGIBLE_REJECT_SIZE: return "zero width or height";
   case ELIGIBLE_REJECT_MIP: return "not single mip";
   case ELIGIBLE_REJECT_ARRAY: return "not single layer";
   case ELIGIBLE_REJECT_SAMPLES: return "multisampled";
   case ELIGIBLE_REJECT_FORMAT: return "format is not an AFBC primary format";
   case ELIGIBLE_REJECT_BIND: return "bind flags are not a displayable 2D color surface";
   case ELIGIBLE_REJECT_USAGE: return "usage is DYNAMIC, STAGING or unknown";
   case ELIGIBLE_REJECT_CPU_ACCESS: return "CPU read or write access";
   case ELIGIBLE_REJECT_GDI_COMPATIBLE: return "GDI compatible";
   case ELIGIBLE_REJECT_WINDOWED_BLT:
      return "windowed bitblt back buffer: the gpu copy route and gdi readback "
             "read linear memory";
   default: return "unknown eligibility";
   }
}

}  /* namespace d3d10umd_afbc_primary */

#endif /* D3D10UMD_AFBC_PRIMARY_H */
