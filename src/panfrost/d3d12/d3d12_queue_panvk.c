/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 文档：D12-PVK-DEV
 *
 * 设备后端表的队列一节与呈现一项：建一条 PanVK GPU 队列、拆一条、把一批命令缓冲
 * 交给它，读内部设备的时间戳频率与当前计数，问 kmod 设备是否已被标成移除，
 * 以及取队列的呈现句柄。前端
 * （d3d12_queue.c）经这张表调 PanVK 一侧的入口，本文件只做五件事：
 *
 * - queue_create 在传输的按队列区段内调 panvk_d3d12_internal_queue_create：先
 *   用这条队列的运行时命令队列句柄调 pan_wddm_xport_d3d12_queue_begin，建完调
 *   _end。核心层建上下文时据此认出上下文属于哪个队列（模块文档
 *   rk3588gpu-win/docs/d3d12/backend/transport/）。
 * - queue_destroy 与 queue_submit 转给 PanVK 一侧的入口，不另加锁：同一条队列的
 *   建、拆与提交由前端的队列对象串行化。queue_destroy 把调用方的 skip_wait 原样
 *   交给 PanVK 一侧（为真时不 CPU 等到最后一个提交点），并交回等待那一步的结果；
 *   queue_submit 连同本批要初始化的时间戳查询池一起转交，初始化命令由 PanVK 一侧
 *   录进队列自有的命令缓冲。
 * - timestamp_info 转给 PanVK 一侧的时间戳入口，供队列建成行使用；取不到时
 *   返回假，由 PanVK 一侧写原因（模块文档 rk3588gpu-win/docs/d3d12/queues/timestamps/）。
 * - device_lost 转给 PanVK 一侧的设备入口：只读 kmod 设备上的移除标志，不进内核、
 *   不发 Escape，也不改设备状态（模块文档 rk3588gpu-win/docs/d3d12/integration/device-removed/）。
 * - queue_present_handles 转给 PanVK 一侧的呈现句柄入口，供翻页呈现填两个出参
 *   （模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/）。只读查询，不改队列与组的状态。
 * - present_blt_register 按设备懒建 Blt 类呈现的拷贝程序，并把它登记给队列的内核
 *   上下文；queue_point_done 按 0 超时查一个提交点是否完成，Blt 呈现的中转资源
 *   据此判旧资源能不能释放（模块文档 rk3588gpu-win/docs/d3d12/present/flip-present/）。
 * - VkResult 折算成 HRESULT 按 d3d12_device_backend.h 队列一节的规则：内存不足折算成
 *   E_OUTOFMEMORY，VK_ERROR_DEVICE_LOST 折算成 DXGI_ERROR_DEVICE_REMOVED，
 *   VK_TIMEOUT 折算成 DXGI_ERROR_WAIT_TIMEOUT，其余失败折算成 E_FAIL。后两个码
 *   只由 queue_submit 与 queue_destroy 交回，都说明最后一次提交不再保证完成。
 *   失败原因由 PanVK 一侧写出，本文件只写步名与返回码。
 *
 * 队列建在内部逻辑设备上，而逻辑设备建时不建队列；拆队列必须早于拆逻辑设备，
 * PanVK 拆设备时看不到这些队列（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/）。
 *
 * 本文件只被 D3D12 驱动编译（src/panfrost/d3d12/meson.build 的一份静态库），
 * Vulkan 驱动那一档的编译单元与产物不因本文件改变。
 */

/* 后端各项的原型、返回码折算、设备检查、句柄与格式换算，以及 PanVK 一侧的接口头
 * panvk_d3d12.h（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）。定义与原型的签名
 * 不一致时编译失败。 */
#include "d3d12_panvk_backend.h"

#include "lib/kmod/pan_wddm_xport.h"

/* 队列两项（提交与拆队列）的 VkResult 折算：这两项要把设备已移除与等待超时
 * 单独交回前端，前端据此置设备的移除标志（d3d12_removed_destroy_marks 与
 * d3d12_removed_submit_report）。其余各项仍用 d3d12_panvk_hr。 */
static HRESULT
d3d12_panvk_queue_hr(VkResult result)
{
   switch (result) {
   case VK_SUCCESS:
      return S_OK;
   case VK_ERROR_OUT_OF_HOST_MEMORY:
   case VK_ERROR_OUT_OF_DEVICE_MEMORY:
      return E_OUTOFMEMORY;
   case VK_ERROR_DEVICE_LOST:
      return DXGI_ERROR_DEVICE_REMOVED;
   case VK_TIMEOUT:
      return DXGI_ERROR_WAIT_TIMEOUT;
   default:
      return E_FAIL;
   }
}

HRESULT
d3d12_panvk_queue_create(struct d3d12_device *dev, void *h_rt_command_queue,
                         uint32_t priority, void **out_queue)
{
   VkResult result;

   if (out_queue != NULL)
      *out_queue = NULL;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (out_queue == NULL) {
      d3d12_log_error("pfnCreateCommandQueue: cannot create the PanVK GPU "
                      "queue: out_queue is NULL, hRTCommandQueue=%p, return "
                      "E_FAIL (0x80004005)",
                      h_rt_command_queue);
      return E_FAIL;
   }

   /* 区段只对登记线程生效，且不可嵌套：前端一次只建一条队列。建上下文时用的
    * 就是这条队列的运行时句柄，拆上下文时传输按组 id 用记下的那一个。 */
   pan_wddm_xport_d3d12_queue_begin(dev->xport_ctx, h_rt_command_queue);
   result = panvk_d3d12_internal_queue_create(
      dev->logical_device, (VkQueueGlobalPriorityKHR)priority,
      (struct panvk_d3d12_queue **)out_queue);
   pan_wddm_xport_d3d12_queue_end(dev->xport_ctx);

   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCreateCommandQueue: cannot create the PanVK GPU "
                      "queue (VkResult %d, HRESULT 0x%08lx), "
                      "hRTCommandQueue=%p, priority %u",
                      (int)result, (unsigned long)d3d12_panvk_hr(result),
                      h_rt_command_queue, priority);
      return d3d12_panvk_hr(result);
   }
   return S_OK;
}

HRESULT
d3d12_panvk_queue_destroy(struct d3d12_device *dev, void *queue, bool skip_wait)
{
   VkResult result;

   (void)dev;

   /* PanVK 一侧按 skip_wait 与 kmod 设备的移除标志决定要不要 CPU 等到最后一个
    * 提交点，再拆 GPU 队列与完成时间线；queue 为 NULL 时什么也不做，回成功。
    * 等待那一步的结果交回前端：设备丢失与超时说明队列不再完成。 */
   result = panvk_d3d12_internal_queue_destroy(queue, skip_wait);
   if (result == VK_ERROR_DEVICE_LOST || result == VK_TIMEOUT) {
      d3d12_log_error("pfnDestroyCommandQueue: queue %p: the CPU wait before "
                      "destroying the queue reported VkResult %d (HRESULT "
                      "0x%08lx, skip_wait %s)", queue, (int)result,
                      (unsigned long)d3d12_panvk_queue_hr(result),
                      skip_wait ? "true" : "false");
   }
   return d3d12_panvk_queue_hr(result);
}

HRESULT
d3d12_panvk_queue_submit(struct d3d12_device *dev, void *queue,
                         void *const *init_query_pools,
                         uint32_t init_query_pool_count,
                         void *const *cmdbufs, uint32_t count,
                         uint64_t *out_point)
{
   VkResult result;

   if (dev == NULL || queue == NULL || out_point == NULL) {
      d3d12_log_error("pfnExecuteCommandLists: cannot submit: device is %s, "
                      "queue is %s, out_point is %s, %u command buffer(s), "
                      "%u query pool(s) to initialize",
                      dev == NULL ? "NULL" : "valid",
                      queue == NULL ? "NULL" : "valid",
                      out_point == NULL ? "NULL" : "valid", count,
                      init_query_pool_count);
      return E_FAIL;
   }

   /* 查询池的初始化在 PanVK 一侧录进队列自有的命令缓冲，放在本批最前面。 */
   result = panvk_d3d12_internal_queue_submit(
      queue, init_query_pools, init_query_pool_count,
      (const VkCommandBuffer *)cmdbufs, count, out_point);

   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnExecuteCommandLists: submit of %u command buffer(s) "
                      "with %u query pool(s) to initialize failed (VkResult "
                      "%d, HRESULT 0x%08lx)",
                      count, init_query_pool_count, (int)result,
                      (unsigned long)d3d12_panvk_queue_hr(result));
      return d3d12_panvk_queue_hr(result);
   }
   return S_OK;
}

HRESULT
d3d12_panvk_queue_submit_markers(
   struct d3d12_device *dev, void *queue, void *const *init_query_pools,
   uint32_t init_query_pool_count, void *const *cmdbufs, uint32_t count,
   const struct pan_wddm_submit_markers *markers, uint64_t *out_point)
{
   VkResult result;

   if (dev == NULL || queue == NULL || out_point == NULL) {
      d3d12_log_error("pfnExecuteCommandLists: cannot submit with markers: "
                      "device is %s, queue is %s, out_point is %s, "
                      "%u command buffer(s), %u query pool(s) to initialize, "
                      "markers is %s",
                      dev == NULL ? "NULL" : "valid",
                      queue == NULL ? "NULL" : "valid",
                      out_point == NULL ? "NULL" : "valid", count,
                      init_query_pool_count,
                      markers == NULL ? "NULL" : "valid");
      return E_FAIL;
   }

   /* 标记数据原样交给 PanVK 一侧：它把数据记进队列对象，分包时只挂在最后一个
    * 提交包上。本入口不读 markers 的内容。 */
   result = panvk_d3d12_internal_queue_submit_markers(
      queue, init_query_pools, init_query_pool_count,
      (const VkCommandBuffer *)cmdbufs, count, markers, out_point);

   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnExecuteCommandLists: submit of %u command buffer(s) "
                      "with %u query pool(s) to initialize and %s markers "
                      "failed (VkResult %d, HRESULT 0x%08lx)",
                      count, init_query_pool_count,
                      markers == NULL ? "no" : "the", (int)result,
                      (unsigned long)d3d12_panvk_queue_hr(result));
      return d3d12_panvk_queue_hr(result);
   }
   return S_OK;
}

bool
d3d12_panvk_timestamp_info(struct d3d12_device *dev, uint64_t *out_frequency,
                           uint64_t *out_counter)
{
   if (out_frequency != NULL)
      *out_frequency = 0;
   if (out_counter != NULL)
      *out_counter = 0;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return false;
   if (out_frequency == NULL || out_counter == NULL) {
      d3d12_log_error("pfnCreateCommandQueue: cannot read the timestamp info: "
                      "out_frequency is %s, out_counter is %s",
                      out_frequency == NULL ? "NULL" : "valid",
                      out_counter == NULL ? "NULL" : "valid");
      return false;
   }

   /* 频率与计数都取自 kmod 设备：频率是 DEV_QUERY 报的
    * props.timestamp_frequency，计数是 pan_kmod_query_timestamp 的当前值。取不到
    * 时 PanVK 一侧已经写出原因，本函数只回答取到没取到。 */
   return panvk_d3d12_internal_timestamp_info(
      dev->logical_device, out_frequency, out_counter);
}

bool
d3d12_panvk_device_lost(struct d3d12_device *dev)
{
   /* 只读 kmod 设备上的移除标志：不调 D3D12_PANVK_HAS_DEVICE，那一项的日志按
    * E_FAIL 写，本项答的是真假。设备或逻辑设备不在时按未移除回答：没有设备就没有
    * 移除这件事，调用方照旧走自己的拒绝路径。 */
   if (dev == NULL || dev->logical_device == NULL)
      return false;
   return panvk_d3d12_internal_device_lost(dev->logical_device);
}

HRESULT
d3d12_panvk_queue_present_handles(struct d3d12_device *dev, void *queue,
                                  void **out_rt_context, uint64_t *out_hw_queue,
                                  bool *out_has_hw_queue)
{
   if (out_rt_context != NULL)
      *out_rt_context = NULL;
   if (out_hw_queue != NULL)
      *out_hw_queue = 0;
   if (out_has_hw_queue != NULL)
      *out_has_hw_queue = false;

   if (dev == NULL || queue == NULL || out_rt_context == NULL ||
       out_hw_queue == NULL || out_has_hw_queue == NULL) {
      d3d12_log_error("pfnPresent: cannot read the queue present handles: "
                      "device is %s, queue is %s, out_rt_context is %s, "
                      "out_hw_queue is %s, out_has_hw_queue is %s",
                      dev == NULL ? "NULL" : "valid",
                      queue == NULL ? "NULL" : "valid",
                      out_rt_context == NULL ? "NULL" : "valid",
                      out_hw_queue == NULL ? "NULL" : "valid",
                      out_has_hw_queue == NULL ? "NULL" : "valid");
      return E_FAIL;
   }

   /* PanVK 一侧按队列的内核组号查两项句柄，只读；失败原因由那一侧写出，本函数只
    * 回答返回码。查询没运行完时三个输出已经清零。 */
   if (!panvk_d3d12_internal_queue_present_handles(
          queue, out_rt_context, out_hw_queue, out_has_hw_queue))
      return E_FAIL;
   return S_OK;
}

/* 取设备的拷贝程序，没有时建。present_kit_lock 只在读写 present_kit 与
 * present_kit_failed 时持有：建要经 PanVK 申请 BO（回调传输下走运行时的
 * pfnAllocateCb），持锁调用会与运行时自己的锁互等。两条队列同时第一次呈现时可能
 * 各建一套，后装上的那一套在锁外拆掉。编译一类失败（VK_ERROR_INITIALIZATION_FAILED，
 * 输入每次相同）之后不再重建；内存不足下一帧再建。 */
static HRESULT
d3d12_panvk_present_kit_get(struct d3d12_device *dev,
                            struct panvk_d3d12_present_kit **out)
{
   struct panvk_d3d12_present_kit *kit, *fresh = NULL;
   bool failed;
   VkResult result;

   *out = NULL;
   AcquireSRWLockExclusive(&dev->present_kit_lock);
   kit = (struct panvk_d3d12_present_kit *)dev->present_kit;
   failed = dev->present_kit_failed;
   ReleaseSRWLockExclusive(&dev->present_kit_lock);
   if (kit != NULL) {
      *out = kit;
      return S_OK;
   }
   if (failed)
      return E_FAIL;

   result = panvk_d3d12_internal_present_kit_create(dev->logical_device, &fresh);
   if (result != VK_SUCCESS) {
      const bool permanent = result == VK_ERROR_INITIALIZATION_FAILED;

      if (permanent) {
         AcquireSRWLockExclusive(&dev->present_kit_lock);
         dev->present_kit_failed = true;
         ReleaseSRWLockExclusive(&dev->present_kit_lock);
      }
      D3D12_LOG_ONCE(permanent ? "present kit not built" : "present kit no memory",
                     "pfnPresent: the present copy program was not built on "
                     "device %p (VkResult %d, HRESULT 0x%08lx); %s",
                     (void *)dev, (int)result,
                     (unsigned long)d3d12_panvk_hr(result),
                     permanent ? "the input is the same every time, it is not "
                                 "built again on this device"
                               : "it is built again at the next blt present");
      return permanent ? E_FAIL : d3d12_panvk_hr(result);
   }

   AcquireSRWLockExclusive(&dev->present_kit_lock);
   if (dev->present_kit == NULL) {
      dev->present_kit = fresh;
      fresh = NULL;
   }
   kit = (struct panvk_d3d12_present_kit *)dev->present_kit;
   ReleaseSRWLockExclusive(&dev->present_kit_lock);
   /* 另一条队列先装上了：这一套还没有登记给任何上下文，直接拆。 */
   panvk_d3d12_internal_present_kit_destroy(fresh);
   *out = kit;
   return S_OK;
}

HRESULT
d3d12_panvk_present_blt_register(struct d3d12_device *dev, void *queue,
                                 uint32_t *out_nt)
{
   struct panvk_d3d12_present_kit *kit;
   uint32_t group;
   VkResult result;
   HRESULT hr;

   if (out_nt != NULL)
      *out_nt = 0;
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (queue == NULL || out_nt == NULL) {
      D3D12_LOG_ONCE("present kit register arguments",
                     "pfnPresent: cannot register the present copy program: "
                     "queue is %s, out_nt is %s",
                     queue == NULL ? "NULL" : "valid",
                     out_nt == NULL ? "NULL" : "valid");
      return E_FAIL;
   }

   hr = d3d12_panvk_present_kit_get(dev, &kit);
   if (FAILED(hr))
      return hr;

   group = panvk_d3d12_internal_queue_group_handle(queue);
   if (group == 0) {
      D3D12_LOG_ONCE("present kit no group",
                     "pfnPresent: queue %p has no kernel group (group 0), the "
                     "present copy program cannot be registered",
                     queue);
      return E_FAIL;
   }
   /* Escape 在锁外发：拷贝程序建好之后只读。 */
   result = panvk_d3d12_internal_present_kit_register(kit, group, out_nt);
   if (result == VK_ERROR_DEVICE_LOST)
      return DXGI_ERROR_DEVICE_REMOVED;
   return result == VK_SUCCESS ? S_OK : d3d12_panvk_hr(result);
}

HRESULT
d3d12_panvk_queue_point_done(struct d3d12_device *dev, void *queue,
                             uint64_t point)
{
   VkResult result;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (queue == NULL) {
      d3d12_log_error("pfnPresent: cannot read a completion point: queue is "
                      "NULL, point %llu", (unsigned long long)point);
      return E_FAIL;
   }
   if (point == 0)
      return S_OK;
   result = panvk_d3d12_internal_queue_wait(queue, point, 0);
   if (result == VK_SUCCESS)
      return S_OK;
   if (result == VK_TIMEOUT)
      return S_FALSE;
   return result == VK_ERROR_DEVICE_LOST ? DXGI_ERROR_DEVICE_REMOVED : E_FAIL;
}

void
d3d12_panvk_present_kit_destroy(struct d3d12_device *dev)
{
   if (dev == NULL)
      return;
   panvk_d3d12_internal_present_kit_destroy(
      (struct panvk_d3d12_present_kit *)dev->present_kit);
   dev->present_kit = NULL;
   dev->present_kit_failed = false;
}
