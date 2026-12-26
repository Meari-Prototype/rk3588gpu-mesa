/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-WSI-PWAIT

#ifndef WSI_COMMON_WIN32_PWAIT_H
#define WSI_COMMON_WIN32_PWAIT_H

#include <stdbool.h>
#include <stdint.h>

#include <vulkan/vulkan_core.h>

/* Win32 交换链的呈现标识与呈现等待的纯判定：呈现环、延迟记账与限速、等待一
 * 轮的判定、截止时刻与一轮等待的时长。
 *
 * 建成的合成链都带帧延迟等待对象，由这里的延迟记账限住排队深度，与是否启用
 * 呈现等待无关：带这个标志的链 Present1 不限速，每帧在取即时上下文的锁之前
 * 限流，Present1 在锁里只做一次不阻塞的入列。只有等待对象建不出、建链退回不
 * 带标志的合成链不限流，仍由 DXGI 隐式限速（见 wsi_win32_comp_pacing_for）。
 *
 * 一帧完成的依据有三种来源，建链时定下、之后不再变：
 *
 *   LATENCY      启用呈现等待、带帧延迟等待对象的合成链。等待对象每次置位对应
 *                一次成功的 Present1，所以“置位次数”就是离开 DXGI 队列的帧数。
 *   FRAME_STATS  启用呈现等待的独占链。IDXGISwapChain::GetFrameStatistics 的
 *                PresentCount 到达这一帧的 GetLastPresentCount 时算完成。独占
 *                链不能用帧延迟等待对象（DXGI 的这个标志在独占全屏下不支持），
 *                最小化或被盖住时 PresentCount 会停住，由后面的窗口状态判定。
 *                没开呈现等待的合成链，以及建链退回不带标志的合成链，也记这个
 *                来源；前者不登记完成，来源只影响等待入口在这种链上的判定。
 *   IMMEDIATE    软件路线。GDI 呈现返回即上屏，不再有等待的一轮。
 *
 * 链内的键是 32 位的呈现计数（或 PresentCount），会回绕；呈现标识是 64 位，
 * 只增不减。这里的函数只读入参与静态常量，不读全局状态、不建设备、不要窗口，
 * C 与 C++ 都可以包含。主机单测直接传入开发板读数与 SDK 的取值。
 */

/* 等不到任何进展时按完成处理的上限：2 s。
 *
 * 取值依据：开发板的读数里，窗口可见、最小化、被盖住、扩展屏上四种情形每次
 * 呈现之后等帧延迟等待对象都没有超时，等待时间在 15 ms 上下；规范把呈现与
 * 上屏的时间关系留给实现（vkWaitForPresent2KHR 写 "The timing relationship
 * ... is implementation-dependent"），所以这一条只防挂住，不按正常时长判。 */
#define WSI_WIN32_PWAIT_STALL_NS (2ull * 1000 * 1000 * 1000)

/* 一轮等待的上限毫秒数：100 ms。
 * 等待线程按这个节奏重新判定截止时刻、窗口状态与停滞；同时它是单取者规则里
 * 条件变量与等待句柄的轮询间隔。 */
#define WSI_WIN32_PWAIT_SLICE_MAX_MS 100

/* 呈现环的容量：16 项。
 * 读数里不等待地呈现 100 次时中途最多积压 38 次置位没有取，限速之下未完成的
 * 帧不超过最大延迟 3，环不会满；16 与 DXVK 对 SetMaximumFrameLatency 的上限
 * 16 相同（d3d11_swapchain.cpp 第 599～604 行）。满时丢最旧的一项，不丢新项。 */
#define WSI_WIN32_PWAIT_RING_CAP 16

/* 最大延迟的上限：3。
 * 不带等待对象标志的链用设备缺省的最大帧延迟 3，取 3 使排队深度保持不变；
 * 缓冲数少于 3 时取缓冲数，缓冲数为 0 时取 1（0 会让限速永远放不出帧）。 */
#define WSI_WIN32_PWAIT_MAX_LATENCY 3

/* “不限时”的截止时刻。判定的比较是 now >= deadline，UINT64_MAX 只在时刻本身
 * 也走到那里时才判为到达，实际不会发生。 */
#define WSI_WIN32_PWAIT_NO_DEADLINE UINT64_MAX

/* done 是否到达 want。两个计数都是 32 位、都会回绕，比较按差值的有符号符号
 * 判：差值在 [-2^31, 2^31-1] 内是有意义的，超出这个范围的差值只能来自相差
 * 太远的值，按回绕后的先后判仍然正确。 */
static inline bool
wsi_win32_pwait_key_reached(uint32_t done, uint32_t want)
{
   return (int32_t)(done - want) >= 0;
}

/* 呈现环的一项：呈现标识、链内的键、入列时刻、是否仍有效。 */
struct wsi_win32_pwait_entry {
   uint64_t id;
   uint32_t key;
   uint64_t pushed_ns;
   bool valid;
};

/* 呈现环：把等待方要等的呈现标识映射到链内的键。
 *
 * entries 是环，head 指向最旧的一项，count 是有效项数。环满时丢最旧的一项，
 * 其标识记进 dropped_upto（取最大）：被挤掉的项一定比环里的项先完成，所以只
 * 要退回了环里的任何一项，被挤掉的项也必然已经完成，调用方把 dropped_upto
 * 一并算进已完成的标识即可。标识 0 表示没有标识，不入列。 */
struct wsi_win32_pwait_ring {
   struct wsi_win32_pwait_entry entries[WSI_WIN32_PWAIT_RING_CAP];
   uint32_t head;
   uint32_t count;
   uint64_t dropped_upto;
};

static inline void
wsi_win32_pwait_ring_init(struct wsi_win32_pwait_ring *ring)
{
   for (uint32_t i = 0; i < WSI_WIN32_PWAIT_RING_CAP; i++)
      ring->entries[i].valid = false;

   ring->head = 0;
   ring->count = 0;
   ring->dropped_upto = 0;
}

static inline void
wsi_win32_pwait_ring_push(struct wsi_win32_pwait_ring *ring, uint64_t id,
                          uint32_t key, uint64_t now_ns)
{
   struct wsi_win32_pwait_entry *entry;

   /* 0 表示没有标识：不入列，等待方也不会等它 */
   if (id == 0)
      return;

   if (ring->count == WSI_WIN32_PWAIT_RING_CAP) {
      const struct wsi_win32_pwait_entry *oldest = &ring->entries[ring->head];

      if (oldest->id > ring->dropped_upto)
         ring->dropped_upto = oldest->id;

      ring->entries[ring->head].valid = false;
      ring->head = (ring->head + 1) % WSI_WIN32_PWAIT_RING_CAP;
      ring->count--;
   }

   entry = &ring->entries[(ring->head + ring->count) % WSI_WIN32_PWAIT_RING_CAP];
   entry->id = id;
   entry->key = key;
   entry->pushed_ns = now_ns;
   entry->valid = true;
   ring->count++;
}

/* 退回 ring 里键已经到达 done_key 的项，返回其中最大的呈现标识；没有退回任何
 * 项时为 0。
 *
 * 项按键的先后入列，所以到达的项都在最旧的一侧，从 head 起连续弹出即可。退回
 * 至少一项时，被环挤掉的项也都完成了：把 dropped_upto 并入返回值并清掉它。
 * 一项也没退回时 dropped_upto 原样留着，等下一次有进展再并入。 */
static inline uint64_t
wsi_win32_pwait_ring_retire(struct wsi_win32_pwait_ring *ring, uint32_t done_key)
{
   uint64_t completed = 0;

   while (ring->count > 0) {
      const struct wsi_win32_pwait_entry *entry = &ring->entries[ring->head];

      if (!entry->valid ||
          !wsi_win32_pwait_key_reached(done_key, entry->key))
         break;

      if (entry->id > completed)
         completed = entry->id;

      ring->entries[ring->head].valid = false;
      ring->head = (ring->head + 1) % WSI_WIN32_PWAIT_RING_CAP;
      ring->count--;
   }

   if (completed != 0) {
      if (ring->dropped_upto > completed)
         completed = ring->dropped_upto;
      ring->dropped_upto = 0;
   }

   return completed;
}

/* 环里最新一项的键（已入列的最大键）。环为空时返回 0：没有可退回的项。 */
static inline uint32_t
wsi_win32_pwait_ring_newest_key(const struct wsi_win32_pwait_ring *ring)
{
   if (ring->count == 0)
      return 0;

   return ring->entries[(ring->head + ring->count - 1) %
                        WSI_WIN32_PWAIT_RING_CAP].key;
}

/* FRAME_STATS 来源一次统计推进的退回键。
 *
 * 同步间隔 1 的链上，帧统计的 PresentCount（上屏的图像数）与 GetLastPresentCount
 * （Present 调用次数）一一对应，按键退回即按上屏退回。FIFO_LATEST_READY 的链用
 * 间隔 0，DXGI 在有更新的帧排队时丢弃这一帧，被丢弃的 Present 仍计入
 * GetLastPresentCount，却不计入 PresentCount，两个计数从此相差被丢弃的帧数。
 * 被丢弃的帧在其后的帧上屏时已算完成（规范写每个垂直同步把连续已就绪的请求
 * 出队、显示最后一个、其余丢弃 [参考: ext-src/vulkan-docs/chapters/VK_KHR_surface/wsi.adoc]），
 * 所以统计推进一次就退回当时已入列的全部项：退回键取已入列的最大键。 */
static inline uint32_t
wsi_win32_pwait_stats_retire_key(uint32_t stats_count, uint32_t pushed_key,
                                 bool latest_ready)
{
   return latest_ready ? pushed_key : stats_count;
}

/* 延迟记账：presented 是 Present1 之前加一的呈现计数，retired 是取到的置位
 * 次数，两者相减是未完成的帧数。spurious 记录没有未完成帧时取到的置位（迟到
 * 的置位、以及停滞放行之后到达的置位）；n 是同时允许未完成的帧数。 */
struct wsi_win32_latency {
   uint32_t n;
   uint32_t presented;
   uint32_t retired;
   uint32_t spurious;
};

/* 未完成的帧数。两个计数都是 32 位，相减按无符号回绕，与逐次加一的差相同。 */
static inline uint32_t
wsi_win32_latency_outstanding(const struct wsi_win32_latency *latency)
{
   return latency->presented - latency->retired;
}

/* 现在能不能再呈现一帧：未完成的帧少于最大延迟。 */
static inline bool
wsi_win32_latency_can_present(const struct wsi_win32_latency *latency)
{
   return wsi_win32_latency_outstanding(latency) < latency->n;
}

/* 登记一次 Present1，返回这一帧的键（新的 presented）。Present1 失败时调用方
 * 用 unpresent 退回，键就作废、不再入列。 */
static inline uint32_t
wsi_win32_latency_present(struct wsi_win32_latency *latency)
{
   latency->presented++;
   return latency->presented;
}

/* 登记一次置位：有未完成帧时 retired 加一，否则记一次多余置位。 */
static inline void
wsi_win32_latency_signal(struct wsi_win32_latency *latency)
{
   if (wsi_win32_latency_outstanding(latency) > 0)
      latency->retired++;
   else
      latency->spurious++;
}

/* 停滞放行：把 retired 推到 presented，返回放弃的帧数。之后到达的置位按多余
 * 置位处理，不再让未完成数变成负数。 */
static inline uint32_t
wsi_win32_latency_resync(struct wsi_win32_latency *latency)
{
   const uint32_t lost = wsi_win32_latency_outstanding(latency);

   latency->retired = latency->presented;
   return lost;
}

/* 退回一次 Present1（Present1 失败时）：有未完成帧时 presented 减一，否则不
 * 变。退回之后下一次呈现拿到同一个键。 */
static inline void
wsi_win32_latency_unpresent(struct wsi_win32_latency *latency)
{
   if (wsi_win32_latency_outstanding(latency) > 0)
      latency->presented--;
}

/* 按缓冲数取最大延迟：MIN2(buffer_count, 3)，为 0 时取 1。 */
static inline uint32_t
wsi_win32_latency_for_buffers(uint32_t buffer_count)
{
   uint32_t n = buffer_count < WSI_WIN32_PWAIT_MAX_LATENCY ?
                buffer_count : WSI_WIN32_PWAIT_MAX_LATENCY;

   return n == 0 ? 1 : n;
}

/* 等待一轮时是否判停滞：有未完成的帧，且距最近一次进展已满 2 s。
 *
 * last_progress_ns 由调用方维护，取“最近一次置位或 PresentCount 前进”与“未完
 * 成数由 0 变为非 0”两者的较晚一个，所以刚入列的帧不会立即判停滞。 */
static inline bool
wsi_win32_pwait_stalled(uint64_t now_ns, uint64_t last_progress_ns,
                        uint32_t outstanding)
{
   return outstanding > 0 &&
          now_ns - last_progress_ns >= WSI_WIN32_PWAIT_STALL_NS;
}

/* 一帧完成的来源，建链时定下。 */
enum wsi_win32_pwait_source {
   WSI_WIN32_PWAIT_SOURCE_LATENCY,
   WSI_WIN32_PWAIT_SOURCE_FRAME_STATS,
   WSI_WIN32_PWAIT_SOURCE_IMMEDIATE,
};

/* 合成交换链建成之后的两项取值，建链时定下、之后不再变：
 *   throttle  带帧延迟等待对象：每帧在取即时上下文的锁之前由
 *             wsi_win32_latency_throttle 限住排队深度，Present1 在锁里只做一次
 *             不阻塞的入列；
 *   source    一帧完成的来源：启用呈现等待且带等待对象为 LATENCY，否则
 *             FRAME_STATS（没开呈现等待的链不登记完成，来源只影响等待入口在这种
 *             链上的判定，与改前相同）。
 * waitable_ok 为真表示带标志建链、取 IDXGISwapChain2、设最大延迟、取句柄四步都
 * 成功。 */
struct wsi_win32_comp_pacing {
   bool throttle;
   enum wsi_win32_pwait_source source;
};

static inline struct wsi_win32_comp_pacing
wsi_win32_comp_pacing_for(bool present_wait, bool waitable_ok)
{
   struct wsi_win32_comp_pacing pacing;

   pacing.throttle = waitable_ok;
   pacing.source = present_wait && waitable_ok ?
                   WSI_WIN32_PWAIT_SOURCE_LATENCY :
                   WSI_WIN32_PWAIT_SOURCE_FRAME_STATS;

   return pacing;
}

/* 窗口状态。窗口最小化或被完全遮住时客户区为空，独占链的 PresentCount 停住；
 * 合成链带等待对象时照样置位，所以两者只在 FRAME_STATS 来源上区别对待。 */
enum wsi_win32_pwait_window {
   WSI_WIN32_PWAIT_WINDOW_NORMAL,
   WSI_WIN32_PWAIT_WINDOW_MINIMIZED_OR_EMPTY,
   WSI_WIN32_PWAIT_WINDOW_DESTROYED,
};

/* 一轮判定的结论，供调用方决定日志行：NONE 继续等；DONE 目标已完成；OCCLUDED
 * 独占链窗口不可见、等同被替代；STALLED 停滞放行（要写一行带计数的日志）；
 * TIMEOUT 到达截止时刻；CHAIN_ERROR 链状态码原样返回；SURFACE_LOST 窗口已销毁。 */
enum wsi_win32_pwait_reason {
   WSI_WIN32_PWAIT_REASON_NONE,
   WSI_WIN32_PWAIT_REASON_DONE,
   WSI_WIN32_PWAIT_REASON_OCCLUDED,
   WSI_WIN32_PWAIT_REASON_STALLED,
   WSI_WIN32_PWAIT_REASON_TIMEOUT,
   WSI_WIN32_PWAIT_REASON_CHAIN_ERROR,
   WSI_WIN32_PWAIT_REASON_SURFACE_LOST,
};

/* 一轮判定的结果：返回给应用的 VkResult 与结论。 */
struct wsi_win32_pwait_step {
   VkResult result;
   enum wsi_win32_pwait_reason reason;
};

static inline struct wsi_win32_pwait_step
wsi_win32_pwait_step_make(VkResult result,
                          enum wsi_win32_pwait_reason reason)
{
   struct wsi_win32_pwait_step step;

   step.result = result;
   step.reason = reason;

   return step;
}

/* 等待一轮的判定，按下面的次序取第一个命中：
 *
 *   1. 链状态是设备丢失、表面丢失、链过期、主机或设备内存不足：原值返回。
 *   2. completed_id >= target_id：成功。
 *   3. 窗口已销毁：VK_ERROR_SURFACE_LOST_KHR。
 *   4. 目标尚未入列（target_id > last_pushed_id）：截止未到则继续等，到了超时。
 *   5. 来源是 FRAME_STATS、窗口最小化或客户区为空、目标已入列：成功（独占链
 *      最小化之后不会再上屏，等同被替代）。LATENCY 不走这一条：最小化时帧延迟
 *      等待对象照样置位。
 *   6. 停滞且目标已入列：成功，原因 STALLED。这一条不看 Vulkan 时间线，等待方
 *      已先在呈现完成的信号量上等过。
 *   7. 截止已到：VK_TIMEOUT。
 *   8. 其它：继续等。
 *
 * 链状态码由调用方把 DXGI 的返回值翻译成 VkResult 之后传入；没有错误时传
 * VK_SUCCESS。软件路线（IMMEDIATE）呈现返回即完成，调用点不进入这一轮判定，
 * 但仍按同一套窗口与截止规则给出结果，便于等待入口统一处理。 */
static inline struct wsi_win32_pwait_step
wsi_win32_pwait_judge(uint64_t target_id, uint64_t completed_id,
                      uint64_t last_pushed_id,
                      enum wsi_win32_pwait_source source, bool stalled,
                      uint64_t now_ns, uint64_t deadline_ns,
                      enum wsi_win32_pwait_window window,
                      VkResult chain_status)
{
   switch (chain_status) {
   case VK_ERROR_DEVICE_LOST:
   case VK_ERROR_SURFACE_LOST_KHR:
   case VK_ERROR_OUT_OF_DATE_KHR:
   case VK_ERROR_OUT_OF_HOST_MEMORY:
   case VK_ERROR_OUT_OF_DEVICE_MEMORY:
      return wsi_win32_pwait_step_make(chain_status,
                                       WSI_WIN32_PWAIT_REASON_CHAIN_ERROR);
   default:
      break;
   }

   /* 目标已完成就先报成功：窗口此后销毁或链此后过期不影响这一帧 */
   if (completed_id >= target_id)
      return wsi_win32_pwait_step_make(VK_SUCCESS,
                                       WSI_WIN32_PWAIT_REASON_DONE);

   /* 窗口已销毁时不会再有置位，也不会再入列新的帧 */
   if (window == WSI_WIN32_PWAIT_WINDOW_DESTROYED)
      return wsi_win32_pwait_step_make(VK_ERROR_SURFACE_LOST_KHR,
                                       WSI_WIN32_PWAIT_REASON_SURFACE_LOST);

   /* 目标还没入列：没有键可以等，只能按截止时刻决定继续等还是超时 */
   if (target_id > last_pushed_id) {
      if (now_ns >= deadline_ns)
         return wsi_win32_pwait_step_make(VK_TIMEOUT,
                                          WSI_WIN32_PWAIT_REASON_TIMEOUT);

      return wsi_win32_pwait_step_make(VK_SUCCESS,
                                       WSI_WIN32_PWAIT_REASON_NONE);
   }

   /* 独占链在窗口不可见时不再上屏，PresentCount 停住：把已入列的帧按完成
    * 处理。合成链的等待对象在同样情形下照样置位，不适用这一条。 */
   if (source == WSI_WIN32_PWAIT_SOURCE_FRAME_STATS &&
       window == WSI_WIN32_PWAIT_WINDOW_MINIMIZED_OR_EMPTY)
      return wsi_win32_pwait_step_make(VK_SUCCESS,
                                       WSI_WIN32_PWAIT_REASON_OCCLUDED);

   /* 2 s 没有任何进展：按完成处理，避免等待永不返回 */
   if (stalled)
      return wsi_win32_pwait_step_make(VK_SUCCESS,
                                       WSI_WIN32_PWAIT_REASON_STALLED);

   if (now_ns >= deadline_ns)
      return wsi_win32_pwait_step_make(VK_TIMEOUT,
                                       WSI_WIN32_PWAIT_REASON_TIMEOUT);

   return wsi_win32_pwait_step_make(VK_SUCCESS, WSI_WIN32_PWAIT_REASON_NONE);
}

/* GetFrameStatistics 的返回值 → 本轮怎么算。
 *
 * DXGI_ERROR_FRAME_STATISTICS_DISJOINT（0x887A000B）在第一次调用与换显示模式
 * 时出现，开发板实测第一次调用就是这个值；它不算失败，只让本轮没有新计数。
 * 其它失败记一次 source_failed 供日志。S_OK 与其它成功值都有计数。 */
enum wsi_win32_pwait_stats {
   WSI_WIN32_PWAIT_STATS_COUNT,
   WSI_WIN32_PWAIT_STATS_DISJOINT,
   WSI_WIN32_PWAIT_STATS_FAILED,
};

static inline enum wsi_win32_pwait_stats
wsi_win32_pwait_stats_status(int32_t stats_hr)
{
   if (stats_hr >= 0)
      return WSI_WIN32_PWAIT_STATS_COUNT;

   if (stats_hr == (int32_t)0x887A000B) /* DXGI_ERROR_FRAME_STATISTICS_DISJOINT */
      return WSI_WIN32_PWAIT_STATS_DISJOINT;

   return WSI_WIN32_PWAIT_STATS_FAILED;
}

/* 应用的超时（纳秒）加到当前时刻，得到截止时刻。
 *
 * 和不大于 INT64_MAX 才算有效；超过或溢出时为“不限时”。理由：时刻以 64 位
 * 纳秒计，和有符号 64 位能表示的最大值之后的部分没有意义，等待方也等不到；
 * DXVK 的呈现线程以 UINT64_MAX 作超时调用等待入口，这一情形必须不溢出。 */
static inline uint64_t
wsi_win32_pwait_deadline(uint64_t now_ns, uint64_t timeout_ns)
{
   const uint64_t max_signed = (uint64_t)0x7fffffffffffffffull;

   if (now_ns > max_signed || timeout_ns > max_signed - now_ns)
      return WSI_WIN32_PWAIT_NO_DEADLINE;

   return now_ns + timeout_ns;
}

/* 一轮等待等多少毫秒：剩余为 0 时返回 0（不再等），否则向上取整到毫秒，上限
 * 100 ms。先取整再比较上限，避免“剩余加 999999”在剩余接近 UINT64_MAX 时溢出。 */
static inline uint32_t
wsi_win32_pwait_slice_ms(uint64_t remaining_ns)
{
   uint64_t ms;

   if (remaining_ns == 0)
      return 0;

   ms = remaining_ns / 1000000ull;
   if (remaining_ns % 1000000ull != 0)
      ms++;

   if (ms > WSI_WIN32_PWAIT_SLICE_MAX_MS)
      return WSI_WIN32_PWAIT_SLICE_MAX_MS;

   return (uint32_t)ms;
}

/* 在没有开启呈现等待的链上调用等待入口时，这一次按 wsi_win32_pwait_judge 会怎样
 * 结束。只用于原因行的措辞，判定本身不变。这种链的呈现路径不登记完成，也不把
 * 标识入列，completed 与 last_pushed 恒为 0：
 *   IMMEDIATE    present_id 为 0：completed >= target，立即返回 VK_SUCCESS；
 *   NO_DEADLINE  截止时刻是“不限时”（timeout 为 UINT64_MAX 一类）：目标永不入列，
 *                只在窗口销毁或链出错时返回；
 *   DEADLINE     其余：到截止时刻返回 VK_TIMEOUT。 */
enum wsi_win32_pwait_off {
   WSI_WIN32_PWAIT_OFF_IMMEDIATE = 0,
   WSI_WIN32_PWAIT_OFF_NO_DEADLINE,
   WSI_WIN32_PWAIT_OFF_DEADLINE,
};

static inline enum wsi_win32_pwait_off
wsi_win32_pwait_off_outcome(uint64_t present_id, uint64_t deadline_ns)
{
   if (present_id == 0)
      return WSI_WIN32_PWAIT_OFF_IMMEDIATE;
   if (deadline_ns == WSI_WIN32_PWAIT_NO_DEADLINE)
      return WSI_WIN32_PWAIT_OFF_NO_DEADLINE;
   return WSI_WIN32_PWAIT_OFF_DEADLINE;
}

/* 原因行里这一次结局的英文说明（程序输出用英文）。 */
static inline const char *
wsi_win32_pwait_off_text(enum wsi_win32_pwait_off outcome)
{
   switch (outcome) {
   case WSI_WIN32_PWAIT_OFF_IMMEDIATE:
      return "present id 0 counts as complete, the wait returns VK_SUCCESS at once";
   case WSI_WIN32_PWAIT_OFF_NO_DEADLINE:
      return "the timeout sets no deadline, the wait returns only when the "
             "window is destroyed or the swapchain fails";
   case WSI_WIN32_PWAIT_OFF_DEADLINE:
   default:
      return "the wait returns VK_TIMEOUT at its deadline";
   }
}

/* 每条链按这个次数规则写原因行：第 1、10 次与此后每 100 次，其余只计数。 */
static inline bool
wsi_win32_pwait_note_due(uint32_t n)
{
   return n == 1 || n == 10 || (n % 100) == 0;
}

#endif /* WSI_COMMON_WIN32_PWAIT_H */
