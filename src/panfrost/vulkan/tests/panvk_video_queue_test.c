/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 视频解码队列的主机单测（panvk_video_queue.c）。
 *
 * 内核入口换成假入口（panvk_video_device_queue_ops，与 D3D12 视频队列单测换后端表
 * 的写法同一思路，队列的提交与工作线程只编一份）。设备用离线设备（panvk_offline.h），
 * 设备上的视频对象与它的 queue_ops 由本文件给出：
 *
 *   · 三个角色的上下文建立记下节点序与单元号，返回一个开发板打印过的普通链上下文
 *     句柄形态 0x40000300（kmtsmoke 与 pan_wddm_kmod_hwq_test 的同一取值）；
 *   · 组栅栏 P、X 是带 CPU 映射的假监视栅栏（cpu_va 指向本文件的计数），假 CPU 信号
 *     直接写它，假 GPU 信号与 GPU 等只记账；
 *   · 假 CPU 分片等待模拟"GPU 执行完主上下文上的信号包"：开启时把待发的 P 值写进
 *     栅栏；不开启时 P 一直不到（拆除与设备丢失的用例靠它）；
 *   · 每次调用与每一步都记进调用表，用例按次序核对。
 *
 * 节点映射与取值的来源：开发板实测 VDPU381=1、VDPU981=2、VEPU580=3；"AV1 关、编码开"
 * 时 VDPU381=1、VDPU981 没有节点、VEPU580=2（后一条用作没有 VDPU981 的用例）。
 *
 * 用例（与十条对应）：
 *   1. 2 个等待、1 个命令缓冲、2 个信号的次序与工作线程的 CPU 等 P、信号 X，以及
 *      调用线程不做 CPU 等待（工作线程已在等 P 时提交线程早已返回）。
 *   2. 空提交只有等待与信号，段号不动。
 *   3. 连续 100 次提交：P、X 严格 1～100，X 由工作线程一个线程按序信号。
 *   4. 任务执行返回失败：X 仍信号，后面的段仍然执行。
 *   5. 五步各自失败：取过段号的四步失败时 X 恰好一次、队列置丢失；第 ④ 步（入队）
 *      不调内核，它的任务分配失败发生在取段号之前——不取段号、不信号 X、回
 *      VK_ERROR_OUT_OF_HOST_MEMORY、队列不置丢失。
 *   6. P 一直不到、设备置移除：工作线程在一片内退出等待、信号 X、不执行任务。
 *   7. 拆除时还有 3 段排队（设备丢失）：三段 X 按序信号，不挂。
 *   8. 没有 VDPU981：角色表没有 SHADOW_AUX，向它提交回 -EINVAL 并写一行；别的线程
 *      调工作线程的入口同样回 -EINVAL。
 *   9. 一次 CPU 等待的上限（panvk_video_queue_wait_fence）：等的值一直不来时等满上限
 *      回 -ETIMEDOUT、队列置丢失、写一行原因，此后的等待按设备丢失回 -ENODEV；已到点
 *      与 point 为 0 都不进分片；值在分片之间到点时回 0、队列不置丢失。
 *  10. P 一直不来而设备没丢：工作线程等满上限、不执行任务、按序信号 X、队列置丢失
 *      （没有这条上限时线程停在这里，应用停在 vkWaitForFences 上）。
 *  11. 主上下文没有走到本段的应用信号（第 ⑤ 步之后的 A = k 没执行）：作业跑完、X 照
 *      常信号，工作线程等 A 等满上限、写一行原因、队列置丢失，此后的等待回 -ENODEV。
 *  12. A 在分片之间到点（主上下文晚一步走到第 ⑤ 步）：一片之后回 0、队列不置丢失。
 *
 * 等待的上限经 panvk_video_queue_test_wait_limit 压到几十毫秒：真实的上限是
 * PANVK_VIDEO_WAIT_LIMIT_MS（10 秒）。
 *
 * 另核：建队列时上下文按角色次序建出、三条栅栏随后建出；拆队列时先拆三条栅栏再逆序
 * 拆上下文；建上下文中途失败时按相反次序拆掉已建的并返回 VK_ERROR_INITIALIZATION_FAILED。
 *
 * 用例 9 对整段等待计时，这一段里会写原因行；stderr 先改接到临时文件、进程结束时
 * 回放（panvk_video_test_stderr.h），计时不被 meson 读管道的停顿拉长。
 * 只输出文本，不建窗口，不碰开发板。
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

#define PANVK_VIDEO_DEVICE_IMPL 1

#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* stderr 改接到临时文件、进程结束时回放：写日志不被 meson 读管道的停顿堵住 */
#include "panvk_video_test_stderr.h"

#include "genxml/gen_macros.h"

#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_offline.h"
#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_queue.h"
#include "vk_command_buffer.h"
#include "vk_wddm_sync.h"   /* 读数：vk_wddm_sync_activity 的 video_last 快照 */

#include "kmod/pan_kmod.h"
#include "kmod/pan_wddm_fence.h"
#include "kmod/pan_wddm_kmod_video_core.h"

#include "util/list.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/u_atomic.h"

#include "c11/threads.h"

#include "vk_queue.h"
#include "vk_sync.h"

static struct panvk_offline *offline;
static int failures;

static VkDevice
device_handle(void)
{
   return panvk_device_to_handle(&offline->dev);
}

/* 任务分配的记账（task_destroy 的可见结果：分配过的每一段都要放回同一块）。
 * free 回调只认目标任务那一块：任务由工作线程在信号 X、等完应用信号之后才放回，队列
 * 与命令缓冲池等别的分配不进这份账。命中时把 task_freed 置 1（原子量），断言前带超时
 * 等它，消除"测试看到 X 就立刻读计数"的一次性窗口。 */
static struct {
   uint32_t allocs;
   uint32_t frees;
   void *last_alloc;
   void *last_free;
   size_t last_size;
   /* 目标任务的指针（task_create 的那一块）与"已回收"的原子读数 */
   void *task_ptr;
   uint32_t task_freed;
} hostmem;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 开发板打印过的上下文句柄形态（kmtsmoke 的 0x40000300）。 */
#define FAKE_VCONTEXT 0x40000300ull

/* ------------------------------------------------------------------ */
/* 调用记录                                                            */
/* ------------------------------------------------------------------ */

#define MAX_STEPS 256
#define STEP_NAME_LEN 56

static struct {
   mtx_t lock;
   char line[MAX_STEPS][STEP_NAME_LEN];
   uint32_t count;
} steps;

static void
steps_init(void)
{
   mtx_init(&steps.lock, mtx_plain);
   steps.count = 0;
}

static void
steps_reset(void)
{
   mtx_lock(&steps.lock);
   steps.count = 0;
   mtx_unlock(&steps.lock);
}

/* 已记录的步数（含超出上限的，只用于"拆除之前"这类先后核对）。 */
static uint32_t
steps_total(void)
{
   mtx_lock(&steps.lock);
   const uint32_t n = steps.count;
   mtx_unlock(&steps.lock);
   return n;
}

static void
step_record(const char *format, ...)
{
   char line[STEP_NAME_LEN];

   va_list ap;
   va_start(ap, format);
   vsnprintf(line, sizeof(line), format, ap);
   va_end(ap);

   mtx_lock(&steps.lock);
   const uint32_t i = steps.count;
   if (i < MAX_STEPS)
      snprintf(steps.line[i], STEP_NAME_LEN, "%s", line);
   steps.count++;
   mtx_unlock(&steps.lock);
}

/* 第一条以 prefix 开头的步骤的下标；没有时回 -1。 */
static int
step_index_prefix(const char *prefix)
{
   mtx_lock(&steps.lock);
   const uint32_t n = steps.count < MAX_STEPS ? steps.count : MAX_STEPS;
   int found = -1;

   for (uint32_t i = 0; i < n; i++) {
      if (strncmp(steps.line[i], prefix, strlen(prefix)) == 0) {
         found = (int)i;
         break;
      }
   }

   mtx_unlock(&steps.lock);
   return found;
}

static unsigned
step_count_prefix(const char *prefix)
{
   mtx_lock(&steps.lock);
   const uint32_t n = steps.count < MAX_STEPS ? steps.count : MAX_STEPS;
   unsigned found = 0;

   for (uint32_t i = 0; i < n; i++) {
      if (strncmp(steps.line[i], prefix, strlen(prefix)) == 0)
         found++;
   }

   mtx_unlock(&steps.lock);
   return found;
}

/* ------------------------------------------------------------------ */
/* 假栅栏                                                              */
/* ------------------------------------------------------------------ */

/* 一条假监视栅栏：cpu_va 指向本结构里的计数，假 CPU 信号写它、pan_wddm_fence_read
 * 读它。 */
struct fake_fence {
   uint64_t value;
   struct pan_wddm_fence fence;
};

static struct fake_fence fake_p;
static struct fake_fence fake_x;
static struct fake_fence fake_app;
static struct fake_fence fake_ctx_fence[PANVK_VIDEO_ROLE_COUNT];

/* 栅栏的名字（记录用）：P、X、A 与上下文栅栏 */
static const char *
fake_fence_name(const struct pan_wddm_fence *fence)
{
   if (fence->cpu_va == (const volatile uint64_t *)&fake_p.value)
      return "P";
   if (fence->cpu_va == (const volatile uint64_t *)&fake_x.value)
      return "X";
   if (fence->cpu_va == (const volatile uint64_t *)&fake_app.value)
      return "A";
   return "-";
}

static void
fake_fence_init(struct fake_fence *f, uint32_t handle)
{
   memset(f, 0, sizeof(*f));
   f->value = 0;
   f->fence.handle = handle;
   f->fence.cpu_va = (volatile uint64_t *)&f->value;
   f->fence.gpu_va = 0;
}

/* ------------------------------------------------------------------ */
/* 假入口的开关与计数                                                  */
/* ------------------------------------------------------------------ */

static struct {
   /* 第 n 次（1 起）建上下文失败；0 = 不失败 */
   uint32_t ctx_create_fail_at;
   /* 第 n 次（1 起）建栅栏失败；0 = 不失败 */
   uint32_t fence_create_fail_at;
   /* 应用等待失败 */
   bool app_wait_fails;
   /* 应用信号第 n 个（1 起）失败；0 = 不失败 */
   uint32_t app_signal_fail_at;
   /* GPU 信号 P 失败 */
   bool p_signal_fails;
   /* GPU 等 X 失败 */
   bool x_wait_fails;
   /* 任务执行在这一段失败；0 = 不失败 */
   uint32_t task_fail_segment;
   /* 下一次分片把 P 发出去（模拟 GPU 执行完主上下文上的信号包） */
   bool p_publish_enabled;
   /* 待发的 P 值（GPU 信号 P 时记下，分片时写进栅栏） */
   uint64_t p_publish;
   /* 假分片等待的睡眠（微秒）；真实的分片是 100 毫秒，单测缩短 */
   uint32_t slice_sleep_us;
   /* 应用信号 A 不写：主上下文没有走到本段的第 ⑤ 步之后（等满上限的用例） */
   bool app_signal_stalls;
   /* A 的值留给分片等待写：信号在分片之间到点 */
   bool app_publish_late;
   /* 待发的 A 值 */
   uint64_t app_publish;
} fake;

static struct {
   uint32_t ctx_create_calls;
   uint32_t ctx_destroy_calls;
   uint32_t fence_create_calls;
   uint32_t fence_destroy_calls;
   uint32_t app_wait_calls;
   uint32_t app_signal_calls;
   uint32_t p_signal_calls;
   uint32_t x_wait_calls;
   uint32_t slice_calls;
   uint32_t task_calls;
   uint32_t p_values[128];
   uint32_t p_value_count;
   uint32_t app_fence_signal_calls;
   uint32_t app_fence_values[128];
   uint32_t app_fence_value_count;
   uint32_t x_values[128];
   uint32_t x_value_count;
   uint32_t last_app_wait_count;
   uint32_t last_ctx_node[PANVK_VIDEO_ROLE_COUNT];
   uint32_t last_ctx_unit[PANVK_VIDEO_ROLE_COUNT];
   int last_worker_submit_ret;
   bool worker_submit_asked;
} stats;

static void
stats_reset(void)
{
   memset(&stats, 0, sizeof(stats));
   memset(&hostmem, 0, sizeof(hostmem));
   stats.last_worker_submit_ret = 0x7fffffff;
}

/* ------------------------------------------------------------------ */
/* 假入口                                                              */
/* ------------------------------------------------------------------ */

static int
fake_ctx_create(struct pan_kmod_dev *dev, uint32_t node_ordinal, uint32_t unit,
                struct pan_wddm_kmod_video_core_ctx *ctx,
                const struct pan_wddm_kmod_video_core_log *log)
{
   (void)log;

   const uint32_t call = ++stats.ctx_create_calls;

   stats.last_ctx_node[call - 1] = node_ordinal;
   stats.last_ctx_unit[call - 1] = unit;

   step_record("ctx-create:unit=%u:gpu_va=0x%x", unit, 0x1000 + call);

   if (fake.ctx_create_fail_at == call)
      return -1;

   fake_ctx_fence[call - 1].fence.handle = 0xa0 + call;

   *ctx = (struct pan_wddm_kmod_video_core_ctx){
      .dev = dev,
      .hcontext = FAKE_VCONTEXT + call,
      .cmdbuf = {
         .paging_queue = 0x11,
         .sync_object = 0x12,
         .allocation = 0x13,
         .size = 4096,
         .gpu_va = 0x1000 + call,
      },
      .fence = fake_ctx_fence[call - 1].fence,
      .fence_value = 0,
   };

   return 0;
}

static void
fake_ctx_destroy(struct pan_wddm_kmod_video_core_ctx *ctx)
{
   stats.ctx_destroy_calls++;

   step_record("ctx-destroy:gpu_va=0x%" PRIx64, ctx->cmdbuf.gpu_va);
}

static int
fake_fence_create(struct pan_kmod_dev *dev, uint64_t initial_value,
                  struct pan_wddm_fence *out)
{
   (void)dev;
   (void)initial_value;

   const uint32_t call = ++stats.fence_create_calls;

   step_record("fence-create:%u", call);

   if (fake.fence_create_fail_at == call)
      return -1;

   /* 第一次是 P，第二次是 X，第三次是 A（队列按这个次序建三条组栅栏） */
   *out = call == 1 ? fake_p.fence
                    : (call == 2 ? fake_x.fence : fake_app.fence);
   out->handle = call == 1 ? 0xb0 : (call == 2 ? 0xb1 : 0xb2);

   return 0;
}

static int32_t
fake_fence_destroy(struct pan_kmod_dev *dev, const struct pan_wddm_fence *fence)
{
   (void)dev;

   stats.fence_destroy_calls++;

   step_record("fence-destroy:%s", fake_fence_name(fence));

   return 0;
}

static int
fake_fence_cpu_signal(struct pan_kmod_dev *dev,
                      const struct pan_wddm_fence *fence, uint64_t value)
{
   (void)dev;

   if (fence->cpu_va == (const volatile uint64_t *)&fake_x.value) {
      step_record("X-cpu-signal:%" PRIu64, value);

      /* 先记账再发布：测试线程看到 X 到点（p_atomic_read 是 acquire）就去读
       * x_value_count，发布在前时会读到还没加上的计数 */
      if (stats.x_value_count < ARRAY_SIZE(stats.x_values))
         stats.x_values[stats.x_value_count++] = (uint32_t)value;

      p_atomic_set(&fake_x.value, value);
   } else if (fence->cpu_va == (const volatile uint64_t *)&fake_app.value) {
      step_record("A-cpu-signal:%" PRIu64, value);
      p_atomic_set(&fake_app.value, value);
   } else {
      step_record("P-cpu-signal:%" PRIu64, value);
      p_atomic_set(&fake_p.value, value);
   }

   return 0;
}

static int
fake_fence_cpu_wait(struct pan_kmod_dev *dev, const struct pan_wddm_fence *fence,
                    uint64_t point, const struct pan_wddm_kmod_video_core_log *log,
                    const char *where)
{
   (void)dev;
   (void)log;
   (void)where;

   step_record("ctx-cpu-wait:%" PRIu64, point);

   return pan_wddm_fence_read(fence) >= point ? 0 : -ETIMEDOUT;
}

/* 假的分片等待。真实的一层每片等 100 毫秒；这里睡一小段（用例给的微秒数），并在
 * 开启时把待发的 P 值写进栅栏：等于模拟 GPU 执行完主上下文上那份信号包。 */
static uint64_t slice_last_point;

static int
fake_fence_cpu_wait_slice(struct pan_kmod_dev *dev,
                          const struct pan_wddm_fence *fence, uint64_t point,
                          uint64_t abs_timeout_ns)
{
   (void)dev;
   (void)abs_timeout_ns;

   stats.slice_calls++;

   /* 同一个点只在第一次分片记一行：P 一直不到的用例会反复进来 */
   if (point != slice_last_point) {
      slice_last_point = point;
      step_record("%s-wait-slice:%" PRIu64, fake_fence_name(fence), point);
   }

   if (fake.p_publish_enabled && fake.p_publish != 0 &&
       fence->cpu_va == (const volatile uint64_t *)&fake_p.value)
      p_atomic_set(&fake_p.value, fake.p_publish);

   if (fake.app_publish != 0 &&
       fence->cpu_va == (const volatile uint64_t *)&fake_app.value)
      p_atomic_set(&fake_app.value, fake.app_publish);

   const struct timespec ts = { 0, (long)fake.slice_sleep_us * 1000l };

   thrd_sleep(&ts, NULL);

   return pan_wddm_fence_read(fence) >= point ? 0 : -ETIMEDOUT;
}

static int
fake_fence_gpu_signal(struct pan_kmod_dev *dev, uint64_t hcontext,
                      const struct pan_wddm_fence *fence, uint64_t value)
{
   (void)dev;

   step_record("gpu-signal:%" PRIx64 ":%" PRIu64, hcontext, value);

   if (fence->cpu_va == (const volatile uint64_t *)&fake_p.value) {
      if (fake.p_signal_fails)
         return -1;

      stats.p_signal_calls++;
      if (stats.p_value_count < ARRAY_SIZE(stats.p_values))
         stats.p_values[stats.p_value_count++] = (uint32_t)value;
      /* 待发值留给分片等待：主上下文上的信号包要等应用等待满足才执行 */
      fake.p_publish = value;
   }

   if (fence->cpu_va == (const volatile uint64_t *)&fake_app.value) {
      /* 本段的应用信号 A：主上下文走到第 ⑤ 步之后才执行。默认立即写（正常路径）；
       * app_signal_stalls 时不写（主上下文没有走到），app_publish_late 时留给分片
       * 等待写（信号在分片之间到点）。 */
      stats.app_fence_signal_calls++;
      if (stats.app_fence_value_count < ARRAY_SIZE(stats.app_fence_values))
         stats.app_fence_values[stats.app_fence_value_count++] = (uint32_t)value;

      if (!fake.app_signal_stalls) {
         if (fake.app_publish_late)
            fake.app_publish = value;
         else
            p_atomic_set(&fake_app.value, value);
      }
   }

   return 0;
}

static int
fake_fence_gpu_wait(struct pan_kmod_dev *dev, uint64_t hcontext, uint32_t count,
                    const struct pan_wddm_fence *fences, const uint64_t *values)
{
   (void)dev;

   step_record("gpu-wait:%" PRIx64 ":%" PRIu64, hcontext,
               count != 0 ? values[0] : 0);

   stats.x_wait_calls++;

   if (fake.x_wait_fails && count != 0 &&
       fences[0].cpu_va == (const volatile uint64_t *)&fake_x.value)
      return -1;

   return 0;
}

static VkResult
fake_app_gpu_wait(uint64_t hcontext, uint32_t count,
                  const struct vk_sync_wait *waits)
{
   (void)waits;

   step_record("app-wait:%" PRIx64 ":%u", hcontext, count);

   stats.app_wait_calls++;
   stats.last_app_wait_count = count;

   if (fake.app_wait_fails)
      return VK_ERROR_DEVICE_LOST;

   return VK_SUCCESS;
}

static VkResult
fake_app_gpu_signal(uint64_t hcontext, const struct vk_sync_signal *signal)
{
   const uint32_t call = ++stats.app_signal_calls;

   step_record("app-signal:%" PRIx64 ":%u:%" PRIu64, hcontext, call,
               signal->signal_value);

   if (fake.app_signal_fail_at == call)
      return VK_ERROR_DEVICE_LOST;

   return VK_SUCCESS;
}

static int
fake_task_execute(struct panvk_video_queue *queue,
                  const struct panvk_video_task *task)
{
   step_record("task:%u", task->segment);

   stats.task_calls++;

   /* 没有 VDPU981 的用例让工作线程自己试一次影子辅助角色的提交：它不在计划里，
    * 回 -EINVAL（这一条只能在任务里试，别的线程先撞上"不是工作线程"） */
   if (stats.worker_submit_asked) {
      uint64_t fence_value = 0;

      stats.last_worker_submit_ret =
         panvk_video_worker_submit(queue, PANVK_VIDEO_ROLE_SHADOW_AUX, NULL, 1, 2,
                                   "", &fence_value);
   }

   if (fake.task_fail_segment == task->segment)
      return -1;

   return 0;
}

static const struct panvk_video_device_queue_ops fake_queue_ops = {
   .ctx_create = fake_ctx_create,
   .ctx_destroy = fake_ctx_destroy,
   .fence_create = fake_fence_create,
   .fence_destroy = fake_fence_destroy,
   .fence_cpu_signal = fake_fence_cpu_signal,
   .fence_cpu_wait = fake_fence_cpu_wait,
   .fence_cpu_wait_slice = fake_fence_cpu_wait_slice,
   .fence_gpu_signal = fake_fence_gpu_signal,
   .fence_gpu_wait = fake_fence_gpu_wait,
   .app_gpu_wait = fake_app_gpu_wait,
   .app_gpu_signal = fake_app_gpu_signal,
   .task_execute = fake_task_execute,
};

/* ------------------------------------------------------------------ */
/* 环境的分配回调（任务分配失败的用例换掉设备的分配回调）              */
/* ------------------------------------------------------------------ */

static bool fake_host_alloc_fails;

static void *
fake_host_alloc(void *user_data, size_t size, size_t align,
                VkSystemAllocationScope scope)
{
   (void)user_data;
   (void)align;
   (void)scope;

   if (fake_host_alloc_fails)
      return NULL;

   void *ptr = malloc(size);

   if (ptr != NULL) {
      hostmem.allocs++;
      hostmem.last_alloc = ptr;
      hostmem.task_ptr = ptr;
      hostmem.last_size = size;
   }
   return ptr;
}

static void
fake_host_free(void *user_data, void *ptr)
{
   (void)user_data;

   /* 只统计目标任务那一块，并把"已回收"记成原子量：free 发生在队列线程信号 X、等完
    * 应用信号之后，测试按下标读计数会在忙时抢在它前面。 */
   if (ptr != NULL && ptr == hostmem.task_ptr) {
      hostmem.last_free = ptr;
      p_atomic_set(&hostmem.frees, 1u);
      p_atomic_set(&hostmem.task_freed, 1u);
   }
   free(ptr);
}

/* ------------------------------------------------------------------ */
/* 环境                                                                */
/* ------------------------------------------------------------------ */

static struct pan_kmod_dev fake_kmod;
static struct panvk_video_device fake_video;

/* 开发板读到的一套视频事实（与 panvk_video_memory_test 的 board_facts 相同）：
 * VDPU381 在节点 1、VDPU981 在节点 2、VEPU580 在节点 3。 */
static struct panvk_video_facts
board_facts(void)
{
   struct panvk_video_facts facts;

   memset(&facts, 0, sizeof(facts));
   facts.node_ordinal[VCORE_C_UNIT_VDPU381 - 1] = 1;
   facts.node_ordinal[VCORE_C_UNIT_VDPU981 - 1] = 2;
   facts.node_ordinal[VCORE_C_UNIT_VEPU580 - 1] = 3;
   facts.nodes_read = 1;

   return facts;
}

/* "AV1 关、编码开"（开发板实测）：VDPU381=1、VDPU981 没有节点、VEPU580=2。 */
static struct panvk_video_facts
board_facts_without_aux(void)
{
   struct panvk_video_facts facts;

   memset(&facts, 0, sizeof(facts));
   facts.node_ordinal[VCORE_C_UNIT_VDPU381 - 1] = 1;
   facts.node_ordinal[VCORE_C_UNIT_VEPU580 - 1] = 2;
   facts.nodes_read = 1;

   return facts;
}

/* 离线设备 + 假视频对象。每个用例都从头建一次：上一个用例可能把设备置成丢失过。 */
static void
env_init(struct panvk_video_facts facts)
{
   char err[256];

   if (!panvk_per_arch(offline_init)(offline, PANVK_OFFLINE_BOARD_GPU_ID,
                                     PANVK_OFFLINE_BOARD_GPU_VARIANT,
                                     PANVK_OFFLINE_BOARD_SHADER_PRESENT, err,
                                     sizeof(err))) {
      printf("FAIL: offline_init: %s\n", err);
      failures++;
      return;
   }

   memset(&fake_kmod, 0, sizeof(fake_kmod));
   memset(&fake_video, 0, sizeof(fake_video));

   fake_video.device = &offline->dev;
   fake_video.kmod = &fake_kmod;
   fake_video.facts = facts;
   fake_video.queue_ops = &fake_queue_ops;
   offline->dev.video = &fake_video;

   /* vk_queue_init 把队列接到设备的队列链表上；离线设备没有走过 vk_device_init，
    * 这里补上运行时会做的那一步（vkDeviceWaitIdle 的遍历也靠它）。 */
   list_inithead(&offline->dev.vk.queues);

   stats_reset();
   steps_reset();
   slice_last_point = 0;
   panvk_video_queue_test_wait_limit(0);
   /* 读数：每个用例从"还没提交过"开始（视频队列写的是进程里的一份全局快照） */
   memset(&vk_wddm_sync_activity, 0, sizeof(vk_wddm_sync_activity));

   memset(&fake, 0, sizeof(fake));
   fake.slice_sleep_us = 1000;
   fake_host_alloc_fails = false;

   fake_fence_init(&fake_p, 0xb0);
   fake_fence_init(&fake_x, 0xb1);
   fake_fence_init(&fake_app, 0xb2);

   for (uint32_t i = 0; i < PANVK_VIDEO_ROLE_COUNT; i++)
      fake_fence_init(&fake_ctx_fence[i], 0xa0 + i);
}

/* 建一条视频解码队列。 */
static struct panvk_video_queue *
queue_new(void)
{
   const float priority = 1.0f;

   const VkDeviceQueueCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = PANVK_QUEUE_FAMILY_VIDEO_DECODE,
      .queueCount = 1,
      .pQueuePriorities = &priority,
   };

   struct vk_queue *vk_queue = NULL;
   VkResult result =
      panvk_video_queue_create(&offline->dev, &info, 0, &vk_queue);

   if (result != VK_SUCCESS) {
      printf("FAIL: panvk_video_queue_create: %d\n", (int)result);
      failures++;
      return NULL;
   }

   return container_of(vk_queue, struct panvk_video_queue, vk);
}

/* 等一个假栅栏的值到点。返回 false 表示超时。 */
static bool
wait_fence_at_least(struct fake_fence *f, uint64_t target, uint32_t timeout_ms)
{
   const uint64_t limit =
      (uint64_t)os_time_get_nano() + (uint64_t)timeout_ms * 1000000ull;

   while ((uint64_t)os_time_get_nano() < limit) {
      if (p_atomic_read(&f->value) >= target)
         return true;

      const struct timespec ts = { 0, 1000000l };

      thrd_sleep(&ts, NULL);
   }

   return p_atomic_read(&f->value) >= target;
}

/* 等一个条件成立。返回 false 表示超时。 */
static bool
wait_until(bool (*pred)(void), uint32_t timeout_ms)
{
   const uint64_t limit =
      (uint64_t)os_time_get_nano() + (uint64_t)timeout_ms * 1000000ull;

   while ((uint64_t)os_time_get_nano() < limit) {
      if (pred())
         return true;

      const struct timespec ts = { 0, 1000000l };

      thrd_sleep(&ts, NULL);
   }

   return pred();
}

/* 目标任务的"已回收"读数（fake_host_free 命中任务指针时置位）。 */
static bool
task_freed(void)
{
   return p_atomic_read(&hostmem.task_freed) != 0u;
}

static bool
pred_slice_called(void)
{
   return stats.slice_calls >= 1;
}

/* 一次提交的零件。命令缓冲指针只作占位：队列只拷指针数组，假任务入口不解引用。 */
static char dummy_cmdbuf;
static struct vk_sync dummy_syncs[8];

static struct vk_command_buffer *
dummy_cmdbuf_ptr(void)
{
   return (struct vk_command_buffer *)(void *)&dummy_cmdbuf;
}

static void
submit_fill(struct vk_queue_submit *submit, struct vk_sync_wait *waits,
            uint32_t wait_count, struct vk_command_buffer **cmdbufs,
            uint32_t cmdbuf_count, struct vk_sync_signal *signals,
            uint32_t signal_count)
{
   memset(submit, 0, sizeof(*submit));
   submit->waits = waits;
   submit->wait_count = wait_count;
   submit->command_buffers = cmdbufs;
   submit->command_buffer_count = cmdbuf_count;
   submit->signals = signals;
   submit->signal_count = signal_count;
}

/* 一个命令缓冲、没有信号、没有等待的提交。 */
static VkResult
submit_one_cmdbuf(struct panvk_video_queue *queue)
{
   struct vk_queue_submit submit;
   struct vk_command_buffer *cmdbufs[1] = { dummy_cmdbuf_ptr() };

   submit_fill(&submit, NULL, 0, cmdbufs, 1, NULL, 0);

   return panvk_video_queue_submit(&queue->vk, &submit);
}

/* 一个命令缓冲、一个信号的提交。 */
static VkResult
submit_one_cmdbuf_one_signal(struct panvk_video_queue *queue)
{
   struct vk_queue_submit submit;
   struct vk_command_buffer *cmdbufs[1] = { dummy_cmdbuf_ptr() };
   struct vk_sync_signal signals[1] = {
      { .sync = &dummy_syncs[4], .stage_mask = 0, .signal_value = 0 },
   };

   submit_fill(&submit, NULL, 0, cmdbufs, 1, signals, 1);

   return panvk_video_queue_submit(&queue->vk, &submit);
}

/* ------------------------------------------------------------------ */
/* 用例 1：一次提交的五步与工作线程                                    */
/* ------------------------------------------------------------------ */

static void
test_submit_five_steps(void)
{
   env_init(board_facts());

   CHECK(PANVK_VIDEO_QUEUE_WAIT_SLICE_MS == 100,
         "the worker's segment start slice is %u ms, want 100",
         (unsigned)PANVK_VIDEO_QUEUE_WAIT_SLICE_MS);

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   /* 建队列的次序：三个角色按节点映射建立（MAIN、SHADOW_MAIN 在 VDPU381 的节点 1，
    * SHADOW_AUX 在 VDPU981 的节点 2），三条组栅栏（P、X、A）随后建出。 */
   CHECK(queue->ctxs.count == 3, "the plan has %u roles, want 3",
         queue->ctxs.count);
   CHECK(stats.last_ctx_node[0] == 1 && stats.last_ctx_node[1] == 1 &&
            stats.last_ctx_node[2] == 2,
         "nodes are %u/%u/%u, want 1/1/2", stats.last_ctx_node[0],
         stats.last_ctx_node[1], stats.last_ctx_node[2]);
   CHECK(stats.last_ctx_unit[0] == 1 && stats.last_ctx_unit[1] == 1 &&
            stats.last_ctx_unit[2] == 2,
         "units are %u/%u/%u, want 1/1/2", stats.last_ctx_unit[0],
         stats.last_ctx_unit[1], stats.last_ctx_unit[2]);
   CHECK(queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_AUX].created,
         "SHADOW_AUX is not created although VDPU981 has a node");
   CHECK(stats.fence_create_calls == 3, "fence creates are %u, want 3",
         stats.fence_create_calls);

   /* 2 个等待、1 个命令缓冲、2 个信号。等待与信号的取值取应用会给的几种：二值信号量
    * 的 0、时间线的小整数。 */
   struct vk_sync_wait waits[2] = {
      { .sync = &dummy_syncs[0], .stage_mask = 0, .wait_value = 0 },
      { .sync = &dummy_syncs[1],
        .stage_mask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .wait_value = 7 },
   };
   struct vk_command_buffer *cmdbufs[1] = { dummy_cmdbuf_ptr() };
   struct vk_sync_signal signals[2] = {
      { .sync = &dummy_syncs[2], .stage_mask = 0, .signal_value = 0 },
      { .sync = &dummy_syncs[3],
        .stage_mask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .signal_value = 9 },
   };
   struct vk_queue_submit submit;

   submit_fill(&submit, waits, 2, cmdbufs, 1, signals, 2);

   steps_reset();
   stats_reset();

   const VkResult result = panvk_video_queue_submit(&queue->vk, &submit);

   CHECK(result == VK_SUCCESS, "submit returned %d", (int)result);

   /* 提交刚返回：P 还没到点（待发值只在工作线程的分片里写）、X 还是 0 */
   CHECK(p_atomic_read(&fake_p.value) == 0 && p_atomic_read(&fake_x.value) == 0,
         "P=%" PRIu64 " X=%" PRIu64 " right after the submit, want 0 and 0",
         p_atomic_read(&fake_p.value), p_atomic_read(&fake_x.value));

   /* 工作线程已经在等 P，而提交线程已经返回：调用线程没有做 CPU 等待 */
   CHECK(wait_until(pred_slice_called, 3000),
         "the worker never waited for P although a segment is queued");
   CHECK(p_atomic_read(&fake_x.value) == 0,
         "X=%" PRIu64 " while the worker is still waiting for P",
         p_atomic_read(&fake_x.value));

   const int app_wait = step_index_prefix("app-wait:");
   const int p_signal = step_index_prefix("gpu-signal:");
   const int x_wait = step_index_prefix("gpu-wait:");
   const int app_signal_1 = step_index_prefix("app-signal:");

   CHECK(app_wait >= 0 && p_signal >= 0 && x_wait >= 0 && app_signal_1 >= 0,
         "steps: app-wait=%d P-signal=%d X-wait=%d app-signal=%d",
         app_wait, p_signal, x_wait, app_signal_1);
   CHECK(app_wait < p_signal, "app wait (%d) is not before the P signal (%d)",
         app_wait, p_signal);
   CHECK(p_signal < x_wait, "the P signal (%d) is not before the X wait (%d)",
         p_signal, x_wait);
   CHECK(x_wait < app_signal_1,
         "the X wait (%d) is not before the application signal (%d)", x_wait,
         app_signal_1);

   CHECK(stats.last_app_wait_count == 2, "application waits carry %u objects, "
         "want 2", stats.last_app_wait_count);
   CHECK(step_count_prefix("app-wait:") == 1,
         "application wait calls: %u, want 1",
         step_count_prefix("app-wait:"));
   CHECK(stats.app_signal_calls == 2, "application signals: %u, want 2",
         stats.app_signal_calls);

   /* 放出 P = 1（模拟 GPU 执行完主上下文上的信号包），工作线程随后执行任务并信号
    * X = 1。 */
   fake.p_publish_enabled = true;

   CHECK(wait_fence_at_least(&fake_x, 1, 3000),
         "X did not reach 1 (X=%" PRIu64 ")", p_atomic_read(&fake_x.value));
   CHECK(stats.x_value_count == 1 && stats.x_values[0] == 1,
         "X values: %u, first %u (want exactly 1, value 1)",
         stats.x_value_count, stats.x_values[0]);
   CHECK(stats.p_value_count == 1 && stats.p_values[0] == 1,
         "P values: %u, first %u (want exactly 1, value 1)",
         stats.p_value_count, stats.p_values[0]);

   const int slice = step_index_prefix("P-wait-slice:");
   const int task = step_index_prefix("task:");
   const int x_signal = step_index_prefix("X-cpu-signal:");

   CHECK(slice >= 0 && task >= 0 && x_signal >= 0,
         "steps: P-slice=%d task=%d X-signal=%d", slice, task, x_signal);
   CHECK(slice < task, "the task (%d) ran before the P wait (%d)", task, slice);
   CHECK(task < x_signal, "X (%d) was signalled before the task (%d)",
         x_signal, task);

   /* 拆除：先拆三条栅栏（A、X、P），再逆序拆上下文（SHADOW_AUX、SHADOW_MAIN、MAIN） */
   const uint32_t before_destroy = steps_total();

   panvk_video_queue_destroy(&queue->vk);

   const int fence_x = step_index_prefix("fence-destroy:X");
   const int fence_p = step_index_prefix("fence-destroy:P");
   const int ctx_aux = step_index_prefix("ctx-destroy:gpu_va=0x1003");
   const int ctx_shadow = step_index_prefix("ctx-destroy:gpu_va=0x1002");
   const int ctx_main = step_index_prefix("ctx-destroy:gpu_va=0x1001");

   CHECK(stats.fence_destroy_calls == 3, "fence destroys: %u, want 3",
         stats.fence_destroy_calls);
   CHECK(fence_x >= (int)before_destroy && fence_p >= (int)before_destroy,
         "the fences were destroyed before the queue teardown (%d, %d; teardown "
         "starts at %u)", fence_x, fence_p, before_destroy);
   CHECK(fence_p > fence_x, "P fence (%d) was destroyed before X (%d)",
         fence_p, fence_x);
   CHECK(ctx_aux >= 0 && ctx_shadow > ctx_aux && ctx_main > ctx_shadow,
         "contexts were not destroyed in reverse role order (aux=%d shadow=%d "
         "main=%d)", ctx_aux, ctx_shadow, ctx_main);
   CHECK(stats.ctx_destroy_calls == 3, "context destroys: %u, want 3",
         stats.ctx_destroy_calls);
}

/* ------------------------------------------------------------------ */
/* 用例 2：空提交                                                      */
/* ------------------------------------------------------------------ */

static void
test_empty_submit(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   struct vk_sync_wait waits[1] = {
      { .sync = &dummy_syncs[0], .stage_mask = 0, .wait_value = 0 },
   };
   struct vk_sync_signal signals[1] = {
      { .sync = &dummy_syncs[1], .stage_mask = 0, .signal_value = 0 },
   };
   struct vk_queue_submit submit;

   submit_fill(&submit, waits, 1, NULL, 0, signals, 1);

   steps_reset();
   stats_reset();

   const VkResult result = panvk_video_queue_submit(&queue->vk, &submit);

   CHECK(result == VK_SUCCESS, "empty submit returned %d", (int)result);
   CHECK(queue->next_segment == 0, "the empty submit took segment %u, want none",
         queue->next_segment);
   CHECK(stats.p_signal_calls == 0 && stats.x_wait_calls == 0,
         "P signals %u, X waits %u (want 0 and 0)", stats.p_signal_calls,
         stats.x_wait_calls);
   CHECK(stats.slice_calls == 0 && stats.task_calls == 0,
         "slices %u, tasks %u (want 0 and 0)", stats.slice_calls,
         stats.task_calls);
   CHECK(step_count_prefix("app-wait:") == 1,
         "application waits: %u, want 1", step_count_prefix("app-wait:"));
   CHECK(step_count_prefix("app-signal:") == 1,
         "application signals: %u, want 1", step_count_prefix("app-signal:"));
   CHECK(p_atomic_read(&fake_x.value) == 0,
         "X=%" PRIu64 " after an empty submit, want 0",
         p_atomic_read(&fake_x.value));

   panvk_video_queue_destroy(&queue->vk);
}

/* ------------------------------------------------------------------ */
/* 用例 3：连续 100 次提交                                             */
/* ------------------------------------------------------------------ */

static void
test_hundred_segments(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   steps_reset();
   stats_reset();

   /* P 由分片发出：每次 GPU 信号 P 记下待发值，工作线程的下一次分片写进栅栏 */
   fake.p_publish_enabled = true;

   for (uint32_t i = 0; i < 100; i++) {
      const VkResult result = submit_one_cmdbuf(queue);

      if (result != VK_SUCCESS) {
         CHECK(false, "submit %u returned %d", i + 1, (int)result);
         break;
      }
   }

   CHECK(wait_fence_at_least(&fake_x, 100, 10000),
         "X did not reach 100 (X=%" PRIu64 ")", p_atomic_read(&fake_x.value));

   CHECK(queue->next_segment == 100, "next segment is %u, want 100",
         queue->next_segment);

   CHECK(stats.p_value_count == 100, "P was signalled %u times, want 100",
         stats.p_value_count);

   bool p_ordered = stats.p_value_count == 100;
   for (uint32_t i = 0; i < stats.p_value_count; i++) {
      if (stats.p_values[i] != i + 1)
         p_ordered = false;
   }
   CHECK(p_ordered, "P values are not strictly 1..100");

   CHECK(stats.x_value_count == 100, "X was signalled %u times, want 100",
         stats.x_value_count);

   bool x_ordered = stats.x_value_count == 100;
   for (uint32_t i = 0; i < stats.x_value_count; i++) {
      if (stats.x_values[i] != i + 1)
         x_ordered = false;
   }
   CHECK(x_ordered, "X values are not strictly 1..100");

   CHECK(stats.task_calls == 100, "tasks ran %u times, want 100",
         stats.task_calls);

   panvk_video_queue_destroy(&queue->vk);
}

/* ------------------------------------------------------------------ */
/* 用例 4：任务执行失败                                                */
/* ------------------------------------------------------------------ */

static void
test_task_failure(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   steps_reset();
   stats_reset();

   fake.p_publish_enabled = true;
   fake.task_fail_segment = 2;

   for (uint32_t i = 0; i < 3; i++) {
      const VkResult result = submit_one_cmdbuf(queue);

      CHECK(result == VK_SUCCESS, "submit %u returned %d", i + 1, (int)result);
   }

   CHECK(wait_fence_at_least(&fake_x, 3, 5000),
         "X did not reach 3 (X=%" PRIu64 ")", p_atomic_read(&fake_x.value));

   CHECK(stats.x_value_count == 3 && stats.x_values[0] == 1 &&
            stats.x_values[1] == 2 && stats.x_values[2] == 3,
         "X values: %u -> %u %u %u (want 3: 1 2 3)", stats.x_value_count,
         stats.x_values[0], stats.x_values[1], stats.x_values[2]);
   CHECK(stats.task_calls == 3,
         "tasks ran %u times, want 3 (the failed segment does not stop the "
         "following ones)", stats.task_calls);
   CHECK(p_atomic_read(&queue->diag.count[PANVK_VIDEO_QUEUE_REASON_TASK_FAILED]) ==
            1,
         "task failure lines: %u, want 1",
         p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_TASK_FAILED]));
   CHECK(!vk_queue_is_lost(&queue->vk),
         "a task failure marked the queue lost");

   panvk_video_queue_destroy(&queue->vk);
}

/* ------------------------------------------------------------------ */
/* 用例 5：五步各自失败                                                */
/* ------------------------------------------------------------------ */

/* 一次提交只取一个段号：X 恰好信号一次、队列置丢失。 */
static void
check_one_segment_lost(struct panvk_video_queue *queue, const char *step)
{
   CHECK(vk_queue_is_lost(&queue->vk), "%s: the queue is not marked lost", step);
   CHECK(wait_fence_at_least(&fake_x, 1, 3000),
         "%s: X did not reach 1 (X=%" PRIu64 ")", step,
         p_atomic_read(&fake_x.value));
   CHECK(stats.x_value_count == 1 && stats.x_values[0] == 1,
         "%s: X values %u -> %u, want exactly one value 1", step,
         stats.x_value_count, stats.x_values[0]);
   CHECK(queue->next_segment == 1, "%s: next segment is %u, want 1", step,
         queue->next_segment);
}

static void
test_step_failures(void)
{
   /* ① 应用的 GPU 等待失败 */
   env_init(board_facts());
   {
      struct panvk_video_queue *queue = queue_new();

      if (queue != NULL) {
         struct vk_queue_submit submit;
         struct vk_sync_wait waits[1] = {
            { .sync = &dummy_syncs[0], .stage_mask = 0, .wait_value = 0 },
         };
         struct vk_command_buffer *cmdbufs[1] = { dummy_cmdbuf_ptr() };

         submit_fill(&submit, waits, 1, cmdbufs, 1, NULL, 0);

         steps_reset();
         stats_reset();
         fake.app_wait_fails = true;

         const VkResult result = panvk_video_queue_submit(&queue->vk, &submit);

         CHECK(result == VK_ERROR_DEVICE_LOST, "step 1: returned %d",
               (int)result);
         CHECK(stats.p_signal_calls == 0 && stats.x_wait_calls == 0,
               "step 1: P signals %u, X waits %u (want 0 and 0)",
               stats.p_signal_calls, stats.x_wait_calls);
         CHECK(p_atomic_read(&queue->diag.count[PANVK_VIDEO_QUEUE_REASON_APP_WAIT])
                  == 1,
               "step 1: reason lines %u, want 1",
               p_atomic_read(
                  &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_APP_WAIT]));
         check_one_segment_lost(queue, "step 1");

         panvk_video_queue_destroy(&queue->vk);
      }
   }

   /* ② GPU 信号 P 失败 */
   env_init(board_facts());
   {
      struct panvk_video_queue *queue = queue_new();

      if (queue != NULL) {
         steps_reset();
         stats_reset();
         fake.p_signal_fails = true;

         const VkResult result = submit_one_cmdbuf(queue);

         CHECK(result == VK_ERROR_DEVICE_LOST, "step 2: returned %d",
               (int)result);
         CHECK(stats.p_signal_calls == 0, "step 2: P signals %u, want 0",
               stats.p_signal_calls);
         CHECK(stats.x_wait_calls == 0, "step 2: X waits %u, want 0",
               stats.x_wait_calls);
         CHECK(p_atomic_read(&queue->diag.count[PANVK_VIDEO_QUEUE_REASON_P_SIGNAL])
                  == 1,
               "step 2: reason lines %u, want 1",
               p_atomic_read(
                  &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_P_SIGNAL]));
         check_one_segment_lost(queue, "step 2");

         panvk_video_queue_destroy(&queue->vk);
      }
   }

   /* ③ GPU 等 X 失败 */
   env_init(board_facts());
   {
      struct panvk_video_queue *queue = queue_new();

      if (queue != NULL) {
         steps_reset();
         stats_reset();
         fake.x_wait_fails = true;

         const VkResult result = submit_one_cmdbuf(queue);

         CHECK(result == VK_ERROR_DEVICE_LOST, "step 3: returned %d",
               (int)result);
         CHECK(stats.p_signal_calls == 1, "step 3: P signals %u, want 1",
               stats.p_signal_calls);
         CHECK(stats.x_wait_calls == 1, "step 3: X waits %u, want 1",
               stats.x_wait_calls);
         CHECK(p_atomic_read(&queue->diag.count[PANVK_VIDEO_QUEUE_REASON_X_WAIT])
                  == 1,
               "step 3: reason lines %u, want 1",
               p_atomic_read(&queue->diag.count[PANVK_VIDEO_QUEUE_REASON_X_WAIT]));
         check_one_segment_lost(queue, "step 3");

         panvk_video_queue_destroy(&queue->vk);
      }
   }

   /* ④ 入队：这一步不调内核。它的任务分配失败发生在取段号之前——不取段号、不信号
    * X、返回 VK_ERROR_OUT_OF_HOST_MEMORY，队列不置丢失。 */
   env_init(board_facts());
   {
      struct panvk_video_queue *queue = queue_new();

      if (queue != NULL) {
         steps_reset();
         stats_reset();

         const VkAllocationCallbacks saved = offline->dev.vk.alloc;

         offline->dev.vk.alloc = (VkAllocationCallbacks){
            .pfnAllocation = fake_host_alloc,
            .pfnFree = fake_host_free,
         };
         fake_host_alloc_fails = true;

         const VkResult result = submit_one_cmdbuf(queue);

         fake_host_alloc_fails = false;
         offline->dev.vk.alloc = saved;

         CHECK(result == VK_ERROR_OUT_OF_HOST_MEMORY, "step 4: returned %d",
               (int)result);
         CHECK(queue->next_segment == 0,
               "step 4: the allocation failure took segment %u, want none",
               queue->next_segment);
         CHECK(stats.x_value_count == 0 && stats.p_signal_calls == 0 &&
                  stats.x_wait_calls == 0,
               "step 4: X %u, P %u, X waits %u (want 0, 0, 0)",
               stats.x_value_count, stats.p_signal_calls, stats.x_wait_calls);
         CHECK(!vk_queue_is_lost(&queue->vk),
               "step 4: the allocation failure marked the queue lost");

         panvk_video_queue_destroy(&queue->vk);
      }
   }

   /* ⑤ GPU 信号应用的信号失败 */
   env_init(board_facts());
   {
      struct panvk_video_queue *queue = queue_new();

      if (queue != NULL) {
         steps_reset();
         stats_reset();
         fake.app_signal_fail_at = 1;

         const VkResult result = submit_one_cmdbuf_one_signal(queue);

         CHECK(result == VK_ERROR_DEVICE_LOST, "step 5: returned %d",
               (int)result);
         CHECK(stats.p_signal_calls == 1 && stats.x_wait_calls == 1,
               "step 5: P %u, X waits %u (want 1 and 1)", stats.p_signal_calls,
               stats.x_wait_calls);
         CHECK(p_atomic_read(&queue->diag.count[PANVK_VIDEO_QUEUE_REASON_APP_SIGNAL])
                  == 1,
               "step 5: reason lines %u, want 1",
               p_atomic_read(
                  &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_APP_SIGNAL]));
         check_one_segment_lost(queue, "step 5");

         panvk_video_queue_destroy(&queue->vk);
      }
   }
}

/* ------------------------------------------------------------------ */
/* 用例 6：P 一直不到、设备置移除                                      */
/* ------------------------------------------------------------------ */

static void
test_segment_start_never_arrives(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   steps_reset();
   stats_reset();

   /* P 不发出去：工作线程一直分片等 */
   fake.p_publish_enabled = false;

   const VkResult result = submit_one_cmdbuf(queue);

   CHECK(result == VK_SUCCESS, "submit returned %d", (int)result);

   CHECK(wait_until(pred_slice_called, 3000),
         "the worker did not enter a slice waiting for P");
   CHECK(stats.task_calls == 0, "the task ran before P arrived");

   /* 设备置移除：工作线程在一片内退出等待，不执行任务，信号 X */
   vk_device_set_lost(&offline->dev.vk, "test: the device is removed");

   const uint32_t slices_before = stats.slice_calls;

   CHECK(wait_fence_at_least(&fake_x, 1, 2000),
         "X did not reach 1 within 2 s after the device was removed (X=%" PRIu64
         ")", p_atomic_read(&fake_x.value));

   CHECK(p_atomic_read(&fake_p.value) == 0,
         "P=%" PRIu64 " although it was never published",
         p_atomic_read(&fake_p.value));
   CHECK(stats.task_calls == 0,
         "the task ran although the device was removed");
   CHECK(stats.x_value_count == 1 && stats.x_values[0] == 1,
         "X values %u -> %u, want exactly one value 1", stats.x_value_count,
         stats.x_values[0]);
   /* 退出等待靠分片的边界：从置丢失到信号 X，最多再进一片 */
   CHECK(stats.slice_calls <= slices_before + 1,
         "the worker entered %u more slices after the device was removed, want "
         "at most 1", stats.slice_calls - slices_before);

   panvk_video_queue_destroy(&queue->vk);
}

/* ------------------------------------------------------------------ */
/* 用例 7：拆除时还有 3 段排队                                         */
/* ------------------------------------------------------------------ */

static struct panvk_video_queue *queue_of_test;

static bool
pred_three_queued(void)
{
   if (stats.slice_calls == 0)
      return false;

   mtx_lock(&queue_of_test->worker.mutex);
   const bool done = queue_of_test->worker.queued == 2;
   mtx_unlock(&queue_of_test->worker.mutex);

   /* 工作线程取走了第一段、停在该段的 P 上，链表里还剩第二、三段 */
   return done && queue_of_test->next_segment == 3 &&
          stats.x_value_count == 0 && stats.task_calls == 0;
}

static void
test_teardown_with_three_queued(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   steps_reset();
   stats_reset();

   fake.p_publish_enabled = false;
   queue_of_test = queue;

   for (uint32_t i = 0; i < 3; i++) {
      const VkResult result = submit_one_cmdbuf(queue);

      CHECK(result == VK_SUCCESS, "submit %u returned %d", i + 1, (int)result);
   }

   CHECK(queue->next_segment == 3, "next segment is %u, want 3",
         queue->next_segment);
   CHECK(wait_until(pred_three_queued, 3000),
         "three segments did not stay queued (queued=%u, slices=%u)",
         queue->worker.queued, stats.slice_calls);

   /* 设备丢失：工作线程等不到 P，拆除时不再执行任务，只按序信号 X */
   vk_device_set_lost(&offline->dev.vk, "test: the device is removed");

   panvk_video_queue_destroy(&queue->vk);
   queue_of_test = NULL;

   CHECK(stats.task_calls == 0,
         "tasks ran %u times although the device was removed and the queue was "
         "destroyed", stats.task_calls);
   CHECK(stats.x_value_count == 3 && stats.x_values[0] == 1 &&
            stats.x_values[1] == 2 && stats.x_values[2] == 3,
         "X values: %u -> %u %u %u (want 3: 1 2 3)", stats.x_value_count,
         stats.x_values[0], stats.x_values[1], stats.x_values[2]);
}

/* ------------------------------------------------------------------ */
/* 用例 8：没有 VDPU981                                                */
/* ------------------------------------------------------------------ */

static void
test_without_aux_node(void)
{
   env_init(board_facts_without_aux());

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   /* 开发板"AV1 关、编码开"时的节点映射：VDPU381=1、VDPU981 没有节点 */
   CHECK(queue->ctxs.count == 2, "the plan has %u roles, want 2",
         queue->ctxs.count);
   CHECK(!queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_AUX].created,
         "SHADOW_AUX is created although VDPU981 has no node");
   CHECK(stats.ctx_create_calls == 2, "context creates are %u, want 2",
         stats.ctx_create_calls);
   CHECK(queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_AUX].node_ordinal == 0,
         "SHADOW_AUX node ordinal is %u, want 0",
         queue->ctxs.slot[PANVK_VIDEO_ROLE_SHADOW_AUX].node_ordinal);

   /* 别的线程调工作线程的入口：回 -EINVAL，写一行，队列不置丢失 */
   uint64_t fence_value = 0;

   const int main_thread_ret =
      panvk_video_worker_submit(queue, PANVK_VIDEO_ROLE_SHADOW_MAIN, NULL, 1, 2,
                                "H264", &fence_value);

   CHECK(main_thread_ret == -EINVAL,
         "the worker entry outside the worker returned %d, want -EINVAL",
         main_thread_ret);
   CHECK(p_atomic_read(&queue->diag.count[PANVK_VIDEO_QUEUE_REASON_NOT_WORKER]) ==
            1,
         "not-worker lines: %u, want 1",
         p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_NOT_WORKER]));

   /* 工作线程里向不在计划里的角色提交：回 -EINVAL，写的是角色不在计划里那一行 */
   steps_reset();
   stats_reset();
   stats.worker_submit_asked = true;
   fake.p_publish_enabled = true;

   const VkResult result = submit_one_cmdbuf(queue);

   CHECK(result == VK_SUCCESS, "submit returned %d", (int)result);
   CHECK(wait_fence_at_least(&fake_x, 1, 3000),
         "X did not reach 1 (X=%" PRIu64 ")", p_atomic_read(&fake_x.value));
   CHECK(stats.last_worker_submit_ret == -EINVAL,
         "submitting to the absent role returned %d, want -EINVAL",
         stats.last_worker_submit_ret);
   CHECK(p_atomic_read(&queue->diag.count[PANVK_VIDEO_QUEUE_REASON_ROLE_ABSENT]) ==
            1,
         "role-absent lines: %u, want 1",
         p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_ROLE_ABSENT]));
   CHECK(!vk_queue_is_lost(&queue->vk),
         "a refused frame submission marked the queue lost");

   panvk_video_queue_destroy(&queue->vk);
}

/* ------------------------------------------------------------------ */
/* 用例 9：一次 CPU 等待的上限                                         */
/* ------------------------------------------------------------------ */

/* 等的值一直不来（作业没有执行、作业的栅栏信号没有排上）：等满一次等待的上限回
 * -ETIMEDOUT，队列置丢失，写一行"等满上限"的原因；不再无限等下去。 */
static void
test_fence_wait_limit(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   steps_reset();
   stats_reset();
   panvk_video_queue_test_wait_limit(60);

   /* 影子上上下文的栅栏没有作业会写它：等的这个值永远不来 */
   const struct fake_fence *never = &fake_ctx_fence[PANVK_VIDEO_ROLE_SHADOW_MAIN];

   const int64_t t0 = os_time_get_nano();
   const int ret =
      panvk_video_queue_wait_fence(queue, &never->fence, 7, "job-slot");
   const int64_t waited_ms = (os_time_get_nano() - t0) / 1000000ll;

   CHECK(ret == -ETIMEDOUT, "the wait returned %d, want -ETIMEDOUT", ret);
   CHECK(waited_ms >= 60,
         "the wait gave up after %" PRId64 " ms, want at least the 60 ms limit",
         waited_ms);
   CHECK(waited_ms < 5000,
         "the wait took %" PRId64 " ms, want it bounded by the limit", waited_ms);
   CHECK(stats.slice_calls >= 1, "the wait entered no slice");
   CHECK(vk_queue_is_lost(&queue->vk),
         "the queue is not lost after a fence wait ran into its limit");
   CHECK(p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_FENCE_WAIT_TIMEOUT]) == 1,
         "fence-wait-timeout lines: %u, want 1",
         p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_FENCE_WAIT_TIMEOUT]));

   /* 队列已丢失：下一次等待按设备丢失回 -ENODEV，不再进分片 */
   const uint32_t slices_before = stats.slice_calls;

   CHECK(panvk_video_queue_wait_fence(queue, &never->fence, 7, "job-slot") ==
            -ENODEV,
         "a second wait after the queue was lost did not return -ENODEV");
   CHECK(stats.slice_calls == slices_before,
         "a second wait after the queue was lost entered a slice");

   panvk_video_queue_destroy(&queue->vk);
}

/* 值在分片之间到点：回 0，队列不置丢失。point 为 0 与已到点都不进分片。 */
static void
test_fence_wait_reached(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   steps_reset();
   stats_reset();
   panvk_video_queue_test_wait_limit(60);

   /* point 为 0：不等 */
   CHECK(panvk_video_queue_wait_fence(queue, &fake_ctx_fence[1].fence, 0,
                                     "job-slot") == 0,
         "a wait for point 0 did not return 0");
   CHECK(stats.slice_calls == 0, "a wait for point 0 entered a slice");

   /* 已到点：先读后等，不进分片 */
   p_atomic_set(&fake_ctx_fence[1].value, 5ull);
   CHECK(panvk_video_queue_wait_fence(queue, &fake_ctx_fence[1].fence, 5,
                                     "job-slot") == 0,
         "a wait for a value the fence already reads did not return 0");
   CHECK(stats.slice_calls == 0,
         "a wait for a value the fence already reads entered a slice");

   /* 值在分片之间到点：假分片把待发的 P 值写进栅栏，第一片之后即到点 */
   fake.p_publish_enabled = true;
   fake.p_publish = 3;
   CHECK(panvk_video_queue_wait_fence(queue, &fake_p.fence, 3, "job-slot") == 0,
         "a wait whose value arrives in a slice did not return 0");
   CHECK(stats.slice_calls == 1, "the wait entered %u slices, want 1",
         stats.slice_calls);
   CHECK(!vk_queue_is_lost(&queue->vk),
         "a wait that reached its value marked the queue lost");

   panvk_video_queue_destroy(&queue->vk);
}

/* P 一直不来而设备没丢：工作线程等满上限，不执行任务，按序信号 X，队列置丢失。
 * 没有这条上限时工作线程停在这里，主上下文上的"等 X ≥ k"永远不满足，应用停在
 * vkWaitForFences 上。 */
static void
test_segment_start_limit(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   steps_reset();
   stats_reset();
   panvk_video_queue_test_wait_limit(60);

   /* P 不发出去：工作线程一直分片等 */
   fake.p_publish_enabled = false;

   const VkResult result = submit_one_cmdbuf(queue);

   CHECK(result == VK_SUCCESS, "submit returned %d", (int)result);
   CHECK(wait_fence_at_least(&fake_x, 1, 5000),
         "X did not reach 1 within 5 s although the P wait has a limit (X=%" PRIu64
         ")",
         p_atomic_read(&fake_x.value));
   CHECK(stats.task_calls == 0,
         "the task ran although P never arrived and the wait ran into its limit");
   CHECK(vk_queue_is_lost(&queue->vk),
         "the queue is not lost after the P wait ran into its limit");
   CHECK(stats.x_value_count == 1 && stats.x_values[0] == 1,
         "X values %u -> %u, want exactly one value 1", stats.x_value_count,
         stats.x_values[0]);
   CHECK(p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_FENCE_WAIT_TIMEOUT]) == 1,
         "fence-wait-timeout lines: %u, want 1",
         p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_FENCE_WAIT_TIMEOUT]));

   panvk_video_queue_destroy(&queue->vk);
}


/* ------------------------------------------------------------------ */
/* 用例 11：主上下文没有走到本段的应用信号                              */
/* ------------------------------------------------------------------ */

/* 主上下文上的第 ⑤ 步之后那个 A = k 没有执行（信号包没排上，或没有执行）：作业在
 * 这一段的影子上提交并完成，X 也按序信号，但应用拿回本段的通路没有走到。工作线程等
 * 满一次等待的上限之后写一行原因、置队列丢失；此后的等待按设备丢失回 -ENODEV。
 * 没有这条上限时工作线程早已空闲，队列里没有任何人再看这一段，应用停在自己的
 * vkWaitForFences／vkWaitSemaphores 上直到步骤超时（应用侧的等待在 vk_wddm_sync
 * 一侧的片间检查里看到设备丢失）。 */
static void
test_app_signal_stall(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   steps_reset();
   stats_reset();
   panvk_video_queue_test_wait_limit(60);

   /* P 与作业照常，只有 A 不写 */
   fake.p_publish_enabled = true;
   fake.app_signal_stalls = true;

   /* 开关留到工作线程跑完这一段（submit 只排队、不等；env_init 在每个用例之前清） */
   const VkResult result = submit_one_cmdbuf(queue);

   CHECK(result == VK_SUCCESS, "submit returned %d", (int)result);
   CHECK(wait_fence_at_least(&fake_x, 1, 5000),
         "X did not reach 1 within 5 s (X=%" PRIu64 ")",
         p_atomic_read(&fake_x.value));
   CHECK(stats.task_calls == 1, "tasks %u, want 1 (the segment did run)",
         stats.task_calls);
   CHECK(stats.app_fence_signal_calls == 1,
         "A signal packets %u, want 1 (it is queued even when it never runs)",
         stats.app_fence_signal_calls);
   CHECK(p_atomic_read(&fake_app.value) == 0,
         "A=%" PRIu64 ", want 0 (the packet never ran)",
         p_atomic_read(&fake_app.value));

   /* 工作线程在信号 X 之后才等 A（主上下文上的 ⑤ 排在"等 X ≥ k"之后）：等到这条
    * 等待跑满上限（压到 60 毫秒）把队列置丢失 */
   for (unsigned i = 0; i < 300 && !vk_queue_is_lost(&queue->vk); i++)
      os_time_sleep(10000);

   CHECK(vk_queue_is_lost(&queue->vk),
         "the queue is not lost after the application signal wait ran into its "
         "limit");
   CHECK(p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_APP_FENCE_WAIT]) == 1,
         "application-signal-timeout lines: %u, want 1",
         p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_APP_FENCE_WAIT]));

   /* 队列已丢失：此后的等待按设备丢失回 -ENODEV，不再进分片 */
   const uint32_t slices_before = stats.slice_calls;

   CHECK(panvk_video_queue_wait_fence(queue, &fake_app.fence, 1, "app-signal") ==
            -ENODEV,
         "a wait after the queue was lost did not return -ENODEV");
   CHECK(stats.slice_calls == slices_before,
         "a wait after the queue was lost entered a slice");

   panvk_video_queue_destroy(&queue->vk);
}

/* ------------------------------------------------------------------ */
/* 用例 12：应用信号在分片之间到点                                      */
/* ------------------------------------------------------------------ */

/* A 的值在分片之间写进栅栏（主上下文晚一步走到 ⑤）：工作线程等一片之后回 0，队列
 * 不置丢失，这一段照常交付。 */
static void
test_app_signal_reached(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   steps_reset();
   stats_reset();
   panvk_video_queue_test_wait_limit(60);

   /* P 照常发；A 留给分片写，分片开着时第一片之后即到点 */
   fake.p_publish_enabled = true;
   fake.app_publish_late = true;

   /* 开关留到工作线程跑完这一段（submit 只排队、不等；env_init 在每个用例之前清） */
   const VkResult result = submit_one_cmdbuf(queue);

   CHECK(result == VK_SUCCESS, "submit returned %d", (int)result);
   CHECK(wait_fence_at_least(&fake_x, 1, 5000),
         "X did not reach 1 within 5 s (X=%" PRIu64 ")",
         p_atomic_read(&fake_x.value));
   CHECK(wait_fence_at_least(&fake_app, 1, 5000),
         "A did not reach 1 within 5 s (A=%" PRIu64 ")",
         p_atomic_read(&fake_app.value));
   CHECK(stats.app_fence_signal_calls == 1,
         "A signal packets %u, want 1", stats.app_fence_signal_calls);
   CHECK(!vk_queue_is_lost(&queue->vk),
         "a wait that reached its value marked the queue lost");
   CHECK(p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_APP_FENCE_WAIT]) == 0,
         "application-signal-timeout lines: %u, want 0",
         p_atomic_read(
            &queue->diag.count[PANVK_VIDEO_QUEUE_REASON_APP_FENCE_WAIT]));

   panvk_video_queue_destroy(&queue->vk);
}

/* ------------------------------------------------------------------ */
/* 用例 13：读数——"排上"的快照与同一笔提交里自等的诊断                 */
/* ------------------------------------------------------------------ */

/* 卡住时那几行读数里的快照要能回答"应用等的那个值有没有排进过信号包"：快照由本文件
 * 的提交一侧填（段号、第一条等待与第一条信号对象的句柄与值）与工作线程推进（handed）。
 * 另外同一笔提交里既等某个对象到 V、又信号它到 V' ≤ V 时写一行原因——主上下文按序执行，
 * 那个等待排在它自己的信号之前，两者都跑不动。 */
static void
test_submit_readout(void)
{
   env_init(board_facts());

   struct panvk_video_queue *queue = queue_new();

   if (queue == NULL)
      return;

   /* 用本文件的假栅栏当应用的时间线对象：占位的 vk_sync 没有类型，句柄按 0 印，值与
    * 条数照常记。这里只要快照的段号、条数与值。 */
   struct vk_sync_wait waits[2] = {
      { .sync = &dummy_syncs[0], .stage_mask = 0, .wait_value = 5 },
      { .sync = &dummy_syncs[1],
        .stage_mask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .wait_value = 9 },
   };
   struct vk_sync_signal signals[1] = {
      { .sync = &dummy_syncs[2],
        .stage_mask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .signal_value = 6 },
   };
   struct vk_command_buffer *cmdbufs[1] = { dummy_cmdbuf_ptr() };
   struct vk_queue_submit submit;

   submit_fill(&submit, waits, 2, cmdbufs, 1, signals, 1);

   steps_reset();
   stats_reset();

   /* 快照还没写过：段号为 0，读数行据此不写这一条 */
   CHECK(p_atomic_read(&vk_wddm_sync_activity.video_last.segment) == 0,
         "the snapshot is not empty before the first submission");

   CHECK(panvk_video_queue_submit(&queue->vk, &submit) == VK_SUCCESS,
         "submit failed");

   /* 排上：段号、两条时间线对象的条数与值（句柄 0 = 占位的 vk_sync 没有类型） */
   CHECK(p_atomic_read(&vk_wddm_sync_activity.video_last.segment) == 1,
         "the snapshot names segment %u, want 1",
         p_atomic_read(&vk_wddm_sync_activity.video_last.segment));
   CHECK(p_atomic_read(&vk_wddm_sync_activity.video_last.wait_count) == 2 &&
            p_atomic_read(&vk_wddm_sync_activity.video_last.signal_count) == 1,
         "the snapshot carries %u wait(s) and %u signal(s), want 2 and 1",
         p_atomic_read(&vk_wddm_sync_activity.video_last.wait_count),
         p_atomic_read(&vk_wddm_sync_activity.video_last.signal_count));
   CHECK(p_atomic_read(&vk_wddm_sync_activity.video_last.wait_value) == 5 &&
            p_atomic_read(&vk_wddm_sync_activity.video_last.signal_value) == 6,
         "the snapshot carries the first wait %" PRIu64 " and the first signal "
         "%" PRIu64 ", want 5 and 6",
         p_atomic_read(&vk_wddm_sync_activity.video_last.wait_value),
         p_atomic_read(&vk_wddm_sync_activity.video_last.signal_value));
   CHECK(p_atomic_read(&vk_wddm_sync_activity.video_last.wait_handle) == 0 &&
            p_atomic_read(&vk_wddm_sync_activity.video_last.signal_handle) == 0,
         "a placeholder vk_sync must print handle 0");

   /* 五步都排上之后是 YES，工作线程跑完是 RAN：这一段的 X 到 1 即说明任务执行过 */
   fake.p_publish_enabled = true;

   CHECK(wait_fence_at_least(&fake_x, 1, 5000),
         "X did not reach 1 (X=%" PRIu64 ")", p_atomic_read(&fake_x.value));
   CHECK(p_atomic_read(&vk_wddm_sync_activity.video_last.handed) ==
            VK_WDDM_VIDEO_HANDED_RAN,
         "handed is %u after the segment ran, want %d (RAN)",
         p_atomic_read(&vk_wddm_sync_activity.video_last.handed),
         (int)VK_WDDM_VIDEO_HANDED_RAN);

   /* 同一笔提交里等对象 A 到 5、又信号对象 A 到 5：写一行原因，等待与信号都不改
    * （内核入口照旧被调一次），提交本身照常成功、段照常执行。 */
   struct vk_sync_wait self_wait[1] = {
      { .sync = &dummy_syncs[3], .stage_mask = 0, .wait_value = 5 },
   };
   struct vk_sync_signal self_signal[1] = {
      { .sync = &dummy_syncs[3],
        .stage_mask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .signal_value = 5 },
   };

   stats_reset();
   submit_fill(&submit, self_wait, 1, cmdbufs, 1, self_signal, 1);

   CHECK(panvk_video_queue_submit(&queue->vk, &submit) == VK_SUCCESS,
         "a self-waiting submission failed instead of being reported");
   CHECK(p_atomic_read(&queue->diag.count[PANVK_VIDEO_QUEUE_REASON_SELF_WAIT]) == 1,
         "self-wait lines: %u, want 1",
         p_atomic_read(&queue->diag.count[PANVK_VIDEO_QUEUE_REASON_SELF_WAIT]));
   CHECK(stats.app_wait_calls == 1 && stats.app_signal_calls == 1,
         "the wait and the signal must both be scheduled as before (%u, %u)",
         stats.app_wait_calls, stats.app_signal_calls);
   CHECK(wait_fence_at_least(&fake_x, 2, 5000),
         "X did not reach 2 (X=%" PRIu64 ")", p_atomic_read(&fake_x.value));

   /* 信号的值比等的值大（等 5、信号 6）：正常用法，不算自等 */
   struct vk_sync_signal forward[1] = {
      { .sync = &dummy_syncs[3],
        .stage_mask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .signal_value = 6 },
   };

   submit_fill(&submit, self_wait, 1, cmdbufs, 1, forward, 1);

   CHECK(panvk_video_queue_submit(&queue->vk, &submit) == VK_SUCCESS,
         "a wait-then-signal of the same object failed");
   CHECK(p_atomic_read(&queue->diag.count[PANVK_VIDEO_QUEUE_REASON_SELF_WAIT]) == 1,
         "self-wait lines: %u after a forward signal, want 1",
         p_atomic_read(&queue->diag.count[PANVK_VIDEO_QUEUE_REASON_SELF_WAIT]));

   (void)wait_fence_at_least(&fake_x, 3, 5000);

   panvk_video_queue_destroy(&queue->vk);

   /* 拆除之后再没有提交：快照留着最后一段（读数行在应用拆设备之后不该再出现，留着无害） */
   CHECK(p_atomic_read(&vk_wddm_sync_activity.video_last.segment) == 3,
         "the snapshot keeps segment 3 after teardown, got %u",
         p_atomic_read(&vk_wddm_sync_activity.video_last.segment));
}

/* ------------------------------------------------------------------ */
/* 建队列失败的次序                                                    */
/* ------------------------------------------------------------------ */

static void
test_create_failure(void)
{
   env_init(board_facts());

   steps_reset();
   stats_reset();
   fake.ctx_create_fail_at = 2;

   const float priority = 1.0f;
   const VkDeviceQueueCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = PANVK_QUEUE_FAMILY_VIDEO_DECODE,
      .queueCount = 1,
      .pQueuePriorities = &priority,
   };
   struct vk_queue *vk_queue = NULL;

   const VkResult result =
      panvk_video_queue_create(&offline->dev, &info, 0, &vk_queue);

   CHECK(result == VK_ERROR_INITIALIZATION_FAILED, "create returned %d",
         (int)result);
   CHECK(vk_queue == NULL, "create returned a queue although it failed");
   CHECK(stats.ctx_create_calls == 2,
         "context creates %u, want 2 (the second fails)",
         stats.ctx_create_calls);
   CHECK(stats.ctx_destroy_calls == 1,
         "context destroys %u, want 1 (the first is torn down)",
         stats.ctx_destroy_calls);
   CHECK(stats.fence_create_calls == 0,
         "fence creates %u, want 0 (the contexts fail first)",
         stats.fence_create_calls);
}

/* ------------------------------------------------------------------ */
/* 角色名与任务回收（panvk_video_role_name、panvk_video_task_destroy）  */
/* ------------------------------------------------------------------ */

static void
test_role_names_and_task_release(void)
{
   /* 四个角色的名字与越界/未定取值的 "?"（SW2-M3 的 role_name）。 */
   const char *name;

   name = panvk_video_role_name(PANVK_VIDEO_ROLE_MAIN);
   CHECK(name != NULL && strcmp(name, "MAIN") == 0, "MAIN is named %s",
         name != NULL ? name : "(null)");
   name = panvk_video_role_name(PANVK_VIDEO_ROLE_SHADOW_MAIN);
   CHECK(name != NULL && strcmp(name, "SHADOW_MAIN") == 0,
         "SHADOW_MAIN is named %s", name != NULL ? name : "(null)");
   name = panvk_video_role_name(PANVK_VIDEO_ROLE_SHADOW_AUX);
   CHECK(name != NULL && strcmp(name, "SHADOW_AUX") == 0,
         "SHADOW_AUX is named %s", name != NULL ? name : "(null)");
   name = panvk_video_role_name(PANVK_VIDEO_ROLE_SHADOW_ENC);
   CHECK(name != NULL && strcmp(name, "SHADOW_ENC") == 0,
         "SHADOW_ENC is named %s", name != NULL ? name : "(null)");
   name = panvk_video_role_name((enum panvk_video_role)99);
   CHECK(name != NULL && strcmp(name, "?") == 0,
         "an out-of-range role is named %s", name != NULL ? name : "(null)");

   /* 走完一段的任务由工作线程放回（task_destroy）：分配一块、放回同一块。 */
   env_init(board_facts());
   {
      struct panvk_video_queue *queue = queue_new();
      const VkAllocationCallbacks saved = offline->dev.vk.alloc;

      CHECK(queue != NULL, "the queue is not created");
      if (queue == NULL)
         return;

      steps_reset();
      stats_reset();
      offline->dev.vk.alloc = (VkAllocationCallbacks){
         .pfnAllocation = fake_host_alloc,
         .pfnFree = fake_host_free,
      };
      fake.p_publish_enabled = true;

      const VkResult result = submit_one_cmdbuf(queue);

      CHECK(result == VK_SUCCESS, "submit returned %d", (int)result);
      CHECK(wait_fence_at_least(&fake_x, 1, 3000),
            "X did not reach 1 (X=%" PRIu64 ")", p_atomic_read(&fake_x.value));
      CHECK(stats.task_calls == 1u, "tasks ran %u times, want 1",
            stats.task_calls);
      /* 放回发生在队列线程信号 X、等完应用信号之后：等"已回收"原子量，不按时间点读
       * 计数。 */
      CHECK(wait_until(task_freed, 3000),
            "the task is still allocated 3 s after X (task allocations %u, task "
            "frees %u)",
            hostmem.allocs, p_atomic_read(&hostmem.frees));
      CHECK(hostmem.allocs == 1u && p_atomic_read(&hostmem.frees) == 1u,
            "task allocations %u / frees %u, want 1 and 1 (the task is not "
            "released after the segment)",
            hostmem.allocs, p_atomic_read(&hostmem.frees));
      CHECK(hostmem.last_alloc == hostmem.last_free,
            "the released task %p is not the allocated one %p",
            hostmem.last_free, hostmem.last_alloc);
      CHECK(hostmem.last_size >= sizeof(struct panvk_video_task) +
                                    sizeof(struct vk_command_buffer *),
            "the task allocation is %zu bytes, want at least the task plus one "
            "command buffer pointer",
            hostmem.last_size);

      offline->dev.vk.alloc = saved;
      panvk_video_queue_destroy(&queue->vk);
   }

   /* 取过段号之后失败的那一段（任务标为不执行）同样由工作线程放回。 */
   env_init(board_facts());
   {
      struct panvk_video_queue *queue = queue_new();
      const VkAllocationCallbacks saved = offline->dev.vk.alloc;

      CHECK(queue != NULL, "the queue is not created");
      if (queue == NULL)
         return;

      steps_reset();
      stats_reset();
      offline->dev.vk.alloc = (VkAllocationCallbacks){
         .pfnAllocation = fake_host_alloc,
         .pfnFree = fake_host_free,
      };
      fake.p_signal_fails = true;

      const VkResult result = submit_one_cmdbuf(queue);

      CHECK(result == VK_ERROR_DEVICE_LOST, "the failed segment returned %d",
            (int)result);
      CHECK(wait_fence_at_least(&fake_x, 1, 3000),
            "the skipped segment never signalled X (X=%" PRIu64 ")",
            p_atomic_read(&fake_x.value));
      CHECK(stats.task_calls == 0u, "the skipped task ran %u times, want 0",
            stats.task_calls);
      CHECK(wait_until(task_freed, 3000),
            "the skipped segment's task is still allocated 3 s after X (task "
            "allocations %u, task frees %u)",
            hostmem.allocs, p_atomic_read(&hostmem.frees));
      CHECK(hostmem.allocs == 1u && p_atomic_read(&hostmem.frees) == 1u &&
               hostmem.last_alloc == hostmem.last_free,
            "the skipped segment kept its task (allocations %u, task frees %u)",
            hostmem.allocs, p_atomic_read(&hostmem.frees));

      offline->dev.vk.alloc = saved;
      panvk_video_queue_destroy(&queue->vk);
   }
}

/* ------------------------------------------------------------------ */
/* 事件记录（panvk_video_event_reset 与 device_handle）                 */
/* ------------------------------------------------------------------ */

static struct panvk_video_cmd_buffer event_cmd;

static struct panvk_video_cmd_record *
event_record_add(uint32_t kind, uint32_t payload_size)
{
   const uint32_t size = (payload_size + 7u) & ~7u;
   struct panvk_video_cmd_record *record =
      calloc(1, sizeof(*record) + size);

   if (record == NULL) {
      printf("FAIL: no host memory for an event record\n");
      failures++;
      return NULL;
   }
   record->kind = kind;
   record->payload_size = size;
   if (event_cmd.records.tail != NULL)
      event_cmd.records.tail->next = record;
   else
      event_cmd.records.head = record;
   event_cmd.records.tail = record;
   event_cmd.records.count++;
   return record;
}

static void
event_cmd_reset(void)
{
   struct panvk_video_cmd_record *record = event_cmd.records.head;

   while (record != NULL) {
      struct panvk_video_cmd_record *next = record->next;

      free(record);
      record = next;
   }
   memset(&event_cmd, 0, sizeof(event_cmd));
   event_cmd.vk.ops = &panvk_video_cmd_buffer_ops;
}

/* 工作线程上的 RESET_EVENT 走 queue->video->device 的分派表（与 CPU 侧的
 * vkResetEvent 同一入口）：先置位再复位，事件必须读回 RESET；SET_EVENT 反之。 */

/* 事件分派表的三项换成记录调用的假入口：事件对象在离线设备上不以
 * vkCreateEvent 造（那一支要设备侧的事件池，本单测只核视频队列把设备句柄与原事件
 * 句柄交给分派表）。 */
static struct {
   uint32_t set_calls;
   uint32_t reset_calls;
   VkDevice last_device;
   VkEvent last_event;
} fake_events;

static VKAPI_ATTR VkResult VKAPI_CALL
fake_event_set(VkDevice device, VkEvent event)
{
   fake_events.set_calls++;
   fake_events.last_device = device;
   fake_events.last_event = event;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
fake_event_reset(VkDevice device, VkEvent event)
{
   fake_events.reset_calls++;
   fake_events.last_device = device;
   fake_events.last_event = event;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL
fake_event_status(VkDevice device, VkEvent event)
{
   (void)device;
   (void)event;
   return VK_EVENT_RESET;
}

/* 工作线程上的 RESET_EVENT／SET_EVENT 经 queue->video->device 的分派表（与 CPU 侧的
 * vkResetEvent／vkSetEvent 同一入口）：分派表收到本设备句柄与该记录的原始事件句柄。
 * panvk_video_queue_device_handle 的取值因此就是分派表收到的那个设备。 */
static void
test_event_records(void)
{
   env_init(board_facts());
   {
      struct panvk_video_queue *queue = queue_new();
      const VkEvent event = (VkEvent)(uintptr_t)0xE1;
      struct vk_command_buffer *cmdbufs[1] = { &event_cmd.vk };
      struct vk_queue_submit submit;
      VkResult result;
      const VkDevice device = device_handle();

      CHECK(queue != NULL, "the queue is not created");
      if (queue == NULL)
         return;

      offline->dev.vk.dispatch_table.SetEvent = fake_event_set;
      offline->dev.vk.dispatch_table.ResetEvent = fake_event_reset;
      offline->dev.vk.dispatch_table.GetEventStatus = fake_event_status;
      memset(&fake_events, 0, sizeof(fake_events));

      /* 本单测的队列把内核入口整张换成假表（任务只记调用次数），事件记录要由真实的
       * 工作线程解释器执行：只把 task_execute 换回生产实现，其余仍是假入口。 */
      static struct panvk_video_device_queue_ops event_ops;

      event_ops = *queue->ops;
      event_ops.task_execute = panvk_video_worker_execute;
      queue->ops = &event_ops;

      event_cmd_reset();
      {
         struct panvk_video_cmd_reset_event *reset =
            panvk_video_cmd_record_payload(
               event_record_add(PANVK_VIDEO_CMD_RESET_EVENT,
                                sizeof(struct panvk_video_cmd_reset_event)));

         reset->event = event;
         reset->stage_mask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
      }
      submit_fill(&submit, NULL, 0, cmdbufs, 1, NULL, 0);
      steps_reset();
      stats_reset();
      fake.p_publish_enabled = true;

      result = panvk_video_queue_submit(&queue->vk, &submit);
      CHECK(result == VK_SUCCESS, "the reset-event segment returned %d",
            (int)result);
      CHECK(wait_fence_at_least(&fake_x, 1, 3000),
            "X did not reach 1 (X=%" PRIu64 ")", p_atomic_read(&fake_x.value));
      CHECK(fake_events.reset_calls == 1u,
            "vkResetEvent calls %u, want 1", fake_events.reset_calls);
      CHECK(fake_events.last_device == device,
            "vkResetEvent received device %p, want the queue's device %p",
            (void *)fake_events.last_device, (void *)device);
      CHECK(fake_events.last_event == event,
            "vkResetEvent received event %p, want the recorded handle %p",
            (void *)fake_events.last_event, (void *)event);

      /* 反向：SET_EVENT 走同一份分派表的 SetEvent 一项。 */
      event_cmd_reset();
      {
         struct panvk_video_cmd_set_event *set =
            panvk_video_cmd_record_payload(
               event_record_add(PANVK_VIDEO_CMD_SET_EVENT,
                                sizeof(struct panvk_video_cmd_set_event)));

         set->event = event;
      }
      submit_fill(&submit, NULL, 0, cmdbufs, 1, NULL, 0);
      stats_reset();
      result = panvk_video_queue_submit(&queue->vk, &submit);
      CHECK(result == VK_SUCCESS, "the set-event segment returned %d",
            (int)result);
      CHECK(wait_fence_at_least(&fake_x, 2, 3000),
            "the set-event segment never signalled X (X=%" PRIu64 ")",
            p_atomic_read(&fake_x.value));
      CHECK(fake_events.set_calls == 1u, "vkSetEvent calls %u, want 1",
            fake_events.set_calls);
      CHECK(fake_events.last_device == device && fake_events.last_event == event,
            "vkSetEvent received device %p / event %p, want %p / %p",
            (void *)fake_events.last_device, (void *)fake_events.last_event,
            (void *)device, (void *)event);

      event_cmd_reset();
      panvk_video_queue_destroy(&queue->vk);
   }
}

int
main(void)
{
   /* 日志先写临时文件，结束时回放（中途 return 由 atexit 回放） */
   video_test_stderr_begin();

   offline = calloc(1, sizeof(*offline));

   if (offline == NULL) {
      printf("FAIL: cannot allocate the offline device\n");
      return 1;
   }

   glsl_type_singleton_init_or_ref();
   steps_init();

   test_submit_five_steps();
   test_empty_submit();
   test_hundred_segments();
   test_task_failure();
   test_step_failures();
   test_segment_start_never_arrives();
   test_teardown_with_three_queued();
   test_without_aux_node();
   test_fence_wait_limit();
   test_fence_wait_reached();
   test_segment_start_limit();
   test_app_signal_stall();
   test_app_signal_reached();
   test_submit_readout();
   test_create_failure();
   test_role_names_and_task_release();
   test_event_records();

   free(offline);
   glsl_type_singleton_decref();

   video_test_stderr_replay();

   if (failures == 0)
      printf("panvk_video_queue: all checks passed\n");
   else
      printf("panvk_video_queue: %d check(s) failed\n", failures);

   return failures ? 1 : 0;
}
