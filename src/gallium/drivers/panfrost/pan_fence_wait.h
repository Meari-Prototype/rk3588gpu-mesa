/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 一次等待的判定：fence 到没到点、设备是不是丢了。pan_fence.c 的
 * panfrost_fence_finish 与 pan_fence_wait_test 调同一份。
 *
 * 与 Windows 头无关：x64 主机单测在 linux 口径的编译选项下也能编。
 */
// 文档：D3D-GAL-FLUSH

#ifndef PAN_FENCE_WAIT_H
#define PAN_FENCE_WAIT_H

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

/* dxgkrnl 在 TDR 时把被 TDR 上下文的 monitored fence 一律置 UINT64_MAX
 * （NoSignalMaxValueOnTdr=0）。与 pan_wddm_fence.h 的 PAN_WDDM_FENCE_TDR_VALUE
 * 同值；这里单独写一份，避免判定依赖 WDDM 头。 */
#define PAN_FENCE_WAIT_TDR_VALUE UINT64_MAX

/* 无限等待的绝对时限。与 util/os_time.h 的 OS_TIMEOUT_INFINITE 同值；本头不包含
 * util、主机单测也不链接它，这里单独写一份。 */
#define PAN_FENCE_WAIT_INFINITE UINT64_MAX

enum pan_fence_wait_verdict {
   /* 这条 fence 上的工作已经完成，调用方可以读结果 */
   PAN_FENCE_WAIT_COMPLETE,
   /* 还没完成；调用方继续等 */
   PAN_FENCE_WAIT_PENDING,
   /* 设备丢失，或这条 fence 对应的提交已经失败：结果不可读，调用方要报错，
    * 不能当完成去读输出缓冲 */
   PAN_FENCE_WAIT_LOST,
};

struct pan_fence_wait_input {
   /* 建 fence 时上下文已经记过提交失败（或上下文已丢失） */
   bool fence_error;
   /* 等待点。0 = 本上下文从未成功提交，没有可等的东西 */
   uint64_t point;
   /* fence 的当前值（查询路径传入；等待路径传等待结束时的读数） */
   uint64_t current;
   /* CPU 等待的返回值。只查不等的调用传 0 */
   int ret;
};

static inline enum pan_fence_wait_verdict
pan_fence_wait_verdict(const struct pan_fence_wait_input *in)
{
   /* 设备丢失优先。三条都说明"这条 fence 永远不会到点，或对应的提交已经没
    * 有结果"：上下文已记失败、内核返回 -ENODEV、栅栏是 TDR 饱和值。
    * 不把 -ENODEV 当完成（zink 同款），调用方随后读回未写入的输出 */
   if (in->fence_error || in->ret == -ENODEV ||
       in->current == PAN_FENCE_WAIT_TDR_VALUE)
      return PAN_FENCE_WAIT_LOST;

   /* 从未成功提交过：没有工作可等。空刷新在这一条上返回"完成" */
   if (in->point == 0)
      return PAN_FENCE_WAIT_COMPLETE;

   /* 只有栅栏的值真的到点才算完成。CPU 等待返回 0 但读数没到点时（别的上下文
    * 读过同一个栅栏值、或调用方把旧快照拿来等）不算完成 */
   if (in->current >= in->point)
      return PAN_FENCE_WAIT_COMPLETE;

   return PAN_FENCE_WAIT_PENDING;
}

/* 相对时限换绝对时限，饱和加。与 src/util/os_time.c 的 os_time_get_absolute_timeout
 * 同一口径：时限本身是无限（OS_TIMEOUT_INFINITE）或大于 INT64_MAX、或者 t0 加上它
 * 超过 INT64_MAX 时回无限，否则回和。
 *
 * 不直接写 t0 + timeout_ns 的原因：时限为无限时（前端交 OS_TIMEOUT_INFINITE 要等
 * 空闲的那一次，panfrost_wddm_context_sync 的 WAIT_IDLE）和回绕成 t0 - 1，等待当场
 * 超时，什么都没等。48 位地址与 64 位时间线点都可能取到接近 INT64_MAX 的值，因此
 * 按无符号相加之后再判没有意义，要在加之前判。 */
static inline uint64_t
pan_abs_timeout_sat(uint64_t t0, uint64_t timeout_ns)
{
   if (timeout_ns == PAN_FENCE_WAIT_INFINITE || timeout_ns > INT64_MAX)
      return PAN_FENCE_WAIT_INFINITE;

   if (t0 > (uint64_t)INT64_MAX - timeout_ns)
      return PAN_FENCE_WAIT_INFINITE;

   return t0 + timeout_ns;
}

/* 本上下文提交栅栏的等待（panfrost_wait_context_fence）拿到一次等待结果之后
 * 该做什么。与 pan_fence_wait_verdict 同一份判定，只把"未完成"分成两种：
 *   - CPU 等待回了 0、但栅栏读数还没到点：信号已排进去，读数落地要一点时间，
 *     接着等（不把"返回 0"当完成——读回路径据此在作业写完之前读，读到预填值）；
 *   - CPU 等待回了非 0（超时、设备丢失）：原样返回。
 * 为什么不能只看 CPU 等待的返回码：pan_wddm_fence_wait_from_cpu 只复核 TDR 饱和
 * 值，不复核读数是否到点；pan_fence_wait_test 的 pending_cases 里就有"等待返回 0
 * 而读数落后于点"这一组。panfrost_fence_finish 走同一份判定，上下文栅栏的等待
 * 也必须走它。 */
enum pan_context_fence_wait_action {
   /* 到点，或者本上下文从未提交（点 0） */
   PAN_CONTEXT_FENCE_WAIT_DONE,
   /* CPU 等待返回 0 但读数还没到点：信号已排队，再等一轮 */
   PAN_CONTEXT_FENCE_WAIT_RETRY,
   /* 设备丢失、提交失败，或等待回了超时一类的错误：调用方按失败处理 */
   PAN_CONTEXT_FENCE_WAIT_FAIL,
};

static inline enum pan_context_fence_wait_action
pan_context_fence_wait_action(const struct pan_fence_wait_input *in)
{
   switch (pan_fence_wait_verdict(in)) {
   case PAN_FENCE_WAIT_COMPLETE:
      return PAN_CONTEXT_FENCE_WAIT_DONE;
   case PAN_FENCE_WAIT_LOST:
      return PAN_CONTEXT_FENCE_WAIT_FAIL;
   case PAN_FENCE_WAIT_PENDING:
      return in->ret == 0 ? PAN_CONTEXT_FENCE_WAIT_RETRY
                          : PAN_CONTEXT_FENCE_WAIT_FAIL;
   }

   return PAN_CONTEXT_FENCE_WAIT_FAIL;
}

/* panfrost_fence_finish 在有限或无限时限那一路，一轮 CPU 等待之后要不要再等一轮。
 * 会再等的只有一种情形，与 panfrost_wait_context_fence 的 RETRY 相同：等待返回 0 而
 * 读数还没到点，说明信号已经排进去、落地只差一点时间，让出 CPU 再等一轮；时限是
 * 有限且已到时就不再等。其余一律不再等：
 *   - 判定为完成或设备丢失（含 -ENODEV 与 TDR 饱和值，见 pan_fence_wait_verdict）；
 *   - 等待回了非 0。有限时限的超时 -ETIMEDOUT 是正常结果，原样按"未完成"返回，
 *     不当设备丢失（pan_context_fence_wait_action 把非 0 一律归失败，那是上下文
 *     栅栏等待的口径：那里等的是已经交到 GPU 的作业，错了要按失败上报）。
 *
 * 只等一次就按判定收尾：等待返回 0 而读数落后时返回 false，调用方给的是无限等待也
 * 拿到"未完成"。 */
static inline bool
pan_fence_wait_should_retry(const struct pan_fence_wait_input *in,
                            uint64_t now_ns, uint64_t abs_timeout_ns)
{
   if (pan_fence_wait_verdict(in) != PAN_FENCE_WAIT_PENDING)
      return false;
   if (in->ret != 0)
      return false;
   if (abs_timeout_ns != PAN_FENCE_WAIT_INFINITE && now_ns >= abs_timeout_ns)
      return false;

   return true;
}

/* 谁在等本上下文的提交栅栏。两类等待对"上下文记过提交失败"的处理不同：
 *   - 前端与读回等的是"调用方交下来的全部工作"，其中失败那一批从未执行；当前
 *     点可能是上一次已到点的值，等它会当场成功，所以见标记即报设备丢失；
 *   - 驱动自己等"已经交到 GPU 的工作"：重建时的 init 批（点是它自己的信号点），
 *     以及拆上下文之前的在途批（点是最后一次成功提交的信号点）。这两处只看读数。
 *     init 批若也见标记就失败，提交失败之后的每次重建都会在这一步失败，上下文
 *     永远丢失（上游的组故障本可恢复）；拆上下文若见标记就不等，在途批还在用
 *     tiler heap 时 heap 就被销毁。
 * 失败标记本身不在这里清：它仍由下一份快照带走（pan_fence_snapshot_take_failure）。 */
enum pan_context_fence_waiter {
   PAN_CONTEXT_FENCE_WAITER_CALLER,
   PAN_CONTEXT_FENCE_WAITER_SUBMITTED_WORK,
};

/* 这次等待要不要不等就按设备丢失返回 */
static inline bool
pan_context_fence_wait_fails_early(bool submit_failed,
                                   enum pan_context_fence_waiter waiter)
{
   return submit_failed && waiter == PAN_CONTEXT_FENCE_WAITER_CALLER;
}

/* 建 fence 时要不要打"这次提交没有结果"的标记。上下文记过提交失败，或上下文
 * 已经丢失（reinit 失败：组号、tiler heap 句柄已清零，建批入口早退）时都要打：
 * 这种快照的等待点可能是上一次已到点的值，拿它去等会当场"成功" */
static inline bool
pan_fence_snapshot_has_error(bool submit_failed, bool context_is_init)
{
   return submit_failed || !context_is_init;
}

/* 建快照时把"未上报的失败"交给这份快照。上下文丢失（is_init 假）是持续状态：
 * 快照恒带 error，标记不动。否则取上下文上的标记并清掉——这一次失败已经随快照
 * 报给调用方，之后新交出的快照只代表新提交的工作。重建成功的 init 批不清标记，
 * 否则"先失败、后重建成功"的同一 Flush 会交出不带 error 的快照，失败批的事件
 * 按成功上报 */
static inline bool
pan_fence_snapshot_take_failure(bool *submit_failed, bool context_is_init)
{
   if (!context_is_init)
      return true;

   const bool error = *submit_failed;

   *submit_failed = false;
   return error;
}

#endif /* PAN_FENCE_WAIT_H */
