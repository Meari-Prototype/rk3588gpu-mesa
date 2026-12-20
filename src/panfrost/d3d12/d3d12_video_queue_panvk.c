/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 文档：D12-PVK-API、VID-D12V
 *
 * 设备后端表视频子表的上下文组三项：建组、拆组与只读查询；执行器用的五项：
 * 写表提交、GPU 等与信号、读组栅栏与一段伴随段；延后段用的四项：CPU 信号与
 * CPU 等一条栅栏、一块 CPU 可见的暂存块；以及 W 专用队列的两项：交一批命令缓冲
 * 并交出完成时间线上的点、CPU 等一个点。
 *
 * 执行器的五项按调用方的次序执行，不重排：一次写表提交在 role 的上下文上发，
 * GPU 等与信号在 role 的上下文中发（等的栅栏可以是另一个角色的作业栅栏），
 * 伴随段由伴随队列自己等、提交、信号。建组时记下 kmod 设备与伴随队列的内核
 * 上下文，后四项据此直接发等与信号。
 *
 * 五项的实现：写表提交经 kmod 视频一层的 pan_wddm_kmod_video_core_submit（作业
 * 值取该上下文作业栅栏的信号值），提交之前把进程 VM 尚未完成的分页点交给 kmod
 * 视频层，由它在本次提交的视频上下文上 GPU 等它：写表提交用的映射与驻留可能还
 * 排在分页队列里，而只有后端知道 PanVK 逻辑设备与它的 VM。GPU 等与信号经
 * pan_wddm_fence_wait_from_gpu 与 _signal_from_gpu，伴随段先 GPU 等、再经 PanVK
 * 的内部提交入口交命令缓冲、最后 GPU 信号。设备丢失（kmod 返回 -ENODEV、提交回
 * DEVICE_LOST）折算成 DXGI_ERROR_DEVICE_REMOVED，其余失败折算成 E_FAIL；失败原因
 * 由 kmod 或 PanVK 一侧写出，本文件写出调用点、角色、栅栏、取值与返回码。
 *
 * 延后段的四项：CPU 信号经 pan_wddm_fence_signal_from_cpu（只接受三条组栅栏，
 * 作业栅栏由 GPU 信号），CPU 等经 pan_wddm_fence_wait_from_cpu（组栅栏或作业
 * 栅栏，超时折算成 DXGI_ERROR_WAIT_TIMEOUT），暂存块是 PanVK 的内部主机可见
 * 缓冲（panvk_priv_bo 的分配，同时交出 CPU 映射与 GPU 地址，与内部着色器、查询池
 * 的内部分配同一做法）。
 *
 * 一条视频队列的上下文组按纯函数头 d3d12_video_queue_rules.h 的计划建出（解码、
 * 编码建主上下文、AUX、影子上下文以及伴随与 W 专用队列；视频处理建伴随队列与
 * RGA3/IEP2 上下文）。组的建立必须在建队列的那个区段内一次完成：运行时按队列句柄
 * 认上下文属于哪条队列，而区段不可嵌套。因此本文件在 group_create 里自己调一次
 * pan_wddm_xport_d3d12_queue_begin/_end，中间不再经 d3d12_panvk_queue_create
 * （那一项自己也开区段），直接调 PanVK 一侧的内部建队列入口。
 *
 * 建组的次序（失败时按相反次序拆掉已建的部分）：
 *   - 伴随队列为主（plan->companion_main 非 0，视频处理队列）：
 *     1. 伴随 PanVK 队列（不建 W 专用队列）；2. 计划里的视频上下文（RGA3、IEP2）；
 *     3. 三条组栅栏（初值 0）。拆组次序为三条栅栏 → 视频上下文逆序 → 伴随队列。
 *   - 其余队列（plan->companion_main 为 0，解码与编码队列）：
 *     1. 计划里的每个视频上下文：pan_wddm_kmod_video_core_ctx_create 在它的节点上
 *        建上下文、命令缓冲与监视栅栏；
 *     2. 三条栅栏（初值 0）：段起点（主上下文 GPU 信号）、延后完成（工作线程 CPU
 *        信号）、伴随完成（伴随队列 GPU 信号）；
 *     3. 伴随 PanVK 队列；4. W 专用的节点 0 PanVK 队列（工作线程在任务里往它上面
 *        录、交、等 Mali 命令）。
 * 任一步失败写一行步名、角色、节点序、单元号与返回码，回失败，不留下对象。
 *
 * 拆组的次序与建立相反：W 专用队列 → 伴随队列（两者按 skip_wait 决定是否 CPU 等
 * 最后一个提交点）→ 三条栅栏 → 视频上下文逆序（每个先按 skip_wait CPU 等作业
 * 栅栏到已提交的最高值）。拆组不在 D3D12 的队列锁内做 CPU 等待：前端在拆队列之前
 * 没有提交在途，也不持有队列的提交锁。
 *
 * 上下文按物理设备持有的 kmod 设备建（与 d3d12_video_res_panvk.c 的映射同一取法）。
 * VkResult 折算成 HRESULT 用 d3d12_panvk_hr：内存不足折算成 E_OUTOFMEMORY，其余
 * 折算成 E_FAIL；kmod 视频一层的失败返回 E_FAIL。失败原因由 kmod 视频一层写出，
 * 本文件写出哪一步、哪个角色与返回码。
 *
 * 本文件编在 libd3d12_panvk_dev 那一份静态库（src/panfrost/d3d12/meson.build），
 * 只给 D3D12 驱动用；Vulkan 驱动那一档的编译单元与产物不因本文件改变。
 */

/* 后端各项的原型、返回码折算、设备检查与 PanVK 一侧的接口头
 * （panvk_d3d12.h）。子表的定义与调用条件在 d3d12_video_backend.h。 */
#include "d3d12_panvk_backend.h"

#include "d3d12_video_backend.h"

/* 读物理设备的 kmod 一项（struct panvk_physical_device 的 kmod.dev）：
 * panvk_physical_device.h 不定义 PAN_ARCH 就报错。这里取 10，理由与
 * d3d12_video_res_panvk.c 相同：本文件编在未定义 PAN_ARCH 的那份库里，要读的字段
 * 在 v10、v12、v13 上相同。 */
#ifndef PAN_ARCH
#define PAN_ARCH 10
#endif

#include "panvk_physical_device.h"

/* kmod 的视频一层（上下文与栅栏）、进程 VM 的分页点与区段。 */
#include "lib/kmod/pan_wddm_fence.h"
#include "lib/kmod/pan_wddm_kmod.h"
#include "lib/kmod/pan_wddm_kmod_video_core.h"
#include "lib/kmod/pan_wddm_kmod_video_paging.h"
#include "lib/kmod/pan_wddm_xport.h"

/* 暂存块的分配：PanVK 的内部主机可见缓冲（与内部着色器、查询池的内部分配同一
 * 做法）。panvk_priv_bo 的分配同时交出 CPU 映射与 GPU 地址。 */
#include "panvk_device.h"
#include "panvk_priv_bo.h"

#include "util/os_time.h"
#include "util/u_atomic.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* 组里的三条栅栏，下标即 struct d3d12_video_group_info 的三个字段的次序。 */
enum d3d12_video_group_fence {
   D3D12_VIDEO_GROUP_FENCE_SEG_START = 0,
   D3D12_VIDEO_GROUP_FENCE_DEFERRED_DONE = 1,
   D3D12_VIDEO_GROUP_FENCE_COMPANION_DONE = 2,
   D3D12_VIDEO_GROUP_FENCE_COUNT = 3,
};

/* 一条解码或编码队列的上下文组。context[] 按计划次序，queue 是伴随 PanVK 队列，
 * worker_queue 是工作线程 W 专用的节点 0 PanVK 队列；三者都归本组，拆组时按相反
 * 次序释放。fence_count 记录已建到第几条栅栏，失败回退时只拆已建的部分。 */
struct d3d12_video_group {
   uint32_t context_count;
   struct {
      enum d3d12_video_role role;
      uint32_t node;
      uint32_t unit;
      struct pan_wddm_kmod_video_core_ctx ctx;
      uint64_t create_ns;
   } context[D3D12_VIDEO_GROUP_PLAN_MAX];
   void *queue;
   uint64_t queue_create_ns;
   /* W 专用队列：只由工作线程提交，不承载任何组栅栏（不变式见
    * d3d12_video_deferred.h 的文件头）。 */
   void *worker_queue;
   uint64_t worker_queue_create_ns;
   struct pan_wddm_fence fence[D3D12_VIDEO_GROUP_FENCE_COUNT];
   uint32_t fence_count;
   /* 建组时取到的 kmod 设备：执行器的五项用它发提交、等与信号，拆组之后不再
    * 使用。写表提交一行的限频位（第 1 位是提交失败）。暂存块经内部逻辑设备分配，
    * 也在建组时记下。 */
   struct pan_kmod_dev *kmod;
   struct panvk_device *vk_dev;
   uint32_t submit_log_mask;
   /* 交过进程 VM 分页点的写表提交次数：执行线程与工作线程同时提交，原子加。
    * 拆组行写出这个计数，供开发板判据核对这一次提交有没有点到。 */
   uint32_t vm_paging_noted;
   /* 伴随队列为主的标记：按建立时的计划留存，使拆组与只读查询采用同一方向。 */
   int companion_main;
};

/* kmod 视频一层的日志口接 D3D12 的日志模块：行尾的换行去掉，由 d3d12_log 补上
 * 自己的行格式（级别与时间戳）。格式串写成 "%s"，视频一层的文字不当作格式。 */
static void
video_core_log_line(void *ctx, const char *text)
{
   char line[512];
   size_t len;

   (void)ctx;
   if (text == NULL)
      return;
   len = strlen(text);
   while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r'))
      len--;
   if (len >= sizeof(line))
      len = sizeof(line) - 1;
   memcpy(line, text, len);
   line[len] = '\0';
   d3d12_log("%s", line);
}

/* 限频口：前 3 次与第 2 的幂次写，其余只计数（与 d3d10umd_log_slot 的口径相同）。
 * 视频一层把计数器存在调用方给的变量里，本函数只回答这一次写不写。 */
static int
video_core_log_slot(void *ctx, unsigned *counter)
{
   unsigned n;

   (void)ctx;
   if (counter == NULL)
      return 1;
   n = ++*counter;
   return n <= 3 || (n & (n - 1)) == 0;
}

/* 设备丢失上报：视频一层在提交与等待里发现丢失时经这里报一次。建组与拆组本身不
 * 提交作业，正常路径上不会走到这里；写一行供对上内核的 TDR 记录。 */
static void
video_core_log_lost(void *ctx, uint64_t fence_value, uint32_t nt,
                    const char *reason)
{
   (void)ctx;
   d3d12_log_error("video: the kmod video layer reported a lost device: fence "
                   "value %llu, nt 0x%08x, reason %s",
                   (unsigned long long)fence_value, (unsigned)nt,
                   reason != NULL ? reason : "(not given)");
}

/* 视频一层的日志表：三项都接 D3D12 的日志模块，没有对象上下文。 */
static const struct pan_wddm_kmod_video_core_log video_core_log = {
   .line = video_core_log_line,
   .slot = video_core_log_slot,
   .lost = video_core_log_lost,
   .ctx = NULL,
   .lost_ctx = NULL,
};

/* 取物理设备持有的 kmod 设备。dev 为空或物理设备不在时返回 NULL。 */
static struct pan_kmod_dev *
video_group_kmod_dev(const struct d3d12_device *dev)
{
   if (dev == NULL || dev->physical_device == NULL)
      return NULL;
   return dev->physical_device->kmod.dev;
}

/* 拆掉已经建好的部分，次序与建立相反：W 专用队列 → 伴随队列 → 三条栅栏 →
 * 上下文逆序。skip_wait 为真时两处 CPU 等待都跳过（设备已移除或失败回退时不等到
 * 点）。各项的失败只写一行，拆除仍然往下做。 */
static void
video_group_destroy_worker_queue(struct d3d12_video_group *group, bool skip_wait)
{
   if (group->worker_queue == NULL)
      return;

   VkResult result = panvk_d3d12_internal_queue_destroy(
      group->worker_queue, skip_wait);

   if (result != VK_SUCCESS) {
      d3d12_log_error("video group %p: destroying the worker PanVK queue %p "
                      "reported VkResult %d (HRESULT 0x%08lx, skip_wait %s)",
                      (void *)group, group->worker_queue, (int)result,
                      (unsigned long)d3d12_panvk_hr(result),
                      skip_wait ? "true" : "false");
   }
   group->worker_queue = NULL;
}

static void
video_group_destroy_companion_queue(struct d3d12_video_group *group,
                                    bool skip_wait)
{
   if (group->queue == NULL)
      return;

   VkResult result = panvk_d3d12_internal_queue_destroy(group->queue, skip_wait);

   if (result != VK_SUCCESS) {
      d3d12_log_error("video group %p: destroying the companion PanVK queue "
                      "%p reported VkResult %d (HRESULT 0x%08lx, skip_wait "
                      "%s)",
                      (void *)group, group->queue, (int)result,
                      (unsigned long)d3d12_panvk_hr(result),
                      skip_wait ? "true" : "false");
   }
   group->queue = NULL;
}

static void
video_group_destroy_fences(struct d3d12_video_group *group,
                           struct pan_kmod_dev *kmod)
{
   uint32_t i;

   for (i = group->fence_count; i > 0; i--) {
      int32_t nt = pan_wddm_fence_destroy(kmod, &group->fence[i - 1]);

      if (nt != 0) {
         d3d12_log_error("video group %p: destroying fence %u (index %u) "
                         "returned NTSTATUS 0x%08lx",
                         (void *)group, i - 1, i - 1, (unsigned long)nt);
      }
   }
   group->fence_count = 0;
}

static void
video_group_destroy_contexts(struct d3d12_video_group *group,
                             struct pan_kmod_dev *kmod, bool skip_wait)
{
   uint32_t i;

   for (i = group->context_count; i > 0; i--) {
      struct pan_wddm_kmod_video_core_ctx *ctx = &group->context[i - 1].ctx;

      if (!skip_wait && ctx->fence_value != 0) {
         int wait = pan_wddm_kmod_video_core_cpu_wait(
            kmod, &ctx->fence, ctx->fence_value, &video_core_log,
            "video group destroy");

         if (wait != 0) {
            d3d12_log_error("video group %p: role %s (node %u, unit %u) is not "
                            "waited to its last submitted fence value %llu: CPU "
                            "wait returned %d",
                            (void *)group,
                            d3d12_video_role_name(group->context[i - 1].role),
                            (unsigned)group->context[i - 1].node,
                            (unsigned)group->context[i - 1].unit,
                            (unsigned long long)ctx->fence_value, wait);
         }
      }
      pan_wddm_kmod_video_core_ctx_destroy(ctx);
   }
   group->context_count = 0;
}

static void
video_group_teardown(struct d3d12_video_group *group, struct pan_kmod_dev *kmod,
                     bool skip_wait)
{
   if (group->companion_main) {
      video_group_destroy_worker_queue(group, skip_wait);
      video_group_destroy_fences(group, kmod);
      video_group_destroy_contexts(group, kmod, skip_wait);
      video_group_destroy_companion_queue(group, skip_wait);
      return;
   }

   video_group_destroy_worker_queue(group, skip_wait);
   video_group_destroy_companion_queue(group, skip_wait);
   video_group_destroy_fences(group, kmod);
   video_group_destroy_contexts(group, kmod, skip_wait);
}

static HRESULT
video_group_create_contexts(struct d3d12_video_group *group,
                            struct pan_kmod_dev *kmod,
                            const struct d3d12_video_group_plan *plan,
                            void *h_rt_command_queue, uint32_t step_offset,
                            uint32_t total_steps)
{
   uint32_t i;

   for (i = 0; i < plan->count; i++) {
      const struct d3d12_video_group_plan_entry *entry = &plan->entry[i];
      uint64_t start = (uint64_t)os_time_get_nano();
      int create = pan_wddm_kmod_video_core_ctx_create(
         kmod, entry->node, entry->unit, &group->context[i].ctx,
         &video_core_log);

      if (create != 0) {
         d3d12_log_error("pfnCreateCommandQueue: video context group step %u "
                         "of %u (context) failed: role %s, node %u, unit %u, "
                         "hRTCommandQueue=%p, kmod video layer returned %d",
                         step_offset + i + 1u, total_steps,
                         d3d12_video_role_name(entry->role),
                         (unsigned)entry->node, (unsigned)entry->unit,
                         h_rt_command_queue, create);
         return E_FAIL;
      }
      group->context[i].role = entry->role;
      group->context[i].node = entry->node;
      group->context[i].unit = entry->unit;
      group->context[i].create_ns = (uint64_t)os_time_get_nano() - start;
      group->context_count = i + 1;
   }
   return S_OK;
}

static HRESULT
video_group_create_fences(struct d3d12_video_group *group,
                          struct pan_kmod_dev *kmod, void *h_rt_command_queue,
                          uint32_t step_offset, uint32_t total_steps)
{
   uint32_t i;

   for (i = 0; i < D3D12_VIDEO_GROUP_FENCE_COUNT; i++) {
      int create = pan_wddm_fence_create(kmod, 0, &group->fence[i]);

      if (create != 0) {
         d3d12_log_error("pfnCreateCommandQueue: video context group step %u "
                         "of %u (fence %u) failed: role (none, a group fence), "
                         "node 0, unit 0, hRTCommandQueue=%p, "
                         "pan_wddm_fence_create returned %d",
                         (unsigned)(step_offset + i + 1u), total_steps,
                         (unsigned)i, h_rt_command_queue, create);
         return E_FAIL;
      }
      group->fence_count = i + 1;
   }
   return S_OK;
}

static HRESULT
video_group_create_companion_queue(struct d3d12_video_group *group,
                                   struct d3d12_device *dev,
                                   void *h_rt_command_queue, uint32_t priority,
                                   uint32_t step, uint32_t total_steps)
{
   uint64_t start = (uint64_t)os_time_get_nano();
   VkResult result = panvk_d3d12_internal_queue_create(
      dev->logical_device, (VkQueueGlobalPriorityKHR)priority,
      (struct panvk_d3d12_queue **)&group->queue);

   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCreateCommandQueue: video context group step %u "
                      "of %u (companion queue) failed: role COMPANION, "
                      "node 0, unit 0, hRTCommandQueue=%p, priority %u, "
                      "PanVK returned VkResult %d (HRESULT 0x%08lx)",
                      (unsigned)step, total_steps, h_rt_command_queue,
                      (unsigned)priority, (int)result,
                      (unsigned long)d3d12_panvk_hr(result));
      group->queue = NULL;
      return d3d12_panvk_hr(result);
   }
   group->queue_create_ns = (uint64_t)os_time_get_nano() - start;
   return S_OK;
}

static HRESULT
video_group_create_worker_queue(struct d3d12_video_group *group,
                                struct d3d12_device *dev,
                                void *h_rt_command_queue, uint32_t priority,
                                uint32_t step, uint32_t total_steps)
{
   uint64_t start = (uint64_t)os_time_get_nano();
   VkResult result = panvk_d3d12_internal_queue_create(
      dev->logical_device, (VkQueueGlobalPriorityKHR)priority,
      (struct panvk_d3d12_queue **)&group->worker_queue);

   if (result != VK_SUCCESS) {
      d3d12_log_error("pfnCreateCommandQueue: video context group step %u "
                      "of %u (worker queue) failed: role WORKER_QUEUE, "
                      "node 0, unit 0, hRTCommandQueue=%p, priority %u, "
                      "PanVK returned VkResult %d (HRESULT 0x%08lx)",
                      (unsigned)step, total_steps, h_rt_command_queue,
                      (unsigned)priority, (int)result,
                      (unsigned long)d3d12_panvk_hr(result));
      group->worker_queue = NULL;
      return d3d12_panvk_hr(result);
   }
   group->worker_queue_create_ns = (uint64_t)os_time_get_nano() - start;
   return S_OK;
}

HRESULT
d3d12_panvk_video_group_create(struct d3d12_device *dev,
                               void *h_rt_command_queue,
                               const struct d3d12_video_group_plan *plan,
                               uint32_t priority, void **out_group)
{
   struct d3d12_video_group *group;
   struct pan_kmod_dev *kmod;
   uint32_t total_steps;
   HRESULT hr = E_FAIL;

   if (out_group != NULL)
      *out_group = NULL;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;
   if (out_group == NULL) {
      d3d12_log_error("pfnCreateCommandQueue: cannot create the video context "
                      "group: hRTCommandQueue=%p, out_group is NULL, return "
                      "E_INVALIDARG (0x80070057)",
                      h_rt_command_queue);
      return E_INVALIDARG;
   }
   if (plan == NULL || (plan->count == 0 && !plan->companion) ||
       plan->count > D3D12_VIDEO_GROUP_PLAN_MAX) {
      d3d12_log_error("pfnCreateCommandQueue: cannot create the video context "
                      "group: hRTCommandQueue=%p, plan is %s, plan count %u, "
                      "companion %s, return E_INVALIDARG (0x80070057)",
                      h_rt_command_queue, plan == NULL ? "NULL" : "valid",
                      plan != NULL ? (unsigned)plan->count : 0u,
                      plan != NULL && plan->companion ? "true" : "false");
      return E_INVALIDARG;
   }

   kmod = video_group_kmod_dev(dev);
   if (kmod == NULL) {
      d3d12_log_error("pfnCreateCommandQueue: cannot create the video context "
                      "group: hRTCommandQueue=%p, dev=%p has no kmod device "
                      "(physical device %p), return E_FAIL (0x80004005)",
                      h_rt_command_queue, (const void *)dev,
                      dev != NULL ? (const void *)dev->physical_device : NULL);
      return E_FAIL;
   }

   group = calloc(1, sizeof(*group));
   if (group == NULL) {
      d3d12_log_error("pfnCreateCommandQueue: cannot create the video context "
                      "group: hRTCommandQueue=%p, no host memory for %u bytes",
                      h_rt_command_queue, (unsigned)sizeof(*group));
      return E_OUTOFMEMORY;
   }
   group->kmod = kmod;
   group->vk_dev = dev->logical_device;
   group->companion_main = (plan->companion && plan->companion_main) ? 1 : 0;

   /* 步数：伴随队列为主时先建伴随队列、再建每个视频上下文与三条组栅栏，不建 W
    * 专用队列；其余按视频上下文、三条组栅栏、伴随队列与 W 专用队列顺序建。失败
    * 行写出当前步与总步数。 */
   total_steps = plan->count + D3D12_VIDEO_GROUP_FENCE_COUNT +
                 (plan->companion ? (group->companion_main ? 1u : 2u) : 0u);

   /* 区段：登记线程在 begin 与 end 之间建的上下文用这条队列的运行时句柄。
    * 区段不可嵌套，因此伴随队列与 W 专用队列都走 PanVK 的内部入口，不走自己也
    * 开区段的 d3d12_panvk_queue_create。 */
   pan_wddm_xport_d3d12_queue_begin(dev->xport_ctx, h_rt_command_queue);

   if (group->companion_main) {
      hr = video_group_create_companion_queue(group, dev, h_rt_command_queue,
                                              priority, 1u, total_steps);
      if (FAILED(hr))
         goto fail;

      hr = video_group_create_contexts(group, kmod, plan, h_rt_command_queue,
                                       1u, total_steps);
      if (FAILED(hr))
         goto fail;

      hr = video_group_create_fences(group, kmod, h_rt_command_queue,
                                     1u + plan->count, total_steps);
      if (FAILED(hr))
         goto fail;
   } else {
      hr = video_group_create_contexts(group, kmod, plan, h_rt_command_queue,
                                       0u, total_steps);
      if (FAILED(hr))
         goto fail;

      hr = video_group_create_fences(group, kmod, h_rt_command_queue,
                                     plan->count, total_steps);
      if (FAILED(hr))
         goto fail;

      if (plan->companion) {
         uint32_t base = plan->count + D3D12_VIDEO_GROUP_FENCE_COUNT;

         /* 伴随队列：执行器在提交锁内往它上面排伴随段与视频写表。 */
         hr = video_group_create_companion_queue(group, dev, h_rt_command_queue,
                                                 priority, base + 1u,
                                                 total_steps);
         if (FAILED(hr))
            goto fail;

         /* W 专用队列：工作线程在任务里往它上面录、交 Mali 命令并 CPU 等完成。它
          * 不能是伴随队列——执行线程在伴随队列上排的"等 X"会与等任务返回的工作
          * 线程互等（死锁的界线见 d3d12_video_deferred.h 的文件头）。与伴随队列
          * 同一优先级建，同样在区段内、按 plan->companion 建。 */
         hr = video_group_create_worker_queue(group, dev, h_rt_command_queue,
                                              priority, base + 2u, total_steps);
         if (FAILED(hr))
            goto fail;
      }
   }

   pan_wddm_xport_d3d12_queue_end(dev->xport_ctx);
   *out_group = group;
   return S_OK;

fail:
   pan_wddm_xport_d3d12_queue_end(dev->xport_ctx);
   /* 失败回退不等：刚建的上下文还没有作业要等。 */
   video_group_teardown(group, kmod, true);
   free(group);
   return hr;
}

void
d3d12_panvk_video_group_destroy(struct d3d12_device *dev, void *group_ptr,
                                bool skip_wait)
{
   struct d3d12_video_group *group = group_ptr;
   struct pan_kmod_dev *kmod;
   uint32_t contexts;
   uint32_t fences;
   unsigned companion, worker_queue, vm_paging_noted;

   if (group == NULL)
      return;

   kmod = video_group_kmod_dev(dev);
   if (kmod == NULL) {
      /* 物理设备已经拆掉时 kmod 设备随之删除，栅栏与上下文无法再经它拆；
       * 写出原因后只释放本结构，不再调内核。 */
      d3d12_log_error("pfnDestroyCommandQueue: video context group %p: dev=%p "
                      "has no kmod device (physical device %p), the fences and "
                      "contexts are not destroyed",
                      group, (const void *)dev,
                      dev != NULL ? (const void *)dev->physical_device : NULL);
      free(group);
      return;
   }

   /* 拆除行写本次实际拆掉的个数：视频上下文、组栅栏、伴随队列与 W 专用队列。
    * 这几个计数在拆除中被清零，先记下来。交过进程 VM 分页点的提交次数也在释放组
    * 结构之前记下。 */
   contexts = group->context_count;
   fences = group->fence_count;
   companion = group->queue != NULL ? 1u : 0u;
   worker_queue = group->worker_queue != NULL ? 1u : 0u;
   vm_paging_noted = p_atomic_read(&group->vm_paging_noted);

   video_group_teardown(group, kmod, skip_wait);
   d3d12_log("video group destroyed: contexts=%u fences=%u companion=%u "
             "worker_queue=%u skip_wait=%u vm_paging_noted=%u",
             (unsigned)contexts, (unsigned)fences, companion, worker_queue,
             skip_wait ? 1u : 0u, vm_paging_noted);
   free(group);
}

static void
video_group_info_add_contexts(const struct d3d12_video_group *group,
                              struct d3d12_video_group_info *info)
{
   uint32_t i;

   for (i = 0; i < group->context_count &&
               info->role_count < D3D12_VIDEO_GROUP_MAX_ROLES;
        i++) {
      struct d3d12_video_group_role *role = &info->role[info->role_count++];

      role->role = group->context[i].role;
      role->node = group->context[i].node;
      role->unit = group->context[i].unit;
      role->context = (void *)(uintptr_t)group->context[i].ctx.hcontext;
      role->create_ns = group->context[i].create_ns;
   }
}

static void
video_group_info_add_queue(struct d3d12_video_group_info *info,
                           enum d3d12_video_role role_id, void *queue_handle,
                           uint64_t create_ns)
{
   struct d3d12_video_group_role *role;

   if (queue_handle == NULL || info->role_count >= D3D12_VIDEO_GROUP_MAX_ROLES)
      return;

   role = &info->role[info->role_count++];
   role->role = role_id;
   role->node = 0;
   role->unit = 0;
   role->context = queue_handle;
   role->create_ns = create_ns;
}

bool
d3d12_panvk_video_group_info(void *group_ptr,
                             struct d3d12_video_group_info *info)
{
   struct d3d12_video_group *group = group_ptr;

   if (info != NULL)
      memset(info, 0, sizeof(*info));
   if (group == NULL || info == NULL)
      return false;

   if (group->companion_main) {
      video_group_info_add_queue(info, D3D12_VIDEO_ROLE_COMPANION, group->queue,
                                 group->queue_create_ns);
      video_group_info_add_contexts(group, info);
   } else {
      video_group_info_add_contexts(group, info);
      video_group_info_add_queue(info, D3D12_VIDEO_ROLE_COMPANION, group->queue,
                                 group->queue_create_ns);
      video_group_info_add_queue(info, D3D12_VIDEO_ROLE_WORKER_QUEUE,
                                 group->worker_queue,
                                 group->worker_queue_create_ns);
   }

   if (group->fence_count > D3D12_VIDEO_GROUP_FENCE_SEG_START)
      info->seg_start = pan_wddm_fence_read(
         &group->fence[D3D12_VIDEO_GROUP_FENCE_SEG_START]);
   if (group->fence_count > D3D12_VIDEO_GROUP_FENCE_DEFERRED_DONE)
      info->deferred_done = pan_wddm_fence_read(
         &group->fence[D3D12_VIDEO_GROUP_FENCE_DEFERRED_DONE]);
   if (group->fence_count > D3D12_VIDEO_GROUP_FENCE_COMPANION_DONE)
      info->companion_done = pan_wddm_fence_read(
         &group->fence[D3D12_VIDEO_GROUP_FENCE_COMPANION_DONE]);

   return true;
}

/* ---- 执行器用的五项 -------------------------------------------------------- */

/* 组里一个角色的视频上下文；没有这个角色的上下文（例如 AV1 关时没有 AUX）时回
 * NULL。伴随队列不是视频上下文，另取。 */
static struct pan_wddm_kmod_video_core_ctx *
video_group_context(struct d3d12_video_group *group, enum d3d12_video_role role)
{
   uint32_t i;

   for (i = 0; i < group->context_count; i++) {
      if (group->context[i].role == role)
         return &group->context[i].ctx;
   }
   return NULL;
}

/* 三条组栅栏之一；which_fence 不是组栅栏时返回 NULL。 */
static const struct pan_wddm_fence *
video_group_fence(const struct d3d12_video_group *group,
                  enum d3d12_video_fence_select which_fence)
{
   uint32_t index;

   switch (which_fence) {
   case D3D12_VIDEO_FENCE_SEG_START:
      index = D3D12_VIDEO_GROUP_FENCE_SEG_START;
      break;
   case D3D12_VIDEO_FENCE_DEFERRED_DONE:
      index = D3D12_VIDEO_GROUP_FENCE_DEFERRED_DONE;
      break;
   case D3D12_VIDEO_FENCE_COMPANION_DONE:
      index = D3D12_VIDEO_GROUP_FENCE_COMPANION_DONE;
      break;
   default:
      return NULL;
   }
   if (index >= group->fence_count)
      return NULL;
   return &group->fence[index];
}

/* 某个角色的作业栅栏（视频上下文的监视栅栏）；which_fence 不是作业栅栏时回
 * NULL。伴随队列没有作业栅栏，它的完成点就是组栅栏 Q。 */
static struct pan_wddm_fence *
video_group_job_fence(struct d3d12_video_group *group,
                      enum d3d12_video_fence_select which_fence)
{
   enum d3d12_video_role role;
   struct pan_wddm_kmod_video_core_ctx *ctx;

   switch (which_fence) {
   case D3D12_VIDEO_FENCE_JOB_MAIN:
      role = D3D12_VIDEO_ROLE_MAIN;
      break;
   case D3D12_VIDEO_FENCE_JOB_AUX:
      role = D3D12_VIDEO_ROLE_AUX;
      break;
   case D3D12_VIDEO_FENCE_JOB_SHADOW_MAIN:
      role = D3D12_VIDEO_ROLE_SHADOW_MAIN;
      break;
   case D3D12_VIDEO_FENCE_JOB_SHADOW_AUX:
      role = D3D12_VIDEO_ROLE_SHADOW_AUX;
      break;
   case D3D12_VIDEO_FENCE_JOB_SHADOW_LEG:
      role = D3D12_VIDEO_ROLE_SHADOW_LEG;
      break;
   case D3D12_VIDEO_FENCE_JOB_SHADOW_JPG:
      role = D3D12_VIDEO_ROLE_SHADOW_JPG;
      break;
   case D3D12_VIDEO_FENCE_JOB_HW_RGA3:
      role = D3D12_VIDEO_ROLE_HW_RGA3;
      break;
   case D3D12_VIDEO_FENCE_JOB_HW_IEP2:
      role = D3D12_VIDEO_ROLE_HW_IEP2;
      break;
   default:
      return NULL;
   }
   ctx = video_group_context(group, role);
   return ctx != NULL ? &ctx->fence : NULL;
}

/* 等或信号的栅栏：先按角色的作业栅栏找，再按三条组栅栏找。找不到时返回 NULL。
 * 读当前值只认三条组栅栏（video_group_fence）。 */
static struct pan_wddm_fence *
video_group_any_fence(struct d3d12_video_group *group,
                      enum d3d12_video_fence_select which_fence)
{
   struct pan_wddm_fence *fence = video_group_job_fence(group, which_fence);
   uint32_t index;

   if (fence != NULL)
      return fence;
   switch (which_fence) {
   case D3D12_VIDEO_FENCE_SEG_START:
      index = D3D12_VIDEO_GROUP_FENCE_SEG_START;
      break;
   case D3D12_VIDEO_FENCE_DEFERRED_DONE:
      index = D3D12_VIDEO_GROUP_FENCE_DEFERRED_DONE;
      break;
   case D3D12_VIDEO_FENCE_COMPANION_DONE:
      index = D3D12_VIDEO_GROUP_FENCE_COMPANION_DONE;
      break;
   default:
      return NULL;
   }
   if (index >= group->fence_count)
      return NULL;
   return &group->fence[index];
}

/* 伴随队列的内核上下文（组的身份）：GPU 等与信号要在伴随队列自己的上下文上发。
 * 伴随队列是一条 PanVK GPU 队列，取它的内核组号。组里没有伴随队列时返回 0。 */
static uint64_t
video_group_companion_context(const struct d3d12_video_group *group)
{
   if (group->queue == NULL)
      return 0;
   return (uint64_t)panvk_d3d12_internal_queue_group_handle(group->queue);
}

/* 角色的内核上下文：视频上下文取建上下文时交回的组号，伴随队列取 PanVK 队列的
 * 内核组号。没有这个角色时返回 0（内核组号从 1 起，0 不是合法句柄）。W 专用队列
 * 不在视频上下文里，也不是伴随队列，因此返回 0：GPU 等、信号与写表提交按角色取
 * 上下文的路径都据此拒绝 WORKER_QUEUE（它不承载任何组栅栏）。 */
static uint64_t
video_group_hcontext(struct d3d12_video_group *group,
                     enum d3d12_video_role role)
{
   struct pan_wddm_kmod_video_core_ctx *ctx;

   if (role == D3D12_VIDEO_ROLE_COMPANION)
      return video_group_companion_context(group);
   ctx = video_group_context(group, role);
   return ctx != NULL ? ctx->hcontext : 0;
}

/* GPU 等与信号、提交的返回码折算：0 成功；-ENODEV 设备丢失；其余失败。 */
static HRESULT
video_group_core_hr(int ret)
{
   if (ret == 0)
      return S_OK;
   return ret == -ENODEV ? DXGI_ERROR_DEVICE_REMOVED : E_FAIL;
}

/* CPU 等栅栏的返回码折算：0 成功；-ENODEV 设备丢失；-ETIMEDOUT 超时；其余失败。 */
static HRESULT
video_group_cpu_wait_hr(int ret)
{
   if (ret == 0)
      return S_OK;
   if (ret == -ENODEV)
      return DXGI_ERROR_DEVICE_REMOVED;
   if (ret == -ETIMEDOUT)
      return DXGI_ERROR_WAIT_TIMEOUT;
   return E_FAIL;
}

/* VkResult 折算：与 d3d12_queue_panvk.c 的提交一项同一口径，设备丢失与超时
 * 单独交回。 */
static HRESULT
video_group_vk_hr(VkResult result)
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

/* 写表提交之前把进程 VM 尚未完成的分页点交给 kmod 视频层：本次提交用的映射与驻留
 * 可能还排在分页队列里，kmod 视频层随即在本次提交的视频上下文上 GPU 等它（与 D3D11、
 * D3D9 的前端公共层同一步）。每一次写表提交都交，不只在建组时交一次：应用在建队列
 * 之后还会建堆、建纹理，新的点在建组之后才出现。只有后端知道 PanVK 逻辑设备与它的
 * VM；执行器与延后段经后端表调用，不认识 PanVK。执行线程与工作线程同时提交，计数
 * 用原子加。进程 VM 取不到、或组的 kmod 设备与逻辑设备的不是同一个时（kmod 提交入口
 * 按设备查表，键不同就等不到），不交，写一行原因后仍然提交。 */
static void
video_group_note_vm_paging(struct d3d12_video_group *group)
{
   struct pan_wddm_fence fence = { 0 };
   uint64_t point = 0;

   if (group->vk_dev == NULL || group->vk_dev->kmod.vm == NULL) {
      d3d12_log_once("d3d12_panvk_video_group_submit", "no vm",
                     "video group %p: the process VM is not available (vk "
                     "device %p, VM %p), the paging point is not noted and the "
                     "submit continues", (void *)group, (void *)group->vk_dev,
                     group->vk_dev != NULL
                        ? (void *)group->vk_dev->kmod.vm
                        : NULL);
      return;
   }
   if (group->kmod != group->vk_dev->kmod.dev) {
      d3d12_log_once("d3d12_panvk_video_group_submit", "vm device mismatch",
                     "video group %p: the kmod device %p is not the one of the "
                     "logical device %p (kmod device %p), the paging point is "
                     "not noted and the submit continues", (void *)group,
                     (void *)group->kmod, (void *)group->vk_dev,
                     (void *)group->vk_dev->kmod.dev);
      return;
   }

   if (pan_wddm_kmod_vm_paging_point(group->vk_dev->kmod.vm, &fence, &point)) {
      pan_wddm_kmod_video_note_paging(group->kmod, &fence, point);
      p_atomic_inc(&group->vm_paging_noted);
   }
}

HRESULT
d3d12_panvk_video_group_submit(void *group_ptr, enum d3d12_video_role role,
                               const void *table, uint32_t table_bytes,
                               uint32_t frame, const char *tag,
                               uint64_t *out_fence)
{
   struct d3d12_video_group *group = group_ptr;
   struct pan_wddm_kmod_video_core_ctx *ctx;
   enum pan_wddm_kmod_video_core_outcome outcome;
   uint64_t fence = 0;

   if (out_fence != NULL)
      *out_fence = 0;
   if (group == NULL || group->kmod == NULL) {
      d3d12_log_once("d3d12_panvk_video_group_submit", "no group",
                     "video group submit refused: group is %p, kmod device is "
                     "%p, return E_INVALIDARG (0x80070057)",
                     (void *)group,
                     group != NULL ? (void *)group->kmod : NULL);
      return E_INVALIDARG;
   }
   ctx = video_group_context(group, role);
   if (ctx == NULL) {
      d3d12_log_once("d3d12_panvk_video_group_submit", "no context",
                     "video group submit refused: group %p has no %s context, "
                     "return E_INVALIDARG (0x80070057)", (void *)group,
                     d3d12_video_role_name(role));
      return E_INVALIDARG;
   }
   if (table == NULL || table_bytes == 0) {
      d3d12_log_once("d3d12_panvk_video_group_submit", "no table",
                     "video group submit refused: role %s, table is %p, table "
                     "bytes %u, return E_INVALIDARG (0x80070057)",
                     d3d12_video_role_name(role), table, (unsigned)table_bytes);
      return E_INVALIDARG;
   }

   /* 分页 → 视频：本次作业用到的映射与驻留可能还排在分页队列里，提交之前交进来，
    * 由 kmod 视频层在本次提交的视频上下文上 GPU 等它。 */
   video_group_note_vm_paging(group);

   /* 本帧的栅栏值接在该上下文已提交作业的最高值之后，成功时写进 ctx->fence_value
    * 并交回 out_fence：接力用这个值等。 */
   outcome = pan_wddm_kmod_video_core_submit(
      group->kmod, ctx->hcontext, ctx->cmdbuf.gpu_va, ctx->cmdbuf.size,
      (const RKG_VID_SUB_PRIV *)table, table_bytes, &ctx->fence,
      &ctx->fence_value,
      &group->submit_log_mask, 1u, frame, 0u, tag, &fence, &video_core_log);
   if (outcome == PAN_WDDM_VIDEO_CORE_OK) {
      if (out_fence != NULL)
         *out_fence = fence;
      return S_OK;
   }
   if (outcome == PAN_WDDM_VIDEO_CORE_DEVICE_LOST) {
      d3d12_log_once("d3d12_panvk_video_group_submit", "device lost",
                     "video group submit failed: role %s, frame %u, table "
                     "bytes %u: the kmod video layer reported a lost device, "
                     "return DXGI_ERROR_DEVICE_REMOVED (0x%08lx)",
                     d3d12_video_role_name(role), (unsigned)frame,
                     (unsigned)table_bytes,
                     (unsigned long)DXGI_ERROR_DEVICE_REMOVED);
      return DXGI_ERROR_DEVICE_REMOVED;
   }
   d3d12_log_once("d3d12_panvk_video_group_submit", "failed",
                  "video group submit failed: role %s, frame %u, table bytes "
                  "%u, return E_FAIL (0x80004005)",
                  d3d12_video_role_name(role), (unsigned)frame,
                  (unsigned)table_bytes);
   return E_FAIL;
}

HRESULT
d3d12_panvk_video_group_gpu_wait(void *group_ptr, enum d3d12_video_role role,
                                 enum d3d12_video_fence_select which_fence,
                                 uint64_t value)
{
   struct d3d12_video_group *group = group_ptr;
   struct pan_wddm_fence *fence;
   uint64_t hcontext;
   int ret;

   if (group == NULL || group->kmod == NULL) {
      d3d12_log_once("d3d12_panvk_video_group_gpu_wait", "no group",
                     "video group GPU wait refused: group %p, kmod device %p, "
                     "return E_INVALIDARG (0x80070057)", (void *)group,
                     group != NULL ? (void *)group->kmod : NULL);
      return E_INVALIDARG;
   }
   fence = video_group_any_fence(group, which_fence);
   hcontext = video_group_hcontext(group, role);
   if (fence == NULL || hcontext == 0) {
      d3d12_log_once("d3d12_panvk_video_group_gpu_wait", "bad target",
                     "video group GPU wait refused: group %p, role %s, fence %d, "
                     "context 0x%llx, fence %p, return E_INVALIDARG "
                     "(0x80070057)", (void *)group, d3d12_video_role_name(role),
                     (int)which_fence, (unsigned long long)hcontext,
                     (void *)fence);
      return E_INVALIDARG;
   }
   /* 等 0 是空操作（kmod 也跳过），不调内核。 */
   if (value == 0)
      return S_OK;

   ret = pan_wddm_fence_wait_from_gpu(group->kmod, hcontext, 1, fence, &value);
   if (ret == 0)
      return S_OK;
   d3d12_log_once("d3d12_panvk_video_group_gpu_wait", "failed",
                  "video group GPU wait failed: role %s, context 0x%llx, fence "
                  "%d, value %llu, return %d (HRESULT 0x%08lx)",
                  d3d12_video_role_name(role), (unsigned long long)hcontext,
                  (int)which_fence, (unsigned long long)value, ret,
                  (unsigned long)video_group_core_hr(ret));
   return video_group_core_hr(ret);
}

/* 视频子表的 group_gpu_wait_queue（说明见 d3d12_video_backend.h 的文件头）：在 role
 * 的上下文上 GPU 等一条 PanVK 队列的完成时间线到达 point。栅栏与值的取法与后端表
 * 队列一节的跨队列等待相同（d3d12_panvk_queue_completion_fence），已到点时同样按
 * 0 超时查一次、不发等待。等待由 D3DKMTWaitForSynchronizationObjectFromGpu 发出
 * [SDK: shared/d3dkmthk.h]，参数结构的 hContext 是"the context that should be
 * waiting" [SDK: shared/d3dkmthk.h]：等待排在这个上下文上，此后进入它的工作
 * 都排在等待之后（GPU 等待期间系统暂缓该上下文的后续提交，见
 * rk3588gpu-win/docs/external/dxgkrnl/scheduling.md），CPU 不等。只等不信号：视频队列不改页表，
 * 此后没有以它的时间线为同步点的页表更新。 */
HRESULT
d3d12_panvk_video_group_gpu_wait_queue(void *group_ptr,
                                       enum d3d12_video_role role,
                                       void *backend_queue, uint64_t point)
{
   struct d3d12_video_group *group = group_ptr;
   struct pan_wddm_fence fence;
   uint64_t hcontext;
   uint64_t value = 0;
   VkResult result;
   int ret;

   if (group == NULL || group->kmod == NULL || backend_queue == NULL) {
      d3d12_log_once("d3d12_panvk_video_group_gpu_wait_queue", "args",
                     "video group GPU wait on a queue refused: group %p, kmod "
                     "device %p, role %s, queue %p, point %llu, return "
                     "E_INVALIDARG (0x80070057)", (void *)group,
                     group != NULL ? (void *)group->kmod : NULL,
                     d3d12_video_role_name(role), backend_queue,
                     (unsigned long long)point);
      return E_INVALIDARG;
   }
   hcontext = video_group_hcontext(group, role);
   if (hcontext == 0) {
      d3d12_log_once("d3d12_panvk_video_group_gpu_wait_queue", "no context",
                     "video group GPU wait on a queue refused: group %p has no "
                     "%s context (queue %p, point %llu), return E_INVALIDARG "
                     "(0x80070057)", (void *)group, d3d12_video_role_name(role),
                     backend_queue, (unsigned long long)point);
      return E_INVALIDARG;
   }
   if (point == 0)
      return S_OK;
   /* 已到点时不发等待。 */
   result = panvk_d3d12_internal_queue_wait(backend_queue, point, 0);
   if (result == VK_SUCCESS)
      return S_OK;
   if (result == VK_ERROR_DEVICE_LOST) {
      d3d12_log_once("d3d12_panvk_video_group_gpu_wait_queue", "device lost",
                     "video group GPU wait on a queue: role %s, context 0x%llx: "
                     "reading point %llu of queue %p reported a lost device, "
                     "return DXGI_ERROR_DEVICE_REMOVED (0x%08lx)",
                     d3d12_video_role_name(role), (unsigned long long)hcontext,
                     (unsigned long long)point, backend_queue,
                     (unsigned long)DXGI_ERROR_DEVICE_REMOVED);
      return DXGI_ERROR_DEVICE_REMOVED;
   }
   if (!d3d12_panvk_queue_completion_fence(backend_queue, point, &fence,
                                           &value)) {
      d3d12_log_once("d3d12_panvk_video_group_gpu_wait_queue", "timeline",
                     "video group GPU wait on a queue refused: role %s, context "
                     "0x%llx: the completion timeline of queue %p at point %llu "
                     "cannot be resolved, return E_FAIL (0x80004005)",
                     d3d12_video_role_name(role), (unsigned long long)hcontext,
                     backend_queue, (unsigned long long)point);
      return E_FAIL;
   }

   ret = pan_wddm_fence_wait_from_gpu(group->kmod, hcontext, 1, &fence, &value);
   if (ret == 0)
      return S_OK;
   d3d12_log_once("d3d12_panvk_video_group_gpu_wait_queue", "failed",
                  "video group GPU wait on a queue failed: role %s, context "
                  "0x%llx waits for fence 0x%x of queue %p to reach %llu (point "
                  "%llu): return %d (HRESULT 0x%08lx)",
                  d3d12_video_role_name(role), (unsigned long long)hcontext,
                  (unsigned)fence.handle, backend_queue,
                  (unsigned long long)value, (unsigned long long)point, ret,
                  (unsigned long)video_group_core_hr(ret));
   return video_group_core_hr(ret);
}

HRESULT
d3d12_panvk_video_group_gpu_signal(void *group_ptr, enum d3d12_video_role role,
                                   enum d3d12_video_fence_select which_fence,
                                   uint64_t value)
{
   struct d3d12_video_group *group = group_ptr;
   struct pan_wddm_fence *fence;
   uint64_t hcontext;
   int ret;

   if (group == NULL || group->kmod == NULL) {
      d3d12_log_once("d3d12_panvk_video_group_gpu_signal", "no group",
                     "video group GPU signal refused: group %p, kmod device %p, "
                     "return E_INVALIDARG (0x80070057)", (void *)group,
                     group != NULL ? (void *)group->kmod : NULL);
      return E_INVALIDARG;
   }
   fence = video_group_any_fence(group, which_fence);
   hcontext = video_group_hcontext(group, role);
   if (fence == NULL || hcontext == 0) {
      d3d12_log_once("d3d12_panvk_video_group_gpu_signal", "bad target",
                     "video group GPU signal refused: group %p, role %s, fence "
                     "%d, context 0x%llx, fence %p, return E_INVALIDARG "
                     "(0x80070057)", (void *)group, d3d12_video_role_name(role),
                     (int)which_fence, (unsigned long long)hcontext,
                     (void *)fence);
      return E_INVALIDARG;
   }

   ret = pan_wddm_fence_signal_from_gpu(group->kmod, hcontext, fence, value);
   if (ret == 0)
      return S_OK;
   d3d12_log_once("d3d12_panvk_video_group_gpu_signal", "failed",
                  "video group GPU signal failed: role %s, context 0x%llx, "
                  "fence %d, value %llu, return %d (HRESULT 0x%08lx)",
                  d3d12_video_role_name(role), (unsigned long long)hcontext,
                  (int)which_fence, (unsigned long long)value, ret,
                  (unsigned long)video_group_core_hr(ret));
   return video_group_core_hr(ret);
}

uint64_t
d3d12_panvk_video_group_fence_read(void *group_ptr,
                                   enum d3d12_video_fence_select which_fence)
{
   struct d3d12_video_group *group = group_ptr;
   const struct pan_wddm_fence *fence;

   if (group == NULL)
      return 0;
   /* 只接受三条组栅栏：作业栅栏的当前值随角色不同，调用方按角色的作业值自己
    * 记账。 */
   fence = video_group_fence(group, which_fence);
   return fence != NULL ? pan_wddm_fence_read(fence) : 0;
}

HRESULT
d3d12_panvk_video_companion_submit(void *group_ptr, void *const *cmdbufs,
                                   uint32_t count,
                                   enum d3d12_video_fence_select which_wait_fence,
                                   uint64_t wait_value, uint64_t signal_value)
{
   struct d3d12_video_group *group = group_ptr;
   const struct pan_wddm_fence *wait_fence;
   struct pan_wddm_fence *signal_fence;
   uint64_t hcontext, point = 0;
   VkResult result;
   int ret;

   if (group == NULL || group->kmod == NULL || group->queue == NULL) {
      d3d12_log_once("d3d12_panvk_video_companion_submit", "no companion",
                     "companion segment refused: group %p, kmod device %p, "
                     "companion queue %p, return E_INVALIDARG (0x80070057)",
                     (void *)group,
                     group != NULL ? (void *)group->kmod : NULL,
                     group != NULL ? group->queue : NULL);
      return E_INVALIDARG;
   }
   if (cmdbufs == NULL || count == 0) {
      d3d12_log_once("d3d12_panvk_video_companion_submit", "no cmdbufs",
                     "companion segment refused: %u command buffer(s), cmdbufs "
                     "is %p, return E_INVALIDARG (0x80070057)", (unsigned)count,
                     (const void *)cmdbufs);
      return E_INVALIDARG;
   }
   wait_fence = video_group_fence(group, which_wait_fence);
   if (wait_fence == NULL) {
      d3d12_log_once("d3d12_panvk_video_companion_submit", "bad wait fence",
                     "companion segment refused: group %p waits on fence %d, "
                     "which is not one of the group fences, return "
                     "E_INVALIDARG (0x80070057)", (void *)group,
                     (int)which_wait_fence);
      return E_INVALIDARG;
   }
   hcontext = video_group_companion_context(group);
   if (hcontext == 0) {
      d3d12_log_once("d3d12_panvk_video_companion_submit", "no context",
                     "companion segment refused: the companion queue %p has no "
                     "kernel context, return E_FAIL (0x80004005)",
                     group->queue);
      return E_FAIL;
   }

   /* 1. 伴随队列 GPU 等（本段起点或本批最近一段延后段的完成）。等 0 是空操作。 */
   if (wait_value != 0) {
      ret = pan_wddm_fence_wait_from_gpu(group->kmod, hcontext, 1, wait_fence,
                                         &wait_value);
      if (ret != 0) {
         d3d12_log_once("d3d12_panvk_video_companion_submit", "wait failed",
                        "companion segment failed: group %p, context 0x%llx, "
                        "wait fence %d, value %llu, wait returned %d (HRESULT "
                        "0x%08lx)", (void *)group,
                        (unsigned long long)hcontext, (int)which_wait_fence,
                        (unsigned long long)wait_value, ret,
                        (unsigned long)video_group_core_hr(ret));
         return video_group_core_hr(ret);
      }
   }

   /* 2. 经 PanVK 的内部提交入口交命令缓冲。提交是同步的：返回时命令已交到队列
    * 的内核上下文。 */
   result = panvk_d3d12_internal_queue_submit(
      group->queue, NULL, 0, (const VkCommandBuffer *)cmdbufs, count, &point);
   if (result != VK_SUCCESS) {
      d3d12_log_once("d3d12_panvk_video_companion_submit", "submit failed",
                     "companion segment failed: group %p submitted %u command "
                     "buffer(s), PanVK returned VkResult %d (HRESULT 0x%08lx)",
                     (void *)group, (unsigned)count, (int)result,
                     (unsigned long)video_group_vk_hr(result));
      return video_group_vk_hr(result);
   }

   /* 3. 伴随队列 GPU 信号完成栅栏到本段的段号。 */
   signal_fence = video_group_any_fence(
      group, D3D12_VIDEO_FENCE_COMPANION_DONE);
   if (signal_fence == NULL) {
      d3d12_log_once("d3d12_panvk_video_companion_submit", "no done fence",
                     "companion segment failed: group %p has no companion_done "
                     "fence after submitting %u command buffer(s), the "
                     "companion_done value %llu is not signalled, return E_FAIL "
                     "(0x80004005)", (void *)group, (unsigned)count,
                     (unsigned long long)signal_value);
      return E_FAIL;
   }
   ret = pan_wddm_fence_signal_from_gpu(group->kmod, hcontext, signal_fence,
                                        signal_value);
   if (ret != 0) {
      d3d12_log_once("d3d12_panvk_video_companion_submit", "signal failed",
                     "companion segment failed: group %p, context 0x%llx, "
                     "companion_done value %llu, signal returned %d (HRESULT "
                     "0x%08lx)", (void *)group,
                     (unsigned long long)hcontext,
                     (unsigned long long)signal_value, ret,
                     (unsigned long)video_group_core_hr(ret));
      return video_group_core_hr(ret);
   }

   d3d12_log_verbose("video companion segment: group %p submitted %u command "
                     "buffer(s) at point %llu, companion_done %llu",
                     (void *)group, (unsigned)count,
                     (unsigned long long)point,
                     (unsigned long long)signal_value);
   return S_OK;
}

/* ---- 延后段用的四项 -------------------------------------------------------- */

HRESULT
d3d12_panvk_video_group_cpu_signal(void *group_ptr,
                                   enum d3d12_video_fence_select which_fence,
                                   uint64_t value)
{
   struct d3d12_video_group *group = group_ptr;
   const struct pan_wddm_fence *fence;
   int ret;

   if (group == NULL || group->kmod == NULL) {
      d3d12_log_once("d3d12_panvk_video_group_cpu_signal", "no group",
                     "video group CPU signal refused: group is %p, kmod device "
                     "is %p, return E_INVALIDARG (0x80070057)", (void *)group,
                     group != NULL ? (void *)group->kmod : NULL);
      return E_INVALIDARG;
   }
   /* CPU 信号只接受三条组栅栏：作业栅栏由 GPU 信号，从 CPU 信号会与 GPU 自己的
    * 信号相撞。 */
   fence = video_group_fence(group, which_fence);
   if (fence == NULL) {
      d3d12_log_once("d3d12_panvk_video_group_cpu_signal", "bad fence",
                     "video group CPU signal refused: group %p signals fence %d "
                     "to %llu, which is not one of the group fences, return "
                     "E_INVALIDARG (0x80070057)", (void *)group,
                     (int)which_fence, (unsigned long long)value);
      return E_INVALIDARG;
   }

   ret = pan_wddm_fence_signal_from_cpu(group->kmod, fence, value);
   if (ret == 0) {
      d3d12_log_verbose("video group CPU signal: group %p fence %d value %llu",
                        (void *)group, (int)which_fence,
                        (unsigned long long)value);
      return S_OK;
   }
   d3d12_log_once("d3d12_panvk_video_group_cpu_signal", "failed",
                  "video group CPU signal failed: group %p, fence %d, value "
                  "%llu, return %d (HRESULT 0x%08lx)", (void *)group,
                  (int)which_fence, (unsigned long long)value, ret,
                  (unsigned long)video_group_core_hr(ret));
   return video_group_core_hr(ret);
}

HRESULT
d3d12_panvk_video_group_cpu_wait(void *group_ptr,
                                 enum d3d12_video_fence_select which_fence,
                                 uint64_t value, uint32_t timeout_ms)
{
   struct d3d12_video_group *group = group_ptr;
   struct pan_wddm_fence *fence;
   uint64_t abs_timeout_ns;
   int ret;

   if (group == NULL || group->kmod == NULL) {
      d3d12_log_once("d3d12_panvk_video_group_cpu_wait", "no group",
                     "video group CPU wait refused: group is %p, kmod device is "
                     "%p, return E_INVALIDARG (0x80070057)", (void *)group,
                     group != NULL ? (void *)group->kmod : NULL);
      return E_INVALIDARG;
   }
   /* CPU 等接受三条组栅栏与某个角色的作业栅栏：任务等自己刚提交的作业用作业
    * 栅栏。 */
   fence = video_group_any_fence(group, which_fence);
   if (fence == NULL) {
      d3d12_log_once("d3d12_panvk_video_group_cpu_wait", "bad fence",
                     "video group CPU wait refused: group %p waits fence %d to "
                     "%llu, which has no fence, return E_INVALIDARG "
                     "(0x80070057)", (void *)group, (int)which_fence,
                     (unsigned long long)value);
      return E_INVALIDARG;
   }
   /* 等 0 是空操作（kmod 也跳过）。 */
   if (value == 0)
      return S_OK;

   abs_timeout_ns = timeout_ms == D3D12_VIDEO_CPU_WAIT_INFINITE
                       ? OS_TIMEOUT_INFINITE
                       : (uint64_t)os_time_get_nano() +
                            (uint64_t)timeout_ms * 1000000ull;
   ret = pan_wddm_fence_wait_from_cpu(group->kmod, 1, fence, &value, false,
                                      abs_timeout_ns);
   if (ret == 0)
      return S_OK;
   d3d12_log_once("d3d12_panvk_video_group_cpu_wait", "failed",
                  "video group CPU wait failed: group %p, fence %d, value %llu, "
                  "timeout %u ms, return %d (HRESULT 0x%08lx)", (void *)group,
                  (int)which_fence, (unsigned long long)value,
                  (unsigned)timeout_ms, ret,
                  (unsigned long)video_group_cpu_wait_hr(ret));
   return video_group_cpu_wait_hr(ret);
}

HRESULT
d3d12_panvk_video_scratch_create(void *group_ptr, uint64_t bytes,
                                 void **out_cpu, uint64_t *out_gpu_va,
                                 void **out_handle)
{
   struct d3d12_video_group *group = group_ptr;
   struct panvk_priv_bo *priv_bo = NULL;
   VkResult result;

   if (out_cpu != NULL)
      *out_cpu = NULL;
   if (out_gpu_va != NULL)
      *out_gpu_va = 0;
   if (out_handle != NULL)
      *out_handle = NULL;

   if (group == NULL || group->vk_dev == NULL || out_cpu == NULL ||
       out_gpu_va == NULL || out_handle == NULL || bytes == 0) {
      d3d12_log_once("d3d12_panvk_video_scratch_create", "bad arguments",
                     "video scratch create refused: group is %p, logical device "
                     "is %p, out_cpu is %p, out_gpu_va is %p, out_handle is %p, "
                     "bytes %llu, return E_INVALIDARG (0x80070057)",
                     (void *)group, group != NULL ? (void *)group->vk_dev : NULL,
                     (void *)out_cpu, (void *)out_gpu_va, (void *)out_handle,
                     (unsigned long long)bytes);
      return E_INVALIDARG;
   }

   /* 内部主机可见缓冲：与内部着色器、查询池的内部分配同一做法（PanVK 的私有
    * BO，同时交出 CPU 映射与 GPU 地址）。写回映射由设备支持时打开。 */
   result = panvk_priv_bo_create_labeled(
      group->vk_dev, bytes,
      panvk_device_adjust_bo_flags(group->vk_dev, PAN_KMOD_BO_FLAG_WB_MMAP),
      VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, "video deferred scratch", &priv_bo);
   if (result != VK_SUCCESS) {
      d3d12_log_error("video scratch create failed: group %p, bytes %llu, "
                      "panvk_priv_bo_create returned VkResult %d (HRESULT "
                      "0x%08lx)",
                      (void *)group, (unsigned long long)bytes, (int)result,
                      (unsigned long)d3d12_panvk_hr(result));
      return d3d12_panvk_hr(result);
   }
   if (priv_bo->addr.host == NULL) {
      d3d12_log_error("video scratch create failed: group %p, bytes %llu: the "
                      "internal buffer %p has no CPU mapping",
                      (void *)group, (unsigned long long)bytes, (void *)priv_bo);
      panvk_priv_bo_unref(priv_bo);
      return E_FAIL;
   }

   *out_cpu = priv_bo->addr.host;
   *out_gpu_va = priv_bo->addr.dev;
   *out_handle = priv_bo;
   d3d12_log_verbose("video scratch created: group %p, handle %p, %llu bytes, "
                     "CPU %p, GPU 0x%llx", (void *)group, (void *)priv_bo,
                     (unsigned long long)bytes, priv_bo->addr.host,
                     (unsigned long long)priv_bo->addr.dev);
   return S_OK;
}

void
d3d12_panvk_video_scratch_destroy(void *group_ptr, void *handle)
{
   (void)group_ptr;
   if (handle != NULL)
      panvk_priv_bo_unref(handle);
}

/* ---- W 专用队列的两项 ------------------------------------------------------ */

/* W 专用队列上的一段提交：把工作线程录好的命令缓冲交出去，交出完成时间线上的
 * 点。不碰任何组栅栏：这条队列的完成只取决于 Mali 执行它自己的命令（不变式见
 * d3d12_video_deferred.h 的文件头）。只由工作线程调用，不加锁：同一条队列的提交
 * 由调用方串行化。VkResult 按 video_group_vk_hr 折算。 */
HRESULT
d3d12_panvk_video_worker_queue_submit(void *group_ptr, void *const *cmdbufs,
                                      uint32_t count, uint64_t *out_point)
{
   struct d3d12_video_group *group = group_ptr;
   uint64_t point = 0;
   VkResult result;

   if (out_point != NULL)
      *out_point = 0;
   if (group == NULL || group->worker_queue == NULL) {
      d3d12_log_once("d3d12_panvk_video_worker_queue_submit", "no queue",
                     "video worker queue submit refused: group is %p, worker "
                     "queue is %p, return E_INVALIDARG (0x80070057)",
                     (void *)group,
                     group != NULL ? group->worker_queue : NULL);
      return E_INVALIDARG;
   }
   if (cmdbufs == NULL || count == 0 || out_point == NULL) {
      d3d12_log_once("d3d12_panvk_video_worker_queue_submit", "bad input",
                     "video worker queue submit refused: group %p submitted %u "
                     "command buffer(s), cmdbufs is %p, out_point is %p, return "
                     "E_INVALIDARG (0x80070057)",
                     (void *)group, (unsigned)count, (const void *)cmdbufs,
                     (void *)out_point);
      return E_INVALIDARG;
   }

   result = panvk_d3d12_internal_queue_submit(
      group->worker_queue, NULL, 0, (const VkCommandBuffer *)cmdbufs, count,
      &point);
   if (result != VK_SUCCESS) {
      d3d12_log_once("d3d12_panvk_video_worker_queue_submit", "failed",
                     "video worker queue submit failed: group %p, queue %p, %u "
                     "command buffer(s), PanVK returned VkResult %d (HRESULT "
                     "0x%08lx), the point does not advance",
                     (void *)group, group->worker_queue, (unsigned)count,
                     (int)result, (unsigned long)video_group_vk_hr(result));
      return video_group_vk_hr(result);
   }

   *out_point = point;
   d3d12_log_verbose("video worker queue: group %p submitted %u command "
                     "buffer(s) at point %llu",
                     (void *)group, (unsigned)count,
                     (unsigned long long)point);
   return S_OK;
}

/* CPU 等 W 专用队列的完成时间线到达 point。timeout_ms 取
 * D3D12_VIDEO_CPU_WAIT_INFINITE 时传 UINT64_MAX（不设上限）；point 为 0 时回
 * S_OK、不进内核。超时与设备丢失单独交回，其余失败折算成 E_FAIL。 */
HRESULT
d3d12_panvk_video_worker_queue_wait(void *group_ptr, uint64_t point,
                                    uint32_t timeout_ms)
{
   struct d3d12_video_group *group = group_ptr;
   uint64_t timeout_ns;
   VkResult result;

   if (group == NULL || group->worker_queue == NULL) {
      d3d12_log_once("d3d12_panvk_video_worker_queue_wait", "no queue",
                     "video worker queue wait refused: group is %p, worker "
                     "queue is %p, return E_INVALIDARG (0x80070057)",
                     (void *)group,
                     group != NULL ? group->worker_queue : NULL);
      return E_INVALIDARG;
   }
   if (point == 0)
      return S_OK;

   timeout_ns = timeout_ms == D3D12_VIDEO_CPU_WAIT_INFINITE
                   ? UINT64_MAX
                   : (uint64_t)timeout_ms * 1000000ull;
   result = panvk_d3d12_internal_queue_wait(group->worker_queue, point,
                                            timeout_ns);
   if (result == VK_SUCCESS)
      return S_OK;

   d3d12_log_once("d3d12_panvk_video_worker_queue_wait", "failed",
                  "video worker queue wait failed: group %p, queue %p, point "
                  "%llu, timeout %u ms, PanVK returned VkResult %d (HRESULT "
                  "0x%08lx)",
                  (void *)group, group->worker_queue,
                  (unsigned long long)point, (unsigned)timeout_ms, (int)result,
                  (unsigned long)video_group_vk_hr(result));
   return video_group_vk_hr(result);
}

/* VDPU121 的七项作业计数：经 kmod 视频一层的 Escape 0xE08 读一次。字段序与公共层
 * 的 VideoCoreV121Counts 相同，这里对 kmod 的结构钉住大小与逐项偏移，公共层一侧
 * 另有一段同样的断言。设备没有 kmod 设备、读通道失败或版本不到 5 时回非 0 并把
 * 七项清零：公共层按"计数不可用"处理，不判复位窗口内的延迟完成。 */
_Static_assert(sizeof(struct d3d12_video_v121_counts) ==
                  sizeof(struct pan_wddm_kmod_video_v121_counts),
               "the D3D12 count snapshot matches the kmod structure");
_Static_assert(offsetof(struct d3d12_video_v121_counts, ok) ==
                  offsetof(struct pan_wddm_kmod_video_v121_counts, ok),
               "ok is the first count");
_Static_assert(offsetof(struct d3d12_video_v121_counts, start) ==
                  offsetof(struct pan_wddm_kmod_video_v121_counts, start),
               "start follows ok");
_Static_assert(offsetof(struct d3d12_video_v121_counts, fail) ==
                  offsetof(struct pan_wddm_kmod_video_v121_counts, fail),
               "fail follows start");
_Static_assert(offsetof(struct d3d12_video_v121_counts, timeout) ==
                  offsetof(struct pan_wddm_kmod_video_v121_counts, timeout),
               "timeout follows fail");
_Static_assert(offsetof(struct d3d12_video_v121_counts, fault) ==
                  offsetof(struct pan_wddm_kmod_video_v121_counts, fault),
               "fault follows timeout");
_Static_assert(offsetof(struct d3d12_video_v121_counts, reject) ==
                  offsetof(struct pan_wddm_kmod_video_v121_counts, reject),
               "reject follows fault");
_Static_assert(offsetof(struct d3d12_video_v121_counts, last) ==
                  offsetof(struct pan_wddm_kmod_video_v121_counts, last),
               "last follows reject");

HRESULT
d3d12_panvk_video_v121_counts(struct d3d12_device *dev,
                              struct d3d12_video_v121_counts *out)
{
   struct pan_kmod_dev *kmod;
   struct pan_wddm_kmod_video_v121_counts counts;
   int ret;

   if (out == NULL) {
      d3d12_log_once("d3d12_panvk_video_v121_counts", "out",
                     "video v121 counts refused: device is %p, the output is "
                     "NULL, return E_INVALIDARG (0x80070057)", (const void *)dev);
      return E_INVALIDARG;
   }
   memset(out, 0, sizeof *out);
   kmod = video_group_kmod_dev(dev);
   if (kmod == NULL) {
      d3d12_log_once("d3d12_panvk_video_v121_counts", "kmod",
                     "video v121 counts refused: device is %p, its physical "
                     "device is %p, no kmod device is held, return E_INVALIDARG "
                     "(0x80070057)",
                     (const void *)dev,
                     dev != NULL ? (const void *)dev->physical_device : NULL);
      return E_INVALIDARG;
   }

   ret = pan_wddm_kmod_video_v121_counts_read(kmod, &counts);
   if (ret != 0) {
      d3d12_log_once("d3d12_panvk_video_v121_counts", "read",
                     "video v121 counts read failed: device %p, kmod %p, return "
                     "%d (Escape 0xE08 gave no VDPU121 snapshot; the counts are "
                     "reported unavailable)", (const void *)dev, (void *)kmod,
                     ret);
      return E_FAIL;
   }

   out->ok = counts.ok;
   out->start = counts.start;
   out->fail = counts.fail;
   out->timeout = counts.timeout;
   out->fault = counts.fault;
   out->reject = counts.reject;
   out->last = counts.last;
   return S_OK;
}
