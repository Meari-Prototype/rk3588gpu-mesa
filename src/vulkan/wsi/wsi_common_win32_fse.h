/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-WSI-FSE

#ifndef WSI_COMMON_WIN32_FSE_H
#define WSI_COMMON_WIN32_FSE_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

/* Win32 交换链的全屏独占的纯判定：能不能用、建哪一种链、取得与放掉的结果、
 * 呈现前的独占判定、旧链到新链的接管。
 *
 * 全屏独占只用在 VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT 上。这一
 * 类链是窗口交换链（CreateSwapChainForHwnd、FLIP_DISCARD、不带
 * ALLOW_MODE_SWITCH），由应用经 Vulkan 入口进出独占；其余三个取值仍建合成交换
 * 链。合成交换链不能切全屏：DXGI 拒绝，开发板实测 SetFullscreenState(TRUE) 返
 * 返回 0x887A0001，所以那一类链从不调 SetFullscreenState，也从不进独占。
 *
 * 取得失败可以再试（规范对 vkAcquireFullScreenExclusiveModeEXT 写可以）；丢失
 * 由交换链命令返回 VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT，这一帧的失败
 * 不写进链状态。设备移除类的失败例外：链状态记 VK_ERROR_DEVICE_LOST。
 *
 * 这里的函数只读入参与静态常量，不读全局状态、不建设备、不要窗口，C 与 C++
 * 都可以包含。主机单测直接传入开发板读数与 SDK 的取值。
 */

/* VK_FULL_SCREEN_EXCLUSIVE_* 的数值。本头只引 vulkan_core.h，而
 * VkFullScreenExclusiveEXT 声明在 vulkan_win32.h，所以按数值比较。取值出自
 * vulkan_win32.h：DEFAULT 0、ALLOWED 1、DISALLOWED 2、
 * VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT 3、MAX_ENUM 0x7FFFFFFF。 */
#define WSI_WIN32_FSE_APPLICATION_CONTROLLED 3

/* HRESULT 的取值，出自 SDK 的 winerror.h；本头不引 Windows 头。
 *   S_OK 0x00000000，E_OUTOFMEMORY 0x8007000E
 *   DXGI_ERROR_DEVICE_REMOVED 0x887A0005、DEVICE_HUNG 0x887A0006、
 *   DEVICE_RESET 0x887A0007
 */
#define WSI_WIN32_FSE_S_OK           ((int32_t)0x00000000)
#define WSI_WIN32_FSE_E_OUTOFMEMORY  ((int32_t)0x8007000E)
#define WSI_WIN32_FSE_DEVICE_REMOVED ((int32_t)0x887A0005)
#define WSI_WIN32_FSE_DEVICE_HUNG    ((int32_t)0x887A0006)
#define WSI_WIN32_FSE_DEVICE_RESET   ((int32_t)0x887A0007)

/* 能不能用独占全屏：四项都真才真。
 *
 *   hw_ok                硬件呈现路线可用（共享纹理加 DXGI 交换链）。软件路线
 *                        的会话 0 与 GDI 呈现进不了独占。
 *   session_ok           当前在用户会话里。会话 0 没有独占。
 *   monitor_found        应用给的 hmonitor（缺 Win32Info 时取窗口所在的显示器）
 *                        是有效的显示器。
 *   output_same_adapter  这个显示器属于本适配器的输出。换显示模式只能在本适配
 *                        器的输出上做。
 */
static inline bool
wsi_win32_fse_supported(bool hw_ok, bool session_ok, bool monitor_found,
                        bool output_same_adapter)
{
   return hw_ok && session_ok && monitor_found && output_same_adapter;
}

/* 建哪一种交换链。COMPOSITION 是现有的合成交换链；WINDOW 是独占用的窗口交换
 * 链；FAILED 表示建链应当失败，失败码在 wsi_win32_fse_choice.result 里。 */
enum wsi_win32_fse_chain {
   WSI_WIN32_FSE_CHAIN_COMPOSITION,
   WSI_WIN32_FSE_CHAIN_WINDOW,
   WSI_WIN32_FSE_CHAIN_FAILED,
};

/* 建链的结论：种类与要返回给应用的 VkResult。
 * FAILED 时 result 是失败码；其余两种 result 为 VK_SUCCESS。 */
struct wsi_win32_fse_choice {
   enum wsi_win32_fse_chain kind;
   VkResult result;
};

/* 显示器矩形的口径与 GetWindowRect、DXGI_OUTPUT_DESC.DesktopCoordinates 相同：
 * 右下边不含在矩形内。这里只用宽高，位置不参与比较。 */
struct wsi_win32_fse_rect {
   int32_t left;
   int32_t top;
   int32_t right;
   int32_t bottom;
};

/* 按应用的 fullScreenExclusive 取值与建链条件选链的种类，次序固定：
 *
 *   1. 值不是 APPLICATION_CONTROLLED（含越界的值）：合成交换链。规范把 ALLOWED
 *      写成 "may use"，盖满屏幕的窗口由系统做独立翻转，效果相同而没有切换的
 *      黑屏；DISALLOWED 与 DEFAULT 更不用进独占。
 *   2. 硬件路线不可用，或应用给的显示器找不到：建链失败
 *      VK_ERROR_INITIALIZATION_FAILED。规范写这一类建链可以失败并再试。
 *   3. 图像尺寸与显示器矩形宽高不同：同一个失败码。规范写 imageExtent 与
 *      monitor 的 extents 不同时建链失败。
 *   4. 其余：窗口交换链。
 *
 * 缺 VkSurfaceFullScreenExclusiveWin32InfoEXT 时由调用方先用窗口所在的显示器补
 * 上，所以 has_win32_info 不改变结论，只表明调用方是自己找的显示器。
 *
 * 失败时调用方写一行原因：值、hw_ok、output_found、extent 与显示器宽高各是
 * 多少。 */
static inline struct wsi_win32_fse_choice
wsi_win32_fse_kind(int32_t fse_value, bool hw_ok, bool output_found,
                   VkExtent2D extent, struct wsi_win32_fse_rect output_rect,
                   bool has_win32_info)
{
   struct wsi_win32_fse_choice choice;

   if (fse_value != WSI_WIN32_FSE_APPLICATION_CONTROLLED) {
      choice.kind = WSI_WIN32_FSE_CHAIN_COMPOSITION;
      choice.result = VK_SUCCESS;
      return choice;
   }

   if (!hw_ok || !output_found) {
      choice.kind = WSI_WIN32_FSE_CHAIN_FAILED;
      choice.result = VK_ERROR_INITIALIZATION_FAILED;
      return choice;
   }

   if ((int64_t)extent.width !=
          (int64_t)output_rect.right - (int64_t)output_rect.left ||
       (int64_t)extent.height !=
          (int64_t)output_rect.bottom - (int64_t)output_rect.top) {
      choice.kind = WSI_WIN32_FSE_CHAIN_FAILED;
      choice.result = VK_ERROR_INITIALIZATION_FAILED;
      return choice;
   }

   /* 调用方已经按窗口补上了显示器，缺 Win32Info 不影响结论 */
   (void)has_win32_info;

   choice.kind = WSI_WIN32_FSE_CHAIN_WINDOW;
   choice.result = VK_SUCCESS;
   return choice;
}

/* 设备移除类的 HRESULT：设备已经不在了，这一帧之后链状态要记丢失。 */
static inline bool
wsi_win32_fse_hr_is_device_lost(int32_t hr)
{
   return hr == WSI_WIN32_FSE_DEVICE_REMOVED ||
          hr == WSI_WIN32_FSE_DEVICE_HUNG ||
          hr == WSI_WIN32_FSE_DEVICE_RESET;
}

/* 取得独占的结果：要返回给应用的 VkResult，以及链状态要不要记
 * VK_ERROR_DEVICE_LOST。 */
struct wsi_win32_fse_acquire {
   VkResult result;
   bool device_lost;
};

/* 取得独占的两步（SetFullscreenState(TRUE) 与随后的 ResizeBuffers）→ 结果。
 *
 * 两步都等于 S_OK 才算成功，不用 SUCCEEDED：DXGI_STATUS_MODE_CHANGE_IN_PROGRESS
 * （0x087A0008）是成功类状态码，切换还在进行时 ResizeBuffers 还没有做完，这时
 * 呈现会失败（开发板实测切换后不调 ResizeBuffers 时 Present1 返回 0x887A0001）；
 * NOT_CURRENTLY_AVAILABLE（0x887A0022，窗口被遮挡、没有键盘焦点、别的程序已全
 * 屏）同样按失败返回，应用可以再试。
 *
 * 设备移除、复位、挂起时按 VK_ERROR_INITIALIZATION_FAILED 返回并要求链状态记
 * VK_ERROR_DEVICE_LOST：vkAcquireFullScreenExclusiveModeEXT 的错误码里没有
 * DEVICE_LOST，丢失只能经由链状态报告。设备丢失优先于内存不足：设备已经不在，
 * 内存错误没有意义。
 *
 * E_OUTOFMEMORY 按 VK_ERROR_OUT_OF_DEVICE_MEMORY：这一步分配的是切到全屏后的
 * 后备缓冲。
 *
 * 调用方（与放掉）写一行原因：两步的返回码与窗口是否前台、有无键盘焦点。 */
static inline struct wsi_win32_fse_acquire
wsi_win32_fse_acquire_result(int32_t hr_set, int32_t hr_resize)
{
   struct wsi_win32_fse_acquire out;

   out.device_lost = false;

   if (wsi_win32_fse_hr_is_device_lost(hr_set) ||
       wsi_win32_fse_hr_is_device_lost(hr_resize)) {
      out.result = VK_ERROR_INITIALIZATION_FAILED;
      out.device_lost = true;
      return out;
   }

   if (hr_set == WSI_WIN32_FSE_E_OUTOFMEMORY ||
       hr_resize == WSI_WIN32_FSE_E_OUTOFMEMORY) {
      out.result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      return out;
   }

   if (hr_set != WSI_WIN32_FSE_S_OK || hr_resize != WSI_WIN32_FSE_S_OK)
      out.result = VK_ERROR_INITIALIZATION_FAILED;
   else
      out.result = VK_SUCCESS;

   return out;
}

/* 放掉独占的结果。vk.xml 给 vkReleaseFullScreenExclusiveModeEXT 列的错误码是
 * OUT_OF_HOST_MEMORY、OUT_OF_DEVICE_MEMORY、SURFACE_LOST_KHR、UNKNOWN 与
 * VALIDATION_FAILED，其中没有 INITIALIZATION_FAILED。本函数只在窗口已经不在时
 * 返回 VK_ERROR_SURFACE_LOST_KHR，其余失败只写日志并返回 VK_SUCCESS。
 *
 * hr 是 SetFullscreenState(FALSE) 的返回码，只用于日志，不参与判定。 */
static inline VkResult
wsi_win32_fse_release_result(int32_t hr, bool window_exists)
{
   (void)hr;

   return window_exists ? VK_SUCCESS : VK_ERROR_SURFACE_LOST_KHR;
}

/* GetFullscreenState 的三态：TRUE/FALSE 是查询成功时的返回值，UNKNOWN 是查询
 * 本身失败（取不到状态）。 */
enum wsi_win32_fse_fullscreen {
   WSI_WIN32_FSE_FULLSCREEN_UNKNOWN = -1,
   WSI_WIN32_FSE_FULLSCREEN_FALSE = 0,
   WSI_WIN32_FSE_FULLSCREEN_TRUE = 1,
};

/* 呈现前的结论。
 *   ok              可以呈现
 *   clear_acquired  不呈现，并清掉链上的“已取得”：那个独占已经不在了
 *   log_unknown     取不到全屏状态，按“仍持有”处理，写一行原因
 */
struct wsi_win32_fse_present {
   bool ok;
   bool clear_acquired;
   bool log_unknown;
};

/* 呈现一帧之前的独占判定，在取后备缓冲之前做。
 *
 *   COMPOSITION  合成链不进独占，总是可以呈现。
 *   WINDOW 没有取得独占：不呈现（应用控制的链没有独占时 Present 会失败，规范
 *     让呈现返回 VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT）。
 *   WINDOW 已取得而 GetFullscreenState 为假：独占被别人抢走了，同样不呈现，并
 *     要求清掉“已取得”，以便应用重新取得。
 *   查询本身失败：按“仍持有”处理，仍然呈现，并写一行原因。开发板实测另一个
 *     窗口取得前台时 GetFullscreenState 立即为假、Present1 返回 0x887A0001；
 *     查询失败时宁可多呈现一帧也不错杀独占。
 *
 * 调用方据 ok 决定是调 Present1 还是返回容错码；据 clear_acquired 改链上的
 * 状态；据 log_unknown 写原因。 */
static inline struct wsi_win32_fse_present
wsi_win32_fse_present_check(enum wsi_win32_fse_chain kind, bool acquired,
                            enum wsi_win32_fse_fullscreen fullscreen_now)
{
   struct wsi_win32_fse_present out;

   out.ok = true;
   out.clear_acquired = false;
   out.log_unknown = false;

   /* 合成链不进独占。建链失败的链不存在，走不到这里 */
   if (kind != WSI_WIN32_FSE_CHAIN_WINDOW)
      return out;

   if (!acquired) {
      out.ok = false;
      return out;
   }

   if (fullscreen_now == WSI_WIN32_FSE_FULLSCREEN_UNKNOWN) {
      out.log_unknown = true;
      return out;
   }

   if (fullscreen_now == WSI_WIN32_FSE_FULLSCREEN_FALSE) {
      out.ok = false;
      out.clear_acquired = true;
   }

   return out;
}

/* 旧链到新链的接管结论。
 *   take       从旧链移走 DXGI 交换链与私有的 D3D11 上下文
 *   auto_hold   新链自动取得独占（不用再调 SetFullscreenState）
 */
struct wsi_win32_fse_handover {
   bool take;
   bool auto_hold;
};

/* 旧链有独占、新链也是独占时，规范让新链自动取得独占（旧链先放掉独占）。
 *
 * 两条都是窗口交换链（WINDOW）且新链的 oldSwapchain 就是旧链所在的同一表面时
 * 才接管：同一窗口同时只能有一条翻转模型交换链，接管时把 DXGI 交换链与私有的
 * 上下文移给新链，再按新链的尺寸、格式与缓冲数调 ResizeBuffers。接管成立时新
 * 链已经持有独占，应用不用再调 vkAcquireFullScreenExclusiveModeEXT。
 *
 * 其余组合（新链是合成链、或不是同一表面）不接管：合成链不能进独占，不同表面
 * 的旧链要在自己的窗口上放掉再释放。 */
static inline struct wsi_win32_fse_handover
wsi_win32_fse_takeover(enum wsi_win32_fse_chain old_kind,
                       bool old_same_surface,
                       enum wsi_win32_fse_chain new_kind)
{
   struct wsi_win32_fse_handover out;

   out.take = old_kind == WSI_WIN32_FSE_CHAIN_WINDOW &&
              new_kind == WSI_WIN32_FSE_CHAIN_WINDOW &&
              old_same_surface;
   out.auto_hold = out.take;

   return out;
}

#endif /* WSI_COMMON_WIN32_FSE_H */
