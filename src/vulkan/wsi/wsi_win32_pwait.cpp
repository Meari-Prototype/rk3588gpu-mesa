/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-WSI-PWAIT

/* rk3588gpu-win：从 wsi_common_win32.cpp 拆出来的呈现等待部分：链的窗口句柄与
 * 窗口状态、呈现等待的日志、DwmFlush 让出、帧统计、帧延迟等待对象的记账与限流
 * （wsi_win32_latency_throttle），以及 vkWaitForPresentKHR 的 Win32 实现
 * （wsi_win32_wait_for_present）。纯判定在 wsi_common_win32_pwait.h。
 *
 * 由 wsi_common_win32.cpp 的建链（挂 wait_for_present）与 DXGI 呈现、
 * wsi_win32_d3d11.cpp 的合成链建立与每帧呈现调用；wsi_win32_fse.cpp 的日志、建
 * 独占链与独占入口取这里的窗口句柄。跨文件的声明在 wsi_common_win32_private.h。 */

#include "wsi_common_win32_private.h"

/* 呈现等待的日志与两种让出方式。停滞、限速放行、多余置位、建链退回不带标志、
 * 取初始置位、等句柄失败、取统计失败各写一行，每帧都经过的路径不写日志。计数
 * 写法与 Win32 WSI 各文件的其它日志相同（第 1 次写全，第 10 次与 100 的倍数次再写一行带
 * 次数）。字符串用英文：经 ssh 传回的中文会乱码。
 *
 * 窗口状态按现在持有的窗口句柄判：建链中途 chain->wnd 还没设（图像建立时才设），
 * 那时取表面的句柄。 */
HWND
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

void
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

/* 带帧延迟等待对象的链（latency_throttle）的限速：带这个标志时 Present1 不再
 * 隐式等待，排队深度由这里限住。在等完上一次拷贝之后、取后备缓冲之前调用，以便
 * Present1 不在即时上下文的锁里阻塞；不持 ctx->mutex 与 acquire_mutex。
 *
 * 满了就取一轮置位；2 s 没有任何进展时把 retired 推到 presented
 * 并写一行，呈现线程不会永久停住。链状态已是错误时立即返回。 */
VkResult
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
VkResult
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
