/*
 * Copyright © 2015 Intel Corporation
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-WSI-SWAP、VK-WSI-HWP

/* rk3588gpu-win：wsi_common_win32.cpp 与五个 wsi_win32_*.cpp（d3d11、fse、hdr、
 * pwait、surface）共用的私有头。里面是这几个文件共用的结构、即时上下文
 * （wsi_win32_d3d11_ctx）与它的 4 个小函数、跨文件用的 3 个枚举，以及跨文件
 * 调用的函数声明。include 块照抄原来 wsi_common_win32.cpp 的那一段，各 .cpp 只
 * 包含这一个头，看到的声明与原来的编译单元相同。
 *
 * 5 个上游结构（struct wsi_win32、wsi_win32_image_state、wsi_win32_image、
 * wsi_win32_surface、wsi_win32_swapchain）原样从 wsi_common_win32.cpp 移来，含我方
 * 加的字段与注释。换上游版本时要在这里合一次上游对这些结构的改动。
 *
 * 这里的函数都是 C++ 链接，只给上面这几个 .cpp 用。wsi_win32_shim_* 是三个上游
 * static 函数（dxgi_get_factory、dcomp_get_device、wsi_win32_set_image_idle）的转接，
 * 定义在 wsi_common_win32.cpp 末尾，上游函数本身照旧 static。
 *
 * 画面：链结构记的窗口交换链（CreateSwapChainForHwnd）建在应用自己的窗口上。
 * WSI 不建窗口、不自己画内容，屏上画面由应用决定，见
 * docs/testing/display-safety.md。 */

#ifndef WSI_COMMON_WIN32_PRIVATE_H
#define WSI_COMMON_WIN32_PRIVATE_H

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
static inline struct wsi_win32_d3d11_ctx *
wsi_win32_ctx_ref(struct wsi_win32_d3d11_ctx *ctx)
{
   if (ctx)
      p_atomic_inc(&ctx->refs);

   return ctx;
}

/* 放一份引用。只有归零的那一次放上下文、设备、销毁锁与结构本身。
 * 栅栏与两档接口也在这一排放：规范保证销毁交换链时没有线程在等待入口里，归零
 * 时等拷贝的线程也都已经离开。 */
static inline void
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
 * 锁；wsi_win32_ctx_create（wsi_win32_d3d11.cpp）建出来时都是假的，走加锁这条路；
 * 全屏独占链的私有上下文建好后在 wsi_win32_fse.cpp 置真。 */
static inline void
wsi_win32_ctx_lock(struct wsi_win32_d3d11_ctx *ctx)
{
   if (!ctx->protected_mt)
      mtx_lock(&ctx->mutex);
}

static inline void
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
 * 按调用拆开，每段一份直方图（wsi_common_win32_rules.h 的 wsi_win32_t450_hist）。名字同时是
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
    * 依据，建链时定下：LATENCY 为启用呈现等待且带帧延迟等待对象的合成链，
    * FRAME_STATS 为独占链、没开呈现等待的合成链与建链退回不带标志的合成链，
    * IMMEDIATE 为软件路线。latency_throttle 与来源分开：为真表示这条链带帧延迟
    * 等待对象（所有建成的合成链，退回不带标志的除外），每帧限流并做延迟记账。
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
   /* 这条链是否限流：建链时由 wsi_win32_comp_pacing_for 定下，之后只读，不用
    * 加锁。为真时这条链有 latency_event，每帧在取即时上下文的锁之前限流，并在
    * Present1 前后做延迟记账；没开呈现等待的限流链只记账、不入列。 */
   bool                       latency_throttle;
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
   /* 按呈现模式缓存的值（wsi_common_win32_rules.h 的 wsi_win32_present_state）：建链时定下，
    * 逐帧换模式时由 wsi_win32_set_present_mode 换成新模式并重算交帧节奏。 */
   struct wsi_win32_present_state present;
   VkExtent2D                 extent;
   HWND wnd;
   HDC chain_dc;
   struct wsi_win32_image     images[0];
};

/* rk3588gpu-win：每帧呈现路径上的问题。同一个原因只写第一次，之后计数，
 * 与选路日志同一个写法。字符串用英文：经 ssh 传回的中文会乱码。 */
enum wsi_win32_present_fail {
   WSI_WIN32_PRESENT_FAIL_EVENT_QUERY = 0,
   WSI_WIN32_PRESENT_FAIL_BACK_BUFFER,
   WSI_WIN32_PRESENT_FAIL_PRESENT,
   WSI_WIN32_PRESENT_FAIL_COUNT,
};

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

/* 跨文件调用的函数。按定义它的文件分组；说明注释在定义处。 */

/* wsi_win32_d3d11.cpp */
const char *
wsi_win32_present_reason_name(enum wsi_win32_present_reason reason);
void
wsi_win32_log_route(const char *object, int32_t session_id,
                    const struct wsi_win32_present_route *route);
void
wsi_win32_log_present_fail(enum wsi_win32_present_fail fail, HRESULT hr);
int32_t
wsi_win32_session_id(void);
bool
wsi_win32_device_luid(VkPhysicalDevice physical_device, LUID *luid);
HRESULT
wsi_win32_ctx_create(struct wsi_win32 *wsi, IDXGIAdapter1 *adapter,
                     struct wsi_win32_d3d11_ctx *ctx,
                     struct wsi_win32_d3d11_ctx **out_ctx, bool *out_is_warp);
HRESULT
wsi_win32_find_adapter(IDXGIFactory4 *factory, const LUID *luid,
                       IDXGIAdapter1 **out_adapter);
VkResult
wsi_win32_ensure_present(struct wsi_win32 *wsi);
int32_t
wsi_win32_create_composition_swapchain(
   struct wsi_win32 *wsi, const VkSwapchainCreateInfoKHR *create_info,
   struct wsi_win32_swapchain *chain, bool present_wait,
   const char **failed_step);
void
wsi_win32_image_release_texture(struct wsi_win32_swapchain *chain,
                                struct wsi_win32_image *image);
VkResult
wsi_win32_create_d3d11_image_mem(const struct wsi_swapchain *drv_chain,
                                 const struct wsi_image_info *info,
                                 struct wsi_image *image);
VkResult
wsi_win32_wait_copy_done(struct wsi_win32_swapchain *chain,
                         struct wsi_win32_image *image,
                         uint64_t deadline_ns);
void
wsi_win32_t450_emit(const struct wsi_win32_swapchain *chain, const char *at);
VkResult
wsi_win32_queue_present_d3d11(struct wsi_win32_swapchain *chain,
                              struct wsi_win32_image *image,
                              uint32_t image_index, uint64_t present_id);

/* wsi_win32_fse.cpp */
bool
wsi_win32_fse_output_find(struct wsi_win32 *wsi, HMONITOR monitor,
                          IDXGIOutput **out_output,
                          struct wsi_win32_fse_rect *out_rect);
bool
wsi_win32_fse_supported_for(struct wsi_win32 *wsi, HWND hwnd,
                            const VkSurfaceFullScreenExclusiveWin32InfoEXT *win32_info);
void
wsi_win32_log_fse(enum wsi_win32_fse_note note,
                  const struct wsi_win32_swapchain *chain, const char *step,
                  int32_t hr, const char *detail, VkResult result);
void
wsi_win32_fse_retire_window_chain(struct wsi_win32_swapchain *chain);
int32_t
wsi_win32_create_window_swapchain(
   struct wsi_win32 *wsi, const VkSwapchainCreateInfoKHR *create_info,
   struct wsi_win32_swapchain *chain, struct wsi_win32_swapchain *old,
   bool takeover, const char **failed_step);

/* wsi_win32_hdr.cpp */
void
wsi_win32_log_color_unknown(const VkSwapchainCreateInfoKHR *create_info);
void
wsi_win32_log_color_hw_failed(const VkSwapchainCreateInfoKHR *create_info,
                              const char *step, int32_t step_result);
void
wsi_win32_log_color_sw_reject(const VkSwapchainCreateInfoKHR *create_info,
                              const struct wsi_win32_present_route *route,
                              int32_t session_id);
void
wsi_win32_log_colorspace_support(int32_t row, HRESULT hr, uint32_t support);
HRESULT
wsi_win32_color_factory_get(struct wsi_win32 *wsi, IDXGIFactory1 **out);
uint32_t
wsi_win32_surface_format_rows(struct wsi_win32 *wsi, HWND hwnd, int32_t *rows);
void
wsi_win32_set_hdr_metadata(struct wsi_swapchain *drv_chain,
                           const VkHdrMetadataEXT *metadata);
void
wsi_win32_apply_hdr_metadata(struct wsi_win32_swapchain *chain);

/* wsi_win32_pwait.cpp */
HWND
wsi_win32_chain_hwnd(const struct wsi_win32_swapchain *chain);
void
wsi_win32_log_pwait(enum wsi_win32_pwait_note note,
                    const struct wsi_win32_swapchain *chain, const char *step,
                    uint64_t target_id, uint32_t presented, uint32_t retired,
                    uint32_t count, int32_t hr);
VkResult
wsi_win32_latency_throttle(struct wsi_win32_swapchain *chain);
VkResult
wsi_win32_wait_for_present(struct wsi_swapchain *drv_chain, uint64_t present_id,
                           uint64_t timeout);

/* wsi_win32_surface.cpp */
bool
wsi_win32_hw_expected(struct wsi_win32 *wsi);
void
wsi_win32_log_latest_ready_software(struct wsi_win32_swapchain *chain);
int32_t
wsi_win32_surface_bind_dcomp(wsi_win32_surface *surface, struct wsi_win32 *wsi,
                             struct wsi_win32_swapchain *chain,
                             IUnknown *content);
void
wsi_win32_surface_unbind_dcomp(wsi_win32_surface *surface,
                               struct wsi_win32 *wsi);
void
wsi_win32_set_present_mode(struct wsi_swapchain *drv_chain,
                           VkPresentModeKHR present_mode);
void
wsi_win32_log_sw_blit_fail(const struct wsi_win32_swapchain *chain,
                           DWORD gdi_error, bool window_exists,
                           const struct wsi_win32_sw_present *present);

/* wsi_common_win32.cpp 末尾：上游 static 函数的转接 */
IDXGIFactory4 *
wsi_win32_shim_dxgi_get_factory(bool debug);
IDCompositionDevice *
wsi_win32_shim_dcomp_get_device(void);
void
wsi_win32_shim_set_image_idle(struct wsi_win32_swapchain *chain,
                              struct wsi_win32_image *image);

#endif /* WSI_COMMON_WIN32_PRIVATE_H */
