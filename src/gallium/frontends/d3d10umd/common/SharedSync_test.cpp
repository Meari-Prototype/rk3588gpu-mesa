/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * SharedSync_test.cpp --
 *    SharedSync.h 纯逻辑的 PC 单测（同步映射的等待时长、能不能访问、
 *    要不要屏障、跨进程共享的判据、限频、累计、差几个点、开发板读数的回放，以及两台设备
 *    各持一份 DONOTWAIT 排包状态时互不影响）。屏障本身（排信号包 + CPU 等）的单测在
 *    lib/kmod 的 pan_wddm_kmod_paging_test.c（11b，假回调传输）；带设备的入口
 *    要 panfrost 上下文和运行时，留给上板。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同
 *    RotateIdentity_test.cpp，原因见那里的注释）。
 * 文档：D3D-RES-SHR
 */

#include "SharedSync.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_sync;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 10. 两台设备各持一份 NowaitBarrier（State.h 的 Device::nowait）交替轮询，互不影响。
 *
 *     改前所有设备共用 SharedSync.cpp 里进程级的 8 槽表：表满之后新设备都挤在第 0
 *     槽，两台设备在不同线程上也可能同时抢到同一个空槽，这两种情形下 A、B 写的是
 *     同一份 NowaitBarrier。这里按"A 排包 → B 排包 → A 查询 → B 查询"走一遍，两台
 *     设备的提交点与完成点各不相同：
 *       A 的上下文：排包时提交点 100、完成点 96；查询时完成点 97（还没走到 100）；
 *       B 的上下文：排包时提交点 10、完成点 6；查询时完成点 10（走到了）。
 *     每设备一份（10a）：A 判复用（还在画），B 判到点（放行），各自的 pending 与计数
 *     只随自己的调用变化。共用一份（10b，改前表满或抢槽的样子）：A 拿自己的完成点
 *     97 去比 B 的提交点 10，误判到点，在包没到点时放行跨进程共享资源的 CPU 访问，
 *     还清掉了 B 的 pending，B 只能重排一个包。10c 是地址复用：旧设备留下未到点的
 *     包，新设备的状态按 CreateDevice 整块清零，从"没有未到点的包"开始。10d 是两台
 *     设备的累计（Device::sync_stats）各记各的。 */
static void
TestNowaitTwoDevicesIndependent(void)
{
   const int not_reached = -ETIMEDOUT;   /* 1 ms 内没到点：包留着复用 */

   /* 10a. 每设备一份 */
   {
      NowaitBarrier dev_a = {}, dev_b = {};

      CHECK(NowaitPoll(&dev_a, 1000000ull, 96) == SHARED_SYNC_NOWAIT_ISSUE);
      NowaitIssued(&dev_a, not_reached, 1000000ull, 100, 96, 7);
      CHECK(NowaitPoll(&dev_b, 2000000ull, 6) == SHARED_SYNC_NOWAIT_ISSUE);
      NowaitIssued(&dev_b, not_reached, 2000000ull, 10, 6, 3);

      /* B 排包不改 A 的包 */
      CHECK(dev_a.pending && dev_a.issue_ns == 1000000ull && dev_a.issue_point == 100 &&
            dev_a.issue_completed == 96 && dev_a.value == 7);

      CHECK(NowaitPoll(&dev_a, 3000000ull, 97) == SHARED_SYNC_NOWAIT_REUSE);
      NowaitReused(&dev_a);
      CHECK(NowaitPoll(&dev_b, 4000000ull, 10) == SHARED_SYNC_NOWAIT_PASSED);
      NowaitPassed(&dev_b);

      CHECK(dev_a.pending && dev_a.issue_point == 100 && dev_a.submits == 1 &&
            dev_a.reuses == 1 && dev_a.passed == 0);
      CHECK(!dev_b.pending && dev_b.issue_point == 10 && dev_b.submits == 1 &&
            dev_b.reuses == 0 && dev_b.passed == 1);

      /* A 的上下文走到 100 才放行；B 已没有未到点的包，下一轮排新包 */
      CHECK(NowaitPoll(&dev_a, 5000000ull, 99) == SHARED_SYNC_NOWAIT_REUSE);
      CHECK(NowaitPoll(&dev_a, 6000000ull, 100) == SHARED_SYNC_NOWAIT_PASSED);
      CHECK(NowaitPoll(&dev_b, 6000000ull, 10) == SHARED_SYNC_NOWAIT_ISSUE);
   }

   /* 10b. 共用一份（改前表满 / 抢槽）：同一串调用得出错的结论 */
   {
      NowaitBarrier shared = {};
      NowaitBarrier *dev_a = &shared, *dev_b = &shared;

      NowaitIssued(dev_a, not_reached, 1000000ull, 100, 96, 7);
      NowaitIssued(dev_b, not_reached, 2000000ull, 10, 6, 3);
      /* A 的包没到点（完成点 97 < 100），却按 B 的提交点判成到点 */
      CHECK(NowaitPoll(dev_a, 3000000ull, 97) == SHARED_SYNC_NOWAIT_PASSED);
      NowaitPassed(dev_a);
      /* B 的包其实已到点，pending 却被 A 清掉了，只能再排一个 */
      CHECK(NowaitPoll(dev_b, 4000000ull, 10) == SHARED_SYNC_NOWAIT_ISSUE);
   }

   /* 10c. 地址复用：同一块设备私有区上，旧设备留下一个未到点的包；新设备
    *      CreateDevice 时 memset(pDevice, 0, sizeof *pDevice)，状态从零开始 */
   {
      NowaitBarrier st = {};
      NowaitIssued(&st, not_reached, 1000000ull, 100, 96, 7);
      NowaitReused(&st);
      CHECK(st.pending);
      memset(&st, 0, sizeof st);
      CHECK(!st.pending && st.submits == 0 && st.reuses == 0 && st.passed == 0);
      CHECK(NowaitPoll(&st, 2000000ull, 100) == SHARED_SYNC_NOWAIT_ISSUE);
   }

   /* 10d. 两台设备的累计各记各的 */
   {
      SyncStats st_a, st_b;
      memset(&st_a, 0, sizeof st_a);
      memset(&st_b, 0, sizeof st_b);
      SyncStatsAdd(&st_a, -ETIMEDOUT, 1.0);
      SyncStatsAdd(&st_b, 0, 0.75);
      CHECK(st_a.n == 1 && st_a.timeouts == 1 && st_a.blocked == 0 && st_a.max_ms == 0.0);
      CHECK(st_b.n == 1 && st_b.timeouts == 0 && st_b.blocked == 1 && st_b.max_ms == 0.75);
   }
}

int
main(void)
{
   /* 1. 同步映射的等待时长：加上开机以来的纳秒数（取 100 年的量级）不回绕，
    *    DONOTWAIT 的 1 ms 远小于它 */
   CHECK(SHARED_SYNC_WAIT_FOREVER_NS + 100ull * 365 * 24 * 3600 * 1000000000ull >
         SHARED_SYNC_WAIT_FOREVER_NS);
   CHECK(SHARED_SYNC_NOWAIT_TIMEOUT_NS < SHARED_SYNC_WAIT_FOREVER_NS);

   /* 2. 要不要屏障：只有"硬件档 + 没丢 + 同步访问 + 有跨进程共享的资源"才做 */
   for (unsigned m = 0; m < 16; ++m) {
      bool hw = m & 1, lost = m & 2, unsync = m & 4, shared = m & 8;
      CHECK(SharedSyncNeeded(hw, lost, unsync, shared) ==
            (hw && !lost && !unsync && shared));
   }

   /* 3. DONOTWAIT：只有 nowait 且屏障超时才报"还在画"；其余失败 / 成功都放行；
    *    限频采样口已移到 UmdPolicy.h（SampleHit，单测在 UmdPolicy_test.cpp） */
   CHECK(SharedSyncNowaitBusy(-ETIMEDOUT, true));
   CHECK(!SharedSyncNowaitBusy(-ETIMEDOUT, false));   /* 同步映射的超时另由 SharedSyncAccessAllowed 拒 */
   CHECK(!SharedSyncNowaitBusy(0, true));
   CHECK(!SharedSyncNowaitBusy(-ENOSYS, true));
   CHECK(!SharedSyncNowaitBusy(-ENODEV, true));
   CHECK(!SharedSyncNowaitBusy(-ENOMEM, true));
   CHECK(!SharedSyncNowaitBusy(-1, true));
   CHECK(SHARED_SYNC_NOWAIT_TIMEOUT_NS > 0 &&
         SHARED_SYNC_NOWAIT_TIMEOUT_NS < SHARED_SYNC_TIMEOUT_MS * 1000000ull);

   /* 3b. 能不能访问：到点与没有时间线可以；没到点（含同步映射）与设备移除不可以，
    *     不在等不到点之后照旧读写；屏障建不起来时没有可等的点，可以 */
   CHECK(SharedSyncAccessAllowed(0));
   CHECK(SharedSyncAccessAllowed(-ENOSYS));
   CHECK(!SharedSyncAccessAllowed(-ETIMEDOUT));
   CHECK(!SharedSyncAccessAllowed(-ENODEV));
   CHECK(SharedSyncAccessAllowed(-ENOMEM));
   CHECK(SharedSyncAccessAllowed(-1));

   /* 4. 累计：成功按耗时分"挡住 / 没挡住"并记最大；超时、-ENOSYS、其它错误分开 */
   {
      SyncStats s = {};
      SyncStatsAdd(&s, 0, 0.1);
      SyncStatsAdd(&s, 0, SHARED_SYNC_BLOCKED_MS);   /* 恰好到判据 = 挡住 */
      SyncStatsAdd(&s, 0, 1.6);
      SyncStatsAdd(&s, -ETIMEDOUT, 250.0);           /* 超时不计入 max */
      SyncStatsAdd(&s, -ENOSYS, 0.0);
      SyncStatsAdd(&s, -ENODEV, 0.0);
      SyncStatsAdd(&s, -1, 0.0);
      CHECK(s.n == 7);
      CHECK(s.blocked == 2);
      CHECK(s.timeouts == 1);
      CHECK(s.nosys == 1);
      CHECK(s.errors == 2);
      CHECK(s.max_ms == 1.6);
   }

   /* 5. 差几个点：已到点 / 超过 / TDR 饱和 / 从未提交都是 0 */
   CHECK(PointsBehind(0, 0) == 0);
   CHECK(PointsBehind(10, 9) == 1);
   CHECK(PointsBehind(10, 10) == 0);
   CHECK(PointsBehind(10, 11) == 0);
   CHECK(PointsBehind(10, ~0ull) == 0);
   CHECK(PointsBehind(10, 0) == 10);

   /* 6. 视频格式资源的等待上限低于 disp 帧通道会话超时 1000 ms */
   CHECK(SHARED_SYNC_TIMEOUT_MS < 1000);

   /* 7. 跨进程共享的判据（SharedSyncCrossProcess）：只有 KMT 分配、且是打开来的
    *    或建时带 MISC_SHARED / MISC_SHARED_KEYEDMUTEX / BIND_PRESENT 的才算。
    *    位值 [SDK: um/d3d10umddi.h 的 D3D10_DDI_RESOURCE_MISC_SHARED 0x2、
    *    D3D10_DDI_BIND_PRESENT 0x80；0x100 是 SHARED_KEYEDMUTEX 的保留位] */
   {
      /* 开发板实测：投屏宿主进程的 video: CreateResource #3（暂存资源）
       * fmt=103 1920x1080 bind=0x0 misc=0x0 hAllocation=0x80000540，本进程自建
       * （视频格式资源 Resource::shared 恒为真、hRTResource 非空）：不是跨进程
       * 共享，映射前不做屏障 */
      const bool kmt_alloc = true, opened = false;
      const unsigned misc = 0x0u, bind = 0x0u;
      CHECK(!SharedSyncCrossProcess(kmt_alloc, opened, misc, bind));
      CHECK(!SharedSyncNeeded(true, false, false,
                              SharedSyncCrossProcess(kmt_alloc, opened, misc, bind)));
      /* 开发板实测：同一进程的 video: CreateResource #2（拷贝源）
       * fmt=103 1920x1080 bind=0x28 misc=0x0 hAllocation=0x40001fc0：同样不是 */
      CHECK(!SharedSyncCrossProcess(true, false, 0x0u, 0x28u));
      /* 开发板实测：OpenResource #1～#4 打开 IddCx 交出的 1920x1080 帧
       * （hAllocation=0x40001a80、0x40001bc0、0x40001c40、0x40001cc0；
       * Resource::hRTResource 为 NULL）。日志没写创建方记下的两组标志，按"无"（0）
       * 与全 1 各输入一遍：打开来的一律算 */
      CHECK(SharedSyncCrossProcess(true, true, 0x0u, 0x0u));
      CHECK(SharedSyncCrossProcess(true, true, ~0u, ~0u));
      CHECK(SharedSyncNeeded(true, false, false, SharedSyncCrossProcess(true, true, 0, 0)));
   }
   {
      /* 本进程建时带共享或呈现位的：MISC_SHARED、KEYEDMUTEX、BIND_PRESENT 各一位
       * 都算，与其余位组合也算 */
      CHECK(SharedSyncCrossProcess(true, false, SHARED_SYNC_MISC_SHARED, 0));
      CHECK(SharedSyncCrossProcess(true, false, SHARED_SYNC_MISC_SHARED_KEYEDMUTEX, 0));
      CHECK(SharedSyncCrossProcess(true, false, 0, SHARED_SYNC_BIND_PRESENT));
      CHECK(SharedSyncCrossProcess(true, false, 0x00020002u /* SHARED | DISPLAYABLE */,
                                   0x000000a8u /* SRV | RT | PRESENT */));
      /* 两组标志的其余位都不算：杂项位除 0x2、0x100 之外全 1，绑定位除 0x80 之外全 1 */
      CHECK(!SharedSyncCrossProcess(true, false,
                                    ~(SHARED_SYNC_MISC_SHARED |
                                      SHARED_SYNC_MISC_SHARED_KEYEDMUTEX),
                                    ~SHARED_SYNC_BIND_PRESENT));
      /* 设备分配（Resource::shared 为假，带共享位但退回设备分配的也是）：没有可共享的
       * 句柄，四个输入怎样取都不算 */
      for (unsigned m = 0; m < 16; ++m) {
         const bool opened = m & 1;
         const unsigned misc = (m & 2) ? ~0u : 0u;
         const unsigned bind = (m & 4) ? ~0u : 0u;
         CHECK(!SharedSyncCrossProcess(false, opened, misc, bind));
      }
      /* 逐位扫两组标志：只有那三位翻转结论 */
      for (unsigned bit = 0; bit < 32; ++bit) {
         const unsigned v = 1u << bit;
         const bool misc_share = v == SHARED_SYNC_MISC_SHARED ||
                                 v == SHARED_SYNC_MISC_SHARED_KEYEDMUTEX;
         CHECK(SharedSyncCrossProcess(true, false, v, 0) == misc_share);
         CHECK(SharedSyncCrossProcess(true, false, 0, v) == (v == SHARED_SYNC_BIND_PRESENT));
      }
   }

   /* 8. 开发板实测的三行屏障读数按原样回放（暂存资源 hAllocation=0x80000540，
    *    ResourceMap 带 DONOTWAIT）。三行依次是第 1、1024、2048 次屏障：等的值与
    *    序号相同，返回码都是 -138，上下文的提交点与已完成点为 9 与 5、875 与 871、
    *    1659 与 1655，累计超时 1、1024、2048 次。-138 是 MSVC 的 -ETIMEDOUT [SDK: ucrt/errno.h 的 ETIMEDOUT 138]，别的
    *    C 库取值不同，所以这一组只在 Windows 上编。改前每次都判"还在画"；改后这块
    *    资源不做屏障，屏障的结论不再参与。 */
#if defined(_WIN32)
   {
      struct BoardBarrier {
         unsigned n;
         unsigned long long value, point, completed;
         int ret;
      };
      static const BoardBarrier rows[] = {
         { 1, 1, 9, 5, -138 },
         { 1024, 1024, 875, 871, -138 },
         { 2048, 2048, 1659, 1655, -138 },
      };
      CHECK(-ETIMEDOUT == -138);
      const bool cross = SharedSyncCrossProcess(true, false, 0x0u, 0x0u);
      for (const BoardBarrier &r : rows) {
         /* 三次采样都差 4 个点：上下文一直有 4 批在途，1 ms 的 DONOTWAIT 屏障排在
          * 它们之后，永远等不到 */
         CHECK(PointsBehind(r.point, r.completed) == 4);
         /* 屏障值随调用次数递增（单调栅栏每次信号取新值），等的值没有算错 */
         CHECK(r.value == r.n);
         CHECK(SharedSyncNowaitBusy(r.ret, true));
         /* 改后：这次映射不做屏障，也就不会因屏障报"还在画" */
         CHECK(!SharedSyncNeeded(true, false, false, cross));
      }
      SyncStats s = {};
      for (unsigned i = 0; i < 2048; ++i)
         SyncStatsAdd(&s, -138, 0.524);
      CHECK(s.n == 2048 && s.timeouts == 2048 && s.blocked == 0 && s.errors == 0 &&
            s.nosys == 0 && s.max_ms == 0.0);
   }
#endif

   /* 9. DONOTWAIT 轮询：上下文一直有作业在途时的信号包数与放行。
    *
    *    假的 KMT 队列（主机上复现排包与到点）：队列 FIFO，每 0.5 ms 交一批、每批
    *    2 ms（任何时刻都有 3～4 批在途，与开发板读到的"差 4 个点"同款）；信号包是
    *    纯信号、不占 GPU 时间，排到它就执行。屏障的 1 ms 等待 = 信号包的执行时刻
    *    落在 now + SHARED_SYNC_NOWAIT_TIMEOUT_NS 之内才算到点。
    *
    *    第 9a 组按改前的纪律（每次轮询都排一个新包）：200 次轮询排 200 个包、一次
    *    都放行不了——这就是问题单里的活锁。第 9b 组按改后的纪律（复用未到点的
    *    包）：放行在几次轮询内到达，包数以重排窗口为界。 */
   {
      struct FakeKmt {
         unsigned long long batch_ns;       /* 一批的 GPU 耗时 */
         unsigned long long drain_ns;       /* 队列里最后一项执行完的时刻 */
         unsigned long long next_submit_ns; /* 下一批的提交时刻 */
         unsigned long long submitted;      /* 本上下文的提交点 */
         unsigned long long finish[2048];   /* 第 p 点完成时刻（finish[p - 1]） */
      } q;

      /* 队列清零并按时间推进：先把 now 之前该交的批都交上去 */
      q.batch_ns = 2000000ull;
      q.drain_ns = 0;
      q.next_submit_ns = 0;
      q.submitted = 0;
      for (unsigned i = 0; i < 2048; ++i)
         q.finish[i] = 0;

      struct FakeKmtStep {
         static void batch(FakeKmt *qq, unsigned long long now)
         {
            const unsigned long long t = now > qq->drain_ns ? now : qq->drain_ns;
            qq->drain_ns = t + qq->batch_ns;
            if (qq->submitted < 2048)
               qq->finish[qq->submitted] = qq->drain_ns;
            qq->submitted++;
         }
         /* 信号包：纯信号，排到就执行，回它的栅栏到点时刻 */
         static unsigned long long signal(FakeKmt *qq, unsigned long long now)
         {
            return now > qq->drain_ns ? now : qq->drain_ns;
         }
         /* 上下文栅栏在 now 的读数 */
         static unsigned long long completed(const FakeKmt *qq,
                                            unsigned long long now)
         {
            const unsigned long long n = qq->submitted < 2048 ? qq->submitted
                                                             : 2048;
            unsigned long long c = 0;
            while (c < n && qq->finish[c] <= now)
               ++c;
            return c;
         }
         static void advance(FakeKmt *qq, unsigned long long now)
         {
            while (qq->next_submit_ns <= now) {
               batch(qq, qq->next_submit_ns);
               qq->next_submit_ns += 500000ull;
            }
         }
      };

      const unsigned long long poll_ns = 1000000ull;    /* 每 1 ms 轮询一次 */
      const unsigned long polls = 200;

      /* 9a. 改前的纪律：每次轮询都排一个新包 */
      {
         FakeKmt a = q;
         unsigned packets = 0, allowed_poll = 0;
         for (unsigned p = 1; p <= polls; ++p) {
            const unsigned long long now = p * poll_ns;
            FakeKmtStep::advance(&a, now);
            const unsigned long long at = FakeKmtStep::signal(&a, now);
            ++packets;
            if (at <= now + SHARED_SYNC_NOWAIT_TIMEOUT_NS) {
               allowed_poll = p;
               break;
            }
         }
         /* 每次轮询一个包，且一次都轮不到：200 ms 里 200 个包、0 次放行 */
         CHECK(allowed_poll == 0);
         CHECK(packets == polls);
      }

      /* 9b. 改后的纪律：复用未到点的信号包。真 App 的用法是一帧一次"轮询到放行
       *     为止"的串，这里跑 200 次轮询（200 ms）上限观察。 */
      {
         FakeKmt b = q;
         NowaitBarrier st = {};
         unsigned packets = 0, allowed_poll = 0;

         for (unsigned p = 1; p <= polls; ++p) {
            const unsigned long long now = p * poll_ns;
            FakeKmtStep::advance(&b, now);

            const NowaitAction action =
               NowaitPoll(&st, now, FakeKmtStep::completed(&b, now));
            if (action == SHARED_SYNC_NOWAIT_PASSED) {
               NowaitPassed(&st);
               allowed_poll = p;
               break;
            }
            if (action == SHARED_SYNC_NOWAIT_REUSE) {
               NowaitReused(&st);
               continue;
            }

            /* 排一个包：纯信号，排到就执行 */
            const unsigned long long at = FakeKmtStep::signal(&b, now);
            const int ret = at <= now + SHARED_SYNC_NOWAIT_TIMEOUT_NS
                               ? 0
                               : -ETIMEDOUT;
            NowaitIssued(&st, ret, now, b.submitted,
                         FakeKmtStep::completed(&b, now), p);
            ++packets;
            if (ret == 0) {
               allowed_poll = p;
               break;
            }
         }

         /* 放行在几个轮询内到达（在途 4 批约 2 ms，第一次轮询排的包到那时到点） */
         CHECK(allowed_poll > 0 && allowed_poll <= 8);
         /* 包数不随轮询次数增长：一次放行只排 1 个包 */
         CHECK(packets <= 4);
         CHECK(packets < polls);
         CHECK(st.submits == packets);
         CHECK(st.reuses >= 1);
         CHECK(st.passed == 1);
         CHECK(!st.pending);
      }

      /* 9c. 队列在观察窗口内一直不到底（在途作业远长于一个重排窗口）：复用不打
       *     包，包数以重排窗口为界；一次也不放行（这份资源确实还在被 GPU 用，
       *     该报"还在画"）。 */
      {
         FakeKmt c = q;
         NowaitBarrier st = {};
         unsigned packets = 0, allowed = 0;

         c.batch_ns = 100000000ull;   /* 一批 100 ms，200 ms 内一直有作业在途 */
         for (unsigned p = 1; p <= polls; ++p) {
            const unsigned long long now = p * poll_ns;
            FakeKmtStep::advance(&c, now);

            const NowaitAction action =
               NowaitPoll(&st, now, FakeKmtStep::completed(&c, now));
            if (action == SHARED_SYNC_NOWAIT_PASSED) {
               NowaitPassed(&st);
               ++allowed;
               continue;
            }
            if (action == SHARED_SYNC_NOWAIT_REUSE) {
               NowaitReused(&st);
               continue;
            }

            const unsigned long long at = FakeKmtStep::signal(&c, now);
            const int ret = at <= now + SHARED_SYNC_NOWAIT_TIMEOUT_NS
                               ? 0
                               : -ETIMEDOUT;
            NowaitIssued(&st, ret, now, c.submitted,
                         FakeKmtStep::completed(&c, now), p);
            ++packets;
         }

         CHECK(allowed == 0);
         /* 200 ms / 32 ms 的重排窗口 ≈ 7 个包，改前是 200 个 */
         CHECK(packets <= 8);
         CHECK(st.reuses == polls - packets);
      }
   }

   /* 10. 两台设备各持一份排包状态（说明见 TestNowaitTwoDevicesIndependent） */
   TestNowaitTwoDevicesIndependent();

   printf("d3d10umd_shared_sync_test: %s (%d checks failed)\n",
          g_failures ? "FAIL" : "PASS", g_failures);
   return g_failures ? 1 : 0;
}
