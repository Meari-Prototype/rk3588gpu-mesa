/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备丢失报告与队列链表的并发（vk_device::queues）的主机单测。
 *
 * 队列不止在 vkCreateDevice 时建：D3D12 前端按 D3D12 命令队列建拆运行时队列，
 * 都在设备建好之后。改动之前 _vk_device_report_lost 在报告丢失的线程上直接遍历
 * 这张链表，与另一线程的建拆没有互斥。这一版给链表一把锁（vk_device::queues_mtx），
 * 建拆与遍历都持住它，报错（可能调到应用的调试消息回调）放在锁外。
 *
 * 四条判据：
 *   1. 报错路径不变：一条队列丢失后报告一次，调试消息回调收到一条、挂在丢失的
 *      那条队列上。
 *   2. 遍历持锁：主线程先拿住 queues_mtx，另一个线程调 _vk_device_report_lost
 *      必须等锁（不持锁时它立刻就跑完）。
 *   3. 建拆持锁：同样持锁时另一个线程的 vk_queue_init/vk_queue_finish 必须等锁。
 *   4. 报错在锁外：判据 1 里的回调内调 vkGetDeviceQueue2，它也遍历这张链表、
 *      也要拿这把锁。报告若在持锁时报错，回调在这里死锁，meson 以超时判失败。
 * 另跑一遍并发：一条线程反复报告、一条线程反复建拆，跑完链表里应只剩先建的两条。
 *
 * 设备用 vk_device_init 建，不经驱动：物理设备只给一个空的
 * GetPhysicalDeviceFeatures2，没有同步类型（时间线模式 NONE，队列走直接提交，
 * 不起提交线程）。
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c11/threads.h"
#include "util/cnd_monotonic.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/simple_mtx.h"
#include "util/timespec.h"
#include "vk_alloc.h"
#include "vk_common_entrypoints.h"
#include "vk_device.h"
#include "vk_instance.h"
#include "vk_object.h"
#include "vk_physical_device.h"
#include "vk_queue.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 并发段的轮数：两条线程各跑这么多轮 */
#define STRESS_ROUNDS 2000

/* 判"卡在锁上"的观察窗口，判"该跑完"的上限 */
#define BLOCK_WINDOW_NS (300ull * 1000 * 1000)
#define RUN_LIMIT_NS (20ull * 1000 * 1000 * 1000)

static struct vk_device device;
static VkDeviceQueueCreateInfo queue_info;

/* 判据 2 的线程跑的东西 */
static void
report_lost_thread_fn(void *arg)
{
   _vk_device_report_lost(arg);
}

/* 判据 3 与并发段用的队列，两处不同时跑 */
static struct vk_queue churn_queue;
static struct vk_queue stress_queue;
static VkResult churn_init_result = VK_ERROR_UNKNOWN;

static void
queue_churn_thread_fn(void *arg)
{
   struct vk_device *device = arg;

   churn_init_result = vk_queue_init(&churn_queue, device, &queue_info, 0);
   if (churn_init_result != VK_SUCCESS)
      return;

   vk_queue_finish(&churn_queue);
}

static uint32_t stress_init_failures;

static void
stress_report_thread_fn(void *arg)
{
   for (unsigned i = 0; i < STRESS_ROUNDS; i++)
      _vk_device_report_lost(arg);
}

static void
stress_churn_thread_fn(void *arg)
{
   struct vk_device *device = arg;

   for (unsigned i = 0; i < STRESS_ROUNDS; i++) {
      if (vk_queue_init(&stress_queue, device, &queue_info, 0) != VK_SUCCESS) {
         stress_init_failures++;
         return;
      }
      vk_queue_finish(&stress_queue);
   }
}

/* 一条线程 + 一个"跑完"的判据，带超时 */
struct probe_thread {
   thrd_t thread;
   mtx_t mtx;
   struct u_cnd_monotonic cnd;
   bool started;
   bool done;
   void (*fn)(void *arg);
   void *arg;
};

static int
probe_thread_main(void *arg)
{
   struct probe_thread *probe = arg;

   mtx_lock(&probe->mtx);
   probe->started = true;
   u_cnd_monotonic_broadcast(&probe->cnd);
   mtx_unlock(&probe->mtx);

   probe->fn(probe->arg);

   mtx_lock(&probe->mtx);
   probe->done = true;
   u_cnd_monotonic_broadcast(&probe->cnd);
   mtx_unlock(&probe->mtx);

   return 0;
}

static void
probe_start(struct probe_thread *probe, void (*fn)(void *), void *arg)
{
   memset(probe, 0, sizeof(*probe));
   mtx_init(&probe->mtx, mtx_plain);
   u_cnd_monotonic_init(&probe->cnd);
   probe->fn = fn;
   probe->arg = arg;

   CHECK(thrd_create(&probe->thread, probe_thread_main, probe) == thrd_success,
         "starting the probe thread failed");

   /* 等线程真的进来，再判它有没有卡在锁上 */
   struct timespec ts;
   timespec_from_nsec(&ts, os_time_get_absolute_timeout(RUN_LIMIT_NS));
   mtx_lock(&probe->mtx);
   while (!probe->started) {
      if (u_cnd_monotonic_timedwait(&probe->cnd, &probe->mtx, &ts) ==
          thrd_timedout)
         break;
   }
   const bool started = probe->started;
   mtx_unlock(&probe->mtx);
   CHECK(started, "the probe thread did not start");
}

/* 等到 done；超时返回 false */
static bool
probe_wait_done(struct probe_thread *probe, uint64_t timeout_ns)
{
   struct timespec ts;
   timespec_from_nsec(&ts, os_time_get_absolute_timeout(timeout_ns));

   mtx_lock(&probe->mtx);
   while (!probe->done) {
      if (u_cnd_monotonic_timedwait(&probe->cnd, &probe->mtx, &ts) ==
          thrd_timedout)
         break;
   }
   const bool done = probe->done;
   mtx_unlock(&probe->mtx);

   return done;
}

static void
probe_join(struct probe_thread *probe)
{
   int result = 1;
   thrd_join(probe->thread, &result);
   CHECK(result == 0, "the probe thread returned %d", result);
   mtx_destroy(&probe->mtx);
   u_cnd_monotonic_destroy(&probe->cnd);
}

/* 调试消息回调：只记条数，并再进一次运行时（判据 4） */
static struct vk_device *callback_device;
static uint32_t message_count;
static uint32_t reentry_hits;
static VkQueue message_queue;

static VKAPI_ATTR VkBool32 VKAPI_CALL
message_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                 VkDebugUtilsMessageTypeFlagsEXT types,
                 const VkDebugUtilsMessengerCallbackDataEXT *data,
                 void *user_data)
{
   (void)types;
   (void)user_data;

   /* __vk_errorv 把驱动的报错记为 WARNING 级、GENERAL 类 */
   CHECK(severity == VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
         "the message severity is 0x%x, want a warning", (unsigned)severity);

   message_count++;
   message_queue = VK_NULL_HANDLE;
   if (data->objectCount > 0) {
      CHECK(data->pObjects[0].objectType == VK_OBJECT_TYPE_QUEUE,
            "the message is about object type %u, want a queue",
            (unsigned)data->pObjects[0].objectType);
      message_queue = (VkQueue)(uintptr_t)data->pObjects[0].objectHandle;
   }

   /* 报告若在持锁时报错，这里等锁等到死；meson 以超时判失败 */
   if (callback_device != NULL) {
      const VkDeviceQueueInfo2 info = {
         .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2,
         .queueFamilyIndex = 0,
         .queueIndex = 0,
      };
      VkQueue queue = VK_NULL_HANDLE;
      vk_common_GetDeviceQueue2(vk_device_to_handle(callback_device), &info,
                                &queue);
      if (queue != VK_NULL_HANDLE)
         reentry_hits++;
   }

   (void)severity;

   return VK_FALSE;
}

static uint32_t
queue_count(struct vk_device *device)
{
   uint32_t count = 0;

   vk_foreach_queue(queue, device)
      count++;

   return count;
}

static VKAPI_ATTR void VKAPI_CALL
stub_get_features2(VkPhysicalDevice physical_device,
                   VkPhysicalDeviceFeatures2 *features)
{
   (void)physical_device;
   (void)features;
}

int
main(void)
{
   /* 失败时立刻看到已打印的行 */
   setvbuf(stdout, NULL, _IONBF, 0);

   struct vk_instance instance;
   memset(&instance, 0, sizeof(instance));
   instance.alloc = *vk_default_allocator();
   /* 与 vk_instance_init 的初始化顺序相同：实例自己的 base 也要记账，报错路径按
    * 句柄取实例 */
   vk_object_base_instance_init(&instance, &instance.base,
                                VK_OBJECT_TYPE_INSTANCE);
   mtx_init(&instance.debug_utils.callbacks_mutex, mtx_plain);
   list_inithead(&instance.debug_utils.callbacks);
   list_inithead(&instance.debug_utils.instance_callbacks);
   /* 报错路径另有 VK_EXT_debug_report 的一张表：空表也要真的空（全零的链表头
    * 不是空表，会被当成有回调） */
   mtx_init(&instance.debug_report.callbacks_mutex, mtx_plain);
   list_inithead(&instance.debug_report.callbacks);
   /* 报错路径按下发句柄把实例标成对应用可见 */
   (void)vk_instance_to_handle(&instance);

   struct vk_physical_device physical_device;
   memset(&physical_device, 0, sizeof(physical_device));
   vk_object_base_instance_init(&instance, &physical_device.base,
                                VK_OBJECT_TYPE_PHYSICAL_DEVICE);
   physical_device.instance = &instance;
   physical_device.dispatch_table.GetPhysicalDeviceFeatures2 =
      stub_get_features2;

   const VkDeviceCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
   };

   VkResult result =
      vk_device_init(&device, &physical_device, NULL, &create_info, NULL);
   if (result != VK_SUCCESS) {
      printf("FAIL: vk_device_init returned %d\n", (int)result);
      return 1;
   }

   /* 报错路径按句柄把对象交给应用：设备也标成可见，否则每条报告都多一行
    * "called with client-invisible object" */
   (void)vk_device_to_handle(&device);

   /* 调试消息回调：要一般类，警告与错误两级都收（队列报错走警告级，见
    * __vk_errorv） */
   const VkDebugUtilsMessengerCreateInfoEXT messenger_info = {
      .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
      .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                         VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
      .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT,
      .pfnUserCallback = message_callback,
   };
   VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;
   result = vk_common_CreateDebugUtilsMessengerEXT(
      vk_instance_to_handle(&instance), &messenger_info, NULL, &messenger);
   CHECK(result == VK_SUCCESS, "creating the debug messenger returned %d",
         (int)result);

   const float priorities[2] = { 1.0f, 1.0f };
   queue_info = (VkDeviceQueueCreateInfo) {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .queueFamilyIndex = 0,
      .queueCount = 2,
      .pQueuePriorities = priorities,
   };

   struct vk_queue queues[2];
   for (uint32_t i = 0; i < ARRAY_SIZE(queues); i++) {
      result = vk_queue_init(&queues[i], &device, &queue_info, i);
      CHECK(result == VK_SUCCESS, "queue %u: vk_queue_init returned %d", i,
            (int)result);
      /* 计入调试消息的对象表要句柄可见 */
      (void)vk_queue_to_handle(&queues[i]);
   }
   CHECK(queue_count(&device) == 2, "the device has %u queues, want 2",
         queue_count(&device));

   /* 判据 1、4：一条队列丢失，报告一次，消息到回调并挂在它上面 */
   printf("lost queue message reaches the debug messenger\n");
   _vk_queue_set_lost(&queues[0], __FILE__, __LINE__, "test: queue 0 lost");
   CHECK(device._lost.lost > 0, "the device is not marked lost");
   callback_device = &device;
   _vk_device_report_lost(&device);
   CHECK(message_count == 1, "one report produced %u messages", message_count);
   CHECK(message_queue == vk_queue_to_handle(&queues[0]),
         "the message is about queue %p, want %p", (void *)message_queue,
         (void *)vk_queue_to_handle(&queues[0]));

   /* 判据 2：持住链表锁时，报告线程必须等。先关掉回调里的重入，否则报告线程会
    * 卡在回调那次 vkGetDeviceQueue2 上，判据 2 就不是在量遍历的锁了。 */
   printf("the lost report waits for the queue list lock\n");
   callback_device = NULL;
   simple_mtx_lock(&device.queues_mtx);
   struct probe_thread report_probe;
   probe_start(&report_probe, report_lost_thread_fn, &device);
   CHECK(!probe_wait_done(&report_probe, BLOCK_WINDOW_NS),
         "the lost report ran while the queue list lock was held");
   simple_mtx_unlock(&device.queues_mtx);
   CHECK(probe_wait_done(&report_probe, RUN_LIMIT_NS),
         "the lost report did not finish after the lock was released");
   probe_join(&report_probe);

   /* 判据 3：持住链表锁时，建拆队列的线程必须等 */
   printf("queue create/destroy waits for the queue list lock\n");
   simple_mtx_lock(&device.queues_mtx);
   struct probe_thread churn_probe;
   probe_start(&churn_probe, queue_churn_thread_fn, &device);
   CHECK(!probe_wait_done(&churn_probe, BLOCK_WINDOW_NS),
         "vk_queue_init ran while the queue list lock was held");
   simple_mtx_unlock(&device.queues_mtx);
   CHECK(probe_wait_done(&churn_probe, RUN_LIMIT_NS),
         "the queue create/destroy did not finish after the lock was released");
   probe_join(&churn_probe);
   CHECK(churn_init_result == VK_SUCCESS, "churn queue init returned %d",
         (int)churn_init_result);
   CHECK(queue_count(&device) == 2, "the device has %u queues, want 2",
         queue_count(&device));

   /* 并发段：报告与建拆同时跑。不要求命中竞态，只要求在锁内跑完且链表不坏；
    * 队列的丢失标记清掉，报告就只走遍历、不重复发消息。 */
   printf("report and queue churn run concurrently\n");
   queues[0]._lost.lost = false;
   stress_init_failures = 0;
   struct probe_thread stress_report;
   struct probe_thread stress_churn;
   probe_start(&stress_report, stress_report_thread_fn, &device);
   probe_start(&stress_churn, stress_churn_thread_fn, &device);
   CHECK(probe_wait_done(&stress_report, RUN_LIMIT_NS),
         "the reporting thread did not finish");
   CHECK(probe_wait_done(&stress_churn, RUN_LIMIT_NS),
         "the queue churn thread did not finish");
   probe_join(&stress_report);
   probe_join(&stress_churn);
   CHECK(stress_init_failures == 0, "the queue churn thread failed %u times",
         stress_init_failures);
   CHECK(queue_count(&device) == 2, "the device has %u queues after the stress,"
         " want 2", queue_count(&device));

   /* 建拆之后按族号与序号仍取得到（与报告并发之后也一样） */
   {
      VkDeviceQueueInfo2 info = {
         .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2,
         .queueFamilyIndex = 0,
         .queueIndex = 1,
      };
      VkQueue queue = VK_NULL_HANDLE;
      vk_common_GetDeviceQueue2(vk_device_to_handle(&device), &info, &queue);
      CHECK(queue == vk_queue_to_handle(&queues[1]),
            "GetDeviceQueue2(queue 1) returned %p, want %p", (void *)queue,
            (void *)vk_queue_to_handle(&queues[1]));
   }

   for (uint32_t i = 0; i < ARRAY_SIZE(queues); i++)
      vk_queue_finish(&queues[i]);

   vk_device_finish(&device);

   if (messenger != VK_NULL_HANDLE)
      vk_common_DestroyDebugUtilsMessengerEXT(vk_instance_to_handle(&instance),
                                              messenger, NULL);
   mtx_destroy(&instance.debug_utils.callbacks_mutex);
   vk_object_base_finish(&physical_device.base);

   if (failures == 0) {
      printf("vk_queue_list_lost: all checks passed\n");
      return 0;
   }

   printf("vk_queue_list_lost: %d checks failed\n", failures);
   return 1;
}
