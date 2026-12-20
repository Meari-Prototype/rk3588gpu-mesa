/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * Resource.cpp --
 *    Functions that manipulate GPU resources.
 */


#include "Resource.h"
#include "Format.h"
#include "State.h"
#include "Query.h"
#include "Rotate.h"
#include "SharedSync.h"

#include "Debug.h"

/* 共享资源两级私有数据（RKG_SURF_PRIV / RKG_ALLOC_PRIV2，
 * 主仓库 driver/rk3588gpu_wddm.h，meson 已把 driver/ 加进 include 路径）。 */
#include "rk3588gpu_wddm.h"
#include "OpenAllocPriv.h"
#include "frontend/winsys_handle.h"
#include "drm-uapi/drm_fourcc.h"

#include "util/format/u_format.h"
#include "util/simple_mtx.h"
#include "util/u_math.h"
#include "util/u_rect.h"
#include "util/u_surface.h"

#include "UmdPolicy.h"
#include "UavPolicy.h"
#include "AfbcPrimary.h"
#include "StereoPrimary.h"
#include "SharedDesc.h"
#include "ResourceModifier.h"
#include "VbRobustPolicy.h"

#include <string.h>   /* strcmp/strncmp：afbc primary 一行的原因比较 */

/* 视频格式资源（建、毁、打开三处分流调 VideoResource.cpp）。*/
#include "Video.h"

/* 视频格式资源在 CPU 访问前等最后一次写它的视频作业（实现与日志在
 * VideoResource.cpp）。返回 false 只在 DONOTWAIT 的映射遇到未满足的视频栅栏点，
 * 调用方按"还在画"处理。 */
extern "C" bool VideoSyncBeforeCpuAccess(Device *pDevice, const Resource *pRes,
                                         const char *where, bool nowait = false);

/* UmdPolicy.h 写死的 INDIRECT 位值与 WDK 头对齐 */
static_assert(d3d10umd_policy::DDI_PRIMARY_INDIRECT == (unsigned)DXGI_DDI_PRIMARY_INDIRECT,
              "PRIMARY_INDIRECT");
/* 主表面描述 DriverFlags 的回写位与 WDK 头对齐（单测不引 WDK 头） */
static_assert(d3d10umd_policy::DDI_PRIMARY_NO_SCANOUT ==
                 (unsigned)DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT,
              "PRIMARY_NO_SCANOUT");
/* 能扫描的六个 32 位 RGB 格式与本头对齐 */
static_assert(d3d10umd_policy::DXGI_FMT_R8G8B8A8_UNORM == (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM,
              "DXGI_FMT_R8G8B8A8_UNORM");
static_assert(d3d10umd_policy::DXGI_FMT_R8G8B8A8_UNORM_SRGB ==
                 (unsigned)DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, "DXGI_FMT_R8G8B8A8_UNORM_SRGB");
static_assert(d3d10umd_policy::DXGI_FMT_B8G8R8A8_UNORM_SRGB ==
                 (unsigned)DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, "DXGI_FMT_B8G8R8A8_UNORM_SRGB");
static_assert(d3d10umd_policy::DXGI_FMT_B8G8R8X8_UNORM_SRGB ==
                 (unsigned)DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, "DXGI_FMT_B8G8R8X8_UNORM_SRGB");

/* 共享路线形状判定写死的 gallium target 值 */
static_assert(d3d10umd_policy::SHARED_TARGET_2D == (unsigned)PIPE_TEXTURE_2D,
              "SHARED_TARGET_2D");
static_assert(d3d10umd_policy::SHARED_TARGET_2D_ARRAY == (unsigned)PIPE_TEXTURE_2D_ARRAY,
              "SHARED_TARGET_2D_ARRAY");

/* 直接翻转询问里写死的 gallium 目标值与查问标志与本头对齐（单测不引 WDK 头） */
static_assert(d3d10umd_policy::DFLIP_TARGET_2D == (unsigned)PIPE_TEXTURE_2D,
              "DFLIP_TARGET_2D");
static_assert(d3d10umd_policy::DDI_CHECK_DIRECT_FLIP_IMMEDIATE ==
                 (unsigned)D3D11_1DDI_CHECK_DIRECT_FLIP_IMMEDIATE,
              "CHECK_DIRECT_FLIP_IMMEDIATE");
static_assert(d3d10umd_policy::DDI_MISC_SHARED == (unsigned)D3D10_DDI_RESOURCE_MISC_SHARED,
              "MISC_SHARED");
static_assert(d3d10umd_policy::DDI_MISC_DISPLAYABLE_SURFACE ==
                 (unsigned)D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE,
              "MISC_DISPLAYABLE_SURFACE");
/* 不可共享组合判定写死的位值、取值与 YUV 格式号与 WDK / SDK 头
 * 对齐（单测不引 WDK 头）[SDK: um/d3d10umddi.h 的 D3D10_DDI_RESOURCE_* 与
 * D3D10_DDI_RESOURCE_MISC_* 枚举值、shared/dxgiformat.h 的 DXGI_FORMAT_* 值] */
static_assert(d3d10umd_policy::DDI_MISC_AUTO_GEN_MIP_MAP ==
                 (unsigned)D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP, "AUTO_GEN_MIP_MAP");
static_assert(d3d10umd_policy::DDI_MISC_TEXTURECUBE == 0x4u &&
              d3d10umd_policy::DDI_MISC_SHARED_KEYEDMUTEX == 0x100u,
              "MISC reserved bits (TEXTURECUBE/KEYEDMUTEX)");
static_assert(d3d10umd_policy::DDI_MISC_DISCARD_ON_PRESENT ==
                 (unsigned)D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT,
              "DISCARD_ON_PRESENT");
static_assert(d3d10umd_policy::DDI_MISC_RESOURCE_CLAMP ==
                 (unsigned)D3D11_DDI_RESOURCE_MISC_RESOURCE_CLAMP, "RESOURCE_CLAMP");
static_assert(d3d10umd_policy::DDI_MISC_REMOTE == (unsigned)D3D10_DDI_RESOURCE_MISC_REMOTE,
              "REMOTE");
static_assert(d3d10umd_policy::DDI_MISC_RESTRICTED_CONTENT ==
                 (unsigned)D3D11_1DDI_RESOURCE_MISC_RESTRICTED_CONTENT,
              "RESTRICTED_CONTENT");
static_assert(d3d10umd_policy::DDI_MISC_RESTRICT_SHARED_RESOURCE_DRIVER ==
                 (unsigned)D3D11_1DDI_RESOURCE_MISC_RESTRICT_SHARED_RESOURCE_DRIVER,
              "RESTRICT_SHARED_RESOURCE_DRIVER");
static_assert(d3d10umd_policy::DDI_MISC_CROSS_ADAPTER ==
                 (unsigned)D3DWDDM1_3DDI_RESOURCE_MISC_CROSS_ADAPTER, "CROSS_ADAPTER");
static_assert(d3d10umd_policy::DDI_MISC_HW_PROTECTED ==
                 (unsigned)D3DWDDM2_0DDI_RESOURCE_MISC_HW_PROTECTED, "HW_PROTECTED");
static_assert(d3d10umd_policy::DDI_MISC_CONTAINS_HW_PROTECTED ==
                 (unsigned)D3DWDDM2_0DDI_RESOURCE_MISC_CONTAINS_HW_PROTECTED,
              "CONTAINS_HW_PROTECTED");
static_assert(d3d10umd_policy::DDI_BIND_DEPTH_STENCIL == (unsigned)D3D10_DDI_BIND_DEPTH_STENCIL,
              "BIND_DEPTH_STENCIL");
static_assert(d3d10umd_policy::DDI_BIND_DECODER == (unsigned)D3D11_DDI_BIND_DECODER,
              "BIND_DECODER");
static_assert(d3d10umd_policy::DDI_DIMENSION_TEXTURECUBE == (unsigned)D3D10DDIRESOURCE_TEXTURECUBE,
              "DIMENSION_TEXTURECUBE");
/* 默认纹理的布局取值与 WDK 头对齐（单测不引 WDK 头） */
static_assert(d3d10umd_policy::DDI_TL_UNDEFINED == (unsigned)D3DWDDM2_0DDI_TL_UNDEFINED,
              "TL_UNDEFINED");
static_assert(d3d10umd_policy::DDI_TL_ROW_MAJOR == (unsigned)D3DWDDM2_0DDI_TL_ROW_MAJOR,
              "TL_ROW_MAJOR");
static_assert(d3d10umd_policy::DDI_TL_STANDARD_SWIZZLE_64K_TILE ==
                 (unsigned)D3DWDDM2_0DDI_TL_STANDARD_SWIZZLE_64K_TILE,
              "TL_STANDARD_SWIZZLE_64K_TILE");
static_assert(d3d10umd_policy::DDI_TL_DEVICE_DEPENDENT_0 ==
                 (unsigned)D3DWDDM2_0DDI_TL_DEVICE_DEPENDENT_SWIZZLE_0,
              "TL_DEVICE_DEPENDENT_0");

/* UavPolicy.h 写死的位值 / 维度与 WDK 头对齐（单测不引
 * WDK 头）[SDK: um/d3d10umddi.h 的 D3D11_DDI_RESOURCE_MISC_* 宏与
 * D3D11DDIARG_CREATERESOURCE 的 MiscFlags、BindFlags]。 */
static_assert(d3d10umd_uav::DDI_MISC_DRAWINDIRECT_ARGS ==
                 (unsigned)D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS,
              "MISC_DRAWINDIRECT_ARGS");
static_assert(d3d10umd_uav::DDI_MISC_BUFFER_ALLOW_RAW_VIEWS ==
                 (unsigned)D3D11_DDI_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS,
              "MISC_BUFFER_ALLOW_RAW_VIEWS");
static_assert(d3d10umd_uav::DDI_MISC_BUFFER_STRUCTURED ==
                 (unsigned)D3D11_DDI_RESOURCE_MISC_BUFFER_STRUCTURED,
              "MISC_BUFFER_STRUCTURED");
static_assert(d3d10umd_uav::DDI_MISC_NO_SHADER_ACCESS ==
                 (unsigned)D3DWDDM3_2DDI_RESOURCE_MISC_NO_SHADER_ACCESS,
              "MISC_NO_SHADER_ACCESS");
static_assert(d3d10umd_uav::DDI_MISC_PHYSICALLY_CONTIGUOUS ==
                 (unsigned)D3DWDDM2_5DDI_RESOURCE_MISC_PHYSICALLY_CONTIGUOUS,
              "MISC_PHYSICALLY_CONTIGUOUS");
static_assert(d3d10umd_uav::DDI_BIND_UNORDERED_ACCESS ==
                 (unsigned)D3D11_DDI_BIND_UNORDERED_ACCESS,
              "BIND_UNORDERED_ACCESS");
static_assert(d3d10umd_uav::DDI_BUFFEREx_RAW ==
                 (unsigned)D3D11_DDI_BUFFEREX_SRV_FLAG_RAW,
              "BUFFEREX RAW flag");
static_assert(d3d10umd_uav::DDI_DIMENSION_BUFFER == (unsigned)D3D10DDIRESOURCE_BUFFER,
              "DIMENSION_BUFFER");
static_assert(d3d10umd_policy::DDI_USAGE_DEFAULT == (unsigned)D3D10_DDI_USAGE_DEFAULT &&
              d3d10umd_policy::DDI_USAGE_IMMUTABLE == (unsigned)D3D10_DDI_USAGE_IMMUTABLE &&
              d3d10umd_policy::DDI_USAGE_DYNAMIC == (unsigned)D3D10_DDI_USAGE_DYNAMIC &&
              d3d10umd_policy::DDI_USAGE_STAGING == (unsigned)D3D10_DDI_USAGE_STAGING,
              "USAGE values");
static_assert(d3d10umd_policy::DXGI_FMT_AYUV == (unsigned)DXGI_FORMAT_AYUV &&
              d3d10umd_policy::DXGI_FMT_Y410 == (unsigned)DXGI_FORMAT_Y410 &&
              d3d10umd_policy::DXGI_FMT_Y416 == (unsigned)DXGI_FORMAT_Y416 &&
              d3d10umd_policy::DXGI_FMT_NV12 == (unsigned)DXGI_FORMAT_NV12 &&
              d3d10umd_policy::DXGI_FMT_P010 == (unsigned)DXGI_FORMAT_P010,
              "YUV formats 1/2");
static_assert(d3d10umd_policy::DXGI_FMT_P016 == (unsigned)DXGI_FORMAT_P016 &&
              d3d10umd_policy::DXGI_FMT_YUY2 == (unsigned)DXGI_FORMAT_YUY2 &&
              d3d10umd_policy::DXGI_FMT_Y210 == (unsigned)DXGI_FORMAT_Y210 &&
              d3d10umd_policy::DXGI_FMT_Y216 == (unsigned)DXGI_FORMAT_Y216 &&
              d3d10umd_policy::DXGI_FMT_NV11 == (unsigned)DXGI_FORMAT_NV11,
              "YUV formats 2/2");
/* 分配私有标志（主仓库 driver/rk3588gpu_wddm.h） */
static_assert(RKG_ALLOC_PRIV_F_DISPLAYABLE == 0x0020u, "F_DISPLAYABLE");
/* 档位映射用的三个私有标志与内核头对齐 */
static_assert(d3d10umd_policy::DDI_PRIV_F_NO_CPU_VISIBLE == (unsigned)RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE,
              "F_NO_CPU_VISIBLE");
static_assert(d3d10umd_policy::DDI_PRIV_F_SCANOUT == (unsigned)RKG_ALLOC_PRIV_F_SCANOUT, "F_SCANOUT");
static_assert(d3d10umd_policy::DDI_PRIV_F_DISPLAYABLE == (unsigned)RKG_ALLOC_PRIV_F_DISPLAYABLE,
              "F_DISPLAYABLE policy");
/* 立体主表面的三个常量与 WDK / 契约头对齐。 */
static_assert(d3d10umd_stereo_primary::DDI_PRIMARY_STEREO == (unsigned)DXGI_DDI_PRIMARY_STEREO,
              "DDI_PRIMARY_STEREO");
static_assert(d3d10umd_stereo_primary::STEREO_ARRAY_SIZE == 2u, "stereo array size");
static_assert(RKG_SURF_PRIV_F_STEREO == 0x1u, "RKG_SURF_PRIV_F_STEREO");


/* 设资源属主——分配日志（ETW，provider
 * Microsoft-Windows-D3DUmdLogging）负载里的 hD3DAllocation，取值是 D3D 资源句柄
 * hResource.pDrvPrivate。panfrost 侧的口是 panfrost_resource_set_owner
 * （pan_resource.c），只在 panfrost 构建里有；纯软件构建（panfrost 没编入，本
 * 前端静态库照样链进 DLL）靠 /alternatename 落到下面的空实现，写法同
 * SharedSync.cpp 的 panfrost_wddm_context_sync。
 *
 * 句柄是 64 位：三个架构共用一份代码，32 位下也按 u64 传（指针经 uintptr_t
 * 转，零扩展，不截断）。不能用 resource_get_handle 取分配句柄：panfrost 的
 * panfrost_resource_get_handle（pan_resource.c）会把资源的 modifier 定死。
 * 属主 0 = 这条分配不再属于哪个 D3D 资源，用途回到 BO 标签定的内部用途。 */
struct panfrost_resource;
extern "C" void panfrost_resource_set_owner(struct panfrost_resource *rsrc,
                                            uint64_t h_d3d);
extern "C" void
d3d10umd_no_resource_set_owner(struct panfrost_resource *rsrc, uint64_t h_d3d)
{
   (void)rsrc;
   (void)h_d3d;
}
#pragma comment(linker, "/alternatename:panfrost_resource_set_owner=d3d10umd_no_resource_set_owner")

/* 运行时回收运行时资源句柄之前，把仍以它为销毁句柄的自有 BO 改为按句柄表销毁
 * （pan_resource.c 的 panfrost_wddm_forget_rt_resource）。写法同上；软件档没有
 * 共享路径，到不了调用点。 */
extern "C" unsigned panfrost_wddm_forget_rt_resource(struct pipe_screen *pscreen,
                                                     void *h_rt_resource);
extern "C" unsigned
d3d10umd_no_wddm_forget_rt_resource(struct pipe_screen *pscreen, void *h_rt_resource)
{
   (void)pscreen;
   (void)h_rt_resource;
   return 0;
}
#pragma comment(linker, "/alternatename:panfrost_wddm_forget_rt_resource=d3d10umd_no_wddm_forget_rt_resource")

/* 可显示分配（翻页模型交换链的后备缓冲与主表面）的标记口，写法同上：panfrost
 * 档给真实现（pan_resource.c，标在资源的 BO 上，写它的批提交时把分配句柄填进
 * WrittenPrimaries），软件档落到空实现（软件屏不经内核提交）。 */
extern "C" void panfrost_wddm_mark_displayable(struct pipe_resource *pres);
extern "C" void
d3d10umd_no_wddm_mark_displayable(struct pipe_resource *pres)
{
   (void)pres;
}
#pragma comment(linker, "/alternatename:panfrost_wddm_mark_displayable=d3d10umd_no_wddm_mark_displayable")

/* SetResourceMinLOD 的 panfrost 口，写法同上面的
 * panfrost_resource_set_owner——声明照 DxgiFns.cpp 的做法写在调用方
 *（panfrost 的 C 头没有 extern "C"，不引它），panfrost 构建里有真实现
 *（pan_resource.c，值记在资源上），纯软件构建靠 /alternatename 落到空
 * 实现。管线上生效的位置：纹理描述符的 Minimum LOD（建描述符时从资源
 * 取值，变了重建——pan_cmdstream.c / pan_texture.c）。 */
extern "C" void panfrost_resource_set_min_lod(struct pipe_resource *pres,
                                              float min_lod);
extern "C" void
d3d10umd_no_resource_set_min_lod(struct pipe_resource *pres, float min_lod)
{
   (void)pres;
   (void)min_lod;
}
#pragma comment(linker, "/alternatename:panfrost_resource_set_min_lod=d3d10umd_no_resource_set_min_lod")

/* DONOTWAIT 映射报忙说明的 panfrost 口，写法同上：panfrost
 * 档给真实现（pan_resource.c：最近一次 PIPE_MAP_DONTBLOCK 映射为什么返回 NULL——写它
 * 的批还没交出、当场交出，还是已交出的访问没到点；访问记录里第一项等的点与读数、
 * 这个点交没交给 GPU、本上下文已交出的点与栅栏读数、还用着这块 BO 的未交出批数），
 * 纯软件构建落到空实现（返回 0、空串）。 */
extern "C" unsigned panfrost_map_busy_describe(struct pipe_context *pctx,
                                               char *buf, unsigned size);
extern "C" unsigned
d3d10umd_no_map_busy_describe(struct pipe_context *pctx, char *buf, unsigned size)
{
   (void)pctx;
   if (buf && size)
      buf[0] = '\0';
   return 0;
}
#pragma comment(linker, "/alternatename:panfrost_map_busy_describe=d3d10umd_no_map_busy_describe")

/* 共享资源的两个 panfrost 入口，写法同上面的
 * panfrost_resource_set_owner——panfrost 档给真实现（pan_resource.c /
 * pan_wddm_kmod.c），纯软件构建靠 /alternatename 落到空实现。软件档没有共享
 * 路径（screen_cookie 恒空，分流判据先挡住），到不了这两个调用；空实现只为
 * 链接通过，一个返回 false（建资源失败）、一个返回 false（打开拒绝）。
 *
 * panfrost_wddm_shared_linear_layout：线性布局的总大小与第 0 级行距，创建方按它定
 * 分配大小。单 mip、单层按"一行块的字节数向上取整到对齐值、行数按块行"给显式
 * 行距；多 mip、多层取隐式布局，打开方的 panfrost_resource_from_handle 按同一模板
 * 重算。
 * pan_wddm_kmod_shared_priv_check_d3d_open：资源级私有数据 RKG_SURF_PRIV 的字段
 * 核对（kmod 的"D3D 打开"档，与按 NT 句柄导入同一份规则；多 mip、多层在这里
 * 放行）。声明不进 kmod 的头，调用方自写，同 DxgiFns.cpp
 * 对 panfrost 入口的写法。 */
extern "C" bool panfrost_wddm_shared_linear_layout(
   struct pipe_screen *screen, enum pipe_format format, unsigned width,
   unsigned height, unsigned last_level, unsigned array_size,
   uint32_t row_pitch_align, uint32_t *out_row_stride0, uint64_t *out_size);
extern "C" bool
d3d10umd_no_shared_linear_layout(struct pipe_screen *screen,
                                 enum pipe_format format, unsigned width,
                                 unsigned height, unsigned last_level,
                                 unsigned array_size, uint32_t row_pitch_align,
                                 uint32_t *out_row_stride0, uint64_t *out_size)
{
   (void)screen; (void)format; (void)width; (void)height;
   (void)last_level; (void)array_size; (void)row_pitch_align;
   (void)out_row_stride0; (void)out_size;
   return false;
}

#pragma comment(linker, "/alternatename:panfrost_wddm_shared_linear_layout=d3d10umd_no_shared_linear_layout")

extern "C" bool pan_wddm_kmod_shared_priv_check_d3d_open(
   const RKG_SURF_PRIV *surf, uint32_t surf_size);
extern "C" bool
d3d10umd_no_shared_priv_check_d3d_open(const RKG_SURF_PRIV *surf,
                                       uint32_t surf_size)
{
   (void)surf; (void)surf_size;
   return false;
}
#pragma comment(linker, "/alternatename:pan_wddm_kmod_shared_priv_check_d3d_open=d3d10umd_no_shared_priv_check_d3d_open")

/* AFBC 主表面的布局量（pan_resource.c 的 panfrost_afbc_primary_layout，
 * panfrost 导出）。声明、结构与枚举照那个头逐字段写，不引 panfrost 的 C 头
 * （写法同上面的 panfrost_wddm_shared_linear_layout）：panfrost 构建里有真实现，
 * 纯软件构建靠 /alternatename 落到下面的空实现。空实现回"没有 panfrost 屏"，
 * 调用方按线性建；软件档的屏是 softpipe，本来也不走共享路径，空实现的行为是
 * [推断]——只为链接通过，一个资源都到不了这里。 */
struct panfrost_afbc_primary_layout {
   uint32_t wsi_row_pitch_B;
   uint32_t header_size_B;
   uint32_t body_offset_B;
   uint64_t total_size_B;
};

enum panfrost_afbc_primary_status {
   PANFROST_AFBC_PRIMARY_OK = 0,
   PANFROST_AFBC_PRIMARY_REJECT_SCREEN,
   PANFROST_AFBC_PRIMARY_REJECT_SIZE,
   PANFROST_AFBC_PRIMARY_REJECT_MODIFIER,
   PANFROST_AFBC_PRIMARY_REJECT_FORMAT,
   PANFROST_AFBC_PRIMARY_REJECT_LAYOUT,
};

extern "C" enum panfrost_afbc_primary_status
panfrost_afbc_primary_layout(struct pipe_screen *screen, enum pipe_format format,
                             unsigned width, unsigned height, uint64_t modifier,
                             struct panfrost_afbc_primary_layout *out);
extern "C" enum panfrost_afbc_primary_status
d3d10umd_no_afbc_primary_layout(struct pipe_screen *screen,
                                enum pipe_format format, unsigned width,
                                unsigned height, uint64_t modifier,
                                struct panfrost_afbc_primary_layout *out)
{
   (void)screen; (void)format; (void)width; (void)height; (void)modifier;
   (void)out;
   return PANFROST_AFBC_PRIMARY_REJECT_SCREEN;
}
#pragma comment(linker, "/alternatename:panfrost_afbc_primary_layout=d3d10umd_no_afbc_primary_layout")

/* 视频格式资源的映射口径与拷贝 / 上传实现在
 * VideoResource.cpp（归属内）。Video.h 未引入，故这里只 extern 声明
 * （同 VideoViewResolve 的写法）。分流只认 Resource::video 非空且非解码缓冲。 */
extern "C" void
VideoResourceMapFillRowDepth(const Resource *pResource, UINT SubResource,
                             D3D10DDI_MAPPED_SUBRESOURCE *pMapped);
extern "C" void
VideoResourceCopy(D3D10DDI_HDEVICE hDevice,
                  D3D10DDI_HRESOURCE hDst, D3D10DDI_HRESOURCE hSrc);
extern "C" void
VideoResourceCopyRegion(D3D10DDI_HDEVICE hDevice,
                        D3D10DDI_HRESOURCE hDst, UINT DstSubResource,
                        UINT DstX, UINT DstY, UINT DstZ,
                        D3D10DDI_HRESOURCE hSrc, UINT SrcSubResource,
                        const D3D10_DDI_BOX *pSrcBox);
extern "C" void
VideoResourceUpdateSubResourceUP(D3D10DDI_HDEVICE hDevice,
                                 D3D10DDI_HRESOURCE hDst, UINT DstSubResource,
                                 const D3D10_DDI_BOX *pDstBox,
                                 const void *pSysMemUP, UINT RowPitch,
                                 UINT DepthPitch);

/* 属主只认 pipe_resource：BO 跟着它走，属主记在 BO 的登记记录里。
 * 资源还没有 BO（资源创建失败、软件后端的资源）时 panfrost 侧直接返回。
 * 软件档（screen_cookie 为空 = softpipe 屏）的资源是
 * softpipe_resource，不是 panfrost_resource——强转后解引用 bo 字段读到的是
 * softpipe 结构同偏移的其它字段，PC 上 -swdll 建第一个资源就 0xc0000005
 * （d3d11probe -swdll 缺省套 clear 步）。属主只对
 * panfrost 屏的资源设置；软件档本来也没有 KMT 分配可记。 */
static void
SetAllocationOwner(Device *pDevice, struct pipe_resource *pres, uint64_t h_d3d)
{
   if (!pres || !pDevice->screen_cookie)
      return;

   panfrost_resource_set_owner(reinterpret_cast<struct panfrost_resource *>(pres),
                               h_d3d);
}


/* 映射失败（buffer_map / texture_map 返回 NULL）的统一收尾。映射失败可能是设备已
 * 移除（D3DKMTLock2 返回 STATUS_DEVICE_REMOVED），调用方不能按断言处理
 *（开发板实测：断言失败会让进程 abort、dwm 以 0xc0000409 退出）。
 * 先查设备丢失：flush 后 timeout 0 查最后提交点的 fence；设备
 * 已移除时提交 / 查 fence 都回 -ENODEV，panfrost 置 reset_status，CheckDeviceLost 就经
 * pfnSetErrorCb 报 D3DDDIERR_DEVICEREMOVED，只报一次，运行时 / dwm 据此重建设备。再按
 * UmdPolicy.h 的 DecideMapFailReport 决定还要报什么。返回值 = 要经 pfnSetErrorCb 报的码，
 * S_OK = 不用再报。日志限频。 */
static HRESULT
MapFailed(Device *pDevice, d3d10umd_policy::MapCaller caller, bool dontwait,
          const char *where)
{
   static unsigned log_n = 0;
   const bool lost_before = pDevice->DeviceLost != FALSE;

   CheckDeviceLost(pDevice, where, true);

   const bool lost_after = pDevice->DeviceLost != FALSE;
   const d3d10umd_policy::MapFailReport r =
      d3d10umd_policy::DecideMapFailReport(caller, dontwait, lost_before, lost_after);
   HRESULT hr = S_OK;

   switch (r) {
   case d3d10umd_policy::MAPFAIL_REPORT_NOTHING: hr = S_OK; break;
   case d3d10umd_policy::MAPFAIL_REPORT_DEVICE_REMOVED: hr = D3DDDIERR_DEVICEREMOVED; break;
   case d3d10umd_policy::MAPFAIL_REPORT_STILL_DRAWING: hr = DXGI_DDI_ERR_WASSTILLDRAWING; break;
   case d3d10umd_policy::MAPFAIL_REPORT_E_FAIL: hr = E_FAIL; break;
   case d3d10umd_policy::MAPFAIL_REPORT_OUT_OF_MEMORY: hr = E_OUTOFMEMORY; break;
   }
   /* DONOTWAIT 且设备没丢 = 正常的"还在画"，由调用方的 MapStillDrawing 记它自己的行 */
   if (!(dontwait && !lost_after) && d3d10umd_log_slot(&log_n)) {
      DebugPrintf("%s #%u: map failed; device %s; reporting %s\n", where, log_n,
                  lost_after ? (lost_before ? "lost earlier" : "lost now")
                             : "not lost",
                  hr == S_OK ? (lost_after && !lost_before
                                   ? "D3DDDIERR_DEVICEREMOVED (via the device-lost check)"
                                   : "nothing (contents not updated)")
                             : hr == D3DDDIERR_DEVICEREMOVED ? "D3DDDIERR_DEVICEREMOVED"
                             : hr == E_FAIL ? "E_FAIL"
                             : hr == E_OUTOFMEMORY ? "E_OUTOFMEMORY"
                                                   : "DXGI_DDI_ERR_WASSTILLDRAWING");
   }
   return hr;
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateResourceSize --
 *
 *    The CalcPrivateResourceSize function determines the size of
 *    the user-mode display driver's private region of memory
 *    (that is, the size of internal driver structures, not the
 *    size of the resource video memory).
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateResourceSize(D3D10DDI_HDEVICE hDevice,                                // IN
                        __in const D3D10DDIARG_CREATERESOURCE *pCreateResource)  // IN
{
   LOG_ENTRYPOINT();
   return sizeof(Resource);
}

/* 11.x 接口的 CalcPrivateResourceSize（PFND3D11DDI_CALCPRIVATERESOURCESIZE，
 * d3d10umddi.h——11.1 表同槽同类型）。私有区还是同一个 Resource；不支持的
 * 杂项标志 / 步长在 CreateResource11 拒（CalcPrivate 按约定不能失败，运行时
 * 也只拿这个数当上界）。写法对照 ref/virtio-win-mesa 的 Resource.cpp
 * CalcPrivateResourceSize11。 */
SIZE_T APIENTRY
CalcPrivateResourceSize11(D3D10DDI_HDEVICE hDevice,                                // IN
                          __in const D3D11DDIARG_CREATERESOURCE *pCreateResource)   // IN
{
   LOG_ENTRYPOINT();
   return sizeof(Resource);
}


static pipe_resource_usage
translate_resource_usage(UINT usage)
{
   pipe_resource_usage resource_usage = PIPE_USAGE_DEFAULT;

   switch (usage) {
   case D3D10_DDI_USAGE_DEFAULT:
      resource_usage = PIPE_USAGE_DEFAULT;
      break;
   case D3D10_DDI_USAGE_IMMUTABLE:
      resource_usage = PIPE_USAGE_IMMUTABLE;
      break;
   case D3D10_DDI_USAGE_DYNAMIC:
      resource_usage = PIPE_USAGE_DYNAMIC;
      break;
   case D3D10_DDI_USAGE_STAGING:
      resource_usage = PIPE_USAGE_STAGING;
      break;
   default:
      assert(0);
      break;
   }

   return resource_usage;
}


static unsigned
translate_resource_flags(UINT flags, D3D10DDIRESOURCE_TYPE dimension)
{
   unsigned bind = 0;

   if (flags & D3D10_DDI_BIND_VERTEX_BUFFER)
      bind |= PIPE_BIND_VERTEX_BUFFER;

   if (flags & D3D10_DDI_BIND_INDEX_BUFFER)
      bind |= PIPE_BIND_INDEX_BUFFER;

   if (flags & D3D10_DDI_BIND_CONSTANT_BUFFER)
      bind |= PIPE_BIND_CONSTANT_BUFFER;

   if (flags & D3D10_DDI_BIND_SHADER_RESOURCE)
      bind |= PIPE_BIND_SAMPLER_VIEW;

   if (flags & D3D10_DDI_BIND_RENDER_TARGET)
      bind |= PIPE_BIND_RENDER_TARGET;

   if (flags & D3D10_DDI_BIND_DEPTH_STENCIL)
      bind |= PIPE_BIND_DEPTH_STENCIL;

   if (flags & D3D10_DDI_BIND_STREAM_OUTPUT)
      bind |= PIPE_BIND_STREAM_OUTPUT;

   if (flags & D3D10_DDI_BIND_PRESENT)
      bind |= PIPE_BIND_DISPLAY_TARGET;

   /* 11.0 的 BIND_UNORDERED_ACCESS（0x100，10.x 的
    * BIND_MASK 只有 0xFF，不会出现在 10.x 入口）。UAV 在前端落成 TGSI 图像，
    * 缓冲另走着色器缓冲槽，所以资源创建时两族绑定都要报给屏——panfrost 的
    * is_format_supported / resource_create 按绑定挑落法与格式支持
    *（rk3588gpu-win/docs/d3d11/sm5/uav-load/README.md 的槽位约定 1、3）。 */
   if (flags & d3d10umd_uav::DDI_BIND_UNORDERED_ACCESS) {
      bind |= PIPE_BIND_SHADER_IMAGE;
      if (dimension == D3D10DDIRESOURCE_BUFFER)
         bind |= PIPE_BIND_SHADER_BUFFER;
   }

   return bind;
}


static enum pipe_texture_target
translate_texture_target( D3D10DDIRESOURCE_TYPE ResourceDimension,
                             UINT ArraySize)
{
   assert(ArraySize >= 1);
   switch(ResourceDimension) {
   case D3D10DDIRESOURCE_BUFFER:
      assert(ArraySize == 1);
      return PIPE_BUFFER;
   case D3D10DDIRESOURCE_TEXTURE1D:
      return ArraySize > 1 ? PIPE_TEXTURE_1D_ARRAY : PIPE_TEXTURE_1D;
   case D3D10DDIRESOURCE_TEXTURE2D:
      return ArraySize > 1 ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D;
   case D3D10DDIRESOURCE_TEXTURE3D:
      assert(ArraySize == 1);
      return PIPE_TEXTURE_3D;
   case D3D10DDIRESOURCE_TEXTURECUBE:
      assert(ArraySize % 6 == 0);
      return ArraySize > 6 ? PIPE_TEXTURE_CUBE_ARRAY : PIPE_TEXTURE_CUBE;
   default:
      assert(0);
      return PIPE_TEXTURE_1D;
   }
}


static void
subResourceBox(struct pipe_resource *resource, // IN
                 UINT SubResource,  // IN
                 unsigned *pLevel, // OUT
                 struct pipe_box *pBox)   // OUT
{
   UINT MipLevels = resource->last_level + 1;
   unsigned layer;
   unsigned width;
   unsigned height;
   unsigned depth;

   *pLevel = SubResource % MipLevels;
   layer = SubResource / MipLevels;

   width  = u_minify(resource->width0,  *pLevel);
   height = u_minify(resource->height0, *pLevel);
   depth  = u_minify(resource->depth0,  *pLevel);

   pBox->x = 0;
   pBox->y = 0;
   pBox->z = 0 + layer;
   pBox->width  = width;
   pBox->height = height;
   pBox->depth  = depth;
}


/* subResourceBox 的缓冲版：宽度按 D3D 可见字节数夹（State.h 的
 * ResourceD3dBytes）。顶点缓冲的分配尾部挂着 32 KiB 零尾巴（VbRobustPolicy.h），
 * 那不是应用的数据：按 width0 建 box 会让 memcpy / util_copy_rect 从应用的指针多
 * 读一整个尾巴，踩到未映射页即崩，踩到别的东西就把垃圾写进尾巴。纹理没有尾巴，
 * 夹出来的宽度与 width0 相等，走同一条路不会变。 */
static void
subResourceBoxD3d(const struct Resource *pResource, // IN
                  UINT SubResource,                 // IN
                  unsigned *pLevel,                 // OUT
                  struct pipe_box *pBox)            // OUT
{
   subResourceBox(pResource->resource, SubResource, pLevel, pBox);

   const unsigned d3d_bytes = ResourceD3dBytes(pResource);

   if (pResource->buffer && (unsigned)pBox->width > d3d_bytes)
      pBox->width = d3d_bytes;
}


/* 共享 / 主表面路径的日志限频——dwm 在共享资源上循环
 * 建毁（开发板实测：两分钟 5.1 万次），每次一行会把 C:\rock5t\tmp 的 UMD 日志灌爆。
 * 每个调用点一个计数器：前 8 次全打，之后每 256 次打一次（行里带序号）。 */
static bool
SharedLogSlot(unsigned *counter)
{
   unsigned n = ++*counter;
   return n <= 8 || (n % 256) == 0;
}

/* ---- 本进程共享分配句柄的引用与归属（判据与单测见 SharedDesc.h） -----------
 *
 * 同一进程打开自己建的共享资源时，运行时可能回同一个 KMT 分配句柄：
 * pan_kmod.c 的按句柄去重以首次的归属为准，这块 BO 于是仍是"自有"、销毁句柄仍是
 * 创建方的 hRTResource。创建方先销毁时最后一次放落在打开来的那份手上，不能再用
 * 那个（运行时随即回收的）句柄发 Deallocate2。
 *
 * 前端按分配句柄记一份引用：建资源登记创建方、打开登记打开方、销毁时在放引用之前
 * 先按还剩几次引用定这一档（OwnReleaseOf）：
 *   OWN_RELEASE_OWNED     创建方、本进程再没有别的引用：照旧按 hRTResource 销毁；
 *   OWN_RELEASE_DISOWN    创建方，但打开来的别名还活着：交还归属（kmod 侧按两侧
 *                         导入计数做，见 pan_wddm_kmod_dev_forget_rt_resource），
 *                         最后一次放只 Unlock2；
 *   OWN_RELEASE_BORROWED  打开来的那份：只放引用。
 * 行里的档位与 kmod 的处置用来对上板核对（reference.md 的 DestroyResource 行）。
 * 资源的建 / 开 / 毁来自运行时的多个线程，表用一把锁。 */
static simple_mtx_t own_handles_lock = SIMPLE_MTX_INITIALIZER;
static d3d10umd_shared_desc::OwnHandles own_handles;

static void
OwnHandlesAdd(UINT h_allocation, bool creator)
{
   bool added;

   if (h_allocation == 0)
      return;

   simple_mtx_lock(&own_handles_lock);
   added = d3d10umd_shared_desc::OwnRefAdd(&own_handles, h_allocation, creator);
   simple_mtx_unlock(&own_handles_lock);

   if (!added) {
      static unsigned full_log = 0;
      if (SharedLogSlot(&full_log)) {
         DebugPrintf("OwnHandles #%u: %u handle slots are full, allocation "
                     "0x%x (%s) is not recorded; its release falls back to the "
                     "kmod ownership (an alias of a self-created allocation is "
                     "then not recognized)\n", full_log,
                     (unsigned)d3d10umd_shared_desc::OWN_HANDLE_SLOTS, h_allocation,
                     creator ? "creator" : "opened");
      }
   }
}

static d3d10umd_shared_desc::OwnOpen
OwnHandlesOpenKind(UINT h_allocation)
{
   d3d10umd_shared_desc::OwnOpen kind;

   simple_mtx_lock(&own_handles_lock);
   kind = d3d10umd_shared_desc::OwnOfOpen(&own_handles, h_allocation);
   simple_mtx_unlock(&own_handles_lock);
   return kind;
}

static d3d10umd_shared_desc::OwnRelease
OwnHandlesReleaseKind(UINT h_allocation, bool creator)
{
   d3d10umd_shared_desc::OwnRelease kind;

   simple_mtx_lock(&own_handles_lock);
   kind = d3d10umd_shared_desc::OwnReleaseOf(&own_handles, h_allocation, creator);
   simple_mtx_unlock(&own_handles_lock);
   return kind;
}

/* 回 false = 表里没记过这个句柄（例如视频格式资源走自己那条建分配的路，不登记） */
static bool
OwnHandlesDrop(UINT h_allocation, bool creator)
{
   bool known;

   if (h_allocation == 0)
      return false;

   simple_mtx_lock(&own_handles_lock);
   known = d3d10umd_shared_desc::OwnRefDrop(&own_handles, h_allocation, creator);
   simple_mtx_unlock(&own_handles_lock);
   return known;
}

/* 打开时的诊断：这个分配句柄是本进程建的（同一进程打开自己建的共享资源）。 */
static void
OwnHandlesLogSelfOpen(UINT h_allocation)
{
   static unsigned self_log = 0;
   if (SharedLogSlot(&self_log)) {
      DebugPrintf("OpenResource #%u: allocation 0x%x was created by this process "
                  "and is opened again here; the shared BO keeps the creator's "
                  "ownership, and once the creator is released its runtime "
                  "resource handle is not used for Deallocate2\n",
                  self_log, h_allocation);
   }
}

/* 资源的子资源映射记录（ResourceMap 记 transfer）。分配失败返回 false，资源的
 * NumSubResources 与 transfers 保持 0；调用方按建资源失败回滚。 */
static bool
AllocTransfers(Resource *pResource, unsigned num_subresources)
{
   pResource->transfers = (struct pipe_transfer **)calloc(
      num_subresources, sizeof *pResource->transfers);
   if (!pResource->transfers) {
      pResource->NumSubResources = 0;
      return false;
   }
   pResource->NumSubResources = num_subresources;
   return true;
}

static_assert(d3d10umd_policy::DDI_ERR_UNSUPPORTED ==
                 (unsigned)DXGI_DDI_ERR_UNSUPPORTED,
              "UmdPolicy.h DDI_ERR_UNSUPPORTED must match winerror.h");
static_assert(d3d10umd_policy::DDI_E_OUTOFMEMORY == (unsigned)E_OUTOFMEMORY,
              "UmdPolicy.h DDI_E_OUTOFMEMORY must match winerror.h");

/* 两个 CreateResource 入口的结构（D3D10DDIARG_CREATERESOURCE 与
 * D3D11DDIARG_CREATERESOURCE）里判定要的字段同名同型，按同一份写法取出 */
template <typename CreateArgs>
static d3d10umd_policy::SharedRejectInput
SharedRejectInputOf(const CreateArgs *pCreateResource)
{
   const d3d10umd_policy::SharedRejectInput in = {
      pCreateResource->MiscFlags,                    /* misc_flags */
      pCreateResource->BindFlags,                    /* bind_flags */
      (unsigned)pCreateResource->Usage,              /* usage */
      pCreateResource->SampleDesc.Count,             /* sample_count */
      (unsigned)pCreateResource->ResourceDimension,  /* dimension */
      (unsigned)pCreateResource->Format,             /* format */
   };
   return in;
}

/* 带共享标志、驱动做不到的组合：经 pfnSetErrorCb 交 E_OUTOFMEMORY
 * （CreateResource 无条件允许的非致命错误，设备不被移除；回码与依据见 UmdPolicy.h
 * 的 SharedRejectDdiError）。CreateResource 与 CreateResource11 都先过这里，命中时
 * 写一行原因再回错，返回 true，调用方直接返回：原因行带 MiscFlags、BindFlags、
 * Usage、SampleDesc.Count、格式与交出的错误码。同一原因限频：前 8 条全打，之后
 * 每 256 条一条带累计数，原因不同互不挤占。 */
static bool
SharedRejectCheck(D3D10DDI_HDEVICE hDevice, const char *entry,
                  const d3d10umd_policy::SharedRejectInput &in,
                  const void *hrt_resource)
{
   static unsigned reject_log[d3d10umd_policy::SHARED_REJECT_PROTECTED_CONTENT + 1];
   const d3d10umd_policy::SharedRejectReason reason =
      d3d10umd_policy::SharedRejectFor(in);

   if (reason == d3d10umd_policy::SHARED_REJECT_NONE)
      return false;

   const HRESULT hr = (HRESULT)d3d10umd_policy::SharedRejectDdiError(reason);

   if (SharedLogSlot(&reject_log[reason])) {
      char why[160];
      d3d10umd_policy::SharedRejectText(why, sizeof why, reason);
      DebugPrintf("%s: shared resource rejected: MiscFlags=0x%x BindFlags=0x%x "
                  "Usage=%u SampleDesc.Count=%u Format=%s (%u) hResource=%p: %s; "
                  "return E_OUTOFMEMORY (0x%08lx)\n",
                  entry, in.misc_flags, in.bind_flags, in.usage, in.sample_count,
                  FormatToName((DXGI_FORMAT)in.format), in.format, hrt_resource,
                  why, (unsigned long)hr);
   }
   SetError(hDevice, hr);
   return true;
}

/* 打开方对 RKG_SURF_PRIV 的上限（D3D11 Texture2D 最大边长 16384；Pitch 按最大
 * 16 B/像素算）。 */
#define RKG_SURF_MAX_DIM   16384u
#define RKG_SURF_MAX_PITCH (16384u * 16u)

/* AFBC 主表面的开关，环境变量那一半（判定在 UmdPolicy.h 的 AfbcPrimarySwitchOn）。
 * 进程内读一次，第一次读时记一行，开与关都记；改开关要重启进程。并发首调重复读
 * 环境、重复写日志是良性的。 */
static bool
CurrentAfbcPrimaryEnv(void)
{
   static int state = -1;   /* -1 = 未读；0 = 关；1 = 开 */

   if (state < 0) {
      char v[8];
      const DWORD n = GetEnvironmentVariableA(
         D3D10UMD_AFBC_PRIMARY_SWITCH_ENV, v, sizeof v);
      /* 没设、空串或超长 = 没有这个环境变量；是否恰好 "0" 由判定管 */
      const char *env_value = (n > 0 && n < sizeof v) ? v : NULL;
      const bool on = d3d10umd_policy::AfbcPrimarySwitchOn(env_value);

      DebugPrintf("afbc primary: %s (env %s=%s): %s\n", on ? "on" : "off",
                  D3D10UMD_AFBC_PRIMARY_SWITCH_ENV, env_value ? env_value : "(unset)",
                  on ? "eligible displayable 2D resources are created as AFBC"
                     : "displayable resources are created linear, 10-bit "
                       "resources are not scannable");
      state = on ? 1 : 0;
   }
   return state == 1;
}

/* AFBC 的总答案：环境变量一半 × 内核报告一半（OpenAdapter 写进的进程内状态）。
 * 按资源种类（UmdPolicy.h 的 AfbcResourceKind）分两种答案；内核报告了叠加窗口一件时各记各的日志状态，没有报告（旧
 * 内核，两种答案相同）时共用一份、只写一行（UmdPolicy.h 的 AfbcLogSlotFor）：
 *   SCANOUT_PRIMARY（不共享、带非间接主表面描述的 dwm 主表面，私有标志 F_SCANOUT 那一类）：
 *   UmdPolicy.h 的 AfbcPrimaryWanted，看每个口的桌面窗口；
 *   DISPLAYABLE（应用的翻页模型交换链缓冲等可显示缓冲与 dwm 自己的交换链缓冲）：
 *   AfbcDisplayableWanted，另看每个有叠加池的口的第一层叠加窗口；内核没有报告这一件
 *   （旧内核）时与 dwm 主表面同一答案。
 * VOP2 的 Esmart 窗口没有 AFBC 解码器，扫描它的窗口不是 Cluster 窗口时按线性建。
 * 结果或原因变化时写一行：第一答与环境变量那一行同口径（内核没有压低答案）时不重复
 * 写；之后内核压低或解除各写一行，off 行括号里写出内核的 flags 与原因。几个线程同时
 * 建资源时这几个静态量的读写没有锁，最坏多写或漏写一行，与读环境变量的容忍相同。 */
static bool
CurrentAfbcPrimary(d3d10umd_policy::AfbcResourceKind res_kind)
{
   struct LogState {
      bool logged;
      bool last_wanted;
      unsigned last_flags;
      const char *last_why;
   };
   static LogState states[2];
   const bool env_on = CurrentAfbcPrimaryEnv();
   const unsigned long long qai = d3d10umd_adapter_afbc_qai();
   const bool qai_ok = (qai >> 40) != 0ull;
   const unsigned payload = (unsigned)((qai >> 32) & 0xFFull);
   const unsigned hw_flags = (unsigned)(qai & 0xFFFFFFFFull);
   const char *why = NULL;
   const bool wanted = d3d10umd_policy::AfbcWantedFor(res_kind, env_on, qai_ok,
                                                      payload, hw_flags, &why);
   /* 旧内核时两种资源共用第 0 格、只写一行；新内核时按种类各记 */
   const unsigned slot =
      d3d10umd_policy::AfbcLogSlotFor(res_kind, qai_ok, payload, hw_flags);
   LogState &st = states[slot];
   const char *kind = slot == 0 ? "afbc primary" : "afbc displayable";
   const char *what = slot == 0
      ? "displayable resources"
      : "application displayable buffers and dwm swap chain buffers";

   if (st.logged && wanted == st.last_wanted && hw_flags == st.last_flags &&
       ((why != NULL) == (st.last_why != NULL)) &&
       (why == NULL || strcmp(why, st.last_why) == 0))
      return wanted;
   if (!st.logged && wanted == env_on) {
      /* 第一答与环境变量那一行一致：开与关连同原因那一行已写，这里不再重复 */
      st.logged = true;
      st.last_wanted = wanted;
      st.last_flags = hw_flags;
      st.last_why = why;
      return wanted;
   }
   st.logged = true;
   st.last_wanted = wanted;
   st.last_flags = hw_flags;
   st.last_why = why;
   if (wanted) {
      DebugPrintf("%s: on (kernel hw flags 0x%x): eligible %s are created as AFBC\n",
                  kind, hw_flags,
                  slot == 0 ? "displayable 2D resources" : what);
   } else if (why != NULL && strncmp(why, "kernel: ", 8) == 0) {
      DebugPrintf("%s: off (kernel hw flags 0x%x: %s): %s are created linear, 10-bit "
                  "resources are not scannable\n",
                  kind, hw_flags, why + 8, what);
   } else {
      DebugPrintf("%s: off (%s): %s are created linear, 10-bit resources are not "
                  "scannable\n",
                  kind, why != NULL ? why : "(unknown)", what);
   }
   return wanted;
}

/* AFBC 主表面的建资源计划。开关没有关、资源走自建共享分配且是可显示候选、
 * 资格成立、panfrost 的布局函数给出四个量时 wanted 为真；否则按线性建，原因行
 * 由 AfbcPrimaryPlanFor 写出（同一原因只写第一次）。 */
struct AfbcPrimaryPlan {
   bool wanted;
   uint32_t pitch;
   uint64_t size;
   uint32_t header_size;
   uint32_t body_offset;
};

static const char *
AfbcLayoutStatusName(enum panfrost_afbc_primary_status status)
{
   switch (status) {
   case PANFROST_AFBC_PRIMARY_OK: return "ok";
   case PANFROST_AFBC_PRIMARY_REJECT_SCREEN: return "no panfrost screen";
   case PANFROST_AFBC_PRIMARY_REJECT_SIZE: return "width or height is zero";
   case PANFROST_AFBC_PRIMARY_REJECT_MODIFIER:
      return "modifier is not 0x0800000000000051";
   case PANFROST_AFBC_PRIMARY_REJECT_FORMAT: return "format is not AFBC-capable";
   case PANFROST_AFBC_PRIMARY_REJECT_LAYOUT:
      return "panfrost AFBC layout init failed";
   default: return "unknown status";
   }
}

static void
AfbcPrimaryPlanFor(Device *pDevice,
                   const D3D10DDIARG_CREATERESOURCE *pCreateResource,
                   const struct pipe_resource *templat,
                   bool shared_path,
                   AfbcPrimaryPlan *plan)
{
   plan->wanted = false;
   plan->pitch = 0;
   plan->size = 0;
   plan->header_size = 0;
   plan->body_offset = 0;

   /* 只有走自建共享分配（shared_path 由 CreateResourceWithLayout 求一次）的可显示
    * 二维资源才考虑 AFBC；其余按线性建。退回设备分配的原因行在求 shared_path
    * 的地方写。 */
   if (!shared_path)
      return;
   const bool has_primary_desc = pCreateResource->pPrimaryDesc != NULL;
   const bool candidate =
      (pCreateResource->BindFlags & D3D10_DDI_BIND_PRESENT) != 0 ||
      has_primary_desc ||
      d3d10umd_policy::IsDisplayableResource(pCreateResource->MiscFlags);
   if (!candidate)
      return;
   /* 主表面类（不共享、带非间接主表面描述：dwm 主表面）按桌面窗口一件判；其余可显示资源另看叠加窗口一件
    * （CurrentAfbcPrimary）。种类与分配私有标志的分类同一条（UmdPolicy.h 的 AfbcResourceKindFor）：应用的翻页模型
    * 交换链缓冲带主表面描述但共享，归可显示资源，不能只看 pPrimaryDesc 是否为空。 */
   const d3d10umd_policy::AfbcResourceKind kind = d3d10umd_policy::AfbcResourceKindFor(
      (unsigned)pCreateResource->MiscFlags, has_primary_desc,
      has_primary_desc ? (unsigned)pCreateResource->pPrimaryDesc->Flags : 0u);
   if (!CurrentAfbcPrimary(kind))
      return;

   d3d10umd_afbc_primary::Desc d;
   d.format = (unsigned)pCreateResource->Format;
   d.width = templat->width0;
   d.height = templat->height0;
   d.mip_levels = pCreateResource->MipLevels;
   d.array_size = pCreateResource->ArraySize;
   d.samples = pCreateResource->SampleDesc.Count;
   d.usage = (unsigned)pCreateResource->Usage;
   d.bind_flags = (unsigned)pCreateResource->BindFlags;
   d.cpu_access = (unsigned)pCreateResource->MapFlags;
   d.misc_flags = (unsigned)pCreateResource->MiscFlags;
   /* 走到这里的资源都走自建共享分配。dwm 的交换链缓冲在这条路上是
    * MiscFlags 0、带 BIND_PRESENT、没有主表面描述（开发板实测 0x0 / 0xa8），
    * 它要与应用的可显示缓冲同一修饰符，不算窗口 BitBlt 后备缓冲。 */
   d.windowed_blt_back_buffer =
      d3d10umd_afbc_primary::WindowedBltBackBufferFor(
         d3d10umd_policy::IsBltModelBuffer(d.misc_flags, d.bind_flags),
         has_primary_desc, d.misc_flags == 0);

   const d3d10umd_afbc_primary::Eligibility e =
      d3d10umd_afbc_primary::EligibilityFor(&d);
   if (e != d3d10umd_afbc_primary::ELIGIBLE_OK) {
      static unsigned reject_log[
         d3d10umd_afbc_primary::ELIGIBLE_REJECT_WINDOWED_BLT + 1];
      if (SharedLogSlot(&reject_log[e])) {
         DebugPrintf("CreateResource #%u: AFBC primary not eligible: %ux%u dxgi "
                     "fmt %u mip %u array %u samples %u usage %u bind 0x%x "
                     "map 0x%x misc 0x%x primary desc %d: %s (falls back to "
                     "linear)\n",
                     reject_log[e], d.width, d.height, d.format, d.mip_levels,
                     d.array_size, d.samples, d.usage, d.bind_flags, d.cpu_access,
                     d.misc_flags, has_primary_desc ? 1 : 0,
                     d3d10umd_afbc_primary::EligibilityName(e));
      }
      return;
   }

   struct panfrost_afbc_primary_layout layout;
   const enum panfrost_afbc_primary_status status =
      panfrost_afbc_primary_layout(pDevice->screen, templat->format,
                                   templat->width0, templat->height0,
                                   d3d10umd_afbc_primary::MODIFIER_AFBC, &layout);
   if (status != PANFROST_AFBC_PRIMARY_OK) {
      static unsigned layout_log = 0;
      if (SharedLogSlot(&layout_log)) {
         DebugPrintf("CreateResource #%u: AFBC layout failed: %ux%u fmt %s "
                     "modifier 0x%llx: %s (falls back to linear)\n",
                     layout_log, templat->width0, templat->height0,
                     util_format_name(templat->format),
                     (unsigned long long)d3d10umd_afbc_primary::MODIFIER_AFBC,
                     AfbcLayoutStatusName(status));
      }
      return;
   }

   plan->wanted = true;
   plan->pitch = layout.wsi_row_pitch_B;
   plan->size = layout.total_size_B;
   plan->header_size = layout.header_size_B;
   plan->body_offset = layout.body_offset_B;
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateSharedResource --
 *
 *    共享、呈现与主表面资源不走设备分配，前端自己经 pfnAllocateCb 建分配：
 *    hResource 取 hRTResource（运行时据此把分配挂到共享资源上），带两级私有
 *    数据——资源级 RKG_SURF_PRIV（表面描述，OpenResource 时运行时原样还给打开
 *    方）与分配级 RKG_ALLOC_PRIV2（内核驱动只认这一份）。分配的分类、Primary
 *    位、VidPnSourceId 与私有标志由调用方用 UmdPolicy.h 的 SharedAllocPlanFor
 *    算好传进来。
 *    行距与大小：AFBC 资源取 panfrost 的布局函数（AfbcPrimaryPlanFor 已算好）；
 *    线性资源取 panfrost_wddm_shared_linear_layout：单 mip、单层的第 0 级行距是
 *    一行块的字节数向上取整到 256 B、行数按块行（块压缩格式一行块覆盖 4 个像素
 *    行）——内核的显示路径按这个对齐核对扫描缓冲的行距（driver/dispout_calc.c 的
 *    RkgDispCalcPrimaryPitch），共享表面的核对按"行距 × 行数不超过分配大小"
 *    （driver/surfdesc.h 的 RkgSurfValidate）；多 mip、多层取 panfrost 线性隐式
 *    布局的总大小与第 0 级行距。
 *    拿到分配句柄后经 winsys_handle（WDDM_ALLOCATION 型）交 resource_from_handle
 *    自有导入（wddm_owned = 1，带 hRTResource）。
 *    out_primary 交回分配实际是否置了 Flags.Primary（调用方据此决定能否填
 *    WrittenPrimaries）。
 *
 * ----------------------------------------------------------------------
 */

static struct pipe_resource *
CreateSharedResource(Device *pDevice,                                        // IN
                     const D3D10DDIARG_CREATERESOURCE *pCreateResource,      // IN
                     D3D10DDI_HRTRESOURCE hRTResource,                       // IN
                     const struct pipe_resource *templat,                    // IN
                     const AfbcPrimaryPlan *afbc_plan,                       // IN
                     const d3d10umd_policy::SharedAllocPlan *share,          // IN
                     UINT *out_hAllocation,                                  // OUT
                     bool *out_cpu_invisible,                                // OUT
                     bool *out_primary)                                      // OUT
{
   struct pipe_screen *screen = pDevice->screen;
   RKG_SURF_PRIV surf;
   RKG_ALLOC_PRIV2 priv2;
   D3DDDI_ALLOCATIONINFO2 ai;
   D3DDDICB_ALLOCATE alloc;
   struct winsys_handle wh;
   UINT pitch;
   uint64_t size;
   HRESULT hr;

   const unsigned bpp = util_format_get_blocksize(templat->format);
   const DXGI_DDI_PRIMARY_DESC *primary_desc_for_shape = pCreateResource->pPrimaryDesc;
   const bool stereo_primary =
      d3d10umd_stereo_primary::ShapeFor(
         primary_desc_for_shape != NULL,
         primary_desc_for_shape ? primary_desc_for_shape->Flags : 0u,
         templat->array_size, templat->last_level + 1, templat->nr_samples) ==
      d3d10umd_stereo_primary::SHAPE_OK;
   uint32_t stereo_right_offset = 0;

   if (afbc_plan->wanted) {
      pitch = afbc_plan->pitch;
      size = afbc_plan->size;
   } else {
      /* 布局是纯函数（只看 arch、format、modifier、尺寸与对齐值），多 mip、多层
       * 的打开方在 resource_from_handle 里按同一模板重算，两个进程得到同一布局；
       * 单 mip、单层的打开方按私有数据里的行距走显式布局。 */
      uint32_t stride0 = 0;
      uint64_t total = 0;

      if (!panfrost_wddm_shared_linear_layout(screen, templat->format,
                                              templat->width0, templat->height0,
                                              templat->last_level,
                                              templat->array_size,
                                              PAN_WDDM_DISPLAY_PITCH_ALIGN,
                                              &stride0, &total)) {
         static unsigned layout_fail_log = 0;
         if (SharedLogSlot(&layout_fail_log)) {
            DebugPrintf("CreateSharedResource #%u: linear layout failed "
                        "%ux%u mips %u array %u bpp %u\n", layout_fail_log,
                        templat->width0, templat->height0,
                        templat->last_level + 1, templat->array_size, bpp);
         }
         return NULL;
      }
      pitch = stride0;
      size = total;
      if (stereo_primary) {
         d3d10umd_stereo_primary::LayoutStatus stereo_layout_status;
         const d3d10umd_stereo_primary::Layout stereo_layout =
            d3d10umd_stereo_primary::LayoutFor(templat->width0, templat->height0,
                                               pitch, &stereo_layout_status);
         if (stereo_layout_status != d3d10umd_stereo_primary::LAYOUT_OK) {
            static unsigned stereo_layout_fail_log = 0;
            if (SharedLogSlot(&stereo_layout_fail_log)) {
               DebugPrintf("CreateSharedResource #%u: stereo primary layout rejected "
                           "%ux%u pitch %u: %s\n", stereo_layout_fail_log,
                           templat->width0, templat->height0, pitch,
                           d3d10umd_stereo_primary::LayoutStatusName(stereo_layout_status));
            }
            return NULL;
         }
         stereo_right_offset = stereo_layout.right_offset;
         size = stereo_layout.allocation_size;
      }
   }

   d3d10umd_stereo_primary::FillSurfPrivBase(
      &surf, templat->width0, templat->height0, pitch,
      (unsigned)pCreateResource->Format, pCreateResource->BindFlags,
      pCreateResource->MiscFlags, pCreateResource->MipLevels,
      pCreateResource->ArraySize,
      d3d10umd_afbc_primary::SampleCountFor(
         pCreateResource->SampleDesc.Count),   /* 0（未指定）按单采样写 1 */
      afbc_plan->wanted ? d3d10umd_afbc_primary::MODIFIER_AFBC
                        : DRM_FORMAT_MOD_LINEAR);
   if (stereo_primary) {
      /* 立体只改 Flags / ArraySize / RightOffset 三项；其余字段保持现有主表面
       * 的填法。非立体路径这三项仍是 0 / 原 ArraySize / 0，逐字不变。 */
      d3d10umd_stereo_primary::Layout fill_layout = {
         (uint64_t)pitch * templat->height0, stereo_right_offset, size
      };
      d3d10umd_stereo_primary::FillSurfPriv(&surf, fill_layout);
   }

   memset(&priv2, 0, sizeof priv2);
   priv2.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   priv2.Base.Version = RKG_ALLOC_PRIV_VERSION_2;
   priv2.Base.Flags = share->priv_flags;
   priv2.Size = size;
   priv2.Alignment = 0;    /* 0 = 4 KiB */

   memset(&ai, 0, sizeof ai);
   if (share->primary) {
      ai.Flags.Primary = 1;
      ai.VidPnSourceId = share->vidpn_source_id;
   }
   if (stereo_primary) {
      /* 立体主表面仍是一个分配；两个视图是这个分配里的两层。 */
      ai.Flags.Primary = 1;
      ai.Flags.Stereo = 1;
      ai.VidPnSourceId = share->vidpn_source_id;
   }
   ai.pPrivateDriverData = &priv2;
   ai.PrivateDriverDataSize = sizeof priv2;

   const DXGI_DDI_PRIMARY_DESC *pd = pCreateResource->pPrimaryDesc;
   if (share->source_id_replaced) {
      /* 描述源号无效被换掉的首次原因行（对象、字段与取值） */
      static unsigned bad_src_log = 0;
      if (SharedLogSlot(&bad_src_log)) {
         DebugPrintf("CreateSharedResource #%u: pPrimaryDesc VidPnSourceId=%u is not a "
                     "valid source id, allocation VidPnSourceId set to %u "
                     "(dxgkrnl requires a Primary allocation's source id below the "
                     "device's VidPn source count)\n",
                     bad_src_log, pd ? pd->VidPnSourceId : 0u, ai.VidPnSourceId);
      }
   }

   /* 显示候选按普通共享建的行（格式不能扫描）：私有标志 0、内核放段 1；alloc2
    * 的 Primary 与 VidPnSourceId 一并写出——系统检查的就是这两个字段。 */
   if (share->cls == d3d10umd_policy::SHARED_ALLOC_PLAIN && share->display_candidate) {
      static unsigned displayable_plain_log = 0;
      if (SharedLogSlot(&displayable_plain_log)) {
         DebugPrintf("CreateSharedResource #%u: displayable candidate built as plain "
                     "shared: %ux%u dxgi fmt %u misc 0x%x bind 0x%x scanout=no "
                     "(alloc priv flags 0x%x, kernel places segment 1; alloc2 Primary=%u "
                     "VidPnSourceId=%u, pPrimaryDesc %s Flags=0x%x DriverFlags=0x%x)\n",
                     displayable_plain_log,
                     templat->width0, templat->height0,
                     (unsigned)pCreateResource->Format,
                     pCreateResource->MiscFlags, pCreateResource->BindFlags,
                     (unsigned)priv2.Base.Flags, (unsigned)ai.Flags.Primary,
                     ai.VidPnSourceId, pd ? "present" : "null",
                     pd ? pd->Flags : 0u, pd ? pd->DriverFlags : 0u);
      }
   }

   memset(&alloc, 0, sizeof alloc);
   alloc.pPrivateDriverData = &surf;
   alloc.PrivateDriverDataSize = sizeof surf;
   alloc.hResource = (HANDLE)hRTResource.handle;
   alloc.NumAllocations = 1;   /* 按资源销毁 = 1 资源 1 分配 */
   alloc.pAllocationInfo2 = &ai;

   hr = pDevice->KTCallbacks.pfnAllocateCb(pDevice->hDevice, &alloc);
   if (FAILED(hr) || !ai.hAllocation) {
      static unsigned alloc_fail_log = 0;
      if (SharedLogSlot(&alloc_fail_log)) {
         /* 失败时把这次传给 pfnAllocateCb 的关键值都写出来（0x80070057 = 系统
          * 对建分配回滚后的 E_INVALIDARG）。 */
         DebugPrintf("CreateSharedResource #%u: pfnAllocateCb failed hr=0x%08lx "
                     "(%ux%u pitch %u size %llu)\n", alloc_fail_log,
                     (unsigned long)hr, templat->width0, templat->height0, pitch,
                     (unsigned long long)size);
         DebugPrintf("CreateSharedResource #%u: alloc2 Flags=0x%x VidPnSourceId=%u "
                     "priv flags 0x%x class %s; pPrimaryDesc %s Flags=0x%x "
                     "VidPnSourceId=%u DriverFlags=0x%x\n", alloc_fail_log,
                     ai.Flags.Value, ai.VidPnSourceId, (unsigned)priv2.Base.Flags,
                     d3d10umd_policy::SharedAllocClassName(share->cls),
                     pd ? "present" : "null",
                     pd ? pd->Flags : 0u, pd ? pd->VidPnSourceId : 0u,
                     pd ? pd->DriverFlags : 0u);
      }
      return NULL;
   }

   memset(&wh, 0, sizeof wh);
   wh.type = WINSYS_HANDLE_TYPE_WDDM_ALLOCATION;
   wh.handle = (void *)(uintptr_t)ai.hAllocation;
   wh.stride = pitch;
   wh.size = size;
   wh.modifier = surf.Modifier;
   wh.array_stride = stereo_right_offset;
   wh.wddm_owned = 1;
   wh.wddm_hrt_resource = hRTResource.handle;
   /* 只能放在扫描段的分配（可显示与不可 CPU 访问两位都带，或带主表面位）：
    * 自有导入之后若被改为借来（导入的 BO 交还调用方），驻留管理按这个标志取
    * 固定 1 s 宽限期。 */
   wh.wddm_scanout_only =
      d3d10umd_policy::AllocPrivScanoutOnly(priv2.Base.Flags);

   /* CPU 映射不了的分配（私有标志带 F_NO_CPU_VISIBLE 或 F_SCANOUT，内核不报
    * CpuVisible，D3DKMTLock2 返回 0xC000000D）在模开发板置
    * PIPE_RESOURCE_FLAG_UNMAPPABLE：驱动据此不直接映射这块 BO，映射、初始数据与
    * UpdateSubresource 都经暂存资源 [参考: src/gallium/include/pipe/p_defines.h 的
    * PIPE_RESOURCE_FLAG_UNMAPPABLE，"implies staging transfers"]。 */
   const bool cpu_invisible = d3d10umd_policy::AllocPrivCpuInvisible(priv2.Base.Flags);
   struct pipe_resource import_templ = *templat;
   if (cpu_invisible)
      import_templ.flags |= PIPE_RESOURCE_FLAG_UNMAPPABLE;
   struct pipe_resource *pres =
      screen->resource_from_handle(screen, &import_templ, &wh, PIPE_USAGE_DEFAULT);
   if (!pres) {
      static unsigned import_fail_log = 0;
      if (SharedLogSlot(&import_fail_log)) {
         DebugPrintf("CreateSharedResource #%u: resource_from_handle failed "
                     "(hAllocation=0x%x)\n", import_fail_log, ai.hAllocation);
      }
      /* 收干净刚建的分配：按资源销毁（hResource 非 NULL 时运行时忽略
       * NumAllocations/HandleList，learn D3DDDICB_DEALLOCATE2）；Flags 0
       * 同 kmod 口径。CreateResource 失败后运行时不会调 DestroyResource。 */
      D3DDDICB_DEALLOCATE2 d2;
      memset(&d2, 0, sizeof d2);
      d2.hResource = (HANDLE)hRTResource.handle;
      hr = pDevice->KTCallbacks.pfnDeallocate2Cb(pDevice->hDevice, &d2);
      if (FAILED(hr)) {
         DebugPrintf("CreateSharedResource: cleanup Deallocate2 hr=0x%08lx\n",
                     (unsigned long)hr);
      }
      return NULL;
   }

   static unsigned ok_log = 0;
   if (SharedLogSlot(&ok_log)) {
      /* 单 mip、单层保持原行原文（dwm 的行照旧）；多 mip、多层级在中间补
       * mips/array 两个数，前缀不变 */
      if (templat->last_level > 0 || templat->array_size > 1) {
         DebugPrintf("CreateSharedResource #%u: %ux%u mips %u array %u pitch %u "
                     "size %llu hAllocation=0x%x hRTResource=%p\n", ok_log,
                     templat->width0, templat->height0,
                     templat->last_level + 1, templat->array_size, pitch,
                     (unsigned long long)size, ai.hAllocation, hRTResource.handle);
      } else {
         DebugPrintf("CreateSharedResource #%u: %ux%u pitch %u size %llu "
                     "hAllocation=0x%x hRTResource=%p\n", ok_log,
                     templat->width0, templat->height0, pitch,
                     (unsigned long long)size, ai.hAllocation, hRTResource.handle);
      }
   }
   if (afbc_plan->wanted) {
      /* 每建一个 AFBC 资源一行（尺寸、格式、修饰符、长度），同类之后
       * 按 SharedLogSlot 计数。开发板判"AFBC 资源的建立行"看这一行。 */
      static unsigned afbc_log = 0;
      if (SharedLogSlot(&afbc_log)) {
         DebugPrintf("CreateSharedResource #%u: AFBC primary %ux%u dxgi fmt %u "
                     "modifier 0x%llx pitch %u header %u body %u size %llu "
                     "hAllocation=0x%x\n", afbc_log,
                     templat->width0, templat->height0,
                     (unsigned)pCreateResource->Format,
                     (unsigned long long)d3d10umd_afbc_primary::MODIFIER_AFBC,
                     pitch, afbc_plan->header_size, afbc_plan->body_offset,
                     (unsigned long long)size, ai.hAllocation);
      }
   }
   if (share->cls == d3d10umd_policy::SHARED_ALLOC_PRIMARY) {
      static unsigned primary_log = 0;
      if (SharedLogSlot(&primary_log)) {
         DebugPrintf("CreateSharedResource #%u: scanout primary src %u %ux%u "
                     "hAllocation=0x%x\n", primary_log,
                     pCreateResource->pPrimaryDesc->VidPnSourceId,
                     templat->width0, templat->height0, ai.hAllocation);
      }
   } else if (share->cls == d3d10umd_policy::SHARED_ALLOC_DISPLAYABLE) {
      /* 共享的显示候选（翻页模型与合成交换链的缓冲）的行：私有标志、请求的
       * MiscFlags 与 BindFlags、传给 pfnAllocateCb 的 Flags 与 VidPnSourceId、
       * 主表面描述的 Flags。开发板判"应用缓冲进不进第 2 段"看这一行。 */
      static unsigned dflip_log = 0;
      if (SharedLogSlot(&dflip_log)) {
         DebugPrintf("CreateSharedResource #%u: displayable surface, flags 0x%x "
                     "%ux%u pitch %u hAllocation=0x%x; Misc=0x%x Bind=0x%x, "
                     "alloc2 Flags=0x%x VidPnSourceId=%u, "
                     "pPrimaryDesc %s Flags=0x%x\n", dflip_log,
                     (unsigned)priv2.Base.Flags, templat->width0,
                     templat->height0, pitch, ai.hAllocation,
                     pCreateResource->MiscFlags, pCreateResource->BindFlags,
                     ai.Flags.Value, ai.VidPnSourceId,
                     pCreateResource->pPrimaryDesc ? "present" : "null",
                     pCreateResource->pPrimaryDesc ? pCreateResource->pPrimaryDesc->Flags : 0u);
      }
   }
   /* 本进程建的分配：登记一次创建方引用（见上面 own_handles 那一段）。
    * 同一进程再打开这个句柄时，打开一侧靠它认出"是本进程建的"。 */
   OwnHandlesAdd(ai.hAllocation, true);

   *out_hAllocation = ai.hAllocation;   /* _Present(Flip) 的 hSrcAllocation */
   *out_cpu_invisible = cpu_invisible;
   *out_primary = ai.Flags.Primary != 0;   /* WrittenPrimaries 的判据（UmdPolicy.h） */
   return pres;
}

/*
 * ----------------------------------------------------------------------
 *
 * ResourceCreatePresentResolve --
 *
 *    呈现用的线性中转分配：多采样的 BitBlt 模型后备缓冲不能直接交给内核的
 *    Blt 类呈现（拷贝程序按线性内存读源，多采样分配的样本交错），这份分配是
 *    解析之后的落点。建法与 CreateSharedResource 的线性一档相同，两处区别：
 *    它是设备分配（pfnAllocateCb 的 hResource 为空，不属于任何运行时资源，
 *    运行时不知道它），以及固定的形状（单级单层单采样、线性、行距 256 字节
 *    对齐）。表面描述经 CREATEALLOCATION 级的私有数据交下，内核的 RkgAllocNoteSurf
 *    按它以 RKG_SURF_PRIV 魔数开头的这一份记下宽高、行距与格式——D3D12 用户态
 *    驱动的 Blt 呈现中转资源走同一条口子。使用方见 DxgiFns.cpp 的 PresentResolve。
 *
 * ----------------------------------------------------------------------
 */
struct pipe_resource *
ResourceCreatePresentResolve(Device *pDevice, unsigned width, unsigned height,
                             enum pipe_format format, unsigned dxgi_format,
                             uint32_t *out_allocation, const char **why)
{
   struct pipe_screen *screen = pDevice->screen;
   RKG_SURF_PRIV surf;
   RKG_ALLOC_PRIV2 priv2;
   D3DDDI_ALLOCATIONINFO2 ai;
   D3DDDICB_ALLOCATE alloc;
   struct winsys_handle wh;
   struct pipe_resource templat;
   struct pipe_resource *pres;
   uint32_t pitch = 0;
   uint64_t size = 0;
   HRESULT hr;

   *out_allocation = 0;
   *why = NULL;

   if (screen == NULL || screen->resource_from_handle == NULL) {
      *why = "no panfrost screen to import the staging allocation on";
      return NULL;
   }
   if (!pDevice->KTCallbacks.pfnAllocateCb ||
       !pDevice->KTCallbacks.pfnDeallocate2Cb) {
      *why = "the runtime did not give Allocate and Deallocate2 callbacks";
      return NULL;
   }
   if (width == 0 || height == 0) {
      *why = "the source back buffer has a zero extent";
      return NULL;
   }

   /* 行距按内核显示路径的对齐值（PAN_WDDM_DISPLAY_PITCH_ALIGN）向上取整，
    * 与共享的线性一档同一份布局函数：内核的 RkgSurfValidate 按同一口径核。 */
   if (!panfrost_wddm_shared_linear_layout(screen, format, width, height, 0, 1,
                                           PAN_WDDM_DISPLAY_PITCH_ALIGN,
                                           &pitch, &size)) {
      *why = "no linear layout for this format and extent";
      return NULL;
   }

   d3d10umd_stereo_primary::FillSurfPrivBase(
      &surf, width, height, pitch, dxgi_format, 0u /* BindFlags：不是任何应用的
                                                     绑定 */,
      0u /* MiscFlags：不是共享、不是主表面 */, 1u /* MipLevels */,
      1u /* ArraySize */, 1u /* SampleCount */, DRM_FORMAT_MOD_LINEAR);

   memset(&priv2, 0, sizeof priv2);
   priv2.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   priv2.Base.Version = RKG_ALLOC_PRIV_VERSION_2;
   priv2.Base.Flags = 0;   /* 普通 UMD 分配：不扫描、CPU 可访问、不进扫描段 */
   priv2.Size = size;
   priv2.Alignment = 0;    /* 0 = 4 KiB */

   memset(&ai, 0, sizeof ai);
   ai.pPrivateDriverData = &priv2;
   ai.PrivateDriverDataSize = sizeof priv2;

   memset(&alloc, 0, sizeof alloc);
   alloc.pPrivateDriverData = &surf;
   alloc.PrivateDriverDataSize = sizeof surf;
   alloc.hResource = NULL;   /* 设备分配：不属于任何运行时资源 */
   alloc.NumAllocations = 1;
   alloc.pAllocationInfo2 = &ai;

   hr = pDevice->KTCallbacks.pfnAllocateCb(pDevice->hDevice, &alloc);
   if (FAILED(hr) || !ai.hAllocation) {
      *why = "pfnAllocateCb refused the staging allocation";
      return NULL;
   }

   memset(&templat, 0, sizeof templat);
   templat.target = PIPE_TEXTURE_2D;
   templat.format = format;
   templat.width0 = width;
   templat.height0 = height;
   templat.depth0 = 1;
   templat.array_size = 1;
   templat.last_level = 0;
   templat.nr_samples = 1;
   /* 只作 GPU 的解析落点，之后由内核按分配读：渲染目标一位足够 */
   templat.bind = PIPE_BIND_RENDER_TARGET;

   memset(&wh, 0, sizeof wh);
   wh.type = WINSYS_HANDLE_TYPE_WDDM_ALLOCATION;
   wh.handle = (void *)(uintptr_t)ai.hAllocation;
   wh.stride = pitch;
   wh.size = size;
   wh.modifier = DRM_FORMAT_MOD_LINEAR;
   wh.wddm_owned = 1;
   wh.wddm_hrt_resource = NULL;   /* 没有运行时资源句柄，按分配句柄销毁 */

   pres = screen->resource_from_handle(screen, &templat, &wh, PIPE_USAGE_DEFAULT);
   if (pres == NULL) {
      *why = "resource_from_handle refused the staging allocation";
      D3DDDICB_DEALLOCATE2 d2;
      memset(&d2, 0, sizeof d2);
      d2.NumAllocations = 1;
      d2.HandleList = &ai.hAllocation;
      hr = pDevice->KTCallbacks.pfnDeallocate2Cb(pDevice->hDevice, &d2);
      if (FAILED(hr)) {
         DebugPrintf("ResourceCreatePresentResolve: cleanup Deallocate2 hr=0x%08lx "
                     "(hAllocation=0x%x)\n", (unsigned long)hr, ai.hAllocation);
      }
      return NULL;
   }

   *out_allocation = ai.hAllocation;
   return pres;
}

/*
 * ----------------------------------------------------------------------
 *
 * CreateResource --
 *
 *    The CreateResource function creates a resource.
 *
 * ----------------------------------------------------------------------
 */

static void
CreateResourceWithLayout(D3D10DDI_HDEVICE hDevice,
                         __in const D3D10DDIARG_CREATERESOURCE *pCreateResource,
                         D3D10DDI_HRESOURCE hResource,
                         D3D10DDI_HRTRESOURCE hRTResource,
                         unsigned texture_layout,
                         const D3D11DDIARG_CREATERESOURCE *pCreate11);

void APIENTRY
CreateResource(D3D10DDI_HDEVICE hDevice,                                // IN
               __in const D3D10DDIARG_CREATERESOURCE *pCreateResource,  // IN
               D3D10DDI_HRESOURCE hResource,                            // IN
               D3D10DDI_HRTRESOURCE hRTResource)                        // IN
{
   CreateResourceWithLayout(hDevice, pCreateResource, hResource, hRTResource,
                            d3d10umd_policy::DDI_TL_NOT_PRESENT, NULL);
}

/* 建资源失败时收回已建的部分：运行时在 CreateResource 失败后不调 DestroyResource
 * （rk3588gpu-win/docs/d3d-umd/resources/shared-resources/design.md 的"失败处理"），所以这里
 * 按 DestroyResource 的次序放掉映射记录与 pipe 资源。共享路径的分配随自有 BO 的
 * 最后一次放按 hRTResource 发 Deallocate2，放之前先 flush，让放发生在本函数返回
 * 之前（同 DestroyResource）。 */
static void
CreateResourceRollback(Device *pDevice, Resource *pResource)
{
   free(pResource->transfers);
   pResource->transfers = NULL;
   pResource->NumSubResources = 0;
   if (pResource->resource) {
      if (pResource->shared)
         pDevice->pipe->flush(pDevice->pipe, NULL, 0);
      SetAllocationOwner(pDevice, pResource->resource, 0);
      pipe_resource_reference(&pResource->resource, NULL);
   }
   /* 建资源失败时这块分配跟着放掉，本进程的句柄引用也撤掉（不放会留下一条永不
    * 释放的引用，同句柄再建时被误判成"创建方还有别的引用"）。 */
   OwnHandlesDrop(pResource->hAllocation, pResource->hRTResource != NULL);
   pResource->shared = false;
   pResource->hAllocation = 0;
   pResource->hRTResource = NULL;
}

/* 建资源的公共实现。texture_layout 是 D3DWDDM2_0DDI_TEXTURE_LAYOUT 的取值；接口
 * 低于 2.0 时结构里没有这个字段，调用方传 DDI_TL_NOT_PRESENT，不按布局分流。2.0
 * 起的入口传运行时送的值。pCreate11 是 11.x 入口
 * 的原结构（视频格式资源要读其中的 DecoderBufferType），10.x 入口传 NULL。 */
static void
CreateResourceWithLayout(D3D10DDI_HDEVICE hDevice,                                // IN
                         __in const D3D10DDIARG_CREATERESOURCE *pCreateResource,  // IN
                         D3D10DDI_HRESOURCE hResource,                            // IN
                         D3D10DDI_HRTRESOURCE hRTResource,                        // IN
                         unsigned texture_layout,                                 // IN
                         const D3D11DDIARG_CREATERESOURCE *pCreate11)             // IN
{
   LOG_ENTRYPOINT();

   DeviceNoteObjectCreated(CastDevice(hDevice));   /* 见 DestroyDevice */

   /* 共享诊断：verbose 日志开启时逐个打印建资源字段（一次十几行、不限频）；
    * 缺省口径下由下面限频的 "CreateResource present/primary #n" 与
    * CreateSharedResource 行代替。 */
   if (d3d10umd_log_verbose() &&
       ((pCreateResource->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) ||
        (pCreateResource->pPrimaryDesc &&
         pCreateResource->pPrimaryDesc->DriverFlags & DXGI_DDI_PRIMARY_OPTIONAL))) {

      DebugPrintf("%s(%dx%dx%d hResource=%p)\n",
	       __func__,
	       pCreateResource->pMipInfoList[0].TexelWidth,
	       pCreateResource->pMipInfoList[0].TexelHeight,
	       pCreateResource->pMipInfoList[0].TexelDepth,
	       hResource.pDrvPrivate);
      DebugPrintf("  ResourceDimension = %u\n",
	       pCreateResource->ResourceDimension);
      DebugPrintf("  Usage = %u\n",
	       pCreateResource->Usage);
      DebugPrintf("  BindFlags = 0x%x\n",
	       pCreateResource->BindFlags);
      DebugPrintf("  MapFlags = 0x%x\n",
	       pCreateResource->MapFlags);
      DebugPrintf("  MiscFlags = 0x%x\n",
	       pCreateResource->MiscFlags);
      DebugPrintf("  Format = %s\n",
	       FormatToName(pCreateResource->Format));
      DebugPrintf("  SampleDesc.Count = %u\n", pCreateResource->SampleDesc.Count);
      DebugPrintf("  SampleDesc.Quality = %u\n", pCreateResource->SampleDesc.Quality);
      DebugPrintf("  MipLevels = %u\n", pCreateResource->MipLevels);
      DebugPrintf("  ArraySize = %u\n", pCreateResource->ArraySize);
      DebugPrintf("  pPrimaryDesc = %p\n", pCreateResource->pPrimaryDesc);
      if (pCreateResource->pPrimaryDesc) {
	 DebugPrintf("    Flags = 0x%x\n",
		  pCreateResource->pPrimaryDesc->Flags);
	 DebugPrintf("    VidPnSourceId = %u\n", pCreateResource->pPrimaryDesc->VidPnSourceId);
	 DebugPrintf("    ModeDesc.Width = %u\n", pCreateResource->pPrimaryDesc->ModeDesc.Width);
	 DebugPrintf("    ModeDesc.Height = %u\n", pCreateResource->pPrimaryDesc->ModeDesc.Height);
	 DebugPrintf("    ModeDesc.Format = %u)\n",
		  pCreateResource->pPrimaryDesc->ModeDesc.Format);
	 DebugPrintf("    ModeDesc.RefreshRate.Numerator = %u\n", pCreateResource->pPrimaryDesc->ModeDesc.RefreshRate.Numerator);
	 DebugPrintf("    ModeDesc.RefreshRate.Denominator = %u\n", pCreateResource->pPrimaryDesc->ModeDesc.RefreshRate.Denominator);
	 DebugPrintf("    ModeDesc.ScanlineOrdering = %u\n",
		  pCreateResource->pPrimaryDesc->ModeDesc.ScanlineOrdering);
	 DebugPrintf("    ModeDesc.Rotation = %u\n",
		  pCreateResource->pPrimaryDesc->ModeDesc.Rotation);
	 DebugPrintf("    ModeDesc.Scaling = %u\n",
		  pCreateResource->pPrimaryDesc->ModeDesc.Scaling);
	 DebugPrintf("    DriverFlags = 0x%x\n",
		  pCreateResource->pPrimaryDesc->DriverFlags);
      }

   }

   /* 观测：pPrimaryDesc 非空或 BIND_PRESENT 的建资源
    * 记一行（格式 / 宽高 / MiscFlags / BindFlags）；dwm 建共享 RT 会高频走这里，
    * 限频：前 3 条全打，之后每 60 条一条。 */
   if (pCreateResource->pPrimaryDesc ||
       (pCreateResource->BindFlags & D3D10_DDI_BIND_PRESENT)) {
      static unsigned present_create_count = 0;
      if (d3d10umd_log_slot(&present_create_count)) {
         DebugPrintf("CreateResource present/primary #%u: %s %ux%ux%d MiscFlags=0x%x "
                     "BindFlags=0x%x MipLevels=%u ArraySize=%u samples=%u "
                     "pPrimaryDesc=%p\n",
                     present_create_count, FormatToName(pCreateResource->Format),
                     pCreateResource->pMipInfoList[0].TexelWidth,
                     pCreateResource->pMipInfoList[0].TexelHeight,
                     pCreateResource->pMipInfoList[0].TexelDepth,
                     pCreateResource->MiscFlags, pCreateResource->BindFlags,
                     pCreateResource->MipLevels, pCreateResource->ArraySize,
                     pCreateResource->SampleDesc.Count, pCreateResource->pPrimaryDesc);
      }
   }

   /* 10.x 表直接调本入口（回退开关 rk_umd_fl100.txt 的 10.0 /
    * 10.1 设备，以及 11.x 转 10 结构的调用），同一道 SharedRejectFor 判定在这里
    * 再过一遍（11.x 调用已在 CreateResource11 拦下，不会到这里）。命中交
    * E_OUTOFMEMORY 并写一行原因，不退回设备分配。判定只看带共享标志
    * 的请求，不带共享标志的资源行为不变。放在格式翻译之前：YUV 格式不然会先被
    * 下面的未映射格式检查按 E_OUTOFMEMORY 拒。 */
   if (SharedRejectCheck(hDevice, "CreateResource",
                         SharedRejectInputOf(pCreateResource),
                         hResource.pDrvPrivate))
      return;

   /* 四种视频格式（NV12、P010、YUY2、AYUV）与带 BIND_DECODER 的解码缓冲在这里
    * 分流到 VideoResource.cpp（一次 pfnAllocateCb 建整份分配、按布局导入平面
    * 别名、初始数据按平面写入），10.x 与 11.x 入口共用这一处。VideoResourceCreate
    * 收 11.x 结构：10.x 入口按同名字段转一份，10.x 结构没有的字段
    * （ByteStride、DecoderBufferType 等）为 0。FormatTranslate 对这四种格式回
    * PIPE_FORMAT_NONE，不经这里的建法无法创建它们。 */
   if (vfmtGetInfo((unsigned)pCreateResource->Format) ||
       (pCreateResource->BindFlags & d3d10umd_policy::DDI_BIND_DECODER)) {
      D3D11DDIARG_CREATERESOURCE create11;
      if (!pCreate11) {
         memset(&create11, 0, sizeof create11);
         create11.pMipInfoList = pCreateResource->pMipInfoList;
         create11.pInitialDataUP = pCreateResource->pInitialDataUP;
         create11.ResourceDimension = pCreateResource->ResourceDimension;
         create11.Usage = pCreateResource->Usage;
         create11.BindFlags = pCreateResource->BindFlags;
         create11.MapFlags = pCreateResource->MapFlags;
         create11.MiscFlags = pCreateResource->MiscFlags;
         create11.Format = pCreateResource->Format;
         create11.SampleDesc = pCreateResource->SampleDesc;
         create11.MipLevels = pCreateResource->MipLevels;
         create11.ArraySize = pCreateResource->ArraySize;
         create11.pPrimaryDesc = pCreateResource->pPrimaryDesc;
         pCreate11 = &create11;
      }
      VideoResourceCreate(hDevice, pCreate11, CastResource(hResource), hRTResource);
      return;
   }

   struct pipe_context *pipe = CastPipeContext(hDevice);
   struct pipe_screen *screen = pipe->screen;

   /* 默认纹理的布局。只对 2.0 起的入口有
    * 意义：texture_layout 是 DDI_TL_NOT_PRESENT 时（10.x / 11.x 接口的结构里
    * 没有这个字段）判定恒为 NONE，一个字段都不读。ROW_MAJOR 建线性布局；
    * UNDEFINED 带 CPU 访问标志照原路径建（映射走 panfrost 的暂存副本）；标准
    * 交错与设备相关布局返回 E_OUTOFMEMORY 并写原因（建资源入口只报这一个码）。
    * 带 CPU 访问标志的默认纹理只收不带绑定标志、不带 MISC 位、单采样的请求。 */
   const d3d10umd_policy::TextureLayoutVerdict layout_verdict =
      d3d10umd_policy::TextureLayoutVerdictFor(
         texture_layout, pCreateResource->Usage, pCreateResource->BindFlags,
         pCreateResource->MiscFlags, (unsigned)pCreateResource->ResourceDimension,
         pCreateResource->SampleDesc.Count, pCreateResource->MapFlags);

   if (layout_verdict != d3d10umd_policy::TEXTURE_LAYOUT_NONE &&
       layout_verdict != d3d10umd_policy::TEXTURE_LAYOUT_LINEAR &&
       layout_verdict != d3d10umd_policy::TEXTURE_LAYOUT_STAGING) {
      static unsigned layout_rej_log = 0;
      if (SharedLogSlot(&layout_rej_log)) {
         char why[160];
         d3d10umd_policy::TextureLayoutVerdictText(why, sizeof why, layout_verdict);
         DebugPrintf("CreateResource #%u: default texture layout rejected: "
                     "TextureLayout=%u Usage=%u BindFlags=0x%x MiscFlags=0x%x "
                     "MapFlags=0x%x dim=%u samples=%u hResource=%p: %s\n",
                     layout_rej_log, texture_layout, pCreateResource->Usage,
                     pCreateResource->BindFlags, pCreateResource->MiscFlags,
                     pCreateResource->MapFlags,
                     (unsigned)pCreateResource->ResourceDimension,
                     pCreateResource->SampleDesc.Count, hResource.pDrvPrivate, why);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   const bool linear_layout =
      layout_verdict == d3d10umd_policy::TEXTURE_LAYOUT_LINEAR;

   Resource *pResource = CastResource(hResource);
   Device *pDevice = CastDevice(hDevice);

   memset(pResource, 0, sizeof *pResource);

#if 0
   if (pCreateResource->pPrimaryDesc) {
      pCreateResource->pPrimaryDesc->DriverFlags = DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT;
      if (!(pCreateResource->pPrimaryDesc->DriverFlags & DXGI_DDI_PRIMARY_OPTIONAL)) {
         // http://msdn.microsoft.com/en-us/library/windows/hardware/ff568846.aspx
         SetError(hDevice, DXGI_DDI_ERR_UNSUPPORTED);
         return;
      }
   }
#endif

   pResource->Format = pCreateResource->Format;
   pResource->MipLevels = pCreateResource->MipLevels;
   pResource->MiscFlags = pCreateResource->MiscFlags;   /* _Present 认 flip 模型缓冲 */
   pResource->BindFlags = pCreateResource->BindFlags;

   struct pipe_resource templat;

   memset(&templat, 0, sizeof templat);

   templat.target     = translate_texture_target( pCreateResource->ResourceDimension,
                                                  pCreateResource->ArraySize );
   pResource->buffer = templat.target == PIPE_BUFFER;

   if (pCreateResource->Format == DXGI_FORMAT_UNKNOWN) {
      assert(pCreateResource->ResourceDimension == D3D10DDIRESOURCE_BUFFER);
      templat.format = PIPE_FORMAT_R8_UINT;
   } else {
      BOOL bindDepthStencil = !!(pCreateResource->BindFlags & D3D10_DDI_BIND_DEPTH_STENCIL);
      templat.format = FormatTranslate(pCreateResource->Format, bindDepthStencil);
      /* 未映射的格式在这里拒（口径同 OpenResource）。下面
       * is_format_supported 那道闸拦不住 PIPE_FORMAT_NONE：panfrost v9+ 把 NONE
       * 映成 Constant（pan_format.c 表首行，索引非 0），softpipe 对 NONE 也答 true，
       * 放过去就带着 NONE 进 resource_create。CheckFormatSupport 对这些格式返回 0，
       * 运行时按理不会拿来建资源，这里只是作为最后的处理。 */
      if (templat.format == PIPE_FORMAT_NONE) {
         static unsigned unmapped_log = 0;
         if (SharedLogSlot(&unmapped_log)) {
            DebugPrintf("CreateResource #%u: unmapped format %s (%u), rejected: "
                        "hResource=%p dim=%u bind=0x%x usage=%u\n",
                        unmapped_log, FormatToName(pCreateResource->Format),
                        (unsigned)pCreateResource->Format, hResource.pDrvPrivate,
                        (unsigned)pCreateResource->ResourceDimension,
                        pCreateResource->BindFlags, (unsigned)pCreateResource->Usage);
         }
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
   }

   templat.width0     = pCreateResource->pMipInfoList[0].TexelWidth;
   templat.height0    = pCreateResource->pMipInfoList[0].TexelHeight;
   templat.depth0     = pCreateResource->pMipInfoList[0].TexelDepth;
   templat.array_size = pCreateResource->ArraySize;
   templat.last_level = pCreateResource->MipLevels - 1;
   templat.nr_samples = pCreateResource->SampleDesc.Count;
   templat.nr_storage_samples = pCreateResource->SampleDesc.Count;
   templat.bind       = translate_resource_flags(pCreateResource->BindFlags,
                                                 pCreateResource->ResourceDimension);
   /* 间接参数缓冲（DRAWINDIRECT_ARGS）。10.x 的 MiscFlags
    * 没有这一位，行为不变；11.x 入口收下后转到这里，按 gallium 的约定报成
    * 间接参数缓冲（virtio-win-mesa 的 CreateResource11 同样加这一位）。 */
   if (pCreateResource->MiscFlags & d3d10umd_uav::DDI_MISC_DRAWINDIRECT_ARGS)
      templat.bind |= PIPE_BIND_COMMAND_ARGS_BUFFER;
   templat.usage      = translate_resource_usage(pCreateResource->Usage);

   /* 顶点缓冲的零尾巴：给顶点缓冲多建一段被映射的全零字节，越界的顶点取数读到
    * 0，满足 D3D11 的"越界取数返回 0"（功能规范 8.19.2），也不产生页错误。
    *
    * 为什么只靠描述符边界不够：Mali G610 的 IA 不按描述符大小判越界。本单的板上
    * 读数是 WebGL CTS 的 out-of-bounds-array-buffers 那一页：24 B 的属性缓冲、
    * stride 16、顶点号到 1199，越界 19176 B——一次落在映射过的内存上读到垃圾
    * （同一页判 fail，像素 32,223,0,255），一次打在未映射页上，内核记
    * "E vm: unhandled page fault ... core 0 (shader) ... access READ" 并杀掉组。
    * 口径、尾巴的字数与三档判定见 VbRobustPolicy.h。
    *
    * D3D 那一侧看到的字节数不变：字节数由 pMipInfoList[0].TexelWidth 决定，
    * 前端自己的映射、拷贝与上传都按 D3D 的字节数走，只有交给屏的 width0 带尾巴。
    * 平铺资源与平铺池不走这里（它们在前面各自返回）。 */
   unsigned vb_zero_tail = 0;
   /* 同时带无序访问位的缓冲不挂尾巴：那种缓冲的字节范围由视图（Uav.cpp 的
    * 首元素与字节偏移校验）决定，那些校验读的是资源的宽度——尾巴会让视图落到
    * 尾巴上，计算着色器一写，尾巴就不再是 0，越界取数的兜底静默失效。宁可这一
    * 种组合退回"按描述符边界"的老行为（并在下面记一行）。 */
   const bool vb_uav =
      pResource->buffer &&
      (pCreateResource->BindFlags & D3D11_DDI_BIND_UNORDERED_ACCESS);

   if (pResource->buffer && !vb_uav &&
       (pCreateResource->BindFlags & D3D10_DDI_BIND_VERTEX_BUFFER) &&
       templat.width0 != 0 &&
       templat.width0 <= 0xFFFFFFFFull - d3d10umd_vb::ZERO_TAIL_BYTES) {
      vb_zero_tail = d3d10umd_vb::ZERO_TAIL_BYTES;
      templat.width0 = d3d10umd_vb::DescriptorBytes(templat.width0, vb_zero_tail);
   } else if (vb_uav &&
              (pCreateResource->BindFlags & D3D10_DDI_BIND_VERTEX_BUFFER)) {
      static unsigned uav_vb_log = 0;
      if (d3d10umd_log_slot(&uav_vb_log)) {
         DebugPrintf("CreateResource #%u: vertex buffer without the %u B zero tail "
                     "because it also binds unordered access (writes would land in "
                     "the tail and break out-of-bounds vertex fetches reading 0), "
                     "hResource=%p bytes=%llu bind=0x%x\n",
                     uav_vb_log, (unsigned)d3d10umd_vb::ZERO_TAIL_BYTES,
                     hResource.pDrvPrivate,
                     (unsigned long long)pCreateResource->pMipInfoList[0].TexelWidth,
                     pCreateResource->BindFlags);
      }
   }

   /* 立体主表面的形状闸。pPrimaryDesc 带 DXGI_DDI_PRIMARY_STEREO 但层数不是 2
    * 是调用参数错误，按任务口径交 E_INVALIDARG；层数为 2 但 mip / 采样不是单层
    * 单采样时右视图偏移公式不适用，按无法创建布局交 E_OUTOFMEMORY。两种都先写
    * 对象、字段与取值，再返回。 */
   const DXGI_DDI_PRIMARY_DESC *stereo_pd = pCreateResource->pPrimaryDesc;
   const d3d10umd_stereo_primary::ShapeVerdict stereo_shape =
      d3d10umd_stereo_primary::ShapeFor(stereo_pd != NULL,
                                        stereo_pd ? stereo_pd->Flags : 0u,
                                        pCreateResource->ArraySize,
                                        pCreateResource->MipLevels,
                                        pCreateResource->SampleDesc.Count);
   if (stereo_shape == d3d10umd_stereo_primary::SHAPE_BAD_ARRAY_SIZE) {
      static unsigned stereo_array_log = 0;
      if (SharedLogSlot(&stereo_array_log)) {
         DebugPrintf("CreateResource #%u: stereo primary rejected: ArraySize=%u is "
                     "not 2: hResource=%p %ux%u format=%u MipLevels=%u samples=%u "
                     "pPrimaryDesc Flags=0x%x\n",
                     stereo_array_log, pCreateResource->ArraySize,
                     hResource.pDrvPrivate, templat.width0, templat.height0,
                     (unsigned)pCreateResource->Format, pCreateResource->MipLevels,
                     pCreateResource->SampleDesc.Count,
                     stereo_pd ? stereo_pd->Flags : 0u);
      }
      SetError(hDevice, E_INVALIDARG);
      return;
   }
   if (stereo_shape == d3d10umd_stereo_primary::SHAPE_BAD_MIP_LEVELS ||
       stereo_shape == d3d10umd_stereo_primary::SHAPE_BAD_SAMPLES) {
      static unsigned stereo_shape_log = 0;
      if (SharedLogSlot(&stereo_shape_log)) {
         DebugPrintf("CreateResource #%u: stereo primary layout unsupported: "
                     "hResource=%p %ux%u format=%u ArraySize=%u MipLevels=%u "
                     "samples=%u pPrimaryDesc Flags=0x%x: %s\n",
                     stereo_shape_log, hResource.pDrvPrivate, templat.width0,
                     templat.height0, (unsigned)pCreateResource->Format,
                     pCreateResource->ArraySize, pCreateResource->MipLevels,
                     pCreateResource->SampleDesc.Count,
                     stereo_pd ? stereo_pd->Flags : 0u,
                     d3d10umd_stereo_primary::ShapeVerdictName(stereo_shape));
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   /* 立体主表面强制线性。只能按 AFBC 扫描的格式（R10G10B10A2_UNORM）与其余
    * 线性不可扫描格式在这里整张拒掉：不能回写 NO_SCANOUT 后仍建出一个不可
    * 扫描的立体分配。 */
   if (stereo_shape == d3d10umd_stereo_primary::SHAPE_OK &&
       !d3d10umd_stereo_primary::LinearScanoutFormatOk(
          (unsigned)pCreateResource->Format)) {
      static unsigned stereo_format_log = 0;
      if (SharedLogSlot(&stereo_format_log)) {
         DebugPrintf("CreateResource #%u: stereo primary rejected: format %s (%u) "
                     "is not scanout-capable with the required linear layout: "
                     "hResource=%p %ux%u ArraySize=%u BindFlags=0x%x "
                     "pPrimaryDesc Flags=0x%x\n",
                     stereo_format_log, FormatToName(pCreateResource->Format),
                     (unsigned)pCreateResource->Format, hResource.pDrvPrivate,
                     templat.width0, templat.height0, pCreateResource->ArraySize,
                     pCreateResource->BindFlags,
                     stereo_pd ? stereo_pd->Flags : 0u);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   /* 走不走自建共享分配：MiscFlags 带 SHARED、BindFlags 带 BIND_PRESENT 或带
    * pPrimaryDesc 的资源，在硬件档、分配与释放回调齐全、形状过得了
    * SharedAllocShapeOk（二维、单采样、mip 1..15、层 1..2048）时走
    * CreateSharedResource；运行时要靠 hRTResource 上的 KMT 分配句柄共享资源与
    * 交帧（设备分配的资源没有句柄）。不满足时退回设备分配，资源本身可用、拿
    * 不到共享句柄。带共享标志但驱动做不到的组合在前面已按 DDI 交
    * DXGI_DDI_ERR_UNSUPPORTED（SharedRejectCheck）。只在这里求一次，AFBC 计划与建资源共用。 */
   bool shared_path = false;
   if ((pCreateResource->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) ||
       (pCreateResource->BindFlags & D3D10_DDI_BIND_PRESENT) ||
       pCreateResource->pPrimaryDesc) {
      if (pDevice->screen_cookie &&
          pDevice->KTCallbacks.pfnAllocateCb &&
          pDevice->KTCallbacks.pfnDeallocate2Cb &&
          d3d10umd_policy::SharedAllocShapeOk(templat.target,
                                              pCreateResource->MipLevels,
                                              pCreateResource->ArraySize,
                                              pCreateResource->SampleDesc.Count)) {
         shared_path = true;
      } else {
         static unsigned fallback_log = 0;
         if (SharedLogSlot(&fallback_log)) {
            DebugPrintf("CreateResource #%u: shared/primary falls back to device "
                        "alloc: hResource=%p dim=%u mip=%u array=%u samples=%u "
                        "MiscFlags=0x%x BindFlags=0x%x sw=%d alloc=%d free=%d\n",
                        fallback_log, hResource.pDrvPrivate,
                        pCreateResource->ResourceDimension,
                        pCreateResource->MipLevels,
                        pCreateResource->ArraySize,
                        pCreateResource->SampleDesc.Count,
                        pCreateResource->MiscFlags, pCreateResource->BindFlags,
                        pDevice->screen_cookie ? 0 : 1,
                        pDevice->KTCallbacks.pfnAllocateCb ? 1 : 0,
                        pDevice->KTCallbacks.pfnDeallocate2Cb ? 1 : 0);
         }
         /* 本驱动不为缓冲建自建共享分配：形状判据只收二维纹理，缓冲既没有
          * RKG_SURF_PRIV 头部也不写描述块，交不出句柄。反方向（D3D12 建的共享
          * 缓冲由这里打开）走 OpenResourceWithSharedDesc 的缓冲一路。 */
         if (templat.target == PIPE_BUFFER &&
             (pCreateResource->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED)) {
            static unsigned shared_buffer_log = 0;
            if (SharedLogSlot(&shared_buffer_log)) {
               DebugPrintf("CreateResource #%u: a buffer created here cannot be "
                           "shared, this frontend writes neither a head nor a "
                           "description block for one: MiscFlags=0x%x dim=%u "
                           "format=%u bind=0x%x mip=%u array=%u samples=%u "
                           "target=%u -> device alloc\n",
                           shared_buffer_log, pCreateResource->MiscFlags,
                           pCreateResource->ResourceDimension, pCreateResource->Format,
                           pCreateResource->BindFlags, pCreateResource->MipLevels,
                           pCreateResource->ArraySize,
                           pCreateResource->SampleDesc.Count,
                           (unsigned)templat.target);
            }
         }
      }
   }

   /* AFBC 主表面的建资源计划（开关关着时 wanted 恒假），再按它与运行时的字段
    * 求共享与主表面分配的分类（UmdPolicy.h 的 SharedAllocPlanFor）。分类在
    * 格式检查之前求：带主表面描述且格式不能扫描时要先在
    * DriverFlags 返回 NO_SCANOUT，再走格式检查的失败出口。 */
   AfbcPrimaryPlan afbc_plan;
   AfbcPrimaryPlanFor(pDevice, pCreateResource, &templat, shared_path, &afbc_plan);

   const DXGI_DDI_PRIMARY_DESC *primary_desc = pCreateResource->pPrimaryDesc;
   d3d10umd_policy::SharedAllocInput share_in;
   share_in.has_primary_desc = primary_desc != NULL;
   share_in.primary_flags = primary_desc ? primary_desc->Flags : 0u;
   share_in.primary_source_id = primary_desc ? primary_desc->VidPnSourceId : 0u;
   share_in.misc_flags = pCreateResource->MiscFlags;
   share_in.format = (unsigned)pCreateResource->Format;
   share_in.afbc = afbc_plan.wanted;
   const d3d10umd_policy::SharedAllocPlan share_plan =
      d3d10umd_policy::SharedAllocPlanFor(share_in);

   if (share_plan.no_scanout)
      pCreateResource->pPrimaryDesc->DriverFlags |= d3d10umd_policy::DDI_PRIMARY_NO_SCANOUT;

   /* 多重采样资源（只有 FL 10_1 设备报 MSAA）。Quality 不进模板：0 与
    * D3D10_1_DDIARG_STANDARD_MULTISAMPLE_PATTERN 都是 D3D 标准样式（= Mali 的样式）；
    * CENTER_MULTISAMPLE_PATTERN（全部采样在像素中心）Mali 的光栅化做不到，照标准样式建并
    * 记一行。 */
   if (pCreateResource->SampleDesc.Count > 1) {
      static unsigned ms_log = 0;
      if (SharedLogSlot(&ms_log)) {
         DebugPrintf("CreateResource #%u: multisampled %s %ux%u array=%u samples=%u "
                     "quality=0x%x BindFlags=0x%x%s\n", ms_log,
                     FormatToName(pCreateResource->Format),
                     pCreateResource->pMipInfoList[0].TexelWidth,
                     pCreateResource->pMipInfoList[0].TexelHeight,
                     pCreateResource->ArraySize, pCreateResource->SampleDesc.Count,
                     pCreateResource->SampleDesc.Quality, pCreateResource->BindFlags,
                     pCreateResource->SampleDesc.Quality == D3D10_1_DDIARG_CENTER_MULTISAMPLE_PATTERN
                        ? " (CENTER pattern asked, standard pattern used)" : "");
      }
   }

   if (templat.target != PIPE_BUFFER) {
      if (!screen->is_format_supported(screen,
                                       templat.format,
                                       templat.target,
                                       templat.nr_samples,
                                       templat.nr_storage_samples,
                                       templat.bind)) {
         static unsigned unsupported_log = 0;
         if (SharedLogSlot(&unsupported_log)) {
            DebugPrintf("CreateResource #%u: screen->is_format_supported rejected "
                        "hResource=%p target=%u format=%s (DXGI %u) samples=%u "
                        "bind=0x%x (DDI BindFlags=0x%x) usage=%u\n",
                        unsupported_log, hResource.pDrvPrivate,
                        (unsigned)templat.target, util_format_name(templat.format),
                        (unsigned)pCreateResource->Format, templat.nr_samples,
                        templat.bind, pCreateResource->BindFlags,
                        (unsigned)pCreateResource->Usage);
         }
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
   }

   /* 分配私有标志带 F_NO_CPU_VISIBLE 或 F_SCANOUT 时为真（只写进初始数据失败的
    * 原因行）；映射由驱动经暂存资源完成，前端不按它分路。 */
   bool cpu_invisible = false;
   /* 分配建立时是否置了 D3DDDI_ALLOCATIONINFO2.Flags.Primary：只有共享路径自建
    * 分配，其余路径恒为假。决定写这块资源的提交能否把它填进 WrittenPrimaries。 */
   bool alloc_primary = false;

   if (shared_path) {
      pResource->resource = CreateSharedResource(pDevice, pCreateResource,
                                                 hRTResource, &templat,
                                                 &afbc_plan, &share_plan,
                                                 &pResource->hAllocation,
                                                 &cpu_invisible,
                                                 &alloc_primary);
      if (!pResource->resource) {
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
      pResource->shared = true;
      pResource->hRTResource = hRTResource.handle;
      pResource->stereo_primary =
         stereo_shape == d3d10umd_stereo_primary::SHAPE_OK;
   } else if (linear_layout) {
      /* ROW_MAJOR 的默认纹理建线性布局。只把 LINEAR 交给屏：
       * panfrost 的 resource_create_with_modifiers 按请求的修饰符列表挑，列表里
       * 只有 LINEAR 时一定建线性布局（行距与层步长由 pan_layout.c 算）。软件屏
       * 没有这个入口，退返回 resource_create（它本来就建线性布局）。 */
      static const uint64_t linear_mod = DRM_FORMAT_MOD_LINEAR;

      if (screen->resource_create_with_modifiers) {
         pResource->resource = screen->resource_create_with_modifiers(
            screen, &templat, &linear_mod, 1);
      } else {
         pResource->resource = screen->resource_create(screen, &templat);
      }
   } else {
      pResource->resource = screen->resource_create(screen, &templat);
   }

   /* 判 pResource->resource：pResource 是运行时
    * 给的驱动私有区句柄，非空；resource_create 失败返回 NULL 会带 NULL 的
    * resource 一路走下去（DestroyResource 里 free(transfers) 前的解引用、
    * 后续 DDI 拿它当 pipe_resource 用）。失败
    * SetError（E_OUTOFMEMORY，口径同共享路径 / is_format_supported 分支）。 */
   if (!pResource->resource) {
      static unsigned create_fail_log = 0;
      if (SharedLogSlot(&create_fail_log)) {
         DebugPrintf("CreateResource #%u: resource_create failed, rejected: "
                     "hResource=%p target=%u format=%s %ux%ux%u mips=%u array=%u "
                     "samples=%u bind=0x%x usage=%u linear=%d\n", create_fail_log,
                     hResource.pDrvPrivate, (unsigned)templat.target,
                     util_format_name(templat.format), templat.width0,
                     templat.height0, templat.depth0, templat.last_level + 1,
                     templat.array_size, templat.nr_samples, templat.bind,
                     (unsigned)templat.usage, linear_layout ? 1 : 0);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (linear_layout) {
      static unsigned linear_log = 0;
      if (SharedLogSlot(&linear_log)) {
         DebugPrintf("CreateResource #%u: row-major default texture built with a "
                     "linear layout: %s %ux%u mips %u array %u samples %u "
                     "hResource=%p\n", linear_log, FormatToName(pCreateResource->Format),
                     pCreateResource->pMipInfoList[0].TexelWidth,
                     pCreateResource->pMipInfoList[0].TexelHeight,
                     pCreateResource->MipLevels, pCreateResource->ArraySize,
                     pCreateResource->SampleDesc.Count, hResource.pDrvPrivate);
      }
   }

   /* 属主 = 本资源的 hResource.pDrvPrivate（分配日志的
    * hD3DAllocation）。共享路径的分配由 CreateSharedResource 建好并导入，属主也
    * 在这里一并设——那个函数拿不到 hResource（它的入参只有 hRTResource），而
    * 建、开、毁的次序不变。 */
   SetAllocationOwner(pDevice, pResource->resource,
                      (uint64_t)(uintptr_t)hResource.pDrvPrivate);

   /* 尾巴对 D3D 不可见：D3D 那一侧的字节数是加尾巴之前的宽度，存一份在这里，
    * Map、UpdateSubresource（无 box 的整资源）、ResourceCopyRegion（无源 box）、
    * 索引与间接参数的范围校验都读这一份（State.h 的 ResourceD3dBytes）。不这么
    * 记的话，UpdateSubresource 无 box 时会从应用的源指针多读一整个尾巴：踩到
    * 未映射页即崩，踩到别的东西就把垃圾写进尾巴，越界取数读到的就不再是 0。
    * 没有尾巴的路径（平铺池、平铺缓冲、共享、纹理）不填，退回 width0。 */
   pResource->d3d_bytes = d3d10umd_vb::D3dBytesFromResourceBytes(
      (unsigned)templat.width0, vb_zero_tail);

   /* 零尾巴必须真是 0：驱动的大小分配取自 BO 缓存，内容不保证为 0（同 Device.cpp
    * 的 null_vb）。分块写，每次 4 KiB。 */
   if (vb_zero_tail) {
      static const uint8_t zeros[4096] = {0};
      const unsigned tail_at = templat.width0 - vb_zero_tail;
      unsigned written = 0;

      while (written < vb_zero_tail) {
         unsigned chunk = vb_zero_tail - written;

         if (chunk > sizeof zeros)
            chunk = sizeof zeros;
         pipe_buffer_write_nooverlap(pDevice->pipe, pResource->resource,
                                     tail_at + written, chunk, zeros);
         written += chunk;
      }

      static unsigned tail_log = 0;
      if (d3d10umd_log_slot(&tail_log)) {
         DebugPrintf("CreateResource #%u: vertex buffer %u B built with a %u B zero "
                     "tail (resource width %u B), hResource=%p bind=0x%x: "
                     "out-of-bounds vertex fetches read 0 and cannot page fault "
                     "(see VbRobustPolicy.h)\n",
                     tail_log, tail_at, vb_zero_tail, templat.width0,
                     hResource.pDrvPrivate, pCreateResource->BindFlags);
      }
   }

   /* 翻页模型交换链的后备缓冲与主表面：运行时建它们时带
    * MISC_DISPLAYABLE_SURFACE。写它们的提交要把分配填进 WrittenPrimaries，系统
    * 据此让写入排在 dwm 合成或翻页用完这块缓冲之后；D3D11 由用户态驱动按这一位
    * 填，每次写都带 [SDK: um/d3dumddi.h 的 D3DDDICB_SUBMITCOMMAND.WrittenPrimaries]。
    * 只填建分配时置了 Primary 的：系统对不带主表面位的句柄拒收整次提交，判据与
    * 依据见 UmdPolicy.h 的 IsWrittenPrimaryResource。标记在分配上，轮换身份不影响。 */
   if (pDevice->screen_cookie &&
       d3d10umd_policy::IsWrittenPrimaryResource(
          (unsigned)pCreateResource->MiscFlags, alloc_primary)) {
      panfrost_wddm_mark_displayable(pResource->resource);
   } else if (pDevice->screen_cookie &&
              d3d10umd_policy::IsWrittenPrimaryResource(
                 (unsigned)pCreateResource->MiscFlags, true)) {
      /* 带可显示位却不填的首次原因行（对象、字段与取值），之后按 SharedLogSlot 计数 */
      static unsigned not_written_primary_log = 0;
      if (SharedLogSlot(&not_written_primary_log)) {
         DebugPrintf("CreateResource #%u: displayable resource not passed as "
                     "WrittenPrimaries: allocation Flags.Primary=0 (shared path %d, "
                     "pPrimaryDesc %s Flags=0x%x); dxgmms2 rejects a submission whose "
                     "WrittenPrimaries holds a non-primary allocation "
                     "(STATUS_INVALID_PARAMETER) hResource=%p MiscFlags=0x%x\n",
                     not_written_primary_log, shared_path ? 1 : 0,
                     pCreateResource->pPrimaryDesc ? "present" : "null",
                     pCreateResource->pPrimaryDesc ? pCreateResource->pPrimaryDesc->Flags : 0u,
                     hResource.pDrvPrivate, pCreateResource->MiscFlags);
      }
   }

   if (!AllocTransfers(pResource,
                       pCreateResource->MipLevels * pCreateResource->ArraySize)) {
      static unsigned oom_log = 0;
      if (SharedLogSlot(&oom_log)) {
         DebugPrintf("CreateResource #%u: out of memory for %u mapping records, "
                     "rejected: hResource=%p\n", oom_log,
                     pCreateResource->MipLevels * pCreateResource->ArraySize,
                     hResource.pDrvPrivate);
      }
      CreateResourceRollback(pDevice, pResource);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   /* 初始数据是建资源语义的一部分：有一个子资源写不进去，资源就不能交出去
    * （IMMUTABLE 资源之后再没有写入的机会）。映射失败时按 MapFailed 的结论报
    * （设备没丢是 E_OUTOFMEMORY，丢了是 D3DDDIERR_DEVICEREMOVED 且只报一次）并
    * 回滚。CPU 映射不了的共享分配由驱动经暂存资源映射
    * （PIPE_RESOURCE_FLAG_UNMAPPABLE）。 */
   if (pCreateResource->pInitialDataUP) {
      for (UINT SubResource = 0; SubResource < pResource->NumSubResources; ++SubResource) {
         const D3D10_DDIARG_SUBRESOURCE_UP* pInitialDataUP =
               &pCreateResource->pInitialDataUP[SubResource];

         unsigned level;
         struct pipe_box box;
         subResourceBoxD3d(pResource, SubResource, &level, &box);

         struct pipe_transfer *transfer;
         void *map;
         if (pResource->buffer) {
            map = pipe->buffer_map(pipe, pResource->resource, level,
                                   PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED,
                                   &box, &transfer);
         } else {
            map = pipe->texture_map(pipe, pResource->resource, level,
                                    PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED,
                                    &box, &transfer);
         }
         if (!map) {
            const HRESULT hr = MapFailed(pDevice, d3d10umd_policy::MAPCALL_INITIAL_DATA,
                                         false, "CreateResource initial data");
            static unsigned init_fail_log = 0;
            if (SharedLogSlot(&init_fail_log)) {
               DebugPrintf("CreateResource #%u: initial data for subresource %u of %u "
                           "could not be written, resource rejected: hResource=%p "
                           "format=%s target=%u shared=%d cpu_invisible=%d\n",
                           init_fail_log, SubResource, pResource->NumSubResources,
                           hResource.pDrvPrivate, util_format_name(templat.format),
                           (unsigned)templat.target, pResource->shared ? 1 : 0,
                           cpu_invisible ? 1 : 0);
            }
            CreateResourceRollback(pDevice, pResource);
            if (hr != S_OK)
               SetError(hDevice, hr);
            return;
         }
         if (pResource->buffer) {
            memcpy(map, pInitialDataUP->pSysMem, box.width);
            pipe_buffer_unmap(pipe, transfer);
         } else {
            for (int z = 0; z < box.depth; ++z) {
               uint8_t *dst = (uint8_t*)map + z*transfer->layer_stride;
               const uint8_t *src = (const uint8_t*)pInitialDataUP->pSysMem + z*pInitialDataUP->SysMemSlicePitch;
               util_copy_rect(dst,
                              templat.format,
                              transfer->stride,
                              0, 0, box.width, box.height,
                              src,
                              pInitialDataUP->SysMemPitch,
                              0, 0);
            }
            pipe_texture_unmap(pipe, transfer);
         }
      }
   }
}


/* 平铺池与平铺资源的建立入口。参数判定分两处：对象级的
 * 规则在 UmdPolicy.h（TiledResourceVerdictFor、TilePoolVerdictFor），块形状与
 * 打包 mip 的规则在 TileLayout.h（CheckTexture2DTilingShape）。两处都按建资源入口
 * 的口径返回 E_OUTOFMEMORY（运行时把别的码当致命错误），日志写对象
 * （hResource）、字段（dim / usage / MiscFlags / BindFlags / 格式 / 采样数 /
 * mip / 数组大小）与取值；同一原因只写第一次。
 *
 * 平铺池本身按普通缓冲建（一块常驻分配，见 tiled-objects/design.md）；平铺
 * 纹理走 panfrost 的私有入口，GPU 地址来自按资源预留的一段。平铺缓冲要一段
 * 线性、64 KiB 连续的地址，panfrost 的入口只做二维纹理的 U 形布局，平铺缓冲按
 * 未实现拒绝并写原因（reference.md 的拒绝表）。 */

/* TileLayout.h 里用到的 DXGI 格式号与 WDK 头对齐（易错的几档）。 */
static_assert(66u == (unsigned)DXGI_FORMAT_R1_UNORM, "R1_UNORM format id");
static_assert(68u == (unsigned)DXGI_FORMAT_R8G8_B8G8_UNORM,
              "R8G8_B8G8 format id");
static_assert(69u == (unsigned)DXGI_FORMAT_G8R8_G8B8_UNORM,
              "G8R8_G8B8 format id");
static_assert(45u == (unsigned)DXGI_FORMAT_D24_UNORM_S8_UINT,
              "D24S8 format id");
static_assert(20u == (unsigned)DXGI_FORMAT_D32_FLOAT_S8X24_UINT,
              "D32S8X24 format id");
static_assert(94u == (unsigned)DXGI_FORMAT_BC6H_TYPELESS, "BC6H format id");
static_assert(98u == (unsigned)DXGI_FORMAT_BC7_UNORM, "BC7 format id");
static_assert(100u == (unsigned)DXGI_FORMAT_AYUV, "first video format id");

/* d3d10umddi.h 的平铺位与 UmdPolicy.h 写死的值对齐。 */
static_assert(d3d10umd_policy::DDI_MISC_TILED ==
                 (unsigned)D3DWDDM1_3DDI_RESOURCE_MISC_TILED,
              "MISC_TILED");
static_assert(d3d10umd_policy::DDI_MISC_TILE_POOL ==
                 (unsigned)D3DWDDM1_3DDI_RESOURCE_MISC_TILE_POOL,
              "MISC_TILE_POOL");
static_assert(d3d10umd_policy::DDI_MSAA_FLAGS_TILED ==
                 (unsigned)D3DWDDM1_3DDI_CHECK_MULTISAMPLE_QUALITY_LEVELS_TILED_RESOURCE,
              "MSAA TILED_RESOURCE flag");

static void
CreateTiledOrPoolResource(D3D10DDI_HDEVICE hDevice,
                          __in const D3D11DDIARG_CREATERESOURCE *pCreateResource,
                          D3D10DDI_HRESOURCE hResource,
                          D3D10DDI_HRTRESOURCE hRTResource)
{
   struct pipe_context *pipe = CastPipeContext(hDevice);
   struct pipe_screen *screen = pipe->screen;
   Device *pDevice = CastDevice(hDevice);
   Resource *pResource = CastResource(hResource);
   const bool is_pool =
      (pCreateResource->MiscFlags & d3d10umd_policy::DDI_MISC_TILE_POOL) != 0;

   /* 同一原因只写第一次，之后按 d3d10umd_log_slot 计数：每个原因一个计数器。 */
   enum RejectKind {
      REJECT_POOL,
      REJECT_OBJECT,
      REJECT_PIPELINE,
      REJECT_LAYOUT,
      REJECT_FORMAT,
      REJECT_CAPS,
      REJECT_NO_GPU_VA,
      REJECT_ALLOC,
      REJECT_COUNT,
   };
   static unsigned reject_log[REJECT_COUNT] = {};

   const char *entry = is_pool ? "CreateTilePool" : "CreateTiledResource";

   /* 对象、字段与取值的同一行；why 由各判定给出。 */
   auto reject = [&](RejectKind kind, const char *why) {
      if (d3d10umd_log_slot(&reject_log[kind])) {
         DebugPrintf("%s #%u: REJECT resource=%p dim=%u usage=%u MiscFlags=0x%x "
                     "BindFlags=0x%x fmt=%s samples=%u mip=%u array=%u "
                     "w=%u h=%u init=%p: %s\n",
                     entry, reject_log[kind], hResource.pDrvPrivate,
                     (unsigned)pCreateResource->ResourceDimension,
                     pCreateResource->Usage, pCreateResource->MiscFlags,
                     pCreateResource->BindFlags,
                     FormatToName(pCreateResource->Format),
                     pCreateResource->SampleDesc.Count, pCreateResource->MipLevels,
                     pCreateResource->ArraySize,
                     pCreateResource->pMipInfoList[0].TexelWidth,
                     pCreateResource->pMipInfoList[0].TexelHeight,
                     (const void *)pCreateResource->pInitialDataUP, why);
      }
      SetError(hDevice, E_OUTOFMEMORY);
   };

   memset(pResource, 0, sizeof *pResource);
   DeviceNoteObjectCreated(pDevice);

   /* 平铺资源是 11.0 起的功能；10_x 设备上运行时会先问能力，走到这里说明
    * 参数组合越过了能力上报，按不支持拒绝。 */
   if (!d3d10umd_policy::TiledResourcePipelineSupported(pDevice->pipeline_level)) {
      char why[128];
      snprintf(why, sizeof why, "tiled resources need a feature level 11_0 or "
               "higher device; this device is level %u",
               pDevice->pipeline_level);
      reject(REJECT_PIPELINE, why);
      return;
   }

   pResource->Format = pCreateResource->Format;
   pResource->MipLevels = pCreateResource->MipLevels;
   pResource->MiscFlags = pCreateResource->MiscFlags;
   pResource->BindFlags = pCreateResource->BindFlags;

   if (is_pool) {
      char why[192];
      const uint64_t size = pCreateResource->pMipInfoList[0].TexelWidth;
      d3d10umd_policy::TilePoolVerdict verdict =
         d3d10umd_policy::TilePoolVerdictFor(
            (unsigned)pCreateResource->ResourceDimension, pCreateResource->Usage,
            pCreateResource->MiscFlags, pCreateResource->BindFlags, size);

      if (verdict != d3d10umd_policy::TILE_POOL_OK) {
         d3d10umd_policy::TilePoolVerdictText(why, sizeof why, verdict);
         reject(REJECT_POOL, why);
         return;
      }
      if (pCreateResource->pInitialDataUP) {
         reject(REJECT_POOL, "a tile pool starts empty and cannot take initial "
                "data");
         return;
      }

      pResource->buffer = true;
      pResource->tile_pool = true;
      pResource->tile_pool_bytes = pCreateResource->pMipInfoList[0].TexelWidth;

      /* 0 字节的池合法：没有分配，等第一次增长才建（规格 5.9.3.4）。 */
      if (size != 0) {
         struct pipe_resource templat;
         memset(&templat, 0, sizeof templat);
         templat.target = PIPE_BUFFER;
         templat.format = PIPE_FORMAT_R8_UINT;
         templat.width0 = (unsigned)size;
         templat.height0 = 1;
         templat.depth0 = 1;
         templat.array_size = 1;
         templat.last_level = 0;
         templat.nr_samples = 1;
         templat.nr_storage_samples = 1;
         templat.bind = 0;
         templat.usage = PIPE_USAGE_DEFAULT;

         pResource->resource = screen->resource_create(screen, &templat);
         if (!pResource->resource) {
            reject(REJECT_ALLOC, "the tile pool buffer could not be created");
            return;
         }
         SetAllocationOwner(pDevice, pResource->resource,
                            (uint64_t)(uintptr_t)hResource.pDrvPrivate);
      }
      /* 映射记录在资源建成之后再分配：建立失败时运行时不调 DestroyResource，
       * 先分配会泄漏。 */
      if (!AllocTransfers(pResource, 1)) {
         pipe_resource_reference(&pResource->resource, NULL);
         reject(REJECT_ALLOC, "out of memory for the mapping records");
         return;
      }

      static unsigned create_log = 0;
      if (d3d10umd_log_slot(&create_log)) {
         DebugPrintf("CreateTilePool #%u: pool=%p size=%llu bytes (%llu tiles) "
                     "allocation=%p\n", create_log, hResource.pDrvPrivate,
                     (unsigned long long)size,
                     (unsigned long long)(size / 65536u),
                     (void *)pResource->resource);
      }
      return;
   }

   /* 平铺资源。 */
   {
      char why[192];
      const bool has_initial_data = pCreateResource->pInitialDataUP != NULL;
      d3d10umd_policy::TiledCreateVerdict verdict =
         d3d10umd_policy::TiledResourceVerdictFor(
            (unsigned)pCreateResource->ResourceDimension, pCreateResource->Usage,
            pCreateResource->MiscFlags, pCreateResource->BindFlags,
            pCreateResource->SampleDesc.Count, has_initial_data);

      if (verdict != d3d10umd_policy::TILED_CREATE_OK) {
         d3d10umd_policy::TiledCreateVerdictText(why, sizeof why, verdict);
         reject(REJECT_OBJECT, why);
         return;
      }
   }

   if (!pDevice->screen_cookie) {
      reject(REJECT_NO_GPU_VA, "the software screen has no panfrost GPU-address "
             "entry and does not report tier 1");
      return;
   }

   /* 平铺缓冲：线性布局，一个 64 KiB 块是一段连续地址。 */
   if (pCreateResource->ResourceDimension == D3D10DDIRESOURCE_BUFFER) {
      const uint64_t size = pCreateResource->pMipInfoList[0].TexelWidth;

      struct pipe_resource templat;
      memset(&templat, 0, sizeof templat);
      templat.target = PIPE_BUFFER;
      templat.format = PIPE_FORMAT_R8_UINT;
      templat.width0 = (unsigned)size;
      templat.height0 = 1;
      templat.depth0 = 1;
      templat.array_size = 1;
      templat.last_level = 0;
      templat.nr_samples = 1;
      templat.nr_storage_samples = 1;
      templat.bind = translate_resource_flags(pCreateResource->BindFlags,
                                              pCreateResource->ResourceDimension);
      templat.usage = translate_resource_usage(pCreateResource->Usage);

      if (!screen->is_format_supported(screen, templat.format, templat.target,
                                       templat.nr_samples,
                                       templat.nr_storage_samples,
                                       templat.bind)) {
         char why[192];
         snprintf(why, sizeof why, "screen->is_format_supported rejected %s for "
                  "a tiled buffer at these bind flags",
                  util_format_name(templat.format));
         reject(REJECT_CAPS, why);
         return;
      }

      uint64_t gpu_va = 0;
      pResource->resource = TiledCreateBufferResource(screen, &templat,
                                                      &gpu_va);
      if (!pResource->resource) {
         char why[160];
         snprintf(why, sizeof why,
                  "panfrost refused the tiled buffer: %llu bytes (reason in the "
                  "preceding panfrost line)", (unsigned long long)size);
         reject(REJECT_ALLOC, why);
         return;
      }

      pResource->buffer = true;
      pResource->tiled = true;
      pResource->tiled_buffer = true;
      pResource->tiled_gpu_va = gpu_va;
      /* 未映射的块在 Tier 1 下读写未定义，但必须可访问、不产生页错误：建立时
       * 用一次重复映射把整个预留段映到占位分配。块数在收尾里定。 */
      if (TiledResourceFinishCreate(pipe, pResource) != 0) {
         pipe_resource_reference(&pResource->resource, NULL);
         pResource->resource = NULL;
         reject(REJECT_ALLOC,
                "the placeholder mapping for unmapped blocks failed");
         return;
      }
      /* 平铺缓冲不记 CPU 不可见：通用拷贝与 UpdateSubresource 经驱动的
       * resource_copy_region 与映射入口（功能规范 5.9.3.3：现有的数据搬运方法对
       * 平铺资源仍然可用）。 */
      if (!AllocTransfers(pResource, 1)) {
         TiledResourceDestroy(pipe, pResource);
         pipe_resource_reference(&pResource->resource, NULL);
         reject(REJECT_ALLOC, "out of memory for the mapping records");
         return;
      }

      static unsigned create_log = 0;
      if (d3d10umd_log_slot(&create_log)) {
         DebugPrintf("CreateTiledResource #%u: resource=%p buffer %llu bytes "
                     "blocks=%llu va=0x%llx\n", create_log,
                     hResource.pDrvPrivate, (unsigned long long)size,
                     (unsigned long long)pResource->tiled_total_tiles,
                     (unsigned long long)gpu_va);
      }
      return;
   }

   const BOOL bind_depth_stencil =
      !!(pCreateResource->BindFlags & D3D10_DDI_BIND_DEPTH_STENCIL);
   const enum pipe_format format =
      FormatTranslate(pCreateResource->Format, bind_depth_stencil);

   if (format == PIPE_FORMAT_NONE) {
      reject(REJECT_FORMAT, "the format has no pipe format (unmapped or "
             "unsupported by this driver)");
      return;
   }

   pResource->buffer = false;

   /* 建立之前只按块形状、mip 链与数组大小判定；打包块数要 panfrost 的实际
    * 布局，在建立之后定（TiledResourceFinishCreate）。pfnGetMipPacking 只对
    * 建好的资源调用，CalcPrivateResourceSize 不需要块数。 */
   const d3d10umd_tile::TileShapeVerdict layout_verdict =
      d3d10umd_tile::CheckTexture2DTilingShape(
         d3d10umd_tile::TileFormatForDxgi((unsigned)pCreateResource->Format),
         pCreateResource->SampleDesc.Count,
         pCreateResource->pMipInfoList[0].TexelWidth,
         pCreateResource->pMipInfoList[0].TexelHeight,
         pCreateResource->MipLevels, pCreateResource->ArraySize, nullptr);

   if (layout_verdict != d3d10umd_tile::TILE_SHAPE_OK) {
      char why[192];
      d3d10umd_tile::TileShapeVerdictText(why, sizeof why, layout_verdict);
      reject(REJECT_LAYOUT, why);
      return;
   }

   struct pipe_resource templat;
   memset(&templat, 0, sizeof templat);
   templat.target = translate_texture_target(pCreateResource->ResourceDimension,
                                             pCreateResource->ArraySize);
   templat.format = format;
   templat.width0 = pCreateResource->pMipInfoList[0].TexelWidth;
   templat.height0 = pCreateResource->pMipInfoList[0].TexelHeight;
   templat.depth0 = pCreateResource->pMipInfoList[0].TexelDepth;
   templat.array_size = pCreateResource->ArraySize;
   templat.last_level = pCreateResource->MipLevels - 1;
   templat.nr_samples = pCreateResource->SampleDesc.Count;
   templat.nr_storage_samples = pCreateResource->SampleDesc.Count;
   templat.bind = translate_resource_flags(pCreateResource->BindFlags,
                                           pCreateResource->ResourceDimension);
   templat.usage = translate_resource_usage(pCreateResource->Usage);

   /* 与普通建资源同一条闸：屏要认这个格式在该采样数与绑定集下能建纹理。
    * panfrost 的平铺入口不查格式支持，绕过它就会建出驱动用不了的资源。 */
   if (!screen->is_format_supported(screen, templat.format, templat.target,
                                    templat.nr_samples, templat.nr_storage_samples,
                                    templat.bind)) {
      char why[192];
      snprintf(why, sizeof why,
               "screen->is_format_supported rejected %s at these samples and "
               "bind flags", util_format_name(templat.format));
      reject(REJECT_CAPS, why);
      return;
   }

   uint64_t gpu_va = 0;
   pResource->resource = TiledCreateTextureResource(screen, &templat, &gpu_va);
   if (!pResource->resource) {
      reject(REJECT_ALLOC, "panfrost refused the tiled layout (reason in the "
                           "preceding panfrost line)");
      return;
   }

   pResource->tiled = true;
   pResource->tiled_gpu_va = gpu_va;
   /* 收尾：按 panfrost 的实际布局定块号空间与打包块数并逐级核对，再用一次重复
    * 映射把整个预留段映到占位分配（未映射的块在 Tier 1 下读写未定义，但必须
    * 可访问、不产生页错误；开发板的 updva_repeat 已证重复映射可用）。任一步
    * 失败时资源不能交出去，放掉后按建立失败拒绝；具体是哪一步、哪个取值在
    * Tiled.cpp 的 CreateTiledResource 日志行里。 */
   if (TiledResourceFinishCreate(pipe, pResource) != 0) {
      pipe_resource_reference(&pResource->resource, NULL);
      pResource->resource = NULL;
      reject(REJECT_ALLOC, "the tiled layout check or the placeholder mapping "
                           "for unmapped tiles failed (reason in the preceding "
                           "CreateTiledResource line)");
      return;
   }
   /* 只有 GPU 地址的资源没有 CPU 映射：映射由驱动经暂存副本做，拷贝经驱动的
    * resource_copy_region（功能规范 5.9.3.3），前端不记 CPU 不可见。 */
   if (!AllocTransfers(pResource,
                       pCreateResource->MipLevels * pCreateResource->ArraySize)) {
      TiledResourceDestroy(pipe, pResource);
      pipe_resource_reference(&pResource->resource, NULL);
      reject(REJECT_ALLOC, "out of memory for the mapping records");
      return;
   }

   static unsigned create_log = 0;
   if (d3d10umd_log_slot(&create_log)) {
      DebugPrintf("CreateTiledResource #%u: resource=%p %s %ux%u mip=%u array=%u "
                  "samples=%u tiles=%llu packed=%u/%u va=0x%llx\n",
                  create_log, hResource.pDrvPrivate,
                  FormatToName(pCreateResource->Format),
                  pCreateResource->pMipInfoList[0].TexelWidth,
                  pCreateResource->pMipInfoList[0].TexelHeight,
                  pCreateResource->MipLevels, pCreateResource->ArraySize,
                  pCreateResource->SampleDesc.Count,
                  (unsigned long long)pResource->tiled_total_tiles,
                  pResource->tiled_packed_mips, pResource->tiled_packed_tiles,
                  (unsigned long long)gpu_va);
   }
}

/* 11.x 接口的建资源
 *（PFND3D11DDI_CREATERESOURCE，d3d10umddi.h）。
 * D3D11DDIARG_CREATERESOURCE 比 10.x 多了 ByteStride（结构化缓冲的元素步长
 * [SDK: um/d3d10umddi.h 的 D3D11DDIARG_CREATERESOURCE.ByteStride]），MiscFlags 多了一批 11.0 / WDDM 位
 * [SDK: um/d3d10umddi.h 的 D3D11_DDI_RESOURCE_MISC_* 宏]。10.x 的 CreateResource 只认识 10.x 的位（共享路径判
 * SHARED、_Present 判 SHARED|DISPLAYABLE_SURFACE|BIND_PRESENT），把新结构直接
 * 转过去会漏掉 11.x 的新含义——所以先在这里筛。收下的集合与判定在 UavPolicy.h，
 * 本函数只按它的结论行动：
 *   - 原样转发 10.x 语义的位与本驱动要读的位：AUTO_GEN_MIP_MAP(0x1，带
 *     MISC_GENERATE_MIPS 的资源，GenMips 在 11.1 与 10.x 两张表都接)、
 *     SHARED(0x2)、DISCARD_ON_PRESENT(0x8)、REMOTE(0x400)、
 *     DISPLAYABLE_SURFACE(0x20000，_Present 判 flip 模型后备缓冲要读，开发板 10.1
 *     接口就送这个位）；
 *   - 11.x 入口新增收下 DRAWINDIRECT_ARGS(0x10)、BUFFER_ALLOW_RAW_VIEWS(0x20)、
 *     BUFFER_STRUCTURED(0x40)：间接参数缓冲、原始与结构化缓冲是 FL 11_0 的资源
 *     形状，视图侧由 CreateShaderResourceView11 建成 R32_UINT 缓冲采样视图
 *     （rk3588gpu-win/docs/d3d11/sm5/uav-load/README.md 第 2 条），绑定位由 CreateResource 的
 *     translate_resource_flags 报给 gallium；
 *   - SHARED_KEYEDMUTEX(0x100) 折成 SHARED：keyed mutex 的获取释放全在 DXGI 层，
 *     DDI 没有对应调用，驱动侧能做的就是共享（virtio 同做法）；
 *   - ByteStride 非 0 是结构化缓冲：只对 buffer 维度成立，且必须是 4 的倍数
 *     （UavPolicy.h 的 StructuredStrideVerdict）。步长记进
 *     Resource::ByteStride，SRV 的结构化视图按它折算。
 *   - RESOURCE_CLAMP(0x80) 在本函数单独放行、由本函数收下（下面 unsupported
 *     之前的一段）：D3D11 的 SetResourceMinLOD 只对带这一位的资源生效，不外
 *     传、不往 10.x 结构转（10.x 接口没有对应的入口）；
 *   - 其余位（GDI_COMPATIBLE / 受保护内容 / 平铺 / 跨适配器 /
 *     NO_SHADER_ACCESS 等）一个都接不了，照旧拒绝。回错都是 E_OUTOFMEMORY
 *     （经 pfnSetErrorCb）：运行时只认这个错与 DEVICEREMOVED，其它错误码会丢设备，
 *     口径同未映射格式分支。同一个原因只写第一次，之后按 SharedLogSlot 计数；
 *     日志写对象（入口名、hResource）、字段（MiscFlags / ByteStride / 维度 /
 *     BindFlags）与取值。
 * TextureLayout / DecoderBufferType 字段只有 WDDM 2.0 / 视频接口的运行时才填，
 * 11.0/11.1 图形接口上是 0，不读（结构里的版本宏）。2.0 起的
 * 接口由 CreateResource11Wddm2_0 读 TextureLayout 后转进本函数；
 * 本入口给 11.x 表用，按"结构里没有这个字段"处理。 */
static void
CreateResource11WithTextureLayout(
   D3D10DDI_HDEVICE hDevice,                                // IN
   __in const D3D11DDIARG_CREATERESOURCE *pCreateResource,  // IN
   D3D10DDI_HRESOURCE hResource,                            // IN
   D3D10DDI_HRTRESOURCE hRTResource,                        // IN
   unsigned texture_layout)                                 // IN
{
   static const UINT misc_pass11 = d3d10umd_uav::MiscFlagsForwarded();
   static const UINT misc_keyedmutex = d3d10umd_uav::DDI_MISC_SHARED_KEYEDMUTEX;

   /* 带共享标志、驱动做不到的组合先交 E_OUTOFMEMORY 并写
    * 一行原因（判定见 UmdPolicy.h 的 SharedRejectFor）。放在杂项
    * 位检查之前：TEXTURECUBE / RESOURCE_CLAMP 位不然会先被下面的检查按
    * E_OUTOFMEMORY 拒，共享请求要的答复是"驱动拒绝创建"（探针 -sharex 的
    * sharex_reject_* 五项判这个）。不共享的请求这一道不拦，杂项位检查照旧
    * 行事。 */
   if (SharedRejectCheck(hDevice, "CreateResource11",
                         SharedRejectInputOf(pCreateResource),
                         hResource.pDrvPrivate))
      return;

   /* 转成 10.x 的结构走公共实现。MiscFlags 折掉 KEYEDMUTEX（→SHARED）：keyed mutex
    * 的获取释放全在 DXGI 层，DDI 没有对应调用；数组大小、主表面描述等字段 11.0
    * 没改语义，原样抄。 */
   D3D10DDIARG_CREATERESOURCE create10;
   memset(&create10, 0, sizeof create10);
   create10.pMipInfoList = pCreateResource->pMipInfoList;
   create10.pInitialDataUP = pCreateResource->pInitialDataUP;
   create10.ResourceDimension = pCreateResource->ResourceDimension;
   create10.Usage = pCreateResource->Usage;
   create10.BindFlags = pCreateResource->BindFlags;
   create10.MapFlags = pCreateResource->MapFlags;
   create10.MiscFlags =
      (pCreateResource->MiscFlags & misc_pass11) |
      ((pCreateResource->MiscFlags & misc_keyedmutex) ? D3D10_DDI_RESOURCE_MISC_SHARED : 0);
   create10.Format = pCreateResource->Format;
   create10.SampleDesc = pCreateResource->SampleDesc;
   create10.MipLevels = pCreateResource->MipLevels;
   create10.ArraySize = pCreateResource->ArraySize;
   create10.pPrimaryDesc = pCreateResource->pPrimaryDesc;

   /* 视频格式资源与解码缓冲不走平铺、CPU 访问默认资源与杂项位那几道检查（判定
    * 与原因串在 VideoResource.cpp），直接进公共实现开头的视频分流。 */
   if (vfmtGetInfo((unsigned)pCreateResource->Format) ||
       (pCreateResource->BindFlags & d3d10umd_policy::DDI_BIND_DECODER)) {
      CreateResourceWithLayout(hDevice, &create10, hResource, hRTResource,
                               texture_layout, pCreateResource);
      return;
   }

   /* 平铺池与平铺资源走单独的建立路径（TiledResourceVerdictFor /
    * TilePoolVerdictFor 与 CheckTexture2DTilingShape 判参数）。放在带 CPU 访问标志的
    * 默认资源与杂项位检查之前：TILED / TILE_POOL 两位本来就不在那两张表的收下
    * 集合里，走到后面会被当作不支持的位按 E_OUTOFMEMORY 拒，但拒绝原因写的是
    * 错的那一条。 */
   if (pCreateResource->MiscFlags &
       (d3d10umd_policy::DDI_MISC_TILED |
        d3d10umd_policy::DDI_MISC_TILE_POOL)) {
      CreateTiledOrPoolResource(hDevice, pCreateResource, hResource, hRTResource);
      return;
   }

   /* 带 CPU 访问标志的默认缓冲（D3D11.1 的 MapOnDefaultBuffers）。
    * 运行时在接口报到 1.3 后自己把这一项置 1，把 CPU 访问
    * 放在 MapFlags 里、Usage 仍是 DEFAULT。规则（只能绑 SRV / UAV、MISC 位只
    * 收 BUFFER_ALLOW_RAW_VIEWS / BUFFER_STRUCTURED、只能是单采样缓冲）见
    * UmdPolicy.h 的 MappableDefaultVerdictFor；判为
    * NONE 时不是这一类资源，照原路径建。拒绝按建资源入口的口径回
    * E_OUTOFMEMORY（运行时把别的码当致命错误），并写对象、字段与取值。
    * 默认纹理由 TextureLayoutVerdictFor 判：纹理还多一道
    * TextureLayout，规则也不同（不带绑定标志），所以本函数只对缓冲调。 */
   if (pCreateResource->ResourceDimension == D3D10DDIRESOURCE_BUFFER) {
      const d3d10umd_policy::MappableDefaultVerdict verdict =
         d3d10umd_policy::MappableDefaultVerdictFor(
            pCreateResource->Usage, pCreateResource->BindFlags,
            pCreateResource->MiscFlags,
            (unsigned)pCreateResource->ResourceDimension,
            pCreateResource->SampleDesc.Count, pCreateResource->MapFlags);

      if (verdict != d3d10umd_policy::MAPPABLE_DEFAULT_NONE &&
          verdict != d3d10umd_policy::MAPPABLE_DEFAULT_OK) {
         static unsigned mappable_rej_log = 0;
         if (SharedLogSlot(&mappable_rej_log)) {
            char why[160];
            d3d10umd_policy::MappableDefaultVerdictText(why, sizeof why, verdict);
            DebugPrintf("CreateResource11 #%u: mappable default resource rejected: "
                        "Usage=%u BindFlags=0x%x MiscFlags=0x%x MapFlags=0x%x "
                        "dim=%u samples=%u hResource=%p: %s\n",
                        mappable_rej_log, pCreateResource->Usage,
                        pCreateResource->BindFlags, pCreateResource->MiscFlags,
                        pCreateResource->MapFlags,
                        (unsigned)pCreateResource->ResourceDimension,
                        pCreateResource->SampleDesc.Count, hResource.pDrvPrivate,
                        why);
         }
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
   }

   /* RESOURCE_CLAMP 由本入口收下，与 10.x 入口的杂项位
    * 检查分开算。D3D11 的 SetResourceMinLOD 只对带这一位的资源生效：运行时看
    * 资源有没有这一位，没有就不调 pfnSetResourceMinLOD（电脑上 -swdll 整链
    * 实测，见 rk3588gpu-win/docs/d3d11/pipeline/min-lod/testing.md 的"运行时的调用条件"）。
    * 不收这一位时应用无法创建可夹的资源，入口一次也调不到。这一位不往 10.x
    * 结构转（misc_pass11 里没有它），10.x 接口没有对应的入口。UavPolicy 的
    * 收下集合是 10.x / 11.x 共用的一张表，共享请求那一道判定在它之前已经拦过
    *（SHARED 与这一位同时出现时交 E_OUTOFMEMORY），这里只按 11.x 图形资源的
    * 需要放行。 */
   const UINT unsupported = d3d10umd_uav::UnsupportedMiscFlags(
      pCreateResource->MiscFlags & ~(UINT)d3d10umd_uav::DDI_MISC_RESOURCE_CLAMP);

   if (unsupported) {
      static unsigned rej_log = 0;
      if (SharedLogSlot(&rej_log)) {
         /* 被拒的位与受保护内容的四位有交集时写明最终原因：DDI 页说这几位只在
          * 驱动与硬件支持内容保护时使用；其余被拒的位只写位值。 */
         const char *reason =
            (unsupported & d3d10umd_uav::ProtectedContentMiscFlags()) != 0
               ? " reason=no hardware content protection\n" : "\n";
         DebugPrintf("CreateResource11 #%u: REJECT MiscFlags=0x%x "
                     "(unsupported bits 0x%x) ByteStride=%u dim=%u bind=0x%x "
                     "hResource=%p%s",
                     rej_log, pCreateResource->MiscFlags, unsupported,
                     pCreateResource->ByteStride,
                     pCreateResource->ResourceDimension,
                     pCreateResource->BindFlags, hResource.pDrvPrivate,
                     reason);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   const d3d10umd_uav::StrideVerdict stride_v =
      d3d10umd_uav::StructuredStrideVerdict(
         (unsigned)pCreateResource->ResourceDimension,
         pCreateResource->ByteStride);
   if (stride_v != d3d10umd_uav::STRIDE_OK) {
      /* 两种原因分开计数（同一原因只写第一次，之后计数）。 */
      static unsigned stride_dim_log = 0;
      static unsigned stride_align_log = 0;
      unsigned *cnt = stride_v == d3d10umd_uav::STRIDE_REJECT_NOT_BUFFER
                         ? &stride_dim_log : &stride_align_log;
      if (SharedLogSlot(cnt)) {
         DebugPrintf("CreateResource11 #%u: REJECT ByteStride=%u dim=%u "
                     "MiscFlags=0x%x bind=0x%x hResource=%p: %s\n",
                     *cnt, pCreateResource->ByteStride,
                     pCreateResource->ResourceDimension,
                     pCreateResource->MiscFlags, pCreateResource->BindFlags,
                     hResource.pDrvPrivate,
                     d3d10umd_uav::StrideVerdictText(stride_v));
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   CreateResourceWithLayout(hDevice, &create10, hResource, hRTResource,
                            texture_layout, pCreateResource);

   /* 结构步长只在本入口有（10.x 结构没有这个字段，CreateResource 会 memset 掉
    * 私有区）。CreateResource 失败时资源不可用，写进去也无害；成功时 SRV 的
    * 结构化视图在 Shader.cpp 里按它把元素数折算成 32 位字。 */
   CastResource(hResource)->ByteStride = pCreateResource->ByteStride;
}

/* 11.x 接口的建资源入口：结构里没有 TextureLayout 字段 [SDK:
 * um/d3d10umddi.h 的 D3D11DDIARG_CREATERESOURCE]，不读。 */
void APIENTRY
CreateResource11(D3D10DDI_HDEVICE hDevice,                                // IN
                 __in const D3D11DDIARG_CREATERESOURCE *pCreateResource,  // IN
                 D3D10DDI_HRESOURCE hResource,                            // IN
                 D3D10DDI_HRTRESOURCE hRTResource)                        // IN
{
   CreateResource11WithTextureLayout(hDevice, pCreateResource, hResource,
                                     hRTResource,
                                     d3d10umd_policy::DDI_TL_NOT_PRESENT);
}

/* WDDM 2.0 起的建资源入口：结构里有 TextureLayout [SDK: um/d3d10umddi.h 的
 * D3D11DDIARG_CREATERESOURCE.TextureLayout]，只有接口不低于 2.0 的运行时才填它。2.0、2.1、2.2、2.6 四张表都
 * 用本入口（DeviceFuncsWddm.cpp 的 FillDeviceFuncsWddm2_0 覆盖
 * pfnCreateResource）。 */
void APIENTRY
CreateResource11Wddm2_0(
   D3D10DDI_HDEVICE hDevice,                                // IN
   __in const D3D11DDIARG_CREATERESOURCE *pCreateResource,  // IN
   D3D10DDI_HRESOURCE hResource,                            // IN
   D3D10DDI_HRTRESOURCE hRTResource)                        // IN
{
   CreateResource11WithTextureLayout(hDevice, pCreateResource, hResource,
                                     hRTResource,
                                     (unsigned)pCreateResource->TextureLayout);
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateOpenedResourceSize --
 *
 *    The CalcPrivateOpenedResourceSize function determines the size
 *    of the user-mode display driver's private shared region of memory
 *    (that is, the size of internal driver structures, not the size
 *    of the resource video memory) for an opened resource.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateOpenedResourceSize(D3D10DDI_HDEVICE hDevice,                             // IN
                              __in const D3D10DDIARG_OPENRESOURCE *pOpenResource)   // IN
{
   LOG_ENTRYPOINT_RATELIMITED();   /* 补名（限频） */
   return sizeof(Resource);
}


/* 描述块一路。D3D12 用户态驱动建的共享资源与 PanVK 导出的内存把堆、资源与布局记在
 * 资源级私有数据的前 56 字节之后，D3D11 一侧据此还原模板并借来导入。来源判定见
 * SharedDesc.h 的 SourceOf：头部标着呈现用途的表面与只有头部的资源不走这里，它们
 * 的路径逐字节不变。
 *
 * 判定次序固定（SharedDesc.h 的 PlanOf 之后，一处拒绝不再看后面）：
 *   1. 打开分配的分配级私有数据（RKG_ALLOC_PRIV2）在：布局总长要与它的 Size 对上；
 *   2. 格式经 FormatTranslate 翻得出；
 *   3. 屏收这个格式与按资源标志换算出的绑定。
 * 拒绝一律返回 false（调用方 SetError(E_OUTOFMEMORY)），写一行
 * "OpenResource #n: D3D12 shared description rejected: <字段>=<取值> (<原因>)"，
 * 同一原因只写第一次，此后只计数。 */
#define SHARED_DESC_REJECT_BUCKETS 16u

/* 一个拒绝原因一格：字段名与原因短语各自只存指针（两样都是描述块核对与各调用点
 * 给的静态字符串），表满之后的原因只计数。 */
struct SharedDescRejectBucket {
   const char *field;
   const char *reason;
   unsigned count;
};

static void
SharedDescRejectLog(const char *field, uint64_t value, const char *reason,
                    UINT hAllocation, void *hRTResource)
{
   static struct SharedDescRejectBucket buckets[SHARED_DESC_REJECT_BUCKETS];
   static unsigned used;
   static unsigned overflow;
   struct SharedDescRejectBucket *bucket = NULL;
   unsigned n;

   /* 描述块核对一个阶段给出几十条字段与原因的拒绝，按阶段 kind 分桶只会记住其中
    * 第一条；这里按"字段名|原因短语"分桶，每个不同的原因各写一行。 */
   for (unsigned i = 0; i < used; i++) {
      const bool same_field =
         field == NULL ? buckets[i].field == NULL
                       : buckets[i].field != NULL &&
                            strcmp(field, buckets[i].field) == 0;
      const bool same_reason =
         reason == NULL ? buckets[i].reason == NULL
                        : buckets[i].reason != NULL &&
                             strcmp(reason, buckets[i].reason) == 0;

      if (same_field && same_reason) {
         bucket = &buckets[i];
         break;
      }
   }
   if (bucket == NULL) {
      /* 桶数上限照 SharedLogSlot 的限频思路：表满之后的原因只计数，不再写行。
       * 表第一次满时写一行说明，避免后面的拒绝看起来像是没有原因。 */
      if (used == SHARED_DESC_REJECT_BUCKETS) {
         if (overflow++ == 0)
            DebugPrintf("OpenResource: D3D12 shared description rejected: the "
                        "%u reason buckets are full, later reasons are counted "
                        "only\n", SHARED_DESC_REJECT_BUCKETS);
         return;
      }
      bucket = &buckets[used++];
      bucket->field = field;
      bucket->reason = reason;
      bucket->count = 0;
   }

   /* 同一原因只在第一次写出；之后只有计数。 */
   n = ++bucket->count;
   if (n != 1)
      return;
   DebugPrintf("OpenResource #%u: D3D12 shared description rejected: %s=%llu "
               "(%s) hAllocation=0x%x hRTResource=%p\n", n,
               field != NULL ? field : "(none)",
               (unsigned long long)value,
               reason != NULL ? reason : "(none)", hAllocation, hRTResource);
}

static bool
OpenResourceWithSharedDesc(Device *pDevice,
                           const D3D10DDIARG_OPENRESOURCE *pOpenResource,
                           D3D10DDI_HRESOURCE hResource,
                           D3D10DDI_HRTRESOURCE hRTResource,
                           Resource *pResource)
{
   struct pipe_screen *screen = pDevice->screen;
   const D3DDDI_OPENALLOCATIONINFO2 *oai =
      &pOpenResource->pOpenAllocationInfo2[0];
   const d3d10umd_openpriv::OpenedAllocPriv2 ap =
      d3d10umd_openpriv::OpenedAllocPriv2Of(oai->pPrivateDriverData,
                                            oai->PrivateDriverDataSize);
   d3d10umd_shared_desc::Plan plan;
   d3d10umd_shared_desc::Reject reject;
   struct winsys_handle wh;
   struct pipe_resource templat;
   enum pipe_format fmt;
   unsigned target;
   unsigned pipe_bind;
   bool cpu_invisible;

   /* 布局与分配大小的核对要分配级私有数据；D3D12 用户态驱动建的分配都带它
    * （内核只收版本 2 的完整私有数据），拿不到就拒。 */
   if (ap.priv2 == NULL) {
      SharedDescRejectLog("RKG_ALLOC_PRIV2", 0,
                          "the opened allocation carries no allocation private "
                          "data", oai->hAllocation, hRTResource.handle);
      return false;
   }

   static_assert(PAN_WDDM_SHARED_PRIV_BYTES ==
                    PAN_WDDM_SHARED_HEAD_BYTES +
                       sizeof(struct pan_wddm_shared_desc),
                 "the description block follows the 56-byte head");
   if (!d3d10umd_shared_desc::PlanOf(pOpenResource->pPrivateDriverData,
                                     (size_t)pOpenResource->PrivateDriverDataSize,
                                     ap.priv2->Size, &plan, &reject)) {
      SharedDescRejectLog(reject.field, reject.value, reject.reason,
                          oai->hAllocation, hRTResource.handle);
      return false;
   }

   /* 缓冲：描述块记着字节数与整张绑定位，没有图像布局。按 PIPE_BUFFER 导入这块
    * 分配（panfrost 对缓冲不看行距与格式，对象大小就是资源的宽度），D3D11 一侧的
    * 缓冲对象因此带得上 CB、IB、VB、SO 与 UAV 视图——共享缓冲的跨进程打开就是这一
    * 条路。层数、级数与修饰符对缓冲没有意义，描述块那几项由核对挡住。 */
   if (plan.buffer) {
      if (plan.buffer_byte_size == 0 || plan.buffer_byte_size > 0xFFFFFFFFull) {
         SharedDescRejectLog("buffer_byte_size", plan.buffer_byte_size,
                             "is 0 or above 4294967295, a D3D11 buffer is "
                             "32-bit",
                             oai->hAllocation, hRTResource.handle);
         return false;
      }

      memset(&templat, 0, sizeof templat);
      templat.target = PIPE_BUFFER;
      templat.format = PIPE_FORMAT_R8_UINT;
      templat.width0 = (unsigned)plan.buffer_byte_size;
      templat.height0 = 1;
      templat.depth0 = 1;
      templat.array_size = 1;
      templat.last_level = 0;
      templat.nr_samples = 1;
      templat.nr_storage_samples = 1;
      templat.bind = translate_resource_flags(plan.bind_flags,
                                              D3D10DDIRESOURCE_BUFFER);
      templat.usage = PIPE_USAGE_DEFAULT;
      cpu_invisible = d3d10umd_policy::AllocPrivCpuInvisible(ap.priv2->Base.Flags);
      if (cpu_invisible)
         templat.flags |= PIPE_RESOURCE_FLAG_UNMAPPABLE;

      memset(&wh, 0, sizeof wh);
      wh.type = WINSYS_HANDLE_TYPE_WDDM_ALLOCATION;
      wh.handle = (void *)(uintptr_t)oai->hAllocation;
      wh.stride = 0;
      wh.size = plan.buffer_byte_size;
      wh.modifier = DRM_FORMAT_MOD_LINEAR;
      wh.wddm_owned = 0;
      wh.wddm_hrt_resource = NULL;
      wh.wddm_shared_desc = NULL;
      wh.wddm_scanout_only =
         d3d10umd_policy::AllocPrivScanoutOnly(ap.priv2->Base.Flags);

      memset(pResource, 0, sizeof *pResource);
      pResource->Format = DXGI_FORMAT_UNKNOWN;
      pResource->MipLevels = 1;
      pResource->MiscFlags = plan.misc_flags;
      pResource->BindFlags = plan.bind_flags;
      pResource->buffer = true;
      pResource->shared = true;
      pResource->hRTResource = NULL;
      pResource->hAllocation = oai->hAllocation;
      pResource->resource = screen->resource_from_handle(screen, &templat, &wh,
                                                         PIPE_USAGE_DEFAULT);
      if (!pResource->resource) {
         SharedDescRejectLog("hAllocation", oai->hAllocation,
                             "the import rejected the shared buffer, see the "
                             "panfrost log line for the field and values",
                             oai->hAllocation, hRTResource.handle);
         return false;
      }
      if (!AllocTransfers(pResource, 1)) {
         SharedDescRejectLog("buffer_byte_size", plan.buffer_byte_size,
                             "out of memory for the mapping records",
                             oai->hAllocation, hRTResource.handle);
         pipe_resource_reference(&pResource->resource, NULL);
         return false;
      }
      SetAllocationOwner(pDevice, pResource->resource,
                         (uint64_t)(uintptr_t)hResource.pDrvPrivate);
      if (OwnHandlesOpenKind(oai->hAllocation) ==
          d3d10umd_shared_desc::OWN_OPEN_SELF)
         OwnHandlesLogSelfOpen(oai->hAllocation);
      OwnHandlesAdd(oai->hAllocation, false);
      static unsigned ok_buffer_log = 0;
      if (SharedLogSlot(&ok_buffer_log)) {
         DebugPrintf("OpenResource #%u: opened D3D12 shared buffer %llu bytes "
                     "bind=0x%x hAllocation=0x%x hRTResource=%p "
                     "cpu_invisible=%d\n",
                     ok_buffer_log, (unsigned long long)plan.buffer_byte_size,
                     plan.bind_flags, oai->hAllocation, hRTResource.handle,
                     cpu_invisible ? 1 : 0);
      }
      return true;
   }

   /* 二维纹理、单采样、单平面已由 PlanOf 核过；这里核格式与绑定在屏上能不能
    * 用。深度模板位不进资源标志的换算（PlanOf 已拒）。 */   fmt = FormatTranslate((DXGI_FORMAT)plan.format,
                         !!(plan.bind_flags & D3D10_DDI_BIND_DEPTH_STENCIL));
   if (fmt == PIPE_FORMAT_NONE) {
      SharedDescRejectLog("format", plan.format,
                          "is not a format the D3D11 driver translates",
                          oai->hAllocation, hRTResource.handle);
      return false;
   }

   const d3d10umd_policy::SharedOpenShape shape =
      d3d10umd_policy::SharedOpenShapeOf(plan.layers, plan.mip_levels);
   target = shape.target;
   pipe_bind =
      translate_resource_flags(plan.bind_flags, D3D10DDIRESOURCE_TEXTURE2D);
   if (!screen->is_format_supported(screen, fmt,
                                    (enum pipe_texture_target)target, 1, 1,
                                    pipe_bind)) {
      SharedDescRejectLog("bind_flags", plan.bind_flags,
                          "the screen does not support this format with these "
                          "bind flags", oai->hAllocation, hRTResource.handle);
      return false;
   }

   memset(&templat, 0, sizeof templat);
   templat.target = (enum pipe_texture_target)target;
   templat.format = fmt;
   templat.width0 = plan.width;
   templat.height0 = plan.height;
   templat.depth0 = 1;
   templat.array_size = shape.array_size;
   templat.last_level = shape.last_level;
   templat.nr_samples = 1;
   templat.nr_storage_samples = 1;
   templat.bind = pipe_bind;
   templat.usage = PIPE_USAGE_DEFAULT;

   /* 创建方的分配私有标志带 CPU 不可访问（F_NO_CPU_VISIBLE）或扫描段（F_SCANOUT）
    * 时，同现有打开路径对这类分配的处理：驱动不直接映射这块 BO，映射与初始
    * 数据经暂存资源。 */
   cpu_invisible = d3d10umd_policy::AllocPrivCpuInvisible(ap.priv2->Base.Flags);
   if (cpu_invisible)
      templat.flags |= PIPE_RESOURCE_FLAG_UNMAPPABLE;

   /* winsys_handle：行距与总长取描述块（创建方按两个前端共用的布局函数算出），
    * modifier 取描述块，并交出描述块本身——panfrost 的
    * panfrost_resource_from_handle 用共用布局函数重算布局、按 strict 口径使用显式
    * 行距，再用三个打开方共用的 pan_wddm_shared_layout_check 把描述块与重算的
    * 布局逐项核对。描述块在 pOpenResource 的私有数据里，调用期间有效。 */
   memset(&wh, 0, sizeof wh);
   wh.type = WINSYS_HANDLE_TYPE_WDDM_ALLOCATION;
   wh.handle = (void *)(uintptr_t)oai->hAllocation;
   wh.stride = (unsigned)plan.row_pitch;
   wh.size = plan.image_size;
   wh.modifier = plan.modifier;
   wh.wddm_owned = 0;
   wh.wddm_hrt_resource = NULL;
   wh.wddm_shared_desc =
      (const struct pan_wddm_shared_desc *)((const unsigned char *)
                                               pOpenResource->pPrivateDriverData +
                                            PAN_WDDM_SHARED_HEAD_BYTES);
   /* 创建方的分配只能放在扫描段时（可显示与不可 CPU 访问两位都带，或带主
    * 表面位）驻留管理按固定 1 s 宽限期逐出；判定与创建方同一份纯函数。 */
   wh.wddm_scanout_only =
      d3d10umd_policy::AllocPrivScanoutOnly(ap.priv2->Base.Flags);

   memset(pResource, 0, sizeof *pResource);
   pResource->Format = (DXGI_FORMAT)plan.format;
   pResource->MipLevels = plan.mip_levels;
   pResource->MiscFlags = plan.misc_flags;
   pResource->BindFlags = plan.bind_flags;
   pResource->buffer = false;
   pResource->shared = true;
   pResource->hRTResource = NULL;
   pResource->hAllocation = oai->hAllocation;
   pResource->resource =
      screen->resource_from_handle(screen, &templat, &wh, PIPE_USAGE_DEFAULT);
   if (!pResource->resource) {
      SharedDescRejectLog("hAllocation", oai->hAllocation,
                          "the import rejected the shared layout, see the "
                          "panfrost log line for the field and values",
                          oai->hAllocation, hRTResource.handle);
      return false;
   }

   if (!AllocTransfers(pResource, plan.mip_levels * plan.layers)) {
      SharedDescRejectLog("mip_levels*layers",
                          (uint64_t)plan.mip_levels * plan.layers,
                          "out of memory for the mapping records",
                          oai->hAllocation, hRTResource.handle);
      /* 打开失败时运行时不调 DestroyResource：借来的 BO 在这里放（只 Unlock2）。 */
      pipe_resource_reference(&pResource->resource, NULL);
      return false;
   }

   SetAllocationOwner(pDevice, pResource->resource,
                      (uint64_t)(uintptr_t)hResource.pDrvPrivate);

   /* 打开来的分配是本进程建的那一份（同一进程打开自己建的共享资源）时认出来，
    * 并记一次打开方引用：创建方先销毁时按 OwnReleaseOf 交还归属，最后一次放
    * 不再拿已回收的 hRTResource 发 Deallocate2。 */
   if (OwnHandlesOpenKind(oai->hAllocation) == d3d10umd_shared_desc::OWN_OPEN_SELF)
      OwnHandlesLogSelfOpen(oai->hAllocation);
   OwnHandlesAdd(oai->hAllocation, false);

   static unsigned ok_log = 0;
   if (SharedLogSlot(&ok_log)) {
      DebugPrintf("OpenResource #%u: opened D3D12 shared description %ux%u mips "
                  "%u layers %u pitch %llu size %llu modifier 0x%llx "
                  "hAllocation=0x%x hRTResource=%p cpu_invisible=%d\n", ok_log,
                  plan.width, plan.height, plan.mip_levels, plan.layers,
                  (unsigned long long)plan.row_pitch,
                  (unsigned long long)plan.image_size,
                  (unsigned long long)plan.modifier, oai->hAllocation,
                  hRTResource.handle, cpu_invisible ? 1 : 0);
   }
   return true;
}

/*
 * ----------------------------------------------------------------------
 *
 * OpenResource --
 *
 *    The OpenResource function opens a shared resource.
 *
 *    运行时已在本设备把分配打开（D3DDDI_OPENALLOCATIONINFO2
 *    里是本进程句柄），UMD 只从资源级私有数据（RKG_SURF_PRIV）还原 templat，
 *    走 resource_from_handle 借来导入（owned=0：最后一次 put 只 Unlock2、
 *    不 Deallocate）。OpenResource 失败后运行时不会再调
 *    DestroyResource，失败路径必须自清干净——本函数失败时不产生
 *    任何要收的资源（from_handle 失败自身已清、kmod 不留表项）。
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
OpenResource(D3D10DDI_HDEVICE hDevice,                            // IN
             __in const D3D10DDIARG_OPENRESOURCE *pOpenResource,  // IN
             D3D10DDI_HRESOURCE hResource,                        // IN
             D3D10DDI_HRTRESOURCE hRTResource)                    // IN
{
   Device *pDevice = CastDevice(hDevice);
   struct pipe_screen *screen = pDevice->screen;
   Resource *pResource = CastResource(hResource);
   const RKG_SURF_PRIV *surf;
   struct winsys_handle wh;
   struct pipe_resource templat;
   static unsigned bad_log = 0;

   /* 软件档（RK_D3D10_SW=1）保持桩行为。 */
   if (!pDevice->screen_cookie) {
      LOG_UNSUPPORTED_ENTRYPOINT();
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   LOG_ENTRYPOINT();

   if (pOpenResource->NumAllocations != 1 ||
       !pOpenResource->pOpenAllocationInfo2 ||
       !pOpenResource->pOpenAllocationInfo2[0].hAllocation ||
       !pOpenResource->pPrivateDriverData ||
       pOpenResource->PrivateDriverDataSize < sizeof(RKG_SURF_PRIV)) {
      if (SharedLogSlot(&bad_log)) {
         DebugPrintf("OpenResource #%u: bad args (NumAllocations=%u hAlloc=0x%x "
                     "privSize=%u need %u)\n", bad_log,
                     pOpenResource->NumAllocations,
                     pOpenResource->pOpenAllocationInfo2
                        ? pOpenResource->pOpenAllocationInfo2[0].hAllocation : 0,
                     pOpenResource->PrivateDriverDataSize,
                     (unsigned)sizeof(RKG_SURF_PRIV));
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   /* 判来源（SharedDesc.h 的 SourceOf）。长度够"头部 + 描述块"且描述块魔数是
    * 'D12S' 的（D3D12 用户态驱动建的资源、PanVK 导出的内存）走描述块一路，头部有效
    * 也一样，与 D3D12 打开方取同一段；头部标着呈现用途的表面（交换链缓冲、立体
    * 主表面）与其余资源（dwm 共享面、D3D11 建的共享资源）走下面的现有路径——判定、
    * 核对与日志都逐字节不变。软件档已在上面拦下，描述块一路只经 panfrost 屏。
    * 描述块不合格而头部魔数有效时退回头部一路（SharedDesc.h 的 SourceOfOpen），
    * 写一行退回的原因。 */
   {
      const D3DDDI_OPENALLOCATIONINFO2 *oai0 =
         &pOpenResource->pOpenAllocationInfo2[0];
      const d3d10umd_openpriv::OpenedAllocPriv2 ap0 =
         d3d10umd_openpriv::OpenedAllocPriv2Of(oai0->pPrivateDriverData,
                                               oai0->PrivateDriverDataSize);
      d3d10umd_shared_desc::Reject fallback;
      static unsigned fallback_log = 0;

      if (d3d10umd_shared_desc::SourceOfOpen(
             pOpenResource->pPrivateDriverData,
             (size_t)pOpenResource->PrivateDriverDataSize, ap0.priv2 != NULL,
             ap0.priv2 != NULL ? ap0.priv2->Size : 0, &fallback) ==
          d3d10umd_shared_desc::SOURCE_DESCRIPTION) {
         if (!OpenResourceWithSharedDesc(pDevice, pOpenResource, hResource,
                                         hRTResource, pResource)) {
            SetError(hDevice, E_OUTOFMEMORY);
         }
         return;
      }
      if (fallback.field != NULL && SharedLogSlot(&fallback_log)) {
         DebugPrintf("OpenResource #%u: D3D12 shared description not usable: "
                     "%s=%llu (%s) hAllocation=0x%x hRTResource=%p; the valid "
                     "RKG_SURF_PRIV head is used\n", fallback_log,
                     fallback.field, (unsigned long long)fallback.value,
                     fallback.reason != NULL ? fallback.reason : "(none)",
                     oai0->hAllocation, hRTResource.handle);
      }
   }

   /* RKG_SURF_PRIV 是跨进程来的（任何能建共享资源的进程都能塞），按不可信
    * 输入核。魔数 / 版本 / mip、层数、采样 / 行距对齐 / 线性
    * 交给 kmod 的 D3D 打开档核（pan_wddm_kmod.c 的 wddm_shared_priv_check 两种
    * 口径之一，与按 NT 句柄导入共用一份规则）：多 mip（1..15）、多层（1..2048）
    * 在这一档放行，每项不过 kmod 侧写一行原因（前 8 次全打，之后每 256 次一条）。
    * 宽高与行距的 DDI 上限留在前端——那是 D3D11 Texture2D 的能力上限，kmod 不
    * 掌握。单 mip 的行距够不够宽 / 对齐对不对仍由 pan_mod.c 的线性 explicit 布局
    * 核（"WSI pitch too small / not properly aligned"）；多 mip、多层走隐式的
    * 模板布局，行距不参与布局。 */
   surf = (const RKG_SURF_PRIV *)pOpenResource->pPrivateDriverData;
   /* AFBC 的修饰符与总长由本函数核（下一段），kmod 的 D3D 打开档还
    * 只认线性修饰符（不在本函数的范围）。交给它时把修饰符清零，其余字段
    * 照旧由它核——魔数、版本、mip / 层数、采样数、行距对齐都不变。 */
   const bool afbc = surf->Modifier == d3d10umd_afbc_primary::MODIFIER_AFBC;
   RKG_SURF_PRIV kmod_surf;
   const RKG_SURF_PRIV *kmod_surf_ptr = surf;
   if (afbc) {
      kmod_surf = *surf;
      kmod_surf.Modifier = DRM_FORMAT_MOD_LINEAR;
      kmod_surf_ptr = &kmod_surf;
   }
   const bool priv_fields_ok =
      pan_wddm_kmod_shared_priv_check_d3d_open(
         kmod_surf_ptr, (uint32_t)pOpenResource->PrivateDriverDataSize);
   if (!priv_fields_ok ||
       surf->Width == 0 || surf->Height == 0 ||
       surf->Width > RKG_SURF_MAX_DIM || surf->Height > RKG_SURF_MAX_DIM ||
       surf->Pitch == 0 || surf->Pitch > RKG_SURF_MAX_PITCH) {
      if (SharedLogSlot(&bad_log)) {
         DebugPrintf("OpenResource #%u: bad RKG_SURF_PRIV (magic=0x%08x ver=%u "
                     "mip=%u array=%u samples=%u %ux%u pitch %u mod 0x%llx)\n",
                     bad_log, surf->Magic, surf->Version, surf->MipLevels,
                     surf->ArraySize, surf->SampleCount, surf->Width,
                     surf->Height, surf->Pitch,
                     (unsigned long long)surf->Modifier);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   /* AFBC 的修饰符只认这一种，行距与总长按 panfrost 的布局函数重算
    * （与创建方逐字节一致）。修饰符不认识、行距对不上、不是单 mip/层/采样或
    * 分配短于总长时拒绝并写原因。 */
   const enum pipe_format fmt = FormatTranslate(
      (DXGI_FORMAT)surf->Format,
      !!(surf->BindFlags & D3D10_DDI_BIND_DEPTH_STENCIL));
   struct panfrost_afbc_primary_layout afbc_layout;
   uint64_t afbc_total = 0;

   if (surf->Modifier != DRM_FORMAT_MOD_LINEAR && !afbc) {
      if (SharedLogSlot(&bad_log)) {
         DebugPrintf("OpenResource #%u: unsupported modifier 0x%llx (only linear 0 "
                     "and AFBC 0x%llx), refuse\n", bad_log,
                     (unsigned long long)surf->Modifier,
                     (unsigned long long)d3d10umd_afbc_primary::MODIFIER_AFBC);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (afbc) {
      /* AFBC 只收七种格式；panfrost 的布局函数对其它可 AFBC 的
       * 格式也可能成功，所以在这里单独核，并写出对象、字段与取值。 */
      if (!d3d10umd_afbc_primary::FormatOk(surf->Format)) {
         if (SharedLogSlot(&bad_log)) {
            DebugPrintf("OpenResource #%u: AFBC surface format %s (DXGI %u) is "
                        "not one of the seven AFBC primary formats, refuse\n",
                        bad_log, util_format_name(fmt), surf->Format);
         }
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
      const enum panfrost_afbc_primary_status status =
         panfrost_afbc_primary_layout(screen, fmt, surf->Width, surf->Height,
                                      surf->Modifier, &afbc_layout);
      if (status != PANFROST_AFBC_PRIMARY_OK ||
          surf->MipLevels != 1 || surf->ArraySize != 1 || surf->SampleCount != 1) {
         if (SharedLogSlot(&bad_log)) {
            DebugPrintf("OpenResource #%u: AFBC surface rejected (layout %s, "
                        "%ux%u mip %u array %u samples %u fmt %s modifier 0x%llx), "
                        "refuse\n", bad_log, AfbcLayoutStatusName(status),
                        surf->Width, surf->Height, surf->MipLevels,
                        surf->ArraySize, surf->SampleCount, util_format_name(fmt),
                        (unsigned long long)surf->Modifier);
         }
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
      afbc_total = afbc_layout.total_size_B;
      if (surf->Pitch != afbc_layout.wsi_row_pitch_B) {
         if (SharedLogSlot(&bad_log)) {
            DebugPrintf("OpenResource #%u: AFBC pitch %u != layout WSI pitch %u "
                        "(%ux%u fmt %s), refuse\n", bad_log, surf->Pitch,
                        afbc_layout.wsi_row_pitch_B, surf->Width, surf->Height,
                        util_format_name(fmt));
         }
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
   }

   /* RKG_SURF_PRIV 里的格式是四种视频格式时走视频打开：两侧按同一模板（格式、宽、
    * 高、层数、绑定）算同一布局，借来的分配（wddm_owned = 0）按布局导入平面别名，
    * 核布局总大小不超过分配大小。放在下面的分配大小核对之前：视频打开缺分配级
    * 私有数据时拒绝（VideoFormat.h 的 vfmtCheckOpenAllocSize），通用路径缺它只记
    * 一行、不拒，两行结论相反。也在通用路径的未映射格式检查之前：FormatTranslate
    * 对视频格式返回 PIPE_FORMAT_NONE，那一项会把视频共享资源拒掉。修饰符与 AFBC 的
    * 核对在前面，视频格式带 AFBC 修饰符时在那里被拒（不是七种 AFBC 格式之一）。 */
   if (vfmtGetInfo(surf->Format)) {
      VideoResourceOpenShared(hDevice, pOpenResource, pResource);
      return;
   }

   /* Pitch × 块行数不得超过分配本身。分配级私有数据 RKG_ALLOC_PRIV2 由运行
    * 时随打开的分配还回（D3DDDI_OPENALLOCATIONINFO2.pPrivateDriverData），其 Size
    * 是 KMD 建分配时核过、并按它（4 KiB 取整）定分配大小的（driver/alloc.c
    * RkgAllocParsePriv / RkgDxgkCreateAllocation）。超了的话 AUTO_VA 会映出分配
    * 外、CPU 读回会越界。拿不到分配级私有数据时只记一行，不拒（回程是 [推断]，
    * 开发板实测如此；拒了反而挡住正常的打开）。
    * 同一份私有数据带创建方的 F_NO_CPU_VISIBLE 或 F_SCANOUT，写进打开行的 cpu_invisible。
    * 开发板实测：dwm 打开应用缓冲时这份数据都在（日志里从未出现 "carries no" 行）。 */
   bool cpu_invisible = false;
   /* 创建方的分配只能放在扫描段（可显示与不可 CPU 访问两位都带，或带主表面
    * 位）：由打开的分配级私有数据判定，交 kmod 的驻留管理决定宽限期。拿不到
    * RKG_ALLOC_PRIV2 时判定不了，按普通对象（传假）。 */
   bool scanout_only = false;
   const D3DDDI_OPENALLOCATIONINFO2 *oai = &pOpenResource->pOpenAllocationInfo2[0];
   const RKG_ALLOC_PRIV2 *ap =
      d3d10umd_openpriv::OpenedAllocPriv2Of(oai->pPrivateDriverData,
                                            oai->PrivateDriverDataSize).priv2;
   const bool ap_ok = ap != NULL;
   {
      /* 线性：行距 × 块行数（块压缩格式一行块覆盖 4 个像素行，与创建方
       * panfrost_wddm_shared_linear_layout 的行数同口径）。 */
      uint64_t need = afbc ? afbc_total
                           : (uint64_t)surf->Pitch *
                                util_format_get_nblocksy(fmt, surf->Height);
      if (ap_ok) {
         if (afbc) {
            /* AFBC 的长度按总长核（修饰符与行距上面已核过）。 */
            const d3d10umd_afbc_primary::OpenCheck oc =
               d3d10umd_afbc_primary::OpenCheckFor(
                  surf->Modifier, surf->Pitch, afbc_layout.wsi_row_pitch_B,
                  ap->Size, afbc_total);
            if (oc != d3d10umd_afbc_primary::OPEN_OK) {
               if (SharedLogSlot(&bad_log)) {
                  DebugPrintf("OpenResource #%u: AFBC allocation check failed: %s "
                              "(pitch %u, allocation %llu, layout total %llu), "
                              "refuse\n", bad_log,
                              d3d10umd_afbc_primary::OpenCheckName(oc),
                              surf->Pitch, (unsigned long long)ap->Size,
                              (unsigned long long)afbc_total);
               }
               SetError(hDevice, E_OUTOFMEMORY);
               return;
            }
         } else if (need > ap->Size) {
            if (SharedLogSlot(&bad_log)) {
               DebugPrintf("OpenResource #%u: RKG_SURF_PRIV pitch %u x %u block "
                           "rows (height %u) = %llu > allocation size %llu, "
                           "refuse\n", bad_log, surf->Pitch,
                           util_format_get_nblocksy(fmt, surf->Height),
                           surf->Height, (unsigned long long)need,
                           (unsigned long long)ap->Size);
            }
            SetError(hDevice, E_OUTOFMEMORY);
            return;
         }
         cpu_invisible = d3d10umd_policy::AllocPrivCpuInvisible(ap->Base.Flags);
         scanout_only = d3d10umd_policy::AllocPrivScanoutOnly(ap->Base.Flags);
      } else {
         static unsigned no_priv2_log = 0;
         if (SharedLogSlot(&no_priv2_log)) {
            DebugPrintf("OpenResource #%u: opened allocation carries no "
                        "RKG_ALLOC_PRIV2 (%p, %u bytes); size not cross-checked\n",
                        no_priv2_log, oai->pPrivateDriverData,
                        oai->PrivateDriverDataSize);
         }
      }
   }

   /* 多 mip、多层的打开必须拿得到分配级私有数据——panfrost 的
    * 模板路线要拿它核"算出的总大小不超过分配大小"（winsys_handle.size 取它，
    * 见下面 wh 的填法），拿不到就没得核，拒。单 mip、单层沿用上面"只记一行、
    * 不拒"的口径；开发板实测：dwm 打开应用缓冲时这份数据都在。 */
   const bool multi_shape = surf->MipLevels > 1 || surf->ArraySize > 1;
   if (multi_shape && !ap_ok) {
      if (SharedLogSlot(&bad_log)) {
         DebugPrintf("OpenResource #%u: %u mips x %u layers cannot be "
                     "cross-checked without RKG_ALLOC_PRIV2 (%p, %u bytes), "
                     "refuse\n", bad_log, surf->MipLevels, surf->ArraySize,
                     oai->pPrivateDriverData, oai->PrivateDriverDataSize);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   /* 立体位是跨进程来的不可信输入：带位的资源必须是线性、单 mip、单采样、
    * 两层，RightOffset 与分配大小按内核同一公式核过才还原成立体主表面。
    * 不带位的资源不看这些新增项，非立体路径不变。 */
   const bool open_stereo_bit = (surf->Flags & RKG_SURF_PRIV_F_STEREO) != 0;
   bool open_stereo = false;
   if (open_stereo_bit && !ap_ok) {
      if (SharedLogSlot(&bad_log)) {
         DebugPrintf("OpenResource #%u: stereo surface cannot be cross-checked "
                     "without RKG_ALLOC_PRIV2 (%p, %u bytes), refuse "
                     "(hAllocation=0x%x Flags=0x%x ArraySize=%u)\n", bad_log,
                     oai->pPrivateDriverData, oai->PrivateDriverDataSize,
                     oai->hAllocation, surf->Flags, surf->ArraySize);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   if (open_stereo_bit) {
      const d3d10umd_stereo_primary::OpenStereoVerdict open_verdict =
         d3d10umd_stereo_primary::OpenStereoFor(
            surf->Flags, surf->Modifier, surf->ArraySize, surf->MipLevels,
            surf->SampleCount, surf->Pitch, surf->Height, surf->RightOffset,
            ap->Size);
      if (open_verdict != d3d10umd_stereo_primary::OPEN_STEREO_OK) {
         if (SharedLogSlot(&bad_log)) {
            DebugPrintf("OpenResource #%u: stereo surface rejected: %s "
                        "(hAllocation=0x%x %ux%u pitch %u mod 0x%llx mip %u "
                        "array %u samples %u Flags=0x%x RightOffset=%u "
                        "allocation %llu)\n", bad_log,
                        d3d10umd_stereo_primary::OpenStereoVerdictName(open_verdict),
                        oai->hAllocation, surf->Width, surf->Height, surf->Pitch,
                        (unsigned long long)surf->Modifier, surf->MipLevels,
                        surf->ArraySize, surf->SampleCount, surf->Flags,
                        surf->RightOffset, (unsigned long long)ap->Size);
         }
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
      open_stereo = true;
   }

   memset(&templat, 0, sizeof templat);
   /* 目标照层数还原，与创建方（translate_texture_target：
    * D3D10DDIRESOURCE_TEXTURE2D 且 ArraySize > 1 → PIPE_TEXTURE_2D_ARRAY）同口径。
    * 目标必须与创建方的类型一致，否则 ResourceCopy 的
    * assert(dst_resource->target == src_resource->target) 触发。单 mip、单层
    * 还原出的三个值不变。 */
   const d3d10umd_policy::SharedOpenShape shape =
      d3d10umd_policy::SharedOpenShapeOf(surf->ArraySize, surf->MipLevels);
   templat.target = (enum pipe_texture_target)shape.target;
   templat.format = fmt;
   templat.width0 = surf->Width;
   templat.height0 = surf->Height;
   templat.depth0 = 1;
   /* mip、层数照私有数据还原（kmod 打开档已核 1..15 / 1..2048），
    * panfrost 的模板路线按它重算布局；这两个数由上面那个纯
    * 函数一起给 */
   templat.array_size = shape.array_size;
   templat.last_level = shape.last_level;
   templat.nr_samples = 1;
   templat.nr_storage_samples = 1;
   /* 打开路径能还原的共享资源只有二维纹理（SharedAllocShapeOk / kmod 打开档
    * 的维度判定），UAV 绑定按纹理报成着色器图像。 */
   templat.bind = translate_resource_flags(surf->BindFlags,
                                           D3D10DDIRESOURCE_TEXTURE2D);
   templat.usage = PIPE_USAGE_DEFAULT;
   /* 创建方记下的 CPU 映射不了的分配：同 CreateSharedResource，交驱动经暂存
    * 资源映射。 */
   if (cpu_invisible)
      templat.flags |= PIPE_RESOURCE_FLAG_UNMAPPABLE;

   if (templat.format == PIPE_FORMAT_NONE ||
       !screen->is_format_supported(screen, templat.format, templat.target,
                                    templat.nr_samples,
                                    templat.nr_storage_samples,
                                    templat.bind)) {
      if (SharedLogSlot(&bad_log)) {
         DebugPrintf("OpenResource #%u: unsupported format %s (DXGI %u)\n", bad_log,
                     util_format_name(templat.format), surf->Format);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   memset(&wh, 0, sizeof wh);
   wh.type = WINSYS_HANDLE_TYPE_WDDM_ALLOCATION;
   wh.handle =
      (void *)(uintptr_t)pOpenResource->pOpenAllocationInfo2[0].hAllocation;
   wh.stride = surf->Pitch;
   /* 多 mip、多层的"分配大小"取分配级私有数据记的那份（创建方
    * 按 panfrost 布局算的总大小），panfrost 的模板路线核"算出的总大小不超过它"。
    * 单 mip、单层是行距 × 块行数（与上面的长度核对同口径）。AFBC 给布局的
    * 总长（创建方的 winsys_handle.size 也是它）。 */
   wh.size = afbc ? afbc_total
                  : (multi_shape ? ap->Size
                                 : (uint64_t)surf->Pitch *
                                      util_format_get_nblocksy(fmt, surf->Height));
   wh.modifier = surf->Modifier;   /* 线性，或 AFBC 的那一种修饰符 */
   wh.array_stride = open_stereo ? surf->RightOffset : 0;
   wh.wddm_owned = 0;              /* 借来：最后一次 put 只 Unlock2 */
   wh.wddm_hrt_resource = NULL;
   /* 只能放在扫描段的分配（见上面 scanout_only 的判定）：驻留管理按它取
    * 固定 1 s 宽限期。 */
   wh.wddm_scanout_only = scanout_only ? 1u : 0u;

   memset(pResource, 0, sizeof *pResource);
   pResource->Format = (DXGI_FORMAT)surf->Format;
   pResource->MipLevels = surf->MipLevels;   /* 照私有数据还原 */
   pResource->MiscFlags = surf->MiscFlags;   /* 创建方记的值 */
   pResource->BindFlags = surf->BindFlags;
   pResource->buffer = false;
   pResource->shared = true;
   pResource->hRTResource = NULL;
   pResource->hAllocation =
      pOpenResource->pOpenAllocationInfo2[0].hAllocation;
   pResource->stereo_primary = open_stereo;
   pResource->resource =
      screen->resource_from_handle(screen, &templat, &wh, PIPE_USAGE_DEFAULT);
   if (!pResource->resource) {
      if (SharedLogSlot(&bad_log)) {
         DebugPrintf("OpenResource #%u: resource_from_handle failed "
                     "(hAllocation=0x%x %ux%u pitch %u)\n", bad_log,
                     pOpenResource->pOpenAllocationInfo2[0].hAllocation,
                     surf->Width, surf->Height, surf->Pitch);
      }
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (!AllocTransfers(pResource, surf->MipLevels * surf->ArraySize)) {
      if (SharedLogSlot(&bad_log)) {
         DebugPrintf("OpenResource #%u: out of memory for %u mapping records, "
                     "refuse (hAllocation=0x%x)\n", bad_log,
                     surf->MipLevels * surf->ArraySize,
                     pOpenResource->pOpenAllocationInfo2[0].hAllocation);
      }
      /* 打开失败时运行时不调 DestroyResource：借来的 BO 在这里放（只 Unlock2） */
      pipe_resource_reference(&pResource->resource, NULL);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   /* 打开共享资源同样设属主——借来导入的分配在前端这里第一次
    * 知道它属于哪个 D3D 资源（kmod 导入时属主是 0，用途按标签）。 */
   SetAllocationOwner(pDevice, pResource->resource,
                      (uint64_t)(uintptr_t)hResource.pDrvPrivate);

   /* 同上一条：打开来的分配是本进程建的那一份时认出来并记一次打开方引用 */
   if (OwnHandlesOpenKind(pResource->hAllocation) ==
       d3d10umd_shared_desc::OWN_OPEN_SELF)
      OwnHandlesLogSelfOpen(pResource->hAllocation);
   OwnHandlesAdd(pResource->hAllocation, false);

   static unsigned ok_log = 0;
   if (SharedLogSlot(&ok_log)) {
      /* 单 mip、单层保持原行原文；多 mip、多层级在中间补 mips/array 两个数 */
      if (multi_shape) {
         DebugPrintf("OpenResource #%u: opened %ux%u mips %u array %u pitch %u "
                     "hAllocation=0x%x hRTResource=%p cpu_invisible=%d\n", ok_log,
                     surf->Width, surf->Height, surf->MipLevels, surf->ArraySize,
                     surf->Pitch,
                     pOpenResource->pOpenAllocationInfo2[0].hAllocation,
                     hRTResource.handle, cpu_invisible ? 1 : 0);
      } else {
         DebugPrintf("OpenResource #%u: opened %ux%u pitch %u hAllocation=0x%x "
                     "hRTResource=%p cpu_invisible=%d\n", ok_log,
                     surf->Width, surf->Height, surf->Pitch,
                     pOpenResource->pOpenAllocationInfo2[0].hAllocation,
                     hRTResource.handle, cpu_invisible ? 1 : 0);
      }
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyResource --
 *
 *    The DestroyResource function destroys the specified resource
 *    object. The resource object can be destoyed only if it is not
 *    currently bound to a display device, and if all views that
 *    refer to the resource are also destroyed.
 *
 * ----------------------------------------------------------------------
 */


void APIENTRY
DestroyResource(D3D10DDI_HDEVICE hDevice,       // IN
                D3D10DDI_HRESOURCE hResource)   // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   Resource *pResource = CastResource(hResource);

   if (pResource->so_target) {
      pipe_so_target_reference(&pResource->so_target, NULL);
   }

   for (UINT SubResource = 0; SubResource < pResource->NumSubResources; ++SubResource) {
      if (pResource->transfers[SubResource]) {
         if (pResource->buffer) {
            pipe_buffer_unmap(pipe, pResource->transfers[SubResource]);
         } else {
            pipe_texture_unmap(pipe, pResource->transfers[SubResource]);
         }
         pResource->transfers[SubResource] = NULL;
      }
   }
   free(pResource->transfers);
   pResource->transfers = NULL;

   /* 摘空还挂着的视图（DDI 不许资源先于视图销毁，防御）。
    * 放掉的是本槽当前持有的身份，不换回轮换前的身份：运行时按本槽 hRTResource
    * 销毁的是本槽当前关联的分配（轮换时随身份一起前移，Rotate.cpp 已把 BO 的
    * 销毁句柄改成本槽的），换回别的身份会让存活的槽留下一块已销毁、已解映射的
    * 分配（RotateIdentity.h 的"销毁句柄跟着槽走"）。 */
   ResourceDetachViews(pResource);

   if (pResource->shared) {
      /* 导入 BO 的最后一次
       * pan_kmod_bo_put 必须在 DestroyResource 返回前发生——自有 BO 晚了会
       * 拿已回收的 hRTResource 发 Deallocate2，借来 BO 的 Unlock2 会打在
       * 已关的句柄上。panfrost 的 flush 提交全部批次并在提交后同步放掉
       * 批次的 BO 引用（CPU 侧；不等 GPU——没批可交时不建空批），随后 unreference 资源时引用归零，kmod 按归属发
       * Deallocate2（自有）或 Unlock2（借来）。GPU 还在用的分配由 VidMm
       * 随 Deallocate2(Flags 0) 推迟真正销毁，现有口径。 */
      pipe->flush(pipe, NULL, 0);
   }

   /* 视频格式资源与解码缓冲的私有区收尾（毁一处分流）。
    * 平面别名各自持有的引用在这里放掉，槽的 resource 持有的那一次亮度别名
    * 引用随下面通用路径 pipe_resource_reference 放（引用规则见
    * VideoResourceSlot.h）；建方的整份分配随最后一个 owned BO 的最后一次放按
    * BO 记的销毁句柄（身份所在槽的 hRTResource）发 Deallocate2。非视频资源
    * video 为空，这里什么都不做。 */
   if (pResource->video)
      VideoResourceDestroy(CastDevice(hDevice), pipe, pResource);

   /* 视频处理硬件（RGA3）用过这份普通纹理：先 CPU 等跟踪的作业、解映射它为
    * 这块纹理建的 32 位地址，再释放跟踪槽。在放 pipe 资源（分配）之前做。 */
   VideoVpHwResourceDestroy(CastDevice(hDevice), pResource);

   /* 放资源之前把属主清 0——解除映射（事件 3）按登记记录里的
    * 值报，不清的话最后一条会把已经销毁的 D3D 资源句柄再报一次。清 0 之后用途
    * 回到 BO 标签定的内部用途，随后 BO 释放时照实报解除。 */
   /* 平铺资源：先等 GPU 空闲（提交、上下文栅栏、VM 时间线、分页队列都到点），
    * 再放映射表；预留段随下面的 unref 放掉。未完成的访问不能落到已释放的地址
    * 上。 */
   if (pResource->tiled || pResource->tile_pool)
      TiledResourceDestroy(pipe, pResource);

   SetAllocationOwner(CastDevice(hDevice), pResource->resource, 0);

   /* 共享资源 flush 之后本槽应是 pipe_resource 的最后一个持有者：别处（设备上
    * 还绑着的帧缓冲、别的对象）还持有时，下面这次放不是最后一次，BO 的最后一次
    * 放晚于本入口返回（销毁句柄由下面的"忘掉句柄"改为按句柄表）。写出对象、
    * 句柄与引用计数（第一次写全，之后限频），供上板核对。 */
   if (pResource->shared && pResource->resource &&
       p_atomic_read(&pResource->resource->reference.count) > 1) {
      static unsigned late_log = 0;
      if (d3d10umd_log_slot(&late_log)) {
         DebugPrintf("DestroyResource #%u: shared resource %p hAllocation=0x%x "
                     "hRTResource=%p still has %d reference(s) after the flush; "
                     "the allocation is released after DestroyResource returns\n",
                     late_log, (void *)pResource, (unsigned)pResource->hAllocation,
                     pResource->hRTResource,
                     (int)p_atomic_read(&pResource->resource->reference.count));
      }
   }

   /* 本进程共享分配句柄的引用与归属（见上面 own_handles 那一段）：先定这一档，
    * 再放引用。创建方这一档的交接在放引用之后的 forget 里（kmod 判出这块 BO 也
    * 被本进程打开过就把归属交还），行里的档位用来对上板读数。 */
   if (pResource->shared && pResource->hAllocation != 0) {
      const bool creator = pResource->hRTResource != NULL;
      const d3d10umd_shared_desc::OwnRelease kind =
         OwnHandlesReleaseKind(pResource->hAllocation, creator);
      const bool known = OwnHandlesDrop(pResource->hAllocation, creator);
      static unsigned release_log = 0;
      if (known && kind != d3d10umd_shared_desc::OWN_RELEASE_BORROWED &&
          SharedLogSlot(&release_log)) {
         static const char *const names[] = {"OWNED", "DISOWN", "BORROWED"};
         DebugPrintf("DestroyResource #%u: shared allocation 0x%x released as %s "
                     "(%s, hRTResource=%p)%s\n", release_log,
                     pResource->hAllocation, names[(unsigned)kind],
                     creator ? "creator" : "opened", pResource->hRTResource,
                     kind == d3d10umd_shared_desc::OWN_RELEASE_DISOWN
                        ? "; an opened alias is still alive, the last release only "
                          "unlocks the allocation"
                        : "");
      }
   }

   pipe_resource_reference(&pResource->resource, NULL);

   /* 运行时在本入口返回后回收本槽的 hRTResource，之后可能把同一个值交给新资源。
    * 仍以它为销毁句柄的自有 BO（拷贝式轮换后留在别的槽里的，或上面那次放之后
    * 还有别处引用的）改为按分配句柄表销毁，最后一次放不再拿这个句柄发
    * Deallocate2（RotateIdentity.h 的"销毁句柄跟着运行时的轮换走"）。本槽放掉的
    * 那块若已在上面那次放里销毁，就不在表里。 */
   if (pResource->shared && pResource->hRTResource && CastDevice(hDevice)->screen_cookie)
      (void)panfrost_wddm_forget_rt_resource(pipe->screen, pResource->hRTResource);
}


/* SetResourceMinLOD 的实现。值记在 panfrost 资源上
 *（panfrost_resource_set_min_lod），采样下限在纹理描述符的 Minimum LOD
 * 里生效（小数取值随三线混合，D3D11 规范 5.8.3 / 5.8.4；下限越过视图
 * 覆盖范围的"空白集"是已知偏差，见 rk3588gpu-win/docs/d3d11/pipeline/min-lod/design.md）。
 *
 * 选型的三个核点：
 *   - pipe_sampler_view 只有整数级的 first_level / last_level（p_state.h），
 *     没有可放小数下限的字段；
 *   - NIR 纹理指令有 nir_tex_src_min_lod，panfrost 的 bifrost/valhall 编译
 *     路径没有任何代码收这个源（nir.h 有定义、compiler/ 无引用）；
 *   - 采样器变体按纹理与采样器对出，D3D 的采样指令里 t 槽与 s 槽虽然是
 *     立即数（每条固定），但 SetResourceMinLOD 在绑定之后随时改值，变体
 *     要随每次改值失效重建，这条路又重又易漏。
 *
 * 运行时不核 MinLOD 的取值域（有效域 [0, mip 级数]，SetResourceMinLOD 的
 * API 说明），void 入口也回不了错——域外的负数与非数照记，换算一侧按
 * "不夹"处理（pan_min_lod.h）。值记在资源上不跟 BO，资源还没建好 BO
 * （创建失败等）也一样收。软件屏（screen_cookie 为空，softpipe）不调
 * panfrost 的口：softpipe 的采样没有资源级 min LOD，不改采样。
 * 一行日志写明值，探针的 min_lod 子测试在软件屏走"未生效"
 * 分支。 */
void APIENTRY
SetResourceMinLOD(D3D10DDI_HDEVICE hDevice,     // IN
                  D3D10DDI_HRESOURCE hResource, // IN
                  FLOAT MinLOD)                 // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   Resource *pResource = CastResource(hResource);

   /* 关键行限频：入口本身无拒绝，值域外也不拦（换算按"不夹"），运行时
    * 与探针调用频率都不高；前 8 条全打、之后每 256 条一条，同共享路径的
    * 限频口径。 */
   static unsigned log_cnt = 0;
   if (SharedLogSlot(&log_cnt)) {
      DebugPrintf("SetResourceMinLOD: hResource=%p minLOD=%g panfrost=%d\n",
                  hResource.pDrvPrivate, MinLOD,
                  (pDevice && pDevice->screen_cookie) ? 1 : 0);
   }

   if (pDevice && pDevice->screen_cookie && pResource) {
      panfrost_resource_set_min_lod(pResource->resource, MinLOD);
   }
}


/* DONOTWAIT 的"还在画"出口（限频记一行，应用轮询时每秒可达上千次）。行里写
 * 被拒的对象（资源与分配句柄、子资源）、判跨进程共享用的两个标志字段与原因；
 * detail 不空时接在原因后面（panfrost 的报忙说明，见 panfrost_map_busy_describe）。 */
static void
MapStillDrawing(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource,
                const Resource *pResource, UINT SubResource, const char *why,
                const char *detail = NULL)
{
   static unsigned log_n = 0;
   const bool has_detail = detail && detail[0];

   if (d3d10umd_log_slot(&log_n)) {
      DebugPrintf("ResourceMap #%u: DONOTWAIT and the resource is still in use (%s%s%s): "
                  "hResource=%p hAllocation=0x%x SubResource=%u MiscFlags=0x%x "
                  "BindFlags=0x%x, reporting DXGI_DDI_ERR_WASSTILLDRAWING\n", log_n,
                  why, has_detail ? ": " : "", has_detail ? detail : "",
                  hResource.pDrvPrivate, pResource->hAllocation, SubResource,
                  pResource->MiscFlags, pResource->BindFlags);
   }
   SetError(hDevice, DXGI_DDI_ERR_WASSTILLDRAWING);
}


/* 详细档的映射进出行。开发板录屏的进程停在一次
 * ResourceMap 里 30 s，日志末尾只有入口名，看不出这次是 DONOTWAIT 还是阻塞、
 * 前几次报忙的原因、映射有没有回来。详细开关打开时（Debug.h；录屏的 capprobe
 * 带 RK_UMD_VERBOSE=1）：
 *   - 阻塞的映射（不带 DONOTWAIT）在入口行之后写一行 "ResourceMap: blocking …"
 *     （资源、子资源、映射类型与标志）。进程停在阻塞映射里时这是日志的倒数
 *     几行，后面跟着 panfrost 读回等待的"还在等"行（pan_resource.c）。
 *   - 每次返回写一行 "ResourceMap -> <结果> …"：ok / still drawing（带原因与
 *     panfrost 的报忙说明）/ failed hr / device lost，带资源、子资源、映射类型、
 *     标志与耗时毫秒数。最后一个入口行后面没有这一行 = 那次映射没有返回。
 * 开关关着时只有一次 d3d10umd_log_verbose 的判断。 */
struct MapTrace {
   bool on;
   LARGE_INTEGER t0;
   D3D10DDI_HRESOURCE hResource;
   UINT SubResource;
   UINT DDIMap;
   UINT Flags;
   const char *outcome;
   const char *why;
   HRESULT hr;
   char detail[448];   /* = PAN_MAP_WAIT_NOTE_MAX（pan_resource_map_fail.h） */

   MapTrace(D3D10DDI_HRESOURCE h, UINT sub, UINT map, UINT flags)
      : on(d3d10umd_log_verbose() != 0), hResource(h), SubResource(sub),
        DDIMap(map), Flags(flags), outcome("ok"), why(""), hr(S_OK)
   {
      detail[0] = '\0';
      if (!on)
         return;
      QueryPerformanceCounter(&t0);
      if (!(flags & D3D10_DDI_MAP_FLAG_DONOTWAIT)) {
         DebugPrintfV("ResourceMap: blocking hResource=%p SubResource=%u "
                      "map=%u flags=0x%x\n", h.pDrvPrivate, sub, map, flags);
      }
   }

   void StillDrawing(const char *reason)
   {
      outcome = "still drawing";
      why = reason;
   }

   void Failed(HRESULT result)
   {
      outcome = "failed";
      hr = result;
   }

   ~MapTrace()
   {
      if (!on)
         return;

      LARGE_INTEGER t1, freq;
      QueryPerformanceCounter(&t1);
      QueryPerformanceFrequency(&freq);
      const double ms = freq.QuadPart
                           ? (double)(t1.QuadPart - t0.QuadPart) * 1000.0 /
                                (double)freq.QuadPart
                           : 0.0;
      const bool still = strcmp(outcome, "still drawing") == 0;
      const bool failed = strcmp(outcome, "failed") == 0;
      char hrtext[32] = "";

      if (failed)
         _snprintf(hrtext, sizeof hrtext, " hr=0x%08lx", (unsigned long)hr);
      DebugPrintfV("ResourceMap -> %s%s%s%s%s%s hResource=%p SubResource=%u "
                   "map=%u flags=0x%x ms=%.3f\n", outcome,
                   still ? " (" : "", still ? why : "",
                   still && detail[0] ? ": " : "", still ? detail : "",
                   still ? ")" : hrtext, hResource.pDrvPrivate, SubResource,
                   DDIMap, Flags, ms);
   }
};


/*
 * ----------------------------------------------------------------------
 *
 * ResourceMap --
 *
 *    The ResourceMap function maps a subresource of a resource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceMap(D3D10DDI_HDEVICE hDevice,                                // IN
            D3D10DDI_HRESOURCE hResource,                            // IN
            UINT SubResource,                                        // IN
            D3D10_DDI_MAP DDIMap,                                    // IN
            UINT Flags,                                              // IN
            __out D3D10DDI_MAPPED_SUBRESOURCE *pMappedSubResource)   // OUT
{
   LOG_ENTRYPOINT();
   MapTrace trace(hResource, SubResource, (UINT)DDIMap, Flags);

   Device *pDevice = CastDevice(hDevice);
   struct pipe_context *pipe = pDevice->pipe;
   Resource *pResource = CastResource(hResource);
   struct pipe_resource *resource = pResource->resource;

   unsigned usage;
   switch (DDIMap) {
   case D3D10_DDI_MAP_READ:
      usage = PIPE_MAP_READ;
      break;
   case D3D10_DDI_MAP_READWRITE:
      usage = PIPE_MAP_READ | PIPE_MAP_WRITE;
      break;
   case D3D10_DDI_MAP_WRITE:
      usage = PIPE_MAP_WRITE;
      break;
   case D3D10_DDI_MAP_WRITE_DISCARD:
      usage = PIPE_MAP_WRITE;
      if (resource->last_level == 0 && resource->array_size == 1) {
         usage |= PIPE_MAP_DISCARD_WHOLE_RESOURCE;
      } else {
         usage |= PIPE_MAP_DISCARD_RANGE;
      }
      break;
   case D3D10_DDI_MAP_WRITE_NOOVERWRITE:
      usage = PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED;
      break;
   default:
      assert(0);
      trace.Failed(E_INVALIDARG);
      return;
   }

   assert(SubResource < pResource->NumSubResources);

   unsigned level;
   struct pipe_box box;
   subResourceBoxD3d(pResource, SubResource, &level, &box);

   assert(!pResource->transfers[SubResource]);

   /* D3D10_DDI_MAP_FLAG_DONOTWAIT——资源还在被 GPU 用
    * 就不阻塞，经 pfnSetErrorCb 报 DXGI_DDI_ERR_WASSTILLDRAWING，应用自己轮询。两层判忙：跨进程共享资源的上下文
    * 屏障没立即满足（SharedSyncBeforeCpuAccess nowait），和 panfrost 的映射要等 GPU
    *（PIPE_MAP_DONTBLOCK：panfrost_ptr_map 返回 NULL，见 pan_resource.c）。
    * 报忙时 transfers[] 保持 NULL、不映射，运行时不会再来 Unmap。 */
   const bool dontwait = (Flags & D3D10_DDI_MAP_FLAG_DONOTWAIT) != 0;
   if (dontwait) {
      usage |= PIPE_MAP_DONTBLOCK;
   }

   /* 映射跨进程共享的资源 = CPU 直接读写它，先越过运行时排在本上下文上的等待
    * （SharedSync.h；本进程自建、不带共享与呈现位的资源不做屏障，只按下面
    * panfrost 的映射判忙）；NOOVERWRITE（UNSYNCHRONIZED）本就不同步，跳过。屏障不放行
    * 时不映射：设备已移除（屏障已交 CheckDeviceLost 报 DEVICEREMOVED）就直接返回，
    * 否则是 DONOTWAIT 没到点，报"还在画"。 */
   if (!SharedSyncBeforeCpuAccess(pDevice, pResource, NULL,
                                  (usage & PIPE_MAP_UNSYNCHRONIZED) != 0, __func__,
                                  dontwait)) {
      if (pDevice->DeviceLost) {
         trace.outcome = "device lost";
         return;
      }
      if (dontwait) {
         trace.StillDrawing("shared barrier not yet satisfied");
         MapStillDrawing(hDevice, hResource, pResource, SubResource,
                         "shared barrier not yet satisfied");
      } else {
         /* 同步映射的屏障不设上限，只有等待原语自身超时才到这里 */
         static unsigned sync_fail_log = 0;
         if (d3d10umd_log_slot(&sync_fail_log)) {
            DebugPrintf("ResourceMap #%u: shared barrier did not complete, map refused: "
                        "hResource=%p hAllocation=0x%x SubResource=%u reporting E_FAIL\n",
                        sync_fail_log, hResource.pDrvPrivate, pResource->hAllocation,
                        SubResource);
         }
         trace.Failed(E_FAIL);
         SetError(hDevice, E_FAIL);
      }
      return;
   }

   /* 视频 → CPU：视频格式资源还要等最后一次写它的解码
    * 作业；DONOTWAIT 的映射遇到未满足的点按"还在画"处理。 */
   if (!VideoSyncBeforeCpuAccess(pDevice, pResource, __func__, dontwait)) {
      trace.StillDrawing("video fence not yet satisfied");
      MapStillDrawing(hDevice, hResource, pResource, SubResource,
                      "video fence not yet satisfied");
      return;
   }

   void *map;
   if (pResource->buffer) {
      map = pipe->buffer_map(pipe,
                             resource,
                             level,
                             usage,
                             &box,
                             &pResource->transfers[SubResource]);
   } else {
      map = pipe->texture_map(pipe,
                              resource,
                              level,
                              usage,
                              &box,
                              &pResource->transfers[SubResource]);
   }
   if (!map) {
      /* 映射失败先查设备丢失（MapFailed）——设备已移除时 Lock2 回
       * STATUS_DEVICE_REMOVED、映射返回 NULL；DONOTWAIT 也一样（否则会一直报"还在画"，
       * 轮询方转不出来）。没丢：DONOTWAIT 照旧报"还在画"，其余照旧 E_FAIL。 */
      HRESULT hr = MapFailed(pDevice, d3d10umd_policy::MAPCALL_RESOURCE_MAP, dontwait,
                             "ResourceMap");
      if (hr == DXGI_DDI_ERR_WASSTILLDRAWING) {
         /* PIPE_MAP_DONTBLOCK 的约定：要等 GPU 就返回 NULL（panfrost 在返回前已把
          * 访问它的待提交批异步交出，下一次轮询能看到完成）。panfrost 的报忙说明
          * （为什么忙、等的点与读数、点交没交出）接在原因后面 */
         trace.StillDrawing("driver map would block");
         panfrost_map_busy_describe(pipe, trace.detail, sizeof trace.detail);
         MapStillDrawing(hDevice, hResource, pResource, SubResource,
                         "driver map would block", trace.detail);
         return;
      }
      if (pDevice->DeviceLost)
         trace.outcome = "device lost";
      else
         trace.Failed(hr);
      SetError(hDevice, hr);
      return;
   }

   pMappedSubResource->pData = map;
   pMappedSubResource->RowPitch = pResource->transfers[SubResource]->stride;
   pMappedSubResource->DepthPitch = pResource->transfers[SubResource]->layer_stride;

    /* 视频格式资源（NV12、P010、YUY2、AYUV，非解码缓冲）的
     * 映射口径按 VideoFormat.h 覆写 RowPitch / DepthPitch（pData 指层起点、
     * RowPitch = 行距、DepthPitch = 层大小；resource 即亮度别名，pData 已是层起点，
     * 同一份分配的整块映射里 UV 在 pData + RowPitch × Height）。非视频路径逐位不变。
     * Unmap 无需分流：通用 ResourceUnmap 释放的正是这里记在 transfers[SubResource]
     * 的亮度别名 transfer，两平面同一 BO，一次 unmap 冲刷含 UV。 */
    if (pResource->video && !pResource->video->is_buffer)
       VideoResourceMapFillRowDepth(pResource, SubResource, pMappedSubResource);


   /* 检查点。staging 等待在 texture_map 内部：flush_writer
    * 的提交失败会置 reset_status（判得到）；bo_wait 的 -ENODEV 只放行不
    * 置位——会等 GPU 的映射（staging 的 READ / WRITE /
    * READWRITE，即非 DISCARD、非 NOOVERWRITE）传 poll，再查最后提交点的
    * fence 补上；DISCARD / NOOVERWRITE 是热路径，不 flush 不查。丢失后映射
    * 照给（内容不保证，learn ResourceMap：可报 D3DDDIERR_DEVICEREMOVED，
    * 上报后运行时不会再调 ResourceUnmap）。 */
   CheckDeviceLost(pDevice, "ResourceMap",
                   !(usage & (PIPE_MAP_UNSYNCHRONIZED |
                              PIPE_MAP_DISCARD_WHOLE_RESOURCE |
                              PIPE_MAP_DISCARD_RANGE)));
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceUnmap --
 *
 *    The ResourceUnmap function unmaps a subresource of a resource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceUnmap(D3D10DDI_HDEVICE hDevice,      // IN
              D3D10DDI_HRESOURCE hResource,  // IN
              UINT SubResource)              // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   Resource *pResource = CastResource(hResource);

   assert(SubResource < pResource->NumSubResources);

   if (pResource->transfers[SubResource]) {
      if (pResource->buffer) {
         pipe_buffer_unmap(pipe, pResource->transfers[SubResource]);
      } else {
         pipe_texture_unmap(pipe, pResource->transfers[SubResource]);
      }
      pResource->transfers[SubResource] = NULL;
   }
}


/* 拷贝入口的缺省日志：每进程前 8 次各一行（之后每 256 次一行），写明入口、
 * 两边的句柄、分配、子资源与区域。运行库在独占全屏读回前缓冲时，同格式同尺寸
 * 的直拷按 WDK 文档走 ResourceCopyRegion 而不是 pfnBlt；这条入口也要能在缺省
 * 日志里看到，下一次上板才能判断运行库调没调到驱动。 */
static void
CopyEntryNote(const char *entry, const Resource *dst, unsigned dst_sub,
              int dx, int dy, int dz, const Resource *src, unsigned src_sub,
              const D3D10_DDI_BOX *box)
{
   static unsigned counter = 0;

   if (!SharedLogSlot(&counter))
      return;
   DebugPrintf("CopyEntry #%u: %s dst=%p alloc=0x%x sub=%u at=(%d,%d,%d) "
               "%ux%ux%u %s | src=%p alloc=0x%x sub=%u box=%s %ux%ux%u %s\n",
               counter, entry, (void *)dst, dst->hAllocation, dst_sub, dx, dy, dz,
               (unsigned)dst->resource->width0, (unsigned)dst->resource->height0,
               (unsigned)dst->resource->depth0, util_format_name(dst->resource->format),
               (void *)src, src->hAllocation, src_sub,
               box ? "given" : "whole",
               box ? (unsigned)(box->right - box->left) : (unsigned)src->resource->width0,
               box ? (unsigned)(box->bottom - box->top) : (unsigned)src->resource->height0,
               box ? (unsigned)(box->back - box->front) : (unsigned)src->resource->depth0,
               util_format_name(src->resource->format));
}

/*
 * ----------------------------------------------------------------------
 *
 * ResourceCopy --
 *
 *    The ResourceCopy function copies an entire source
 *    resource to a destination resource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceCopy(D3D10DDI_HDEVICE hDevice,          // IN
             D3D10DDI_HRESOURCE hDstResource,   // IN
             D3D10DDI_HRESOURCE hSrcResource)   // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (!CheckPredicate(pDevice)) {
      return;
   }

   struct pipe_context *pipe = pDevice->pipe;
   Resource *pDstResource = CastResource(hDstResource);
   Resource *pSrcResource = CastResource(hSrcResource);
   struct pipe_resource *dst_resource = pDstResource->resource;
   struct pipe_resource *src_resource = pSrcResource->resource;

   CopyEntryNote(__func__, pDstResource, 0, 0, 0, 0, pSrcResource, 0, NULL);

   assert(dst_resource->target == src_resource->target);
   if (dst_resource->target == PIPE_BUFFER) {
      /* 缓冲的宽度里含顶点缓冲的 32 KiB 零尾巴（VbRobustPolicy.h），两边不一定
       * 一样宽：缓冲 → staging 就是一边带尾巴、一边不带（staging 带 COPY_DEST，
       * 没有尾巴），而 D3D 那一侧的字节数相等。运行库（D3D10 的 CopyResource、
       * rusticl 的 CPU 暂存拷贝）按 D3D 的字节数校验两边同大小，宽度不等是合法
       * 形状；整资源拷贝按 D3D 可见字节数走（下面的 d3d_bytes），断言也按同一个
       * 口径（State.h 的 ResourceD3dBytes：带着尾巴的资源是宽度减尾巴，不带
       * 尾巴的资源就是宽度）。真不一致（两边 D3D 字节数不等）仍在此断住。 */
      assert(ResourceD3dBytes(pDstResource) == ResourceD3dBytes(pSrcResource));
   } else {
      /* 纹理没有尾巴，宽度就是 D3D 的宽度：格式与形状不一致是运行库应拦下的
       * 错误，照旧按资源宽度断。 */
      assert(dst_resource->width0 == src_resource->width0);
   }
   assert(dst_resource->height0 == src_resource->height0);
   assert(dst_resource->depth0 == src_resource->depth0);
   assert(dst_resource->last_level == src_resource->last_level);
   assert(dst_resource->array_size == src_resource->array_size);

   /* 两边都是视频格式纹理（NV12、P010、YUY2、AYUV，非解码缓冲）时按平面拆开走
    * VideoResource.cpp：通用路只会拷亮度别名（resource = alias[0]）。视频那条
    * 路在 CPU 映射后拷贝，源与目标各自最后一次写它们的视频作业都要先等完。 */
   if (pDstResource->video && !pDstResource->video->is_buffer &&
       pSrcResource->video && !pSrcResource->video->is_buffer) {
      VideoSyncBeforeCpuAccess(pDevice, pSrcResource, __func__);
      VideoSyncBeforeCpuAccess(pDevice, pDstResource, __func__);
      VideoResourceCopy(hDevice, hDstResource, hSrcResource);
      return;
   }

   /* 原样拷贝每一级每一层，不做格式转换（功能规范 5.6.2：同一 TYPELESS 族的
    * 格式可以互拷，拷的是位）。选路、AFBC、CPU 映射不了的资源与平铺资源都由
    * 驱动的 resource_copy_region 处理；它排在上下文时间线上，不用 CPU 屏障。 */
   /* 整资源拷贝也按 D3D 可见字节数走：两边都是顶点缓冲时一个尾巴也不多拷，
    * 只有一边带尾巴（例如缓冲 → staging）时不多读出去（State.h 的
    * ResourceD3dBytes）。 */
   const unsigned dst_d3d_bytes = ResourceD3dBytes(pDstResource);
   const unsigned src_d3d_bytes = ResourceD3dBytes(pSrcResource);
   const unsigned d3d_bytes =
      dst_d3d_bytes < src_d3d_bytes ? dst_d3d_bytes : src_d3d_bytes;

   for (unsigned layer = 0; layer < dst_resource->array_size; ++layer) {
      for (unsigned level = 0; level <= dst_resource->last_level; ++level) {
         struct pipe_box box;
         box.x = 0;
         box.y = 0;
         box.z = 0 + layer;
         box.width  = u_minify(dst_resource->width0,  level);
         box.height = u_minify(dst_resource->height0, level);
         box.depth  = u_minify(dst_resource->depth0,  level);

         if (pDstResource->buffer && (unsigned)box.width > d3d_bytes)
            box.width = d3d_bytes;

         pipe->resource_copy_region(pipe,
                                    dst_resource, level,
                                    0, 0, layer,
                                    src_resource, level,
                                    &box);
      }
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceCopyRegion --
 *
 *    The ResourceCopyRegion function copies a source subresource
 *    region to a location on a destination subresource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceCopyRegion(D3D10DDI_HDEVICE hDevice,                // IN
                   D3D10DDI_HRESOURCE hDstResource,         // IN
                   UINT DstSubResource,                     // IN
                   UINT DstX,                               // IN
                   UINT DstY,                               // IN
                   UINT DstZ,                               // IN
                   D3D10DDI_HRESOURCE hSrcResource,         // IN
                   UINT SrcSubResource,                     // IN
                   __in_opt const D3D10_DDI_BOX *pSrcBox)   // IN (optional)
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (!CheckPredicate(pDevice)) {
      return;
   }

   struct pipe_context *pipe = pDevice->pipe;
   Resource *pDstResource = CastResource(hDstResource);
   Resource *pSrcResource = CastResource(hSrcResource);
   struct pipe_resource *dst_resource = pDstResource->resource;
   struct pipe_resource *src_resource = pSrcResource->resource;

   CopyEntryNote(__func__, pDstResource, DstSubResource, (int)DstX, (int)DstY,
                 (int)DstZ, pSrcResource, SrcSubResource, pSrcBox);

   /* 两边都是视频格式纹理时按平面拆开走 VideoResource.cpp，源框经
    * vfmtSplitCopyBox 校验偶数与越界（4:2:0 的 x、y、宽、高与 4:2:2 的 x、宽须为
    * 偶数，色度框减半，越界写原因跳过）。视频那条路在 CPU 映射后拷贝，源与目标
    * 各自最后一次写它们的视频作业都要先等完。ResourceCopyRegion11_1 转调到这里。 */
   if (pDstResource->video && !pDstResource->video->is_buffer &&
       pSrcResource->video && !pSrcResource->video->is_buffer) {
      VideoSyncBeforeCpuAccess(pDevice, pSrcResource, __func__);
      VideoSyncBeforeCpuAccess(pDevice, pDstResource, __func__);
      VideoResourceCopyRegion(hDevice, hDstResource, DstSubResource, DstX, DstY,
                              DstZ, hSrcResource, SrcSubResource, pSrcBox);
      return;
   }

   unsigned dst_level, dst_layer, src_level, src_layer;
   d3d10umd_policy::CopySplitSubresource(DstSubResource, dst_resource->last_level + 1,
                                         &dst_level, &dst_layer);
   d3d10umd_policy::CopySplitSubresource(SrcSubResource, src_resource->last_level + 1,
                                         &src_level, &src_layer);

   struct pipe_box src_box;
   if (pSrcBox) {
      src_box.x = pSrcBox->left;
      src_box.y = pSrcBox->top;
      src_box.z = pSrcBox->front + src_layer;
      src_box.width  = pSrcBox->right  - pSrcBox->left;
      src_box.height = pSrcBox->bottom - pSrcBox->top;
      src_box.depth  = pSrcBox->back   - pSrcBox->front;
   } else {
      src_box.x = 0;
      src_box.y = 0;
      src_box.z = 0 + src_layer;
      src_box.width  = u_minify(src_resource->width0,  src_level);
      src_box.height = u_minify(src_resource->height0, src_level);
      src_box.depth  = u_minify(src_resource->depth0,  src_level);

      /* 无源 box 是"整个子资源"，顶点缓冲的宽度里含 32 KiB 零尾巴：按它拷会把
       * 尾巴当成应用的数据写到目标资源之外（staging / 只带 COPY_DEST 的缓冲没有
       * 尾巴）。按 D3D 可见字节数夹。 */
      if (pSrcResource->buffer &&
          (unsigned)src_box.width > ResourceD3dBytes(pSrcResource))
         src_box.width = ResourceD3dBytes(pSrcResource);
   }

   /* 同 ResourceCopy：原样拷贝，选路由驱动的 resource_copy_region 处理。 */
   pipe->resource_copy_region(pipe,
                              dst_resource, dst_level,
                              DstX, DstY, DstZ + dst_layer,
                              src_resource, src_level,
                              &src_box);
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceResolveSubResource --
 *
 *    The ResourceResolveSubResource function resolves
 *    multiple samples to one pixel.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceResolveSubResource(D3D10DDI_HDEVICE hDevice,        // IN
                           D3D10DDI_HRESOURCE hDstResource, // IN
                           UINT DstSubResource,             // IN
                           D3D10DDI_HRESOURCE hSrcResource, // IN
                           UINT SrcSubResource,             // IN
                           DXGI_FORMAT ResolveFormat)       // IN
{
   LOG_ENTRYPOINT();

   /* FL 10_1 设备开了 MSAA，按 ResolveFormat 把源子资源的各采样平均进目标子资源：
    * pipe->blit 源多采样、目标单采样即解析（gallium 约定，panfrost / u_blitter 用
    * 求平均的解析着色器；整数格式 D3D 不许解析）。尺寸两边相同（运行时校验）。 */
   Device *pDevice = CastDevice(hDevice);
   if (!CheckPredicate(pDevice)) {
      return;
   }

   struct pipe_context *pipe = pDevice->pipe;
   struct pipe_resource *dst = CastPipeResource(hDstResource);
   struct pipe_resource *src = CastPipeResource(hSrcResource);
   if (!dst || !src) {
      static unsigned null_log = 0;
      if (SharedLogSlot(&null_log)) {
         DebugPrintf("%s #%u: resource without a pipe resource, skipped: "
                     "hDst=%p (pipe %p) hSrc=%p (pipe %p) DstSubResource=%u "
                     "SrcSubResource=%u ResolveFormat=%u\n", __func__, null_log,
                     hDstResource.pDrvPrivate, (void *)dst, hSrcResource.pDrvPrivate,
                     (void *)src, DstSubResource, SrcSubResource,
                     (unsigned)ResolveFormat);
      }
      return;
   }

   unsigned dst_level = DstSubResource % (dst->last_level + 1);
   unsigned dst_layer = DstSubResource / (dst->last_level + 1);
   unsigned src_level = SrcSubResource % (src->last_level + 1);
   unsigned src_layer = SrcSubResource / (src->last_level + 1);
   enum pipe_format format = FormatTranslate(ResolveFormat, false);

   struct pipe_blit_info info;
   memset(&info, 0, sizeof info);
   info.src.resource = src;
   info.src.level = src_level;
   info.src.format = format;
   u_box_2d_zslice(0, 0, src_layer, u_minify(src->width0, src_level),
                   u_minify(src->height0, src_level), &info.src.box);
   info.dst.resource = dst;
   info.dst.level = dst_level;
   info.dst.format = format;
   u_box_2d_zslice(0, 0, dst_layer, u_minify(dst->width0, dst_level),
                   u_minify(dst->height0, dst_level), &info.dst.box);
   info.mask = util_format_get_mask(format);
   info.filter = PIPE_TEX_FILTER_NEAREST;

   if (format == PIPE_FORMAT_NONE || !info.mask) {
      static unsigned bad_fmt_log = 0;
      if (SharedLogSlot(&bad_fmt_log)) {
         DebugPrintf("%s #%u: unsupported ResolveFormat %s, skipped\n", __func__,
                     bad_fmt_log, FormatToName(ResolveFormat));
      }
      return;
   }

   /* GPU 上的 blit，排在上下文时间线上（不像 ResourceCopy 是 CPU 拷贝，不用 SharedSync
    * 屏障）；多重采样资源也从不走共享路径（CreateResource 的 shared_path 要求单采样） */
   pipe->blit(pipe, &info);
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceIsStagingBusy --
 *
 *    The ResourceIsStagingBusy function determines whether a
 *    resource is currently being used by the graphics pipeline.
 *
 * ----------------------------------------------------------------------
 */

BOOL APIENTRY
ResourceIsStagingBusy(D3D10DDI_HDEVICE hDevice,       // IN
                      D3D10DDI_HRESOURCE hResource)   // IN
{
   LOG_ENTRYPOINT();

   /* D3D10 的 ResourceIsStagingBusy 要回答 DONOTWAIT 的轮询方
    * （运行时先问它再决定要不要 Map）。问 panfrost 一个不
    * 阻塞的读映射：PIPE_MAP_READ | PIPE_MAP_DONTBLOCK 要等写它的 GPU 工作就回
    * NULL（待提交的批会被异步交出，之后的轮询能看到完成）= 忙；映得出来就立刻
    * 放掉 = 不忙。只看整个资源的第 0 子资源（staging 资源的 GPU 写者是整资源
    * 拷贝）；软件档（softpipe）的映射本就不等，恒"不忙"。丢失的设备不再问。 */
   Device *pDevice = CastDevice(hDevice);
   Resource *pResource = CastResource(hResource);

   if (!pDevice->screen_cookie || pDevice->DeviceLost || !pResource->resource ||
       pResource->NumSubResources == 0 || pResource->transfers[0]) {
      return false;
   }

   struct pipe_context *pipe = pDevice->pipe;
   struct pipe_resource *resource = pResource->resource;
   unsigned level;
   struct pipe_box box;
   struct pipe_transfer *transfer = NULL;
   void *map;

   subResourceBoxD3d(pResource, 0, &level, &box);
   if (pResource->buffer) {
      map = pipe->buffer_map(pipe, resource, level,
                             PIPE_MAP_READ | PIPE_MAP_DONTBLOCK, &box, &transfer);
   } else {
      map = pipe->texture_map(pipe, resource, level,
                              PIPE_MAP_READ | PIPE_MAP_DONTBLOCK, &box, &transfer);
   }
   if (!map) {
      return true;
   }
   if (pResource->buffer) {
      pipe_buffer_unmap(pipe, transfer);
   } else {
      pipe_texture_unmap(pipe, transfer);
   }
   return false;
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceReadAfterWriteHazard --
 *
 *    The ResourceReadAfterWriteHazard function informs the user-mode
 *    display driver that the specified resource was used as an output
 *    from the graphics processing unit (GPU) and that the resource
 *    will be used as an input to the GPU.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceReadAfterWriteHazard(D3D10DDI_HDEVICE hDevice,      // IN
                             D3D10DDI_HRESOURCE hResource)  // IN
{
   LOG_ENTRYPOINT();

   /* Not actually necessary */
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceUpdateSubResourceUP --
 *
 *    The ResourceUpdateSubresourceUP function updates a
 *    destination subresource region from a source
 *    system memory region.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceUpdateSubResourceUP(D3D10DDI_HDEVICE hDevice,                // IN
                            D3D10DDI_HRESOURCE hDstResource,         // IN
                            UINT DstSubResource,                     // IN
                            __in_opt const D3D10_DDI_BOX *pDstBox,   // IN
                            __in const void *pSysMemUP,              // IN
                            UINT RowPitch,                           // IN
                            UINT DepthPitch)                         // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (!CheckPredicate(pDevice)) {
      return;
   }

   struct pipe_context *pipe = pDevice->pipe;
   Resource *pDstResource = CastResource(hDstResource);
   struct pipe_resource *dst_resource = pDstResource->resource;

    /* 目标为视频纹理（NV12、P010、YUY2、AYUV，非解码缓冲）的
     * 系统内存上传按平面拆开走 VideoResource.cpp：源按 NV12 布局同样排法
     * （亮度在 pSysMemUP、色度在 + RowPitch × Height），目标框经 vfmtSplitCopyBox
     * 校验偶数 / 越界后逐平面写进别名。ResourceUpdateSubResourceUP11_1 转调到这里，
     * 一并覆盖。解码缓冲是 PIPE_BUFFER 走通用路。非视频路径逐位不变。 */
    if (pDstResource->video && !pDstResource->video->is_buffer) {
       /* 视频上传同样是 CPU 映射后 memcpy（VideoResourceUpdateSubResourceUP 直接
        * texture_map），先等最后一次写目标的视频作业。 */
       VideoSyncBeforeCpuAccess(pDevice, pDstResource, __func__);
       VideoResourceUpdateSubResourceUP(hDevice, hDstResource, DstSubResource,
                                        pDstBox, pSysMemUP, RowPitch, DepthPitch);
       return;
    }

   unsigned level;
   struct pipe_box box;

   if (pDstBox) {
      UINT DstMipLevels = dst_resource->last_level + 1;
      level = DstSubResource % DstMipLevels;
      unsigned dst_layer = DstSubResource / DstMipLevels;
      box.x = pDstBox->left;
      box.y = pDstBox->top;
      box.z = pDstBox->front + dst_layer;
      box.width  = pDstBox->right  - pDstBox->left;
      box.height = pDstBox->bottom - pDstBox->top;
      box.depth  = pDstBox->back   - pDstBox->front;
   } else {
      subResourceBoxD3d(pDstResource, DstSubResource, &level, &box);
   }

   /* D1 的板上读点：带零尾巴的缓冲上打一行上传窗口，确认它走的是 D3D 可见字节
    * 数（不含尾巴）而不是资源宽度。窗口等于资源宽度就说明这一处又回到把尾巴当应
    * 用数据的老路（从应用的源指针多读一整个尾巴）。前 4 次全打，之后每 256 次。 */
   if (pDstResource->buffer && pDstResource->d3d_bytes &&
       pDstResource->d3d_bytes != dst_resource->width0) {
      static unsigned up_window_log = 0;
      if (d3d10umd_log_slot(&up_window_log)) {
         DebugPrintf("ResourceUpdateSubResourceUP #%u: window=%d B is the D3D byte "
                     "count (resource width %u B includes the %u B zero tail), "
                     "hDst=%p sub=%u box=%s\n",
                     up_window_log, box.width, dst_resource->width0,
                     dst_resource->width0 - pDstResource->d3d_bytes,
                     hDstResource.pDrvPrivate, DstSubResource,
                     pDstBox ? "explicit" : "whole resource");
      }
   }

   /* CPU 写跨进程共享的资源前同样先屏障（SharedSync.h，判据同 ResourceMap）；
    * 设备移除时不写（已上报） */
   if (!SharedSyncBeforeCpuAccess(pDevice, pDstResource, NULL, false, __func__))
      return;
   /* 视频 → CPU：视频格式资源的 CPU 写之前等最后一次
    * 写它的解码作业。 */
   VideoSyncBeforeCpuAccess(pDevice, pDstResource, __func__);

   struct pipe_transfer *transfer;
   void *map;
   if (pDstResource->buffer) {
      map = pipe->buffer_map(pipe,
                              dst_resource,
                              level,
                              PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE,
                              &box,
                              &transfer);
   } else {
      map = pipe->texture_map(pipe,
                              dst_resource,
                              level,
                              PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE,
                              &box,
                              &transfer);
   }
   if (!map) {
      /* 映射可能因设备已移除返回 NULL（Lock2 返回 DEVICE_REMOVED），不能按断言处理。
       * 设备丢失上报；没丢只记日志、内容不更新（void 入口，不能回错）。 */
      SetError(hDevice, MapFailed(pDevice, d3d10umd_policy::MAPCALL_UPDATE_UP, false,
                                  "ResourceUpdateSubResourceUP"));
      return;
   }
   {
      for (int z = 0; z < box.depth; ++z) {
         uint8_t *dst = (uint8_t*)map + z*transfer->layer_stride;
         const uint8_t *src = (const uint8_t*)pSysMemUP + z*DepthPitch;
         util_copy_rect(dst,
                        dst_resource->format,
                        transfer->stride,
                        0, 0, box.width, box.height,
                        src,
                        RowPitch,
                        0, 0);
      }
      if (pDstResource->buffer) {
         pipe_buffer_unmap(pipe, transfer);
      } else {
         pipe_texture_unmap(pipe, transfer);
      }
   }
}


/* 11.x 接口的区域拷贝（PFND3D11_1DDI_RESOURCECOPYREGION，
 * d3d10umddi.h 的 D3D11_1DDI_COPY_* 枚举）。与 10.x 的差别只在末尾的 CopyFlags
 * （D3D11_1DDI_COPY_NO_OVERWRITE / DISCARD / TILEABLE）。
 * 三个都是性能提示：NO_OVERWRITE / DISCARD 告诉驱动"这批写入与前后的命令
 * 不重叠 / 旧内容不要了"，不利用它至多错过优化机会，语义不受影响
 * [推断]；头文件在 Flush 标志处写的总原则是"不认识新位的驱动保守地照旧做"
 * [SDK: d3d10umddi.h 的 PFND3D11_1DDI_FLUSH 与 FlushFlags]，这里同一条原则——本驱动的 10.x 路径不利用这些提示
 *（UpdateSubresourceUP 一律 DISCARD_RANGE 映射），转掉标志照走（写法对照
 * ref/virtio-win-mesa 的 ResourceCopyRegion11_1，它同样转掉）。同一个函数
 * 兼填 pfnResourceCopyRegion 与 pfnResourceConvertRegion 两个槽（10.1 表的
 * Convert 槽填的也是 ResourceCopyRegion，Device.cpp）。
 * 标志里没有要拒绝的输入，不写"拒绝"日志；里面的函数照旧各写自己的入口行。 */
void APIENTRY
ResourceCopyRegion11_1(D3D10DDI_HDEVICE hDevice,                // IN
                       D3D10DDI_HRESOURCE hDstResource,         // IN
                       UINT DstSubResource,                     // IN
                       UINT DstX,                               // IN
                       UINT DstY,                               // IN
                       UINT DstZ,                               // IN
                       D3D10DDI_HRESOURCE hSrcResource,         // IN
                       UINT SrcSubResource,                     // IN
                       __in_opt const D3D10_DDI_BOX *pSrcBox,   // IN (optional)
                       UINT CopyFlags)                          // IN
{
   (void)CopyFlags;   /* 性能提示，不读（上面的块注释） */
   ResourceCopyRegion(hDevice, hDstResource, DstSubResource, DstX, DstY, DstZ,
                      hSrcResource, SrcSubResource, pSrcBox);
}


/* 11.x 接口的系统内存上传（PFND3D11_1DDI_RESOURCEUPDATESUBRESOURCEUP，
 * d3d10umddi.h）。多出来的 UpdateFlags 同上面的 CopyFlags（同一枚举），
 * 转掉照走（写法对照 ref/virtio-win-mesa 的 ResourceUpdateSubResourceUP11_1）。
 * 同一个函数兼填 pfnResourceUpdateSubresourceUP 与
 * pfnDefaultConstantBufferUpdateSubresourceUP 两个槽（10.x 表的 Default 槽填的
 * 也是 ResourceUpdateSubResourceUP，Device.cpp）。 */
void APIENTRY
ResourceUpdateSubResourceUP11_1(D3D10DDI_HDEVICE hDevice,                // IN
                                D3D10DDI_HRESOURCE hDstResource,         // IN
                                UINT DstSubResource,                     // IN
                                __in_opt const D3D10_DDI_BOX *pDstBox,   // IN (optional)
                                __in const void *pSysMemUP,              // IN
                                UINT RowPitch,                           // IN
                                UINT DepthPitch,                         // IN
                                UINT CopyFlags)                          // IN
{
   (void)CopyFlags;   /* 性能提示，不读（同上） */
   ResourceUpdateSubResourceUP(hDevice, hDstResource, DstSubResource, pDstBox,
                               pSysMemUP, RowPitch, DepthPitch);
}


/* 11.1 起的直接翻转询问（PFND3D11_1DDI_CHECKDIRECTFLIPSUPPORT，
 * d3d10umddi.h）。dwm 拿两份资源问"能否不拷贝直接翻转"：hResource1
 * 是应用的交换链资源，hResource2 是 dwm 的交换链资源
 * [网页: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3d10umddi/
 * nc-d3d10umddi-pfnd3d11_1ddi_checkdirectflipsupport]。条件全在 UmdPolicy.h 的
 * 纯函数 CheckDirectFlipSupportFor，这里只取字段、调纯函数、
 * 按结果设 *pSupported、写日志：返回 FALSE 时写第一个不符的项与两份资源的取值
 * （宽高、格式、行距、修饰符、mip / array / sample、MiscFlags、BindFlags、有没有
 * KMT 分配）与 CheckDirectFlipFlags 原值；返回 TRUE 也写一行。限频同
 * d3d10umd_log_slot。 */

/* 取一个资源的判定输入。资源句柄为空时 present = false，其余字段留 0（纯函数
 * 先判句柄）。行距与修饰符都取 resource_get_param（线性是 panfrost 布局的
 * 行距，AFBC 是 WSI 行距 Wb × 64），查询失败或软件档时是 0。 */
static void
DirectFlipSnapshot(Device *pDevice, const Resource *pResource,
                   d3d10umd_policy::DirectFlipResource *out,
                   unsigned *misc_flags, unsigned *bind_flags)
{
   memset(out, 0, sizeof *out);
   *misc_flags = 0;
   *bind_flags = 0;
   if (!pResource)
      return;

   out->present = true;
   out->has_allocation = pResource->hAllocation != 0;
   out->format = (unsigned)pResource->Format;
   out->mip_levels = pResource->MipLevels;
   *misc_flags = pResource->MiscFlags;
   *bind_flags = pResource->BindFlags;
   if (pResource->resource) {
      struct pipe_screen *screen = pDevice->pipe->screen;

      out->width = pResource->resource->width0;
      out->height = pResource->resource->height0;
      out->array_size = pResource->resource->array_size;
      out->samples = pResource->resource->nr_samples;
      out->target = pResource->resource->target;
      out->modifier = ResourceModifierOf(screen, pResource->resource);
      if (screen->resource_get_param) {
         uint64_t value = 0;
         if (screen->resource_get_param(screen, NULL, pResource->resource, 0, 0, 0,
                                        PIPE_RESOURCE_PARAM_STRIDE, 0, &value))
            out->pitch = (unsigned)value;
      }
   }
}

void APIENTRY
CheckDirectFlipSupport11_1(D3D10DDI_HDEVICE hDevice,        // IN
                           D3D10DDI_HRESOURCE hResource1,   // IN
                           D3D10DDI_HRESOURCE hResource2,   // IN
                           UINT CheckDirectFlipFlags,       // IN
                           __out BOOL *pSupported)          // OUT
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   d3d10umd_policy::DirectFlipResource app, dwm;
   unsigned app_misc, app_bind, dwm_misc, dwm_bind;
   DirectFlipSnapshot(pDevice, CastResource(hResource1), &app, &app_misc, &app_bind);
   DirectFlipSnapshot(pDevice, CastResource(hResource2), &dwm, &dwm_misc, &dwm_bind);

   const d3d10umd_policy::DirectFlipDecision d =
      d3d10umd_policy::CheckDirectFlipSupportFor(app, dwm, CheckDirectFlipFlags);

   if (pSupported) {
      *pSupported = d.supported ? TRUE : FALSE;
   }

   static unsigned df_log = 0;
   if (d3d10umd_log_slot(&df_log)) {
      DebugPrintf("CheckDirectFlipSupport11_1 #%u: pSupported=%s (%s) "
                  "r1=[%ux%u fmt=%u pitch=%u mod=0x%llx mip=%u array=%u samples=%u "
                  "misc=0x%08x bind=0x%x alloc=%d] "
                  "r2=[%ux%u fmt=%u pitch=%u mod=0x%llx mip=%u array=%u samples=%u "
                  "misc=0x%08x bind=0x%x alloc=%d] Flags=0x%x\n",
                  df_log, d.supported ? "TRUE" : "FALSE",
                  d3d10umd_policy::DirectFlipReasonName(d.reason),
                  app.width, app.height, app.format, app.pitch,
                  (unsigned long long)app.modifier,
                  app.mip_levels, app.array_size, app.samples,
                  app_misc, app_bind, app.has_allocation ? 1 : 0,
                  dwm.width, dwm.height, dwm.format, dwm.pitch,
                  (unsigned long long)dwm.modifier,
                  dwm.mip_levels, dwm.array_size, dwm.samples,
                  dwm_misc, dwm_bind, dwm.has_allocation ? 1 : 0,
                  CheckDirectFlipFlags);
   }
}

