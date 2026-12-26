/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * d3d10umd 前端 ↔ panfrost 的上下文同步口（只 Windows，CSF 架构）。
 * 前端只有 pipe_context*，组 id / VM fence / 屏障 fence 都在 panfrost_context 里，
 * 所以开这一个口；纯软件构建里前端由 meson 编入 PanfrostStubs.c（包含本头，
 * 空实现返回 -ENOSYS）。本头只用标准类型，前端可直接 include。
 *
 *   QUERY     只读：本上下文最后一次提交的 VM 时间线点与 fence 当前值（不进内核）。
 *   BARRIER   上下文时间线屏障（pan_wddm_fence_context_barrier）：在本上下文上排
 *             软件信号包、CPU 等它到点。用于 CPU 读写共享表面之前——运行时 / OS
 *             为共享表面插的 GPU 等待落在上下文上，CPU 拷贝不排队就绕过它们。
 *   WAIT_IDLE CPU 等本上下文已提交的全部 GPU 工作完成（ctx fence 到 ctx point）。
 *             只给实验开关用，不是正式路径。
 *
 * 返回：0；-ENOSYS = 没有这条路（非 CSF、组未建 / 已丢失、纯软件构建）；
 * -ETIMEDOUT；-ENODEV（设备丢失 / TDR 饱和）；-ENOMEM（屏障 fence 无法创建）；-1。
 */
// 文档：D3D-GAL-FLUSH、UMC-KMOD-SYNC

#ifndef PAN_WDDM_SYNC_H
#define PAN_WDDM_SYNC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct pipe_context;

enum panfrost_wddm_sync_op {
   PANFROST_WDDM_SYNC_QUERY = 0,
   PANFROST_WDDM_SYNC_BARRIER = 1,
   PANFROST_WDDM_SYNC_WAIT_IDLE = 2,
};

struct panfrost_wddm_sync_info {
   uint32_t group;           /* 组 id（kmod 层 32 位 id；0 = 没有组） */
   uint32_t fence_handle;    /* BARRIER：屏障 fence 句柄；其余：VM fence 句柄 */
   uint64_t submit_point;    /* 本上下文最后一次提交的 VM 时间线点（0 = 没提交过） */
   uint64_t completed;       /* 调用返回前读到的 VM fence 当前值 */
   uint64_t barrier_value;   /* BARRIER：本次信号 / 等待的值；其余 0 */
   uint64_t wait_ns;         /* BARRIER / WAIT_IDLE：调用耗时（含信号回调） */
};

/* timeout_ns 是相对时长（只 BARRIER / WAIT_IDLE 用）；info 可为 NULL */
int panfrost_wddm_context_sync(struct pipe_context *pctx,
                               enum panfrost_wddm_sync_op op,
                               uint64_t timeout_ns,
                               struct panfrost_wddm_sync_info *info);

#ifdef __cplusplus
}
#endif

#endif /* PAN_WDDM_SYNC_H */
