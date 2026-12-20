/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 后台编译排队助手与模式设置 DDI 入口（设备核心表 pfnSetBackgroundProcessingMode）。
 *
 * 运行时掌握后台编译线程与并发上限，驱动通过核心层回调
 * pfnQueueBackgroundProcessingWorkCb 把优化类工作项交由运行时调度，并经
 * pfnSetBackgroundProcessingMode 接收应用或系统当前的后台处理模式与测量动作。
 * 本驱动不另建后台线程、不做运行时测量（pbFurtherMeasurementsDesired 恒写
 * FALSE），工作项只服务于缓存写入等纯优化路径，任一工作项未排队或被取消都只少一
 * 次优化，不改变渲染或计算结果正确性。
 *
 * 文档：D12-LOAD-BGP
 */

#ifndef D3D12_BACKGROUND_H
#define D3D12_BACKGROUND_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_device;

/* 提交后台工作项的结果：QUEUED 表示已交由运行时调度并在本调用返回时仍待运行时
 * 收尾；RUN_INLINE 表示调用方应在本线程上用原件立即执行（未排队、排队失败或在
 * 排队调用内被运行时同步取消）。 */
enum d3d12_bgp_submit_result {
   D3D12_BGP_QUEUED = 0,
   D3D12_BGP_RUN_INLINE = 1,
};

/* 后台工作项的负载操作表：
 *   - clone：在提交线程上复制一份独立归工作项所有的负载副本；调用方的原件始终
 *     留归调用方，在返回 RUN_INLINE 时继续由调用方本地使用。
 *   - run：在运行时回调线程上执行副本对应的优化工作。
 *   - drop：在执行完成或取消（或排队返回失败）时释放副本；run 与 cancel 至多二
 *     选一执行一次，drop 只会在此处执行一次，不与调用方原件混用。 */
struct d3d12_bgp_ops {
   void *(*clone)(void *payload);
   void (*run)(struct d3d12_device *dev, void *copy);
   void (*drop)(void *copy);
};

/* 内嵌在设备对象里的后台处理状态：模式与最后一次动作按原值作 32 位原子读写，
 * 各路计数同样按 32 位原子计数维护。 */
struct d3d12_bgp_state {
   int32_t mode;
   int32_t action;
   bool disabled_by_switch;
   int32_t queued;
   int32_t ran;
   int32_t cancelled;
   int32_t inline_total;
   int32_t inline_switch;
   int32_t inline_no_callback;
   int32_t inline_disabled_mode;
   int32_t inline_no_memory;
   int32_t inline_queue_failed;
   int32_t inline_cancelled_while_queuing;
};

/* 设备创建成功之后初始化后台处理状态：读取一次 RK_D3D12_BGP 开关并记录核心层
 * 排队回调是否非空。 */
void
d3d12_bgp_init(struct d3d12_device *dev);

/* 销毁设备时输出后台工作汇总，并在 queued - ran - cancelled 不为 0 时写一行
 * 说明；不等待也不释放仍被运行时持有的工作项。 */
void
d3d12_bgp_finish(struct d3d12_device *dev);

/* 向运行时排队一项后台工作或告知调用方退回本线程即时执行。 */
enum d3d12_bgp_submit_result
d3d12_bgp_submit(struct d3d12_device *dev, const struct d3d12_bgp_ops *ops,
                 void *payload);

/* 设备核心表 pfnSetBackgroundProcessingMode 实现入口。 */
void APIENTRY
d3d12_bgp_set_mode(D3D12DDI_HDEVICE hDevice,
                   D3D12DDI_BACKGROUND_PROCESSING_MODE_0062 Mode,
                   D3D12DDI_MEASUREMENTS_ACTION_0062 MeasurementsAction,
                   BOOL *pbFurtherMeasurementsDesired);

/* 单测辅助：返回当前进程内尚未释放的工作项控制块个数，与注入工作项分配失败。 */
int32_t
d3d12_bgp_live_items_for_test(void);

void
d3d12_bgp_set_test_alloc_fail(int fail);

#ifdef __cplusplus
}
#endif

#endif
