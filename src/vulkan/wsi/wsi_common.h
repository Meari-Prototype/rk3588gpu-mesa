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
#ifndef WSI_COMMON_H
#define WSI_COMMON_H

#include <stdint.h>
#include <stdbool.h>

#include "util/log.h"
#include "vk_alloc.h"
#include "vk_dispatch_table.h"
#include "vk_internal_exts.h"
#include "vk_util.h"
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef WSI_ENTRYPOINTS_H
extern const struct vk_instance_entrypoint_table wsi_instance_entrypoints;
extern const struct vk_physical_device_entrypoint_table wsi_physical_device_entrypoints;
extern const struct vk_device_entrypoint_table wsi_device_entrypoints;
#endif

#include <util/list.h>

struct wsi_interface;
struct vk_instance;
struct vk_queue;

struct driOptionCache;

#define VK_ICD_WSI_PLATFORM_MAX (VK_ICD_WSI_PLATFORM_METAL + 1)

#ifdef _WIN32
/* rk3588gpu-win：硬件呈现的选路。
 *
 * 走哪条呈现路径只看四样东西：会话号、物理设备报不报适配器 LUID、Vulkan 驱动
 * 挂没挂导入 D3D11 纹理的回调、每一建立步骤的返回码。判定写成纯函数，调用点
 * 不另加条件，单测直接传入各类返回码。走 D3D11 路径时每张交换链图像是导入的共享
 * 纹理，由 DXGI 合成交换链交给 dwm；退回软件路径时行为保持不变。
 *
 * 设备级建立与选路在第一次建交换链时做，不在 wsi_device_init 里做：驱动在
 * wsi_device_init 返回后才挂导入回调，在里面判永远是"没挂"。
 */
enum wsi_win32_present_path {
   WSI_WIN32_PRESENT_SOFTWARE = 0,
   WSI_WIN32_PRESENT_D3D11,
};

/* 退回原因。每种原因在日志里第一次写全，之后只计数。 */
enum wsi_win32_present_reason {
   WSI_WIN32_REASON_NONE = 0,
   /* MESA_VK_WSI_DEBUG=sw：强制软件路径 */
   WSI_WIN32_REASON_FORCED_SOFTWARE,
   /* 会话 0（服务会话）不能呈现；会话号查不到记 -1，同样处理 */
   WSI_WIN32_REASON_SESSION0,
   /* 物理设备没报 deviceLUID，找不到适配器 */
   WSI_WIN32_REASON_NO_DEVICE_LUID,
   /* Vulkan 驱动没挂导入 D3D11 纹理的回调 */
   WSI_WIN32_REASON_NO_VULKAN_IMPORT,
   /* 建 DXGI 工厂失败，或按 LUID 找不到适配器 */
   WSI_WIN32_REASON_DXGI_FACTORY,
   /* 建 DirectComposition 设备失败 */
   WSI_WIN32_REASON_DCOMP,
   /* 建 D3D11 设备失败 */
   WSI_WIN32_REASON_D3D11_DEVICE,
   /* 适配器给出的是 WARP（或微软基本呈现适配器）设备 */
   WSI_WIN32_REASON_WARP,
   /* 建合成交换链失败（会话 0 返回 0x887A0022） */
   WSI_WIN32_REASON_COMPOSITION_SWAPCHAIN,
   /* 建 DComp 目标、视觉或提交失败 */
   WSI_WIN32_REASON_DCOMP_TARGET,
   /* 建 D3D11 共享纹理失败 */
   WSI_WIN32_REASON_SHARED_TEXTURE,
   /* 取共享纹理的 NT 句柄失败 */
   WSI_WIN32_REASON_SHARED_HANDLE,
   /* Vulkan 侧按 NT 句柄导入失败 */
   WSI_WIN32_REASON_VULKAN_IMPORT,
   WSI_WIN32_REASON_COUNT,
};

/* 每一步的返回码：0 表示成功或没运行这一步，其余按原值记（HRESULT 与 VkResult
 * 的失败值都是负值）。判定按下面结构体里的顺序取第一个非 0 的步骤作原因。 */
struct wsi_win32_present_steps {
   int32_t dxgi_factory;
   int32_t dcomp;
   int32_t d3d11_device;
   int32_t composition_swapchain;
   int32_t dcomp_target;
   int32_t shared_texture;
   int32_t shared_handle;
   int32_t vulkan_import;
   bool device_is_warp;
};

struct wsi_win32_present_route {
   enum wsi_win32_present_path path;
   enum wsi_win32_present_reason reason;
   /* 失败那一步的返回码，或会话号；成功与强制软件路径为 0 */
   int32_t step_result;
};

/* 预判：只看不依赖 D3D 设备的四样（强制软件路径、会话号、LUID、导入回调）。
 * 设备级建立先运行它，不过就不建 DXGI 工厂与 D3D11 设备：开发板会话 1 曾因导入
 * 回调为空判成软件路径，判之前已建好又销毁一个 D3D11 设备，触发内核驱动的
 * 页表问题。reason 为 NONE 表示可以去建。 */
static inline struct wsi_win32_present_route
wsi_win32_precheck_present_route(bool forced_software, int32_t session_id,
                                 bool device_luid_valid, bool vulkan_can_import)
{
   struct wsi_win32_present_route route = {
      .path = WSI_WIN32_PRESENT_SOFTWARE,
      .reason = WSI_WIN32_REASON_NONE,
      .step_result = 0,
   };

   if (forced_software) {
      route.reason = WSI_WIN32_REASON_FORCED_SOFTWARE;
      return route;
   }

   if (session_id <= 0) {
      route.reason = WSI_WIN32_REASON_SESSION0;
      route.step_result = session_id;
      return route;
   }

   if (!device_luid_valid) {
      route.reason = WSI_WIN32_REASON_NO_DEVICE_LUID;
      return route;
   }

   if (!vulkan_can_import) {
      route.reason = WSI_WIN32_REASON_NO_VULKAN_IMPORT;
      return route;
   }

   return route;
}

/* 设备级建立要建哪几样。预判过了三样都建；没过就不建 D3D11 设备。
 * DXGI 工厂与 DComp 设备另有一个用户：dozen 的 D3D12 呈现路径（驱动挂了
 * get_d3d12_command_queue），它照上游在非强制软件路径时建这两样。 */
struct wsi_win32_present_plan {
   bool dxgi_factory;   /* 建 DXGI 工厂；带 D3D11 设备时还按 LUID 找适配器 */
   bool dcomp;          /* 建 DirectComposition 设备 */
   bool d3d11_device;   /* 在适配器上建 D3D11 设备 */
};

static inline struct wsi_win32_present_plan
wsi_win32_present_plan_for(bool forced_software,
                           enum wsi_win32_present_reason precheck_reason,
                           bool driver_uses_d3d12)
{
   struct wsi_win32_present_plan plan = { false, false, false };

   if (forced_software)
      return plan;

   if (precheck_reason == WSI_WIN32_REASON_NONE) {
      plan.dxgi_factory = true;
      plan.dcomp = true;
      plan.d3d11_device = true;
   } else if (driver_uses_d3d12) {
      plan.dxgi_factory = true;
      plan.dcomp = true;
   }

   return plan;
}

static inline struct wsi_win32_present_route
wsi_win32_decide_present_route(bool forced_software, int32_t session_id,
                               bool device_luid_valid, bool vulkan_can_import,
                               const struct wsi_win32_present_steps *steps)
{
   struct wsi_win32_present_route route = wsi_win32_precheck_present_route(
      forced_software, session_id, device_luid_valid, vulkan_can_import);

   if (route.reason != WSI_WIN32_REASON_NONE)
      return route;

   if (steps->dxgi_factory != 0) {
      route.reason = WSI_WIN32_REASON_DXGI_FACTORY;
      route.step_result = steps->dxgi_factory;
      return route;
   }

   if (steps->dcomp != 0) {
      route.reason = WSI_WIN32_REASON_DCOMP;
      route.step_result = steps->dcomp;
      return route;
   }

   if (steps->d3d11_device != 0) {
      route.reason = WSI_WIN32_REASON_D3D11_DEVICE;
      route.step_result = steps->d3d11_device;
      return route;
   }

   if (steps->device_is_warp) {
      route.reason = WSI_WIN32_REASON_WARP;
      return route;
   }

   if (steps->composition_swapchain != 0) {
      route.reason = WSI_WIN32_REASON_COMPOSITION_SWAPCHAIN;
      route.step_result = steps->composition_swapchain;
      return route;
   }

   if (steps->dcomp_target != 0) {
      route.reason = WSI_WIN32_REASON_DCOMP_TARGET;
      route.step_result = steps->dcomp_target;
      return route;
   }

   if (steps->shared_texture != 0) {
      route.reason = WSI_WIN32_REASON_SHARED_TEXTURE;
      route.step_result = steps->shared_texture;
      return route;
   }

   if (steps->shared_handle != 0) {
      route.reason = WSI_WIN32_REASON_SHARED_HANDLE;
      route.step_result = steps->shared_handle;
      return route;
   }

   if (steps->vulkan_import != 0) {
      route.reason = WSI_WIN32_REASON_VULKAN_IMPORT;
      route.step_result = steps->vulkan_import;
      return route;
   }

   route.path = WSI_WIN32_PRESENT_D3D11;
   return route;
}

/* rk3588gpu-win：硬件建链失败之后怎么办。
 *
 * 主机内存不足（经应用或设备的分配回调分配失败）原样交回，不退回软件路线、不写
 * 退回原因：软件路线同样经这组回调分配，规范要求分配失败报
 * VK_ERROR_OUT_OF_HOST_MEMORY（一致性测试 simulate_oom 逐次注入分配失败，只认
 * 内存不足的码）。其余失败照旧：全屏独占的窗口链与非 8 位格式（软件路线画不对
 * 颜色）不退回，返回 VK_ERROR_INITIALIZATION_FAILED；8 位格式按软件路线重建。 */
enum wsi_win32_hw_fail_next {
   /* 把建链的返回码原样交给应用 */
   WSI_WIN32_HW_FAIL_RETURN_RESULT = 0,
   /* 不退回：写失败那一步，返回 VK_ERROR_INITIALIZATION_FAILED */
   WSI_WIN32_HW_FAIL_INIT_FAILED,
   /* 写选路行，按软件路线重建这条链 */
   WSI_WIN32_HW_FAIL_SOFTWARE,
};

static inline enum wsi_win32_hw_fail_next
wsi_win32_hw_chain_fail_next(VkResult result, bool window_chain,
                             bool sw_format_ok)
{
   if (result == VK_ERROR_OUT_OF_HOST_MEMORY)
      return WSI_WIN32_HW_FAIL_RETURN_RESULT;

   if (window_chain || !sw_format_ok)
      return WSI_WIN32_HW_FAIL_INIT_FAILED;

   return WSI_WIN32_HW_FAIL_SOFTWARE;
}

/* rk3588gpu-win：DXGI 图像参数要不要为 STORAGE 用途配中间图像。
 *
 * dozen 的 D3D12 路线把 DXGI 交换链的后备缓冲直接当 Vulkan 图像，后备缓冲不能作
 * 无序访问视图，带 STORAGE 用途时先画到中间图像、呈现时 blit 过去
 * （wsi_dxgi_image_needs_blit）。D3D11 路线的交换链图像本身就是导入的共享纹理，
 * 应用直接写它，每帧由 CopyResource 拷进合成交换链；这条路线只建
 * image->memory，不建中间图像，要了 blit 公共层就会以空的 blit.image 为目标录
 * 拷贝命令（建链时空指针崩溃）。所以 D3D11 路线恒为假。 */
static inline bool
wsi_win32_dxgi_storage_blit(bool d3d11_route, VkImageUsageFlags usage)
{
   return !d3d11_route && (usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0;
}

/* rk3588gpu-win：呈现模式 → DXGI 的呈现节奏。
 *
 * DXGI 的 flip 模型只有两档节奏：SyncInterval 1 每帧等一次垂直同步，0 立刻交。
 * 撕裂要两处同时打开：交换链建的时候带 DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING，
 * 呈现时带 DXGI_PRESENT_ALLOW_TEARING；只给一处 Present1 回
 * DXGI_ERROR_INVALID_CALL，所以 tearing_enabled 由建链时的标志决定，这里跟着走。
 * 每个 Vulkan 呈现模式对应哪一档见 rk3588gpu-win/docs/vulkan/wsi/hw-present/README.md 的表。
 */
struct wsi_win32_present_sync {
   /* IDXGISwapChain3::Present1 的第一个参数，0 或 1 */
   uint32_t sync_interval;
   /* 是否传 DXGI_PRESENT_ALLOW_TEARING */
   bool allow_tearing;
   /* 交帧之前等这一帧的 D3D11 拷贝完成。
    *
    * FIFO_LATEST_READY 用间隔 0：DXGI 在有更新的帧排队时丢弃这一帧，规范要求
    * 每个垂直同步出队的是“已就绪”的请求。先等拷贝完成，交给 DXGI 的每个请求
    * 就都已就绪，DXGI 的“有更新的帧就丢弃”便等于规范的“取最后一个就绪的
    * 请求” [参考: ext-src/vulkan-docs/chapters/VK_KHR_surface/wsi.adoc]。
    * 其余模式不等：FIFO 的 Present1 已按队列限速，间隔 0 的其它模式在 DXGI 的
    * 队列里自行处理，多等一次没有依据。 */
   bool wait_copy_before_present;
};

static inline struct wsi_win32_present_sync
wsi_win32_present_sync_for_mode(VkPresentModeKHR present_mode,
                                bool tearing_enabled)
{
   struct wsi_win32_present_sync sync = {
      .sync_interval = 1,
      .allow_tearing = false,
      .wait_copy_before_present = false,
   };

   switch (present_mode) {
   case VK_PRESENT_MODE_IMMEDIATE_KHR:
      /* 立刻交，不等垂直同步；交换链允许撕裂时同时打开撕裂 */
      sync.sync_interval = 0;
      sync.allow_tearing = tearing_enabled;
      break;
   case VK_PRESENT_MODE_MAILBOX_KHR:
      /* DXGI 没有"只留最新一帧"的一档，用间隔 0 近似：不等垂直同步、不撕裂 */
      sync.sync_interval = 0;
      break;
   case VK_PRESENT_MODE_FIFO_LATEST_READY_KHR:
      /* 间隔 0 在 flip 模型下是"有更新的帧排队时丢弃这一帧"，与规范的"每个
       * 垂直同步把队首起连续已就绪的请求出队、显示最后一个"对应；不传撕裂。
       * 不撕裂时 dwm 在垂直同步时合成。先等本帧的拷贝完成，DXGI 看到的每个
       * 请求就都已就绪。 */
      sync.sync_interval = 0;
      sync.wait_copy_before_present = true;
      break;
   case VK_PRESENT_MODE_FIFO_KHR:
   case VK_PRESENT_MODE_FIFO_RELAXED_KHR:
      /* FIFO_RELAXED 的"错过一次垂直同步就不等"DXGI 没有对应，按 FIFO 处理：
       * 优先不撕裂 */
      sync.sync_interval = 1;
      break;
   default:
      /* 共享呈现的两种模式 WSI 不报给应用（硬件路线报 FIFO 与
       * FIFO_LATEST_READY、软件路线只报 FIFO），遇到按 FIFO 处理 */
      sync.sync_interval = 1;
      break;
   }

   return sync;
}

/* 呈现模式表（`vkGetPhysicalDeviceSurfacePresentModesKHR`）。
 *
 * 硬件呈现路线可用时报告 `FIFO` 与 `FIFO_LATEST_READY` 两项；软件路线（会话 0、
 * 强制软件路径、缺少设备 LUID 或导入回调）只报告 `FIFO`。判定用建链时选路的
 * 同一组条件，调用方传 `wsi_win32_precheck_present_route` 的结论（设备级建立做
 * 过时取它的结果，见 `wsi_win32_hw_expected`）。
 *
 * 硬件路线只报告这两项：DXGI 合成交换链建链时不带 ALLOW_TEARING，`IMMEDIATE`
 * 与 `MAILBOX` 依赖的"立刻交帧/撕裂"在这条链上没有依据；软件路线呈现一次画一次，
 * 没有第二项可报。dozen 的 D3D12 路线不用这张表，仍报 `IMMEDIATE`、`MAILBOX`、
 * `FIFO` 三项。
 */
#define WSI_WIN32_PRESENT_MODE_LIST_MAX 2

struct wsi_win32_present_mode_list {
   uint32_t present_mode_count;
   VkPresentModeKHR present_modes[WSI_WIN32_PRESENT_MODE_LIST_MAX];
};

static inline struct wsi_win32_present_mode_list
wsi_win32_present_modes_for_route(bool hardware_route)
{
   struct wsi_win32_present_mode_list list;

   list.present_mode_count = 1;
   list.present_modes[0] = VK_PRESENT_MODE_FIFO_KHR;

   if (hardware_route) {
      list.present_mode_count = 2;
      list.present_modes[1] = VK_PRESENT_MODE_FIFO_LATEST_READY_KHR;
   }

   return list;
}

/* 呈现模式兼容组（`VK_KHR_surface_maintenance1` 的
 * `VkSurfacePresentModeCompatibilityKHR`）。
 *
 * 兼容组是与给定模式互相兼容的呈现模式集合，按规范必须包含给定的模式。硬件
 * 路线上 `FIFO` 与 `FIFO_LATEST_READY` 互相兼容：两者在同一条合成交换链上只差
 * 同步间隔，DXGI 允许逐次 `Present1` 改间隔。其余模式与软件路线都只有自身。
 * `hardware_route` 表示本表面会不会走硬件呈现路线，与呈现模式的报法同一依据。
 */
#define WSI_WIN32_PRESENT_MODE_COMPAT_MAX 2

struct wsi_win32_present_mode_compat {
   uint32_t present_mode_count;
   VkPresentModeKHR present_modes[WSI_WIN32_PRESENT_MODE_COMPAT_MAX];
};

static inline struct wsi_win32_present_mode_compat
wsi_win32_present_mode_compat_for_mode(VkPresentModeKHR present_mode,
                                       bool hardware_route)
{
   struct wsi_win32_present_mode_compat compat;

   compat.present_mode_count = 1;
   compat.present_modes[0] = present_mode;

   if (hardware_route &&
       (present_mode == VK_PRESENT_MODE_FIFO_KHR ||
        present_mode == VK_PRESENT_MODE_FIFO_LATEST_READY_KHR)) {
      compat.present_mode_count = 2;
      compat.present_modes[1] =
         present_mode == VK_PRESENT_MODE_FIFO_KHR ?
            VK_PRESENT_MODE_FIFO_LATEST_READY_KHR : VK_PRESENT_MODE_FIFO_KHR;
   }

   return compat;
}

/* 链上按呈现模式缓存的值：应用的呈现模式、建链时定下的撕裂能力，以及两者
 * 对应的交帧节奏。
 *
 * 撕裂能力是 DXGI 交换链建链时带的 `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING`，建链
 * 之后不能改，所以它只随建链时的模式定一次。应用在
 * `VkSwapchainPresentModeInfoKHR` 里逐帧换模式时由
 * `wsi_win32_present_state_switch_mode` 换成新的模式并重算节奏：换成 IMMEDIATE
 * 能立刻交帧，交换链没带撕裂标志时仍旧不撕裂。
 */
struct wsi_win32_present_state {
   VkPresentModeKHR present_mode;
   bool tearing_enabled;
   struct wsi_win32_present_sync sync;
};

static inline struct wsi_win32_present_state
wsi_win32_present_state_init(VkPresentModeKHR present_mode,
                             bool tearing_enabled)
{
   struct wsi_win32_present_state state;

   state.present_mode = present_mode;
   state.tearing_enabled = tearing_enabled;
   state.sync = wsi_win32_present_sync_for_mode(present_mode, tearing_enabled);

   return state;
}

static inline struct wsi_win32_present_state
wsi_win32_present_state_switch_mode(struct wsi_win32_present_state state,
                                    VkPresentModeKHR present_mode)
{
   state.present_mode = present_mode;
   state.sync = wsi_win32_present_sync_for_mode(present_mode,
                                                state.tearing_enabled);

   return state;
}

/* rk3588gpu-win：窗口客户区与交换链尺寸不一致时的返回码。
 *
 * 合成交换链的后备缓冲按建链时的尺寸建；窗口改了尺寸之后 DWM 把画面拉伸上屏，
 * 链本身还能用，所以返回 VK_SUBOPTIMAL_KHR 让应用重建。取不到客户区（窗口已销毁）
 * 时这条链再用也没有意义，返回 VK_ERROR_OUT_OF_DATE_KHR。最小化时客户区是 0×0：
 * 那时没有画面要上屏，返回 VK_SUCCESS，与 Present1 返回 DXGI_STATUS_OCCLUDED 时
 * 一样，避免应用每帧都重建交换链。
 */
static inline VkResult
wsi_win32_present_extent_result(bool extent_query_ok,
                                uint32_t current_width,
                                uint32_t current_height,
                                uint32_t chain_width, uint32_t chain_height)
{
   if (!extent_query_ok)
      return VK_ERROR_OUT_OF_DATE_KHR;

   if (current_width == 0 || current_height == 0)
      return VK_SUCCESS;

   if (current_width != chain_width || current_height != chain_height)
      return VK_SUBOPTIMAL_KHR;

   return VK_SUCCESS;
}

/* rk3588gpu-win：Present1 的返回值 → VkResult。
 *
 * 纯函数：调用点不另加条件，单测直接传入各类返回码。参数是
 * IDXGISwapChain1::Present1 的返回值（HRESULT）；本头文件不引 Windows 头，按 32
 * 位整数传入（HRESULT 与 VkResult 的失败值都是负值）。DXGI_STATUS_OCCLUDED 是
 * 成功状态（窗口被遮挡）而不是失败。其它失败按宿主内存不足处理。
 * 取值见 [SDK: winerror.h]。
 */
static inline VkResult
wsi_win32_present_result_for_hr(int32_t hr)
{
   switch (hr) {
   /* 这几个值超过 INT32_MAX，case 标签要转成 int32_t，否则 C++ 侧报窄化错误 */
   case (int32_t)0x087A0001: /* DXGI_STATUS_OCCLUDED：窗口被遮挡，这一帧算交出去了 */
      return VK_SUCCESS;
   case (int32_t)0x887A0005: /* DXGI_ERROR_DEVICE_REMOVED */
   case (int32_t)0x887A0007: /* DXGI_ERROR_DEVICE_RESET */
      return VK_ERROR_DEVICE_LOST;
   case (int32_t)0x8007000E: /* E_OUTOFMEMORY */
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   default:
      /* 其它失败按宿主内存不足；其它非失败状态码当成功 */
      return hr < 0 ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS;
   }
}

/* 软件路线把一帧画到窗口 DC（StretchBlt）之后，这一帧向应用返回什么。
 *
 * - 画成功：VK_SUCCESS。
 * - 画失败、窗口已销毁：VK_ERROR_SURFACE_LOST_KHR，这条链不再可用。
 * - 画失败、窗口还在、进程所在的会话不能呈现（会话 0；会话号查不到记 -1，
 *   同样处理）：丢弃这一帧，返回 VK_SUCCESS，链继续可用。会话 0 没有交互桌面，
 *   GDI 拒绝向窗口 DC 画：开发板实测 StretchBlt 返回假、GetLastError 为 5。
 *   这与窗口最小化或被遮挡相同：没有画面可上屏不是错误。
 * - 画失败、窗口还在、会话能呈现：窗口 DC 已不可用，按表面丢失返回。
 *
 * 不返回 VK_ERROR_MEMORY_MAP_FAILED：它不在 vkQueuePresentKHR 规定的返回值里，
 * 应用无法据此恢复。会话能否呈现的判定与 wsi_win32_precheck_present_route 相同。
 */
struct wsi_win32_sw_present {
   VkResult result;
   /* 这一帧没有画到窗口而仍按成功返回 */
   bool frame_dropped;
};

static inline struct wsi_win32_sw_present
wsi_win32_sw_present_result(bool blit_ok, bool window_exists,
                            int32_t session_id)
{
   struct wsi_win32_sw_present present = {
      .result = VK_SUCCESS,
      .frame_dropped = false,
   };

   if (blit_ok)
      return present;

   if (window_exists && session_id <= 0)
      present.frame_dropped = true;
   else
      present.result = VK_ERROR_SURFACE_LOST_KHR;

   return present;
}

/* 等交换链图像上一次的 D3D11 拷贝完成时，每轮查询之后下一步做什么。
 *
 * 拷贝在 GPU 上与其它上下文（例如长时间的计算派发）排队执行，等多久都可能是
 * 正常的，因此判定不按已等待的时间判丢失，只按设备移除的真实信号判：
 * ID3D11Device::GetDeviceRemovedReason 返回失败，或 GetData 自己返回设备移除类
 * 的错误。超时由应用给的截止时刻决定（vkAcquireNextImageKHR 的 timeout），
 * 呈现路径不限时。
 *
 * 参数都按原值传入：getdata_hr 是 ID3D11DeviceContext::GetData 的返回值；
 * removed_hr 是 GetDeviceRemovedReason 的返回值；时刻是 os_time_get_nano 的
 * 纳秒值，deadline_ns 为 UINT64_MAX 表示不限时。本头文件不引 Windows 头，
 * HRESULT 按 32 位整数传入。取值见 [SDK: winerror.h 的 DXGI_ERROR_DEVICE_REMOVED、
 * DXGI_ERROR_DEVICE_HUNG、DXGI_ERROR_DEVICE_RESET、
 * DXGI_ERROR_DRIVER_INTERNAL_ERROR]；GetDeviceRemovedReason 的返回值见
 * [网页: https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11device-getdeviceremovedreason]。
 */
enum wsi_win32_copy_wait_action {
   /* 拷贝已完成 */
   WSI_WIN32_COPY_WAIT_DONE,
   /* 还没完成，让出之后再查 */
   WSI_WIN32_COPY_WAIT_POLL,
   /* 还没完成，应用给的截止时刻已到：取图像返回 VK_TIMEOUT 或 VK_NOT_READY */
   WSI_WIN32_COPY_WAIT_TIMEOUT,
   /* 设备已移除：返回 VK_ERROR_DEVICE_LOST */
   WSI_WIN32_COPY_WAIT_DEVICE_LOST,
   /* 查询本身失败、设备正常：少了这一道保护，按完成处理并写原因 */
   WSI_WIN32_COPY_WAIT_QUERY_FAILED,
};

static inline enum wsi_win32_copy_wait_action
wsi_win32_copy_wait_judge(int32_t getdata_hr, int32_t removed_hr,
                          uint64_t now_ns, uint64_t deadline_ns)
{
   /* 拷贝完成就算完成，即使设备此后被移除：那时由 Present1 报设备丢失 */
   if (getdata_hr == 0)
      return WSI_WIN32_COPY_WAIT_DONE;

   /* GetDeviceRemovedReason 未移除时返回 S_OK，其余都是失败值 */
   if (removed_hr < 0)
      return WSI_WIN32_COPY_WAIT_DEVICE_LOST;

   switch (getdata_hr) {
   case (int32_t)0x887A0005: /* DXGI_ERROR_DEVICE_REMOVED */
   case (int32_t)0x887A0006: /* DXGI_ERROR_DEVICE_HUNG */
   case (int32_t)0x887A0007: /* DXGI_ERROR_DEVICE_RESET */
   case (int32_t)0x887A0020: /* DXGI_ERROR_DRIVER_INTERNAL_ERROR */
      return WSI_WIN32_COPY_WAIT_DEVICE_LOST;
   default:
      break;
   }

   if (getdata_hr < 0)
      return WSI_WIN32_COPY_WAIT_QUERY_FAILED;

   /* S_FALSE（以及其它非 S_OK 的成功值）表示还没完成 */
   if (now_ns >= deadline_ns)
      return WSI_WIN32_COPY_WAIT_TIMEOUT;

   return WSI_WIN32_COPY_WAIT_POLL;
}

/* 等拷贝时的轮询间隔，只在建不出栅栏（ID3D11Fence）时用，见下面的栅栏事件一路。
 * 等待用高精度可等待计时器，不受系统计时器分辨率（缺省约 15.6 ms）影响，也不
 * 空转。开发板实测 1080p 一次拷贝平均 1.129 ms、最大 5.95 ms。拷贝的目的是交换
 * 链后备缓冲，提交带 WrittenPrimaries，系统要等 dwm 放开这张缓冲才执行，最多约
 * 一帧（开发板实测取图像平均等 14.3 ms）。不用 Sleep(0) 让出时间片：没有别的
 * 就绪线程时它立即返回，等于空转，开发板上头 8 ms 这样等时每帧 CPU 7.6 ms。
 * 头 2 ms 每 250 微秒查一次，之后每 500 微秒查一次。 */
#define WSI_WIN32_COPY_WAIT_FAST_NS (2ull * 1000 * 1000)
#define WSI_WIN32_COPY_WAIT_FAST_US 250u
#define WSI_WIN32_COPY_WAIT_POLL_US 500u

static inline uint32_t
wsi_win32_copy_wait_sleep_us(uint64_t elapsed_ns)
{
   return elapsed_ns < WSI_WIN32_COPY_WAIT_FAST_NS ? WSI_WIN32_COPY_WAIT_FAST_US
                                                   : WSI_WIN32_COPY_WAIT_POLL_US;
}

/* 等拷贝完成用栅栏事件时的两件事：一次内核等待等多久，等回来之后怎么算。
 *
 * 拷贝提交之后紧接着在即时上下文上 Signal 一个 ID3D11Fence（值逐次加一），再用
 * ID3D11Fence::SetEventOnCompletion 把这一次的完成登记到一个事件句柄上，按下面的
 * 时长等一次：一次呈现只有一次内核等待，等待期间不占 CPU。按 250/500 微秒轮询
 * 事件查询时一次呈现要几十次 SetWaitableTimer 加 WaitForSingleObject，开发板上
 * 每帧 CPU 2.899 ms、呈现调用平均 3.016 ms（判据小于 2 ms），多出来的就是这个
 * 轮询开销。
 *
 * 每一次内核等待不超过 100 ms：等的是“不限时”（呈现路径）时这一段只用来复查
 * 设备移除，不按它判超时。取 100 与呈现等待一轮的上限
 * （WSI_WIN32_PWAIT_SLICE_MAX_MS）相同；板上最长的一次计算派发 565 ms、读提示
 * 词时的矩阵乘 2.023 s（系统在 2 s 后进入超时恢复），这个粒度足够在设备被移除
 * 之后的一个刷新周期内发现。
 * [SDK: um/d3d11_3.h 的 ID3D11Fence::SetEventOnCompletion 与
 * ID3D11Fence::GetCompletedValue；um/d3d11_4.h 的 ID3D11DeviceContext4::Signal] */
#define WSI_WIN32_COPY_WAIT_FENCE_SLICE_MS 100u

/* WaitForSingleObject 的三个返回值：等到了、等满了这一轮、等待本身失败。驱动侧
 * 在含 Windows 头的地方用静态断言核对这三个数值。 */
#define WSI_WIN32_COPY_WAIT_WAIT_OBJECT_0 0u
#define WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT 0x102u
#define WSI_WIN32_COPY_WAIT_WAIT_FAILED 0xffffffffu

/* 这一次内核等待等多少毫秒：到截止时刻为止的剩余时间向上取整，最少 1 ms，上限
 * WSI_WIN32_COPY_WAIT_FENCE_SLICE_MS；不限时（UINT64_MAX）与剩余超过上限时都按
 * 上限等。到点了返回 0：不再等，由判定返回超时。 */
static inline uint32_t
wsi_win32_copy_wait_fence_slice_ms(uint64_t now_ns, uint64_t deadline_ns)
{
   uint64_t remaining_ns;
   uint64_t ms;

   if (deadline_ns == UINT64_MAX)
      return WSI_WIN32_COPY_WAIT_FENCE_SLICE_MS;

   if (now_ns >= deadline_ns)
      return 0;

   remaining_ns = deadline_ns - now_ns;
   ms = remaining_ns / 1000000ull;
   if (remaining_ns % 1000000ull != 0)
      ms++;

   if (ms == 0)
      ms = 1;

   return ms > WSI_WIN32_COPY_WAIT_FENCE_SLICE_MS
             ? WSI_WIN32_COPY_WAIT_FENCE_SLICE_MS
             : (uint32_t)ms;
}

/* 一次内核等待之后怎么算。reached 是 ID3D11Fence::GetCompletedValue 已经到达这张
 * 图像那次拷贝的值——这是唯一算完成的依据，被事件叫醒之后也要复查，事件上残留的
 * 一次置位只多走一轮；wait_status 是 WaitForSingleObject 的返回值；removed_hr 是
 * GetDeviceRemovedReason 的返回值；时刻与截止时刻同 wsi_win32_copy_wait_judge。
 * WAIT_FAILED 说明事件句柄已经不可用，与 GetData 失败一样只丢这一道保护；设备被
 * 移除排在它前面，两次判定用同一个次序。 */
static inline enum wsi_win32_copy_wait_action
wsi_win32_copy_wait_fence_judge(bool reached, uint32_t wait_status,
                                int32_t removed_hr, uint64_t now_ns,
                                uint64_t deadline_ns)
{
   if (reached)
      return WSI_WIN32_COPY_WAIT_DONE;

   if (removed_hr < 0)
      return WSI_WIN32_COPY_WAIT_DEVICE_LOST;

   if (wait_status == WSI_WIN32_COPY_WAIT_WAIT_FAILED)
      return WSI_WIN32_COPY_WAIT_QUERY_FAILED;

   if (now_ns >= deadline_ns)
      return WSI_WIN32_COPY_WAIT_TIMEOUT;

   return WSI_WIN32_COPY_WAIT_POLL;
}

/* 硬件呈现一帧里各段的耗时分布：MESA_VK_WSI_DEBUG=t450 时逐帧累加，呈现链销毁
 * 时打一行。用固定格数的直方图而不是逐帧存样本：1800 帧一次运行要给出的只是
 * 均值、p50、p99 与最大值，直方图的内存是常数，累加也不分配。
 *
 * 一格的宽度是 WSI_WIN32_T450_BUCKET_US，最后一格是 15.95 ms 及以上：
 * - 格 i 收的是 [i*50 us, (i+1)*50 us) 的样本；p50 与 p99 按最近秩法取所在那一格
 *   的**格下界**，所以这两个口径的误差不超过一格（实测值减报出值小于 50 us），
 *   段长量级在几百微秒到几毫秒时够分辨；
 * - 溢出格（最后一格）没有上界，取值时改用这一段的实测最大值 max_us，不按格下界
 *   算，否则一个 22 ms 的尖峰会报成 15.95 ms；
 * - 均值用精确的微秒和除以样本数，不受格宽影响；最大值单独记精确值。
 *
 * 本头文件不引 Windows 头，本结构只装整数。 */
#define WSI_WIN32_T450_BUCKET_US 50u
#define WSI_WIN32_T450_BUCKET_COUNT 320u

struct wsi_win32_t450_hist {
   /* 各格样本数；最后一格是溢出格 */
   uint32_t buckets[WSI_WIN32_T450_BUCKET_COUNT];
   /* 样本的微秒和（均值用）与最大值（精确值，溢出格也用它） */
   uint64_t sum_us;
   uint64_t max_us;
   uint32_t n;
};

static inline void
wsi_win32_t450_add(struct wsi_win32_t450_hist *h, uint64_t us)
{
   uint32_t bucket = (uint32_t)(us / WSI_WIN32_T450_BUCKET_US);

   if (bucket >= WSI_WIN32_T450_BUCKET_COUNT)
      bucket = WSI_WIN32_T450_BUCKET_COUNT - 1;

   h->buckets[bucket]++;
   h->sum_us += us;
   if (us > h->max_us)
      h->max_us = us;
   h->n++;
}

/* 均值：精确的微秒和除以样本数，向下取整；没有样本时为 0 */
static inline uint64_t
wsi_win32_t450_avg(const struct wsi_win32_t450_hist *h)
{
   return h->n == 0 ? 0 : h->sum_us / h->n;
}

/* 百分位：最近秩法。第 ceil(n * pct / 100) 个样本落在哪一格就报那一格的格下界；
 * 落在溢出格时报实测最大值。pct 取 1~100，没有样本时为 0。 */
static inline uint64_t
wsi_win32_t450_pct(const struct wsi_win32_t450_hist *h, unsigned pct)
{
   uint64_t rank;
   uint64_t seen = 0;

   if (h->n == 0)
      return 0;

   if (pct > 100)
      pct = 100;

   rank = ((uint64_t)h->n * pct + 99) / 100;
   if (rank == 0)
      rank = 1;

   for (uint32_t i = 0; i < WSI_WIN32_T450_BUCKET_COUNT; i++) {
      seen += h->buckets[i];
      if (seen >= rank) {
         if (i + 1 == WSI_WIN32_T450_BUCKET_COUNT)
            return h->max_us;
         return (uint64_t)i * WSI_WIN32_T450_BUCKET_US;
      }
   }

   return h->max_us;
}

/* 硬件路线的一帧记录：MESA_VK_WSI_DEBUG=frames 时逐帧填一份，与上一帧的记录
 * 比对帧序。取值全部来自这一帧实际调用的 DXGI 接口，调用点不另加条件。
 *
 * 每帧拷进后备缓冲的那一张由 GetCurrentBackBufferIndex 决定，与 Vulkan 图像
 * 序号无关（见 hw-present/design.md 的 VK-WSI-HWP-COMP）。因此后备缓冲序号
 * 每次呈现之后前移一个，跳号说明这一个的后备缓冲不是上一次的下一个，
 * 也就是 dwm 与 WSI 看到的次序不一致。
 *
 * 各项的判据与依据：
 * - backbuffer：拷贝之前 GetCurrentBackBufferIndex 的值；buffer_count 是合成
 *   交换链的缓冲数（DXGI_SWAP_CHAIN_DESC1.BufferCount）。
 * - present_hr：这一帧 Present1 的返回值。失败值（负）表示这一帧没有交出，
 *   下一帧不按它判。
 * - present_count：GetLastPresentCount，即 Present/Present1 被调用的次数
 *   [参考: ext-src/ms-dxgi-swapchain/nf-dxgi-idxgiswapchain-getlastpresentcount.md]。
 * - stats_present_count：GetFrameStatistics 的 PresentCount，即这个交换链的帧
 *   被送上显示器的次数，与调用次数不一定相同
 *   [参考: ext-src/ms-dxgi-swapchain/ns-dxgi-dxgi_frame_statistics.md]。
 *   同一结构的另两项只在帧记录那一行里照原样写出，不参与判定：
 *   PresentRefreshCount 是最后一次上屏处的垂直同步计数，SyncRefreshCount 是
 *   调度器最近一次采样的垂直同步计数。
 *
 * 本头文件不引 Windows 头，HRESULT 按 32 位整数传入（失败值是负值）。 */
struct wsi_win32_frame_order_input {
   /* 这一份记录是不是一帧（第一帧之前为假） */
   bool valid;
   uint32_t backbuffer;
   uint32_t buffer_count;
   int32_t present_hr;
   bool present_count_ok;
   uint32_t present_count;
   bool stats_ok;
   uint32_t stats_present_count;
   uint32_t stats_present_refresh_count;
   uint32_t stats_sync_refresh_count;
};

/* 帧序核对的判定值。除最后一个外，每个值对应日志里的一句原因文字。 */
enum wsi_win32_frame_order {
   /* 没有上一帧：这条链的第一帧，不判 */
   WSI_WIN32_FRAME_ORDER_FIRST,
   /* 上一帧的 Present1 失败，或两帧的缓冲数不同（ResizeBuffers 之后）：
    * 重新开始，不判 */
   WSI_WIN32_FRAME_ORDER_RESTART,
   /* 这一帧的后备缓冲不是上一帧的下一个 */
   WSI_WIN32_FRAME_ORDER_BACKBUFFER_JUMP,
   /* 两帧都取到 GetLastPresentCount，而这一帧不是上一帧加一 */
   WSI_WIN32_FRAME_ORDER_PRESENT_COUNT_JUMP,
   /* 两帧都取到帧统计，而这一帧的 PresentCount 小于上一帧 */
   WSI_WIN32_FRAME_ORDER_STATS_BACKWARDS,
   /* 其余：次序正常 */
   WSI_WIN32_FRAME_ORDER_NORMAL,
   WSI_WIN32_FRAME_ORDER_COUNT,
};

/* 按判定次序取第一个成立的结果：没有上一帧 → 重新开始 → 后备缓冲跳号 →
 * 呈现次数跳号 → 帧统计倒退 → 正常。选择这一次序的原因：
 *
 * - 上一帧的 Present1 失败时后备缓冲没有前移，这一帧无论取到哪一个都不说明
 *   次序有问题，先判"重新开始"可以避免每帧都报跳号。
 * - 缓冲数变了（ResizeBuffers 之后）时序号从头开始，同样不能按前移判。
 * - 呈现次数与帧统计只在前面的都正常时才看：它们的跳号只能解释为整个交帧
 *   次序乱了，而不是某一帧的序号错位。
 *
 * 缓冲数为 0（建链没读到）时无法取模，按"重新开始"处理。 */
static inline enum wsi_win32_frame_order
wsi_win32_frame_order_judge(const struct wsi_win32_frame_order_input *previous,
                            const struct wsi_win32_frame_order_input *current)
{
   if (previous == NULL || !previous->valid)
      return WSI_WIN32_FRAME_ORDER_FIRST;

   if (previous->present_hr < 0 ||
       previous->buffer_count != current->buffer_count ||
       current->buffer_count == 0)
      return WSI_WIN32_FRAME_ORDER_RESTART;

   if (current->backbuffer !=
       (previous->backbuffer + 1) % current->buffer_count)
      return WSI_WIN32_FRAME_ORDER_BACKBUFFER_JUMP;

   if (previous->present_count_ok && current->present_count_ok &&
       current->present_count != previous->present_count + 1)
      return WSI_WIN32_FRAME_ORDER_PRESENT_COUNT_JUMP;

   if (previous->stats_ok && current->stats_ok &&
       current->stats_present_count < previous->stats_present_count)
      return WSI_WIN32_FRAME_ORDER_STATS_BACKWARDS;

   return WSI_WIN32_FRAME_ORDER_NORMAL;
}

/* 判定值的原因文字，写进帧序那一行日志的 `<原因文字>` 一格。除"第一帧"与
 * "正常"之外的行都要写这一行，因此每一个值都要有一条。文字用英文：程序输出经
 * ssh 传回时中文会乱码。 */
static inline const char *
wsi_win32_frame_order_reason(enum wsi_win32_frame_order order)
{
   switch (order) {
   case WSI_WIN32_FRAME_ORDER_FIRST:
      return "first frame";
   case WSI_WIN32_FRAME_ORDER_RESTART:
      return "no judgement after a failed Present1 or a buffer count change";
   case WSI_WIN32_FRAME_ORDER_BACKBUFFER_JUMP:
      return "the back buffer index is not the previous one plus one";
   case WSI_WIN32_FRAME_ORDER_PRESENT_COUNT_JUMP:
      return "GetLastPresentCount is not the previous one plus one";
   case WSI_WIN32_FRAME_ORDER_STATS_BACKWARDS:
      return "the frame statistics PresentCount went backwards";
   case WSI_WIN32_FRAME_ORDER_NORMAL:
      return "normal";
   case WSI_WIN32_FRAME_ORDER_COUNT:
      break;
   }

   /* 判定值越界时写 unknown，与选路的原因文字同一做法 */
   return "unknown";
}

/* 帧序这一行日志按次数写：同一判定值第一次、第 10 次与 100 的倍数次写，
 * 其余只累加计数。与其余原因行的计数规则相同（reference.md）。 */
static inline bool
wsi_win32_frame_order_log(uint32_t times)
{
   return times == 1 || times == 10 || (times % 100) == 0;
}
#endif /* _WIN32 */

struct wsi_device {
   /* Allocator for the instance */
   VkAllocationCallbacks instance_alloc;

   VkPhysicalDevice pdevice;
   VkPhysicalDeviceMemoryProperties memory_props;
   uint32_t queue_family_count;
   uint64_t queue_supports_blit;

   VkPhysicalDeviceDrmPropertiesEXT drm_info;
   VkPhysicalDevicePCIBusInfoPropertiesEXT pci_bus_info;

   VkExternalSemaphoreHandleTypeFlags semaphore_export_handle_types;
   VkExternalSemaphoreHandleTypeFlags timeline_semaphore_export_handle_types;

   bool has_import_memory_host;
   bool has_timeline_semaphore;

   /** Indicates if wsi_image_create_info::scanout is supported
    *
    * If false, WSI will always use either modifiers or the prime blit path.
    */
   bool supports_scanout;

   bool supports_protected[VK_ICD_WSI_PLATFORM_MAX];

   bool supports_modifiers;
   uint32_t maxImageDimension2D;
   uint32_t optimalBufferCopyRowPitchAlignment;
   VkPresentModeKHR override_present_mode;
   bool force_bgra8_unorm_first;

   /* Cached result for wsi_drm_check_dma_buf_sync_file_import_export(). */
   uint32_t cached_sync_file_import_export_result;

   /* Whether to enable adaptive sync for a swapchain if implemented and
    * available. Not all window systems might support this. */
   bool enable_adaptive_sync;

   /* List of fences to signal when hotplug event happens. */
   struct list_head hotplug_fences;

   /* Create headless swapchains. */
   bool force_headless_swapchain;

   bool force_swapchain_to_currentExtent;

   bool disable_unordered_submits;

   struct {
      /* Override the minimum number of images on the swapchain.
       * 0 = no override */
      uint32_t override_minImageCount;

      /* Forces strict number of image on the swapchain using application
       * provided VkSwapchainCreateInfoKH::RminImageCount.
       */
      bool strict_imageCount;

      /* Ensures to create at least the number of image specified by the
       * driver in VkSurfaceCapabilitiesKHR::minImageCount.
       */
      bool ensure_minImageCount;

      /* Wait for fences before submitting buffers to Xwayland. Defaults to
       * true.
       */
      bool xwaylandWaitReady;

      /* adds an extra minImageCount when running under xwayland */
      bool extra_xwayland_image;

      /* Never report VK_SUBOPTIMAL_KHR. Used to workaround
       * games that cannot handle SUBOPTIMAL correctly. */
      bool ignore_suboptimal;
   } x11;

   struct {
      void *(*get_d3d12_command_queue)(VkDevice device);
      /* Needs to be per VkDevice, not VkPhysicalDevice, depends on queue config */
      bool (*requires_blits)(VkDevice device);
      VkResult (*create_image_memory)(VkDevice device, void *resource,
                                      const VkAllocationCallbacks *alloc,
                                      VkDeviceMemory *out);
      /* rk3588gpu-win：把 WSI 建的 D3D11 共享纹理按 NT 句柄导入，作为这张
       * Vulkan 交换链图像的内存。挂了这个回调才走硬件呈现路径，
       * 没挂就退回软件路径（判定见 wsi_win32_decide_present_route）。
       * 在 wsi_device_init 之后、第一次建交换链之前挂即可：WSI 到第一次建链
       * 时才读它。 */
      VkResult (*import_image_memory_d3d11)(VkDevice device, VkImage image,
                                            const VkImageCreateInfo *image_info,
                                            void *nt_handle,
                                            const VkAllocationCallbacks *alloc,
                                            VkDeviceMemory *out);
   } win32;

   struct {
      VkResult (*bind_drawable_to_vkimage)(VkImage image, void *drawable);
      /* Does not transfer the ownership to the command buffer. The command
       * buffer must retain the drawable to ensure lifespan. */
      void (*encode_drawable_present)(VkCommandBuffer cmd, void *drawable);
   } metal;


   bool sw;

   /* Set to true if the implementation is ok with linear WSI images. */
   bool wants_linear;

   /* Whether present_wait functionality is enabled on the device.
    * In this case, we have to create an extra timeline semaphore
    * to be able to synchronize with the WSI present semaphore being unsignalled.
    * This requires VK_KHR_timeline_semaphore. */
   bool has_present_wait;

   struct {
      /* Don't use the commit-timing protocol for pacing */
      bool disable_timestamps;
   } wayland;

   /*
    * This sets the ownership for a WSI memory object:
    *
    * The ownership is true if and only if the application is allowed to submit
    * command buffers that reference the buffer.
    *
    * This can be used to prune BO lists without too many adverse affects on
    * implicit sync.
    *
    * Side note: care needs to be taken for internally delayed submissions wrt
    * timeline semaphores.
    */
   void (*set_memory_ownership)(VkDevice device,
                                VkDeviceMemory memory,
                                VkBool32 ownership);

   /*
    * If this is set, the WSI device will call it to let the driver backend
    * decide if it can present images directly on the given device fd.
    */
   bool (*can_present_on_device)(VkPhysicalDevice pdevice, int fd);

   /*
    * A driver can implement this callback to return a special queue to execute
    * buffer blits.
    */
   struct vk_queue *(*get_blit_queue)(VkDevice device);

#define WSI_CB(cb) PFN_vk##cb cb
   WSI_CB(AllocateMemory);
   WSI_CB(AllocateCommandBuffers);
   WSI_CB(BindBufferMemory);
   WSI_CB(BindImageMemory);
   WSI_CB(BeginCommandBuffer);
   WSI_CB(CmdPipelineBarrier);
   WSI_CB(CmdCopyImage);
   WSI_CB(CmdCopyImageToBuffer);
   WSI_CB(CreateBuffer);
   WSI_CB(CreateCommandPool);
   WSI_CB(CreateFence);
   WSI_CB(CreateImage);
   WSI_CB(CreateSemaphore);
   WSI_CB(DestroyBuffer);
   WSI_CB(DestroyCommandPool);
   WSI_CB(DestroyFence);
   WSI_CB(DestroyImage);
   WSI_CB(DestroySemaphore);
   WSI_CB(EndCommandBuffer);
   WSI_CB(FreeMemory);
   WSI_CB(FreeCommandBuffers);
   WSI_CB(GetBufferMemoryRequirements);
   WSI_CB(GetFenceStatus);
   WSI_CB(GetImageDrmFormatModifierPropertiesEXT);
   WSI_CB(GetImageMemoryRequirements);
   WSI_CB(GetImageSubresourceLayout);
   WSI_CB(GetMemoryFdKHR);
   WSI_CB(GetPhysicalDeviceFormatProperties);
   WSI_CB(GetPhysicalDeviceFormatProperties2);
   WSI_CB(GetPhysicalDeviceImageFormatProperties2);
   WSI_CB(GetSemaphoreFdKHR);
   WSI_CB(ResetFences);
   WSI_CB(QueueSubmit2);
   WSI_CB(SetDebugUtilsObjectNameEXT);
   WSI_CB(WaitForFences);
   WSI_CB(MapMemory);
   WSI_CB(UnmapMemory);
   WSI_CB(WaitSemaphores);
#undef WSI_CB

    struct wsi_interface *                  wsi[VK_ICD_WSI_PLATFORM_MAX];
};

typedef PFN_vkVoidFunction (VKAPI_PTR *WSI_FN_GetPhysicalDeviceProcAddr)(VkPhysicalDevice physicalDevice, const char* pName);

struct wsi_device_options {
   bool sw_device;
   bool extra_xwayland_image;
};

VkResult
wsi_device_init(struct wsi_device *wsi,
                VkPhysicalDevice pdevice,
                WSI_FN_GetPhysicalDeviceProcAddr proc_addr,
                const VkAllocationCallbacks *alloc,
                int display_fd,
                const struct driOptionCache *dri_options,
                const struct wsi_device_options *device_options);

void
wsi_device_finish(struct wsi_device *wsi,
                  const VkAllocationCallbacks *alloc);

/* Setup file descriptor to be used with imported sync_fd's in wsi fences. */
void
wsi_device_setup_syncobj_fd(struct wsi_device *wsi_device,
                            int fd);

#define ICD_DEFINE_NONDISP_HANDLE_CASTS(__VkIcdType, __VkType)             \
                                                                           \
   static inline __VkIcdType *                                             \
   __VkIcdType ## _from_handle(__VkType _handle)                           \
   {                                                                       \
      return (__VkIcdType *)(uintptr_t) _handle;                           \
   }                                                                       \
                                                                           \
   static inline __VkType                                                  \
   __VkIcdType ## _to_handle(__VkIcdType *_obj)                            \
   {                                                                       \
      return (__VkType)(uintptr_t) _obj;                                   \
   }

#define ICD_FROM_HANDLE(__VkIcdType, __name, __handle) \
   __VkIcdType *__name = __VkIcdType ## _from_handle(__handle)

ICD_DEFINE_NONDISP_HANDLE_CASTS(VkIcdSurfaceBase, VkSurfaceKHR)

VkDeviceMemory
wsi_common_get_memory(VkSwapchainKHR _swapchain, uint32_t index);

VkResult
wsi_common_acquire_next_image2(const struct wsi_device *wsi,
                               VkDevice device,
                               const VkAcquireNextImageInfoKHR *pAcquireInfo,
                               uint32_t *pImageIndex);

VkResult
wsi_common_queue_present(const struct wsi_device *wsi,
                         struct vk_queue *queue,
                         const VkPresentInfoKHR *pPresentInfo);

static inline bool
wsi_common_is_swapchain_image(const VkImageCreateInfo *pCreateInfo)
{
#ifdef VK_USE_PLATFORM_ANDROID_KHR
   return false;
# else
   const VkImageSwapchainCreateInfoKHR *swapchain_info =
      vk_find_struct_const(pCreateInfo->pNext, IMAGE_SWAPCHAIN_CREATE_INFO_KHR);
   return swapchain_info && swapchain_info->swapchain != VK_NULL_HANDLE;
#endif
}

VkResult
wsi_common_create_swapchain_image(const struct wsi_device *wsi,
                                  const VkImageCreateInfo *pCreateInfo,
                                  VkImage *pImage);

VkImageUsageFlags
wsi_caps_get_image_usage(void);

bool
wsi_device_supports_explicit_sync(struct wsi_device *device);

#define wsi_common_vk_warn_once(warning) \
   do { \
      static int warned = false; \
      if (!warned) { \
         mesa_loge(warning); \
         warned = true; \
      } \
   } while (0)

#ifdef __cplusplus
}
#endif

#endif
