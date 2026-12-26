/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 共享堆与资源的纯函数（模块文档
 * rk3588gpu-win/docs/d3d12/sharing/shared-resources/）。
 *
 * 建的一侧：资源标志与 D3D10 DDI 绑定位的换算、跨 API 的格式集合、D3D11 可共享
 * 形状的判定、按实际布局决定头部（RKG_SURF_PRIV）能不能写。开的一侧：把另一进程
 * 交给的资源级与分配级私有数据按不可信输入还原成堆描述、资源描述与布局路线，判定
 * 次序固定。跨适配器纹理的拒绝原因也在这里。全是 header-only 的纯函数，不做系统
 * 调用、不读模块状态、不写日志，入口与单测都直接调用。
 *
 * 依赖 D3D12 DDI 头（经 d3d12_adapter.h 一并引入 windows.h、NTSTATUS 与四个
 * const 守卫）、d3d12_format.h 的格式表、d3d12_texture_rules.h 的 mip 与层数
 * 解析、d3d12_heap_rules.h 的分配私有数据核对口径与堆已知位、d3d12_resource_rules.h
 * 的资源已知位（描述块取值集合的编译期核对用）、主仓库的两个共享契约头，以及
 * 两个前端共用的 pan_wddm_shared_desc.h（描述块与头部）与 pan_wddm_display.h
 * （行距对齐）。跨适配器堆（标准分配建的已有系统内存堆）的分配私有数据
 * RKG_STD_ALLOC_PRIV 与类型、子类型常量取自内核驱动的 stdalloc.h，与写入方同一份
 * 定义。头部与 RKG_SURF_PRIV 逐字节相同，本头用编译期断言钉住，内核口径
 * 的核对（RkgSurfValidate）直接按契约头的类型调。
 *
 * 文档：D12-SHR-RES
 */

#ifndef D3D12_SHARED_RULES_H
#define D3D12_SHARED_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_format.h"
#include "d3d12_heap_rules.h"
#include "d3d12_resource_rules.h"
#include "d3d12_texture_rules.h"
#include "rk3588gpu_wddm.h"
#include "stdalloc.h"
#include "surfdesc.h"

#include "../win32_umd_common/pan_wddm_display.h"
#include "../lib/kmod/pan_wddm_shared_desc.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if defined(__cplusplus)
#define D3D12_SHARED_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
#define D3D12_SHARED_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif

/* 两个前端共用的头部与主仓库契约头的 RKG_SURF_PRIV 逐字节相同：d3d12_shared_rules.h
 * 把头部按契约头的类型交给 RkgSurfValidate，下面的断言保证这个转换安全。大小与
 * 14 个字段的偏移逐个对照：契约头改字段次序（含同宽字段换位）时这里编译失败。 */
D3D12_SHARED_STATIC_ASSERT(sizeof(struct pan_wddm_shared_head) == sizeof(RKG_SURF_PRIV),
                           "the shared head is the RKG_SURF_PRIV layout");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, magic) ==
                              offsetof(RKG_SURF_PRIV, Magic),
                           "shared head magic mirrors RKG_SURF_PRIV.Magic");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, version) ==
                              offsetof(RKG_SURF_PRIV, Version),
                           "shared head version mirrors RKG_SURF_PRIV.Version");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, flags) ==
                              offsetof(RKG_SURF_PRIV, Flags),
                           "shared head flags mirror RKG_SURF_PRIV.Flags");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, width) ==
                              offsetof(RKG_SURF_PRIV, Width),
                           "shared head width mirrors RKG_SURF_PRIV.Width");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, height) ==
                              offsetof(RKG_SURF_PRIV, Height),
                           "shared head height mirrors RKG_SURF_PRIV.Height");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, pitch) ==
                              offsetof(RKG_SURF_PRIV, Pitch),
                           "shared head pitch mirrors RKG_SURF_PRIV.Pitch");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, format) ==
                              offsetof(RKG_SURF_PRIV, Format),
                           "shared head format mirrors RKG_SURF_PRIV.Format");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, bind_flags) ==
                              offsetof(RKG_SURF_PRIV, BindFlags),
                           "shared head bind flags mirror RKG_SURF_PRIV.BindFlags");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, misc_flags) ==
                              offsetof(RKG_SURF_PRIV, MiscFlags),
                           "shared head misc flags mirror RKG_SURF_PRIV.MiscFlags");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, mip_levels) ==
                              offsetof(RKG_SURF_PRIV, MipLevels),
                           "shared head mip levels mirror RKG_SURF_PRIV.MipLevels");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, array_size) ==
                              offsetof(RKG_SURF_PRIV, ArraySize),
                           "shared head array size mirrors RKG_SURF_PRIV.ArraySize");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, sample_count) ==
                              offsetof(RKG_SURF_PRIV, SampleCount),
                           "shared head sample count mirrors RKG_SURF_PRIV.SampleCount");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, reserved) ==
                              offsetof(RKG_SURF_PRIV, RightOffset),
                           "shared head reserved mirrors RKG_SURF_PRIV.RightOffset");
D3D12_SHARED_STATIC_ASSERT(offsetof(struct pan_wddm_shared_head, modifier) ==
                              offsetof(RKG_SURF_PRIV, Modifier),
                           "shared head modifier mirrors RKG_SURF_PRIV.Modifier");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_HEAD_MAGIC == RKG_SURF_PRIV_MAGIC,
                           "the shared head magic is RKG_SURF_PRIV_MAGIC");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_HEAD_VERSION == RKG_SURF_PRIV_VERSION,
                           "the shared head version is RKG_SURF_PRIV_VERSION");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_HEAD_F_STEREO == RKG_SURF_PRIV_F_STEREO,
                           "the shared head stereo flag is RKG_SURF_PRIV_F_STEREO");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_MOD_LINEAR == RKG_SURF_MOD_LINEAR,
                           "the linear modifier matches the contract header");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_MOD_AFBC_0X51 == RKG_SURF_MOD_AFBC,
                           "the AFBC modifier matches the contract header");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_DESC_MAGIC != RKG_SURF_PRIV_MAGIC &&
                              PAN_WDDM_SHARED_DESC_MAGIC != RKG_ALLOC_PRIV_MAGIC,
                           "the description block magic differs from the head magics");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_DESC_VERSION == 3,
                           "the description block version is 3");
/* 打开侧收的表就是 D3D11 一侧的十一位：少了任何一位，原生 D3D11 或映射层建的
 * 头部带这一位时会落成"未知位"，整份分配都打不开。 */
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_BIND_POSSIBLE == 0x7FFu,
                           "the possible bind flag table is the eleven bits");
/* 线性行距的两种口径（契约头 §15）：pan_wddm_display.h 只含标准头，按设计不引契约头，
 * 它的创建口径与 pan_wddm_shared_desc.h 的导入下限在这里钉到契约头；stdalloc.h 的
 * 别名改回别的字面值时同样编不过。 */
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_DISPLAY_PITCH_ALIGN == RKG_SURF_PITCH_ALIGN,
                           "the display pitch is the contract creation pitch");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_PITCH_ALIGN == RKG_SURF_IMPORT_PITCH_ALIGN,
                           "the description block pitch is the contract import pitch");
D3D12_SHARED_STATIC_ASSERT(RKG_STD_PITCH_ALIGN == RKG_SURF_PITCH_ALIGN,
                           "the standard allocation pitch is the contract creation pitch");

/* 描述块的取值集合与 DDI 枚举、与本驱动建堆和建资源时收下的已知位集相同。共用头
 * 不能包含 DDI 头，数值在那里按 WDK 28000 抄写；这里核成相同，建方收下的位开方
 * 一定认得（反过来，开方收而建方拒的位也不会出现）。 */
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_HEAP_FLAGS_KNOWN ==
                              D3D12_HEAP_FLAGS_KNOWN,
                           "the shared heap flag set is the heap creation set");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_RESOURCE_FLAGS_KNOWN ==
                              D3D12_RESOURCE_FLAGS_KNOWN,
                           "the shared resource flag set is the resource "
                           "creation set");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_HEAP_FLAG_NON_RT_DS_TEXTURES ==
                                 D3D12DDI_HEAP_FLAG_NON_RT_DS_TEXTURES &&
                              PAN_WDDM_SHARED_HEAP_FLAG_BUFFERS ==
                                 D3D12DDI_HEAP_FLAG_BUFFERS &&
                              PAN_WDDM_SHARED_HEAP_FLAG_COHERENT_SYSTEMWIDE ==
                                 D3D12DDI_HEAP_FLAG_COHERENT_SYSTEMWIDE &&
                              PAN_WDDM_SHARED_HEAP_FLAG_PRIMARY ==
                                 D3D12DDI_HEAP_FLAG_PRIMARY &&
                              PAN_WDDM_SHARED_HEAP_FLAG_RT_DS_TEXTURES ==
                                 D3D12DDI_HEAP_FLAG_RT_DS_TEXTURES &&
                              PAN_WDDM_SHARED_HEAP_FLAG_DENY_L0_DEMOTION ==
                                 D3D12DDI_HEAP_FLAG_0041_DENY_L0_DEMOTION &&
                              PAN_WDDM_SHARED_HEAP_FLAG_IMPLICIT ==
                                 D3D12DDI_HEAP_FLAG_0115_IMPLICIT,
                           "the shared heap flag values are the DDI values");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_RF_RENDER_TARGET ==
                                 D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET &&
                              PAN_WDDM_SHARED_RF_DEPTH_STENCIL ==
                                 D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL &&
                              PAN_WDDM_SHARED_RF_CROSS_ADAPTER ==
                                 D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER &&
                              PAN_WDDM_SHARED_RF_SIMULTANEOUS_ACCESS ==
                                 D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS &&
                              PAN_WDDM_SHARED_RF_SHADER_RESOURCE ==
                                 D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE &&
                              PAN_WDDM_SHARED_RF_VIDEO_DECODE_REFERENCE_ONLY ==
                                 D3D12DDI_RESOURCE_FLAG_0020_VIDEO_DECODE_REFERENCE_ONLY &&
                              PAN_WDDM_SHARED_RF_CONTENT_PROTECTION ==
                                 D3D12DDI_RESOURCE_FLAG_0020_CONTENT_PROTECTION &&
                              PAN_WDDM_SHARED_RF_UNORDERED_ACCESS ==
                                 D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS,
                           "the shared resource flag values are the DDI values");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_MEMORY_POOL_L0 ==
                                 D3D12DDI_MEMORY_POOL_L0 &&
                              PAN_WDDM_SHARED_MEMORY_POOL_L1 ==
                                 D3D12DDI_MEMORY_POOL_L1 &&
                              PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE ==
                                 D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE &&
                              PAN_WDDM_SHARED_CPU_PAGE_WRITE_COMBINE ==
                                 D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE &&
                              PAN_WDDM_SHARED_CPU_PAGE_WRITE_BACK ==
                                 D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK,
                           "the shared pool and CPU page values are the DDI "
                           "values");
D3D12_SHARED_STATIC_ASSERT(PAN_WDDM_SHARED_RT_BUFFER == D3D12DDI_RT_BUFFER &&
                              PAN_WDDM_SHARED_RT_TEXTURE1D ==
                                 D3D12DDI_RT_TEXTURE1D &&
                              PAN_WDDM_SHARED_RT_TEXTURE2D ==
                                 D3D12DDI_RT_TEXTURE2D &&
                              PAN_WDDM_SHARED_RT_TEXTURE3D ==
                                 D3D12DDI_RT_TEXTURE3D &&
                              PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED ==
                                 D3D12DDI_TL_UNDEFINED &&
                              PAN_WDDM_SHARED_TEXTURE_LAYOUT_ROW_MAJOR ==
                                 D3D12DDI_TL_ROW_MAJOR,
                           "the shared resource type and layout values are the "
                           "DDI values");

/* ---- 一、标志换算 --------------------------------------------------------- */

/* D3D11 一侧可能的十一位绑定位都定义在两前端共用的 pan_wddm_shared_desc.h 里
 * （PAN_WDDM_SHARED_BIND_*，位值取 WDK 的 D3D10_DDI_BIND_* 与
 * D3D11_1DDI_BIND_VIDEO_ENCODER）。本头不另立数值，只按本模块的旧名引过去，
 * 免得两张表漂开。 */
#define D3D12_SHARED_BIND_VERTEX_BUFFER PAN_WDDM_SHARED_BIND_VERTEX_BUFFER
#define D3D12_SHARED_BIND_INDEX_BUFFER PAN_WDDM_SHARED_BIND_INDEX_BUFFER
#define D3D12_SHARED_BIND_CONSTANT_BUFFER PAN_WDDM_SHARED_BIND_CONSTANT_BUFFER
#define D3D12_SHARED_BIND_STREAM_OUTPUT PAN_WDDM_SHARED_BIND_STREAM_OUTPUT
#define D3D12_SHARED_BIND_VIDEO_ENCODER PAN_WDDM_SHARED_BIND_VIDEO_ENCODER

/* 打开方接受的整张表：D3D11 运行时按它记下的描述建视图，D3D 用户态驱动建出的资源
 * 可能带其中的每一位 [参考: ext-src/D3D12TranslationLayer/src/
 * SharedResourceHelpers.cpp 的 ConvertPossibleBindFlags]。写侧按形状写这张表里
 * 属于该形状的位（见 d3d12_shared_bind_flags_possible），打开侧收整张表；表外的位
 * （例如 VIDEO_CAPTURE 0x800）仍按未知位拒。 */
#define D3D12_SHARED_BIND_POSSIBLE PAN_WDDM_SHARED_BIND_POSSIBLE

/* D3D12 资源标志（D3D12DDI_RESOURCE_FLAG_*）与 D3D10 DDI 绑定位的换算，两个
 * 方向各用一个函数。位值取 WDK d3d10umddi.h 的 D3D10_DDI_BIND_SHADER_RESOURCE
 * （0x8）、D3D10_DDI_BIND_RENDER_TARGET（0x20）、D3D10_DDI_BIND_DEPTH_STENCIL
 * （0x40）、D3D10_DDI_BIND_PRESENT（0x80）、D3D11_DDI_BIND_UNORDERED_ACCESS
 * （0x100），写在两前端共用的 pan_wddm_shared_desc.h 里；单测按 SDK 头逐值核对。
 *
 * 正向（建 D3D12 资源共享出去时写头部）：SHADER_RESOURCE（0x10）→ 0x8，
 * RENDER_TARGET（0x1）→ 0x20，UNORDERED_ACCESS（0x80）→ 0x100，
 * DEPTH_STENCIL（0x2）→ 0x40；显示为交换链缓冲时另加 PRESENT（0x80，可显示计划
 * 原有）。SIMULTANEOUS_ACCESS 与 CROSS_ADAPTER 不进绑定：前者不改变哪一类绑定，
 * 后者不是绑定。
 *
 * DEPTH_STENCIL 的目的是让打开方判得出"这张表面不能与 D3D11 共享"：D3D11 的共享
 * 资源不允许带深度模板绑定（UmdPolicy.h 的 SharedRejectFor 同样拒），头部不带这一位
 * 时深度表面会被当作颜色表面打开。写这一位不改变建出的分配。
 *
 * 缓冲的 VB/IB/CB/SO 与可显示二维纹理的 DECODER、VIDEO_ENCODER 不从这个函数里出：
 * 它只看资源标志与"可显示"。缓冲的四位由资源形状定（DDI 上缓冲的绑定位不可见，
 * D3D12 的缓冲资源标志只有渲染目标、深度模板与 UNORDERED_ACCESS 几类），两位视频
 * 绑定还要先核两平面格式的色度起点，三处都在 d3d12_shared_bind_flags_possible 里
 * 加。那个函数与本函数合起来的结果既进头部也进描述块第 3 版的 bind_flags：缓冲的
 * 头部 56 字节全 0、由描述块承担，可显示二维纹理的头部与描述块都带 DECODER、
 * VIDEO_ENCODER（交换链头部因此是 0xa8 | 0x600 = 0x6a8）。 */

static inline unsigned
d3d12_shared_bind_flags(unsigned resource_flags, int displayable)
{
   unsigned bind = 0;

   if ((resource_flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE) != 0)
      bind |= PAN_WDDM_SHARED_BIND_SHADER_RESOURCE;
   if ((resource_flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET) != 0)
      bind |= PAN_WDDM_SHARED_BIND_RENDER_TARGET;
   if ((resource_flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS) != 0)
      bind |= PAN_WDDM_SHARED_BIND_UNORDERED_ACCESS;
   if ((resource_flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0)
      bind |= PAN_WDDM_SHARED_BIND_DEPTH_STENCIL;
   if (displayable)
      bind |= PAN_WDDM_SHARED_BIND_PRESENT;
   return bind;
}

static inline unsigned
d3d12_shared_resource_flags(unsigned bind_flags)
{
   unsigned flags =
      (unsigned)D3D12DDI_RESOURCE_FLAG_0003_SIMULTANEOUS_ACCESS;

   if ((bind_flags & PAN_WDDM_SHARED_BIND_SHADER_RESOURCE) != 0)
      flags |= (unsigned)D3D12DDI_RESOURCE_FLAG_0003_SHADER_RESOURCE;
   if ((bind_flags & PAN_WDDM_SHARED_BIND_RENDER_TARGET) != 0)
      flags |= (unsigned)D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET;
   if ((bind_flags & PAN_WDDM_SHARED_BIND_UNORDERED_ACCESS) != 0)
      flags |= (unsigned)D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS;
   return flags;
}

/* 反向的另一半：头部带的 PRESENT、DECODER、VIDEO_ENCODER 与缓冲的 VB/IB/CB/SO
 * 五位都不进资源标志。前三位是用途（呈现、解码、编码）而不是 D3D12 的资源标志；
 * 后四位在 D3D12 里根本没有对应的资源标志（缓冲的绑定位由命令一侧定，见表头的
 * "不写的六位"）。DEPTH_STENCIL 也不换回：头部带这一位的分配在打开时就被拒
 * （d3d12_shared_head_open），到不了这里。 */

/* ---- 二、跨 API 的格式集合 ----------------------------------------------- */

/* DXGI_FORMAT 的数值 [SDK: shared/dxgiformat.h]，逐档取其枚举值。
 * 四档是运行时自己回答的
 * D3D12_FEATURE_DATA_D3D12_OPTIONS4.SharedResourceCompatibilityTier
 * [参考: ext-src/ms-sdk-api-d3d12/sdk-api-src/content/d3d12/
 * ne-d3d12-d3d12_shared_resource_compatibility_tier.md]，DDI 里没有对应的能力项。
 * 文档写的 DXGI_FORMAT_R8G8B8X8_TYPELESS 在 dxgiformat.h 里没有这一项，第一档的
 * 无类型格式因此是八个数值。 */
#define D3D12_SHARED_FORMAT_R16G16B16A16_FLOAT 10u
#define D3D12_SHARED_FORMAT_R16G16B16A16_TYPELESS 9u
#define D3D12_SHARED_FORMAT_R10G10B10A2_TYPELESS 23u
#define D3D12_SHARED_FORMAT_R10G10B10A2_UNORM 24u
#define D3D12_SHARED_FORMAT_R11G11B10_FLOAT 26u
#define D3D12_SHARED_FORMAT_R8G8B8A8_TYPELESS 27u
#define D3D12_SHARED_FORMAT_R8G8B8A8_UNORM 28u
#define D3D12_SHARED_FORMAT_R8G8B8A8_UNORM_SRGB 29u
#define D3D12_SHARED_FORMAT_R16G16_TYPELESS 33u
#define D3D12_SHARED_FORMAT_R32_TYPELESS 39u
#define D3D12_SHARED_FORMAT_R8G8_TYPELESS 48u
#define D3D12_SHARED_FORMAT_R16_TYPELESS 53u
#define D3D12_SHARED_FORMAT_R8_TYPELESS 60u
#define D3D12_SHARED_FORMAT_B8G8R8A8_UNORM 87u
#define D3D12_SHARED_FORMAT_B8G8R8X8_UNORM 88u
#define D3D12_SHARED_FORMAT_B8G8R8A8_TYPELESS 90u
#define D3D12_SHARED_FORMAT_B8G8R8A8_UNORM_SRGB 91u
#define D3D12_SHARED_FORMAT_B8G8R8X8_TYPELESS 92u
#define D3D12_SHARED_FORMAT_B8G8R8X8_UNORM_SRGB 93u
#define D3D12_SHARED_FORMAT_NV12 103u
#define D3D12_SHARED_FORMAT_P010 104u

/* 格式属于哪一档（0～3），不在四档里返回 -1。第 0 档八种、第 1 档八种无类型格式、
 * 第 2 档加 NV12、第 3 档加 R11G11B10_FLOAT；每一档包含前面各档。 */
static inline int
d3d12_shared_tier_of_format(unsigned format)
{
   switch (format) {
   case D3D12_SHARED_FORMAT_R8G8B8A8_UNORM:
   case D3D12_SHARED_FORMAT_R8G8B8A8_UNORM_SRGB:
   case D3D12_SHARED_FORMAT_B8G8R8A8_UNORM:
   case D3D12_SHARED_FORMAT_B8G8R8A8_UNORM_SRGB:
   case D3D12_SHARED_FORMAT_B8G8R8X8_UNORM:
   case D3D12_SHARED_FORMAT_B8G8R8X8_UNORM_SRGB:
   case D3D12_SHARED_FORMAT_R10G10B10A2_UNORM:
   case D3D12_SHARED_FORMAT_R16G16B16A16_FLOAT:
      return 0;
   case D3D12_SHARED_FORMAT_R16G16B16A16_TYPELESS:
   case D3D12_SHARED_FORMAT_R10G10B10A2_TYPELESS:
   case D3D12_SHARED_FORMAT_R8G8B8A8_TYPELESS:
   case D3D12_SHARED_FORMAT_R16G16_TYPELESS:
   case D3D12_SHARED_FORMAT_R8G8_TYPELESS:
   case D3D12_SHARED_FORMAT_R32_TYPELESS:
   case D3D12_SHARED_FORMAT_R16_TYPELESS:
   case D3D12_SHARED_FORMAT_R8_TYPELESS:
      return 1;
   case D3D12_SHARED_FORMAT_NV12:
      return 2;
   case D3D12_SHARED_FORMAT_R11G11B10_FLOAT:
      return 3;
   default:
      return -1;
   }
}

/* 格式能不能交给 D3D 用户态驱动打开：四档里的格式，加上 D3D 用户态驱动的
 * FormatTranslate（src/gallium/frontends/d3d10umd/Format.cpp）翻得出的 8 位
 * B8G8R8A8X8 两个无类型格式（90、92）。NV12 与 P010 由 D3D 用户态驱动的视频路线
 * 打开（VideoResource.cpp），也收。其余格式两边的格式表都没有，建出来也开不了。 */
static inline bool
d3d12_shared_format_d3d11_openable(unsigned format)
{
   return d3d12_shared_tier_of_format(format) >= 0 ||
          format == D3D12_SHARED_FORMAT_B8G8R8A8_TYPELESS ||
          format == D3D12_SHARED_FORMAT_B8G8R8X8_TYPELESS ||
          format == D3D12_SHARED_FORMAT_NV12 ||
          format == D3D12_SHARED_FORMAT_P010;
}

/* ---- 三、D3D11 可共享形状 ------------------------------------------------ */

/* 判定次序与原因串照 D3D 用户态驱动的 SharedRejectFor 与 SharedAllocShapeOk
 * （src/gallium/frontends/d3d10umd/common/UmdPolicy.h），把 D3D12 描述上没有
 * 对应项的两条（MISC_RESOURCE_CLAMP、TEXTURECUBE 维度）略去，另加 CROSS_ADAPTER
 * 一条（单适配器上不支持跨适配器纹理）。返回 1 表示可共享，*reason 不写；返回 0
 * 时 *reason 是第一处不合格的英文原因短语（reason 可以为空）。
 *
 * 判定次序：带资源描述 → 二维纹理 → 不带深度模板 → 单采样 → 堆可映射（D3D11 的
 * 可映射用法）→ 不带受保护内容 → mip 1～15 → 层数 1～2048 → 不带 CROSS_ADAPTER →
 * 格式在可打开的集合里。前四条与后面两条的形状来自上面两个函数的次序；堆可映射一
 * 条来自 SharedRejectFor 的 USAGE_MAPPABLE，受保护内容来自它的 PROTECTED_CONTENT。 */
static inline int
d3d12_shared_d3d11_shape(const struct pan_wddm_shared_desc *desc,
                         const char **reason)
{
   if (reason != NULL)
      *reason = NULL;
#define D3D12_SHARED_SHAPE_REJECT(r)                                           \
   do {                                                                        \
      if (reason != NULL)                                                      \
         *reason = (r);                                                        \
      return 0;                                                                \
   } while (0)

   if (desc == NULL)
      D3D12_SHARED_SHAPE_REJECT("the description block is NULL");
   if ((desc->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) == 0)
      D3D12_SHARED_SHAPE_REJECT("the description block carries no resource");
   if (desc->resource_type != PAN_WDDM_SHARED_RT_TEXTURE2D)
      D3D12_SHARED_SHAPE_REJECT("is not a 2D texture");
   if ((desc->resource_flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0)
      D3D12_SHARED_SHAPE_REJECT("has DEPTH_STENCIL (not shareable even with "
                                "ExtendedResourceSharing=1)");
   if (desc->sample_count > 1)
      D3D12_SHARED_SHAPE_REJECT("SampleDesc.Count > 1 (multisample not "
                                "shareable even with ExtendedResourceSharing=1)");
   if (desc->heap_cpu_page_property != PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE)
      D3D12_SHARED_SHAPE_REJECT("Usage is mappable (IMMUTABLE/DYNAMIC/STAGING) "
                                "(not shareable even with "
                                "ExtendedResourceSharing=1)");
   if ((desc->resource_flags &
        (unsigned)D3D12DDI_RESOURCE_FLAG_0020_CONTENT_PROTECTION) != 0)
      D3D12_SHARED_SHAPE_REJECT("protected-content flags (not shareable)");
   if (desc->mip_levels == 0 || desc->mip_levels > PAN_WDDM_SHARED_MAX_MIP_LEVELS)
      D3D12_SHARED_SHAPE_REJECT("MipLevels is 0 or above 15 "
                                "(D3D11_REQ_MIP_LEVELS)");
   if (desc->depth_or_array_size == 0 ||
       desc->depth_or_array_size > PAN_WDDM_SHARED_MAX_ARRAY_SIZE)
      D3D12_SHARED_SHAPE_REJECT("array size is 0 or above 2048 "
                                "(D3D11_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION)");
   if ((desc->resource_flags & (unsigned)D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER) != 0)
      D3D12_SHARED_SHAPE_REJECT("has CROSS_ADAPTER (a cross-adapter texture is "
                                "not supported on this single adapter)");
   if (!d3d12_shared_format_d3d11_openable(desc->format))
      D3D12_SHARED_SHAPE_REJECT("the format is not in the cross-API set");
   return 1;

#undef D3D12_SHARED_SHAPE_REJECT
}

/* AFBC 0x51 的二维纹理能不能走"可显示 AFBC"路线。建的一侧（d3d12_shared.c 选
 * 0x51 的一步）与开的一侧（d3d12_shared_open_plan 选打开路线）都调本函数，两侧的
 * 条件因此是同一份。desc 是已填好堆与资源两段的描述块。
 *
 * 可显示 AFBC 路线只建内核表面描述能描述的形状：单 mip、单层、单采样（driver/
 * rk3588gpu_wddm.h 的 RKG_SURF_PRIV 只有一组宽高与行距），格式在内核能按 AFBC
 * 建的七种里（driver/surfdesc.h 的 RkgSurfAfbcFormatOk），且是 D3D11 可共享形状
 * （d3d12_shared_d3d11_shape）。修饰符 0x51 本身不限 mip 级数与层数：不满足这些
 * 条件的 AFBC 描述块按显式修饰符路线打开，由描述块记下的修饰符与资源描述的级数、
 * 层数重建同一份布局。
 *
 * 判定次序：mip 级数 → 层数 → 采样数 → 格式 → D3D11 可共享形状。返回 1 表示走可
 * 显示 AFBC 路线；返回 0 时 *reason 是第一处不满足的英文原因短语（reason 可以为空）。 */
static inline int
d3d12_shared_afbc_displayable(const struct pan_wddm_shared_desc *desc,
                              const char **reason)
{
   if (reason != NULL)
      *reason = NULL;
   if (desc == NULL) {
      if (reason != NULL)
         *reason = "the description block is NULL";
      return 0;
   }
   if (desc->mip_levels != 1) {
      if (reason != NULL)
         *reason = "a displayable AFBC surface has 1 mip level";
      return 0;
   }
   if (desc->depth_or_array_size != 1) {
      if (reason != NULL)
         *reason = "a displayable AFBC surface has 1 array layer";
      return 0;
   }
   if (desc->sample_count != 1) {
      if (reason != NULL)
         *reason = "a displayable AFBC surface is single-sampled";
      return 0;
   }
   if (!RkgSurfAfbcFormatOk(desc->format)) {
      if (reason != NULL)
         *reason = "the kernel builds AFBC surfaces only for the 8-bit and "
                   "10-bit RGB formats";
      return 0;
   }
   return d3d12_shared_d3d11_shape(desc, reason);
}

/* ---- 四、建的一侧：头部计划 --------------------------------------------- */

/* 创建方算出的布局事实，由 PanVK 一侧交回（修饰符、总长、mip 0 平面 0 的行距与
 * 层距、平面数与色度起点、布局类别）。D3D12 前端不自己算布局。 */
struct d3d12_shared_layout_facts {
   uint64_t modifier;
   uint64_t image_size;
   uint64_t row_pitch;
   uint64_t slice_pitch;
   uint64_t plane1_offset;
   unsigned plane_count;
   unsigned layout_class;
};

/* 写的一侧算出的绑定位：D3D11 一侧可能的十一位里属于这个形状的那些（参考实现的
 * ConvertPossibleBindFlags 同一条口径），头部计划与描述块的绑定位字段都调它，
 * 两处写出去的是同一组位。
 *   - 二维纹理：资源标志换出的 SHADER_RESOURCE、RENDER_TARGET、
 *     UNORDERED_ACCESS、DEPTH_STENCIL，堆带 PRIMARY（DDI 上的 ALLOW_DISPLAY）
 *     时另加 PRESENT 与 DECODER、VIDEO_ENCODER；
 *   - 两平面视频格式（NV12、P010）的色度起点随 DECODER 变（对齐高度 64，P010
 *     另加紧凑区）：只有创建方的布局正是那一份时（色度起点相等、总长放得进分配）
 *     才写 DECODER、VIDEO_ENCODER，否则打开方按 DECODER 算出的色度起点会与分配
 *     对不上；
 *   - 缓冲：CONSTANT_BUFFER、INDEX_BUFFER、VERTEX_BUFFER、STREAM_OUTPUT 四位都
 *     写（缓冲的绑定位由形状定，DDI 上不可见）；缓冲没有头部，这四位只进描述块。
 * 一维与三维纹理只写资源标志换出的那几位。 */
static inline unsigned
d3d12_shared_bind_flags_possible(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                                 const D3D12DDIARG_CREATERESOURCE_0109 *res_desc,
                                 const struct d3d12_shared_layout_facts *facts)
{
   unsigned bind;
   int displayable;
   RKG_SURF_YUV_LAYOUT yuv;

   if (res_desc == NULL)
      return 0;
   displayable =
      heap_desc != NULL &&
      ((unsigned)heap_desc->Flags & (unsigned)D3D12DDI_HEAP_FLAG_PRIMARY) != 0;
   bind = d3d12_shared_bind_flags((unsigned)res_desc->Flags, displayable);

   if (res_desc->ResourceType == D3D12DDI_RT_BUFFER) {
      return bind | PAN_WDDM_SHARED_BIND_VERTEX_BUFFER |
             PAN_WDDM_SHARED_BIND_INDEX_BUFFER |
             PAN_WDDM_SHARED_BIND_CONSTANT_BUFFER |
             PAN_WDDM_SHARED_BIND_STREAM_OUTPUT;
   }
   if (res_desc->ResourceType != D3D12DDI_RT_TEXTURE2D || !displayable)
      return bind;

   /* 可显示的二维纹理另加解码、编码两位。两平面视频格式先核布局：按 DECODER 算
    * 出的色度起点与总长要与创建方交回的那一份逐值相同。 */
   if ((unsigned)res_desc->Format == D3D12_SHARED_FORMAT_NV12 ||
       (unsigned)res_desc->Format == D3D12_SHARED_FORMAT_P010) {
      if (facts == NULL || facts->row_pitch == 0 ||
          facts->row_pitch > 0xFFFFFFFFull ||
          res_desc->Width > 0xFFFFFFFFull)
         return bind;
      RkgSurfYuvLayout((unsigned)res_desc->Format, (uint32_t)res_desc->Width,
                       res_desc->Height, (uint32_t)facts->row_pitch,
                       bind | PAN_WDDM_SHARED_BIND_DECODER, &yuv);
      if (yuv.ChromaOffset != facts->plane1_offset ||
          yuv.Total > facts->image_size)
         return bind;
   }
   return bind | PAN_WDDM_SHARED_BIND_DECODER |
          PAN_WDDM_SHARED_BIND_VIDEO_ENCODER;
}

/* 头部能不能写、写成什么。返回 1 表示头部有效（head 填好），0 表示为假（head
 * 全 0，内核按"没有描述"记一行限频日志）。
 *
 * 只给二维纹理写头部：内核的表面描述只认二维纹理（driver/surfdesc.h 的
 * RkgSurfValidate），一维与三维纹理、缓冲都只靠描述块。判定次序：
 *   1. 输入为空、堆可被 CPU 访问（共享堆不能是 CPU 可访问堆）、资源不是二维纹理、
 *      多重采样 → 假；
 *   2. 修饰符不是线性也不是 AFBC 0x51（u-interleaved、AFBC 的其它变体）→ 假；
 *   3. AFBC 要求单 mip、单层，且格式在内核能按 AFBC 建的七种里 → 否则假；
 *   4. 总长为 0 或 mip 0 行距为 0 → 假；
 *   5. 按实际布局填头部：宽高、mip 与层数取资源描述（MipLevels 0 解析成完整链），
 *      行距取布局交回的 mip 0 行距，绑定与杂项位按
 *      d3d12_shared_bind_flags_possible 与"交换链缓冲写 0x20002"换算；
 *   6. 单 mip 单层时按内核的核对过一次 RkgSurfValidate（线性按行距 × 高、AFBC 按
 *      Wb × 64 与总长），不过时头部写 0。多 mip 或多层不核：内核只描述单 mip 单层，
 *      头部按 D3D 用户态驱动打开方"多 mip、多层取隐式布局"的口径写实际级数。 */
static inline int
d3d12_shared_head_plan(const D3D12DDIARG_CREATEHEAP_0001 *heap_desc,
                       const D3D12DDIARG_CREATERESOURCE_0109 *res_desc,
                       const struct d3d12_shared_layout_facts *facts,
                       struct pan_wddm_shared_head *head)
{
   RKG_SURF_DESC surface;
   const char *why = NULL;
   unsigned mips;
   unsigned layers;
   int displayable;
   int afbc;

   memset(head, 0, sizeof(*head));
   if (heap_desc == NULL || res_desc == NULL || facts == NULL)
      return 0;
   if (heap_desc->CPUPageProperty != D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE)
      return 0;
   if (res_desc->ResourceType != D3D12DDI_RT_TEXTURE2D)
      return 0;
   if (res_desc->SampleDesc.Count != 1)
      return 0;
   if (res_desc->Width > 0xFFFFFFFFull)
      return 0;

   afbc = facts->modifier == PAN_WDDM_SHARED_MOD_AFBC_0X51;
   if (!afbc && facts->modifier != PAN_WDDM_SHARED_MOD_LINEAR)
      return 0;
   mips = d3d12_texture_rules_mip_levels(res_desc);
   layers = d3d12_texture_rules_layer_count(res_desc);
   if (afbc) {
      if (mips != 1 || layers != 1)
         return 0;
      if (!RkgSurfAfbcFormatOk((unsigned)res_desc->Format))
         return 0;
   }
   if (facts->image_size == 0 || facts->row_pitch == 0 ||
       facts->row_pitch > 0xFFFFFFFFull)
      return 0;

   /* 交换链缓冲的堆带 PRIMARY 位：绑定里加 PRESENT，杂项位按可显示计划写
    * MISC_SHARED | MISC_DISPLAYABLE_SURFACE（开发板实测 0x20002）。 */
   displayable =
      ((unsigned)heap_desc->Flags & (unsigned)D3D12DDI_HEAP_FLAG_PRIMARY) != 0;

   head->magic = PAN_WDDM_SHARED_HEAD_MAGIC;
   head->version = PAN_WDDM_SHARED_HEAD_VERSION;
   head->flags = 0;
   head->width = (uint32_t)res_desc->Width;
   head->height = res_desc->Height;
   head->pitch = (uint32_t)facts->row_pitch;
   head->format = (unsigned)res_desc->Format;
   head->bind_flags = d3d12_shared_bind_flags_possible(heap_desc, res_desc, facts);
   head->misc_flags = PAN_WDDM_SHARED_MISC_SHARED;
   if (displayable)
      head->misc_flags |= PAN_WDDM_SHARED_MISC_DISPLAYABLE_SURFACE;
   head->mip_levels = mips;
   head->array_size = layers;
   head->sample_count = 1;
   head->reserved = 0;
   head->modifier = facts->modifier;

   if (mips == 1 && layers == 1) {
      if (!RkgSurfValidate((const RKG_SURF_PRIV *)head, facts->image_size,
                           &surface, &why)) {
         memset(head, 0, sizeof(*head));
         return 0;
      }
   }
   return 1;
}

/* ---- 五、跨适配器的拒绝原因 --------------------------------------------- */

/* 带 CROSS_ADAPTER 的纹理的拒绝原因。单适配器上是 0 个跨节点，
 * 驱动也没有报 SupportsRowMajorTexture（内核驱动不报 CrossAdapterResourceTexture），
 * 运行时只把跨适配器纹理交给报了这一位的驱动，本驱动收下也无法创建。 */
static inline const char *
d3d12_shared_cross_adapter_texture_reason(void)
{
   return "has CROSS_ADAPTER: a cross-adapter texture is not supported (the "
          "driver does not report SupportsRowMajorTexture, and the runtime only "
          "offers cross-adapter textures to drivers that report it)";
}

/* ---- 六、开的一侧：还原计划 --------------------------------------------- */

/* 打开方的入参，由打开入口（d3d12_shared.c 的 d3d12_shared_open）从
 * D3D12DDIARG_OPENHEAP_0003 与本进程的第一项 D3DDDI_OPENALLOCATIONINFO 填。
 * 五个入参分开给，判定次序（第 5 条设计）里前四条在同一个函数里按 DDI 的
 * 字段名写原因。 */
struct d3d12_shared_open_input {
   /* pfnOpenHeapAndResource 的 NumAllocations。 */
   unsigned num_allocations;
   /* pOpenAllocationInfo 非空。 */
   bool allocation_info_present;
   /* pOpenAllocationInfo[0].hAllocation（本进程的分配句柄）。 */
   unsigned long long first_allocation;
   /* 资源级私有数据与长度。 */
   const void *priv;
   size_t priv_size;
   /* 第一项分配的分级私有数据与长度（RKG_ALLOC_PRIV2）。 */
   const void *alloc_priv;
   size_t alloc_priv_size;
};

/* 打开的布局路线：建图像与导入时按它选函数。 */
enum d3d12_shared_layout_route {
   /* 单 mip、单层线性：显式行距（头部或描述块的行距），与 D3D 用户态驱动打开单
    * mip 共享表面的路线相同。 */
   D3D12_SHARED_ROUTE_EXPLICIT_LINEAR = 0,
   /* 多 mip或多层线性：隐式布局（行距与各级偏移由布局函数算）。 */
   D3D12_SHARED_ROUTE_IMPLICIT_LINEAR,
   /* AFBC 16×16 | YTR | SPARSE（0x51）的单 mip、单层表面：可显示 AFBC 掩码，
    * 条件见 d3d12_shared_afbc_displayable。头部来源的 AFBC 只有这一条。 */
   D3D12_SHARED_ROUTE_AFBC_0X51,
   /* NV12 或 P010 的线性两平面：色度起点随行距与对齐高度。 */
   D3D12_SHARED_ROUTE_VIDEO_LINEAR,
   /* u-interleaved：显式修饰符路线，只有描述块来源会有。 */
   D3D12_SHARED_ROUTE_U_INTERLEAVED,
   /* 不满足可显示条件的 AFBC 描述块（多 mip、多层等）：显式修饰符路线，修饰符取
    * 描述块记下的值，级数与层数取资源描述。只有描述块来源会有。 */
   D3D12_SHARED_ROUTE_AFBC_EXPLICIT,
   /* 布局类别 4（D3D12 之间按同一组建图参数重建的布局，收深度模板、一维、
    * 三维与多采样四类形状）：按还原的资源描述与堆的 CPU 可见性算普通掩码建图像，
    * 不交修饰符与行距；建成后查询交回的修饰符、平面数与整幅大小必须与描述块逐值
    * 相等。 */
   D3D12_SHARED_ROUTE_SAME_PARAMS,
};

/* 还原出来的堆、资源与布局。打开路径按它建堆与建图像：堆由
 * d3d12_shared_open 建，图像由纹理与缓冲两个分支按计划里的布局路线建。 */
struct d3d12_shared_open_plan {
   /* 1：来源是描述块（D3D12 建的资源）；0：来源只有头部（D3D 用户态驱动建的），
    * 或是跨适配器堆（见 xa_heap）。 */
   bool from_desc;
   /* 1：来源是标准分配建的跨适配器堆（OpenExistingHeapFromAddress 与运行时的
    * 自动面包屑缓冲）：资源级私有数据 0 字节，第一项分配的私有数据是内核驱动写的
    * RKG_STD_ALLOC_PRIV。堆按线性缓冲堆还原，资源是覆盖整个堆的缓冲。 */
   bool xa_heap;
   /* 描述块带资源描述（打开缓冲或纹理）；为假时只建堆。 */
   bool has_resource;

   struct {
      uint64_t byte_size;
      uint64_t alignment;
      unsigned memory_pool;
      unsigned cpu_page_property;
      unsigned flags;
   } heap;

   struct {
      unsigned type;
      unsigned format;
      uint64_t width;
      unsigned height;
      unsigned depth_or_array_size;
      unsigned mip_levels;
      unsigned sample_count;
      unsigned sample_quality;
      unsigned layout;
      unsigned flags;
   } resource;

   enum d3d12_shared_layout_route route;
   struct d3d12_shared_layout_facts layout;

   /* 来源只有头部时的头部原样（已核过），与内核口径的表面描述。描述块来源时
    * 头部无效（全 0），surface 也为 0。 */
   struct pan_wddm_shared_head head;
   RKG_SURF_DESC surface;

   /* 描述块来源时描述块原样（已过 pan_wddm_shared_desc_check）：打开纹理时交给
    * 三个打开方共用的 pan_wddm_shared_layout_check。头部来源时全 0。 */
   struct pan_wddm_shared_desc desc;

   /* 分配的实际字节数（RKG_ALLOC_PRIV2.Size）。 */
   uint64_t alloc_size;
};

/* 计划的来源，写进打开成功与拒绝的日志行（英文）。 */
static inline const char *
d3d12_shared_open_source_name(const struct d3d12_shared_open_plan *plan)
{
   if (plan->xa_heap)
      return "cross-adapter heap";
   return plan->from_desc ? "description block" : "head";
}

/* 拒绝的对象：字段名、原值、英文原因与返回码。原因串是英文，入口直接写进日志
 * 行；同一原因只写第一次（入口按字段串比较）。 */
struct d3d12_shared_error {
   const char *field;
   unsigned long long value;
   const char *reason;
   HRESULT hr;
};

/* 记一次拒绝。err 可以为空。打开的拒绝一律返回 E_OUTOFMEMORY：运行时打开共享资源
 * 时（D3D12Core.dll 的 CResource::FinalConstruct）把 pfnOpenHeapAndResource 的返回
 * 值交给 CDevice::ProcessDriverErrors 的第 1 类处理，这一类只放过 S_OK 与
 * E_OUTOFMEMORY（D3DERR_OUTOFVIDEOMEMORY 先换成 E_OUTOFMEMORY），原样交回应用、
 * 设备不移除；E_INVALIDARG 在内的其余返回值都调 NDXGI::CDevice::RemoveDevice
 * （原因 DXGI_ERROR_DRIVER_INTERNAL_ERROR），应用拿到 DXGI_ERROR_DEVICE_REMOVED
 * 开发板 ARM64X D3D12Core.dll 10.0.26100.9457 的
 * CDevice::ProcessDriverErrors 与 CResource::FinalConstruct。开发板实测：
 * 打开入口返回 E_OUTOFMEMORY 时应用拿到 0x8007000e，打开方与创建方的设备都不移除。
 * 所以"不能按这份私有数据打开"与真正的分配失败都只能返回 E_OUTOFMEMORY，表示这份
 * 分配不能在本设备上共享打开；D3D 用户态驱动的 OpenResource 同样一律回
 * E_OUTOFMEMORY（rk3588gpu-win/docs/d3d-umd/resources/shared-resources/design.md 的"打开共享
 * 资源与校验"）。 */
static inline void
d3d12_shared_reject(struct d3d12_shared_error *err, const char *field,
                    unsigned long long value, const char *reason)
{
   if (err == NULL)
      return;
   err->field = field;
   err->value = value;
   err->reason = reason;
   err->hr = E_OUTOFMEMORY;
}

/* 分配级私有数据是不是一份合格的 RKG_ALLOC_PRIV2（48 字节）。判定的字段与
 * d3d12_heap_rules.h 建分配时写出的取值相同：魔数 'AKGR'、版本 2、Size 非 0、
 * Alignment 为 0 或 2 的幂且不小于 4 KiB。不合格时*reason 写第一处。 */
static inline int
d3d12_shared_alloc_priv_ok(const void *data, size_t size, const char **reason)
{
   const RKG_ALLOC_PRIV2 *priv;

   if (reason != NULL)
      *reason = NULL;
   if (data == NULL || size < sizeof(RKG_ALLOC_PRIV2)) {
      if (reason != NULL)
         *reason = "the allocation private data is shorter than 48 bytes";
      return 0;
   }
   priv = (const RKG_ALLOC_PRIV2 *)data;
   if (priv->Base.Magic != RKG_ALLOC_PRIV_MAGIC ||
       priv->Base.Version != RKG_ALLOC_PRIV_VERSION_2) {
      if (reason != NULL)
         *reason = "the allocation private data is not an RKG_ALLOC_PRIV2";
      return 0;
   }
   if (priv->Size == 0) {
      if (reason != NULL)
         *reason = "RKG_ALLOC_PRIV2.Size is zero";
      return 0;
   }
   if (priv->Alignment != 0 &&
       (priv->Alignment < D3D12_HEAP_ALLOC_PAGE ||
        (priv->Alignment & (priv->Alignment - 1)) != 0)) {
      if (reason != NULL)
         *reason = "RKG_ALLOC_PRIV2.Alignment is not 0 or a power of two above "
                   "4 KiB";
      return 0;
   }
   return 1;
}

/* 头部（D3D 用户态驱动建的共享表面）的核对与还原。只收单采样、二维、线性或
 * AFBC 0x51 的表面；单 mip 单层时交给内核口径的 RkgSurfValidate 再核一遍（行距
 * 对齐、AFBC 的总长）。多 mip、多层按 D3D 用户态驱动的扩展资源共享放行。检查次序
 * 与原因串都在这里定下，调用方只写日志。 */
static inline int
d3d12_shared_head_open(const struct pan_wddm_shared_head *head,
                       uint64_t alloc_size, struct d3d12_shared_open_plan *plan,
                       struct d3d12_shared_error *err)
{
   const char *why = NULL;
   RKG_SURF_YUV_LAYOUT yuv;

   if (head->magic != PAN_WDDM_SHARED_HEAD_MAGIC ||
       head->version != PAN_WDDM_SHARED_HEAD_VERSION) {
      d3d12_shared_reject(err, "magic", head->magic,
                          "the head is neither a description block nor an "
                          "RKG_SURF_PRIV");
      return 0;
   }
   if (head->flags != 0 || head->reserved != 0) {
      d3d12_shared_reject(err, "flags", head->flags,
                          "the head has a non-zero flags or reserved field");
      return 0;
   }
   if (head->width == 0 || head->width > PAN_WDDM_SHARED_MAX_TEXTURE_DIMENSION ||
       head->height == 0 ||
       head->height > PAN_WDDM_SHARED_MAX_TEXTURE_DIMENSION) {
      d3d12_shared_reject(err, "width", head->width,
                          "the head width or height is 0 or above 16384");
      return 0;
   }
   if (head->mip_levels == 0 || head->mip_levels > PAN_WDDM_SHARED_MAX_MIP_LEVELS ||
       head->array_size == 0 ||
       head->array_size > PAN_WDDM_SHARED_MAX_ARRAY_SIZE) {
      d3d12_shared_reject(err, "mip_levels", head->mip_levels,
                          "the head mip levels or array size is out of range");
      return 0;
   }
   if (head->sample_count != 1) {
      d3d12_shared_reject(err, "sample_count", head->sample_count,
                          "the head is not a single-sample surface");
      return 0;
   }
   if (head->pitch == 0 || head->pitch > PAN_WDDM_SHARED_MAX_PITCH ||
       (head->pitch % PAN_WDDM_SHARED_PITCH_ALIGN) != 0) {
      d3d12_shared_reject(err, "pitch", head->pitch,
                          "the head pitch is 0, above 262144 or not a multiple "
                          "of 64");
      return 0;
   }
   if ((head->bind_flags & ~(unsigned)D3D12_SHARED_BIND_POSSIBLE) != 0) {
      d3d12_shared_reject(err, "bind_flags", head->bind_flags,
                          "the head has an unknown BindFlags bit");
      return 0;
   }
   if ((head->bind_flags & PAN_WDDM_SHARED_BIND_DEPTH_STENCIL) != 0) {
      d3d12_shared_reject(err, "bind_flags", head->bind_flags,
                          "a depth-stencil surface is not shareable with D3D11");
      return 0;
   }
   if (head->modifier != PAN_WDDM_SHARED_MOD_LINEAR &&
       head->modifier != PAN_WDDM_SHARED_MOD_AFBC_0X51) {
      d3d12_shared_reject(err, "modifier", head->modifier,
                          "the head is neither linear nor AFBC 0x51");
      return 0;
   }
   if (d3d12_format_resource_pipe((DXGI_FORMAT)head->format, false) ==
          PIPE_FORMAT_NONE &&
       head->format != D3D12_SHARED_FORMAT_NV12 &&
       head->format != D3D12_SHARED_FORMAT_P010) {
      d3d12_shared_reject(err, "format", head->format,
                          "the head format has no pipe format");
      return 0;
   }

   memset(&plan->surface, 0, sizeof(plan->surface));
   if (head->mip_levels == 1 && head->array_size == 1) {
      if (!RkgSurfValidate((const RKG_SURF_PRIV *)head, alloc_size,
                           &plan->surface, &why)) {
         d3d12_shared_reject(err, "surface", head->height,
                             why != NULL ? why : "the head does not pass "
                                                 "RkgSurfValidate");
         return 0;
      }
   } else if (head->modifier == PAN_WDDM_SHARED_MOD_AFBC_0X51) {
      /* AFBC 只能是单 mip、单层：RkgSurfValidate 也拒，这里写更具体的原因。 */
      d3d12_shared_reject(err, "mip_levels", head->mip_levels,
                          "an AFBC surface is single mip and single layer");
      return 0;
   }

   plan->from_desc = false;
   plan->has_resource = true;
   plan->alloc_size = alloc_size;
   plan->heap.byte_size = alloc_size;
   plan->heap.alignment = 0;
   plan->heap.memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   plan->heap.cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_NOT_AVAILABLE;
   /* 头部只描述一张提交纹理，它可以带渲染目标（BindFlags 的 RENDER_TARGET 换成
    * 资源标志的 RENDER_TARGET），堆按运行时给提交资源的隐含堆取值：三类资源都
    * 允许（0x26）再带 0115_IMPLICIT（0x80），即 0xa6（开发板实测 D3D12 提交纹理的
    * 隐含堆 Flags=0xa6；位值与 DDI 枚举的对应见本文件开头的编译期断言）。只带
    * NON_RT_DS_TEXTURES（0x2）的堆不允许渲染目标纹理，与资源标志矛盾。 */
   plan->heap.flags = PAN_WDDM_SHARED_HEAP_FLAGS_ALLOW_ALL |
                      PAN_WDDM_SHARED_HEAP_FLAG_IMPLICIT;
   plan->resource.type = PAN_WDDM_SHARED_RT_TEXTURE2D;
   plan->resource.format = head->format;
   plan->resource.width = head->width;
   plan->resource.height = head->height;
   plan->resource.depth_or_array_size = head->array_size;
   plan->resource.mip_levels = head->mip_levels;
   plan->resource.sample_count = 1;
   plan->resource.sample_quality = 0;
   /* 打开的纹理按 panfrost 的布局导入，路由由 route 给；D3D12 的 Layout 字段写
    * UNDEFINED（本驱动的缺省，PanVK 自选布局）。 */
   plan->resource.layout = PAN_WDDM_SHARED_TEXTURE_LAYOUT_UNDEFINED;
   plan->resource.flags = d3d12_shared_resource_flags(head->bind_flags);

   memset(&plan->layout, 0, sizeof(plan->layout));
   plan->layout.modifier = head->modifier;
   plan->layout.image_size = alloc_size;
   plan->layout.row_pitch = head->pitch;
   plan->layout.plane_count = 1;
   if (head->format == D3D12_SHARED_FORMAT_NV12 ||
       head->format == D3D12_SHARED_FORMAT_P010) {
      /* 两平面视频格式的色度起点按 D3D 用户态驱动打开方的同一公式
       * （rockchip/vcore/VideoFormatLayout.h 的 vfmtLayoutWithPitch，对齐高度与 P010 的
       * 紧凑区随 BIND_DECODER；driver/surfdesc.h 的 RkgSurfYuvLayout 是同一份公式
       * 的内核一侧）。 */
      RkgSurfYuvLayout(head->format, head->width, head->height, head->pitch,
                       head->bind_flags, &yuv);
      plan->layout.plane_count = 2;
      plan->layout.plane1_offset = yuv.ChromaOffset;
      plan->layout.layout_class = PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR;
      plan->route = D3D12_SHARED_ROUTE_VIDEO_LINEAR;
   } else if (head->modifier == PAN_WDDM_SHARED_MOD_AFBC_0X51) {
      plan->layout.layout_class = PAN_WDDM_SHARED_LAYOUT_AFBC;
      plan->route = D3D12_SHARED_ROUTE_AFBC_0X51;
   } else if (head->mip_levels == 1 && head->array_size == 1) {
      plan->layout.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
      plan->route = D3D12_SHARED_ROUTE_EXPLICIT_LINEAR;
   } else {
      plan->layout.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
      plan->route = D3D12_SHARED_ROUTE_IMPLICIT_LINEAR;
   }
   plan->head = *head;
   return 1;
}

/* 跨适配器堆：ID3D12Device3::OpenExistingHeapFromAddress 与运行时的自动面包屑缓冲
 * 经 KMT 建一个 EXISTINGHEAP 标准分配，dxgkrnl 以 GDI 子类型 7（或系统保留的 8）、
 * 格式 UNKNOWN、宽 = 字节数、高 1 向内核驱动查私有数据，内核驱动写一份
 * RKG_STD_ALLOC_PRIV（88 字节）、资源级私有数据 0 字节（stdalloc.h 的 RkgStdPlan）。
 * 运行时随后以 pfnOpenHeapAndResource 打开这块分配。打开时第一项分配的私有数据
 * 就是这 88 字节、资源级私有数据为 0 字节，是推断 [推断]：依据只有微软样例打开
 * 入口里按 pOpenAllocationInfo->pPrivateDriverData 取内核驱动数据的写法 [参考: ext-src/
 * graphics-driver-samples/compute-only-sample/cosumd12/CosUmd12DeviceDDI.cpp:1030-1037]；
 * 样例的这一段位于 `#if 1 return E_OUTOFMEMORY; #else` 的 #else 分支（同文件
 * 1015-1047 行），并不执行。开发板上以打开被拒时的日志
 * "allocation PrivateDriverDataSize=88 magic=0x414b4752" 核对。
 *
 * 返回 1：认出且合格，plan 填成线性缓冲堆（大小 = RKG_ALLOC_PRIV2.Size，内存池 L0、
 * CPU 页属性 WRITE_BACK、只放缓冲；资源是覆盖整个堆、带 CROSS_ADAPTER 的缓冲，
 * 大小等于堆的大小，不按缓冲的 64 KiB 取整，堆可以只有 4096 字节）。
 * 堆的各项取 vkd3d-proton 对同一 API 的取值 [参考: ext-src/vkd3d-proton/libs/vkd3d/
 * device.c:7568-7577]：系统内存、CPU 可写回、ALLOW_ONLY_BUFFERS。
 * 返回 0：不是这种分配私有数据（长度不是 88、RKG_ALLOC_PRIV2 不合格或标准分配魔数
 * 不对），调用方照原有判定拒绝。
 * 返回 -1：是标准分配的私有数据但不是合格的跨适配器堆，err 写第一处不合格的字段。 */
static inline int
d3d12_shared_xa_heap_open(const void *alloc_priv, size_t alloc_priv_size,
                          struct d3d12_shared_open_plan *plan,
                          struct d3d12_shared_error *err)
{
   const RKG_STD_ALLOC_PRIV *std;

   if (alloc_priv == NULL || alloc_priv_size != sizeof(RKG_STD_ALLOC_PRIV) ||
       !d3d12_shared_alloc_priv_ok(alloc_priv, alloc_priv_size, NULL))
      return 0;
   std = (const RKG_STD_ALLOC_PRIV *)alloc_priv;
   if (std->StdMagic != RKG_STD_PRIV_MAGIC)
      return 0;

   if (!RkgStdIsCrossAdapter(std->StdType, std->GdiType)) {
      d3d12_shared_reject(err, "RKG_STD_ALLOC_PRIV.GdiType", std->GdiType,
                          "the standard allocation is not a cross-adapter GDI "
                          "surface; only cross-adapter heaps are opened without "
                          "resource private data");
      return -1;
   }
   if (!RkgStdIsCrossAdapterHeap(std->StdType, std->GdiType, std->Format)) {
      d3d12_shared_reject(err, "RKG_STD_ALLOC_PRIV.Format", std->Format,
                          "a cross-adapter surface with a format is not a heap; "
                          "cross-adapter textures are not supported");
      return -1;
   }
   if (std->Height != 1u) {
      d3d12_shared_reject(err, "RKG_STD_ALLOC_PRIV.Height", std->Height,
                          "a cross-adapter heap is Width bytes by 1 row");
      return -1;
   }
   if (std->Width == 0u || (std->Width % RKG_STD_XA_HEAP_PAGE) != 0u ||
       std->Pitch != std->Width || std->Priv2.Size != std->Width) {
      d3d12_shared_reject(err, "RKG_STD_ALLOC_PRIV.Width", std->Width,
                          "a cross-adapter heap is a non-zero multiple of 4 KiB "
                          "with Pitch and RKG_ALLOC_PRIV2.Size equal to Width");
      return -1;
   }
   if ((std->Priv2.Base.Flags &
        (RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE | RKG_ALLOC_PRIV_F_SCANOUT)) != 0) {
      d3d12_shared_reject(err, "RKG_ALLOC_PRIV2.Flags", std->Priv2.Base.Flags,
                          "a cross-adapter heap is CPU visible system memory and "
                          "not a scanout surface");
      return -1;
   }

   plan->from_desc = false;
   plan->xa_heap = true;
   plan->has_resource = true;
   plan->alloc_size = std->Priv2.Size;
   plan->heap.byte_size = std->Priv2.Size;
   plan->heap.alignment = D3D12_HEAP_ALIGNMENT_64K;
   plan->heap.memory_pool = PAN_WDDM_SHARED_MEMORY_POOL_L0;
   plan->heap.cpu_page_property = PAN_WDDM_SHARED_CPU_PAGE_WRITE_BACK;
   plan->heap.flags = (unsigned)D3D12DDI_HEAP_FLAG_BUFFERS;
   plan->resource.type = PAN_WDDM_SHARED_RT_BUFFER;
   plan->resource.format = 0;
   plan->resource.width = std->Priv2.Size;
   plan->resource.height = 1;
   plan->resource.depth_or_array_size = 1;
   plan->resource.mip_levels = 1;
   plan->resource.sample_count = 1;
   plan->resource.sample_quality = 0;
   plan->resource.layout = (unsigned)D3D12DDI_TL_ROW_MAJOR;
   plan->resource.flags = (unsigned)D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER;
   plan->layout.layout_class = PAN_WDDM_SHARED_LAYOUT_LINEAR;
   plan->layout.image_size = std->Priv2.Size;
   plan->route = D3D12_SHARED_ROUTE_EXPLICIT_LINEAR;
   return 1;
}

/* 打开方的还原。priv 是资源级私有数据：长度 56 时只按
 * 头部还原（D3D 用户态驱动建的表面），长度不小于 56 + 描述块时按描述块还原
 * （D3D12 建的一切），介于两者之间一律拒绝。alloc_priv 是第一项分配的分级私有
 * 数据。合格返回 1 并填 plan；不合格返回 0 并填 err（字段、原值、原因与
 * E_OUTOFMEMORY）。
 *
 * 判定次序：
 *   1. 入参非空、NumAllocations 为 1、pOpenAllocationInfo 与其第一项非空；
 *   2a. 资源级私有数据 0 字节、第一项分配的私有数据是内核驱动在标准分配查询里
 *      写的 RKG_STD_ALLOC_PRIV 时，按跨适配器堆还原（d3d12_shared_xa_heap_open），
 *      到此为止；
 *   2. 资源级私有数据长度不小于 56；
 *   3. 分配级私有数据是一份合格的 RKG_ALLOC_PRIV2（长度 48、魔数、版本、Size、
 *      Alignment）；
 *   4. 资源级私有数据要么恰好是一段头部（56 字节），要么至少能装下头部与描述块；
 *      描述块按 pan_wddm_shared_desc_check_d3d12 核（布局类别 4 按它自己的规则），
 *      头部按 d3d12_shared_head_open 核；
 *   5. 资源类型上，布局类别 4 的描述块另收一维与三维纹理，其余类别只收缓冲与二维纹
 *      理；带 CROSS_ADAPTER 的资源拒；布局类别 4 的头部必须全 0，其余类别的深度模
 *      板描述块拒；格式要有对应的 pipe 格式（深度模板按资源标志取深度模板一侧的代
 *      表）；堆与图像都要放得进分配（RKG_ALLOC_PRIV2.Size）。 */
static inline int
d3d12_shared_open_plan(const struct d3d12_shared_open_input *in,
                       struct d3d12_shared_open_plan *plan,
                       struct d3d12_shared_error *err)
{
   const struct pan_wddm_shared_desc *desc;
   const RKG_ALLOC_PRIV2 *alloc_priv;
   const char *field = NULL;
   const char *reason = NULL;
   uint64_t value = 0;

   if (err != NULL) {
      err->field = NULL;
      err->value = 0;
      err->reason = NULL;
      err->hr = E_OUTOFMEMORY;
   }
   memset(plan, 0, sizeof(*plan));
   if (in == NULL) {
      d3d12_shared_reject(err, "pOpenHeap", 0, "the open arguments are NULL");
      return 0;
   }
   if (in->num_allocations != 1) {
      d3d12_shared_reject(err, "NumAllocations", in->num_allocations,
                          "an opened heap carries exactly one allocation");
      return 0;
   }
   if (!in->allocation_info_present) {
      d3d12_shared_reject(err, "pOpenAllocationInfo", 0,
                          "the open allocation info array is NULL");
      return 0;
   }
   if (in->first_allocation == 0) {
      d3d12_shared_reject(err, "pOpenAllocationInfo[0].hAllocation", 0,
                          "the first open allocation handle is NULL");
      return 0;
   }
   /* 资源级私有数据 0 字节时，只有标准分配建的跨适配器堆可以打开（第 2a 条）；
    * 第一项分配的私有数据不是标准分配的格式时照第 2 条拒绝。 */
   if (in->priv_size == 0) {
      const int xa = d3d12_shared_xa_heap_open(in->alloc_priv,
                                               in->alloc_priv_size, plan, err);
      if (xa != 0) {
         if (xa < 0)
            memset(plan, 0, sizeof(*plan));
         return xa > 0;
      }
   }
   if (in->priv == NULL || in->priv_size < PAN_WDDM_SHARED_HEAD_BYTES) {
      d3d12_shared_reject(err, "pPrivateDriverData", in->priv_size,
                          "the resource private data is shorter than the "
                          "56-byte head");
      return 0;
   }
   if (!d3d12_shared_alloc_priv_ok(in->alloc_priv, in->alloc_priv_size,
                                   &reason)) {
      d3d12_shared_reject(err, "pPrivateDriverData (allocation)",
                          in->alloc_priv_size, reason);
      return 0;
   }
   alloc_priv = (const RKG_ALLOC_PRIV2 *)in->alloc_priv;

   if (in->priv_size == PAN_WDDM_SHARED_HEAD_BYTES) {
      if (!d3d12_shared_head_open(
             (const struct pan_wddm_shared_head *)in->priv, alloc_priv->Size,
             plan, err))
         return 0;
      return 1;
   }
   if (in->priv_size < PAN_WDDM_SHARED_PRIV_BYTES) {
      d3d12_shared_reject(err, "PrivateDriverDataSize", in->priv_size,
                          "is longer than the head but shorter than a complete "
                          "description block");
      return 0;
   }
   if (!pan_wddm_shared_desc_check_d3d12(
          (const unsigned char *)in->priv + PAN_WDDM_SHARED_HEAD_BYTES,
          in->priv_size - PAN_WDDM_SHARED_HEAD_BYTES, alloc_priv->Size, &field,
          &value, &reason)) {
      d3d12_shared_reject(err, field, value, reason);
      return 0;
   }
   desc = (const struct pan_wddm_shared_desc *)((const unsigned char *)in->priv +
                                                PAN_WDDM_SHARED_HEAD_BYTES);

   /* 描述块带资源描述时收缓冲、二维纹理，以及布局类别 4 的一维与三维纹理：类别 4
    * 由本驱动按同一组建图参数重建，三条坐标都由描述块给出；一维与三维在其余类别上
    * 没有布局协商（D3D11 的打开路线只收二维，可共享布局表也只表达二维）。 */
   if ((desc->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0) {
      if ((desc->resource_type == PAN_WDDM_SHARED_RT_TEXTURE1D ||
           desc->resource_type == PAN_WDDM_SHARED_RT_TEXTURE3D) &&
          desc->layout_class != PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD) {
         d3d12_shared_reject(err, "resource_type", desc->resource_type,
                             "only a D3D12 rebuild description block opens a 1D "
                             "or 3D texture");
         return 0;
      }
      if ((desc->resource_flags &
           (unsigned)D3D12DDI_RESOURCE_FLAG_0003_CROSS_ADAPTER) != 0) {
         d3d12_shared_reject(err, "resource_flags", desc->resource_flags,
                             d3d12_shared_cross_adapter_texture_reason());
         return 0;
      }
      /* 布局类别 4 与其余类别在头部上互为反例。类别 4 是 D3D12 之间按同一组建图
       * 参数重建的布局（深度模板、一维、三维与多采样四类形状），创建方不给它写头
       * 部，头部 56 字节必须全 0，否则写出第一个非 0 字节的偏移。其余类别的深度模
       * 板描述块不是本驱动写的（本驱动的创建方一律写类别 4），按 `a depth-stencil
       * description block is not the D3D12 rebuild layout` 拒绝。 */
      if (desc->layout_class == PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD) {
         unsigned i;

         for (i = 0; i < PAN_WDDM_SHARED_HEAD_BYTES; i++) {
            if (((const unsigned char *)in->priv)[i] != 0) {
               d3d12_shared_reject(err, "pPrivateDriverData", i,
                                   "the head of a D3D12 rebuild description is "
                                   "not all zero");
               return 0;
            }
         }
      } else if ((desc->resource_flags &
                  (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0) {
         d3d12_shared_reject(err, "resource_flags", desc->resource_flags,
                             "a depth-stencil description block is not the "
                             "D3D12 rebuild layout");
         return 0;
      }
      if (desc->resource_type != PAN_WDDM_SHARED_RT_BUFFER &&
          d3d12_format_resource_pipe(
             (DXGI_FORMAT)desc->format,
             (desc->resource_flags &
              (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0) ==
             PIPE_FORMAT_NONE &&
          desc->format != D3D12_SHARED_FORMAT_NV12 &&
          desc->format != D3D12_SHARED_FORMAT_P010) {
         d3d12_shared_reject(err, "format", desc->format,
                             "the format has no pipe format");
         return 0;
      }
   }

   plan->from_desc = true;
   plan->desc = *desc;
   plan->has_resource =
      (desc->flags & PAN_WDDM_SHARED_DESC_F_HAS_RESOURCE) != 0;
   plan->alloc_size = alloc_priv->Size;
   plan->heap.byte_size = desc->heap_byte_size;
   plan->heap.alignment = desc->heap_alignment;
   plan->heap.memory_pool = desc->heap_memory_pool;
   plan->heap.cpu_page_property = desc->heap_cpu_page_property;
   plan->heap.flags = desc->heap_flags;
   if (plan->has_resource) {
      plan->resource.type = desc->resource_type;
      plan->resource.format = desc->format;
      /* 缓冲取 64 位的真实字节数（4 GiB 以上的缓冲 width 只记截断值），纹理取
       * 像素宽。 */
      plan->resource.width = desc->resource_type == PAN_WDDM_SHARED_RT_BUFFER
                                ? desc->buffer_byte_size
                                : desc->width;
      plan->resource.height = desc->height;
      plan->resource.depth_or_array_size = desc->depth_or_array_size;
      plan->resource.mip_levels = desc->mip_levels;
      plan->resource.sample_count = desc->sample_count;
      plan->resource.sample_quality = desc->sample_quality;
      plan->resource.layout = desc->layout;
      plan->resource.flags = desc->resource_flags;
      plan->layout.modifier = desc->modifier;
      plan->layout.image_size = desc->image_size;
      plan->layout.row_pitch = desc->row_pitch;
      plan->layout.slice_pitch = desc->slice_pitch;
      plan->layout.plane1_offset = desc->plane1_offset;
      plan->layout.plane_count = desc->plane_count;
      plan->layout.layout_class = desc->layout_class;
      switch (desc->layout_class) {
      case PAN_WDDM_SHARED_LAYOUT_AFBC:
         /* 与建侧选 0x51 同一份条件；不满足时（例如 Vulkan 导出的 7 级 mip 或
          * 4 层纹理）按描述块的修饰符显式重建。 */
         plan->route = d3d12_shared_afbc_displayable(desc, NULL)
                          ? D3D12_SHARED_ROUTE_AFBC_0X51
                          : D3D12_SHARED_ROUTE_AFBC_EXPLICIT;
         break;
      case PAN_WDDM_SHARED_LAYOUT_U_INTERLEAVED:
         plan->route = D3D12_SHARED_ROUTE_U_INTERLEAVED;
         break;
      case PAN_WDDM_SHARED_LAYOUT_VIDEO_LINEAR:
         plan->route = D3D12_SHARED_ROUTE_VIDEO_LINEAR;
         break;
      case PAN_WDDM_SHARED_LAYOUT_D3D12_REBUILD:
         /* 不按记下的修饰符与行距重建：建图像与创建方是同一组参数，建成后按修饰符、
          * 平面数与整幅大小三项逐值核对（d3d12_texture_open_check_layout）。 */
         plan->route = D3D12_SHARED_ROUTE_SAME_PARAMS;
         break;
      case PAN_WDDM_SHARED_LAYOUT_LINEAR:
      default:
         plan->route = (desc->mip_levels == 1 && desc->depth_or_array_size == 1)
                          ? D3D12_SHARED_ROUTE_EXPLICIT_LINEAR
                          : D3D12_SHARED_ROUTE_IMPLICIT_LINEAR;
         break;
      }
   }
   return 1;
}

#undef D3D12_SHARED_STATIC_ASSERT

#endif /* D3D12_SHARED_RULES_H */
