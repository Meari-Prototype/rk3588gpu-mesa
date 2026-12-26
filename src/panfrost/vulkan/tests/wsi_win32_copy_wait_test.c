/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * WSI 硬件呈现等 D3D11 拷贝完成的判定的主机单测，两条路各一组。
 *
 * wsi_win32_copy_wait_judge 与 wsi_win32_copy_wait_sleep_us（事件查询轮询一路，
 * 建不出栅栏时的退路）、wsi_win32_copy_wait_fence_judge 与
 * wsi_win32_copy_wait_fence_slice_ms（栅栏事件一路，改法之后正常走的一路）都是
 * static inline 的纯函数（声明在 wsi_common_win32_rules.h，经 wsi_common.h 包含），
 * 主机上不需要 D3D11 设备与窗口。
 * 轮询一路逐项传入：
 *
 *   GetData 的返回值：S_OK、S_FALSE、设备移除类的四个 DXGI 错误码、
 *   E_INVALIDARG，以及一个未定义的正值。
 *   GetDeviceRemovedReason 的返回值：S_OK、DXGI_ERROR_DEVICE_REMOVED、
 *   DXGI_ERROR_DEVICE_HUNG、DXGI_ERROR_DEVICE_RESET、
 *   DXGI_ERROR_DRIVER_INTERNAL_ERROR、DXGI_ERROR_INVALID_CALL，以及一个未定义的
 *   负值。
 *   已等待的时间：开发板实测的一次 1080p 拷贝平均 1.129 ms、最大 5.95 ms；
 *   开发板实测的一次计算派发 565 ms（vision_transformer 最大的单个派发）与
 *   约 2 s（读提示词时的矩阵乘派发，2.023 s 时系统进入超时恢复）；
 *   以及应用给的截止时刻之前、恰好到达与之后。
 *
 * 栅栏事件一路逐项传入：GetCompletedValue 到没到这一次拷贝的值、
 * WaitForSingleObject 的三个返回值（等到了、等满了这一轮、等待本身失败）、同一批
 * GetDeviceRemovedReason 返回值与时刻，以及每轮内核等待的时长（剩余时间向上取整、
 * 最少 1 ms、上限 100 ms、到点不等）。
 *
 * 取值取 Win32 SDK 的 winerror.h。
 */
// 文档：VK-WSI-PWAIT

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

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

#define HR_S_OK                             ((int32_t)0x00000000)
#define HR_S_FALSE                          ((int32_t)0x00000001)
#define HR_DXGI_ERROR_DEVICE_REMOVED        ((int32_t)0x887A0005)
#define HR_DXGI_ERROR_DEVICE_HUNG           ((int32_t)0x887A0006)
#define HR_DXGI_ERROR_DEVICE_RESET          ((int32_t)0x887A0007)
#define HR_DXGI_ERROR_DRIVER_INTERNAL_ERROR ((int32_t)0x887A0020)
#define HR_DXGI_ERROR_INVALID_CALL          ((int32_t)0x887A0001)
#define HR_E_INVALIDARG                     ((int32_t)0x80070057)

#define MS(x) ((uint64_t)(x) * 1000ull * 1000ull)
#define US(x) ((uint64_t)(x) * 1000ull)
#define NO_DEADLINE 0xffffffffffffffffull

/* 等待起点取一个较大的值，模拟 os_time_get_nano 的实际读数 */
#define START_NS (MS(123456789))

static const char *
action_name(enum wsi_win32_copy_wait_action a)
{
   switch (a) {
   case WSI_WIN32_COPY_WAIT_DONE:         return "DONE";
   case WSI_WIN32_COPY_WAIT_POLL:         return "POLL";
   case WSI_WIN32_COPY_WAIT_TIMEOUT:      return "TIMEOUT";
   case WSI_WIN32_COPY_WAIT_DEVICE_LOST:  return "DEVICE_LOST";
   case WSI_WIN32_COPY_WAIT_QUERY_FAILED: return "QUERY_FAILED";
   default:                               return "?";
   }
}

struct judge_case {
   const char *name;
   int32_t getdata_hr;
   int32_t removed_hr;
   uint64_t elapsed_ns;
   uint64_t deadline_ns; /* 相对 START_NS；NO_DEADLINE 表示不限时 */
   enum wsi_win32_copy_wait_action expected;
};

static void
check_judge(const struct judge_case *c)
{
   const uint64_t deadline = c->deadline_ns == NO_DEADLINE
                                ? NO_DEADLINE
                                : START_NS + c->deadline_ns;
   const enum wsi_win32_copy_wait_action a =
      wsi_win32_copy_wait_judge(c->getdata_hr, c->removed_hr,
                                START_NS + c->elapsed_ns, deadline);

   CHECK(a == c->expected, "%s: got %s, expected %s", c->name, action_name(a),
         action_name(c->expected));
}

/* 栅栏事件一路：一次内核等待之后怎么算。算完成的只有 GetCompletedValue 到了这次
 * 拷贝的值，其余输入与 wsi_win32_copy_wait_judge 同一口径。 */
struct fence_case {
   const char *name;
   bool reached;
   uint32_t wait_status;
   int32_t removed_hr;
   uint64_t elapsed_ns;
   uint64_t deadline_ns; /* 相对 START_NS；NO_DEADLINE 表示不限时 */
   enum wsi_win32_copy_wait_action expected;
};

static void
check_fence(const struct fence_case *c)
{
   const uint64_t deadline = c->deadline_ns == NO_DEADLINE
                                ? NO_DEADLINE
                                : START_NS + c->deadline_ns;
   const enum wsi_win32_copy_wait_action a =
      wsi_win32_copy_wait_fence_judge(c->reached, c->wait_status,
                                      c->removed_hr, START_NS + c->elapsed_ns,
                                      deadline);

   CHECK(a == c->expected, "%s: got %s, expected %s", c->name, action_name(a),
         action_name(c->expected));
}

int
main(void)
{
   static const struct judge_case cases[] = {
      /* ---- 拷贝已完成：不看其余输入 */
      { "S_OK at 1.129 ms (board average copy)", HR_S_OK, HR_S_OK,
        US(1129), NO_DEADLINE, WSI_WIN32_COPY_WAIT_DONE },
      { "S_OK at 5.95 ms (board max copy)", HR_S_OK, HR_S_OK,
        US(5950), NO_DEADLINE, WSI_WIN32_COPY_WAIT_DONE },
      { "S_OK after the deadline", HR_S_OK, HR_S_OK,
        MS(10), MS(1), WSI_WIN32_COPY_WAIT_DONE },
      { "S_OK while the device reports removed", HR_S_OK,
        HR_DXGI_ERROR_DEVICE_REMOVED, MS(3), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_DONE },

      /* ---- 还没完成、设备正常：排队等 GPU 是正常情形，不限时就一直等 */
      { "S_FALSE at 1.129 ms", HR_S_FALSE, HR_S_OK,
        US(1129), NO_DEADLINE, WSI_WIN32_COPY_WAIT_POLL },
      { "S_FALSE at 100 ms + 1 ns (old limit)", HR_S_FALSE, HR_S_OK,
        MS(100) + 1, NO_DEADLINE, WSI_WIN32_COPY_WAIT_POLL },
      { "S_FALSE at 565 ms (board compute dispatch)", HR_S_FALSE, HR_S_OK,
        MS(565), NO_DEADLINE, WSI_WIN32_COPY_WAIT_POLL },
      { "S_FALSE at 2.023 s (board long dispatch)", HR_S_FALSE, HR_S_OK,
        MS(2023), NO_DEADLINE, WSI_WIN32_COPY_WAIT_POLL },
      { "S_FALSE at 60 s", HR_S_FALSE, HR_S_OK,
        MS(60000), NO_DEADLINE, WSI_WIN32_COPY_WAIT_POLL },
      { "undefined positive GetData result", (int32_t)0x00000002, HR_S_OK,
        MS(565), NO_DEADLINE, WSI_WIN32_COPY_WAIT_POLL },

      /* ---- 应用给的截止时刻（vkAcquireNextImageKHR 的 timeout） */
      { "S_FALSE before the deadline", HR_S_FALSE, HR_S_OK,
        MS(565), MS(1000), WSI_WIN32_COPY_WAIT_POLL },
      { "S_FALSE exactly at the deadline", HR_S_FALSE, HR_S_OK,
        MS(1000), MS(1000), WSI_WIN32_COPY_WAIT_TIMEOUT },
      { "S_FALSE after the deadline", HR_S_FALSE, HR_S_OK,
        MS(2023), MS(1000), WSI_WIN32_COPY_WAIT_TIMEOUT },
      { "S_FALSE with timeout 0", HR_S_FALSE, HR_S_OK,
        0, 0, WSI_WIN32_COPY_WAIT_TIMEOUT },

      /* ---- 设备已移除：按真实信号判丢失，不看等了多久 */
      { "removed: DEVICE_REMOVED at 1 ms", HR_S_FALSE,
        HR_DXGI_ERROR_DEVICE_REMOVED, MS(1), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_DEVICE_LOST },
      { "removed: DEVICE_HUNG at 2.023 s", HR_S_FALSE,
        HR_DXGI_ERROR_DEVICE_HUNG, MS(2023), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_DEVICE_LOST },
      { "removed: DEVICE_RESET", HR_S_FALSE, HR_DXGI_ERROR_DEVICE_RESET,
        MS(5), NO_DEADLINE, WSI_WIN32_COPY_WAIT_DEVICE_LOST },
      { "removed: DRIVER_INTERNAL_ERROR", HR_S_FALSE,
        HR_DXGI_ERROR_DRIVER_INTERNAL_ERROR, MS(5), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_DEVICE_LOST },
      { "removed: DXGI_ERROR_INVALID_CALL", HR_S_FALSE,
        HR_DXGI_ERROR_INVALID_CALL, MS(5), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_DEVICE_LOST },
      { "removed: undefined negative reason", HR_S_FALSE,
        (int32_t)0x80004005, MS(5), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_DEVICE_LOST },
      { "removed beats the deadline", HR_S_FALSE,
        HR_DXGI_ERROR_DEVICE_REMOVED, MS(2000), MS(1000),
        WSI_WIN32_COPY_WAIT_DEVICE_LOST },

      /* ---- GetData 自己返回设备移除类错误：同样判丢失 */
      { "GetData DEVICE_REMOVED", HR_DXGI_ERROR_DEVICE_REMOVED, HR_S_OK,
        MS(1), NO_DEADLINE, WSI_WIN32_COPY_WAIT_DEVICE_LOST },
      { "GetData DEVICE_HUNG", HR_DXGI_ERROR_DEVICE_HUNG, HR_S_OK,
        MS(1), NO_DEADLINE, WSI_WIN32_COPY_WAIT_DEVICE_LOST },
      { "GetData DEVICE_RESET", HR_DXGI_ERROR_DEVICE_RESET, HR_S_OK,
        MS(1), NO_DEADLINE, WSI_WIN32_COPY_WAIT_DEVICE_LOST },
      { "GetData DRIVER_INTERNAL_ERROR", HR_DXGI_ERROR_DRIVER_INTERNAL_ERROR,
        HR_S_OK, MS(1), NO_DEADLINE, WSI_WIN32_COPY_WAIT_DEVICE_LOST },

      /* ---- 查询本身失败、设备正常：只丢这一道保护，按完成处理 */
      { "GetData E_INVALIDARG", HR_E_INVALIDARG, HR_S_OK,
        MS(1), NO_DEADLINE, WSI_WIN32_COPY_WAIT_QUERY_FAILED },
      { "GetData E_INVALIDARG while removed", HR_E_INVALIDARG,
        HR_DXGI_ERROR_DEVICE_REMOVED, MS(1), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_DEVICE_LOST },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
      check_judge(&cases[i]);

   /* ---- 等待间隔：开发板拷贝平均 1.129 ms，2 ms 以内每 250 微秒查一次；之后（拷贝
    * 在等 dwm 放开后备缓冲，开发板取图像平均等 14.3 ms，或排在别的上下文后面）每
    * 500 微秒查一次。任何时刻都不返回 0：不空转 */
   CHECK(wsi_win32_copy_wait_sleep_us(0) == 250, "sleep at 0 ms");
   CHECK(wsi_win32_copy_wait_sleep_us(US(1129)) == 250, "sleep at 1.129 ms");
   CHECK(wsi_win32_copy_wait_sleep_us(MS(2) - 1) == 250, "sleep below 2 ms");
   CHECK(wsi_win32_copy_wait_sleep_us(MS(2)) == 500, "sleep at 2 ms");
   CHECK(wsi_win32_copy_wait_sleep_us(US(5950)) == 500, "sleep at 5.95 ms");
   CHECK(wsi_win32_copy_wait_sleep_us(US(14275)) == 500, "sleep at 14.275 ms");
   CHECK(wsi_win32_copy_wait_sleep_us(MS(565)) == 500, "sleep at 565 ms");
   CHECK(wsi_win32_copy_wait_sleep_us(MS(2023)) == 500, "sleep at 2.023 s");

   /* ---- 栅栏事件一路的判定：完成值到了才算完成，被事件叫醒之后仍以完成值为准；
    * 设备移除优先于等待失败，等待失败只丢这一道保护，截止时刻到了判超时 */
   static const struct fence_case fence_cases[] = {
      /* ---- 完成值到了：不看其余输入 */
      { "reached at 1.129 ms (board average copy)", true,
        WSI_WIN32_COPY_WAIT_WAIT_OBJECT_0, HR_S_OK, US(1129), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_DONE },
      { "reached after a 14.3 ms round (board acquire wait)", true,
        WSI_WIN32_COPY_WAIT_WAIT_OBJECT_0, HR_S_OK, US(14275), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_DONE },
      { "reached with the wait having timed out", true,
        WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT, HR_S_OK, MS(100), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_DONE },
      { "reached after the deadline", true,
        WSI_WIN32_COPY_WAIT_WAIT_OBJECT_0, HR_S_OK, MS(10), MS(1),
        WSI_WIN32_COPY_WAIT_DONE },
      { "reached while the device is removed", true,
        WSI_WIN32_COPY_WAIT_WAIT_OBJECT_0, HR_DXGI_ERROR_DEVICE_REMOVED, MS(1),
        NO_DEADLINE, WSI_WIN32_COPY_WAIT_DONE },

      /* ---- 这一轮等满了、完成值还没到：设备正常就不判丢失，继续等 */
      { "one 100 ms round, still pending", false,
        WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT, HR_S_OK, MS(100), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_POLL },
      { "565 ms compute dispatch still running", false,
        WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT, HR_S_OK, MS(565), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_POLL },
      { "2.023 s dispatch, the device is not removed", false,
        WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT, HR_S_OK, MS(2023), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_POLL },
      { "60 s, still no removal", false, WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT,
        HR_S_OK, MS(60000), NO_DEADLINE, WSI_WIN32_COPY_WAIT_POLL },

      /* ---- 应用给的截止时刻：之前、恰好到达、之后 */
      { "deadline not reached", false, WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT,
        HR_S_OK, MS(565), MS(1000), WSI_WIN32_COPY_WAIT_POLL },
      { "deadline just reached", false, WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT,
        HR_S_OK, MS(1000), MS(1000), WSI_WIN32_COPY_WAIT_TIMEOUT },
      { "deadline passed", false, WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT, HR_S_OK,
        MS(2023), MS(1000), WSI_WIN32_COPY_WAIT_TIMEOUT },

      /* ---- 设备已移除：优先于等待失败，返回设备丢失 */
      { "removed with the wait timeout", false,
        WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT, HR_DXGI_ERROR_DEVICE_REMOVED,
        MS(1), NO_DEADLINE, WSI_WIN32_COPY_WAIT_DEVICE_LOST },
      { "removed with the wait failed", false,
        WSI_WIN32_COPY_WAIT_WAIT_FAILED, HR_DXGI_ERROR_DEVICE_HUNG, MS(1),
        NO_DEADLINE, WSI_WIN32_COPY_WAIT_DEVICE_LOST },
      { "removed with an undefined failing code", false,
        WSI_WIN32_COPY_WAIT_WAIT_TIMEOUT, ((int32_t)0x80004005), MS(1),
        NO_DEADLINE, WSI_WIN32_COPY_WAIT_DEVICE_LOST },

      /* ---- 等待本身失败、设备正常：与 GetData 失败一样只丢这一道保护 */
      { "wait failed, the device is fine", false,
        WSI_WIN32_COPY_WAIT_WAIT_FAILED, HR_S_OK, MS(1), NO_DEADLINE,
        WSI_WIN32_COPY_WAIT_QUERY_FAILED },
      { "wait failed after the deadline", false,
        WSI_WIN32_COPY_WAIT_WAIT_FAILED, HR_S_OK, MS(10), MS(1),
        WSI_WIN32_COPY_WAIT_QUERY_FAILED },
   };

   for (unsigned i = 0; i < sizeof(fence_cases) / sizeof(fence_cases[0]); i++)
      check_fence(&fence_cases[i]);

   /* ---- 一次内核等待等多久：不超过 100 ms，最少 1 ms；不限时、剩余超过上限时都
    * 按上限；到点了返回 0（不再等）。开发板取图像平均等 14.3 ms，所以 14.3 ms 的
    * 剩余是一轮，565 ms 剩下的是三轮加 65 ms。 */
   CHECK(wsi_win32_copy_wait_fence_slice_ms(START_NS, NO_DEADLINE) == 100,
         "unlimited waits cap at 100 ms");
   CHECK(wsi_win32_copy_wait_fence_slice_ms(START_NS, START_NS + US(14275)) == 15,
         "14.275 ms left rounds up to 15 ms");
   CHECK(wsi_win32_copy_wait_fence_slice_ms(START_NS, START_NS + US(1129)) == 2,
         "1.129 ms left rounds up to 2 ms");
   CHECK(wsi_win32_copy_wait_fence_slice_ms(START_NS, START_NS + 1) == 1,
         "1 ns left still waits 1 ms");
   CHECK(wsi_win32_copy_wait_fence_slice_ms(START_NS, START_NS + MS(100)) == 100,
         "exactly 100 ms left is one whole round");
   CHECK(wsi_win32_copy_wait_fence_slice_ms(START_NS, START_NS + MS(100) + 1) == 100,
         "100 ms and 1 ns left caps at 100 ms");
   CHECK(wsi_win32_copy_wait_fence_slice_ms(START_NS, START_NS + MS(565)) == 100,
         "565 ms left waits one round");
   CHECK(wsi_win32_copy_wait_fence_slice_ms(START_NS, START_NS) == 0,
         "no time left does not wait");
   CHECK(wsi_win32_copy_wait_fence_slice_ms(START_NS, START_NS - 1) == 0,
         "past the deadline does not wait");

   if (failures == 0) {
      printf("wsi_win32_copy_wait: all checks passed\n");
      return 0;
   }

   printf("wsi_win32_copy_wait: %d checks failed\n", failures);
   return 1;
}
