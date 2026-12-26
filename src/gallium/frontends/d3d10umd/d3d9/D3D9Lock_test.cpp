/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Lock_test.cpp --
 *    D3D9Lock.h 纯逻辑的 PC 单测——Lock 标志到 PIPE_MAP usage
 *    的映射、Discard 的整资源升级、映射失败的返回码、销毁时前端发不发
 *    pfnDeallocateCb 的归属判定、"记一次后计数"槽。十组输入：
 *      1. D3DDDI_LOCKFLAGS 的 10 个标志位全组合（2^10 = 1024 组，位值取 SDK 头
 *         注释列 [SDK: um/d3dumddi.h 的 D3DDDI_LOCKFLAGS]），逐组核 usage 的不变量；
 *         D3D9 的 LOCK 标志组合未在开发板上收过，实收值未验证。
 *      2. D3D9 运行时实际会发的组合各输入一遍（系统内存纹理读锁、动态缓冲丢弃
 *         与不覆盖锁、managed 纹理的 NotifyOnly 锁）[SDK: um/d3dumddi.h
 *         的 D3DDDIARG_LOCK 入参]。
 *      3. Discard 升级的真值组合（Discard × 锁区覆盖 × mip × array 共 16 组）
 *         与映射失败的两个返回码（注释值传入回，D3DDDIERR_WASSTILLDRAWING =
 *         0x8876021C [SDK: um/d3dumddi.h 的 D3DDDIERR_WASSTILLDRAWING]、E_FAIL = 0x80004005
 *         [SDK: shared/winerror.h 的 E_FAIL]）。
 *      4. 释放归属的真值组合（FrontendDealloc 4 个布尔共 16 组）对照 kmod 的
 *         销毁归属规则（pan_wddm_kmod.c 的 bo_free 三态），加上本项目 D3D9 资源的
 *         六种真实形态（自建交换链表面、打开的 RKG 资源、屏建资源、纯 CPU
 *         资源、带分配句柄的两种遗留形态——D3D9Resource.cpp 的建与开路径）。
 *      5. "记一次后计数"槽：同一原因第一次返回 true，之后只计数（RejectSlot
 *         的 logged 与 count）。
 *      6. Rename 的处置：cookie × 资源在不在句柄表共 4 组。
 *      7. Rename 之后不再挡 Present：按运行时的设备错误字段规则，显式核对
 *         三条 Rename 计划的返回码都为 0、错误字段为 0、下一帧 Present 能到
 *         驱动；另以 E_NOTIMPL（开发板实测的失败码 0x80004001）作对照，确认
 *         这一组能分辨两种返回码。
 *      8. notify-only 锁的待完成子资源队列：开发板实发的序列（子
 *         资源 1、2 连着锁，随后两次解锁）按先进先出逐项配对；入参直指一个
 *         仍锁着的子资源时摘掉队列里同值的项；摘中间的项时后面的项前移；
 *         队列满时丢最旧的一项并计数。
 *      9. 解锁时跳过队列里已失效的条目：队首那一级已被先前的解锁清掉、后
 *         面仍锁着时，连续出队按先进先出取到后者；全部失效时把队列
 *         取空。是否仍锁着由调用方按 surfaces 判定，这里用与子资源号对应的
 *         locked[] 模拟该判定，只测队列连续 Pop 的序列。
 *     10. 设备销毁前的最后几步（ExitTrace）：空记录、全是成功、非负的 S_FALSE
 *         不算失败、负的返回码记为失败并带入口与第几步、超过上限时丢最旧的
 *         一项而计数照涨、写不下时不动内存；另按销毁时刻的设备状态（ok、lost、
 *         removed、没给名字）核对行首的 state= 与它后面接的同一份追踪内容。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 D3D9Open_test.cpp）。
 * 文档：D9-RES-LOCK
 */

#include "D3D9Lock.h"

#include <stdio.h>

using namespace d3d10umd_d9lock;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

int
main(void)
{
   /* 1. 10 个标志位的全组合（1024 组）：位值取 SDK 头注释列。逐组核不变量：
    *    READ/WRITE 按 ReadOnly 与 WriteOnly 定（都不置 = 读写，ReadOnly 优先，
    *    保持原实现口径）；UNSYNCHRONIZED 随 NoOverwrite；DONTBLOCK 随
    *    DoNotWait；DISCARD 时 WHOLE/RANGE 二选一（看 discard_whole），其余位
    *    不进 usage。全组合只盖 10 个定义位，Reserved 区（0xFFFFFC00）的
    *    未定取值另传入 2 组。 */
   {
      static const unsigned bits[] = {
         LOCK_READONLY, LOCK_WRITEONLY, LOCK_NOOVERWRITE, LOCK_DISCARD,
         LOCK_RANGE_VALID, LOCK_AREA_VALID, LOCK_BOX_VALID, LOCK_NOTIFY_ONLY,
         LOCK_MIGHT_DRAW_FROM_LOCKED, LOCK_DO_NOT_WAIT,
      };
      for (unsigned combo = 0; combo < 1024u; ++combo) {
         unsigned flags = 0;
         for (unsigned i = 0; i < 10u; ++i)
            flags |= ((combo >> i) & 1u) ? bits[i] : 0u;

         const bool discard_whole = (combo & 1u) != 0;   /* 两个升级结论都核 */
         const unsigned usage = PipeMapUsage(flags, discard_whole);

         /* READ 置位 ⇔ ReadOnly 或两者都不置；WRITE 置位 ⇔ 非 ReadOnly
          * （ReadOnly 优先，两个都置时按读）。 */
         CHECK(((usage & MAP_READ) != 0) ==
               ((flags & LOCK_READONLY) != 0 || !(flags & LOCK_WRITEONLY)));
         CHECK(((usage & MAP_WRITE) != 0) ==
               !(flags & LOCK_READONLY));
         CHECK(((usage & MAP_UNSYNCHRONIZED) != 0) ==
               ((flags & LOCK_NOOVERWRITE) != 0));
         CHECK(((usage & MAP_DONTBLOCK) != 0) ==
               ((flags & LOCK_DO_NOT_WAIT) != 0));
         if (flags & LOCK_DISCARD) {
            CHECK(((usage & MAP_DISCARD_WHOLE_RESOURCE) != 0) == discard_whole);
            CHECK(((usage & MAP_DISCARD_RANGE) != 0) != discard_whole);
         } else {
            CHECK(!(usage & (MAP_DISCARD_WHOLE_RESOURCE | MAP_DISCARD_RANGE)));
         }
         CHECK(!(usage & ~(MAP_READ | MAP_WRITE | MAP_DISCARD_RANGE |
                           MAP_DONTBLOCK | MAP_UNSYNCHRONIZED |
                           MAP_DISCARD_WHOLE_RESOURCE)));
      }

      /* Reserved 区 22 位（0xFFFFFC00）是未定取值，按原样输入：位不进
       * usage，READ/WRITE 与 DISCARD 的结论只看定义位 [SDK: um/d3dumddi.h
       * 的 D3DDDI_LOCKFLAGS.Reserved]。 */
      CHECK(PipeMapUsage(0xFFFFFFFFu, false) ==
            (MAP_READ | MAP_DISCARD_RANGE | MAP_UNSYNCHRONIZED |
             MAP_DONTBLOCK));
      CHECK(PipeMapUsage(0xFFFFFC00u | LOCK_DISCARD, true) ==
            (MAP_READ | MAP_WRITE | MAP_DISCARD_WHOLE_RESOURCE));

      /* 单个位的影响：不动读写基的位不进 usage。 */
      CHECK(PipeMapUsage(LOCK_RANGE_VALID, false) ==
            (MAP_READ | MAP_WRITE));
      CHECK(PipeMapUsage(LOCK_AREA_VALID, false) == (MAP_READ | MAP_WRITE));
      CHECK(PipeMapUsage(LOCK_BOX_VALID, false) == (MAP_READ | MAP_WRITE));
      CHECK(PipeMapUsage(LOCK_NOTIFY_ONLY, false) == (MAP_READ | MAP_WRITE));
      CHECK(PipeMapUsage(LOCK_MIGHT_DRAW_FROM_LOCKED, false) ==
            (MAP_READ | MAP_WRITE));
      CHECK(PipeMapUsage(LOCK_READONLY | LOCK_WRITEONLY, false) == MAP_READ);
      CHECK(PipeMapUsage(0, false) == (MAP_READ | MAP_WRITE));
   }

   /* 2. D3D9 运行时实际会发的组合（还没上过板，按 DDI 形状传入）。 */
   {
      /* 系统内存纹理整面读锁：ReadOnly，不带区域标志。 */
      CHECK(PipeMapUsage(LOCK_READONLY, false) == MAP_READ);
      /* 系统内存纹理带区域读锁：ReadOnly | AreaValid。 */
      CHECK(PipeMapUsage(LOCK_READONLY | LOCK_AREA_VALID, false) == MAP_READ);
      /* 动态缓冲整块丢弃锁：WriteOnly | Discard，单 mip 单 array 升 WHOLE。 */
      CHECK(PipeMapUsage(LOCK_WRITEONLY | LOCK_DISCARD, true) ==
            (MAP_WRITE | MAP_DISCARD_WHOLE_RESOURCE));
      /* 同上但锁区只盖一部分（区域外内容要保住）：RANGE。 */
      CHECK(PipeMapUsage(LOCK_WRITEONLY | LOCK_DISCARD | LOCK_RANGE_VALID,
                         false) == (MAP_WRITE | MAP_DISCARD_RANGE));
      /* 动态缓冲不覆盖锁：WriteOnly | NoOverwrite | RangeValid。 */
      CHECK(PipeMapUsage(LOCK_WRITEONLY | LOCK_NOOVERWRITE |
                         LOCK_RANGE_VALID, false) ==
            (MAP_WRITE | MAP_UNSYNCHRONIZED));
      /* 应用带 DONOTWAIT 的锁：WriteOnly | DoNotWait。 */
      CHECK(PipeMapUsage(LOCK_WRITEONLY | LOCK_DO_NOT_WAIT, false) ==
            (MAP_WRITE | MAP_DONTBLOCK));
      /* managed 纹理的 NotifyOnly 锁：NotifyOnly | ReadOnly | AreaValid——
       * NotifyOnly 在 D3D9Lock 里提前分流，这里只核映射不认识它。 */
      CHECK(PipeMapUsage(LOCK_NOTIFY_ONLY | LOCK_READONLY | LOCK_AREA_VALID,
                         false) == MAP_READ);
   }

   /* 3. Discard 升级判定（Discard × 覆盖 × mip × array 全 16 组）与映射失败
    *    的返回码。 */
   {
      for (unsigned discard = 0; discard < 2u; ++discard) {
         for (unsigned covers = 0; covers < 2u; ++covers) {
            for (unsigned last_level = 0; last_level < 2u; ++last_level) {
               for (unsigned array_size = 1; array_size < 3u; ++array_size) {
                  const unsigned flags =
                     discard ? LOCK_DISCARD : LOCK_WRITEONLY;
                  const bool whole = DiscardWholeResource(
                     flags, covers != 0, last_level, array_size);
                  CHECK(whole == (discard && covers &&
                                  last_level == 0 && array_size == 1));
               }
            }
         }
      }

      CHECK(MapFailureStatus(true) == 0x8876021Cu);
      CHECK(MapFailureStatus(false) == 0x80004005u);
      /* 两个返回码不相等且都是失败形态（HRESULT 最高位置 1）。 */
      CHECK(MapFailureStatus(true) != MapFailureStatus(false));
      CHECK((MapFailureStatus(true) >> 31) == 1u);
   }

   /* 4. 释放归属：全 16 组布尔组合对照规则，再加本项目 D3D9 资源的真实形态。 */
   {
      for (unsigned own = 0; own < 2u; ++own) {
         for (unsigned pipe = 0; pipe < 2u; ++pipe) {
            for (unsigned runtime = 0; runtime < 2u; ++runtime) {
               for (unsigned alloc = 0; alloc < 2u; ++alloc) {
                  const DeallocMode mode = FrontendDealloc(
                     own != 0, pipe != 0, runtime != 0, alloc != 0);
                  DeallocMode expect = DEALLOC_NONE;
                  if (alloc && !own && !pipe)
                     expect = runtime ? DEALLOC_BY_RESOURCE
                                      : DEALLOC_BY_HANDLE_LIST;
                  CHECK(mode == expect);
               }
            }
         }
      }

      /* 本项目 D3D9 资源的真实形态（D3D9Resource.cpp 的建与开路径）：
       * a. 自建分配的交换链表面：own + pipe + runtime + alloc
       *    → NONE，销毁由 kmod 的 bo_free 按 hResource 代发（DestroyResource
       *    先 flush）。
       * b. 打开的 RKG 资源（OpenResource 的还原路径）：借来
       *    → NONE，分配生命周期归运行时。
       * c. 屏建资源（panfrost resource_create）：没有 D3DKMT 分配句柄
       *    → NONE。
       * d. 纯 CPU 资源：没有分配 → NONE。
       * e. 遗留形态：gallium 资源没建成还带分配句柄，挂运行时资源
       *    → BY_RESOURCE（hResource 非空时运行时忽略句柄表）。
       * f. 遗留形态：同上但没有运行时资源关联 → BY_HANDLE_LIST。 */
      CHECK(FrontendDealloc(true, true, true, true) == DEALLOC_NONE);
      CHECK(FrontendDealloc(false, true, true, true) == DEALLOC_NONE);
      CHECK(FrontendDealloc(false, true, false, false) == DEALLOC_NONE);
      CHECK(FrontendDealloc(false, false, false, false) == DEALLOC_NONE);
      CHECK(FrontendDealloc(false, false, true, true) == DEALLOC_BY_RESOURCE);
      CHECK(FrontendDealloc(false, false, false, true) ==
            DEALLOC_BY_HANDLE_LIST);
   }

   /* 5. "记一次后计数"槽：第一次返回 true，之后只计数。 */
   {
      RejectSlot slot = {0, 0};
      CHECK(RejectHit(&slot) == true);
      CHECK(RejectHit(&slot) == false);
      CHECK(RejectHit(&slot) == false);
      CHECK(slot.logged == 1);
      CHECK(slot.count == 3);
   }

   /* 6. Rename 的处置（两布尔全 4 组）。开发板实收：600 秒关键行日志里
    *    Rename 一次，60 秒逐步跟踪里 0 次；本前端 LockAsync 的 hCookie 恒
    *    NULL。出处为微软文档 PFND3DDDI_RENAME：每次成功且带 Discard 的
    *    LockAsync 之后至多一次，多处理器机器上从工作线程调用
    *    [网页: https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_rename]。 */
   {
      for (unsigned cookie = 0; cookie < 2u; ++cookie) {
         for (unsigned known = 0; known < 2u; ++known) {
            RenameAction expect = RENAME_KEEP_ALLOCATION;
            if (!known)
               expect = RENAME_RESOURCE_UNKNOWN;
            else if (cookie)
               expect = RENAME_COOKIE_UNKNOWN;
            CHECK(PlanRename(cookie != 0, known != 0) == expect);
         }
      }
      /* 开发板实测的形态：hCookie 为空、资源在句柄表里 */
      CHECK(PlanRename(false, true) == RENAME_KEEP_ALLOCATION);
      /* 压力路径：资源已销毁后运行时仍送通知，不换分配也不回失败 */
      CHECK(PlanRename(false, false) == RENAME_RESOURCE_UNKNOWN);
   }

   /* 7. Rename 之后不再挡 Present。运行时的规则（x64 d3d9.dll
    *    ）：工作线程执行命令缓冲，任一 DDI 回负 HRESULT 时在
    *    0x180041b31 把它写进设备错误字段；下一个调 0x180041680 的入口先等
    *    这一批完成，再把字段里的负值交回应用并清 0。Present 在 0x1800211f0
    *    先调它，回 0 才到 0x1800213c4 调 pfnPresent1。这里按同一规则用
    *    ErrorFieldAfterDdi / PresentReachesDriver 判定：Rename 成功后错误字
    *    段为 0，下一帧 Present 到驱动；旧实现留下 E_NOTIMPL 时字段为负、下
    *    一帧被挡下。 */
   {
      for (unsigned i = 0; i < 3u; ++i) {
         const RenameAction action = (RenameAction)i;
         const int32_t hr = RenameHrFor(action);
         CHECK(hr == 0);
         const int32_t error_field = ErrorFieldAfterDdi(hr);
         CHECK(error_field == 0);
         CHECK(PresentReachesDriver(error_field));
      }
      /* 开发板实收形态（hCookie 为空、资源在句柄表）与压力形态（资源已销
       * 毁、cookie 不是本前端发过的）都走同一结论。 */
      const int32_t board_field =
         ErrorFieldAfterDdi(RenameHrFor(PlanRename(false, true)));
      CHECK(board_field == 0);
      CHECK(PresentReachesDriver(board_field));
      const int32_t gone_field =
         ErrorFieldAfterDdi(RenameHrFor(PlanRename(false, false)));
      CHECK(gone_field == 0);
      CHECK(PresentReachesDriver(gone_field));
      const int32_t cookie_field =
         ErrorFieldAfterDdi(RenameHrFor(PlanRename(true, true)));
      CHECK(cookie_field == 0);
      CHECK(PresentReachesDriver(cookie_field));

      /* 对照：改前的 E_NOTIMPL（开发板实测的失败码 0x80004001）会被同一段
       * 规则挡下。 */
      const int32_t old_hr = (int32_t)0x80004001u;   /* E_NOTIMPL */
      const int32_t old_error_field = ErrorFieldAfterDdi(old_hr);
      CHECK(old_hr < 0);
      CHECK(old_error_field != 0);
      CHECK(!PresentReachesDriver(old_error_field));
   }

   /* 8. notify-only 锁的待完成子资源队列。输入开发板实发的序列：
    *    7 级 A32B32G32R32F 纹理上，LockAsync(sub=0) 依次解析到子资源 1、2
    *    （两次锁都在解锁之前），随后两次 UnlockAsync(sub=0)。先进先出时两次
    *    解锁各配到 1、2；只记最后一个时第一次配到 2、第二次配不到（回
    *    0x80070057）。 */
   {
      NotifyLockQueue queue = {};
      unsigned sub = 99u;

      CHECK(!NotifyLockQueuePop(&queue, &sub));
      CHECK(sub == 99u);

      NotifyLockQueuePush(&queue, 1u);
      NotifyLockQueuePush(&queue, 2u);
      CHECK(queue.count == 2u);

      CHECK(NotifyLockQueuePop(&queue, &sub) && sub == 1u);
      CHECK(NotifyLockQueuePop(&queue, &sub) && sub == 2u);
      CHECK(!NotifyLockQueuePop(&queue, &sub));
      CHECK(queue.count == 0u);

      /* 入参直接指到一个仍被锁着的子资源时，队列里同值的那条要摘掉，后面的
       * 解锁不能配到它。实发形态：子资源 0 的锁解完，队列里还留着 0 与 3。 */
      NotifyLockQueuePush(&queue, 0u);
      NotifyLockQueuePush(&queue, 3u);
      CHECK(NotifyLockQueueRemove(&queue, 0u));
      CHECK(!NotifyLockQueueRemove(&queue, 0u));
      CHECK(NotifyLockQueuePop(&queue, &sub) && sub == 3u);

      /* 摘中间的项时后面的项前移（1、4、2 摘 4 → 1、2）。 */
      NotifyLockQueuePush(&queue, 1u);
      NotifyLockQueuePush(&queue, 4u);
      NotifyLockQueuePush(&queue, 2u);
      CHECK(NotifyLockQueueRemove(&queue, 4u));
      CHECK(NotifyLockQueuePop(&queue, &sub) && sub == 1u);
      CHECK(NotifyLockQueuePop(&queue, &sub) && sub == 2u);
      CHECK(queue.count == 0u);

      /* 队列满时丢最旧的一项并计数，队尾仍能入队；容量按 16 项，先绕一圈
       * 再从 0 号位继续。 */
      for (unsigned i = 0; i < NOTIFY_LOCK_QUEUE_MAX; ++i)
         NotifyLockQueuePush(&queue, i);
      CHECK(queue.count == NOTIFY_LOCK_QUEUE_MAX);
      CHECK(queue.dropped == 0u);
      NotifyLockQueuePush(&queue, 20u);
      CHECK(queue.count == NOTIFY_LOCK_QUEUE_MAX);
      CHECK(queue.dropped == 1u);
      CHECK(NotifyLockQueuePop(&queue, &sub) && sub == 1u);
      for (unsigned i = 2; i < NOTIFY_LOCK_QUEUE_MAX; ++i) {
         CHECK(NotifyLockQueuePop(&queue, &sub) && sub == i);
      }
      CHECK(NotifyLockQueuePop(&queue, &sub) && sub == 20u);
      CHECK(queue.count == 0u);
   }

   /* 9. 同一子资源的嵌套 notify-only 锁：开发板实测两块缓冲各连续锁两次，
    *    锁与解锁交错（C5F5C0 锁、C5E0F0 锁、C5F5C0 锁、C5E0F0 锁，随后
    *    C5F5C0 解、C5E0F0 解、C5E0F0 解、C5F5C0 解）。每个资源一份队列，
    *    缓冲的锁总报子资源 0，每锁一次入队一项；解锁摘走一项，同值项仍非 0
    *    表示还没收到最后一层，只有最后一层才置脏与上传。 */
   {
      NotifyLockQueue buffer_a = {};
      NotifyLockQueue buffer_b = {};
      unsigned sub = 99u;

      NotifyLockQueuePush(&buffer_a, 0u);
      NotifyLockQueuePush(&buffer_b, 0u);
      NotifyLockQueuePush(&buffer_a, 0u);
      NotifyLockQueuePush(&buffer_b, 0u);
      CHECK(NotifyLockQueueDepth(&buffer_a, 0u) == 2u);
      CHECK(NotifyLockQueueDepth(&buffer_b, 0u) == 2u);

      /* 第一次解 C5F5C0：摘一层，还剩一层，不是最后一层。 */
      CHECK(NotifyLockQueueRemove(&buffer_b, 0u));
      CHECK(NotifyLockQueueDepth(&buffer_b, 0u) == 1u);
      /* 解 C5E0F0：同样还剩一层。 */
      CHECK(NotifyLockQueueRemove(&buffer_a, 0u));
      CHECK(NotifyLockQueueDepth(&buffer_a, 0u) == 1u);
      /* 第二次解 C5E0F0：收到最后一层。 */
      CHECK(NotifyLockQueueRemove(&buffer_a, 0u));
      CHECK(NotifyLockQueueDepth(&buffer_a, 0u) == 0u);
      /* 第二次解 C5F5C0：收到最后一层。 */
      CHECK(NotifyLockQueueRemove(&buffer_b, 0u));
      CHECK(NotifyLockQueueDepth(&buffer_b, 0u) == 0u);

      /* 越界多解一次：两块缓冲的队列都空了，再解取不到层。 */
      CHECK(!NotifyLockQueueRemove(&buffer_a, 0u));
      CHECK(!NotifyLockQueueRemove(&buffer_b, 0u));
      CHECK(!NotifyLockQueuePop(&buffer_a, &sub));
      CHECK(!NotifyLockQueuePop(&buffer_b, &sub));
      CHECK(sub == 99u);

      /* 嵌套与先进先出合在一处：1、2、1 三项，出队次序 1、2、1；同值层数
       * 按剩余项数回答，1 的第一次出队不是最后一层。 */
      NotifyLockQueue fifo = {};
      NotifyLockQueuePush(&fifo, 1u);
      NotifyLockQueuePush(&fifo, 2u);
      NotifyLockQueuePush(&fifo, 1u);
      CHECK(NotifyLockQueueDepth(&fifo, 1u) == 2u);
      CHECK(NotifyLockQueueDepth(&fifo, 2u) == 1u);
      CHECK(NotifyLockQueuePop(&fifo, &sub) && sub == 1u);
      CHECK(NotifyLockQueueDepth(&fifo, 1u) == 1u);
      CHECK(NotifyLockQueuePop(&fifo, &sub) && sub == 2u);
      CHECK(NotifyLockQueueDepth(&fifo, 2u) == 0u);
      CHECK(NotifyLockQueuePop(&fifo, &sub) && sub == 1u);
      CHECK(NotifyLockQueueDepth(&fifo, 1u) == 0u);
      CHECK(!NotifyLockQueuePop(&fifo, &sub));

      /* 摘中间的嵌套项只摘一层，后面的项前移（1、1、2 摘 1 → 1、2）。 */
      NotifyLockQueuePush(&fifo, 1u);
      NotifyLockQueuePush(&fifo, 1u);
      NotifyLockQueuePush(&fifo, 2u);
      CHECK(NotifyLockQueueRemove(&fifo, 1u));
      CHECK(NotifyLockQueueDepth(&fifo, 1u) == 1u);
      CHECK(NotifyLockQueuePop(&fifo, &sub) && sub == 1u);
      CHECK(NotifyLockQueuePop(&fifo, &sub) && sub == 2u);
      CHECK(fifo.count == 0u);
   }

   /* 10. 设备销毁前的最后几步：只留最近几项、失败计数不封顶、最近一次失败
    *     带入口名与第几步；空记录与\"没有失败\"要有能直接读的措辞。返回码取
    *     开发板实测与 SDK 的值：E_NOTIMPL 0x80004001、DEVICEMOVED 0x88760870、
    *     S_FALSE 0x00000001（非负，不算失败）。 */
   {
      ExitTrace trace = {};
      char line[512];

      ExitTraceFormat(&trace, line, sizeof(line));
      CHECK(strstr(line, "no entry reached the driver") != NULL);

      ExitTraceNote(&trace, "Present1", 0);
      ExitTraceNote(&trace, "GetQueryData", 0);
      ExitTraceNote(&trace, "Unlock", 0);
      CHECK(trace.calls == 3u);
      CHECK(trace.failures == 0u);
      CHECK(trace.count == 3u);
      ExitTraceFormat(&trace, line, sizeof(line));
      CHECK(strstr(line, "steps=3 failures=0") != NULL);
      CHECK(strstr(line, "Present1 hr=0x00000000") != NULL);
      /* 最近的入口排在最后 */
      CHECK(strstr(line, "Present1") < strstr(line, "Unlock"));

      /* 非负的码不是失败：S_FALSE 也照记，failure 计数不动 */
      ExitTraceNote(&trace, "GetQueryData", 1);
      CHECK(trace.failures == 0u);
      ExitTraceFormat(&trace, line, sizeof(line));
      CHECK(strstr(line, "steps=4 failures=0") != NULL);

      /* 负的返回码记为失败，带第几步 */
      ExitTraceNote(&trace, "Present", (int32_t)0x88760870);
      CHECK(trace.failures == 1u);
      CHECK(trace.fail_step == 5u);
      CHECK(strcmp(trace.fail.entry, "Present") == 0);
      ExitTraceFormat(&trace, line, sizeof(line));
      CHECK(strstr(line, "steps=5 failures=1") != NULL);
      CHECK(strstr(line, "last failure: Present hr=0x88760870 at step 5") != NULL);

      /* 满 6 项后丢最旧的一项：只剩最近 6 个入口，计数照涨 */
      ExitTraceNote(&trace, "Unlock", 0);
      ExitTraceNote(&trace, "Unlock", 0);
      ExitTraceNote(&trace, "DestroyDevice", 0);
      CHECK(trace.calls == 8u);
      CHECK(trace.count == 6u);
      ExitTraceFormat(&trace, line, sizeof(line));
      CHECK(strstr(line, "steps=8 failures=1") != NULL);
      CHECK(strstr(line, "Present1") == NULL);
      CHECK(strstr(line, "DestroyDevice") != NULL);

      /* 大小为 0 时不动内存；没有记录时（trace 为空）写"一个入口都没到" */
      char keep[8] = "keep";
      ExitTraceFormat(&trace, keep, 0);
      CHECK(strcmp(keep, "keep") == 0);
      char none[64] = "keep";
      ExitTraceFormat(NULL, none, sizeof(none));
      CHECK(strstr(none, "no entry reached the driver") != NULL);

      /* 设备销毁那一行的全文：行首是设备状态（D3D9Lost.h 的 DeviceStateName 的
       * 取值），后面接上面同一份追踪内容。三个状态与空名字各输入一遍。 */
      ExitTrace state_trace = {};
      char state_line[512];
      ExitTraceNote(&state_trace, "Present1", 0);
      ExitTraceNote(&state_trace, "Unlock", 0);
      ExitTraceFormatWithState(&state_trace, "ok", state_line, sizeof(state_line));
      CHECK(strstr(state_line, "state=ok steps=2 failures=0") != NULL);
      CHECK(strstr(state_line, "Present1 hr=0x00000000") != NULL);
      ExitTraceFormatWithState(&state_trace, "lost", state_line, sizeof(state_line));
      CHECK(strstr(state_line, "state=lost steps=2 failures=0") != NULL);
      ExitTraceFormatWithState(&state_trace, "removed", state_line,
                               sizeof(state_line));
      CHECK(strstr(state_line, "state=removed steps=2 failures=0") != NULL);
      /* 没给状态名时写 unknown，不写空的 state=，也不动后面的内容 */
      ExitTraceFormatWithState(&state_trace, "", state_line, sizeof(state_line));
      CHECK(strstr(state_line, "state=unknown steps=2 failures=0") != NULL);
      ExitTraceFormatWithState(&state_trace, NULL, state_line, sizeof(state_line));
      CHECK(strstr(state_line, "state=unknown ") == state_line);
      /* 失败项照旧写进同一行：状态与最近一次失败可以一次读全 */
      ExitTraceNote(&state_trace, "Rename", (int32_t)0x80004001);
      ExitTraceFormatWithState(&state_trace, "ok", state_line, sizeof(state_line));
      CHECK(strstr(state_line, "state=ok steps=3 failures=1") != NULL);
      CHECK(strstr(state_line, "last failure: Rename hr=0x80004001 at step 3") !=
            NULL);
      /* 空记录时写状态 + "一个入口都没到" */
      ExitTrace empty_state = {};
      ExitTraceFormatWithState(&empty_state, "ok", state_line, sizeof(state_line));
      CHECK(strstr(state_line, "state=ok no entry reached the driver") != NULL);
      /* 大小为 0 时不动内存，与 ExitTraceFormat 同一口径 */
      char state_keep[8] = "keep";
      ExitTraceFormatWithState(&state_trace, "ok", state_keep, 0);
      CHECK(strcmp(state_keep, "keep") == 0);
   }

   if (g_failures) {
      fprintf(stderr, "d3d9 lock test: %d checks failed\n", g_failures);
      return 1;
   }
   printf("d3d9 lock test: ok\n");
   return 0;
}
