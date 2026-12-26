/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 * 文档：D12-PVK-DEV
 */

/*
 * 在内部逻辑设备上建拆 PanVK 队列的用例（模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/）。用例由 d3d12_panvk_device_test
 * 在内部逻辑设备建成之后、拆掉之前调用；假 kmod 设备的队列部分见
 * d3d12_fake_kmod_queue.c。
 *
 * 用例分组：
 *   1. 一个组、一个监视栅栏的冒烟用例：建组、建栅栏、GPU 信号、CPU 等待、拆。
 *   2. 三条队列同时建出、各拆一次，优先级取 LOW、MEDIUM、HIGH。
 *   3. 建 20 次、拆 20 次。
 *   4. 失败注入：建上下文与建 tiler heap 各失败一次，假 kmod 的上下文、栅栏、
 *      分配与 tiler heap 的建毁次数配平，没有遗留。
 *   5. 设备后端表的队列三项：经真的 PanVK 后端表建一条队列、提交一次空批、拆掉，
 *      核对假 kmod 的上下文建拆与提交点。
 *   6. 提交：0 个命令缓冲与一个空命令缓冲各提交一次，核对信号点、CPU 等待与
 *      假 kmod 的提交计数；提交失败时核对错误与点不前进。
 *   7. 时间戳：频率为假 kmod 报的 24000000、计数为假 kmod 的当前值；参数为空时
 *      拒绝。
 *   8. 优先级：按 MEDIUM 建一条队列，假 kmod 记下的 RKG_CTX_PRIV.GroupPriority
 *      为 MEDIUM，上下文只建一次、拆一次。
 *   9. 设备移除：注入提交回 STATUS_DEVICE_REMOVED 之后拆队列不再 CPU 等待、
 *      后端交回 DXGI_ERROR_DEVICE_REMOVED；skip_wait 为真时不等、交回 S_OK；
 *      设备丢失一项读每台设备自己的 kmod 标志，旧设备拆掉之后新设备不残留。
 *  10. 视频上下文组（真后端、假 kmod）：四个视频上下文与两条 PanVK 队列（伴随
 *      队列、W 专用队列）的建成、角色次序与拆除次序；W 专用队列的提交与等待；
 *      三项按 WORKER_QUEUE 角色的拒绝；建 W 专用队列失败时的回退。
 *  18. 五个单元都有节点时的解码组：六个视频上下文（主、AUX、两个影子、VDPU121
 *      与 RKJPEGD 各一个影子）与两条 PanVK 队列的次序；六个角色的作业栅栏各自
 *      等到自己的上下文；没有 SHADOW_LEG、SHADOW_JPG 的组拒绝那两个栅栏。
 *  19. 第 5 个视频上下文建失败（VDPU121 的影子）：前四个逆序拆掉、组不留下。
 *  20. 带标记的提交：标记只挂在最后一个提交包上，不带标记的提交不变，零个命令
 *      缓冲时丢弃标记并计一次原因，带初始化查询池时标记不在初始化那一次上。
 *
 * 返回失败数，0 表示全过。
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "util/os_time.h"

#include "panvk_device.h"
#include "panvk_priv_bo.h"

#include "lib/kmod/pan_wddm_kmod.h"
#include "lib/kmod/pan_wddm_kmod_priv.h"
#include "lib/kmod/pan_wddm_fence.h"

#include "panvk_d3d12.h"

#include "d3d12_device.h"
#include "d3d12_log.h"
#include "rk3588gpu_wddm.h"
#include "d3d12_fake_kmod.h"
#include "d3d12_fake_kmod_queue.h"
#include "d3d12_video_backend.h"
#include "d3d12_video_queue_rules.h"

/* 视频上下文的记录（第 13 条用例）：实现与核对在 d3d12_panvk_device_test.c，那里
 * 在假传输的建拆上下文入口外面记下节点序、单元号与句柄。 */
void
d3d12_panvk_device_video_ctx_reset(void);
int
d3d12_panvk_device_video_ctx_create_count(void);
uint32_t
d3d12_panvk_device_video_ctx_create_node(int i);
uint32_t
d3d12_panvk_device_video_ctx_create_unit(int i);
uint64_t
d3d12_panvk_device_video_ctx_create_handle(int i);
int
d3d12_panvk_device_video_ctx_destroy_count(void);
uint64_t
d3d12_panvk_device_video_ctx_destroy_handle(int i);

/* 第 16 条用例的失败注入：第 nth 次建上下文（从 1 起）回 STATUS_INSUFFICIENT_RESOURCES，
 * 实现与理由在 d3d12_panvk_device_test.c 的建上下文记录外面。 */
void
d3d12_panvk_device_fail_context_create_nth(int nth);

/* 与内核同值的返回码：参数无效。失败注入用它让建上下文与建 tiler heap 失败。 */
#define FAKE_STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)

/* 与内核同值的返回码：设备已移除。第 14 条用它注入提交失败，kmod 据此把设备标成
 * 移除；之后这台设备上的 CPU 等待与拆队列按移除处理。 */
#define FAKE_STATUS_DEVICE_REMOVED ((NTSTATUS)0xC00002B6L)

static int failures;

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 日志收集器：第 16 条用例要核对建组失败行（步名与角色）。只在这一条用例期间挂
 * 上；传 NULL 恢复默认输出。 */
static char sink_buf[16 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_log_reset_for_test();
}

static bool
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 建一条队列再拆掉。成功回 true；失败时打印一行并计入 failures。 */
static bool
queue_create_destroy(struct panvk_device *ldev, VkQueueGlobalPriorityKHR priority)
{
   struct panvk_d3d12_queue *queue = NULL;
   VkResult result =
      panvk_d3d12_internal_queue_create(ldev, priority, &queue);

   if (result != VK_SUCCESS || queue == NULL) {
      printf("  FAIL queue create (priority 0x%x): VkResult %d, queue %p\n",
             (unsigned)priority, (int)result, (void *)queue);
      failures++;
      return false;
   }

   panvk_d3d12_internal_queue_destroy(queue, false);
   return true;
}

/* 核对一段操作前后假 kmod 的建毁次数是否配平。kept_allocations 是这段操作里
 * 留在设备内存池中的分配个数：PanVK 的查询池从设备的内存池
 * （device->mempools.rw，panvk_vX_query_pool.c）分内存，池按块向内核要分配，
 * 拆查询池只把内存还给池，块到拆逻辑设备时才释放。 */
static void
queue_stats_balanced_kept(const struct d3d12_fake_kmod_queue_stats *before,
                          const char *what, uint32_t kept_allocations)
{
   const struct d3d12_fake_kmod_queue_stats *after =
      d3d12_fake_kmod_queue_stats();
   char label[160];

   snprintf(label, sizeof(label), "%s: contexts balanced", what);
   CHECK(after->context_creates - before->context_creates ==
            after->context_destroys - before->context_destroys &&
            after->live_contexts == before->live_contexts,
         label);

   snprintf(label, sizeof(label), "%s: fences balanced", what);
   CHECK(after->fence_creates - before->fence_creates ==
            after->fence_destroys - before->fence_destroys,
         label);

   snprintf(label, sizeof(label),
            "%s: allocations balanced (created %u, destroyed %u, kept in the "
            "device memory pool %u)",
            what,
            (unsigned)(after->allocation_creates - before->allocation_creates),
            (unsigned)(after->allocation_destroys -
                       before->allocation_destroys),
            (unsigned)kept_allocations);
   CHECK(after->allocation_creates - before->allocation_creates ==
            after->allocation_destroys - before->allocation_destroys +
               kept_allocations,
         label);

   snprintf(label, sizeof(label), "%s: tiler heaps balanced", what);
   CHECK(after->tiler_heap_creates - before->tiler_heap_creates ==
            after->tiler_heap_destroys - before->tiler_heap_destroys,
         label);
}

static void
queue_stats_balanced(const struct d3d12_fake_kmod_queue_stats *before,
                     const char *what)
{
   queue_stats_balanced_kept(before, what, 0);
}

/* 第 14 条要的第二台及以后各台设备：每台都要有自己的 kmod 设备，移除标志才不
 * 会从上一台带过来。传输表沿用内部逻辑设备上那张：队列部分的假实现是进程内
 * 一份，重置它会把别的设备仍在用的记账清掉；这里只把传输上下文的记账换成下面的
 * 假设备对象。1 MiB 的假映射区放静态区，不放栈上。
 *
 * 成功时经两个输出交出物理设备与逻辑设备；失败时物理设备可能已经建成，由调用方
 * 按 queue_cases_device_destroy 收尾。 */
static struct d3d12_fake_kmod queue_cases_fk;

/* 第 17 条用例的假传输分页点：pending 为真时映射与驻留回 point 作
 * PagingFenceValue，VM 因此记下一个未完成的分页点；completed 写进假分页队列的
 * 已完成值（fence_mem）。为假时映射与驻留都回 0，保持不变。开关设在
 * queue_cases_fk 上：本文件的各台设备都用它作传输上下文，设备的建拆不会清掉
 * 设备建成之后设的开关。 */
static void
queue_cases_fake_paging(bool pending, uint64_t point, uint64_t completed)
{
   queue_cases_fk.paging_pending = pending;
   queue_cases_fk.paging_fence_value = point;
   queue_cases_fk.fence_mem = completed;
}

static bool
queue_cases_device_create(struct panvk_device *source,
                          struct panvk_instance *instance,
                          struct panvk_physical_device **out_phys,
                          struct panvk_device **out_ldev)
{
   const struct pan_wddm_kmod_dev *src = to_wddm_dev(source->kmod.dev);
   struct pan_kmod_dev *kmod;

   *out_phys = NULL;
   *out_ldev = NULL;

   d3d12_fake_kmod_init(&queue_cases_fk);
   queue_cases_fk.props = true;
   kmod = d3d12_fake_kmod_build_dev(&queue_cases_fk, src->xport);
   if (kmod == NULL)
      return false;

   if (panvk_d3d12_internal_physical_device_create(instance, kmod, out_phys) !=
       VK_SUCCESS) {
      pan_kmod_dev_destroy(kmod);
      return false;
   }

   /* 物理设备建成之后 preset 的 kmod 设备归它，失败时由它的销毁路径回收。 */
   return panvk_d3d12_internal_logical_device_create(*out_phys, out_ldev) ==
          VK_SUCCESS;
}

static void
queue_cases_device_destroy(struct panvk_physical_device *phys,
                           struct panvk_device *ldev)
{
   if (ldev != NULL)
      panvk_d3d12_internal_logical_device_destroy(ldev);
   if (phys != NULL)
      panvk_d3d12_internal_physical_device_destroy(phys);
}

/* 在一台设备上建一个命令池并录一张空命令缓冲，供第 14 条经后端表提交一批：
 * 空批不经过内核提交，注入的提交失败因此要用一张命令缓冲。两项都建成时回真。 */
static bool
queue_cases_pool_and_cmdbuf(struct panvk_device *ldev, VkCommandPool *out_pool,
                            VkCommandBuffer *out_cmdbuf)
{
   const VkCommandPoolCreateInfo pool_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
      .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
      .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
   };
   const VkCommandBufferBeginInfo begin_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   const VkDevice device = panvk_device_to_handle(ldev);
   VkCommandBufferAllocateInfo alloc_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
      .commandBufferCount = 1,
   };
   VkResult result;

   *out_pool = VK_NULL_HANDLE;
   *out_cmdbuf = VK_NULL_HANDLE;

   result = ldev->vk.dispatch_table.CreateCommandPool(
      device, &pool_info, NULL, out_pool);
   if (result != VK_SUCCESS)
      return false;

   alloc_info.commandPool = *out_pool;
   result = ldev->vk.dispatch_table.AllocateCommandBuffers(
      device, &alloc_info, out_cmdbuf);
   if (result != VK_SUCCESS)
      goto destroy_pool;

   result = ldev->vk.dispatch_table.BeginCommandBuffer(*out_cmdbuf,
                                                       &begin_info);
   if (result == VK_SUCCESS)
      result = ldev->vk.dispatch_table.EndCommandBuffer(*out_cmdbuf);
   if (result != VK_SUCCESS)
      goto destroy_pool;
   return true;

destroy_pool:
   ldev->vk.dispatch_table.DestroyCommandPool(device, *out_pool, NULL);
   *out_pool = VK_NULL_HANDLE;
   *out_cmdbuf = VK_NULL_HANDLE;
   return false;
}

static void
queue_cases_pool_destroy(struct panvk_device *ldev, VkCommandPool pool)
{
   if (ldev != NULL && pool != VK_NULL_HANDLE)
      ldev->vk.dispatch_table.DestroyCommandPool(
         panvk_device_to_handle(ldev), pool, NULL);
}

/* 第 14 条的一轮：建一台新设备与一条队列，提交一批，按 skip_wait 拆队列，再拆
 * 设备。label 是这一轮在用例表里的步号，拼进核对行的前缀。返回假表示某一步失败
 * （已打印失败行）；失败时仍然把建出来的对象拆掉。 */
static bool
queue_cases_removal_round(struct panvk_device *source,
                          struct panvk_instance *instance, bool skip_wait,
                          const char *label)
{
   extern const struct d3d12_device_backend d3d12_device_backend_panvk;
   const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
   const uint32_t contexts_before = d3d12_fake_kmod_queue_stats()->live_contexts;
   struct panvk_physical_device *phys = NULL;
   struct panvk_device *ldev = NULL;
   struct d3d12_device dev = { 0 };
   void *queue = NULL;
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer cmdbuf = VK_NULL_HANDLE;
   char what[160];
   uint64_t point = 0;
   bool ok = true;
   HRESULT hr;

   if (!queue_cases_device_create(source, instance, &phys, &ldev)) {
      printf("  FAIL %s: a device with its own kmod device was not built\n",
             label);
      failures++;
      queue_cases_device_destroy(phys, ldev);
      return false;
   }
   dev.logical_device = ldev;

   if (!queue_cases_pool_and_cmdbuf(ldev, &pool, &cmdbuf)) {
      printf("  FAIL %s: the command pool or the command buffer was not "
             "built\n", label);
      failures++;
      ok = false;
   }

   if (ok) {
      snprintf(what, sizeof(what), "%s: device_lost is false on a new device",
               label);
      CHECK(!backend->device_lost(&dev), what);

      hr = backend->queue_create(&dev, (void *)0x1234,
                                 (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
                                 &queue);
      snprintf(what, sizeof(what), "%s: backend queue_create built a queue",
               label);
      CHECK(hr == S_OK && queue != NULL, what);
      if (queue == NULL) {
         ok = false;
      } else {
         hr = backend->queue_submit(&dev, queue, NULL, 0,
                                    (void *const *)&cmdbuf, 1, &point);
         snprintf(what, sizeof(what),
                  "%s: backend queue_submit of one command buffer signals "
                  "point 1", label);
         CHECK(hr == S_OK && point == 1, what);

         if (hr == S_OK && point == 1) {
            const uint32_t waits_before =
               d3d12_fake_kmod_queue_stats()->cpu_waits;

            hr = backend->queue_destroy(&dev, queue, skip_wait);
            snprintf(what, sizeof(what),
                     "%s: queue_destroy with skip_wait %s returns S_OK", label,
                     skip_wait ? "true" : "false");
            CHECK(hr == S_OK, what);
            snprintf(what, sizeof(what),
                     "%s: the CPU wait count does not change", label);
            CHECK(d3d12_fake_kmod_queue_stats()->cpu_waits == waits_before,
                  what);
            queue = NULL;
         }
      }
   }

   /* 走到这里时队列应当已经拆掉；前面某一步失败时按 skip_wait 为真补拆一次，
    * 再拆池与设备。 */
   if (queue != NULL)
      backend->queue_destroy(&dev, queue, true);
   queue_cases_pool_destroy(ldev, pool);
   queue_cases_device_destroy(phys, ldev);

   snprintf(what, sizeof(what), "%s: the device left no context behind", label);
   CHECK(d3d12_fake_kmod_queue_stats()->live_contexts == contexts_before, what);
   return ok;
}

int
d3d12_queue_panvk_cases(struct panvk_device *ldev)
{
   const struct d3d12_fake_kmod_queue_stats before =
      *d3d12_fake_kmod_queue_stats();
   struct pan_wddm_group_params params = {
      .group_priority = PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM,
      .queue_count = 1,
      .compute_mask = 0x1,
      .fragment_mask = 0,
      .tiler_mask = 0,
      .max_compute_cores = 1,
      .max_fragment_cores = 0,
      .max_tiler_cores = 0,
   };
   struct pan_wddm_fence fence = { 0 };
   uint32_t hcontext = 0;
   bool complete = false;
   int ret;

   params.queues[0].priority = 1;
   params.queues[0].ringbuf_size = 64 * 1024;

   printf("D12-QUE: PanVK queue cases\n");

   /* 1. 组：一条 PanVK GPU 队列的内核上下文。失败时没有可拆的对象，直接返回。 */
   ret = pan_wddm_kmod_group_create(ldev->kmod.dev, &params, &hcontext);
   CHECK(ret == 0 && hcontext != 0,
         "group created on the internal logical device");
   if (ret != 0 || hcontext == 0)
      return failures;

   /* 2. 监视栅栏：建出来带 CPU 映射。失败时只拆已建成的组。 */
   ret = pan_wddm_fence_create(ldev->kmod.dev, 0, &fence);
   CHECK(ret == 0 && fence.handle != 0 && fence.cpu_va != NULL,
         "monitored fence created with a CPU mapping");
   if (ret != 0 || fence.handle == 0 || fence.cpu_va == NULL)
      goto destroy_group;

   /* 3. GPU 信号立即写值，CPU 等待在快路径上看到它。信号失败时跳过 CPU 等待。 */
   ret = pan_wddm_fence_signal_from_gpu(ldev->kmod.dev, hcontext, &fence, 1);
   CHECK(ret == 0, "GPU signal accepted");
   if (ret != 0)
      goto destroy_fence;

   {
      const uint64_t value = 1;

      ret = pan_wddm_fence_wait_from_cpu(ldev->kmod.dev, 1, &fence, &value,
                                         false, OS_TIMEOUT_INFINITE);
      CHECK(ret == 0, "CPU wait sees the GPU signal");
   }
   complete = true;

destroy_fence:
   /* 4. 拆：先拆栅栏，再拆组 */
   ret = pan_wddm_fence_destroy(ldev->kmod.dev, &fence);
   CHECK(ret == 0, "monitored fence destroyed");

destroy_group:
   pan_wddm_kmod_group_destroy(ldev->kmod.dev, hcontext);

   /* 前面的步骤没有全部走完时，计数核对只会重复报告同一个失败，跳过。 */
   if (!complete)
      return failures;

   /* 5. 假 kmod 的建毁计数配平 */
   {
      const struct d3d12_fake_kmod_queue_stats *after =
         d3d12_fake_kmod_queue_stats();

      CHECK(after->context_creates - before.context_creates == 1,
            "fake kmod saw one context create");
      CHECK(after->context_destroys - before.context_destroys == 1,
            "fake kmod saw one context destroy");
      CHECK(after->live_contexts == before.live_contexts,
            "fake kmod has no context left behind");
      CHECK(after->fence_creates - before.fence_creates == 1,
            "fake kmod saw one fence create");
      CHECK(after->fence_destroys - before.fence_destroys == 1,
            "fake kmod saw one fence destroy");
      CHECK(after->gpu_signals - before.gpu_signals == 1,
            "fake kmod saw one GPU signal");
   }

   /* 6. 三条队列同时建出、各拆一次。三条都建在同一台内部逻辑设备上。 */
   {
      const VkQueueGlobalPriorityKHR priorities[3] = {
         VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR,
         VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
         VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR,
      };
      struct panvk_d3d12_queue *queues[3] = { NULL, NULL, NULL };
      bool all_created = true;

      for (uint32_t i = 0; i < 3; i++) {
         VkResult result = panvk_d3d12_internal_queue_create(
            ldev, priorities[i], &queues[i]);

         if (result != VK_SUCCESS || queues[i] == NULL) {
            printf("  FAIL queue create (priority 0x%x): VkResult %d\n",
                   (unsigned)priorities[i], (int)result);
            failures++;
            all_created = false;
         }
      }
      CHECK(all_created,
            "three queues with LOW, MEDIUM and HIGH priority created together");

      for (uint32_t i = 0; i < 3; i++) {
         if (queues[i] != NULL)
            panvk_d3d12_internal_queue_destroy(queues[i], false);
      }
   }

   /* 7. 建 20 次、拆 20 次。 */
   {
      int failed = 0;

      for (uint32_t i = 0; i < 20; i++) {
         if (!queue_create_destroy(ldev, VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR))
            failed++;
      }
      CHECK(failed == 0, "20 queue create/destroy rounds");
   }

   /* 7b. 优先级：前端一律按 MEDIUM 建队列（DDI 的创建标志只有全局实时一位，
    * 全局实时退回普通）。假 kmod 记下 RKG_CTX_PRIV.GroupPriority 为 MEDIUM，
    * 且每个队列只建一次上下文（没有因 -EACCES 重试）。 */
   {
      const struct d3d12_fake_kmod_queue_stats before_priority =
         *d3d12_fake_kmod_queue_stats();
      struct panvk_d3d12_queue *queue = NULL;
      VkResult result = panvk_d3d12_internal_queue_create(
         ldev, VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &queue);

      CHECK(result == VK_SUCCESS && queue != NULL,
            "queue created for the priority case");
      if (result == VK_SUCCESS && queue != NULL) {
         const struct d3d12_fake_kmod_queue_stats *after =
            d3d12_fake_kmod_queue_stats();

         CHECK(after->last_group_priority == RKG_CTX_PRIO_MEDIUM,
               "fake kmod saw RKG_CTX_PRIV.GroupPriority MEDIUM");
         CHECK(after->context_creates - before_priority.context_creates == 1,
               "the priority queue created one context");

         panvk_d3d12_internal_queue_destroy(queue, false);
         CHECK(d3d12_fake_kmod_queue_stats()->context_destroys -
                     before_priority.context_destroys ==
                  1,
               "the priority queue destroyed one context");
      }
   }

   /* 8. 内部逻辑设备的提交模式是立即提交。 */
   CHECK(ldev->vk.submit_mode == VK_QUEUE_SUBMIT_MODE_IMMEDIATE,
         "the internal logical device submits immediately");

   /* 9. 时间戳：频率取 kmod 的 props.timestamp_frequency，计数取
    * pan_kmod_query_timestamp。假 kmod 的 DEV_QUERY 应答频率 24000000、当前计数
    * 1（d3d12_panvk_device_test.c 的 fake_escape）；计数为 1 说明两项都来自假
    * kmod，而不是调用方填的值。 */
   {
      uint64_t frequency = 0, counter = 0;

      CHECK(panvk_d3d12_internal_timestamp_info(ldev, &frequency, &counter),
            "timestamp info is available");
      CHECK(frequency == 24000000,
            "timestamp frequency is the fake kmod value 24000000");
      CHECK(counter == 1, "timestamp counter is the fake kmod value 1");

      frequency = 123;
      counter = 456;
      CHECK(!panvk_d3d12_internal_timestamp_info(NULL, &frequency, &counter),
            "timestamp info rejects a NULL logical device");
      CHECK(frequency == 0 && counter == 0,
            "a rejected call clears both outputs");
      CHECK(!panvk_d3d12_internal_timestamp_info(ldev, NULL, &counter),
            "timestamp info rejects a NULL out_frequency");
      CHECK(!panvk_d3d12_internal_timestamp_info(ldev, &frequency, NULL),
            "timestamp info rejects a NULL out_counter");
   }

   /* 10. 建上下文失败：没有遗留。 */
   {
      const struct d3d12_fake_kmod_queue_stats failed_before =
         *d3d12_fake_kmod_queue_stats();
      struct panvk_d3d12_queue *queue = NULL;
      VkResult result;

      d3d12_fake_kmod_queue_fail_context(FAKE_STATUS_INVALID_PARAMETER);
      result = panvk_d3d12_internal_queue_create(
         ldev, VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &queue);
      d3d12_fake_kmod_queue_fail_context(0);

      CHECK(result != VK_SUCCESS && queue == NULL,
            "context failure reports an error and leaves no queue");
      queue_stats_balanced(&failed_before, "context failure");
   }

   /* 11. 建 tiler heap 失败：没有遗留。 */
   {
      const struct d3d12_fake_kmod_queue_stats failed_before =
         *d3d12_fake_kmod_queue_stats();
      struct panvk_d3d12_queue *queue = NULL;
      VkResult result;

      d3d12_fake_kmod_queue_fail_tiler_heap(FAKE_STATUS_INVALID_PARAMETER);
      result = panvk_d3d12_internal_queue_create(
         ldev, VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &queue);
      d3d12_fake_kmod_queue_fail_tiler_heap(0);

      CHECK(result != VK_SUCCESS && queue == NULL,
            "tiler heap failure reports an error and leaves no queue");
      queue_stats_balanced(&failed_before, "tiler heap failure");
   }

   /* 12. 设备后端表的队列三项：经真的 PanVK 后端表建一条队列、提交一次空批、
    * 拆掉。设备对象只填内部逻辑设备，没有 D3D12 传输上下文（xport_ctx 为
    * NULL），因此传输的按队列区段在这里是空操作；区段本身的行为（句柄登记、
    * 不可嵌套、只认登记线程）由传输的单测核对（pan_wddm_xport_d3d12_test.c）。
    * 本用例核对后端表把建队列包在 begin/end 之间、上下文建拆各一次、提交点
    * 从 1 起。放在提交用例之前：提交失败那一项会把内部设备记为丢失。 */
   {
      extern const struct d3d12_device_backend d3d12_device_backend_panvk;
      const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
      const struct d3d12_fake_kmod_queue_stats before_backend =
         *d3d12_fake_kmod_queue_stats();
      struct d3d12_device dev = { 0 };
      struct d3d12_fake_kmod_queue_stats after_create;
      void *queue = NULL;
      uint64_t point = 0;
      HRESULT hr;

      dev.logical_device = ldev;

      hr = backend->queue_create(&dev, (void *)0x1234,
                                 (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
                                 &queue);
      CHECK(hr == S_OK && queue != NULL,
            "backend queue_create built a queue");

      after_create = *d3d12_fake_kmod_queue_stats();
      CHECK(after_create.context_creates - before_backend.context_creates == 1,
            "fake kmod saw the context create inside backend queue_create");
      CHECK(after_create.live_contexts - before_backend.live_contexts == 1,
            "the queue owns one live context");

      hr = backend->queue_submit(&dev, queue, NULL, 0, NULL, 0, &point);
      CHECK(hr == S_OK && point == 1,
            "backend queue_submit of no command buffer signals point 1");

      backend->queue_destroy(&dev, queue, false);

      {
         const struct d3d12_fake_kmod_queue_stats *after =
            d3d12_fake_kmod_queue_stats();

         CHECK(after->context_destroys - before_backend.context_destroys == 1,
               "backend queue_destroy destroyed the context once");
         CHECK(after->live_contexts == before_backend.live_contexts,
               "backend queue_destroy left no context behind");
      }

      /* 参数为空：建队列与提交各拒绝一次，不建也不提交。 */
      hr = backend->queue_create(&dev, NULL,
                                 (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
                                 NULL);
      CHECK(hr != S_OK, "backend queue_create rejects a NULL out_queue");
      hr = backend->queue_submit(&dev, NULL, NULL, 0, NULL, 0, &point);
      CHECK(hr != S_OK, "backend queue_submit rejects a NULL queue");
   }

   /* 13. 提交：0 个命令缓冲得点 1，一个空命令缓冲得点 2，CPU 等待与假 kmod 的
    * 计数对得上；拆队列时等到最后一个点。 */
   {
      const struct d3d12_fake_kmod_queue_stats before_submit =
         *d3d12_fake_kmod_queue_stats();
      /* 建查询池时设备内存池新要的分配个数（见 queue_stats_balanced_kept）。 */
      uint32_t query_pool_kept_allocations = 0;
      const VkCommandPoolCreateInfo pool_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
         .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
         .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
      };
      const VkCommandBufferBeginInfo begin_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
         .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
      };
      const VkDevice device = panvk_device_to_handle(ldev);
      struct panvk_d3d12_queue *queue = NULL;
      struct d3d12_fake_kmod_queue_stats after_create;
      VkCommandPool pool = VK_NULL_HANDLE;
      VkCommandBuffer cmdbufs[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
      VkCommandBufferAllocateInfo alloc_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
         .commandBufferCount = 2,
      };
      uint64_t point = 0;
      VkResult result;

      result = panvk_d3d12_internal_queue_create(
         ldev, VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &queue);
      CHECK(result == VK_SUCCESS && queue != NULL,
            "queue created for the submit cases");

      if (result == VK_SUCCESS && queue != NULL) {
         /* 建队列本身会提交一次初始化命令流并信号内部时间线，因此提交与信号的
          * 基线取在建队列之后。 */
         after_create = *d3d12_fake_kmod_queue_stats();

         result = ldev->vk.dispatch_table.CreateCommandPool(
            device, &pool_info, NULL, &pool);
         CHECK(result == VK_SUCCESS && pool != VK_NULL_HANDLE,
               "command pool created on the internal logical device");

         if (result == VK_SUCCESS && pool != VK_NULL_HANDLE) {
            alloc_info.commandPool = pool;
            result = ldev->vk.dispatch_table.AllocateCommandBuffers(
               device, &alloc_info, cmdbufs);
            CHECK(result == VK_SUCCESS && cmdbufs[0] != VK_NULL_HANDLE &&
                     cmdbufs[1] != VK_NULL_HANDLE,
                  "two command buffers allocated");

            if (result == VK_SUCCESS && cmdbufs[0] != VK_NULL_HANDLE &&
                cmdbufs[1] != VK_NULL_HANDLE) {
               bool recorded = true;

               for (uint32_t i = 0; i < 2; i++) {
                  result = ldev->vk.dispatch_table.BeginCommandBuffer(
                     cmdbufs[i], &begin_info);
                  if (result == VK_SUCCESS)
                     result = ldev->vk.dispatch_table.EndCommandBuffer(cmdbufs[i]);
                  if (result != VK_SUCCESS) {
                     printf("  FAIL command buffer %u record: VkResult %d\n", i,
                            (int)result);
                     failures++;
                     recorded = false;
                  }
               }
               CHECK(recorded, "two empty command buffers recorded");

               if (recorded) {
                  /* 0 个命令缓冲：仍信号完成时间线的下一个点。 */
                  point = 0;
                  result = panvk_d3d12_internal_queue_submit(queue, NULL, 0,
                                                             NULL, 0, &point);
                  CHECK(result == VK_SUCCESS && point == 1,
                        "submit of no command buffer signals point 1");
                  CHECK(panvk_d3d12_internal_queue_wait(queue, 1, 0) ==
                           VK_SUCCESS,
                        "point 1 is already reached");
                  CHECK(panvk_d3d12_internal_queue_wait(queue, 2, 0) ==
                           VK_TIMEOUT,
                        "point 2 is not reached yet");

                  /* 一个空命令缓冲：点 2，假 kmod 的提交计数加一。 */
                  point = 0;
                  result = panvk_d3d12_internal_queue_submit(
                     queue, NULL, 0, &cmdbufs[0], 1, &point);
                  CHECK(result == VK_SUCCESS && point == 2,
                        "submit of one command buffer signals point 2");
                  CHECK(panvk_d3d12_internal_queue_wait(queue, 2, 0) ==
                           VK_SUCCESS,
                        "CPU wait for point 2 succeeds");
                  CHECK(panvk_d3d12_internal_queue_wait(queue, 3, 0) ==
                           VK_TIMEOUT,
                        "point 3 is not reached yet");

                  {
                     const struct d3d12_fake_kmod_queue_stats *after =
                        d3d12_fake_kmod_queue_stats();

                     CHECK(after->submits - after_create.submits == 1,
                           "fake kmod saw one submit for the recorded command "
                           "buffer");
                     CHECK(after->gpu_signals - after_create.gpu_signals == 2,
                           "fake kmod saw two GPU signals, one per submit");
                  }

                  /* 查询池初始化：本批只有初始化（池 64 项，探针时间戳子测试的
                   * 量级）时，队列自有的初始化命令缓冲单独交出一次，点前进；连交
                   * 17 次使 16 条命令缓冲轮完一圈，第 17 次先等第 1 条的点再
                   * 重录。假 kmod 的 GPU 信号是立即写值，等待立即返回。 */
                  {
                     void *query_pool = NULL;
                     const uint32_t submits_before =
                        d3d12_fake_kmod_queue_stats()->submits;
                     const uint32_t allocs_before =
                        d3d12_fake_kmod_queue_stats()->allocation_creates;
                     bool all_ok = true;

                     result = panvk_d3d12_internal_query_pool_create(
                        ldev, VK_QUERY_TYPE_TIMESTAMP, 64, 0, &query_pool);
                     query_pool_kept_allocations =
                        d3d12_fake_kmod_queue_stats()->allocation_creates -
                        allocs_before;
                     printf("  info query pool create: %u allocations created "
                            "by the device memory pool\n",
                            (unsigned)query_pool_kept_allocations);
                     CHECK(result == VK_SUCCESS && query_pool != NULL,
                           "a 64-entry timestamp query pool is created");

                     if (result == VK_SUCCESS && query_pool != NULL) {
                        for (uint32_t i = 0; i < 17; i++) {
                           point = 0;
                           result = panvk_d3d12_internal_queue_submit(
                              queue, &query_pool, 1, NULL, 0, &point);
                           if (result != VK_SUCCESS || point != 3 + i) {
                              printf("  FAIL init submit %u: VkResult %d, "
                                     "point %" PRIu64 "\n",
                                     i, (int)result, point);
                              all_ok = false;
                           }
                        }
                        CHECK(all_ok,
                              "17 init-only submits signal points 3 to 19");
                        /* 每次 QueueSubmit2 的流数 = 段 0 + 三个子队列（复位
                         * 在三个子队列都录存储）+ 至多 3 个新资源请求，不超过
                         * 6，小于 PAN_WDDM_MAX_GROUP_QUEUES（8），不分包：
                         * panvk_queue_submit_ioctl 只调一次组提交，假 kmod 记
                         * 一次。17 次提交因此恰好 17 次。不等时打印差值。 */
                        {
                           const uint64_t seen =
                              d3d12_fake_kmod_queue_stats()->submits -
                              submits_before;

                           if (seen != 17)
                              printf("  fake kmod submits for 17 init-only "
                                     "queue submits: %" PRIu64 "\n",
                                     (uint64_t)seen);
                           CHECK(seen == 17,
                                 "fake kmod saw exactly one submit per init "
                                 "command buffer");
                        }

                        /* 初始化数组为空而个数非 0：拒绝，点不前进。 */
                        point = 0;
                        result = panvk_d3d12_internal_queue_submit(
                           queue, NULL, 1, NULL, 0, &point);
                        CHECK(result == VK_ERROR_INITIALIZATION_FAILED &&
                                 point == 0,
                              "init submit with a NULL pool array is "
                              "rejected");

                        CHECK(panvk_d3d12_internal_queue_wait(queue, 19, 0) ==
                                 VK_SUCCESS,
                              "the last init submit point is reached");

                        /* 遮挡与统计查询池各交一次初始化：整池复位后逐下标空开
                         * 空关。两个池在同一批里交，提交返回成功、点前进。 */
                        {
                           void *occlusion = NULL;
                           void *stats = NULL;
                           void *init_pools[2];
                           const uint32_t pool_allocs_before =
                              d3d12_fake_kmod_queue_stats()->allocation_creates;

                           result = panvk_d3d12_internal_query_pool_create(
                              ldev, VK_QUERY_TYPE_OCCLUSION, 4, 0, &occlusion);
                           CHECK(result == VK_SUCCESS && occlusion != NULL,
                                 "a 4-entry occlusion query pool is created");
                           result = panvk_d3d12_internal_query_pool_create(
                              ldev, VK_QUERY_TYPE_PIPELINE_STATISTICS, 4,
                              0x7ffu, &stats);
                           CHECK(result == VK_SUCCESS && stats != NULL,
                                 "a 4-entry pipeline statistics query pool is "
                                 "created");
                           /* 这两个池从设备内存池要的分配记进 kept_allocations：
                            * 拆池只把内存还给池，块要到拆逻辑设备时才释放。 */
                           query_pool_kept_allocations +=
                              d3d12_fake_kmod_queue_stats()->allocation_creates -
                              pool_allocs_before;

                           if (occlusion != NULL && stats != NULL) {
                              init_pools[0] = occlusion;
                              init_pools[1] = stats;
                              point = 0;
                              result = panvk_d3d12_internal_queue_submit(
                                 queue, init_pools, 2, NULL, 0, &point);
                              CHECK(result == VK_SUCCESS && point == 20,
                                    "init submit of the occlusion and "
                                    "statistics pools signals point 20");
                              CHECK(panvk_d3d12_internal_queue_wait(queue, 20,
                                                                    0) ==
                                       VK_SUCCESS,
                                    "the occlusion and statistics init point "
                                    "is reached");
                           }

                           if (occlusion != NULL)
                              panvk_d3d12_internal_query_pool_destroy(
                                 ldev, occlusion);
                           if (stats != NULL)
                              panvk_d3d12_internal_query_pool_destroy(ldev,
                                                                     stats);
                        }

                        panvk_d3d12_internal_query_pool_destroy(ldev,
                                                                query_pool);
                     }
                  }

                  /* 拆队列时等到最后一个点：最后一个点已到，拆队列把上下文拆
                   * 一次。假 kmod 的 GPU 信号是立即写值，因此这次 CPU 等待走
                   * 快路径，看不到内核调用。 */
                  {
                     const uint32_t destroys_before =
                        d3d12_fake_kmod_queue_stats()->context_destroys;

                     CHECK(panvk_d3d12_internal_queue_wait(queue, 2, 0) ==
                              VK_SUCCESS,
                           "the last point is reached before the queue is "
                           "destroyed");

                     panvk_d3d12_internal_queue_destroy(queue, false);
                     queue = NULL;

                     CHECK(d3d12_fake_kmod_queue_stats()->context_destroys -
                              destroys_before ==
                           1,
                           "queue destroy destroyed its context once");
                  }

                  /* 提交失败：回错误、点不前进、没有 GPU 信号。放在最后：PanVK
                   * 的提交路径把提交失败记为设备丢失，之后这块内部设备不能再
                   * 提交。 */
                  {
                     const struct d3d12_fake_kmod_queue_stats failed_balance_before =
                        *d3d12_fake_kmod_queue_stats();
                     struct d3d12_fake_kmod_queue_stats failed_before;
                     struct panvk_d3d12_queue *failed_queue = NULL;

                     result = panvk_d3d12_internal_queue_create(
                        ldev, VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR,
                        &failed_queue);
                     CHECK(result == VK_SUCCESS && failed_queue != NULL,
                           "queue created for the submit failure case");

                     if (result == VK_SUCCESS && failed_queue != NULL) {
                        failed_before = *d3d12_fake_kmod_queue_stats();
                        point = 0;
                        d3d12_fake_kmod_queue_fail_submit(
                           FAKE_STATUS_INVALID_PARAMETER);
                        result = panvk_d3d12_internal_queue_submit(
                           failed_queue, NULL, 0, &cmdbufs[1], 1, &point);
                        d3d12_fake_kmod_queue_fail_submit(0);

                        CHECK(result != VK_SUCCESS,
                              "submit failure reports an error");
                        CHECK(point == 0,
                              "submit failure does not advance the point");
                        CHECK(d3d12_fake_kmod_queue_stats()->gpu_signals ==
                                 failed_before.gpu_signals,
                              "submit failure signals nothing");
                     }

                     if (failed_queue != NULL)
                        panvk_d3d12_internal_queue_destroy(failed_queue, false);
                     queue_stats_balanced(&failed_balance_before,
                                          "submit failure");
                  }
               }
            }

            ldev->vk.dispatch_table.DestroyCommandPool(device, pool, NULL);
         }

         if (queue != NULL)
            panvk_d3d12_internal_queue_destroy(queue, false);
      }

      queue_stats_balanced_kept(&before_submit, "submit cases",
                                query_pool_kept_allocations);
   }

   /* 14. 设备移除之后的队列（真 PanVK、假 kmod）：提交回移除码之后 kmod 把设备
    * 标成移除，拆队列不再 CPU 等到最后一个提交点、把 DXGI_ERROR_DEVICE_REMOVED
    * 交回前端；skip_wait 为真时不等、回 S_OK；设备丢失一项读的是每台设备自己的
    * kmod 标志，旧设备拆掉之后新设备不残留。第 1～3 步在一台设备上走完，第 4、
    * 5 步各起一台新设备，第 6 步在旧设备拆掉之后另起一台。 */
   {
      extern const struct d3d12_device_backend d3d12_device_backend_panvk;
      const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
      const uint32_t contexts_before =
         d3d12_fake_kmod_queue_stats()->live_contexts;
      struct panvk_instance *instance = NULL;
      struct panvk_physical_device *phys = NULL;
      struct panvk_device *dldev = NULL;
      struct d3d12_device ddev = { 0 };
      void *queue = NULL;
      VkCommandPool pool = VK_NULL_HANDLE;
      VkCommandBuffer cmdbuf = VK_NULL_HANDLE;
      uint64_t point = 0;
      HRESULT hr;

      CHECK(panvk_d3d12_internal_instance_create(&instance) == VK_SUCCESS &&
               instance != NULL,
            "internal instance built for the device removal cases");

      CHECK(instance != NULL &&
               queue_cases_device_create(ldev, instance, &phys, &dldev),
            "1: a device with its own kmod device is built");

      if (phys != NULL && dldev != NULL &&
          queue_cases_pool_and_cmdbuf(dldev, &pool, &cmdbuf)) {
         ddev.logical_device = dldev;

         /* 1. 提交一批：成功，设备没有移除。 */
         CHECK(!backend->device_lost(&ddev),
               "1: device_lost is false before the removal");
         hr = backend->queue_create(
            &ddev, (void *)0x1234,
            (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &queue);
         CHECK(hr == S_OK && queue != NULL,
               "1: backend queue_create built a queue");

         if (queue != NULL) {
            hr = backend->queue_submit(&ddev, queue, NULL, 0,
                                       (void *const *)&cmdbuf, 1, &point);
            CHECK(hr == S_OK && point == 1,
                  "1: backend queue_submit of one command buffer succeeds");
            CHECK(!backend->device_lost(&ddev),
                  "1: device_lost stays false after a successful submit");

            /* 2. 注入 STATUS_DEVICE_REMOVED：提交回移除码，设备标成移除。 */
            d3d12_fake_kmod_queue_fail_submit(FAKE_STATUS_DEVICE_REMOVED);
            point = 0;
            hr = backend->queue_submit(&ddev, queue, NULL, 0,
                                       (void *const *)&cmdbuf, 1, &point);
            d3d12_fake_kmod_queue_fail_submit(0);
            CHECK(hr == DXGI_ERROR_DEVICE_REMOVED,
                  "2: submit on a removed device returns "
                  "DXGI_ERROR_DEVICE_REMOVED");
            CHECK(point == 0,
                  "2: the failed submit does not advance the point");
            CHECK(backend->device_lost(&ddev),
                  "2: device_lost reports the device as removed");

            /* 3. 拆队列：不等最后一个点，交回移除码；再拆设备，释放路径不断言、
             * 不崩溃。 */
            {
               const uint32_t waits_before =
                  d3d12_fake_kmod_queue_stats()->cpu_waits;

               hr = backend->queue_destroy(&ddev, queue, false);
               CHECK(hr == DXGI_ERROR_DEVICE_REMOVED,
                     "3: queue_destroy on a removed device returns "
                     "DXGI_ERROR_DEVICE_REMOVED");
               CHECK(d3d12_fake_kmod_queue_stats()->cpu_waits == waits_before,
                     "3: queue_destroy on a removed device does no CPU wait");
               queue = NULL;
            }
         }

         queue_cases_pool_destroy(dldev, pool);
         pool = VK_NULL_HANDLE;
         queue_cases_device_destroy(phys, dldev);
         phys = NULL;
         dldev = NULL;
         CHECK(d3d12_fake_kmod_queue_stats()->live_contexts == contexts_before,
               "3: the removed device left no context behind");
      }

      /* 4、5. 新设备上提交一批成功，分别用 skip_wait 为真、为假拆队列。 */
      if (instance != NULL)
         queue_cases_removal_round(ldev, instance, true, "4");
      if (instance != NULL)
         queue_cases_removal_round(ldev, instance, false, "5");

      /* 6. 第 2 步的设备已经拆掉：清掉失败注入之后另建一台设备与队列，提交成功，
       * 设备丢失一项回假（旧设备的状态不残留）。 */
      d3d12_fake_kmod_queue_fail_submit(0);
      if (instance != NULL)
         queue_cases_removal_round(ldev, instance, false, "6");

      /* 前面某一步失败时按对象是否还在收尾。 */
      if (queue != NULL)
         backend->queue_destroy(&ddev, queue, true);
      queue_cases_pool_destroy(dldev, pool);
      queue_cases_device_destroy(phys, dldev);

      if (instance != NULL)
         panvk_d3d12_internal_instance_destroy(instance);
   }

   /* 15. 视频上下文组（真后端、假 kmod）：解码队列的四个视频上下文按计划的节点序
    * 与单元号建出（1、2、1、2），伴随队列与 W 专用队列排在最后、拆时先拆，视频
    * 上下文按建立的相反次序拆。区段是 D3D12 回调传输的属性（登记线程在 begin 与
    * end 之间建的上下文才拿到运行时句柄），假传输不检查登记线程，因此这里核对不到
    * "在一个区段内"这一点；建组只在 group_create 里开一次区段
    * （d3d12_video_queue_panvk.c）。
    *
    * 15b、15c 用同一个组建出之后的组：W 专用队列的交与等，以及三项按 WORKER_QUEUE
    * 角色的拒绝。 */
   {
      struct panvk_instance *instance = NULL;
      struct panvk_physical_device *phys = NULL;
      struct panvk_device *dldev = NULL;
      struct d3d12_device ddev = { 0 };
      struct d3d12_video_group_plan plan;
      struct d3d12_video_group_info info;
      const struct d3d12_video_node_map nodes = {
         .vdpu381 = 1,
         .vdpu981 = 2,
         .vepu580 = 3,
      };
      struct d3d12_video_classes classes;
      const char *reason = NULL;
      void *group = NULL;

      memset(&classes, 0, sizeof(classes));
      classes.decode_capable = 1;
      classes.process_capable = 1;
      classes.encode_capable = 1;

      CHECK(d3d12_video_group_plan_build(
               D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &nodes, &classes,
               &plan, &reason) == 1,
            "15: the decode plan is built");

      CHECK(panvk_d3d12_internal_instance_create(&instance) == VK_SUCCESS &&
               instance != NULL,
            "15: internal instance built for the video group case");

      if (instance != NULL &&
          queue_cases_device_create(ldev, instance, &phys, &dldev)) {
         const struct d3d12_fake_kmod_queue_stats before =
            *d3d12_fake_kmod_queue_stats();
         static const uint32_t want_node[4] = { 1, 2, 1, 2 };
         static const uint32_t want_unit[4] = { 1, 2, 1, 2 };
         uint64_t created[4] = { 0, 0, 0, 0 };
         bool order_ok;
         HRESULT hr;
         int i;

         ddev.physical_device = phys;
         ddev.logical_device = dldev;
         /* 区段上下文为空：假传输不检查区段，begin 与 end 什么也不做。 */
         ddev.xport_ctx = NULL;

         d3d12_panvk_device_video_ctx_reset();
         hr = d3d12_panvk_video_group_create(
            &ddev, (void *)(uintptr_t)0x9A00, &plan,
            (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &group);

         order_ok = hr == S_OK && group != NULL &&
                    d3d12_panvk_device_video_ctx_create_count() == 4;
         CHECK(order_ok,
               "15: the decode group with four video contexts is built");

         for (i = 0; i < 4; i++) {
            if (i < d3d12_panvk_device_video_ctx_create_count()) {
               if (d3d12_panvk_device_video_ctx_create_node(i) != want_node[i] ||
                   d3d12_panvk_device_video_ctx_create_unit(i) != want_unit[i])
                  order_ok = false;
               created[i] = d3d12_panvk_device_video_ctx_create_handle(i);
            }
         }
         CHECK(order_ok && d3d12_panvk_device_video_ctx_create_count() == 4,
               "15: nodes 1,2,1,2 and units 1,2,1,2 in the plan order");

         memset(&info, 0, sizeof(info));
         CHECK(group != NULL && d3d12_panvk_video_group_info(group, &info) &&
                  info.role_count == 6,
               "15: group info reports four contexts, the companion queue and "
               "the worker queue");
         CHECK(info.role_count == 6 &&
                  info.role[4].role == D3D12_VIDEO_ROLE_COMPANION &&
                  info.role[4].context != NULL &&
                  info.role[5].role == D3D12_VIDEO_ROLE_WORKER_QUEUE &&
                  info.role[5].context != NULL &&
                  info.role[4].context != info.role[5].context,
               "15: the companion queue and the worker queue are the last two "
               "roles and have different contexts");

         /* 15b. 同一组：一张空命令缓冲交到 W 专用队列，点从 1 起，CPU 等到完成；
          * 等待点 0 是空操作；三条组栅栏的值都不动（W 专用队列不碰任何组栅栏）。 */
         {
            VkCommandPool pool = VK_NULL_HANDLE;
            VkCommandBuffer cmdbuf = VK_NULL_HANDLE;
            uint64_t point = 0;

            if (queue_cases_pool_and_cmdbuf(dldev, &pool, &cmdbuf)) {
               hr = d3d12_panvk_video_worker_queue_submit(
                  group, (void *const *)&cmdbuf, 1, &point);
               CHECK(hr == S_OK && point == 1,
                     "15b: worker_queue_submit of one command buffer signals "
                     "point 1");
               CHECK(d3d12_panvk_video_worker_queue_wait(group, point, 10000) ==
                        S_OK,
                     "15b: worker_queue_wait for point 1 succeeds");
               CHECK(d3d12_panvk_video_worker_queue_wait(group, 0, 10000) ==
                        S_OK,
                     "15b: worker_queue_wait for point 0 is a no-op that "
                     "succeeds");
               CHECK(d3d12_panvk_video_group_fence_read(
                        group, D3D12_VIDEO_FENCE_SEG_START) == 0 &&
                        d3d12_panvk_video_group_fence_read(
                           group, D3D12_VIDEO_FENCE_DEFERRED_DONE) == 0 &&
                        d3d12_panvk_video_group_fence_read(
                           group, D3D12_VIDEO_FENCE_COMPANION_DONE) == 0,
                     "15b: the group fences stay at 0 (the worker queue does "
                     "not touch them)");
               /* 参数为空的拒绝：命令缓冲数组与输出各一次。 */
               CHECK(d3d12_panvk_video_worker_queue_submit(
                        group, NULL, 1, &point) == E_INVALIDARG &&
                        d3d12_panvk_video_worker_queue_submit(
                           group, (void *const *)&cmdbuf, 0, &point) ==
                           E_INVALIDARG &&
                        d3d12_panvk_video_worker_queue_submit(
                           group, (void *const *)&cmdbuf, 1, NULL) ==
                           E_INVALIDARG,
                     "15b: worker_queue_submit rejects an empty batch or a "
                     "NULL output");
            } else {
               printf("  FAIL 15b: the command pool or the command buffer was "
                      "not built\n");
               failures++;
            }
            queue_cases_pool_destroy(dldev, pool);
         }

         /* 15c. 同一组：W 专用队列不承载组栅栏，三项按 WORKER_QUEUE 角色都拒绝。 */
         {
            static RKG_VID_SUB_PRIV table;
            uint64_t fence = 0;

            CHECK(d3d12_panvk_video_group_gpu_wait(
                     group, D3D12_VIDEO_ROLE_WORKER_QUEUE,
                     D3D12_VIDEO_FENCE_SEG_START, 1) == E_INVALIDARG,
                  "15c: group_gpu_wait rejects the WORKER_QUEUE role");
            CHECK(d3d12_panvk_video_group_gpu_signal(
                     group, D3D12_VIDEO_ROLE_WORKER_QUEUE,
                     D3D12_VIDEO_FENCE_COMPANION_DONE, 1) == E_INVALIDARG,
                  "15c: group_gpu_signal rejects the WORKER_QUEUE role");
            CHECK(d3d12_panvk_video_group_submit(
                     group, D3D12_VIDEO_ROLE_WORKER_QUEUE, &table,
                     (uint32_t)sizeof(table), 1, "worker queue test",
                     &fence) == E_INVALIDARG,
                  "15c: group_submit rejects the WORKER_QUEUE role");
         }

         /* 15d. 延后段的暂存块与逻辑设备的 kmod 两项都经 panvk_d3d12.h 的入口取
          * （panvk_d3d12_internal_priv_bo_create 与 _device_kmod），视频队列文件不再
          * 包含 panvk_priv_bo.h 与 panvk_device.h：暂存块同时有 CPU 映射与 GPU 地址，
          * 句柄就是这台逻辑设备上的内部 BO；逻辑设备沿用物理设备预设的 kmod 设备，
          * 进程 VM 已建；0 字节的暂存块按参数不合法拒绝。 */
         if (group != NULL) {
            struct pan_kmod_dev *kdev = NULL;
            struct pan_kmod_vm *kvm = NULL;
            void *cpu = NULL;
            uint64_t gpu_va = 0;
            void *handle = NULL;

            panvk_d3d12_internal_device_kmod(dldev, &kdev, &kvm);
            CHECK(kdev != NULL && kvm != NULL && kdev == dldev->kmod.dev &&
                     kvm == dldev->kmod.vm,
                  "15d: the device kmod entry returns the logical device's "
                  "kmod device and VM");
            panvk_d3d12_internal_device_kmod(NULL, &kdev, &kvm);
            CHECK(kdev == NULL && kvm == NULL,
                  "15d: a NULL logical device yields no kmod device and no VM");

            hr = d3d12_panvk_video_scratch_create(group, 4096, &cpu, &gpu_va,
                                                  &handle);
            CHECK(hr == S_OK && cpu != NULL && gpu_va != 0 && handle != NULL,
                  "15d: the deferred scratch block has a CPU mapping and a GPU "
                  "address");
            if (hr == S_OK && handle != NULL) {
               const struct panvk_priv_bo *bo = handle;

               CHECK(bo->dev == dldev && bo->addr.host == cpu &&
                        bo->addr.dev == gpu_va,
                     "15d: the scratch handle is the logical device's internal "
                     "BO with the same mapping and GPU address");
               memset(cpu, 0x5a, 4096);
               d3d12_panvk_video_scratch_destroy(group, handle);
            }
            CHECK(d3d12_panvk_video_scratch_create(group, 0, &cpu, &gpu_va,
                                                   &handle) == E_INVALIDARG &&
                     cpu == NULL && gpu_va == 0 && handle == NULL,
                  "15d: a zero-byte scratch block is refused");
         }

         if (group != NULL) {
            d3d12_panvk_video_group_destroy(&ddev, group, false);
            group = NULL;
         }

         CHECK(d3d12_panvk_device_video_ctx_destroy_count() == 4,
               "15: four video contexts destroyed");
         order_ok = d3d12_panvk_device_video_ctx_destroy_count() == 4;
         for (i = 0; i < 4; i++) {
            if (i < d3d12_panvk_device_video_ctx_destroy_count() &&
                d3d12_panvk_device_video_ctx_destroy_handle(i) != created[3 - i])
               order_ok = false;
         }
         CHECK(order_ok,
               "15: the video contexts are destroyed in reverse plan order");

         CHECK(d3d12_fake_kmod_queue_stats()->context_creates -
                     before.context_creates ==
                  6,
               "15: fake kmod saw six context creates (four video, the "
               "companion queue and the worker queue)");
         CHECK(d3d12_fake_kmod_queue_stats()->context_destroys -
                     before.context_destroys ==
                  6,
               "15: fake kmod saw six context destroys");
         CHECK(d3d12_fake_kmod_queue_stats()->live_contexts ==
                  before.live_contexts,
               "15: no context is left behind");
         CHECK(d3d12_fake_kmod_queue_stats()->fence_creates -
                     before.fence_creates ==
                  d3d12_fake_kmod_queue_stats()->fence_destroys -
                     before.fence_destroys,
               "15: video context fences and group fences are balanced");
      }

      if (group != NULL)
         d3d12_panvk_video_group_destroy(&ddev, group, true);
      queue_cases_device_destroy(phys, dldev);
      if (instance != NULL)
         panvk_d3d12_internal_instance_destroy(instance);
   }

   /* 16. 建 W 专用队列失败（假 kmod 第 6 次建上下文失败）：解码组的前 5 个上下文
    * （四个视频上下文与伴随队列）与三条栅栏都已建出，第 6 次（W 专用队列）失败时
    * 建组回失败，已建的部分按相反次序全部拆掉、族里没有遗留。 */
   {
      struct panvk_instance *instance = NULL;
      struct panvk_physical_device *phys = NULL;
      struct panvk_device *dldev = NULL;
      struct d3d12_device ddev = { 0 };
      struct d3d12_video_group_plan plan;
      struct d3d12_video_classes classes;
      const struct d3d12_video_node_map nodes = {
         .vdpu381 = 1,
         .vdpu981 = 2,
         .vepu580 = 3,
      };
      const char *reason = NULL;
      const struct d3d12_fake_kmod_queue_stats before =
         *d3d12_fake_kmod_queue_stats();
      void *group = NULL;
      HRESULT hr = E_FAIL;

      memset(&classes, 0, sizeof(classes));
      classes.decode_capable = 1;
      classes.process_capable = 1;
      classes.encode_capable = 1;

      sink_reset();
      CHECK(d3d12_video_group_plan_build(
               D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &nodes, &classes,
               &plan, &reason) == 1,
            "16: the decode plan is built");

      if (panvk_d3d12_internal_instance_create(&instance) == VK_SUCCESS &&
          instance != NULL &&
          queue_cases_device_create(ldev, instance, &phys, &dldev)) {
         ddev.physical_device = phys;
         ddev.logical_device = dldev;
         ddev.xport_ctx = NULL;

         d3d12_panvk_device_video_ctx_reset();
         d3d12_panvk_device_fail_context_create_nth(6);
         hr = d3d12_panvk_video_group_create(
            &ddev, (void *)(uintptr_t)0x9B00, &plan,
            (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &group);
         d3d12_panvk_device_fail_context_create_nth(0);

         CHECK(FAILED(hr) && group == NULL,
               "16: the group is not built when the worker queue cannot be "
               "created");
         CHECK(sink_contains("(worker queue) failed") &&
                  sink_contains("role WORKER_QUEUE"),
               "16: the failure line names the worker queue step and the "
               "WORKER_QUEUE role");
         CHECK(d3d12_panvk_device_video_ctx_create_count() == 4 &&
                  d3d12_panvk_device_video_ctx_destroy_count() == 4,
               "16: the four video contexts are destroyed again");
         CHECK(d3d12_fake_kmod_queue_stats()->context_creates -
                     before.context_creates ==
                  5 &&
                  d3d12_fake_kmod_queue_stats()->context_destroys -
                     before.context_destroys ==
                     5,
               "16: five contexts built (four video and the companion queue) "
               "and five destroyed");
         CHECK(d3d12_fake_kmod_queue_stats()->live_contexts ==
                  before.live_contexts,
               "16: no context is left behind");
         CHECK(d3d12_fake_kmod_queue_stats()->fence_creates -
                     before.fence_creates ==
                  d3d12_fake_kmod_queue_stats()->fence_destroys -
                     before.fence_destroys,
               "16: the three group fences are destroyed");
      } else {
         printf("  FAIL 16: the internal device was not built\n");
         failures++;
      }

      if (group != NULL)
         d3d12_panvk_video_group_destroy(&ddev, group, true);
      queue_cases_device_destroy(phys, dldev);
      if (instance != NULL)
         panvk_d3d12_internal_instance_destroy(instance);
   }

   /* 17. 写表提交之前的分页同步（真后端、假 kmod）：进程 VM 有未完成的分页点时，
    * 提交之前先在同一个视频上下文上 GPU 等它的分页栅栏，然后才提交；点已完成时
    * 不等、也不再记；拆组行的 vm_paging_noted 是交过点的写表提交次数。
    *
    * 分页点的取值用开发板实测：分页栅栏序号 22341、22342
    * （已完成值 22341，待等的点 22342）。假传输的映射与驻留开关打开后回 22342，
    * VM 的分页栅栏已完成值先写 22341（第 1 步的已完成值小于点），再写 22342（第 2 步）。 */
   {
      struct panvk_instance *instance = NULL;
      struct panvk_physical_device *phys = NULL;
      struct panvk_device *dldev = NULL;
      struct d3d12_device ddev = { 0 };
      struct d3d12_video_group_plan plan;
      struct d3d12_video_group_info info;
      struct panvk_priv_bo *bo = NULL;
      const struct d3d12_video_node_map nodes = {
         .vdpu381 = 1,
         .vdpu981 = 2,
         .vepu580 = 3,
      };
      struct d3d12_video_classes classes;
      const char *reason = NULL;
      void *group = NULL;
      static RKG_VID_SUB_PRIV table;
      uint64_t main_context = 0;
      HRESULT hr = E_FAIL;
      int i;

      memset(&classes, 0, sizeof(classes));
      classes.decode_capable = 1;
      classes.process_capable = 1;
      classes.encode_capable = 1;

      CHECK(d3d12_video_group_plan_build(
               D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &nodes, &classes,
               &plan, &reason) == 1,
            "17: the decode plan is built");

      if (panvk_d3d12_internal_instance_create(&instance) == VK_SUCCESS &&
          instance != NULL &&
          queue_cases_device_create(ldev, instance, &phys, &dldev)) {
         ddev.physical_device = phys;
         ddev.logical_device = dldev;
         ddev.xport_ctx = NULL;

         d3d12_panvk_device_video_ctx_reset();
         hr = d3d12_panvk_video_group_create(
            &ddev, (void *)(uintptr_t)0x9C00, &plan,
            (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &group);
         CHECK(hr == S_OK && group != NULL, "17: the decode group is built");

         memset(&info, 0, sizeof(info));
         if (group != NULL && d3d12_panvk_video_group_info(group, &info)) {
            for (i = 0; i < info.role_count; i++) {
               if (info.role[i].role == D3D12_VIDEO_ROLE_MAIN)
                  main_context = (uint64_t)(uintptr_t)info.role[i].context;
            }
         }
         CHECK(main_context != 0, "17: the group reports the MAIN context");

         /* 在组的上下文上等一条 PanVK 队列（保留资源的初始化点）的参数核对：组或
          * 队列为空、角色没有上下文（W 专用队列不承载等待）时拒绝；点为 0 时不进
          * 内核。 */
         if (group != NULL) {
            const int before = d3d12_fake_kmod_queue_event_count();

            CHECK(d3d12_panvk_video_group_gpu_wait_queue(
                     NULL, D3D12_VIDEO_ROLE_MAIN, (void *)(uintptr_t)0xA0u,
                     7u) == E_INVALIDARG &&
                     d3d12_panvk_video_group_gpu_wait_queue(
                        group, D3D12_VIDEO_ROLE_MAIN, NULL, 7u) ==
                        E_INVALIDARG &&
                     d3d12_panvk_video_group_gpu_wait_queue(
                        group, D3D12_VIDEO_ROLE_WORKER_QUEUE,
                        (void *)(uintptr_t)0xA0u, 7u) == E_INVALIDARG,
                  "17: the GPU wait on a queue refuses a missing group, a "
                  "missing queue and the WORKER_QUEUE role");
            CHECK(d3d12_panvk_video_group_gpu_wait_queue(
                     group, D3D12_VIDEO_ROLE_MAIN, (void *)(uintptr_t)0xA0u,
                     0u) == S_OK &&
                     d3d12_fake_kmod_queue_event_count() == before,
                  "17: the GPU wait on a queue for point 0 does not reach the "
                  "kernel");
         }

         /* 一张最小合法写表：表头填上 magic、版本与单元（MAIN 是 VDPU381）。 */
         memset(&table, 0, sizeof(table));
         table.Magic = RKG_VID_SUB_PRIV_MAGIC;
         table.Version = RKG_VID_SUB_PRIV_VERSION;
         table.Unit = RKG_VID_SUB_UNIT_VDPU381;

         /* 前面各例的等待与提交已把假传输的记录表填满，这一例从空表开始核次序。 */
         d3d12_fake_kmod_queue_events_reset();
         if (group != NULL && main_context != 0) {
            const int before = d3d12_fake_kmod_queue_event_count();
            uint64_t fence = 0;

            /* 1. 有未完成的点：映射回 22342，VM 分页栅栏的已完成值是 22341。经逻辑
             * 设备建一块 BO 让 VM 记下这个点，再提交。假传输应依次记到一次
             * WaitForSynchronizationObjectFromGpu（MAIN 上下文，VM 分页队列的同步
             * 对象句柄，值 22342）与同一上下文的 SubmitCommand。 */
            queue_cases_fake_paging(true, 22342u, 22341u);
            CHECK(panvk_priv_bo_create(dldev, 4096u, 0,
                                        VK_SYSTEM_ALLOCATION_SCOPE_COMMAND,
                                        &bo) == VK_SUCCESS &&
                     bo != NULL,
                  "17: the private BO is created through the logical device");

            hr = d3d12_panvk_video_group_submit(
               group, D3D12_VIDEO_ROLE_MAIN, &table, (uint32_t)sizeof(table), 1,
               "paging point pending", &fence);
            CHECK(hr == S_OK, "17: a submit with a pending paging point succeeds");
            CHECK(d3d12_fake_kmod_queue_event_count() - before == 2,
                  "17: the pending point costs one GPU wait and one submit");
            {
               const struct d3d12_fake_kmod_queue_event *wait_event =
                  d3d12_fake_kmod_queue_event(before);
               const struct d3d12_fake_kmod_queue_event *submit_event =
                  d3d12_fake_kmod_queue_event(before + 1);

               CHECK(wait_event != NULL &&
                        wait_event->kind == D3D12_FAKE_KMOD_QUEUE_EVENT_GPU_WAIT &&
                        wait_event->hcontext == main_context &&
                        wait_event->object == 0x52u &&
                        wait_event->value == 22342u,
                     "17: the GPU wait before the submit is on the MAIN context, "
                     "for the VM paging fence 0x52 at 22342");
               CHECK(submit_event != NULL &&
                        submit_event->kind == D3D12_FAKE_KMOD_QUEUE_EVENT_SUBMIT &&
                        submit_event->hcontext == main_context,
                     "17: the submit comes after that GPU wait, on the MAIN "
                     "context");
            }

            /* 2. 点已完成：VM 分页栅栏的已完成值写成 22342，再提交一次。这次提交
             * 之前没有等分页栅栏的 GPU 等待。 */
            queue_cases_fake_paging(true, 22342u, 22342u);
            {
               const int before2 = d3d12_fake_kmod_queue_event_count();

               fence = 0;
               hr = d3d12_panvk_video_group_submit(
                  group, D3D12_VIDEO_ROLE_MAIN, &table, (uint32_t)sizeof(table), 2,
                  "paging point completed", &fence);
               CHECK(hr == S_OK,
                     "17: a submit with a completed paging point succeeds");
               CHECK(d3d12_fake_kmod_queue_event_count() - before2 == 1 &&
                        d3d12_fake_kmod_queue_event(before2) != NULL &&
                        d3d12_fake_kmod_queue_event(before2)->kind ==
                           D3D12_FAKE_KMOD_QUEUE_EVENT_SUBMIT &&
                        d3d12_fake_kmod_queue_event(before2)->hcontext ==
                           main_context,
                     "17: no GPU wait precedes the submit once the point has "
                     "completed");
            }

            /* 3. 拆组：拆除行的 vm_paging_noted 是 1（第 1 步交过一次，第 2 步
             * 没交）。 */
            sink_reset();
            d3d12_panvk_video_group_destroy(&ddev, group, false);
            group = NULL;
            CHECK(sink_contains("vm_paging_noted=1"),
                  "17: the destroy line reports vm_paging_noted=1");
         }
      } else {
         printf("  FAIL 17: the internal device was not built\n");
         failures++;
      }

      queue_cases_fake_paging(false, 0u, 0u);
      if (bo != NULL)
         panvk_priv_bo_unref(bo);
      if (group != NULL)
         d3d12_panvk_video_group_destroy(&ddev, group, true);
      queue_cases_device_destroy(phys, dldev);
      if (instance != NULL)
         panvk_d3d12_internal_instance_destroy(instance);
   }

   /* 18. 五个单元都有节点（VDPU381=1、VDPU981=2、VEPU580=3、VDPU121=4、
    * RKJPEGD=5）时的解码组：六个视频上下文按计划的次序建出，伴随队列与 W 专用
    * 队列排在最后；六个角色的作业栅栏各自在自己的上下文上等到点。
    *
    * 这一组的节点序取开发板配置 A 的形状（VDPU121 与 RKJPEGD 接着 VDPU381、
    * VDPU981 编号），编码单元在这里只用来占单元号，解码计划不看它。 */
   {
      struct panvk_instance *instance = NULL;
      struct panvk_physical_device *phys = NULL;
      struct panvk_device *dldev = NULL;
      struct d3d12_device ddev = { 0 };
      struct d3d12_video_group_plan plan;
      struct d3d12_video_group_info info;
      const struct d3d12_video_node_map nodes = {
         .vdpu381 = 1,
         .vdpu981 = 2,
         .vepu580 = 3,
         .vdpu121 = 4,
         .rkjpegd = 5,
      };
      const struct d3d12_video_node_map no_legacy_nodes = {
         .vdpu381 = 1,
         .vdpu981 = 2,
         .vepu580 = 3,
      };
      struct d3d12_video_classes classes;
      const char *reason = NULL;
      void *group = NULL;

      memset(&classes, 0, sizeof(classes));
      classes.decode_capable = 1;
      classes.process_capable = 1;
      classes.encode_capable = 1;

      CHECK(d3d12_video_group_plan_build(
               D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &nodes, &classes,
               &plan, &reason) == 1 &&
               plan.count == 6,
            "18: the decode plan with the five units has six entries");

      CHECK(panvk_d3d12_internal_instance_create(&instance) == VK_SUCCESS &&
               instance != NULL,
            "18: internal instance built for the six-context group case");

      if (instance != NULL &&
          queue_cases_device_create(ldev, instance, &phys, &dldev)) {
         const struct d3d12_fake_kmod_queue_stats before =
            *d3d12_fake_kmod_queue_stats();
         static const uint32_t want_node[6] = { 1, 2, 1, 2, 4, 5 };
         static const uint32_t want_unit[6] = { 1, 2, 1, 2, 4, 5 };
         uint64_t created[6] = { 0, 0, 0, 0, 0, 0 };
         uint32_t fence_object[6] = { 0, 0, 0, 0, 0, 0 };
         bool order_ok, fences_ok;
         HRESULT hr;
         int i, j;

         ddev.physical_device = phys;
         ddev.logical_device = dldev;
         /* 区段上下文为空：假传输不检查区段，begin 与 end 什么也不做。 */
         ddev.xport_ctx = NULL;

         d3d12_panvk_device_video_ctx_reset();
         hr = d3d12_panvk_video_group_create(
            &ddev, (void *)(uintptr_t)0x9D00, &plan,
            (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &group);

         order_ok = hr == S_OK && group != NULL &&
                    d3d12_panvk_device_video_ctx_create_count() == 6;
         CHECK(order_ok,
               "18: the decode group with six video contexts is built");

         for (i = 0; i < 6; i++) {
            if (i < d3d12_panvk_device_video_ctx_create_count()) {
               if (d3d12_panvk_device_video_ctx_create_node(i) != want_node[i] ||
                   d3d12_panvk_device_video_ctx_create_unit(i) != want_unit[i])
                  order_ok = false;
               created[i] = d3d12_panvk_device_video_ctx_create_handle(i);
            }
         }
         CHECK(order_ok && d3d12_panvk_device_video_ctx_create_count() == 6,
               "18: nodes 1,2,1,2,4,5 and units 1,2,1,2,4,5 in the plan order");

         memset(&info, 0, sizeof(info));
         CHECK(group != NULL && d3d12_panvk_video_group_info(group, &info) &&
                  info.role_count == 8,
               "18: group info reports six contexts, the companion queue and "
               "the worker queue");
         CHECK(info.role_count == 8 &&
                  info.role[4].role == D3D12_VIDEO_ROLE_SHADOW_LEG &&
                  info.role[4].node == 4 && info.role[4].unit == 4 &&
                  info.role[5].role == D3D12_VIDEO_ROLE_SHADOW_JPG &&
                  info.role[5].node == 5 && info.role[5].unit == 5 &&
                  info.role[6].role == D3D12_VIDEO_ROLE_COMPANION &&
                  info.role[7].role == D3D12_VIDEO_ROLE_WORKER_QUEUE &&
                  info.role[6].context != info.role[7].context,
               "18: SHADOW_LEG and SHADOW_JPG carry the nodes 4 and 5, the two "
               "PanVK queues are the last two roles");

         /* 六个角色的作业栅栏：各在自己的上下文上 GPU 等自己的作业栅栏，假 kmod
          * 记下的上下文与栅栏对象逐个核对。六个栅栏对象互不相同。 */
         d3d12_fake_kmod_queue_events_reset();
         for (i = 0; i < 6; i++) {
            const int at = d3d12_fake_kmod_queue_event_count();
            const uint64_t hcontext =
               (uint64_t)(uintptr_t)info.role[i].context;

            hr = d3d12_panvk_video_group_gpu_wait(
               group, info.role[i].role,
               d3d12_video_fence_job_of(info.role[i].role), 1);
            if (hr != S_OK || at >= d3d12_fake_kmod_queue_event_count())
               continue;
            if (d3d12_fake_kmod_queue_event(at) != NULL) {
               const struct d3d12_fake_kmod_queue_event *event =
                  d3d12_fake_kmod_queue_event(at);

               fence_object[i] = event->object;
               CHECK(event->kind == D3D12_FAKE_KMOD_QUEUE_EVENT_GPU_WAIT &&
                        event->hcontext == hcontext && event->value == 1,
                     "18: the job fence of a role waits on that role's own "
                     "context");
            }
         }
         fences_ok = true;
         for (i = 0; i < 6; i++) {
            if (fence_object[i] == 0)
               fences_ok = false;
            for (j = i + 1; j < 6; j++) {
               if (fence_object[i] == fence_object[j])
                  fences_ok = false;
            }
         }
         CHECK(fences_ok,
               "18: the six job fences are six different fences");

         if (group != NULL) {
            d3d12_panvk_video_group_destroy(&ddev, group, false);
            group = NULL;
         }

         CHECK(d3d12_panvk_device_video_ctx_destroy_count() == 6,
               "18: six video contexts destroyed");
         order_ok = d3d12_panvk_device_video_ctx_destroy_count() == 6;
         for (i = 0; i < 6; i++) {
            if (i < d3d12_panvk_device_video_ctx_destroy_count() &&
                d3d12_panvk_device_video_ctx_destroy_handle(i) != created[5 - i])
               order_ok = false;
         }
         CHECK(order_ok,
               "18: the video contexts are destroyed in reverse plan order");

         CHECK(d3d12_fake_kmod_queue_stats()->context_creates -
                      before.context_creates ==
                   8 &&
                  d3d12_fake_kmod_queue_stats()->context_destroys -
                      before.context_destroys ==
                      8,
               "18: fake kmod saw eight context creates and destroys (six "
               "video, the companion queue and the worker queue)");
         CHECK(d3d12_fake_kmod_queue_stats()->live_contexts ==
                  before.live_contexts,
               "18: no context is left behind");

         /* 没有 VDPU121、RKJPEGD 节点的组（现装开关的形状）：两个新的作业栅栏
          * 取不到，GPU 等按参数无效拒绝。 */
         CHECK(d3d12_video_group_plan_build(
                  D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE,
                  &no_legacy_nodes, &classes, &plan, &reason) == 1 &&
                  plan.count == 4,
               "18: the plan without VDPU121 and RKJPEGD has four entries");
         d3d12_panvk_device_video_ctx_reset();
         hr = d3d12_panvk_video_group_create(
            &ddev, (void *)(uintptr_t)0x9D01, &plan,
            (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &group);
         CHECK(hr == S_OK && group != NULL,
               "18: the four-context group is built");
         CHECK(d3d12_panvk_video_group_gpu_wait(
                  group, D3D12_VIDEO_ROLE_SHADOW_MAIN,
                  D3D12_VIDEO_FENCE_JOB_SHADOW_LEG, 1) == E_INVALIDARG &&
                  d3d12_panvk_video_group_gpu_wait(
                     group, D3D12_VIDEO_ROLE_SHADOW_MAIN,
                     D3D12_VIDEO_FENCE_JOB_SHADOW_JPG, 1) == E_INVALIDARG,
               "18: a group without the two units refuses their job fences");
         if (group != NULL) {
            d3d12_panvk_video_group_destroy(&ddev, group, false);
            group = NULL;
         }
         CHECK(d3d12_fake_kmod_queue_stats()->context_creates -
                      before.context_creates ==
                   8 + 6 &&
                  d3d12_fake_kmod_queue_stats()->live_contexts ==
                     before.live_contexts,
               "18: the second group is balanced too");
      } else {
         printf("  FAIL 18: the internal device was not built\n");
         failures++;
      }

      if (group != NULL)
         d3d12_panvk_video_group_destroy(&ddev, group, true);
      queue_cases_device_destroy(phys, dldev);
      if (instance != NULL)
         panvk_d3d12_internal_instance_destroy(instance);
   }

   /* 19. 五个单元都有节点，第 5 个视频上下文（SHADOW_LEG）建失败：建组回失败，
    * 已建的前四个上下文与三条栅栏按相反次序拆掉，组不留下。 */
   {
      struct panvk_instance *instance = NULL;
      struct panvk_physical_device *phys = NULL;
      struct panvk_device *dldev = NULL;
      struct d3d12_device ddev = { 0 };
      struct d3d12_video_group_plan plan;
      struct d3d12_video_classes classes;
      const struct d3d12_video_node_map nodes = {
         .vdpu381 = 1,
         .vdpu981 = 2,
         .vepu580 = 3,
         .vdpu121 = 4,
         .rkjpegd = 5,
      };
      const char *reason = NULL;
      const struct d3d12_fake_kmod_queue_stats before =
         *d3d12_fake_kmod_queue_stats();
      void *group = NULL;
      HRESULT hr = E_FAIL;

      memset(&classes, 0, sizeof(classes));
      classes.decode_capable = 1;
      classes.process_capable = 1;
      classes.encode_capable = 1;

      sink_reset();
      CHECK(d3d12_video_group_plan_build(
               D3D12DDI_COMMAND_QUEUE_FLAG_0022_VIDEO_DECODE, &nodes, &classes,
               &plan, &reason) == 1,
            "19: the decode plan is built");

      if (panvk_d3d12_internal_instance_create(&instance) == VK_SUCCESS &&
          instance != NULL &&
          queue_cases_device_create(ldev, instance, &phys, &dldev)) {
         ddev.physical_device = phys;
         ddev.logical_device = dldev;
         ddev.xport_ctx = NULL;

         d3d12_panvk_device_video_ctx_reset();
         d3d12_panvk_device_fail_context_create_nth(5);
         hr = d3d12_panvk_video_group_create(
            &ddev, (void *)(uintptr_t)0x9E00, &plan,
            (uint32_t)VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &group);
         d3d12_panvk_device_fail_context_create_nth(0);

         CHECK(FAILED(hr) && group == NULL,
               "19: the group is not built when the fifth context cannot be "
               "created");
         CHECK(sink_contains("step 5 of 11") &&
                  sink_contains("role SHADOW_LEG") &&
                  sink_contains("node 4, unit 4"),
               "19: the failure line names step 5 of 11 and SHADOW_LEG at node "
               "4, unit 4");
         CHECK(d3d12_panvk_device_video_ctx_create_count() == 4 &&
                  d3d12_panvk_device_video_ctx_destroy_count() == 4,
               "19: the four video contexts are destroyed again");
         CHECK(d3d12_fake_kmod_queue_stats()->context_creates -
                      before.context_creates ==
                   4 &&
                  d3d12_fake_kmod_queue_stats()->context_destroys -
                      before.context_destroys ==
                      4,
               "19: four contexts built and four destroyed");
         CHECK(d3d12_fake_kmod_queue_stats()->live_contexts ==
                  before.live_contexts,
               "19: no context is left behind");
         CHECK(d3d12_fake_kmod_queue_stats()->fence_creates -
                      before.fence_creates ==
                   d3d12_fake_kmod_queue_stats()->fence_destroys -
                      before.fence_destroys,
               "19: the three group fences are destroyed");
      } else {
         printf("  FAIL 19: the internal device was not built\n");
         failures++;
      }

      if (group != NULL)
         d3d12_panvk_video_group_destroy(&ddev, group, true);
      queue_cases_device_destroy(phys, dldev);
      if (instance != NULL)
         panvk_d3d12_internal_instance_destroy(instance);
   }

   /* 20. 带标记的提交（真后端、真 PanVK、假 kmod 传输）：标记数据只挂在一次
    * 提交的最后一个提交包上；不带标记的提交保持不变；零个命令缓冲时丢弃
    * 标记，只计一次原因；带初始化查询池时标记挂在最后一次传输提交上。 */
   {
      extern const struct d3d12_device_backend d3d12_device_backend_panvk;
      const struct d3d12_device_backend *backend = &d3d12_device_backend_panvk;
      /* 本组在本函数末尾运行，此时主设备已因第 13 条的提交失败测试被记为丢失，
       * 因此另建一台自己的设备（与第 14 条的做法相同）。 */
      struct panvk_instance *instance = NULL;
      struct panvk_physical_device *phys = NULL;
      struct panvk_device *dldev = NULL;
      struct d3d12_device dev = { 0 };
      struct panvk_d3d12_queue *queue = NULL;
      VkCommandPool pool = VK_NULL_HANDLE;
      VkCommandBuffer cmdbuf = VK_NULL_HANDLE;
      /* 开发板实测的分配句柄 0x40000740 作历史缓冲句柄；低位序号 1、2、3。 */
      uint32_t lows[3] = { 1, 2, 3 };
      uint32_t history_buffers[1] = { 0x40000740u };
      const struct pan_wddm_batched_marker batch = {
         .rt_command_list = (void *)(uintptr_t)0x1111,
         .apiseq_high = 1,
         .apiseq_low_count = 3,
         .apiseq_low = lows,
      };
      const struct pan_wddm_submit_markers markers = {
         .log_type = PAN_WDDM_MARKER_LOG_BATCHED,
         .render_cb_sequence = 1,
         .batch_count = 1,
         .batches = &batch,
         .history_buffer_count = 1,
         .history_buffers = history_buffers,
      };
      uint64_t point = 0;
      VkResult result;
      HRESULT hr;

      CHECK(panvk_d3d12_internal_instance_create(&instance) == VK_SUCCESS &&
               instance != NULL,
            "20: internal instance built for the marker cases");

      if (instance != NULL &&
          queue_cases_device_create(ldev, instance, &phys, &dldev)) {
         dev.logical_device = dldev;
         result = panvk_d3d12_internal_queue_create(
            dldev, VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR, &queue);
         CHECK(result == VK_SUCCESS && queue != NULL,
               "20: queue created for the marker cases");
      } else {
         printf("  FAIL 20: the internal device was not built\n");
         failures++;
      }

      if (queue != NULL && queue_cases_pool_and_cmdbuf(dldev, &pool, &cmdbuf)) {
         const struct d3d12_fake_kmod_queue_stats before =
            *d3d12_fake_kmod_queue_stats();

         /* 20a. 一个录好的命令缓冲 + 标记：只有一次传输提交带标记，它是这次
          * 提交的最后一次传输提交，内容与传入相同。 */
         d3d12_fake_kmod_queue_events_reset();
         point = 0;
         result = panvk_d3d12_internal_queue_submit_markers(
            queue, NULL, 0, &cmdbuf, 1, &markers, &point);
         CHECK(result == VK_SUCCESS && point != 0,
               "20a: a submit with markers succeeds and signals a point");
         {
            const struct d3d12_fake_kmod_queue_stats *after =
               d3d12_fake_kmod_queue_stats();
            const int ev_count = d3d12_fake_kmod_queue_event_count();
            const struct d3d12_fake_kmod_queue_event *ev_last =
               ev_count > 0 ? d3d12_fake_kmod_queue_event(ev_count - 1) : NULL;
            const struct d3d12_fake_kmod_queue_marker_call *rec =
               d3d12_fake_kmod_queue_marker_call(
                  d3d12_fake_kmod_queue_marker_call_count() - 1);

            CHECK(after->marker_submits - before.marker_submits == 1,
                  "20a: exactly one transport submit carries the markers");
            CHECK(ev_last != NULL &&
                     ev_last->kind ==
                        D3D12_FAKE_KMOD_QUEUE_EVENT_SUBMIT_MARKERS,
                  "20a: the marker submit is the last transport submit");
            CHECK(d3d12_fake_kmod_queue_marker_call_count() >= 1 &&
                     rec != NULL && rec->hcontext != 0 &&
                     rec->log_type == PAN_WDDM_MARKER_LOG_BATCHED &&
                     rec->render_cb_sequence == 1 && rec->batch_count == 1 &&
                     rec->history_buffer_count == 1 &&
                     rec->batches_recorded == 1 &&
                     rec->batches[0].rt_command_list ==
                        (void *)(uintptr_t)0x1111 &&
                     rec->batches[0].apiseq_high == 1 &&
                     rec->batches[0].apiseq_low_count == 3 &&
                     rec->batches[0].apiseq_low[0] == 1 &&
                     rec->batches[0].apiseq_low[1] == 2 &&
                     rec->batches[0].apiseq_low[2] == 3 &&
                     rec->history_buffers_recorded == 1 &&
                     rec->history_buffers[0] == 0x40000740u,
                  "20a: the transport received the markers unchanged");
         }

         /* 20b. 同一队列再以 queue_submit 提交一次：不带标记的传输提交次数与
          * 与同一用例相同，带标记的一路不增加。 */
         {
            const struct d3d12_fake_kmod_queue_stats mid =
               *d3d12_fake_kmod_queue_stats();

            d3d12_fake_kmod_queue_events_reset();
            point = 0;
            hr = backend->queue_submit(&dev, queue, NULL, 0,
                                       (void *const *)&cmdbuf, 1, &point);
            CHECK(hr == S_OK && point != 0,
                  "20b: a plain queue_submit succeeds and signals a point");
            CHECK(d3d12_fake_kmod_queue_stats()->marker_submits -
                        mid.marker_submits ==
                     0,
                  "20b: a plain queue_submit does not use the marker "
                  "transport");
            CHECK(d3d12_fake_kmod_queue_stats()->submits - mid.submits ==
                     (d3d12_fake_kmod_queue_stats()->marker_submits -
                      mid.marker_submits) +
                        1,
                  "20b: a plain queue_submit makes one plain transport "
                  "submit");
         }

         /* 20c. queue_submit_markers 传空的 markers：与 20b 的计数相同。 */
         {
            const struct d3d12_fake_kmod_queue_stats mid =
               *d3d12_fake_kmod_queue_stats();

            point = 0;
            hr = backend->queue_submit_markers(
               &dev, queue, NULL, 0, (void *const *)&cmdbuf, 1, NULL, &point);
            CHECK(hr == S_OK && point != 0,
                  "20c: queue_submit_markers with empty markers succeeds and "
                  "signals a point");
            CHECK(d3d12_fake_kmod_queue_stats()->marker_submits -
                        mid.marker_submits ==
                     0,
                  "20c: empty markers do not use the marker transport");
            CHECK(d3d12_fake_kmod_queue_stats()->submits - mid.submits ==
                     (d3d12_fake_kmod_queue_stats()->marker_submits -
                      mid.marker_submits) +
                        1,
                  "20c: empty markers make one plain transport submit");
         }

         /* 20d. 零个命令缓冲 + 标记：提交成功、交出提交点，标记被丢弃，原因
          * 计数加一，带标记的传输提交不发生。 */
         {
            const struct d3d12_fake_kmod_queue_stats mid =
               *d3d12_fake_kmod_queue_stats();
            const uint32_t dropped_before =
               panvk_d3d12_internal_queue_markers_dropped_for_test(queue);

            point = 0;
            result = panvk_d3d12_internal_queue_submit_markers(
               queue, NULL, 0, NULL, 0, &markers, &point);
            CHECK(result == VK_SUCCESS && point != 0,
                  "20d: a marker submit with no command buffer succeeds and "
                  "signals a point");
            CHECK(panvk_d3d12_internal_queue_markers_dropped_for_test(queue) ==
                     dropped_before + 1,
                  "20d: the markers are dropped and the reason count goes up "
                  "by one");
            CHECK(d3d12_fake_kmod_queue_stats()->marker_submits -
                        mid.marker_submits ==
                     0,
                  "20d: dropped markers do not reach the marker transport");
         }

         /* 20e. 一个初始化查询池 + 一个命令缓冲 + 标记：标记挂在最后一次传输
          * 提交上，初始化的提交不带标记。 */
         {
            void *query_pool = NULL;
            const struct d3d12_fake_kmod_queue_stats mid =
               *d3d12_fake_kmod_queue_stats();

            result = panvk_d3d12_internal_query_pool_create(
               dldev, VK_QUERY_TYPE_TIMESTAMP, 4, 0, &query_pool);
            CHECK(result == VK_SUCCESS && query_pool != NULL,
                  "20e: a 4-entry timestamp query pool is created");

            if (result == VK_SUCCESS && query_pool != NULL) {
               d3d12_fake_kmod_queue_events_reset();
               point = 0;
               result = panvk_d3d12_internal_queue_submit_markers(
                  queue, &query_pool, 1, &cmdbuf, 1, &markers, &point);
               CHECK(result == VK_SUCCESS && point != 0,
                     "20e: a submit with an init query pool and markers "
                     "succeeds");
               CHECK(d3d12_fake_kmod_queue_stats()->marker_submits -
                           mid.marker_submits ==
                        1,
                     "20e: exactly one transport submit carries the markers");
               {
                  const int ev_count = d3d12_fake_kmod_queue_event_count();
                  int marker_events = 0;
                  bool marker_last = false;

                  for (int i = 0; i < ev_count; i++) {
                     const struct d3d12_fake_kmod_queue_event *ev =
                        d3d12_fake_kmod_queue_event(i);

                     if (ev->kind ==
                         D3D12_FAKE_KMOD_QUEUE_EVENT_SUBMIT_MARKERS) {
                        marker_events++;
                        marker_last = i == ev_count - 1;
                     }
                  }
                  CHECK(marker_events == 1 && marker_last,
                        "20e: the markers are on the last transport submit, "
                        "not on the initialization one");
               }
               panvk_d3d12_internal_query_pool_destroy(dldev, query_pool);
            }
         }
      }

      if (queue != NULL)
         panvk_d3d12_internal_queue_destroy(queue, false);
      queue_cases_pool_destroy(dldev, pool);
      queue_cases_device_destroy(phys, dldev);
      if (instance != NULL)
         panvk_d3d12_internal_instance_destroy(instance);
   }

   /* 第 16、17 条挂了日志收集器：恢复默认输出。 */
   d3d12_log_set_sink(NULL, NULL);

   return failures;
}
