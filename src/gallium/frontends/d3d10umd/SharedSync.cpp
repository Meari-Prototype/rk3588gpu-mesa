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
 *    靠 /alternatename 落到下面的空实现（同 runtime_hcontext）——软件
 *    构建里 screen_cookie 恒 NULL，SharedSyncNeeded 已先挡住，走不到这里。
 * 文档：D3D-RES-SHR
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <windows.h>

#include "SharedSync.h"
#include "State.h"
#include "Debug.h"

#include "gallium/drivers/panfrost/pan_wddm_sync.h"
#include "util/os_time.h"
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

extern "C" int
d3d10umd_no_wddm_context_sync(struct pipe_context *pctx,
                              enum panfrost_wddm_sync_op op, uint64_t timeout_ns,
                              struct panfrost_wddm_sync_info *info)
{
   (void)pctx; (void)op; (void)timeout_ns;
   if (info)
      memset(info, 0, sizeof(*info));
   return -ENOSYS;
}
#pragma comment(linker, "/alternatename:panfrost_wddm_context_sync=d3d10umd_no_wddm_context_sync")

/* 每个上下文的 DONOTWAIT 排包状态（NowaitBarrier，判据见 SharedSync.h 的
 * "复用未到点的信号包"）。按 pipe_context 指针存一份：屏障包排在具体上下文的队列
 * 里，状态不能跨上下文共用。定长表，一个进程通常只有一两个设备；表满时占第 0
 * 槽并把它归零——归零之后那台上下文下一轮按"没有未到点的包"排一个新的，只会
 * 多排包，不会把别的上下文的提交点当自己的判到点、误放行。与下面的静态计数器
 * 同款：不加锁（同一个上下文上的 CPU 访问由调用方按运行时规则串行）。 */
struct NowaitSlot {
   struct pipe_context *pipe;
   NowaitBarrier barrier;
};

static const unsigned NOWAIT_SLOTS = 8;
static NowaitSlot nowait_slots[NOWAIT_SLOTS];

static NowaitBarrier *
NowaitStateFor(Device *device)
{
   NowaitSlot *slot = NULL;

   for (unsigned i = 0; i < NOWAIT_SLOTS; ++i) {
      if (nowait_slots[i].pipe == device->pipe)
         return &nowait_slots[i].barrier;
      if (nowait_slots[i].pipe == NULL && slot == NULL)
         slot = &nowait_slots[i];
   }

   if (slot == NULL)
      slot = &nowait_slots[0];

   *slot = NowaitSlot();
   slot->pipe = device->pipe;
   return &slot->barrier;
}

bool
SharedSyncBeforeCpuAccess(Device *device, const Resource *a, const Resource *b,
                          bool unsynchronized, const char *where, bool nowait)
{
   static unsigned log_n = 0;
   static unsigned fail_log = 0;
   static unsigned skip_log = 0;
   static SyncStats st;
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
          d3d10umd_log_slot(&skip_log)) {
         DebugPrintf("SharedSync skip #%u (%s): hAllocation=0x%x MiscFlags=0x%x "
                     "BindFlags=0x%x opened=0: created by this process without "
                     "MISC_SHARED/SHARED_KEYEDMUTEX/BIND_PRESENT, not shared across "
                     "processes; no context barrier, the access waits on this "
                     "resource's own GPU work\n", skip_log, where, own->hAllocation,
                     own->MiscFlags, own->BindFlags);
      }
      return true;
   }

   struct panfrost_wddm_sync_info info;

   /* DONOTWAIT：先看有没有未到点的信号包可以复用（SharedSync.h 的
    * "复用未到点的信号包"）。有就只读一次本上下文的栅栏（QUERY 不进内核、不排
    * 包）：包已被队列走到就放行，没到就按忙返回。每次轮询都排新包的写法在上下文
    * 一直有作业在途时永远轮不到新包，轮询方一直收到"还在画"（活锁）。 */
   NowaitBarrier *nw = nowait ? NowaitStateFor(device) : NULL;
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
            if (d3d10umd_log_slot(&log_n)) {
               DebugPrintf("SharedSync nowait reuse #%u (%s): hAllocation=0x%x "
                           "pending packet reached (value=%llu, ctx point=%llu "
                           "completed=%llu, waited %.3f ms) -> access allowed, "
                           "no new packet | n=%u reused=%u passed=%u\n",
                           log_n, where, r->hAllocation, nw->value,
                           (unsigned long long)q.submit_point,
                           (unsigned long long)q.completed,
                           (double)waited_ns / 1e6, st.n, st.reused, st.passed);
            }
            return true;
         }

         /* 复用：不排包、不访问，按"还在画"返回 */
         NowaitReused(nw);
         st.reused++;
         if (d3d10umd_log_slot(&log_n)) {
            DebugPrintf("SharedSync nowait reuse #%u (%s): hAllocation=0x%x "
                        "pending packet value=%llu issued %llu us ago still not "
                        "reached (ctx point=%llu completed=%llu) -> still "
                        "drawing, no new packet | n=%u reused=%u timeouts=%u\n",
                        log_n, where, r->hAllocation, nw->value,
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
   if (d3d10umd_log_slot(&log_n) || (bad && ++fail_log <= 8)) {
      const Resource *r = a_cross ? a : b;
      DebugPrintf("SharedSync #%u (%s): hAllocation=0x%x MiscFlags=0x%x BindFlags=0x%x "
                  "opened=%d barrier on group=%u "
                  "fence=0x%x value=%llu -> ret=%d wait=%.3f ms "
                  "(ctx vm point=%llu completed=%llu) | n=%u blocked(>=%.1fms)=%u "
                  "timeouts=%u reused=%u passed=%u errors=%u nosys=%u max=%.3f ms\n",
                  log_n, where, r->hAllocation, r->MiscFlags, r->BindFlags,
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

   /* RK_UMD_PRESENT_TRACE=1 时每帧写一行：submit_point 是本设备最后一次渲染
    * 提交在本上下文时间线上的点，拿来与内核日志 "ddi: submit fence … (group <g>,
    * #<n>)" 的逐上下文提交计数对照，把"第几帧交出"对到"哪一次内核提交"。缺省
    * 只在抽样帧查一次（零开销路径：不是抽样帧直接返回）。 */
   if (every < 0) {
      every = debug_get_bool_option("RK_UMD_PRESENT_TRACE", false) ? 1 : 0;
   }
   if (every) {
      ++log_n;
   } else if (!d3d10umd_log_slot(&log_n)) {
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
               log_n, hContext, info.group, info.fence_handle,
               (unsigned long long)info.submit_point,
               (unsigned long long)info.completed,
               PointsBehind(info.submit_point, info.completed), qpc_us, ret,
               bad ? " (query failed)" : "");

   if (ret == -ENODEV) {
      CheckDeviceLost(device, "PresentSync query", false);
   }
}
