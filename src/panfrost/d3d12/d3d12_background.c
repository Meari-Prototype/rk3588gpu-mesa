/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 后台编译排队助手与 pfnSetBackgroundProcessingMode 的实现。
 *
 * 工作项所有权约定：
 *   - 每个提交成功前分配一个工作项控制块，初始引用计数为 2（提交方一份、运行时的
 *     执行或取消回调各占共用的一份）与原子状态 PENDING。
 *   - 负载副本经 ops->clone 生成后完全交给工作项；ops->run 执行完毕后或
 *     ops->cancel 被运行时调用时把状态从 PENDING 原子改写为 RAN 或 CANCELLED，
 *     随即调 ops->drop 释放副本、递增对应计数并释放运行时持有的那份引用。
 *   - 排队前记下 queuing=1 与 submit_tid；若运行时在 pfnQueueBackgroundProcessingWorkCb
 *     调用期间直接在当前线程同步调取消回调，cancel_cb 记下 cancelled_while_queuing=1，
 *     提交方返回后据该标记退回 RUN_INLINE 让调用方本地补做。异步运行在不同线程上
 *     的取消回调 submit_tid 不相符（且调用返回后 queuing 清 0），不会误记为排队期
 *     间被取消。
 *   - 引用计数归零的一方释放工作项本身。若排队回调返回失败码，运行时不持有工作项，
 *     提交方收回队列计数、释放副本与工作项，返回 RUN_INLINE。
 *
 * 文档：D12-LOAD-BGP
 */

#include "d3d12_background.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_log.h"
#include "util/u_atomic.h"

enum d3d12_bgp_item_state {
   D3D12_BGP_ITEM_PENDING = 0,
   D3D12_BGP_ITEM_RAN = 1,
   D3D12_BGP_ITEM_CANCELLED = 2,
};

struct d3d12_bgp_item {
   struct d3d12_device *dev;
   struct d3d12_bgp_ops ops;
   void *copy;
   int32_t refs;
   int32_t state;
   int32_t queuing;
   DWORD submit_tid;
   int32_t cancelled_while_queuing;
};

static int32_t d3d12_bgp_live_items;
static int32_t d3d12_bgp_test_alloc_fail;

static const char *
bgp_mode_name(D3D12DDI_BACKGROUND_PROCESSING_MODE_0062 mode)
{
   switch (mode) {
   case D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOWED:
      return "ALLOWED";
   case D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOW_INTRUSIVE_MEASUREMENTS:
      return "ALLOW_INTRUSIVE_MEASUREMENTS";
   case D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_DISABLE_BACKGROUND_WORK:
      return "DISABLE_BACKGROUND_WORK";
   case D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_DISABLE_ALL_PROFILING:
      return "DISABLE_ALL_PROFILING";
   default:
      return "UNKNOWN";
   }
}

static const char *
bgp_action_name(D3D12DDI_MEASUREMENTS_ACTION_0062 action)
{
   switch (action) {
   case D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL:
      return "KEEP_ALL";
   case D3D12DDI_MEASUREMENTS_ACTION_0062_COMMIT_RESULTS:
      return "COMMIT_RESULTS";
   case D3D12DDI_MEASUREMENTS_ACTION_0062_COMMIT_RESULTS_HIGH_PRIORITY:
      return "COMMIT_RESULTS_HIGH_PRIORITY";
   case D3D12DDI_MEASUREMENTS_ACTION_0062_DISCARD_PREVIOUS:
      return "DISCARD_PREVIOUS";
   default:
      return "UNKNOWN";
   }
}

static void
bgp_item_free(struct d3d12_bgp_item *item)
{
   p_atomic_dec(&d3d12_bgp_live_items);
   free(item);
}

static void
bgp_item_release(struct d3d12_bgp_item *item)
{
   if (p_atomic_dec_zero(&item->refs))
      bgp_item_free(item);
}

/* 运行时执行回调：只在 PENDING -> RAN 成功转换时执行并释放副本，最后交还引用。 */
static void APIENTRY
bgp_run_cb(void *pContext)
{
   struct d3d12_bgp_item *item = (struct d3d12_bgp_item *)pContext;

   if (!item)
      return;

   if (p_atomic_cmpxchg(&item->state, D3D12_BGP_ITEM_PENDING,
                        D3D12_BGP_ITEM_RAN) == D3D12_BGP_ITEM_PENDING) {
      item->ops.run(item->dev, item->copy);
      item->ops.drop(item->copy);
      p_atomic_inc(&item->dev->bgp.ran);
   }
   bgp_item_release(item);
}

/* 运行时取消回调：若在本线程排队调用期间同步触发则记录，只释放副本并计数
 * cancelled，不碰设备的其余状态，最后交还引用。 */
static void APIENTRY
bgp_cancel_cb(void *pContext)
{
   struct d3d12_bgp_item *item = (struct d3d12_bgp_item *)pContext;

   if (!item)
      return;

   if (p_atomic_read(&item->queuing) != 0 &&
       item->submit_tid == GetCurrentThreadId()) {
      p_atomic_set(&item->cancelled_while_queuing, 1);
   }

   if (p_atomic_cmpxchg(&item->state, D3D12_BGP_ITEM_PENDING,
                        D3D12_BGP_ITEM_CANCELLED) == D3D12_BGP_ITEM_PENDING) {
      item->ops.drop(item->copy);
      p_atomic_inc(&item->dev->bgp.cancelled);
   }
   bgp_item_release(item);
}

void
d3d12_bgp_init(struct d3d12_device *dev)
{
   char sw[16];
   DWORD len;

   if (!dev)
      return;

   memset(&dev->bgp, 0, sizeof(dev->bgp));
   p_atomic_set(&dev->bgp.mode,
                (int32_t)D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_ALLOWED);
   p_atomic_set(&dev->bgp.action,
                (int32_t)D3D12DDI_MEASUREMENTS_ACTION_0062_KEEP_ALL);

   len = GetEnvironmentVariableA("RK_D3D12_BGP", sw, sizeof(sw));
   if (len == 1 && sw[0] == '0') {
      dev->bgp.disabled_by_switch = true;
      D3D12_LOG_ONCE("bgp disabled by switch",
                     "background processing disabled by RK_D3D12_BGP=0");
   }

   if (dev->um_callbacks.pfnQueueBackgroundProcessingWorkCb != NULL) {
      d3d12_log("d3d12_bgp_init: device %p "
                "pfnQueueBackgroundProcessingWorkCb=%p",
                (void *)dev,
                (void *)(uintptr_t)dev->um_callbacks
                   .pfnQueueBackgroundProcessingWorkCb);
   } else {
      d3d12_log("d3d12_bgp_init: device %p "
                "pfnQueueBackgroundProcessingWorkCb is NULL "
                "(background work will run inline)",
                (void *)dev);
   }
}

void
d3d12_bgp_finish(struct d3d12_device *dev)
{
   int32_t queued, ran, cancelled, inline_total;
   int32_t in_switch, in_no_cb, in_mode, in_mem, in_fail, in_cancel_q;
   int64_t diff;

   if (!dev)
      return;

   queued = p_atomic_read(&dev->bgp.queued);
   ran = p_atomic_read(&dev->bgp.ran);
   cancelled = p_atomic_read(&dev->bgp.cancelled);
   inline_total = p_atomic_read(&dev->bgp.inline_total);
   in_switch = p_atomic_read(&dev->bgp.inline_switch);
   in_no_cb = p_atomic_read(&dev->bgp.inline_no_callback);
   in_mode = p_atomic_read(&dev->bgp.inline_disabled_mode);
   in_mem = p_atomic_read(&dev->bgp.inline_no_memory);
   in_fail = p_atomic_read(&dev->bgp.inline_queue_failed);
   in_cancel_q = p_atomic_read(&dev->bgp.inline_cancelled_while_queuing);

   d3d12_log("d3d12_bgp_finish: device %p background work: queued %d, ran %d, "
             "cancelled %d, inline %d (switch %d, no callback %d, "
             "disabled mode %d, no memory %d, queue failed %d, "
             "cancelled while queuing %d)",
             (void *)dev, (int)queued, (int)ran, (int)cancelled,
             (int)inline_total, (int)in_switch, (int)in_no_cb, (int)in_mode,
             (int)in_mem, (int)in_fail, (int)in_cancel_q);

   diff = (int64_t)queued - (int64_t)ran - (int64_t)cancelled;
   if (diff != 0) {
      d3d12_log("d3d12_bgp_finish: device %p incomplete background work items "
                "at destroy (queued=%d, ran=%d, cancelled=%d, diff=%lld): "
                "not waiting or freeing pending items",
                (void *)dev, (int)queued, (int)ran, (int)cancelled,
                (long long)diff);
   }
}

enum d3d12_bgp_submit_result
d3d12_bgp_submit(struct d3d12_device *dev, const struct d3d12_bgp_ops *ops,
                 void *payload)
{
   struct d3d12_bgp_item *item;
   int32_t mode;
   void *copy;
   HRESULT hr;

   if (!dev || !ops || !ops->clone || !ops->run || !ops->drop) {
      D3D12_LOG_ONCE("invalid submit args",
                     "d3d12_bgp_submit: invalid argument (dev=%p ops=%p)",
                     (void *)dev, (const void *)ops);
      return D3D12_BGP_RUN_INLINE;
   }

   if (dev->bgp.disabled_by_switch) {
      p_atomic_inc(&dev->bgp.inline_total);
      p_atomic_inc(&dev->bgp.inline_switch);
      return D3D12_BGP_RUN_INLINE;
   }

   if (dev->um_callbacks.pfnQueueBackgroundProcessingWorkCb == NULL) {
      p_atomic_inc(&dev->bgp.inline_total);
      p_atomic_inc(&dev->bgp.inline_no_callback);
      return D3D12_BGP_RUN_INLINE;
   }

   mode = p_atomic_read(&dev->bgp.mode);
   if (mode ==
          (int32_t)
             D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_DISABLE_BACKGROUND_WORK ||
       mode ==
          (int32_t)D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_DISABLE_ALL_PROFILING) {
      p_atomic_inc(&dev->bgp.inline_total);
      p_atomic_inc(&dev->bgp.inline_disabled_mode);
      return D3D12_BGP_RUN_INLINE;
   }

   if (p_atomic_read(&d3d12_bgp_test_alloc_fail) != 0)
      item = NULL;
   else
      item = (struct d3d12_bgp_item *)malloc(sizeof(*item));

   if (!item) {
      p_atomic_inc(&dev->bgp.inline_total);
      p_atomic_inc(&dev->bgp.inline_no_memory);
      return D3D12_BGP_RUN_INLINE;
   }
   p_atomic_inc(&d3d12_bgp_live_items);

   copy = ops->clone(payload);
   if (!copy) {
      bgp_item_free(item);
      p_atomic_inc(&dev->bgp.inline_total);
      p_atomic_inc(&dev->bgp.inline_no_memory);
      return D3D12_BGP_RUN_INLINE;
   }

   item->dev = dev;
   item->ops = *ops;
   item->copy = copy;
   p_atomic_set(&item->refs, 2);
   p_atomic_set(&item->state, D3D12_BGP_ITEM_PENDING);
   p_atomic_set(&item->queuing, 1);
   item->submit_tid = GetCurrentThreadId();
   p_atomic_set(&item->cancelled_while_queuing, 0);

   p_atomic_inc(&dev->bgp.queued);
   hr = dev->um_callbacks.pfnQueueBackgroundProcessingWorkCb(
      dev->hRTDevice, bgp_run_cb, bgp_cancel_cb, item);
   p_atomic_set(&item->queuing, 0);

   if (FAILED(hr)) {
      p_atomic_dec(&dev->bgp.queued);
      p_atomic_inc(&dev->bgp.inline_total);
      p_atomic_inc(&dev->bgp.inline_queue_failed);
      d3d12_log_once("d3d12_bgp_submit", "queue failed",
                     "d3d12_bgp_submit: pfnQueueBackgroundProcessingWorkCb "
                     "failed (hr=0x%08x), device %p, running work inline",
                     (unsigned)hr, (void *)dev);
      item->ops.drop(item->copy);
      bgp_item_free(item);
      return D3D12_BGP_RUN_INLINE;
   }

   if (p_atomic_read(&item->cancelled_while_queuing) != 0) {
      p_atomic_inc(&dev->bgp.inline_total);
      p_atomic_inc(&dev->bgp.inline_cancelled_while_queuing);
      bgp_item_release(item);
      return D3D12_BGP_RUN_INLINE;
   }

   bgp_item_release(item);
   return D3D12_BGP_QUEUED;
}

void APIENTRY
d3d12_bgp_set_mode(D3D12DDI_HDEVICE hDevice,
                   D3D12DDI_BACKGROUND_PROCESSING_MODE_0062 Mode,
                   D3D12DDI_MEASUREMENTS_ACTION_0062 MeasurementsAction,
                   BOOL *pbFurtherMeasurementsDesired)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   char key[48];

   if (!dev) {
      D3D12_LOG_ONCE("null device",
                     "pfnSetBackgroundProcessingMode: invalid argument: "
                     "device NULL, ignored");
      return;
   }

   if (pbFurtherMeasurementsDesired != NULL) {
      *pbFurtherMeasurementsDesired = FALSE;
   } else {
      D3D12_LOG_ONCE("null pbFurtherMeasurementsDesired",
                     "pfnSetBackgroundProcessingMode: invalid argument: "
                     "device %p pbFurtherMeasurementsDesired=NULL, continuing",
                     (void *)dev);
   }

   if ((unsigned)Mode >
       (unsigned)D3D12DDI_BACKGROUND_PROCESSING_MODE_0062_DISABLE_ALL_PROFILING) {
      snprintf(key, sizeof(key), "invalid mode %u", (unsigned)Mode);
      d3d12_log_once("pfnSetBackgroundProcessingMode", key,
                     "pfnSetBackgroundProcessingMode: invalid argument: "
                     "device %p Mode=%u (expected 0..3), mode unchanged",
                     (void *)dev, (unsigned)Mode);
      return;
   }

   if ((unsigned)MeasurementsAction >
       (unsigned)D3D12DDI_MEASUREMENTS_ACTION_0062_DISCARD_PREVIOUS) {
      snprintf(key, sizeof(key), "invalid action %u",
               (unsigned)MeasurementsAction);
      d3d12_log_once("pfnSetBackgroundProcessingMode", key,
                     "pfnSetBackgroundProcessingMode: invalid argument: "
                     "device %p MeasurementsAction=%u (expected 0..3), "
                     "action unchanged",
                     (void *)dev, (unsigned)MeasurementsAction);
      return;
   }

   p_atomic_set(&dev->bgp.mode, (int32_t)Mode);
   p_atomic_set(&dev->bgp.action, (int32_t)MeasurementsAction);

   snprintf(key, sizeof(key), "mode %u action %u", (unsigned)Mode,
            (unsigned)MeasurementsAction);
   d3d12_log_first("pfnSetBackgroundProcessingMode", key,
                   "pfnSetBackgroundProcessingMode: device %p mode %s(%u) "
                   "action %s(%u), further measurements desired = FALSE",
                   (void *)dev, bgp_mode_name(Mode), (unsigned)Mode,
                   bgp_action_name(MeasurementsAction),
                   (unsigned)MeasurementsAction);
}

int32_t
d3d12_bgp_live_items_for_test(void)
{
   return p_atomic_read(&d3d12_bgp_live_items);
}

void
d3d12_bgp_set_test_alloc_fail(int fail)
{
   p_atomic_set(&d3d12_bgp_test_alloc_fail, fail ? 1 : 0);
}
