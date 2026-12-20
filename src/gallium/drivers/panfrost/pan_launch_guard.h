/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：CMP-CTS-CTS

#ifndef PAN_LAUNCH_GUARD_H
#define PAN_LAUNCH_GUARD_H

#include <stdbool.h>
#include <stdint.h>

/* 计算派发取批之后的判定。
 *
 * 上下文重建失败后 is_init 为假、组句柄清零，panfrost_get_batch_for_fbo 返回
 * 空指针；前置屏障本身也可能在这之前触发重建。这时不能登记资源、编码或提交，
 * 否则以空批次调用 panfrost_batch_add_bo 一类函数读写无效的批次。
 * 因此按提交失败记账，随后交出的栅栏快照带错误，前端不读未写入的缓冲。
 *
 * 判定与 panfrost_launch_grid 共用这一份，x64 主机单测
 * pan_launch_guard_test 逐组断言；输入取开发板 Math 组崩溃前后的状态。
 */
struct pan_launch_guard_input {
   /* panfrost_get_batch_for_fbo 的返回值 */
   const void *batch;
   /* 上下文是否已成功初始化（重建失败后为假） */
   bool is_init;
   /* 组句柄；重建失败后清零，仅用于日志 */
   uint32_t group_handle;
};

enum pan_launch_guard_action {
   PAN_LAUNCH_GUARD_PROCEED = 0,
   PAN_LAUNCH_GUARD_REFUSE,
};

static inline enum pan_launch_guard_action
pan_launch_guard_action(const struct pan_launch_guard_input *in)
{
   return in->batch != NULL ? PAN_LAUNCH_GUARD_PROCEED
                            : PAN_LAUNCH_GUARD_REFUSE;
}

/* 拒绝的原因。空批有两种来源：上下文已丢失（重建失败），或建批时分配失败。
 * 两者都要在日志里写出对象与取值，便于与页错误、组创建失败对照。 */
static inline const char *
pan_launch_guard_refusal_reason(const struct pan_launch_guard_input *in)
{
   return in->is_init ? "batch allocation failed"
                      : "context lost (reinit failed)";
}

#endif
