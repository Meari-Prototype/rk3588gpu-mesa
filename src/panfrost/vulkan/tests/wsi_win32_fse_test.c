/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * WSI 全屏独占判定的主机单测。
 *
 * 被测函数都声明在 wsi_common_win32_fse.h，是 static inline 的纯函数：不读全局
 * 状态、不建设备、不要窗口。这里逐项传入：
 *
 *   能力：四个条件位的全部 16 种组合。
 *   fullScreenExclusive 的取值：DEFAULT、ALLOWED、DISALLOWED、
 *   APPLICATION_CONTROLLED 各一，越界的 4 与 MAX_ENUM；尺寸相同、只有宽不同、
 *   只有高不同、输出找不到、硬件路线不可用。
 *   取得：S_OK，开发板实测的 0x887A0001（合成交换链 SetFullscreenState 被拒、
 *   以及切换后不调 ResizeBuffers 时的 Present1）、DEVICE_REMOVED 一类的三个
 *   0x887A0005～0x887A0007、E_OUTOFMEMORY，D6 提到的两个状态码 0x087A0008 与
 *   0x887A0022，以及 SetFullscreenState 成功而 ResizeBuffers 失败的组合。
 *   呈现前判定：链种类、是否取得、GetFullscreenState 的三态的组合。
 *   接管：新旧链种类与是否同一表面的组合。放掉：窗口在或不在。
 *
 * 显示器矩形取开发板实测的显示布置：Linkr 1920×1080、Pixio 3840×2160
 * （与 wsi_win32_color_test.c 用的布置相同）。HRESULT 的取值出自 SDK 的
 * winerror.h，VK_FULL_SCREEN_EXCLUSIVE_* 的数值出自 vulkan_win32.h。
 */
// 文档：VK-WSI-FSE

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* VK_USE_PLATFORM_WIN32_KHR 由 meson 的 c_args 传进来（与驱动同一口径） */
#include <vulkan/vulkan_core.h>

#include "vulkan/wsi/wsi_common_win32_fse.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* VK_FULL_SCREEN_EXCLUSIVE_* 的取值（vulkan_win32.h） */
#define FSE_DEFAULT                  ((int32_t)0)
#define FSE_ALLOWED                  ((int32_t)1)
#define FSE_DISALLOWED               ((int32_t)2)
#define FSE_APPLICATION_CONTROLLED   WSI_WIN32_FSE_APPLICATION_CONTROLLED
#define FSE_OUT_OF_RANGE             ((int32_t)4)
#define FSE_MAX_ENUM                 ((int32_t)0x7FFFFFFF)

/* HRESULT 的取值（winerror.h） */
#define HR_S_OK                                        ((int32_t)0x00000000)
#define HR_DXGI_ERROR_INVALID_CALL                     ((int32_t)0x887A0001)
#define HR_DXGI_ERROR_DEVICE_REMOVED                   ((int32_t)0x887A0005)
#define HR_DXGI_ERROR_DEVICE_HUNG                      ((int32_t)0x887A0006)
#define HR_DXGI_ERROR_DEVICE_RESET                     ((int32_t)0x887A0007)
#define HR_DXGI_ERROR_NOT_CURRENTLY_AVAILABLE          ((int32_t)0x887A0022)
#define HR_DXGI_STATUS_MODE_CHANGE_IN_PROGRESS         ((int32_t)0x087A0008)
#define HR_E_OUTOFMEMORY                               ((int32_t)0x8007000E)
#define HR_E_FAIL                                      ((int32_t)0x80004005)

/* 开发板实测的显示布置：Linkr 1920×1080 在原点，Pixio 3840×2160 在 x=1920。
 * 下表的 output_rect 就是这两块屏的矩形。 */

/* ---- 能力：16 种组合 ---- */

static void
check_supported(void)
{
   for (uint32_t mask = 0; mask < 16; mask++) {
      const bool hw_ok = (mask & 1) != 0;
      const bool session_ok = (mask & 2) != 0;
      const bool monitor_found = (mask & 4) != 0;
      const bool output_same_adapter = (mask & 8) != 0;
      const bool expected = hw_ok && session_ok && monitor_found &&
                            output_same_adapter;
      const bool got = wsi_win32_fse_supported(hw_ok, session_ok,
                                               monitor_found,
                                               output_same_adapter);

      CHECK(got == expected, "supported mask 0x%x: got %d, expected %d",
            (unsigned)mask, (int)got, (int)expected);
   }
}

/* ---- 建链种类 ---- */

static const char *
kind_name(enum wsi_win32_fse_chain kind)
{
   switch (kind) {
   case WSI_WIN32_FSE_CHAIN_COMPOSITION: return "COMPOSITION";
   case WSI_WIN32_FSE_CHAIN_WINDOW:      return "WINDOW";
   case WSI_WIN32_FSE_CHAIN_FAILED:      return "FAILED";
   default:                              return "?";
   }
}

struct kind_case {
   const char *name;
   int32_t fse_value;
   bool hw_ok;
   bool output_found;
   VkExtent2D extent;
   struct wsi_win32_fse_rect output_rect;
   bool has_win32_info;
   enum wsi_win32_fse_chain expected_kind;
   VkResult expected_result;
};

static const struct kind_case kind_cases[] = {
   /* 四个枚举取值各一；非 APPLICATION_CONTROLLED 一律合成链 */
   { "DEFAULT on Linkr", FSE_DEFAULT, true, true,
     { 1920, 1080 }, { 0, 0, 1920, 1080 }, true,
     WSI_WIN32_FSE_CHAIN_COMPOSITION, VK_SUCCESS },
   { "ALLOWED on Linkr", FSE_ALLOWED, true, true,
     { 1920, 1080 }, { 0, 0, 1920, 1080 }, true,
     WSI_WIN32_FSE_CHAIN_COMPOSITION, VK_SUCCESS },
   { "DISALLOWED on Pixio", FSE_DISALLOWED, true, true,
     { 3840, 2160 }, { 1920, 0, 5760, 2160 }, true,
     WSI_WIN32_FSE_CHAIN_COMPOSITION, VK_SUCCESS },
   /* 取值不是应用控制时，硬件与显示器状态都不影响结论 */
   { "DEFAULT without hardware route or output", FSE_DEFAULT, false, false,
     { 1920, 1080 }, { 0, 0, 1920, 1080 }, false,
     WSI_WIN32_FSE_CHAIN_COMPOSITION, VK_SUCCESS },

   /* 越界值按合成链处理 */
   { "value 4 out of range", FSE_OUT_OF_RANGE, true, true,
     { 1920, 1080 }, { 0, 0, 1920, 1080 }, true,
     WSI_WIN32_FSE_CHAIN_COMPOSITION, VK_SUCCESS },
   { "value MAX_ENUM", FSE_MAX_ENUM, true, true,
     { 1920, 1080 }, { 0, 0, 1920, 1080 }, true,
     WSI_WIN32_FSE_CHAIN_COMPOSITION, VK_SUCCESS },
   { "value 4 out of range, no hardware route", FSE_OUT_OF_RANGE, false,
     false, { 1920, 1080 }, { 0, 0, 1920, 1080 }, false,
     WSI_WIN32_FSE_CHAIN_COMPOSITION, VK_SUCCESS },

   /* 应用控制：尺寸与显示器一致才建窗口链 */
   { "APPLICATION_CONTROLLED on Linkr", FSE_APPLICATION_CONTROLLED, true,
     true, { 1920, 1080 }, { 0, 0, 1920, 1080 }, true,
     WSI_WIN32_FSE_CHAIN_WINDOW, VK_SUCCESS },
   { "APPLICATION_CONTROLLED on Pixio", FSE_APPLICATION_CONTROLLED, true,
     true, { 3840, 2160 }, { 1920, 0, 5760, 2160 }, true,
     WSI_WIN32_FSE_CHAIN_WINDOW, VK_SUCCESS },
   /* 缺 Win32Info：调用方用窗口所在的显示器补上，结论不变 */
   { "APPLICATION_CONTROLLED without Win32Info", FSE_APPLICATION_CONTROLLED,
     true, true, { 1920, 1080 }, { 0, 0, 1920, 1080 }, false,
     WSI_WIN32_FSE_CHAIN_WINDOW, VK_SUCCESS },

   /* 尺寸不同：宽度、高度、两者都不同各一例 */
   { "width differs from Linkr", FSE_APPLICATION_CONTROLLED, true, true,
     { 2560, 1080 }, { 0, 0, 1920, 1080 }, true,
     WSI_WIN32_FSE_CHAIN_FAILED, VK_ERROR_INITIALIZATION_FAILED },
   { "height differs from Linkr", FSE_APPLICATION_CONTROLLED, true, true,
     { 1920, 1200 }, { 0, 0, 1920, 1080 }, true,
     WSI_WIN32_FSE_CHAIN_FAILED, VK_ERROR_INITIALIZATION_FAILED },
   { "Pixio extent on Linkr", FSE_APPLICATION_CONTROLLED, true, true,
     { 3840, 2160 }, { 0, 0, 1920, 1080 }, true,
     WSI_WIN32_FSE_CHAIN_FAILED, VK_ERROR_INITIALIZATION_FAILED },
   { "Linkr extent on Pixio", FSE_APPLICATION_CONTROLLED, true, true,
     { 1920, 1080 }, { 1920, 0, 5760, 2160 }, true,
     WSI_WIN32_FSE_CHAIN_FAILED, VK_ERROR_INITIALIZATION_FAILED },

   /* 输出找不到、硬件路线不可用 */
   { "monitor not found", FSE_APPLICATION_CONTROLLED, true, false,
     { 1920, 1080 }, { 0, 0, 1920, 1080 }, true,
     WSI_WIN32_FSE_CHAIN_FAILED, VK_ERROR_INITIALIZATION_FAILED },
   { "hardware route unavailable", FSE_APPLICATION_CONTROLLED, false, true,
     { 1920, 1080 }, { 0, 0, 1920, 1080 }, true,
     WSI_WIN32_FSE_CHAIN_FAILED, VK_ERROR_INITIALIZATION_FAILED },
};

static void
check_kind(void)
{
   for (uint32_t i = 0; i < sizeof(kind_cases) / sizeof(kind_cases[0]); i++) {
      const struct kind_case *c = &kind_cases[i];
      const struct wsi_win32_fse_choice got = wsi_win32_fse_kind(
         c->fse_value, c->hw_ok, c->output_found, c->extent, c->output_rect,
         c->has_win32_info);

      CHECK(got.kind == c->expected_kind, "%s: kind %s, expected %s", c->name,
            kind_name(got.kind), kind_name(c->expected_kind));
      CHECK(got.result == c->expected_result, "%s: result %d, expected %d",
            c->name, (int)got.result, (int)c->expected_result);
   }
}

/* ---- 取得的结果 ---- */

struct acquire_case {
   const char *name;
   int32_t hr_set;
   int32_t hr_resize;
   VkResult expected_result;
   bool expected_device_lost;
};

static const struct acquire_case acquire_cases[] = {
   /* 开发板实测：FLIP_DISCARD 窗口链 SetFullscreenState(TRUE) 成功，随后
    * ResizeBuffers 也成功 */
   { "both steps S_OK (board FLIP_DISCARD fullscreen)", HR_S_OK, HR_S_OK,
     VK_SUCCESS, false },
   /* 开发板实测 F5：合成交换链的 SetFullscreenState 被拒，0x887A0001 */
   { "INVALID_CALL from the set step", HR_DXGI_ERROR_INVALID_CALL, HR_S_OK,
     VK_ERROR_INITIALIZATION_FAILED, false },
   /* SetFullscreenState 成功而 ResizeBuffers 失败：切换后的后备缓冲没建好 */
   { "set succeeds, resize fails", HR_S_OK, HR_DXGI_ERROR_INVALID_CALL,
     VK_ERROR_INITIALIZATION_FAILED, false },
   /* D6：窗口被遮挡、没有键盘焦点、别的程序已全屏 */
   { "NOT_CURRENTLY_AVAILABLE", HR_DXGI_ERROR_NOT_CURRENTLY_AVAILABLE, HR_S_OK,
     VK_ERROR_INITIALIZATION_FAILED, false },
   /* D6：成功类状态码也不算两步做完 */
   { "MODE_CHANGE_IN_PROGRESS from the set step",
     HR_DXGI_STATUS_MODE_CHANGE_IN_PROGRESS, HR_S_OK,
     VK_ERROR_INITIALIZATION_FAILED, false },
   { "MODE_CHANGE_IN_PROGRESS from the resize step", HR_S_OK,
     HR_DXGI_STATUS_MODE_CHANGE_IN_PROGRESS, VK_ERROR_INITIALIZATION_FAILED,
     false },

   /* 设备移除类：返回 INITIALIZATION_FAILED，链状态记 DEVICE_LOST */
   { "DEVICE_REMOVED from the set step", HR_DXGI_ERROR_DEVICE_REMOVED,
     HR_S_OK, VK_ERROR_INITIALIZATION_FAILED, true },
   { "DEVICE_REMOVED from the resize step", HR_S_OK,
     HR_DXGI_ERROR_DEVICE_REMOVED, VK_ERROR_INITIALIZATION_FAILED, true },
   { "DEVICE_HUNG", HR_DXGI_ERROR_DEVICE_HUNG, HR_S_OK,
     VK_ERROR_INITIALIZATION_FAILED, true },
   { "DEVICE_RESET", HR_DXGI_ERROR_DEVICE_RESET, HR_S_OK,
     VK_ERROR_INITIALIZATION_FAILED, true },

   /* 内存不足：两步中任一步都按 OUT_OF_DEVICE_MEMORY */
   { "E_OUTOFMEMORY from the set step", HR_E_OUTOFMEMORY, HR_S_OK,
     VK_ERROR_OUT_OF_DEVICE_MEMORY, false },
   { "E_OUTOFMEMORY from the resize step", HR_S_OK, HR_E_OUTOFMEMORY,
     VK_ERROR_OUT_OF_DEVICE_MEMORY, false },

   /* 设备丢失优先于内存不足：设备已经不在了 */
   { "E_OUTOFMEMORY with the device removed", HR_E_OUTOFMEMORY,
     HR_DXGI_ERROR_DEVICE_REMOVED, VK_ERROR_INITIALIZATION_FAILED, true },

   /* 其它失败 */
   { "E_FAIL from the set step", HR_E_FAIL, HR_S_OK,
     VK_ERROR_INITIALIZATION_FAILED, false },
};

static void
check_acquire(void)
{
   for (uint32_t i = 0;
        i < sizeof(acquire_cases) / sizeof(acquire_cases[0]); i++) {
      const struct acquire_case *c = &acquire_cases[i];
      const struct wsi_win32_fse_acquire got =
         wsi_win32_fse_acquire_result(c->hr_set, c->hr_resize);

      CHECK(got.result == c->expected_result, "%s: result %d, expected %d",
            c->name, (int)got.result, (int)c->expected_result);
      CHECK(got.device_lost == c->expected_device_lost,
            "%s: device_lost %d, expected %d", c->name, (int)got.device_lost,
            (int)c->expected_device_lost);
   }
}

/* ---- 放掉的结果 ---- */

struct release_case {
   const char *name;
   int32_t hr;
   bool window_exists;
   VkResult expected_result;
};

static const struct release_case release_cases[] = {
   { "window exists, S_OK", HR_S_OK, true, VK_SUCCESS },
   /* 放掉的失败只写日志，返回值仍是成功 */
   { "window exists, SetFullscreenState failed", HR_DXGI_ERROR_INVALID_CALL,
     true, VK_SUCCESS },
   { "window destroyed", HR_S_OK, false, VK_ERROR_SURFACE_LOST_KHR },
   { "window destroyed while the call failed", HR_DXGI_ERROR_INVALID_CALL,
     false, VK_ERROR_SURFACE_LOST_KHR },
};

static void
check_release(void)
{
   for (uint32_t i = 0;
        i < sizeof(release_cases) / sizeof(release_cases[0]); i++) {
      const struct release_case *c = &release_cases[i];
      const VkResult got =
         wsi_win32_fse_release_result(c->hr, c->window_exists);

      CHECK(got == c->expected_result, "%s: result %d, expected %d", c->name,
            (int)got, (int)c->expected_result);
   }
}

/* ---- 呈现前判定 ---- */

static const char *
fullscreen_name(enum wsi_win32_fse_fullscreen fullscreen)
{
   switch (fullscreen) {
   case WSI_WIN32_FSE_FULLSCREEN_UNKNOWN: return "UNKNOWN";
   case WSI_WIN32_FSE_FULLSCREEN_FALSE:   return "FALSE";
   case WSI_WIN32_FSE_FULLSCREEN_TRUE:    return "TRUE";
   default:                               return "?";
   }
}

struct present_case {
   const char *name;
   enum wsi_win32_fse_chain kind;
   bool acquired;
   enum wsi_win32_fse_fullscreen fullscreen_now;
   bool expected_ok;
   bool expected_clear_acquired;
   bool expected_log_unknown;
};

static const struct present_case present_cases[] = {
   /* 合成链总是可以呈现；查询状态如何都不影响 */
   { "COMPOSITION, not acquired, windowed", WSI_WIN32_FSE_CHAIN_COMPOSITION,
     false, WSI_WIN32_FSE_FULLSCREEN_FALSE, true, false, false },
   { "COMPOSITION, not acquired, fullscreen", WSI_WIN32_FSE_CHAIN_COMPOSITION,
     false, WSI_WIN32_FSE_FULLSCREEN_TRUE, true, false, false },
   { "COMPOSITION, acquired, windowed", WSI_WIN32_FSE_CHAIN_COMPOSITION,
     true, WSI_WIN32_FSE_FULLSCREEN_FALSE, true, false, false },
   { "COMPOSITION, acquired, fullscreen", WSI_WIN32_FSE_CHAIN_COMPOSITION,
     true, WSI_WIN32_FSE_FULLSCREEN_TRUE, true, false, false },
   { "COMPOSITION, status unavailable", WSI_WIN32_FSE_CHAIN_COMPOSITION,
     true, WSI_WIN32_FSE_FULLSCREEN_UNKNOWN, true, false, false },

   /* 窗口链没有取得：不呈现，也不清什么 */
   { "WINDOW, not acquired, windowed", WSI_WIN32_FSE_CHAIN_WINDOW, false,
     WSI_WIN32_FSE_FULLSCREEN_FALSE, false, false, false },
   { "WINDOW, not acquired, fullscreen", WSI_WIN32_FSE_CHAIN_WINDOW, false,
     WSI_WIN32_FSE_FULLSCREEN_TRUE, false, false, false },
   { "WINDOW, not acquired, status unavailable", WSI_WIN32_FSE_CHAIN_WINDOW,
     false, WSI_WIN32_FSE_FULLSCREEN_UNKNOWN, false, false, false },

   /* 已取得：全屏为真才呈现；为假说明独占被抢走 */
   { "WINDOW, acquired, fullscreen", WSI_WIN32_FSE_CHAIN_WINDOW, true,
     WSI_WIN32_FSE_FULLSCREEN_TRUE, true, false, false },
   { "WINDOW, acquired, windowed (board: another window took the foreground)",
     WSI_WIN32_FSE_CHAIN_WINDOW, true, WSI_WIN32_FSE_FULLSCREEN_FALSE, false,
     true, false },

   /* 取不到状态：按仍持有处理，写一行原因 */
   { "WINDOW, acquired, status unavailable", WSI_WIN32_FSE_CHAIN_WINDOW, true,
     WSI_WIN32_FSE_FULLSCREEN_UNKNOWN, true, false, true },
};

static void
check_present(void)
{
   for (uint32_t i = 0;
        i < sizeof(present_cases) / sizeof(present_cases[0]); i++) {
      const struct present_case *c = &present_cases[i];
      const struct wsi_win32_fse_present got = wsi_win32_fse_present_check(
         c->kind, c->acquired, c->fullscreen_now);

      CHECK(got.ok == c->expected_ok, "%s: ok %d, expected %d", c->name,
            (int)got.ok, (int)c->expected_ok);
      CHECK(got.clear_acquired == c->expected_clear_acquired,
            "%s: clear_acquired %d, expected %d", c->name,
            (int)got.clear_acquired, (int)c->expected_clear_acquired);
      CHECK(got.log_unknown == c->expected_log_unknown,
            "%s: log_unknown %d, expected %d (fullscreen %s)", c->name,
            (int)got.log_unknown, (int)c->expected_log_unknown,
            fullscreen_name(c->fullscreen_now));
   }
}

/* ---- 旧链到新链的接管 ---- */

struct takeover_case {
   const char *name;
   enum wsi_win32_fse_chain old_kind;
   bool old_same_surface;
   enum wsi_win32_fse_chain new_kind;
   bool expected_take;
};

static const struct takeover_case takeover_cases[] = {
   { "old WINDOW, same surface, new WINDOW", WSI_WIN32_FSE_CHAIN_WINDOW,
     true, WSI_WIN32_FSE_CHAIN_WINDOW, true },
   { "old WINDOW, same surface, new COMPOSITION",
     WSI_WIN32_FSE_CHAIN_WINDOW, true, WSI_WIN32_FSE_CHAIN_COMPOSITION, false },
   { "old COMPOSITION, same surface, new WINDOW",
     WSI_WIN32_FSE_CHAIN_COMPOSITION, true, WSI_WIN32_FSE_CHAIN_WINDOW, false },
   { "old COMPOSITION, same surface, new COMPOSITION",
     WSI_WIN32_FSE_CHAIN_COMPOSITION, true, WSI_WIN32_FSE_CHAIN_COMPOSITION,
     false },
   { "old WINDOW, different surface, new WINDOW", WSI_WIN32_FSE_CHAIN_WINDOW,
     false, WSI_WIN32_FSE_CHAIN_WINDOW, false },
   { "old WINDOW, different surface, new COMPOSITION",
     WSI_WIN32_FSE_CHAIN_WINDOW, false, WSI_WIN32_FSE_CHAIN_COMPOSITION,
     false },
   { "old COMPOSITION, different surface, new WINDOW",
     WSI_WIN32_FSE_CHAIN_COMPOSITION, false, WSI_WIN32_FSE_CHAIN_WINDOW,
     false },
   { "old COMPOSITION, different surface, new COMPOSITION",
     WSI_WIN32_FSE_CHAIN_COMPOSITION, false,
     WSI_WIN32_FSE_CHAIN_COMPOSITION, false },
};

static void
check_takeover(void)
{
   for (uint32_t i = 0;
        i < sizeof(takeover_cases) / sizeof(takeover_cases[0]); i++) {
      const struct takeover_case *c = &takeover_cases[i];
      const struct wsi_win32_fse_handover got = wsi_win32_fse_takeover(
         c->old_kind, c->old_same_surface, c->new_kind);

      CHECK(got.take == c->expected_take, "%s: take %d, expected %d",
            c->name, (int)got.take, (int)c->expected_take);
      /* 接管成立时新链自动取得独占；不接管时不存在这件事 */
      CHECK(got.auto_hold == c->expected_take,
            "%s: auto_hold %d, expected %d", c->name, (int)got.auto_hold,
            (int)c->expected_take);
   }
}

int
main(void)
{
   check_supported();
   check_kind();
   check_acquire();
   check_release();
   check_present();
   check_takeover();

   if (failures == 0) {
      printf("wsi_win32_fse: all checks passed\n");
      return 0;
   }

   printf("wsi_win32_fse: %d checks failed\n", failures);
   return 1;
}
