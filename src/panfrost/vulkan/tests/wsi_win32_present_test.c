/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * WSI 硬件呈现每帧路径的两条纯判定的主机单测。
 *
 * 每条判定都是 static inline 的纯函数（声明在 wsi_common_win32_rules.h，经
 * wsi_common.h 包含），主机上不需要 D3D11 设备、不需要窗口就能传入各种输入。
 * 这里逐个覆盖：
 *
 *   wsi_win32_present_sync_for_mode：呈现模式 → 同步间隔、撕裂标志与是否在
 *     交帧前等拷贝。SDK 里 VkPresentModeKHR 的每个值都传入一遍（IMMEDIATE、
 *     MAILBOX、FIFO、FIFO_RELAXED、FIFO_LATEST_READY、共享呈现的两种），另加
 *     VK_PRESENT_MODE_MAX_ENUM_KHR 这个"未定"值。两种撕裂输入都传入：交换链带
 *     ALLOW_TEARING 的与不带的。只有 FIFO_LATEST_READY 等拷贝：间隔 0、不撕裂、
 *     交帧前等拷贝，其余模式的三项取值不变。开发板实测的呈现模式是 FIFO。
 *
 *   wsi_win32_present_modes_for_route：是否走硬件呈现路线 → 呈现模式表。
 *     硬件路线报 FIFO 与 FIFO_LATEST_READY 两项；软件路线只报 FIFO 一项。
 *
 *   wsi_win32_present_mode_compat_for_mode：呈现模式与是否走硬件路线 → 兼容组。
 *     硬件路线上 FIFO 与 FIFO_LATEST_READY 互相兼容；其余只报输入的模式。
 *     传入开发板的 FIFO、硬件路线的 FIFO_LATEST_READY 与 IMMEDIATE、软件路线的两种；
 *     每组核对条数、第一项就是输入的模式、条数不超出数组。
 *
 *   wsi_win32_present_state_switch_mode：链上缓存的模式与撕裂能力、新模式 →
 *     换过之后的模式与交帧节奏。硬件链（不带撕裂）换成 IMMEDIATE、建链带撕裂
 *     的 dozen 链换成 IMMEDIATE 再换成 FIFO 各一组。
 *
 *   wsi_win32_present_extent_result：窗口客户区与交换链尺寸 → VkResult。
 *     传入两组的尺寸（开发板按 1920×1080 建链、客户区是 1920×1061
 *     ）、两边都不同、最小化的
 *     0×0、取不到客户区。
 *
 *   wsi_win32_present_result_for_hr：Present1 的返回值 → VkResult。
 *     传入成功、遮挡状态、设备移除、设备重置、显存不足，以及一个其它失败码。
 *     返回值取 Win32 SDK 的 winerror.h。
 *
 *   wsi_win32_sw_present_result：软件路线 StretchBlt 的结果、窗口是否还在、
 *     会话号 → 这一帧的 VkResult 与是否丢弃。传入开发板实测的一组（会话 0 里
 *     StretchBlt 返回假、窗口还在），以及会话号查不到（-1）、窗口已销毁、
 *     会话 1 里画失败几组。
 *
 *   wsi_win32_frame_order_judge：上一帧与这一帧的帧序记录 → 这一帧的判定。
 *     按判定次序传入：没有上一帧；上一帧 Present1 失败（设备移除）与遮挡状态；
 *     缓冲数改变；后备缓冲序号正常与前移、跳号（2 个与 3 个缓冲各一组）；
 *     GetLastPresentCount 前进 1、前进 2、取不到；帧统计 PresentCount 不动
 *     与倒退；另以开发板实测的 900 帧、2 张图像按顺序传入一遍。
 *
 * 同时核对两行诊断日志的配套纯函数：每个帧序判定值都有一条原因文字；
 * 原因计数只在第 1、10 次与 100 的倍数次写。
 */
// 文档：VK-WSI-HWP

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* VK_USE_PLATFORM_WIN32_KHR 由 meson 的 c_args 传进来（与驱动同一口径） */
#include <vulkan/vulkan_core.h>

#include "vulkan/wsi/wsi_common.h"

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

/* Present1 的返回码，取 Win32 SDK 的 winerror.h */
#define HR_S_OK                      ((int32_t)0x00000000)
#define HR_DXGI_STATUS_OCCLUDED      ((int32_t)0x087A0001)
#define HR_DXGI_ERROR_DEVICE_REMOVED ((int32_t)0x887A0005)
#define HR_DXGI_ERROR_DEVICE_RESET   ((int32_t)0x887A0007)
#define HR_E_OUTOFMEMORY             ((int32_t)0x8007000E)
#define HR_DXGI_ERROR_INVALID_CALL   ((int32_t)0x887A0001)

struct sync_case {
   const char *name;
   VkPresentModeKHR present_mode;
   bool tearing_enabled;
   uint32_t sync_interval;
   bool allow_tearing;
   bool wait_copy_before_present;
};

static void
check_sync(const struct sync_case *c)
{
   const struct wsi_win32_present_sync sync =
      wsi_win32_present_sync_for_mode(c->present_mode, c->tearing_enabled);

   CHECK(sync.sync_interval == c->sync_interval,
         "%s: sync interval %u, expected %u", c->name,
         (unsigned)sync.sync_interval, (unsigned)c->sync_interval);
   CHECK(sync.allow_tearing == c->allow_tearing,
         "%s: allow tearing %d, expected %d", c->name,
         (int)sync.allow_tearing, (int)c->allow_tearing);
   CHECK(sync.wait_copy_before_present == c->wait_copy_before_present,
         "%s: wait copy before present %d, expected %d", c->name,
         (int)sync.wait_copy_before_present, (int)c->wait_copy_before_present);
}

/* ---- 呈现模式表 ---- */

struct mode_list_case {
   const char *name;
   bool hardware_route;
   uint32_t expected_count;
   VkPresentModeKHR expected[WSI_WIN32_PRESENT_MODE_LIST_MAX];
};

static void
check_mode_list(const struct mode_list_case *c)
{
   const struct wsi_win32_present_mode_list list =
      wsi_win32_present_modes_for_route(c->hardware_route);

   CHECK(list.present_mode_count == c->expected_count,
         "%s: count %u, expected %u", c->name,
         (unsigned)list.present_mode_count, (unsigned)c->expected_count);
   CHECK(list.present_mode_count <= WSI_WIN32_PRESENT_MODE_LIST_MAX,
         "%s: count %u is beyond the array", c->name,
         (unsigned)list.present_mode_count);

   for (uint32_t i = 0; i < list.present_mode_count; i++) {
      CHECK(list.present_modes[i] == c->expected[i],
            "%s: mode %u is %d, expected %d", c->name, (unsigned)i,
            (int)list.present_modes[i], (int)c->expected[i]);
   }
}

struct extent_case {
   const char *name;
   bool extent_query_ok;
   uint32_t current_width;
   uint32_t current_height;
   uint32_t chain_width;
   uint32_t chain_height;
   VkResult expected;
};

struct compat_case {
   const char *name;
   VkPresentModeKHR present_mode;
   bool hardware_route;
   uint32_t expected_count;
};

static void
check_compat(const struct compat_case *c)
{
   const struct wsi_win32_present_mode_compat compat =
      wsi_win32_present_mode_compat_for_mode(c->present_mode,
                                             c->hardware_route);

   CHECK(compat.present_mode_count == c->expected_count,
         "%s: count %u, expected %u", c->name,
         (unsigned)compat.present_mode_count, (unsigned)c->expected_count);
   CHECK(compat.present_mode_count <= WSI_WIN32_PRESENT_MODE_COMPAT_MAX,
         "%s: count %u is beyond the array", c->name,
         (unsigned)compat.present_mode_count);
   /* 规范要求兼容组包含给定的模式 */
   CHECK(compat.present_mode_count > 0 &&
         compat.present_modes[0] == c->present_mode,
         "%s: the first mode is %d, expected the input %d", c->name,
         (int)compat.present_modes[0], (int)c->present_mode);
}

static void
check_mode_switch(const char *name, struct wsi_win32_present_state state,
                  VkPresentModeKHR present_mode, uint32_t expected_interval,
                  bool expected_tearing)
{
   state = wsi_win32_present_state_switch_mode(state, present_mode);

   CHECK(state.present_mode == present_mode,
         "%s: the mode is %d, expected %d", name,
         (int)state.present_mode, (int)present_mode);
   CHECK(state.sync.sync_interval == expected_interval,
         "%s: the sync interval is %u, expected %u", name,
         (unsigned)state.sync.sync_interval, (unsigned)expected_interval);
   CHECK(state.sync.allow_tearing == expected_tearing,
         "%s: allow tearing %d, expected %d", name,
         (int)state.sync.allow_tearing, (int)expected_tearing);
}

static void
check_extent(const struct extent_case *c)
{
   const VkResult result =
      wsi_win32_present_extent_result(c->extent_query_ok, c->current_width,
                                      c->current_height, c->chain_width,
                                      c->chain_height);

   CHECK(result == c->expected, "%s: result %d, expected %d", c->name,
         (int)result, (int)c->expected);
}

struct present_case {
   const char *name;
   int32_t hr;
   VkResult expected;
};

static void
check_present(const struct present_case *c)
{
   const VkResult result = wsi_win32_present_result_for_hr(c->hr);

   CHECK(result == c->expected, "%s: result %d, expected %d", c->name,
         (int)result, (int)c->expected);
}

struct sw_present_case {
   const char *name;
   bool blit_ok;
   bool window_exists;
   int32_t session_id;
   VkResult expected;
   bool expected_dropped;
};

static void
check_sw_present(const struct sw_present_case *c)
{
   const struct wsi_win32_sw_present present =
      wsi_win32_sw_present_result(c->blit_ok, c->window_exists, c->session_id);

   CHECK(present.result == c->expected, "%s: result %d, expected %d", c->name,
         (int)present.result, (int)c->expected);
   CHECK(present.frame_dropped == c->expected_dropped,
         "%s: frame dropped %d, expected %d", c->name,
         (int)present.frame_dropped, (int)c->expected_dropped);
   /* 丢弃只能与成功一起出现：丢弃的一帧不让链失效 */
   CHECK(!present.frame_dropped || present.result == VK_SUCCESS,
         "%s: a dropped frame returned %d", c->name, (int)present.result);
}

/* 一帧的帧序记录：只填这一用例关心的项，未取到的项按假与 0。 */
static struct wsi_win32_frame_order_input
frame_record(uint32_t backbuffer, uint32_t buffer_count, int32_t present_hr,
             bool present_count_ok, uint32_t present_count,
             bool stats_ok, uint32_t stats_present_count)
{
   const struct wsi_win32_frame_order_input record = {
      .valid = true,
      .backbuffer = backbuffer,
      .buffer_count = buffer_count,
      .present_hr = present_hr,
      .present_count_ok = present_count_ok,
      .present_count = present_count,
      .stats_ok = stats_ok,
      .stats_present_count = stats_present_count,
   };

   return record;
}

static void
check_frame_order(const char *name, bool has_previous,
                  struct wsi_win32_frame_order_input previous,
                  struct wsi_win32_frame_order_input current,
                  enum wsi_win32_frame_order expected)
{
   /* 没有上一帧的两种写法：记录标为无效，或整个记录不存在 */
   previous.valid = has_previous;

   const enum wsi_win32_frame_order order =
      wsi_win32_frame_order_judge(&previous, &current);

   CHECK(order == expected, "%s: order %d (%s), expected %d (%s)", name,
         (int)order, wsi_win32_frame_order_reason(order), (int)expected,
         wsi_win32_frame_order_reason(expected));
}

int
main(void)
{
   /* ---- 呈现模式 → 同步间隔：交换链不带 ALLOW_TEARING（本项目的组合交换链） */
   check_sync(&(struct sync_case) {
      .name = "FIFO without tearing",
      .present_mode = VK_PRESENT_MODE_FIFO_KHR,
      .tearing_enabled = false,
      .sync_interval = 1,
      .allow_tearing = false,
   });

   check_sync(&(struct sync_case) {
      .name = "FIFO_RELAXED without tearing",
      .present_mode = VK_PRESENT_MODE_FIFO_RELAXED_KHR,
      .tearing_enabled = false,
      .sync_interval = 1,
      .allow_tearing = false,
   });

   check_sync(&(struct sync_case) {
      .name = "IMMEDIATE without tearing",
      .present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR,
      .tearing_enabled = false,
      .sync_interval = 0,
      .allow_tearing = false,
   });

   check_sync(&(struct sync_case) {
      .name = "MAILBOX without tearing",
      .present_mode = VK_PRESENT_MODE_MAILBOX_KHR,
      .tearing_enabled = false,
      .sync_interval = 0,
      .allow_tearing = false,
   });

   /* 硬件路线的一项：间隔 0、不撕裂、交帧前等拷贝。交换链带不带撕裂都不改
    * 这三项（这一模式只在硬件路线上报出，那条合成链建链不带撕裂）。 */
   check_sync(&(struct sync_case) {
      .name = "FIFO_LATEST_READY without tearing",
      .present_mode = VK_PRESENT_MODE_FIFO_LATEST_READY_KHR,
      .tearing_enabled = false,
      .sync_interval = 0,
      .allow_tearing = false,
      .wait_copy_before_present = true,
   });

   check_sync(&(struct sync_case) {
      .name = "FIFO_LATEST_READY with tearing available",
      .present_mode = VK_PRESENT_MODE_FIFO_LATEST_READY_KHR,
      .tearing_enabled = true,
      .sync_interval = 0,
      .allow_tearing = false,
      .wait_copy_before_present = true,
   });

   check_sync(&(struct sync_case) {
      .name = "SHARED_DEMAND_REFRESH without tearing",
      .present_mode = VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR,
      .tearing_enabled = false,
      .sync_interval = 1,
      .allow_tearing = false,
   });

   check_sync(&(struct sync_case) {
      .name = "SHARED_CONTINUOUS_REFRESH without tearing",
      .present_mode = VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH_KHR,
      .tearing_enabled = false,
      .sync_interval = 1,
      .allow_tearing = false,
   });

   check_sync(&(struct sync_case) {
      .name = "MAX_ENUM without tearing",
      .present_mode = VK_PRESENT_MODE_MAX_ENUM_KHR,
      .tearing_enabled = false,
      .sync_interval = 1,
      .allow_tearing = false,
   });

   /* ---- 同样的模式，交换链带 ALLOW_TEARING：只有 IMMEDIATE 跟着打开撕裂 */
   check_sync(&(struct sync_case) {
      .name = "FIFO with tearing",
      .present_mode = VK_PRESENT_MODE_FIFO_KHR,
      .tearing_enabled = true,
      .sync_interval = 1,
      .allow_tearing = false,
   });

   check_sync(&(struct sync_case) {
      .name = "FIFO_RELAXED with tearing",
      .present_mode = VK_PRESENT_MODE_FIFO_RELAXED_KHR,
      .tearing_enabled = true,
      .sync_interval = 1,
      .allow_tearing = false,
   });

   check_sync(&(struct sync_case) {
      .name = "IMMEDIATE with tearing",
      .present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR,
      .tearing_enabled = true,
      .sync_interval = 0,
      .allow_tearing = true,
   });

   check_sync(&(struct sync_case) {
      .name = "MAILBOX with tearing",
      .present_mode = VK_PRESENT_MODE_MAILBOX_KHR,
      .tearing_enabled = true,
      .sync_interval = 0,
      .allow_tearing = false,
   });

   check_sync(&(struct sync_case) {
      .name = "SHARED_DEMAND_REFRESH with tearing",
      .present_mode = VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR,
      .tearing_enabled = true,
      .sync_interval = 1,
      .allow_tearing = false,
   });

   check_sync(&(struct sync_case) {
      .name = "SHARED_CONTINUOUS_REFRESH with tearing",
      .present_mode = VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH_KHR,
      .tearing_enabled = true,
      .sync_interval = 1,
      .allow_tearing = false,
   });

   check_sync(&(struct sync_case) {
      .name = "MAX_ENUM with tearing",
      .present_mode = VK_PRESENT_MODE_MAX_ENUM_KHR,
      .tearing_enabled = true,
      .sync_interval = 1,
      .allow_tearing = false,
   });

   /* ---- 呈现模式表：硬件路线两项、软件路线一项 ---- */
   check_mode_list(&(struct mode_list_case) {
      .name = "present modes on the hardware route",
      .hardware_route = true,
      .expected_count = 2,
      .expected = {
         VK_PRESENT_MODE_FIFO_KHR,
         VK_PRESENT_MODE_FIFO_LATEST_READY_KHR,
      },
   });

   check_mode_list(&(struct mode_list_case) {
      .name = "present modes on the software route",
      .hardware_route = false,
      .expected_count = 1,
      .expected = {
         VK_PRESENT_MODE_FIFO_KHR,
      },
   });

   /* ---- 呈现模式兼容组：硬件路线上 FIFO 与 FIFO_LATEST_READY 互相兼容，其余
    * 只报自身；软件路线只报 FIFO 一项 ---- */
   check_compat(&(struct compat_case) {
      /* 开发板实测只报 FIFO；硬件路线报出 FIFO_LATEST_READY 之后两者兼容 */
      .name = "FIFO on the hardware route",
      .present_mode = VK_PRESENT_MODE_FIFO_KHR,
      .hardware_route = true,
      .expected_count = 2,
   });

   check_compat(&(struct compat_case) {
      .name = "FIFO_LATEST_READY on the hardware route",
      .present_mode = VK_PRESENT_MODE_FIFO_LATEST_READY_KHR,
      .hardware_route = true,
      .expected_count = 2,
   });

   check_compat(&(struct compat_case) {
      .name = "IMMEDIATE on the hardware route",
      .present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR,
      .hardware_route = true,
      .expected_count = 1,
   });

   check_compat(&(struct compat_case) {
      .name = "FIFO on the software route",
      .present_mode = VK_PRESENT_MODE_FIFO_KHR,
      .hardware_route = false,
      .expected_count = 1,
   });

   check_compat(&(struct compat_case) {
      .name = "FIFO_LATEST_READY on the software route",
      .present_mode = VK_PRESENT_MODE_FIFO_LATEST_READY_KHR,
      .hardware_route = false,
      .expected_count = 1,
   });

   /* ---- 逐帧换模式之后链上的模式与交帧节奏 */
   {
      /* 硬件路线（建链不带撕裂），从 FIFO 换成 IMMEDIATE：立刻交帧，不撕裂 */
      struct wsi_win32_present_state state =
         wsi_win32_present_state_init(VK_PRESENT_MODE_FIFO_KHR, false);

      CHECK(state.sync.sync_interval == 1 && !state.sync.allow_tearing,
            "init FIFO: the sync interval is %u, tearing %d",
            (unsigned)state.sync.sync_interval, (int)state.sync.allow_tearing);

      check_mode_switch("switch FIFO to IMMEDIATE without tearing", state,
                        VK_PRESENT_MODE_IMMEDIATE_KHR, 0, false);
   }

   {
      /* dozen 的链建链时按 IMMEDIATE 带了撕裂，换成 IMMEDIATE：立刻交帧并撕裂 */
      const struct wsi_win32_present_state state =
         wsi_win32_present_state_init(VK_PRESENT_MODE_FIFO_KHR, true);

      check_mode_switch("switch FIFO to IMMEDIATE with tearing", state,
                        VK_PRESENT_MODE_IMMEDIATE_KHR, 0, true);
   }

   {
      /* 带撕裂的链从 IMMEDIATE 换回 FIFO：等垂直同步，不撕裂 */
      const struct wsi_win32_present_state state =
         wsi_win32_present_state_init(VK_PRESENT_MODE_IMMEDIATE_KHR, true);

      check_mode_switch("switch IMMEDIATE to FIFO with tearing available",
                        state, VK_PRESENT_MODE_FIFO_KHR, 1, false);
   }

   /* ---- 窗口客户区与交换链尺寸 → 回码 */
   check_extent(&(struct extent_case) {
      .name = "extent unchanged 1920x1080",
      .extent_query_ok = true,
      .current_width = 1920,
      .current_height = 1080,
      .chain_width = 1920,
      .chain_height = 1080,
      .expected = VK_SUCCESS,
   });

   /* 开发板按 1920×1080 建链，客户区实际是 1920×1061 */
   check_extent(&(struct extent_case) {
      .name = "board client area 1920x1061 vs chain 1920x1080",
      .extent_query_ok = true,
      .current_width = 1920,
      .current_height = 1061,
      .chain_width = 1920,
      .chain_height = 1080,
      .expected = VK_SUBOPTIMAL_KHR,
   });

   /* 开发板另一次是 256×256 的窗口 */
   check_extent(&(struct extent_case) {
      .name = "board client area 256x256 vs chain 256x256",
      .extent_query_ok = true,
      .current_width = 256,
      .current_height = 256,
      .chain_width = 256,
      .chain_height = 256,
      .expected = VK_SUCCESS,
   });

   check_extent(&(struct extent_case) {
      .name = "window widened",
      .extent_query_ok = true,
      .current_width = 1920,
      .current_height = 1080,
      .chain_width = 1280,
      .chain_height = 1080,
      .expected = VK_SUBOPTIMAL_KHR,
   });

   check_extent(&(struct extent_case) {
      .name = "window narrowed",
      .extent_query_ok = true,
      .current_width = 1280,
      .current_height = 720,
      .chain_width = 1920,
      .chain_height = 1080,
      .expected = VK_SUBOPTIMAL_KHR,
   });

   check_extent(&(struct extent_case) {
      .name = "window height reduced",
      .extent_query_ok = true,
      .current_width = 1920,
      .current_height = 720,
      .chain_width = 1920,
      .chain_height = 1080,
      .expected = VK_SUBOPTIMAL_KHR,
   });

   check_extent(&(struct extent_case) {
      .name = "client area 0x0 (minimised)",
      .extent_query_ok = true,
      .current_width = 0,
      .current_height = 0,
      .chain_width = 1920,
      .chain_height = 1080,
      .expected = VK_SUCCESS,
   });

   check_extent(&(struct extent_case) {
      .name = "client area 0 width only",
      .extent_query_ok = true,
      .current_width = 0,
      .current_height = 1080,
      .chain_width = 1920,
      .chain_height = 1080,
      .expected = VK_SUCCESS,
   });

   check_extent(&(struct extent_case) {
      .name = "client rect query failed",
      .extent_query_ok = false,
      .current_width = 1920,
      .current_height = 1080,
      .chain_width = 1920,
      .chain_height = 1080,
      .expected = VK_ERROR_OUT_OF_DATE_KHR,
   });

   /* ---- Present1 的返回码 → VkResult */
   check_present(&(struct present_case) {
      .name = "S_OK",
      .hr = HR_S_OK,
      .expected = VK_SUCCESS,
   });

   check_present(&(struct present_case) {
      .name = "DXGI_STATUS_OCCLUDED",
      .hr = HR_DXGI_STATUS_OCCLUDED,
      .expected = VK_SUCCESS,
   });

   check_present(&(struct present_case) {
      .name = "DXGI_ERROR_DEVICE_REMOVED",
      .hr = HR_DXGI_ERROR_DEVICE_REMOVED,
      .expected = VK_ERROR_DEVICE_LOST,
   });

   check_present(&(struct present_case) {
      .name = "DXGI_ERROR_DEVICE_RESET",
      .hr = HR_DXGI_ERROR_DEVICE_RESET,
      .expected = VK_ERROR_DEVICE_LOST,
   });

   check_present(&(struct present_case) {
      .name = "E_OUTOFMEMORY",
      .hr = HR_E_OUTOFMEMORY,
      .expected = VK_ERROR_OUT_OF_DEVICE_MEMORY,
   });

   check_present(&(struct present_case) {
      .name = "DXGI_ERROR_INVALID_CALL",
      .hr = HR_DXGI_ERROR_INVALID_CALL,
      .expected = VK_ERROR_OUT_OF_HOST_MEMORY,
   });

   /* ---- 软件路线 StretchBlt 的结果 → 这一帧的 VkResult */
   check_sw_present(&(struct sw_present_case) {
      .name = "blit ok, session 1",
      .blit_ok = true,
      .window_exists = true,
      .session_id = 1,
      .expected = VK_SUCCESS,
      .expected_dropped = false,
   });

   /* 开发板实测：会话 0 里 StretchBlt 返回假（GetLastError 为 5），窗口还在。
    * 一致性测试的 render.10swapchains、render.2swapchains2、render.device_group
    * 在这一步收到过 VK_ERROR_MEMORY_MAP_FAILED。 */
   check_sw_present(&(struct sw_present_case) {
      .name = "blit refused in session 0, window exists (board)",
      .blit_ok = false,
      .window_exists = true,
      .session_id = 0,
      .expected = VK_SUCCESS,
      .expected_dropped = true,
   });

   check_sw_present(&(struct sw_present_case) {
      .name = "blit refused, session id unknown (-1), window exists",
      .blit_ok = false,
      .window_exists = true,
      .session_id = -1,
      .expected = VK_SUCCESS,
      .expected_dropped = true,
   });

   check_sw_present(&(struct sw_present_case) {
      .name = "blit failed in session 0, window destroyed",
      .blit_ok = false,
      .window_exists = false,
      .session_id = 0,
      .expected = VK_ERROR_SURFACE_LOST_KHR,
      .expected_dropped = false,
   });

   check_sw_present(&(struct sw_present_case) {
      .name = "blit failed in session 1, window destroyed",
      .blit_ok = false,
      .window_exists = false,
      .session_id = 1,
      .expected = VK_ERROR_SURFACE_LOST_KHR,
      .expected_dropped = false,
   });

   check_sw_present(&(struct sw_present_case) {
      .name = "blit failed in session 1, window exists",
      .blit_ok = false,
      .window_exists = true,
      .session_id = 1,
      .expected = VK_ERROR_SURFACE_LOST_KHR,
      .expected_dropped = false,
   });

   /* 画成功时不看另外两项输入 */
   check_sw_present(&(struct sw_present_case) {
      .name = "blit ok, session 0, window flag false",
      .blit_ok = true,
      .window_exists = false,
      .session_id = 0,
      .expected = VK_SUCCESS,
      .expected_dropped = false,
   });

   /* ---- 帧序核对：2 个缓冲（开发板实测 vkswap 请求 2 张图像，`run.txt` 三次
    * 都是 `2 images`、`minImageCount 2`）。Present1 失败用 SDK 的设备移除码，
    * 遮挡状态是成功码，之后的一帧仍然判。 */
   check_frame_order("2 buffers: the first frame", false,
                     frame_record(0, 2, HR_S_OK, true, 1, true, 1),
                     frame_record(0, 2, HR_S_OK, true, 1, true, 1),
                     WSI_WIN32_FRAME_ORDER_FIRST);

   check_frame_order("2 buffers: 0 then 1", true,
                     frame_record(0, 2, HR_S_OK, true, 900, true, 899),
                     frame_record(1, 2, HR_S_OK, true, 901, true, 900),
                     WSI_WIN32_FRAME_ORDER_NORMAL);

   check_frame_order("2 buffers: 1 then 0 (wrapped)", true,
                     frame_record(1, 2, HR_S_OK, true, 901, true, 900),
                     frame_record(0, 2, HR_S_OK, true, 902, true, 901),
                     WSI_WIN32_FRAME_ORDER_NORMAL);

   check_frame_order("2 buffers: 0 then 0 (skipped one)", true,
                     frame_record(0, 2, HR_S_OK, true, 902, true, 901),
                     frame_record(0, 2, HR_S_OK, true, 903, true, 902),
                     WSI_WIN32_FRAME_ORDER_BACKBUFFER_JUMP);

   check_frame_order("2 buffers: 0, 1 then 1 (skipped one)", true,
                     frame_record(1, 2, HR_S_OK, true, 903, true, 902),
                     frame_record(1, 2, HR_S_OK, true, 904, true, 903),
                     WSI_WIN32_FRAME_ORDER_BACKBUFFER_JUMP);

   /* 被遮挡是成功码：这一帧仍然判，不按 Present1 失败重新开始 */
   check_frame_order("2 buffers: after DXGI_STATUS_OCCLUDED", true,
                     frame_record(1, 2, HR_DXGI_STATUS_OCCLUDED, true, 904,
                                  true, 903),
                     frame_record(0, 2, HR_S_OK, true, 905, true, 904),
                     WSI_WIN32_FRAME_ORDER_NORMAL);

   /* 上一帧的 Present1 失败：这一帧重新开始，不判 */
   check_frame_order("2 buffers: after DXGI_ERROR_DEVICE_REMOVED", true,
                     frame_record(1, 2, HR_DXGI_ERROR_DEVICE_REMOVED, true, 905,
                                  true, 904),
                     frame_record(1, 2, HR_S_OK, true, 906, true, 905),
                     WSI_WIN32_FRAME_ORDER_RESTART);

   /* ---- 帧序核对：3 个缓冲（3 张图像的链，合成交换链 3 个缓冲） */
   check_frame_order("3 buffers: 0 then 1", true,
                     frame_record(0, 3, HR_S_OK, true, 1, true, 1),
                     frame_record(1, 3, HR_S_OK, true, 2, true, 2),
                     WSI_WIN32_FRAME_ORDER_NORMAL);

   check_frame_order("3 buffers: 1 then 2", true,
                     frame_record(1, 3, HR_S_OK, true, 2, true, 2),
                     frame_record(2, 3, HR_S_OK, true, 3, true, 3),
                     WSI_WIN32_FRAME_ORDER_NORMAL);

   check_frame_order("3 buffers: 2 then 0 (wrapped)", true,
                     frame_record(2, 3, HR_S_OK, true, 3, true, 3),
                     frame_record(0, 3, HR_S_OK, true, 4, true, 4),
                     WSI_WIN32_FRAME_ORDER_NORMAL);

   check_frame_order("3 buffers: 0 then 2 (skipped one)", true,
                     frame_record(0, 3, HR_S_OK, true, 4, true, 4),
                     frame_record(2, 3, HR_S_OK, true, 5, true, 5),
                     WSI_WIN32_FRAME_ORDER_BACKBUFFER_JUMP);

   /* 缓冲数改变：ResizeBuffers 之后重新开始 */
   check_frame_order("2 buffers then 3 buffers", true,
                     frame_record(1, 2, HR_S_OK, true, 6, true, 6),
                     frame_record(0, 3, HR_S_OK, true, 7, true, 7),
                     WSI_WIN32_FRAME_ORDER_RESTART);

   /* ---- 帧序核对：呈现次数与帧统计 */
   check_frame_order("present count 1 then 2", true,
                     frame_record(0, 2, HR_S_OK, true, 1, true, 1),
                     frame_record(1, 2, HR_S_OK, true, 2, true, 2),
                     WSI_WIN32_FRAME_ORDER_NORMAL);

   check_frame_order("present count 1 then 3 (skipped one)", true,
                     frame_record(0, 2, HR_S_OK, true, 1, true, 1),
                     frame_record(1, 2, HR_S_OK, true, 3, true, 2),
                     WSI_WIN32_FRAME_ORDER_PRESENT_COUNT_JUMP);

   check_frame_order("present count not obtained: not judged", true,
                     frame_record(0, 2, HR_S_OK, false, 0, true, 1),
                     frame_record(1, 2, HR_S_OK, true, 7, true, 2),
                     WSI_WIN32_FRAME_ORDER_NORMAL);

   /* dwm 还没显示新帧：PresentCount 停住是正常的 */
   check_frame_order("frame statistics PresentCount 5 then 5", true,
                     frame_record(0, 2, HR_S_OK, true, 5, true, 5),
                     frame_record(1, 2, HR_S_OK, true, 6, true, 5),
                     WSI_WIN32_FRAME_ORDER_NORMAL);

   check_frame_order("frame statistics PresentCount 5 then 4", true,
                     frame_record(0, 2, HR_S_OK, true, 5, true, 5),
                     frame_record(1, 2, HR_S_OK, true, 6, true, 4),
                     WSI_WIN32_FRAME_ORDER_STATS_BACKWARDS);

   /* 开发板实测的整段输入：900 帧、2 张图像，后备缓冲与呈现次数每帧前移一个 */
   {
      const uint32_t buffer_count = 2;
      struct wsi_win32_frame_order_input previous =
         frame_record(0, buffer_count, HR_S_OK, true, 1, true, 1);
      uint32_t not_normal = 0;
      enum wsi_win32_frame_order last = WSI_WIN32_FRAME_ORDER_NORMAL;

      CHECK(wsi_win32_frame_order_judge(NULL, &previous) ==
               WSI_WIN32_FRAME_ORDER_FIRST,
            "900 frames: the first frame is not the first frame");

      for (uint32_t i = 1; i < 900; i++) {
         const struct wsi_win32_frame_order_input current =
            frame_record(i % buffer_count, buffer_count, HR_S_OK, true,
                         previous.present_count + 1, true,
                         previous.stats_present_count + 1);

         last = wsi_win32_frame_order_judge(&previous, &current);
         if (last != WSI_WIN32_FRAME_ORDER_NORMAL)
            not_normal++;
         previous = current;
      }

      CHECK(not_normal == 0,
            "900 frames of 2 buffers: %u frames judged as not normal",
            not_normal);
      CHECK(last == WSI_WIN32_FRAME_ORDER_NORMAL,
            "900 frames of 2 buffers: the last frame is %d", (int)last);
   }

   /* ---- 两行诊断日志的配套：每个判定值一条原因文字，两两不同 */
   {
      const char *seen[WSI_WIN32_FRAME_ORDER_COUNT] = { 0 };

      for (int i = 0; i < WSI_WIN32_FRAME_ORDER_COUNT; i++) {
         const char *reason =
            wsi_win32_frame_order_reason((enum wsi_win32_frame_order)i);

         CHECK(reason != NULL && reason[0] != '\0',
               "order %d has no reason text", i);
         if (reason == NULL)
            continue;

         for (int k = 0; k < i; k++) {
            CHECK(seen[k] == NULL || strcmp(seen[k], reason) != 0,
                  "orders %d and %d share the reason text '%s'", k, i, reason);
         }
         seen[i] = reason;
      }
   }

   /* 原因计数：第 1 次、第 10 次与 100 的倍数次写，其余只计数 */
   {
      const struct {
         uint32_t times;
         bool write;
      } slots[] = {
         { 1, true },    { 2, false },   { 9, false },   { 10, true },
         { 11, false },  { 99, false },  { 100, true },  { 101, false },
         { 199, false }, { 200, true },  { 201, false }, { 1000, true },
      };

      for (uint32_t i = 0; i < sizeof(slots) / sizeof(slots[0]); i++) {
         CHECK(wsi_win32_frame_order_log(slots[i].times) == slots[i].write,
               "reason count %u: %s, expected %s", slots[i].times,
               wsi_win32_frame_order_log(slots[i].times) ? "written" :
                  "not written",
               slots[i].write ? "written" : "not written");
      }
   }

   if (failures == 0) {
      printf("wsi_win32_present: all checks passed\n");
      return 0;
   }

   printf("wsi_win32_present: %d checks failed\n", failures);
   return 1;
}
