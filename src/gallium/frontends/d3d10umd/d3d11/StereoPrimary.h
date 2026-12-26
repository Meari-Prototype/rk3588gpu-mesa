/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * StereoPrimary.h --
 *    立体主表面的形状判定、右视图偏移、资源级私有数据三项与呈现标志的换算
 *    （纯逻辑，PC 单测见 StereoPrimary_test.cpp；不依赖 windows.h、D3D DDI 头
 *    与 gallium）。
 *
 *    立体主表面是一个线性两层数组：左视图在分配起点，右视图在
 *    RightOffset = ⌈行距 × 高 ÷ 4096⌉ × 4096。右视图要成为 VOP2 窗口的页首，
 *    所以层距按 4 KiB 取整；分配大小取两个 RightOffset。资源级私有数据的
 *    Flags / ArraySize / RightOffset 三项与内核的 RkgS3dSurfCheck 同一口径，
 *    其余字段由 CreateSharedResource 按现有主表面的填法填写。
 * 文档：DSP-TOP-S3D
 */
#ifndef D3D10UMD_STEREO_PRIMARY_H
#define D3D10UMD_STEREO_PRIMARY_H

#include <stdint.h>
#include <string.h>

/* 共享契约头只给 RKG_SURF_PRIV 的布局与立体位常量；本头不包含 gallium 头。 */
#include "rk3588gpu_wddm.h"

namespace d3d10umd_stereo_primary {

/* DXGI_DDI_PRIMARY_STEREO 与 DXGI_DDI_PRESENT_FLAGS 的两个立体位，写死避免
 * 单测要 WDK 头。[SDK: um/dxgiddi.h、207-208] */
static const unsigned DDI_PRIMARY_STEREO = 0x4u;
static const unsigned PRESENT_PREFER_RIGHT = 0x4u;
static const unsigned PRESENT_TEMPORARY_MONO = 0x8u;

/* D3DKMT_PRESENTFLAGS 的对应位。[SDK: shared/d3dkmthk.h] */
static const uint32_t KMT_FLIP_STEREO = 0x00020000u;
static const uint32_t KMT_FLIP_STEREO_TEMPORARY_MONO = 0x00040000u;
static const uint32_t KMT_FLIP_STEREO_PREFER_RIGHT = 0x00080000u;
static const uint32_t KMT_BLT_STEREO_USE_RIGHT = 0x00100000u;
static const uint32_t KMT_FLIP_ONLY_STEREO_MASK =
   KMT_FLIP_STEREO | KMT_FLIP_STEREO_TEMPORARY_MONO |
   KMT_FLIP_STEREO_PREFER_RIGHT;

static const unsigned STEREO_ARRAY_SIZE = 2u;
static const uint32_t RIGHT_ALIGN = 4096u;

/* 线性即可扫描的六个 32 位 RGB 格式（DXGI 原值）。R10G10B10A2_UNORM 只有
 * AFBC 可扫描；立体主表面强制线性，不能拿它建可扫描的立体分配。 */
static const unsigned DXGI_FMT_R8G8B8A8_UNORM = 28u;
static const unsigned DXGI_FMT_R8G8B8A8_UNORM_SRGB = 29u;
static const unsigned DXGI_FMT_R10G10B10A2_UNORM = 24u;
static const unsigned DXGI_FMT_B8G8R8A8_UNORM = 87u;
static const unsigned DXGI_FMT_B8G8R8X8_UNORM = 88u;
static const unsigned DXGI_FMT_B8G8R8A8_UNORM_SRGB = 91u;
static const unsigned DXGI_FMT_B8G8R8X8_UNORM_SRGB = 93u;

inline bool
LinearScanoutFormatOk(unsigned format)
{
   return format == DXGI_FMT_R8G8B8A8_UNORM ||
          format == DXGI_FMT_R8G8B8A8_UNORM_SRGB ||
          format == DXGI_FMT_B8G8R8A8_UNORM ||
          format == DXGI_FMT_B8G8R8X8_UNORM ||
          format == DXGI_FMT_B8G8R8A8_UNORM_SRGB ||
          format == DXGI_FMT_B8G8R8X8_UNORM_SRGB;
}

/* 建资源时的形状结论。ArraySize 不是 2 是参数错误；mip 与采样不是单层单采样
 * 时右视图偏移公式不适用，按布局无法创建处理。 */
enum ShapeVerdict {
   SHAPE_NOT_STEREO = 0,
   SHAPE_OK,
   SHAPE_BAD_ARRAY_SIZE,
   SHAPE_BAD_MIP_LEVELS,
   SHAPE_BAD_SAMPLES,
};

inline ShapeVerdict
ShapeFor(bool has_primary_desc, unsigned primary_flags, unsigned array_size,
         unsigned mip_levels, unsigned samples)
{
   if (!has_primary_desc || (primary_flags & DDI_PRIMARY_STEREO) == 0)
      return SHAPE_NOT_STEREO;
   if (array_size != STEREO_ARRAY_SIZE)
      return SHAPE_BAD_ARRAY_SIZE;
   if (mip_levels != 1u)
      return SHAPE_BAD_MIP_LEVELS;
   if (samples > 1u)
      return SHAPE_BAD_SAMPLES;
   return SHAPE_OK;
}

inline const char *
ShapeVerdictName(ShapeVerdict v)
{
   switch (v) {
   case SHAPE_NOT_STEREO: return "not a stereo primary";
   case SHAPE_OK: return "ok";
   case SHAPE_BAD_ARRAY_SIZE: return "ArraySize is not 2";
   case SHAPE_BAD_MIP_LEVELS: return "MipLevels is not 1";
   case SHAPE_BAD_SAMPLES: return "multisampled";
   default: return "unknown stereo primary shape verdict";
   }
}

enum LayoutStatus {
   LAYOUT_OK = 0,
   LAYOUT_ZERO_INPUT,
   LAYOUT_OFFSET_TOO_LARGE,
   LAYOUT_ALLOCATION_TOO_LARGE,
};

struct Layout {
   uint64_t view_size;
   uint32_t right_offset;
   uint64_t allocation_size;
};

/* 右视图偏移与分配大小。宽度不参与公式，留在入参里让调用点按一个视图的
 * 完整形状传值；pitch 是创建方写进私有数据的同一行距。 */
inline Layout
LayoutFor(unsigned width, unsigned height, uint32_t pitch, LayoutStatus *status)
{
   Layout out = { 0u, 0u, 0u };
   const uint64_t view = (uint64_t)pitch * height;

   (void)width;
   if (height == 0 || pitch == 0) {
      *status = LAYOUT_ZERO_INPUT;
      return out;
   }
   const uint64_t right = ((view + RIGHT_ALIGN - 1u) / RIGHT_ALIGN) * RIGHT_ALIGN;
   if (right > 0xFFFFFFFFull) {
      *status = LAYOUT_OFFSET_TOO_LARGE;
      return out;
   }
   const uint64_t total = right * 2u;
   if (total > 0xFFFFFFFFFFFFull) {
      *status = LAYOUT_ALLOCATION_TOO_LARGE;
      return out;
   }
   out.view_size = view;
   out.right_offset = (uint32_t)right;
   out.allocation_size = total;
   *status = LAYOUT_OK;
   return out;
}

inline const char *
LayoutStatusName(LayoutStatus s)
{
   switch (s) {
   case LAYOUT_OK: return "ok";
   case LAYOUT_ZERO_INPUT: return "zero pitch or height";
   case LAYOUT_OFFSET_TOO_LARGE: return "right view offset does not fit 32 bits";
   case LAYOUT_ALLOCATION_TOO_LARGE: return "stereo allocation size is too large";
   default: return "unknown stereo layout status";
   }
}

/* 资源级私有数据的公共填法。这个入口就是 CreateSharedResource 的生产填法，
 * 单测用它生成非立体样本后与手工写出的 56 字节期望比；不能只把同一套
 * 测试侧临时代码同自身比较。sample_count 由调用方按 DDI 的 0=未指定规则
 * 先换算成私有数据要求的 1。 */
inline void
FillSurfPrivBase(RKG_SURF_PRIV *surf, unsigned width, unsigned height,
                 uint32_t pitch, unsigned format, unsigned bind_flags,
                 unsigned misc_flags, unsigned mip_levels, unsigned array_size,
                 unsigned sample_count, uint64_t modifier)
{
   memset(surf, 0, sizeof *surf);
   surf->Magic = RKG_SURF_PRIV_MAGIC;
   surf->Version = RKG_SURF_PRIV_VERSION;
   surf->Width = width;
   surf->Height = height;
   surf->Pitch = pitch;
   surf->Format = format;
   surf->BindFlags = bind_flags;
   surf->MiscFlags = misc_flags;
   surf->MipLevels = mip_levels;
   surf->ArraySize = array_size;
   surf->SampleCount = sample_count;
   surf->Modifier = modifier;
}

/* 只写立体新增的三项；其余字段由 FillSurfPrivBase 按现有主表面的填法填写。 */
inline void
FillSurfPriv(RKG_SURF_PRIV *surf, const Layout &layout)
{
   surf->Flags = RKG_SURF_PRIV_F_STEREO;
   surf->ArraySize = STEREO_ARRAY_SIZE;
   surf->RightOffset = layout.right_offset;
}

/* 打开方按资源级私有数据还原立体标记前的核对。结论次序与内核的
 * RkgS3dSurfCheck 相同；mip 与采样两项是导入二维数组布局必须满足的本驱动
 * 形状限制。alloc_size 是 RKG_ALLOC_PRIV2.Size。 */
enum OpenStereoVerdict {
   OPEN_STEREO_NOT_STEREO = 0,
   OPEN_STEREO_OK,
   OPEN_STEREO_BAD_FLAGS,
   OPEN_STEREO_BAD_MODIFIER,
   OPEN_STEREO_BAD_ARRAY_SIZE,
   OPEN_STEREO_BAD_MIP_LEVELS,
   OPEN_STEREO_BAD_SAMPLES,
   OPEN_STEREO_BAD_ALIGNMENT,
   OPEN_STEREO_SMALL_OFFSET,
   OPEN_STEREO_ALLOCATION_SHORT,
};

inline OpenStereoVerdict
OpenStereoFor(uint32_t flags, uint64_t modifier, unsigned array_size,
              unsigned mip_levels, unsigned samples, uint32_t pitch,
              unsigned height, uint64_t right_offset, uint64_t alloc_size)
{
   const uint64_t view = (uint64_t)pitch * height;

   if ((flags & RKG_SURF_PRIV_F_STEREO) == 0)
      return OPEN_STEREO_NOT_STEREO;
   if ((flags & ~((uint32_t)RKG_SURF_PRIV_F_STEREO)) != 0)
      return OPEN_STEREO_BAD_FLAGS;
   if (modifier != 0)
      return OPEN_STEREO_BAD_MODIFIER;
   if (array_size != STEREO_ARRAY_SIZE)
      return OPEN_STEREO_BAD_ARRAY_SIZE;
   if (mip_levels != 1u)
      return OPEN_STEREO_BAD_MIP_LEVELS;
   if (samples != 1u)
      return OPEN_STEREO_BAD_SAMPLES;
   if ((right_offset & (RIGHT_ALIGN - 1u)) != 0)
      return OPEN_STEREO_BAD_ALIGNMENT;
   if (right_offset < view)
      return OPEN_STEREO_SMALL_OFFSET;
   if (right_offset > alloc_size || view > alloc_size - right_offset)
      return OPEN_STEREO_ALLOCATION_SHORT;
   return OPEN_STEREO_OK;
}

inline const char *
OpenStereoVerdictName(OpenStereoVerdict v)
{
   switch (v) {
   case OPEN_STEREO_NOT_STEREO: return "not stereo";
   case OPEN_STEREO_OK: return "ok";
   case OPEN_STEREO_BAD_FLAGS: return "unknown surface flags";
   case OPEN_STEREO_BAD_MODIFIER: return "modifier is not linear";
   case OPEN_STEREO_BAD_ARRAY_SIZE: return "ArraySize is not 2";
   case OPEN_STEREO_BAD_MIP_LEVELS: return "MipLevels is not 1";
   case OPEN_STEREO_BAD_SAMPLES: return "SampleCount is not 1";
   case OPEN_STEREO_BAD_ALIGNMENT: return "RightOffset is not 4096-byte aligned";
   case OPEN_STEREO_SMALL_OFFSET: return "RightOffset is smaller than one view";
   case OPEN_STEREO_ALLOCATION_SHORT: return "allocation is too short for two views";
   default: return "unknown stereo open verdict";
   }
}

/* 一次呈现要补进 D3DKMT_PRESENT.Flags 的立体位：
 *   Flip：FlipStereo；PreferRight / TemporaryMono 只在 Flip 时转成对应的
 *         flip-only 位；
 *   Blt： 立体分配到单目分配时，PreferRight 或源子资源 1 都表示取右视图，
 *         置 BltStereoUseRight；Blt 不置任何 flip-only 位。
 * 非立体源的答案是 0，调用方因此可以完全不动运行时给的标志。 */
inline uint32_t
PresentKmtFlagsFor(bool stereo_primary, bool flip, unsigned dxgi_present_flags,
                   unsigned src_subresource, bool dst_stereo)
{
   uint32_t out = 0;

   if (!stereo_primary)
      return 0;
   if (flip) {
      out |= KMT_FLIP_STEREO;
      if ((dxgi_present_flags & PRESENT_PREFER_RIGHT) != 0)
         out |= KMT_FLIP_STEREO_PREFER_RIGHT;
      if ((dxgi_present_flags & PRESENT_TEMPORARY_MONO) != 0)
         out |= KMT_FLIP_STEREO_TEMPORARY_MONO;
      return out;
   }
   if (!dst_stereo &&
       ((dxgi_present_flags & PRESENT_PREFER_RIGHT) != 0 || src_subresource == 1u))
      out |= KMT_BLT_STEREO_USE_RIGHT;
   return out;
}

/* DXGIDDICB_PRESENT / D3DKMT_PRESENT 都没有子资源字段。立体 Flip 帧交的是整个
 * 分配（两层一起换），只有源子资源 0 能表达这个输入；源子资源 1 只指右视图，
 * 不能当整个分配交。目的子资源同理（Flip 路通常没有目的资源）。 */
inline bool
FlipPresentCanExpressAllocation(unsigned src_subresource, unsigned dst_subresource,
                                bool has_dst)
{
   return src_subresource == 0u && (!has_dst || dst_subresource == 0u);
}

/* 立体主表面的 DXGI blit：子资源 0 是左视图、1 是右视图。单 mip 的 gallium
 * 二维数组也用同一个编号（层号），所以转换是恒等；把它单列出来，让调用点
 * 不走"整个数组"或"加倍高"的误算。 */
inline unsigned
BltSourceSubresourceFor(unsigned src_subresource)
{
   return src_subresource;
}

/* 拷贝式轮换要拷的子资源个数。立体主表面的两个视图跟内容一起轮换，不能
 * 只拷第 0 层；非立体单层的答案仍是 1，与旧路径逐字相同。 */
inline unsigned
RotateSubresourceCount(unsigned array_size, unsigned mip_levels)
{
   return array_size * mip_levels;
}

}  /* namespace d3d10umd_stereo_primary */

#endif /* D3D10UMD_STEREO_PRIMARY_H */
