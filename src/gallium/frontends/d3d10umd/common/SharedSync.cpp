/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * SharedSync.cpp --
 *    共享表面跨进程同步的带设备入口（总说明见 SharedSync.h）。
 *
 *    panfrost 侧的口是 panfrost_wddm_context_sync（pan_wddm_sync.h）。只在
 *    panfrost 构建里有；纯软件构建（panfrost 没编入，本前端静态库照样链进 DLL）
 *    落到 PanfrostStubs.c 的空实现（同 runtime_hcontext）——软件
 *    构建里 screen_cookie 恒 NULL，SharedSyncNeeded 已先挡住，走不到这里。
 * 文档：D3D-RES-SHR
 */

#include <errno.h>
#include <stdio.h>

#include <windows.h>

#include "SharedSync.h"
#include "State.h"
#include "Debug.h"

#include "gallium/drivers/panfrost/pan_wddm_sync.h"
#include "util/os_time.h"
#include "util/u_atomic.h"
#include "util/u_debug.h"

using namespace d3d10umd_sync;

/* SharedSync.h 写死的位值与 WDK 头、UmdPolicy.h 对齐 [SDK: um/d3d10umddi.h 的
 * D3D10_DDI_RESOURCE_MISC_SHARED、D3D10_DDI_BIND_PRESENT；KEYEDMUTEX 是枚举保留位] */
static_assert(SHARED_SYNC_MISC_SHARED == (unsigned)D3D10_DDI_RESOURCE_MISC_SHARED &&
              SHARED_SYNC_MISC_SHARED == d3d10umd_policy::DDI_MISC_SHARED,
              "SHARED_SYNC_MISC_SHARED");
static_assert(SHARED_SYNC_MISC_SHARED_KEYEDMUTEX ==
                 d3d10umd_policy::DDI_MISC_SHARED_KEYEDMUTEX,
              "SHARED_SYNC_MISC_SHARED_KEYEDMUTEX");
static_assert(SHARED_SYNC_BIND_PRESENT == (unsigned)D3D10_DDI_BIND_PRESENT &&
              SHARED_SYNC_BIND_PRESENT == d3d10umd_policy::DDI_BIND_PRESENT,
              "SHARED_SYNC_BIND_PRESENT");

/* 资源是否跨进程共享（判据见 SharedSync.h）。打开来的资源 hRTResource 为 NULL，
 * 自建的非空（State.h 的 Resource 注释）。 */
static bool
ResourceCrossProcess(const Resource *r)
{
   return r && SharedSyncCrossProcess(r->shared, r->hRTResource == NULL,
                                      r->MiscFlags, r->BindFlags);
}

/* 状态的归属：
 *   - DONOTWAIT 排包状态（NowaitBarrier，判据见 SharedSync.h 的"复用未到点的信号包"）
 *     与屏障累计（SyncStats）是设备的成员（State.h 的 Device::nowait、
 *     Device::sync_stats）。屏障包排在本设备上下文的队列里，状态随设备一起建立
 *     （CreateDevice 把设备私有区整块清零，零值即"没有未到点的包、累计全 0"）、随
 *     设备一起消失：不与别的设备共用或抢占，新设备即使分到已销毁设备的同一块内存
 *     或同一个 pipe_context 地址，也从清零的状态开始，不继承旧的未到点的包。
 *     不加锁：同一设备上的 CPU 访问由运行时串行（自由线程时立即上下文的入口都在
 *     设备锁里，DeviceLock.h）。
 *   - 跨设备共享的只有各入口里的限频计数器（函数内 static）：多台设备可能在不同
 *     线程上同时进同一个入口，一律原子自增（LogSlotAtomic），只用于诊断。 */

/* 限频采样口的原子版：口径同 Debug.h 的 d3d10umd_log_slot（UmdDeny.h 的
 * SampleHit），只把计数器的 ++ 换成原子自增。*n 回本次的序号（写进日志行，
 * 不再回读共享的计数器），返回这一次要不要写行。 */
static bool
LogSlotAtomic(unsigned *counter, unsigned *n)
{
   *n = p_atomic_inc_return(counter);
   return d3d10umd_policy::SampleHit(*n, d3d10umd_log_verbose() != 0);
}

bool
SharedSyncBeforeCpuAccess(Device *device, const Resource *a, const Resource *b,
                          bool unsynchronized, const char *where, bool nowait)
{
   static unsigned log_n = 0;
   static unsigned fail_log = 0;
   static unsigned skip_log = 0;
   SyncStats &st = device->sync_stats;
   unsigned seq;   /* 本次在限频计数器上的序号（LogSlotAtomic） */
   const bool hw = device->screen_cookie != NULL;
   const bool lost = device->DeviceLost != FALSE;
   const bool a_cross = ResourceCrossProcess(a);
   const bool b_cross = ResourceCrossProcess(b);

   if (!SharedSyncNeeded(hw, lost, unsynchronized, a_cross || b_cross)) {
      /* 有 KMT 分配、但不是跨进程共享的资源（例如本进程自建的视频格式暂存资源）
       * 不做屏障，限频记一行对象与判据字段：开发板据此确认这次 CPU 访问没有排
       * 上下文屏障、为什么没有排。 */
      const Resource *own = (a && a->shared && !a_cross) ? a
                          : (b && b->shared && !b_cross) ? b : NULL;
      if (own && SharedSyncNeeded(hw, lost, unsynchronized, true) &&
          LogSlotAtomic(&skip_log, &seq)) {
         DebugPrintf("SharedSync skip #%u (%s): hAllocation=0x%x MiscFlags=0x%x "
                     "BindFlags=0x%x opened=0: created by this process without "
                     "MISC_SHARED/SHARED_KEYEDMUTEX/BIND_PRESENT, not shared across "
                     "processes; no context barrier, the access waits on this "
                     "resource's own GPU work\n", seq, where, own->hAllocation,
                     own->MiscFlags, own->BindFlags);
      }
      return true;
   }

   struct panfrost_wddm_sync_info info;

   /* DONOTWAIT：先看有没有未到点的信号包可以复用（SharedSync.h 的
    * "复用未到点的信号包"）。有就只读一次本上下文的栅栏（QUERY 不进内核、不排
    * 包）：包已被队列走到就放行，没到就按忙返回。每次轮询都排新包的写法在上下文
    * 一直有作业在途时永远轮不到新包，轮询方一直收到"还在画"（活锁）。 */
   NowaitBarrier *nw = nowait ? &device->nowait : NULL;
   if (nw != NULL) {
      struct panfrost_wddm_sync_info q;
      const unsigned long long now_ns = os_time_get_nano();
      const int qret = panfrost_wddm_context_sync(device->pipe,
                                                  PANFROST_WDDM_SYNC_QUERY, 0, &q);
      const NowaitAction action =
         qret == 0 ? NowaitPoll(nw, now_ns, q.completed)
                   : SHARED_SYNC_NOWAIT_ISSUE;

      if (action != SHARED_SYNC_NOWAIT_ISSUE) {
         const Resource *r = a_cross ? a : b;
         const unsigned long long waited_ns =
            now_ns > nw->issue_ns ? now_ns - nw->issue_ns : 0;

         if (action == SHARED_SYNC_NOWAIT_PASSED) {
            /* 排队时在途的那几批已经走完：包本身是纯信号，随即到点。放行，不排包 */
            NowaitPassed(nw);
            st.passed++;
            SyncStatsAdd(&st, 0, (double)waited_ns / 1e6);
            if (LogSlotAtomic(&log_n, &seq)) {
               DebugPrintf("SharedSync nowait reuse #%u (%s): hAllocation=0x%x "
                           "pending packet reached (value=%llu, ctx point=%llu "
                           "completed=%llu, waited %.3f ms) -> access allowed, "
                           "no new packet | n=%u reused=%u passed=%u\n",
                           seq, where, r->hAllocation, nw->value,
                           (unsigned long long)q.submit_point,
                           (unsigned long long)q.completed,
                           (double)waited_ns / 1e6, st.n, st.reused, st.passed);
            }
            return true;
         }

         /* 复用：不排包、不访问，按"还在画"返回 */
         NowaitReused(nw);
         st.reused++;
         if (LogSlotAtomic(&log_n, &seq)) {
            DebugPrintf("SharedSync nowait reuse #%u (%s): hAllocation=0x%x "
                        "pending packet value=%llu issued %llu us ago still not "
                        "reached (ctx point=%llu completed=%llu) -> still "
                        "drawing, no new packet | n=%u reused=%u timeouts=%u\n",
                        seq, where, r->hAllocation, nw->value,
                        waited_ns / 1000ull,
                        (unsigned long long)q.submit_point,
                        (unsigned long long)q.completed, st.n, st.reused,
                        st.timeouts);
         }
         return false;
      }
   }

   const unsigned long long issue_ns = nw != NULL ? os_time_get_nano() : 0ull;
   int ret = panfrost_wddm_context_sync(device->pipe, PANFROST_WDDM_SYNC_BARRIER,
                                        nowait ? SHARED_SYNC_NOWAIT_TIMEOUT_NS
                                               : SHARED_SYNC_WAIT_FOREVER_NS,
                                        &info);
   if (nw != NULL) {
      NowaitIssued(nw, ret, issue_ns, info.submit_point, info.completed,
                   info.barrier_value);
   }
   double ms = (double)info.wait_ns / 1e6;

   SyncStatsAdd(&st, ret, ms);

   /* 抽样行（限频）+ 出错 / 超时的前 8 条（之后的看抽样行里的累计）。
    * DONOTWAIT 下的超时是预期结果（应用轮询），只算进累计、不算"出错行" */
   bool busy = SharedSyncNowaitBusy(ret, nowait);
   bool bad = ret != 0 && ret != -ENOSYS && !busy;
   const bool sampled = LogSlotAtomic(&log_n, &seq);
   if (sampled || (bad && p_atomic_inc_return(&fail_log) <= 8)) {
      const Resource *r = a_cross ? a : b;
      DebugPrintf("SharedSync #%u (%s): hAllocation=0x%x MiscFlags=0x%x BindFlags=0x%x "
                  "opened=%d barrier on group=%u "
                  "fence=0x%x value=%llu -> ret=%d wait=%.3f ms "
                  "(ctx vm point=%llu completed=%llu) | n=%u blocked(>=%.1fms)=%u "
                  "timeouts=%u reused=%u passed=%u errors=%u nosys=%u max=%.3f ms\n",
                  seq, where, r->hAllocation, r->MiscFlags, r->BindFlags,
                  r->hRTResource == NULL ? 1 : 0, info.group,
                  info.fence_handle, (unsigned long long)info.barrier_value, ret,
                  ms, (unsigned long long)info.submit_point,
                  (unsigned long long)info.completed, st.n,
                  SHARED_SYNC_BLOCKED_MS, st.blocked, st.timeouts, st.reused,
                  st.passed, st.errors, st.nosys, st.max_ms);
   }

   /* 设备移除：交检查点上报（只报一次），调用方不访问。DONOTWAIT 下没立即到点 =
    * 资源还在被 GPU 用，调用方返回 WASSTILLDRAWING。其余失败没有可等的点，仍然访问
    * 并已计入出错数。 */
   if (ret == -ENODEV) {
      CheckDeviceLost(device, "SharedSync barrier", true);
   }
   return SharedSyncAccessAllowed(ret);
}

void
PresentSyncBeforePresentCb(Device *device, void *hContext)
{
   static unsigned log_n = 0;
   static int every = -1;
   unsigned seq;

   /* RK_UMD_PRESENT_TRACE=1 时每帧写一行：submit_point 是本设备最后一次渲染
    * 提交在本上下文时间线上的点，拿来与内核日志 "ddi: submit fence … (group <g>,
    * #<n>)" 的逐上下文提交计数对照，把"第几帧交出"对到"哪一次内核提交"。缺省
    * 只在抽样帧查一次（零开销路径：不是抽样帧直接返回）。两个 static 由各设备的
    * 交帧入口共用（可能在不同线程上）：开关第一次读环境变量后原子写回（几个线程
    * 同时读到 -1 时各自算出同一个值），计数器原子自增。 */
   int trace = p_atomic_read(&every);
   if (trace < 0) {
      trace = debug_get_bool_option("RK_UMD_PRESENT_TRACE", false) ? 1 : 0;
      p_atomic_set(&every, trace);
   }
   if (trace) {
      seq = p_atomic_inc_return(&log_n);
   } else if (!LogSlotAtomic(&log_n, &seq)) {
      return;
   }

   struct panfrost_wddm_sync_info info;
   const int ret = panfrost_wddm_context_sync(device->pipe, PANFROST_WDDM_SYNC_QUERY, 0,
                                              &info);
   const bool bad = ret != 0 && ret != -ENOSYS;
   /* behind = 交帧这一刻本设备最后一次渲染提交还差几个点没完成，通常 >= 1
    * （pfnPresentCb 不等 GPU，帧异步交出）。生产端不插任何等待：交出后的同步由
    * 运行时排在消费端上下文上。qpc_us = 写这一行时的 QueryPerformanceCounter
    * 换成微秒，与内核日志、应用的帧时刻同一时基，用来对表。 */
   LARGE_INTEGER qpc, freq;
   QueryPerformanceCounter(&qpc);
   QueryPerformanceFrequency(&freq);
   const unsigned long long ticks = (unsigned long long)qpc.QuadPart;
   const unsigned long long hz = freq.QuadPart > 0 ? (unsigned long long)freq.QuadPart : 1;
   const unsigned long long qpc_us = ticks / hz * 1000000ull + ticks % hz * 1000000ull / hz;
   DebugPrintf("PresentSync #%u: hContext=%p group=%u vm fence=0x%x "
               "submit_point=%llu completed=%llu behind=%llu qpc_us=%llu ret=%d%s\n",
               seq, hContext, info.group, info.fence_handle,
               (unsigned long long)info.submit_point,
               (unsigned long long)info.completed,
               PointsBehind(info.submit_point, info.completed), qpc_us, ret,
               bad ? " (query failed)" : "");

   if (ret == -ENODEV) {
      CheckDeviceLost(device, "PresentSync query", false);
   }
}
