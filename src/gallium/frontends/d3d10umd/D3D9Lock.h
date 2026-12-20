/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Lock.h --
 *    D3D9 Lock/Unlock 与释放路径对照本项目映射规则的纯判定
 *    （D3D9Resource.cpp 调用，单测 D3D9Lock_test.cpp）。六块内容：
 *      1. D3DDDI_LOCKFLAGS 的位值与到 PIPE_MAP_* 的映射：与 D3D10/11 前端
 *         ResourceMap 的映射规则同一条（rk3588gpu-win/docs/d3d-umd/resources/resources-upload/
 *         README.md 的"映射"表）——Discard 在单 mip 单 array 且锁区盖满子资源
 *         的资源上升为 DISCARD_WHOLE_RESOURCE（D3D10 的 WRITE_DISCARD 本来就
 *         是整资源语义；D3D9 的 Discard 允许带区域标志，区域外要保住，所以多
 *         一道锁区覆盖）、NoOverwrite 加 UNSYNCHRONIZED、DoNotWait 加
 *         DONTBLOCK。panfrost 对导入的 WDDM 分配（PAN_BO_
 *         SHARED）不换 BO（pan_resource.c 的 create_new_bo 分支判非共享），
 *         所以升级对自建分配的交换链表面安全——退化成 flush+等，与 D3D10/11
 *         上共享资源的 DISCARD 同款行为。
 *      2. 直接 pipe 映射返回 NULL 时的返回码：带 DoNotWait 回
 *         D3DDDIERR_WASSTILLDRAWING（与 d3d9.h 的 D3DERR_WASSTILLDRAWING 同
 *         值，运行时原样交回应用），不带返回 E_FAIL（项目规则的"映射失败"表，
 *         rk3588gpu-win/docs/d3d-umd/resources/resources-upload/README.md）。设备
 *         丢失与移除由入口的 D3D9DeviceStateGate 先判（D3D9Private.h），命中时回
 *         D3DDDIERR_DEVICEREMOVED，不走到映射。
 *      3. 释放归属：销毁资源时前端要不要自己发 pfnDeallocateCb。对照本项目
 *         kmod 的销毁归属规则（pan_wddm_kmod.c 的 bo_free 三态；rk3588gpu-win/docs/umd-
 *         common/kmod-win/device-memory/README.md 的"销毁分配"行）：自建分配
 *         挂运行时资源的，BO 最后一次放时 kmod 按 hResource 发 Deallocate2，
 *         前端再发一次运行时回失败；打开的分配生命周期归运行时，前端不发；
 *         其余遗留形态（gallium 资源没建成还带分配句柄）按资源句柄发，没有
 *         运行时资源关联的按句柄表发。
 *      4. Rename 的处置：运行时在带 Discard 的 LockAsync 之后通知驱动改用
 *         改名分配；本前端不换分配，按"收下并成功"处理。
 *      5. notify-only 锁的待完成子资源队列：运行时把多级 mip 的 notify-only
 *         锁都报成子资源 0，驱动按 mip 游标轮转；几次锁可以先后到达、解锁在
 *         后，所以要排队（开发板实测两次锁攒在一起，只记一个时第二次解锁
 *         返回 E_INVALIDARG，由下一步的解锁处理）。同一子资源可以嵌套锁：每次 LockAsync 入队
 *         一项、每次 UnlockAsync 出队一项，队列里同值项的个数就是还没收完的
 *         层数，收到 0 才算解锁完成。缓冲的 notify-only 锁不走 mip 游标，但
 *         也入队，嵌套与配对用的是同一套队列。
 *      6. 设备销毁前的最后几步：程序只呈现一帧就自行退出时（TrackMania），驱动
 *         侧唯一能回答"停在哪一步"的是销毁设备之前那几个入口与它们交回运行时的
 *         返回码。每个入口返回前记一项，销毁时写一行（D3D9Resource.cpp 的
 *         D3D9PresentCountFinal），行首是销毁时刻的设备状态（`state=ok|lost|
 *         removed`）；判据见 rk3588gpu-win/docs/d3d9/device/README.md
 *         的"TrackMania 第一帧后退出"。
 *    这里只收不依赖 windows.h / WDK 头 / gallium 的判定；位值写死并注明出处，
 *    D3D9Resource.cpp 用 static_assert 对齐（做法同 D3D9Open.h）。D3DDDI_LOCK
 *    FLAGS 是位域，位值没法进 static_assert，靠单测按 SDK 头注释列的位值逐位
 *    传入（D3D9Lock_test.cpp）。
 * 文档：D9-RES-LOCK
 */

#ifndef D3D10UMD_D3D9_LOCK_H
#define D3D10UMD_D3D9_LOCK_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace d3d10umd_d9lock {

/* ------------------------------------------------------------------ */
/* D3DDDI_LOCKFLAGS 的位值 [SDK: um/d3dumddi.h 的 D3DDDI_LOCKFLAGS，注释列] */
/* ------------------------------------------------------------------ */

static const unsigned LOCK_READONLY = 0x00000001u;
static const unsigned LOCK_WRITEONLY = 0x00000002u;
static const unsigned LOCK_NOOVERWRITE = 0x00000004u;
static const unsigned LOCK_DISCARD = 0x00000008u;
static const unsigned LOCK_RANGE_VALID = 0x00000010u;
static const unsigned LOCK_AREA_VALID = 0x00000020u;
static const unsigned LOCK_BOX_VALID = 0x00000040u;
static const unsigned LOCK_NOTIFY_ONLY = 0x00000080u;
static const unsigned LOCK_MIGHT_DRAW_FROM_LOCKED = 0x00000100u;
static const unsigned LOCK_DO_NOT_WAIT = 0x00000200u;

/* ------------------------------------------------------------------ */
/* PIPE_MAP_* 位值（p_defines.h 的 PIPE_MAP 枚举） */
/* ------------------------------------------------------------------ */

static const unsigned MAP_READ = 0x1u;                    /* PIPE_MAP_READ */
static const unsigned MAP_WRITE = 0x2u;                   /* PIPE_MAP_WRITE */
static const unsigned MAP_DISCARD_RANGE = 0x8u;           /* 1 << 3 */
static const unsigned MAP_DONTBLOCK = 0x10u;              /* 1 << 4 */
static const unsigned MAP_UNSYNCHRONIZED = 0x20u;         /* 1 << 5 */
static const unsigned MAP_DISCARD_WHOLE_RESOURCE = 0x80u; /* 1 << 7 */

/* 映射失败的两个返回码。WASSTILLDRAWING = MAKE_D3DDDIHRESULT(540)
 * [SDK: um/d3dumddi.h 的 D3DDDIERR_WASSTILLDRAWING]，与 d3d9.h 的
 * D3DERR_WASSTILLDRAWING（MAKE_D3DHRESULT(540)，_FACD3D 同为 0x876）
 * [SDK: shared/d3d9.h 的 D3DERR_WASSTILLDRAWING] 同值 0x8876021C；E_FAIL
 * [SDK: shared/winerror.h 的 E_FAIL]。 */
static const uint32_t STATUS_WASSTILLDRAWING = 0x8876021Cu;
static const uint32_t STATUS_E_FAIL = 0x80004005u;

/* ------------------------------------------------------------------ */
/* Lock 标志 → PIPE_MAP usage                                          */
/* ------------------------------------------------------------------ */

/* Discard 升 DISCARD_WHOLE_RESOURCE 的判定：资源单 mip 单 array（D3D10/11
 * 前端 WRITE_DISCARD 的升级条件）且锁区盖满子资源。region_covers 由调用方按
 * 资源形状与锁区算（缓冲比区间、纹理比盒子）；不带区域标志的锁盖满。 */
inline bool
DiscardWholeResource(unsigned flags, bool region_covers,
                     unsigned last_level, unsigned array_size)
{
   if (!(flags & LOCK_DISCARD))
      return false;
   if (!region_covers)
      return false;
   return last_level == 0 && array_size == 1;
}

/* flags 到 PIPE_MAP usage。discard_whole 是 DiscardWholeResource 的结论：
 * 升 WHOLE 时 panfrost 可换 BO 不等 GPU（非共享 BO），区域外内容本来就不用
 * 保；不升时 DISCARD_RANGE 保住区域外。ReadOnly 与 WriteOnly 都不置时按读
 * 写映射（D3D9 的缺省锁），ReadOnly 优先（保持原实现口径）。 */
inline unsigned
PipeMapUsage(unsigned flags, bool discard_whole)
{
   unsigned usage = 0;

   if (flags & LOCK_READONLY)
      usage |= MAP_READ;
   else if (flags & LOCK_WRITEONLY)
      usage |= MAP_WRITE;
   else
      usage |= MAP_READ | MAP_WRITE;

   if (flags & LOCK_DISCARD)
      usage |= discard_whole ? MAP_DISCARD_WHOLE_RESOURCE : MAP_DISCARD_RANGE;
   if (flags & LOCK_NOOVERWRITE)
      usage |= MAP_UNSYNCHRONIZED;
   if (flags & LOCK_DO_NOT_WAIT)
      usage |= MAP_DONTBLOCK;

   return usage;
}

/* 直接 pipe 映射返回 NULL 时的返回码：带 DoNotWait 是"还在画"（应用按 D3D9
 * 的口径轮询），不带是普通失败。 */
inline uint32_t
MapFailureStatus(bool do_not_wait)
{
   return do_not_wait ? STATUS_WASSTILLDRAWING : STATUS_E_FAIL;
}

/* ------------------------------------------------------------------ */
/* 释放归属：前端发不发 pfnDeallocateCb                                 */
/* ------------------------------------------------------------------ */

/* 拒绝的"记一次后计数"槽（同一个原因只写第一次，之后只
 * 计数，避免重复行占满）。第一次返回 true 由调用方写带对象、字段与取值的日志，之后
 * 返回 false 只计数。与 D3D9FuncTable.h 的 NotImplSlot 同一套口径（D3D9 的
 * DDI 在运行时的应用线程进来，计数的竞争最多丢计数，与 Debug.h 限频口相同）。 */
struct RejectSlot {
   unsigned logged;   /* 0 = 还没写过原因 */
   unsigned count;    /* 命中次数，含第一次 */
};

inline bool
RejectHit(RejectSlot *slot)
{
   slot->count++;
   if (slot->logged)
      return false;
   slot->logged = 1;
   return true;
}

enum DeallocMode {
   DEALLOC_NONE = 0,        /* 前端不发：kmod 代发或生命周期归运行时 */
   DEALLOC_BY_RESOURCE,     /* 按运行时资源句柄（D3DDDICB_DEALLOCATE.hResource） */
   DEALLOC_BY_HANDLE_LIST,  /* 按分配句柄表（NumAllocations + HandleList） */
};

/* 销毁资源时前端要不要自己发 pfnDeallocateCb（对照 kmod 的销毁归属规则，
 * pan_wddm_kmod.c 的 bo_free 三态）：
 *   - 没有分配句柄：没东西可发。
 *   - own_allocation（自建分配挂运行时资源）：kmod 的 bo_free 在 BO
 *     最后一次放时按 hResource 发 Deallocate2，前端再发一次运行时回失败
 *     （DestroyResource 先 flush 保证最后一次放落在句柄有效期内）。
 *   - gallium 资源建成但不是自建分配：打开的分配（WINSYS_HANDLE_TYPE_WDDM_
 *     ALLOCATION 且 wddm_owned=0 导入，借来）生命周期归运行时，前端不发；
 *     屏建的资源本来就没有 D3DKMT 分配句柄。
 *   - 剩下的遗留形态（gallium 资源没建成还带分配句柄）：挂着运行时资源的按
 *     资源句柄发（hResource 非空时运行时忽略句柄表），没有运行时资源关联的
 *     按句柄表逐个发。 */
inline DeallocMode
FrontendDealloc(bool own_allocation, bool has_pipe, bool has_runtime_handle,
                bool has_allocation)
{
   if (!has_allocation)
      return DEALLOC_NONE;
   if (own_allocation)
      return DEALLOC_NONE;
   if (has_pipe)
      return DEALLOC_NONE;
   return has_runtime_handle ? DEALLOC_BY_RESOURCE : DEALLOC_BY_HANDLE_LIST;
}

/* ------------------------------------------------------------------ */
/* Rename：运行时通知"改用 LockAsync 给出的改名分配"                    */
/* ------------------------------------------------------------------ */

/* 语义取自微软文档 [网页: https://learn.microsoft.com/en-us/windows-hardware/
 * drivers/ddi/d3dumddi/nc-d3dumddi-pfnd3dddi_rename]：Rename 通知驱动开始
 * 使用 LockAsync 先前为该资源返回的改名分配；多处理器机器上运行时从工作
 * 线程调用，每次成功且带 Discard 的 LockAsync 之后至多一次；返回 S_OK 之后，
 * 该资源/子资源的一切绘制都要改用 hCookie 指的分配。入参见
 * [SDK: um/d3dumddi.h 的 PFND3DDDI_RENAME]：hResource、SubResourceIndex、hCookie、
 * GpuVirtualAddress。
 *
 * 本前端不在 LockAsync 里换分配（hCookie 恒 NULL，见 D3D9Resource.cpp 的
 * D3D9LockAsync），所以 Rename 没有可换的东西：收下、返回 S_OK。不能回失败：
 * d3d9.dll 的工作线程把任何 DDI 失败记进设备错误字段，下一个走 flush 的
 * 入口（Present 也在其中）把它交回应用并跳过该次呈现（见
 * rk3588gpu-win/docs/d3d9/device/README.md）。
 *
 * TrackMania 也调用 Rename：开发板两轮日志里它当时返回 E_NOTIMPL，之后那一次
 * Present1 到达驱动且返回 hr=0。恒回 S_OK 的构建上游戏仍只呈现一帧、以退出码 0
 * 退出（开发板实测），所以退出不是这次 Rename 的返回码赶走的；应用层收到什么、
 * 停在哪一步要看设备销毁时那一行 d3d9 exit trace（D3D9Resource.cpp 的
 * D3D9PresentCountFinal，判据见 rk3588gpu-win/docs/d3d9/device/README.md 的
 * "TrackMania 第一帧后退出"）。 */
enum RenameAction {
   RENAME_KEEP_ALLOCATION = 0, /* 没有 cookie：继续用当前分配 */
   RENAME_COOKIE_UNKNOWN,      /* cookie 不是本前端发过的（不该出现） */
   RENAME_RESOURCE_UNKNOWN,    /* 资源或子资源不在句柄表里 */
};

inline RenameAction
PlanRename(bool has_cookie, bool known_subresource)
{
   if (!known_subresource)
      return RENAME_RESOURCE_UNKNOWN;
   if (has_cookie)
      return RENAME_COOKIE_UNKNOWN;
   return RENAME_KEEP_ALLOCATION;
}

/* Rename 回给运行时的结果码。D3D9Rename（D3D9Resource.cpp）的返回值就是这里
 * 的结果，运行时行为由它完成；这里只把"三条计划都返回 S_OK"抽成纯函数，供单
 * 测核对。本前端没有换分配，认
 * 不出资源或 cookie 只写一次原因，仍继续用当前分配。不能留下负 HRESULT：
 * 运行时把负 HRESULT 记进设备错误字段，之后的入口把它交回应用。TrackMania
 * 在第一帧之后销毁设备并退出，但 Rename 恒回 S_OK 之后仍如此，退出与这次的
 * 返回码无关；"停在哪一步"由设备销毁时那一行 d3d9 exit trace 回答（见
 * rk3588gpu-win/docs/d3d9/device/README.md 的"TrackMania 第一帧后退出"）。
 * 单测第 7 组按运行时的这条规则核对：Rename 成功后错误字段为 0，下一帧 Present
 * 能到驱动。 */
inline int32_t
RenameHrFor(RenameAction action)
{
   switch (action) {
   case RENAME_KEEP_ALLOCATION:
   case RENAME_COOKIE_UNKNOWN:
   case RENAME_RESOURCE_UNKNOWN:
      return 0;
   }
   return 0;
}

/* 运行时把 DDI 返回的负 HRESULT 记进设备错误字段；非负的返回码不写，字段
 * 保持 0。规则见 rk3588gpu-win/docs/d3d9/device/README.md 的"DDI 返回失败时运行时怎样处
 * 理"。 */
inline int32_t
ErrorFieldAfterDdi(int32_t hr)
{
   return hr < 0 ? hr : 0;
}

/* 下一帧 Present 的门：错误字段为 0 时才走到 pfnPresent1；非 0 时 Present
 * 先把这个失败码交回应用并跳过该次呈现。 */
inline bool
PresentReachesDriver(int32_t error_field)
{
   return error_field == 0;
}

/* ------------------------------------------------------------------ */
/* notify-only 锁的待完成子资源队列                                     */
/* ------------------------------------------------------------------ */

/* D3D9 运行时对 managed 纹理的 mip 级锁一律报子资源 0，前端按 mip 游标把它
 * 轮转成具体的级（D3D9Resource.cpp 的 D3D9ResolveNotifyLockSubResource）。
 * 开发板实测两次锁可以先后到达、各自解锁在后（7 级 A32B32G32R32F 纹理，子资
 * 源 1、2 连着锁，随后两次 UnlockAsync），所以待完成的子资源要按先进先出
 * 排队。只记最后一次时，第二次解锁找不到活动锁而返回 E_INVALIDARG
 * （0x80070057），先锁的那一级的 notify-only 标记也再没人清。
 *
 * 队列的每一项是一次已收下的 notify-only 锁。同一子资源连续锁两次时队列里
 * 有两项同值，两次解锁各取走一项；取走前还剩几项就是嵌套层数，最后一层收
 * 完才置脏与上传。缓冲的 notify-only 锁也入队（子资源恒为 0），这样嵌套、
 * 先进先出与越界多解都只由这一份记录回答，不再另存一个"已锁"布尔。 */
static const unsigned NOTIFY_LOCK_QUEUE_MAX = 16;

struct NotifyLockQueue
{
   uint16_t subresource[NOTIFY_LOCK_QUEUE_MAX];
   uint8_t head;
   uint8_t count;
   /* 队列满时丢掉的旧项数，只为排障日志；实发序列的深度是个位数
    * （开发板实测 2）。 */
   uint8_t dropped;
};

/* 入队：一次已收下的 notify-only 锁一项。队列满时丢最旧的一项：之后多出来
 * 的那次解锁仍然只会少清一个标记，不会越界写。 */
inline void
NotifyLockQueuePush(NotifyLockQueue *queue, unsigned subresource)
{
   if (queue->count == NOTIFY_LOCK_QUEUE_MAX) {
      queue->head = (uint8_t)((queue->head + 1) % NOTIFY_LOCK_QUEUE_MAX);
      queue->count--;
      queue->dropped++;
   }
   const unsigned tail = (queue->head + queue->count) % NOTIFY_LOCK_QUEUE_MAX;
   queue->subresource[tail] = (uint16_t)subresource;
   queue->count++;
}

/* 出队。空队列返回 false，*subresource 不动。 */
inline bool
NotifyLockQueuePop(NotifyLockQueue *queue, unsigned *subresource)
{
   if (!queue->count)
      return false;

   *subresource = queue->subresource[queue->head];
   queue->head = (uint8_t)((queue->head + 1) % NOTIFY_LOCK_QUEUE_MAX);
   queue->count--;
   return true;
}

/* 队列里某个子资源还有几项，也就是还没收完的嵌套层数。解锁取走一项之后调用
 * 它判断是否收到最后一层；入参直指子资源时也用它判断那一级是否还在锁上。 */
inline unsigned
NotifyLockQueueDepth(const NotifyLockQueue *queue, unsigned subresource)
{
   unsigned depth = 0;

   for (unsigned i = 0; i < queue->count; ++i) {
      const unsigned index = (queue->head + i) % NOTIFY_LOCK_QUEUE_MAX;
      if (queue->subresource[index] == (uint16_t)subresource)
         depth++;
   }
   return depth;
}

/* 摘掉一个同值的项并返回 true，没有返回 false。解锁的入参直接指到一个仍被
 * notify-only 锁着的子资源时，那次解锁按入参走；队列里对应的那条要跟着去
 * 掉，否则后面的解锁会配到它。嵌套时只摘一项，剩下的项就是剩余的层数。 */
inline bool
NotifyLockQueueRemove(NotifyLockQueue *queue, unsigned subresource)
{
   for (unsigned i = 0; i < queue->count; ++i) {
      const unsigned index = (queue->head + i) % NOTIFY_LOCK_QUEUE_MAX;
      if (queue->subresource[index] != (uint16_t)subresource)
         continue;
      for (unsigned j = i; j + 1 < queue->count; ++j) {
         const unsigned dst = (queue->head + j) % NOTIFY_LOCK_QUEUE_MAX;
         const unsigned src = (queue->head + j + 1) % NOTIFY_LOCK_QUEUE_MAX;
         queue->subresource[dst] = queue->subresource[src];
      }
      queue->count--;
      return true;
   }
   return false;
}

/* ------------------------------------------------------------------ */
/* 设备销毁前的最后几步                                                */
/* ------------------------------------------------------------------ */

/* 程序呈现一帧之后自行退出（退出码 0）时，它看得到的只有入口交回的返回码与
 * 查询/状态的答案；这些行之外的东西驱动侧没有记录可查。销毁设备那一刻把最近
 * 几个入口与返回码写成一行，"停在哪一步"就有原文可读：
 *   - failures = 0：这一段时间里驱动没有把任何失败码交给运行时，程序是照自己的
 *     判断退出的（不是某个入口的返回码把它赶走的）；
 *   - failures 非 0：行里带最近一次失败的入口名、返回码与第几步，按它查。
 * 只留最近 EXIT_TRACE_ENTRIES 项（行有长度上限），计数不封顶。返回码为负才是
 * 失败，与运行时把负 HRESULT 记进设备错误字段的口径一致（ErrorFieldAfterDdi）。 */
static const unsigned EXIT_TRACE_ENTRIES = 6;

struct ExitStep {
   const char *entry;   /* 入口名，静态串 */
   int32_t hr;          /* 交回运行时的返回码 */
};

struct ExitTrace {
   ExitStep last[EXIT_TRACE_ENTRIES]; /* 环形：head 是最旧的一项 */
   uint32_t head;
   uint32_t count;
   uint32_t calls;      /* 记过的入口总数 */
   uint32_t failures;   /* 其中返回码为负的个数 */
   uint32_t fail_step;  /* 最近一次失败是第几次调用（1 起；0 = 没有失败） */
   ExitStep fail;       /* 最近一次失败的入口与返回码 */
};

/* 记一项。entry 必须是静态串（只存指针）。 */
inline void
ExitTraceNote(ExitTrace *trace, const char *entry, int32_t hr)
{
   unsigned slot;

   if (!trace)
      return;

   trace->calls++;
   if (hr < 0) {
      trace->failures++;
      trace->fail_step = trace->calls;
      trace->fail.entry = entry;
      trace->fail.hr = hr;
   }

   slot = (trace->head + trace->count) % EXIT_TRACE_ENTRIES;
   trace->last[slot].entry = entry;
   trace->last[slot].hr = hr;
   if (trace->count < EXIT_TRACE_ENTRIES)
      trace->count++;
   else
      trace->head = (trace->head + 1) % EXIT_TRACE_ENTRIES;
}

/* 写成一行：`steps=<n> failures=<m>[; last failure: <入口> hr=0x… at step <k>];
 * last: <最早> hr=0x… -> … -> <最近> hr=0x…`。一次入口都没记过时写
 * "no entry reached the driver"。buf 为空或 size 为 0 时不动内存。 */
inline void
ExitTraceFormat(const ExitTrace *trace, char *buf, size_t size)
{
   size_t used;
   int written;

   if (!buf || size == 0)
      return;
   if (!trace || !trace->calls) {
      snprintf(buf, size, "no entry reached the driver");
      return;
   }

   written = snprintf(buf, size, "steps=%lu failures=%lu",
                      (unsigned long)trace->calls,
                      (unsigned long)trace->failures);
   if (written < 0)
      return;
   used = (size_t)written < size ? (size_t)written : size - 1;
   if (trace->failures && used + 1 < size) {
      written = snprintf(buf + used, size - used,
                         "; last failure: %s hr=0x%08lx at step %lu",
                         trace->fail.entry ? trace->fail.entry : "(unnamed)",
                         (unsigned long)(uint32_t)trace->fail.hr,
                         (unsigned long)trace->fail_step);
      if (written < 0)
         return;
      used += (size_t)written < size - used ? (size_t)written : size - used - 1;
   }
   if (used + 1 < size) {
      written = snprintf(buf + used, size - used, "; last:");
      if (written < 0)
         return;
      used += (size_t)written < size - used ? (size_t)written : size - used - 1;
   }
   for (unsigned i = 0; i < trace->count && used + 1 < size; i++) {
      const unsigned index = (trace->head + i) % EXIT_TRACE_ENTRIES;

      written = snprintf(buf + used, size - used, " %s%s hr=0x%08lx",
                         i ? "->" : "",
                         trace->last[index].entry ? trace->last[index].entry
                                                  : "(unnamed)",
                         (unsigned long)(uint32_t)trace->last[index].hr);
      if (written < 0)
         return;
      used += (size_t)written < size - used ? (size_t)written : size - used - 1;
   }
}

/* 设备销毁时那一行的全文：设备状态在前（`state=<名字>`），后面接 ExitTraceFormat
 * 的内容。状态名由调用方给（D3D9Lost.h 的 DeviceStateName：ok、lost、removed），
 * 空串或 NULL 写 unknown。
 *
 * 这一项回答"入口的返回码是不是程序退出的原因"的另一半：运行时把设备置成丢失或
 * 移除之后，之后的入口都回 D3DDDIERR_DEVICEREMOVED，应用看到的
 * TestCooperativeLevel 才可能不是 S_OK；state=ok 时运行时没有理由把设备报成
 * 丢失，驱动也没有挡过入口，程序是照自己的判断退出的。程序呈现一帧就自行退出
 * （TrackMania）时，这一行是唯一把这两半分开的原文。 */
inline void
ExitTraceFormatWithState(const ExitTrace *trace, const char *device_state,
                         char *buf, size_t size)
{
   size_t used;
   int written;

   if (!buf || size == 0)
      return;
   written = snprintf(buf, size, "state=%s ",
                      (device_state && device_state[0]) ? device_state
                                                        : "unknown");
   if (written < 0)
      return;
   used = (size_t)written < size ? (size_t)written : size - 1;
   if (used + 1 < size)
      ExitTraceFormat(trace, buf + used, size - used);
}

/* 进程内共用的一份。inline 函数的静态局部在 C++ 里跨翻译单元只有一份，所以
 * 任何包含本头的文件（D3D9Resource.cpp、D3D9Query.cpp 等）记的都是同一份，
 * 不必把实例放到设备结构里。 */
inline ExitTrace &
ExitTraceShared(void)
{
   static ExitTrace trace = {};
   return trace;
}

} /* namespace d3d10umd_d9lock */

#endif /* D3D10UMD_D3D9_LOCK_H */
