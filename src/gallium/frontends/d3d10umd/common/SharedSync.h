/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * SharedSync.h --
 *    共享表面的跨进程同步。
 *
 *    消费端（例如 IDD 宿主 WUDFHost 拷 IddCx 交出的帧）：运行时与系统在本设备的
 *    上下文上插 GPU 等待（生产者画完才放行），而 ResourceMap 与
 *    UpdateSubresourceUP 是 CPU 访问，不排在上下文上，会绕过这些等待、读到没
 *    画完的帧。所以 CPU 访问跨进程共享的资源（SharedSyncCrossProcess）之前做一次
 *    上下文时间线屏障（pan_wddm_sync.h 的 BARRIER）：在本上下文上排一个软件信号
 *    包，CPU 等它到点。本进程自建、不带共享与呈现位的资源只有本进程的 GPU 工作
 *    写它，不做屏障，映射按资源各自的访问记录判忙（panfrost 的映射路径）：屏障
 *    要等本上下文排进的全部作业，上下文一直有作业在途时 DONOTWAIT 的轮询永远
 *    等不到点。
 *    同步映射（不带 DONOTWAIT）等到点或设备移除为止——d3d10umddi.h 的映射标志
 *    只把 DONOTWAIT 定为不等待。CPU 等待按 100 ms 分段，每段问一次设备，设备
 *    移除后约 0.1 s 回 -ENODEV（pan_wddm_fence.c 的 fence_wait_event），停设备时
 *    不会挂住。带 DONOTWAIT 的映射只等 1 ms，没到点就报"还在画"；没到点的信号包
 *    留着复用（NowaitBarrier），不每次轮询都排新的——上下文一直有作业在途时那样
 *    的包永远轮不到（见下面"复用未到点的信号包"一节）。
 *    CopyResource 与 CopySubresourceRegion 交驱动的 resource_copy_region，排在
 *    上下文时间线上，不做这道屏障。
 *
 *    生产端（dwm）：_Present 调 pfnPresentCb 之前记一行同步诊断（限频），不等待。
 *
 *    下面 d3d10umd_sync 里是纯逻辑（PC 单测 SharedSync_test.cpp，不依赖 D3D /
 *    gallium）；带设备的两个入口在 SharedSync.cpp。
 * 文档：D3D-RES-SHR
 */

#ifndef D3D10UMD_SHARED_SYNC_H
#define D3D10UMD_SHARED_SYNC_H

#include <errno.h>

namespace d3d10umd_sync {

/* 同步映射的屏障等待时长（相对 ns）：不设上限，等到点或设备移除。取 2^63 量级
 * 而不是全 1：panfrost_wddm_context_sync 把相对时长加上当前时刻得到截止时刻，
 * 全 1 会回绕成"已过期"；这个值加上开机以来的纳秒数不回绕，换算成毫秒后被
 * 钳成 INFINITE - 1，等价于无限等待。 */
static const unsigned long long SHARED_SYNC_WAIT_FOREVER_NS = 1ull << 62;

/* 视频格式资源的 CPU 等待上限（ms）。只剩 VideoResource.cpp 与 VideoB10.cpp 用；
 * 共享资源的屏障不再设上限（见上）。 */
static const unsigned SHARED_SYNC_TIMEOUT_MS = 250;

/* 屏障"真的被挡住了"的判据（ms）：没有挡着的等待时，一次屏障 = 一次信号回调
 * + 一次读或一次内核等待往返，约 0.1～0.3 ms [推断]；被挡在 dwm 的渲染后面
 * 要等到它画完（最多约 1.6 ms）。只用于诊断计数。 */
static const double SHARED_SYNC_BLOCKED_MS = 0.5;

/* 跨进程判据用到的 DDI 标志位，写死避免单测要 WDK 头（SharedSync.cpp 用
 * static_assert 与 d3d10umddi.h、UmdPolicy.h 对齐）。KEYEDMUTEX 在 DDI 枚举里
 * 是保留位，11 的建资源入口把它折成 MISC_SHARED，这里仍认它，避免别的入口
 * 原样记下时漏判。 */
static const unsigned SHARED_SYNC_MISC_SHARED = 0x00000002u;            /* D3D10_DDI_RESOURCE_MISC_SHARED */
static const unsigned SHARED_SYNC_MISC_SHARED_KEYEDMUTEX = 0x00000100u; /* 枚举保留位 */
static const unsigned SHARED_SYNC_BIND_PRESENT = 0x00000080u;           /* D3D10_DDI_BIND_PRESENT */

/* 资源是不是跨进程共享的（别的进程打开它、在它上面读写，运行时为此在本设备的
 * 上下文上插 GPU 等待）：
 *   kmt_alloc  Resource::shared：分配是前端经 pfnAllocateCb 自建或打开借来的
 *              KMT 分配。为假（设备分配）时没有可共享的句柄，不是；
 *   opened     打开来的（OpenResource 借来，Resource::hRTResource 为 NULL）：是；
 *   misc_flags 建资源时带 MISC_SHARED 或 MISC_SHARED_KEYEDMUTEX：是；
 *   bind_flags 建资源时带 BIND_PRESENT（交换链缓冲，交给 dwm）：是。带主表面
 *              描述的资源必带这一位 [SDK: um/d3d10umddi.h 的 pPrimaryDesc 注释]，
 *              不另判。
 * 其余（本进程自建、不带上述位，例如视频格式的暂存资源）不是。不能只看
 * kmt_alloc：视频格式资源一律经 pfnAllocateCb 建分配，Resource::shared 恒为真
 * （销毁前要先 flush），并不表示共享。 */
inline bool
SharedSyncCrossProcess(bool kmt_alloc, bool opened, unsigned misc_flags,
                       unsigned bind_flags)
{
   const unsigned share_misc = SHARED_SYNC_MISC_SHARED |
                               SHARED_SYNC_MISC_SHARED_KEYEDMUTEX;

   if (!kmt_alloc)
      return false;
   return opened || (misc_flags & share_misc) != 0 ||
          (bind_flags & SHARED_SYNC_BIND_PRESENT) != 0;
}

/* CPU 访问之前要不要做屏障：硬件档（panfrost 屏；软件档没有上下文时间线）、
 * 设备没丢、不是 UNSYNCHRONIZED（NOOVERWRITE 映射本就不同步）、涉及的资源里
 * 至少一个是跨进程共享的（SharedSyncCrossProcess）。 */
inline bool
SharedSyncNeeded(bool hw, bool lost, bool unsynchronized, bool any_cross_process)
{
   return hw && !lost && !unsynchronized && any_cross_process;
}

/* 诊断：读到 completed 时离 point 还差几个点（已到点、TDR 饱和值、point 0 都返回 0） */
inline unsigned long long
PointsBehind(unsigned long long point, unsigned long long completed)
{
   return completed >= point ? 0ull : point - completed;
}

/* ResourceMap 带 DONOTWAIT 时的屏障等待上限（ns）。屏障 = 排一个
 * 信号包再 CPU 等它到点；上下文空闲时信号包在回调往返内就执行完（开发板不挡着的
 * 屏障 0.02～0.2 ms），所以给 1 ms 的容忍，超过就是"运行时插的 GPU 等待
 * 还没满足"，按忙处理（返回 WASSTILLDRAWING，不阻塞）。 */
static const unsigned long long SHARED_SYNC_NOWAIT_TIMEOUT_NS = 1000000ull;

/* 屏障返回 ret 之后，DONOTWAIT 的调用方要不要报"还在画"：只有 nowait 且超时。 */
inline bool
SharedSyncNowaitBusy(int ret, bool nowait)
{
   return nowait && ret == -ETIMEDOUT;
}

/* ------------------------------------------------------------------------
 * DONOTWAIT 轮询复用未到点的信号包
 *
 * 每次轮询都排一个新信号包的话，包排在上下文此前排进的全部作业之后：上下文一直
 * 有作业在途时（例如每批都在等上一批的线程栈块），1 ms 之内轮不到它，轮询方一直
 * 报"还在画"，而每次轮询又往后排一个包——活锁。
 *
 * 改法：同一个未到点的包一直复用它。包排进队列时就落在"当时在途的那几批"之后，
 * 之后新交的作业排在它后面；等本上下文的时间线栅栏走过排队时的提交点，说明排在
 * 那次包之前的队列项（含运行时 / OS 为共享表面插的 GPU 等待）都已执行，包本身是
 * 纯信号、没有 GPU 作业，随即就到点。此时 DONOTWAIT 的调用方放行，不再排包。
 *
 * 包里记排队时的提交点与读到的完成点：只有"排队时还有在途作业、现在栅栏走过了
 * 排队时的提交点"才算包到点。重排只在一种情形发生——包排了
 * SHARED_SYNC_NOWAIT_REISSUE_NS 还没到点（包没排进去、或栅栏不走）：这时补一个，
 * 同时给包数一个上界，包数不再随轮询次数增长，一个重排窗口最多一个。
 *
 * 状态每台设备一份（State.h 的 Device::nowait）：随设备建立、随设备销毁，不跨
 * 设备共用，归属说明见 SharedSync.cpp。
 * ------------------------------------------------------------------------ */

/* 未到点的包多久没到点就补排一个（ns）。取 32 ms：约两个 60 Hz 帧，比一次
 * 正常的屏障（开发板不挡着 0.02～0.2 ms、被挡在 dwm 后面最多约 1.6 ms）宽两个
 * 数量级，只兜"包丢了 / 栅栏不走"这一档。 */
static const unsigned long long SHARED_SYNC_NOWAIT_REISSUE_NS = 32000000ull;

/* 一台设备（它的上下文）的 DONOTWAIT 排包状态（纯逻辑，单测 SharedSync_test.cpp）。
 * 纯 POD，零值 = 没有未到点的包：作为 Device::nowait 随 CreateDevice 整块清零即初值。 */
struct NowaitBarrier {
   bool pending;                   /* 有一个已排、还没到点的信号包 */
   unsigned long long issue_ns;    /* 排它时的时刻 */
   unsigned long long issue_point;      /* 排它时本上下文的提交点 */
   unsigned long long issue_completed;  /* 排它时读到的完成点 */
   unsigned long long value;            /* 它的屏障值（诊断） */
   unsigned submits;                    /* 排包次数 */
   unsigned reuses;                     /* 复用次数（没排包的轮询） */
   unsigned passed;                     /* 由复用判到点的次数 */
};

/* 轮询时该做什么 */
enum NowaitAction {
   /* 排一个新包并等 SHARED_SYNC_NOWAIT_TIMEOUT_NS：没有未到点的包，或它该重排了 */
   SHARED_SYNC_NOWAIT_ISSUE = 0,
   /* 复用未到点的包：不排包、不访问，按忙返回 */
   SHARED_SYNC_NOWAIT_REUSE,
   /* 未到点的包已被队列走到：可以访问，不排包 */
   SHARED_SYNC_NOWAIT_PASSED,
};

/* 轮询开始：now_ns 是现在，completed 是刚读到的本上下文时间线栅栏值
 * （PANFROST_WDDM_SYNC_QUERY 的 info.completed，不进内核）。 */
inline enum NowaitAction
NowaitPoll(const struct NowaitBarrier *st, unsigned long long now_ns,
           unsigned long long completed)
{
   if (!st->pending)
      return SHARED_SYNC_NOWAIT_ISSUE;

   /* 排队时还有在途作业（完成点落后于提交点），现在栅栏走过了排队时的提交点：
    * 包落在那些作业之后，队列已经走到它 */
   if (st->issue_completed < st->issue_point && completed >= st->issue_point)
      return SHARED_SYNC_NOWAIT_PASSED;

   /* 排了太久还没到点：补一个（包数的上界）。now 早于 issue 时无符号差是极大
    * 值，同样按补排处理 */
   if (now_ns - st->issue_ns >= SHARED_SYNC_NOWAIT_REISSUE_NS)
      return SHARED_SYNC_NOWAIT_ISSUE;

   return SHARED_SYNC_NOWAIT_REUSE;
}

/* 排了一个包：按它的返回码记账。-ETIMEDOUT 记成"未到点，留着复用"；其余
 * （到点、-ENOSYS 没有时间线、别的错）没有要复用的包。 */
inline void
NowaitIssued(struct NowaitBarrier *st, int ret, unsigned long long now_ns,
             unsigned long long submit_point, unsigned long long completed,
             unsigned long long value)
{
   st->submits++;
   if (ret != -ETIMEDOUT) {
      st->pending = false;
      return;
   }

   st->pending = true;
   st->issue_ns = now_ns;
   st->issue_point = submit_point;
   st->issue_completed = completed;
   st->value = value;
}

/* 复用了一次（没排包，按忙返回） */
inline void
NowaitReused(struct NowaitBarrier *st)
{
   st->reuses++;
}

/* 由复用判到点（包已被队列走到，放行） */
inline void
NowaitPassed(struct NowaitBarrier *st)
{
   st->passed++;
   st->pending = false;
}

/* 屏障返回 ret 之后调用方能不能 CPU 访问资源：
 *   0          到点：可以；
 *   -ENOSYS    没有上下文时间线（组丢失、纯软件构建）：没有可等的点，可以；
 *   -ETIMEDOUT 没到点（DONOTWAIT 的 1 ms，或同步映射极不可能的等满）：不可以，
 *              不在等不到点之后照旧读写；
 *   -ENODEV    设备移除：不可以，调用方按设备丢失处理；
 *   其余       屏障本身建不起来（屏障 fence 无法创建等）：没有可等的点，可以，
 *              计入出错数并写行。 */
inline bool
SharedSyncAccessAllowed(int ret)
{
   return ret != -ETIMEDOUT && ret != -ENODEV;
}

/* 屏障 / 等待的累计（限频日志里带全量，抽样之外也看得到超时与出错次数）。每台设备
 * 一份（Device::sync_stats，与 Device::nowait 同生灭、同样由运行时串行）：几个字段
 * 一起更新、日志一起读，做不成逐字段的原子操作。 */
struct SyncStats {
   unsigned n;          /* 调用次数（含失败） */
   unsigned blocked;    /* 成功且等了 >= SHARED_SYNC_BLOCKED_MS */
   unsigned timeouts;   /* -ETIMEDOUT */
   unsigned errors;     /* 其余非 0（-ENOSYS 单列，不算） */
   unsigned nosys;      /* -ENOSYS：没有这条路（组丢失 / 纯软件构建） */
   unsigned reused;     /* DONOTWAIT 复用未到点的包（这一轮没排包） */
   unsigned passed;     /* DONOTWAIT 由复用判到点、就此放行 */
   double max_ms;       /* 成功调用里最长的一次 */
};

inline void
SyncStatsAdd(SyncStats *s, int ret, double ms)
{
   s->n++;
   if (ret == 0) {
      if (ms >= SHARED_SYNC_BLOCKED_MS)
         s->blocked++;
      if (ms > s->max_ms)
         s->max_ms = ms;
   } else if (ret == -ETIMEDOUT) {
      s->timeouts++;
   } else if (ret == -ENOSYS) {
      s->nosys++;
   } else {
      s->errors++;
   }
}

} /* namespace d3d10umd_sync */

struct Device;
struct Resource;

/* 消费端屏障：a / b 是这次 CPU 访问涉及的资源（可为 NULL），任一是跨进程共享的
 * （SharedSyncCrossProcess）就在本设备上下文上做屏障；where 进日志。nowait = true（ResourceMap 带 DONOTWAIT）
 * 时只等 SHARED_SYNC_NOWAIT_TIMEOUT_NS，否则等到点或设备移除。
 * 返回 false = 不能访问（SharedSyncAccessAllowed 为假）：nowait 没到点时调用方
 * 返回 WASSTILLDRAWING；设备移除时本函数已交 CheckDeviceLost 上报，调用方不访问
 * 直接返回。不需要屏障时返回 true。 */
bool
SharedSyncBeforeCpuAccess(Device *device, const Resource *a, const Resource *b,
                          bool unsynchronized, const char *where,
                          bool nowait = false);

/* 生产端：_Present 调 pfnPresentCb 之前记一行诊断（hContext 只进日志），不等待 */
void
PresentSyncBeforePresentCb(Device *device, void *hContext);

#endif /* D3D10UMD_SHARED_SYNC_H */
