/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright 2026 Ake Rehnman
 */
/*
 * 源自 ref/virtio-win-mesa（mesa 26.1.0 分叉）同名文件；中文注释是本项目的。
 * 资源分配用本项目自己的两级分配私有数据：交换链表面（Primary /
 * DiscardRenderTarget）由前端自己 pfnAllocateCb 建分配挂到运行时资源（资源级
 * RKG_SURF_PRIV + 分配级 RKG_ALLOC_PRIV2，再经 WDDM_ALLOCATION 句柄导入），
 * OpenResource 按同一套私有数据还原。
 * Lock/Unlock 的标志映射与释放路径对照本项目规则（映射规则在
 * 纯逻辑头 D3D9Lock.h：Discard 单 mip 单 array 且锁区盖满升 DISCARD_WHOLE_
 * RESOURCE、NoOverwrite 加 UNSYNCHRONIZED、DoNotWait 加 DONTBLOCK；销毁时前
 * 端发不发 pfnDeallocateCb 按 kmod 的销毁归属规则定）；拒绝与失败写对象、
 * 字段与取值，同一原因只写第一次。
 * 带 SharedResource 的建资源按 D3D10/11 前端共享资源的做法
 * 走自建分配（判定与共享组合的 E_INVALIDARG 拒绝在 D3D9Alloc.h 的 own_path），
 * 私有数据的 MiscFlags 写 MISC_SHARED、共享分配不带 Primary 位；打开方补
 * 格式互映（A8B8G8R8/A16B16G16R16 ↔ RGBA 序 DXGI）与 NT 句柄路径的拒绝
 * 原因。
 * Present 交运行时回调 pfnPresentCb（判定在纯逻辑头
 * D3D9Present.h）：panfrost 屏没有 flush_frontbuffer，交帧前 pipe->flush 提
 * 交批次，D3DDDICB_PRESENT 带源分配（自建分配）与目的分配交上去；MSAA 面没有自
 * 建分配，按原因拒绝。GetRenderTargetData 仍走 Blt：Blt 的 CPU 目的分支先拷
 * 到读回资源、flush 再映射（D3D9ReadbackTextureLock），运行时侧不改。
 * 交 Blt 帧之前在交帧用的上下文上建好 GPU 拷贝程序并登记
 * （Escape 0xC41，与 D3D10/11 前端共用 PresentKit.cpp）。GPU 内核驱动只在登记
 * 过的普通上下文上受理 Blt 呈现；没登记成功的帧写原因、返回 E_FAIL，不交给内核
 * 去拒。判定在 D3D9Present.h 的 DecideKitGate。
 * 全屏翻页：只带 Flip 一类的帧交 pfnPresentCb 由内核翻页，
 * 翻页间隔与立即翻页标志原样收下，只写详细日志（驱动的交帧回调在 WDDM1_3 档没有
 * 这两个字段，由运行时送进内核）；主表面（Flags.Primary）的自建分配照旧，
 * 扫描格式不是 32 位 RGB 两档时按原因记一次。判定在 D3D9Present.h 的
 * PresentModelFor / BuildFlipPassThrough / PrimaryScanoutFormatOk。
 * 文档：D9-RES
 */
#include "D3D9Private.h"

#include "D3D9Alloc.h"
#include "D3D9Offer.h"
#include "D3D9Platform.h"
#include "D3D9SharedDesc.h"  /* 打开描述块的来源判定、D3D9 四条拒绝与各级几何（纯逻辑头） */
#include "D3D9Timing.h"
#include "D3D9UserMem.h"
#include "D3D9VideoCaps.h"    /* 四种视频格式的值与第 0 个平面的 pipe 别名 */
#include "D3D9Video.h"        /* 视频格式资源与压缩缓冲的建、开、放与 Lock（D3D9VideoResource.cpp） */
#include "D3D9VideoState.h"   /* 压缩缓冲的判据（IsCompressedBuffer） */
#include "UmdPolicy.h"        /* Present1 的入参核对与每源日志的节奏，与 D3D10/11 前端共用 */
#if defined(D3D10UMD_HAVE_PRESENT_KIT)
#include "PresentKit.h"      /* 与 D3D10/11 前端共用的 GPU 拷贝程序与登记 */
#endif

#include "rk3588gpu_wddm.h"   /* rk3588gpu-win：两级分配私有数据 RKG_SURF_PRIV / RKG_ALLOC_PRIV2 */
#include "OpenAllocPriv.h"     /* 打开的分配是否带完整的 RKG_ALLOC_PRIV2，与 D3D10/11 前端共用 */
#include "frontend/winsys_handle.h"

#include "util/format/u_format.h"
#include "util/format_srgb.h"
#include "util/u_math.h"
#include "util/u_upload_mgr.h"

#include <stdlib.h>

/* D3D9 的修剪入口是 Flush1 的 TRIM_MEMORY（D3D9 不接 DXGI 的
 * pfnTrimResidencySet）。两个入口在 panfrost 档的 lib/kmod 里；软件屏的构建没有
 * 它们，由 DxgiFns.cpp 的 /alternatename 空实现作为最后的处理。 */
extern "C" struct pan_kmod_dev *
panfrost_wddm_video_kmod_dev(struct pipe_screen *screen);
extern "C" void
pan_wddm_kmod_resid_trim(struct pan_kmod_dev *dev, uint32_t flags,
                         uint64_t num_bytes_to_trim, uint32_t *out_evicted,
                         uint64_t *out_evicted_bytes, uint32_t *out_failed);
struct pan_kmod_dev;   /* 只当不透明句柄 */

/* D3D9Alloc.h 把契约头与 SDK 头里的值写死（纯逻辑头不引 WDK
 * 头），这里对齐——值变了先在这里编不过。 */
static_assert(d3d10umd_d9alloc::SURF_MAGIC == RKG_SURF_PRIV_MAGIC &&
              d3d10umd_d9alloc::SURF_VERSION == RKG_SURF_PRIV_VERSION &&
              d3d10umd_d9alloc::SURF_SIZE == sizeof(RKG_SURF_PRIV),
              "D3D9Alloc.h RKG_SURF_PRIV constants");
static_assert(d3d10umd_d9alloc::ALLOC_MAGIC == RKG_ALLOC_PRIV_MAGIC &&
              d3d10umd_d9alloc::ALLOC_VERSION_2 == RKG_ALLOC_PRIV_VERSION_2 &&
              d3d10umd_d9alloc::ALLOC_F_SCANOUT == RKG_ALLOC_PRIV_F_SCANOUT &&
              d3d10umd_d9alloc::ALLOC_F_NO_CPU_VISIBLE ==
                 RKG_ALLOC_PRIV_F_NO_CPU_VISIBLE &&
              d3d10umd_d9alloc::ALLOC_F_DISPLAYABLE ==
                 RKG_ALLOC_PRIV_F_DISPLAYABLE &&
              d3d10umd_d9alloc::ALLOC_PRIV2_SIZE == sizeof(RKG_ALLOC_PRIV2) &&
              d3d10umd_d9alloc::ALLOC_PRIV_SIZE == sizeof(RKG_ALLOC_PRIV),
              "D3D9Alloc.h RKG_ALLOC_PRIV2 constants");
static_assert(d3d10umd_d9alloc::MISC_SHARED ==
                 (unsigned)D3D10_DDI_RESOURCE_MISC_SHARED,
              "D3D9Alloc.h MISC_SHARED constants");
static_assert(d3d10umd_d9alloc::BIND_SHADER_RESOURCE ==
                 D3D10_DDI_BIND_SHADER_RESOURCE &&
              d3d10umd_d9alloc::BIND_RENDER_TARGET ==
                 D3D10_DDI_BIND_RENDER_TARGET &&
              d3d10umd_d9alloc::BIND_DEPTH_STENCIL ==
                 D3D10_DDI_BIND_DEPTH_STENCIL &&
              d3d10umd_d9alloc::BIND_PRESENT == D3D10_DDI_BIND_PRESENT,
              "D3D9Alloc.h D3D10_DDI_BIND_* values");
static_assert(d3d10umd_d9alloc::FMT_A8R8G8B8 == D3DDDIFMT_A8R8G8B8 &&
              d3d10umd_d9alloc::FMT_X8R8G8B8 == D3DDDIFMT_X8R8G8B8 &&
              d3d10umd_d9alloc::FMT_R5G6B5 == D3DDDIFMT_R5G6B5 &&
              d3d10umd_d9alloc::FMT_A1R5G5B5 == D3DDDIFMT_A1R5G5B5 &&
              d3d10umd_d9alloc::FMT_A4R4G4B4 == D3DDDIFMT_A4R4G4B4 &&
              d3d10umd_d9alloc::FMT_A8 == D3DDDIFMT_A8 &&
              d3d10umd_d9alloc::FMT_A2B10G10R10 == D3D9_FMT_A2B10G10R10 &&
              d3d10umd_d9alloc::FMT_D24S8 == D3DDDIFMT_D24S8 &&
              d3d10umd_d9alloc::FMT_D16 == D3DDDIFMT_D16 &&
              d3d10umd_d9alloc::FMT_D32F_LOCKABLE == D3D9_FMT_D32F_LOCKABLE &&
              d3d10umd_d9alloc::FMT_A16B16G16R16F == D3D9_FMT_A16B16G16R16F,
              "D3D9Alloc.h D3DDDIFORMAT values");
static_assert(sizeof(RKG_SURF_PRIV) == 56 &&
              RKGPU_W_OFFSETOF(RKG_SURF_PRIV, Width) == 8 &&
              RKGPU_W_OFFSETOF(RKG_SURF_PRIV, Pitch) == 16 &&
              RKGPU_W_OFFSETOF(RKG_SURF_PRIV, Format) == 20,
              "RKG_SURF_PRIV layout used by D3D9 own allocation");

/* D3D9Lock.h 写死的返回码与 SDK 头对齐（LOCK 标志是位域，
 * 没法进 static_assert，位值靠单测按 SDK 头注释列传入）。 */
static_assert(d3d10umd_d9lock::STATUS_WASSTILLDRAWING ==
                 (uint32_t)D3DDDIERR_WASSTILLDRAWING,
              "D3D9Lock.h WASSTILLDRAWING value");
static_assert(d3d10umd_d9lock::STATUS_E_FAIL == (uint32_t)E_FAIL,
              "D3D9Lock.h E_FAIL value");
/* LOCK 位值取自 SDK 头 D3DDDI_LOCKFLAGS 每位的注释列 [SDK: um/d3dumddi.h:
 * 530-550]。位域进不了 static_assert，这里只核整个标志组是一个 UINT——
 * D3D9Lock.h 的位值与位序错位时靠单测（按注释列逐位传入）作为最后的处理。 */
static_assert(sizeof(D3DDDI_LOCKFLAGS) == sizeof(UINT),
              "D3DDDI_LOCKFLAGS bit layout");

/* D3D9Present.h 写死的位值与返回码同上（PRESENTFLAGS 也是
 * 位域，位值靠单测按 SDK 头注释列传入 [SDK: um/d3dumddi.h D3DDDI_PRESENTFLAGS]）。 */
static_assert(sizeof(D3DDDI_PRESENTFLAGS) == sizeof(UINT),
              "D3DDDI_PRESENTFLAGS bit layout");
static_assert(d3d10umd_d9present::STATUS_E_FAIL == (uint32_t)E_FAIL,
              "D3D9Present.h E_FAIL value");
/* GPU 拷贝接的源格式写死在 D3D9Present.h，这里与 SDK 头对齐。 */
static_assert(d3d10umd_d9present::KIT_FMT_A8R8G8B8 == D3DDDIFMT_A8R8G8B8 &&
              d3d10umd_d9present::KIT_FMT_X8R8G8B8 == D3DDDIFMT_X8R8G8B8 &&
              d3d10umd_d9present::KIT_FMT_A2B10G10R10 == D3D9_FMT_A2B10G10R10,
              "D3D9Present.h GPU copy formats");
/* 主表面扫描格式与 Present1 的翻页间隔写死在 D3D9Present.h，
 * 这里与 SDK 头对齐（DXGI 值按 shared/dxgiformat.h 的枚举）。 */
static_assert(d3d10umd_d9present::SCANOUT_FMT_A8R8G8B8 == D3DDDIFMT_A8R8G8B8 &&
              d3d10umd_d9present::SCANOUT_FMT_X8R8G8B8 == D3DDDIFMT_X8R8G8B8,
              "D3D9Present.h scanout D3DDDIFORMAT values");
static_assert(d3d10umd_d9present::SCANOUT_DXGI_B8G8R8A8_UNORM ==
                 (unsigned)DXGI_FORMAT_B8G8R8A8_UNORM &&
              d3d10umd_d9present::SCANOUT_DXGI_B8G8R8X8_UNORM ==
                 (unsigned)DXGI_FORMAT_B8G8R8X8_UNORM,
              "D3D9Present.h scanout DXGI_FORMAT values");
/* Flush1 的标志与 Present1 的翻页间隔写死在 D3D9Present.h，
 * 这里与 SDK 头对齐。两块都在 WDDM1_3 档才有，旧档编译时随档收起。 */
#if D3D9_UMD_COMPILED_VERSION >= 0x4002
static_assert(d3d10umd_d9present::FLUSH1_TRIM_MEMORY ==
                 (unsigned)D3DDDI_TRIM_MEMORY,
              "D3D9Present.h flush flag value");
static_assert(d3d10umd_d9present::FLIP_INTERVAL_IMMEDIATE ==
                 (unsigned)D3DDDI_FLIPINTERVAL_IMMEDIATE &&
              d3d10umd_d9present::FLIP_INTERVAL_MAX_DEFINED ==
                 (unsigned)D3DDDI_FLIPINTERVAL_FOUR,
              "D3D9Present.h flip interval values");
#endif

/* 渲染上下文 → 运行时上下文 HANDLE（panfrost 的组 id 经回调
 * 传输映射；定义在 pan_context.c，软件构建落到 DxgiFns.cpp 里的空实现——
 * /alternatename 是链接期的，整个 DLL 生效）。 */
extern "C" void *
panfrost_wddm_context_runtime_hcontext(struct pipe_context *pctx);

/* 资源级让出与收回的入口在 panfrost（pan_resource.c），只在
 * panfrost 档编，条件与 D3D10/11 前端 DxgiFns.cpp 相同（meson.build 的
 * D3D10UMD_HAVE_PANFROST_OFFER）。不包含 panfrost 的 C 头：它没有 extern "C"
 * 包裹，本文件是 C++，声明会按名字修饰走、链接对不上（DxgiFns.cpp 头注同款
 * 说明）。resource 在这里只当不透明指针用。 */
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
struct panfrost_resource;

extern "C" unsigned panfrost_resource_bo_count(struct panfrost_resource *rsrc);
extern "C" bool panfrost_resource_offer(struct pipe_context *pctx,
                                        struct panfrost_resource *rsrc,
                                        unsigned priority);
extern "C" bool panfrost_resource_reclaim(struct panfrost_resource *rsrc);
#endif

/* D3D9Offer.h 的区间与 SDK 枚举对齐（位段与枚举出处见
 * D3D9FuncTable.h 第 4 块；优先级的逐值对齐在 D3D9State.cpp）。 */
static_assert(d3d10umd_d9offer::MIN_PRIORITY ==
                 (unsigned)D3DDDI_OFFER_PRIORITY_LOW &&
              d3d10umd_d9offer::MAX_PRIORITY ==
                 (unsigned)D3DDDI_OFFER_PRIORITY_AUTO,
              "D3D9Offer.h priority range");
/* pDiscarded 是 BOOL 数组，纯逻辑用 int* 收，避免为一个布尔数组把 windows.h
 * 带进 PC 单测（DxgiFns.cpp 同款）。 */
static_assert(sizeof(BOOL) == sizeof(int), "pDiscarded is an int array");

/* 带标签的 flush：gallium 的 flush 没有标签位，标签只在详细日志留痕，帮助
 * 对账呈现与读回前后的帧边界；直接用 pipe_context::flush 与 DebugPrintfV。 */
static void
D3D9FlushLabeled(D3D9Device *device, unsigned flags, const char *label)
{
   if (device && device->pipe && device->pipe->flush) {
      const bool timing = d3d10umd_d9timing::Enabled();
      const uint64_t timing_start =
         timing ? d3d10umd_d9timing::NowNs() : 0;
      DebugPrintfV("d3d9 flush label=%s flags=0x%x\n", label, flags);
      device->pipe->flush(device->pipe, NULL, flags);
      if (timing)
         DebugPrintf("d3d9 timing: flush label=%s flags=0x%x us=%u\n", label,
                     flags,
                     d3d10umd_d9timing::ElapsedUs(
                        timing_start, d3d10umd_d9timing::NowNs()));
   }
}

static bool
D3D9OrderedContextWorkerEnabled()
{
   static int enabled = -1;

   if (enabled < 0) {
      enabled = debug_get_bool_option(
         "D3D10UMD_D3D9_ORDERED_CONTEXT_WORKER", true) ? 1 : 0;
   }
   return enabled != 0;
}

static void
D3D9ReleaseWorkerBufferUpload(D3D9Device *device, D3D9SubResource *sub)
{
   if (!sub || !sub->worker_upload_buffer)
      return;

   if (device && device->pipe) {
      pipe_resource_release(device->pipe, sub->worker_upload_buffer);
      sub->worker_upload_buffer = NULL;
   } else {
      pipe_resource_reference(&sub->worker_upload_buffer, NULL);
   }
   sub->worker_upload_offset = 0;
   sub->worker_upload_source_offset = 0;
   sub->worker_upload_size = 0;
}

static bool
D3D9CaptureWorkerBufferUpload(D3D9Device *device, D3D9SubResource *sub)
{
   if (!device || !device->pipe || !device->worker_upload || !sub ||
       !sub->transfer_map || sub->transfer_box.x < 0 ||
       sub->transfer_box.width <= 0)
      return false;

   const unsigned source_offset = (unsigned)sub->transfer_box.x;
   const unsigned size = (unsigned)sub->transfer_box.width;
   unsigned upload_offset = 0;
   struct pipe_resource *upload_buffer = NULL;
   /* rk3588gpu-win：这里用设备自己的上传管理器，不与绘制共用的
    * pipe->stream_uploader 混用（原因见 D3D9Private.h 的字段说明）；同一管理器
    * 的两次调用之间也串行。 */
   EnterCriticalSection(&device->worker_upload_lock);
   u_upload_data_ref(device->worker_upload, source_offset, size, 16,
                     sub->transfer_map, &upload_offset, &upload_buffer);
   LeaveCriticalSection(&device->worker_upload_lock);
   if (!upload_buffer || upload_offset < source_offset)
      return false;

   D3D9ReleaseWorkerBufferUpload(device, sub);
   sub->worker_upload_buffer = upload_buffer;
   sub->worker_upload_offset = upload_offset;
   sub->worker_upload_source_offset = source_offset;
   sub->worker_upload_size = size;
   return true;
}

static bool
D3D9ResourcesMatchForManagedUpload(const D3D9Resource *src,
                                   const D3D9Resource *dst,
                                   UINT *src_base_subresource);
static bool
D3D9ResourcesMatchForVolumeUpload(const D3D9Resource *src,
                                  const D3D9Resource *dst,
                                  UINT *src_base_subresource);
static bool
D3D9ManagedUploadSourceClean(const D3D9Resource *src,
                             const D3D9Resource *dst);

static UINT
D3D9FormatBytesPerPixel(D3DDDIFORMAT format)
{
   switch (format) {
   case D3DDDIFMT_A8R8G8B8:
   case D3DDDIFMT_X8R8G8B8:
   case D3DDDIFMT_A8B8G8R8:
   case D3DDDIFMT_X8B8G8R8:
   case D3DDDIFMT_A2R10G10B10:
   case D3D9_FMT_A2B10G10R10:
   case D3DDDIFMT_D24X8:
   case D3DDDIFMT_D24S8:
   case D3D9_FMT_DF24:
   case D3D9_FMT_INTZ:
   case D3DDDIFMT_INDEX32:
   case D3D9_FMT_G16R16:
   case D3D9_FMT_G16R16F:
   case D3D9_FMT_R32F:
   case D3D9_FMT_Q8W8V8U8:
   case D3D9_FMT_V16U16:
   case D3D9_FMT_D32F_LOCKABLE:
      return 4;
   case D3D9_FMT_A16B16G16R16:
   case D3D9_FMT_A16B16G16R16F:
   case D3D9_FMT_G32R32F:
   case D3D9_FMT_Q16W16V16U16:
      return 8;
   case D3D9_FMT_A32B32G32R32F:
      return 16;
   case D3DDDIFMT_R5G6B5:
   case D3DDDIFMT_X1R5G5B5:
   case D3DDDIFMT_A1R5G5B5:
   case D3D9_FMT_G8R8:
   case D3DDDIFMT_D16:
   case D3D9_FMT_DF16:
   case D3DDDIFMT_INDEX16:
   case D3DDDIFMT_A4R4G4B4:
   case D3D9_FMT_X4R4G4B4:
   case D3D9_FMT_A8P8:
   case D3D9_FMT_A8L8:
   case D3D9_FMT_D16_LOCKABLE:
   case D3D9_FMT_L16:
   case D3D9_FMT_R16F:
   case D3D9_FMT_V8U8:
      return 2;
   case D3D9_FMT_R8:
   case D3DDDIFMT_A8:
   case D3D9_FMT_P8:
   case D3D9_FMT_L8:
      return 1;
   default:
      return 4;
   }
}

static bool
D3D9FormatIsBlockCompressed(D3DDDIFORMAT format)
{
   switch (format) {
   case D3D9_FMT_DXT1:
   case D3D9_FMT_DXT2:
   case D3D9_FMT_DXT3:
   case D3D9_FMT_DXT4:
   case D3D9_FMT_DXT5:
   case D3D9_FMT_ATI1:
      return true;
   default:
      return false;
   }
}

static bool
D3D9FormatsHaveSameMemoryLayout(D3DDDIFORMAT a, D3DDDIFORMAT b)
{
   if (a == b)
      return true;

   return (a == D3DDDIFMT_A8R8G8B8 && b == D3DDDIFMT_X8R8G8B8) ||
      (a == D3DDDIFMT_X8R8G8B8 && b == D3DDDIFMT_A8R8G8B8);
}

static UINT
D3D9FormatBlockSize(D3DDDIFORMAT format)
{
   switch (format) {
   case D3D9_FMT_DXT1:
   case D3D9_FMT_ATI1:
      return 8;
   case D3D9_FMT_DXT2:
   case D3D9_FMT_DXT3:
   case D3D9_FMT_DXT4:
   case D3D9_FMT_DXT5:
      return 16;
   default:
      return D3D9FormatBytesPerPixel(format);
   }
}

static UINT
D3D9FormatRowPitch(D3DDDIFORMAT format, UINT width)
{
   if (D3D9FormatIsBlockCompressed(format))
      return MAX2(1u, (width + 3u) / 4u) * D3D9FormatBlockSize(format);
   return width * D3D9FormatBytesPerPixel(format);
}

static UINT
D3D9AlignPitch(UINT pitch)
{
   return (pitch + 3u) & ~3u;
}

static UINT
D3D9FormatRowCount(D3DDDIFORMAT format, UINT height)
{
   if (D3D9FormatIsBlockCompressed(format))
      return MAX2(1u, (height + 3u) / 4u);
   return height ? height : 1;
}

static enum pipe_format
D3D9FormatToPipe(D3DDDIFORMAT format)
{
   switch (format) {
   case D3DDDIFMT_A8R8G8B8:
      return PIPE_FORMAT_B8G8R8A8_UNORM;
   case D3DDDIFMT_X8R8G8B8:
      return PIPE_FORMAT_B8G8R8X8_UNORM;
   case D3DDDIFMT_A8B8G8R8:
      return PIPE_FORMAT_R8G8B8A8_UNORM;
   case D3DDDIFMT_X8B8G8R8:
      return PIPE_FORMAT_R8G8B8X8_UNORM;
   case D3DDDIFMT_R5G6B5:
      return PIPE_FORMAT_B5G6R5_UNORM;
   case D3DDDIFMT_A1R5G5B5:
      return PIPE_FORMAT_B5G5R5A1_UNORM;
   /* A4R4G4B4：能力表（D3D9Caps.h 的 Formats）按 B4G4R4A4_UNORM 报纹理与
    * 渲染目标，panfrost 对它有采样、渲染与顶点三种用途；这里不映射时资源
    * 只建 CPU 数据，纹理采样不到、体纹理之间的 VolBlt 无路可走。位序相同：
    * 16 位里 B 在最低 4 位，其上依次 G、R、A。 */
   case D3DDDIFMT_A4R4G4B4:
      return PIPE_FORMAT_B4G4R4A4_UNORM;
   case D3DDDIFMT_A2R10G10B10:
      return PIPE_FORMAT_B10G10R10A2_UNORM;
   case D3D9_FMT_A2B10G10R10:
      return PIPE_FORMAT_R10G10B10A2_UNORM;
   case D3DDDIFMT_A8:
      return PIPE_FORMAT_A8_UNORM;
   case D3D9_FMT_R8:
      return PIPE_FORMAT_R8_UNORM;
   case D3D9_FMT_P8:
   case D3D9_FMT_L8:
      return PIPE_FORMAT_R8_UNORM;
   case D3D9_FMT_A8P8:
   case D3D9_FMT_A8L8:
   case D3D9_FMT_G8R8:
      return PIPE_FORMAT_R8G8_UNORM;
   case D3D9_FMT_L16:
      return PIPE_FORMAT_R16_UNORM;
   case D3D9_FMT_G16R16:
      return PIPE_FORMAT_R16G16_UNORM;
   case D3D9_FMT_A16B16G16R16:
      return PIPE_FORMAT_R16G16B16A16_UNORM;
   case D3D9_FMT_V8U8:
      return PIPE_FORMAT_R8G8_SNORM;
   case D3D9_FMT_Q8W8V8U8:
      return PIPE_FORMAT_R8G8B8A8_SNORM;
   case D3D9_FMT_V16U16:
      return PIPE_FORMAT_R16G16_SNORM;
   case D3D9_FMT_Q16W16V16U16:
      return PIPE_FORMAT_R16G16B16A16_SNORM;
   case D3D9_FMT_R16F:
      return PIPE_FORMAT_R16_FLOAT;
   case D3D9_FMT_G16R16F:
      return PIPE_FORMAT_R16G16_FLOAT;
   case D3D9_FMT_A16B16G16R16F:
      return PIPE_FORMAT_R16G16B16A16_FLOAT;
   case D3D9_FMT_R32F:
      return PIPE_FORMAT_R32_FLOAT;
   case D3D9_FMT_G32R32F:
      return PIPE_FORMAT_R32G32_FLOAT;
   case D3D9_FMT_A32B32G32R32F:
      return PIPE_FORMAT_R32G32B32A32_FLOAT;
   case D3DDDIFMT_D16:
   case D3D9_FMT_D16_LOCKABLE:
   case D3D9_FMT_DF16:
      return PIPE_FORMAT_Z16_UNORM;
   case D3DDDIFMT_D24S8:
      return PIPE_FORMAT_Z24_UNORM_S8_UINT;
   case D3DDDIFMT_D24X8:
   case D3D9_FMT_DF24:
   case D3D9_FMT_INTZ:
      return PIPE_FORMAT_Z24X8_UNORM;
   case D3D9_FMT_DXT1:
      return PIPE_FORMAT_DXT1_RGBA;
   case D3D9_FMT_DXT2:
   case D3D9_FMT_DXT3:
      return PIPE_FORMAT_DXT3_RGBA;
   case D3D9_FMT_DXT4:
   case D3D9_FMT_DXT5:
      return PIPE_FORMAT_DXT5_RGBA;
   case D3D9_FMT_ATI1:
      return PIPE_FORMAT_RGTC1_UNORM;
   /* 四种视频格式（NV12、P010、YUY2、AYUV）：一个 D3DDDIFORMAT 只能对一个
    * pipe 格式，取第 0 个平面的别名（与 D3D11 一侧 video_plane_format 同一套，
    * 见 D3D9VideoCaps.h 的 VideoFormatPlanePipe）；两个平面的完整布局由视频
    * 格式资源的建法按 VideoFormat.h 的布局函数取。 */
   case D3D9_FMT_NV12:
   case D3D9_FMT_P010:
   case D3D9_FMT_YUY2:
   case D3D9_FMT_AYUV:
      return d3d10umd_d9vcaps::VideoFormatPlanePipe((unsigned)format, 0);
   default:
      return PIPE_FORMAT_NONE;
   }
}

static D3DDDIFORMAT
D3D9PipeToFormat(enum pipe_format format)
{
   switch (format) {
   case PIPE_FORMAT_B8G8R8A8_UNORM:
      return D3DDDIFMT_A8R8G8B8;
   case PIPE_FORMAT_B8G8R8X8_UNORM:
      return D3DDDIFMT_X8R8G8B8;
   case PIPE_FORMAT_R8G8B8A8_UNORM:
      return D3DDDIFMT_A8B8G8R8;
   case PIPE_FORMAT_R8G8B8X8_UNORM:
      return D3DDDIFMT_X8B8G8R8;
   case PIPE_FORMAT_B5G6R5_UNORM:
      return D3DDDIFMT_R5G6B5;
   case PIPE_FORMAT_B5G5R5A1_UNORM:
      return D3DDDIFMT_A1R5G5B5;
   case PIPE_FORMAT_Z16_UNORM:
      return D3DDDIFMT_D16;
   case PIPE_FORMAT_Z24X8_UNORM:
      return D3DDDIFMT_D24X8;
   case PIPE_FORMAT_Z24_UNORM_S8_UINT:
      return D3DDDIFMT_D24S8;
   default:
      return D3DDDIFMT_UNKNOWN;
   }
}

static enum pipe_format
D3D9ResourcePipeFormat(const D3DDDIARG_CREATERESOURCE *data)
{
   if (data->Flags.VertexBuffer || data->Flags.IndexBuffer)
      return PIPE_FORMAT_R8_UINT;
   return D3D9FormatToPipe(data->Format);
}

/* 呈现用的表面（交换链表面与可呈现的普通渲染目标）的分配由
 * 前端自己 pfnAllocateCb 建——两级私有数据挂上运行时资源：资源级
 * RKG_SURF_PRIV（表面描述，OpenResource 时运行时原样还回）、分配级
 * RKG_ALLOC_PRIV2（KMD 只认它）。做法与 D3D10/11 前端的 CreateSharedResource
 * 同一条路：布局恒线性、行距 256 B 对齐、size = 行距 × 高（4 KiB 取整 KMD
 * 做），拿到分配句柄后经 winsys_handle（WDDM_ALLOCATION 型）→
 * resource_from_handle 自有导入（owned=1，带运行时资源句柄）。主表面
 * （Flags.Primary）置 D3DDDI_ALLOCATIONINFO2.Flags.Primary 与 VidPnSourceId，
 * 运行时靠这两位认主表面。 */
static d3d10umd_d9alloc::D3D9AllocInfo
D3D9ResourceAllocInfo(const D3DDDIARG_CREATERESOURCE *data)
{
   d3d10umd_d9alloc::D3D9AllocInfo info;
   memset(&info, 0, sizeof(info));
   info.format = data->Format;
   info.surf_count = data->SurfCount;
   info.mip_levels = data->MipLevels;
   info.multisample_type = data->MultisampleType;
   info.primary = data->Flags.Primary != 0;
   info.discard_rt = data->Flags.DiscardRenderTarget != 0;
   info.render_target = data->Flags.RenderTarget != 0;
   info.zbuffer = data->Flags.ZBuffer != 0;
   info.texture = data->Flags.Texture != 0;
   info.cubemap = data->Flags.CubeMap != 0;
   info.volume = data->Flags.Volume != 0;
   info.vertex_buffer = data->Flags.VertexBuffer != 0;
   info.index_buffer = data->Flags.IndexBuffer != 0;
   info.autogen_mipmap = data->Flags.AutogenMipmap != 0;
   info.shared = data->Flags.SharedResource != 0;
   info.systemmem = data->Pool == D3DDDIPOOL_SYSTEMMEM ||
                    data->Pool == D3D9_POOL_STAGINGMEM;
   return info;
}

/* 自建分配判定的原因名（日志用，值见 D3D9Alloc.h 的 D3D9AllocOwnReason）。 */
static const char *
D3D9OwnReasonName(d3d10umd_d9alloc::D3D9AllocOwnReason reason)
{
   switch (reason) {
   case d3d10umd_d9alloc::OWN_YES:
      return "own-allocation";
   case d3d10umd_d9alloc::OWN_NO_NOT_SWAPCHAIN:
      return "not-swapchain";
   case d3d10umd_d9alloc::OWN_NO_SAMPLED_RT:
      return "sampled-render-target";
   case d3d10umd_d9alloc::OWN_NO_MULTI_SURFACE:
      return "multi-surface";
   case d3d10umd_d9alloc::OWN_NO_MIP_CHAIN:
      return "mip-chain";
   case d3d10umd_d9alloc::OWN_NO_MSAA:
      return "msaa";
   case d3d10umd_d9alloc::OWN_NO_VOLUME:
      return "not-2d";
   case d3d10umd_d9alloc::OWN_NO_FORMAT:
      return "no-dxgi-format";
   case d3d10umd_d9alloc::OWN_NO_BUFFER:
      return "shared-buffer";
   case d3d10umd_d9alloc::OWN_NO_DEPTH:
      return "depth-stencil";
   case d3d10umd_d9alloc::OWN_NO_POOL:
      return "systemmem-pool";
   case d3d10umd_d9alloc::OWN_NO_TILED_FORMAT:
      return "tiled-format";
   default:
      return "unknown";
   }
}

/* 走不到自建分配时的日志原因（同一个原因只写第一次）。
 * 只对交换链表面记：可呈现的普通渲染目标走不到时由建资源的形态日志写原因
 * （D3D9ResourceLogShape），两处不重复。自动深度模板带 DiscardRenderTarget
 * 到达，但它按设计走屏建（own_path 的 OWN_NO_DEPTH），不是交换链的颜色面，
 * 不记。 */
static void
D3D9ResourceLogOwnPathMiss(const D3DDDIARG_CREATERESOURCE *data)
{
   if (data->Flags.ZBuffer ||
       (!data->Flags.Primary && !data->Flags.DiscardRenderTarget))
      return;

   static volatile LONG logged[d3d10umd_d9alloc::OWN_REASON_COUNT];
   const d3d10umd_d9alloc::D3D9AllocInfo info = D3D9ResourceAllocInfo(data);
   const d3d10umd_d9alloc::D3D9AllocOwnReason reason =
      d3d10umd_d9alloc::own_path(&info);
   if (reason == d3d10umd_d9alloc::OWN_YES)
      return;
   D3D9WarnOncef(&logged[reason],
                 "swapchain surface uses screen allocation reason=%s "
                 "resource=%p format=%u pool=%u surfaces=%u levels=%u "
                 "ms=%u primary=%u discard=%u\n",
                 D3D9OwnReasonName(reason), data->hResource, data->Format,
                 data->Pool, data->SurfCount, data->MipLevels,
                 data->MultisampleType, data->Flags.Primary,
                 data->Flags.DiscardRenderTarget);
}

static bool
D3D9PoolNeedsReadback(D3DDDI_POOL pool);

/* 判定在 D3D9Alloc.h 的 color_target（深度模板除外，单测覆盖）。 */
static bool
D3D9ResourceIsColorTarget(const D3DDDIARG_CREATERESOURCE *data)
{
   const d3d10umd_d9alloc::D3D9AllocInfo info = D3D9ResourceAllocInfo(data);
   return d3d10umd_d9alloc::color_target(&info);
}

static bool
D3D9ResourceUsesDisplayTargetBind(const D3DDDIARG_CREATERESOURCE *data)
{
   /* 判定收进 D3D9Alloc.h 的 display_target（单测覆盖），这里只收
    * DDI 入参并转成判定头的形式。交换链后备缓冲与主表面是显示
    * 目标；D3D9Ex FLIPEX 后备缓冲以 Texture 渲染目标带 SharedResource 到达
    * （跨进程给 DWM），没有 DISPLAY_TARGET 时会建成不可扫描的 OPTIMAL
    * device-local 图像，内核翻页全黑——共享的渲染目标纹理因此也算显示
    * 目标；普通（非共享）渲染到纹理保持 OPTIMAL 平铺。 */
   const d3d10umd_d9alloc::D3D9AllocInfo info = D3D9ResourceAllocInfo(data);
   return d3d10umd_d9alloc::display_target(&info);
}

static bool
D3D9ResourceCanBeColorCopyTarget(const D3DDDIARG_CREATERESOURCE *data)
{
   if (data->Flags.VertexBuffer || data->Flags.IndexBuffer)
      return false;

   switch (data->Format) {
   case D3DDDIFMT_A8R8G8B8:
   case D3DDDIFMT_X8R8G8B8:
   case D3DDDIFMT_A8B8G8R8:
   case D3DDDIFMT_X8B8G8R8:
   case D3DDDIFMT_R5G6B5:
   case D3DDDIFMT_A1R5G5B5:
   case D3DDDIFMT_X1R5G5B5:
   case D3DDDIFMT_A4R4G4B4:
   case D3D9_FMT_X4R4G4B4:
   case D3DDDIFMT_A2R10G10B10:
   case D3D9_FMT_A2B10G10R10:
   case D3D9_FMT_A16B16G16R16:
      return true;
   default:
      return false;
   }
}

static unsigned
D3D9PipeBind(const D3DDDIARG_CREATERESOURCE *data)
{
   const enum pipe_format format = D3D9ResourcePipeFormat(data);
   const bool depth = format == PIPE_FORMAT_Z16_UNORM ||
      format == PIPE_FORMAT_Z24X8_UNORM ||
      format == PIPE_FORMAT_Z24_UNORM_S8_UINT;

   if (data->Flags.VertexBuffer)
      return PIPE_BIND_VERTEX_BUFFER;
   if (data->Flags.IndexBuffer)
      return PIPE_BIND_INDEX_BUFFER;
   if (depth) {
      /* 深度模板只绑 D/S：panfrost 提交深度任务时明确拒绝
       * PAN_BIND_SHARED_MASK。普通深度面不需要 WDDM 共享/呈现分配；
       * SharedResource 深度也由 own_path 拒绝，不能靠这里补共享位支持。 */
      unsigned bind = PIPE_BIND_DEPTH_STENCIL;
      if (data->Flags.Texture || data->Flags.CubeMap || data->Flags.Volume)
         bind |= PIPE_BIND_SAMPLER_VIEW;
      return bind;
   }

   unsigned bind = 0;
   if (D3D9ResourceIsColorTarget(data)) {
      bind |= PIPE_BIND_RENDER_TARGET | PIPE_BIND_SHARED;
      if (D3D9ResourceUsesDisplayTargetBind(data))
         bind |= PIPE_BIND_DISPLAY_TARGET;
   }
   if (data->Flags.Texture || data->Flags.CubeMap || data->Flags.Volume)
      bind |= PIPE_BIND_SAMPLER_VIEW;
   if (data->Flags.AutogenMipmap &&
       D3D9ResourceCanBeColorCopyTarget(data))
      bind |= PIPE_BIND_RENDER_TARGET | PIPE_BIND_SHARED;
   if (D3D9PoolNeedsReadback(data->Pool) &&
       D3D9ResourceCanBeColorCopyTarget(data))
      bind |= PIPE_BIND_RENDER_TARGET | PIPE_BIND_SHARED;
   return bind;
}

static UINT
D3D9PipeArraySize(const D3DDDIARG_CREATERESOURCE *data)
{
   if (!data || data->Flags.VertexBuffer || data->Flags.IndexBuffer ||
       data->Flags.Volume || data->Flags.Primary)
      return 1;

   if (data->Flags.CubeMap)
      return 6;

   const UINT mip_levels = data->MipLevels ? data->MipLevels : 1;
   if (data->SurfCount > mip_levels && data->SurfCount % mip_levels == 0)
      return data->SurfCount / mip_levels;

   return 1;
}

static enum pipe_texture_target
D3D9PipeTarget(const D3DDDIARG_CREATERESOURCE *data)
{
   if (data->Flags.VertexBuffer || data->Flags.IndexBuffer)
      return PIPE_BUFFER;
   if (data->Flags.CubeMap)
      return PIPE_TEXTURE_CUBE;
   if (data->Flags.Volume)
      return PIPE_TEXTURE_3D;
   if (D3D9PipeArraySize(data) > 1)
      return PIPE_TEXTURE_2D_ARRAY;
   return PIPE_TEXTURE_2D;
}

static enum pipe_resource_usage
D3D9PipeUsage(D3DDDI_POOL pool)
{
   switch (pool) {
   case D3DDDIPOOL_SYSTEMMEM:
   case D3D9_POOL_STAGINGMEM:
      return PIPE_USAGE_STAGING;
   default:
      return PIPE_USAGE_DEFAULT;
   }
}

static bool
D3D9CopyTextureToCpuDestination(D3D9Device *device,
                                D3D9Resource *dst_resource,
                                D3D9SubResource *dst_sub,
                                UINT dst_subresource_index,
                                const RECT *dst_rect,
                                D3D9Resource *src_resource,
                                D3D9SubResource *src_sub,
                                UINT src_subresource_index,
                                const RECT *src_rect);

static bool
D3D9PoolNeedsReadback(D3DDDI_POOL pool)
{
   return pool != D3DDDIPOOL_SYSTEMMEM && pool != D3D9_POOL_STAGINGMEM;
}

static bool
D3D9EnsureCpuBackingSize(D3D9SubResource *sub, size_t size)
{
   if (!sub)
      return false;
   if (size < sub->size)
      size = sub->size;
   if (sub->data && sub->data_capacity >= size)
      return true;

   uint8_t *data = (uint8_t *)calloc(1, size ? size : 1);
   if (!data)
      return false;

   if (sub->data) {
      memcpy(data, sub->data, MIN2(sub->data_capacity, size));
      if (sub->owns_data)
         free(sub->data);
   }
   sub->data = data;
   sub->data_capacity = size;
   sub->owns_data = true;
   return true;
}

static bool
D3D9EnsureCpuBacking(D3D9SubResource *sub)
{
   return D3D9EnsureCpuBackingSize(sub, sub ? sub->size : 0);
}

static size_t
D3D9PackedMipChainSize(const D3D9Resource *resource)
{
   if (!resource || !resource->flags.Texture || resource->flags.CubeMap ||
       resource->flags.Volume || !resource->mip_levels)
      return 0;

   size_t size = 0;
   const UINT count = MIN2(resource->mip_levels, resource->surf_count);
   for (UINT i = 0; i < count; ++i)
      size += resource->surfaces[i].size;
   return size;
}

static bool
D3D9LockCoversFullSubResource(const D3D9SubResource *sub,
                              const struct pipe_box *box)
{
   return sub && box && box->x == 0 && box->y == 0 && box->z == 0 &&
      box->width == (int)sub->width && box->height == (int)sub->height &&
      box->depth == (int)(sub->depth ? sub->depth : 1);
}

static bool
D3D9DistributePackedMipLock(D3D9Resource *resource)
{
   if (!resource || !resource->flags.Texture || resource->flags.CubeMap ||
       resource->flags.Volume || resource->mip_levels <= 1 ||
       resource->surf_count < resource->mip_levels)
      return true;

   D3D9SubResource *base = &resource->surfaces[0];
   if (!base->data)
      return false;

   const size_t packed_size = D3D9PackedMipChainSize(resource);
   if (!packed_size || base->data_capacity < packed_size)
      return false;

   size_t offset = base->size;
   for (UINT i = 1; i < resource->mip_levels; ++i) {
      D3D9SubResource *sub = &resource->surfaces[i];
      if (!D3D9EnsureCpuBacking(sub))
         return false;

      memcpy(sub->data, base->data + offset, sub->size);
      sub->cpu_dirty = true;
      offset += sub->size;
   }

   return true;
}

static bool
D3D9HasContiguousMipData(const D3D9Resource *resource)
{
   if (!resource || !resource->flags.Texture || resource->flags.CubeMap ||
       resource->flags.Volume || resource->mip_levels <= 1 ||
       resource->surf_count < resource->mip_levels ||
       !resource->surfaces[0].data)
      return false;

   const uint8_t *base = resource->surfaces[0].data;
   size_t offset = resource->surfaces[0].size;
   for (UINT i = 1; i < resource->mip_levels; ++i) {
      const D3D9SubResource *sub = &resource->surfaces[i];
      if (sub->data != base + offset)
         return false;
      offset += sub->size;
   }
   return true;
}

static void
D3D9MarkMipChainCpuDirty(D3D9Resource *resource)
{
   if (!resource)
      return;

   const UINT count = MIN2(resource->mip_levels, resource->surf_count);
   for (UINT i = 0; i < count; ++i) {
      if (resource->surfaces[i].data)
         resource->surfaces[i].cpu_dirty = true;
   }
}

static bool
D3D9UploadDirtyTextureSubResources(D3D9Device *device, D3D9Resource *resource)
{
   if (!resource)
      return false;

   for (UINT i = 0; i < resource->surf_count; ++i) {
      if (!D3D9UploadSubResource(device, resource, i))
         return false;
   }

   return true;
}

static bool
D3D9NotifyLockCoversFullMipChain(const D3D9Resource *resource,
                                 const D3DDDIARG_LOCK *data)
{
   return resource && data && data->Flags.NotifyOnly &&
      resource->pool == D3DDDIPOOL_SYSTEMMEM &&
      resource->flags.Texture && !resource->flags.CubeMap &&
      !resource->flags.Volume && resource->mip_levels > 1 &&
      !data->Flags.RangeValid && !data->Flags.AreaValid &&
      !data->Flags.BoxValid;
}

static UINT
D3D9ResolveNotifyLockSubResource(D3D9Resource *resource,
                                 const D3DDDIARG_LOCK *data)
{
   if (!resource || !data || !data->Flags.NotifyOnly ||
       data->Flags.ReadOnly || data->SubResourceIndex != 0 ||
       data->Flags.RangeValid || data->Flags.AreaValid ||
       data->Flags.BoxValid || resource->pool != D3DDDIPOOL_SYSTEMMEM ||
       !resource->flags.Texture || resource->mip_levels <= 1)
      return data ? data->SubResourceIndex : 0;

   /* D3D9 运行时把整面 managed mip 的锁报成子资源 0。 */
   UINT subresource_index = resource->notify_lock_mip_cursor;
   if (subresource_index >= resource->mip_levels)
      subresource_index = 0;

   resource->notify_lock_mip_cursor = subresource_index + 1;
   if (resource->notify_lock_mip_cursor >= resource->mip_levels)
      resource->notify_lock_mip_cursor = 0;

   return subresource_index;
}

/* 收下一次 notify-only 锁：入队一层，并记下这一层的属性（写标志与是否盖满
 * 整条 mip 链）。层数由队列里同值项的个数回答；同一子资源连续锁两次时队列
 * 里有两项同值，两次解锁各取走一项，最后一层收完才置脏与上传。属性按所有层
 * 合并：任一层是写锁就要在最后一层上传，任一层盖满整链就按整链上传。 */
static void
D3D9NotifyLockAccept(D3D9Resource *resource, D3D9SubResource *sub,
                     UINT subresource_index, bool write, bool full_mip_chain)
{
   d3d10umd_d9lock::NotifyLockQueuePush(&resource->notify_locks,
                                        subresource_index);
   sub->notify_only_write = sub->notify_only_write || write;
   sub->notify_only_full_mip_chain =
      sub->notify_only_full_mip_chain || full_mip_chain;
}

static UINT
D3D9ResolveNotifyUnlockSubResource(D3D9Resource *resource,
                                   const D3DDDIARG_UNLOCK *data,
                                   bool *consumed)
{
   const UINT raw = data ? data->SubResourceIndex : 0;
   if (consumed)
      *consumed = false;
   if (!resource)
      return raw;

   /* 入参直接指到一个仍被 notify-only 锁着的子资源：按入参解，摘掉一层。
    * 缓冲的 notify-only 锁总报子资源 0，也走这一条。 */
   if (raw < resource->surf_count &&
       D3D9SubResourceNotifyLocked(resource, raw)) {
      d3d10umd_d9lock::NotifyLockQueueRemove(&resource->notify_locks, raw);
      if (consumed)
         *consumed = true;
      return raw;
   }

   if (raw != 0)
      return raw;

   /* 按先进先出取一层。运行时把多级 mip 的锁都报成子资源 0，解锁也报 0，
    * 队列里记的才是实际锁住的级；同一级嵌套几层就有几项同值，取走一项之后
    * 同值项仍非 0 表示还没收到最后一层。队列里的子资源号都小于 surf_count，
    * 万一遇到越界项就跳过，不把这次解锁算成已完成。 */
   unsigned subresource = raw;
   while (d3d10umd_d9lock::NotifyLockQueuePop(&resource->notify_locks,
                                              &subresource)) {
      if (subresource < resource->surf_count) {
         if (consumed)
            *consumed = true;
         return subresource;
      }
   }

   return raw;
}

static RECT
D3D9FullRect(const D3D9SubResource *sub)
{
   RECT rect;

   rect.left = 0;
   rect.top = 0;
   rect.right = sub ? (LONG)sub->width : 0;
   rect.bottom = sub ? (LONG)sub->height : 0;
   return rect;
}

static RECT
D3D9ClampRect(const D3D9SubResource *sub, const RECT *rect)
{
   RECT clamped = rect ? *rect : D3D9FullRect(sub);

   if (!sub)
      return clamped;
   if (clamped.right <= clamped.left || clamped.bottom <= clamped.top)
      clamped = D3D9FullRect(sub);

   if (clamped.left < 0)
      clamped.left = 0;
   if (clamped.top < 0)
      clamped.top = 0;
   if (clamped.right > (LONG)sub->width)
      clamped.right = (LONG)sub->width;
   if (clamped.bottom > (LONG)sub->height)
      clamped.bottom = (LONG)sub->height;
   return clamped;
}

static bool
D3D9IntersectRect(RECT *rect, const RECT *bounds)
{
   if (!rect || !bounds || rect->right <= rect->left ||
       rect->bottom <= rect->top || bounds->right <= bounds->left ||
       bounds->bottom <= bounds->top)
      return false;

   if (rect->left < bounds->left)
      rect->left = bounds->left;
   if (rect->top < bounds->top)
      rect->top = bounds->top;
   if (rect->right > bounds->right)
      rect->right = bounds->right;
   if (rect->bottom > bounds->bottom)
      rect->bottom = bounds->bottom;

   return rect->right > rect->left && rect->bottom > rect->top;
}

static RECT
D3D9ClipRect(const D3D9SubResource *sub, const RECT *rect)
{
   RECT clipped = rect ? *rect : D3D9FullRect(sub);
   const RECT bounds = D3D9FullRect(sub);

   if (!D3D9IntersectRect(&clipped, &bounds))
      clipped.left = clipped.top = clipped.right = clipped.bottom = 0;
   return clipped;
}

static bool
D3D9ClearRectForSubResource(D3D9Device *device, const D3D9SubResource *sub,
                            const RECT *rect, RECT *clear_rect)
{
   if (!sub || !clear_rect)
      return false;

   *clear_rect = D3D9ClipRect(sub, rect);
   if (clear_rect->right <= clear_rect->left ||
       clear_rect->bottom <= clear_rect->top)
      return false;

   if (device->viewport.Width && device->viewport.Height) {
      RECT viewport;
      viewport.left = (LONG)device->viewport.X;
      viewport.top = (LONG)device->viewport.Y;
      viewport.right = viewport.left + (LONG)device->viewport.Width;
      viewport.bottom = viewport.top + (LONG)device->viewport.Height;
      if (!D3D9IntersectRect(clear_rect, &viewport))
         return false;
   }

   if (device->render_states[D3DDDIRS_SCISSORTESTENABLE] &&
       !D3D9IntersectRect(clear_rect, &device->scissor_rect))
      return false;

   return true;
}

static void
D3D9InitPipeSurface(D3D9Resource *resource, UINT subresource_index,
                    struct pipe_surface *surface)
{
   memset(surface, 0, sizeof(*surface));
   pipe_surface_init(NULL, surface, resource->pipe_resource,
                     D3D9PipeMipLevel(resource, subresource_index), 0);
   surface->first_layer = D3D9PipeLayer(resource, subresource_index);
   surface->last_layer = surface->first_layer;
}

static void
D3D9ReleasePipeSurface(struct pipe_surface *surface)
{
   if (!surface)
      return;

   pipe_resource_reference(&surface->texture, NULL);
}

static void
D3D9PipeBoxFromRect(const RECT *rect, struct pipe_box *box)
{
   memset(box, 0, sizeof(*box));
   box->x = rect->left;
   box->y = rect->top;
   box->z = 0;
   box->width = rect->right - rect->left;
   box->height = rect->bottom - rect->top;
   box->depth = 1;
}

static void
D3D9PipeBoxFromD3DBox(const D3DDDIBOX *src, struct pipe_box *box)
{
   memset(box, 0, sizeof(*box));
   box->x = src->Left;
   box->y = src->Top;
   box->z = src->Front;
   box->width = src->Right - src->Left;
   box->height = src->Bottom - src->Top;
   box->depth = src->Back - src->Front;
}

/* ---- CPU 映射不了的资源（主表面）的拷贝路线 -------------------------------
 * 判定在 D3D9Alloc.h 的 copy_route（单测覆盖），这里只收集 gallium 侧的输入。
 * panfrost 的 resource_copy_region（util_resource_copy_region）、texture_map 与
 * texture_subdata 都要 CPU 映射资源的 BO，对主表面的分配必然失败，而且这几个
 * 接口不回错；所以碰到这类资源时改由 GPU 读写它，CPU 只碰线性暂存资源。 */

/* 拷贝一边的属性。格式问答与 u_blitter 判 blit 支持时问的两条相同。 */
static d3d10umd_d9alloc::D3D9CopySide
D3D9CopySideOf(struct pipe_screen *screen, const struct pipe_resource *p,
               bool cpu_invisible)
{
   d3d10umd_d9alloc::D3D9CopySide s;
   memset(&s, 0, sizeof(s));
   s.cpu_invisible = cpu_invisible;
   s.tex2d = p->target == PIPE_TEXTURE_2D || p->target == PIPE_TEXTURE_2D_ARRAY;
   s.samples = p->nr_samples;
   s.depth_stencil = util_format_is_depth_or_stencil(p->format);
   s.compressed = util_format_is_compressed(p->format);
   s.rt_ok = screen->is_format_supported(screen, p->format, PIPE_TEXTURE_2D,
                                         1, 1, PIPE_BIND_RENDER_TARGET);
   s.sampler_ok = screen->is_format_supported(screen, p->format,
                                              PIPE_TEXTURE_2D, 1, 1,
                                              PIPE_BIND_SAMPLER_VIEW);
   return s;
}

/* 一次拷贝走哪条路。两边都映射得了时不问屏，直接返回 CPU（走同一条路）。
 * 拒绝时每种原因写一次带两边形态的日志，之后只计数；第一次改走 GPU 时写一行
 * 关键行，开发板日志据此确认这条路径生效。what 是调用点名（日志用）。 */
static d3d10umd_d9alloc::D3D9CopyRoute
D3D9CopyRouteFor(D3D9Device *device, const char *what,
                 struct pipe_resource *dst, bool dst_invisible,
                 struct pipe_resource *src, bool src_invisible)
{
   if (!dst_invisible && !src_invisible)
      return d3d10umd_d9alloc::COPY_ROUTE_CPU;

   if (!device || !device->screen || !device->pipe || !device->pipe->blit ||
       !dst || !src) {
      static d3d10umd_d9lock::RejectSlot slot = {0, 0};
      if (d3d10umd_d9lock::RejectHit(&slot))
         D3D9Warnf("copy refused owner=d3d9-copy reason=no-pipe-blit "
                   "what=%s dst=%p src=%p (a CPU-invisible side needs the "
                   "GPU blit)\n", what, dst, src);
      return d3d10umd_d9alloc::COPY_ROUTE_REFUSE;
   }

   const d3d10umd_d9alloc::D3D9CopySide s =
      D3D9CopySideOf(device->screen, src, src_invisible);
   const d3d10umd_d9alloc::D3D9CopySide d =
      D3D9CopySideOf(device->screen, dst, dst_invisible);
   const d3d10umd_d9alloc::D3D9CopyDecision decision =
      d3d10umd_d9alloc::copy_route(&s, &d);
   if (decision.route == d3d10umd_d9alloc::COPY_ROUTE_REFUSE) {
      static d3d10umd_d9lock::RejectSlot
         slots[d3d10umd_d9alloc::COPY_REFUSE_COUNT];
      if (d3d10umd_d9lock::RejectHit(&slots[decision.reason]))
         D3D9Warnf("copy refused owner=d3d9-copy reason=%s what=%s "
                   "src=%p format=%s target=%u samples=%u cpu_invisible=%u "
                   "dst=%p format=%s target=%u samples=%u cpu_invisible=%u "
                   "(CPU copies cannot map the CPU-invisible side, the GPU "
                   "blit does not take this pair)\n",
                   d3d10umd_d9alloc::copy_refuse_name(decision.reason), what,
                   src, util_format_name(src->format), (unsigned)src->target,
                   (unsigned)src->nr_samples, src_invisible ? 1u : 0u,
                   dst, util_format_name(dst->format), (unsigned)dst->target,
                   (unsigned)dst->nr_samples, dst_invisible ? 1u : 0u);
   } else {
      static volatile LONG logged;
      if (InterlockedExchange(&logged, 1) == 0)
         DebugPrintf("d3d9ddi: CPU-invisible surface copy goes through the GPU "
                     "blit (first: what=%s src=%p %s cpu_invisible=%u dst=%p "
                     "%s cpu_invisible=%u; logged once)\n",
                     what, src, util_format_name(src->format),
                     src_invisible ? 1u : 0u, dst,
                     util_format_name(dst->format), dst_invisible ? 1u : 0u);
   }
   return decision.route;
}

/* 同尺寸 blit：最近点、两边格式共有的通道。box 是源盒（含层号 z），目的盒
 * 只换起点。排在上下文时间线上，CPU 之后映射暂存资源时 panfrost 先等它完成。 */
static void
D3D9BlitBox(D3D9Device *device, struct pipe_resource *dst, unsigned dst_level,
            int dst_x, int dst_y, int dst_z, struct pipe_resource *src,
            unsigned src_level, const struct pipe_box *box)
{
   struct pipe_blit_info info;
   memset(&info, 0, sizeof(info));
   info.src.resource = src;
   info.src.level = src_level;
   info.src.format = src->format;
   info.src.box = *box;
   info.dst.resource = dst;
   info.dst.level = dst_level;
   info.dst.format = dst->format;
   info.dst.box = *box;
   info.dst.box.x = dst_x;
   info.dst.box.y = dst_y;
   info.dst.box.z = dst_z;
   info.mask = util_format_get_mask(dst->format) &
               util_format_get_mask(src->format);
   info.filter = PIPE_TEX_FILTER_NEAREST;
   device->pipe->blit(device->pipe, &info);
}

/* 线性、CPU 映射得了、能作 blit 源与目的的单层 2D 暂存纹理：主表面的读回、
 * Lock 与上传都经它中转。 */
static struct pipe_resource *
D3D9CreateLinearStaging(D3D9Device *device, enum pipe_format format,
                        unsigned width, unsigned height)
{
   struct pipe_resource templ;
   memset(&templ, 0, sizeof(templ));
   templ.target = PIPE_TEXTURE_2D;
   templ.format = format;
   templ.width0 = width;
   templ.height0 = height;
   templ.depth0 = 1;
   templ.array_size = 1;
   templ.last_level = 0;
   templ.nr_samples = 1;
   templ.nr_storage_samples = 1;
   /* LINEAR：panfrost 不选平铺与 AFBC，CPU 直接映射 */
   templ.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW |
                PIPE_BIND_LINEAR;
   templ.usage = PIPE_USAGE_STAGING;
   return device->screen->resource_create(device->screen, &templ);
}

/* CPU 映射不了的目的面的上传：数据先进同格式的线性暂存纹理，再 blit 到目的
 * 盒。只收一层的盒（主表面是单层 2D）。 */
static bool
D3D9TextureSubdataViaBlit(D3D9Device *device, D3D9Resource *resource,
                          UINT subresource_index, const struct pipe_box *box,
                          const void *data, unsigned stride,
                          uintptr_t layer_stride)
{
   struct pipe_resource *dst = resource->pipe_resource;
   if (!device->screen || box->depth > 1 || box->width <= 0 ||
       box->height <= 0) {
      static d3d10umd_d9lock::RejectSlot slot = {0, 0};
      if (d3d10umd_d9lock::RejectHit(&slot))
         D3D9Warnf("upload refused owner=d3d9-copy reason=box-not-one-layer "
                   "resource=%p sub=%u box=%d,%d,%d %dx%dx%d (CPU-invisible "
                   "surface, uploads go through a one-layer staging blit)\n",
                   resource, subresource_index, box->x, box->y, box->z,
                   box->width, box->height, box->depth);
      return false;
   }

   struct pipe_resource *staging = D3D9CreateLinearStaging(
      device, dst->format, (unsigned)box->width, (unsigned)box->height);
   if (!staging) {
      static d3d10umd_d9lock::RejectSlot slot = {0, 0};
      if (d3d10umd_d9lock::RejectHit(&slot))
         D3D9Warnf("upload failed owner=d3d9-copy reason=staging-create "
                   "resource=%p sub=%u format=%s size=%dx%d\n",
                   resource, subresource_index, util_format_name(dst->format),
                   box->width, box->height);
      return false;
   }

   bool ok = D3D9CopyRouteFor(device, "upload", dst, true, staging, false) ==
             d3d10umd_d9alloc::COPY_ROUTE_GPU_BLIT;
   if (ok) {
      struct pipe_box staging_box;
      memset(&staging_box, 0, sizeof(staging_box));
      staging_box.width = box->width;
      staging_box.height = box->height;
      staging_box.depth = 1;
      device->pipe->texture_subdata(device->pipe, staging, 0,
                                    PIPE_MAP_WRITE |
                                       PIPE_MAP_DISCARD_WHOLE_RESOURCE,
                                    &staging_box, data, stride, layer_stride);
      D3D9BlitBox(device, dst, D3D9PipeMipLevel(resource, subresource_index),
                  box->x, box->y, box->z, staging, 0, &staging_box);
   }
   /* blit 所在的批次自己持有暂存纹理的 BO，这里放掉引用即可 */
   pipe_resource_reference(&staging, NULL);
   return ok;
}

static bool
D3D9TextureSubdata(D3D9Device *device, D3D9Resource *resource,
                   UINT subresource_index, unsigned usage,
                   const struct pipe_box *box, const void *data,
                   unsigned stride, uintptr_t layer_stride)
{
   if (!device || !device->pipe || !device->pipe->texture_subdata ||
       !resource || !resource->pipe_resource || !box || !data ||
       resource->pipe_resource->target == PIPE_BUFFER)
      return false;

   const UINT row_bytes = D3D9FormatRowPitch(resource->format, box->width);
   const UINT rows = D3D9FormatRowCount(resource->format, box->height);
   const uintptr_t tight_layer_stride = (uintptr_t)row_bytes * rows;
   const UINT depth = box->depth ? (UINT)box->depth : 1;
   if (!row_bytes || !rows || !tight_layer_stride)
      return false;

   if (stride < row_bytes || layer_stride < tight_layer_stride)
      return false;

   const void *upload_data = data;
   unsigned upload_stride = stride;
   uintptr_t upload_layer_stride = layer_stride;
   uint8_t *tight = NULL;

   if (stride != row_bytes || layer_stride != tight_layer_stride) {
      if (depth > SIZE_MAX / tight_layer_stride)
         return false;
      tight = (uint8_t *)malloc((size_t)tight_layer_stride * depth);
      if (!tight)
         return false;

      const uint8_t *src = (const uint8_t *)data;
      for (UINT z = 0; z < depth; ++z) {
         const uint8_t *src_slice = src + (size_t)z * layer_stride;
         uint8_t *dst_slice = tight + (size_t)z * tight_layer_stride;
         for (UINT y = 0; y < rows; ++y)
            memcpy(dst_slice + (size_t)y * row_bytes,
                   src_slice + (size_t)y * stride, row_bytes);
      }

      upload_data = tight;
      upload_stride = row_bytes;
      upload_layer_stride = tight_layer_stride;
   }

   if (resource->cpu_invisible) {
      const bool ok = D3D9TextureSubdataViaBlit(device, resource,
                                                subresource_index, box,
                                                upload_data, upload_stride,
                                                upload_layer_stride);
      free(tight);
      return ok;
   }

   device->pipe->texture_subdata(device->pipe, resource->pipe_resource,
                                 D3D9PipeMipLevel(resource,
                                                  subresource_index),
                                 usage, box, upload_data, upload_stride,
                                 upload_layer_stride);
   free(tight);
   return true;
}

static void
D3D9ColorToPipe(D3DCOLOR color, union pipe_color_union *pipe_color,
                bool srgb_write)
{
   const float red = ((color >> 16) & 0xff) / 255.0f;
   const float green = ((color >> 8) & 0xff) / 255.0f;
   const float blue = (color & 0xff) / 255.0f;

   if (srgb_write) {
      pipe_color->f[0] = util_format_linear_float_to_srgb_8unorm(red) /
         255.0f;
      pipe_color->f[1] = util_format_linear_float_to_srgb_8unorm(green) /
         255.0f;
      pipe_color->f[2] = util_format_linear_float_to_srgb_8unorm(blue) /
         255.0f;
   } else {
      pipe_color->f[0] = red;
      pipe_color->f[1] = green;
      pipe_color->f[2] = blue;
   }
   pipe_color->f[3] = ((color >> 24) & 0xff) / 255.0f;
}

static bool
D3D9ClearColorRectUpload(struct pipe_context *pipe,
                         struct pipe_surface *surface,
                         const union pipe_color_union *clear_color,
                         unsigned x, unsigned y,
                         unsigned width, unsigned height)
{
   if (!pipe || !pipe->texture_subdata || !surface || !surface->texture ||
       !clear_color || !width || !height)
      return false;

   const enum pipe_format format = surface->format;
   const struct util_format_pack_description *pack =
      util_format_pack_description(format);
   if (!pack)
      return false;

   const bool pure_uint = util_format_is_pure_uint(format);
   const bool pure_sint = util_format_is_pure_sint(format);
   if ((pure_uint && !pack->pack_rgba_uint) ||
       (pure_sint && !pack->pack_rgba_sint) ||
       (!pure_uint && !pure_sint && !pack->pack_rgba_float))
      return false;

   const unsigned stride = util_format_get_stride(format, width);
   const uintptr_t layer_stride =
      (uintptr_t)util_format_get_2d_size(format, stride, height);
   const unsigned first_layer = surface->first_layer;
   const unsigned layer_count =
      surface->last_layer >= surface->first_layer ?
      surface->last_layer - surface->first_layer + 1 : 1;

   if (!stride || !layer_stride || layer_stride > SIZE_MAX / layer_count)
      return false;

   uint8_t *data = (uint8_t *)malloc((size_t)layer_stride * layer_count);
   if (!data)
      return false;

   uint8_t *row = (uint8_t *)malloc(stride);
   void *src = NULL;
   if (!row)
      goto fail;

   if (pure_uint) {
      uint32_t *rgba = (uint32_t *)malloc(width * 4 * sizeof(*rgba));
      if (!rgba)
         goto fail;
      for (unsigned i = 0; i < width; ++i) {
         rgba[i * 4 + 0] = clear_color->ui[0];
         rgba[i * 4 + 1] = clear_color->ui[1];
         rgba[i * 4 + 2] = clear_color->ui[2];
         rgba[i * 4 + 3] = clear_color->ui[3];
      }
      pack->pack_rgba_uint(row, 0, rgba, 0, width, 1);
      src = rgba;
   } else if (pure_sint) {
      int32_t *rgba = (int32_t *)malloc(width * 4 * sizeof(*rgba));
      if (!rgba)
         goto fail;
      for (unsigned i = 0; i < width; ++i) {
         rgba[i * 4 + 0] = clear_color->i[0];
         rgba[i * 4 + 1] = clear_color->i[1];
         rgba[i * 4 + 2] = clear_color->i[2];
         rgba[i * 4 + 3] = clear_color->i[3];
      }
      pack->pack_rgba_sint(row, 0, rgba, 0, width, 1);
      src = rgba;
   } else {
      float *rgba = (float *)malloc(width * 4 * sizeof(*rgba));
      if (!rgba)
         goto fail;
      for (unsigned i = 0; i < width; ++i) {
         rgba[i * 4 + 0] = clear_color->f[0];
         rgba[i * 4 + 1] = clear_color->f[1];
         rgba[i * 4 + 2] = clear_color->f[2];
         rgba[i * 4 + 3] = clear_color->f[3];
      }
      pack->pack_rgba_float(row, 0, rgba, 0, width, 1);
      src = rgba;
   }

   for (unsigned layer = 0; layer < layer_count; ++layer) {
      uint8_t *layer_data = data + (size_t)layer_stride * layer;
      for (unsigned row_index = 0; row_index < height; ++row_index)
         memcpy(layer_data + (size_t)stride * row_index, row, stride);
   }

   struct pipe_box box;
   box.x = x;
   box.y = y;
   box.z = first_layer;
   box.width = width;
   box.height = height;
   box.depth = layer_count;
   pipe->texture_subdata(pipe, surface->texture, surface->level, 0, &box,
                         data, stride, layer_stride);

   free(src);
   free(row);
   free(data);
   return true;

fail:
   free(src);
   free(row);
   free(data);
   return false;
}

/* 映射规则进 D3D9Lock.h 纯逻辑（对照本项目 D3D10/11 前端
 * ResourceMap 的映射规则：Discard 单 mip 单 array 且锁区盖满升
 * DISCARD_WHOLE_RESOURCE、NoOverwrite 加 UNSYNCHRONIZED、DoNotWait 加
 * DONTBLOCK），这里只收 WDK 类型并传锁区覆盖结论。 */
static unsigned
D3D9PipeMapUsage(D3DDDI_LOCKFLAGS flags, const struct pipe_resource *res,
                 bool region_covers)
{
   const bool discard_whole =
      res && d3d10umd_d9lock::DiscardWholeResource(
                flags.Value, region_covers, res->last_level, res->array_size);
   return d3d10umd_d9lock::PipeMapUsage(flags.Value, discard_whole);
}

/* 参考实现按屏名在"上传清"与"渲染口清"之间分叉，本项目只
 * 有 panfrost 一类屏：整面清走 clear_render_target，部分矩形走
 * texture_subdata 上传（上传不成退渲染口清），与分叉在其它屏上的实际行为
 * 一致。 */
static bool
D3D9ClearColorPipe(D3D9Device *device, HANDLE resource_handle,
                   UINT subresource_index, const RECT *rect,
                   D3DCOLOR color, bool srgb_write)
{
   if (!device || !device->pipe || !device->pipe->clear_render_target)
      return false;

   D3D9Resource *resource = D3D9CastResource(resource_handle);
   D3D9SubResource *sub = D3D9GetSubResource(resource_handle,
                                             subresource_index);
   if (!resource || !resource->pipe_resource || !sub)
      return false;

   const RECT dst = D3D9ClipRect(sub, rect);
   if (dst.right <= dst.left || dst.bottom <= dst.top)
      return true;

   struct pipe_surface surface;
   union pipe_color_union clear_color;

   D3D9InitPipeSurface(resource, subresource_index, &surface);
   D3D9ColorToPipe(color, &clear_color, srgb_write);
   const unsigned width = (unsigned)(dst.right - dst.left);
   const unsigned height = (unsigned)(dst.bottom - dst.top);
   const bool full_clear = dst.left == 0 && dst.top == 0 &&
      width == sub->width && height == sub->height;
   /* CPU 映射不了的面（主表面）上传必然失败且不回错，部分矩形也走渲染口清。 */
   const bool needs_upload = !full_clear && !resource->cpu_invisible;

   if (needs_upload &&
       D3D9ClearColorRectUpload(device->pipe, &surface, &clear_color,
                                (unsigned)dst.left, (unsigned)dst.top,
                                width, height)) {
      D3D9ReleasePipeSurface(&surface);
      sub->cpu_dirty = false;
      D3D9MarkAutogenMipmapsDirty(resource, subresource_index);
      return true;
   }

   device->pipe->clear_render_target(device->pipe, &surface, &clear_color,
                                     (unsigned)dst.left, (unsigned)dst.top,
                                     width, height, true);
   D3D9ReleasePipeSurface(&surface);
   sub->cpu_dirty = false;
   D3D9MarkAutogenMipmapsDirty(resource, subresource_index);
   return true;
}

static bool
D3D9ClearDepthPipe(D3D9Device *device, HANDLE resource_handle,
                   UINT subresource_index, const RECT *rect,
                   bool clear_depth, float depth,
                   bool clear_stencil, UINT stencil)
{
   if (!device || !device->pipe || !device->pipe->clear_depth_stencil)
      return false;

   D3D9Resource *resource = D3D9CastResource(resource_handle);
   D3D9SubResource *sub = D3D9GetSubResource(resource_handle,
                                             subresource_index);
   if (!resource || !resource->pipe_resource || !sub)
      return false;

   const RECT dst = D3D9ClipRect(sub, rect);
   if (dst.right <= dst.left || dst.bottom <= dst.top)
      return true;

   struct pipe_surface surface;
   unsigned clear_flags = 0;

   if (clear_depth)
      clear_flags |= PIPE_CLEAR_DEPTH;
   if (clear_stencil)
      clear_flags |= PIPE_CLEAR_STENCIL;

   D3D9InitPipeSurface(resource, subresource_index, &surface);

   const unsigned width = (unsigned)(dst.right - dst.left);
   const unsigned height = (unsigned)(dst.bottom - dst.top);
   device->pipe->clear_depth_stencil(device->pipe, &surface, clear_flags,
                                     depth, stencil,
                                     (unsigned)dst.left, (unsigned)dst.top,
                                     width, height, true);
   D3D9ReleasePipeSurface(&surface);
   sub->cpu_dirty = false;
   return true;
}

static HRESULT
D3D9CopyBuffer(D3D9Device *device, HANDLE dst_resource_handle,
               HANDLE src_resource_handle, UINT dst_offset,
               UINT src_offset, UINT size)
{
   D3D9Resource *dst_resource = D3D9CastResource(dst_resource_handle);
   D3D9Resource *src_resource = D3D9CastResource(src_resource_handle);
   if (!device || !dst_resource || !src_resource ||
       !dst_resource->surf_count || !src_resource->surf_count)
      return E_INVALIDARG;

   D3D9SubResource *dst = &dst_resource->surfaces[0];
   D3D9SubResource *src = &src_resource->surfaces[0];
   if (dst_offset > dst->size || src_offset > src->size ||
       size > dst->size - dst_offset || size > src->size - src_offset)
      return E_INVALIDARG;
   if (!size)
      return S_OK;

   if (dst_resource->pipe_resource && src_resource->pipe_resource &&
       dst_resource->pipe_resource->target == PIPE_BUFFER &&
       src_resource->pipe_resource->target == PIPE_BUFFER &&
       device->pipe && device->pipe->resource_copy_region) {
      if (src->cpu_dirty &&
          !D3D9UploadSubResource(device, src_resource, 0))
         return E_NOTIMPL;

      struct pipe_box box;
      memset(&box, 0, sizeof(box));
      box.x = src_offset;
      box.width = size;
      box.height = 1;
      box.depth = 1;
      device->pipe->resource_copy_region(device->pipe,
                                         dst_resource->pipe_resource, 0,
                                         dst_offset, 0, 0,
                                         src_resource->pipe_resource, 0,
                                         &box);
      dst->cpu_dirty = false;
      return S_OK;
   }

   D3D9Warnf("unsupported buffer blit without pipe copy dst=%p src=%p\n",
             dst_resource, src_resource);
   return E_NOTIMPL;
}

static bool
D3D9CopyCpuSourceToTexture(D3D9Device *device, D3D9Resource *dst_resource,
                           D3D9SubResource *dst_sub,
                           UINT dst_subresource_index,
                           const RECT *dst_rect,
                           D3D9Resource *src_resource,
                           D3D9SubResource *src_sub,
                           const RECT *src_rect)
{
   if (!device || !device->pipe || !device->pipe->texture_subdata ||
       !dst_resource || !dst_sub || !src_resource || !src_sub ||
       !dst_resource->pipe_resource || !src_sub->data ||
       dst_resource->pipe_resource->target == PIPE_BUFFER ||
       dst_resource->format != src_resource->format)
      return false;

   if (src_resource->pipe_resource && !src_sub->cpu_dirty &&
       D3D9PoolNeedsReadback(src_resource->pool))
      return false;

   const UINT bpp = D3D9FormatBytesPerPixel(src_resource->format);
   if (!bpp)
      return false;

   const RECT dst = D3D9ClampRect(dst_sub, dst_rect);
   const RECT src = D3D9ClampRect(src_sub, src_rect);
   const LONG dst_width = dst.right - dst.left;
   const LONG dst_height = dst.bottom - dst.top;
   const LONG src_width = src.right - src.left;
   const LONG src_height = src.bottom - src.top;
   if (dst_width <= 0 || dst_height <= 0 ||
       src_width <= 0 || src_height <= 0)
      return true;

   /* texture_subdata 是直接上传，不是拉伸操作。尺寸不同的矩形交给下面
    * 上传加 blit 的路径处理，不要静默裁到较小的范围。 */
   if (dst_width != src_width || dst_height != src_height)
      return false;

   struct pipe_box box;
   memset(&box, 0, sizeof(box));
   box.x = dst.left;
   box.y = dst.top;
   box.z = D3D9PipeLayer(dst_resource, dst_subresource_index);
   box.width = dst_width;
   box.height = dst_height;
   box.depth = 1;

   const uint8_t *src_data = src_sub->data +
      (size_t)src.top * src_sub->pitch + (size_t)src.left * bpp;
   if (!D3D9TextureSubdata(device, dst_resource, dst_subresource_index,
                           PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE,
                           &box, src_data, src_sub->pitch,
                           src_sub->slice_pitch))
      return false;
   dst_sub->cpu_dirty = false;
   D3D9MarkAutogenMipmapsDirty(dst_resource, dst_subresource_index);
   return true;
}

static void
D3D9InitBlitInfo(struct pipe_blit_info *info,
                 struct pipe_resource *dst_resource, UINT dst_level,
                 UINT dst_layer,
                 enum pipe_format dst_format, const RECT *dst_rect,
                 struct pipe_resource *src_resource, UINT src_level,
                 UINT src_layer,
                 enum pipe_format src_format, const RECT *src_rect)
{
   memset(info, 0, sizeof(*info));

   info->dst.resource = dst_resource;
   info->dst.level = dst_level;
   info->dst.format = dst_format;
   info->dst.box.x = dst_rect->left;
   info->dst.box.y = dst_rect->top;
   info->dst.box.z = dst_layer;
   info->dst.box.width = dst_rect->right - dst_rect->left;
   info->dst.box.height = dst_rect->bottom - dst_rect->top;
   info->dst.box.depth = 1;
   info->src.resource = src_resource;
   info->src.level = src_level;
   info->src.format = src_format;
   info->src.box.x = src_rect->left;
   info->src.box.y = src_rect->top;
   info->src.box.z = src_layer;
   info->src.box.width = src_rect->right - src_rect->left;
   info->src.box.height = src_rect->bottom - src_rect->top;
   info->src.box.depth = 1;
   info->mask = util_format_get_mask(dst_format) &
                util_format_get_mask(src_format);
   /* 渲染路径拒绝 Z/S 合并的多重采样解算。深度在这里解算；不对外报
    * D24S8 MSAA 的 StretchRect 支持。 */
   if ((info->mask & (PIPE_MASK_Z | PIPE_MASK_S)) ==
       (PIPE_MASK_Z | PIPE_MASK_S) &&
       (src_resource->nr_samples > 1 || dst_resource->nr_samples > 1))
      info->mask = PIPE_MASK_Z;
   info->filter = PIPE_TEX_FILTER_NEAREST;
}

static bool
D3D9BlitCpuOnlySourceToTexture(D3D9Device *device,
                               D3D9Resource *dst_resource,
                               D3D9SubResource *dst_sub,
                               UINT dst_subresource_index,
                               const RECT *dst_rect,
                               D3D9Resource *src_resource,
                               D3D9SubResource *src_sub,
                               const RECT *src_rect,
                               enum pipe_tex_filter filter)
{
   if (!device || !device->screen || !device->pipe ||
       !device->pipe->texture_subdata || !device->pipe->blit ||
       !dst_resource || !dst_sub || !dst_resource->pipe_resource ||
       dst_resource->pipe_resource->target == PIPE_BUFFER ||
       !src_resource || src_resource->pipe_resource || !src_sub ||
       !src_sub->data)
      return false;

   const RECT dst = D3D9ClampRect(dst_sub, dst_rect);
   const RECT src = D3D9ClampRect(src_sub, src_rect);
   const LONG dst_width = dst.right - dst.left;
   const LONG dst_height = dst.bottom - dst.top;
   const LONG src_width = src.right - src.left;
   const LONG src_height = src.bottom - src.top;
   if (dst_width <= 0 || dst_height <= 0 ||
       src_width <= 0 || src_height <= 0)
      return true;

   const enum pipe_format src_format =
      D3D9FormatToPipe(src_resource->format);
   const UINT bpp = D3D9FormatBytesPerPixel(src_resource->format);
   const enum pipe_format dst_format =
      dst_resource->pipe_resource->format;
   if (src_format == PIPE_FORMAT_NONE || !bpp ||
       D3D9FormatIsBlockCompressed(src_resource->format) ||
       src_resource->format != dst_resource->format ||
       src_format != dst_format ||
       util_format_is_depth_or_stencil(src_format) ||
       util_format_is_depth_or_stencil(dst_format) ||
       dst_resource->pipe_resource->nr_samples > 1)
      return false;

   const size_t max_size = ~(size_t)0;
   const size_t width = (size_t)src_width;
   const size_t height = (size_t)src_height;
   const size_t bytes_per_pixel = (size_t)bpp;
   const size_t pitch = (size_t)src_sub->pitch;
   if (width > max_size / bytes_per_pixel)
      return false;

   const size_t row_bytes = width * bytes_per_pixel;
   if (!pitch || row_bytes > pitch ||
       (size_t)src.top > max_size / pitch)
      return false;

   size_t data_offset = (size_t)src.top * pitch;
   if ((size_t)src.left > (max_size - data_offset) / bytes_per_pixel)
      return false;
   data_offset += (size_t)src.left * bytes_per_pixel;

   if (data_offset > max_size - row_bytes)
      return false;
   const size_t remaining = max_size - data_offset - row_bytes;
   if (height - 1 > remaining / pitch)
      return false;

   const size_t required = data_offset + (height - 1) * pitch + row_bytes;
   if (required > src_sub->data_capacity)
      return false;

   struct pipe_resource templ;
   memset(&templ, 0, sizeof(templ));
   templ.target = PIPE_TEXTURE_2D;
   templ.format = src_format;
   templ.width0 = src_width;
   templ.height0 = src_height;
   templ.depth0 = 1;
   templ.array_size = 1;
   templ.last_level = 0;
   templ.nr_samples = 1;
   templ.nr_storage_samples = 1;
   templ.bind = PIPE_BIND_SAMPLER_VIEW;
   templ.usage = PIPE_USAGE_DEFAULT;

   struct pipe_resource *upload =
      device->screen->resource_create(device->screen, &templ);
   if (!upload)
      return false;

   struct pipe_box upload_box;
   memset(&upload_box, 0, sizeof(upload_box));
   upload_box.width = src_width;
   upload_box.height = src_height;
   upload_box.depth = 1;
   D3D9Resource upload_resource;
   memset(&upload_resource, 0, sizeof(upload_resource));
   upload_resource.format = src_resource->format;
   upload_resource.mip_levels = 1;
   upload_resource.pipe_resource = upload;
   const uint8_t *src_data = src_sub->data + data_offset;
   if (!D3D9TextureSubdata(device, &upload_resource, 0,
                           PIPE_MAP_WRITE |
                              PIPE_MAP_DISCARD_WHOLE_RESOURCE,
                           &upload_box, src_data, src_sub->pitch,
                           src_sub->slice_pitch)) {
      pipe_resource_reference(&upload, NULL);
      return false;
   }

   RECT upload_rect;
   upload_rect.left = 0;
   upload_rect.top = 0;
   upload_rect.right = src_width;
   upload_rect.bottom = src_height;
   struct pipe_blit_info info;
   D3D9InitBlitInfo(&info, dst_resource->pipe_resource,
                    D3D9PipeMipLevel(dst_resource,
                                     dst_subresource_index),
                    D3D9PipeLayer(dst_resource,
                                  dst_subresource_index),
                    dst_format, &dst,
                    upload, 0, 0, src_format, &upload_rect);
   info.filter = filter;
   device->pipe->blit(device->pipe, &info);
   pipe_resource_reference(&upload, NULL);

   dst_sub->cpu_dirty = false;
   D3D9MarkAutogenMipmapsDirty(dst_resource, dst_subresource_index);
   return true;
}

static bool
D3D9ResolveThenConvertPipe(D3D9Device *device, D3D9Resource *dst_resource,
                           D3D9SubResource *dst_sub,
                           UINT dst_subresource_index, const RECT *dst,
                           D3D9Resource *src_resource,
                           UINT src_subresource_index, const RECT *src)
{
   if (!device || !device->screen || !device->pipe || !device->pipe->blit ||
       !dst_resource || !dst_sub || !src_resource ||
       !dst_resource->pipe_resource || !src_resource->pipe_resource)
      return false;

   struct pipe_resource *dst_pipe = dst_resource->pipe_resource;
   struct pipe_resource *src_pipe = src_resource->pipe_resource;
   if (src_pipe->nr_samples <= 1 || dst_pipe->nr_samples != 1 ||
       src_pipe->format == dst_pipe->format ||
       src_pipe->target == PIPE_BUFFER || dst_pipe->target == PIPE_BUFFER)
      return false;

   const LONG dst_width = dst->right - dst->left;
   const LONG dst_height = dst->bottom - dst->top;
   const LONG src_width = src->right - src->left;
   const LONG src_height = src->bottom - src->top;
   if (dst_width <= 0 || dst_height <= 0 ||
       dst_width != src_width || dst_height != src_height)
      return false;

   struct pipe_resource templ;
   memset(&templ, 0, sizeof(templ));
   templ.target = PIPE_TEXTURE_2D;
   templ.format = src_pipe->format;
   templ.width0 = src_width;
   templ.height0 = src_height;
   templ.depth0 = 1;
   templ.array_size = 1;
   templ.last_level = 0;
   templ.nr_samples = 1;
   templ.nr_storage_samples = 1;
   templ.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
   templ.usage = PIPE_USAGE_DEFAULT;

   struct pipe_resource *resolved =
      device->screen->resource_create(device->screen, &templ);
   if (!resolved)
      return false;

   RECT resolved_rect;
   resolved_rect.left = 0;
   resolved_rect.top = 0;
   resolved_rect.right = src_width;
   resolved_rect.bottom = src_height;

   struct pipe_blit_info info;
   D3D9InitBlitInfo(&info, resolved, 0, 0, resolved->format, &resolved_rect,
                    src_pipe, D3D9PipeMipLevel(src_resource,
                                               src_subresource_index),
                    D3D9PipeLayer(src_resource, src_subresource_index),
                    src_pipe->format, src);
   device->pipe->blit(device->pipe, &info);

   D3D9InitBlitInfo(&info, dst_pipe,
                    D3D9PipeMipLevel(dst_resource, dst_subresource_index),
                    D3D9PipeLayer(dst_resource, dst_subresource_index),
                    dst_pipe->format, dst, resolved, 0, 0,
                    resolved->format, &resolved_rect);
   device->pipe->blit(device->pipe, &info);

   pipe_resource_reference(&resolved, NULL);
   dst_sub->cpu_dirty = false;
   D3D9MarkAutogenMipmapsDirty(dst_resource, dst_subresource_index);
   return true;
}

static bool
D3D9CopyRectPipe(D3D9Device *device, HANDLE dst_resource_handle,
                 UINT dst_subresource_index, const RECT *dst_rect,
                 HANDLE src_resource_handle, UINT src_subresource_index,
                 const RECT *src_rect, enum pipe_tex_filter filter)
{
   if (!device || !device->pipe || !device->pipe->resource_copy_region)
      return false;

   D3D9Resource *dst_resource = D3D9CastResource(dst_resource_handle);
   D3D9Resource *src_resource = D3D9CastResource(src_resource_handle);
   D3D9SubResource *dst_sub = D3D9GetSubResource(dst_resource_handle,
                                                 dst_subresource_index);
   D3D9SubResource *src_sub = D3D9GetSubResource(src_resource_handle,
                                                 src_subresource_index);
   if (!dst_resource || !src_resource || !src_sub || !dst_sub)
      return false;

   /* 源是解码目标时，3D 读它之前先在本设备的 3D 上下文上 GPU 等它的视频栅栏
    * （判定在 D3D9VideoState.h 的 VideoSyncBefore3DRead）。放在分流之前：CPU
    * 读回的几条路也经 3D 上下文把这一层画进暂存，等待同样挡在前面。 */
   D3D9VideoWaitBefore3DRead(device, src_resource, "copy-rect");

   if (D3D9CopyTextureToCpuDestination(device, dst_resource, dst_sub,
                                       dst_subresource_index, dst_rect,
                                       src_resource, src_sub,
                                       src_subresource_index, src_rect))
      return true;

   if (D3D9CopyCpuSourceToTexture(device, dst_resource, dst_sub,
                                  dst_subresource_index, dst_rect,
                                  src_resource, src_sub, src_rect))
      return true;

   if (D3D9BlitCpuOnlySourceToTexture(device, dst_resource, dst_sub,
                                      dst_subresource_index, dst_rect,
                                      src_resource, src_sub, src_rect,
                                      filter))
      return true;

   if (!dst_resource->pipe_resource || !src_resource->pipe_resource)
      return false;

   if (src_sub->cpu_dirty &&
       !D3D9UploadSubResource(device, src_resource, src_subresource_index))
      return false;

   const RECT dst = D3D9ClampRect(dst_sub, dst_rect);
   const RECT src = D3D9ClampRect(src_sub, src_rect);
   const LONG dst_width = dst.right - dst.left;
   const LONG dst_height = dst.bottom - dst.top;
   const LONG src_width = src.right - src.left;
   const LONG src_height = src.bottom - src.top;
   if (dst_width <= 0 || dst_height <= 0 || src_width <= 0 ||
       src_height <= 0)
      return true;

   if (src_resource == device->last_systemmem_texture &&
       dst_resource->managed_upload_complete &&
       D3D9ManagedUploadSourceClean(src_resource, dst_resource))
      return true;

   if (D3D9ResolveThenConvertPipe(device, dst_resource, dst_sub,
                                  dst_subresource_index, &dst,
                                  src_resource, src_subresource_index, &src))
      return true;

   const bool dst_depth_or_stencil =
      util_format_is_depth_or_stencil(dst_resource->pipe_resource->format);
   const bool src_depth_or_stencil =
      util_format_is_depth_or_stencil(src_resource->pipe_resource->format);
   if (dst_depth_or_stencil != src_depth_or_stencil)
      return false;

   if ((dst_depth_or_stencil ||
        dst_width != src_width || dst_height != src_height ||
        dst_resource->pipe_resource->format !=
        src_resource->pipe_resource->format ||
        dst_resource->pipe_resource->nr_samples !=
        src_resource->pipe_resource->nr_samples) &&
       device->pipe->blit) {
      struct pipe_blit_info info;
      D3D9InitBlitInfo(&info, dst_resource->pipe_resource,
                       D3D9PipeMipLevel(dst_resource, dst_subresource_index),
                       D3D9PipeLayer(dst_resource, dst_subresource_index),
                       dst_resource->pipe_resource->format, &dst,
                       src_resource->pipe_resource,
                       D3D9PipeMipLevel(src_resource, src_subresource_index),
                       D3D9PipeLayer(src_resource, src_subresource_index),
                       src_resource->pipe_resource->format, &src);
      info.filter = filter;
      device->pipe->blit(device->pipe, &info);
      dst_sub->cpu_dirty = false;
      D3D9MarkAutogenMipmapsDirty(dst_resource, dst_subresource_index);
      return true;
   }

   const LONG width = dst.right - dst.left < src.right - src.left ?
      dst.right - dst.left : src.right - src.left;
   const LONG height = dst.bottom - dst.top < src.bottom - src.top ?
      dst.bottom - dst.top : src.bottom - src.top;
   if (width <= 0 || height <= 0)
      return true;

   struct pipe_box src_box;
   D3D9PipeBoxFromRect(&src, &src_box);
   src_box.z = D3D9PipeLayer(src_resource, src_subresource_index);
   src_box.width = width;
   src_box.height = height;

   /* 有一边 CPU 映射不了（全屏主表面：StretchRect 读后备缓冲、
    * GetFrontBufferData 读前缓冲都落在这里）时改走 GPU blit。 */
   const d3d10umd_d9alloc::D3D9CopyRoute route = D3D9CopyRouteFor(
      device, "copy-rect", dst_resource->pipe_resource,
      dst_resource->cpu_invisible, src_resource->pipe_resource,
      src_resource->cpu_invisible);
   if (route == d3d10umd_d9alloc::COPY_ROUTE_REFUSE)
      return false;
   if (route == d3d10umd_d9alloc::COPY_ROUTE_GPU_BLIT) {
      D3D9BlitBox(device, dst_resource->pipe_resource,
                  D3D9PipeMipLevel(dst_resource, dst_subresource_index),
                  dst.left, dst.top,
                  D3D9PipeLayer(dst_resource, dst_subresource_index),
                  src_resource->pipe_resource,
                  D3D9PipeMipLevel(src_resource, src_subresource_index),
                  &src_box);
      dst_sub->cpu_dirty = false;
      D3D9MarkAutogenMipmapsDirty(dst_resource, dst_subresource_index);
      return true;
   }

   device->pipe->resource_copy_region(device->pipe,
                                      dst_resource->pipe_resource,
                                      D3D9PipeMipLevel(dst_resource,
                                                       dst_subresource_index),
                                      (unsigned)dst.left,
                                      (unsigned)dst.top,
                                      D3D9PipeLayer(dst_resource,
                                                   dst_subresource_index),
                                      src_resource->pipe_resource,
                                      D3D9PipeMipLevel(src_resource,
                                                       src_subresource_index),
                                      &src_box);
   dst_sub->cpu_dirty = false;
   D3D9MarkAutogenMipmapsDirty(dst_resource, dst_subresource_index);
   return true;
}

static bool
D3D9CopyVolumePipe(D3D9Device *device, HANDLE dst_resource_handle,
                   HANDLE src_resource_handle, const D3DDDIBOX *src_box,
                   UINT dst_x, UINT dst_y, UINT dst_z)
{
   if (!device || !device->pipe || !device->pipe->resource_copy_region)
      return false;

   D3D9Resource *dst_resource = D3D9CastResource(dst_resource_handle);
   D3D9Resource *src_resource = D3D9CastResource(src_resource_handle);
   if (!dst_resource || !src_resource || !dst_resource->pipe_resource ||
       !src_resource->pipe_resource || !dst_resource->surf_count ||
       !src_resource->surf_count)
      return false;

   D3D9SubResource *dst = &dst_resource->surfaces[0];
   D3D9SubResource *src = &src_resource->surfaces[0];
   if (src_box->Right <= src_box->Left || src_box->Bottom <= src_box->Top ||
       src_box->Back <= src_box->Front)
      return true;

   UINT width = src_box->Right - src_box->Left;
   UINT height = src_box->Bottom - src_box->Top;
   UINT depth = src_box->Back - src_box->Front;
   if (src_box->Right > src->width || src_box->Bottom > src->height ||
       src_box->Back > src->depth || dst_x > dst->width ||
       dst_y > dst->height || dst_z > dst->depth)
      return false;
   width = MIN2(width, dst->width - dst_x);
   height = MIN2(height, dst->height - dst_y);
   depth = MIN2(depth, dst->depth - dst_z);
   if (!width || !height || !depth)
      return true;

   if (src->cpu_dirty &&
       !D3D9UploadSubResource(device, src_resource, 0))
      return false;

   struct pipe_box box;
   D3D9PipeBoxFromD3DBox(src_box, &box);
   box.width = width;
   box.height = height;
   box.depth = depth;
   device->pipe->resource_copy_region(device->pipe,
                                      dst_resource->pipe_resource, 0,
                                      dst_x, dst_y, dst_z,
                                      src_resource->pipe_resource, 0,
                                      &box);
   dst->cpu_dirty = false;
   D3D9MarkAutogenMipmapsDirty(dst_resource, 0);
   return true;
}

static struct pipe_resource *
D3D9GetReadbackResource(D3D9Device *device, D3D9Resource *resource,
                        D3D9SubResource *sub)
{
   if (sub->readback_resource)
      return sub->readback_resource;

   if (!device || !device->screen || !resource || !resource->pipe_resource)
      return NULL;

   /* CPU 映射不了的资源由 GPU blit 填读回资源，读回资源要能作渲染目标 */
   if (resource->cpu_invisible) {
      sub->readback_resource = D3D9CreateLinearStaging(
         device, resource->pipe_resource->format, sub->width, sub->height);
      D3D9Tracef("ReadbackResource resource=%p pipe=%p readback=%p "
                 "format=%u size=%ux%u linear-staging (cpu-invisible)\n",
                 resource, resource->pipe_resource, sub->readback_resource,
                 resource->pipe_resource->format, sub->width, sub->height);
      return sub->readback_resource;
   }

   struct pipe_resource templ;
   memset(&templ, 0, sizeof(templ));
   templ.target = resource->pipe_resource->target;
   templ.format = resource->pipe_resource->format;
   templ.width0 = sub->width;
   templ.height0 = sub->height;
   templ.depth0 = sub->depth ? sub->depth : 1;
   templ.array_size = 1;
   templ.last_level = 0;
   templ.nr_samples = 1;
   templ.nr_storage_samples = 1;
   templ.usage = PIPE_USAGE_STAGING;

   sub->readback_resource = device->screen->resource_create(device->screen,
                                                            &templ);
   D3D9Tracef("ReadbackResource resource=%p pipe=%p readback=%p "
              "format=%u size=%ux%ux%u\n",
              resource, resource->pipe_resource, sub->readback_resource,
              templ.format, templ.width0, templ.height0, templ.depth0);
   return sub->readback_resource;
}

static void *
D3D9ReadbackTextureLock(D3D9Device *device, D3D9Resource *resource,
                        D3D9SubResource *sub, UINT subresource_index,
                        unsigned usage, const struct pipe_box *box,
                        D3DDDIARG_LOCK *data)
{
   if (!device || !device->pipe || !device->pipe->resource_copy_region ||
       !device->pipe->texture_map || !resource || !resource->pipe_resource ||
       !sub || !box || !data)
      return NULL;

   struct pipe_resource *readback =
      D3D9GetReadbackResource(device, resource, sub);
   if (!readback)
      return NULL;

   struct pipe_box full_box;
   memset(&full_box, 0, sizeof(full_box));
   full_box.width = sub->width;
   full_box.height = sub->height;
   full_box.depth = sub->depth ? sub->depth : 1;

   /* CPU 映射不了的资源（GetRenderTargetData 读全屏后备缓冲、Lock 主表面）
    * 由 GPU blit 拷进读回资源，CPU 只映射读回资源。 */
   const d3d10umd_d9alloc::D3D9CopyRoute route = D3D9CopyRouteFor(
      device, "readback", readback, false, resource->pipe_resource,
      resource->cpu_invisible);
   if (route == d3d10umd_d9alloc::COPY_ROUTE_REFUSE)
      return NULL;
   if (route == d3d10umd_d9alloc::COPY_ROUTE_GPU_BLIT) {
      full_box.z = D3D9PipeLayer(resource, subresource_index);
      D3D9BlitBox(device, readback, 0, 0, 0, 0, resource->pipe_resource,
                  D3D9PipeMipLevel(resource, subresource_index), &full_box);
   } else {
      device->pipe->resource_copy_region(device->pipe, readback, 0,
                                         0, 0, 0,
                                         resource->pipe_resource,
                                         D3D9PipeMipLevel(resource,
                                                          subresource_index),
                                         &full_box);
   }
   D3D9FlushLabeled(device, 0, "D3D9 resource readback");

   void *map = device->pipe->texture_map(device->pipe, readback, 0,
                                         usage, box, &sub->transfer);
   if (!map || !sub->transfer) {
      sub->transfer = NULL;
      return NULL;
   }

   sub->transfer_on_readback = true;
   sub->transfer_write = (usage & PIPE_MAP_WRITE) != 0;
   sub->transfer_box = *box;
   data->Pitch = sub->transfer->stride;
   data->SlicePitch = sub->transfer->layer_stride;
   D3D9Tracef("ReadbackTextureLock resource=%p sub=%u box=%d,%d,%d "
              "%dx%dx%d usage=0x%x\n",
              resource, subresource_index, box->x, box->y, box->z,
              box->width, box->height, box->depth, usage);
   return map;
}

static void
D3D9EndReadbackLock(D3D9Device *device, D3D9SubResource *sub)
{
   if (!device || !device->pipe || !sub || !sub->transfer)
      return;

   if (device->pipe->texture_unmap)
      device->pipe->texture_unmap(device->pipe, sub->transfer);
   sub->transfer = NULL;
   sub->transfer_on_readback = false;
   sub->transfer_write = false;
   memset(&sub->transfer_box, 0, sizeof(sub->transfer_box));
}

static bool
D3D9CopyTextureToCpuDestination(D3D9Device *device,
                                D3D9Resource *dst_resource,
                                D3D9SubResource *dst_sub,
                                UINT dst_subresource_index,
                                const RECT *dst_rect,
                                D3D9Resource *src_resource,
                                D3D9SubResource *src_sub,
                                UINT src_subresource_index,
                                const RECT *src_rect)
{
   if (!device || !device->pipe || !device->pipe->texture_map ||
       !device->pipe->texture_unmap || !dst_resource || !dst_sub ||
       !src_resource || !src_sub || D3D9PoolNeedsReadback(dst_resource->pool))
      return false;

   if (!src_resource->pipe_resource ||
       src_resource->pipe_resource->target == PIPE_BUFFER ||
       src_resource->format != dst_resource->format || src_sub->transfer ||
       dst_sub->transfer || dst_sub->cpu_locked)
      return false;

   if (!D3D9EnsureCpuBacking(dst_sub))
      return false;

   if (src_sub->cpu_dirty &&
       !D3D9UploadSubResource(device, src_resource, src_subresource_index))
      return false;

   const RECT dst = D3D9ClampRect(dst_sub, dst_rect);
   const RECT src = D3D9ClampRect(src_sub, src_rect);
   const LONG width = dst.right - dst.left < src.right - src.left ?
      dst.right - dst.left : src.right - src.left;
   const LONG height = dst.bottom - dst.top < src.bottom - src.top ?
      dst.bottom - dst.top : src.bottom - src.top;
   if (width <= 0 || height <= 0)
      return true;

   const UINT bpp = D3D9FormatBytesPerPixel(src_resource->format);
   if (!bpp)
      return false;

   struct pipe_box src_box;
   D3D9PipeBoxFromRect(&src, &src_box);
   src_box.width = width;
   src_box.height = height;

   D3DDDIARG_LOCK src_lock;
   memset(&src_lock, 0, sizeof(src_lock));
   void *src_map = D3D9ReadbackTextureLock(device, src_resource, src_sub,
                                           src_subresource_index,
                                           PIPE_MAP_READ, &src_box,
                                           &src_lock);
   if (!src_map)
      return false;

   const size_t row_bytes = (size_t)width * bpp;
   const unsigned src_stride = src_sub->transfer->stride;
   const unsigned dst_stride = dst_sub->pitch;
   const uint8_t *src_bytes = (const uint8_t *)src_map;
   uint8_t *dst_bytes = dst_sub->data +
      (size_t)dst.top * dst_sub->pitch + (size_t)dst.left * bpp;
   for (LONG y = 0; y < height; ++y) {
      memcpy(dst_bytes + (size_t)y * dst_stride,
             src_bytes + (size_t)y * src_stride, row_bytes);
   }

   D3D9EndReadbackLock(device, src_sub);
   dst_sub->cpu_dirty = false;
   D3D9Tracef("CopyTextureToCpuDestination dst=%p/%u src=%p/%u box=%ldx%ld\n",
              dst_resource, dst_subresource_index,
              src_resource, src_subresource_index, width, height);
   return true;
}

bool
D3D9UploadSubResource(D3D9Device *device, D3D9Resource *resource,
                      UINT subresource_index)
{
   if (!device || !device->pipe || !resource || !resource->pipe_resource ||
       subresource_index >= resource->surf_count)
      return false;

   D3D9SubResource *sub = &resource->surfaces[subresource_index];
   if (!sub->cpu_dirty || !sub->data)
      return true;

   if (resource->pipe_resource->target == PIPE_BUFFER) {
      if (!device->pipe->buffer_subdata) {
         D3D9Warnf("unsupported CPU-sourced buffer upload without pipe "
                   "buffer_subdata resource=%p sub=%u\n",
                   resource, subresource_index);
         return false;
      }
   } else if (!device->pipe->texture_subdata) {
      D3D9Warnf("unsupported CPU-sourced texture upload without pipe "
                "texture_subdata resource=%p sub=%u\n",
                resource, subresource_index);
      return false;
   }

   if (resource->pipe_resource->target != PIPE_BUFFER &&
       (!sub->width || !sub->height))
      return false;

   D3D9Tracef("UploadSubResource resource=%p sub=%u allocation=0x%lx "
              "size=%ux%ux%u\n",
              resource, subresource_index, (unsigned long)sub->allocation,
              sub->width, sub->height, sub->depth);

   struct pipe_box box;
   memset(&box, 0, sizeof(box));
   box.z = D3D9PipeLayer(resource, subresource_index);
   box.width = sub->width;
   box.height = sub->height;
   box.depth = sub->depth ? sub->depth : 1;

   if (resource->pipe_resource->target == PIPE_BUFFER &&
       device->pipe->buffer_subdata) {
      device->pipe->buffer_subdata(device->pipe, resource->pipe_resource,
                                   PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE,
                                   0, (unsigned)sub->size, sub->data);
   } else {
      if (!D3D9TextureSubdata(device, resource, subresource_index,
                              PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE,
                              &box, sub->data, sub->pitch,
                              sub->slice_pitch))
         return false;
   }
   sub->cpu_dirty = false;
   D3D9MarkAutogenMipmapsDirty(resource, subresource_index);
   if (D3D9PoolNeedsReadback(resource->pool)) {
      if (sub->owns_data)
         free(sub->data);
      sub->data = NULL;
      sub->data_capacity = 0;
      sub->owns_data = false;
   }
   return true;
}

static bool
D3D9ResourceIsTexture(const D3D9Resource *resource)
{
   return resource &&
      (resource->flags.Texture || resource->flags.CubeMap ||
       resource->flags.Volume);
}

static UINT
D3D9ManagedUploadSrcSubResource(const D3D9Resource *src,
                                const D3D9Resource *dst,
                                UINT src_base_subresource,
                                UINT dst_subresource)
{
   if (src && dst && src->flags.CubeMap && dst->flags.CubeMap &&
       src->mip_levels && dst->mip_levels) {
      const UINT face = dst_subresource / dst->mip_levels;
      const UINT mip = dst_subresource % dst->mip_levels;
      return face * src->mip_levels + src_base_subresource + mip;
   }

   return src_base_subresource + dst_subresource;
}

static bool
D3D9ResourcesMatchForManagedUpload(const D3D9Resource *src,
                                   const D3D9Resource *dst,
                                   UINT *src_base_subresource)
{
   if (src_base_subresource)
      *src_base_subresource = 0;

   if (!D3D9ResourceIsTexture(src) || !D3D9ResourceIsTexture(dst) ||
       !dst->pipe_resource || src->format != dst->format ||
       src->flags.CubeMap != dst->flags.CubeMap ||
       src->flags.Volume != dst->flags.Volume)
      return false;

   if (src->surf_count == dst->surf_count &&
       src->mip_levels == dst->mip_levels) {
      for (UINT i = 0; i < src->surf_count; ++i) {
         if (src->surfaces[i].width != dst->surfaces[i].width ||
             src->surfaces[i].height != dst->surfaces[i].height ||
             src->surfaces[i].depth != dst->surfaces[i].depth)
            return false;
      }
      return true;
   }

   if (src->flags.CubeMap && dst->flags.CubeMap &&
       src->mip_levels >= dst->mip_levels &&
       src->surf_count >= src->mip_levels * 6 &&
       dst->surf_count == dst->mip_levels * 6) {
      const UINT max_base = src->mip_levels - dst->mip_levels;
      for (UINT base = 1; base <= max_base; ++base) {
         bool match = true;
         for (UINT i = 0; i < dst->surf_count; ++i) {
            const UINT src_index =
               D3D9ManagedUploadSrcSubResource(src, dst, base, i);
            const D3D9SubResource *src_sub = &src->surfaces[src_index];
            const D3D9SubResource *dst_sub = &dst->surfaces[i];

            if (src_sub->width != dst_sub->width ||
                src_sub->height != dst_sub->height ||
                src_sub->depth != dst_sub->depth) {
               match = false;
               break;
            }
         }
         if (match) {
            if (src_base_subresource)
               *src_base_subresource = base;
            return true;
         }
      }
   }

   if (!src->flags.Texture || dst->flags.CubeMap || dst->flags.Volume ||
       !src->mip_levels || !dst->mip_levels ||
       dst->surf_count != dst->mip_levels ||
       src->surf_count < dst->surf_count)
      return false;

   for (UINT base = 1; base + dst->surf_count <= src->surf_count; ++base) {
      bool match = true;
      for (UINT i = 0; i < dst->surf_count; ++i) {
         const D3D9SubResource *src_sub = &src->surfaces[base + i];
         const D3D9SubResource *dst_sub = &dst->surfaces[i];

         if (src_sub->width != dst_sub->width ||
             src_sub->height != dst_sub->height ||
             src_sub->depth != dst_sub->depth) {
            match = false;
            break;
         }
      }
      if (match) {
         if (src_base_subresource)
            *src_base_subresource = base;
         return true;
      }
   }

   return false;
}

static bool
D3D9ResourcesMatchForVolumeUpload(const D3D9Resource *src,
                                  const D3D9Resource *dst,
                                  UINT *src_base_subresource)
{
   if (src_base_subresource)
      *src_base_subresource = 0;

   if (!src || !dst || !src->flags.Volume || !dst->flags.Volume ||
       !src->mip_levels || !dst->mip_levels ||
       !D3D9FormatsHaveSameMemoryLayout(src->format, dst->format) ||
       src->surf_count < dst->surf_count)
      return false;

   for (UINT base = 0; base + dst->surf_count <= src->surf_count; ++base) {
      bool match = true;

      for (UINT i = 0; i < dst->surf_count; ++i) {
         const D3D9SubResource *src_sub = &src->surfaces[base + i];
         const D3D9SubResource *dst_sub = &dst->surfaces[i];

         if (src_sub->width != dst_sub->width ||
             src_sub->height != dst_sub->height ||
             src_sub->depth != dst_sub->depth) {
            match = false;
            break;
         }
      }

      if (match) {
         if (src_base_subresource)
            *src_base_subresource = base;
         return true;
      }
   }

   return false;
}

static bool
D3D9ResourcesMatchForManagedBufferUpload(const D3D9Resource *src,
                                         const D3D9Resource *dst)
{
   if (!src || !dst || !src->surf_count || !dst->surf_count ||
       src->pool != D3DDDIPOOL_SYSTEMMEM ||
       dst->pool == D3DDDIPOOL_SYSTEMMEM)
      return false;

   if (src->flags.VertexBuffer != dst->flags.VertexBuffer ||
       src->flags.IndexBuffer != dst->flags.IndexBuffer ||
       !(src->flags.VertexBuffer || src->flags.IndexBuffer))
      return false;

   return src->surfaces[0].size == dst->surfaces[0].size;
}

static bool
D3D9ManagedUploadSourceClean(const D3D9Resource *src, const D3D9Resource *dst)
{
   UINT src_base_subresource = 0;
   if (!D3D9ResourcesMatchForManagedUpload(src, dst, &src_base_subresource))
      return false;

   for (UINT i = 0; i < dst->surf_count; ++i) {
      const UINT src_index =
         D3D9ManagedUploadSrcSubResource(src, dst, src_base_subresource, i);
      if (src->surfaces[src_index].cpu_dirty)
         return false;
   }

   return true;
}

static bool
D3D9UploadManagedTextureData(D3D9Device *device, D3D9Resource *dst,
                             D3D9Resource *src)
{
   if (!device || !device->pipe || !device->pipe->texture_subdata ||
       !dst || !src)
      return false;

   UINT src_base_subresource = 0;
   if (!D3D9ResourcesMatchForManagedUpload(src, dst, &src_base_subresource))
      return false;

   if (!src_base_subresource && src->surf_count == dst->surf_count &&
       src->mip_levels == dst->mip_levels) {
      if (src->managed_default_resource &&
          src->managed_default_resource != dst &&
          src->managed_default_resource->managed_source_resource == src)
         src->managed_default_resource->managed_source_resource = NULL;
      if (dst->managed_source_resource &&
          dst->managed_source_resource != src &&
          dst->managed_source_resource->managed_default_resource == dst)
         dst->managed_source_resource->managed_default_resource = NULL;
      src->managed_default_resource = dst;
      dst->managed_source_resource = src;
      pipe_resource_reference(&src->managed_default_pipe_resource,
                              dst->pipe_resource);
   } else if (src->managed_default_pipe_resource) {
      pipe_resource_reference(&dst->managed_source_pipe_resource,
                              src->managed_default_pipe_resource);
      dst->managed_source_base_level =
         D3D9PipeMipLevel(src, src_base_subresource);
   }

   bool uploaded = false;
   for (UINT i = 0; i < dst->surf_count; ++i) {
      const UINT src_index =
         D3D9ManagedUploadSrcSubResource(src, dst, src_base_subresource, i);
      D3D9SubResource *src_sub = &src->surfaces[src_index];
      D3D9SubResource *dst_sub = &dst->surfaces[i];
      if (!src_sub->data)
         continue;

      struct pipe_box box;
      memset(&box, 0, sizeof(box));
      box.z = D3D9PipeLayer(dst, i);
      box.width = dst_sub->width;
      box.height = dst_sub->height;
      box.depth = dst_sub->depth ? dst_sub->depth : 1;

      if (!D3D9TextureSubdata(device, dst, i,
                              PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE,
                              &box, src_sub->data, src_sub->pitch,
                              src_sub->slice_pitch))
         return false;
      dst_sub->cpu_dirty = false;
      src_sub->cpu_dirty = false;
      D3D9MarkAutogenMipmapsDirty(dst, i);
      uploaded = true;
   }

   dst->managed_upload_complete = uploaded;
   return uploaded;
}

static bool
D3D9UploadVolumeTextureData(D3D9Device *device, D3D9Resource *dst,
                            D3D9Resource *src)
{
   if (!device || !device->pipe || !device->pipe->texture_subdata ||
       !dst || !src || !dst->pipe_resource)
      return false;

   if (D3D9PoolNeedsReadback(src->pool))
      return false;

   UINT src_base_subresource = 0;
   if (!D3D9ResourcesMatchForVolumeUpload(src, dst, &src_base_subresource))
      return false;

   for (UINT i = 0; i < dst->surf_count; ++i) {
      D3D9SubResource *src_sub = &src->surfaces[src_base_subresource + i];
      D3D9SubResource *dst_sub = &dst->surfaces[i];
      if (!src_sub->data)
         return false;

      struct pipe_box box;
      memset(&box, 0, sizeof(box));
      box.width = dst_sub->width;
      box.height = dst_sub->height;
      box.depth = dst_sub->depth ? dst_sub->depth : 1;

      if (!D3D9TextureSubdata(device, dst, i,
                              PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE,
                              &box, src_sub->data, src_sub->pitch,
                              src_sub->slice_pitch))
         return false;

      dst_sub->cpu_dirty = false;
      src_sub->cpu_dirty = false;
      D3D9MarkAutogenMipmapsDirty(dst, i);
   }

   return true;
}

/* 本进程有 D3D9 设备建或登记拷贝程序失败过。只拦还没建的设备
 * （D3D9Present.h 的 KitFailureStopsProcess）；D3D10/11 前端的同类标记在
 * Device.cpp，两边各管各的设备。 */
static volatile LONG s_d3d9_kit_off;

/* 交 Blt 帧之前按 DecideKitGate 处理拷贝程序：要建就建、上下文换了就再登记，
 * 回处理之后的判定（KIT_GATE_NOT_NEEDED、KIT_GATE_USE 或某个 SKIP）。hctx 是
 * 这一帧交给 pfnPresentCb 的运行时上下文，登记用同一个函数从同一个 pipe 取。
 *
 * 登记失败时这台设备与本进程还没建的设备的 Blt 帧都返回 E_FAIL、不调
 * pfnPresentCb：D3D9 的 DDI 不把窗口句柄交给驱动（D3DDDIARG_PRESENT 与
 * D3DDDICB_PRESENT 都没有窗口字段 [SDK: um/d3dumddi.h]），
 * 前端做不了 D3D10/11 那样的 GDI 读回；照旧交帧则运行时回成功、内核拒掉，
 * 应用以为帧已上屏，窗口却一直不变。回错至少让运行时与应用知道这一帧没出去。 */
static d3d10umd_d9present::KitGate
D3D9PresentKitPrepare(D3D9Device *device, const D3D9Resource *src_resource,
                      unsigned present_flags, void *hctx)
{
   using namespace d3d10umd_d9present;

   KitQuery q;
   memset(&q, 0, sizeof(q));
   q.flags_value = present_flags;
   q.src_format = (unsigned)src_resource->format;
#if defined(D3D10UMD_HAVE_PRESENT_KIT)
   q.kit_compiled = true;
#endif
   q.state = device->present_kit_state;
   q.process_off = s_d3d9_kit_off != 0;
   q.registered_context = (uint64_t)(uintptr_t)device->present_kit_context;
   q.present_context = (uint64_t)(uintptr_t)hctx;

   const KitGate gate = DecideKitGate(q);
   if (gate != KIT_GATE_BUILD && gate != KIT_GATE_REREGISTER)
      return gate;

#if defined(D3D10UMD_HAVE_PRESENT_KIT)
   bool built = true;
   if (gate == KIT_GATE_BUILD) {
      /* 回调表传前缀副本：D3D9 按 WIN7 档编，结构体本身收不下拷贝程序要的
       * WDDM2 回调；PresentKit.cpp 断言它用的回调都在这段前缀里。 */
      device->present_kit = PresentKit_Create(
         device->screen, (const D3DDDI_DEVICECALLBACKS *)device->rt_callbacks,
         device->hRTDevice);
      built = device->present_kit != NULL;
   } else {
      device->present_kit_reregisters++;
      DebugPrintf("present kit: owner=d3d9 device=%p context changed %p -> %p "
                  "(panfrost group rebuilt; the old context and its registration "
                  "are gone); registering the copy program again\n",
                  (void *)device, device->present_kit_context, hctx);
   }

   void *reg_context = NULL;
   const bool registered =
      built && PresentKit_RegisterOwner(device->present_kit, device->hRTAdapter,
                                        device->pipe, "d3d9", &reg_context);
   const KitState state = KitStateAfter(gate, built, registered);
   device->present_kit_state = state;
   if (state == KIT_REGISTERED) {
      device->present_kit_context = reg_context;
      DebugPrintf("present kit: owner=d3d9 device=%p hRTDevice=%p ready and "
                  "registered on context=%p (%s); blt presents of this device go "
                  "through the GPU copy\n",
                  (void *)device, device->hRTDevice, reg_context,
                  gate == KIT_GATE_BUILD ? "first blt present" : "after context change");
   } else {
      /* 原因行由 PresentKit_Create / PresentKit_RegisterOwner 写在上面 */
      if (device->present_kit) {
         PresentKit_Destroy(device->present_kit);
         device->present_kit = NULL;
      }
      device->present_kit_context = NULL;
      if (KitFailureStopsProcess(state))
         InterlockedExchange(&s_d3d9_kit_off, 1);
      DebugPrintf("present kit: owner=d3d9 device=%p hRTDevice=%p context=%p %s "
                  "(reason above); blt presents of this device, and of D3D9 "
                  "devices of this process that have no copy program yet, return "
                  "E_FAIL without pfnPresentCb (the D3D9 DDI gives the driver no "
                  "window, so there is no GDI readback)\n",
                  (void *)device, device->hRTDevice, hctx,
                  state == KIT_BUILD_FAILED ? "has no copy program"
                                            : "could not register the copy program");
   }

   q.state = state;
   q.process_off = s_d3d9_kit_off != 0;
   q.registered_context = (uint64_t)(uintptr_t)device->present_kit_context;
   return DecideKitGate(q);
#else
   return KIT_GATE_SKIP_UNAVAILABLE;
#endif
}

void
D3D9PresentKitRelease(D3D9Device *device)
{
   using namespace d3d10umd_d9present;

   if (!device)
      return;

   unsigned skipped = 0;
   for (unsigned i = 0; i < KIT_GATE_SKIP_COUNT; ++i)
      skipped += device->present_kit_skips[i];

   /* 只交过 Flip 帧、或一帧没交的设备不写这一行 */
   if (device->present_kit || device->present_kit_state != KIT_NOT_BUILT ||
       device->present_kit_copies || skipped) {
      char detail[256];
      size_t n = 0;
      detail[0] = '\0';
      for (unsigned i = 0; i < KIT_GATE_SKIP_COUNT && n < sizeof(detail); ++i) {
         int w = snprintf(detail + n, sizeof(detail) - n, " %s=%u",
                          KitGateName((KitGate)(KIT_GATE_SKIP_FIRST + i)),
                          device->present_kit_skips[i]);
         if (w < 0)
            break;
         n += (size_t)w;
      }
      DebugPrintf("present kit: owner=d3d9 device=%p dropped with the device "
                  "(state=%s, copy program %s) gpu_copy=%u reregistered=%u "
                  "skipped=%u:%s\n",
                  (void *)device, KitStateName(device->present_kit_state),
                  device->present_kit ? "destroyed" : "not held",
                  device->present_kit_copies, device->present_kit_reregisters,
                  skipped, detail);
   }

#if defined(D3D10UMD_HAVE_PRESENT_KIT)
   if (device->present_kit)
      PresentKit_Destroy(device->present_kit);
#endif
   device->present_kit = NULL;
   device->present_kit_context = NULL;
}

/* 设备销毁前的最后几步（D3D9Lock.h 的 ExitTrace）：本文件的入口在交回返回值之前
 * 各记一项，D3D9PresentCountFinal（D3D9DestroyDevice 调）把这一行写出来。只记不
 * 看，不改返回码，也不改判定。程序呈现一帧就自行退出（TrackMania，开发板实测
 * 退出码 0、游戏自己不写错误行）时，这一行是"停在哪一步"的唯一原文。 */
static void
D3D9ExitStep(const char *entry, HRESULT hr)
{
   d3d10umd_d9lock::ExitTraceNote(&d3d10umd_d9lock::ExitTraceShared(), entry,
                                  (int32_t)hr);
}

/* 呈现计数：交给 pfnPresentCb 的帧数，进程内累计（静态量跨设备）。until-kill 程序
 * 靠它判有没有画面（rk3588gpu-win/docs/d3d9/testing/apps/testing.md 的判据 3a）：被拒绝、被跳过
 * 的帧没有到内核，不计入。Present1 只交第 0 个源，它到了 pfnPresentCb 计一次
 * （D3D9PresentToRuntime 的 counts_frame），其余的源不交、不计。
 * 前 10 次各写一行（判"不足 10 次"要用到第 10 次），之后每 256 次一行；设备销毁
 * 时由 D3D9PresentCountFinal 再写一行最终值。只计数，不改呈现路径。 */
static volatile LONG d3d9_present_count = 0;

void
D3D9PresentCountFinal(const char *device_state)
{
   char steps[320];

   DebugPrintf("D3D9Present count final #%u\n", (unsigned)d3d9_present_count);

   /* 最后几步：销毁设备之前的那几个入口与它们交回运行时的返回码，行首是销毁
    * 时刻的设备状态。failures 为 0 时驱动这一段时间里没有交过失败码，程序是照
    * 自己的判断退出的；非 0 时行里带最近一次失败的入口、返回码与第几步。
    * state=ok 另有意义：运行时没有把设备置成丢失或移除，之后的入口也没有被
    * 状态门挡过，应用看到的 TestCooperativeLevel 不可能不是 S_OK。读法见
    * rk3588gpu-win/docs/d3d9/device/README.md 的"TrackMania 第一帧后退出"。 */
   d3d10umd_d9lock::ExitTraceFormatWithState(
      &d3d10umd_d9lock::ExitTraceShared(), device_state, steps, sizeof(steps));
   DebugPrintf("d3d9 exit trace: %s\n", steps);
}

/* Present 交运行时回调（device->callbacks.pfnPresentCb，
 * D3DDDICB_PRESENT）。字段口径同 D3D10/11 前端 DxgiFns.cpp PresentCbSubmit
 * （D3D9 侧的结构与入口是 D3DDDI_DEVICECALLBACKS 那一套）[SDK: um/d3dumddi.h]：
 *   hSrcAllocation = 源子资源的 KMT 分配句柄（交换链表面走自建分
 *     配，surfaces[].allocation）；
 *   hDstAllocation = 运行时给了目的资源时它的分配句柄，否则 0（目的由内核
 *     定）[SDK: um/d3dumddi.h "if non-zero, it's the destination"]；
 *   hContext = 渲染所用的运行时上下文（panfrost_wddm_context_runtime_
 *     hcontext，呈现包排在已提交渲染之后）；BroadcastContextCount = 0。
 * 纯判定（哪个出口、缺什么报什么）在 D3D9Present.h；交不出去时返回 E_FAIL，
 * 原因按对象与取值写一次，之后只计数（D3D9Lock.h 的 RejectSlot）。
 * 交帧前先 flush：panfrost 屏的批次由 pipe->flush 提交，
 * hContext 的组序保证呈现包排在本帧渲染之后。
 * 本函数交一个源。Present1 只交第 0 个源（D3D9Present1 的注释），调用一次；
 * counts_frame 为真的那一次才计呈现计数。 */
static HRESULT
D3D9PresentToRuntime(D3D9Device *device, D3D9Resource *src_resource,
                     UINT src_subresource_index, D3DKMT_HANDLE dst_allocation,
                     unsigned present_flags, unsigned flip_interval,
                     bool flip_interval_valid, bool counts_frame)
{
   static const char *path_name[] = {
      "runtime-callback",
      "no-pfnPresentCb",
      "no-source-allocation",
      "msaa-source-unresolved",
      "no-runtime-hcontext",
   };

   d3d10umd_d9present::PresentQuery query;
   memset(&query, 0, sizeof(query));
   query.flags_value = present_flags;
   query.src_allocation = 0;
   query.dst_allocation = (unsigned)dst_allocation;
   query.has_present_cb = device && device->callbacks.pfnPresentCb != NULL;

   void *hctx = NULL;
   if (device && device->pipe)
      hctx = panfrost_wddm_context_runtime_hcontext(device->pipe);
   query.has_hcontext = hctx != NULL;

   D3D9SubResource *src_sub =
      D3D9GetSubResource(src_resource, src_subresource_index);
   if (src_sub)
      query.src_allocation = (unsigned)src_sub->allocation;
   query.msaa_source = src_resource && src_resource->pipe_resource &&
                       src_resource->pipe_resource->nr_samples > 1;

   const d3d10umd_d9present::PresentPath path =
      d3d10umd_d9present::DecidePath(query);
   if (path != d3d10umd_d9present::PRESENT_RUNTIME_CB) {
      /* 拒绝要写原因：对象（资源与子资源）、字段（分配句柄、采样数）、
       * 取值与返回码；同一原因只写第一次，之后只计数。 */
      static d3d10umd_d9lock::RejectSlot skip_slots[4] = {};
      d3d10umd_d9lock::RejectSlot *slot = &skip_slots[path - 1];
      if (d3d10umd_d9lock::RejectHit(slot)) {
         D3D9Warnf("present skipped owner=d3d9 reason=%s resource=%p "
                   "sub=%u src_allocation=0x%lx dst_allocation=0x%lx "
                   "samples=%u flags=0x%08x -> E_FAIL (miss #%u)\n",
                   path_name[path],
                   (void *)src_resource, src_subresource_index,
                   (unsigned long)(src_sub ? src_sub->allocation : 0),
                   (unsigned long)dst_allocation,
                   src_resource && src_resource->pipe_resource ?
                      src_resource->pipe_resource->nr_samples : 0u,
                   present_flags, slot->count);
      }
      return E_FAIL;
   }

   /* Blt 帧要求交帧的上下文已登记拷贝程序，没登记成功就写原因、
    * 返回 E_FAIL，不调 pfnPresentCb（内核会以 0xc00000bb 拒，而运行时照样回成功）。
    * 同一原因进程内只写第一次，每台设备的计数在设备销毁时汇总一行。 */
   const d3d10umd_d9present::KitGate gate =
      D3D9PresentKitPrepare(device, src_resource, present_flags, hctx);
   if (gate >= d3d10umd_d9present::KIT_GATE_SKIP_FIRST) {
      const unsigned idx =
         (unsigned)gate - (unsigned)d3d10umd_d9present::KIT_GATE_SKIP_FIRST;
      static d3d10umd_d9lock::RejectSlot kit_slots
         [d3d10umd_d9present::KIT_GATE_SKIP_COUNT] = {};
      device->present_kit_skips[idx]++;
      if (d3d10umd_d9lock::RejectHit(&kit_slots[idx])) {
         char fields[160];
         d3d10umd_d9present::FormatKitSkipFields(
            fields, sizeof(fields), gate, device->present_kit_state,
            (unsigned)src_resource->format, src_sub->width, src_sub->height,
            present_flags);
         D3D9Warnf("present skipped owner=d3d9 %s device=%p context=%p "
                   "resource=%p sub=%u src_allocation=0x%lx -> E_FAIL without "
                   "pfnPresentCb (miss #%u)\n",
                   fields, (void *)device, hctx, (void *)src_resource,
                   src_subresource_index, (unsigned long)src_sub->allocation,
                   kit_slots[idx].count);
      }
      return E_FAIL;
   }
   if (gate == d3d10umd_d9present::KIT_GATE_USE)
      device->present_kit_copies++;

   /* 全屏翻页帧的详细日志。只带 Flip 一类的帧由内核翻页，
    * 不看拷贝程序登记；翻页间隔与立即翻页标志由运行时送进内核的呈现结构，
    * 驱动原样收下（BuildFlipPassThrough 只解码，不改写），这里把它们照原值
    * 写出来供上板核对。两个入口都带 FlipInterval，interval 是入口的原值。 */
   if (d3d10umd_d9present::PresentModelFor(present_flags) ==
       d3d10umd_d9present::PRESENT_MODEL_FLIP) {
      const d3d10umd_d9present::FlipPassThrough flip =
         d3d10umd_d9present::BuildFlipPassThrough(present_flags,
                                                  flip_interval_valid,
                                                  flip_interval);
      D3D9Tracef("d3d9 present flip flags=0x%08x immediate=%u interval=%u "
                 "dst=0x%lx src_allocation=0x%lx -> pfnPresentCb (kernel "
                 "flip; no copy program registration)\n",
                 flip.flags_value, flip.immediate ? 1u : 0u,
                 flip.flip_interval,
                 (unsigned long)dst_allocation,
                 (unsigned long)query.src_allocation);
   }

   /* 源是解码目标时，交帧之前先在本设备的 3D 上下文上 GPU 等它的视频栅栏：扫描
    * 与翻页读的是解码写出来的那一片（判定在 D3D9VideoState.h 的
    * VideoSyncBefore3DRead）。等待排在下面的交帧前 flush 之前。 */
   D3D9VideoWaitBefore3DRead(device, src_resource, "Present");

   D3D9FlushLabeled(device, 0, "D3D9 present pre-flush");

   const d3d10umd_d9present::PresentCbArgs args =
      d3d10umd_d9present::BuildCbArgs(query);
   D3DDDICB_PRESENT cb;
   memset(&cb, 0, sizeof(cb));
   cb.hSrcAllocation = (D3DKMT_HANDLE)args.h_src_allocation;
   cb.hDstAllocation = (D3DKMT_HANDLE)args.h_dst_allocation;
   cb.hContext = hctx;
   cb.BroadcastContextCount = 0;

   HRESULT hr = device->callbacks.pfnPresentCb(device->hRTDevice, &cb);

   /* 呈现计数：只数交给内核的帧；前 10 次与之后每 256 次各写一行（判据 3a）。 */
   if (counts_frame) {
      const unsigned present_total =
         (unsigned)InterlockedIncrement(&d3d9_present_count);
      if (present_total <= 10 || (present_total % 256) == 0)
         DebugPrintf("D3D9Present count #%u\n", present_total);
   }

   /* 回调回设备移除码时记终态；全屏翻页的其它失败记为可
    * 恢复的丢失（全屏独占失去焦点那一类，运行时随后用 Reset 重建资源）。
    * 窗口帧的普通失败不改设备状态；回设备移除/丢失码时照判，窗口路径与
    * 加本判定之前相同。 */
   D3D9DeviceRecordCallback(
      device, hr,
      d3d10umd_d9present::PresentModelFor(present_flags) ==
         d3d10umd_d9present::PRESENT_MODEL_FLIP,
      "present-callback");

   /* 成败各一条限频行（同 DxgiFns.cpp PresentCbSubmit 的口径：Present 每秒可
    * 达 60+，不限频会把日志灌爆）。 */
   static unsigned ok_log = 0;
   static unsigned fail_log = 0;
   unsigned *counter = SUCCEEDED(hr) ? &ok_log : &fail_log;
   if (d3d10umd_log_slot(counter)) {
      DebugPrintf("D3D9PresentCb %s #%u: hr=0x%08lx hRTDevice=%p "
                  "hSrcAllocation=0x%lx hDstAllocation=0x%lx hContext=%p "
                  "resource=%p sub=%u flags=0x%08x\n",
                  SUCCEEDED(hr) ? "ok" : "FAILED", *counter,
                  (unsigned long)hr, device->hRTDevice,
                  (unsigned long)cb.hSrcAllocation,
                  (unsigned long)cb.hDstAllocation, hctx,
                  (void *)src_resource, src_subresource_index, present_flags);
   }
   return hr;
}

static size_t
D3D9ResourceDimensionSize(const D3DDDIARG_CREATERESOURCE *data,
                          const D3DDDI_SURFACEINFO *surface)
{
   const UINT depth = surface->Depth ? surface->Depth : 1;
   if (data->Flags.VertexBuffer || data->Flags.IndexBuffer)
      return surface->Width;

   const UINT pitch =
      D3D9AlignPitch(D3D9FormatRowPitch(data->Format, surface->Width));
   return (size_t)pitch * D3D9FormatRowCount(data->Format,
                                             surface->Height) * depth;
}

static UINT
D3D9ResourcePitch(const D3DDDIARG_CREATERESOURCE *data,
                  const D3DDDI_SURFACEINFO *surface)
{
   if (data->Flags.VertexBuffer || data->Flags.IndexBuffer)
      return surface->Width;
   return D3D9AlignPitch(D3D9FormatRowPitch(data->Format, surface->Width));
}

static UINT
D3D9ResourceSlicePitch(const D3DDDIARG_CREATERESOURCE *data,
                       const D3DDDI_SURFACEINFO *surface, UINT pitch)
{
   if (data->Flags.VertexBuffer || data->Flags.IndexBuffer)
      return surface->Width;
   return pitch * D3D9FormatRowCount(data->Format, surface->Height);
}

static void
D3D9FreeResource(D3D9Resource *resource)
{
   if (!resource)
      return;

   /* 视频格式资源的其余平面别名、紧凑区与视频字段（D3D9VideoResource.cpp）。
    * 第 0 个平面别名就是下面 pipe_resource 的那一份引用，由这里放。 */
   D3D9VideoResourceRelease(resource);
   /* 当过视频处理输入的 RGB 表面存着采样视图，它们引用 pipe_resource，先放。 */
   D3D9VideoRgbChannelsRelease(resource);
   pipe_resource_reference(&resource->pipe_resource, NULL);
   pipe_resource_reference(&resource->managed_default_pipe_resource, NULL);
   pipe_resource_reference(&resource->managed_source_pipe_resource, NULL);
   for (UINT i = 0; i < resource->surf_count; ++i) {
      pipe_resource_reference(&resource->surfaces[i].readback_resource, NULL);
      pipe_resource_reference(
         &resource->surfaces[i].worker_upload_buffer, NULL);
      if (resource->surfaces[i].owns_data)
         free(resource->surfaces[i].data);
   }
   free(resource->surfaces);
   free(resource);
}

static HRESULT
D3D9DeallocateResource(D3D9Device *device, D3D9Resource *resource)
{
   if (!device || !resource)
      return E_INVALIDARG;

   bool has_allocation = false;
   for (UINT i = 0; i < resource->surf_count; ++i)
      has_allocation |= resource->surfaces[i].allocation != 0;

   /* 前端发不发 pfnDeallocateCb 按本项目 kmod 的销毁归属规则
    * 定（D3D9Lock.h 的 FrontendDealloc，对照 pan_wddm_kmod.c 的 bo_free 三态）：
    * 自建分配（own_allocation）的销毁由 kmod 的 bo_free 在 BO 最后一次
    * 放时按 hResource 发 Deallocate2，前端再发一次运行时回失败；打开的分配
    * （wddm_owned=0 导入）生命周期归运行时，前端不发；剩下的遗留形态按资源
    * 句柄发、没有运行时资源关联的按句柄表发。 */
   const d3d10umd_d9lock::DeallocMode mode =
      d3d10umd_d9lock::FrontendDealloc(resource->own_allocation,
                                       resource->pipe_resource != NULL,
                                       resource->runtime_handle != NULL,
                                       has_allocation);
   if (mode == d3d10umd_d9lock::DEALLOC_NONE)
      return S_OK;

   if (!device->callbacks.pfnDeallocateCb) {
      D3D9Warnf("ERROR: D3D9 resource deallocation unavailable "
                "owner=d3d9-resource reason=missing-pfnDeallocateCb "
                "action=retain-resource resource=%p runtime=%p\n",
                resource, resource->runtime_handle);
      return E_NOTIMPL;
   }

   if (resource->runtime_handle) {
      D3DDDICB_DEALLOCATE deallocate;
      memset(&deallocate, 0, sizeof(deallocate));
      deallocate.hResource = resource->runtime_handle;
      HRESULT hr = device->callbacks.pfnDeallocateCb(device->hRTDevice,
                                                     &deallocate);
      D3D9Tracef("DeallocateCb resource=%p runtime=%p hr=0x%08lx\n",
                 resource, resource->runtime_handle, hr);
      if (FAILED(hr)) {
         D3D9DeviceRecordCallback(device, hr, false, "deallocate-callback");
         D3D9Warnf("ERROR: D3D9 resource deallocation failed "
                   "owner=d3d9-resource reason=pfnDeallocateCb-failed "
                   "action=retain-resource resource=%p runtime=%p "
                   "status=0x%08lx\n",
                   resource, resource->runtime_handle, hr);
         return hr;
      }

      resource->runtime_handle = NULL;
      for (UINT i = 0; i < resource->surf_count; ++i)
         resource->surfaces[i].allocation = 0;
      return S_OK;
   }

   for (UINT i = 0; i < resource->surf_count; ++i) {
      if (!resource->surfaces[i].allocation)
         continue;

      D3DKMT_HANDLE allocation = resource->surfaces[i].allocation;
      D3DDDICB_DEALLOCATE deallocate;
      memset(&deallocate, 0, sizeof(deallocate));
      deallocate.NumAllocations = 1;
      deallocate.HandleList = &allocation;
      HRESULT hr = device->callbacks.pfnDeallocateCb(device->hRTDevice,
                                                     &deallocate);
      D3D9Tracef("DeallocateCb allocation=0x%lx hr=0x%08lx\n",
                 (unsigned long)allocation, hr);
      if (FAILED(hr)) {
         D3D9DeviceRecordCallback(device, hr, false, "deallocate-callback");
         D3D9Warnf("ERROR: D3D9 allocation deallocation failed "
                   "owner=d3d9-resource reason=pfnDeallocateCb-failed "
                   "action=retain-resource resource=%p subresource=%u "
                   "allocation=0x%lx status=0x%08lx\n",
                   resource, i, (unsigned long)allocation, hr);
         return hr;
      }
      for (UINT j = i; j < resource->surf_count; ++j) {
         if (resource->surfaces[j].allocation == allocation)
            resource->surfaces[j].allocation = 0;
      }
   }

   return S_OK;
}

static HRESULT
D3D9CopyInitialData(const D3DDDIARG_CREATERESOURCE *data,
                    D3D9SubResource *dst,
                    const D3DDDI_SURFACEINFO *src)
{
   if (!src->pSysMem)
      return S_OK;

   if (!D3D9PoolNeedsReadback(data->Pool)) {
      dst->data = (uint8_t *)(uintptr_t)src->pSysMem;
      dst->data_capacity = dst->size;
      dst->owns_data = false;
      dst->cpu_dirty = true;
      return S_OK;
   }

   dst->data = (uint8_t *)malloc(dst->size);
   if (!dst->data)
      return E_OUTOFMEMORY;
   dst->owns_data = true;
   dst->data_capacity = dst->size;

   if (data->Flags.VertexBuffer || data->Flags.IndexBuffer) {
      memcpy(dst->data, src->pSysMem, dst->size);
      dst->cpu_dirty = true;
      return S_OK;
   }

   const UINT row_bytes = D3D9FormatRowPitch(data->Format, src->Width);
   const UINT rows = D3D9FormatRowCount(data->Format, src->Height);
   const UINT depth = src->Depth ? src->Depth : 1;
   const UINT src_pitch = src->SysMemPitch ? src->SysMemPitch : row_bytes;
   const UINT src_slice_pitch =
      src->SysMemSlicePitch ? src->SysMemSlicePitch : src_pitch * rows;

   for (UINT z = 0; z < depth; ++z) {
      const uint8_t *src_slice = (const uint8_t *)src->pSysMem +
         (size_t)z * src_slice_pitch;
      uint8_t *dst_slice = dst->data + (size_t)z * dst->slice_pitch;
      for (UINT y = 0; y < rows; ++y)
         memcpy(dst_slice + (size_t)y * dst->pitch,
                src_slice + (size_t)y * src_pitch,
                row_bytes);
   }

   dst->cpu_dirty = true;
   return S_OK;
}


HRESULT APIENTRY
D3D9SetPriority(HANDLE hDevice, const D3DDDIARG_SETPRIORITY *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || !data->hResource)
      return E_INVALIDARG;
   D3D9Tracef("SetPriority resource=%p priority=%u\n",
              data->hResource, data->Priority);
   D3D9_STATE_GATE(device, "SetPriority");

   D3D9Resource *resource = D3D9CastResource(data->hResource);
   resource->priority = data->Priority;
   return S_OK;
}

HRESULT APIENTRY
D3D9VolBlt(HANDLE hDevice, const D3DDDIARG_VOLUMEBLT *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data)
      return E_INVALIDARG;
   D3D9Tracef("VolBlt dst=%p src=%p dst=(%u,%u,%u)\n",
              data->hDstResource, data->hSrcResource,
              data->DstX, data->DstY, data->DstZ);
   /* 体纹理上传与拷贝进 pipe，见 D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "VolBlt");
   D3D9_STATE_GATE(device, "VolBlt");

   D3D9Resource *dst_resource = D3D9CastResource(data->hDstResource);
   D3D9Resource *src_resource = D3D9CastResource(data->hSrcResource);
   if (D3D9UploadVolumeTextureData(device, dst_resource, src_resource))
      return S_OK;

   if (D3D9CopyVolumePipe(device, data->hDstResource, data->hSrcResource,
                          &data->SrcBox, data->DstX, data->DstY,
                          data->DstZ))
      return S_OK;

   D3D9Warnf("unsupported volume blit without pipe copy dst=%p src=%p\n",
             data->hDstResource, data->hSrcResource);
   return D3D9DeviceFailureResult(device, E_NOTIMPL, "VolBlt");
}

HRESULT APIENTRY
D3D9BufBlt(HANDLE hDevice, const D3DDDIARG_BUFFERBLT *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data)
      return E_INVALIDARG;
   D3D9Tracef("BufBlt dst=%p src=%p offset=%u srcrange=%u+%u\n",
              data->hDstResource, data->hSrcResource, data->Offset,
              data->SrcRange.Offset, data->SrcRange.Size);
   /* 缓冲拷贝进 pipe（resource_copy_region），见 D3D9Private.h 的 pipe_lock
    * 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "BufBlt");
   D3D9_STATE_GATE(device, "BufBlt");

   return D3D9DeviceFailureResult(
      device, D3D9CopyBuffer(device, data->hDstResource,
                             data->hSrcResource, data->Offset,
                             data->SrcRange.Offset, data->SrcRange.Size),
      "BufBlt");
}

HRESULT APIENTRY
D3D9TexBlt(HANDLE hDevice, const D3DDDIARG_TEXBLT *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data)
      return E_INVALIDARG;

   D3D9Tracef("TexBlt dst=%p src=%p face=%u dstpoint=(%ld,%ld)\n",
              data->hDstResource, data->hSrcResource, data->CubeMapFace,
              (long)data->DstPoint.x, (long)data->DstPoint.y);
   /* 纹理拷贝进 pipe（缩放或换格式时走 pipe->blit，即 u_blitter 的内部绘制），
    * 见 D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "TexBlt");
   D3D9_STATE_GATE(device, "TexBlt");
   D3D9Resource *dst_resource = D3D9CastResource(data->hDstResource);
   D3D9Resource *src_resource = D3D9CastResource(data->hSrcResource);
   if (src_resource && dst_resource &&
       src_resource->pool == D3DDDIPOOL_SYSTEMMEM &&
       (src_resource->flags.Texture || src_resource->flags.CubeMap) &&
       !src_resource->flags.Volume && src_resource->mip_levels > 1 &&
       data->CubeMapFace == 0 && data->DstPoint.x == 0 &&
       data->DstPoint.y == 0 && data->SrcRect.left == 0 &&
       data->SrcRect.top == 0 &&
       data->SrcRect.right == (LONG)src_resource->surfaces[0].width &&
       data->SrcRect.bottom == (LONG)src_resource->surfaces[0].height &&
       D3D9ResourcesMatchForManagedUpload(src_resource, dst_resource, NULL)) {
      return D3D9UploadManagedTextureData(device, dst_resource,
                                          src_resource) ? S_OK : E_NOTIMPL;
   }

   RECT dst_rect;
   dst_rect.left = data->DstPoint.x;
   dst_rect.top = data->DstPoint.y;
   dst_rect.right = dst_rect.left + (data->SrcRect.right - data->SrcRect.left);
   dst_rect.bottom = dst_rect.top + (data->SrcRect.bottom - data->SrcRect.top);

   if (D3D9CopyRectPipe(device, data->hDstResource, data->CubeMapFace,
                        &dst_rect, data->hSrcResource, data->CubeMapFace,
                        &data->SrcRect, PIPE_TEX_FILTER_NEAREST))
      return S_OK;

   D3D9Warnf("unsupported texture blit without pipe copy dst=%p src=%p "
             "sub=%u\n",
             data->hDstResource, data->hSrcResource, data->CubeMapFace);
   return D3D9DeviceFailureResult(device, E_NOTIMPL, "TexBlt");
}

#if D3D9_UMD_COMPILED_VERSION >= 0x3004
/* WIN8 块的三个拷贝入口：结构是旧入口的结构尾部多一个 CopyFlags
 * [SDK: um/d3dumddi.h]。本驱动报 WDDM1_3 档时旧入口留空，运行时
 * 只调这三个（D3D9FuncTable.h 的整表校验），所以拷出前缀交旧实现。CopyFlags
 * 的两位 NO_OVERWRITE、DISCARD 是允许驱动省同步或丢旧内容的提示
 * [SDK: um/d3dumddi.h]，按普通拷贝做结果一样；第一次见到非 0 的
 * 取值写一行，未定义的位另写出来。 */
static void
D3D9NoteCopyFlags(const char *entry, UINT copy_flags)
{
   static volatile LONG logged;
   if (!copy_flags)
      return;
   const UINT known = d3d10umd_d9funcs::COPY_FLAG_NO_OVERWRITE |
                      d3d10umd_d9funcs::COPY_FLAG_DISCARD;
   if (InterlockedCompareExchange(&logged, 1, 0) == 0)
      DebugPrintf("d3d9ddi: %s CopyFlags=0x%08x (NO_OVERWRITE/DISCARD are "
                  "copied as a plain blit; unknown bits 0x%08x ignored)\n",
                  entry, copy_flags, copy_flags & ~known);
}

HRESULT APIENTRY
D3D9VolBlt1(HANDLE hDevice, const D3DDDIARG_VOLUMEBLT1 *data)
{
   if (!data)
      return E_INVALIDARG;
   D3D9Tracef("VolBlt1 dst=%p src=%p copyflags=0x%08x\n",
              data->hDstResource, data->hSrcResource, data->CopyFlags);
   D3D9NoteCopyFlags("VolBlt1", data->CopyFlags);
   D3DDDIARG_VOLUMEBLT blt;
   blt.hDstResource = data->hDstResource;
   blt.hSrcResource = data->hSrcResource;
   blt.DstX = data->DstX;
   blt.DstY = data->DstY;
   blt.DstZ = data->DstZ;
   blt.SrcBox = data->SrcBox;
   return D3D9VolBlt(hDevice, &blt);
}

HRESULT APIENTRY
D3D9BufBlt1(HANDLE hDevice, const D3DDDIARG_BUFFERBLT1 *data)
{
   if (!data)
      return E_INVALIDARG;
   D3D9Tracef("BufBlt1 dst=%p src=%p copyflags=0x%08x\n",
              data->hDstResource, data->hSrcResource, data->CopyFlags);
   D3D9NoteCopyFlags("BufBlt1", data->CopyFlags);
   D3DDDIARG_BUFFERBLT blt;
   blt.hDstResource = data->hDstResource;
   blt.hSrcResource = data->hSrcResource;
   blt.Offset = data->Offset;
   blt.SrcRange = data->SrcRange;
   return D3D9BufBlt(hDevice, &blt);
}

HRESULT APIENTRY
D3D9TexBlt1(HANDLE hDevice, const D3DDDIARG_TEXBLT1 *data)
{
   if (!data)
      return E_INVALIDARG;
   D3D9Tracef("TexBlt1 dst=%p src=%p copyflags=0x%08x\n",
              data->hDstResource, data->hSrcResource, data->CopyFlags);
   D3D9NoteCopyFlags("TexBlt1", data->CopyFlags);
   D3DDDIARG_TEXBLT blt;
   blt.hDstResource = data->hDstResource;
   blt.hSrcResource = data->hSrcResource;
   blt.CubeMapFace = data->CubeMapFace;
   blt.DstPoint = data->DstPoint;
   blt.SrcRect = data->SrcRect;
   return D3D9TexBlt(hDevice, &blt);
}
#endif /* D3D9_UMD_COMPILED_VERSION >= 0x3004 */

HRESULT APIENTRY
D3D9SetRenderTarget(HANDLE hDevice, const D3DDDIARG_SETRENDERTARGET *data)
{
   D3D9Tracef("SetRenderTarget hDevice=%p data=%p rt=%u resource=%p sub=%u\n",
              hDevice, data, data ? data->RenderTargetIndex : 0,
              data ? data->hRenderTarget : NULL,
              data ? data->SubResourceIndex : 0);

   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data ||
       data->RenderTargetIndex >= ARRAYSIZE(device->render_targets))
      return E_INVALIDARG;

   D3D9_STATE_GATE(device, "SetRenderTarget");
   device->render_targets[data->RenderTargetIndex] = data->hRenderTarget;
   device->render_target_subresources[data->RenderTargetIndex] =
      data->SubResourceIndex;
   if (data->RenderTargetIndex == 0) {
      D3D9SubResource *sub =
         D3D9GetSubResource(data->hRenderTarget, data->SubResourceIndex);
      if (sub) {
         device->viewport.X = 0;
         device->viewport.Y = 0;
         device->viewport.Width = sub->width;
         device->viewport.Height = sub->height;
      }
   }
   return S_OK;
}

HRESULT APIENTRY
D3D9SetDepthStencil(HANDLE hDevice, const D3DDDIARG_SETDEPTHSTENCIL *data)
{
   D3D9Tracef("SetDepthStencil hDevice=%p data=%p resource=%p\n",
              hDevice, data, data ? data->hZBuffer : NULL);

   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data)
      return E_INVALIDARG;

   D3D9_STATE_GATE(device, "SetDepthStencil");
   device->depth_stencil = data->hZBuffer;
   return S_OK;
}

/* 呈现用表面的自建分配——pfnAllocateCb 建分配挂到运行时资源
 * （hResource = 运行时资源句柄），资源级 RKG_SURF_PRIV + 分配级
 * RKG_ALLOC_PRIV2，再经 resource_from_handle 自有导入。私有数据的字段构建与
 * 校验口径在 D3D9Alloc.h（单测 D3D9Alloc_test.cpp）。失败返回 E_OUTOFMEMORY，
 * 日志写对象、请求的几何与返回码。 */
static struct pipe_resource *
D3D9CreateOwnAllocResource(D3D9Device *device, D3D9Resource *resource,
                           const D3DDDIARG_CREATERESOURCE *data,
                           const struct pipe_resource *templ,
                           D3DKMT_HANDLE *out_allocation)
{
   const d3d10umd_d9alloc::D3D9AllocInfo info = D3D9ResourceAllocInfo(data);
   const uint32_t bytes_per_pixel = D3D9FormatBlockSize(data->Format);
   const uint32_t width = resource->surfaces[0].width;
   const uint32_t height = resource->surfaces[0].height;
   const uint32_t pitch = d3d10umd_d9alloc::pitch_for(width, bytes_per_pixel);
   d3d10umd_d9alloc::D3D9SurfPriv surf;
   d3d10umd_d9alloc::D3D9AllocPriv2 priv2;

   if (!pitch || (uint64_t)pitch * height > 0xFFFFFFFFull ||
       !d3d10umd_d9alloc::surf_priv_fill(&info, width, height, pitch, &surf)) {
      D3D9Warnf("ERROR: own allocation refused resource=%p format=%u "
                "size=%ux%u reason=no-dxgi-format\n",
                resource, data->Format, width, height);
      return NULL;
   }
   d3d10umd_d9alloc::alloc_priv2_fill((uint64_t)pitch * height,
                                      d3d10umd_d9alloc::alloc_scanout(&info),
                                      &priv2);

   /* 全屏主表面的扫描格式。内核的翻页与模式核对只接受 32 位
    * RGB 两档（A8R8G8B8 / X8R8G8B8），别的格式要经 Blt 改格式，翻页路径不接
    * （见 dispout_vidpn.c 的格式核对）。这类主表面照建自建分配——
    * Present 仍然要有分配句柄，无法创建更糟——但按原因记一次，便于确认内核是不是
    * 把每一帧按"格式与提交模式不符"降级。 */
   if (d3d10umd_d9alloc::alloc_scanout(&info) &&
       !d3d10umd_d9present::PrimaryScanoutFormatOk(data->Format)) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged,
                    "unsupported D3D9 primary scanout resource=%p format=%u "
                    "scanout_format=%u reason=format-not-scannable "
                    "action=own-allocation-without-scanout\n",
                    resource, data->Format,
                    d3d10umd_d9present::PrimaryScanoutDxgi(data->Format));
   }

   RKG_SURF_PRIV rkg_surf;
   RKG_ALLOC_PRIV2 rkg_priv2;
   memset(&rkg_surf, 0, sizeof(rkg_surf));
   rkg_surf.Magic = surf.magic;
   rkg_surf.Version = (uint16_t)surf.version;
   rkg_surf.Flags = (uint16_t)surf.flags;
   rkg_surf.Width = surf.width;
   rkg_surf.Height = surf.height;
   rkg_surf.Pitch = surf.pitch;
   rkg_surf.Format = surf.format;
   rkg_surf.BindFlags = surf.bind_flags;
   rkg_surf.MiscFlags = surf.misc_flags;
   rkg_surf.MipLevels = surf.mip_levels;
   rkg_surf.ArraySize = surf.array_size;
   rkg_surf.SampleCount = surf.sample_count;
   rkg_surf.Reserved = surf.reserved;
   rkg_surf.Modifier = surf.modifier;
   memset(&rkg_priv2, 0, sizeof(rkg_priv2));
   rkg_priv2.Base.Magic = priv2.magic;
   rkg_priv2.Base.Version = (uint16_t)priv2.version;
   rkg_priv2.Base.Flags = (uint16_t)priv2.flags;
   rkg_priv2.Size = priv2.size;
   rkg_priv2.Alignment = priv2.alignment;
   rkg_priv2.Reserved = priv2.reserved;

   D3DDDI_ALLOCATIONINFO2 ai;
   memset(&ai, 0, sizeof(ai));
   if (d3d10umd_d9alloc::alloc_scanout(&info)) {
      /* 运行时靠这两位认主表面（D3D9 的 VidPnSourceId 跟着
       * Flags.Primary 来）。共享的主表面（D3D9Ex 全屏交换链以
       * SharedResource|Primary|Texture 到达）同样要这两位：DWM 打开这份共享
       * 面合成，内核靠 Primary 位与 F_SCANOUT 把它放进第 2 段才能扫描。 */
      ai.Flags.Primary = 1;
      ai.VidPnSourceId = data->VidPnSourceId;
      if (data->Flags.SharedResource) {
         static volatile LONG logged;
         if (InterlockedExchange(&logged, 1) == 0) {
            D3D9Tracef("primary shared resource carries the Primary allocation "
                       "bit resource=%p format=%u size=%ux%u "
                       "reason=dwm-opens-the-shared-primary\n",
                       resource, data->Format, width, height);
         }
      }
   }
   ai.pPrivateDriverData = &rkg_priv2;
   ai.PrivateDriverDataSize = sizeof(rkg_priv2);

   D3DDDICB_ALLOCATE alloc;
   memset(&alloc, 0, sizeof(alloc));
   alloc.pPrivateDriverData = &rkg_surf;
   alloc.PrivateDriverDataSize = sizeof(rkg_surf);
   alloc.hResource = resource->runtime_handle;
   alloc.NumAllocations = 1;
   alloc.pAllocationInfo2 = &ai;

   HRESULT hr = device->callbacks.pfnAllocateCb(device->hRTDevice, &alloc);
   D3D9DeviceRecordCallback(device, hr, false, "allocate-callback");
   if (FAILED(hr) || !ai.hAllocation) {
      D3D9Warnf("ERROR: own allocation failed resource=%p "
                "runtime=%p format=%u size=%ux%u pitch=%u status=0x%08lx\n",
                resource, resource->runtime_handle, data->Format, width,
                height, pitch, (unsigned long)hr);
      return NULL;
   }

   struct winsys_handle wh;
   memset(&wh, 0, sizeof(wh));
   wh.type = WINSYS_HANDLE_TYPE_WDDM_ALLOCATION;
   wh.handle = (void *)(uintptr_t)ai.hAllocation;
   wh.stride = pitch;
   wh.size = (uint64_t)pitch * height;
   wh.modifier = d3d10umd_d9alloc::MODIFIER_LINEAR;
   wh.wddm_owned = 1;
   wh.wddm_hrt_resource = resource->runtime_handle;
   /* 只能放在扫描段的分配（可显示与不可 CPU 访问两位都带，或带主表面位）：
    * 自有导入之后若被改为借来，驻留管理按这个标志取固定 1 s 宽限期。 */
   wh.wddm_scanout_only =
      d3d10umd_policy::AllocPrivScanoutOnly(rkg_priv2.Base.Flags);

   struct pipe_resource *pipe_resource =
      device->screen->resource_from_handle(device->screen, templ, &wh,
                                           D3D9PipeUsage(data->Pool));
   if (!pipe_resource) {
      D3D9Warnf("ERROR: own allocation import failed resource=%p "
                "allocation=0x%lx size=%ux%u pitch=%u\n",
                resource, (unsigned long)ai.hAllocation, width, height, pitch);
      /* 收干净刚建的分配：按资源销毁（hResource 非 NULL 时运行时忽略
       * NumAllocations/HandleList）；CreateResource 失败后运行时不会调
       * DestroyResource。 */
      D3DDDICB_DEALLOCATE d;
      memset(&d, 0, sizeof(d));
      d.hResource = resource->runtime_handle;
      hr = device->callbacks.pfnDeallocateCb(device->hRTDevice, &d);
      if (FAILED(hr)) {
         D3D9DeviceRecordCallback(device, hr, false, "deallocate-callback");
         D3D9Warnf("ERROR: own allocation cleanup failed resource=%p "
                   "status=0x%08lx\n", resource, (unsigned long)hr);
      }
      return NULL;
   }

   D3D9Tracef("OwnAlloc resource=%p runtime=%p allocation=0x%lx format=%u "
              "size=%ux%u pitch=%u scanout=%u\n",
              resource, resource->runtime_handle,
              (unsigned long)ai.hAllocation, data->Format, width, height,
              pitch, data->Flags.Primary);
   *out_allocation = ai.hAllocation;
   return pipe_resource;
}

/* 建资源的形态表：每种形态写一行，之后只计数。
 * key 取运行时给的形态字段（Flags 原值、格式、池、面数、mip 数、多采样）；
 * 宽高与 pipe 格式不进 key——同一形态换尺寸或换屏格式不改变走哪条路，行里写
 * 第一次见到的取值。表满后只写一行，之后的形态不再登记。 */
struct D3D9ShapeSlot {
   uint32_t key[6];
   unsigned count;
};

static const unsigned D3D9_SHAPE_SLOT_COUNT = 32;
static D3D9ShapeSlot d3d9_shape_slots[D3D9_SHAPE_SLOT_COUNT];
static volatile LONG d3d9_shape_slots_used;
static volatile LONG d3d9_shape_overflow_logged;

static void
D3D9ResourceLogShape(const D3DDDIARG_CREATERESOURCE *data,
                     enum pipe_format pipe_format, unsigned pipe_bind,
                     unsigned width, unsigned height, const char *reason_name)
{
   const uint32_t key[6] = {
      (uint32_t)data->Flags.Value, (uint32_t)data->Format, (uint32_t)data->Pool,
      (uint32_t)data->SurfCount, (uint32_t)data->MipLevels,
      (uint32_t)data->MultisampleType,
   };
   D3D9ShapeSlot *slot = NULL;

   for (unsigned i = 0; i < D3D9_SHAPE_SLOT_COUNT; ++i) {
      if (!memcmp(d3d9_shape_slots[i].key, key, sizeof(key))) {
         slot = &d3d9_shape_slots[i];
         break;
      }
   }
   if (!slot) {
      const LONG index = InterlockedIncrement(&d3d9_shape_slots_used) - 1;
      if (index >= (LONG)D3D9_SHAPE_SLOT_COUNT) {
         D3D9WarnOncef(&d3d9_shape_overflow_logged,
                       "resource shape table full: further shapes are not "
                       "logged resource=%p format=%u flags=0x%08x\n",
                       data->hResource, data->Format, data->Flags.Value);
         return;
      }
      slot = &d3d9_shape_slots[index];
      memcpy(slot->key, key, sizeof(key));
   }
   const unsigned count = ++slot->count;

   /* 第一次写全，之后按 256 的整数倍写一行（带次数），其余只计数。 */
   if (count != 1 && count % 256 != 0)
      return;
   DebugPrintf("d3d9ddi: CreateResource shape #%u: flags=0x%08x format=%u "
               "pool=%u %ux%u surfaces=%u levels=%u ms=%u pipe_format=%u "
               "bind=0x%x -> %s count=%u\n",
               (unsigned)(slot - d3d9_shape_slots), data->Flags.Value,
               data->Format, data->Pool, width, height, data->SurfCount,
               data->MipLevels, data->MultisampleType, (unsigned)pipe_format,
               pipe_bind, reason_name ? reason_name : "unknown", count);
}

/* user_memory：CreateResource2 带 UserMemory 且已过 D3D9UserMem.h 的判定。
 * 这时每个子资源的 data 直接指向 pSysMem（行距按 SysMemPitch），资源不建
 * gallium 资源，与纯 CPU 的平面表面走同一类拷贝与 Lock 路径。 */
static HRESULT
D3D9CreateResourceImpl(HANDLE hDevice, D3DDDIARG_CREATERESOURCE *data,
                       bool user_memory)
{
   D3D9Tracef("CreateResource hDevice=%p data=%p resource=%p format=%u pool=%u "
              "surfaces=%u levels=%u flags=0x%08x rt=%u primary=%u "
              "discard_rt=%u texture=%u vb=%u ib=%u z=%u vidpn=%u "
              "multisample=%u\n",
              hDevice, data, data ? data->hResource : NULL,
              data ? data->Format : 0, data ? data->Pool : 0,
              data ? data->SurfCount : 0, data ? data->MipLevels : 0,
              data ? data->Flags.Value : 0,
              data ? data->Flags.RenderTarget : 0,
              data ? data->Flags.Primary : 0,
              data ? data->Flags.DiscardRenderTarget : 0,
              data ? data->Flags.Texture : 0,
              data ? data->Flags.VertexBuffer : 0,
              data ? data->Flags.IndexBuffer : 0,
              data ? data->Flags.ZBuffer : 0,
              data ? data->VidPnSourceId : 0,
              data ? data->MultisampleType : 0);

   if (!hDevice || !data || !data->pSurfList || !data->SurfCount)
      return E_INVALIDARG;

   D3D9Device *device = (D3D9Device *)hDevice;
   /* 建资源会分 ralloc、描述符池与 BO，与绘制线程共用 pipe，见 D3D9Private.h
    * 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "CreateResource");
   /* 运行时 Reset 的重建以 CreateResource 到达驱动，LOST 下放行，
    * REMOVED 下挡。 */
   D3D9_STATE_GATE_ALLOW_LOST(device, "CreateResource");
   D3D9Resource *resource = (D3D9Resource *)calloc(1, sizeof(*resource));
   if (!resource)
      return E_OUTOFMEMORY;

   resource->runtime_handle = data->hResource;
   resource->format = data->Format;
   resource->pool = data->Pool;
   resource->flags = data->Flags;
   resource->surf_count = data->SurfCount;
   resource->mip_levels = data->MipLevels;
   resource->surfaces = (D3D9SubResource *)calloc(data->SurfCount,
                                                  sizeof(*resource->surfaces));
   if (!resource->surfaces) {
      free(resource);
      return E_OUTOFMEMORY;
   }

   /* 压缩缓冲（九种格式之一、设有 DecodeCompressedBuffer 位）：任何 Pool 都只建
    * CPU 后备存储，宽度即字节数，解码时按缓冲描述读出（D3D9VideoResource.cpp）。
    * user_memory 一并传进去：用户内存的存储是程序的内存，不能静默换成驱动的
    * calloc 后备，由那一侧按原因拒绝。 */
   if (d3d10umd_d9vstate::IsCompressedBuffer(
          (uint32_t)data->Format, data->Flags.DecodeCompressedBuffer != 0)) {
      const HRESULT hr =
         D3D9VideoCompressedBufferCreate(device, data, resource, user_memory);
      if (FAILED(hr)) {
         D3D9FreeResource(resource);
         return hr;
      }
      data->hResource = resource;
      return S_OK;
   }

   /* 四种视频格式（NV12、P010、YUY2、AYUV）按 D3D11 视频格式资源的同一套布局
    * 建：一次分配、按平面导入别名，布局函数只有 VideoFormat.h 一处。分流放在
    * 共享拒绝判定之前——视频格式的共享表面带 SharedResource 到达，own_path
    * 只认呈现用表面，先判会把它们挡掉。 */
   if (d3d10umd_d9vcaps::VideoFormatIs((unsigned)data->Format)) {
      const HRESULT hr =
         D3D9VideoResourceCreate(device, data, resource, user_memory);
      if (FAILED(hr)) {
         D3D9FreeResource(resource);
         return hr;
      }
      data->hResource = resource;
      return S_OK;
   }

   /* 带 SharedResource 的建资源按 D3D10/11 前端共享资源的
    * 做法走 D3D9CreateOwnAllocResource 的自建分配（两级私有数据照写，运行
    * 时据此建共享句柄）；驱动做不到的组合按 DDI 返回 E_INVALIDARG，不退回屏
    * 建——退回会让运行时"建成了、取不到共享句柄"（D3D10/11 前端
    * SharedRejectFor 的同一立场）。判定与原因名在 D3D9Alloc.h 的 own_path
    * （单测 D3D9Alloc_test.cpp）。 */
   if (data->Flags.SharedResource) {
      d3d10umd_d9alloc::D3D9AllocOwnReason reason =
         d3d10umd_d9alloc::OWN_NO_NOT_SWAPCHAIN;
      const char *reason_name = "no-screen";
      if (device->screen) {
         const d3d10umd_d9alloc::D3D9AllocInfo alloc_info =
            D3D9ResourceAllocInfo(data);
         reason = d3d10umd_d9alloc::own_path(&alloc_info);
         reason_name = D3D9OwnReasonName(reason);
      }
      if (reason != d3d10umd_d9alloc::OWN_YES) {
         static volatile LONG logged[d3d10umd_d9alloc::OWN_REASON_COUNT];
         D3D9WarnOncef(&logged[reason],
                       "CreateResource shared resource rejected "
                       "reason=%s resource=%p flags=0x%08x format=%u "
                       "pool=%u surfaces=%u levels=%u ms=%u\n",
                       reason_name, data->hResource, data->Flags.Value,
                       data->Format, data->Pool, data->SurfCount,
                       data->MipLevels, data->MultisampleType);
         D3D9FreeResource(resource);
         return E_INVALIDARG;
      }
   }

   for (UINT i = 0; i < data->SurfCount; ++i) {
      const D3DDDI_SURFACEINFO *surface = &data->pSurfList[i];
      D3D9SubResource *sub = &resource->surfaces[i];
      D3D9Tracef("CreateResource surface[%u] %ux%ux%u sysmem=%p "
                 "pitch=%u slice_pitch=%u\n",
                 i, surface->Width, surface->Height, surface->Depth,
                 surface->pSysMem, surface->SysMemPitch,
                 surface->SysMemSlicePitch);
      sub->width = surface->Width;
      sub->height = surface->Height ? surface->Height : 1;
      sub->depth = surface->Depth ? surface->Depth : 1;
      sub->pitch = D3D9ResourcePitch(data, surface);
      sub->slice_pitch = D3D9ResourceSlicePitch(data, surface, sub->pitch);
      sub->size = D3D9ResourceDimensionSize(data, surface);

      if (!sub->size)
         sub->size = 1;

      if (user_memory) {
         /* 用户内存：存储就是程序的内存。行距按 SysMemPitch（为 0 时按文档取
          * 一行像素的字节数，不用驱动缺省的 4 字节对齐行距），data 直接指向
          * pSysMem，不拷贝、不归驱动释放；size 取程序内存里会被读写的跨度，
          * 拷贝与 Lock 都不越过它。 */
         const uint32_t row_bytes = D3D9FormatRowPitch(data->Format,
                                                       sub->width);
         const uint32_t rows = D3D9FormatRowCount(data->Format, sub->height);
         d3d10umd_d9usermem::Layout layout;
         const d3d10umd_d9usermem::Reason reason =
            d3d10umd_d9usermem::SurfaceLayout(surface->pSysMem,
                                              surface->SysMemPitch,
                                              surface->SysMemSlicePitch,
                                              row_bytes, rows, sub->depth,
                                              row_bytes, &layout);
         if (reason != d3d10umd_d9usermem::USERMEM_OK) {
            static volatile LONG logged[d3d10umd_d9usermem::USERMEM_REASON_COUNT];
            D3D9WarnOncef(&logged[reason],
                          "CreateResource2 refused resource=%p "
                          "field=pSurfList[%u] sysmem=%p pitch=%u "
                          "slice_pitch=%u reason=%s format=%u size=%ux%ux%u "
                          "row_bytes=%u rows=%u\n",
                          data->hResource, i, surface->pSysMem,
                          surface->SysMemPitch, surface->SysMemSlicePitch,
                          d3d10umd_d9usermem::ReasonName(reason),
                          data->Format, sub->width, sub->height, sub->depth,
                          row_bytes, rows);
            D3D9FreeResource(resource);
            return E_INVALIDARG;
         }
         sub->pitch = layout.pitch;
         sub->slice_pitch = layout.slice_pitch;
         sub->size = layout.size;
         sub->data = (uint8_t *)(uintptr_t)surface->pSysMem;
         sub->data_capacity = layout.size;
         sub->owns_data = false;
         sub->cpu_dirty = true;
         continue;
      }

      HRESULT hr = D3D9CopyInitialData(data, sub, surface);
      if (FAILED(hr)) {
         D3D9FreeResource(resource);
         return hr;
      }
   }

   resource->user_memory = user_memory;

   /* 用户内存资源（含二维纹理）一律按纯 CPU 资源处理：不建 gallium 资源，
    * 程序的内存就是唯一的存储；作拷贝源时由 CPU 源路径现读，作回读目标时
    * 直接写进程序的内存。 */
   const bool cpu_only_plain =
      user_memory ||
      (!D3D9PoolNeedsReadback(data->Pool) &&
       !(data->Flags.VertexBuffer || data->Flags.IndexBuffer ||
         data->Flags.Texture || data->Flags.CubeMap || data->Flags.Volume ||
         D3D9ResourceIsColorTarget(data) || data->Flags.ZBuffer ||
         /* 共享资源不算 CPU-only：它要走自建分配才能拿到共享句柄，
          * 纯表面带 SharedResource 时也进屏建分支分流。 */
         data->Flags.SharedResource));

   if (cpu_only_plain) {
      D3D9Tracef("CreateResource CPU-only plain resource=%p format=%u "
                 "pool=%u size=%ux%u user_memory=%u\n",
                 resource, data->Format, data->Pool,
                 resource->surfaces[0].width, resource->surfaces[0].height,
                 user_memory ? 1u : 0u);
      D3D9ResourceLogShape(data, PIPE_FORMAT_NONE, 0,
                           resource->surfaces[0].width,
                           resource->surfaces[0].height,
                           user_memory ? "user-memory" : "cpu-only-plain");
      if (user_memory) {
         static volatile LONG logged_user_memory;
         D3D9WarnOncef(&logged_user_memory,
                       "CreateResource2 user-memory resource=%p format=%u "
                       "pool=%u flags=0x%08x size=%ux%u pitch=%u span=%zu "
                       "sysmem=%p -> cpu-only application memory\n",
                       data->hResource, data->Format, data->Pool,
                       data->Flags.Value, resource->surfaces[0].width,
                       resource->surfaces[0].height,
                       resource->surfaces[0].pitch,
                       resource->surfaces[0].size,
                       data->pSurfList[0].pSysMem);
      }
   } else if (device->screen) {
      const enum pipe_format pipe_format = D3D9ResourcePipeFormat(data);
      if (pipe_format != PIPE_FORMAT_NONE) {
         struct pipe_resource templ;
         memset(&templ, 0, sizeof(templ));

         templ.target = D3D9PipeTarget(data);
         templ.format = pipe_format;
         templ.width0 = resource->surfaces[0].width;
         templ.height0 = templ.target == PIPE_BUFFER ?
            1 : resource->surfaces[0].height;
         templ.depth0 = templ.target == PIPE_BUFFER ?
            1 : resource->surfaces[0].depth;
         templ.array_size = D3D9PipeArraySize(data);
         templ.last_level = resource->mip_levels ? resource->mip_levels - 1 : 0;
         if (data->Flags.AutogenMipmap && templ.target != PIPE_BUFFER) {
            const UINT max_dimension =
               MAX3(templ.width0, templ.height0, templ.depth0);
            templ.last_level = max_dimension ? util_logbase2(max_dimension) : 0;
         }
         templ.nr_samples = data->MultisampleType ? data->MultisampleType : 1;
         if (data->Flags.Primary && data->MultisampleType)
            templ.nr_samples = 1;
         templ.nr_storage_samples = templ.nr_samples;
         templ.bind = D3D9PipeBind(data);
         templ.usage = D3D9PipeUsage(data->Pool);

         /* 走哪条路由 D3D9Alloc.h 的 own_path 判一次，形态日志与分流共用这个
          * 结果（同一个形态只写一行）。 */
         const d3d10umd_d9alloc::D3D9AllocInfo alloc_info =
            D3D9ResourceAllocInfo(data);
         const d3d10umd_d9alloc::D3D9AllocOwnReason own_reason =
            d3d10umd_d9alloc::own_path(&alloc_info);
         /* 自建分配要运行时给 pfnAllocateCb（回调表按 Win7 档编，这个槽在
          * 运行时给的表里可能为空）。为空就落回屏建：Present 拿不到源分配句柄，
          * 但资源本身建得出来，比整条资源无法创建好。 */
         const bool have_allocate_cb = device->callbacks.pfnAllocateCb != NULL;
         const bool use_own_allocation =
            own_reason == d3d10umd_d9alloc::OWN_YES && have_allocate_cb;
         const char *own_reason_name =
            (own_reason == d3d10umd_d9alloc::OWN_YES && !have_allocate_cb) ?
               "no-allocate-callback" :
               D3D9OwnReasonName(own_reason);
         if (own_reason == d3d10umd_d9alloc::OWN_YES && !have_allocate_cb) {
            static volatile LONG no_allocate_cb_logged;
            D3D9WarnOncef(&no_allocate_cb_logged,
                          "own allocation unavailable owner=d3d9-resource "
                          "reason=missing-pfnAllocateCb resource=%p format=%u "
                          "pool=%u flags=0x%08x\n",
                          data->hResource, data->Format, data->Pool,
                          data->Flags.Value);
         }
         D3D9ResourceLogShape(data, pipe_format, templ.bind, templ.width0,
                              templ.height0, own_reason_name);

         D3DKMT_HANDLE allocation = 0;
         if (use_own_allocation) {
            /* 呈现用表面自己建分配（两级私有数据挂运行时
             * 资源），呈现与跨进程要用的分配句柄由此可得。 */
            resource->pipe_resource =
               D3D9CreateOwnAllocResource(device, resource, data, &templ,
                                          &allocation);
            if (!resource->pipe_resource) {
               D3D9FreeResource(resource);
               return E_OUTOFMEMORY;
            }
            resource->own_allocation = true;
            /* 主表面的分配 CPU 映射不了（D3D9Alloc.h 的
             * alloc_cpu_invisible），之后对它的读写都经 GPU。 */
            resource->cpu_invisible =
               d3d10umd_d9alloc::alloc_cpu_invisible(&alloc_info);
         } else {
            D3D9ResourceLogOwnPathMiss(data);
            resource->pipe_resource =
               device->screen->resource_create(device->screen, &templ);
            if (!resource->pipe_resource) {
               D3D9Tracef("CreateResource pipe resource failed resource=%p "
                          "format=%u pipe_format=%u bind=0x%x size=%ux%u\n",
                          resource, data->Format, pipe_format, templ.bind,
                          templ.width0, templ.height0);
               D3D9FreeResource(resource);
               return E_OUTOFMEMORY;
            }
         }

         for (UINT i = 0; i < resource->surf_count; ++i)
            resource->surfaces[i].allocation = allocation;
         /* 屏建的颜色目标没有 KMT 分配句柄，只是不能作 Present 的源（交帧
          * 时按 reason=no-source-allocation 返回 E_FAIL 并写原因）；作渲染目
          * 标与采样都不受影响。渲染到纹理一类每帧都可能新建，同一原因只写
          * 第一次。 */
         if (!allocation && D3D9ResourceIsColorTarget(data)) {
            static volatile LONG logged[d3d10umd_d9alloc::OWN_REASON_COUNT];
            D3D9WarnOncef(&logged[own_reason],
                          "color target has no D3DKMT allocation (screen "
                          "allocation, not a Present source) reason=%s "
                          "resource=%p pipe=%p format=%u pipe_format=%u "
                          "bind=0x%x size=%ux%u flags=0x%08x\n",
                          own_reason_name, resource, resource->pipe_resource,
                          data->Format, templ.format, templ.bind,
                          templ.width0, templ.height0, data->Flags.Value);
         }
         D3D9Tracef("CreateResource pipe=%p allocation=0x%lx target=%u "
                    "format=%u bind=0x%x size=%ux%u levels=%u\n",
                    resource->pipe_resource, (unsigned long)allocation,
                    templ.target, templ.format, templ.bind, templ.width0,
                    templ.height0, templ.last_level + 1);

         for (UINT i = 0; i < resource->surf_count; ++i) {
            if (!D3D9UploadSubResource(device, resource, i)) {
               D3D9FreeResource(resource);
               return E_NOTIMPL;
            }
         }

         if (data->Pool != D3DDDIPOOL_SYSTEMMEM &&
             data->Pool != D3D9_POOL_STAGINGMEM)
            D3D9UploadManagedTextureData(device, resource,
                                         device->last_systemmem_texture);
         if ((data->Flags.VertexBuffer || data->Flags.IndexBuffer) &&
             data->Pool != D3DDDIPOOL_SYSTEMMEM &&
             D3D9ResourcesMatchForManagedBufferUpload(
                device->last_systemmem_buffer, resource)) {
            resource->managed_source_resource =
               device->last_systemmem_buffer;
            device->last_systemmem_buffer->managed_default_resource =
               resource;
         }
      } else {
         D3D9Warnf("unsupported CPU-only resource for unsupported "
                   "format=%u pool=%u flags=0x%08x resource=%p\n",
                   data->Format, data->Pool, data->Flags.Value, resource);
         D3D9ResourceLogShape(data, PIPE_FORMAT_NONE, 0,
                              resource->surfaces[0].width,
                              resource->surfaces[0].height, "unsupported-format");
      }
   } else {
      D3D9Warnf("unsupported CPU-only resource without screen "
                "format=%u pool=%u flags=0x%08x resource=%p\n",
                data->Format, data->Pool, data->Flags.Value, resource);
      D3D9ResourceLogShape(data, PIPE_FORMAT_NONE, 0,
                           resource->surfaces[0].width,
                           resource->surfaces[0].height, "no-screen");
   }

   /* 带 Flags.Primary 的新主表面就是运行时 Reset 的资源
    * 重建观察点（DDI 没有单独的 Reset 入口）：清可恢复的丢失、作废扫描记录。 */
   if (data->Flags.Primary)
      D3D9DeviceObserveResetRebuild(device, resource, resource->format,
                                    resource->surfaces[0].width,
                                    resource->surfaces[0].height);
   data->hResource = resource;
   if (D3D9ResourceIsColorTarget(data) && !device->render_targets[0]) {
      device->render_targets[0] = resource;
      device->render_target_subresources[0] = 0;
      D3D9Tracef("CreateResource default RT0 resource=%p\n", resource);
   }
   if (data->Flags.ZBuffer && !device->depth_stencil) {
      device->depth_stencil = resource;
      D3D9Tracef("CreateResource default depth resource=%p\n", resource);
   }
   /* 用户内存纹理不作托管上传的源：那条路径按"刚建的 SYSTEMMEM 纹理就是
    * 下一张默认池纹理的初始数据"猜测，并假定数据归驱动所有；用户内存的内容
    * 由程序随时改写，只在程序显式拷贝（UpdateTexture/UpdateSurface）时读。 */
   if (data->Pool == D3DDDIPOOL_SYSTEMMEM && D3D9ResourceIsTexture(resource) &&
       !user_memory)
      device->last_systemmem_texture = resource;
   if (data->Pool == D3DDDIPOOL_SYSTEMMEM &&
       (data->Flags.VertexBuffer || data->Flags.IndexBuffer))
      device->last_systemmem_buffer = resource;
   D3D9Tracef("CreateResource success resource=%p runtime=%p\n",
              resource, resource->runtime_handle);
   return S_OK;
}

HRESULT APIENTRY
D3D9CreateResource(HANDLE hDevice, D3DDDIARG_CREATERESOURCE *data)
{
   return D3D9CreateResourceImpl(hDevice, data, false);
}

/* CreateResource2（WIN8 块入口，在函数表里）。
 * SDK 把 D3DDDIARG_CREATERESOURCE2 定义成 D3DDDIARG_CREATERESOURCE 尾部多一个
 * Flags2，前缀逐字段相同；Flags2 全 0 的请求就是普通建资源，转交现有路径
 * （自建分配、共享、屏建分流都走它）。Flags2 有本驱动做不到的位时按 DDI 回
 * E_INVALIDARG，写对象、字段与取值，同一原因只写第一次；
 * 判定与原因名在 D3D9Offer.h（单测 D3D9Offer_test.cpp）。
 *
 * 不支持的原因：视频编码器表面随视频功能暂缓；跨适配器共享只有一个适配器；
 * 0x8 起是本编译档的保留位（IsDisplayable 只在 WDDM2_0 档定义），运行时报
 * 0x4002 时不会送。
 *
 * UserMemory：程序把自己的内存交给 D3D9 建 SYSTEMMEM 资源（WPF 软件栅格化的
 * 位图即走这条路）。形态先按 D3D9UserMem.h 的 Plan 判（SYSTEMMEM 池、单层的
 * 平面表面或二维纹理），每个子资源的指针与行距在建资源时判；收下的资源不建
 * gallium 资源，子资源的 data 直接指向程序的内存。 */
#if D3D9_UMD_COMPILED_VERSION >= 0x3004
/* 前缀布局：Flags2 的偏移正好等于旧结构的大小，转交时按旧结构读安全。 */
static_assert(RKGPU_W_OFFSETOF(D3DDDIARG_CREATERESOURCE2, Flags2) ==
                 sizeof(D3DDDIARG_CREATERESOURCE),
              "D3DDDIARG_CREATERESOURCE2 is the old struct plus Flags2");

HRESULT APIENTRY
D3D9CreateResource2(HANDLE hDevice, D3DDDIARG_CREATERESOURCE2 *data)
{
   D3D9Tracef("CreateResource2 hDevice=%p data=%p resource=%p flags=0x%08x "
              "flags2=0x%08x format=%u pool=%u surfaces=%u levels=%u\n",
              hDevice, data, data ? data->hResource : NULL,
              data ? data->Flags.Value : 0,
              data ? data->Flags2.Value : 0,
              data ? data->Format : 0, data ? data->Pool : 0,
              data ? data->SurfCount : 0, data ? data->MipLevels : 0);

   if (!hDevice || !data)
      return E_INVALIDARG;

   const d3d10umd_d9offer::Flags2Reason reason =
      d3d10umd_d9offer::Flags2ReasonFor((unsigned)data->Flags2.Value);
   if (reason != d3d10umd_d9offer::FLAGS2_OK) {
      static volatile LONG logged[d3d10umd_d9offer::FLAGS2_REASON_COUNT];
      D3D9WarnOncef(&logged[reason],
                    "CreateResource2 refused resource=%p field=Flags2 "
                    "value=0x%08x reason=%s format=%u pool=%u surfaces=%u "
                    "levels=%u flags=0x%08x\n",
                    data->hResource, (unsigned)data->Flags2.Value,
                    d3d10umd_d9offer::Flags2ReasonName(reason), data->Format,
                    data->Pool, data->SurfCount, data->MipLevels,
                    data->Flags.Value);
      return E_INVALIDARG;
   }

   const bool user_memory = data->Flags2.UserMemory != 0;
   if (user_memory) {
      d3d10umd_d9usermem::Request request;
      memset(&request, 0, sizeof(request));
      request.pool = (unsigned)data->Pool;
      request.surf_count = data->pSurfList ? data->SurfCount : 0;
      request.mip_levels = data->MipLevels;
      request.vertex_or_index_buffer =
         data->Flags.VertexBuffer || data->Flags.IndexBuffer;
      request.cube_or_volume = data->Flags.CubeMap || data->Flags.Volume;
      request.render_target =
         D3D9ResourceIsColorTarget((const D3DDDIARG_CREATERESOURCE *)data);
      request.depth_stencil = data->Flags.ZBuffer;
      request.shared_resource = data->Flags.SharedResource;
      const d3d10umd_d9usermem::Reason plan =
         d3d10umd_d9usermem::Plan(request);
      if (plan != d3d10umd_d9usermem::USERMEM_OK) {
         static volatile LONG
            logged_plan[d3d10umd_d9usermem::USERMEM_REASON_COUNT];
         D3D9WarnOncef(&logged_plan[plan],
                       "CreateResource2 refused resource=%p field=Flags2 "
                       "value=0x%08x reason=%s format=%u pool=%u "
                       "surfaces=%u levels=%u flags=0x%08x\n",
                       data->hResource, (unsigned)data->Flags2.Value,
                       d3d10umd_d9usermem::ReasonName(plan), data->Format,
                       data->Pool, data->SurfCount, data->MipLevels,
                       data->Flags.Value);
         return E_INVALIDARG;
      }
   }

   /* 前缀就是 CreateResource 的入参，hResource 的出参写回同一块内存。 */
   return D3D9CreateResourceImpl(hDevice,
                                 (D3DDDIARG_CREATERESOURCE *)data,
                                 user_memory);
}
#endif /* D3D9_UMD_COMPILED_VERSION >= 0x3004 */

/* 打开的分配能不能 CPU 映射（判定在 D3D9Alloc.h 的 open_cpu_invisible，与
 * 建资源一侧共用分配级私有标志的规则）。依据定不下时按映射不了处理，每种
 * 依据写一次原因：对象、分配句柄与私有数据的长度、魔数、版本。调用方已核过
 * NumAllocations 非 0、pOpenAllocationInfo 非空。 */
static d3d10umd_d9alloc::D3D9OpenCpuDecision
D3D9OpenCpuDecisionFor(const D3DDDIARG_OPENRESOURCE *data)
{
   const D3DDDI_OPENALLOCATIONINFO *oai = &data->pOpenAllocationInfo[0];
   d3d10umd_d9alloc::D3D9OpenAllocView view;
   memset(&view, 0, sizeof(view));
   view.alloc_count = data->NumAllocations;
   if (oai->pPrivateDriverData)
      view.priv_size = oai->PrivateDriverDataSize;
   if (view.priv_size >= (UINT)sizeof(RKG_ALLOC_PRIV)) {
      RKG_ALLOC_PRIV base;
      memcpy(&base, oai->pPrivateDriverData, sizeof(base));
      view.magic = base.Magic;
      view.version = base.Version;
      view.flags = base.Flags;
   }

   const d3d10umd_d9alloc::D3D9OpenCpuDecision d =
      d3d10umd_d9alloc::open_cpu_invisible(&view);
   if (d.basis != d3d10umd_d9alloc::OPEN_CPU_ALLOC_FLAGS) {
      static volatile LONG logged[d3d10umd_d9alloc::OPEN_CPU_BASIS_COUNT];
      D3D9WarnOncef(&logged[d.basis],
                    "OpenResource cpu_invisible=1 basis=%s resource=%p "
                    "km=0x%lx allocations=%u hAllocation0=0x%lx "
                    "alloc_private=%u bytes magic=0x%08x version=%u (need "
                    "one allocation with a %u-byte RKG_ALLOC_PRIV2, magic "
                    "0x%08x version %u, to tell whether the allocation is "
                    "CPU-mappable); copies, Lock and uploads go through the "
                    "GPU blit\n",
                    d3d10umd_d9alloc::open_cpu_basis_name(d.basis),
                    data->hResource, (unsigned long)data->hKMResource,
                    data->NumAllocations, (unsigned long)oai->hAllocation,
                    view.priv_size, view.magic, view.version,
                    (unsigned)sizeof(RKG_ALLOC_PRIV2),
                    (unsigned)RKG_ALLOC_PRIV_MAGIC,
                    (unsigned)RKG_ALLOC_PRIV_VERSION_2);
   }
   return d;
}

/* 描述块一路的两个日志点（退回头部、拒绝）共用的一张原因表：按"字段|原因"分桶，
 * 同一原因只写第一次，之后只计数；表满时写一次说明，之后只计数。字段名与原因
 * 短语都是核对函数给的静态字符串，表里只存指针。写法照 D3D10/11 前端的
 * SharedDescRejectLog。 */
#define D3D9_SHARED_DESC_REASON_BUCKETS 16u

struct D3D9SharedDescReasonSlot {
   const char *field;
   const char *reason;
   unsigned count;
};

struct D3D9SharedDescReasonTable {
   struct D3D9SharedDescReasonSlot slots[D3D9_SHARED_DESC_REASON_BUCKETS];
   unsigned used;
   unsigned overflow;
};

/* 回真表示这次该写出这一行（该"字段|原因"第一次出现）。 */
static bool
D3D9SharedDescReasonFirst(struct D3D9SharedDescReasonTable *table,
                          const char *field, const char *reason)
{
   struct D3D9SharedDescReasonSlot *slot;

   for (unsigned i = 0; i < table->used; i++) {
      slot = &table->slots[i];
      const bool same_field =
         field == NULL ? slot->field == NULL
                       : slot->field != NULL && strcmp(field, slot->field) == 0;
      const bool same_reason =
         reason == NULL ? slot->reason == NULL
                        : slot->reason != NULL &&
                             strcmp(reason, slot->reason) == 0;
      if (same_field && same_reason)
         return ++slot->count == 1;
   }

   if (table->used == D3D9_SHARED_DESC_REASON_BUCKETS) {
      if (table->overflow++ == 0)
         D3D9Warnf("OpenResource D3D12 shared description: the %u reason "
                   "buckets are full, later reasons are counted only\n",
                   D3D9_SHARED_DESC_REASON_BUCKETS);
      return false;
   }

   slot = &table->slots[table->used++];
   slot->field = field;
   slot->reason = reason;
   slot->count = 1;
   return true;
}

/* 描述块一路的一处拒绝：一律返回 E_OUTOFMEMORY（与头部一路的核对失败、D3D10/11
 * 前端相同），写字段、取值、英文原因与对象的三个句柄。同一"字段|原因"只写第一
 * 次，之后只计数。调用方已核过 NumAllocations 为 1、pOpenAllocationInfo 非空。 */
static HRESULT
D3D9SharedDescReject(const D3DDDIARG_OPENRESOURCE *data, const char *field,
                     uint64_t value, const char *reason)
{
   static struct D3D9SharedDescReasonTable table;
   const D3DDDI_OPENALLOCATIONINFO *oai = &data->pOpenAllocationInfo[0];

   if (D3D9SharedDescReasonFirst(&table, field, reason)) {
      D3D9Warnf("OpenResource D3D12 shared description rejected: %s=%llu (%s) "
                "resource=%p km=0x%lx hAllocation=0x%lx -> E_OUTOFMEMORY\n",
                field != NULL ? field : "(none)", (unsigned long long)value,
                reason != NULL ? reason : "(none)", data->hResource,
                (unsigned long)data->hKMResource,
                (unsigned long)oai->hAllocation);
   }
   return E_OUTOFMEMORY;
}

/* 描述块一路：D3D12 用户态驱动建的共享资源，与 PanVK 以 OPAQUE_WIN32_KMT 导出的
 * 二维纹理，把堆、资源与布局记在资源级私有数据的 56 字节头部之后（魔数 'D12S'）。
 * 这里按描述块还原 D3D9 纹理，并经 WINSYS_HANDLE_TYPE_WDDM_ALLOCATION 借来打开
 * 分配导入。来源判定见 D3D9SharedDesc.h 的 SourceOfOpen；头部一路（含四种视频格式
 * 的视频路线）与按内核资源句柄导入两段不走这里。
 *
 * 判定次序固定（d3d10umd_d9shared::PlanOf 之后，一处拒绝不再看后面）：
 *   1. 打开分配的分配级私有数据（RKG_ALLOC_PRIV2）在：描述块的布局总长要对得上它
 *      记的 Size；
 *   2. 描述块的 D3D9 格式换得出 pipe 格式；
 *   3. 屏收这个格式与按资源标志换算出的绑定；
 *   4. 导入。panfrost 的 resource_from_handle 按三个打开方共用的布局函数重算布局，
 *      用 pan_wddm_shared_layout_check 把描述块与重算的布局逐项核对，被拒时它已写
 *      第一处差异。
 * 每处拒绝都写原因（D3D9SharedDescReject），返回 E_OUTOFMEMORY。
 */
static HRESULT
D3D9OpenResourceWithSharedDesc(D3D9Device *device,
                               D3DDDIARG_OPENRESOURCE *data,
                               d3d10umd_d9alloc::D3D9OpenCpuDecision *cpu)
{
   struct pipe_screen *screen = device->screen;
   const D3DDDI_OPENALLOCATIONINFO *oai = &data->pOpenAllocationInfo[0];
   const d3d10umd_openpriv::OpenedAllocPriv2 ap =
      d3d10umd_openpriv::OpenedAllocPriv2Of(oai->pPrivateDriverData,
                                            oai->PrivateDriverDataSize);
   d3d10umd_d9shared::Plan plan;
   d3d10umd_shared_desc::Reject reject;
   struct winsys_handle wh;
   struct pipe_resource templ;

   /* 布局与分配大小的核对要分配级私有数据；本驱动建的分配都带它（内核只收版本 2
    * 的完整私有数据），拿不到就拒。 */
   if (ap.priv2 == NULL) {
      return D3D9SharedDescReject(
         data, "RKG_ALLOC_PRIV2", 0,
         "the opened allocation carries no allocation private data");
   }

   if (!d3d10umd_d9shared::PlanOf(data->pPrivateDriverData,
                                   (size_t)data->PrivateDriverDataSize,
                                   ap.priv2->Size, &plan, &reject)) {
      return D3D9SharedDescReject(data, reject.field, reject.value,
                                  reject.reason);
   }

   const D3DDDIFORMAT d3d_format = (D3DDDIFORMAT)plan.d3d9_format;
   const enum pipe_format pipe_format = D3D9FormatToPipe(d3d_format);
   if (pipe_format == PIPE_FORMAT_NONE) {
      return D3D9SharedDescReject(data, "format", plan.desc.format,
                                  "has no pipe format in the D3D9 driver");
   }

   /* 绑定只换 D3D9 用得到的两位：采样与渲染目标。D3D9 没有 UAV，资源标志里的
    * UNORDERED_ACCESS 不换——导入的布局只由格式、维度、尺寸、级数、修饰符与行距
    * 决定（pan_resource.c 的 pan_wddm_shared_layout 调用），与绑定无关。 */
   unsigned bind = 0;
   if (plan.desc.resource_flags & d3d10umd_shared_desc::RES_FLAG_SHADER_RESOURCE)
      bind |= PIPE_BIND_SAMPLER_VIEW;
   if (plan.desc.resource_flags & d3d10umd_shared_desc::RES_FLAG_RENDER_TARGET)
      bind |= PIPE_BIND_RENDER_TARGET;

   if (!screen->is_format_supported(screen, pipe_format, PIPE_TEXTURE_2D, 1, 1,
                                    bind)) {
      return D3D9SharedDescReject(
         data, "bind_flags", plan.desc.bind_flags,
         "the screen does not support this format with these bind flags");
   }

   memset(&templ, 0, sizeof(templ));
   templ.target = PIPE_TEXTURE_2D;
   templ.format = pipe_format;
   templ.width0 = plan.desc.width;
   templ.height0 = plan.desc.height;
   templ.depth0 = 1;
   templ.array_size = 1;
   templ.last_level = plan.desc.mip_levels - 1;
   templ.nr_samples = 1;
   templ.nr_storage_samples = 1;
   templ.bind = bind;
   templ.usage = PIPE_USAGE_DEFAULT;

   /* 创建方的分配私有标志带 CPU 不可访问或扫描段时，与现有打开路径一样：驱动不
    * 直接映射这块 BO，映射与初始数据经暂存资源。 */
   const bool cpu_invisible =
      d3d10umd_policy::AllocPrivCpuInvisible(ap.priv2->Base.Flags);
   if (cpu_invisible)
      templ.flags |= PIPE_RESOURCE_FLAG_UNMAPPABLE;

   /* winsys_handle：行距与总长取描述块（创建方按两个前端共用的布局函数算出），
    * 修饰符取描述块，并交出描述块本身供 panfrost 重算布局后逐项核对。描述块在
    * data 的私有数据里，调用期间有效。 */
   memset(&wh, 0, sizeof(wh));
   wh.type = WINSYS_HANDLE_TYPE_WDDM_ALLOCATION;
   wh.handle = (void *)(uintptr_t)oai->hAllocation;
   wh.stride = (unsigned)plan.desc.row_pitch;
   wh.size = plan.desc.image_size;
   wh.modifier = plan.desc.modifier;
   wh.wddm_owned = 0;   /* 打开的分配归运行时资源管，最后一次放只 Unlock2 */
   wh.wddm_shared_desc =
      (const struct pan_wddm_shared_desc *)((const unsigned char *)
                                               data->pPrivateDriverData +
                                            PAN_WDDM_SHARED_HEAD_BYTES);
   /* 创建方的分配只能放在扫描段时（可显示与不可 CPU 访问两位都带，或带主表面位），
    * kmod 的驻留管理按固定 1 s 宽限期逐出；判定与创建方同一份纯函数。 */
   wh.wddm_scanout_only =
      d3d10umd_policy::AllocPrivScanoutOnly(ap.priv2->Base.Flags) ? 1u : 0u;

   struct pipe_resource *pipe_resource =
      screen->resource_from_handle(screen, &templ, &wh, PIPE_USAGE_DEFAULT);
   if (!pipe_resource) {
      return D3D9SharedDescReject(
         data, "hAllocation", oai->hAllocation,
         "the import rejected the shared layout, see the panfrost log line for "
         "the field and values");
   }

   const UINT mip_levels = plan.desc.mip_levels;
   D3D9Resource *resource = (D3D9Resource *)calloc(1, sizeof(*resource));
   D3D9SubResource *surfaces = resource ?
      (D3D9SubResource *)calloc(mip_levels, sizeof(*surfaces)) : NULL;
   if (!surfaces) {
      free(resource);
      /* 打开失败时运行时不调 DestroyResource：借来的 BO 在这里放（只 Unlock2）。 */
      pipe_resource_reference(&pipe_resource, NULL);
      return D3D9SharedDescReject(
         data, "mip_levels", mip_levels,
         "out of memory for the D3D9 resource records");
   }

   resource->surfaces = surfaces;
   resource->runtime_handle = data->hResource;
   resource->format = d3d_format;
   resource->pool = D3DDDIPOOL_VIDEOMEMORY;
   resource->surf_count = mip_levels;
   resource->mip_levels = mip_levels;
   resource->pipe_resource = pipe_resource;
   /* 按描述块打开的就是跨进程共享资源：SharedResource 置回，后续按共享资源处理
    * （创建方写描述块时也装了 MISC_SHARED）。 */
   resource->flags.SharedResource = 1;
   resource->flags.RenderTarget = (bind & PIPE_BIND_RENDER_TARGET) != 0;
   /* CPU 映射的判定与其余两条打开路径同一份：打开的资源按规范不能被打开方锁，
    * 读回经 GetRenderTargetData（Blt）。 */
   *cpu = D3D9OpenCpuDecisionFor(data);
   resource->cpu_invisible = cpu->cpu_invisible;

   /* 各级子资源的几何只由描述块的宽高与格式定（d3d10umd_d9shared::LevelOf），
    * 不另写一份。 */
   const UINT bytes_per_pixel = D3D9FormatBytesPerPixel(d3d_format);
   for (UINT level = 0; level < mip_levels; ++level) {
      D3D9SubResource *sub = &resource->surfaces[level];
      unsigned width, height, pitch, slice_pitch;

      d3d10umd_d9shared::LevelOf(&plan, level, bytes_per_pixel, &width, &height,
                                  &pitch, &slice_pitch);
      sub->width = width;
      sub->height = height;
      sub->depth = 1;
      sub->pitch = pitch;
      sub->slice_pitch = slice_pitch;
      sub->size = (size_t)slice_pitch;
      sub->allocation = oai->hAllocation;
   }

   data->hResource = resource;

   /* 前 3 次打开各写一行（关键行，缺省落盘），之后不再写。 */
   static volatile LONG open_ok_calls;
   const LONG ok_n = InterlockedIncrement(&open_ok_calls);
   if (ok_n <= 3) {
      DebugPrintf("d3d9ddi: OpenResource #%ld: opened D3D12 shared description "
                  "%ux%u mips %u dxgi=%u format=%u pitch %llu size %llu "
                  "modifier 0x%llx layout_class=%u hAllocation=0x%lx "
                  "cpu_invisible=%u\n",
                  ok_n, plan.desc.width, plan.desc.height, mip_levels,
                  plan.desc.format, (unsigned)d3d_format,
                  (unsigned long long)plan.desc.row_pitch,
                  (unsigned long long)plan.desc.image_size,
                  (unsigned long long)plan.desc.modifier,
                  plan.desc.layout_class, (unsigned long)oai->hAllocation,
                  cpu_invisible ? 1u : 0u);
   }
   return S_OK;
}

static HRESULT
D3D9OpenResourceImpl(HANDLE hDevice, D3DDDIARG_OPENRESOURCE *data,
                     d3d10umd_d9alloc::D3D9OpenCpuDecision *cpu,
                     const char **source)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("OpenResource hDevice=%p data=%p resource=%p km=0x%lx "
              "allocations=%u private=%u flags=0x%08x\n",
              hDevice, data, data ? data->hResource : NULL,
              data ? (unsigned long)data->hKMResource : 0,
              data ? data->NumAllocations : 0,
              data ? data->PrivateDriverDataSize : 0,
              data ? data->Flags.Value : 0);

   /* 走到哪一条打开路径：description / head / video / km-handle，四条之外的
    * none 表示在选定路径之前就被拒（入参不全、状态门）。写进出口行。 */
   *source = "none";

   /* 前 3 次打开各写一行入参（关键行，缺省落盘）：开发板据此分清运行时有
    * 没有把打开交给本驱动，交来的是带 RKG_SURF_PRIV 的资源（本驱动的
    * D3D9 或 D3D10/11 前端建的），还是别的驱动建的、只带内核资源句柄的。
    * 运行时在调驱动之前就拒掉的打开（例如句柄属于别的适配器）这里没有行。 */
   static volatile LONG open_calls;
   const LONG open_n = InterlockedIncrement(&open_calls);
   if (data && open_n <= 3) {
      UINT magic = 0;
      if (data->pPrivateDriverData &&
          data->PrivateDriverDataSize >= (UINT)sizeof(magic))
         memcpy(&magic, data->pPrivateDriverData, sizeof(magic));
      DebugPrintf("d3d9ddi: OpenResource #%ld: km=0x%lx allocations=%u "
                  "hAllocation0=0x%lx private=%u bytes magic=0x%08x "
                  "(RKG_SURF_PRIV: %u bytes, magic 0x%08x) flags=0x%08x\n",
                  open_n, (unsigned long)data->hKMResource,
                  data->NumAllocations,
                  (data->NumAllocations && data->pOpenAllocationInfo)
                     ? (unsigned long)data->pOpenAllocationInfo[0].hAllocation
                     : 0ul,
                  data->PrivateDriverDataSize, magic,
                  (unsigned)sizeof(RKG_SURF_PRIV),
                  (unsigned)RKG_SURF_PRIV_MAGIC, data->Flags.Value);
   }

   /* 入参不全或设备缺屏：返回 E_INVALIDARG，写是哪一项。
    * 同一原因只写第一次。 */
   const char *bad_arg = !device ? "null-device"
                         : !data ? "null-args"
                         : !data->NumAllocations ? "no-allocations"
                         : !data->pOpenAllocationInfo ? "null-allocation-info"
                         : !device->screen ? "no-screen"
                         : !device->screen->resource_from_handle
                            ? "no-resource-from-handle"
                            : NULL;
   if (bad_arg) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "OpenResource rejected reason=%s device=%p "
                    "resource=%p km=0x%lx allocations=%u -> E_INVALIDARG\n",
                    bad_arg, device, data ? data->hResource : NULL,
                    data ? (unsigned long)data->hKMResource : 0ul,
                    data ? data->NumAllocations : 0u);
      return E_INVALIDARG;
   }

   /* 打开共享主表面也可能出现在 Reset 之后的重建里，LOST 下放行，
    * REMOVED 下挡。 */
   D3D9_STATE_GATE_ALLOW_LOST(device, "OpenResource");

   /* 判来源（D3D9SharedDesc.h 的 SourceOfOpen，与 D3D10/11 前端同一组纯函数）：
    * 私有数据够 208 字节且 56 字节头部之后的描述块魔数是 'D12S' 时走描述块一路，
    * 头部有效也一样——D3D12 用户态驱动建的共享资源与 PanVK 导出的纹理都同时写
    * 有效头部与描述块，与 D3D12 打开方取同一段。头部标着呈现用途的表面（BindFlags
    * 带 PRESENT、MiscFlags 带 DISPLAYABLE_SURFACE 或头部 flags 非 0）走下面的头部
    * 一路；描述块的格式是 D3D9 的四种视频格式时同样退回头部一路（视频表面只有头部
    * 的视频路线建得出平面别名）。描述块不合格而头部魔数有效时退回头部一路，写一行
    * 退回的原因（同一"字段|原因"只写第一次）。 */
   if (data->NumAllocations == 1 && data->pOpenAllocationInfo &&
       data->pOpenAllocationInfo[0].hAllocation && data->pPrivateDriverData &&
       data->PrivateDriverDataSize >= (UINT)PAN_WDDM_SHARED_PRIV_BYTES) {
      const D3DDDI_OPENALLOCATIONINFO *oai0 = &data->pOpenAllocationInfo[0];
      const d3d10umd_openpriv::OpenedAllocPriv2 ap0 =
         d3d10umd_openpriv::OpenedAllocPriv2Of(oai0->pPrivateDriverData,
                                               oai0->PrivateDriverDataSize);
      d3d10umd_shared_desc::Reject fallback;

      if (d3d10umd_d9shared::SourceOfOpen(
             data->pPrivateDriverData, (size_t)data->PrivateDriverDataSize,
             ap0.priv2 != NULL, ap0.priv2 != NULL ? ap0.priv2->Size : 0,
             &fallback) == d3d10umd_shared_desc::SOURCE_DESCRIPTION) {
         *source = "description";
         return D3D9OpenResourceWithSharedDesc(device, data, cpu);
      }

      if (fallback.field != NULL) {
         static struct D3D9SharedDescReasonTable fallback_table;
         if (D3D9SharedDescReasonFirst(&fallback_table, fallback.field,
                                        fallback.reason)) {
            D3D9Warnf("OpenResource D3D12 shared description not usable: "
                      "%s=%llu (%s) hAllocation=0x%lx; the valid RKG_SURF_PRIV "
                      "head is used\n",
                      fallback.field, (unsigned long long)fallback.value,
                      fallback.reason != NULL ? fallback.reason : "(none)",
                      (unsigned long)oai0->hAllocation);
         }
      }
   }

   /* 本驱动建的交换链表面带资源级私有数据 RKG_SURF_PRIV
    * （D3D9CreateOwnAllocResource），打开时按它还原：私有数据是跨进程来的，
    * 按不可信输入核（魔数 / 版本 / 恒线性单面布局 / 几何上限，校验口径与
    * D3D10/11 前端 OpenResource 同一套），分配级 RKG_ALLOC_PRIV2 随打开的
    * 分配还回，核"行距 × 高不超分配大小"。 */
   if (data->NumAllocations == 1 && data->pOpenAllocationInfo &&
       data->pOpenAllocationInfo[0].hAllocation &&
       data->pPrivateDriverData &&
       data->PrivateDriverDataSize >= (UINT)sizeof(RKG_SURF_PRIV)) {
      *source = "head";
      RKG_SURF_PRIV rkg_surf;
      memcpy(&rkg_surf, data->pPrivateDriverData, sizeof(rkg_surf));
      d3d10umd_d9alloc::D3D9SurfPriv surf;
      surf.magic = rkg_surf.Magic;
      surf.version = rkg_surf.Version;
      surf.flags = rkg_surf.Flags;
      surf.width = rkg_surf.Width;
      surf.height = rkg_surf.Height;
      surf.pitch = rkg_surf.Pitch;
      surf.format = rkg_surf.Format;
      surf.bind_flags = rkg_surf.BindFlags;
      surf.misc_flags = rkg_surf.MiscFlags;
      surf.mip_levels = rkg_surf.MipLevels;
      surf.array_size = rkg_surf.ArraySize;
      surf.sample_count = rkg_surf.SampleCount;
      surf.reserved = rkg_surf.Reserved;
      surf.modifier = rkg_surf.Modifier;

      /* 四种视频格式的共享表面：私有数据里装的是视频格式的 DXGI 值，按 D3D11
       * 视频格式资源的同一套写法还原（建方写宽、Height、层数与绑定，打开方重
       * 算布局）。放在呈现用表面的校验之前：那条校验按单层写，解码目标的表面
       * 数组层数大于 1。 */
      if (D3D9VideoSharedDxgiFormat(surf.format)) {
         *source = "video";
         D3D9Resource *video_resource = NULL;
         const HRESULT vhr =
            D3D9VideoResourceOpen(device, data, &video_resource);
         if (FAILED(vhr))
            return vhr;
         *cpu = D3D9OpenCpuDecisionFor(data);
         video_resource->cpu_invisible = cpu->cpu_invisible;
         data->hResource = video_resource;
         D3D9Tracef("OpenResource video success resource=%p runtime=%p "
                    "format=%u layers=%u pipe=%p\n", video_resource,
                    video_resource->runtime_handle, video_resource->format,
                    video_resource->surf_count,
                    video_resource->pipe_resource);
         return S_OK;
      }

      static const char *const check_names[] = {
         "ok", "bad-magic", "bad-version", "bad-layout", "bad-geometry",
      };
      const d3d10umd_d9alloc::D3D9AllocSurfCheck check =
         d3d10umd_d9alloc::surf_priv_check(data->PrivateDriverDataSize, &surf);
      if (check != d3d10umd_d9alloc::SURF_OK) {
         static volatile LONG logged;
         D3D9WarnOncef(&logged, "OpenResource rejected RKG_SURF_PRIV "
                       "reason=%s magic=0x%08x version=%u %ux%u pitch=%u "
                       "modifier=0x%llx\n",
                       check_names[check], rkg_surf.Magic, rkg_surf.Version,
                       rkg_surf.Width, rkg_surf.Height, rkg_surf.Pitch,
                       (unsigned long long)rkg_surf.Modifier);
         return E_OUTOFMEMORY;
      }

      /* 打开的分配带 RKG_ALLOC_PRIV2 时核尺寸（拿不到只记一行，不拒——
       * 回程行为未上板核过，拒了反而挡正常打开）。同一份数据里带创建方的
       * 私有标志，按它判定这块分配是不是只能放在扫描段（交 kmod 的驻留管理
       * 决定宽限期）；拿不到时判定不了，按普通对象（传假）。 */
      bool scanout_only = false;
      {
         const D3DDDI_OPENALLOCATIONINFO *oai = &data->pOpenAllocationInfo[0];
         const RKG_ALLOC_PRIV2 *ap =
            d3d10umd_openpriv::OpenedAllocPriv2Of(oai->pPrivateDriverData,
                                                  oai->PrivateDriverDataSize).priv2;
         const uint64_t need = (uint64_t)surf.pitch * surf.height;
         if (ap) {
            if (need > ap->Size) {
               static volatile LONG logged;
               D3D9WarnOncef(&logged, "OpenResource RKG_SURF_PRIV pitch %u x "
                             "height %u = %llu > allocation size %llu, "
                             "refuse\n",
                             surf.pitch, surf.height,
                             (unsigned long long)need,
                             (unsigned long long)ap->Size);
               return E_OUTOFMEMORY;
            }
            scanout_only =
               d3d10umd_policy::AllocPrivScanoutOnly(ap->Base.Flags);
         } else {
            static volatile LONG logged;
            D3D9WarnOncef(&logged, "OpenResource allocation carries no "
                          "RKG_ALLOC_PRIV2 (%p, %u bytes); size not "
                          "cross-checked\n",
                          oai->pPrivateDriverData, oai->PrivateDriverDataSize);
         }
      }

      const D3DDDIFORMAT d3d_format =
         (D3DDDIFORMAT)d3d10umd_d9alloc::dxgi_to_format(surf.format);
      const enum pipe_format pipe_format = d3d_format ?
         D3D9FormatToPipe(d3d_format) : PIPE_FORMAT_NONE;
      if (!d3d_format || pipe_format == PIPE_FORMAT_NONE) {
         static volatile LONG logged;
         D3D9WarnOncef(&logged, "OpenResource unsupported format dxgi=%u\n",
                       surf.format);
         return E_NOTIMPL;
      }

      unsigned bind = 0;
      if (surf.bind_flags & d3d10umd_d9alloc::BIND_SHADER_RESOURCE)
         bind |= PIPE_BIND_SAMPLER_VIEW;
      if (surf.bind_flags & d3d10umd_d9alloc::BIND_RENDER_TARGET)
         bind |= PIPE_BIND_RENDER_TARGET;
      if (surf.bind_flags & d3d10umd_d9alloc::BIND_DEPTH_STENCIL)
         bind |= PIPE_BIND_DEPTH_STENCIL;
      if (surf.bind_flags & d3d10umd_d9alloc::BIND_PRESENT)
         bind |= PIPE_BIND_DISPLAY_TARGET;

      struct pipe_resource templ;
      memset(&templ, 0, sizeof(templ));
      templ.target = PIPE_TEXTURE_2D;
      templ.format = pipe_format;
      templ.width0 = surf.width;
      templ.height0 = surf.height;
      templ.depth0 = 1;
      templ.array_size = 1;
      templ.last_level = 0;
      templ.nr_samples = 1;
      templ.nr_storage_samples = 1;
      templ.bind = bind;
      templ.usage = PIPE_USAGE_DEFAULT;

      struct winsys_handle wh;
      memset(&wh, 0, sizeof(wh));
      wh.type = WINSYS_HANDLE_TYPE_WDDM_ALLOCATION;
      wh.handle =
         (void *)(uintptr_t)data->pOpenAllocationInfo[0].hAllocation;
      wh.stride = surf.pitch;
      wh.size = (uint64_t)surf.pitch * surf.height;
      wh.modifier = d3d10umd_d9alloc::MODIFIER_LINEAR;
      wh.wddm_owned = 0;   /* 打开的分配归运行时资源管，最后一次放只 Unlock2 */
      /* 只能放在扫描段的分配（见上面 scanout_only 的判定）：kmod 的驻留管理
       * 按它取固定 1 s 宽限期。 */
      wh.wddm_scanout_only = scanout_only ? 1u : 0u;

      struct pipe_resource *pipe_resource =
         device->screen->resource_from_handle(device->screen, &templ, &wh,
                                              PIPE_USAGE_DEFAULT);
      if (!pipe_resource) {
         static volatile LONG logged;
         D3D9WarnOncef(&logged, "OpenResource import failed "
                       "allocation=0x%lx %ux%u pitch=%u\n",
                       (unsigned long)(uintptr_t)wh.handle, surf.width,
                       surf.height, surf.pitch);
         return E_OUTOFMEMORY;
      }

      D3D9Resource *resource =
         (D3D9Resource *)calloc(1, sizeof(*resource));
      if (!resource) {
         pipe_resource_reference(&pipe_resource, NULL);
         return E_OUTOFMEMORY;
      }
      resource->surfaces =
         (D3D9SubResource *)calloc(1, sizeof(*resource->surfaces));
      if (!resource->surfaces) {
         free(resource);
         pipe_resource_reference(&pipe_resource, NULL);
         return E_OUTOFMEMORY;
      }

      resource->runtime_handle = data->hResource;
      resource->format = d3d_format;
      resource->pool = D3DDDIPOOL_VIDEOMEMORY;
      resource->surf_count = 1;
      resource->mip_levels = 1;
      resource->pipe_resource = pipe_resource;
      /* 走 RKG_SURF_PRIV 打开的就是跨进程共享资源：SharedResource 置回，
       * 后续按共享资源处理（创建方写私有数据时也装了 MISC_SHARED）。 */
      resource->flags.SharedResource = 1;
      resource->flags.RenderTarget =
         (bind & PIPE_BIND_RENDER_TARGET) != 0;
      resource->flags.ZBuffer =
         (bind & PIPE_BIND_DEPTH_STENCIL) != 0;
      resource->flags.Primary =
         (bind & PIPE_BIND_DISPLAY_TARGET) != 0;
      /* 打开的分配 CPU 映射不了时（别的进程建的全屏主表面一类），拷贝、读回、
       * Lock 与上传与自建的主表面一样经 GPU blit。 */
      *cpu = D3D9OpenCpuDecisionFor(data);
      resource->cpu_invisible = cpu->cpu_invisible;

      D3D9SubResource *sub = &resource->surfaces[0];
      sub->width = surf.width;
      sub->height = surf.height;
      sub->depth = 1;
      sub->pitch = surf.pitch;
      sub->slice_pitch = surf.pitch * surf.height;
      sub->size = (size_t)sub->slice_pitch;
      sub->allocation = data->pOpenAllocationInfo[0].hAllocation;

      data->hResource = resource;
      D3D9Tracef("OpenResource RKG success resource=%p runtime=%p pipe=%p "
                 "allocation=0x%lx format=%u bind=0x%x size=%ux%u pitch=%u\n",
                 resource, resource->runtime_handle, resource->pipe_resource,
                 (unsigned long)(uintptr_t)wh.handle, d3d_format, bind,
                 surf.width, surf.height, surf.pitch);
      return S_OK;
   }

   *source = "km-handle";

   if (!data->hKMResource) {
      /* 没有内核资源句柄的打开没法导入，拒绝写对象与取值。
       * 同时写没走 RKG_SURF_PRIV 分支的原因：
       * 分配数、首个分配句柄与私有数据字节数（不满 RKG_SURF_PRIV 大小或
       * 不止一个分配就不走那一支）。 */
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "OpenResource rejected reason=no-km-resource "
                    "resource=%p allocations=%u hAllocation0=0x%lx "
                    "private=%u bytes (RKG_SURF_PRIV path needs 1 "
                    "allocation and %u bytes) -> E_INVALIDARG\n",
                    data->hResource, data->NumAllocations,
                    (unsigned long)data->pOpenAllocationInfo[0].hAllocation,
                    data->PrivateDriverDataSize,
                    (unsigned)sizeof(RKG_SURF_PRIV));
      return E_INVALIDARG;
   }

   /* 其余打开（D3D9Ex 的 NT 句柄共享、别的组件建的分配）：按内核资源句柄
    * 导入；panfrost 的 explicit 布局不认这种句柄时按打开失败回。 */
   struct winsys_handle whandle;
   memset(&whandle, 0, sizeof(whandle));
   whandle.type = WINSYS_HANDLE_TYPE_WIN32_HANDLE;
   whandle.handle = (HANDLE)(uintptr_t)data->hKMResource;

   struct pipe_resource *pipe_resource =
      device->screen->resource_from_handle(device->screen, NULL, &whandle, 0);
   if (!pipe_resource) {
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "OpenResource import failed km=0x%lx "
                    "reason=resource-from-handle-refused\n",
                    (unsigned long)(uintptr_t)data->hKMResource);
      return E_OUTOFMEMORY;
   }

   const D3DDDIFORMAT d3d_format = D3D9PipeToFormat(pipe_resource->format);
   if (d3d_format == D3DDDIFMT_UNKNOWN ||
       pipe_resource->target == PIPE_BUFFER) {
      /* 格式互映不出或缓冲资源拒收，写打开的句柄、pipe 格式与原因
       * （同一原因只写第一次）。 */
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "OpenResource rejected km=0x%lx "
                    "pipe_format=%u target=%u reason=%s\n",
                    (unsigned long)(uintptr_t)data->hKMResource,
                    (unsigned)pipe_resource->format,
                    (unsigned)pipe_resource->target,
                    d3d_format == D3DDDIFMT_UNKNOWN ? "no-d3d9-format"
                                                    : "buffer-resource");
      pipe_resource_reference(&pipe_resource, NULL);
      return E_NOTIMPL;
   }

   const UINT mip_levels = pipe_resource->last_level + 1;
   const UINT array_size = pipe_resource->array_size ?
      pipe_resource->array_size : 1;
   const UINT surf_count = mip_levels * array_size;
   D3D9Resource *resource = (D3D9Resource *)calloc(1, sizeof(*resource));
   if (!resource) {
      pipe_resource_reference(&pipe_resource, NULL);
      return E_OUTOFMEMORY;
   }

   resource->surfaces = (D3D9SubResource *)calloc(surf_count,
                                                  sizeof(*resource->surfaces));
   if (!resource->surfaces) {
      free(resource);
      pipe_resource_reference(&pipe_resource, NULL);
      return E_OUTOFMEMORY;
   }

   resource->runtime_handle = data->hResource;
   resource->format = d3d_format;
   resource->pool = D3DDDIPOOL_VIDEOMEMORY;
   resource->surf_count = surf_count;
   resource->mip_levels = mip_levels;
   resource->pipe_resource = pipe_resource;
   resource->flags.RenderTarget =
      (pipe_resource->bind & PIPE_BIND_RENDER_TARGET) != 0;
   resource->flags.ZBuffer =
      (pipe_resource->bind & PIPE_BIND_DEPTH_STENCIL) != 0;
   resource->flags.Primary =
      (pipe_resource->bind & PIPE_BIND_DISPLAY_TARGET) != 0;
   /* 不带 RKG_SURF_PRIV 的打开同样按分配级私有数据判 CPU 映射；别的驱动或
    * 组件建的分配没有这份数据，按映射不了处理。 */
   *cpu = D3D9OpenCpuDecisionFor(data);
   resource->cpu_invisible = cpu->cpu_invisible;

   D3DKMT_HANDLE allocation = 0;
   if (data->pOpenAllocationInfo && data->NumAllocations)
      allocation = data->pOpenAllocationInfo[0].hAllocation;
   for (UINT layer = 0; layer < array_size; ++layer) {
      for (UINT level = 0; level < mip_levels; ++level) {
         const UINT index = layer * mip_levels + level;
         D3D9SubResource *sub = &resource->surfaces[index];
         sub->width = MAX2(pipe_resource->width0 >> level, 1u);
         sub->height = MAX2(pipe_resource->height0 >> level, 1u);
         sub->depth = MAX2(pipe_resource->depth0 >> level, 1u);
         sub->pitch = D3D9AlignPitch(D3D9FormatRowPitch(d3d_format,
                                                        sub->width));
         sub->slice_pitch =
            sub->pitch * D3D9FormatRowCount(d3d_format, sub->height);
         sub->size = (size_t)sub->slice_pitch * sub->depth;
         sub->allocation = allocation;
      }
   }

   data->hResource = resource;
   D3D9Tracef("OpenResource success resource=%p runtime=%p pipe=%p "
              "allocation=0x%lx target=%u format=%u bind=0x%x size=%ux%u "
              "levels=%u layers=%u\n",
              resource, resource->runtime_handle, resource->pipe_resource,
              (unsigned long)allocation, pipe_resource->target,
              pipe_resource->format, pipe_resource->bind,
              pipe_resource->width0, pipe_resource->height0,
              mip_levels, array_size);
   return S_OK;
}

HRESULT APIENTRY
D3D9OpenResource(HANDLE hDevice, D3DDDIARG_OPENRESOURCE *data)
{
   D3D9PipeLockGuard pipe_lock((D3D9Device *)hDevice, "OpenResource");
   const HANDLE runtime_handle = data ? data->hResource : NULL;
   d3d10umd_d9alloc::D3D9OpenCpuDecision cpu = {
      true, d3d10umd_d9alloc::OPEN_CPU_NO_ALLOC_PRIV, 0u };
   const char *source = "none";
   const HRESULT hr = D3D9OpenResourceImpl(hDevice, data, &cpu, &source);
   const D3D9Resource *resource = SUCCEEDED(hr) && data ?
      D3D9CastResource(data->hResource) : NULL;

   /* 所有实现出口都经这一行：运行时收到的是 HRESULT 与 hResource；私有
    * 描述的字段同步写出，便于核对运行时随后拒绝的是哪一种返回形态。
    * cpu_invisible 与 cpu_basis 是 CPU 映射的判定与依据（open_cpu_invisible）。 */
   if (resource && resource->surfaces && resource->surf_count) {
      DebugPrintf("d3d9ddi: OpenResource exit hr=0x%08lx runtime=%p driver=%p "
                  "format=%u pool=%u flags=0x%08x surfaces=%u levels=%u "
                  "size=%ux%u pitch=%u allocation=0x%lx pipe_target=%u "
                  "pipe_format=%u pipe_bind=0x%x cpu_invisible=%u "
                  "cpu_basis=%s alloc_priv_flags=0x%x source=%s\n",
                  (unsigned long)hr, runtime_handle, data->hResource,
                  resource->format, resource->pool, resource->flags.Value,
                  resource->surf_count, resource->mip_levels,
                  resource->surfaces[0].width, resource->surfaces[0].height,
                  resource->surfaces[0].pitch,
                  (unsigned long)resource->surfaces[0].allocation,
                  resource->pipe_resource ? resource->pipe_resource->target : 0,
                  resource->pipe_resource ? resource->pipe_resource->format : 0,
                  resource->pipe_resource ? resource->pipe_resource->bind : 0,
                  resource->cpu_invisible ? 1u : 0u,
                  d3d10umd_d9alloc::open_cpu_basis_name(cpu.basis),
                  (unsigned)cpu.flags, source);
   } else {
      DebugPrintf("d3d9ddi: OpenResource exit hr=0x%08lx runtime=%p driver=%p "
                  "description=not-returned source=%s\n",
                  (unsigned long)hr, runtime_handle,
                  data ? data->hResource : NULL, source);
   }
   return hr;
}

/* 入口本体。外面包一层 D3D9Lock 记"最后几步"（D3D9ExitStep）：本体里出口多，
 * 逐个记会把判定与日志搅在一起。 */
static HRESULT APIENTRY
D3D9LockInner(HANDLE hDevice, D3DDDIARG_LOCK *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("Lock resource=%p sub=%u flags=0x%08x\n",
              data ? data->hResource : NULL,
              data ? data->SubResourceIndex : 0,
              data ? data->Flags.Value : 0);
   if (!device || !data || !data->hResource)
      return E_INVALIDARG;

   /* Lock 把资源映射成 pipe transfer（Unlock 释放它），与绘制线程共用 ralloc
    * 与描述符池，见 D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "Lock");
   D3D9_STATE_GATE(device, "Lock");
   D3D9Resource *resource = D3D9CastResource(data->hResource);
   UINT subresource_index = D3D9ResolveNotifyLockSubResource(resource, data);
   if (subresource_index >= resource->surf_count) {
      D3D9Tracef("Lock invalid subresource resource=%p sub=%u count=%u\n",
                 resource, subresource_index, resource->surf_count);
      return E_INVALIDARG;
   }

   /* 视频处理硬件可能还在写这块表面：建 CPU 映射（视频格式表面由
    * D3D9VideoResourceLock 经暂存复制再映射）之前先 CPU 等它记下的作业。解码写它
    * 的视频栅栏另在 D3D9VideoResourceLock 里等。DoNotWait 的锁遇到未完成的点时回
    * "还在画"。 */
   if (!D3D9VideoWaitBeforeLockVpHw(device, resource, data->Flags.DoNotWait != 0,
                                    "rga3-lock"))
      return (HRESULT)d3d10umd_d9lock::MapFailureStatus(true);

   /* 视频格式表面与压缩缓冲的锁单独走 D3D9VideoResource.cpp：解码目标的色度平面
    * 在对齐高度处，要经暂存按平面复制后映射；压缩缓冲没有分配，只有 CPU 后备。 */
   if (D3D9VideoResourceHandlesLock(resource))
      return D3D9VideoResourceLock(device, resource, data, subresource_index);

   D3D9SubResource *sub = &resource->surfaces[subresource_index];
   const bool buffer_resource =
      (resource->pipe_resource &&
       resource->pipe_resource->target == PIPE_BUFFER) ||
      resource->flags.VertexBuffer || resource->flags.IndexBuffer;
   if (resource->flags.VertexBuffer && D3D9OrderedContextWorkerEnabled())
      D3D9ReleaseWorkerBufferUpload(device, sub);

   if (data->Flags.NotifyOnly) {
      if (buffer_resource && D3D9EnsureCpuBacking(sub)) {
         UINT offset = 0;
         UINT size = (UINT)sub->size;
         if (data->Flags.RangeValid) {
            offset = data->Range.Offset;
            if (offset > sub->size) {
               /* 拒绝写对象、字段与取值，同一原因只写第一次
                * （下同）。 */
               static d3d10umd_d9lock::RejectSlot slot = {0, 0};
               if (d3d10umd_d9lock::RejectHit(&slot))
                  D3D9Warnf("Lock rejected range offset resource=%p sub=%u "
                            "Range.Offset=%u backing=%zu -> E_INVALIDARG\n",
                            resource, subresource_index, offset, sub->size);
               return E_INVALIDARG;
            }
            size = data->Range.Size ? data->Range.Size :
               (UINT)(sub->size - offset);
         }
         if (offset > sub->size || size > sub->size - offset) {
            static d3d10umd_d9lock::RejectSlot slot = {0, 0};
            if (d3d10umd_d9lock::RejectHit(&slot))
               D3D9Warnf("Lock rejected range span resource=%p sub=%u "
                         "Range.Offset=%u Range.Size=%u backing=%zu "
                         "-> E_INVALIDARG\n",
                         resource, subresource_index, offset, size,
                         sub->size);
            return E_INVALIDARG;
         }

         data->pSurfData = sub->data + offset;
         data->Pitch = 0;
         data->SlicePitch = 0;
         D3D9NotifyLockAccept(resource, sub, subresource_index,
                              !data->Flags.ReadOnly, false);
         D3D9Tracef("Lock notify-only maps CPU buffer backing resource=%p "
                    "sub=%u flags=0x%08x offset=%u size=%u write=%u\n",
                    resource, subresource_index, data->Flags.Value,
                    offset, size, sub->notify_only_write ? 1 : 0);
         return S_OK;
      }

      if (!D3D9PoolNeedsReadback(resource->pool) &&
          !(resource->flags.VertexBuffer || resource->flags.IndexBuffer)) {
         struct pipe_box box;
         memset(&box, 0, sizeof(box));
         if (data->Flags.BoxValid)
            D3D9PipeBoxFromD3DBox(&data->Box, &box);
         else if (data->Flags.AreaValid)
            D3D9PipeBoxFromRect(&data->Area, &box);
         else {
            box.width = sub->width;
            box.height = sub->height;
            box.depth = sub->depth ? sub->depth : 1;
         }

         if (box.width < 0 || box.height < 0 || box.depth < 0 ||
             box.x > sub->width || box.y > sub->height ||
             box.z > sub->depth ||
             (UINT)box.width > sub->width - box.x ||
             (UINT)box.height > sub->height - box.y ||
             (UINT)box.depth > sub->depth - box.z) {
            static d3d10umd_d9lock::RejectSlot slot = {0, 0};
            if (d3d10umd_d9lock::RejectHit(&slot))
               D3D9Warnf("Lock rejected notify box resource=%p sub=%u "
                         "box=%d,%d,%d %dx%dx%d bounds=%ux%ux%u "
                         "-> E_INVALIDARG\n",
                         resource, subresource_index, box.x, box.y, box.z,
                         box.width, box.height, box.depth,
                         sub->width, sub->height,
                         sub->depth ? sub->depth : 1);
            return E_INVALIDARG;
         }

         const UINT bpp = D3D9FormatBytesPerPixel(resource->format);
         if (bpp && D3D9EnsureCpuBacking(sub)) {
            data->Pitch = sub->pitch;
            data->SlicePitch = sub->slice_pitch;
            data->pSurfData = sub->data + (size_t)box.z * sub->slice_pitch +
               (size_t)box.y * sub->pitch + (size_t)box.x * bpp;
            D3D9NotifyLockAccept(resource, sub, subresource_index,
                                 !data->Flags.ReadOnly,
                                 D3D9NotifyLockCoversFullMipChain(resource,
                                                                  data));
            D3D9Tracef("Lock notify-only maps CPU backing resource=%p "
                       "sub=%u flags=0x%08x box=%d,%d,%d %dx%dx%d "
                       "pitch=%u write=%u\n",
                       resource, subresource_index, data->Flags.Value,
                       box.x, box.y, box.z, box.width, box.height, box.depth,
                       data->Pitch, sub->notify_only_write ? 1 : 0);
            return S_OK;
         }
      }

      D3D9NotifyLockAccept(resource, sub, subresource_index,
                           !data->Flags.ReadOnly,
                           D3D9NotifyLockCoversFullMipChain(resource, data));
      data->pSurfData = NULL;
      data->Pitch = 0;
      data->SlicePitch = 0;
      D3D9Tracef("Lock notify-only resource=%p sub=%u flags=0x%08x write=%u\n",
                 resource, subresource_index, data->Flags.Value,
                 sub->notify_only_write ? 1 : 0);
      return S_OK;
   }

   if (sub->transfer || sub->cpu_locked) {
      if (sub->transfer && resource->pipe_resource &&
         resource->pipe_resource->target == PIPE_BUFFER &&
         data->Flags.Discard) {
         if (!device->pipe || !device->pipe->buffer_unmap) {
            static d3d10umd_d9lock::RejectSlot slot = {0, 0};
            if (d3d10umd_d9lock::RejectHit(&slot))
               D3D9Warnf("Lock unsupported buffer discard without pipe "
                         "buffer_unmap resource=%p sub=%u -> E_NOTIMPL\n",
                         resource, subresource_index);
            return E_NOTIMPL;
         }
         D3D9Tracef("Lock discards active buffer map resource=%p sub=%u\n",
                    resource, subresource_index);
         device->pipe->buffer_unmap(device->pipe, sub->transfer);
         sub->transfer = NULL;
         sub->transfer_map = NULL;
         sub->transfer_on_readback = false;
         sub->transfer_write = false;
         memset(&sub->transfer_box, 0, sizeof(sub->transfer_box));
      } else {
         D3D9Tracef("Lock rejected active map resource=%p sub=%u "
                    "transfer=%p cpu_locked=%u flags=0x%08x\n",
                    resource, subresource_index, sub->transfer,
                    sub->cpu_locked ? 1 : 0, data->Flags.Value);
         return E_INVALIDARG;
      }
   }

   struct pipe_box box;
   memset(&box, 0, sizeof(box));
   void *map = NULL;
   /* usage 在建好锁区之后算——Discard 升 DISCARD_WHOLE_RESOURCE
    * 要先知道锁区盖没盖满子资源（区域外的内容要保住时不升）。via_readback 记
    * 读回路径（先拷贝再映射，不走 panfrost 的判忙）。 */
   unsigned usage;
   bool via_readback = false;

   if (buffer_resource) {
      if (!resource->pipe_resource || !device->pipe) {
         D3D9Warnf("unsupported buffer lock without pipe resource "
                   "resource=%p sub=%u flags=0x%08x\n",
                   resource, subresource_index, data->Flags.Value);
         return E_NOTIMPL;
      }
      if (!device->pipe->buffer_map) {
         static d3d10umd_d9lock::RejectSlot slot = {0, 0};
         if (d3d10umd_d9lock::RejectHit(&slot))
            D3D9Warnf("Lock unsupported buffer lock without pipe "
                      "buffer_map resource=%p sub=%u -> E_NOTIMPL\n",
                      resource, subresource_index);
         return E_NOTIMPL;
      }

      box.x = data->Flags.RangeValid ? data->Range.Offset : 0;
      box.width = data->Flags.RangeValid && data->Range.Size ?
         data->Range.Size : (int)(sub->size - box.x);
      box.height = 1;
      box.depth = 1;
      if (box.x > sub->size || box.width < 0 ||
          (size_t)box.width > sub->size - box.x) {
         static d3d10umd_d9lock::RejectSlot slot = {0, 0};
         if (d3d10umd_d9lock::RejectHit(&slot))
            D3D9Warnf("Lock rejected buffer range resource=%p sub=%u "
                      "Range.Offset=%u Range.Size=%d backing=%zu "
                      "-> E_INVALIDARG\n",
                      resource, subresource_index, box.x, box.width,
                      sub->size);
         return E_INVALIDARG;
      }
      usage = D3D9PipeMapUsage(data->Flags, resource->pipe_resource,
                               box.x == 0 && (size_t)box.width == sub->size);

      if (D3D9ResourceUsesCpuBufferStorage(resource)) {
         if (!D3D9EnsureCpuBacking(sub))
            return E_OUTOFMEMORY;

         data->pSurfData = sub->data + box.x;
         data->Pitch = 0;
         data->SlicePitch = 0;
         sub->cpu_locked = true;
         sub->cpu_lock_write = (usage & PIPE_MAP_WRITE) != 0;
         sub->cpu_lock_packed_mips = false;
         D3D9Tracef("Lock maps CPU buffer backing resource=%p sub=%u "
                    "flags=0x%08x offset=%d size=%d write=%u\n",
                    resource, subresource_index, data->Flags.Value,
                    box.x, box.width, sub->cpu_lock_write ? 1 : 0);
         return S_OK;
      }

      map = device->pipe->buffer_map(device->pipe, resource->pipe_resource,
                                     D3D9PipeMipLevel(resource,
                                                      subresource_index),
                                     usage, &box, &sub->transfer);
      data->Pitch = 0;
      data->SlicePitch = 0;
      if (sub->transfer) {
         sub->transfer_write = (usage & PIPE_MAP_WRITE) != 0;
         sub->transfer_box = box;
         sub->transfer_map = map;
      }
   } else {
      if (data->Flags.BoxValid) {
         D3D9PipeBoxFromD3DBox(&data->Box, &box);
      } else if (data->Flags.AreaValid) {
         D3D9PipeBoxFromRect(&data->Area, &box);
      } else {
         box.width = sub->width;
         box.height = sub->height;
         box.depth = sub->depth ? sub->depth : 1;
      }
      if (box.width < 0 || box.height < 0 || box.depth < 0 ||
          box.x > sub->width || box.y > sub->height || box.z > sub->depth ||
          (UINT)box.width > sub->width - box.x ||
          (UINT)box.height > sub->height - box.y ||
          (UINT)box.depth > sub->depth - box.z) {
         static d3d10umd_d9lock::RejectSlot slot = {0, 0};
         if (d3d10umd_d9lock::RejectHit(&slot))
            D3D9Warnf("Lock rejected box resource=%p sub=%u "
                      "box=%d,%d,%d %dx%dx%d bounds=%ux%ux%u "
                      "-> E_INVALIDARG\n",
                      resource, subresource_index, box.x, box.y, box.z,
                      box.width, box.height, box.depth,
                      sub->width, sub->height,
                      sub->depth ? sub->depth : 1);
         return E_INVALIDARG;
      }
      usage = D3D9PipeMapUsage(data->Flags, resource->pipe_resource,
                               D3D9LockCoversFullSubResource(sub, &box));

      if (!D3D9PoolNeedsReadback(resource->pool)) {
         size_t cpu_backing_size = sub->size;
         /* 用户内存资源不扩 CPU 存储：扩了就换成驱动自己的内存，与程序的
          * 内存脱钩；它只有一层，也没有打包的 mip 链。 */
         const bool packed_mip_lock =
            !resource->user_memory &&
            resource->pool == D3DDDIPOOL_SYSTEMMEM &&
            subresource_index == 0 &&
            (usage & PIPE_MAP_WRITE) &&
            D3D9LockCoversFullSubResource(sub, &box);
         if (packed_mip_lock) {
            const size_t packed_size = D3D9PackedMipChainSize(resource);
            if (packed_size)
               cpu_backing_size = packed_size;
         }

         if (!D3D9EnsureCpuBackingSize(sub, cpu_backing_size))
            return E_OUTOFMEMORY;

         const UINT bpp = D3D9FormatBytesPerPixel(resource->format);
         data->Pitch = sub->pitch;
         data->SlicePitch = sub->slice_pitch;
         data->pSurfData = sub->data + (size_t)box.z * sub->slice_pitch +
            (size_t)box.y * sub->pitch + (size_t)box.x * bpp;
         sub->cpu_locked = true;
         sub->cpu_lock_write = (usage & PIPE_MAP_WRITE) != 0;
         sub->cpu_lock_packed_mips =
            packed_mip_lock && cpu_backing_size > sub->size;
         D3D9Tracef("Lock maps CPU backing resource=%p sub=%u flags=0x%08x "
                    "box=%d,%d,%d %dx%dx%d pitch=%u\n",
                    resource, subresource_index, data->Flags.Value,
                    box.x, box.y, box.z, box.width, box.height, box.depth,
                    data->Pitch);
         return S_OK;
      }

      if (!resource->pipe_resource || !device->pipe) {
         D3D9Warnf("unsupported lock without pipe resource resource=%p "
                   "sub=%u flags=0x%08x\n",
                   resource, subresource_index, data->Flags.Value);
         return E_NOTIMPL;
      }

      if (sub->cpu_dirty &&
          !D3D9UploadSubResource(device, resource, subresource_index))
         return E_NOTIMPL;

      /* CPU 映射不了的资源（主表面）不能直接 texture_map，读写都经读回资源：
       * 锁时 GPU 拷进来，写过的区域在 Unlock 时 GPU 拷回去。 */
      if (((usage & PIPE_MAP_READ) && D3D9PoolNeedsReadback(resource->pool)) ||
          resource->cpu_invisible) {
         via_readback = true;
         map = D3D9ReadbackTextureLock(device, resource, sub,
                                       subresource_index, usage, &box,
                                       data);
      } else {
         if (!device->pipe->texture_map) {
            static d3d10umd_d9lock::RejectSlot slot = {0, 0};
            if (d3d10umd_d9lock::RejectHit(&slot))
               D3D9Warnf("Lock unsupported texture lock without pipe "
                         "texture_map resource=%p sub=%u -> E_NOTIMPL\n",
                         resource, subresource_index);
            return E_NOTIMPL;
         }

         map = device->pipe->texture_map(device->pipe,
                                         resource->pipe_resource,
                                         D3D9PipeMipLevel(
                                            resource, subresource_index),
                                         usage, &box,
                                         &sub->transfer);
         if (sub->transfer) {
            data->Pitch = sub->transfer->stride;
            data->SlicePitch = sub->transfer->layer_stride;
            sub->transfer_write = (usage & PIPE_MAP_WRITE) != 0;
            sub->transfer_box = box;
         }
      }
   }

   if (!map || !sub->transfer) {
      /* 带 DoNotWait 的映射要等 GPU 就回"还在画"（panfrost 的
       * DONTBLOCK 映射返回 NULL，项目规则同 D3D10/11 前端的 MapStillDrawing），
       * 运行时原样交回应用；读回路径（先拷贝再映射）不走 panfrost 的判忙，
       * NULL 是真失败，照旧 E_FAIL。 */
      if (data->Flags.DoNotWait && !via_readback) {
         D3D9Tracef("Lock would block resource=%p sub=%u flags=0x%08x "
                    "box=%d,%d,%d %dx%dx%d -> D3DDDIERR_WASSTILLDRAWING\n",
                    resource, subresource_index, data->Flags.Value,
                    box.x, box.y, box.z, box.width, box.height, box.depth);
         return (HRESULT)d3d10umd_d9lock::MapFailureStatus(true);
      }
      static d3d10umd_d9lock::RejectSlot slot = {0, 0};
      if (d3d10umd_d9lock::RejectHit(&slot))
         D3D9Warnf("Lock map failed resource=%p sub=%u usage=0x%x "
                   "box=%d,%d,%d %dx%dx%d -> E_FAIL\n",
                   resource, subresource_index, usage,
                   box.x, box.y, box.z, box.width, box.height, box.depth);
      return D3D9DeviceFailureResult(
         device, (HRESULT)d3d10umd_d9lock::MapFailureStatus(false), "Lock");
   }

   D3D9Tracef("Lock maps pipe resource resource=%p sub=%u flags=0x%08x "
              "box=%d,%d,%d %dx%dx%d\n",
              resource, subresource_index, data->Flags.Value,
              box.x, box.y, box.z, box.width, box.height, box.depth);
   data->pSurfData = map;
   return S_OK;
}

HRESULT APIENTRY
D3D9Lock(HANDLE hDevice, D3DDDIARG_LOCK *data)
{
   const HRESULT hr = D3D9LockInner(hDevice, data);
   D3D9ExitStep("Lock", hr);
   return hr;
}

/* 同 D3D9Lock：本体在外面包一层，只记交回的返回码。 */
static HRESULT APIENTRY
D3D9UnlockInner(HANDLE hDevice, const D3DDDIARG_UNLOCK *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("Unlock resource=%p sub=%u\n",
              data ? data->hResource : NULL,
              data ? data->SubResourceIndex : 0);
   if (!device || !data || !data->hResource)
      return E_INVALIDARG;

   /* 同 Lock：Unlock 里的 texture_unmap、resource_copy_region 与顶点缓冲快照
    * 都会进 pipe。 */
   D3D9PipeLockGuard pipe_lock(device, "Unlock");
   D3D9_STATE_GATE(device, "Unlock");
   D3D9Resource *resource = D3D9CastResource(data->hResource);
   bool notify_layer = false;
   UINT subresource_index =
      D3D9ResolveNotifyUnlockSubResource(resource, data, &notify_layer);
   if (subresource_index >= resource->surf_count) {
      D3D9Tracef("Unlock invalid subresource resource=%p sub=%u count=%u\n",
                 resource, subresource_index, resource->surf_count);
      return E_INVALIDARG;
   }

   /* 视频格式表面与压缩缓冲的解锁同样走 D3D9VideoResource.cpp：解码目标的可写锁
    * 要把暂存复制回这一层再放掉暂存。 */
   if (D3D9VideoResourceHandlesLock(resource))
      return D3D9VideoResourceUnlock(device, resource, data, subresource_index);

   D3D9SubResource *sub = &resource->surfaces[subresource_index];
   if (notify_layer) {
      /* 同一子资源嵌套锁时，队列里同值项仍非 0 表示还有层没收到：这一层只
       * 配对，不置脏、不上传、不清属性，等最后一层收完再做。 */
      const unsigned remaining =
         d3d10umd_d9lock::NotifyLockQueueDepth(&resource->notify_locks,
                                               subresource_index);
      if (remaining) {
         D3D9Tracef("Unlock notify-only nested layer resource=%p sub=%u "
                    "remaining=%u\n",
                    resource, subresource_index, remaining);
         return S_OK;
      }

      if (sub->notify_only_write && !resource->managed_default_pipe_resource) {
         const bool full_mip_chain =
            sub->notify_only_full_mip_chain ||
            (resource->pool == D3DDDIPOOL_SYSTEMMEM &&
             subresource_index == 0 && D3D9HasContiguousMipData(resource));
         if (full_mip_chain)
            D3D9MarkMipChainCpuDirty(resource);
         else
            sub->cpu_dirty = true;
         if (resource->pipe_resource &&
             !(full_mip_chain ?
               D3D9UploadDirtyTextureSubResources(device, resource) :
               D3D9UploadSubResource(device, resource, subresource_index))) {
            /* 上传失败不只返回 E_NOTIMPL，写清对象与子资源。 */
            static d3d10umd_d9lock::RejectSlot slot = {0, 0};
            if (d3d10umd_d9lock::RejectHit(&slot))
               D3D9Warnf("Unlock notify upload failed resource=%p sub=%u "
                         "full_mip_chain=%u -> E_NOTIMPL\n",
                         resource, subresource_index,
                         full_mip_chain ? 1 : 0);
            return E_NOTIMPL;
         }
      }
      sub->notify_only_write = false;
      sub->notify_only_full_mip_chain = false;
      D3D9Tracef("Unlock completes notify-only lock resource=%p sub=%u "
                 "flags=0x%08x dirty=%u\n",
                 resource, subresource_index, data->Flags.Value,
                 sub->cpu_dirty ? 1 : 0);
      return S_OK;
   }

   if (data->Flags.NotifyOnly) {
      /* 直接 Unlock 带 NotifyOnly、队列里却没有对应的层：写清对象与剩余层数。
       * UnlockAsync 组装的解锁不带这个标志，这条只拦直接入口的越界多解。 */
      static d3d10umd_d9lock::RejectSlot slot = {0, 0};
      if (d3d10umd_d9lock::RejectHit(&slot))
         D3D9Warnf("Unlock notify-only without a queued lock resource=%p "
                   "sub=%u depth=%u -> E_INVALIDARG\n",
                   resource, subresource_index,
                   d3d10umd_d9lock::NotifyLockQueueDepth(
                      &resource->notify_locks, subresource_index));
      return E_INVALIDARG;
   }

   if (sub->cpu_locked) {
      HRESULT hr = S_OK;
      if (sub->cpu_lock_write) {
         if (sub->cpu_lock_packed_mips &&
             !D3D9DistributePackedMipLock(resource))
            hr = E_NOTIMPL;
         sub->cpu_dirty = true;
      }
      sub->cpu_locked = false;
      sub->cpu_lock_write = false;
      sub->cpu_lock_packed_mips = false;
      if (FAILED(hr))
         return hr;
      D3D9Tracef("Unlock CPU backing resource=%p sub=%u dirty=%u\n",
                 resource, subresource_index, sub->cpu_dirty ? 1 : 0);
      return S_OK;
   }

   if (!sub->transfer) {
      D3D9Tracef("Unlock without active transfer resource=%p sub=%u\n",
                 resource, subresource_index);
      return E_INVALIDARG;
   }

   bool worker_upload_ok = true;
   if (sub->transfer_on_readback) {
      if (!device->pipe->texture_unmap) {
         static d3d10umd_d9lock::RejectSlot slot = {0, 0};
         if (d3d10umd_d9lock::RejectHit(&slot))
            D3D9Warnf("Unlock unsupported readback without pipe "
                      "texture_unmap resource=%p sub=%u -> E_NOTIMPL\n",
                      resource, subresource_index);
         return E_NOTIMPL;
      }

      device->pipe->texture_unmap(device->pipe, sub->transfer);
      sub->transfer = NULL;

      if (sub->transfer_write) {
         if (!device->pipe->resource_copy_region) {
            static d3d10umd_d9lock::RejectSlot slot = {0, 0};
            if (d3d10umd_d9lock::RejectHit(&slot))
               D3D9Warnf("Unlock unsupported readback writeback without "
                         "pipe resource_copy_region resource=%p sub=%u "
                         "-> E_NOTIMPL\n",
                         resource, subresource_index);
            return E_NOTIMPL;
         }

         /* CPU 映射不了的资源（主表面）由 GPU blit 写回锁过的区域 */
         const d3d10umd_d9alloc::D3D9CopyRoute route = D3D9CopyRouteFor(
            device, "lock-writeback", resource->pipe_resource,
            resource->cpu_invisible, sub->readback_resource, false);
         if (route == d3d10umd_d9alloc::COPY_ROUTE_GPU_BLIT) {
            D3D9BlitBox(device, resource->pipe_resource,
                        D3D9PipeMipLevel(resource, subresource_index),
                        sub->transfer_box.x, sub->transfer_box.y,
                        sub->transfer_box.z, sub->readback_resource, 0,
                        &sub->transfer_box);
         } else if (route == d3d10umd_d9alloc::COPY_ROUTE_CPU) {
            device->pipe->resource_copy_region(device->pipe,
                                               resource->pipe_resource,
                                               D3D9PipeMipLevel(
                                                  resource,
                                                  subresource_index),
                                               sub->transfer_box.x,
                                               sub->transfer_box.y,
                                               sub->transfer_box.z,
                                               sub->readback_resource, 0,
                                               &sub->transfer_box);
         } else {
            /* 原因已由 D3D9CopyRouteFor 写出；收掉这次锁的状态再报失败 */
            sub->transfer_on_readback = false;
            sub->transfer_map = NULL;
            sub->transfer_write = false;
            memset(&sub->transfer_box, 0, sizeof(sub->transfer_box));
            return E_NOTIMPL;
         }
      }
   } else if (resource->pipe_resource &&
       resource->pipe_resource->target == PIPE_BUFFER) {
      if (!device->pipe->buffer_unmap) {
         static d3d10umd_d9lock::RejectSlot slot = {0, 0};
         if (d3d10umd_d9lock::RejectHit(&slot))
            D3D9Warnf("Unlock unsupported buffer without pipe "
                      "buffer_unmap resource=%p sub=%u -> E_NOTIMPL\n",
                      resource, subresource_index);
         return E_NOTIMPL;
      }
      if (sub->transfer_write && resource->flags.VertexBuffer &&
          D3D9OrderedContextWorkerEnabled())
         worker_upload_ok = D3D9CaptureWorkerBufferUpload(device, sub);
      device->pipe->buffer_unmap(device->pipe, sub->transfer);
      sub->transfer = NULL;
   } else {
      if (!device->pipe->texture_unmap) {
         static d3d10umd_d9lock::RejectSlot slot = {0, 0};
         if (d3d10umd_d9lock::RejectHit(&slot))
            D3D9Warnf("Unlock unsupported texture without pipe "
                      "texture_unmap resource=%p sub=%u -> E_NOTIMPL\n",
                      resource, subresource_index);
         return E_NOTIMPL;
      }
      device->pipe->texture_unmap(device->pipe, sub->transfer);
      sub->transfer = NULL;
   }
   sub->transfer_on_readback = false;
   sub->transfer_map = NULL;
   if (sub->transfer_write)
      D3D9MarkAutogenMipmapsDirty(resource, subresource_index);
   sub->transfer_write = false;
   if (!worker_upload_ok) {
      /* 工作线程收上传失败要写对象与取值，
       * 不然开发板只见 E_OUTOFMEMORY 没有原因。 */
      static d3d10umd_d9lock::RejectSlot slot = {0, 0};
      if (d3d10umd_d9lock::RejectHit(&slot))
         D3D9Warnf("Unlock worker upload failed resource=%p sub=%u "
                   "offset=%u size=%u -> E_OUTOFMEMORY\n",
                   resource, subresource_index,
                   (unsigned)sub->transfer_box.x,
                   (unsigned)sub->transfer_box.width);
      return E_OUTOFMEMORY;
   }
   memset(&sub->transfer_box, 0, sizeof(sub->transfer_box));
   sub->cpu_dirty = false;
   D3D9Tracef("Unlock pipe resource=%p sub=%u\n",
              resource, subresource_index);
   return S_OK;
}

HRESULT APIENTRY
D3D9Unlock(HANDLE hDevice, const D3DDDIARG_UNLOCK *data)
{
   const HRESULT hr = D3D9UnlockInner(hDevice, data);
   D3D9ExitStep("Unlock", hr);
   return hr;
}

HRESULT APIENTRY
D3D9LockAsync(HANDLE hDevice, D3DDDIARG_LOCKASYNC *data)
{
   D3D9Tracef("LockAsync resource=%p sub=%u flags=0x%08x\n",
              data ? data->hResource : NULL,
              data ? data->SubResourceIndex : 0,
              data ? data->Flags.Value : 0);
   if (!data)
      return E_INVALIDARG;

   D3DDDIARG_LOCK lock;
   memset(&lock, 0, sizeof(lock));
   lock.hResource = data->hResource;
   lock.SubResourceIndex = data->SubResourceIndex;
   lock.Flags.WriteOnly = TRUE;
   lock.Flags.NoOverwrite = data->Flags.NoOverwrite;
   lock.Flags.Discard = data->Flags.Discard;
   lock.Flags.RangeValid = data->Flags.RangeValid;
   lock.Flags.AreaValid = data->Flags.AreaValid;
   lock.Flags.BoxValid = data->Flags.BoxValid;
   lock.Flags.NotifyOnly = data->Flags.NotifyOnly;
   if (data->Flags.BoxValid)
      lock.Box = data->Box;
   else if (data->Flags.AreaValid)
      lock.Area = data->Area;
   else
      lock.Range = data->Range;

   HRESULT hr = D3D9LockInner(hDevice, &lock);
   if (!FAILED(hr)) {
      data->hCookie = NULL;
      data->pSurfData = lock.pSurfData;
      data->Pitch = lock.Pitch;
      data->SlicePitch = lock.SlicePitch;
      hr = S_OK;
   }
   D3D9ExitStep("LockAsync", hr);
   return hr;
}

HRESULT APIENTRY
D3D9UnlockAsync(HANDLE hDevice, const D3DDDIARG_UNLOCKASYNC *data)
{
   D3D9Tracef("UnlockAsync resource=%p sub=%u flags=0x%08x\n",
              data ? data->hResource : NULL,
              data ? data->SubResourceIndex : 0,
              data ? data->Flags.Value : 0);
   if (!data)
      return E_INVALIDARG;

   D3DDDIARG_UNLOCK unlock;
   memset(&unlock, 0, sizeof(unlock));
   unlock.hResource = data->hResource;
   unlock.SubResourceIndex = data->SubResourceIndex;
   const HRESULT hr = D3D9UnlockInner(hDevice, &unlock);

   D3D9ExitStep("UnlockAsync", hr);
   return hr;
}

/* Rename——运行时在带 Discard 的 LockAsync 之后通知驱动改用
 * LockAsync 给出的改名分配（语义与出处见 D3D9Lock.h 的 PlanRename，文档见
 * rk3588gpu-win/docs/d3d9/device/README.md）。本前端不换分配（LockAsync 的 hCookie 恒
 * NULL），没有可换的东西；这里只核对入参并在异常形态各记一次原因，恒回
 * S_OK。不能回失败：运行时把负 HRESULT 记进设备错误字段，下一个走 flush 的
 * 入口把它交回应用；Present 还会跳过那一次 pfnPresent1。本函数是运行时行
 * 为；D3D9Lock.h 的 RenameHrFor 只把返回码抽成纯函数供单测。
 *
 * TrackMania 也调用 Rename：开发板实测它当时返回 E_NOTIMPL，第一帧之后游戏
 * 销毁设备并以退出码 0 退出。恒回 S_OK 的构建上仍只呈现一帧就退出，所以退出与
 * 这次 Rename 的返回码无关；"停在哪一步"看设备销毁时那一行 d3d9 exit trace
 * （D3D9PresentCountFinal 写，读法见 rk3588gpu-win/docs/d3d9/device/README.md 的
 * "TrackMania 第一帧后退出"）。 */
HRESULT APIENTRY
D3D9Rename(HANDLE hDevice, const D3DDDIARG_RENAME *data)
{
   using namespace d3d10umd_d9lock;

   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("Rename hDevice=%p resource=%p sub=%u cookie=%p va=0x%llx\n",
              hDevice, data ? data->hResource : NULL,
              data ? data->SubResourceIndex : 0,
              data ? data->hCookie : NULL,
              data ? (unsigned long long)data->GpuVirtualAddress : 0ull);
   if (!device || !data) {
      static RejectSlot slot = {0, 0};
      if (RejectHit(&slot)) {
         D3D9Warnf("rename rejected owner=d3d9 reason=missing-argument "
                   "device=%p data=%p -> E_INVALIDARG (miss #%u)\n",
                   hDevice, (const void *)data, slot.count);
      }
      return E_INVALIDARG;
   }

   D3D9_STATE_GATE(device, "Rename");

   const D3D9SubResource *sub =
      D3D9GetSubResource(data->hResource, data->SubResourceIndex);
   const RenameAction action =
      PlanRename(data->hCookie != NULL, sub != NULL);
   switch (action) {
   case RENAME_RESOURCE_UNKNOWN: {
      static RejectSlot slot = {0, 0};
      if (RejectHit(&slot)) {
         D3D9Warnf("rename owner=d3d9 reason=resource-not-in-handle-table "
                   "resource=%p sub=%u cookie=%p action=keep-current-allocation "
                   "-> S_OK (miss #%u)\n",
                   data->hResource, data->SubResourceIndex, data->hCookie,
                   slot.count);
      }
      break;
   }
   case RENAME_COOKIE_UNKNOWN: {
      static RejectSlot slot = {0, 0};
      if (RejectHit(&slot)) {
         D3D9Warnf("rename owner=d3d9 reason=cookie-not-issued "
                   "resource=%p sub=%u cookie=%p action=keep-current-allocation "
                   "-> S_OK (miss #%u)\n",
                   data->hResource, data->SubResourceIndex, data->hCookie,
                   slot.count);
      }
      break;
   }
   case RENAME_KEEP_ALLOCATION:
      break;
   }
   const HRESULT hr = (HRESULT)RenameHrFor(action);
   D3D9ExitStep("Rename", hr);
   return hr;
}

HRESULT APIENTRY
D3D9GetPitch(HANDLE hDevice, D3DDDIARG_GETPITCH *data)
{
   D3D9_STATE_GATE((D3D9Device *)hDevice, "GetPitch");
   D3D9Tracef("GetPitch resource=%p sub=%u\n",
              data ? data->hResource : NULL,
              data ? data->SubResourceIndex : 0);
   if (!data || !data->hResource)
      return E_INVALIDARG;

   D3D9SubResource *sub =
      D3D9GetSubResource(data->hResource, data->SubResourceIndex);
   if (!sub)
      return E_INVALIDARG;

   data->Pitch = sub->pitch;
   D3D9ExitStep("GetPitch", S_OK);
   return S_OK;
}

HRESULT APIENTRY
D3D9ResolveSharedResource(HANDLE hDevice,
                          const D3DDDIARG_RESOLVESHAREDRESOURCE *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("ResolveSharedResource resource=%p\n",
              data ? data->hResource : NULL);
   if (!device || !data || !data->hResource)
      return E_INVALIDARG;

   /* flush 进 pipe，见 D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "ResolveSharedResource");
   D3D9_STATE_GATE(device, "ResolveSharedResource");
   D3D9Resource *resource = D3D9CastResource(data->hResource);
   if (!resource)
      return E_INVALIDARG;

   if (resource->pipe_resource && device->pipe)
      D3D9FlushLabeled(device, 0, "D3D9 resolve shared resource");
   return S_OK;
}

/* 显存让出与收回（WIN8 块入口，在函数表里）。
 *
 * 做法照 D3D10/11 前端的资源级让出（DxgiFns.cpp 的 _OfferResources /
 * _ReclaimResources）：逐个句柄解析资源，有 gallium 资源就交 panfrost 的
 * panfrost_resource_offer / _reclaim（kmod 的 BO 级让出与收回已有）。D3D10/11
 * 前端在这两个入口里对"资源还没建好"返回 E_INVALIDARG；D3D9 多一种合法状态：
 * 纯 CPU 资源（SYSTEMMEM 普通表面等）建资源时就成功、只是没有 gallium 资源，
 * 它没有分配可让、内容也不会被丢——按"没有 GPU 分配"计数，不回错。三种解析
 * 结果与逐个遍历的判定在 D3D9Offer.h（单测 D3D9Offer_test.cpp）。
 *
 * 让出是尽力而为：一块资源被资源级入口拒（共享 BO 由 panfrost 按共享拒、
 * BO 级让出失败）不影响其余资源，请求照返回 S_OK；只有空句柄返回 E_INVALIDARG
 * （写下标、句柄与原因，其余句柄已经处理过）。收回逐项回填 pDiscarded：
 * 内容完好写 FALSE、已丢弃写 TRUE、空句柄与纯 CPU 资源写 FALSE（没让出过，
 * 内容不会丢）；每一块有分配的资源都收回，不收回它会一直停在已让出状态。
 *
 * 软件屏（RK_D3D10_SW=1，screen_cookie 为空）与没有 panfrost 的构建：没有资源
 * 级让出，请求照收、什么都不动，写一行原因（与 D3D10/11 前端同一立场）。 */
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)

static d3d10umd_d9offer::ResolveKind
D3D9OfferResolve(void *opaque, const void *handle,
                 d3d10umd_d9offer::Resolved *out)
{
   D3D9Resource *resource;

   (void)opaque;
   if (!handle)
      return d3d10umd_d9offer::RESOLVE_INVALID;

   resource = D3D9CastResource((HANDLE)handle);
   if (!resource->pipe_resource)
      return d3d10umd_d9offer::RESOLVE_NO_GPU;

   out->resource = resource->pipe_resource;
   out->bos = panfrost_resource_bo_count(
      (struct panfrost_resource *)resource->pipe_resource);
   return d3d10umd_d9offer::RESOLVE_GPU;
}

/* 让出一块资源。优先级原样传（入口已核过 1～4），共享 BO 由 panfrost 拒。 */
static bool
D3D9OfferOne(void *opaque, const void *resource, unsigned priority)
{
   D3D9Device *device = (D3D9Device *)opaque;

   return panfrost_resource_offer(
      device->pipe,
      (struct panfrost_resource *)const_cast<void *>(resource), priority);
}

/* 收回一块资源；返回 true = 内容已丢弃（资源级入口已清掉有效标记）。 */
static bool
D3D9ReclaimOne(void *opaque, const void *resource)
{
   (void)opaque;
   return panfrost_resource_reclaim(
      (struct panfrost_resource *)const_cast<void *>(resource));
}

static const d3d10umd_d9offer::Ops d3d9_panfrost_offer_ops = {
   D3D9OfferResolve,
   D3D9OfferOne,
   D3D9ReclaimOne,
};

#endif /* D3D10UMD_HAVE_PANFROST_OFFER */

#if D3D9_UMD_COMPILED_VERSION >= 0x3004

HRESULT APIENTRY
D3D9OfferResources(HANDLE hDevice, const D3DDDIARG_OFFERRESOURCES *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   /* 汇总行按日志采样口限频（前 3 次每次一行，之后按详细开关 60 / 1024 次
    * 一行），与 D3D10/11 前端同一个口。 */
   static unsigned summary;
   static volatile LONG priority_logged;
   static volatile LONG unresolved_logged;

   D3D9Tracef("OfferResources hDevice=%p data=%p resources=%u priority=%u\n",
              hDevice, data, data ? data->Resources : 0,
              data ? (unsigned)data->Priority : 0);

   if (!device || !data || (!data->pResources && data->Resources))
      return E_INVALIDARG;

   /* 资源级让出经 pipe 交掉写这块资源的批次，见 D3D9Private.h 的 pipe_lock
    * 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "OfferResources");
   D3D9_STATE_GATE(device, "OfferResources");
   /* 优先级只取 1～4：0（NONE，不让出）与 5 起越界时 VidMm 返回 0xC000000D，
    * 提前挡下，一块 BO 都不动（D9Offer.h 第 1 块）。 */
   if (!d3d10umd_d9offer::PriorityAccepted((unsigned)data->Priority)) {
      D3D9WarnOncef(&priority_logged,
                    "OfferResources refused hDevice=%p field=Priority "
                    "value=%u reason=out-of-range range=%u..%u resources=%u\n",
                    hDevice, (unsigned)data->Priority,
                    d3d10umd_d9offer::MIN_PRIORITY,
                    d3d10umd_d9offer::MAX_PRIORITY, data->Resources);
      return E_INVALIDARG;
   }

#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   if (device->screen_cookie && device->pipe) {
      const d3d10umd_d9offer::OfferOutcome out =
         d3d10umd_d9offer::OfferAll(
            (const void *const *)data->pResources, data->Resources,
            (unsigned)data->Priority, &d3d9_panfrost_offer_ops, device);

      if (d3d10umd_log_slot(&summary)) {
         DebugPrintf("d3d9ddi: OfferResources #%u: priority=%u resources=%u "
                     "offered=%u no-gpu=%u refused=%u bos=%u unresolved=%u\n",
                     summary, (unsigned)data->Priority, data->Resources,
                     out.offered, out.no_gpu, out.refused, out.bos,
                     out.unresolved);
      }

      if (out.unresolved) {
         const void *handle = data->pResources
                                 ? (const void *)data->pResources[out.first_unresolved]
                                 : NULL;
         D3D9WarnOncef(&unresolved_logged,
                       "OfferResources refused hDevice=%p "
                       "field=pResources[%u] value=%p reason=null-handle "
                       "rest-offered=%u resources=%u\n",
                       hDevice, out.first_unresolved, handle,
                       out.offered, data->Resources);
         return E_INVALIDARG;
      }
      return S_OK;
   }

   if (d3d10umd_log_slot(&summary)) {
      DebugPrintf("d3d9ddi: OfferResources #%u: priority=%u resources=%u "
                  "accepted, this device is on the software screen (no "
                  "panfrost resource-level offer), nothing was offered "
                  "hDevice=%p\n",
                  summary, (unsigned)data->Priority, data->Resources, hDevice);
   }
   return S_OK;
#else
   if (d3d10umd_log_slot(&summary)) {
      DebugPrintf("d3d9ddi: OfferResources #%u: priority=%u resources=%u "
                  "accepted, this build has no panfrost resource-level offer, "
                  "nothing was offered hDevice=%p\n",
                  summary, (unsigned)data->Priority, data->Resources, hDevice);
   }
   return S_OK;
#endif
}

HRESULT APIENTRY
D3D9ReclaimResources(HANDLE hDevice,
                     const D3DDDIARG_RECLAIMRESOURCES *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   static unsigned summary;
   static volatile LONG unresolved_logged;

   D3D9Tracef("ReclaimResources hDevice=%p data=%p resources=%u "
              "discarded=%s\n",
              hDevice, data, data ? data->Resources : 0,
              data && data->pDiscarded ? "given" : "NULL");

   if (!device || !data || (!data->pResources && data->Resources))
      return E_INVALIDARG;

   /* 收回改写资源的有效标记，绘制线程同时在按它决定是否预载，见
    * D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "ReclaimResources");
   D3D9_STATE_GATE(device, "ReclaimResources");
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   if (device->screen_cookie && device->pipe) {
      const d3d10umd_d9offer::ReclaimOutcome out =
         d3d10umd_d9offer::ReclaimAll(
            (const void *const *)data->pResources,
            (int *)data->pDiscarded, data->Resources,
            &d3d9_panfrost_offer_ops, device);

      if (d3d10umd_log_slot(&summary)) {
         DebugPrintf("d3d9ddi: ReclaimResources #%u: resources=%u discarded=%u "
                     "no-gpu=%u unresolved=%u pDiscarded=%s\n",
                     summary, data->Resources, out.discarded, out.no_gpu,
                     out.unresolved,
                     data->pDiscarded ? "given" : "NULL");
      }

      if (out.unresolved) {
         const void *handle = data->pResources
                                 ? (const void *)data->pResources[out.first_unresolved]
                                 : NULL;
         D3D9WarnOncef(&unresolved_logged,
                       "ReclaimResources refused hDevice=%p "
                       "field=pResources[%u] value=%p reason=null-handle "
                       "rest-reclaimed=%u resources=%u\n",
                       hDevice, out.first_unresolved, handle,
                       data->Resources - out.unresolved, data->Resources);
         return E_INVALIDARG;
      }
      return S_OK;
   }

   /* 软件屏：没有让出过，内容不可能被丢，pDiscarded 逐个 FALSE；收回本身
    * 没有资源级动作可做。 */
   if (data->pDiscarded) {
      for (UINT i = 0; i < data->Resources; ++i)
         data->pDiscarded[i] = FALSE;
   }
   if (d3d10umd_log_slot(&summary)) {
      DebugPrintf("d3d9ddi: ReclaimResources #%u: resources=%u accepted, this "
                  "device is on the software screen (no panfrost "
                  "resource-level offer), nothing was discarded "
                  "pDiscarded=%s hDevice=%p\n",
                  summary, data->Resources,
                  data->pDiscarded ? "given" : "NULL", hDevice);
   }
   return S_OK;
#else
   /* 没有 panfrost 的构建：同软件屏。 */
   if (data->pDiscarded) {
      for (UINT i = 0; i < data->Resources; ++i)
         data->pDiscarded[i] = FALSE;
   }
   if (d3d10umd_log_slot(&summary)) {
      DebugPrintf("d3d9ddi: ReclaimResources #%u: resources=%u accepted, this "
                  "build has no panfrost resource-level offer, nothing was "
                  "discarded pDiscarded=%s hDevice=%p\n",
                  summary, data->Resources,
                  data->pDiscarded ? "given" : "NULL", hDevice);
   }
   return S_OK;
#endif
}

#endif /* D3D9_UMD_COMPILED_VERSION >= 0x3004 */

HRESULT APIENTRY
D3D9QueryResourceResidency(HANDLE hDevice,
                           const D3DDDIARG_QUERYRESOURCERESIDENCY *data)
{
   D3D9Tracef("QueryResourceResidency count=%u\n",
              data ? data->NumResources : 0);
   D3D9_STATE_GATE((D3D9Device *)hDevice, "QueryResourceResidency");
   if (!data || (!data->pHandleList && data->NumResources))
      return E_INVALIDARG;

   for (UINT i = 0; i < data->NumResources; ++i) {
      D3D9Resource *resource = D3D9CastResource(data->pHandleList[i]);
      if (!resource)
         return E_INVALIDARG;
   }

   return S_OK;
}

HRESULT APIENTRY
D3D9GetCaptureAllocationHandle(HANDLE hDevice,
                               D3DDDIARG_GETCAPTUREALLOCATIONHANDLE *data)
{
   D3D9_STATE_GATE((D3D9Device *)hDevice, "GetCaptureAllocationHandle");
   D3D9Tracef("GetCaptureAllocationHandle resource=%p\n",
              data ? data->hResource : NULL);
   if (!data || !data->hResource)
      return E_INVALIDARG;

   D3D9SubResource *sub = D3D9GetSubResource(data->hResource, 0);
   if (!sub || !sub->allocation)
      return E_INVALIDARG;

   data->hAllocation = sub->allocation;
   return S_OK;
}

HRESULT APIENTRY
D3D9CaptureToSysMem(HANDLE hDevice, const D3DDDIARG_CAPTURETOSYSMEM *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("CaptureToSysMem src=%p dst=%p/%u\n",
              data ? data->hSrcResource : NULL,
              data ? data->hDstResource : NULL,
              data ? data->DstSubResourceIndex : 0);
   if (!device || !data || !data->hSrcResource || !data->hDstResource)
      return E_INVALIDARG;

   /* 读回进 pipe，见 D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "CaptureToSysMem");
   D3D9_STATE_GATE(device, "CaptureToSysMem");
   HRESULT hr = D3D9CopyRectPipe(device, data->hDstResource,
                                 data->DstSubResourceIndex,
                                 &data->DstRect, data->hSrcResource, 0,
                                 &data->SrcRect,
                                 PIPE_TEX_FILTER_NEAREST) ? S_OK : E_NOTIMPL;
   D3D9Tracef("CaptureToSysMem hr=0x%08lx\n", hr);
   return hr;
}

/* 视频格式表面（NV12、P010、YUY2、AYUV）的通用 Blt 与 ColorFill。格式报了
 * FORMATOP_OFFSCREENPLAIN，两个入口要处理这种表面的全部平面（判定与填充值在
 * D3D9VideoState.h 的 VideoBltVerdictOf、VideoFillPattern）。平面别名、子采样与
 * 纹素框取 VideoFormat.h；读写之前在 3D 上下文上等表面的视频栅栏（解码可能还在
 * 写它）。拒绝写对象、字段与取值，同一原因只写第一次。 */
enum D3D9VideoBltReject {
   D3D9_VIDEO_BLT_REJECT_SUB = d3d10umd_d9vstate::VIDEO_BLT_RECT + 1,
   D3D9_VIDEO_BLT_REJECT_PIPE,
   D3D9_VIDEO_BLT_REJECT_COUNT
};

static volatile LONG s_video_blt_reject[D3D9_VIDEO_BLT_REJECT_COUNT];

static void
D3D9VideoBltSideOf(const D3D9Resource *resource, const D3D9VideoPlanes &planes,
                   bool video, const RECT &rect, d3d10umd_d9vstate::VideoBltSide *out)
{
   out->video = video;
   out->format = video ? planes.format : (resource ? (uint32_t)resource->format : 0u);
   out->width = planes.width;
   out->height = planes.height;
   out->rect[0] = rect.left;
   out->rect[1] = rect.top;
   out->rect[2] = rect.right;
   out->rect[3] = rect.bottom;
}

static HRESULT
D3D9VideoBlt(D3D9Device *device, const D3DDDIARG_BLT *data, D3D9Resource *dst,
             D3D9Resource *src)
{
   using namespace d3d10umd_d9vstate;

   D3D9VideoPlanes sp, dp;
   const bool src_video = D3D9VideoResourcePlanes(src, &sp);
   const bool dst_video = D3D9VideoResourcePlanes(dst, &dp);
   VideoBltSide s, d;
   D3D9VideoBltSideOf(src, sp, src_video, data->SrcRect, &s);
   D3D9VideoBltSideOf(dst, dp, dst_video, data->DstRect, &d);

   const unsigned verdict = VideoBltVerdictOf(s, d);
   if (verdict != VIDEO_BLT_OK) {
      D3D9WarnOncef(&s_video_blt_reject[verdict],
                    "video: Blt REJECT object=video format surface "
                    "src=%p/%u video=%u format=%u size=%ux%u rect=%d,%d,%d,%d "
                    "dst=%p/%u video=%u format=%u size=%ux%u rect=%d,%d,%d,%d "
                    "reason=%s (video surfaces are copied plane by plane only "
                    "between two surfaces of one video format without "
                    "stretching; YUV to RGB is not reported) -> %s\n",
                    data->hSrcResource, data->SrcSubResourceIndex,
                    (unsigned)s.video, s.format, s.width, s.height,
                    (int)s.rect[0], (int)s.rect[1], (int)s.rect[2], (int)s.rect[3],
                    data->hDstResource, data->DstSubResourceIndex,
                    (unsigned)d.video, d.format, d.width, d.height,
                    (int)d.rect[0], (int)d.rect[1], (int)d.rect[2], (int)d.rect[3],
                    VideoBltVerdictName(verdict),
                    verdict == VIDEO_BLT_RECT ? "E_INVALIDARG" : "E_NOTIMPL");
      return verdict == VIDEO_BLT_RECT ? E_INVALIDARG : E_NOTIMPL;
   }
   if (data->SrcSubResourceIndex >= sp.layers ||
       data->DstSubResourceIndex >= dp.layers) {
      D3D9WarnOncef(&s_video_blt_reject[D3D9_VIDEO_BLT_REJECT_SUB],
                    "video: Blt REJECT object=video format surface "
                    "field=SrcSubResourceIndex/DstSubResourceIndex value=%u/%u "
                    "layers=%u/%u reason=sub-resource -> E_INVALIDARG\n",
                    data->SrcSubResourceIndex, data->DstSubResourceIndex,
                    sp.layers, dp.layers);
      return E_INVALIDARG;
   }
   if (!device->pipe || !device->pipe->resource_copy_region) {
      D3D9WarnOncef(&s_video_blt_reject[D3D9_VIDEO_BLT_REJECT_PIPE],
                    "video: Blt REJECT object=device field=resource_copy_region "
                    "value=NULL reason=no-pipe -> E_NOTIMPL\n");
      return E_NOTIMPL;
   }

   const struct VfmtInfo *info =
      vfmtGetInfo(d3d10umd_d9vcaps::VpDxgiOfD3d9(sp.format));
   struct VfmtCopyBox src_box, dst_box;
   (void)VideoBltSideBox(s, &src_box);
   (void)VideoBltSideBox(d, &dst_box);

   /* 读源之前等源的视频栅栏，写目标之前等目标的（解码写完之后再覆盖）。 */
   D3D9VideoWaitBefore3DRead(device, src, "Blt");
   if (dst != src)
      D3D9VideoWaitBefore3DRead(device, dst, "Blt");

   for (unsigned p = 0; p < sp.plane_count && p < dp.plane_count; ++p) {
      const struct VfmtCopyBox st = vfmtPlaneBox(info, p, &src_box);
      const struct VfmtCopyBox dt = vfmtPlaneBox(info, p, &dst_box);
      struct pipe_box box;
      box.x = (int)st.x;
      box.y = (int)st.y;
      box.z = (int)data->SrcSubResourceIndex;
      box.width = (int)st.w;
      box.height = (int)st.h;
      box.depth = 1;
      device->pipe->resource_copy_region(device->pipe, dp.plane[p], 0, dt.x, dt.y,
                                         data->DstSubResourceIndex, sp.plane[p], 0,
                                         &box);
   }
   D3D9Tracef("video: Blt ok object=video format surface format=%u planes=%u "
              "src=%p/%u dst=%p/%u size=%ux%u\n", sp.format, sp.plane_count,
              data->hSrcResource, data->SrcSubResourceIndex, data->hDstResource,
              data->DstSubResourceIndex, src_box.w, src_box.h);
   return S_OK;
}

enum D3D9VideoFillReject {
   D3D9_VIDEO_FILL_REJECT_SUB = 0,
   D3D9_VIDEO_FILL_REJECT_PIPE,
   D3D9_VIDEO_FILL_REJECT_PATTERN,
   D3D9_VIDEO_FILL_REJECT_COUNT
};

static volatile LONG s_video_fill_reject[D3D9_VIDEO_FILL_REJECT_COUNT];

/* ColorFill 一块视频格式表面的一个矩形：D3DCOLOR 换成每个平面的纹素值
 * （VideoFillPattern），矩形裁到表面的逻辑尺寸，再按平面换成纹素框（边界向外
 * 取整：矩形落在一对像素或 2×2 色度块中间时按整块写）逐个平面清。 */
static HRESULT
D3D9VideoColorFill(D3D9Device *device, D3D9Resource *resource,
                   const D3DDDIARG_COLORFILL *data)
{
   using namespace d3d10umd_d9vstate;

   D3D9VideoPlanes planes;
   if (!D3D9VideoResourcePlanes(resource, &planes) ||
       data->SubResourceIndex >= planes.layers) {
      D3D9WarnOncef(&s_video_fill_reject[D3D9_VIDEO_FILL_REJECT_SUB],
                    "video: ColorFill REJECT object=video format surface "
                    "resource=%p field=SubResourceIndex value=%u layers=%u "
                    "reason=sub-resource -> E_INVALIDARG\n", data->hResource,
                    data->SubResourceIndex, planes.layers);
      return E_INVALIDARG;
   }
   if (!device->pipe || !device->pipe->clear_texture) {
      D3D9WarnOncef(&s_video_fill_reject[D3D9_VIDEO_FILL_REJECT_PIPE],
                    "video: ColorFill REJECT object=device field=clear_texture "
                    "value=NULL reason=no-pipe -> E_NOTIMPL\n");
      return E_NOTIMPL;
   }

   const int32_t x0 = data->DstRect.left > 0 ? data->DstRect.left : 0;
   const int32_t y0 = data->DstRect.top > 0 ? data->DstRect.top : 0;
   const int32_t x1 = data->DstRect.right < (LONG)planes.width
      ? data->DstRect.right : (int32_t)planes.width;
   const int32_t y1 = data->DstRect.bottom < (LONG)planes.height
      ? data->DstRect.bottom : (int32_t)planes.height;
   if (x1 <= x0 || y1 <= y0)
      return S_OK;

   const struct VfmtInfo *info =
      vfmtGetInfo(d3d10umd_d9vcaps::VpDxgiOfD3d9(planes.format));
   uint8_t pattern[2][16];
   unsigned pattern_bytes[2] = { 0u, 0u };
   for (unsigned p = 0; p < planes.plane_count; ++p) {
      memset(pattern[p], 0, sizeof pattern[p]);
      pattern_bytes[p] = VideoFillPattern(planes.format, p, data->Color, pattern[p]);
      if (!info || pattern_bytes[p] == 0u || !planes.plane[p]) {
         D3D9WarnOncef(&s_video_fill_reject[D3D9_VIDEO_FILL_REJECT_PATTERN],
                       "video: ColorFill REJECT object=video format surface "
                       "resource=%p field=plane value=%u format=%u planes=%u "
                       "reason=pattern (no fill value for this plane) "
                       "-> E_INVALIDARG\n", data->hResource, p, planes.format,
                       planes.plane_count);
         return E_INVALIDARG;
      }
   }

   /* 解码可能还在写这一层：清之前等它的视频栅栏。 */
   D3D9VideoWaitBefore3DRead(device, resource, "ColorFill");

   struct VfmtCopyBox pixels;
   pixels.x = (uint32_t)x0;
   pixels.y = (uint32_t)y0;
   pixels.w = (uint32_t)(x1 - x0);
   pixels.h = (uint32_t)(y1 - y0);
   for (unsigned p = 0; p < planes.plane_count; ++p) {
      struct pipe_resource *alias = planes.plane[p];
      const struct VfmtCopyBox t = vfmtPlaneBoxOutward(info, p, &pixels);
      const uint32_t right = t.x + t.w < alias->width0 ? t.x + t.w : alias->width0;
      const uint32_t bottom = t.y + t.h < alias->height0 ? t.y + t.h : alias->height0;
      if (right <= t.x || bottom <= t.y)
         continue;
      struct pipe_box box;
      box.x = (int)t.x;
      box.y = (int)t.y;
      box.z = (int)data->SubResourceIndex;
      box.width = (int)(right - t.x);
      box.height = (int)(bottom - t.y);
      box.depth = 1;
      device->pipe->clear_texture(device->pipe, alias, 0, &box, pattern[p]);
   }
   D3D9Tracef("video: ColorFill ok object=video format surface resource=%p/%u "
              "format=%u color=0x%08x rect=%d,%d,%d,%d plane0=%02x%02x%02x%02x "
              "plane1=%02x%02x%02x%02x\n", data->hResource, data->SubResourceIndex,
              planes.format, data->Color, (int)x0, (int)y0, (int)x1, (int)y1,
              pattern[0][0], pattern[0][1], pattern[0][2], pattern[0][3],
              planes.plane_count > 1 ? pattern[1][0] : 0u,
              planes.plane_count > 1 ? pattern[1][1] : 0u,
              planes.plane_count > 1 ? pattern[1][2] : 0u,
              planes.plane_count > 1 ? pattern[1][3] : 0u);
   return S_OK;
}

HRESULT APIENTRY
D3D9Blt(HANDLE hDevice, const D3DDDIARG_BLT *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("Blt data=%p dst=%p/%u src=%p/%u\n", data,
              data ? data->hDstResource : NULL,
              data ? data->DstSubResourceIndex : 0,
              data ? data->hSrcResource : NULL,
              data ? data->SrcSubResourceIndex : 0);
   if (!device || !data)
      return E_INVALIDARG;

   /* 缩放、换格式与深度拷贝走 pipe->blit（u_blitter 的内部绘制），见
    * D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "Blt");
   D3D9_STATE_GATE(device, "Blt");
   if (data->Flags.SrcColorKey || data->Flags.DstColorKey ||
       data->Flags.MirrorLeftRight ||
       data->Flags.MirrorUpDown || data->Flags.LinearToSrgb ||
       data->Flags.Rotate) {
      static volatile LONG logged;
      D3D9WarnOncef(
         &logged,
         "unsupported D3D9 blit owner=d3d9-blt "
         "reason=colorkey-transform-not-implemented "
         "action=reject flags=0x%08x color_key=0x%08x\n",
         data->Flags.Value, data->ColorKey);
      return E_NOTIMPL;
   }

   /* 一端是视频格式表面时按平面处理（通用的拷贝只认平面 0）。 */
   {
      D3D9Resource *dst_res = D3D9CastResource(data->hDstResource);
      D3D9Resource *src_res = D3D9CastResource(data->hSrcResource);
      if ((dst_res && dst_res->video) || (src_res && src_res->video)) {
         const HRESULT vhr = D3D9VideoBlt(device, data, dst_res, src_res);
         D3D9Tracef("Blt hr=0x%08lx\n", vhr);
         return D3D9DeviceFailureResult(device, vhr, "Blt");
      }
   }

   const bool copied = D3D9CopyRectPipe(
      device, data->hDstResource, data->DstSubResourceIndex, &data->DstRect,
      data->hSrcResource, data->SrcSubResourceIndex, &data->SrcRect,
      data->Flags.Linear ? PIPE_TEX_FILTER_LINEAR : PIPE_TEX_FILTER_NEAREST);
   if (!copied) {
      const D3D9Resource *dst = D3D9CastResource(data->hDstResource);
      const D3D9Resource *src = D3D9CastResource(data->hSrcResource);
      static volatile LONG logged;
      D3D9WarnOncef(&logged, "Blt failed reason=copy-rect-pipe "
                    "dst=%p/%u src=%p/%u flags=0x%08x "
                    "dst_format=%u dst_pool=%u src_format=%u src_pool=%u "
                    "src_pipe_target=%u src_pipe_format=%u src_pipe_bind=0x%x\n",
                    data->hDstResource, data->DstSubResourceIndex,
                    data->hSrcResource, data->SrcSubResourceIndex,
                    data->Flags.Value, dst ? dst->format : 0,
                    dst ? dst->pool : 0, src ? src->format : 0,
                    src ? src->pool : 0,
                    src && src->pipe_resource ? src->pipe_resource->target : 0,
                    src && src->pipe_resource ? src->pipe_resource->format : 0,
                    src && src->pipe_resource ? src->pipe_resource->bind : 0);
   }
   HRESULT hr = copied ? S_OK : E_NOTIMPL;
   D3D9Tracef("Blt hr=0x%08lx\n", hr);
   return D3D9DeviceFailureResult(device, hr, "Blt");
}

HRESULT APIENTRY
D3D9ColorFill(HANDLE hDevice, const D3DDDIARG_COLORFILL *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("ColorFill data=%p resource=%p sub=%u color=0x%08x\n", data,
              data ? data->hResource : NULL,
              data ? data->SubResourceIndex : 0, data ? data->Color : 0);
   if (!device || !data)
      return E_INVALIDARG;

   /* 整块填充走 pipe->clear_render_target（u_blitter 的内部绘制），见
    * D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "ColorFill");
   D3D9_STATE_GATE(device, "ColorFill");
   /* 视频格式表面按平面填（ColorFill 对默认池的离屏表面"will work with all
    * formats" [网页: https://learn.microsoft.com/en-us/windows/win32/api/d3d9/
    * nf-d3d9-idirect3ddevice9-colorfill]）。 */
   D3D9Resource *fill_res = D3D9CastResource(data->hResource);
   if (fill_res && fill_res->video) {
      const HRESULT vhr = D3D9VideoColorFill(device, fill_res, data);
      D3D9Tracef("ColorFill hr=0x%08lx\n", vhr);
      return D3D9DeviceFailureResult(device, vhr, "ColorFill");
   }
   const bool cleared =
      D3D9ClearColorPipe(device, data->hResource, data->SubResourceIndex,
                         &data->DstRect, data->Color, false);
   HRESULT hr = cleared ? S_OK : E_NOTIMPL;
   D3D9Tracef("ColorFill hr=0x%08lx\n", hr);
   return D3D9DeviceFailureResult(device, hr, "ColorFill");
}

HRESULT APIENTRY
D3D9DepthFill(HANDLE hDevice, const D3DDDIARG_DEPTHFILL *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("DepthFill data=%p resource=%p sub=%u depth=%u\n", data,
              data ? data->hResource : NULL,
              data ? data->SubResourceIndex : 0, data ? data->Depth : 0);
   if (!device || !data)
      return E_INVALIDARG;

   /* 走 pipe->clear_depth_stencil（u_blitter 的内部绘制），见 D3D9Private.h
    * 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "DepthFill");
   D3D9_STATE_GATE(device, "DepthFill");
   const float depth = data->Depth / 16777215.0f;
   HRESULT hr = D3D9ClearDepthPipe(device, data->hResource,
                                   data->SubResourceIndex, &data->DstRect,
                                   true, depth, false, 0) ?
      S_OK : E_NOTIMPL;
   D3D9Tracef("DepthFill hr=0x%08lx\n", hr);
   return D3D9DeviceFailureResult(device, hr, "DepthFill");
}

/* Present 与 Present1 共用的交帧主体，一次交一个源——解析源/目的子资源、
 * 待上传时上传、交运行时回调。两个入口的差别只在入参形状：Present 是一个
 * 源加子资源号，Present1 是源数组加脏矩形，两者都带翻页间隔；后者只交第 0 个
 * 源（D3D9Present1 的注释）。entry 只用于日志（"Present" /
 * "Present1"）。counts_frame = 这一次算不算一帧（呈现计数）：两个入口都传真
 * （Present1 只交第 0 个源）。 */
static HRESULT
D3D9PresentFrame(D3D9Device *device, const char *entry,
                 HANDLE src_handle, UINT src_subresource_index,
                 HANDLE dst_handle, UINT dst_subresource_index,
                 unsigned present_flags, unsigned flip_interval,
                 bool flip_interval_valid, bool counts_frame)
{
   if (!src_handle) {
      src_handle = device->render_targets[0];
      src_subresource_index = device->render_target_subresources[0];
   }

   D3D9SubResource *src =
      D3D9GetSubResource(src_handle, src_subresource_index);
   D3D9SubResource *dst =
      D3D9GetSubResource(dst_handle, dst_subresource_index);
   D3D9Resource *src_resource = D3D9CastResource(src_handle);

   if (!src || !src_resource) {
      /* 拒绝要写原因：对象（源句柄）、字段（子资源号）、返回码；同一原因
       * 只写第一次，之后只计数。 */
      static d3d10umd_d9lock::RejectSlot slot = {0, 0};
      if (d3d10umd_d9lock::RejectHit(&slot)) {
         D3D9Warnf("unsupported D3D9%s owner=d3d9 "
                   "reason=invalid-source-resource src_handle=%p sub=%u -> "
                   "E_INVALIDARG (miss #%u)\n",
                   entry, (void *)src_handle, src_subresource_index, slot.count);
      }
      return E_INVALIDARG;
   }

   if (!src_resource->pipe_resource) {
      D3D9Warnf("unsupported D3D9%s from resource without Gallium "
                "backing resource=%p allocation=0x%lx flags=0x%08x "
                "owner=d3d9 reason=no_gallium_backing_present\n",
                entry, src_resource, (unsigned long)src->allocation,
                src_resource->flags.Value);
      return E_INVALIDARG;
   }

   if (src->cpu_dirty &&
       !D3D9UploadSubResource(device, src_resource, src_subresource_index))
      return E_NOTIMPL;
   D3D9Tracef("%s to runtime src=0x%lx dst=0x%lx pipe=%p\n", entry,
              (unsigned long)(src ? src->allocation : 0),
              (unsigned long)(dst ? dst->allocation : 0),
              src_resource->pipe_resource);
   return D3D9PresentToRuntime(device, src_resource, src_subresource_index,
                               dst ? dst->allocation : 0, present_flags,
                               flip_interval, flip_interval_valid,
                               counts_frame);
}

HRESULT APIENTRY
D3D9Present(HANDLE hDevice, const D3DDDIARG_PRESENT *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("Present data=%p src=%p/%u dst=%p/%u flags=0x%08x "
              "flip_interval=%u\n", data,
              data ? data->hSrcResource : NULL,
              data ? data->SrcSubResourceIndex : 0,
              data ? data->hDstResource : NULL,
              data ? data->DstSubResourceIndex : 0,
              data ? data->Flags.Value : 0,
              data ? (unsigned)data->FlipInterval : 0);

   if (!device || !data)
      return E_INVALIDARG;

   /* 呈现会读回主表面（transfer map/unmap）并按状态判路径，与绘制线程共用
    * pipe，见 D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "Present");
   D3D9_STATE_GATE(device, "Present");
   HRESULT hr = D3D9PresentFrame(device, "Present",
                                 data->hSrcResource,
                                 data->SrcSubResourceIndex,
                                 data->hDstResource,
                                 data->DstSubResourceIndex,
                                 data->Flags.Value,
                                 /* Present 的 D3DDDIARG_PRESENT 也带
                                  * FlipInterval [SDK: um/d3dumddi.h]，
                                  * 原值照传，间隔 0 也当作 IMMEDIATE。 */
                                 (unsigned)data->FlipInterval, true,
                                 /* 一次 Present 是一帧。 */
                                 true);
   D3D9Tracef("Present hr=0x%08lx\n", hr);
   D3D9ExitStep("Present", hr);
   return hr;
}

#if D3D9_UMD_COMPILED_VERSION >= 0x4002
/* D3D9Present1 交源与记录不交的源时共用的上下文：设备、入参与这一次调用的
 * 日志状态。 */
struct D3D9Present1Call {
   D3D9Device *device;
   const D3DDDIARG_PRESENT1 *data;
   d3d10umd_policy::Present1LogState *log_state;
   bool verbose;
   bool log;   /* 这一次调用写不写每源的行与汇总行；第 0 个源失败时可能改为写 */
};

/* SubmitPresent1Surfaces 的 submit：第 index 个源经 D3D9PresentFrame（与 Present
 * 同一份实现）交出；目的、标志与翻页间隔取整个调用的那一份。只有第 0 个源会
 * 交，一次 Present1 是一帧，呈现计数在这里计。 */
static uint32_t
D3D9Present1SubmitSource(void *context, unsigned index)
{
   D3D9Present1Call *call = (D3D9Present1Call *)context;
   const D3DDDIARG_PRESENT1 *data = call->data;
   const HRESULT hr =
      D3D9PresentFrame(call->device, "Present1",
                       data->phSrcResources[index].hResource,
                       data->phSrcResources[index].SubResourceIndex,
                       data->hDstResource, data->DstSubResourceIndex,
                       data->Flags.Value, (unsigned)data->FlipInterval,
                       /* Present1 一定带 FlipInterval；原值只进日志，超范围已在
                        * D3D9Present1 里记过一次原因，不据此拒绝。 */
                       true,
                       /* 一次 Present1 是一帧。 */
                       true);

   if (FAILED(hr) && !call->log)
      call->log = d3d10umd_policy::Present1LogFailureDue(call->log_state, call->verbose);
   if (call->log) {
      DebugPrintf("D3D9Present1 #%u: source %u/%u hResource=%p sub=%u "
                  "hr=0x%08lx\n",
                  call->log_state->calls, index, data->SrcResources,
                  (void *)data->phSrcResources[index].hResource,
                  data->phSrcResources[index].SubResourceIndex,
                  (unsigned long)hr);
   }
   return (uint32_t)hr;
}

/* SubmitPresent1Surfaces 的 skip：第 index 个源不交给交帧回调，原因见 UmdPolicy.h
 * 的 SubmitPresent1Surfaces。随每源的行写（前 3 次调用、源数变化与按采样口径），
 * 进程内第一次不在这些时机时也写一次；计数一直累加。 */
static void
D3D9Present1SkipSource(void *context, unsigned index)
{
   static unsigned skipped = 0;
   const D3D9Present1Call *call = (const D3D9Present1Call *)context;
   const D3DDDIARG_PRESENT1 *data = call->data;

   ++skipped;
   if (call->log || skipped == 1) {
      DebugPrintf("D3D9Present1 #%u: source %u/%u not presented: hResource=%p sub=%u "
                  "reason=only source 0 goes to pfnPresentCb, one PresentCb per "
                  "Present1 call (the DXGI runtime rejects a second one with "
                  "E_INVALIDARG) (not presented #%u)\n",
                  call->log_state->calls, index, data->SrcResources,
                  (void *)data->phSrcResources[index].hResource,
                  data->phSrcResources[index].SubResourceIndex, skipped);
   }
}
#endif

/* WDDM1_3 块的 Present1（D3D9Ex 翻页模型的多源呈现）。入参
 * [SDK: um/d3dumddi.h]：
 *   phSrcResources / SrcResources = 源资源数组与个数。交帧回调一次只带一个
 *     hSrcAllocation [SDK: um/d3dumddi.h]；只交第 0 个源
 *     （D3D9PresentFrame，与 Present 同一份实现），返回它的结果，第 1 个源起
 *     只记录、不交（UmdPolicy.h 的 SubmitPresent1Surfaces，与 D3D10/11 前端的
 *     pfnPresent1 同一结论，依据写在那里）。源数为 1 时交这个源的过程与 Present
 *     相同。入参先由 UmdPolicy.h 的 CheckPresent1Args 核对：数组为空或个数为
 *     0 时一个源都不交，返回 E_INVALIDARG 并写原因。某个源的句柄为 0 不算无效：
 *     与 Present 相同，取当前渲染目标 0（D3D9PresentFrame），所以不给核对函数
 *     读句柄的回调。一次 Present1 是一帧，呈现计数在第 0 个源上计。
 *   hDstResource / DstSubResourceIndex = 目的，非零才交给回调。
 *   Flags = 与 Present 相同的 D3DDDI_PRESENTFLAGS，交给同一条出口与登记判定。
 *   FlipInterval = 翻页间隔。运行时把它送进内核的呈现结构，驱动的交帧回调
 *     没有这个字段 [SDK: um/d3dumddi.h]，这里不解释，只在未定义
 *     取值时记一次。
 *   Reserved、pDirtyRects / DirtyRects = 保留字段与脏矩形提示。内核的 GPU
 *     拷贝按整面拷，交帧回调也没有脏矩形字段，脏矩形不交出并记一次；
 *     DirtyRects 非零而数组为空是无效调用，返回 E_INVALIDARG 并写原因。
 * 日志：前 3 次调用与源数变化时每源一行（第 0 个源写源号、句柄、子资源号、
 * 结果；其余的源写 not presented 与原因）加一行汇总（实际交出的源数），其余按
 * 采样口径；第 0 个源失败时同样写。 */
#if D3D9_UMD_COMPILED_VERSION >= 0x4002
HRESULT APIENTRY
D3D9Present1(HANDLE hDevice, const D3DDDIARG_PRESENT1 *data)
{
   using namespace d3d10umd_d9present;

   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("Present1 data=%p srcs=%p count=%u dst=%p/%u flags=0x%08x "
              "flip_interval=%u reserved=%u dirty_rects=%p/%u\n",
              data, data ? data->phSrcResources : NULL,
              data ? data->SrcResources : 0,
              data ? data->hDstResource : NULL,
              data ? data->DstSubResourceIndex : 0,
              data ? data->Flags.Value : 0,
              data ? (unsigned)data->FlipInterval : 0,
              data ? data->Reserved : 0,
              data ? (void *)data->pDirtyRects : NULL,
              data ? data->DirtyRects : 0);

   if (!device || !data)
      return E_INVALIDARG;

   /* 同 Present。 */
   D3D9PipeLockGuard pipe_lock(device, "Present1");
   D3D9_STATE_GATE(device, "Present1");
   const d3d10umd_policy::Present1ArgCheck check =
      d3d10umd_policy::CheckPresent1Args(
         data->phSrcResources, data->SrcResources,
         /* 源句柄为 0 = 当前渲染目标 0，不核对。 */
         NULL, data->pDirtyRects != NULL, data->DirtyRects);
   if (check.verdict != d3d10umd_policy::PRESENT1_ARGS_OK) {
      /* 每种原因各写第一次，之后只计数。 */
      static d3d10umd_d9lock::RejectSlot slots
         [d3d10umd_policy::PRESENT1_ARGS_DIRTY_RECTS_WITHOUT_ARRAY + 1] = {};
      d3d10umd_d9lock::RejectSlot *slot = &slots[check.verdict];
      if (d3d10umd_d9lock::RejectHit(slot)) {
         D3D9Warnf("present1 rejected owner=d3d9 reason=%s phSrcResources=%p "
                   "SrcResources=%u pDirtyRects=%p DirtyRects=%u "
                   "flags=0x%08x -> E_INVALIDARG, no source presented "
                   "(miss #%u)\n",
                   d3d10umd_policy::Present1ArgVerdictName(check.verdict),
                   (void *)data->phSrcResources, data->SrcResources,
                   (void *)data->pDirtyRects, data->DirtyRects,
                   data->Flags.Value, slot->count);
      }
      return E_INVALIDARG;
   }

   if (data->DirtyRects) {
      static d3d10umd_d9lock::RejectSlot slot = {0, 0};
      if (d3d10umd_d9lock::RejectHit(&slot)) {
         D3D9Warnf("present1 owner=d3d9 reason=dirty-rects-ignored "
                   "DirtyRects=%u pDirtyRects=%p action=whole-surface-copy "
                   "(miss #%u)\n",
                   data->DirtyRects, (void *)data->pDirtyRects, slot.count);
      }
   }

   if (!FlipIntervalDefined((unsigned)data->FlipInterval)) {
      static d3d10umd_d9lock::RejectSlot slot = {0, 0};
      if (d3d10umd_d9lock::RejectHit(&slot)) {
         D3D9Warnf("present1 owner=d3d9 reason=flip-interval-out-of-sdk-range "
                   "FlipInterval=%u action=ignored (miss #%u)\n",
                   (unsigned)data->FlipInterval, slot.count);
      }
   }

   static d3d10umd_policy::Present1LogState log_state;
   const unsigned sources = data->SrcResources;
   D3D9Present1Call call;
   call.device = device;
   call.data = data;
   call.log_state = &log_state;
   call.verbose = d3d10umd_log_verbose() != 0;
   call.log = d3d10umd_policy::Present1LogDue(&log_state, sources, call.verbose);

   const d3d10umd_policy::Present1Outcome out = d3d10umd_policy::SubmitPresent1Surfaces(
      sources, D3D9Present1SubmitSource, D3D9Present1SkipSource, &call);
   const HRESULT hr = (HRESULT)out.hr;

   if (call.log) {
      DebugPrintf("D3D9Present1 #%u: SrcResources=%u presented=%u dst=%p/%u "
                  "flags=0x%08x flip_interval=%u DirtyRects=%u hr=0x%08lx\n",
                  log_state.calls, sources, out.presented,
                  (void *)data->hDstResource, data->DstSubResourceIndex,
                  data->Flags.Value, (unsigned)data->FlipInterval,
                  data->DirtyRects, (unsigned long)hr);
   }
   D3D9Tracef("Present1 hr=0x%08lx\n", hr);
   D3D9ExitStep("Present1", hr);
   return hr;
}

/* WDDM1_3 块的 Flush1。入参
 * 是 D3DDDI_FLUSH_FLAGS [SDK: um/d3dumddi.h]：0 是普通 flush，
 * TRIM_MEMORY（0x2）要求驱动裁内存。本前端没有驻留管理（显存让出与收回在
 * 资源级按资源的让出做，没有整进程的驻留集），TRIM 请求照冲并记一次原因；
 * 未定义位按头文件"不认识的位仍然处理"的口径照冲，记一次取值。冲批与
 * pfnFlush 同路（pipe->flush，PIPE_FLUSH_ASYNC）。 */
HRESULT APIENTRY
D3D9Flush1(HANDLE hDevice, UINT flush_flags)
{
   using namespace d3d10umd_d9present;

   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Tracef("Flush1 hDevice=%p flags=0x%08x pipe=%p\n", hDevice,
              flush_flags, device ? device->pipe : NULL);
   if (!device)
      return E_INVALIDARG;

   /* flush 进 pipe，见 D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "Flush1");
   D3D9_STATE_GATE(device, "Flush1");
   if (Flush1TrimRequested(flush_flags)) {
      /* TRIM_MEMORY 要求驱动裁内存，按 PeriodicTrim 的语义交给
       * kmod 的驻留管理（逐出上一周期以来没有引用且 GPU 已完成的对象）。D3D9 没
       * 有 DXGI 的 pfnTrimResidencySet，这是本前端唯一的内存修剪请求。 */
      struct pan_kmod_dev *kdev = panfrost_wddm_video_kmod_dev(device->screen);
      uint32_t evicted = 0, failed = 0;
      uint64_t bytes = 0;

      if (kdev)
         pan_wddm_kmod_resid_trim(kdev, 0x1u /* PeriodicTrim */, 0, &evicted,
                                  &bytes, &failed);
      static d3d10umd_d9lock::RejectSlot slot = {0, 0};
      if (d3d10umd_d9lock::RejectHit(&slot)) {
         D3D9Warnf("flush1 owner=d3d9 reason=trim-memory "
                   "D3DDDI_FLUSH_FLAGS=0x%08x action=%s evicted=%u bytes=%llu "
                   "failed=%u (miss #%u)\n",
                   flush_flags, kdev ? "residency-trim" : "no-kmod-device",
                   evicted, (unsigned long long)bytes, failed, slot.count);
      }
   }
   const unsigned unknown = Flush1UnknownBits(flush_flags);
   if (unknown) {
      static d3d10umd_d9lock::RejectSlot slot = {0, 0};
      if (d3d10umd_d9lock::RejectHit(&slot)) {
         D3D9Warnf("flush1 owner=d3d9 reason=unknown-flush-flags "
                   "flags=0x%08x unknown=0x%08x known=0x%08x "
                   "action=flush-only (miss #%u)\n",
                   flush_flags, unknown, FLUSH1_TRIM_MEMORY, slot.count);
      }
   }

   D3D9FlushLabeled(device, PIPE_FLUSH_ASYNC, "D3D9 DDI Flush1");
   D3D9ExitStep("Flush1", S_OK);
   return S_OK;
}
#endif

HRESULT APIENTRY
D3D9Clear(HANDLE hDevice, const D3DDDIARG_CLEAR *data, UINT rect_count,
          const RECT *rects)
{
   D3D9Tracef("Clear hDevice=%p data=%p flags=0x%08x rects=%u color=0x%08x "
              "depth=%f stencil=%u\n",
              hDevice, data, data ? data->Flags : 0, rect_count,
              data ? data->FillColor : 0, data ? data->FillDepth : 0.0f,
              data ? data->FillStencil : 0);

   D3D9Device *device = (D3D9Device *)hDevice;
   if (!device || !data || (rect_count && !rects))
      return E_INVALIDARG;

   /* 清除走 pipe->clear_render_target / clear_depth_stencil，即 u_blitter 的
    * 内部绘制。开发板就是这里在运行时工作线程里断在 u_blitter 的入口检查
    *（blitter_check_saved_vertex_states），原因见 D3D9Private.h 的 pipe_lock
    * 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "Clear");
   D3D9_STATE_GATE(device, "Clear");
   const bool clear_color = (data->Flags & D3DCLEAR_TARGET) != 0;
   const bool clear_depth = (data->Flags & D3DCLEAR_ZBUFFER) != 0;
   const bool clear_stencil = (data->Flags & D3DCLEAR_STENCIL) != 0;
   if (!clear_color && !clear_depth && !clear_stencil)
      return S_OK;

   const UINT count = rect_count ? rect_count : 1;
   HRESULT first_failure = S_OK;

   for (UINT i = 0; i < count; ++i) {
      const RECT *rect = rect_count ? &rects[i] : NULL;

      if (clear_color) {
         for (UINT rt = 0; rt < ARRAYSIZE(device->render_targets); ++rt) {
            if (!device->render_targets[rt])
               continue;

            RECT clear_rect;
            D3D9SubResource *sub =
               D3D9GetSubResource(device->render_targets[rt],
                                  device->render_target_subresources[rt]);
            if (!D3D9ClearRectForSubResource(device, sub, rect, &clear_rect))
               continue;

            if (!D3D9ClearColorPipe(device, device->render_targets[rt],
                                    device->render_target_subresources[rt],
                                    &clear_rect, data->FillColor,
                                    /* 写出使能的 BOOL 语义
                                     * 统一走 SrgbWriteEnable；清屏颜色在
                                     * D3D9ClearColorPipe 里自换算，不经
                                     * 帧缓冲的 sRGB 视图格式，无双份换算。 */
                                    d3d10umd_d9state::SrgbWriteEnable(
                                       device->render_states[
                                          D3DDDIRS_SRGBWRITEENABLE])) &&
                SUCCEEDED(first_failure))
               first_failure = E_NOTIMPL;
         }
      }

      if ((clear_depth || clear_stencil) && device->depth_stencil) {
         RECT clear_rect;
         D3D9SubResource *sub = D3D9GetSubResource(device->depth_stencil, 0);
         if (!D3D9ClearRectForSubResource(device, sub, rect, &clear_rect))
            continue;

         if (!D3D9ClearDepthPipe(device, device->depth_stencil, 0,
                                 &clear_rect,
                                 clear_depth, data->FillDepth,
                                 clear_stencil, data->FillStencil) &&
             SUCCEEDED(first_failure))
            first_failure = E_NOTIMPL;
      }
   }

   return D3D9DeviceFailureResult(device, first_failure, "Clear");
}

HRESULT APIENTRY
D3D9DestroyResource(HANDLE hDevice, HANDLE resource)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   D3D9Resource *d3d9_resource = D3D9CastResource(resource);
   D3D9Tracef("DestroyResource resource=%p\n", resource);

   /* 销毁会 flush、回收 pipe 资源与 transfer，与绘制线程共用 pipe，见
    * D3D9Private.h 的 pipe_lock 说明。 */
   D3D9PipeLockGuard pipe_lock(device, "DestroyResource");

   /*
    * 自建分配（挂运行时资源 hResource）的 BO 在最后一次
    * pan_kmod_bo_put 时按 hResource 发 Deallocate2（pan_wddm_kmod 的 bo_free），
    * 而 DestroyResource 返回后运行时就回收运行时资源句柄——先 flush 把批次
    * 交掉，保证最后一次 put 发生在句柄有效期间（口径同 D3D10/11 前端的
    * DestroyResource：共享路径 destroy 前 pipe->flush）。
    */
   if (device && device->pipe && d3d9_resource && d3d9_resource->own_allocation)
      device->pipe->flush(device->pipe, NULL, 0);

   /* 视频格式的解码目标：清掉解码设备里指向它的引用、等视频单元用完、解 32 位
    * 映射，都在交还分配之前（D3D9VideoResource.cpp）。 */
   if (device && d3d9_resource && d3d9_resource->video)
      D3D9VideoResourceDestroy(device, d3d9_resource);

   /* 发不发 pfnDeallocateCb 由 D3D9DeallocateResource 按本项目
    * kmod 的销毁归属规则定（自建分配由 kmod 的 bo_free 代发、打开的归运行时、
    * 其余才发），这里不再按"有没有 gallium 资源"分流。 */
   if (device && d3d9_resource) {
      const HRESULT hr = D3D9DeallocateResource(device, d3d9_resource);
      if (FAILED(hr))
         return hr;
   }

   if (device && device->last_systemmem_texture == d3d9_resource)
      device->last_systemmem_texture = NULL;
   if (device && device->last_systemmem_buffer == d3d9_resource)
      device->last_systemmem_buffer = NULL;
   if (device) {
      for (UINT i = 0; i < ARRAYSIZE(device->render_targets); ++i) {
         if (device->render_targets[i] == resource) {
            device->render_targets[i] = NULL;
            device->render_target_subresources[i] = 0;
         }
      }
      if (device->depth_stencil == resource)
         device->depth_stencil = NULL;
   }
   if (d3d9_resource && d3d9_resource->managed_source_resource &&
       d3d9_resource->managed_source_resource->managed_default_resource ==
       d3d9_resource) {
      d3d9_resource->managed_source_resource->managed_default_resource = NULL;
      if (d3d9_resource->managed_source_resource->
             managed_default_pipe_resource == d3d9_resource->pipe_resource) {
         /* managed SYSTEMMEM 包装保留上传后的默认池资源，供后续绘制复用。
          * 在默认资源的 D3D9 运行时句柄仍有效时释放这份隐藏的 Gallium 引用；
          * 否则分配会活过本次回调，pfnDeallocateCb 会拒绝它最终销毁。 */
         pipe_resource_reference(
            &d3d9_resource->managed_source_resource->
                managed_default_pipe_resource,
            NULL);
      }
   }
   if (d3d9_resource && d3d9_resource->managed_default_resource &&
       d3d9_resource->managed_default_resource->managed_source_resource ==
       d3d9_resource)
      d3d9_resource->managed_default_resource->managed_source_resource = NULL;
   if (d3d9_resource && device && device->pipe) {
      for (UINT i = 0; i < d3d9_resource->surf_count; ++i)
         D3D9ReleaseWorkerBufferUpload(
            device, &d3d9_resource->surfaces[i]);
   }
   D3D9FreeResource(d3d9_resource);
   return S_OK;
}

/* ------------------------------------------------------------------ */
/* 四个可选资源入口                                                     */
/* ------------------------------------------------------------------ */
/* 系统内存上传（UpdateSubresourceUP）、丢弃（Discard）、单色卷积核
 * （SetConvolutionKernelMono）与按位合成（ComposeRects）。判定全部在
 * D3D9ResOpt.h；这里只做 D3DDDI 结构到判定入参的换算、写入与日志。四个入口
 * 都在设备状态门之后；经 pipe 的部分在 pipe_lock 里（D3D9Private.h 的
 * pipe_lock 说明）。
 *
 * 上传的目的分三类（D3D9Resource 的三种存储形态）：
 *   1. 有 gallium 资源（pipe_resource 非空）：缓冲走 buffer_subdata，纹理走
 *      texture_subdata；级与层由 D3D9PipeMipLevel / D3D9PipeLayer 换算（子
 *      资源号是 D3D9 一侧唯一的换算处）。Discard 位在缓冲上升
 *      DISCARD_WHOLE_RESOURCE，NoOverwrite 位升 UNSYNCHRONIZED；纹理上两位
 *      只作提示：这一框本来就要被覆盖，框外的部分照旧保留。
 *   2. 只有 CPU 存储（用户内存资源与纯 CPU 的普通表面，sub->data 非空）：
 *      按目的子资源的行距与层距逐行拷进这块系统内存。
 *   3. 两者都没有：返回 E_NOTIMPL 并写原因。
 *
 * 工作线程上传锁 worker_upload_lock 只护 Unlock 的"锁区快照"上传与
 * worker_upload 这个上传管理器，与这四个入口无关：UpdateSubresourceUP 把
 * 调用方给的系统内存直接交 texture_subdata / buffer_subdata，不经过
 * u_upload_alloc，故只进 pipe_lock。
 */

#if D3D9_UMD_COMPILED_VERSION >= 0x4002
/* 子资源的几何与格式类别（D3D9ResOpt.h 的 UpGeometry）。缓冲的 Width 是
 * 字节数（CreateResource 把 D3DDDI_SURFACEINFO.Width 原样收进 sub->width），
 * 行与层都按 1 算；块压缩按 4x4 的块，unit_bytes 是每块的字节数。 */
static void
D3D9UpGeometryFor(const D3D9Resource *resource, const D3D9SubResource *sub,
                  d3d10umd_d9resopt::UpGeometry *geometry)
{
   memset(geometry, 0, sizeof *geometry);
   geometry->width = sub->width;
   geometry->height = sub->height;
   geometry->depth = sub->depth;
   geometry->unit_bytes = D3D9FormatBytesPerPixel(resource->format);

   if (resource->flags.VertexBuffer || resource->flags.IndexBuffer ||
       (resource->pipe_resource &&
        resource->pipe_resource->target == PIPE_BUFFER)) {
      geometry->kind = d3d10umd_d9resopt::UP_FORMAT_BUFFER;
      geometry->height = 1;
      geometry->depth = 1;
      geometry->unit_bytes = 1;
      return;
   }

   if (D3D9FormatIsBlockCompressed(resource->format)) {
      geometry->kind = d3d10umd_d9resopt::UP_FORMAT_BLOCK;
      geometry->unit_bytes = D3D9FormatBlockSize(resource->format);
      return;
   }

   geometry->kind = d3d10umd_d9resopt::UP_FORMAT_REGULAR;
}

/* 把判定过的框写进只有 CPU 存储的子资源。目的的行距与层距用子资源自己的
 * （创建时按格式与 4 字节对齐算好），源按入口给的行距与层距逐行读。块压缩的
 * 框已由 UpdateUpPlan 核过块对齐，行字节数与行数按块取（与
 * D3D9TextureSubdata 同一口径）。缓冲只有字节偏移，帧的 left/right 是字节
 * 位置，不按格式换算。 */
static void
D3D9UpCopyToCpu(const D3D9Resource *resource, D3D9SubResource *sub,
                const d3d10umd_d9resopt::UpPlan &plan,
                bool is_buffer, const void *sysmem, unsigned row_pitch,
                unsigned depth_pitch)
{
   if (is_buffer) {
      const unsigned left = plan.dst.left;
      const unsigned bytes = plan.dst.right - left;

      if (bytes)
         memcpy(sub->data + left, sysmem, bytes);
      return;
   }

   const bool block = D3D9FormatIsBlockCompressed(resource->format);
   const unsigned block_edge = block ? d3d10umd_d9resopt::UP_BLOCK_EDGE : 1u;
   const unsigned unit_bytes = block ? D3D9FormatBlockSize(resource->format)
                                     : D3D9FormatBytesPerPixel(resource->format);
   const unsigned left = plan.dst.left;
   const unsigned top = plan.dst.top;
   const unsigned width = plan.dst.right - left;
   const unsigned height = plan.dst.bottom - top;
   const unsigned layers = plan.dst.back - plan.dst.front;
   const unsigned row_bytes = D3D9FormatRowPitch(resource->format, width);
   const unsigned rows = D3D9FormatRowCount(resource->format, height);
   const unsigned dst_x_bytes = (left / block_edge) * unit_bytes;
   const uint8_t *src = (const uint8_t *)sysmem;

   for (unsigned z = 0; z < layers; ++z) {
      uint8_t *dst_layer = sub->data +
         (size_t)(plan.dst.front + z) * sub->slice_pitch +
         (size_t)(top / block_edge) * sub->pitch + dst_x_bytes;
      const uint8_t *src_layer = src + (size_t)z * depth_pitch;

      for (unsigned y = 0; y < rows; ++y)
         memcpy(dst_layer + (size_t)y * sub->pitch,
                src_layer + (size_t)y * row_pitch, row_bytes);
   }
}

/* 系统内存上传（D3DDDIARG_UPDATESUBRESOURCEUP）。判定次序：资源句柄、
 * 子资源号、目的框（次序、范围、块对齐，由 UpdateUpPlan 判）、源指针、
 * 目的存储。每条拒绝写资源句柄、子资源号、框、行距与标志原值，同一原因只
 * 写第一次。 */
HRESULT APIENTRY
D3D9UpdateSubresourceUP(HANDLE hDevice,
                        const D3DDDIARG_UPDATESUBRESOURCEUP *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   static d3d10umd_d9lock::RejectSlot missing_arg, bad_resource, bad_sub,
      no_sysmem, no_destination, no_write;
   static d3d10umd_d9lock::RejectSlot
      reject_logs[d3d10umd_d9resopt::UP_BLOCK_ALIGN + 1];
   static unsigned done_log = 0;

   D3D9Tracef("UpdateSubresourceUP data=%p resource=%p sub=%u box_valid=%u "
              "box=%u,%u-%u,%u front=%u back=%u sysmem=%p row_pitch=%u "
              "depth_pitch=%u flags=0x%08x\n",
              (const void *)data, data ? data->hResource : NULL,
              data ? data->SubResourceIndex : 0,
              data ? (unsigned)data->Flags.BoxValid : 0,
              data ? data->DstBox.Left : 0, data ? data->DstBox.Top : 0,
              data ? data->DstBox.Right : 0, data ? data->DstBox.Bottom : 0,
              data ? data->DstBox.Front : 0, data ? data->DstBox.Back : 0,
              data ? data->pSysMemUP : NULL, data ? data->RowPitch : 0,
              data ? data->DepthPitch : 0, data ? data->Flags.Value : 0);

   if (!device || !data) {
      if (d3d10umd_d9lock::RejectHit(&missing_arg)) {
         D3D9Warnf("UpdateSubresourceUP rejected owner=d3d9 "
                   "reason=missing-argument device=%p data=%p -> E_INVALIDARG "
                   "(miss #%u)\n", hDevice, (const void *)data,
                   missing_arg.count);
      }
      return E_INVALIDARG;
   }

   /* 上传写 gallium 资源或系统内存，与绘制线程共用 pipe。 */
   D3D9PipeLockGuard pipe_lock(device, "UpdateSubresourceUP");
   D3D9_STATE_GATE(device, "UpdateSubresourceUP");

   /* D3D9 的资源句柄就是资源对象指针，驱动没有另一张"设备→资源"表（与
    * Present、Lock 一族同一做法）。 */
   D3D9Resource *resource =
      data->hResource ? D3D9CastResource(data->hResource) : NULL;
   if (!resource) {
      if (d3d10umd_d9lock::RejectHit(&bad_resource)) {
         D3D9Warnf("UpdateSubresourceUP rejected owner=d3d9 "
                   "reason=resource-not-known resource=%p sub=%u "
                   "box_valid=%u box=%u,%u-%u,%u front=%u back=%u "
                   "row_pitch=%u depth_pitch=%u flags=0x%08x -> "
                   "E_INVALIDARG (miss #%u)\n",
                   data->hResource, data->SubResourceIndex,
                   (unsigned)data->Flags.BoxValid, data->DstBox.Left,
                   data->DstBox.Top, data->DstBox.Right, data->DstBox.Bottom,
                   data->DstBox.Front, data->DstBox.Back, data->RowPitch,
                   data->DepthPitch, data->Flags.Value, bad_resource.count);
      }
      return E_INVALIDARG;
   }

   if (data->SubResourceIndex >= resource->surf_count ||
       !resource->surfaces) {
      if (d3d10umd_d9lock::RejectHit(&bad_sub)) {
         D3D9Warnf("UpdateSubresourceUP rejected owner=d3d9 "
                   "reason=subresource-out-of-range resource=%p sub=%u "
                   "sub_count=%u format=%u box_valid=%u box=%u,%u-%u,%u "
                   "front=%u back=%u row_pitch=%u depth_pitch=%u "
                   "flags=0x%08x -> E_INVALIDARG (miss #%u)\n",
                   data->hResource, data->SubResourceIndex,
                   resource->surf_count, (unsigned)resource->format,
                   (unsigned)data->Flags.BoxValid, data->DstBox.Left,
                   data->DstBox.Top, data->DstBox.Right, data->DstBox.Bottom,
                   data->DstBox.Front, data->DstBox.Back, data->RowPitch,
                   data->DepthPitch, data->Flags.Value, bad_sub.count);
      }
      return E_INVALIDARG;
   }

   D3D9SubResource *sub = &resource->surfaces[data->SubResourceIndex];
   d3d10umd_d9resopt::UpGeometry geometry;

   D3D9UpGeometryFor(resource, sub, &geometry);

   /* 运行时对单层二维纹理的 DepthPitch 可能给 0，对纹理的 RowPitch 必须给；
    * 给 0 时按格式算，避免判定与写入各拿一个 0。缓冲不用行距。 */
   const bool is_buffer =
      geometry.kind == d3d10umd_d9resopt::UP_FORMAT_BUFFER;
   const unsigned row_pitch = is_buffer ? 0 :
      (data->RowPitch ? data->RowPitch
                      : D3D9FormatRowPitch(resource->format, geometry.width));
   const unsigned depth_pitch = is_buffer ? 0 :
      (data->DepthPitch ? data->DepthPitch
                        : (unsigned)((uint64_t)row_pitch *
                                     D3D9FormatRowCount(resource->format,
                                                        geometry.height)));

   d3d10umd_d9resopt::UpBox box = {};
   box.left = data->Flags.BoxValid ? data->DstBox.Left : 0;
   box.top = data->Flags.BoxValid ? data->DstBox.Top : 0;
   box.front = data->Flags.BoxValid ? data->DstBox.Front : 0;
   box.right = data->Flags.BoxValid ? data->DstBox.Right : 0;
   box.bottom = data->Flags.BoxValid ? data->DstBox.Bottom : 0;
   box.back = data->Flags.BoxValid ? data->DstBox.Back : 0;

   const d3d10umd_d9resopt::UpPlan plan =
      d3d10umd_d9resopt::UpdateUpPlan(geometry, data->Flags.BoxValid != 0, box,
                                      row_pitch, depth_pitch);
   if (plan.reject != d3d10umd_d9resopt::UP_OK) {
      if (d3d10umd_d9lock::RejectHit(&reject_logs[plan.reject])) {
         D3D9Warnf("UpdateSubresourceUP rejected owner=d3d9 reason=%s "
                   "resource=%p sub=%u sub_count=%u format=%u size=%ux%ux%u "
                   "box_valid=%u box=%u,%u-%u,%u front=%u back=%u row_pitch=%u "
                   "depth_pitch=%u flags=0x%08x -> E_INVALIDARG (miss #%u)\n",
                   d3d10umd_d9resopt::UpRejectName(plan.reject), data->hResource,
                   data->SubResourceIndex, resource->surf_count,
                   (unsigned)resource->format, geometry.width, geometry.height,
                   geometry.depth, (unsigned)data->Flags.BoxValid,
                   data->DstBox.Left, data->DstBox.Top, data->DstBox.Right,
                   data->DstBox.Bottom, data->DstBox.Front, data->DstBox.Back,
                   data->RowPitch, data->DepthPitch, data->Flags.Value,
                   reject_logs[plan.reject].count);
      }
      return E_INVALIDARG;
   }

   if (!data->pSysMemUP) {
      if (d3d10umd_d9lock::RejectHit(&no_sysmem)) {
         D3D9Warnf("UpdateSubresourceUP rejected owner=d3d9 "
                   "reason=source-memory-is-NULL resource=%p sub=%u "
                   "box=%u,%u-%u,%u front=%u back=%u row_pitch=%u "
                   "depth_pitch=%u flags=0x%08x -> E_INVALIDARG (miss #%u)\n",
                   data->hResource, data->SubResourceIndex, plan.dst.left,
                   plan.dst.top, plan.dst.right, plan.dst.bottom, plan.dst.front,
                   plan.dst.back, data->RowPitch, data->DepthPitch,
                   data->Flags.Value, no_sysmem.count);
      }
      return E_INVALIDARG;
   }

   if (resource->pipe_resource) {
      if (is_buffer) {
         unsigned usage = PIPE_MAP_WRITE;

         if (!device->pipe || !device->pipe->buffer_subdata) {
            if (d3d10umd_d9lock::RejectHit(&no_write)) {
               D3D9Warnf("UpdateSubresourceUP unsupported owner=d3d9 "
                         "reason=no-buffer_subdata resource=%p sub=%u "
                         "offset=%u size=%u flags=0x%08x -> E_NOTIMPL "
                         "(miss #%u)\n",
                         data->hResource, data->SubResourceIndex, plan.dst.left,
                         plan.dst.right - plan.dst.left, data->Flags.Value,
                         no_write.count);
            }
            return E_NOTIMPL;
         }

         /* 缓冲的 Discard 是"整段旧内容不要了"，NoOverwrite 是"这次写不与
          * 先前的写重叠"，两者都只是性能提示（D3D9ResOpt.h 的 COPY_*）。 */
         if (data->Flags.Discard)
            usage |= PIPE_MAP_DISCARD_WHOLE_RESOURCE;
         else
            usage |= PIPE_MAP_DISCARD_RANGE;
         if (data->Flags.NoOverwrite)
            usage |= PIPE_MAP_UNSYNCHRONIZED;

         device->pipe->buffer_subdata(device->pipe, resource->pipe_resource,
                                      usage, plan.dst.left,
                                      plan.dst.right - plan.dst.left,
                                      data->pSysMemUP);
      } else {
         struct pipe_box pipe_box;

         memset(&pipe_box, 0, sizeof pipe_box);
         pipe_box.x = (int)plan.dst.left;
         pipe_box.y = (int)plan.dst.top;
         pipe_box.z = (int)(D3D9PipeLayer(resource, data->SubResourceIndex) +
                            plan.dst.front);
         pipe_box.width = (int)(plan.dst.right - plan.dst.left);
         pipe_box.height = (int)(plan.dst.bottom - plan.dst.top);
         pipe_box.depth = (int)(plan.dst.back - plan.dst.front);

         /* 纹理的 Discard / NoOverwrite 两位只作提示，统一按 DISCARD_RANGE
          * 写（与 D3D11 一侧的 ResourceUpdateSubResourceUP 同一口径）。 */
         if (!D3D9TextureSubdata(device, resource, data->SubResourceIndex,
                                 PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE,
                                 &pipe_box, data->pSysMemUP, row_pitch,
                                 depth_pitch)) {
            if (d3d10umd_d9lock::RejectHit(&no_write)) {
               D3D9Warnf("UpdateSubresourceUP unsupported owner=d3d9 "
                         "reason=texture-subdata-refused resource=%p sub=%u "
                         "box=%d,%d,%d %dx%dx%d row_pitch=%u depth_pitch=%u "
                         "flags=0x%08x -> E_NOTIMPL (miss #%u)\n",
                         data->hResource, data->SubResourceIndex, pipe_box.x,
                         pipe_box.y, pipe_box.z, pipe_box.width,
                         pipe_box.height, pipe_box.depth, row_pitch,
                         depth_pitch, data->Flags.Value, no_write.count);
            }
            return E_NOTIMPL;
         }
      }
   } else if (sub->data) {
      D3D9UpCopyToCpu(resource, sub, plan, is_buffer, data->pSysMemUP,
                      row_pitch, depth_pitch);
   } else {
      if (d3d10umd_d9lock::RejectHit(&no_destination)) {
         D3D9Warnf("UpdateSubresourceUP unsupported owner=d3d9 "
                   "reason=no-destination-storage resource=%p sub=%u "
                   "format=%u pool=%u flags=0x%08x user_memory=%u -> E_NOTIMPL "
                   "(miss #%u)\n",
                   data->hResource, data->SubResourceIndex,
                   (unsigned)resource->format, (unsigned)resource->pool,
                   resource->flags.Value, resource->user_memory ? 1u : 0u,
                   no_destination.count);
      }
      return E_NOTIMPL;
   }

   /* 内容已写进 pipe 或系统内存，子资源不再有"CPU 侧比 GPU 新"的数据。 */
   sub->cpu_dirty = false;
   D3D9MarkAutogenMipmapsDirty(resource, data->SubResourceIndex);

   if (d3d10umd_log_slot(&done_log)) {
      DebugPrintf("D3D9 UpdateSubresourceUP #%u: resource=%p sub=%u "
                  "destination=%s box=%u,%u-%u,%u front=%u back=%u "
                  "src_bytes=%llu row_pitch=%u depth_pitch=%u flags=0x%08x\n",
                  done_log,
                  data->hResource, data->SubResourceIndex,
                  resource->pipe_resource ?
                     (is_buffer ? "buffer_subdata" : "texture_subdata")
                     : "system-memory",
                  plan.dst.left, plan.dst.top, plan.dst.right, plan.dst.bottom,
                  plan.dst.front, plan.dst.back,
                  (unsigned long long)plan.src_bytes, row_pitch, depth_pitch,
                  data->Flags.Value);
   }
   return S_OK;
}
#endif

#if D3D9_UMD_COMPILED_VERSION >= 0x3004
/* 丢弃（D3DDDIARG_DISCARD）。丢弃是提示：被丢的内容本来就读不得，留着不清
 * 也满足规格（D3D11 一侧的 Discard11_1 同一口径）。收下不做、返回 S_OK，限频写
 * 一行；只有句柄为空或子资源范围越界按参数无效拒绝并写原因。 */
HRESULT APIENTRY
D3D9Discard(HANDLE hDevice, const D3DDDIARG_DISCARD *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   static d3d10umd_d9lock::RejectSlot missing_arg, bad_resource, bad_range;
   static unsigned line_log = 0;

   D3D9Tracef("Discard data=%p resource=%p first=%u count=%u rects=%u "
              "pRects=%p\n",
              (const void *)data, data ? data->hResource : NULL,
              data ? data->FirstSubResource : 0,
              data ? data->NumSubResources : 0, data ? data->NumRects : 0,
              data ? (const void *)data->pRects : NULL);

   if (!device || !data) {
      if (d3d10umd_d9lock::RejectHit(&missing_arg)) {
         D3D9Warnf("Discard rejected owner=d3d9 reason=missing-argument "
                   "device=%p data=%p -> E_INVALIDARG (miss #%u)\n",
                   hDevice, (const void *)data, missing_arg.count);
      }
      return E_INVALIDARG;
   }

   D3D9_STATE_GATE(device, "Discard");

   D3D9Resource *resource =
      data->hResource ? D3D9CastResource(data->hResource) : NULL;
   if (!resource) {
      if (d3d10umd_d9lock::RejectHit(&bad_resource)) {
         D3D9Warnf("Discard rejected owner=d3d9 reason=resource-not-known "
                   "resource=%p first=%u count=%u -> E_INVALIDARG (miss #%u)\n",
                   data->hResource, data->FirstSubResource,
                   data->NumSubResources, bad_resource.count);
      }
      return E_INVALIDARG;
   }

   if (!d3d10umd_d9resopt::DiscardRangeOk(data->FirstSubResource,
                                        data->NumSubResources,
                                        resource->surf_count)) {
      if (d3d10umd_d9lock::RejectHit(&bad_range)) {
         D3D9Warnf("Discard rejected owner=d3d9 reason=subresource-range "
                   "resource=%p first=%u count=%u sub_count=%u format=%u "
                   "pool=%u -> E_INVALIDARG (miss #%u)\n",
                   data->hResource, data->FirstSubResource,
                   data->NumSubResources, resource->surf_count,
                   (unsigned)resource->format, (unsigned)resource->pool,
                   bad_range.count);
      }
      return E_INVALIDARG;
   }

   if (d3d10umd_log_slot(&line_log)) {
      DebugPrintf("D3D9 discard: resource=%p first=%u count=%u sub_count=%u "
                  "rects=%u pool=%u -> S_OK (contents are undefined until "
                  "written again, nothing has to be cleared)\n",
                  data->hResource, data->FirstSubResource, data->NumSubResources,
                  resource->surf_count, data->NumRects,
                  (unsigned)resource->pool);
   }
   return S_OK;
}
#endif

/* 单色卷积核（D3DDDIARG_SETCONVOLUTIONKERNELMONO，D3D9Ex 的
 * SetConvolutionMonoKernel）。宽高在 1～7 时记进设备对象、返回 S_OK：卷积核是
 * 像素状态的一部分（状态块里带着它，运行时应用状态块时会重送），回失败会留
 * 成设备错误。能力位没有报 D3DPTFILTERCAPS_CONVOLUTIONMONO，采样不使用它。 */
HRESULT APIENTRY
D3D9SetConvolutionKernelMono(
   HANDLE hDevice, const D3DDDIARG_SETCONVOLUTIONKERNELMONO *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   static d3d10umd_d9lock::RejectSlot missing_arg, bad_size;
   static unsigned line_log = 0;

   D3D9Tracef("SetConvolutionKernelMono data=%p width=%u height=%u "
              "row=%p col=%p\n",
              (const void *)data, data ? data->Width : 0,
              data ? data->Height : 0,
              data ? (const void *)data->pKernelRow : NULL,
              data ? (const void *)data->pKernelCol : NULL);

   if (!device || !data) {
      if (d3d10umd_d9lock::RejectHit(&missing_arg)) {
         D3D9Warnf("SetConvolutionKernelMono rejected owner=d3d9 "
                   "reason=missing-argument device=%p data=%p -> E_INVALIDARG "
                   "(miss #%u)\n", hDevice, (const void *)data,
                   missing_arg.count);
      }
      return E_INVALIDARG;
   }

   D3D9_STATE_GATE(device, "SetConvolutionKernelMono");

   if (!d3d10umd_d9resopt::ConvKernelOk(data->Width, data->Height)) {
      if (d3d10umd_d9lock::RejectHit(&bad_size)) {
         D3D9Warnf("SetConvolutionKernelMono rejected owner=d3d9 "
                   "reason=kernel-size width=%u height=%u valid=%u..%u -> "
                   "E_INVALIDARG (miss #%u)\n",
                   data->Width, data->Height,
                   (unsigned)d3d10umd_d9resopt::CONV_KERNEL_MIN,
                   (unsigned)d3d10umd_d9resopt::CONV_KERNEL_MAX, bad_size.count);
      }
      return E_INVALIDARG;
   }

   device->conv_kernel_width = data->Width;
   device->conv_kernel_height = data->Height;

   if (d3d10umd_log_slot(&line_log)) {
      DebugPrintf("D3D9 convolution kernel mono: width=%u height=%u "
                  "row_weights=%s col_weights=%s stored=%ux%u reason=the "
                  "D3DPTFILTERCAPS_CONVOLUTIONMONO capability bit is not "
                  "reported, the sampler does not apply this kernel -> S_OK\n",
                  data->Width, data->Height,
                  data->pKernelRow ? "given" : "NULL",
                  data->pKernelCol ? "given" : "NULL",
                  device->conv_kernel_width, device->conv_kernel_height);
   }
   return S_OK;
}

/* 按位合成（D3DDDIARG_COMPOSERECTS，D3D9Ex 的 ComposeRects）。参数由
 * ComposeRectsArgsOk 判：不合按字段写原因返回 E_INVALIDARG；全部合格时写一行
 * （两个资源的格式与池、矩形数、操作、偏移），返回 E_NOTIMPL——源与目的一定是
 * D3DFMT_A1，本驱动的格式表不报它，一位合成没有实现。
 *
 * 与运行时回给应用的那一层区别：NVIDIA 的原生 D3D9 驱动不报 A1 与单色卷积，
 * CheckDeviceFormat / CreateTexture(A1) 与 SetConvolutionMonoKernel 在应用层
 * 各自回失败码；本驱动不报同样的能力位，应用在 API 层得到同样的"不支持"。
 * DDI 层收不到的输入（运行时只在能力位报了以后才送 A1 的合成）不会到这里；
 * 到了就按上面的口径回答。 */
HRESULT APIENTRY
D3D9ComposeRects(HANDLE hDevice, const D3DDDIARG_COMPOSERECTS *data)
{
   D3D9Device *device = (D3D9Device *)hDevice;
   static d3d10umd_d9lock::RejectSlot missing_arg;
   static d3d10umd_d9lock::RejectSlot field_logs[6];
   static d3d10umd_d9lock::RejectSlot not_implemented;

   D3D9Tracef("ComposeRects data=%p src=%p/%u dst=%p/%u num_rects=%u "
              "operation=%d offset=%d,%d\n",
              (const void *)data, data ? data->hSrcResource : NULL,
              data ? data->SrcSubResourceIndex : 0,
              data ? data->hDstResource : NULL,
              data ? data->DstSubResourceIndex : 0,
              data ? data->NumRects : 0, data ? (int)data->Operation : 0,
              data ? data->XOffset : 0, data ? data->YOffset : 0);

   if (!device || !data) {
      if (d3d10umd_d9lock::RejectHit(&missing_arg)) {
         D3D9Warnf("ComposeRects rejected owner=d3d9 reason=missing-argument "
                   "device=%p data=%p -> E_INVALIDARG (miss #%u)\n",
                   hDevice, (const void *)data, missing_arg.count);
      }
      return E_INVALIDARG;
   }

   D3D9_STATE_GATE(device, "ComposeRects");

   d3d10umd_d9resopt::ComposeRectsArgs args;

   args.src_resource = data->hSrcResource;
   args.dst_resource = data->hDstResource;
   args.num_rects = data->NumRects;
   args.operation = (unsigned)data->Operation;

   const char *field = d3d10umd_d9resopt::ComposeRectsArgsOk(args);
   if (field) {
      static const char *const names[] = {
         "source-resource", "destination-resource", "same-resource",
         "rect-count", "operation",
      };
      unsigned slot = ARRAYSIZE(names);

      for (unsigned i = 0; i < (unsigned)ARRAYSIZE(names); ++i) {
         if (strcmp(field, names[i]) == 0) {
            slot = i;
            break;
         }
      }

      if (d3d10umd_d9lock::RejectHit(&field_logs[slot])) {
         D3D9Warnf("ComposeRects rejected owner=d3d9 field=%s "
                   "hSrcResource=%p SrcSubResourceIndex=%u hDstResource=%p "
                   "DstSubResourceIndex=%u NumRects=%u Operation=%d "
                   "XOffset=%d YOffset=%d -> E_INVALIDARG (miss #%u)\n",
                   field, data->hSrcResource, data->SrcSubResourceIndex,
                   data->hDstResource, data->DstSubResourceIndex,
                   data->NumRects, (int)data->Operation, data->XOffset,
                   data->YOffset, field_logs[slot].count);
      }
      return E_INVALIDARG;
   }

   if (d3d10umd_d9lock::RejectHit(&not_implemented)) {
      const D3D9Resource *src = D3D9CastResource(data->hSrcResource);
      const D3D9Resource *dst = D3D9CastResource(data->hDstResource);

      D3D9Warnf("ComposeRects unsupported owner=d3d9 src=%p format=%u "
                "pool=%u sub=%u dst=%p format=%u pool=%u sub=%u rects=%u "
                "operation=%u offset=%d,%d reason=D3DFMT_A1 is not reported, "
                "one-bit composition is not implemented -> E_NOTIMPL "
                "(miss #%u)\n",
                data->hSrcResource, (unsigned)src->format,
                (unsigned)src->pool, data->SrcSubResourceIndex,
                data->hDstResource, (unsigned)dst->format,
                (unsigned)dst->pool, data->DstSubResourceIndex,
                data->NumRects, (unsigned)data->Operation, data->XOffset,
                data->YOffset, not_implemented.count);
   }
   return E_NOTIMPL;
}
