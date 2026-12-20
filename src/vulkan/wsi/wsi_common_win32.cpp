/*
 * Copyright © 2015 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "util/cnd_monotonic.h"
#include "util/os_time.h"
#include "util/timespec.h"
#include "util/u_atomic.h"
#include "util/u_thread.h"
#include "vk_format.h"
#include "vk_device.h"
#include "vk_instance.h"
#include "vk_physical_device.h"
#include "vk_util.h"
#include "wsi_common_entrypoints.h"
#include "wsi_common_private.h"
#include "wsi_common_win32_color.h"
/* 呈现标识与等待的纯判定：呈现环、延迟记账、一轮判定、截止时刻。 */
#include "wsi_common_win32_pwait.h"
/* 全屏独占的纯判定：能力、选链、取得与放掉的结果、呈现前的判定、接管。 */
#include "wsi_common_win32_fse.h"

#define D3D12_IGNORE_SDK_LAYERS
#include <dxgi1_4.h>
/* 显示器的 HDR 状态按 IDXGIOutput6::GetDesc1 的 ColorSpace 判定 */
#include <dxgi1_6.h>
/* rk3588gpu-win：硬件呈现的 D3D11 设备、共享纹理与拷贝。不链 d3d11.lib，
 * 入口用 LoadLibrary 取（见 wsi_win32_create_d3d11_device）。 */
#include <d3d11.h>
/* ID3D11Multithread：全屏独占链的私有即时上下文打开 SetMultithreadProtected */
#include <d3d11_4.h>
#include <directx/d3d12.h>
#include <dxguids/dxguids.h>

#include <dcomp.h>

/* 格式表在 wsi_common_win32_color.h 里用整数写 DXGI 的格式与色彩空间，那个头不
 * 引 Windows 头。这里的断言把那几个数值与 SDK 常量绑在一起：SDK 改了数值时在
 * 编译期失败，而不是把错的值交给 DXGI。 */
static_assert(DXGI_FORMAT_B8G8R8A8_UNORM == 87,
              "the color table writes 87 for B8G8R8A8_UNORM");
static_assert(DXGI_FORMAT_R10G10B10A2_UNORM == 24,
              "the color table writes 24 for R10G10B10A2_UNORM");
static_assert(DXGI_FORMAT_R16G16B16A16_FLOAT == 10,
              "the color table writes 10 for R16G16B16A16_FLOAT");
static_assert(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 == 0,
              "the color table writes 0 for RGB_FULL_G22_NONE_P709");
static_assert(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 == 1,
              "the color table writes 1 for RGB_FULL_G10_NONE_P709");
static_assert(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 == 12,
              "the color table writes 12 for RGB_FULL_G2084_NONE_P2020");
/* 显示器名按 uint16_t 存进去重表：WCHAR 必须是 16 位，长度与 DeviceName 相同 */
static_assert(sizeof(WCHAR) == sizeof(uint16_t),
              "the output name is stored as uint16_t");
static_assert(sizeof(((DXGI_OUTPUT_DESC1 *)0)->DeviceName) ==
                 WSI_WIN32_OUTPUT_NAME_LEN * sizeof(uint16_t),
              "WSI_WIN32_OUTPUT_NAME_LEN matches DXGI_OUTPUT_DESC1.DeviceName");

/* 等拷贝完成的判定按 WaitForSingleObject 的返回值取表（wsi_common.h 的
 * WSI_WIN32_COPY_WAIT_WAIT_*，那个头不引 Windows 头），数值与 SDK 绑定：SDK 改
 * 了数值时在编译期失败，而不是把错的值交进判定表。 */
static_assert(WAIT_OBJECT_0 == WSI_WIN32_COPY_WAIT_WAIT_OBJECT_0,
              "the wait table writes 0 for WAIT_OBJECT_0");
static_assert(WAIT_TIMEOUT == WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT,
              "the wait table writes 0x102 for WAIT_TIMEOUT");
static_assert(WAIT_FAILED == WSI_WIN32_COPY_WAIT_WAIT_FAILED,
              "the wait table writes 0xffffffff for WAIT_FAILED");

/* 本地的元数据结构照 DXGI_HDR_METADATA_HDR10 的字段排列，换算函数只填本地结构，
 * 交给 DXGI 之前逐字段抄过去。逐项核对偏移，SDK 改了排列时编译期失败。 */
static_assert(sizeof(struct wsi_win32_hdr10_metadata) ==
              sizeof(DXGI_HDR_METADATA_HDR10),
              "the local HDR10 metadata must have the SDK size");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, red_primary) ==
              offsetof(DXGI_HDR_METADATA_HDR10, RedPrimary),
              "the local HDR10 red primary must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, green_primary) ==
              offsetof(DXGI_HDR_METADATA_HDR10, GreenPrimary),
              "the local HDR10 green primary must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, blue_primary) ==
              offsetof(DXGI_HDR_METADATA_HDR10, BluePrimary),
              "the local HDR10 blue primary must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, white_point) ==
              offsetof(DXGI_HDR_METADATA_HDR10, WhitePoint),
              "the local HDR10 white point must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, max_mastering_luminance) ==
              offsetof(DXGI_HDR_METADATA_HDR10, MaxMasteringLuminance),
              "the local HDR10 max mastering luminance must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, min_mastering_luminance) ==
              offsetof(DXGI_HDR_METADATA_HDR10, MinMasteringLuminance),
              "the local HDR10 min mastering luminance must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, max_content_light_level) ==
              offsetof(DXGI_HDR_METADATA_HDR10, MaxContentLightLevel),
              "the local HDR10 max content light level must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata,
                       max_frame_average_light_level) ==
              offsetof(DXGI_HDR_METADATA_HDR10, MaxFrameAverageLightLevel),
              "the local HDR10 max frame average light level must be at the SDK "
              "offset");

#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wint-to-pointer-cast"      // warning: cast to pointer from integer of different size
#endif

/* 一份 D3D11 设备与它的即时上下文，以及串行化即时上下文调用的锁。
 *
 * 即时上下文不能被多个线程同时调用，而它由多条交换链共用：多个窗口在不同线程
 * 上同时呈现或取图像时会并发调用。凡是会用到即时上下文的调用都在这把锁里做，
 * 包括 CopyResource、End、GetData、Present1（DXGI 在其中刷新即时上下文），以及
 * 建、放合成交换链与交换链图像的 D3D11 对象。持锁只覆盖单次调用，不在锁里等
 * 拷贝完成；ID3D11Device 的方法可以多线程调用，不取这把锁。
 *
 * refs 是原子引用计数：设备级那一份由 wsi 持有一份、每条链各持一份，归零的那
 * 一次才放上下文、设备、销毁锁并释放本结构。protected_mt 为真表示建设备时打开
 * 了 ID3D11Multithread::SetMultithreadProtected，即时上下文自己串行化，调用与
 * 放对象都不取这把锁（全屏独占链换上的私有上下文是这种）。 */
struct wsi_win32_d3d11_ctx {
   ID3D11Device        *device;
   ID3D11DeviceContext *context;
   /* rk3588gpu-win：等拷贝完成用的栅栏，全链共用一份——Signal 在共用即时上下文
    * 上提交，逐次加一的值记在 fence_value（只在即时上下文的锁里读写）。设备不认
    * 这两档接口（Windows 10 1809 以前）或建不出 fence 时都为空，那时等拷贝退回
    * 逐个事件查询加轮询。 */
   ID3D11Device5        *device5;
   ID3D11DeviceContext4 *context4;
   ID3D11Fence          *fence;
   uint64_t              fence_value;
   mtx_t                mutex;
   uint32_t             refs;
   bool                 protected_mt;
   /* 归零时用来放掉本结构本身 */
   const VkAllocationCallbacks *alloc;
};

struct wsi_win32;

/* 加一份引用并返回同一个指针，便于在赋值与参数里直接用。 */
static struct wsi_win32_d3d11_ctx *
wsi_win32_ctx_ref(struct wsi_win32_d3d11_ctx *ctx)
{
   if (ctx)
      p_atomic_inc(&ctx->refs);

   return ctx;
}

/* 放一份引用。只有归零的那一次放上下文、设备、销毁锁与结构本身。
 * 栅栏与两档接口也在这一排放：规范保证销毁交换链时没有线程在等待入口里，归零
 * 时等拷贝的线程也都已经离开。 */
static void
wsi_win32_ctx_unref(struct wsi_win32_d3d11_ctx *ctx)
{
   if (ctx == NULL || !p_atomic_dec_zero(&ctx->refs))
      return;

   if (ctx->fence)
      ctx->fence->Release();
   if (ctx->context4)
      ctx->context4->Release();
   if (ctx->device5)
      ctx->device5->Release();
   if (ctx->context)
      ctx->context->Release();
   if (ctx->device)
      ctx->device->Release();

   mtx_destroy(&ctx->mutex);
   vk_free(ctx->alloc, ctx);
}

/* 即时上下文的锁。protected_mt 为真时即时上下文自己串行化，调用与放对象都不取
 * 锁；本文件目前建的上下文都是假的，全部走加锁这条路。 */
static void
wsi_win32_ctx_lock(struct wsi_win32_d3d11_ctx *ctx)
{
   if (!ctx->protected_mt)
      mtx_lock(&ctx->mutex);
}

static void
wsi_win32_ctx_unlock(struct wsi_win32_d3d11_ctx *ctx)
{
   if (!ctx->protected_mt)
      mtx_unlock(&ctx->mutex);
}

struct wsi_win32 {
   struct wsi_interface                     base;

   struct wsi_device *wsi;

   const VkAllocationCallbacks *alloc;
   VkPhysicalDevice physical_device;
   struct {
      IDXGIFactory4 *factory;
      IDCompositionDevice *dcomp;
   } dxgi;
   /* rk3588gpu-win：硬件呈现。设备在物理设备的适配器
    * LUID 上建，交换链图像是导入的共享纹理，画面经 DComp 目标交给 dwm。
    * ctx 是设备级的即时上下文，全部交换链共用；每条链建链时加一份引用、销毁时
    * 放掉。全屏独占链换用各自私有的那一份。 */
   struct {
      struct wsi_win32_d3d11_ctx *ctx;
      struct wsi_win32_present_steps steps;
      struct wsi_win32_present_route route;
      int32_t session_id;
      bool luid_valid;
   } d3d11;
   /* 设备级建立推迟到第一次建链：驱动在 wsi_device_init 返回后才挂导入回调。
    * 几个线程可能同时建链，用锁保证只建一次；inited 置真后 dxgi 与 d3d11 两段
    * 不再改，读它们不用锁。 */
   mtx_t present_mutex;
   bool present_inited;
   /* 格式查询用的 DXGI 工厂与它的锁。只用来枚举显示器、读 HDR 状态，与
    * dxgi.factory 分开：查询早于设备级建立，dozen 的 D3D12 路径也不用它。
    * 第一次查询时建；IsCurrent 为假说明显示拓扑变过，放掉重建。 */
   IDXGIFactory1 *color_factory;
   mtx_t color_mutex;
   /* 判为 SDR 时写过原因行的“显示器名、ColorSpace、BitsPerColor”各组，在
    * color_mutex 内读写 */
   struct wsi_win32_output_notes sdr_notes;
};

/* MESA_VK_WSI_DEBUG=t450 记录的段：硬件呈现的一帧（wsi_win32_queue_present_d3d11）
 * 按调用拆开，每段一份直方图（wsi_common.h 的 wsi_win32_t450_hist）。名字同时是
 * 输出行里的字段值（X-T450 pres=<名字> …），改动要连判据一起改。
 *
 * - total：整个 wsi_win32_queue_present_d3d11（不含 wsi_common.c 的节流等待与
 *   信号量处理，那部分由探针的 present 段减它得出）；
 * - waitfence：等这张图像的 Vulkan 栅栏（应用这一帧的渲染提交完成）；
 * - copywait：等上一次 CopyResource 读完这张纹理；
 * - getbuf：GetCurrentBackBufferIndex 加 GetBuffer；
 * - lock：取即时上下文锁的等待（ID3D11Multithread 保护打开时不取锁，这项接近 0）；
 * - copyres：CopyResource；
 * - token：同步令牌（ID3D11Fence::Signal；建不出栅栏时是 End）；
 * - dcomp：SetContent 加 Commit；
 * - hdr：把 HDR 元数据交给 DXGI（只在脏时）；
 * - present1：Present1 一次调用；
 * - framelog：GetLastPresentCount 与 GetFrameStatistics（只在 frames 开关打开时）。
 *
 * 每段只包住它点名的调用：两段之间的分支判断与记账落在 total 与各段之和的差里。 */
enum wsi_win32_t450_slice {
   WSI_WIN32_T450_TOTAL,
   WSI_WIN32_T450_WAITFENCE,
   WSI_WIN32_T450_COPYWAIT,
   WSI_WIN32_T450_GETBUF,
   WSI_WIN32_T450_LOCK,
   WSI_WIN32_T450_COPYRES,
   WSI_WIN32_T450_TOKEN,
   WSI_WIN32_T450_DCOMP,
   WSI_WIN32_T450_HDR,
   WSI_WIN32_T450_PRESENT1,
   WSI_WIN32_T450_FRAMELOG,
   WSI_WIN32_T450_SLICE_COUNT,
};

/* 每多少帧打一次分布：1800 帧的一次运行给出 600、1200 与 1800（销毁时）三组读数，
 * 前后两组之差就是这一轮里有没有热降频或抖动。 */
#define WSI_WIN32_T450_EMIT_EVERY 600u

enum wsi_win32_image_state {
   WSI_IMAGE_IDLE,
   WSI_IMAGE_DRAWING,
   WSI_IMAGE_QUEUED,
};

struct wsi_win32_image {
   struct wsi_image base;
   enum wsi_win32_image_state state;
   struct wsi_win32_swapchain *chain;
   struct {
      ID3D12Resource *swapchain_res;
   } dxgi;
   /* rk3588gpu-win：这张交换链图像对应的 D3D11 共享纹理。
    * rk3588gpu-win：copy_done 记"这次 CopyResource 读完它了"的时刻，copy_pending
    * 为真表示有一次拷贝还没确认完成。fence_value 与 copy_event 是等它完成的那一
    * 路：拷贝提交后 Signal 的值（链共用的栅栏，见 wsi_win32_d3d11_ctx），以及把
    * 这个值的完成登记上去的事件句柄。建不出栅栏时两者不用，等拷贝改查 copy_done。 */
   struct {
      ID3D11Texture2D *texture;
      ID3D11Query *copy_done;
      /* 自动复位事件：等的是"栅栏到了 fence_value"，等待方每轮 Reset 之后重新
       * 登记，由 GetCompletedValue 复查，残留的一次置位只多走一轮。 */
      HANDLE copy_event;
      uint64_t fence_value;
      bool copy_pending;
      /* 这张图像上一次在取图像时等拷贝完成的微秒数（MESA_VK_WSI_DEBUG=frames
       * 的帧记录写它）。没有等过的图像是 0。 */
      uint64_t copy_wait_us;
   } d3d11;
   struct {
      HDC dc;
      HBITMAP bmp;
      int bmp_row_pitch;
      void *ppvBits;
   } sw;
};

struct wsi_win32_surface {
   VkIcdSurfaceWin32 base;

   /* The first time a swapchain is created against this surface, a DComp
    * target/visual will be created for it and that swapchain will be bound.
    * When a new swapchain is created, we delay changing the visual's content
    * until that swapchain has completed its first present once, otherwise the
    * window will flash white. When the currently-bound swapchain is destroyed,
    * the visual's content is unset.
    */
   IDCompositionTarget *target;
   IDCompositionVisual *visual;
   struct wsi_win32_swapchain *current_swapchain;
   /* 表面上当前的窗口交换链（全屏独占链）。同一窗口同时只能有一条翻转模型
    * 交换链：newSwapchain 为空而它还没退休时建窗口链返回
    * VK_ERROR_NATIVE_WINDOW_IN_USE_KHR。链被接管或退休时由建链与销毁清空。 */
   struct wsi_win32_swapchain *window_swapchain;
};

struct wsi_win32_swapchain {
   struct wsi_swapchain         base;
   IDXGISwapChain3            *dxgi;
   /* rk3588gpu-win：D3D11 合成交换链（硬件呈现路径）。dxgi 是非空还是
    * dxgi11 非空决定这条链走哪条呈现路径；两个都空就是软件路径。 */
   IDXGISwapChain3            *dxgi11;
   /* 这条合成交换链的缓冲数（DXGI_SWAP_CHAIN_DESC1.BufferCount）。每帧取后备缓冲
    * 时按下标取，帧记录里写它；建链时定下，ResizeBuffers 之后重建链才变。 */
   uint32_t                   dxgi11_buffer_count;
   /* MESA_VK_WSI_DEBUG=frames 的逐帧记录：这条链的帧号（从 1 起）、上一帧的记录
    * 与各判定值的累计次数。开关关着时不写这些字段。 */
   uint32_t                   frame_seq;
   struct wsi_win32_frame_order_input last_frame;
   uint32_t                   frame_order_counts[WSI_WIN32_FRAME_ORDER_COUNT];
   /* MESA_VK_WSI_DEBUG=t450 的耗时分布：这条链一帧里各段各一份直方图，逐帧累加，
    * 每 wsi_win32_t450_emit_every 帧与销毁时各打一行。开关关着时这些字段不动、
    * 一次钟都不取。字段按 wsi_win32_t450_slice 编号。 */
   struct wsi_win32_t450_hist t450[WSI_WIN32_T450_SLICE_COUNT];
   uint32_t                   t450_frames;
   /* 这条链用的即时上下文：建链时取一份引用，销毁的最后一步放掉。设备级那一份
    * 由全部链共用；全屏独占链换成它自己的私有那一份。软件路线与 dozen 的 DXGI
    * 路线没有，为空。 */
   struct wsi_win32_d3d11_ctx *ctx;
   /* 硬件路径建立期间各步的返回码，指向调用方的那一份，选路用；建完置空 */
   struct wsi_win32_present_steps *hw_steps;
   /* 格式表（wsi_common_win32_color.h）里的行号，建链时按 imageFormat 与
    * imageColorSpace 查到。合成交换链与共享纹理的 DXGI 格式、要不要
    * SetColorSpace1、HDR 元数据要不要转交都按这一行。-1 表示建链没有查表：
    * dozen 的 DXGI 路线有自己的格式表，沿用 B8G8R8A8_UNORM 走。 */
   int32_t                    color_row;
   /* vkSetHdrMetadataEXT 给的副本。外部同步按规范由应用负责；呈现线程在
    * Present1 之前取用，dirty 为真表示这份副本还没有交给 DXGI。 */
   VkHdrMetadataEXT           hdr_metadata;
   bool                       hdr_metadata_dirty;
   /* wsi_swapchain_init 建成功过才为真：它在失败时已经自己收尾一次，
    * wsi_win32_swapchain_destroy 不能收第二次 */
   bool                       base_inited;
   struct wsi_win32           *wsi;
   wsi_win32_surface          *surface;
   mtx_t                      acquire_mutex;
   struct u_cnd_monotonic     acquire_cond;
   /* 呈现标识与等待（wsi_common_win32_pwait.h）。pwait_source 是这条链一帧完成的
    * 依据，建链时定下：LATENCY 为带帧延迟等待对象的合成链，FRAME_STATS 为独占链
    * 与建链退回不带标志的合成链，IMMEDIATE 为软件路线。
    *
    * present_progress_mutex 保护 latency、ring、completed、last_pushed、
    * last_progress_ns、stats_count、pulling 与 latency_event 的取用。持这把锁时
    * 不取别的锁、不调 DXGI、不等句柄：等句柄与 DXGI 调用都在锁外，记账在一次
    * 加锁里完成。present_progress_cond（单调时钟）用于唤醒等待线程与让出取置位
    * 的名额。 */
   enum wsi_win32_pwait_source pwait_source;
   mtx_t                      present_progress_mutex;
   struct u_cnd_monotonic     present_progress_cond;
   /* 是否有一个线程正在取帧延迟等待对象的置位（信号量只能有一个取者） */
   bool                       pulling;
   struct wsi_win32_latency   latency;
   struct wsi_win32_pwait_ring ring;
   /* 已完成的最大呈现标识（含环被挤掉的与停滞放行的） */
   uint64_t                   completed;
   /* 入列过的最大呈现标识 */
   uint64_t                   last_pushed;
   /* 最近一次进展的时刻：最近一次置位或 PresentCount 前进，以及未完成数由 0
    * 变为非 0 两者的较晚一个 */
   uint64_t                   last_progress_ns;
   /* FRAME_STATS 来源最近一次读到的 PresentCount 与是否已有计数 */
   uint32_t                   stats_count;
   bool                       stats_count_valid;
   /* 帧延迟等待对象的句柄：建链时取、销毁链时 CloseHandle */
   HANDLE                     latency_event;
   /* present_progress_mutex 与 present_progress_cond 是否已初始化 */
   bool                       pwait_inited;
   /* 链没有开启呈现等待时等待入口被调用的次数（原因行每条链按次数规则写） */
   uint32_t                   pwait_off_calls;
   /* 全屏独占（wsi_common_win32_fse.h）。fse_kind 建链时定下：COMPOSITION 是现有的
    * 合成交换链，WINDOW 是应用控制的独占链（CreateSwapChainForHwnd）。fse_acquired
    * 表示这条链现在持有独占；fse_retired 表示 DXGI 交换链与私有的即时上下文已经
    * 被接管或放掉，销毁时跳过它们。
    *
    * fse_mutex 只保护这条链自己的全屏状态与 ResizeBuffers，不持任何跨链的锁。私有
    * 即时上下文打开了 ID3D11Multithread 保护，切换全屏时不等别的链。fse_monitor
    * 是应用给的显示器，取得时按它找本适配器的 IDXGIOutput。 */
   enum wsi_win32_fse_chain  fse_kind;
   bool                       fse_acquired;
   bool                       fse_retired;
   bool                       fse_inited;
   mtx_t                      fse_mutex;
   HMONITOR                   fse_monitor;
   /* 窗口交换链的后备缓冲数与格式：取得与放掉独占之后都按它 ResizeBuffers */
   uint32_t                   fse_buffer_count;
   int32_t                    fse_format;
   uint64_t                     flip_sequence;
   VkResult                     status;
   /* 按呈现模式缓存的值（wsi_common.h 的 wsi_win32_present_state）：建链时定下，
    * 逐帧换模式时由 wsi_win32_set_present_mode 换成新模式并重算交帧节奏。 */
   struct wsi_win32_present_state present;
   VkExtent2D                 extent;
   HWND wnd;
   HDC chain_dc;
   struct wsi_win32_image     images[0];
};

/* MESA_VK_WSI_DEBUG=t450 的分布行：定义在呈现调用之前（wsi_win32_queue_present_
 * d3d11 旁边），销毁链时也要打一次，所以先声明。 */
static void
wsi_win32_t450_emit(const struct wsi_win32_swapchain *chain, const char *at);

VKAPI_ATTR VkBool32 VKAPI_CALL
wsi_GetPhysicalDeviceWin32PresentationSupportKHR(VkPhysicalDevice physicalDevice,
                                                 uint32_t queueFamilyIndex)
{
   VK_FROM_HANDLE(vk_physical_device, pdevice, physicalDevice);
   struct wsi_device *wsi_device = pdevice->wsi_device;
   return (wsi_device->queue_supports_blit & BITFIELD64_BIT(queueFamilyIndex)) != 0;
}

VKAPI_ATTR VkResult VKAPI_CALL
wsi_CreateWin32SurfaceKHR(VkInstance _instance,
                          const VkWin32SurfaceCreateInfoKHR *pCreateInfo,
                          const VkAllocationCallbacks *pAllocator,
                          VkSurfaceKHR *pSurface)
{
   VK_FROM_HANDLE(vk_instance, instance, _instance);
   wsi_win32_surface *surface;

   assert(pCreateInfo->sType == VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR);

   surface = (wsi_win32_surface *)vk_zalloc2(&instance->alloc, pAllocator, sizeof(*surface), 8,
                        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);

   if (surface == NULL)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   surface->base.base.platform = VK_ICD_WSI_PLATFORM_WIN32;

   surface->base.hinstance = pCreateInfo->hinstance;
   surface->base.hwnd = pCreateInfo->hwnd;

   *pSurface = VkIcdSurfaceBase_to_handle(&surface->base.base);

   return VK_SUCCESS;
}

void
wsi_win32_surface_destroy(VkIcdSurfaceBase *icd_surface, VkInstance _instance,
                          const VkAllocationCallbacks *pAllocator)
{
   VK_FROM_HANDLE(vk_instance, instance, _instance);
   wsi_win32_surface *surface = (wsi_win32_surface *)icd_surface;
   if (surface->visual)
      surface->visual->Release();
   if (surface->target)
      surface->target->Release();
   vk_free2(&instance->alloc, pAllocator, icd_surface);
}

static VkResult
wsi_win32_surface_get_support(VkIcdSurfaceBase *surface,
                              struct wsi_device *wsi_device,
                              uint32_t queueFamilyIndex,
                              VkBool32* pSupported)
{
   *pSupported = true;

   return VK_SUCCESS;
}

static VkResult
wsi_win32_surface_get_capabilities(VkIcdSurfaceBase *surf,
                                   struct wsi_device *wsi_device,
                                   VkSurfaceCapabilitiesKHR* caps)
{
   VkIcdSurfaceWin32 *surface = (VkIcdSurfaceWin32 *)surf;

   RECT win_rect;
   if (!GetClientRect(surface->hwnd, &win_rect))
      return VK_ERROR_SURFACE_LOST_KHR;

   caps->minImageCount = 1;

   if (!wsi_device->sw && wsi_device->win32.get_d3d12_command_queue) {
      /* DXGI doesn't support random presenting order (images need to
       * be presented in the order they were acquired), so we can't
       * expose more than two image per swapchain.
       */
      caps->minImageCount = caps->maxImageCount = 2;
   } else {
      caps->minImageCount = 1;
      /* Software callbacke, there is no real maximum */
      caps->maxImageCount = 0;
   }

   caps->currentExtent = {
      (uint32_t)win_rect.right - (uint32_t)win_rect.left,
      (uint32_t)win_rect.bottom - (uint32_t)win_rect.top
   };
   caps->minImageExtent = { 1u, 1u };
   caps->maxImageExtent = {
      wsi_device->maxImageDimension2D,
      wsi_device->maxImageDimension2D,
   };

   caps->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
   caps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
   caps->maxImageArrayLayers = 1;

   caps->supportedCompositeAlpha =
      VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR |
      VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR |
      VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR;

   caps->supportedUsageFlags = wsi_caps_get_image_usage();

   VK_FROM_HANDLE(vk_physical_device, pdevice, wsi_device->pdevice);
   if (pdevice->supported_extensions.EXT_attachment_feedback_loop_layout)
      caps->supportedUsageFlags |= VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;

   return VK_SUCCESS;
}

/* 全屏独占此刻能不能用（定义在选路与显示器枚举之后：要按 LUID 找适配器）。 */
static bool wsi_win32_fse_supported_for(
   struct wsi_win32 *wsi, HWND hwnd,
   const VkSurfaceFullScreenExclusiveWin32InfoEXT *win32_info);

/* 查询此刻会不会走硬件呈现路线（定义在设备级建立与选路之后：要取选路结果）。 */
static bool
wsi_win32_hw_expected(struct wsi_win32 *wsi);

static VkResult
wsi_win32_surface_get_capabilities2(VkIcdSurfaceBase *surface,
                                    struct wsi_device *wsi_device,
                                    const void *info_next,
                                    VkSurfaceCapabilities2KHR* caps)
{
   assert(caps->sType == VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR);

   struct wsi_win32 *wsi =
      (struct wsi_win32 *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];

   const VkSurfacePresentModeKHR *present_mode =
      (const VkSurfacePresentModeKHR *)vk_find_struct_const(info_next, SURFACE_PRESENT_MODE_KHR);

   VkResult result =
      wsi_win32_surface_get_capabilities(surface, wsi_device,
                                      &caps->surfaceCapabilities);

   vk_foreach_struct(ext, caps->pNext) {
      switch (ext->sType) {
      case VK_STRUCTURE_TYPE_SURFACE_PROTECTED_CAPABILITIES_KHR: {
         VkSurfaceProtectedCapabilitiesKHR *protected_cap = (VkSurfaceProtectedCapabilitiesKHR *)ext;
         protected_cap->supportsProtected = VK_FALSE;
         break;
      }

      case VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_KHR: {
         /* Unsupported. */
         VkSurfacePresentScalingCapabilitiesEXT *scaling =
            (VkSurfacePresentScalingCapabilitiesEXT *)ext;
         scaling->supportedPresentScaling = 0;
         scaling->supportedPresentGravityX = 0;
         scaling->supportedPresentGravityY = 0;
         scaling->minScaledImageExtent = caps->surfaceCapabilities.minImageExtent;
         scaling->maxScaledImageExtent = caps->surfaceCapabilities.maxImageExtent;
         break;
      }

      case VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_COMPATIBILITY_KHR: {
         /* 兼容组由纯函数算（取值与理由见 wsi_common.h 的
          * wsi_win32_present_mode_compat_for_mode）。 */
         VkSurfacePresentModeCompatibilityKHR *compat =
            (VkSurfacePresentModeCompatibilityKHR *)ext;
         if (compat->pPresentModes) {
            if (compat->presentModeCount) {
               assert(present_mode);
               const struct wsi_win32_present_mode_compat group =
                  wsi_win32_present_mode_compat_for_mode(
                     present_mode->presentMode, wsi_win32_hw_expected(wsi));

               compat->presentModeCount =
                  MIN2(compat->presentModeCount, group.present_mode_count);
               for (uint32_t i = 0; i < compat->presentModeCount; i++)
                  compat->pPresentModes[i] = group.present_modes[i];
            }
         } else {
            /* 没有输入模式时无法判定路线：按软件路线（只有 FIFO）报条数 */
            if (!present_mode)
               wsi_common_vk_warn_once("Use of VkSurfacePresentModeCompatibilityKHR "
                                       "without a VkSurfacePresentModeKHR set. This is an "
                                       "application bug.\n");
            const VkPresentModeKHR mode =
               present_mode ? present_mode->presentMode : VK_PRESENT_MODE_FIFO_KHR;

            compat->presentModeCount =
               wsi_win32_present_mode_compat_for_mode(
                  mode, wsi_win32_hw_expected(wsi)).present_mode_count;
         }
         break;
      }

      case VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR: {
         /* 与设备扩展 KHR_present_id2 同一判定：报了这个扩展，这个表面就接受
          * VkPresentId2KHR 的结构（两代标识共用一个编号空间）。 */
         VkSurfaceCapabilitiesPresentId2KHR *present_id2 =
            (VkSurfaceCapabilitiesPresentId2KHR *)ext;
         VK_FROM_HANDLE(vk_physical_device, pdevice, wsi_device->pdevice);
         present_id2->presentId2Supported =
            pdevice->supported_extensions.KHR_present_id2 ? VK_TRUE : VK_FALSE;
         break;
      }

      case VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR: {
         /* 与设备扩展 KHR_present_wait2 同一判定 */
         VkSurfaceCapabilitiesPresentWait2KHR *present_wait2 =
            (VkSurfaceCapabilitiesPresentWait2KHR *)ext;
         VK_FROM_HANDLE(vk_physical_device, pdevice, wsi_device->pdevice);
         present_wait2->presentWait2Supported =
            pdevice->supported_extensions.KHR_present_wait2 ? VK_TRUE : VK_FALSE;
         break;
      }

      case VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_FULL_SCREEN_EXCLUSIVE_EXT: {
         /* 能不能用应用控制的独占全屏。显示器取 pSurfaceInfo 链上的
          * VkSurfaceFullScreenExclusiveWin32InfoEXT::hmonitor，没有时取窗口所在的
          * 显示器；能力不因独占增加，只报这一项。 */
         VkSurfaceCapabilitiesFullScreenExclusiveEXT *fse =
            (VkSurfaceCapabilitiesFullScreenExclusiveEXT *)ext;
         const VkSurfaceFullScreenExclusiveWin32InfoEXT *win32_info =
            (const VkSurfaceFullScreenExclusiveWin32InfoEXT *)vk_find_struct_const(
               info_next, SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT);
         VkIcdSurfaceWin32 *win32_surface = (VkIcdSurfaceWin32 *)surface;

         fse->fullScreenExclusiveSupported =
            wsi_win32_fse_supported_for(wsi, win32_surface->hwnd, win32_info) ?
               VK_TRUE : VK_FALSE;
         break;
      }

      default:
         /* Ignored */
         break;
      }
   }

   return result;
}


/* 格式查询要用到的三样在文件后面定义：会话号、LUID、DXGI 工厂。 */
static int32_t wsi_win32_session_id(void);
static bool wsi_win32_device_luid(VkPhysicalDevice physical_device, LUID *luid);
static IDXGIFactory4 *dxgi_get_factory(bool debug);
/* 选路原因的名字在文件后面定义，建链被拒的日志要用它 */
static const char *
wsi_win32_present_reason_name(enum wsi_win32_present_reason reason);

/* 显示器 HDR 状态判不出的原因。每种只写第一次，之后计数，与选路日志同一个
 * 写法。字符串用英文：经 ssh 传回的中文会乱码。 */
enum wsi_win32_hdr_note {
   WSI_WIN32_HDR_NOTE_FACTORY = 0,
   WSI_WIN32_HDR_NOTE_ADAPTER,
   WSI_WIN32_HDR_NOTE_OUTPUT,
   WSI_WIN32_HDR_NOTE_OUTPUT_DESC,
   WSI_WIN32_HDR_NOTE_WINDOW_RECT,
   WSI_WIN32_HDR_NOTE_MEMORY,
   WSI_WIN32_HDR_NOTE_NO_OUTPUT,
   WSI_WIN32_HDR_NOTE_OUTPUT6,
   WSI_WIN32_HDR_NOTE_DESC1,
   WSI_WIN32_HDR_NOTE_COUNT,
};

static const char *
wsi_win32_hdr_note_name(enum wsi_win32_hdr_note note)
{
   switch (note) {
   case WSI_WIN32_HDR_NOTE_FACTORY:
      return "creating the DXGI factory for display queries failed";
   case WSI_WIN32_HDR_NOTE_ADAPTER:
      return "enumerating DXGI adapters failed";
   case WSI_WIN32_HDR_NOTE_OUTPUT:
      return "enumerating the outputs of a DXGI adapter failed";
   case WSI_WIN32_HDR_NOTE_OUTPUT_DESC:
      return "DXGIOutput::GetDesc failed";
   case WSI_WIN32_HDR_NOTE_WINDOW_RECT:
      return "GetWindowRect failed";
   case WSI_WIN32_HDR_NOTE_MEMORY:
      return "running out of memory while collecting DXGI outputs";
   case WSI_WIN32_HDR_NOTE_NO_OUTPUT:
      return "no DXGI output overlaps the window";
   case WSI_WIN32_HDR_NOTE_OUTPUT6:
      return "QueryInterface(IDXGIOutput6) on the output failed";
   case WSI_WIN32_HDR_NOTE_DESC1:
      return "IDXGIOutput6::GetDesc1 failed";
   default:
      return "unknown";
   }
}

static void
wsi_win32_log_hdr_note(enum wsi_win32_hdr_note note, HRESULT hr)
{
   static uint32_t counts[WSI_WIN32_HDR_NOTE_COUNT];

   if (note >= WSI_WIN32_HDR_NOTE_COUNT)
      return;

   const uint32_t n = p_atomic_inc_return(&counts[note]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: surface formats: %s, result 0x%08x; treating the display as "
           "SDR (this reason %u times)\n",
           wsi_win32_hdr_note_name(note), (uint32_t)hr, (unsigned)n);
}

/* 第一次报出 HDR10 与 scRGB 时写一行：显示器名、ColorSpace、BitsPerColor。
 * 上板判读"打开 HDR 后格式表没有新增"时先看这一行在不在、窗口在哪块屏。 */
static void
wsi_win32_log_hdr_on(const DXGI_OUTPUT_DESC1 *desc)
{
   static uint32_t count;

   if (p_atomic_inc_return(&count) != 1)
      return;

   fprintf(stderr,
           "wsi: surface formats: output \"%ls\" has HDR on: ColorSpace %u, "
           "BitsPerColor %u; reporting the HDR10 and scRGB formats\n",
           desc->DeviceName, (unsigned)desc->ColorSpace,
           (unsigned)desc->BitsPerColor);
}

/* 判为 SDR、因此不报 HDR10 与 scRGB 时写一行：所选显示器的名字、ColorSpace、
 * BitsPerColor、窗口与它的交叠面积，以及两者的桌面矩形。上板时据此区分“窗口
 * 不在 HDR 显示器上”与“WSI 读到的色彩空间不是 HDR”。同一组“显示器名、
 * ColorSpace、BitsPerColor”只写第一次；调用方持 color_mutex。 */
static void
wsi_win32_log_hdr_off(struct wsi_win32 *wsi, const DXGI_OUTPUT_DESC1 *desc,
                      const struct wsi_win32_rect *window,
                      const struct wsi_win32_rect *output)
{
   const struct wsi_win32_output_key key = wsi_win32_output_key_make(
      (const uint16_t *)desc->DeviceName, (uint32_t)desc->ColorSpace,
      (uint32_t)desc->BitsPerColor);

   if (!wsi_win32_output_note_should_log(&wsi->sdr_notes, &key))
      return;

   fprintf(stderr,
           "wsi: surface formats: output \"%ls\" is SDR: ColorSpace %u, "
           "BitsPerColor %u, window overlap %lld pixels (window "
           "(%d,%d)-(%d,%d), output (%d,%d)-(%d,%d)); not reporting the "
           "HDR10 and scRGB formats\n",
           desc->DeviceName, (unsigned)desc->ColorSpace,
           (unsigned)desc->BitsPerColor,
           (long long)wsi_win32_rect_intersection(window, output),
           (int)window->left, (int)window->top, (int)window->right,
           (int)window->bottom, (int)output->left, (int)output->top,
           (int)output->right, (int)output->bottom);
}

/* 建链时被拒的三种情形各写一行：格式与色彩空间不在表里、硬件路线失败而这一行
 * 不能走软件路线、选路本身就是软件而这一行不能走软件路线。写明对象（交换链的
 * 格式与色彩空间）、字段与取值；同一原因只写第一次，之后计数。字符串用英文：
 * 经 ssh 传回的中文会乱码。 */
static void
wsi_win32_log_color_unknown(const VkSwapchainCreateInfoKHR *create_info)
{
   static uint32_t count;

   const uint32_t n = p_atomic_inc_return(&count);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: swapchain: imageFormat %u with imageColorSpace %u is not a "
           "pair the Win32 backend reports (see "
           "vkGetPhysicalDeviceSurfaceFormatsKHR); vkCreateSwapchainKHR "
           "returns VK_ERROR_INITIALIZATION_FAILED (this reason %u times)\n",
           (unsigned)create_info->imageFormat,
           (unsigned)create_info->imageColorSpace, (unsigned)n);
}

static void
wsi_win32_log_color_hw_failed(const VkSwapchainCreateInfoKHR *create_info,
                              const char *step, int32_t step_result)
{
   static uint32_t count;

   const uint32_t n = p_atomic_inc_return(&count);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: swapchain: imageFormat %u with imageColorSpace %u: the "
           "hardware present path failed at %s, result 0x%08x; the software "
           "present path copies rows of 32-bit 8-bit-channel pixels, so this "
           "format would show wrong colors; vkCreateSwapchainKHR returns "
           "VK_ERROR_INITIALIZATION_FAILED (this reason %u times)\n",
           (unsigned)create_info->imageFormat,
           (unsigned)create_info->imageColorSpace, step, (uint32_t)step_result,
           (unsigned)n);
}

static void
wsi_win32_log_color_sw_reject(const VkSwapchainCreateInfoKHR *create_info,
                              const struct wsi_win32_present_route *route,
                              int32_t session_id)
{
   static uint32_t count;

   const uint32_t n = p_atomic_inc_return(&count);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: swapchain: imageFormat %u with imageColorSpace %u: the "
           "selected present path is software (reason: %s, session %d) and "
           "the software path copies rows of 32-bit 8-bit-channel pixels, so "
           "this format would show wrong colors; vkCreateSwapchainKHR returns "
           "VK_ERROR_INITIALIZATION_FAILED (this reason %u times)\n",
           (unsigned)create_info->imageFormat,
           (unsigned)create_info->imageColorSpace,
           wsi_win32_present_reason_name(route->reason), session_id,
           (unsigned)n);
}

/* CheckColorSpaceSupport 的结果只作记录（微软文档写明没有报告支持的色彩空间仍
 * 可能设置成功并显示，且支持位按窗口所在的输出判定，合成交换链没有所在的输出），
 * 随后仍然调 SetColorSpace1。调用失败与 PRESENT 位为 0 各写一行，同一原因只写
 * 第一次。 */
static void
wsi_win32_log_colorspace_support(int32_t row, HRESULT hr, uint32_t support)
{
   static uint32_t counts[2];

   const bool call_failed = FAILED(hr);
   const uint32_t n = p_atomic_inc_return(&counts[call_failed ? 0 : 1]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   const struct wsi_win32_color_entry *entry =
      &wsi_win32_color_table(NULL)[row];

   fprintf(stderr,
           "wsi: swapchain: CheckColorSpaceSupport for DXGI color space %u "
           "(row %d, imageFormat %u, imageColorSpace %u): %s, result 0x%08x, "
           "support 0x%x; calling SetColorSpace1 anyway (this reason %u "
           "times)\n",
           entry->dxgi_colorspace, (int)row, (unsigned)entry->vk_format,
           (unsigned)entry->vk_colorspace,
           call_failed ? "the call failed" : "the PRESENT bit is not set",
           (uint32_t)hr, (unsigned)support, (unsigned)n);
}

/* 查询格式时预期能不能走硬件呈现路线：设备级建立做过时取选路结果，否则按预判
 * （只看会话号、LUID、导入回调）。查询不建 D3D11 设备，预判用的三样现取，
 * 不写进 wsi。 */
static bool
wsi_win32_hw_expected(struct wsi_win32 *wsi)
{
   if (wsi->present_inited)
      return wsi->d3d11.route.path == WSI_WIN32_PRESENT_D3D11;

   LUID luid = { 0 };
   const bool luid_valid = wsi_win32_device_luid(wsi->physical_device, &luid);
   const int32_t session_id = wsi_win32_session_id();
   const bool can_import = wsi->wsi->win32.import_image_memory_d3d11 != NULL;

   return wsi_win32_precheck_present_route(wsi->wsi->sw, session_id, luid_valid,
                                           can_import).reason ==
          WSI_WIN32_REASON_NONE;
}

/* 取格式查询用的工厂，调用方须持 color_mutex。IsCurrent 为假时放掉重建。 */
static HRESULT
wsi_win32_color_factory_get(struct wsi_win32 *wsi, IDXGIFactory1 **out)
{
   if (wsi->color_factory != NULL && !wsi->color_factory->IsCurrent()) {
      wsi->color_factory->Release();
      wsi->color_factory = NULL;
   }

   if (wsi->color_factory == NULL) {
      IDXGIFactory4 *factory = dxgi_get_factory(false);
      if (factory == NULL)
         return E_FAIL;

      HRESULT hr = factory->QueryInterface(IID_PPV_ARGS(&wsi->color_factory));
      factory->Release();
      if (FAILED(hr))
         return hr;
   }

   *out = wsi->color_factory;
   return S_OK;
}

/* 窗口所在显示器现在是否开着 HDR。
 *
 * 遍历全部适配器的全部输出，取桌面矩形，按与窗口矩形交叠面积最大的一个选显示
 * 器（不用交换链的 GetContainingOutput：工厂过时后它给的是旧输出），再取
 * IDXGIOutput6::GetDesc1。ColorSpace 为 G2084_NONE_P2020 表示 HDR 打开。
 *
 * 任一步失败当作 SDR：SDR 显示器上把 HDR 格式报给应用会让画面偏暗，少报比多报
 * 安全。失败写一行原因，同一原因只写第一次。读到的色彩空间不是 HDR 时也写一行
 * （显示器名、读数与交叠面积），同一组取值只写第一次。
 *
 * 工厂与枚举都在 color_mutex 内，避免另一个线程重建工厂时这里正在用它。 */
static bool
wsi_win32_output_is_hdr(struct wsi_win32 *wsi, HWND hwnd)
{
   bool hdr = false;
   IDXGIFactory1 *factory = NULL;
   IDXGIOutput6 *output6 = NULL;
   RECT win_rect;
   struct wsi_win32_rect window = { 0, 0, 0, 0 };
   struct wsi_win32_rect *output_rects = NULL;
   IDXGIOutput **outputs = NULL;
   uint32_t output_count = 0;
   uint32_t output_cap = 0;
   int32_t best = -1;
   DXGI_OUTPUT_DESC1 desc1;
   HRESULT hr = S_OK;

   mtx_lock(&wsi->color_mutex);

   hr = wsi_win32_color_factory_get(wsi, &factory);
   if (FAILED(hr)) {
      wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_FACTORY, hr);
      goto out;
   }

   if (!GetWindowRect(hwnd, &win_rect)) {
      wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_WINDOW_RECT,
                             HRESULT_FROM_WIN32(GetLastError()));
      goto out;
   }

   window.left = win_rect.left;
   window.top = win_rect.top;
   window.right = win_rect.right;
   window.bottom = win_rect.bottom;

   for (UINT a = 0;; a++) {
      IDXGIAdapter1 *adapter = NULL;

      hr = factory->EnumAdapters1(a, &adapter);
      if (hr == DXGI_ERROR_NOT_FOUND)
         break;
      if (FAILED(hr)) {
         wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_ADAPTER, hr);
         goto out;
      }

      for (UINT o = 0;; o++) {
         IDXGIOutput *output = NULL;
         DXGI_OUTPUT_DESC desc;

         hr = adapter->EnumOutputs(o, &output);
         if (hr == DXGI_ERROR_NOT_FOUND)
            break;
         if (FAILED(hr)) {
            wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_OUTPUT, hr);
            adapter->Release();
            goto out;
         }

         hr = output->GetDesc(&desc);
         if (FAILED(hr)) {
            wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_OUTPUT_DESC, hr);
            output->Release();
            adapter->Release();
            goto out;
         }

         if (output_count == output_cap) {
            const uint32_t new_cap = output_cap == 0 ? 8 : output_cap * 2;
            struct wsi_win32_rect *new_rects = (struct wsi_win32_rect *)
               realloc(output_rects, new_cap * sizeof(*new_rects));

            if (new_rects == NULL) {
               wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_MEMORY, 0);
               output->Release();
               adapter->Release();
               goto out;
            }
            output_rects = new_rects;

            IDXGIOutput **new_outputs = (IDXGIOutput **)
               realloc(outputs, new_cap * sizeof(*new_outputs));

            if (new_outputs == NULL) {
               wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_MEMORY, 0);
               output->Release();
               adapter->Release();
               goto out;
            }
            outputs = new_outputs;
            output_cap = new_cap;
         }

         output_rects[output_count].left = desc.DesktopCoordinates.left;
         output_rects[output_count].top = desc.DesktopCoordinates.top;
         output_rects[output_count].right = desc.DesktopCoordinates.right;
         output_rects[output_count].bottom = desc.DesktopCoordinates.bottom;
         outputs[output_count] = output;
         output_count++;
      }

      adapter->Release();
   }

   best = wsi_win32_color_pick_output(window, output_rects, output_count);
   if (best < 0) {
      wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_NO_OUTPUT, 0);
      goto out;
   }

   hr = outputs[best]->QueryInterface(IID_PPV_ARGS(&output6));
   if (FAILED(hr)) {
      wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_OUTPUT6, hr);
      goto out;
   }

   hr = output6->GetDesc1(&desc1);
   if (FAILED(hr)) {
      wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_DESC1, hr);
      goto out;
   }

   hdr = wsi_win32_color_output_is_hdr((uint32_t)desc1.ColorSpace);
   if (hdr)
      wsi_win32_log_hdr_on(&desc1);
   else
      wsi_win32_log_hdr_off(wsi, &desc1, &window, &output_rects[best]);

out:
   if (output6 != NULL)
      output6->Release();
   for (uint32_t i = 0; i < output_count; i++)
      outputs[i]->Release();
   free(output_rects);
   free(outputs);
   mtx_unlock(&wsi->color_mutex);

   return hdr;
}

/* 按格式表列出该表面此刻要报的行号，返回个数。force_bgra8_unorm_first 只把前
 * 两行 8 位 SDR 格式换次序，其余行的次序不变。 */
static uint32_t
wsi_win32_surface_format_rows(struct wsi_win32 *wsi, HWND hwnd, int32_t *rows)
{
   VK_FROM_HANDLE(vk_physical_device, pdevice, wsi->physical_device);
   const bool hw = wsi_win32_hw_expected(wsi);
   const bool has_colorspace_ext =
      pdevice->instance->enabled_extensions.EXT_swapchain_colorspace;
   /* HDR 行要前面三样都成立；不成立时连显示器都不查，避免为一次格式查询枚举
    * 全部输出。 */
   const bool hdr = hw && has_colorspace_ext && wsi_win32_output_is_hdr(wsi, hwnd);

   const uint32_t count = wsi_win32_color_filter(hw, has_colorspace_ext, hdr,
                                                 rows, WSI_WIN32_COLOR_ROWS);

   if (wsi->wsi->force_bgra8_unorm_first && count >= 2) {
      rows[0] = 1;
      rows[1] = 0;
   }

   return count;
}

static VkResult
wsi_win32_surface_get_formats(VkIcdSurfaceBase *icd_surface,
                              struct wsi_device *wsi_device,
                              uint32_t *pSurfaceFormatCount,
                              VkSurfaceFormatKHR *pSurfaceFormats)
{
   VkIcdSurfaceWin32 *surface = (VkIcdSurfaceWin32 *)icd_surface;
   struct wsi_win32 *wsi =
      (struct wsi_win32 *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(NULL);
   int32_t rows[WSI_WIN32_COLOR_ROWS];
   const uint32_t count = wsi_win32_surface_format_rows(wsi, surface->hwnd, rows);

   VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormatKHR, out, pSurfaceFormats,
                          pSurfaceFormatCount);

   for (uint32_t i = 0; i < count; i++) {
      const struct wsi_win32_color_entry *entry = &entries[rows[i]];

      vk_outarray_append_typed(VkSurfaceFormatKHR, &out, f) {
         f->format = entry->vk_format;
         f->colorSpace = entry->vk_colorspace;
      }
   }

   return vk_outarray_status(&out);
}

static VkResult
wsi_win32_surface_get_formats2(VkIcdSurfaceBase *icd_surface,
                               struct wsi_device *wsi_device,
                               const void *info_next,
                               uint32_t *pSurfaceFormatCount,
                               VkSurfaceFormat2KHR *pSurfaceFormats)
{
   VkIcdSurfaceWin32 *surface = (VkIcdSurfaceWin32 *)icd_surface;
   struct wsi_win32 *wsi =
      (struct wsi_win32 *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(NULL);
   int32_t rows[WSI_WIN32_COLOR_ROWS];
   const uint32_t count = wsi_win32_surface_format_rows(wsi, surface->hwnd, rows);

   VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormat2KHR, out, pSurfaceFormats,
                          pSurfaceFormatCount);

   for (uint32_t i = 0; i < count; i++) {
      const struct wsi_win32_color_entry *entry = &entries[rows[i]];

      vk_outarray_append_typed(VkSurfaceFormat2KHR, &out, f) {
         assert(f->sType == VK_STRUCTURE_TYPE_SURFACE_FORMAT_2_KHR);
         f->surfaceFormat.format = entry->vk_format;
         f->surfaceFormat.colorSpace = entry->vk_colorspace;
      }
   }

   return vk_outarray_status(&out);
}

static const VkPresentModeKHR present_modes_dxgi[] = {
   VK_PRESENT_MODE_IMMEDIATE_KHR,
   VK_PRESENT_MODE_MAILBOX_KHR,
   VK_PRESENT_MODE_FIFO_KHR,
};

static VkResult
wsi_win32_surface_get_present_modes(VkIcdSurfaceBase *surface,
                                    struct wsi_device *wsi_device,
                                    uint32_t* pPresentModeCount,
                                    VkPresentModeKHR* pPresentModes)
{
   const VkPresentModeKHR *array;
   size_t array_size;

   /* 模式表可能取自纯函数的返回值，`array` 指向它的成员；这份存储要活到函数
    * 末尾的复制处，因此放在函数作用域，不放在分支的块作用域。 */
   struct wsi_win32_present_mode_list list = { 0 };

   struct wsi_win32 *wsi =
      (struct wsi_win32 *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];

   if (!wsi_device->sw && wsi_device->win32.get_d3d12_command_queue) {
      /* dozen 的 D3D12 路线：DXGI 交换链按 IMMEDIATE 带撕裂，三项都报 */
      array = present_modes_dxgi;
      array_size = ARRAY_SIZE(present_modes_dxgi);
   } else {
      /* 硬件呈现路线可用时报 FIFO 与 FIFO_LATEST_READY，软件路线只报 FIFO。
       * 判定与建链选路同一条件：设备级建立做过时取它的结果，否则按预判
       * （见 wsi_win32_hw_expected）。 */
      const bool hardware_route =
         wsi != NULL && wsi_win32_hw_expected(wsi);
      list = wsi_win32_present_modes_for_route(hardware_route);

      array = list.present_modes;
      array_size = list.present_mode_count;
   }

   if (pPresentModes == NULL) {
      *pPresentModeCount = array_size;
      return VK_SUCCESS;
   }

   *pPresentModeCount = MIN2(*pPresentModeCount, array_size);
   typed_memcpy(pPresentModes, array, *pPresentModeCount);

   if (*pPresentModeCount < array_size)
      return VK_INCOMPLETE;
   else
      return VK_SUCCESS;
}

static VkResult
wsi_win32_surface_get_present_rectangles(VkIcdSurfaceBase *surface,
                                      struct wsi_device *wsi_device,
                                      uint32_t* pRectCount,
                                      VkRect2D* pRects)
{
   VK_OUTARRAY_MAKE_TYPED(VkRect2D, out, pRects, pRectCount);

   vk_outarray_append_typed(VkRect2D, &out, rect) {
      /* We don't know a size so just return the usual "I don't know." */
      *rect = {
         { 0, 0 },
         { UINT32_MAX, UINT32_MAX },
      };
   }

   return vk_outarray_status(&out);
}

static VkResult
wsi_create_dxgi_image_mem(const struct wsi_swapchain *drv_chain,
                          const struct wsi_image_info *info,
                          struct wsi_image *image)
{
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *)drv_chain;
   const struct wsi_device *wsi = chain->base.wsi;

   assert(chain->base.blit.type != WSI_SWAPCHAIN_BUFFER_BLIT);

   struct wsi_win32_image *win32_image =
      container_of(image, struct wsi_win32_image, base);
   uint32_t image_idx =
      ((uintptr_t)win32_image - (uintptr_t)chain->images) /
      sizeof(*win32_image);
   if (FAILED(chain->dxgi->GetBuffer(image_idx,
                                     IID_PPV_ARGS(&win32_image->dxgi.swapchain_res))))
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   VkResult result =
      wsi->win32.create_image_memory(chain->base.device,
                                     win32_image->dxgi.swapchain_res,
                                     &chain->base.alloc,
                                     chain->base.blit.type == WSI_SWAPCHAIN_NO_BLIT ?
                                     &image->memory : &image->blit.memory);
   if (result != VK_SUCCESS)
      return result;

   if (chain->base.blit.type == WSI_SWAPCHAIN_NO_BLIT)
      return VK_SUCCESS;

   VkImageCreateInfo create = info->create;

   create.usage &= ~VK_IMAGE_USAGE_STORAGE_BIT;
   create.initialLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

   result = wsi->CreateImage(chain->base.device, &create,
                             &chain->base.alloc, &image->blit.image);
   if (result != VK_SUCCESS)
      return result;

   result = wsi->BindImageMemory(chain->base.device, image->blit.image,
                                 image->blit.memory, 0);
   if (result != VK_SUCCESS)
      return result;

   VkMemoryRequirements reqs;
   wsi->GetImageMemoryRequirements(chain->base.device, image->image, &reqs);

   const VkMemoryDedicatedAllocateInfo memory_dedicated_info = {
      VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
      nullptr,
      image->blit.image,
      VK_NULL_HANDLE,
   };
   const VkMemoryAllocateInfo memory_info = {
      VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      &memory_dedicated_info,
      reqs.size,
      info->select_image_memory_type(wsi, reqs.memoryTypeBits),
   };

   return wsi->AllocateMemory(chain->base.device, &memory_info,
                              &chain->base.alloc, &image->memory);
}

enum wsi_swapchain_blit_type
wsi_dxgi_image_needs_blit(const struct wsi_device *wsi,
                          const struct wsi_dxgi_image_params *params,
                          VkDevice device)
{
   if (wsi->win32.requires_blits && wsi->win32.requires_blits(device))
      return WSI_SWAPCHAIN_IMAGE_BLIT;
   else if (params->storage_image)
      return WSI_SWAPCHAIN_IMAGE_BLIT;
   return WSI_SWAPCHAIN_NO_BLIT;
}

VkResult
wsi_dxgi_configure_image(const struct wsi_swapchain *chain,
                         const VkSwapchainCreateInfoKHR *pCreateInfo,
                         const struct wsi_dxgi_image_params *params,
                         struct wsi_image_info *info)
{
   VkResult result =
      wsi_configure_image(chain, pCreateInfo, 0, info);
   if (result != VK_SUCCESS)
      return result;

   info->create_mem = wsi_create_dxgi_image_mem;

   if (chain->blit.type != WSI_SWAPCHAIN_NO_BLIT) {
      wsi_configure_image_blit_image(chain, info);
      info->select_image_memory_type = wsi_select_device_memory_type;
      info->select_blit_dst_memory_type = wsi_select_device_memory_type;
   }

   return VK_SUCCESS;
}

/* ---- rk3588gpu-win：硬件呈现的建立 ---------------- */

static const char *
wsi_win32_present_reason_name(enum wsi_win32_present_reason reason)
{
   switch (reason) {
   case WSI_WIN32_REASON_NONE:
      return "none";
   case WSI_WIN32_REASON_FORCED_SOFTWARE:
      return "MESA_VK_WSI_DEBUG=sw forces the software path";
   case WSI_WIN32_REASON_SESSION0:
      return "session 0 cannot present";
   case WSI_WIN32_REASON_NO_DEVICE_LUID:
      return "the physical device does not report a device LUID";
   case WSI_WIN32_REASON_NO_VULKAN_IMPORT:
      return "the Vulkan driver does not import D3D11 shared textures";
   case WSI_WIN32_REASON_DXGI_FACTORY:
      return "DXGI factory creation or adapter lookup by LUID failed";
   case WSI_WIN32_REASON_DCOMP:
      return "DirectComposition device creation failed";
   case WSI_WIN32_REASON_D3D11_DEVICE:
      return "D3D11 device creation failed";
   case WSI_WIN32_REASON_WARP:
      return "the adapter gave a WARP device";
   case WSI_WIN32_REASON_COMPOSITION_SWAPCHAIN:
      return "CreateSwapChainForComposition failed";
   case WSI_WIN32_REASON_DCOMP_TARGET:
      return "DirectComposition target or visual setup failed";
   case WSI_WIN32_REASON_SHARED_TEXTURE:
      return "D3D11 shared texture creation failed";
   case WSI_WIN32_REASON_SHARED_HANDLE:
      return "shared texture NT handle creation failed";
   case WSI_WIN32_REASON_VULKAN_IMPORT:
      return "importing the NT handle into Vulkan failed";
   default:
      return "unknown";
   }
}

/* 选路结果与退回原因：每种原因第一次写全（路径、原因、那一步的返回码、会话号），
 * 之后只计数；计数到 10 与 100 的倍数时再写一行带次数，避免重复行占满日志。字符串用英文，
 * 经 ssh 传回的中文会乱码。
 *
 * 本文件的日志计数器都用原子加：多个交换链可以在不同线程上同时建链、呈现与取
 * 图像。普通的 ++ 在并发时会丢计数："第 1 次写全文"的那一行可能写两遍，之后
 * 带次数的那几行可能漏写。 */
static void
wsi_win32_log_route(const char *object, int32_t session_id,
                    const struct wsi_win32_present_route *route)
{
   static uint32_t counts[WSI_WIN32_REASON_COUNT];

   if (route->reason >= WSI_WIN32_REASON_COUNT)
      return;

   const uint32_t n = p_atomic_inc_return(&counts[route->reason]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: %s: present path %s, reason: %s, step result 0x%08x, "
           "session %d (this reason %u times)\n",
           object,
           route->path == WSI_WIN32_PRESENT_D3D11 ? "d3d11" : "software",
           wsi_win32_present_reason_name(route->reason),
           (uint32_t)route->step_result, session_id, (unsigned)n);
}

/* 等一次拷贝超过这个时间时写一行"仍在等待"，纳秒。取系统 TdrDelay 的缺省值
 * 2 s：GPU 真挂死时系统在这个时间前后开始超时恢复，设备随即被移除，等待按设备
 * 丢失返回；过了 2 s 设备仍未移除，说明拷贝只是在排队（例如排在长时间的计算
 * 派发之后），继续等待，这一行用于排查呈现卡顿。等待本身不设上限。 */
#define WSI_WIN32_COPY_WAIT_SLOW_NS (2000ull * 1000 * 1000)

/* rk3588gpu-win：每帧呈现路径上的问题。同一个原因只写第一次，之后计数，
 * 与选路日志同一个写法。字符串用英文：经 ssh 传回的中文会乱码。 */
enum wsi_win32_present_fail {
   WSI_WIN32_PRESENT_FAIL_EVENT_QUERY = 0,
   WSI_WIN32_PRESENT_FAIL_BACK_BUFFER,
   WSI_WIN32_PRESENT_FAIL_PRESENT,
   WSI_WIN32_PRESENT_FAIL_COUNT,
};

static const char *
wsi_win32_present_fail_name(enum wsi_win32_present_fail fail)
{
   switch (fail) {
   case WSI_WIN32_PRESENT_FAIL_EVENT_QUERY:
      return "the D3D11 fence event or event query for a swapchain image is "
             "unavailable, the copy is waited for with the other one or not at "
             "all";
   case WSI_WIN32_PRESENT_FAIL_BACK_BUFFER:
      return "GetBuffer on the composition swapchain failed";
   case WSI_WIN32_PRESENT_FAIL_PRESENT:
      return "Present1 failed";
   default:
      return "unknown";
   }
}

static void
wsi_win32_log_present_fail(enum wsi_win32_present_fail fail, HRESULT hr)
{
   static uint32_t counts[WSI_WIN32_PRESENT_FAIL_COUNT];

   if (fail >= WSI_WIN32_PRESENT_FAIL_COUNT)
      return;

   const uint32_t n = p_atomic_inc_return(&counts[fail]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr, "wsi: present: %s, result 0x%08x (this reason %u times)\n",
           wsi_win32_present_fail_name(fail), (uint32_t)hr, (unsigned)n);
}

/* 等拷贝完成时的三种情形各写一行：等了 WSI_WIN32_COPY_WAIT_SLOW_NS 仍未完成、
 * 应用给的截止时刻已到、设备已移除。写出交换链、图像序号、已等待的毫秒数、这次
 * 用了几轮等待、等的是哪一种（栅栏事件还是事件查询轮询）、最后一次等待或 GetData
 * 的返回值与 GetDeviceRemovedReason 的返回值，以及这次的处理。
 * 计数与写法同 wsi_win32_log_present_fail。 */
enum wsi_win32_copy_wait_note {
   WSI_WIN32_COPY_WAIT_NOTE_SLOW = 0,
   WSI_WIN32_COPY_WAIT_NOTE_TIMEOUT,
   WSI_WIN32_COPY_WAIT_NOTE_DEVICE_LOST,
   WSI_WIN32_COPY_WAIT_NOTE_COUNT,
};

/* 等的是哪一种：栅栏事件的是一次内核等待（改法见 wsi_win32_copy_wait_fence_judge），
 * 事件查询的是建不出栅栏时的退路。 */
static const char *
wsi_win32_copy_wait_how_text(bool fence_event)
{
   return fence_event ? "fence event"
                      : "event query poll";
}

static void
wsi_win32_log_copy_wait(enum wsi_win32_copy_wait_note note,
                        const struct wsi_win32_swapchain *chain,
                        uint32_t image_index, bool fence_event,
                        uint64_t elapsed_ns, uint32_t waits,
                        int32_t status, HRESULT removed_hr)
{
   static uint32_t counts[WSI_WIN32_COPY_WAIT_NOTE_COUNT];
   static const char *const what[WSI_WIN32_COPY_WAIT_NOTE_COUNT] = {
      "still pending, waiting until it completes or the device is removed",
      "not complete at the acquire timeout, returning VK_TIMEOUT or "
      "VK_NOT_READY and keeping the image idle",
      "the D3D11 device is removed, returning VK_ERROR_DEVICE_LOST",
   };

   if (note >= WSI_WIN32_COPY_WAIT_NOTE_COUNT)
      return;

   const uint32_t n = p_atomic_inc_return(&counts[note]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: present: D3D11 copy of swapchain %p image %u after %llu ms in "
           "%u %s wait(s): %s; status 0x%08x, GetDeviceRemovedReason 0x%08x "
           "(this reason %u times)\n",
           (const void *)chain, (unsigned)image_index,
           (unsigned long long)(elapsed_ns / 1000000), (unsigned)waits,
           wsi_win32_copy_wait_how_text(fence_event), what[note],
           (uint32_t)status, (uint32_t)removed_hr, (unsigned)n);
}

/* 等拷贝的每次小结：等了多久、用了几轮、等的是哪一种。
 *
 * 开发板上呈现的 CPU 时间就是这个等待的形状：栅栏事件一路一次呈现只有一轮等待，
 * 轮数大于 1 说明被事件叫醒之后值还没到（别的上下文占着 GPU）或多走了残留的一轮；
 * 写这一行是为了不上 MESA_VK_WSI_DEBUG 也能看到“呈现调用里等了多久、用了几次内核
 * 等待”（本单判据 cpu_per_frame_ms 小于 2）。只在一轮以上时与第 1、10 次、每 1000
 * 次写，正常的一帧一轮不写。 */
static void
wsi_win32_log_copy_wait_done(bool fence_event, uint64_t elapsed_ns,
                             uint32_t waits)
{
   static uint32_t sessions;
   static uint32_t multi_round;

   const uint32_t n = p_atomic_inc_return(&sessions);

   if (waits > 1)
      p_atomic_inc(&multi_round);

   if (waits <= 1 && n != 1 && n != 10 && (n % 1000) != 0)
      return;

   fprintf(stderr,
           "wsi: present: copy waited %llu us in %u %s wait(s) (wait %u, %u "
           "with more than one round)\n",
           (unsigned long long)(elapsed_ns / 1000), (unsigned)waits,
           wsi_win32_copy_wait_how_text(fence_event), (unsigned)n,
           (unsigned)multi_round);
}

/* 窗口改尺寸：链还能用（DWM 拉伸画面），按 Vulkan 规定返回 VK_SUBOPTIMAL_KHR。
 * 写明两边的尺寸，看日志就知道该重建多大。 */
static void
wsi_win32_log_present_resize(uint32_t window_width, uint32_t window_height,
                             uint32_t chain_width, uint32_t chain_height)
{
   static uint32_t count;

   const uint32_t n = p_atomic_inc_return(&count);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: present: the window client area is %ux%u, the swapchain is "
           "%ux%u, returning VK_SUBOPTIMAL_KHR (this reason %u times)\n",
           window_width, window_height, chain_width, chain_height, (unsigned)n);
}

/* 一次 QueryPerformanceCounter 换算成微秒。帧记录里的时刻用它，与 vkswap 的
 * -trace、capprobe 的 -track 同一个时钟，三处的行可以直接按时刻对齐。读不到时
 * 返回 0，调用方写 -。 */
static uint64_t
wsi_win32_qpc_us(void)
{
   LARGE_INTEGER counter;
   LARGE_INTEGER frequency;

   if (!QueryPerformanceCounter(&counter) ||
       !QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
      return 0;

   const uint64_t ticks = (uint64_t)counter.QuadPart;
   const uint64_t per_second = (uint64_t)frequency.QuadPart;

   /* 先除后乘：ticks 直接乘 1000000 会溢出 64 位 */
   return (ticks / per_second) * 1000000 +
          (ticks % per_second) * 1000000 / per_second;
}

/* 日志里的一个整数字段：没有取到时写 -（- 是这个格式里"读不到"的写法）。 */
static void
wsi_win32_number_text(char *text, size_t size, bool ok, uint32_t value)
{
   if (ok)
      snprintf(text, size, "%u", (unsigned)value);
   else
      snprintf(text, size, "-");
}

/* MESA_VK_WSI_DEBUG=frames：每帧一行，写给排查 HDR 交换链的回退式卡顿
 * （看屏台的记录与 vkswap 的 STATS 行区分不了正常与不正常）。字段与格式见
 * hw-present/reference.md 的"帧记录与帧序"。每一帧都写，900 帧约 100 KB。
 *
 * 与 vkswap -trace 的行按 qpc_us 对照：同一帧两边的时刻相差一次呈现的时长。 */
static void
wsi_win32_log_frame(const struct wsi_win32_swapchain *chain,
                    uint32_t frame_seq, uint32_t image_index,
                    uint32_t backbuffer, uint64_t copy_wait_us,
                    uint64_t present_us, HRESULT hr,
                    const struct wsi_win32_frame_order_input *record)
{
   char present_count_text[16];
   char stats_text[48];
   char qpc_text[24];

   wsi_win32_number_text(present_count_text, sizeof(present_count_text),
                         record->present_count_ok, record->present_count);

   if (record->stats_ok) {
      snprintf(stats_text, sizeof(stats_text), "%u,%u,%u",
               (unsigned)record->stats_present_count,
               (unsigned)record->stats_present_refresh_count,
               (unsigned)record->stats_sync_refresh_count);
   } else {
      snprintf(stats_text, sizeof(stats_text), "-");
   }

   const uint64_t qpc_us = wsi_win32_qpc_us();
   if (qpc_us != 0)
      snprintf(qpc_text, sizeof(qpc_text), "%llu", (unsigned long long)qpc_us);
   else
      snprintf(qpc_text, sizeof(qpc_text), "-");

   fprintf(stderr,
           "wsi: frame %u image %u backbuffer %u/%u copy_wait_us %llu "
           "present_us %llu present1 0x%08x last_present_count %s stats %s "
           "qpc_us %s\n",
           (unsigned)frame_seq, (unsigned)image_index, (unsigned)backbuffer,
           (unsigned)chain->dxgi11_buffer_count,
           (unsigned long long)copy_wait_us, (unsigned long long)present_us,
           (uint32_t)hr, present_count_text, stats_text, qpc_text);
}

/* MESA_VK_WSI_DEBUG=frames：帧序不对时另写一行，带上一帧与这一帧的记录。
 * 按 wsi_win32_frame_order_log 的次数节奏写，k 是这个判定值的累计次数。 */
static void
wsi_win32_log_frame_order(const struct wsi_win32_swapchain *chain,
                          uint32_t frame_seq,
                          const struct wsi_win32_frame_order_input *previous,
                          const struct wsi_win32_frame_order_input *current,
                          enum wsi_win32_frame_order order, uint32_t times)
{
   char previous_backbuffer[16];
   char previous_present_count[16];
   char current_present_count[16];
   char previous_stats_count[16];
   char current_stats_count[16];

   const bool has_previous = previous != NULL && previous->valid;

   wsi_win32_number_text(previous_backbuffer, sizeof(previous_backbuffer),
                         has_previous,
                         has_previous ? previous->backbuffer : 0);
   wsi_win32_number_text(previous_present_count, sizeof(previous_present_count),
                         has_previous && previous->present_count_ok,
                         has_previous ? previous->present_count : 0);
   wsi_win32_number_text(current_present_count, sizeof(current_present_count),
                         current->present_count_ok, current->present_count);
   wsi_win32_number_text(previous_stats_count, sizeof(previous_stats_count),
                         has_previous && previous->stats_ok,
                         has_previous ? previous->stats_present_count : 0);
   wsi_win32_number_text(current_stats_count, sizeof(current_stats_count),
                         current->stats_ok, current->stats_present_count);

   fprintf(stderr,
           "wsi: frame order: swapchain %p frame %u: %s (previous backbuffer "
           "%s, this backbuffer %u of %u; previous present count %s, this %s; "
           "previous stats present count %s, this %s) (this reason %u times)\n",
           (const void *)chain, (unsigned)frame_seq,
           wsi_win32_frame_order_reason(order), previous_backbuffer,
           (unsigned)current->backbuffer, (unsigned)current->buffer_count,
           previous_present_count, current_present_count, previous_stats_count,
           current_stats_count, (unsigned)times);
}

/* MESA_VK_WSI_DEBUG=copysync：进程第一次在硬件路线上等拷贝完成时写一行，
 * 说明这一行开关做了什么、它为什么只是诊断。 */
static void
wsi_win32_log_copysync(void)
{
   static uint32_t count;

   if (p_atomic_inc_return(&count) != 1)
      return;

   fprintf(stderr,
           "wsi: MESA_VK_WSI_DEBUG=copysync: every frame waits for its D3D11 "
           "copy to finish before Present1 (diagnostic; adds one CPU wait per "
           "frame)\n");
}

/* 软件路线的链上请求了 FIFO_LATEST_READY：按 FIFO 呈现。呈现模式表只在硬件
 * 路线可用时报告这一项；建链时硬件路线失败而退回软件路线时，表已经报过它。
 * 同一个进程里按这个原因计次：第一次写完整原因，第 10 次与 100 的倍数次再写
 * 一行带次数，其余次数只计数。 */
static void
wsi_win32_log_latest_ready_software(struct wsi_win32_swapchain *chain)
{
   static uint32_t count;

   const uint32_t n = p_atomic_inc_return(&count);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: swapchain %p: FIFO_LATEST_READY requested but the swapchain "
           "uses the software route (the hardware route is not available), "
           "presenting as FIFO (this reason %u times)\n",
           (const void *)chain, (unsigned)n);
}

/* 进程所在会话号。0 是服务会话，不能呈现：开发板上首次
 * CreateSwapChainForComposition 在会话 0 返回 0x887A0022。查不到记 -1，按不能
 * 呈现处理。 */
static int32_t
wsi_win32_session_id(void)
{
   DWORD session = 0;

   if (!ProcessIdToSessionId(GetCurrentProcessId(), &session))
      return -1;

   return (int32_t)session;
}

/* 物理设备报的适配器 LUID。panvk 把打包的 LUID 原样放进 deviceLUID
 * 字段。 */
static bool
wsi_win32_device_luid(VkPhysicalDevice physical_device, LUID *luid)
{
   VK_FROM_HANDLE(vk_physical_device, pdevice, physical_device);

   if (!pdevice->properties.deviceLUIDValid)
      return false;

   STATIC_ASSERT(VK_LUID_SIZE == sizeof(*luid));
   memcpy(luid, pdevice->properties.deviceLUID, sizeof(*luid));

   return true;
}

typedef HRESULT(WINAPI *PFN_WIN32_CREATE_D3D11_DEVICE)(
   IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *,
   UINT, UINT, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

/* 在给定适配器上建 D3D11 设备，并判它是不是 WARP。 */
static HRESULT
wsi_win32_create_d3d11_device(IDXGIAdapter1 *adapter,
                              ID3D11Device **out_device,
                              ID3D11DeviceContext **out_context,
                              bool *out_is_warp)
{
   /* d3d11.dll 动态取：vulkan_panfrost 不链 d3d11.lib。设备建好后模块不能卸载
    * （COM 对象的虚表在模块里），所以这里不 FreeLibrary。 */
   HMODULE mod = LoadLibraryA("d3d11.dll");
   if (!mod)
      return HRESULT_FROM_WIN32(GetLastError());

   PFN_WIN32_CREATE_D3D11_DEVICE create_device =
      (PFN_WIN32_CREATE_D3D11_DEVICE)(void *)GetProcAddress(mod,
                                                           "D3D11CreateDevice");
   if (!create_device)
      return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);

   /* 功能等级只要 10_1：D3D 用户态驱动缺省报 D3D11.1 接口、功能等级 10_1，
    * 两种接口都能用。传显式适配器时驱动类型必须是 UNKNOWN。 */
   const D3D_FEATURE_LEVEL levels[] = {
      D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0,
   };
   D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
   HRESULT hr = create_device(adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL,
                              D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                              ARRAY_SIZE(levels), D3D11_SDK_VERSION,
                              out_device, &level, out_context);
   if (FAILED(hr))
      return hr;

   /* WARP 判定以设备自己的适配器为准：允许列表没放行时用户态驱动给的是 WARP。
    * 查不到设备自己的适配器就判不出适配器类型，按 WARP 处理：判定不了的设备
    * 不能走硬件路径。 */
   IDXGIDevice *dxgi_device = NULL;
   hr = (*out_device)->QueryInterface(IID_PPV_ARGS(&dxgi_device));
   if (FAILED(hr)) {
      *out_is_warp = true;
      return S_OK;
   }

   IDXGIAdapter *device_adapter = NULL;
   if (SUCCEEDED(dxgi_device->GetAdapter(&device_adapter))) {
      IDXGIAdapter1 *device_adapter1 = NULL;
      bool is_warp = false;

      if (SUCCEEDED(device_adapter->QueryInterface(
             IID_PPV_ARGS(&device_adapter1)))) {
         DXGI_ADAPTER_DESC1 desc1;

         if (SUCCEEDED(device_adapter1->GetDesc1(&desc1)))
            is_warp = (desc1.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 ||
                      desc1.VendorId == 0x1414;   /* Microsoft 基本呈现适配器 */
         device_adapter1->Release();
      } else {
         DXGI_ADAPTER_DESC desc;

         if (SUCCEEDED(device_adapter->GetDesc(&desc)))
            is_warp = desc.VendorId == 0x1414;
      }

      *out_is_warp = is_warp;
      device_adapter->Release();
   } else {
      /* 同上：取不到适配器也判不出来，按 WARP 处理 */
      *out_is_warp = true;
   }
   dxgi_device->Release();

   return S_OK;
}

/* rk3588gpu-win：建等拷贝完成用的栅栏。
 *
 * ID3D11Fence 与 ID3D11DeviceContext4::Signal 在 Windows 10 1809 起才有
 * [SDK: um/d3d11_3.h 的 ID3D11Fence、um/d3d11_4.h 的 ID3D11Device5::CreateFence
 * 与 ID3D11DeviceContext4::Signal]；取不到或建不出都不算建链失败，只是等拷贝退回
 * 逐个事件查询加轮询，呈现照常。失败写一行原因（按原因计数）。 */
static void
wsi_win32_ctx_create_fence(struct wsi_win32_d3d11_ctx *ctx)
{
   if (FAILED(ctx->device->QueryInterface(IID_PPV_ARGS(&ctx->device5))) ||
       ctx->device5 == NULL) {
      wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY,
                                 E_NOINTERFACE);
      return;
   }

   if (FAILED(ctx->context->QueryInterface(IID_PPV_ARGS(&ctx->context4))) ||
       ctx->context4 == NULL) {
      wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY,
                                 E_NOINTERFACE);
      return;
   }

   const HRESULT hr = ctx->device5->CreateFence(0, D3D11_FENCE_FLAG_NONE,
                                                IID_PPV_ARGS(&ctx->fence));
   if (FAILED(hr) || ctx->fence == NULL)
      wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY, hr);
}

/* 建一个即时上下文，引用计数从 1 开始（设备级那一份归 wsi 自己，每条链建链时
 * 再加一份）。ctx 是调用方先分配好的零值结构，本函数接管它；为空时在这里分配。
 * 任一步失败都放掉已建的部分（含结构本身），返回失败的那一步的返回码。 */
static HRESULT
wsi_win32_ctx_create(struct wsi_win32 *wsi, IDXGIAdapter1 *adapter,
                     struct wsi_win32_d3d11_ctx *ctx,
                     struct wsi_win32_d3d11_ctx **out_ctx, bool *out_is_warp)
{
   if (ctx == NULL)
      ctx = (struct wsi_win32_d3d11_ctx *)vk_zalloc(
         wsi->alloc, sizeof(*ctx), 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (ctx == NULL)
      return E_OUTOFMEMORY;

   ctx->alloc = wsi->alloc;

   if (mtx_init(&ctx->mutex, mtx_plain) != thrd_success) {
      vk_free(wsi->alloc, ctx);
      return E_FAIL;
   }

   *out_is_warp = false;
   HRESULT hr = wsi_win32_create_d3d11_device(adapter, &ctx->device,
                                              &ctx->context, out_is_warp);
   if (FAILED(hr)) {
      /* 保持不变：建设备失败时若仍取到了对象，按上下文、设备的次序放掉 */
      if (ctx->context)
         ctx->context->Release();
      if (ctx->device)
         ctx->device->Release();
      mtx_destroy(&ctx->mutex);
      vk_free(wsi->alloc, ctx);
      return hr;
   }

   wsi_win32_ctx_create_fence(ctx);

   ctx->refs = 1;
   ctx->protected_mt = false;
   *out_ctx = ctx;
   return S_OK;
}

/* 在 DXGI 工厂里找 LUID 对得上的适配器。找不到时返回 DXGI_ERROR_NOT_FOUND，
 * 由选路把它记成 DXGI 工厂那一步的返回码。 */
static HRESULT
wsi_win32_find_adapter(IDXGIFactory4 *factory, const LUID *luid,
                       IDXGIAdapter1 **out_adapter)
{
   for (UINT i = 0;; i++) {
      IDXGIAdapter1 *adapter = NULL;
      HRESULT hr = factory->EnumAdapters1(i, &adapter);

      if (FAILED(hr))
         return hr;

      DXGI_ADAPTER_DESC1 desc;
      hr = adapter->GetDesc1(&desc);
      if (FAILED(hr)) {
         adapter->Release();
         return hr;
      }

      if (memcmp(&desc.AdapterLuid, luid, sizeof(*luid)) == 0) {
         *out_adapter = adapter;
         return S_OK;
      }

      adapter->Release();
   }
}

/* DComp 设备在建 WSI 时创建，函数体在文件末尾 */
static IDCompositionDevice *dcomp_get_device(void);

/* 在本适配器的输出里找 DXGI_OUTPUT_DESC::Monitor 等于 monitor 的那个。用格式查询
 * 用的 DXGI 工厂（IsCurrent 为假时由它重建），按物理设备报的 LUID 找适配器。
 * 找到时 out_output 非空就交一份引用给调用方，out_rect 非空就写该输出的桌面
 * 矩形（口径与 GetWindowRect、wsi_win32_fse_rect 相同）。找不到或任一步失败都
 * 返回 false，调用方按“显示器不属于本适配器”处理。 */
static bool
wsi_win32_fse_output_find(struct wsi_win32 *wsi, HMONITOR monitor,
                          IDXGIOutput **out_output,
                          struct wsi_win32_fse_rect *out_rect)
{
   if (monitor == NULL)
      return false;

   LUID luid = { 0 };
   if (!wsi_win32_device_luid(wsi->physical_device, &luid))
      return false;

   bool found = false;
   IDXGIFactory1 *factory = NULL;

   mtx_lock(&wsi->color_mutex);
   if (SUCCEEDED(wsi_win32_color_factory_get(wsi, &factory))) {
      for (UINT a = 0;; a++) {
         IDXGIAdapter1 *adapter = NULL;

         if (factory->EnumAdapters1(a, &adapter) != S_OK)
            break;

         DXGI_ADAPTER_DESC1 adapter_desc;
         if (FAILED(adapter->GetDesc1(&adapter_desc))) {
            adapter->Release();
            break;
         }

         if (memcmp(&adapter_desc.AdapterLuid, &luid, sizeof(luid)) != 0) {
            adapter->Release();
            continue;
         }

         for (UINT o = 0;; o++) {
            IDXGIOutput *output = NULL;

            if (adapter->EnumOutputs(o, &output) != S_OK)
               break;

            DXGI_OUTPUT_DESC desc;
            if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor) {
               found = true;
               if (out_rect != NULL) {
                  out_rect->left = desc.DesktopCoordinates.left;
                  out_rect->top = desc.DesktopCoordinates.top;
                  out_rect->right = desc.DesktopCoordinates.right;
                  out_rect->bottom = desc.DesktopCoordinates.bottom;
               }
               if (out_output != NULL)
                  *out_output = output;
               else
                  output->Release();
               break;
            }

            output->Release();
         }

         adapter->Release();
         break;
      }
   }
   mtx_unlock(&wsi->color_mutex);

   return found;
}

/* 全屏独占此刻能不能用：四项交给 wsi_win32_fse_supported。显示器取 pNext 链上的
 * VkSurfaceFullScreenExclusiveWin32InfoEXT::hmonitor，没有时取窗口所在的显示器
 * （缺那个结构是应用的用法错误，驱动不崩溃）。硬件路线不可用、不在用户会话或
 * 找不到显示器时不再枚举输出。 */
static bool
wsi_win32_fse_supported_for(struct wsi_win32 *wsi, HWND hwnd,
                            const VkSurfaceFullScreenExclusiveWin32InfoEXT *win32_info)
{
   const bool hw_ok = wsi_win32_hw_expected(wsi);
   const bool session_ok = wsi_win32_session_id() > 0;
   HMONITOR monitor = win32_info != NULL ? win32_info->hmonitor : NULL;

   if (monitor == NULL)
      monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);

   if (!hw_ok || !session_ok || monitor == NULL)
      return false;

   return wsi_win32_fse_supported(hw_ok, session_ok, true,
                                  wsi_win32_fse_output_find(wsi, monitor, NULL,
                                                            NULL));
}

static HWND wsi_win32_chain_hwnd(const struct wsi_win32_swapchain *chain);

/* 全屏独占的日志：建链选窗口或合成、取得、放掉、丢失、接管、建链失败各写一行。
 * 计数按“原因”分键：每种 note 是一条实际原因，同一处出口下有几个不同条件时各用
 * 一个键。不同原因的计数互不影响，一个原因出现时不会被另一个原因已经写过而挡
 * 掉，计数也就是这一条原因的次数。detail 由调用方按各自的原因拼好（对象、字段与
 * 取值），为空时省略。同一原因只写第一次、第 10 次与 100 的倍数次。字符串用英
 * 文：经 ssh 传回的中文会乱码。 */
enum wsi_win32_fse_note {
   /* 建链选定的种类 */
   WSI_WIN32_FSE_NOTE_CHAIN_WINDOW = 0,
   WSI_WIN32_FSE_NOTE_CHAIN_COMPOSITION,
   /* 选链失败：没有显示器、硬件路线不可用、显示器不属于本适配器、图像尺寸不符 */
   WSI_WIN32_FSE_NOTE_BUILD_FAIL_NO_MONITOR,
   WSI_WIN32_FSE_NOTE_BUILD_FAIL_HW_ROUTE,
   WSI_WIN32_FSE_NOTE_BUILD_FAIL_NO_OUTPUT,
   WSI_WIN32_FSE_NOTE_BUILD_FAIL_EXTENT,
   /* 建窗口交换链在某个步骤失败 */
   WSI_WIN32_FSE_NOTE_BUILD_FAIL_CREATE,
   /* 窗口已有 Vulkan 窗口交换链：没给 oldSwapchain、给的不是那一条 */
   WSI_WIN32_FSE_NOTE_NATIVE_IN_USE_NO_OLD,
   WSI_WIN32_FSE_NOTE_NATIVE_IN_USE_OTHER_OLD,
   /* 取得失败的各条原因与两步失败后的回滚 */
   WSI_WIN32_FSE_NOTE_ACQUIRE_NOT_WINDOW,
   WSI_WIN32_FSE_NOTE_ACQUIRE_RETIRED,
   WSI_WIN32_FSE_NOTE_ACQUIRE_WINDOW_GONE,
   WSI_WIN32_FSE_NOTE_ACQUIRE_DEVICE_LOST,
   WSI_WIN32_FSE_NOTE_ACQUIRE_ALREADY,
   WSI_WIN32_FSE_NOTE_ACQUIRE_NO_OUTPUT,
   WSI_WIN32_FSE_NOTE_ACQUIRE_OK,
   WSI_WIN32_FSE_NOTE_ACQUIRE_FAIL,
   WSI_WIN32_FSE_NOTE_ACQUIRE_ROLLBACK_OK,
   WSI_WIN32_FSE_NOTE_ACQUIRE_ROLLBACK_FAIL,
   /* 放掉的四条原因与两个步骤的实际结果 */
   WSI_WIN32_FSE_NOTE_RELEASE_NOT_WINDOW,
   WSI_WIN32_FSE_NOTE_RELEASE_RETIRED,
   WSI_WIN32_FSE_NOTE_RELEASE_NOT_ACQUIRED,
   WSI_WIN32_FSE_NOTE_RELEASE_SET_FAIL_KEPT,
   WSI_WIN32_FSE_NOTE_RELEASE_RESIZE_FAIL_CLEARED,
   WSI_WIN32_FSE_NOTE_RELEASE_DONE,
   /* 丢失：呈现前判定的两种与 Present1 之后按 INVALID_CALL 复判的一种 */
   WSI_WIN32_FSE_NOTE_MODE_LOST_NOT_ACQUIRED,
   WSI_WIN32_FSE_NOTE_MODE_LOST_BEFORE_PRESENT,
   WSI_WIN32_FSE_NOTE_MODE_LOST_AFTER_PRESENT,
   /* 其它 */
   WSI_WIN32_FSE_NOTE_TAKEOVER,
   WSI_WIN32_FSE_NOTE_STATE_UNKNOWN,
   WSI_WIN32_FSE_NOTE_DESTROY_STATE_UNKNOWN,
   WSI_WIN32_FSE_NOTE_DESTROY_EXIT_FAIL,
   WSI_WIN32_FSE_NOTE_COUNT,
};

static const char *const wsi_win32_fse_what[WSI_WIN32_FSE_NOTE_COUNT] = {
   "the swapchain is a window swapchain for exclusive full-screen",
   "the swapchain is a composition swapchain",
   "no monitor: the Win32Info is missing and the window has none",
   "the hardware present route is not available",
   "the monitor has no DXGI output on this adapter",
   "the image extent differs from the monitor rectangle",
   "building the window swapchain failed",
   "the window already has a window swapchain and oldSwapchain is "
   "VK_NULL_HANDLE",
   "oldSwapchain is not the window swapchain of this surface",
   "the swapchain is not an application controlled window swapchain",
   "the swapchain is retired or has no DXGI swapchain",
   "the window of the swapchain is gone",
   "the swapchain device is lost",
   "the swapchain already holds exclusive full-screen",
   "the monitor has no DXGI output on this adapter",
   "acquire full-screen exclusive mode",
   "acquire full-screen exclusive mode",
   "the acquire failed and the rollback to windowed succeeded",
   "the acquire failed and the rollback to windowed failed",
   "the swapchain is not an application controlled window swapchain",
   "the swapchain is retired or has no DXGI swapchain",
   "the swapchain does not hold exclusive full-screen",
   "SetFullscreenState(FALSE) failed, the swapchain is still treated as "
   "full-screen",
   "SetFullscreenState(FALSE) succeeded but ResizeBuffers failed, the "
   "swapchain is windowed",
   "release full-screen exclusive mode",
   "the swapchain does not hold exclusive full-screen",
   "present lost full-screen exclusive mode before Present1",
   "present lost full-screen exclusive mode after Present1",
   "take over the window swapchain of the old swapchain",
   "GetFullscreenState failed, treating the swapchain as still full-screen",
   "GetFullscreenState failed at destroy, treating the swapchain as possibly "
   "full-screen",
   "SetFullscreenState(FALSE) failed at destroy, the swapchain may still be "
   "full-screen",
};

static uint32_t wsi_win32_fse_counts[WSI_WIN32_FSE_NOTE_COUNT];

/* 这一次出现要不要写一行。返回值是要写的那一行的次数，0 表示不写。 */
static uint32_t
wsi_win32_fse_mark(enum wsi_win32_fse_note note)
{
   if ((unsigned)note >= WSI_WIN32_FSE_NOTE_COUNT)
      return 0;

   const uint32_t n = p_atomic_inc_return(&wsi_win32_fse_counts[note]);
   return n == 1 || n == 10 || (n % 100) == 0 ? n : 0;
}

/* 窗口是否在前台、有无键盘焦点。前台用 GetForegroundWindow 比窗口句柄；键盘焦点
 * 按窗口所在线程的 GUITHREADINFO::hwndFocus 取（GetFocus 只对调用线程自己的消息
 * 队列有效，跨线程取不到）。取不到时写 unknown，不让日志本身失败。 */
static void
wsi_win32_fse_focus_words(HWND hwnd, const char **foreground, const char **focus)
{
   GUITHREADINFO info;

   *foreground = "unknown";
   *focus = "unknown";

   if (hwnd == NULL || !IsWindow(hwnd))
      return;

   *foreground = GetForegroundWindow() == hwnd ? "yes" : "no";

   memset(&info, 0, sizeof(info));
   info.cbSize = sizeof(info);
   const DWORD tid = GetWindowThreadProcessId(hwnd, NULL);
   if (tid != 0 && GetGUIThreadInfo(tid, &info))
      *focus = info.hwndFocus == hwnd ? "yes" : "no";
}

static void
wsi_win32_log_fse_line(enum wsi_win32_fse_note note,
                       const struct wsi_win32_swapchain *chain,
                       const char *step, int32_t hr, const char *detail,
                       VkResult result, uint32_t n)
{
   const bool has_detail = detail != NULL && detail[0] != '\0';

   fprintf(stderr,
           "wsi: swapchain %p full screen exclusive: %s, step %s, hwnd %p, "
           "monitor %p, HRESULT 0x%08x, VkResult %d%s%s "
           "(this reason %u times)\n",
           (const void *)chain, wsi_win32_fse_what[note],
           step != NULL ? step : "no step",
           (void *)(chain != NULL ?
                       (chain->wnd != NULL ? chain->wnd :
                        (chain->surface != NULL ? chain->surface->base.hwnd :
                         NULL)) : NULL),
           (void *)(chain != NULL ? chain->fse_monitor : NULL),
           (uint32_t)hr, (int)result,
           has_detail ? ", " : "", has_detail ? detail : "",
           (unsigned)n);
}

static void
wsi_win32_log_fse(enum wsi_win32_fse_note note,
                  const struct wsi_win32_swapchain *chain, const char *step,
                  int32_t hr, const char *detail, VkResult result)
{
   const uint32_t n = wsi_win32_fse_mark(note);

   if (n != 0)
      wsi_win32_log_fse_line(note, chain, step, hr, detail, result, n);
}

/* 取得与放掉的日志：补上两步的返回码与窗口是否前台、有无键盘焦点。没有键盘焦点
 * 或窗口被遮挡时 SetFullscreenState 返回 NOT_CURRENTLY_AVAILABLE，靠这两项才能
 * 判出是哪个条件。steps_run 为假表示还没走到这两步，返回码写 not called。 */
static void
wsi_win32_log_fse_steps(enum wsi_win32_fse_note note,
                        const struct wsi_win32_swapchain *chain,
                        const char *step, const char *extra, bool steps_run,
                        int32_t hr_set, int32_t hr_resize, VkResult result)
{
   char detail[320];
   const char *foreground;
   const char *focus;

   const uint32_t n = wsi_win32_fse_mark(note);
   if (n == 0)
      return;

   wsi_win32_fse_focus_words(wsi_win32_chain_hwnd(chain), &foreground, &focus);

   char steps[224];
   if (steps_run)
      snprintf(steps, sizeof steps,
               "SetFullscreenState 0x%08x, ResizeBuffers 0x%08x",
               (uint32_t)hr_set, (uint32_t)hr_resize);
   else
      snprintf(steps, sizeof steps,
               "SetFullscreenState not called, ResizeBuffers not called");

   snprintf(detail, sizeof detail, "%s, foreground %s, keyboard focus %s%s%s",
            steps, foreground, focus,
            extra != NULL && extra[0] != '\0' ? ", " : "",
            extra != NULL && extra[0] != '\0' ? extra : "");

   wsi_win32_log_fse_line(note, chain, step, hr_set, detail, result, n);
}

/* 让一条窗口链退休：退出独占、放掉 DXGI 交换链，再在自己的即时上下文上
 * ClearState 加 Flush（翻转模型链释放之后必须强制销毁，否则下一次在同一
 * 窗口上建链会失败）。释放放在上下文清除之前，Flush 把延迟销毁推完。被接管的
 * 链没有这两样，按空跳过；退休之后它的取图像与呈现按 OUT_OF_DATE 返回。 */
static void
wsi_win32_fse_retire_window_chain(struct wsi_win32_swapchain *chain)
{
   if (chain == NULL || chain->fse_retired)
      return;

   IDXGISwapChain3 *dxgi;

   mtx_lock(&chain->fse_mutex);
   mtx_lock(&chain->present_progress_mutex);
   dxgi = chain->dxgi11;
   chain->dxgi11 = NULL;
   chain->fse_acquired = false;
   chain->fse_retired = true;
   if (chain->status == VK_SUCCESS)
      chain->status = VK_ERROR_OUT_OF_DATE_KHR;
   mtx_unlock(&chain->present_progress_mutex);

   if (dxgi != NULL) {
      /* 全屏状态下不得释放交换链：先退出全屏，再放掉 DXGI 对象 */
      dxgi->SetFullscreenState(FALSE, NULL);
      dxgi->Release();

      /* 翻转模型链释放之后必须强制销毁，否则下一次在同一窗口上建链会失败。
       * 释放在前、Flush 在后，把延迟销毁推完。 */
      if (chain->ctx != NULL && chain->ctx->context != NULL) {
         chain->ctx->context->ClearState();
         chain->ctx->context->Flush();
      }
   }

   mtx_unlock(&chain->fse_mutex);
}


/* 设备级建立：先预判，过了再建 DXGI 工厂、适配器、DComp 设备、D3D11 设备，
 * 然后选路。任一步失败只记进 steps，建链不因此失败：会话 0 与失败退回都要能
 * 继续用软件路径。预判不过时不建 D3D11 设备（DXGI 工厂与 DComp 设备只为 dozen
 * 的 D3D12 路径建）；MESA_VK_WSI_DEBUG=sw 时什么都不建，不变。
 *
 * 唯一的例外是即时上下文结构的分配（经实例的分配回调）：分不到时什么都不建，
 * 返回 VK_ERROR_OUT_OF_HOST_MEMORY，由调用方让这次建链失败、下次建链重做。 */
static VkResult
wsi_win32_init_present(struct wsi_win32 *wsi)
{
   struct wsi_win32_present_steps *steps = &wsi->d3d11.steps;
   const bool can_import = wsi->wsi->win32.import_image_memory_d3d11 != NULL;
   LUID luid = { 0 };

   memset(steps, 0, sizeof(*steps));
   wsi->d3d11.session_id = wsi_win32_session_id();
   wsi->d3d11.luid_valid = wsi_win32_device_luid(wsi->physical_device, &luid);

   const struct wsi_win32_present_route precheck =
      wsi_win32_precheck_present_route(wsi->wsi->sw, wsi->d3d11.session_id,
                                       wsi->d3d11.luid_valid, can_import);
   const struct wsi_win32_present_plan plan = wsi_win32_present_plan_for(
      wsi->wsi->sw, precheck.reason,
      wsi->wsi->win32.get_d3d12_command_queue != NULL);

   /* 即时上下文的结构先于任何 DXGI 对象分配：分配失败若照旧记成"建 D3D11 设备
    * 失败"，选路就判成软件并且不再重做，一次分配失败会让整个实例此后只走软件
    * 路线（simulate_oom 的第一次建链就是全部分配失败，此后 10 位格式的建链都回
    * VK_ERROR_INITIALIZATION_FAILED）。这时还没建任何对象，不用收尾。 */
   struct wsi_win32_d3d11_ctx *ctx_mem = NULL;
   if (plan.d3d11_device) {
      ctx_mem = (struct wsi_win32_d3d11_ctx *)vk_zalloc(
         wsi->alloc, sizeof(*ctx_mem), 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
      if (ctx_mem == NULL)
         return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   IDXGIAdapter1 *adapter = NULL;

   if (plan.dxgi_factory) {
      wsi->dxgi.factory = dxgi_get_factory(WSI_DEBUG & WSI_DEBUG_DXGI);
      steps->dxgi_factory = wsi->dxgi.factory ? S_OK : E_FAIL;

      /* 预判过了才走到 d3d11_device，那时 LUID 一定有 */
      if (wsi->dxgi.factory && plan.d3d11_device)
         steps->dxgi_factory =
            (int32_t)wsi_win32_find_adapter(wsi->dxgi.factory, &luid, &adapter);
   }

   /* DComp 设备与适配器查找分开建：dozen 的 D3D12 路径也要它，按 LUID 找
    * 不到适配器不该把它一并关掉。失败只记进 steps->dcomp，由选路定路径。 */
   if (plan.dcomp) {
      wsi->dxgi.dcomp = dcomp_get_device();
      steps->dcomp = wsi->dxgi.dcomp ? S_OK : E_FAIL;
   }

   /* 适配器没找到就不建上下文：选路已按 DXGI 工厂那一步退回，建了也要放掉 */
   if (plan.d3d11_device && adapter && steps->dcomp == S_OK) {
      steps->d3d11_device = (int32_t)wsi_win32_ctx_create(
         wsi, adapter, ctx_mem, &wsi->d3d11.ctx, &steps->device_is_warp);
      ctx_mem = NULL;   /* 已交给 wsi_win32_ctx_create，失败时由它放掉 */
   }

   /* 没走到建上下文（工厂、适配器或 DComp 失败）时结构没用上 */
   vk_free(wsi->alloc, ctx_mem);

   if (adapter)
      adapter->Release();

   wsi->d3d11.route = wsi_win32_decide_present_route(
      wsi->wsi->sw, wsi->d3d11.session_id, wsi->d3d11.luid_valid, can_import,
      steps);

   /* 不走 D3D11 路径就放掉这一份引用（没有链时它是最后一份，归零时放设备与
    * 上下文）。工厂与 DComp 设备留着：dozen 的 D3D12 路径还要求
    * get_d3d12_command_queue，与本路径互不相干。 */
   if (wsi->d3d11.route.path != WSI_WIN32_PRESENT_D3D11) {
      wsi_win32_ctx_unref(wsi->d3d11.ctx);
      wsi->d3d11.ctx = NULL;
   }

   wsi_win32_log_route("device", wsi->d3d11.session_id, &wsi->d3d11.route);

   return VK_SUCCESS;
}

/* 第一次建链时做一次设备级建立。放在建链而不是 wsi_device_init 里，原因有二：
 * 驱动在 wsi_device_init 返回后才挂导入回调；只做计算的进程（不建交换链）
 * 不该为呈现建 D3D11 设备，开发板那一次在枚举物理设备时就花了约 2.2 秒
 * 上下文结构分配失败时不算做过：这次建链回内存不足，下次建链重做。 */
static VkResult
wsi_win32_ensure_present(struct wsi_win32 *wsi)
{
   VkResult result = VK_SUCCESS;

   mtx_lock(&wsi->present_mutex);
   if (!wsi->present_inited) {
      result = wsi_win32_init_present(wsi);
      wsi->present_inited = result == VK_SUCCESS;
   }
   mtx_unlock(&wsi->present_mutex);

   return result;
}

/* 呈现等待的日志与两种让出方式。停滞、限速放行、多余置位、建链退回不带标志、
 * 取初始置位、等句柄失败、取统计失败各写一行，每帧都经过的路径不写日志。计数
 * 写法与本文件其它日志相同（第 1 次写全，第 10 次与 100 的倍数次再写一行带
 * 次数）。字符串用英文：经 ssh 传回的中文会乱码。
 *
 * 窗口状态按现在持有的窗口句柄判：建链中途 chain->wnd 还没设（图像建立时才设），
 * 那时取表面的句柄。 */
static HWND
wsi_win32_chain_hwnd(const struct wsi_win32_swapchain *chain)
{
   if (chain->wnd)
      return chain->wnd;
   if (chain->surface)
      return chain->surface->base.hwnd;

   return NULL;
}

static enum wsi_win32_pwait_window
wsi_win32_pwait_window_state(HWND hwnd)
{
   RECT rect;

   if (hwnd == NULL || !IsWindow(hwnd))
      return WSI_WIN32_PWAIT_WINDOW_DESTROYED;

   if (IsIconic(hwnd))
      return WSI_WIN32_PWAIT_WINDOW_MINIMIZED_OR_EMPTY;

   if (!GetClientRect(hwnd, &rect))
      return WSI_WIN32_PWAIT_WINDOW_DESTROYED;

   if (rect.right <= rect.left || rect.bottom <= rect.top)
      return WSI_WIN32_PWAIT_WINDOW_MINIMIZED_OR_EMPTY;

   return WSI_WIN32_PWAIT_WINDOW_NORMAL;
}

static const char *
wsi_win32_pwait_window_name(enum wsi_win32_pwait_window window)
{
   switch (window) {
   case WSI_WIN32_PWAIT_WINDOW_NORMAL:
      return "normal";
   case WSI_WIN32_PWAIT_WINDOW_MINIMIZED_OR_EMPTY:
      return "minimized or empty client area";
   case WSI_WIN32_PWAIT_WINDOW_DESTROYED:
      return "destroyed";
   default:
      return "unknown";
   }
}

enum wsi_win32_pwait_note {
   WSI_WIN32_PWAIT_NOTE_STALL = 0,
   WSI_WIN32_PWAIT_NOTE_THROTTLE_RELEASE,
   WSI_WIN32_PWAIT_NOTE_SPURIOUS,
   WSI_WIN32_PWAIT_NOTE_LATENCY_FALLBACK,
   WSI_WIN32_PWAIT_NOTE_LATENCY_DRAIN,
   WSI_WIN32_PWAIT_NOTE_EVENT_WAIT,
   WSI_WIN32_PWAIT_NOTE_STATS,
   WSI_WIN32_PWAIT_NOTE_COUNT,
};

static void
wsi_win32_log_pwait(enum wsi_win32_pwait_note note,
                    const struct wsi_win32_swapchain *chain, const char *step,
                    uint64_t target_id, uint32_t presented, uint32_t retired,
                    uint32_t count, int32_t hr)
{
   static uint32_t counts[WSI_WIN32_PWAIT_NOTE_COUNT];
   static const char *const what[WSI_WIN32_PWAIT_NOTE_COUNT] = {
      "no present progress for 2 s, treating the outstanding frames as complete",
      "the throttle released frames after 2 s without progress",
      "a signal arrived with no outstanding frame",
      "rebuilding the composition swapchain without the frame latency waitable object",
      "draining the initial frame latency waitable object signals",
      "WaitForSingleObject on the frame latency waitable object failed, treating the round as no progress",
      "GetFrameStatistics did not give a present count, treating the round as no new count",
   };

   if (note >= WSI_WIN32_PWAIT_NOTE_COUNT)
      return;

   const uint32_t n = p_atomic_inc_return(&counts[note]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: present: swapchain %p present wait: %s, %s; presented %u, "
           "retired %u, target present id %llu, window %s, count %u, "
           "result 0x%08x (this reason %u times)\n",
           (const void *)chain, what[note], step != NULL ? step : "no step",
           (unsigned)presented, (unsigned)retired,
           (unsigned long long)target_id,
           wsi_win32_pwait_window_name(
              wsi_win32_pwait_window_state(wsi_win32_chain_hwnd(chain))),
           (unsigned)count, (uint32_t)hr, (unsigned)n);
}

/* DwmFlush 按需加载：dwmapi.dll 只在合成的显示路线上有。加载失败或调用失败
 * 时按取不到处理，调用方改为 Sleep。不链 dwmapi.lib，与 d3d11 的取法相同。 */
typedef HRESULT(WINAPI *PFN_WSI_WIN32_DWM_FLUSH)(void);

/* FRAME_STATS 来源没有新计数时的等待：剩余时间不足这个值时直接睡到截止时刻，
 * 否则调 DwmFlush。20 ms 取一个刷新周期的量级（开发板实测 60 Hz 下 DwmFlush
 * 平均 32.8 ms，DwmFlush 自己会占到那个时间）。 */
#define WSI_WIN32_PWAIT_DWM_MIN_NS (20ull * 1000 * 1000)

static bool
wsi_win32_dwm_flush(void)
{
   static PFN_WSI_WIN32_DWM_FLUSH fn;
   static bool tried;

   if (!tried) {
      HMODULE module = LoadLibraryA("dwmapi.dll");

      if (module)
         fn = (PFN_WSI_WIN32_DWM_FLUSH)GetProcAddress(module, "DwmFlush");
      tried = true;
   }

   if (fn == NULL)
      return false;

   return SUCCEEDED(fn());
}

/* 取一次帧统计的 PresentCount。DXGI 方法与即时上下文并发是否安全没有参考，
 * 按保守处理：这次调用在即时上下文的锁里单次进行。交换链的指针在
 * present_progress_mutex 里取并加引用，锁外调用之后放引用：独占链的接管会把
 * dxgi11 置空。指针为空或调用失败时返回 false，由调用方按链的状态与
 * 截止时刻收尾。DISJOINT（第一次调用与换显示模式时出现）不算失败，只让本轮
 * 没有新计数。 */
static bool
wsi_win32_stats_read(struct wsi_win32_swapchain *chain, uint32_t *count)
{
   IDXGISwapChain3 *dxgi = NULL;

   mtx_lock(&chain->present_progress_mutex);
   if (chain->dxgi11)
      (dxgi = chain->dxgi11)->AddRef();
   mtx_unlock(&chain->present_progress_mutex);

   if (dxgi == NULL || chain->ctx == NULL) {
      if (dxgi != NULL)
         dxgi->Release();
      return false;
   }

   DXGI_FRAME_STATISTICS stats = {};
   /* 全屏下 Present1 可能等窗口的消息线程，应用若在消息线程上调等待
    * 入口，阻塞取锁会与呈现线程互相等待。这里用 trylock：取不到锁时本轮按没有
    * 新计数处理，下一轮再取。 */
   if (mtx_trylock(&chain->ctx->mutex) != thrd_success) {
      dxgi->Release();
      return false;
   }

   HRESULT hr = dxgi->GetFrameStatistics(&stats);
   mtx_unlock(&chain->ctx->mutex);
   dxgi->Release();

   const enum wsi_win32_pwait_stats status =
      wsi_win32_pwait_stats_status((int32_t)hr);
   if (status != WSI_WIN32_PWAIT_STATS_COUNT) {
      if (status == WSI_WIN32_PWAIT_STATS_FAILED)
         wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_STATS, chain,
                             "GetFrameStatistics", 0, 0, 0, 0, (int32_t)hr);
      return false;
   }

   *count = (uint32_t)stats.PresentCount;
   return true;
}

/* 用一次统计结果推进记账：PresentCount 变化时退回呈现环里键已到达的项、更新
 * completed 与最近进展，并把未完成的帧按已完成处理（独占链不限速，这两个计数
 * 只用于判停滞与写日志）。同一坐标里 PresentCount 就是 GetLastPresentCount，
 * 也就是入列时记下的键。
 *
 * FIFO_LATEST_READY 的链例外：同步间隔 0 时 DXGI 丢弃的帧仍计入
 * GetLastPresentCount、却不计入 PresentCount，被丢弃帧的键永远等不到。这些帧在
 * 其后的帧上屏时已算完成，所以统计一推进就退回当时已入列的全部项（退回键见
 * wsi_win32_pwait_stats_retire_key）。返回是否有新计数。调用方持
 * present_progress_mutex。 */
static bool
wsi_win32_stats_advance(struct wsi_win32_swapchain *chain, uint32_t count,
                        uint64_t now_ns)
{
   if (chain->stats_count_valid && count == chain->stats_count)
      return false;

   chain->stats_count_valid = true;
   chain->stats_count = count;

   const bool latest_ready =
      chain->present.present_mode == VK_PRESENT_MODE_FIFO_LATEST_READY_KHR;
   const uint32_t done_key = wsi_win32_pwait_stats_retire_key(
      count, wsi_win32_pwait_ring_newest_key(&chain->ring), latest_ready);
   const uint64_t done = wsi_win32_pwait_ring_retire(&chain->ring, done_key);
   if (done > chain->completed)
      chain->completed = done;

   for (uint32_t i = 0; i < 16; i++) {
      if (wsi_win32_latency_outstanding(&chain->latency) == 0)
         break;
      wsi_win32_latency_signal(&chain->latency);
   }

   chain->last_progress_ns = now_ns;
   return true;
}

/* FRAME_STATS 来源的一轮：取一次统计，没有新计数时让出（DwmFlush，或睡到截止
 * 时刻；dwmapi.dll 取不到时睡 8 ms）。调用方不持任何锁。 */
static void
wsi_win32_stats_round(struct wsi_win32_swapchain *chain, uint64_t remaining_ns)
{
   uint32_t count = 0;

   if (wsi_win32_stats_read(chain, &count)) {
      const uint64_t now = os_time_get_nano();
      bool advanced;

      mtx_lock(&chain->present_progress_mutex);
      advanced = wsi_win32_stats_advance(chain, count, now);
      mtx_unlock(&chain->present_progress_mutex);

      if (advanced)
         return;
   }

   if (remaining_ns != WSI_WIN32_PWAIT_NO_DEADLINE &&
       remaining_ns < WSI_WIN32_PWAIT_DWM_MIN_NS) {
      const uint64_t ms = (remaining_ns + 999999ull) / 1000000ull;

      Sleep((DWORD)(ms > 0 ? ms : 1));
      return;
   }

   if (!wsi_win32_dwm_flush())
      Sleep(8);
}

/* 取一轮帧延迟等待对象的置位。
 *
 * 置位只能由一个线程取走：两个线程各自等同一个信号量时，置位被一个取走，另一个
 * 会一直等下去。所以 present_progress_mutex 下有一个 pulling 标志决定谁取；
 * 别人在条件变量上等一片。取者离开前必定清标志并广播，由别的线程接手。
 *
 * 持 present_progress_mutex 时不取别的锁、不调 DXGI、不等句柄：等句柄在锁外，
 * 取到之后把已有的置位一并取走（0 超时），再一次加锁记账、退回呈现环、更新
 * 最近进展并广播。WAIT_FAILED 写一行，按没有进展处理。 */
static void
wsi_win32_latency_pull(struct wsi_win32_swapchain *chain, uint32_t slice_ms)
{
   const HANDLE event = chain->latency_event;

   if (event == NULL)
      return;

   mtx_lock(&chain->present_progress_mutex);
   if (chain->pulling) {
      struct timespec abs_time;

      timespec_from_nsec(&abs_time,
                         os_time_get_nano() + (uint64_t)slice_ms * 1000000ull);
      u_cnd_monotonic_timedwait(&chain->present_progress_cond,
                                &chain->present_progress_mutex, &abs_time);
      mtx_unlock(&chain->present_progress_mutex);
      return;
   }
   chain->pulling = true;
   mtx_unlock(&chain->present_progress_mutex);

   uint32_t signals = 0;
   bool wait_failed = false;

   const DWORD wait = WaitForSingleObject(event, slice_ms);
   if (wait == WAIT_OBJECT_0) {
      signals = 1;
      while (WaitForSingleObject(event, 0) == WAIT_OBJECT_0)
         signals++;
   } else if (wait == WAIT_FAILED) {
      wait_failed = true;
   }

   const uint64_t now = os_time_get_nano();
   uint32_t presented, retired, spurious;

   mtx_lock(&chain->present_progress_mutex);
   const uint32_t spurious_before = chain->latency.spurious;

   for (uint32_t i = 0; i < signals; i++)
      wsi_win32_latency_signal(&chain->latency);

   if (signals > 0) {
      const uint64_t done =
         wsi_win32_pwait_ring_retire(&chain->ring, chain->latency.retired);

      if (done > chain->completed)
         chain->completed = done;
      chain->last_progress_ns = now;
   }

   presented = chain->latency.presented;
   retired = chain->latency.retired;
   spurious = chain->latency.spurious - spurious_before;
   chain->pulling = false;
   u_cnd_monotonic_broadcast(&chain->present_progress_cond);
   mtx_unlock(&chain->present_progress_mutex);

   if (spurious != 0)
      wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_SPURIOUS, chain,
                          "latency signal", 0, presented, retired, spurious,
                          0);
   if (wait_failed)
      wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_EVENT_WAIT, chain,
                          "WaitForSingleObject", 0, presented, retired, 0, 0);
}

/* LATENCY 链的限速：带帧延迟等待对象时 Present1 不再隐式等待，排队
 * 深度由这里限住。在等完上一次拷贝之后、取后备缓冲之前调用，以便 Present1 不在
 * 即时上下文的锁里阻塞；不持 ctx->mutex 与 acquire_mutex。
 *
 * 满了就取一轮置位；2 s 没有任何进展时把 retired 推到 presented
 * 并写一行，呈现线程不会永久停住。链状态已是错误时立即返回。 */
static VkResult
wsi_win32_latency_throttle(struct wsi_win32_swapchain *chain)
{
   for (;;) {
      if (chain->status != VK_SUCCESS)
         return chain->status;

      const uint64_t now = os_time_get_nano();
      uint32_t presented, retired, lost;
      bool stalled;

      mtx_lock(&chain->present_progress_mutex);
      if (wsi_win32_latency_can_present(&chain->latency)) {
         mtx_unlock(&chain->present_progress_mutex);
         return VK_SUCCESS;
      }

      stalled = wsi_win32_pwait_stalled(
         now, chain->last_progress_ns,
         wsi_win32_latency_outstanding(&chain->latency));
      lost = 0;

      if (stalled) {
         lost = wsi_win32_latency_resync(&chain->latency);
         chain->last_progress_ns = now;
      }

      presented = chain->latency.presented;
      retired = chain->latency.retired;
      mtx_unlock(&chain->present_progress_mutex);

      if (stalled) {
         wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_THROTTLE_RELEASE, chain,
                             "the next frame is presented", 0, presented,
                             retired, lost, 0);
         continue;
      }

      wsi_win32_latency_pull(chain, WSI_WIN32_PWAIT_SLICE_MAX_MS);
   }
}

/* 等一个呈现标识：vkWaitForPresentKHR 与 vkWaitForPresent2KHR 共用这个函数。
 *
 * 先按 timeout 算截止时刻，在呈现完成的信号量上用剩余时间等（公共层在呈现前的
 * 提交里把时间线的值推到 present_id；合成链与软件路线之外的链也一样）。之后每轮
 * 推进一次来源、按规则头判定：LATENCY 取一轮置位；FRAME_STATS 取一次统计、没有
 * 新计数时让出；IMMEDIATE 或目标还没入列时在条件变量上等一片（呈现线程入列后
 * 广播）。每轮的等待时长按剩余时间向上取整到毫秒，上限 100 ms。
 *
 * 判定出口见 wsi_win32_pwait_judge。链状态是设备丢失、表面丢失、链过期或内存
 * 不足时原值返回；窗口已销毁返回 VK_ERROR_SURFACE_LOST_KHR；截止时刻到了回
 * VK_TIMEOUT；停滞放行返回 VK_SUCCESS 并写一行。timeout 为 UINT64_MAX 时截止时刻
 * 是“不限时”，不溢出。 */
static VkResult
wsi_win32_wait_for_present(struct wsi_swapchain *drv_chain, uint64_t present_id,
                           uint64_t timeout)
{
   struct wsi_win32_swapchain *chain =
      (struct wsi_win32_swapchain *)drv_chain;
   const uint64_t start = os_time_get_nano();
   const uint64_t deadline = wsi_win32_pwait_deadline(start, timeout);

   if (chain->base.present_wait_enabled) {
      const uint64_t remaining = deadline == WSI_WIN32_PWAIT_NO_DEADLINE ?
         WSI_WIN32_PWAIT_NO_DEADLINE :
         (deadline > start ? deadline - start : 0);

      VkResult result = wsi_swapchain_wait_for_present_semaphore(
         &chain->base, present_id, remaining);
      if (result != VK_SUCCESS && result != VK_TIMEOUT)
         return result;
      /* 超时也继续一轮：由下面的判定给出 VK_TIMEOUT 或窗口已销毁等结果 */
   } else {
      /* 链没有开启呈现等待：一代没有打开 presentWait 特性，二代建链没带
       * VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR（VUID-vkWaitForPresentKHR-presentWait-06234、
       * VUID-vkWaitForPresent2KHR-None-10816）。呈现路径不登记完成，规范对这种
       * 调用没有规定结果；判定照旧（结局见 wsi_win32_pwait_off_outcome）。每条链
       * 第一次写一行原因，之后按 wsi_win32_pwait_note_due 计数，否则只看得到每帧
       * 超时或挂住。 */
      const uint32_t n = p_atomic_inc_return(&chain->pwait_off_calls);
      if (wsi_win32_pwait_note_due(n)) {
         fprintf(stderr,
                 "wsi: present: swapchain %p present wait: swapchain created "
                 "without present wait (presentWait feature off and no "
                 "VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR), completion is "
                 "not tracked; %s; target present id %llu, timeout %llu ns "
                 "(this reason %u times on this swapchain)\n",
                 (const void *)chain,
                 wsi_win32_pwait_off_text(
                    wsi_win32_pwait_off_outcome(present_id, deadline)),
                 (unsigned long long)present_id, (unsigned long long)timeout,
                 (unsigned)n);
      }
   }

   for (;;) {
      uint64_t completed, last_pushed, last_progress;
      uint32_t outstanding, presented, retired;

      mtx_lock(&chain->present_progress_mutex);
      completed = chain->completed;
      last_pushed = chain->last_pushed;
      last_progress = chain->last_progress_ns;
      outstanding = wsi_win32_latency_outstanding(&chain->latency);
      presented = chain->latency.presented;
      retired = chain->latency.retired;
      mtx_unlock(&chain->present_progress_mutex);

      /* 独占链被接管之后 DXGI 交换链已移走：没有可推进的来源，按链状态
       * 返回，不在这里永久等。 */
      if (chain->pwait_source == WSI_WIN32_PWAIT_SOURCE_FRAME_STATS) {
         bool has_dxgi;

         mtx_lock(&chain->present_progress_mutex);
         has_dxgi = chain->dxgi11 != NULL;
         mtx_unlock(&chain->present_progress_mutex);

         if (!has_dxgi)
            return chain->status != VK_SUCCESS ? chain->status :
               VK_ERROR_OUT_OF_DATE_KHR;
      }

      const uint64_t now = os_time_get_nano();
      const enum wsi_win32_pwait_window window =
         wsi_win32_pwait_window_state(wsi_win32_chain_hwnd(chain));
      const bool stalled =
         wsi_win32_pwait_stalled(now, last_progress, outstanding);
      const struct wsi_win32_pwait_step step = wsi_win32_pwait_judge(
         present_id, completed, last_pushed, chain->pwait_source, stalled,
         now, deadline, window, chain->status);

      switch (step.reason) {
      case WSI_WIN32_PWAIT_REASON_STALLED:
         wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_STALL, chain,
                             "the wait returns", present_id, presented,
                             retired, outstanding, 0);
         return VK_SUCCESS;
      case WSI_WIN32_PWAIT_REASON_DONE:
      case WSI_WIN32_PWAIT_REASON_OCCLUDED:
         return VK_SUCCESS;
      case WSI_WIN32_PWAIT_REASON_TIMEOUT:
         return VK_TIMEOUT;
      case WSI_WIN32_PWAIT_REASON_SURFACE_LOST:
      case WSI_WIN32_PWAIT_REASON_CHAIN_ERROR:
         return step.result;
      case WSI_WIN32_PWAIT_REASON_NONE:
      default:
         break;
      }

      const uint64_t remaining = deadline == WSI_WIN32_PWAIT_NO_DEADLINE ?
         WSI_WIN32_PWAIT_NO_DEADLINE :
         (now >= deadline ? 0 : deadline - now);
      const uint32_t slice_ms = wsi_win32_pwait_slice_ms(remaining);

      /* 剩余为 0 时不再等：下一轮判定给出 VK_TIMEOUT */
      if (slice_ms == 0)
         continue;

      /* 目标还没入列（或软件路线）没有可推进的来源，等呈现线程广播 */
      if (present_id > last_pushed ||
          chain->pwait_source == WSI_WIN32_PWAIT_SOURCE_IMMEDIATE) {
         struct timespec abs_time;

         timespec_from_nsec(&abs_time,
                            now + (uint64_t)slice_ms * 1000000ull);
         mtx_lock(&chain->present_progress_mutex);
         u_cnd_monotonic_timedwait(&chain->present_progress_cond,
                                   &chain->present_progress_mutex,
                                   &abs_time);
         mtx_unlock(&chain->present_progress_mutex);
         continue;
      }

      if (chain->pwait_source == WSI_WIN32_PWAIT_SOURCE_LATENCY)
         wsi_win32_latency_pull(chain, slice_ms);
      else
         wsi_win32_stats_round(chain, remaining);
   }
}

/* 建应用控制的独占链：窗口交换链（CreateSwapChainForHwnd）。
 *
 * 这条链换用自己的一份 D3D11 设备与即时上下文：全屏切换与 ResizeBuffers 会等
 * 窗口的消息线程，不能与设备级共用那份即时上下文（共用时其它链的拷贝会
 * 跟着停）。私有上下文打开 ID3D11Multithread::SetMultithreadProtected，锁在
 * D3D11 运行时内部；取不到这个接口或设置失败时建链失败（停止条件）。
 *
 * 新建链、接管旧链两种。接管时 DXGI 交换链与私有的即时上下文从旧链移过来，
 * 旧链状态记 OUT_OF_DATE；随后 ResizeBuffers 成新链的尺寸、格式与缓冲数。其余
 * 情况按 FLIP_DISCARD、RENDER_TARGET_OUTPUT、STRETCH、缓冲数
 * MAX2(minImageCount, 2)、Flags 0、没有全屏描述建链。
 *
 * 之后按格式表设置色彩空间（与合成链同一做法），再用交换链 GetParent 取的工厂
 * 调 MakeWindowAssociation(NO_WINDOW_CHANGES | NO_ALT_ENTER)：独占只由 Vulkan
 * 入口控制，DXGI 自己响应 Alt+Enter 会绕过它。任一步失败返回那一步的 HRESULT，
 * 调用方不退回软件路线。 */
static int32_t
wsi_win32_create_window_swapchain(
   struct wsi_win32 *wsi, const VkSwapchainCreateInfoKHR *create_info,
   struct wsi_win32_swapchain *chain, struct wsi_win32_swapchain *old,
   bool takeover, const char **failed_step)
{
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(NULL);
   const DXGI_FORMAT format = chain->color_row >= 0 ?
      (DXGI_FORMAT)entries[chain->color_row].dxgi_format :
      DXGI_FORMAT_B8G8R8A8_UNORM;
   const uint32_t buffers = MAX2(create_info->minImageCount, 2);

   chain->fse_buffer_count = buffers;
   chain->fse_format = (int32_t)format;

   if (!takeover) {
      /* 私有上下文：同一适配器上另建一个 D3D11 设备 */
      LUID luid = { 0 };
      IDXGIAdapter1 *adapter = NULL;

      if (wsi->dxgi.factory == NULL ||
          !wsi_win32_device_luid(wsi->physical_device, &luid)) {
         *failed_step = "looking up the DXGI adapter for the private context";
         return (int32_t)DXGI_ERROR_NOT_FOUND;
      }

      HRESULT hr = wsi_win32_find_adapter(wsi->dxgi.factory, &luid, &adapter);
      if (FAILED(hr)) {
         *failed_step = "finding the DXGI adapter by LUID";
         return (int32_t)hr;
      }

      bool is_warp = false;
      hr = wsi_win32_ctx_create(wsi, adapter, NULL, &chain->ctx, &is_warp);
      adapter->Release();
      if (FAILED(hr)) {
         *failed_step = "creating the private D3D11 device";
         chain->ctx = NULL;
         return (int32_t)hr;
      }

      if (is_warp) {
         wsi_win32_ctx_unref(chain->ctx);
         chain->ctx = NULL;
         *failed_step = "the private D3D11 device is WARP";
         return (int32_t)E_FAIL;
      }

      ID3D11Multithread *multithread = NULL;
      hr = chain->ctx->device->QueryInterface(IID_PPV_ARGS(&multithread));
      if (SUCCEEDED(hr) && multithread == NULL)
         hr = E_POINTER;
      if (SUCCEEDED(hr))
         hr = multithread->SetMultithreadProtected(TRUE);
      if (multithread != NULL)
         multithread->Release();

      if (FAILED(hr)) {
         wsi_win32_ctx_unref(chain->ctx);
         chain->ctx = NULL;
         *failed_step = "ID3D11Multithread::SetMultithreadProtected";
         return (int32_t)hr;
      }

      chain->ctx->protected_mt = true;
   }

   if (takeover) {
      /* 旧链的状态与 DXGI 对象一起在它自己的两把锁里改：呈现线程可能在取帧
       * 统计，等待线程可能正在判定。 */
      mtx_lock(&old->fse_mutex);
      mtx_lock(&old->present_progress_mutex);
      chain->dxgi11 = old->dxgi11;
      old->dxgi11 = NULL;
      chain->ctx = old->ctx;
      old->ctx = NULL;
      chain->fse_acquired = true;
      old->fse_acquired = false;
      old->fse_retired = true;
      old->status = VK_ERROR_OUT_OF_DATE_KHR;
      mtx_unlock(&old->present_progress_mutex);
      mtx_unlock(&old->fse_mutex);

      HRESULT hr = chain->dxgi11->ResizeBuffers(
         buffers, create_info->imageExtent.width,
         create_info->imageExtent.height, format, 0);
      if (FAILED(hr)) {
         *failed_step = "ResizeBuffers on the taken over window swapchain";
         return (int32_t)hr;
      }

      wsi_win32_log_fse(WSI_WIN32_FSE_NOTE_TAKEOVER, chain,
                        "the old window swapchain moved its DXGI swapchain and "
                        "context", (int32_t)S_OK,
                        "the new swapchain holds the exclusive full-screen of the "
                        "old one", VK_SUCCESS);
   } else {
      const DXGI_SWAP_CHAIN_DESC1 desc = {
         create_info->imageExtent.width,
         create_info->imageExtent.height,
         format,
         FALSE,                             /* Stereo */
         { 1, 0 },                          /* SampleDesc */
         DXGI_USAGE_RENDER_TARGET_OUTPUT,   /* 每帧 CopyResource 进后备缓冲 */
         /* flip 模型至少要 2 个缓冲；Vulkan 侧的图像数不必与它相同 */
         buffers,
         DXGI_SCALING_STRETCH,
         DXGI_SWAP_EFFECT_FLIP_DISCARD,
         /* 窗口交换链的 AlphaMode 必须是 UNSPECIFIED（合成链才按 compositeAlpha
          * 映射）；独占时由系统控制显示，不经 dwm 合成 */
         DXGI_ALPHA_MODE_UNSPECIFIED,
         0,
      };

      IDXGISwapChain1 *swapchain1 = NULL;
      HRESULT hr = wsi->dxgi.factory->CreateSwapChainForHwnd(
         (IUnknown *)chain->ctx->device, wsi_win32_chain_hwnd(chain),
         &desc, NULL, NULL, &swapchain1);
      if (FAILED(hr)) {
         *failed_step = "CreateSwapChainForHwnd";
         return (int32_t)hr;
      }

      hr = swapchain1->QueryInterface(IID_PPV_ARGS(&chain->dxgi11));
      swapchain1->Release();
      if (FAILED(hr) || chain->dxgi11 == NULL) {
         if (SUCCEEDED(hr))
            hr = E_POINTER;
         *failed_step = "QueryInterface for IDXGISwapChain3";
         return (int32_t)hr;
      }

      chain->fse_acquired = false;
   }

   if (chain->color_row >= 0 && wsi_win32_color_needs_set(chain->color_row)) {
      const DXGI_COLOR_SPACE_TYPE colorspace =
         (DXGI_COLOR_SPACE_TYPE)entries[chain->color_row].dxgi_colorspace;

      /* 支持位只记录，不作建链成败的依据（与合成链同一做法） */
      UINT support = 0;
      HRESULT support_hr = chain->dxgi11->CheckColorSpaceSupport(colorspace,
                                                                 &support);
      if (FAILED(support_hr) ||
          (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) == 0)
         wsi_win32_log_colorspace_support(chain->color_row, support_hr, support);

      HRESULT hr = chain->dxgi11->SetColorSpace1(colorspace);
      if (FAILED(hr)) {
         *failed_step = "SetColorSpace1";
         return (int32_t)hr;
      }
   }

   /* 工厂取自交换链的 GetParent：MakeWindowAssociation 必须在与目标
    * HWND 那条交换链关联的工厂上调用 */
   IDXGIFactory *parent_factory = NULL;
   HRESULT hr = chain->dxgi11->GetParent(IID_PPV_ARGS(&parent_factory));
   if (FAILED(hr) || parent_factory == NULL) {
      if (SUCCEEDED(hr))
         hr = E_POINTER;
      *failed_step = "GetParent on the window swapchain";
      return (int32_t)hr;
   }

   hr = parent_factory->MakeWindowAssociation(
      wsi_win32_chain_hwnd(chain),
      DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
   parent_factory->Release();
   if (FAILED(hr)) {
      *failed_step = "MakeWindowAssociation";
      return (int32_t)hr;
   }

   /* 独占链按 DXGI 帧统计完成呈现等待（没有帧延迟等待对象），由 DXGI 限速 */
   chain->pwait_source = WSI_WIN32_PWAIT_SOURCE_FRAME_STATS;
   return (int32_t)S_OK;
}

/* 合成交换链这一次：D3D11 设备 → CreateSwapChainForComposition。会话 0 回
 * 0x887A0022（开发板 d3d11probe -presentcaps 的结果），调用方据此退回软件路径。
 *
 * DXGI 格式取链上记下的格式表行；HDR 的两行还要在这个交换链上设置色彩空间
 * （10 位与 FP16 的缺省色彩空间都不是应用要的那个）。flags 由调用方定：启用呈现
 * 等待的链带 DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT，其余为 0。
 * 失败时把失败的那一步写进 *failed_step，返回的 HRESULT 由调用方记进
 * hw_steps->composition_swapchain。 */
static int32_t
wsi_win32_create_composition_swapchain_once(
   struct wsi_win32 *wsi, const VkSwapchainCreateInfoKHR *create_info,
   struct wsi_win32_swapchain *chain, DXGI_ALPHA_MODE alpha_mode,
   uint32_t flags, const char **failed_step)
{
   /* 行号在建链入口查过；-1 只出现在 dozen 的 DXGI 路线上，那条路线不建合成链，
    * 这里作为最后的处理采用 B8G8R8A8_UNORM */
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(NULL);
   const DXGI_FORMAT format = chain->color_row >= 0 ?
      (DXGI_FORMAT)entries[chain->color_row].dxgi_format :
      DXGI_FORMAT_B8G8R8A8_UNORM;

   const DXGI_SWAP_CHAIN_DESC1 desc = {
      create_info->imageExtent.width,
      create_info->imageExtent.height,
      format,
      FALSE,                             /* Stereo */
      { 1, 0 },                          /* SampleDesc */
      DXGI_USAGE_RENDER_TARGET_OUTPUT,   /* 每帧 CopyResource 进后备缓冲 */
      /* flip 模型至少要 2 个缓冲；Vulkan 侧的图像数不必与它相同 */
      MAX2(create_info->minImageCount, 2),
      DXGI_SCALING_STRETCH,
      DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
      alpha_mode,
      flags,
   };

   /* 建链时 DXGI 在 D3D11 设备上建后备缓冲，与其它链的即时上下文调用互斥 */
   IDXGISwapChain1 *swapchain1 = NULL;
   wsi_win32_ctx_lock(chain->ctx);
   HRESULT hr = wsi->dxgi.factory->CreateSwapChainForComposition(
      (IUnknown *)chain->ctx->device, &desc, NULL, &swapchain1);
   wsi_win32_ctx_unlock(chain->ctx);
   if (FAILED(hr)) {
      *failed_step = "CreateSwapChainForComposition";
      return (int32_t)hr;
   }

   hr = swapchain1->QueryInterface(IID_PPV_ARGS(&chain->dxgi11));
   swapchain1->Release();
   if (FAILED(hr) || chain->dxgi11 == NULL) {
      if (SUCCEEDED(hr))
         hr = E_POINTER;
      *failed_step = "QueryInterface for IDXGISwapChain3";
      return (int32_t)hr;
   }

   chain->dxgi11_buffer_count = desc.BufferCount;

   if (chain->color_row >= 0 && wsi_win32_color_needs_set(chain->color_row)) {
      const DXGI_COLOR_SPACE_TYPE colorspace =
         (DXGI_COLOR_SPACE_TYPE)entries[chain->color_row].dxgi_colorspace;

      /* 支持位只记录，不作建链成败的依据：文档写明没有报告支持的色彩空间仍
       * 可能设置成功并显示，且支持位按窗口所在的输出判定 */
      UINT support = 0;
      HRESULT support_hr = chain->dxgi11->CheckColorSpaceSupport(colorspace,
                                                                 &support);
      if (FAILED(support_hr) ||
          (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) == 0)
         wsi_win32_log_colorspace_support(chain->color_row, support_hr, support);

      hr = chain->dxgi11->SetColorSpace1(colorspace);
      if (FAILED(hr)) {
         *failed_step = "SetColorSpace1";
         return (int32_t)hr;
      }
   }

   return (int32_t)hr;
}

/* 建合成交换链。present_wait 为假时 Flags 为 0，逐条不变；为真时带帧延迟
 * 等待对象标志，取 IDXGISwapChain2、设最大延迟 N = MIN2(缓冲数, 3)（0 取 1）、
 * 取句柄，并把建链时的 N 次置位取尽（建链后信号量为 1，SetMaximumFrameLatency
 * (N) 再加 N-1）。任一步失败时重建为不带标志的链，来源记 FRAME_STATS，写一行
 * 原因——这条链仍然可用，只是改按帧统计完成等待。
 *
 * 句柄记在链上，销毁链时 CloseHandle。取到的置位数与 N 不同时写一行，不影响
 * 成败（多余的置位只会让第一帧早放行）。 */
static int32_t
wsi_win32_create_composition_swapchain(
   struct wsi_win32 *wsi, const VkSwapchainCreateInfoKHR *create_info,
   struct wsi_win32_swapchain *chain, bool present_wait,
   const char **failed_step)
{
   DXGI_ALPHA_MODE alpha_mode;
   switch (create_info->compositeAlpha) {
   case VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR:
      alpha_mode = DXGI_ALPHA_MODE_IGNORE;
      break;
   case VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR:
      alpha_mode = DXGI_ALPHA_MODE_PREMULTIPLIED;
      break;
   case VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR:
      alpha_mode = DXGI_ALPHA_MODE_STRAIGHT;
      break;
   default:
      alpha_mode = DXGI_ALPHA_MODE_UNSPECIFIED;
      break;
   }

   const uint32_t waitable_flag = present_wait ?
      DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0;
   HRESULT hr = (HRESULT)wsi_win32_create_composition_swapchain_once(
      wsi, create_info, chain, alpha_mode, waitable_flag, failed_step);

   if (hr != S_OK)
      return (int32_t)hr;

   if (!present_wait) {
      chain->pwait_source = WSI_WIN32_PWAIT_SOURCE_FRAME_STATS;
      return (int32_t)hr;
   }

   const uint32_t buffers = MAX2(create_info->minImageCount, 2);
   const uint32_t n = wsi_win32_latency_for_buffers(buffers);
   IDXGISwapChain2 *swapchain2 = NULL;
   HANDLE event = NULL;
   const char *step = NULL;

   hr = chain->dxgi11->QueryInterface(IID_PPV_ARGS(&swapchain2));
   if (SUCCEEDED(hr) && swapchain2 == NULL)
      hr = E_POINTER;
   if (FAILED(hr)) {
      step = "QueryInterface(IDXGISwapChain2)";
   } else if (FAILED(hr = swapchain2->SetMaximumFrameLatency(n))) {
      step = "SetMaximumFrameLatency";
   } else {
      event = swapchain2->GetFrameLatencyWaitableObject();
      if (event == NULL) {
         hr = E_POINTER;
         step = "GetFrameLatencyWaitableObject";
      }
   }

   if (swapchain2 != NULL)
      swapchain2->Release();

   if (FAILED(hr)) {
      wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_LATENCY_FALLBACK, chain, step, 0,
                          0, 0, n, (int32_t)hr);

      /* 先放掉带标志的链；同一个窗口上同时只能有一条翻转模型链，重建之前必须
       * 放掉前一条的全部引用 */
      wsi_win32_ctx_lock(chain->ctx);
      chain->dxgi11->Release();
      chain->dxgi11 = NULL;
      wsi_win32_ctx_unlock(chain->ctx);

      *failed_step = "the frame latency waitable object";
      hr = (HRESULT)wsi_win32_create_composition_swapchain_once(
         wsi, create_info, chain, alpha_mode, 0, failed_step);
      if (hr != S_OK)
         return (int32_t)hr;

      chain->pwait_source = WSI_WIN32_PWAIT_SOURCE_FRAME_STATS;
      return (int32_t)hr;
   }

   uint32_t drained = 0;
   for (uint32_t i = 0; i < n; i++) {
      if (WaitForSingleObject(event, 0) == WAIT_OBJECT_0)
         drained++;
   }
   if (drained != n) {
      char step_text[48];

      snprintf(step_text, sizeof(step_text), "%u of %u initial signals",
               (unsigned)drained, (unsigned)n);
      wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_LATENCY_DRAIN, chain, step_text,
                          0, 0, 0, drained, 0);
   }

   chain->latency_event = event;
   chain->latency.n = n;
   chain->pwait_source = WSI_WIN32_PWAIT_SOURCE_LATENCY;
   return (int32_t)S_OK;
}

/* 把交换链绑到窗口：DComp 目标 + 视觉对象。第一次建链时提交一次；之后换链等
 * 新链第一次呈现后再换内容，避免窗口闪白（与 dozen 路径的做法相同）。 */
static int32_t
wsi_win32_surface_bind_dcomp(wsi_win32_surface *surface, struct wsi_win32 *wsi,
                             struct wsi_win32_swapchain *chain,
                             IUnknown *content)
{
   HRESULT hr;

   if (!surface->target) {
      hr = wsi->dxgi.dcomp->CreateTargetForHwnd(surface->base.hwnd, false,
                                                &surface->target);
      if (FAILED(hr))
         return (int32_t)hr;
   }

   if (!surface->visual) {
      hr = wsi->dxgi.dcomp->CreateVisual(&surface->visual);
      if (FAILED(hr))
         return (int32_t)hr;

      hr = surface->target->SetRoot(surface->visual);
      if (FAILED(hr))
         return (int32_t)hr;

      hr = surface->visual->SetContent(content);
      if (FAILED(hr))
         return (int32_t)hr;

      hr = wsi->dxgi.dcomp->Commit();
      if (FAILED(hr))
         return (int32_t)hr;

      surface->current_swapchain = chain;
   }

   return S_OK;
}

/* 解除窗口的 DComp 绑定，退回软件路径前必须调：软件路径只 GetDC 加 StretchBlt
 * 画窗口，视觉树还挂着交换链内容时 dwm 合成的仍是那张画面。目标与视觉一起放掉
 * 并置空，下一次硬件路径或 dozen 的 DXGI 路径绑定时由 bind_dcomp 重建。 */
static void
wsi_win32_surface_unbind_dcomp(wsi_win32_surface *surface,
                               struct wsi_win32 *wsi)
{
   if (surface->visual) {
      surface->visual->SetContent(NULL);
      wsi->dxgi.dcomp->Commit();
      surface->visual->Release();
      surface->visual = NULL;
   }

   if (surface->target) {
      surface->target->Release();
      surface->target = NULL;
   }

   surface->current_swapchain = NULL;
}

/* 放掉自己建的 D3D11 共享纹理并置空。Vulkan 侧的 BO 不拥有这张纹理，D3D 侧最后
 * 一个引用放掉才销毁。建链中途失败时这张图像不进 base.image_count，链的销毁不
 * 会遍历它，所以失败返回前要由调用方用这个函数收尾：否则每次失败建链漏一张
 * （1080p 约 8 MB）。最后一个引用放掉时 D3D11 运行时可能要从即时上下文解除这
 * 张纹理 [推断]，因此在链的即时上下文的锁里放。 */
static void
wsi_win32_image_release_texture(struct wsi_win32_swapchain *chain,
                                struct wsi_win32_image *image)
{
   if (image->d3d11.texture) {
      /* 被接管之后的旧链没有自己的即时上下文，只剩 Device 的方法可以调 */
      if (chain->ctx != NULL) {
         wsi_win32_ctx_lock(chain->ctx);
         image->d3d11.texture->Release();
         wsi_win32_ctx_unlock(chain->ctx);
      } else {
         image->d3d11.texture->Release();
      }
      image->d3d11.texture = NULL;
   }
}

/* 每张交换链图像是一张 D3D11 共享纹理，Vulkan 侧按它的 NT 句柄导入，按纹理的
 * 行距建线性图像（行距由 kmod 从资源私有数据取，绑定内存时用）。 */
static VkResult
wsi_win32_create_d3d11_image_mem(const struct wsi_swapchain *drv_chain,
                                 const struct wsi_image_info *info,
                                 struct wsi_image *image)
{
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *)drv_chain;
   struct wsi_win32 *wsi = chain->wsi;
   struct wsi_win32_image *win32_image =
      container_of(image, struct wsi_win32_image, base);

   assert(chain->dxgi11);

   /* SHARED 与 SHARED_NTHANDLE 一起给：D3D 用户态驱动按共享资源建（线性、行距
    * 256 字节对齐、资源级与分配级私有数据），打开方核对得上
    * 格式与私有数据。
    * 格式取格式表里这一行：10 位每像素 4 字节、行距与 8 位相同，FP16 每像素
    * 8 字节、行距是它的两倍（calc-out 第四节）；导入侧按纹理的格式核对行距，
    * 格式不对时导入被拒。行 0、1 保持不变（87）。 */
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(NULL);
   const DXGI_FORMAT format = chain->color_row >= 0 ?
      (DXGI_FORMAT)entries[chain->color_row].dxgi_format :
      DXGI_FORMAT_B8G8R8A8_UNORM;
   const D3D11_TEXTURE2D_DESC desc = {
      chain->extent.width,
      chain->extent.height,
      1,                                 /* MipLevels */
      1,                                 /* ArraySize */
      format,
      { 1, 0 },                          /* SampleDesc */
      D3D11_USAGE_DEFAULT,
      D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
      0,                                 /* CPUAccessFlags */
      D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE,
   };

   HRESULT hr = chain->ctx->device->CreateTexture2D(&desc, NULL,
                                                   &win32_image->d3d11.texture);
   chain->hw_steps->shared_texture = (int32_t)hr;
   if (FAILED(hr) || !win32_image->d3d11.texture) {
      wsi_win32_image_release_texture(chain, win32_image);
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }

   IDXGIResource1 *resource = NULL;
   HANDLE handle = NULL;

   hr = win32_image->d3d11.texture->QueryInterface(IID_PPV_ARGS(&resource));
   if (SUCCEEDED(hr))
      hr = resource->CreateSharedHandle(
         NULL, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL,
         &handle);
   if (resource)
      resource->Release();

   chain->hw_steps->shared_handle = (int32_t)hr;
   if (FAILED(hr) || !handle) {
      wsi_win32_image_release_texture(chain, win32_image);
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;
   }

   VkResult result = wsi->wsi->win32.import_image_memory_d3d11(
      chain->base.device, image->image, &info->create, handle,
      &chain->base.alloc, &image->memory);

   /* 导完就关这次取到的句柄：Vulkan 侧的 BO 自己持有打开的引用。 */
   CloseHandle(handle);

   chain->hw_steps->vulkan_import = (int32_t)result;
   if (result != VK_SUCCESS) {
      wsi_win32_image_release_texture(chain, win32_image);
      return result;
   }

   image->num_planes = 1;

   return VK_SUCCESS;
}

static VkResult
wsi_win32_image_init(VkDevice device_h,
                     struct wsi_win32_swapchain *chain,
                     const VkSwapchainCreateInfoKHR *create_info,
                     const VkAllocationCallbacks *allocator,
                     struct wsi_win32_image *image)
{
   VkResult result = wsi_create_image(&chain->base, &chain->base.image_info,
                                      &image->base);
   if (result != VK_SUCCESS)
      return result;

   VkIcdSurfaceWin32 *win32_surface = (VkIcdSurfaceWin32 *)create_info->surface;
   chain->wnd = win32_surface->hwnd;
   image->chain = chain;

   /* 硬件呈现路径的图像在 GPU 里（导入的共享纹理），不需要 DIB 与兼容 DC */
   if (chain->dxgi || chain->dxgi11) {
      /* rk3588gpu-win：等这张图像的拷贝完成用链共用的栅栏加本图像自己的事件句柄
       * （每次呈现一次内核等待，不轮询）。建不出栅栏时退回每张图像一个事件查询，
       * 由 wsi_win32_wait_copy_done 逐轮查。两样都建不出只少了这道保护（呈现前还
       * 有一次等栅栏），不影响画面。 */
      if (chain->dxgi11) {
         image->d3d11.copy_event =
            CreateEventW(NULL, FALSE, FALSE, NULL);
         if (image->d3d11.copy_event == NULL) {
            wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY,
                                       HRESULT_FROM_WIN32(GetLastError()));
         }

         const D3D11_QUERY_DESC query_desc = { D3D11_QUERY_EVENT, 0 };
         HRESULT hr = chain->ctx->device->CreateQuery(
            &query_desc, &image->d3d11.copy_done);
         if (FAILED(hr))
            wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY, hr);
      }

      return VK_SUCCESS;
   }

   /* 窗口 DC 一条链取一次，销毁时放一次：GetDC 与 ReleaseDC 要成对 */
   if (!chain->chain_dc)
      chain->chain_dc = GetDC(chain->wnd);
   image->sw.dc = CreateCompatibleDC(chain->chain_dc);
   HBITMAP bmp = NULL;

   BITMAPINFO info = {};
   info.bmiHeader.biSize = sizeof(BITMAPINFO);
   info.bmiHeader.biWidth = create_info->imageExtent.width;
   info.bmiHeader.biHeight = -create_info->imageExtent.height;
   info.bmiHeader.biPlanes = 1;
   info.bmiHeader.biBitCount = 32;
   info.bmiHeader.biCompression = BI_RGB;

   if (image->sw.dc)
      bmp = CreateDIBSection(image->sw.dc, &info, DIB_RGB_COLORS, &image->sw.ppvBits, NULL, 0);

   /* 兼容 DC 或 DIB 无法创建时这张图像没有可拷入的位图，呈现时会写空指针，因此
    * 建链失败。这张图像还没有计入 image_count，链的销毁不会处理它，在这里放掉。 */
   if (!bmp || !image->sw.ppvBits) {
      fprintf(stderr,
              "wsi: swapchain: the software path could not create the DIB "
              "for an image: hwnd %p, window DC %p, memory DC %p, bitmap %p, "
              "%ux%u, GetLastError %lu; vkCreateSwapchainKHR returns "
              "VK_ERROR_OUT_OF_HOST_MEMORY\n",
              (void *)chain->wnd, (void *)chain->chain_dc,
              (void *)image->sw.dc, (void *)bmp,
              create_info->imageExtent.width, create_info->imageExtent.height,
              (unsigned long)GetLastError());
      if (bmp)
         DeleteObject(bmp);
      if (image->sw.dc)
         DeleteDC(image->sw.dc);
      image->sw.dc = NULL;
      image->sw.ppvBits = NULL;
      wsi_destroy_image(&chain->base, &image->base);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   SelectObject(image->sw.dc, bmp);

   BITMAP header;
   int status = GetObject(bmp, sizeof(BITMAP), &header);
   (void)status;
   image->sw.bmp_row_pitch = header.bmWidthBytes;
   image->sw.bmp = bmp;

   return VK_SUCCESS;
}

static void
wsi_win32_image_finish(struct wsi_win32_swapchain *chain,
                       const VkAllocationCallbacks *allocator,
                       struct wsi_win32_image *image)
{
   if (image->dxgi.swapchain_res)
      image->dxgi.swapchain_res->Release();

   /* 只放我们建的纹理：Vulkan 侧的 BO 不拥有它，D3D 侧最后一个引用放掉才销毁 */
   wsi_win32_image_release_texture(chain, image);

   if (image->d3d11.copy_done) {
      if (chain->ctx != NULL) {
         wsi_win32_ctx_lock(chain->ctx);
         image->d3d11.copy_done->Release();
         wsi_win32_ctx_unlock(chain->ctx);
      } else {
         image->d3d11.copy_done->Release();
      }
      image->d3d11.copy_done = NULL;
   }

   if (image->d3d11.copy_event) {
      CloseHandle(image->d3d11.copy_event);
      image->d3d11.copy_event = NULL;
   }

   if (image->sw.dc)
      DeleteDC(image->sw.dc);
   if(image->sw.bmp)
      DeleteObject(image->sw.bmp);
   wsi_destroy_image(&chain->base, &image->base);
}

static VkResult
wsi_win32_swapchain_destroy(struct wsi_swapchain *drv_chain,
                            const VkAllocationCallbacks *allocator)
{
   struct wsi_win32_swapchain *chain =
      (struct wsi_win32_swapchain *) drv_chain;

   /* MESA_VK_WSI_DEBUG=t450：整条链的分布在这里打最后一遍。这一行是这一轮运行
    * 的完整读数（n 等于这条链呈现过的帧数），每 600 帧那几次只是中途快照。放在
    * 销毁的最前面：后面的收尾会动交换链与即时上下文，先取完读数再动它们。 */
   if (chain->t450_frames != 0)
      wsi_win32_t450_emit(chain, "destroy");

   /* 持有独占时先退出全屏再放交换链（全屏状态下不得释放交换链）。只看
    * GetFullscreenState 的实际读数，不只依赖 fse_acquired：取得的两步之一失败
    * 时 DXGI 可能已经进了全屏而标志为假，反过来标志为真时 DXGI 也可能已经退出。
    * 查询本身失败时按“可能还在全屏”保守处理，退出一次（窗口状态下这一步返回
    * S_OK，没有副作用）。被接管的退休链没有 DXGI 交换链，按空跳过。 */
   mtx_lock(&chain->fse_mutex);
   if (chain->fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW && chain->dxgi11 != NULL) {
      BOOL fullscreen = FALSE;
      const HRESULT fs_hr = chain->dxgi11->GetFullscreenState(&fullscreen, NULL);
      bool exit_fullscreen;

      if (FAILED(fs_hr)) {
         exit_fullscreen = true;
         wsi_win32_log_fse(WSI_WIN32_FSE_NOTE_DESTROY_STATE_UNKNOWN, chain,
                           "GetFullscreenState", (int32_t)fs_hr,
                           "the state cannot be read, exiting full-screen to be "
                           "safe", VK_SUCCESS);
      } else {
         exit_fullscreen = fullscreen != FALSE;
      }

      if (exit_fullscreen) {
         const HRESULT hr =
            (HRESULT)chain->dxgi11->SetFullscreenState(FALSE, NULL);

         if (SUCCEEDED(hr)) {
            chain->fse_acquired = false;
         } else {
            /* 退不出全屏：保留标志，放掉与销毁的其它路径仍按“持有独占”处理 */
            wsi_win32_log_fse(WSI_WIN32_FSE_NOTE_DESTROY_EXIT_FAIL, chain,
                              "SetFullscreenState(FALSE)", (int32_t)hr,
                              "the exit failed, DXGI may still be full-screen",
                              VK_SUCCESS);
         }
      } else {
         /* 已经不在全屏：标志与实际状态对齐 */
         chain->fse_acquired = false;
      }
   }
   mtx_unlock(&chain->fse_mutex);

   for (uint32_t i = 0; i < chain->base.image_count; i++)
      wsi_win32_image_finish(chain, allocator, &chain->images[i]);

   if (chain->chain_dc)
      ReleaseDC(chain->wnd, chain->chain_dc);

   /* surface 只在 wsi_swapchain_init 之前就设好的路径上有值；后面几条按空跳过，
    * 让 wsi_swapchain_init 没运行完时也能安全收尾 */
   if (chain->surface && chain->surface->current_swapchain == chain)
      chain->surface->current_swapchain = NULL;
   if (chain->surface && chain->surface->window_swapchain == chain)
      chain->surface->window_swapchain = NULL;

   if (chain->dxgi)
      chain->dxgi->Release();

   /* 放合成交换链时 DXGI 放掉后备缓冲，可能用到链的即时上下文 [推断] */
   if (chain->dxgi11) {
      wsi_win32_ctx_lock(chain->ctx);
      chain->dxgi11->Release();
      wsi_win32_ctx_unlock(chain->ctx);

      /* 窗口链释放之后在同一窗口再建一条之前必须强制销毁：先清掉即时
       * 上下文里对后备缓冲的直接与间接引用，再 Flush 推完延迟销毁。 */
      if (chain->fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW &&
          chain->ctx != NULL && chain->ctx->context != NULL) {
         chain->ctx->context->ClearState();
         chain->ctx->context->Flush();
      }
   }

   /* 帧延迟等待对象的句柄由本链持有。规范保证销毁链时没有线程在等待入口里，
    * 所以这里不用等取者离开。 */
   if (chain->latency_event) {
      CloseHandle(chain->latency_event);
      chain->latency_event = NULL;
   }

   if (chain->base_inited)
      wsi_swapchain_finish(&chain->base);

   u_cnd_monotonic_destroy(&chain->acquire_cond);
   mtx_destroy(&chain->acquire_mutex);

   if (chain->pwait_inited) {
      u_cnd_monotonic_destroy(&chain->present_progress_cond);
      mtx_destroy(&chain->present_progress_mutex);
   }

   if (chain->fse_inited)
      mtx_destroy(&chain->fse_mutex);

   /* 销毁的最后一步放掉这条链那份即时上下文的引用 */
   wsi_win32_ctx_unref(chain->ctx);

   vk_free(allocator, chain);
   return VK_SUCCESS;
}

static struct wsi_image *
wsi_win32_get_wsi_image(struct wsi_swapchain *drv_chain,
                        uint32_t image_index)
{
   struct wsi_win32_swapchain *chain =
      (struct wsi_win32_swapchain *) drv_chain;

   return &chain->images[image_index].base;
}

static void
wsi_win32_set_image_idle(struct wsi_win32_swapchain *chain,
                         struct wsi_win32_image *image)
{
   if (!chain->dxgi)
      mtx_lock(&chain->acquire_mutex);

   image->state = WSI_IMAGE_IDLE;

   if (!chain->dxgi) {
      u_cnd_monotonic_broadcast(&chain->acquire_cond);
      mtx_unlock(&chain->acquire_mutex);
   }
}

/* rk3588gpu-win：等这张图像上一次的 GPU 拷贝读完。
 *
 * CopyResource 是异步的：Present1 交出去之后驱动还在读这张共享纹理。拷贝提交之后
 * 紧接着在即时上下文上 Signal 了链共用的栅栏（见 wsi_win32_d3d11_ctx 的 fence），
 * 这里把这一次的值登记到本图像的事件句柄上等一次内核等待：不占 CPU，一次呈现只有
 * 一次等待。按 250/500 微秒轮询事件查询时每帧要几十次 SetWaitableTimer 加
 * WaitForSingleObject，开发板上每帧 CPU 2.899 ms、呈现调用平均 3.016 ms（判据
 * 小于 2 ms），多出来的就是这一笔。
 *
 * 拷贝与同一块 GPU 上其它上下文的作业排队执行，前面排着长时间的计算派发时等
 * 几百毫秒到数秒是正常的，因此不按等待时间判丢失：每轮按
 * wsi_win32_copy_wait_fence_judge 判，只有设备已移除（GetDeviceRemovedReason 返回
 * 失败）才返回 VK_ERROR_DEVICE_LOST。GPU 真挂死时系统在 TdrDelay 后做超时恢复并
 * 移除设备，等待随之结束。deadline_ns 是应用给的截止时刻（取图像的 timeout），
 * 到了返回 VK_TIMEOUT，copy_pending 保持为真，下次取到这张图像时再等；呈现路径传
 * OS_TIMEOUT_INFINITE。
 *
 * 算完成的依据是栅栏的完成值，不是查询的返回值：GetCompletedValue 到了这一次的值
 * 才算读完，被事件叫醒之后也复查一次，事件上残留的一次置位只多走一轮。每一轮内核
 * 等待的时长见 wsi_win32_copy_wait_fence_slice_ms：不超过 100 ms，等的是不限时
 * 时这一段只用来复查设备移除。
 * [SDK: um/d3d11_3.h 的 ID3D11Fence::GetCompletedValue 与 SetEventOnCompletion]
 *
 * 建不出栅栏（Windows 10 1809 以前的设备）时退回逐轮查事件查询：每次 GetData 只在
 * 链的即时上下文的锁里调用一次，锁外等待，等待间隔见
 * wsi_win32_copy_wait_sleep_us。两样都没有时直接跳过：这时只剩呈现前那次栅栏等待，
 * 画面不受影响。 */
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

/* 等拷贝时的短等待，只在轮询那一路用：高精度可等待计时器在第一次需要等时才建，
 * 出作用域时关掉。Sleep 的精度跟着系统计时器分辨率走（缺省约 15.6 ms），等 250
 * 微秒会变成等一整个时钟周期；高精度计时器不受影响
 * [网页: https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createwaitabletimerexw]。
 * 无法创建（系统不认这个标志）或 SetWaitableTimer 失败时退回 Sleep(1)。 */
struct wsi_win32_copy_wait_timer {
   HANDLE handle = NULL;
   bool tried = false;

   wsi_win32_copy_wait_timer() = default;
   wsi_win32_copy_wait_timer(const wsi_win32_copy_wait_timer &) = delete;
   wsi_win32_copy_wait_timer &operator=(const wsi_win32_copy_wait_timer &) = delete;

   ~wsi_win32_copy_wait_timer()
   {
      if (handle != NULL)
         CloseHandle(handle);
   }

   void wait_us(uint32_t us)
   {
      if (!tried) {
         tried = true;
         handle = CreateWaitableTimerExW(NULL, NULL,
                                         CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                         TIMER_ALL_ACCESS);
      }

      /* 负值是相对时间，单位 100 纳秒 */
      LARGE_INTEGER due;
      due.QuadPart = -(LONGLONG)us * 10;
      if (handle != NULL &&
          SetWaitableTimer(handle, &due, 0, NULL, NULL, FALSE) &&
          WaitForSingleObject(handle, INFINITE) == WAIT_OBJECT_0)
         return;

      Sleep(1);
   }
};

/* 等拷贝完成：栅栏事件一路。
 *
 * 每轮先读完成值，没到就把这一次的值登记到本图像的事件句柄上、按剩余时间等一次。
 * 登记之前 Reset 一次：上一轮截止时留下的那次登记还在，重置之后的一次置位只让这
 * 一轮多走一圈，判完成的仍是完成值。等待不在即时上下文的锁里，锁只保护 Signal 那
 * 一段（另一处）。 */
static VkResult
wsi_win32_wait_copy_done_fence(struct wsi_win32_swapchain *chain,
                               struct wsi_win32_image *image,
                               uint64_t deadline_ns)
{
   struct wsi_win32_d3d11_ctx *ctx = chain->ctx;
   const uint32_t image_index = (uint32_t)(image - chain->images);
   const uint64_t start = os_time_get_nano();
   uint32_t waits = 0;
   bool slow_logged = false;

   for (;;) {
      bool reached = ctx->fence->GetCompletedValue() >= image->d3d11.fence_value;
      uint32_t status = WSI_WIN32_COPY_WAIT_WAIT_OBJECT_0;

      if (!reached) {
         ResetEvent(image->d3d11.copy_event);

         const HRESULT hr = ctx->fence->SetEventOnCompletion(
            image->d3d11.fence_value, image->d3d11.copy_event);
         if (FAILED(hr)) {
            image->d3d11.copy_pending = false;
            wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY, hr);
            return VK_SUCCESS;
         }

         const DWORD slice_ms = wsi_win32_copy_wait_fence_slice_ms(
            os_time_get_nano(), deadline_ns);
         status =
            (uint32_t)WaitForSingleObject(image->d3d11.copy_event, slice_ms);
         waits++;
         reached = ctx->fence->GetCompletedValue() >= image->d3d11.fence_value;
      }

      /* ID3D11Device 的方法可以多线程调用，不取即时上下文的锁
       * [网页: https://learn.microsoft.com/en-us/windows/win32/direct3d11/overviews-direct3d-11-render-multi-thread-intro] */
      const HRESULT removed =
         reached ? S_OK : ctx->device->GetDeviceRemovedReason();
      const uint64_t now = os_time_get_nano();
      const uint64_t elapsed = now - start;

      switch (wsi_win32_copy_wait_fence_judge(reached, status, (int32_t)removed,
                                              now, deadline_ns)) {
      case WSI_WIN32_COPY_WAIT_DONE:
         image->d3d11.copy_pending = false;
         wsi_win32_log_copy_wait_done(true, elapsed, waits);
         return VK_SUCCESS;
      case WSI_WIN32_COPY_WAIT_QUERY_FAILED:
         image->d3d11.copy_pending = false;
         wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY,
                                    HRESULT_FROM_WIN32(GetLastError()));
         return VK_SUCCESS;
      case WSI_WIN32_COPY_WAIT_DEVICE_LOST:
         image->d3d11.copy_pending = false;
         wsi_win32_log_copy_wait(WSI_WIN32_COPY_WAIT_NOTE_DEVICE_LOST, chain,
                                 image_index, true, elapsed, waits,
                                 (int32_t)status, removed);
         return VK_ERROR_DEVICE_LOST;
      case WSI_WIN32_COPY_WAIT_TIMEOUT:
         wsi_win32_log_copy_wait(WSI_WIN32_COPY_WAIT_NOTE_TIMEOUT, chain,
                                 image_index, true, elapsed, waits,
                                 (int32_t)status, removed);
         return VK_TIMEOUT;
      case WSI_WIN32_COPY_WAIT_POLL:
      default:
         break;
      }

      if (!slow_logged && elapsed >= WSI_WIN32_COPY_WAIT_SLOW_NS) {
         wsi_win32_log_copy_wait(WSI_WIN32_COPY_WAIT_NOTE_SLOW, chain,
                                 image_index, true, elapsed, waits,
                                 (int32_t)status, removed);
         slow_logged = true;
      }
   }
}

/* 等拷贝完成：事件查询轮询一路，建不出栅栏时的退路。判定与等待间隔同改法之前
 * （wsi_win32_copy_wait_judge 与 wsi_win32_copy_wait_sleep_us）。 */
static VkResult
wsi_win32_wait_copy_done_poll(struct wsi_win32_swapchain *chain,
                              struct wsi_win32_image *image,
                              uint64_t deadline_ns)
{
   const uint32_t image_index = (uint32_t)(image - chain->images);
   const uint64_t start = os_time_get_nano();
   uint32_t waits = 0;
   bool slow_logged = false;
   wsi_win32_copy_wait_timer timer;

   for (;;) {
      wsi_win32_ctx_lock(chain->ctx);
      const HRESULT hr =
         chain->ctx->context->GetData(image->d3d11.copy_done, NULL, 0, 0);
      wsi_win32_ctx_unlock(chain->ctx);
      waits++;

      /* ID3D11Device 的方法可以多线程调用，不取即时上下文的锁
       * [网页: https://learn.microsoft.com/en-us/windows/win32/direct3d11/overviews-direct3d-11-render-multi-thread-intro] */
      const HRESULT removed =
         hr == S_OK ? S_OK : chain->ctx->device->GetDeviceRemovedReason();
      const uint64_t now = os_time_get_nano();
      const uint64_t elapsed = now - start;

      switch (wsi_win32_copy_wait_judge((int32_t)hr, (int32_t)removed, now,
                                        deadline_ns)) {
      case WSI_WIN32_COPY_WAIT_DONE:
         image->d3d11.copy_pending = false;
         wsi_win32_log_copy_wait_done(false, elapsed, waits);
         return VK_SUCCESS;
      case WSI_WIN32_COPY_WAIT_QUERY_FAILED:
         image->d3d11.copy_pending = false;
         wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_EVENT_QUERY, hr);
         return VK_SUCCESS;
      case WSI_WIN32_COPY_WAIT_DEVICE_LOST:
         image->d3d11.copy_pending = false;
         wsi_win32_log_copy_wait(WSI_WIN32_COPY_WAIT_NOTE_DEVICE_LOST, chain,
                                 image_index, false, elapsed, waits,
                                 (int32_t)hr, removed);
         return VK_ERROR_DEVICE_LOST;
      case WSI_WIN32_COPY_WAIT_TIMEOUT:
         wsi_win32_log_copy_wait(WSI_WIN32_COPY_WAIT_NOTE_TIMEOUT, chain,
                                 image_index, false, elapsed, waits,
                                 (int32_t)hr, removed);
         return VK_TIMEOUT;
      case WSI_WIN32_COPY_WAIT_POLL:
      default:
         break;
      }

      if (!slow_logged && elapsed >= WSI_WIN32_COPY_WAIT_SLOW_NS) {
         wsi_win32_log_copy_wait(WSI_WIN32_COPY_WAIT_NOTE_SLOW, chain,
                                 image_index, false, elapsed, waits,
                                 (int32_t)hr, removed);
         slow_logged = true;
      }

      timer.wait_us(wsi_win32_copy_wait_sleep_us(elapsed));
   }
}

/* 等这张图像的拷贝完成走哪一路：有栅栏、有 Signal 接口、图像有事件句柄才走栅栏
 * 事件，否则退回轮询事件查询。提交处用同一个判定——两处必须一致：提交用了 End
 * 而这里读栅栏的完成值，完成值早就过了，会把没读完的拷贝当成已完成。 */
static bool
wsi_win32_copy_wait_uses_fence(const struct wsi_win32_swapchain *chain,
                               const struct wsi_win32_image *image)
{
   return chain->ctx != NULL && chain->ctx->fence != NULL &&
          chain->ctx->context4 != NULL && image->d3d11.copy_event != NULL;
}

/* 等拷贝完成：这张图像还有一次拷贝没确认时按有栅栏与否选一路，其余直接返回。
 * 没有待确认的拷贝、或两路都建不出时返回成功：后一种只剩呈现前那次栅栏等待。 */
static VkResult
wsi_win32_wait_copy_done(struct wsi_win32_swapchain *chain,
                         struct wsi_win32_image *image,
                         uint64_t deadline_ns)
{
   if (!image->d3d11.copy_pending)
      return VK_SUCCESS;

   if (wsi_win32_copy_wait_uses_fence(chain, image))
      return wsi_win32_wait_copy_done_fence(chain, image, deadline_ns);

   if (!image->d3d11.copy_done)
      return VK_SUCCESS;

   return wsi_win32_wait_copy_done_poll(chain, image, deadline_ns);
}

/* 窗口客户区与这条链的尺寸差：链还能用时返回 VK_SUBOPTIMAL_KHR。取不到客户区
 * （窗口已销毁）按失效处理。判定在 wsi_win32_present_extent_result 里，纯函数，
 * 单测直接传入。 */
static VkResult
wsi_win32_present_extent(struct wsi_win32_swapchain *chain)
{
   RECT rect = { 0, 0, 0, 0 };

   if (!chain->wnd || !GetClientRect(chain->wnd, &rect))
      return wsi_win32_present_extent_result(false, 0, 0,
                                             chain->extent.width,
                                             chain->extent.height);

   const uint32_t width = (uint32_t)MAX2(rect.right - rect.left, 0);
   const uint32_t height = (uint32_t)MAX2(rect.bottom - rect.top, 0);

   const VkResult result =
      wsi_win32_present_extent_result(true, width, height,
                                      chain->extent.width, chain->extent.height);

   if (result == VK_SUBOPTIMAL_KHR)
      wsi_win32_log_present_resize(width, height,
                                   chain->extent.width, chain->extent.height);

   return result;
}

/* HDR 元数据没有交给 DXGI 的两类原因各写一行：这一行不是 HDR10（存而不交）、
 * 建链时没有查格式表（dozen 的 DXGI 路线）。两类各有一个计数，同一原因只写第
 * 一次，之后计数；字符串用英文。 */
static void
wsi_win32_log_hdr_metadata_row(const struct wsi_win32_swapchain *chain)
{
   static uint32_t counts[2];

   const bool table_row = chain->color_row >= 0;
   const uint32_t n = p_atomic_inc_return(&counts[table_row ? 0 : 1]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   if (table_row) {
      const struct wsi_win32_color_entry *entry =
         &wsi_win32_color_table(NULL)[chain->color_row];

      fprintf(stderr,
              "wsi: present: HDR metadata for swapchain %p is stored but not "
              "sent to DXGI: color row %d (imageFormat %u, imageColorSpace "
              "%u) is not the HDR10 row; only A2B10G10R10 with "
              "HDR10_ST2084_EXT forwards metadata (this reason %u times)\n",
              (const void *)chain, (int)chain->color_row,
              (unsigned)entry->vk_format, (unsigned)entry->vk_colorspace,
              (unsigned)n);
   } else {
      fprintf(stderr,
              "wsi: present: HDR metadata for swapchain %p is stored but not "
              "sent to DXGI: the swapchain was built without the Win32 format "
              "table (the D3D12 queue route) (this reason %u times)\n",
              (const void *)chain, (unsigned)n);
   }
}

/* 取不到 IDXGISwapChain4 与 SetHDRMetaData 失败各写一行，两类各有一个计数。 */
enum wsi_win32_hdr_metadata_fail {
   WSI_WIN32_HDR_METADATA_FAIL_QUERY = 0,
   WSI_WIN32_HDR_METADATA_FAIL_SET,
   WSI_WIN32_HDR_METADATA_FAIL_COUNT,
};

static void
wsi_win32_log_hdr_metadata_fail(enum wsi_win32_hdr_metadata_fail fail,
                                const struct wsi_win32_swapchain *chain,
                                HRESULT hr)
{
   static uint32_t counts[WSI_WIN32_HDR_METADATA_FAIL_COUNT];
   static const char *const step[WSI_WIN32_HDR_METADATA_FAIL_COUNT] = {
      "QueryInterface(IDXGISwapChain4)",
      "SetHDRMetaData",
   };

   if (fail >= WSI_WIN32_HDR_METADATA_FAIL_COUNT)
      return;

   const uint32_t n = p_atomic_inc_return(&counts[fail]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: present: HDR metadata for swapchain %p was not set: %s, "
           "result 0x%08x; the frame is presented without it (this reason %u "
           "times)\n",
           (const void *)chain, step[fail], (uint32_t)hr, (unsigned)n);
}

/* vkSetHdrMetadataEXT 的链级回调：只存副本并置脏。换算与转交在
 * wsi_win32_queue_present_d3d11 里做（规范：元数据在下一次 vkQueuePresentKHR
 * 时生效）。外部同步按规范由应用负责，这里不加锁。 */
static void
wsi_win32_set_hdr_metadata(struct wsi_swapchain *drv_chain,
                           const VkHdrMetadataEXT *metadata)
{
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *)drv_chain;

   chain->hdr_metadata = *metadata;
   chain->hdr_metadata_dirty = true;
}

/* 把这一份元数据交给 DXGI：只在 HDR10 那一行转交，其余行存而不交（DXGI 的
 * HDR10 元数据只对 ST2084 有意义，wsi_common_display.c 也只在 ST2084 时填）。
 * 取不到 IDXGISwapChain4 或调用失败时写一行，不影响这一帧的呈现；调用方事先
 * 已清掉 dirty，失败不重试。调用方持即时上下文的锁。 */
static void
wsi_win32_apply_hdr_metadata(struct wsi_win32_swapchain *chain)
{
   if (chain->color_row < 0 ||
       !wsi_win32_color_metadata_ok(chain->color_row)) {
      wsi_win32_log_hdr_metadata_row(chain);
      return;
   }

   IDXGISwapChain4 *swapchain4 = NULL;
   HRESULT hr = chain->dxgi11->QueryInterface(IID_PPV_ARGS(&swapchain4));
   if (FAILED(hr) || swapchain4 == NULL) {
      wsi_win32_log_hdr_metadata_fail(WSI_WIN32_HDR_METADATA_FAIL_QUERY, chain,
                                      hr);
      return;
   }

   const struct wsi_win32_hdr10_metadata local =
      wsi_win32_hdr10_metadata(&chain->hdr_metadata);
   DXGI_HDR_METADATA_HDR10 dxgi_metadata = {};

   dxgi_metadata.RedPrimary[0] = local.red_primary[0];
   dxgi_metadata.RedPrimary[1] = local.red_primary[1];
   dxgi_metadata.GreenPrimary[0] = local.green_primary[0];
   dxgi_metadata.GreenPrimary[1] = local.green_primary[1];
   dxgi_metadata.BluePrimary[0] = local.blue_primary[0];
   dxgi_metadata.BluePrimary[1] = local.blue_primary[1];
   dxgi_metadata.WhitePoint[0] = local.white_point[0];
   dxgi_metadata.WhitePoint[1] = local.white_point[1];
   dxgi_metadata.MaxMasteringLuminance = local.max_mastering_luminance;
   dxgi_metadata.MinMasteringLuminance = local.min_mastering_luminance;
   dxgi_metadata.MaxContentLightLevel = local.max_content_light_level;
   dxgi_metadata.MaxFrameAverageLightLevel = local.max_frame_average_light_level;

   hr = swapchain4->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10,
                                   sizeof(dxgi_metadata), &dxgi_metadata);
   if (FAILED(hr))
      wsi_win32_log_hdr_metadata_fail(WSI_WIN32_HDR_METADATA_FAIL_SET, chain, hr);

   swapchain4->Release();
}

/* MESA_VK_WSI_DEBUG=t450 的段名，下标是 wsi_win32_t450_slice。输出行里的 pres=
 * 取值，改名字要连判据与文档一起改。 */
static const char *const wsi_win32_t450_name[WSI_WIN32_T450_SLICE_COUNT] = {
   "total",     "waitfence", "copywait", "getbuf",   "lock", "copyres",
   "token",     "dcomp",     "hdr",      "present1", "framelog",
};

/* MESA_VK_WSI_DEBUG=t450：把这条链到现在为止各段的分布打一遍。每段一行，字段与
 * 探针的分段行同形，便于并列看：
 *   X-T450 pres=<段名> at=<帧数|destroy> avg_us=<f> p50_us=<f> p99_us=<f>
 *           max_us=<f> n=<n> frames=<本链呈现过的帧数>
 * 一段没有样本时整行不打（段名不出现比打出 0 更不容易被误读）。
 *
 * 打印在呈现调用之外（每 600 帧的那次在 Present1 之后、销毁那次在销毁开头），
 * 所以这一行自己的 fprintf 时间不计进任何一段。段取值见 wsi_common.h 的
 * wsi_win32_t450_hist 注释：均值与最大值精确，p50 与 p99 的误差不超过一格。 */
static void
wsi_win32_t450_emit(const struct wsi_win32_swapchain *chain, const char *at)
{
   for (unsigned i = 0; i < WSI_WIN32_T450_SLICE_COUNT; i++) {
      const struct wsi_win32_t450_hist *h = &chain->t450[i];

      if (h->n == 0)
         continue;

      fprintf(stderr,
              "X-T450 pres=%s at=%s avg_us=%.1f p50_us=%llu p99_us=%llu "
              "max_us=%llu n=%u frames=%u\n",
              wsi_win32_t450_name[i], at, (double)h->sum_us / (double)h->n,
              (unsigned long long)wsi_win32_t450_pct(h, 50),
              (unsigned long long)wsi_win32_t450_pct(h, 99),
              (unsigned long long)h->max_us, (unsigned)h->n,
              (unsigned)chain->t450_frames);
   }

   /* 公共层那两段（节流等待、零命令缓冲的提交）按进程记一份，行里写 at=common */
   wsi_t450_common_emit();
}

/* 把上一段的结束时刻挪到此刻：一段之前的分支判断不算进这一段。 */
#define WSI_T450_RESET()                                                       \
   do {                                                                        \
      if (t450_on)                                                             \
         t450_mark = os_time_get_nano();                                       \
   } while (0)

/* 取一段的时刻并累加：只在开关打开时取钟，关着时这一段什么也不做。t450_mark 是
 * 上一段的结束时刻，由 wsi_win32_queue_present_d3d11 维护。 */
#define WSI_T450_MARK(slice)                                                   \
   do {                                                                        \
      if (t450_on) {                                                           \
         const uint64_t t450_now = os_time_get_nano();                         \
         wsi_win32_t450_add(&chain->t450[(slice)],                             \
                            (t450_now - t450_mark) / 1000);                    \
         t450_mark = t450_now;                                                 \
      }                                                                        \
   } while (0)

/* rk3588gpu-win：硬件呈现的一帧——等这张图像的 Vulkan 栅栏，把导入的共享纹理
 * CopyResource 进合成交换链的后备缓冲，再 Present1。
 * rk3588gpu-win：呈现模式定同步间隔、事件查询保护图像复用、
 * 窗口改尺寸时返回 VK_SUBOPTIMAL_KHR 或 VK_ERROR_OUT_OF_DATE_KHR。
 * 第 9 行、§3.8）。 */
static VkResult
wsi_win32_queue_present_d3d11(struct wsi_win32_swapchain *chain,
                              struct wsi_win32_image *image,
                              uint32_t image_index, uint64_t present_id)
{
   struct wsi_win32 *wsi = chain->wsi;

   /* MESA_VK_WSI_DEBUG=t450 的分段计时：只在开关打开时取钟。t450_mark 是上一段
    * 的结束时刻，每段的取值由后面的 WSI_T450_MARK 累加；total 在函数出口按
    * t450_begin 算，所以它不是各段之和（差额是分支判断与记账）。 */
   const bool t450_on = (WSI_DEBUG & WSI_DEBUG_T450) != 0;
   const uint64_t t450_begin = t450_on ? os_time_get_nano() : 0;
   uint64_t t450_mark = t450_begin;

   /* 被接管的窗口链把 DXGI 交换链移给了新链：应用还可能呈现已经取得的图像
    * （规范允许），这一帧按链状态返回，不碰 DXGI。 */
   if (chain->dxgi11 == NULL) {
      wsi_win32_set_image_idle(chain, image);
      return chain->status != VK_SUCCESS ? chain->status :
         VK_ERROR_OUT_OF_DATE_KHR;
   }

   /* wsi_common.c 只在 wsi->sw 时替各条链等栅栏（wsi_common.c），
    * 硬件路径在这里自己等：拷贝前必须确认 Vulkan 侧已经写完这张图像。 */
   if (wsi->wsi->WaitForFences(chain->base.device, 1,
                               &chain->base.fences[image_index], true,
                               ~0ull) != VK_SUCCESS)
      return VK_ERROR_DEVICE_LOST;
   WSI_T450_MARK(WSI_WIN32_T450_WAITFENCE);

   /* 拷贝读这张纹理之前，确认上一次的拷贝已经读完它。取图像时已经等过一次，
    * 这里是第二次；查询已完成时立即返回。呈现没有超时参数，等到完成或设备
    * 移除为止；设备移除时按设备丢失收尾。 */
   VkResult result =
      wsi_win32_wait_copy_done(chain, image, OS_TIMEOUT_INFINITE);
   if (result != VK_SUCCESS) {
      chain->status = result;
      wsi_win32_set_image_idle(chain, image);
      return result;
   }
   WSI_T450_MARK(WSI_WIN32_T450_COPYWAIT);

   /* 带帧延迟等待对象的链由这里限速：标志让 Present1 不再隐式等待，
    * 排队深度必须自己限住。放在等完上一次拷贝之后、取后备缓冲之前，Present1
    * 就不在即时上下文的锁里阻塞；不持 ctx->mutex 与 acquire_mutex。 */
   if (chain->pwait_source == WSI_WIN32_PWAIT_SOURCE_LATENCY) {
      result = wsi_win32_latency_throttle(chain);
      if (result != VK_SUCCESS) {
         chain->status = result;
         wsi_win32_set_image_idle(chain, image);
         return result;
      }
   }

   /* 全屏独占的呈现前判定在取后备缓冲之前：没有独占或独占已被别人抢走时不调
    * Present1，图像放回空闲，这一帧返回 VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT。
    * 这个码只作为这一帧的结果，不记 chain->status（应用可以再取得独占，取图像不
    * 因这一帧丢失而失败）。判定见 wsi_win32_fse_present_check。 */
   if (chain->fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW) {
      BOOL fullscreen = FALSE;
      const HRESULT fs_hr = chain->dxgi11->GetFullscreenState(&fullscreen, NULL);
      const enum wsi_win32_fse_fullscreen state =
         FAILED(fs_hr) ? WSI_WIN32_FSE_FULLSCREEN_UNKNOWN :
         (fullscreen ? WSI_WIN32_FSE_FULLSCREEN_TRUE :
          WSI_WIN32_FSE_FULLSCREEN_FALSE);
      const bool was_acquired = chain->fse_acquired;
      const struct wsi_win32_fse_present fse_present =
         wsi_win32_fse_present_check(chain->fse_kind, was_acquired, state);

      if (fse_present.log_unknown)
         wsi_win32_log_fse(WSI_WIN32_FSE_NOTE_STATE_UNKNOWN, chain,
                           "GetFullscreenState", (int32_t)fs_hr,
                           "the state cannot be read, presenting anyway",
                           VK_SUCCESS);

      if (fse_present.clear_acquired)
         chain->fse_acquired = false;

      if (!fse_present.ok) {
         wsi_win32_log_fse(
            was_acquired ? WSI_WIN32_FSE_NOTE_MODE_LOST_BEFORE_PRESENT :
               WSI_WIN32_FSE_NOTE_MODE_LOST_NOT_ACQUIRED, chain,
            was_acquired ? "GetFullscreenState returned FALSE" :
               "the swapchain does not hold exclusive full-screen", 0,
            "the frame is not presented and the image is returned to idle",
            VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT);
         wsi_win32_set_image_idle(chain, image);
         return VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT;
      }
   }

   /* 这一帧拷进哪一张由 DXGI 的当前后备缓冲序号定，与 Vulkan 图像序号无关。
    * 序号另存一份：帧记录写的是拷贝之前的取值。 */
   WSI_T450_RESET();
   const uint32_t backbuffer_index = chain->dxgi11->GetCurrentBackBufferIndex();
   ID3D11Texture2D *back_buffer = NULL;
   HRESULT hr = chain->dxgi11->GetBuffer(backbuffer_index,
                                        IID_PPV_ARGS(&back_buffer));
   if (FAILED(hr) || !back_buffer) {
      wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_BACK_BUFFER, hr);
      chain->status = VK_ERROR_OUT_OF_DATE_KHR;
      return chain->status;
   }
   WSI_T450_MARK(WSI_WIN32_T450_GETBUF);
   /* 拷贝与完成标记在同一次持锁里提交：即时上下文由所有链共用。有栅栏时标记是
    * 一个逐次加一的值（Signal），等的时候按它登记事件，一次呈现一次内核等待；没有
    * 栅栏时退回事件查询的 End。两种标记都供这张图像下次被取走之前确认拷贝读完。
    * 值只在锁里加，栅栏的完成值只会往前走到某个已提交拷贝的位置。 */
   if (t450_on) {
      /* 取锁的等待单独记一段：链路里每一步都在锁内，锁外的排队时间不该算到
       * CopyResource 或同步令牌上。 */
      const uint64_t lock_begin_ns = os_time_get_nano();

      wsi_win32_ctx_lock(chain->ctx);
      const uint64_t lock_end_ns = os_time_get_nano();

      wsi_win32_t450_add(&chain->t450[WSI_WIN32_T450_LOCK],
                         (lock_end_ns - lock_begin_ns) / 1000);
      t450_mark = lock_end_ns;
   } else {
      wsi_win32_ctx_lock(chain->ctx);
   }
   chain->ctx->context->CopyResource(back_buffer, image->d3d11.texture);
   back_buffer->Release();
   WSI_T450_MARK(WSI_WIN32_T450_COPYRES);
   if (wsi_win32_copy_wait_uses_fence(chain, image)) {
      image->d3d11.fence_value = ++chain->ctx->fence_value;
      chain->ctx->context4->Signal(chain->ctx->fence, image->d3d11.fence_value);
      image->d3d11.copy_pending = true;
   } else if (image->d3d11.copy_done) {
      chain->ctx->context->End(image->d3d11.copy_done);
      image->d3d11.copy_pending = true;
   }
   WSI_T450_MARK(WSI_WIN32_T450_TOKEN);
   wsi_win32_ctx_unlock(chain->ctx);
   /* 放锁的时间不算进下一段 */
   WSI_T450_RESET();

   /* 交帧前等拷贝：MESA_VK_WSI_DEBUG=copysync 的诊断开关，与
    * FIFO_LATEST_READY 的正常路径共用这一个等待点。开关用来在开发板上对照
    * "等拷贝完成再 Present1"之后回退是否消失（dwm 是不是读到了没写完的后备
    * 缓冲）；FIFO_LATEST_READY 靠它让 DXGI 看到的每个请求都已就绪。两处都不
    * 在即时上下文的锁里：wsi_win32_wait_copy_done 每轮只持锁查一次。 */
   if ((WSI_DEBUG & WSI_DEBUG_COPYSYNC) ||
       chain->present.sync.wait_copy_before_present) {
      const VkResult copy_result =
         wsi_win32_wait_copy_done(chain, image, OS_TIMEOUT_INFINITE);

      if (copy_result != VK_SUCCESS) {
         chain->status = copy_result;
         wsi_win32_set_image_idle(chain, image);
         return copy_result;
      }
      if (WSI_DEBUG & WSI_DEBUG_COPYSYNC)
         wsi_win32_log_copysync();
   }
   /* 这一段与上面那次等拷贝同属 copywait：正常（不打卡 copysync）时它是 0 */
   WSI_T450_MARK(WSI_WIN32_T450_COPYWAIT);

   WSI_T450_RESET();
   if (chain->surface->visual && chain->surface->current_swapchain != chain) {
      chain->surface->visual->SetContent(chain->dxgi11);
      wsi->dxgi.dcomp->Commit();
      chain->surface->current_swapchain = chain;
   }
   WSI_T450_MARK(WSI_WIN32_T450_DCOMP);

   /* 呈现模式定这一帧怎么交：FIFO、FIFO_RELAXED 等垂直同步，IMMEDIATE 与
    * MAILBOX 立刻交。节奏与撕裂标志取链上按模式缓存的值（建链时定、逐帧换模式
    * 时重算）。组合交换链建的时候 Flags 是 0（没有
    * DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING），所以不能传
    * DXGI_PRESENT_ALLOW_TEARING，否则 Present1 返回 DXGI_ERROR_INVALID_CALL。 */
   const struct wsi_win32_present_sync sync = chain->present.sync;
   const UINT sync_interval = (UINT)sync.sync_interval;
   const UINT present_flags = sync.allow_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0;
   DXGI_PRESENT_PARAMETERS params = { 0, NULL };

   /* Present1 在内部刷新并使用 D3D11 即时上下文 [推断]，同样在链的即时上下文的
    * 锁里调。呈现队列已满时它会阻塞到有空位（FIFO 下约一个刷新周期），这段时间
    * 其它链的拷贝与查询跟着等；不能移出锁外，否则与它们并发使用即时上下文。 */
   image->state = WSI_IMAGE_QUEUED;

   /* 置位可能早于记账（Present1 返回之前这一帧已经离开 DXGI 队列），所以
    * LATENCY 链的键在呈现之前取好，呈现失败时退回。没有未完成帧时记下最近
    * 进展的时刻：停滞判定从这一帧入列开始算，不能拿上一次进展的旧时刻立即判。 */
   uint32_t latency_key = 0;
   uint64_t present_now = 0;
   if (chain->base.present_wait_enabled &&
       chain->pwait_source == WSI_WIN32_PWAIT_SOURCE_LATENCY) {
      present_now = os_time_get_nano();
      mtx_lock(&chain->present_progress_mutex);
      const bool idle =
         wsi_win32_latency_outstanding(&chain->latency) == 0;
      latency_key = wsi_win32_latency_present(&chain->latency);
      if (idle)
         chain->last_progress_ns = present_now;
      mtx_unlock(&chain->present_progress_mutex);
   }

   if (t450_on) {
      const uint64_t lock_begin_ns = os_time_get_nano();

      wsi_win32_ctx_lock(chain->ctx);
      const uint64_t lock_end_ns = os_time_get_nano();

      wsi_win32_t450_add(&chain->t450[WSI_WIN32_T450_LOCK],
                         (lock_end_ns - lock_begin_ns) / 1000);
      t450_mark = lock_end_ns;
   } else {
      wsi_win32_ctx_lock(chain->ctx);
   }
   /* 应用给的 HDR 元数据在 Present1 之前交给 DXGI（规范：下一次呈现时生效）。
    * dirty 先清：失败不重试，避免每帧重复同一行日志。 */
   if (chain->hdr_metadata_dirty) {
      chain->hdr_metadata_dirty = false;
      wsi_win32_apply_hdr_metadata(chain);
   }
   WSI_T450_MARK(WSI_WIN32_T450_HDR);
   /* 帧记录里的 present_us 只量 Present1 这一次调用，不含转交元数据。 */
   const bool log_frames = (WSI_DEBUG & WSI_DEBUG_FRAMES) != 0;
   const uint64_t present_start_ns = log_frames ? os_time_get_nano() : 0;

   WSI_T450_RESET();
   hr = chain->dxgi11->Present1(sync_interval, present_flags, &params);
   WSI_T450_MARK(WSI_WIN32_T450_PRESENT1);
   const uint64_t present_us = log_frames ?
      (os_time_get_nano() - present_start_ns) / 1000 : 0;

   /* 判定通过之后、Present1 之前丢掉独占时 DXGI 返回 INVALID_CALL（开发板实测
    * 0x887A0001）。窗口链再取一次全屏状态：为假时按 MODE_LOST 处理，不记
    * chain->status，并在私有上下文上 ClearState 加 Flush，不让这一帧的拷贝留到
    * 下一次 ResizeBuffers 之后。 */
   bool fse_mode_lost = false;
   if (chain->fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW &&
       (int32_t)hr == (int32_t)DXGI_ERROR_INVALID_CALL) {
      BOOL fullscreen = FALSE;
      const HRESULT fs_hr = chain->dxgi11->GetFullscreenState(&fullscreen, NULL);

      if (SUCCEEDED(fs_hr) && !fullscreen) {
         fse_mode_lost = true;
         if (chain->ctx != NULL && chain->ctx->context != NULL) {
            chain->ctx->context->ClearState();
            chain->ctx->context->Flush();
         }
      }
   }

   /* FRAME_STATS 链的键是这一帧的 GetLastPresentCount（与帧统计的 PresentCount
    * 同一坐标）。在释放即时上下文的锁之前取，失败时这一帧不入列。 */
   uint32_t stats_key = 0;
   bool stats_key_ok = false;
   int32_t stats_hr = 0;
   if (chain->base.present_wait_enabled && SUCCEEDED(hr) &&
       chain->pwait_source == WSI_WIN32_PWAIT_SOURCE_FRAME_STATS) {
      UINT count = 0;

      stats_hr = (int32_t)chain->dxgi11->GetLastPresentCount(&count);
      /* 0 是“还没有成功的呈现”的取值，不能当键：按它退环会把这一帧过早判为
       * 完成。没有键时这一帧不入列，等待由停滞放行收尾。 */
      stats_key = (uint32_t)count;
      stats_key_ok = SUCCEEDED(stats_hr) && count != 0;
   }

   /* 帧记录的其余字段在同一次持锁里取：两项计数都反映调用 Present1 之后的值。
    * 取不到时记为没有，帧序核对按"不判"处理。 */
   WSI_T450_RESET();
   struct wsi_win32_frame_order_input frame = { 0 };
   if (log_frames) {
      UINT last_present_count = 0;
      DXGI_FRAME_STATISTICS frame_stats = {};

      frame.valid = true;
      frame.backbuffer = backbuffer_index;
      frame.buffer_count = chain->dxgi11_buffer_count;
      frame.present_hr = (int32_t)hr;
      frame.present_count_ok =
         SUCCEEDED(chain->dxgi11->GetLastPresentCount(&last_present_count));
      frame.present_count = (uint32_t)last_present_count;
      frame.stats_ok =
         SUCCEEDED(chain->dxgi11->GetFrameStatistics(&frame_stats));
      frame.stats_present_count = frame_stats.PresentCount;
      frame.stats_present_refresh_count = frame_stats.PresentRefreshCount;
      frame.stats_sync_refresh_count = frame_stats.SyncRefreshCount;
   }
   WSI_T450_MARK(WSI_WIN32_T450_FRAMELOG);
   wsi_win32_ctx_unlock(chain->ctx);
   WSI_T450_RESET();

   /* 帧记录与帧序：这一帧的一行，以及（判定值不是正常与第一帧时）另加一行
    * 原因。上一帧的 Present1 失败不在这里判，由帧序核对按"重新开始"处理。 */
   if (log_frames) {
      const uint32_t frame_seq = ++chain->frame_seq;

      wsi_win32_log_frame(chain, frame_seq, image_index, backbuffer_index,
                          image->d3d11.copy_wait_us, present_us, hr, &frame);

      const enum wsi_win32_frame_order order =
         wsi_win32_frame_order_judge(&chain->last_frame, &frame);

      if (order != WSI_WIN32_FRAME_ORDER_NORMAL &&
          order != WSI_WIN32_FRAME_ORDER_FIRST) {
         const uint32_t times = ++chain->frame_order_counts[order];

         if (wsi_win32_frame_order_log(times))
            wsi_win32_log_frame_order(chain, frame_seq, &chain->last_frame,
                                      &frame, order, times);
      }

      chain->last_frame = frame;
   }

   /* 返回码分三类：设备移除与重置、显存不足、其它失败（其它失败写一行原因）。
    * DXGI_STATUS_OCCLUDED 当成功。判定在纯函数里，单测直接传入。 */
   result = wsi_win32_present_result_for_hr((int32_t)hr);
   if (fse_mode_lost) {
      chain->fse_acquired = false;
      wsi_win32_log_fse(WSI_WIN32_FSE_NOTE_MODE_LOST_AFTER_PRESENT, chain,
                        "Present1 returned DXGI_ERROR_INVALID_CALL and "
                        "GetFullscreenState returned FALSE",
                        (int32_t)hr,
                        "Present1 0x887a0001 after the pre-present check passed, "
                        "the frame is not presented and the image is returned to "
                        "idle",
                        VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT);
      result = VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT;
   } else if (result == VK_ERROR_OUT_OF_HOST_MEMORY) {
      wsi_win32_log_present_fail(WSI_WIN32_PRESENT_FAIL_PRESENT, hr);
   }

   /* 入列与记账：成功的呈现（含 OCCLUDED）把标识、键与入列时刻压进呈现环，
    * 失败的退回键、不入列。带标识的帧与不带标识的帧都计入 presented，
    * LATENCY 链在同一次持锁里再退回一次，收掉已经完成的这一帧。 */
   if (chain->base.present_wait_enabled) {
      mtx_lock(&chain->present_progress_mutex);

      if (chain->pwait_source == WSI_WIN32_PWAIT_SOURCE_LATENCY) {
         if (result == VK_SUCCESS) {
            if (present_id != 0) {
               wsi_win32_pwait_ring_push(&chain->ring, present_id, latency_key,
                                         present_now);
               if (present_id > chain->last_pushed)
                  chain->last_pushed = present_id;
            }

            const uint64_t done = wsi_win32_pwait_ring_retire(
               &chain->ring, chain->latency.retired);
            if (done > chain->completed)
               chain->completed = done;
         } else {
            wsi_win32_latency_unpresent(&chain->latency);
         }
      } else if (result == VK_SUCCESS) {
         const uint64_t now = os_time_get_nano();
         const bool idle =
            wsi_win32_latency_outstanding(&chain->latency) == 0;

         wsi_win32_latency_present(&chain->latency);
         if (idle)
            chain->last_progress_ns = now;

         if (present_id != 0 && stats_key_ok) {
            wsi_win32_pwait_ring_push(&chain->ring, present_id, stats_key, now);
            if (present_id > chain->last_pushed)
               chain->last_pushed = present_id;
         }
      }

      u_cnd_monotonic_broadcast(&chain->present_progress_cond);
      mtx_unlock(&chain->present_progress_mutex);

      if (present_id != 0 && !stats_key_ok &&
          chain->pwait_source == WSI_WIN32_PWAIT_SOURCE_FRAME_STATS &&
          result == VK_SUCCESS)
         wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_STATS, chain,
                             "GetLastPresentCount", present_id, 0, 0, 0,
                             stats_hr);
   }

   /* 窗口改尺寸：链还能用（DWM 拉伸上屏），按 Vulkan 规定返回 VK_SUBOPTIMAL_KHR
    * 让应用重建；窗口已销毁时返回 VK_ERROR_OUT_OF_DATE_KHR。硬错误优先。 */
   if (result == VK_SUCCESS)
      result = wsi_win32_present_extent(chain);

   /* 硬错误留在链上，后面的取图像也跟着失败；SUBOPTIMAL 与全屏独占丢失只作为
    * 这一帧的结果，不能留在链上（丢失后应用可以再取得独占，取图像不因此失败）。 */
   if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR &&
       result != VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)
      chain->status = result;

   /* 这一帧的 total 与每 WSI_WIN32_T450_EMIT_EVERY 帧一次的快照：放在呈现调用
    * 的最后、图像放回空闲之前，快照这一行自己的 fprintf 不计进任何一段。 */
   if (t450_on) {
      char at_text[16];

      wsi_win32_t450_add(&chain->t450[WSI_WIN32_T450_TOTAL],
                         (os_time_get_nano() - t450_begin) / 1000);
      chain->t450_frames++;
      if (chain->t450_frames % WSI_WIN32_T450_EMIT_EVERY == 0) {
         snprintf(at_text, sizeof(at_text), "%u",
                  (unsigned)chain->t450_frames);
         wsi_win32_t450_emit(chain, at_text);
      }
   }

   wsi_win32_set_image_idle(chain, image);

   return result;
}

static VkResult
wsi_win32_release_images(struct wsi_swapchain *drv_chain,
                         uint32_t count, const uint32_t *indices)
{
   struct wsi_win32_swapchain *chain =
      (struct wsi_win32_swapchain *)drv_chain;

   if (chain->status == VK_ERROR_SURFACE_LOST_KHR)
      return chain->status;

   for (uint32_t i = 0; i < count; i++) {
      uint32_t index = indices[i];
      assert(index < chain->base.image_count);
      assert(chain->images[index].state == WSI_IMAGE_DRAWING);
      wsi_win32_set_image_idle(chain, &chain->images[index]);
   }

   return VK_SUCCESS;
}

/* 逐帧换模式（VkSwapchainPresentModeInfoKHR）：公共层在
 * MESA_VK_WSI_PRESENT_MODE 未设时对每一帧调它。链上的模式与按模式缓存的值一起
 * 换，呈现时不再自己按模式推 DXGI 的节奏。撕裂能力建链后不能改，换模式不动它。 */
static void
wsi_win32_set_present_mode(struct wsi_swapchain *drv_chain,
                           VkPresentModeKHR present_mode)
{
   struct wsi_win32_swapchain *chain =
      (struct wsi_win32_swapchain *)drv_chain;

   /* 软件路线不按 FIFO_LATEST_READY 呈现（这一项只在硬件路线报出）；应用逐帧
    * 换到它时按 FIFO，与建链时退回软件路线的处理相同。 */
   VkPresentModeKHR mode = present_mode;
   if (chain->dxgi11 == NULL && chain->dxgi == NULL &&
       mode == VK_PRESENT_MODE_FIFO_LATEST_READY_KHR) {
      wsi_win32_log_latest_ready_software(chain);
      mode = VK_PRESENT_MODE_FIFO_KHR;
   }

   chain->present = wsi_win32_present_state_switch_mode(chain->present,
                                                        mode);
   chain->base.present_mode = chain->present.present_mode;
}

static bool
wsi_win32_find_idle_image(struct wsi_win32_swapchain *chain,
                          uint32_t *out_image_index)
{
   for (uint32_t i = 0; i < chain->base.image_count; i++) {
      if (chain->images[i].state == WSI_IMAGE_IDLE) {
         *out_image_index = i;
         chain->images[i].state = WSI_IMAGE_DRAWING;
         return true;
      }
   }
   return false;
}

static VkResult
wsi_win32_acquire_idle_cpu_image_locked(struct wsi_win32_swapchain *chain,
                                        const VkAcquireNextImageInfoKHR *info,
                                        uint32_t *out_image_index)
{
   if (wsi_win32_find_idle_image(chain, out_image_index))
      return VK_SUCCESS;

   if (info->timeout == 0)
      return VK_NOT_READY;

   const uint64_t abs_timeout = os_time_get_absolute_timeout(info->timeout);
   struct timespec abs_timespec;
   timespec_from_nsec(&abs_timespec, abs_timeout);
   do {
      int ret = u_cnd_monotonic_timedwait(
         &chain->acquire_cond, &chain->acquire_mutex, &abs_timespec);
      if (ret == thrd_timedout)
         return VK_TIMEOUT;
      else if (ret != thrd_success)
         return VK_ERROR_OUT_OF_DATE_KHR;
   } while (!wsi_win32_find_idle_image(chain, out_image_index));

   return VK_SUCCESS;
}

static inline VkResult
wsi_win32_acquire_idle_cpu_image(struct wsi_win32_swapchain *chain,
                                 const VkAcquireNextImageInfoKHR *info,
                                 uint32_t *out_image_index)
{
   mtx_lock(&chain->acquire_mutex);
   VkResult result = wsi_win32_acquire_idle_cpu_image_locked(chain, info,
                                                             out_image_index);
   mtx_unlock(&chain->acquire_mutex);
   return result;
}

static VkResult
wsi_win32_acquire_next_image(struct wsi_swapchain *drv_chain,
                             const VkAcquireNextImageInfoKHR *info,
                             uint32_t *image_index)
{
   struct wsi_win32_swapchain *chain =
      (struct wsi_win32_swapchain *)drv_chain;

   /* Bail early if the swapchain is broken */
   if (chain->status != VK_SUCCESS)
      return chain->status;

   /* acquire timeout has to be explicitly handled for sw wsi */
   if (!chain->dxgi) {
      /* 等空闲图像与等拷贝完成共用应用给的同一个截止时刻 */
      const uint64_t deadline =
         (uint64_t)os_time_get_absolute_timeout(info->timeout);
      VkResult result = wsi_win32_acquire_idle_cpu_image(chain, info, image_index);

      /* rk3588gpu-win：这张图像上一次的 GPU 拷贝可能还在读它，交给应用之前先
       * 等读完（没拷贝过的图像 copy_pending 为假，helper 自己跳过）。这条分支
       * 也覆盖 d3d11 硬件路径：它的 chain->dxgi 为空，走的是同一个取图像流程。
       * 等在这里而不是锁里：acquire_mutex 只保护状态，不让呈现线程跟着停。
       * 没等到时这张图像没有交给应用，放回空闲；超时按 Vulkan 的规定，timeout
       * 为 0 时返回 VK_NOT_READY。设备丢失同时记在链上。 */
      if (result == VK_SUCCESS) {
         struct wsi_win32_image *image = &chain->images[*image_index];

         /* 帧记录里的 copy_wait_us 就是这一段：开关关着时不取时刻，等到的那一
          * 刻也不多读一次时钟。 */
         const bool timed = (WSI_DEBUG & WSI_DEBUG_FRAMES) != 0;
         const uint64_t wait_start_ns = timed ? os_time_get_nano() : 0;

         result = wsi_win32_wait_copy_done(chain, image, deadline);
         if (timed)
            image->d3d11.copy_wait_us =
               (os_time_get_nano() - wait_start_ns) / 1000;

         if (result != VK_SUCCESS) {
            if (result == VK_TIMEOUT && info->timeout == 0)
               result = VK_NOT_READY;
            else if (result == VK_ERROR_DEVICE_LOST)
               chain->status = result;
            wsi_win32_set_image_idle(chain, image);
         }
      }

      return result;
   }

   if (wsi_win32_find_idle_image(chain, image_index))
      return VK_SUCCESS;

   assert(chain->dxgi);
   uint32_t index = chain->dxgi->GetCurrentBackBufferIndex();
   if (chain->images[index].state == WSI_IMAGE_DRAWING) {
      index = (index + 1) % chain->base.image_count;
      assert(chain->images[index].state == WSI_IMAGE_QUEUED);
   }
   if (chain->wsi->wsi->WaitForFences(chain->base.device, 1,
                                      &chain->base.fences[index],
                                      false, info->timeout) != VK_SUCCESS)
      return VK_TIMEOUT;

   *image_index = index;
   chain->images[index].state = WSI_IMAGE_DRAWING;
   return VK_SUCCESS;
}

static VkResult
wsi_win32_queue_present_dxgi(struct wsi_win32_swapchain *chain,
                             struct wsi_win32_image *image,
                             uint64_t present_id,
                             const VkPresentRegionKHR *damage)
{
   uint32_t rect_count = damage ? damage->rectangleCount : 0;
   STACK_ARRAY(RECT, rects, rect_count);

   for (uint32_t r = 0; r < rect_count; r++) {
      rects[r].left = damage->pRectangles[r].offset.x;
      rects[r].top = damage->pRectangles[r].offset.y;
      rects[r].right = damage->pRectangles[r].offset.x + damage->pRectangles[r].extent.width;
      rects[r].bottom = damage->pRectangles[r].offset.y + damage->pRectangles[r].extent.height;
   }

   DXGI_PRESENT_PARAMETERS params = {
      rect_count,
      rects,
   };

   image->state = WSI_IMAGE_QUEUED;
   /* 节奏与撕裂标志取链上按模式缓存的值：建链时按当时模式定下，逐帧换模式时
    * 只改节奏，撕裂能力跟着建链时的 ALLOW_TEARING 标志走。 */
   const struct wsi_win32_present_sync sync = chain->present.sync;
   const UINT sync_interval = (UINT)sync.sync_interval;
   const UINT present_flags = sync.allow_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0;

   HRESULT hres = chain->dxgi->Present1(sync_interval, present_flags, &params);
   switch (hres) {
   case DXGI_ERROR_DEVICE_REMOVED: return VK_ERROR_DEVICE_LOST;
   case E_OUTOFMEMORY: return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   default:
      if (FAILED(hres))
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      break;
   }

   /* D3D12 队列路线的链也按帧统计完成等待（FRAME_STATS）。只有
    * 启用了呈现等待的链才做这一步，其余链交给 DXGI 的调用序列保持不变。 */
   if (chain->base.present_wait_enabled &&
       chain->pwait_source == WSI_WIN32_PWAIT_SOURCE_FRAME_STATS) {
      UINT count = 0;
      int32_t count_hr = (int32_t)chain->dxgi->GetLastPresentCount(&count);
      /* 0 是“还没有成功的呈现”的取值，不能当键（理由同 d3d11 路径） */
      const bool count_ok = SUCCEEDED(count_hr) && count != 0;
      const uint64_t now = os_time_get_nano();

      mtx_lock(&chain->present_progress_mutex);
      const bool idle = wsi_win32_latency_outstanding(&chain->latency) == 0;

      wsi_win32_latency_present(&chain->latency);
      if (idle)
         chain->last_progress_ns = now;

      if (present_id != 0 && count_ok) {
         wsi_win32_pwait_ring_push(&chain->ring, present_id, (uint32_t)count,
                                   now);
         if (present_id > chain->last_pushed)
            chain->last_pushed = present_id;
      }

      u_cnd_monotonic_broadcast(&chain->present_progress_cond);
      mtx_unlock(&chain->present_progress_mutex);

      if (present_id != 0 && !count_ok)
         wsi_win32_log_pwait(WSI_WIN32_PWAIT_NOTE_STATS, chain,
                             "GetLastPresentCount", present_id, 0, 0, 0,
                             count_hr);
   }

   /* 退回软件路径时 wsi_win32_surface_unbind_dcomp 放掉了视觉，这里按空跳过 */
   if (chain->surface->visual && chain->surface->current_swapchain != chain) {
      chain->surface->visual->SetContent(chain->dxgi);
      chain->wsi->dxgi.dcomp->Commit();
      chain->surface->current_swapchain = chain;
   }

   /* Mark the other image idle */
   chain->status = VK_SUCCESS;
   return VK_SUCCESS;
}

/* 软件路线的 StretchBlt 失败：写明窗口、窗口 DC、会话号、GDI 的错误码、链的尺寸
 * 与返回给应用的结果。丢帧与表面丢失分开计数，写法与选路日志相同（第 1、10 次
 * 与 100 的倍数次）：会话 0 里每一帧都会丢弃。字符串用英文，经 ssh 传回的中文
 * 会乱码。 */
static void
wsi_win32_log_sw_blit_fail(const struct wsi_win32_swapchain *chain,
                           DWORD gdi_error, bool window_exists,
                           const struct wsi_win32_sw_present *present)
{
   static uint32_t counts[2];

   const uint32_t n =
      p_atomic_inc_return(&counts[present->frame_dropped ? 0 : 1]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: present: StretchBlt to the window DC failed: hwnd %p "
           "(exists %d), window DC %p, session %d, GetLastError %lu, "
           "swapchain %ux%u; %s (this reason %u times)\n",
           (void *)chain->wnd, (int)window_exists, (void *)chain->chain_dc,
           chain->wsi->d3d11.session_id, (unsigned long)gdi_error,
           chain->extent.width, chain->extent.height,
           present->frame_dropped ?
              "this session cannot present, the frame is dropped and "
              "vkQueuePresentKHR returns VK_SUCCESS" :
              "vkQueuePresentKHR returns VK_ERROR_SURFACE_LOST_KHR and the "
              "swapchain stays in that state",
           (unsigned)n);
}

static VkResult
wsi_win32_queue_present(struct wsi_swapchain *drv_chain,
                        uint32_t image_index,
                        uint64_t present_id,
                        const VkPresentRegionKHR *damage)
{
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *) drv_chain;
   assert(image_index < chain->base.image_count);
   struct wsi_win32_image *image = &chain->images[image_index];

   assert(image->state == WSI_IMAGE_DRAWING);

   if (chain->dxgi)
      return wsi_win32_queue_present_dxgi(chain, image, present_id, damage);

   if (chain->dxgi11)
      return wsi_win32_queue_present_d3d11(chain, image, image_index,
                                           present_id);

   /* 被接管的退休窗口链：DXGI 交换链已移给新链，图像是导入的共享纹理、没有可
    * 拷的 CPU 位图，不能落到下面的软件路线。按链状态返回。 */
   if (chain->fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW) {
      wsi_win32_set_image_idle(chain, image);
      return chain->status != VK_SUCCESS ? chain->status :
         VK_ERROR_OUT_OF_DATE_KHR;
   }

   char *ptr = (char *)image->base.cpu_map;
   char *dptr = (char *)image->sw.ppvBits;

   /* 硬件呈现的建立让 wsi->sw 为 false，wsi_common.c 不再替软件路径等栅栏，
    * 所以这里补上同一个等待（见 wsi_common.c 的链等待）。wsi->sw 为
    * 真时公共层已经等过一次，这里不再等第二次。
    * 返回值丢弃：这个等待也丢弃返回值，软件路径不返回 DEVICE_LOST。 */
   if (!chain->wsi->wsi->sw)
      (void)chain->wsi->wsi->WaitForFences(chain->base.device, 1,
                                           &chain->base.fences[image_index], true,
                                           ~0ull);

   for (unsigned h = 0; h < chain->extent.height; h++) {
      memcpy(dptr, ptr, chain->extent.width * 4);
      dptr += image->sw.bmp_row_pitch;
      ptr += image->base.row_pitches[0];
   }
   SetLastError(ERROR_SUCCESS);
   if (!StretchBlt(chain->chain_dc, 0, 0, chain->extent.width, chain->extent.height, image->sw.dc, 0, 0, chain->extent.width, chain->extent.height, SRCCOPY)) {
      /* 错误码先取：后面的 IsWindow 会改写它。结果的判定在
       * wsi_win32_sw_present_result 里，纯函数，单测直接传入。 */
      const DWORD gdi_error = GetLastError();
      const bool window_exists = chain->wnd && IsWindow(chain->wnd);
      const struct wsi_win32_sw_present present =
         wsi_win32_sw_present_result(false, window_exists,
                                     chain->wsi->d3d11.session_id);

      wsi_win32_log_sw_blit_fail(chain, gdi_error, window_exists, &present);

      /* 丢弃的一帧不改链的状态：下一帧仍然可以取图像与呈现 */
      if (present.result != VK_SUCCESS)
         chain->status = present.result;
   }

   /* 软件路线的呈现返回即完成（IMMEDIATE）：presented 与 retired
    * 一起加一，未完成数保持 0。会话 0 丢帧（链状态仍为成功）同样推进：那一帧
    * 没有显示，但等待不得挂住。呈现失败时不推进。 */
   if (chain->base.present_wait_enabled && chain->status == VK_SUCCESS) {
      const uint64_t now = os_time_get_nano();

      mtx_lock(&chain->present_progress_mutex);
      wsi_win32_latency_present(&chain->latency);
      wsi_win32_latency_signal(&chain->latency);
      if (present_id > chain->completed)
         chain->completed = present_id;
      chain->last_progress_ns = now;
      u_cnd_monotonic_broadcast(&chain->present_progress_cond);
      mtx_unlock(&chain->present_progress_mutex);
   }

   wsi_win32_set_image_idle(chain, image);

   return chain->status;
}

static VkResult
wsi_win32_surface_create_swapchain_dxgi(
   wsi_win32_surface *surface,
   VkDevice device,
   struct wsi_win32 *wsi,
   const VkSwapchainCreateInfoKHR *create_info,
   struct wsi_win32_swapchain *chain)
{
   IDXGIFactory4 *factory = wsi->dxgi.factory;
   ID3D12CommandQueue *queue =
      (ID3D12CommandQueue *)wsi->wsi->win32.get_d3d12_command_queue(device);

   DXGI_ALPHA_MODE alpha_mode;
   switch (create_info->compositeAlpha) {
   case VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR:
      alpha_mode = DXGI_ALPHA_MODE_IGNORE;
      break;
   case VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR:
      alpha_mode = DXGI_ALPHA_MODE_PREMULTIPLIED;
      break;
   case VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR:
      alpha_mode = DXGI_ALPHA_MODE_STRAIGHT;
      break;
   default:
      alpha_mode = DXGI_ALPHA_MODE_UNSPECIFIED;
      break;
   }

   DXGI_SWAP_CHAIN_DESC1 desc = {
      create_info->imageExtent.width,
      create_info->imageExtent.height,
      DXGI_FORMAT_B8G8R8A8_UNORM,
      create_info->imageArrayLayers > 1,  // Stereo
      { 1 },                              // SampleDesc
      0,                                  // Usage (filled in below)
      create_info->minImageCount,
      DXGI_SCALING_STRETCH,
      DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,
      alpha_mode,
      chain->base.present_mode == VK_PRESENT_MODE_IMMEDIATE_KHR ?
         DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u
   };

   if (create_info->imageUsage &
       (VK_IMAGE_USAGE_SAMPLED_BIT |
        VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT))
      desc.BufferUsage |= DXGI_USAGE_SHADER_INPUT;

   if (create_info->imageUsage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
      desc.BufferUsage |= DXGI_USAGE_RENDER_TARGET_OUTPUT;

   IDXGISwapChain1 *swapchain1;
   if (FAILED(factory->CreateSwapChainForComposition(queue, &desc, NULL, &swapchain1)) ||
       FAILED(swapchain1->QueryInterface(&chain->dxgi)))
      return VK_ERROR_INITIALIZATION_FAILED;

   swapchain1->Release();

   if (wsi_win32_surface_bind_dcomp(surface, wsi, chain, chain->dxgi) != S_OK)
      return VK_ERROR_INITIALIZATION_FAILED;

   return VK_SUCCESS;
}

/* 建一条交换链。d3d11 为真时走硬件呈现：合成交换链、DComp 目标、每张图像是导入
 * 的共享纹理；为假时就是软件路径（GPU 拷回主机可见缓冲，StretchBlt 画到
 * 窗口 DC）。steps 只在 d3d11 时写，记录各步的返回码供选路与退回日志用。
 * color_row 是格式表的行号（-1 表示 dozen 的 DXGI 路线，没有查表），记在链上供
 * 建链的格式、色彩空间设置与每帧的元数据转交取用。失败时把失败的那一步写进
 * *failed_step，调用方拒绝非 8 位格式时用它写出原因。 */
static VkResult
wsi_win32_create_chain(
   wsi_win32_surface *surface,
   VkDevice device,
   struct wsi_device *wsi_device,
   const VkSwapchainCreateInfoKHR *create_info,
   const VkAllocationCallbacks *allocator,
   bool d3d11,
   int32_t color_row,
   enum wsi_win32_fse_chain fse_kind,
   HMONITOR fse_monitor,
   struct wsi_win32_swapchain *fse_old,
   bool fse_takeover,
   struct wsi_win32_present_steps *steps,
   const char **failed_step,
   struct wsi_swapchain **swapchain_out)
{
   struct wsi_win32 *wsi =
      (struct wsi_win32 *) wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];

   const unsigned num_images = create_info->minImageCount;
   struct wsi_win32_swapchain *chain;
   size_t size = sizeof(*chain) + num_images * sizeof(chain->images[0]);

   chain = (wsi_win32_swapchain *)vk_zalloc(allocator, size,
                     8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);

   if (chain == NULL)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   chain->color_row = color_row;
   chain->fse_kind = fse_kind;
   chain->fse_monitor = fse_monitor;

   int ret = mtx_init(&chain->acquire_mutex, mtx_plain);
   if (ret != thrd_success) {
      vk_free(allocator, chain);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   ret = u_cnd_monotonic_init(&chain->acquire_cond);
   if (ret != thrd_success) {
      mtx_destroy(&chain->acquire_mutex);
      vk_free(allocator, chain);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   ret = mtx_init(&chain->present_progress_mutex, mtx_plain);
   if (ret != thrd_success) {
      u_cnd_monotonic_destroy(&chain->acquire_cond);
      mtx_destroy(&chain->acquire_mutex);
      vk_free(allocator, chain);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   ret = u_cnd_monotonic_init(&chain->present_progress_cond);
   if (ret != thrd_success) {
      mtx_destroy(&chain->present_progress_mutex);
      u_cnd_monotonic_destroy(&chain->acquire_cond);
      mtx_destroy(&chain->acquire_mutex);
      vk_free(allocator, chain);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   ret = mtx_init(&chain->fse_mutex, mtx_plain);
   if (ret != thrd_success) {
      u_cnd_monotonic_destroy(&chain->present_progress_cond);
      mtx_destroy(&chain->present_progress_mutex);
      u_cnd_monotonic_destroy(&chain->acquire_cond);
      mtx_destroy(&chain->acquire_mutex);
      vk_free(allocator, chain);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   chain->fse_inited = true;

   chain->pwait_inited = true;
   /* 默认软件路线：呈现返回即完成。硬件两条路线在下面定下来源。 */
   chain->pwait_source = WSI_WIN32_PWAIT_SOURCE_IMMEDIATE;
   chain->latency.n = 1;
   wsi_win32_pwait_ring_init(&chain->ring);

   /* 这条链的即时上下文：设备级那一份（选路退回软件路径时为空），销毁的最后
    * 一步放掉这份引用。全屏独占的窗口链换用自己私有的那一份，在下面建。 */
   if (fse_kind != WSI_WIN32_FSE_CHAIN_WINDOW)
      chain->ctx = wsi_win32_ctx_ref(wsi->d3d11.ctx);

   /* 呈现等待的判定与 wsi_swapchain_init 里设的 present_wait_enabled 相同，但
    * 合成交换链在 wsi_swapchain_init 之前就要建（图像按交换链的后备缓冲建），
    * 所以这里先算一遍；建完 init 之后两者相等。 */
   VK_FROM_HANDLE(vk_device, vk_dev, device);
   const bool present_wait =
      vk_dev->enabled_features.presentWait ||
      (create_info->flags & VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR);

   /* 硬件呈现的两步先做：合成交换链与 DComp 目标。任一步失败就不必再建图像，
    * 直接交出这条半成品，由调用方退回软件路径重建。 */
   if (d3d11) {
      chain->hw_steps = steps;
      chain->wsi = wsi;
      chain->surface = surface;

      if (fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW) {
         /* 窗口链直接画到窗口上，没有 DComp 视觉；表面上残留的视觉先解绑，避免
          * 视觉的内容盖住窗口链（F7）。 */
         if (surface->visual != NULL)
            wsi_win32_surface_unbind_dcomp(surface, wsi);

         steps->composition_swapchain = wsi_win32_create_window_swapchain(
            wsi, create_info, chain, fse_old, fse_takeover, failed_step);
      } else {
         steps->composition_swapchain =
            wsi_win32_create_composition_swapchain(wsi, create_info, chain,
                                                   present_wait, failed_step);
         if (steps->composition_swapchain == S_OK) {
            steps->dcomp_target = wsi_win32_surface_bind_dcomp(
               surface, wsi, chain, (IUnknown *)chain->dxgi11);
            if (steps->dcomp_target != S_OK)
               *failed_step = "binding the composition swapchain to the window";
         }
      }

      if (steps->composition_swapchain != S_OK ||
          steps->dcomp_target != S_OK) {
         /* 退回软件路径前先解除窗口绑定，再按最少的那几样放手 */
         wsi_win32_surface_unbind_dcomp(surface, wsi);
         wsi_win32_swapchain_destroy(&chain->base, allocator);

         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   struct wsi_dxgi_image_params dxgi_image_params = {
      { WSI_IMAGE_TYPE_DXGI },
   };
   /* D3D11 路线没有中间图像，STORAGE 用途直接落在导入的共享纹理上（见
    * wsi_win32_dxgi_storage_blit）；只有 dozen 的 DXGI 路线为它配 blit */
   dxgi_image_params.storage_image =
      wsi_win32_dxgi_storage_blit(d3d11, create_info->imageUsage);

   struct wsi_cpu_image_params cpu_image_params = {
      { WSI_IMAGE_TYPE_CPU },
   };

   bool supports_dxgi = wsi->dxgi.factory &&
                        wsi->dxgi.dcomp &&
                        wsi->wsi->win32.get_d3d12_command_queue;
   struct wsi_base_image_params *image_params;
   if (d3d11) {
      image_params = &dxgi_image_params.base;
   } else {
      image_params = supports_dxgi ?
         &dxgi_image_params.base : &cpu_image_params.base;

      /* dozen 的 DXGI 路线也按帧统计完成等待（present_wait_enabled 为假时
       * queue_present_dxgi 不取统计，调用序列保持不变） */
      if (image_params->image_type == WSI_IMAGE_TYPE_DXGI)
         chain->pwait_source = WSI_WIN32_PWAIT_SOURCE_FRAME_STATS;
   }

   VkResult result = wsi_swapchain_init(wsi_device, &chain->base, device,
                                        create_info, image_params,
                                        allocator);
   if (result != VK_SUCCESS) {
      /* wsi_swapchain_init 失败时自己收过尾（base_inited 仍为假）：这里放掉
       * dxgi11、解除窗口绑定，与图像建立失败走同一份清理，再由调用方按软件
       * 路径重建这条链。 */
      if (d3d11)
         *failed_step = "creating the swapchain images";
      wsi_win32_surface_unbind_dcomp(surface, wsi);
      wsi_win32_swapchain_destroy(&chain->base, allocator);
      return result;
   }

   chain->base_inited = true;

   chain->base.destroy = wsi_win32_swapchain_destroy;
   chain->base.get_wsi_image = wsi_win32_get_wsi_image;
   chain->base.acquire_next_image = wsi_win32_acquire_next_image;
   chain->base.release_images = wsi_win32_release_images;
   chain->base.queue_present = wsi_win32_queue_present;
   chain->base.wait_for_present = wsi_win32_wait_for_present;
   chain->base.wait_for_present2 = wsi_win32_wait_for_present;
   chain->base.set_hdr_metadata = wsi_win32_set_hdr_metadata;
   chain->base.set_present_mode = wsi_win32_set_present_mode;
   chain->base.present_mode = wsi_swapchain_get_present_mode(wsi_device, create_info);
   chain->extent = create_info->imageExtent;

   /* 建链时算过的呈现等待判定与公共层设的必须一致：合成交换链的等待对象标志
    * 按前者定，时间线信号量按后者建。 */
   assert(chain->base.present_wait_enabled == present_wait);

   chain->wsi = wsi;
   chain->status = VK_SUCCESS;

   chain->surface = surface;

   /* 这条链走不走硬件路线：D3D11 的两条链与 dozen 的 DXGI 路线都是，软件路线
    * 不是。这个判定要在下面的 goto 之前算好：C++ 跳过带初值的声明是 Microsoft
    * 扩展，编译器会为 goto 写出警告。 */
   const bool hardware_chain =
      d3d11 || image_params->image_type == WSI_IMAGE_TYPE_DXGI;

   if (d3d11) {
      /* 图像改成导入的共享纹理：线性布局、只认 D3D11_TEXTURE_BIT 的 NT 句柄，
       * 建内存改走 wsi_win32_create_d3d11_image_mem。不改 wsi_common.c 的
       * WSI_IMAGE_TYPE 表（定义在其它文件里），用 DXGI 类型
       * （不配 blit、不带 CPU 映）再覆盖这里的图像参数。 */
      struct wsi_image_info *info = &chain->base.image_info;

      /* 这里只换建内存的函数，不建 blit.image：公共层配了 blit 时
       * finish_create 会以空的 blit.image 为目标录拷贝命令 */
      assert(chain->base.blit.type == WSI_SWAPCHAIN_NO_BLIT);

      info->create.tiling = VK_IMAGE_TILING_LINEAR;
      info->ext_mem = (VkExternalMemoryImageCreateInfo) {
         VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
         NULL,
         VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT,
      };
      __vk_append_struct(&info->create, &info->ext_mem);
      info->create_mem = wsi_win32_create_d3d11_image_mem;
   } else if (image_params->image_type == WSI_IMAGE_TYPE_DXGI) {
      result = wsi_win32_surface_create_swapchain_dxgi(surface, device, wsi, create_info, chain);
      if (result != VK_SUCCESS) {
         *failed_step = "CreateSwapChainForComposition on the D3D12 queue";
         goto fail;
      }
   }

   for (uint32_t image = 0; image < num_images; image++) {
      result = wsi_win32_image_init(device, chain,
                                    create_info, allocator,
                                    &chain->images[image]);
      if (result != VK_SUCCESS) {
         if (d3d11)
            *failed_step = "creating a swapchain image";
         goto fail;
      }

      chain->base.image_count++;
   }

   /* FIFO_LATEST_READY 只在硬件路线上呈现。呈现模式表按建链选路的同一条件报告
    * 它；硬件链建立失败退回软件路线时，这条链按 FIFO 呈现并写一行原因。 */
   if (!hardware_chain &&
       chain->base.present_mode == VK_PRESENT_MODE_FIFO_LATEST_READY_KHR) {
      wsi_win32_log_latest_ready_software(chain);
      chain->base.present_mode = VK_PRESENT_MODE_FIFO_KHR;
   }

   /* 建链时定下交帧节奏与撕裂能力：DXGI 交换链的 ALLOW_TEARING 标志只能在建链
    * 时给，只有 dozen 的 D3D12 路线按 IMMEDIATE 打开它（见
    * wsi_win32_surface_create_swapchain_dxgi）；D3D11 的两条链（合成链与独占的
    * 窗口链）与软件路线都不带，所以换成 IMMEDIATE 时立刻交帧但不撕裂。 */
   chain->present = wsi_win32_present_state_init(
      chain->base.present_mode,
      chain->dxgi != NULL &&
         chain->base.present_mode == VK_PRESENT_MODE_IMMEDIATE_KHR);

   chain->hw_steps = NULL;

   /* 表面上记当前的窗口链：下一条窗口链按它判断接管或“窗口已被占用” */
   if (fse_kind == WSI_WIN32_FSE_CHAIN_WINDOW)
      surface->window_swapchain = chain;

   *swapchain_out = &chain->base;

   return VK_SUCCESS;

fail:
   /* 退回软件路径（或直接把错误回给应用）前解除窗口的 DComp 绑定：视觉树还
    * 挂着这条链时软件路径的 GetDC 加 StretchBlt 画不到窗口上。 */
   wsi_win32_surface_unbind_dcomp(surface, wsi);
   wsi_win32_swapchain_destroy(&chain->base, allocator);
   return result;
}

static VkResult
wsi_win32_surface_create_swapchain(
   VkIcdSurfaceBase *icd_surface,
   VkDevice device,
   struct wsi_device *wsi_device,
   const VkSwapchainCreateInfoKHR *create_info,
   const VkAllocationCallbacks *allocator,
   struct wsi_swapchain **swapchain_out)
{
   wsi_win32_surface *surface = (wsi_win32_surface *)icd_surface;
   struct wsi_win32 *wsi =
      (struct wsi_win32 *) wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];

   assert(create_info->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);

   /* 格式与色彩空间必须是格式表里的一对：合成链与共享纹理的 DXGI 格式、色彩
    * 空间的设置、元数据的转交都按这一行做。dozen 的 DXGI 路线（驱动注册了
    * get_d3d12_command_queue）有自己的格式表，不查。vkCreateSwapchainKHR
    * 的错误码里没有 VK_ERROR_FORMAT_NOT_SUPPORTED，应用给了表外的一对时返回
    * VK_ERROR_INITIALIZATION_FAILED。 */
   int32_t color_row = -1;
   if (wsi->wsi->win32.get_d3d12_command_queue == NULL) {
      color_row = wsi_win32_color_find(create_info->imageFormat,
                                       create_info->imageColorSpace);
      if (color_row < 0) {
         wsi_win32_log_color_unknown(create_info);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   }

   const char *failed_step = NULL;

   /* 设备级建立与选路：第一次建链时做，之后直接用结果。上下文结构分配失败时
    * 这次建链回内存不足，路线留到下次建链再定 */
   VkResult setup_result = wsi_win32_ensure_present(wsi);
   if (setup_result != VK_SUCCESS)
      return setup_result;

   /* 全屏独占的输入：fullScreenExclusive 与 Windows 显示器。缺 Win32Info 时按
    * 窗口所在的显示器处理（规范的 VU 要求应用提供，驱动不崩溃）。 */
   const VkSurfaceFullScreenExclusiveInfoEXT *fse_info =
      (const VkSurfaceFullScreenExclusiveInfoEXT *)vk_find_struct_const(
         create_info->pNext, SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT);
   const int32_t fse_value =
      fse_info != NULL ? (int32_t)fse_info->fullScreenExclusive : 0;
   const VkSurfaceFullScreenExclusiveWin32InfoEXT *win32_info =
      (const VkSurfaceFullScreenExclusiveWin32InfoEXT *)vk_find_struct_const(
         create_info->pNext, SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT);
   HMONITOR fse_monitor = win32_info != NULL ? win32_info->hmonitor : NULL;

   if (fse_monitor == NULL)
      fse_monitor = MonitorFromWindow(surface->base.hwnd, MONITOR_DEFAULTTONEAREST);

   const bool hw_ok = wsi->d3d11.route.path == WSI_WIN32_PRESENT_D3D11;
   struct wsi_win32_fse_rect output_rect = { 0, 0, 0, 0 };
   bool output_found = false;

   if (fse_value == WSI_WIN32_FSE_APPLICATION_CONTROLLED && hw_ok &&
       fse_monitor != NULL)
      output_found = wsi_win32_fse_output_find(wsi, fse_monitor, NULL,
                                               &output_rect);

   const struct wsi_win32_fse_choice fse_choice = wsi_win32_fse_kind(
      fse_value, hw_ok, output_found, create_info->imageExtent, output_rect,
      win32_info != NULL && win32_info->hmonitor != NULL);

   if (fse_choice.kind == WSI_WIN32_FSE_CHAIN_FAILED) {
      /* 选链失败：四种条件各用一个计数键，行内写出对象与取值。无链可写时
       * window 取建链参数里的 hwnd。 */
      char detail[224];
      enum wsi_win32_fse_note note;
      const char *step;

      if (fse_monitor == NULL) {
         note = WSI_WIN32_FSE_NOTE_BUILD_FAIL_NO_MONITOR;
         step = "no monitor for the window";
      } else if (!hw_ok) {
         note = WSI_WIN32_FSE_NOTE_BUILD_FAIL_HW_ROUTE;
         step = "the hardware route is not available";
      } else if (!output_found) {
         note = WSI_WIN32_FSE_NOTE_BUILD_FAIL_NO_OUTPUT;
         step = "no output of this adapter is the monitor";
      } else {
         note = WSI_WIN32_FSE_NOTE_BUILD_FAIL_EXTENT;
         step = "the image extent differs from the monitor rectangle";
      }

      snprintf(detail, sizeof detail,
               "window %p, fullScreenExclusive %d, hw_ok %s, output_found %s, "
               "imageExtent %ux%u, output rect %dx%d, monitor %p",
               (void *)surface->base.hwnd, (int)fse_value,
               hw_ok ? "true" : "false", output_found ? "true" : "false",
               create_info->imageExtent.width, create_info->imageExtent.height,
               (int)(output_rect.right - output_rect.left),
               (int)(output_rect.bottom - output_rect.top),
               (void *)fse_monitor);

      wsi_win32_log_fse(note, NULL, step, 0, detail, fse_choice.result);
      return fse_choice.result;
   }

   struct wsi_win32_swapchain *fse_old = NULL;
   if (create_info->oldSwapchain != VK_NULL_HANDLE) {
      VK_FROM_HANDLE(wsi_swapchain, old_swapchain, create_info->oldSwapchain);
      fse_old = (struct wsi_win32_swapchain *)old_swapchain;
   }

   bool fse_takeover = false;

   if (fse_choice.kind == WSI_WIN32_FSE_CHAIN_WINDOW) {
      struct wsi_win32_swapchain *current = surface->window_swapchain;

      if (current != NULL && current->fse_retired) {
         surface->window_swapchain = NULL;
         current = NULL;
      }

      if (current != NULL) {
         if (fse_old == NULL) {
            wsi_win32_log_fse(
               WSI_WIN32_FSE_NOTE_NATIVE_IN_USE_NO_OLD, current,
               "oldSwapchain is VK_NULL_HANDLE", 0,
               "the window still has the window swapchain of this surface",
               VK_ERROR_NATIVE_WINDOW_IN_USE_KHR);
            return VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
         }

         if (fse_old != current) {
            char detail[128];

            snprintf(detail, sizeof detail,
                     "oldSwapchain %p is not the window swapchain %p",
                     (void *)fse_old, (void *)current);

            wsi_win32_log_fse(
               WSI_WIN32_FSE_NOTE_NATIVE_IN_USE_OTHER_OLD, current,
               "oldSwapchain is not the window swapchain of this surface", 0,
               detail, VK_ERROR_NATIVE_WINDOW_IN_USE_KHR);
            return VK_ERROR_NATIVE_WINDOW_IN_USE_KHR;
         }

         /* 旧链持有独占、两条都是窗口链且同一表面时接管（规范：旧链先放掉，
          * 新链自动取得）；否则让旧链退休，再建一条新的窗口链。 */
         if (fse_old->fse_acquired) {
            const struct wsi_win32_fse_handover handover =
               wsi_win32_fse_takeover(fse_old->fse_kind,
                                      fse_old->surface == surface,
                                      fse_choice.kind);
            fse_takeover = handover.take;
         }

         if (!fse_takeover) {
            wsi_win32_fse_retire_window_chain(current);
            surface->window_swapchain = NULL;
         }
      }
   } else {
      /* 合成链：表面上的窗口链先退出独占并放掉 DXGI 对象，再按现有做法绑定
       * DComp（F7：不先清掉视觉时画面属于视觉）。 */
      struct wsi_win32_swapchain *current = surface->window_swapchain;

      if (current != NULL) {
         if (!current->fse_retired)
            wsi_win32_fse_retire_window_chain(current);
         surface->window_swapchain = NULL;
      }
   }

   if (wsi->d3d11.route.path == WSI_WIN32_PRESENT_D3D11) {
      /* 累计设备级各步的返回码，硬件路径那几步由 wsi_win32_create_chain 填 */
      struct wsi_win32_present_steps steps = wsi->d3d11.steps;
      VkResult result = wsi_win32_create_chain(surface, device, wsi_device,
                                               create_info, allocator,
                                               true, color_row, fse_choice.kind,
                                               fse_monitor, fse_old,
                                               fse_takeover, &steps,
                                               &failed_step, swapchain_out);
      if (result == VK_SUCCESS) {
         if (fse_info != NULL) {
            wsi_win32_log_fse(
               fse_choice.kind == WSI_WIN32_FSE_CHAIN_WINDOW ?
                  WSI_WIN32_FSE_NOTE_CHAIN_WINDOW :
                  WSI_WIN32_FSE_NOTE_CHAIN_COMPOSITION,
               (struct wsi_win32_swapchain *)*swapchain_out,
               fse_choice.kind == WSI_WIN32_FSE_CHAIN_WINDOW ?
                  "CreateSwapChainForHwnd or a takeover" :
                  "CreateSwapChainForComposition",
               0, NULL, VK_SUCCESS);
         }
         return VK_SUCCESS;
      }

      /* 失败之后的去向（wsi_win32_hw_chain_fail_next）：主机内存不足原样交回，
       * 不是选路问题，不写退回行也不退回软件路线 */
      const enum wsi_win32_hw_fail_next next = wsi_win32_hw_chain_fail_next(
         result, fse_choice.kind == WSI_WIN32_FSE_CHAIN_WINDOW,
         color_row < 0 || wsi_win32_color_sw_ok(color_row));
      if (next == WSI_WIN32_HW_FAIL_RETURN_RESULT)
         return result;

      if (fse_choice.kind == WSI_WIN32_FSE_CHAIN_WINDOW) {
         /* 独占链不退回软件路线：写失败的那一步与返回码，直接回给应用 */
         char detail[192];

         snprintf(detail, sizeof detail,
                  "window %p, imageExtent %ux%u, minImageCount %u, monitor %p",
                  (void *)surface->base.hwnd, create_info->imageExtent.width,
                  create_info->imageExtent.height,
                  create_info->minImageCount, (void *)fse_monitor);

         wsi_win32_log_fse(WSI_WIN32_FSE_NOTE_BUILD_FAIL_CREATE, NULL,
                           failed_step != NULL ? failed_step :
                              "creating the window swapchain",
                           steps.composition_swapchain, detail, result);
         return VK_ERROR_INITIALIZATION_FAILED;
      }

      /* 硬件路径任一步失败：写一行原因，按软件路径重建这条链 */
      const struct wsi_win32_present_route route = wsi_win32_decide_present_route(
         wsi->wsi->sw, wsi->d3d11.session_id, wsi->d3d11.luid_valid,
         wsi->wsi->win32.import_image_memory_d3d11 != NULL, &steps);
      wsi_win32_log_route("swapchain", wsi->d3d11.session_id, &route);

      /* 非 8 位格式的硬件路线失败时不退回软件路线：软件路线按 32 位 8 位通道
       * 逐行拷贝，10 位与 FP16 的内容会变成错误的颜色。写格式、色彩空间、
       * 失败的那一步与返回码：那一步记在 steps 里时取它的返回码，否则取这次
       * 建链的返回码（图像建立失败时 steps 里没有它的位置）。 */
      if (next == WSI_WIN32_HW_FAIL_INIT_FAILED) {
         wsi_win32_log_color_hw_failed(
            create_info,
            failed_step != NULL ? failed_step :
               wsi_win32_present_reason_name(route.reason),
            route.step_result != 0 ? route.step_result : (int32_t)result);
         return VK_ERROR_INITIALIZATION_FAILED;
      }
   } else if (color_row >= 0 && !wsi_win32_color_sw_ok(color_row)) {
      /* 选路本身就是软件（会话 0、MESA_VK_WSI_DEBUG=sw 等）：同样不建 */
      wsi_win32_log_color_sw_reject(create_info, &wsi->d3d11.route,
                                    wsi->d3d11.session_id);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   return wsi_win32_create_chain(surface, device, wsi_device, create_info,
                                 allocator, false, color_row, fse_choice.kind,
                                 fse_monitor, fse_old, false, NULL,
                                 &failed_step, swapchain_out);
}

static IDXGIFactory4 *
dxgi_get_factory(bool debug)
{
   HMODULE dxgi_mod = LoadLibraryA("DXGI.DLL");
   if (!dxgi_mod) {
      return NULL;
   }

   typedef HRESULT(WINAPI *PFN_CREATE_DXGI_FACTORY2)(UINT flags, REFIID riid, void **ppFactory);
   PFN_CREATE_DXGI_FACTORY2 CreateDXGIFactory2;

   CreateDXGIFactory2 = (PFN_CREATE_DXGI_FACTORY2)GetProcAddress(dxgi_mod, "CreateDXGIFactory2");
   if (!CreateDXGIFactory2) {
      return NULL;
   }

   UINT flags = 0;
   if (debug)
      flags |= DXGI_CREATE_FACTORY_DEBUG;

   IDXGIFactory4 *factory;
   HRESULT hr = CreateDXGIFactory2(flags, IID_PPV_ARGS(&factory));
   if (FAILED(hr)) {
      return NULL;
   }

   return factory;
}

static IDCompositionDevice *
dcomp_get_device()
{
   HMODULE dcomp_mod = LoadLibraryA("DComp.DLL");
   if (!dcomp_mod) {
      return NULL;
   }

   typedef HRESULT (STDAPICALLTYPE *PFN_DCOMP_CREATE_DEVICE)(IDXGIDevice *, REFIID, void **);
   PFN_DCOMP_CREATE_DEVICE DCompositionCreateDevice;

   DCompositionCreateDevice = (PFN_DCOMP_CREATE_DEVICE)GetProcAddress(dcomp_mod, "DCompositionCreateDevice");
   if (!DCompositionCreateDevice) {
      return NULL;
   }

   IDCompositionDevice *device;
   HRESULT hr = DCompositionCreateDevice(NULL, IID_PPV_ARGS(&device));
   if (FAILED(hr)) {
      return NULL;
   }

   return device;
}

/* vkAcquireFullScreenExclusiveModeEXT：取得应用控制的独占全屏。
 *
 * 只对 APPLICATION_CONTROLLED 建出来的窗口链有效。取得只持这条链自己的
 * fse_mutex，不持任何跨链的锁：SetFullscreenState 与 ResizeBuffers 都要等窗口
 * 的消息线程，持锁会拖住别的链。切换之前先在这个链的私有上下文上 ClearState，
 * 后备缓冲的直接与间接引用由每帧 Present1 之后放掉，这里没有持着的引用。
 *
 * SetFullscreenState(TRUE, output) 成功之后才 ResizeBuffers（
 * MODE_CHANGE_IN_PROGRESS 还没做完切换，这时不能呈现）。SetFullscreenState(TRUE)
 * 返回 S_OK 或这个成功类状态码时立刻把 fse_acquired 置真，不依赖后面的
 * ResizeBuffers：DXGI 已经进入或正在进入全屏，标志要与实际状态一致（全屏
 * 状态下不得释放交换链）。整体结果不是 VK_SUCCESS 时回滚一次
 * SetFullscreenState(FALSE, NULL)：回滚成功才清标志，回滚失败保留为真，让放掉
 * 与销毁还能再退出一次全屏。结果由 wsi_win32_fse_acquire_result 定：设备移除类
 * 失败时链状态记 VK_ERROR_DEVICE_LOST（这个入口的错误码里没有 DEVICE_LOST）。 */
VKAPI_ATTR VkResult VKAPI_CALL
wsi_AcquireFullScreenExclusiveModeEXT(VkDevice device, VkSwapchainKHR swapchain)
{
   VK_FROM_HANDLE(wsi_swapchain, base, swapchain);
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *)base;

   (void)device;

   enum wsi_win32_fse_note note = WSI_WIN32_FSE_NOTE_ACQUIRE_FAIL;
   const char *step = NULL;
   char detail[192];
   bool steps_run = false;
   bool rollback = false;
   bool acquired_now = false;
   bool set_fullscreen;
   struct wsi_win32_fse_acquire acquired;
   HRESULT hr_rollback = S_OK;
   VkResult result = VK_SUCCESS;
   HRESULT hr_set = S_OK;
   HRESULT hr_resize = S_OK;
   IDXGIOutput *output = NULL;

   detail[0] = '\0';

   if (chain->fse_kind != WSI_WIN32_FSE_CHAIN_WINDOW) {
      wsi_win32_log_fse_steps(
         WSI_WIN32_FSE_NOTE_ACQUIRE_NOT_WINDOW, chain,
         "the swapchain is not an application controlled window swapchain",
         NULL, false, S_OK, S_OK, VK_ERROR_INITIALIZATION_FAILED);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   mtx_lock(&chain->fse_mutex);

   if (chain->dxgi11 == NULL || chain->fse_retired) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      note = WSI_WIN32_FSE_NOTE_ACQUIRE_RETIRED;
      step = "the swapchain is retired or has no DXGI swapchain";
      snprintf(detail, sizeof detail,
               "dxgi11 %p, fse_retired %s, fse_acquired %s",
               (void *)chain->dxgi11, chain->fse_retired ? "true" : "false",
               chain->fse_acquired ? "true" : "false");
      goto out;
   }

   if (!IsWindow(wsi_win32_chain_hwnd(chain))) {
      result = VK_ERROR_SURFACE_LOST_KHR;
      note = WSI_WIN32_FSE_NOTE_ACQUIRE_WINDOW_GONE;
      step = "the window of the swapchain is gone";
      snprintf(detail, sizeof detail, "window %p is not a window any more",
               (void *)wsi_win32_chain_hwnd(chain));
      goto out;
   }

   if (chain->status == VK_ERROR_DEVICE_LOST) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      note = WSI_WIN32_FSE_NOTE_ACQUIRE_DEVICE_LOST;
      step = "the swapchain device is lost";
      snprintf(detail, sizeof detail, "the chain status is VK_ERROR_DEVICE_LOST");
      goto out;
   }

   if (chain->fse_acquired) {
      /* 规范把重复取得列为有效用法错误；保持现状并按成功返回，不切换两次 */
      note = WSI_WIN32_FSE_NOTE_ACQUIRE_ALREADY;
      step = "the swapchain already holds exclusive full-screen";
      snprintf(detail, sizeof detail, "fse_acquired is true");
      goto out;
   }

   if (!wsi_win32_fse_output_find(chain->wsi, chain->fse_monitor, &output,
                                  NULL)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      note = WSI_WIN32_FSE_NOTE_ACQUIRE_NO_OUTPUT;
      step = "the monitor has no DXGI output on this adapter";
      snprintf(detail, sizeof detail, "monitor %p has no output of this adapter",
               (void *)chain->fse_monitor);
      goto out;
   }

   /* 切换之前先清掉即时上下文里的状态，保证后备缓冲没有直接被引用的地方。
    * 本文件每帧 Present1 之后立刻放掉后备缓冲的引用，这里没有持着的引用，否则
    * ResizeBuffers 会返回 DXGI_ERROR_INVALID_CALL 并在调试层报
    * ResizeBuffers_UnreleasedReferences。 */
   if (chain->ctx != NULL && chain->ctx->context != NULL)
      chain->ctx->context->ClearState();

   steps_run = true;
   hr_set = (HRESULT)chain->dxgi11->SetFullscreenState(TRUE, output);
   output->Release();

   /* DXGI 已进入全屏或正在进入（成功类状态码）时立刻记下，不等 ResizeBuffers：
    * 后面的步骤失败也必须在销毁与放掉时能退出全屏。 */
   set_fullscreen = (int32_t)hr_set == WSI_WIN32_FSE_S_OK ||
                    (int32_t)hr_set == DXGI_STATUS_MODE_CHANGE_IN_PROGRESS;
   if (set_fullscreen)
      chain->fse_acquired = true;

   if (hr_set == S_OK) {
      hr_resize = (HRESULT)chain->dxgi11->ResizeBuffers(
         chain->fse_buffer_count, chain->extent.width, chain->extent.height,
         (DXGI_FORMAT)chain->fse_format, 0);
   }

   acquired = wsi_win32_fse_acquire_result((int32_t)hr_set, (int32_t)hr_resize);

   result = acquired.result;
   if (acquired.device_lost)
      chain->status = VK_ERROR_DEVICE_LOST;
   note = result == VK_SUCCESS ? WSI_WIN32_FSE_NOTE_ACQUIRE_OK :
      WSI_WIN32_FSE_NOTE_ACQUIRE_FAIL;

   /* 整体失败而 DXGI 已经进入或正在进入全屏：回滚一次，不留在“DXGI 全屏而标志
    * 为真”的状态。回滚成功才清标志；回滚失败保留为真，让放掉与销毁还能再退一次
    * 全屏。 */
   if (result != VK_SUCCESS && set_fullscreen) {
      hr_rollback = (HRESULT)chain->dxgi11->SetFullscreenState(FALSE, NULL);
      if (hr_rollback == S_OK)
         chain->fse_acquired = false;
      rollback = true;
   }

   step = "SetFullscreenState(TRUE) followed by ResizeBuffers";

   /* 第一步没有返回 S_OK 时 ResizeBuffers 没有调，别让 0x00000000 看成 S_OK */
   if (hr_set != S_OK)
      snprintf(detail, sizeof detail,
               "ResizeBuffers was not called because SetFullscreenState did not "
               "return S_OK");

out:
   acquired_now = chain->fse_acquired;

   mtx_unlock(&chain->fse_mutex);

   wsi_win32_log_fse_steps(note, chain, step,
                           detail[0] != '\0' ? detail : NULL, steps_run,
                           (int32_t)hr_set, (int32_t)hr_resize, result);

   if (rollback) {
      char rb[160];

      /* 回滚的那一行与取得的那一行分开写：回滚本身的成功与失败是两种原因 */
      snprintf(rb, sizeof rb,
               "rollback SetFullscreenState(FALSE) 0x%08x, fse_acquired %s",
               (uint32_t)hr_rollback, acquired_now ? "true" : "false");

      wsi_win32_log_fse_steps(
         hr_rollback == S_OK ? WSI_WIN32_FSE_NOTE_ACQUIRE_ROLLBACK_OK :
            WSI_WIN32_FSE_NOTE_ACQUIRE_ROLLBACK_FAIL,
         chain, "roll back to windowed after the acquire failed", rb, true,
         (int32_t)hr_set, (int32_t)hr_resize, result);
   }

   return result;
}

/* vkReleaseFullScreenExclusiveModeEXT：放掉独占全屏。先退出全屏再 ResizeBuffers，
 * 同样只持这条链自己的 fse_mutex，切换之前先 ClearState。只有
 * SetFullscreenState(FALSE, NULL) 返回 S_OK 才清 fse_acquired；失败时保留为真并
 * 写一行：窗口最小化、被遮挡或别的程序在前台时 DXGI 返回 NOT_CURRENTLY_AVAILABLE，
 * 这时全屏并没有退出，标志要与实际状态一致，销毁还能再退一次。窗口已经不在了按
 * VK_ERROR_SURFACE_LOST_KHR 返回；其余失败只写日志并返回 VK_SUCCESS（规范给这个
 * 入口列的错误码里没有 INITIALIZATION_FAILED，见 wsi_common_win32_fse.h）。 */
VKAPI_ATTR VkResult VKAPI_CALL
wsi_ReleaseFullScreenExclusiveModeEXT(VkDevice device, VkSwapchainKHR swapchain)
{
   VK_FROM_HANDLE(wsi_swapchain, base, swapchain);
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *)base;

   (void)device;

   enum wsi_win32_fse_note note = WSI_WIN32_FSE_NOTE_RELEASE_DONE;
   const char *step = NULL;
   char detail[192];
   bool steps_run = false;
   HRESULT hr_set = S_OK;
   HRESULT hr_resize = S_OK;
   bool window_exists;
   VkResult result = VK_SUCCESS;

   detail[0] = '\0';

   if (chain->fse_kind != WSI_WIN32_FSE_CHAIN_WINDOW) {
      wsi_win32_log_fse_steps(
         WSI_WIN32_FSE_NOTE_RELEASE_NOT_WINDOW, chain,
         "the swapchain is not an application controlled window swapchain",
         NULL, false, S_OK, S_OK, VK_SUCCESS);
      return VK_SUCCESS;
   }

   mtx_lock(&chain->fse_mutex);

   window_exists = IsWindow(wsi_win32_chain_hwnd(chain)) != 0;

   if (chain->dxgi11 == NULL || chain->fse_retired) {
      result = window_exists ? VK_SUCCESS : VK_ERROR_SURFACE_LOST_KHR;
      note = WSI_WIN32_FSE_NOTE_RELEASE_RETIRED;
      step = "the swapchain is retired or has no DXGI swapchain";
      snprintf(detail, sizeof detail, "dxgi11 %p, window %p", (void *)chain->dxgi11,
               (void *)wsi_win32_chain_hwnd(chain));
      goto out;
   }

   if (!chain->fse_acquired) {
      note = WSI_WIN32_FSE_NOTE_RELEASE_NOT_ACQUIRED;
      step = "the swapchain does not hold exclusive full-screen";
      snprintf(detail, sizeof detail, "fse_acquired is false");
      goto out;
   }

   if (chain->ctx != NULL && chain->ctx->context != NULL)
      chain->ctx->context->ClearState();

   steps_run = true;
   hr_set = (HRESULT)chain->dxgi11->SetFullscreenState(FALSE, NULL);
   hr_resize = (HRESULT)chain->dxgi11->ResizeBuffers(
      chain->fse_buffer_count, chain->extent.width, chain->extent.height,
      (DXGI_FORMAT)chain->fse_format, 0);

   if (hr_set == S_OK) {
      chain->fse_acquired = false;

      if (hr_resize == S_OK) {
         note = WSI_WIN32_FSE_NOTE_RELEASE_DONE;
         step = "SetFullscreenState(FALSE) followed by ResizeBuffers";
      } else {
         /* 已经退出全屏（前提满足），只是后备缓冲没换成窗口尺寸 */
         note = WSI_WIN32_FSE_NOTE_RELEASE_RESIZE_FAIL_CLEARED;
         step = "SetFullscreenState(FALSE) succeeded but ResizeBuffers failed";
         snprintf(detail, sizeof detail,
                  "the swapchain is windowed, ResizeBuffers will be retried on the "
                  "next acquire");
      }
   } else {
      /* 没有退出全屏：保留标志，让销毁与下一次放掉还能再退一次 */
      note = WSI_WIN32_FSE_NOTE_RELEASE_SET_FAIL_KEPT;
      step = "SetFullscreenState(FALSE) failed";
      snprintf(detail, sizeof detail,
               "the exclusive full-screen is kept, fse_acquired stays true");
   }

   if (wsi_win32_fse_hr_is_device_lost((int32_t)hr_set))
      chain->status = VK_ERROR_DEVICE_LOST;

   result = wsi_win32_fse_release_result((int32_t)hr_set, window_exists);

out:
   mtx_unlock(&chain->fse_mutex);

   wsi_win32_log_fse_steps(note, chain, step,
                           detail[0] != '\0' ? detail : NULL, steps_run,
                           (int32_t)hr_set, (int32_t)hr_resize, result);

   return result;
}

/* vkGetPhysicalDeviceSurfacePresentModes2EXT：与 get_present_modes 返回同一组。
 * 输入结构里的 surface 决定平台，其余字段不参与。 */
VKAPI_ATTR VkResult VKAPI_CALL
wsi_GetPhysicalDeviceSurfacePresentModes2EXT(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceSurfaceInfo2KHR *pSurfaceInfo,
   uint32_t *pPresentModeCount, VkPresentModeKHR *pPresentModes)
{
   VK_FROM_HANDLE(vk_physical_device, device, physicalDevice);
   ICD_FROM_HANDLE(VkIcdSurfaceBase, surface, pSurfaceInfo->surface);
   struct wsi_device *wsi_device = device->wsi_device;
   struct wsi_interface *iface = wsi_device->wsi[surface->platform];

   return iface->get_present_modes(surface, wsi_device, pPresentModeCount,
                                   pPresentModes);
}

/* vkGetDeviceGroupSurfacePresentModes2EXT：只返回 LOCAL，与
 * wsi_GetDeviceGroupSurfacePresentModesKHR 相同。 */
VKAPI_ATTR VkResult VKAPI_CALL
wsi_GetDeviceGroupSurfacePresentModes2EXT(
   VkDevice device,
   const VkPhysicalDeviceSurfaceInfo2KHR *pSurfaceInfo,
   VkDeviceGroupPresentModeFlagsKHR *pModes)
{
   (void)device;
   (void)pSurfaceInfo;

   *pModes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
   return VK_SUCCESS;
}

VkResult
wsi_win32_init_wsi(struct wsi_device *wsi_device,
                   const VkAllocationCallbacks *alloc,
                   VkPhysicalDevice physical_device)
{
   struct wsi_win32 *wsi;
   VkResult result;

   wsi = (wsi_win32 *)vk_zalloc(alloc, sizeof(*wsi), 8,
                   VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
   if (!wsi) {
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      goto fail;
   }

   wsi->physical_device = physical_device;
   wsi->alloc = alloc;
   wsi->wsi = wsi_device;

   /* rk3588gpu-win：硬件呈现的设备级建立与选路推迟到第一次建链
    * （wsi_win32_ensure_present），这里只备好那把锁。会话 0、WARP、任一步失败
    * 都靠选路退回软件路径，WSI 初始化不因此失败。 */
   if (mtx_init(&wsi->present_mutex, mtx_plain) != thrd_success) {
      vk_free(alloc, wsi);
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      goto fail;
   }

   if (mtx_init(&wsi->color_mutex, mtx_plain) != thrd_success) {
      mtx_destroy(&wsi->present_mutex);
      vk_free(alloc, wsi);
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      goto fail;
   }

   wsi->base.get_support = wsi_win32_surface_get_support;
   wsi->base.get_capabilities2 = wsi_win32_surface_get_capabilities2;
   wsi->base.get_formats = wsi_win32_surface_get_formats;
   wsi->base.get_formats2 = wsi_win32_surface_get_formats2;
   wsi->base.get_present_modes = wsi_win32_surface_get_present_modes;
   wsi->base.get_present_rectangles = wsi_win32_surface_get_present_rectangles;
   wsi->base.create_swapchain = wsi_win32_surface_create_swapchain;

   wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32] = &wsi->base;

   return VK_SUCCESS;

fail:
   wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32] = NULL;

   return result;
}

void
wsi_win32_finish_wsi(struct wsi_device *wsi_device,
                  const VkAllocationCallbacks *alloc)
{
   struct wsi_win32 *wsi =
      (struct wsi_win32 *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_WIN32];
   if (!wsi)
      return;

   if (wsi->dxgi.factory)
      wsi->dxgi.factory->Release();
   if (wsi->dxgi.dcomp)
      wsi->dxgi.dcomp->Release();
   /* 格式查询用的工厂：没有查询过格式时为空 */
   if (wsi->color_factory)
      wsi->color_factory->Release();

   /* 硬件呈现的即时上下文：每条链的交换链与纹理都已放开，这里放掉 wsi 自己那
    * 一份引用；没有链时它就是最后一份，归零时一并放设备与上下文 */
   wsi_win32_ctx_unref(wsi->d3d11.ctx);
   wsi->d3d11.ctx = NULL;

   mtx_destroy(&wsi->color_mutex);
   mtx_destroy(&wsi->present_mutex);
   vk_free(alloc, wsi);
}
