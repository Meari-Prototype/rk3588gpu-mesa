/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VkFence 的 Win32 句柄（共享栅栏类型，计数值的奇偶编码）主机单测。
 *
 * 主机上无法创建 panvk 设备（要 WDDM 同步对象），所以本测试把 vk_wddm_sync.c、
 * 驱动的类型表 panvk_wddm_sync_glue.c 与运行时的 vk_sync.c、vk_fence.c 原样编
 * 进来，用一组假原语替掉 pan_wddm_fence_*（一个 64 位计数器加一条调用记录），
 * 设备是一个只填了 kmod.dev、分配器与物理设备类型表的 panvk_device，走驱动
 * 真实的类型回调、vk_wddm_sync_gpu_signal 与运行时入口的分派：
 *   - 奇偶点序列：初始 0 与初始 1 两条完整序列（signal、等、复位、奇数上再
 *     发信号跳过），以及当前值 0、1、2、7、228、0xFFFFFFFFFFFFFFFE 的目标点
 *     逐个断言（数字取自期望值脚本的 "fence parity sequence" 两行）；
 *   - 读到 UINT64_MAX（TDR 饱和值）：signal、wait 按设备丢失，reset 回
 *     VK_SUCCESS 且不排信号；
 *   - 目标点是 UINT64_MAX 时拒（0xFFFFFFFFFFFFFFFE 上发信号，原因行含当前值）；
 *   - GPU 信号经 vk_wddm_sync_gpu_signal（队列提交的真实入口）取到奇偶点；
 *     已发信号时再发：写一行原因、不排信号、返回 VK_SUCCESS，同一原因第二次
 *     不再写行；
 *   - 原因行写出场景、对象、当前值与返回码，本文件核对原文；
 *   - 时间线类型的两条建法：带 VK_SYNC_IS_SHAREABLE 走 create_shared，不带走
 *     create（两条各记各的调用次数）；
 *   - 移动：dst 拿走 src 的句柄与已排队值的记账（同一个指针），src 的新载荷按 src
 *     的 VK_SYNC_IS_SHAREABLE 选建法并带自己的记账；finish 清掉记账指针；
 *   - 导出：创建时导出一次并留存，两次导出各交回一份新副本（DuplicateHandle），
 *     留存的那一份只建一次、finish 时关掉；
 *   - 导出参数（经 vk_fence_create）：bInheritHandle 为真时副本可继承，为假、
 *     pAttributes 为空或没给导出参数时不可继承；带名字导出撞名时创建回
 *     VK_ERROR_OUT_OF_DEVICE_MEMORY、对象与载荷都已收尾、原因行写名字与返回码；
 *   - 导入：打开得到 UINT64_MAX 或打开时设备已移除都回
 *     VK_ERROR_INVALID_EXTERNAL_HANDLE，旧载荷保留；打开失败、句柄与名字同时
 *     给、两者都不给时旧载荷同样保留；
 *   - 栅栏类型的两条建法：带 VK_SYNC_IS_SHAREABLE 走 create_shared，不带走
 *     create；不共享的载荷导出被拒并写原因；
 *   - 选类型：类型表取自 panvk_wddm_sync_glue_create，核对次序（时间线、栅栏
 *     类型、二值包装）；不带句柄与带 OPAQUE_WIN32 的栅栏都选栅栏类型；KMT
 *     句柄没有类型可匹配；二值信号量要 GPU_WAIT、时间线信号量要 TIMELINE，
 *     栅栏类型都不带，两者选不到它；
 *   - 开发板 vkinterop -ext vk 的 vk_fence 一项按原次序模拟：父进程带
 *     OPAQUE_WIN32 导出建栅栏、GPU 信号；子进程不带导出信息建栅栏，以
 *     handleType=0x2、flags=0 经 vk_sync_import_win32_handle 永久导入（开发板
 *     实测的调用参数），核对置上 SHAREABLE 并按缺省参数再导出一次，等待、
 *     复位；父进程读状态为未发信号；
 *   - 运行时入口（vk_fence.c）：暂时导入进栅栏（永久载荷不动，vkResetFences
 *     恢复）、TDR 之后 vkResetFences 返回 VK_SUCCESS 而查状态与等待仍报设备
 *     丢失、复位时 CPU 信号返回 -ENODEV 写一次原因后返回 VK_SUCCESS、导入的两种
 *     设备丢失情形回 INVALID_EXTERNAL_HANDLE、缺省导出失败返回 VK_ERROR_UNKNOWN、
 *     vkWaitForFences(waitAll = VK_FALSE) 一次交给类型的"任一"等待；
 *   - 运行时两个 Win32 入口的判定纯函数（vk_fence.h、vk_semaphore.h）：栅栏与
 *     信号量的永久导入、暂时导入、导出的每个拒绝原因；
 *   - 查询：栅栏类型对 OPAQUE_WIN32（0x2）可导入、可导出，对
 *     OPAQUE_WIN32_KMT（0x4）为 0（vk_fence.h 的纯函数是运行时查询的同一份）；
 *   - 应用侧 CPU 等待的分片与"还在等"的两行读数：分片数、设备丢失后一片即回；
 *     摘要行（时长、对象数、全部还是任一、哪一个入口、视频队列收了几次提交与跑了几
 *     段）与对象行（等的值、内核句柄、已排进信号包的最大值与 0 的说法）、缓冲区放不
 *     下时回 0。
 *
 * SDK 常量的取值在 test_sdk_constants() 里逐条比对，SDK 改了取值这里先失败。
 */
// 文档：VK-DEV-SYNC

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include <errno.h>
#include <malloc.h>   /* _aligned_malloc：假分配器 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/log.h"
#include "util/os_time.h"

#include "panvk_device.h"
#include "panvk_physical_device.h"

#include "vk_common_entrypoints.h"
#include "vk_wddm_sync.h"
#include "vk_sync_binary.h"
#include "vk_fence.h"
#include "vk_semaphore.h"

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

/* ---- 假原语：一个计数器加一条调用记录 ---- */

#define LOG_MAX 128

enum rec_kind {
   REC_CREATE,          /* pan_wddm_fence_create */
   REC_CREATE_SHARED,   /* pan_wddm_fence_create_shared */
   REC_SIGNAL_CPU,
   REC_SIGNAL_GPU,
   REC_WAIT_CPU,
   REC_DESTROY,
   REC_OPEN,            /* pan_wddm_fence_open_shared 成功 */
   REC_EXPORT,          /* pan_wddm_fence_export_nt_handle_ex 成功 */
};

struct rec {
   enum rec_kind kind;
   uint64_t value;    /* 信号/等待的点，建时为初值；导出时为 access */
   uint64_t extra;    /* GPU 信号时为 hcontext，等待时为对象数，销毁时为句柄，
                         导出时为交回的 NT 句柄 */
};

static struct rec log_entries[LOG_MAX];
static unsigned log_count;
static uint64_t fake_value;      /* 假栅栏的当前计数值 */
static bool fake_export_succeeds;   /* 导出原语成功（默认失败） */
static bool fake_open_succeeds;     /* 打开原语成功（默认失败） */
static uint64_t fake_open_value;    /* 打开成功后读到的当前值 */
static uint32_t fake_export_access_seen;
static const wchar_t *fake_export_name_seen;
static const void *fake_export_sa_seen;   /* 最近一次导出收到的安全属性指针 */
static int fake_export_status = -1;       /* 导出失败时原语的返回码 */
static unsigned fake_objects_live;        /* vk_object_zalloc 分配、尚未释放的对象数 */
static int fake_open_status = -1;   /* 打开失败时原语的返回码 */
static int fake_signal_cpu_status;  /* CPU 信号原语的返回码（0 = 成功） */
/* 模拟来宾 GPU-P 跨 VMBus 的异步可见延迟：原语成功返回但暂不写回共享页 */
static bool fake_shared_write_deferred;
/* 批量 GPU 信号原语（pan_wddm_fence_signal_many_from_gpu）的替身记录与注入返回码 */
#define FAKE_SIGNAL_MANY_MAX 8
#define FAKE_SIGNAL_MANY_OBJS 8
struct fake_signal_many_call {
   struct pan_kmod_dev *dev;
   uint64_t hcontext;
   uint32_t count;
   struct pan_wddm_fence fences[FAKE_SIGNAL_MANY_OBJS];
   uint64_t values[FAKE_SIGNAL_MANY_OBJS];
};
static struct fake_signal_many_call fake_signal_many_calls[FAKE_SIGNAL_MANY_MAX];
static unsigned fake_signal_many_ncalls;
static int fake_signal_many_status;   /* 批量 GPU 信号的返回码（0 = 成功） */
static bool fake_wait_any_seen;     /* 最近一次 CPU 等待的"任一"标志 */
static uint32_t fake_wait_count_seen;   /* 最近一次 CPU 等待的对象数 */
/* 接下若干次 CPU 等待按"值一直不来"回 -ETIMEDOUT（数到 0 之后照旧把值推到等待点）。
 * 用来数分片：应用侧的等待每片调一次原语。 */
static unsigned fake_wait_hang_slices;

/* 假句柄值：本驱动建的栅栏与打开得到的栅栏各一个，销毁行按它区分对象 */
#define FAKE_CREATE_HANDLE 0x51f0u
#define FAKE_OPENED_HANDLE 0x2345u

/* 多计数器模式（两进程模拟用）：每次建栅栏各占一个计数器，cpu_va 指向它；
 * 打开时 cpu_va 指向 fake_open_counter（被导入的那个计数器），两侧读写同一个
 * 值，与共享栅栏的内核对象相同。cpu_va 为 NULL 的对象照旧用全局 fake_value。
 * 这一模式下 CPU 等待的超时为 0 且未到点时回 -ETIMEDOUT（vkGetFenceStatus 的
 * 查询），其余等待把计数器推到等待点（模拟另一侧发信号）。 */
#define FAKE_COUNTERS 16
static bool fake_counters_mode;
static uint64_t fake_counters[FAKE_COUNTERS];
static unsigned fake_counters_used;
static uint64_t *fake_open_counter;

static void
log_clear(void)
{
   log_count = 0;
}

static void
log_add(enum rec_kind kind, uint64_t value, uint64_t extra)
{
   if (log_count < LOG_MAX) {
      log_entries[log_count].kind = kind;
      log_entries[log_count].value = value;
      log_entries[log_count].extra = extra;
      log_count++;
   }
}

static unsigned
log_count_of(enum rec_kind kind)
{
   unsigned n = 0;

   for (unsigned i = 0; i < log_count; i++) {
      if (log_entries[i].kind == kind)
         n++;
   }
   return n;
}

/* 最近一条某类记录；没有时返回 NULL */
static const struct rec *
log_last_of(enum rec_kind kind)
{
   for (unsigned i = log_count; i > 0; i--) {
      if (log_entries[i - 1].kind == kind)
         return &log_entries[i - 1];
   }
   return NULL;
}

/* 共享栅栏的原语（vk_wddm_sync.c 只经这组函数进内核）。设备只当不透明指针
 * 传，本文件不建真的 pan_kmod_dev。 */
static int fake_dev_marker;

/* 已排队值的记账：真原语每建、每开一个对象分配一个 64 位字，这里每次交出表里
 * 的下一格，单测按指针核对记账随句柄移交 */
#define FAKE_QUEUED_CELLS 64
static uint64_t fake_queued_cells[FAKE_QUEUED_CELLS];
static unsigned fake_queued_used;

static uint64_t *
fake_queued_next(void)
{
   return &fake_queued_cells[fake_queued_used++ % FAKE_QUEUED_CELLS];
}

/* 两个建法各记各的：时间线类型按 VK_SYNC_IS_SHAREABLE 二选一，共享栅栏类型
 * 一律走 create_shared */
static int
fake_fence_make(uint64_t initial_value, struct pan_wddm_fence *out,
                enum rec_kind kind)
{
   if (fake_counters_mode && fake_counters_used < FAKE_COUNTERS) {
      unsigned slot = fake_counters_used++;

      fake_counters[slot] = initial_value;
      out->handle = FAKE_CREATE_HANDLE + slot;
      out->cpu_va = &fake_counters[slot];
   } else {
      fake_value = initial_value;
      out->handle = FAKE_CREATE_HANDLE;
      out->cpu_va = NULL;
   }
   out->gpu_va = 0;
   out->queued_max = fake_queued_next();
   log_add(kind, initial_value, out->handle);
   return 0;
}

static void
fake_write(const struct pan_wddm_fence *fence, uint64_t value)
{
   if (fence->cpu_va != NULL)
      *fence->cpu_va = value;
   else
      fake_value = value;
}

uint64_t
pan_wddm_fence_read(const struct pan_wddm_fence *fence)
{
   /* 原语层对空对象回 0；替身照这个口径写，免得上层用 NULL 对象打一行读数就崩。 */
   if (fence == NULL)
      return 0;

   return fence->cpu_va != NULL ? *fence->cpu_va : fake_value;
}

int
pan_wddm_fence_create_shared(struct pan_kmod_dev *dev, uint64_t initial_value,
                             struct pan_wddm_fence *out)
{
   (void)dev;
   return fake_fence_make(initial_value, out, REC_CREATE_SHARED);
}

int
pan_wddm_fence_create(struct pan_kmod_dev *dev, uint64_t initial_value,
                      struct pan_wddm_fence *out)
{
   (void)dev;
   return fake_fence_make(initial_value, out, REC_CREATE);
}

int32_t
pan_wddm_fence_destroy(struct pan_kmod_dev *dev,
                       const struct pan_wddm_fence *fence)
{
   (void)dev;
   log_add(REC_DESTROY, fake_value, fence->handle);
   return 0;
}

int
pan_wddm_fence_signal_from_cpu(struct pan_kmod_dev *dev,
                               const struct pan_wddm_fence *fence,
                               uint64_t value)
{
   (void)dev;

   if (fake_signal_cpu_status != 0)
      return fake_signal_cpu_status;
   log_add(REC_SIGNAL_CPU, value, 0);
   if (!fake_shared_write_deferred)
      fake_write(fence, value);
   return 0;
}

int
pan_wddm_fence_signal_many_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                                    uint32_t count,
                                    const struct pan_wddm_fence *fences,
                                    const uint64_t *values)
{
   if (fake_signal_many_ncalls < FAKE_SIGNAL_MANY_MAX) {
      struct fake_signal_many_call *call =
         &fake_signal_many_calls[fake_signal_many_ncalls];

      call->dev = dev;
      call->hcontext = hcontext;
      call->count = count;
      for (uint32_t i = 0; i < count && i < FAKE_SIGNAL_MANY_OBJS; i++) {
         call->fences[i] = fences[i];
         call->values[i] = values[i];
      }
   }
   fake_signal_many_ncalls++;
   if (fake_signal_many_status == 0 && !fake_shared_write_deferred) {
      for (uint32_t i = 0; i < count; i++)
         fake_write(&fences[i], values[i]);
   }
   return fake_signal_many_status;
}

int
pan_wddm_fence_signal_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                               const struct pan_wddm_fence *fence,
                               uint64_t value)
{
   (void)dev;

   log_add(REC_SIGNAL_GPU, value, hcontext);
   if (!fake_shared_write_deferred)
      fake_write(fence, value);
   return 0;
}

int
pan_wddm_fence_wait_from_cpu(struct pan_kmod_dev *dev, uint32_t count,
                             const struct pan_wddm_fence *fences,
                             const uint64_t *values, bool wait_any,
                             uint64_t abs_timeout_ns)
{
   uint64_t reached = fake_value;

   (void)dev;

   fake_wait_any_seen = wait_any;
   fake_wait_count_seen = count;
   if (fake_wait_hang_slices != 0) {
      fake_wait_hang_slices--;
      for (uint32_t i = 0; i < count; i++)
         log_add(REC_WAIT_CPU, values[i], count);
      return -ETIMEDOUT;
   }
   for (uint32_t i = 0; i < count; i++) {
      log_add(REC_WAIT_CPU, values[i], count);
      if (fences[i].cpu_va != NULL) {
         /* 多计数器模式：超时 0 的查询按真实值回答 */
         if (values[i] > *fences[i].cpu_va) {
            if (abs_timeout_ns == 0)
               return -ETIMEDOUT;
            *fences[i].cpu_va = values[i];
         }
         continue;
      }
      if (values[i] > reached)
         reached = values[i];
   }
   /* 假等待立即满足：把计数值推到等待点（真原语的快路径同一语义） */
   fake_value = reached;
   return 0;
}

int
pan_wddm_fence_wait_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                             uint32_t count,
                             const struct pan_wddm_fence *fences,
                             const uint64_t *values)
{
   (void)dev;
   (void)hcontext;
   (void)fences;

   for (uint32_t i = 0; i < count; i++)
      log_add(REC_WAIT_CPU, values[i], count);
   return 0;
}

/* 打开：默认失败（不导入的分支）；打开成功时读到 fake_open_value（导入拒绝用
 * UINT64_MAX 的 TDR 饱和值），交回句柄按 FAKE_OPENED_HANDLE 记 */
int
pan_wddm_fence_open_shared(struct pan_kmod_dev *dev, void *nt_handle,
                           struct pan_wddm_fence *out)
{
   (void)dev;
   (void)nt_handle;

   if (!fake_open_succeeds)
      return fake_open_status;

   out->handle = FAKE_OPENED_HANDLE;
   out->gpu_va = 0;
   out->queued_max = fake_queued_next();
   if (fake_counters_mode && fake_open_counter != NULL) {
      /* 打开得到的是被导入的那个计数器，两侧读写同一个值 */
      out->cpu_va = fake_open_counter;
      log_add(REC_OPEN, *fake_open_counter, out->handle);
   } else {
      fake_value = fake_open_value;
      out->cpu_va = NULL;
      log_add(REC_OPEN, fake_open_value, out->handle);
   }
   return 0;
}

int
pan_wddm_fence_open_shared_by_name(struct pan_kmod_dev *dev,
                                   const wchar_t *name,
                                   struct pan_wddm_fence *out)
{
   (void)dev;
   (void)name;
   (void)out;
   return -1;
}

/* 导出：默认失败（不导出的分支）。成功时用 CreateEventW 造一个真的内核句柄，
 * 让运行时的 DuplicateHandle 能成功；交回的句柄归调用方，本文件与
 * vk_wddm_sync_finish 各自关自己的那一份 */
int
pan_wddm_fence_export_nt_handle_ex(struct pan_kmod_dev *dev,
                                   const struct pan_wddm_fence *fence,
                                   const void *security_attributes,
                                   uint32_t access, const wchar_t *name,
                                   void **out_nt_handle)
{
   (void)dev;
   (void)fence;

   fake_export_sa_seen = security_attributes;
   if (!fake_export_succeeds)
      return fake_export_status;

   HANDLE handle = CreateEventW(NULL, TRUE, FALSE, NULL);
   if (handle == NULL)
      return -1;

   fake_export_access_seen = access;
   fake_export_name_seen = name;
   log_add(REC_EXPORT, access, (uint64_t)(uintptr_t)handle);
   *out_nt_handle = handle;
   return 0;
}

/* 失败行去重：与 kmod 的实现同一语义（同一站点、同一状态码只回一次 true），
 * 记录放在本文件的表里，fake_fail_reset 清空后各站点重新返回 true，单测据此
 * 在每一项开始时核对原因行的原文。站点本身是 vk_wddm_sync.c 的静态变量，
 * 只按地址区分。 */
#define FAKE_FAIL_SLOTS 32
static struct {
   const void *site;
   int32_t nt;
} fake_fail_seen[FAKE_FAIL_SLOTS];
static unsigned fake_fail_used;

static void
fake_fail_reset(void)
{
   fake_fail_used = 0;
}

bool
pan_wddm_fence_fail_first(struct pan_wddm_fence_fail_site *site,
                          const char *call, int32_t nt)
{
   (void)call;

   for (unsigned i = 0; i < fake_fail_used; i++) {
      if (fake_fail_seen[i].site == site && fake_fail_seen[i].nt == nt)
         return false;
   }
   if (fake_fail_used < FAKE_FAIL_SLOTS) {
      fake_fail_seen[fake_fail_used].site = site;
      fake_fail_seen[fake_fail_used].nt = nt;
      fake_fail_used++;
   }
   return true;
}

/* 已排队信号值的只读快照（真原语读 fence->queued_max 那一格记账，见
 * pan_wddm_fence.h；本文件的假原语不记排队值，读数行的用例自己填那一格） */
uint64_t
pan_wddm_fence_submitted_max(const struct pan_wddm_fence *fence)
{
   return fence != NULL && fence->queued_max != NULL ? *fence->queued_max : 0;
}

/* ---- 假日志与运行时符号 ---- */

static char last_log[512];
static unsigned log_lines;   /* mesa_log 写过的行数，核对"只写第一次"用 */

void
mesa_log(enum mesa_log_level lvl, const char *tag, const char *fmt, ...)
{
   va_list ap;

   (void)lvl;
   (void)tag;
   log_lines++;
   va_start(ap, fmt);
   vsnprintf(last_log, sizeof(last_log), fmt, ap);
   va_end(ap);
}

/* 运行时其它文件的符号。vk_sync.c、vk_fence.c 与 panvk_wddm_sync_glue.c 原样
 * 编进来，它们引用的日志、对象分配、设备丢失、时间线与时间戳在本测试里用桩
 * 代替：本测试只建本驱动的两个类型与二值包装的类型结构，不建时间线对象，
 * 栅栏对象多数在 make_fence 里手工搭，因此标 abort 的几个不会被调用，留着是
 * 为了让链接通过。vk_object_zalloc 与 vk_object_free 是真的分配与释放（带计数）：
 * 导出参数一项经 vk_fence_create 走运行时的创建与失败收尾。 */
VkResult
__vk_errorf(const void *obj, VkResult error, const char *file, int line,
            const char *format, ...)
{
   (void)obj;
   (void)file;
   (void)line;
   (void)format;
   return error;
}

VkResult
_vk_device_set_lost(struct vk_device *device, const char *file, int line,
                    const char *msg, ...)
{
   (void)file;
   (void)line;
   (void)msg;
   p_atomic_inc(&device->_lost.lost);
   return VK_ERROR_DEVICE_LOST;
}

void
_vk_device_report_lost(struct vk_device *device)
{
   device->_lost.reported = true;
}

VkResult
vk_device_get_timestamp(struct vk_device *device, VkTimeDomainKHR domain,
                        uint64_t *timestamp)
{
   (void)device;
   (void)domain;
   (void)timestamp;
   abort();
}

void *
vk_object_zalloc(struct vk_device *device, const VkAllocationCallbacks *alloc,
                 size_t size, VkObjectType obj_type)
{
   (void)device;
   (void)alloc;

   struct vk_object_base *base = calloc(1, size);

   if (base != NULL) {
      base->type = obj_type;
      fake_objects_live++;
   }
   return base;
}

void
vk_object_free(struct vk_device *device, const VkAllocationCallbacks *alloc,
               void *data)
{
   (void)device;
   (void)alloc;

   if (data != NULL)
      fake_objects_live--;
   free(data);
}

int64_t
debug_get_num_option(const char *name, int64_t dfault)
{
   (void)name;
   return dfault;
}

int64_t
os_time_get_nano(void)
{
   return 0;
}

int64_t
os_time_get_absolute_timeout(uint64_t timeout)
{
   /* 本测试的等待由假原语立即回答，绝对时刻只用来区分 0（查询）与其它 */
   return timeout > INT64_MAX ? INT64_MAX : (int64_t)timeout;
}

VkResult
vk_sync_timeline_init(struct vk_device *device, struct vk_sync *sync,
                      uint64_t initial_value)
{
   (void)device;
   (void)sync;
   (void)initial_value;
   abort();
}

VkResult
vk_sync_timeline_alloc_point(struct vk_device *device,
                             struct vk_sync_timeline *timeline, uint64_t value,
                             struct vk_sync_timeline_point **point_out)
{
   (void)device;
   (void)timeline;
   (void)value;
   (void)point_out;
   abort();
}

void
vk_sync_timeline_point_unref(struct vk_device *device,
                             struct vk_sync_timeline_point *point)
{
   (void)device;
   (void)point;
   abort();
}

VkResult
vk_sync_timeline_get_point(struct vk_device *device,
                           struct vk_sync_timeline *timeline,
                           uint64_t wait_value,
                           struct vk_sync_timeline_point **point_out)
{
   (void)device;
   (void)timeline;
   (void)wait_value;
   (void)point_out;
   abort();
}

/* ---- 假设备：只填运行时与类型回调用到的几项 ----
 *
 * - kmod.dev：驱动类型表的 get_kmod_dev（panvk_wddm_sync_glue.c）经
 *   to_panvk_device 取它，交给假原语（只当不透明指针）；
 * - vk.alloc：vk_sync_create / vk_sync_destroy 用（暂时导入的临时载荷）；
 * - vk.physical->supported_sync_types：运行时按它选类型，取自
 *   panvk_wddm_sync_glue_create（驱动真实的次序）。 */
static struct panvk_device fake_device;
static struct vk_physical_device fake_physical;
static const struct vk_sync_type *glue_types[4];
static struct panvk_wddm_sync_glue *glue;

static void *
fake_alloc(void *user, size_t size, size_t align, VkSystemAllocationScope scope)
{
   (void)user;
   (void)scope;
   return _aligned_malloc(size, align);
}

static void *
fake_realloc(void *user, void *orig, size_t size, size_t align,
             VkSystemAllocationScope scope)
{
   (void)user;
   (void)scope;
   return _aligned_realloc(orig, size, align);
}

static void
fake_free(void *user, void *mem)
{
   (void)user;
   _aligned_free(mem);
}

static void
fake_device_init(void)
{
   memset(&fake_device, 0, sizeof(fake_device));
   memset(&fake_physical, 0, sizeof(fake_physical));
   memset(glue_types, 0, sizeof(glue_types));

   glue = panvk_wddm_sync_glue_create(glue_types);
   fake_physical.base.type = VK_OBJECT_TYPE_PHYSICAL_DEVICE;
   fake_physical.supported_sync_types = glue_types;
   fake_device.vk.base.type = VK_OBJECT_TYPE_DEVICE;
   fake_device.vk.physical = &fake_physical;
   fake_device.vk.alloc = (VkAllocationCallbacks) {
      .pfnAllocation = fake_alloc,
      .pfnReallocation = fake_realloc,
      .pfnFree = fake_free,
   };
   fake_device.kmod.dev = (struct pan_kmod_dev *)&fake_dev_marker;
}

static VkDevice
fake_device_handle(void)
{
   return (VkDevice)&fake_device.vk;
}

/* 手工搭一个 vk_fence（vk_fence_create 的布局：permanent 是载荷的 base），
 * 载荷经运行时的 vk_sync_init 建 */
static struct vk_fence *
make_fence(const struct vk_sync_type *type, enum vk_sync_flags flags,
           uint64_t initial_value)
{
   struct vk_fence *fence =
      calloc(1, offsetof(struct vk_fence, permanent) + type->size);

   fence->base.type = VK_OBJECT_TYPE_FENCE;
   VkResult result = vk_sync_init(&fake_device.vk, &fence->permanent, type,
                                  flags, initial_value);
   CHECK(result == VK_SUCCESS, "make_fence: vk_sync_init result=%d",
         (int)result);
   return fence;
}

static void
free_fence(struct vk_fence *fence)
{
   vk_fence_reset_temporary(&fake_device.vk, fence);
   vk_sync_finish(&fake_device.vk, &fence->permanent);
   free(fence);
}

static VkFence
fence_handle(struct vk_fence *fence)
{
   return (VkFence)(uintptr_t)fence;
}

/* 载荷的 vk_wddm_sync（栅栏类型与时间线同构） */
static struct vk_wddm_sync *
payload_of(struct vk_sync *sync)
{
   return container_of(sync, struct vk_wddm_sync, base);
}

/* ---- 类型构造 ---- */

static struct pan_kmod_dev *
get_kmod_dev(struct vk_device *device)
{
   (void)device;
   return (struct pan_kmod_dev *)&fake_dev_marker;
}

/* 直接走类型的 init（不经过 vk_sync_init，后者不在本测试的链接里）：
 * 设好 type 与 flags 后调回调，与 vk_sync_init 的两步相同 */
static void
fence_init(struct vk_wddm_sync *s, const struct vk_wddm_sync_type *type,
           uint64_t initial_value, enum vk_sync_flags flags)
{
   memset(s, 0, sizeof(*s));
   s->base.type = &type->base;
   s->base.flags = flags;
   type->base.init(NULL, &s->base, initial_value);
}

static void
fence_finish(struct vk_wddm_sync *s)
{
   s->base.type->finish(NULL, &s->base);
}

static struct vk_sync_wait
make_wait(struct vk_sync *sync)
{
   return (struct vk_sync_wait) {
      .sync = sync,
      .stage_mask = ~(VkPipelineStageFlags2)0,
      .wait_value = 0,
   };
}

/* ---- SDK 常量 ---- */

static void
test_sdk_constants(void)
{
   CHECK(VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT == 0x2,
         "VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT is 0x%x, expected 0x2",
         VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT);
   CHECK(VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT == 0x4,
         "VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT is 0x%x, "
         "expected 0x4",
         VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT);
   CHECK(VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT == 0x1,
         "VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT is 0x%x, expected 0x1",
         VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT);
   CHECK(VK_EXTERNAL_FENCE_FEATURE_IMPORTABLE_BIT == 0x2,
         "VK_EXTERNAL_FENCE_FEATURE_IMPORTABLE_BIT is 0x%x, expected 0x2",
         VK_EXTERNAL_FENCE_FEATURE_IMPORTABLE_BIT);
}

/* ---- 奇偶点表 ---- */

static void
test_parity_table(void)
{
   /* 期望值脚本的 "fence parity sequence" 第二行（当前值 → 三个目标点） */
   static const struct {
      uint64_t current;
      bool signal_ok;
      uint64_t signal_target;
      uint64_t wait_target;
      uint64_t reset_target;
   } rows[] = {
      { 0, true, 1, 1, 0 },
      { 1, false, 0, 1, 2 },
      { 2, true, 3, 3, 2 },
      { 7, false, 0, 7, 8 },
      { 228, true, 229, 229, 228 },
      /* 目标点会算成 UINT64_MAX（TDR 饱和值），取值规则拒绝它 */
      { UINT64_C(0xFFFFFFFFFFFFFFFE), false, 0,
        UINT64_C(0xFFFFFFFFFFFFFFFF), UINT64_C(0xFFFFFFFFFFFFFFFE) },
   };

   for (unsigned i = 0; i < ARRAY_SIZE(rows); i++) {
      uint64_t target = 0;

      VkResult result =
         vk_wddm_fence_parity_signal(rows[i].current, &target);
      if (rows[i].signal_ok) {
         CHECK(result == VK_SUCCESS && target == rows[i].signal_target,
               "signal from %llu: result=%d target=%llu, expected success to "
               "%llu", (unsigned long long)rows[i].current, (int)result,
               (unsigned long long)target,
               (unsigned long long)rows[i].signal_target);
      } else {
         CHECK(result == VK_ERROR_UNKNOWN,
               "signal from %llu: result=%d, expected VK_ERROR_UNKNOWN",
               (unsigned long long)rows[i].current, (int)result);
      }

      result = vk_wddm_fence_parity_wait(rows[i].current, &target);
      CHECK(result == VK_SUCCESS && target == rows[i].wait_target,
            "wait from %llu: result=%d target=%llu, expected success at %llu",
            (unsigned long long)rows[i].current, (int)result,
            (unsigned long long)target,
            (unsigned long long)rows[i].wait_target);

      result = vk_wddm_fence_parity_reset(rows[i].current, &target);
      CHECK(result == VK_SUCCESS && target == rows[i].reset_target,
            "reset from %llu: result=%d target=%llu, expected success at %llu",
            (unsigned long long)rows[i].current, (int)result,
            (unsigned long long)target,
            (unsigned long long)rows[i].reset_target);
   }
}

static void
test_tdr_value(void)
{
   uint64_t target = 0;

   CHECK(vk_wddm_fence_parity_signal(PAN_WDDM_FENCE_TDR_VALUE, &target) ==
         VK_ERROR_DEVICE_LOST,
         "signal on the TDR saturation value must report device lost");
   CHECK(vk_wddm_fence_parity_wait(PAN_WDDM_FENCE_TDR_VALUE, &target) ==
         VK_ERROR_DEVICE_LOST,
         "wait on the TDR saturation value must report device lost");
   /* 复位不报设备丢失（vkResetFences 的返回码不含它）：目标就是当前值，
    * 不排信号 */
   target = 0;
   CHECK(vk_wddm_fence_parity_reset(PAN_WDDM_FENCE_TDR_VALUE, &target) ==
         VK_SUCCESS && target == PAN_WDDM_FENCE_TDR_VALUE,
         "reset on the TDR saturation value must succeed as a no-op, "
         "target=%llu", (unsigned long long)target);
}

/* 有效计数值（纯函数）：共享页读数与 min_value 取大，TDR 饱和值不被掩盖 */
static void
test_effective_value(void)
{
   CHECK(vk_wddm_fence_effective_value(3, 4) == 4,
         "effective(3, 4) must be 4, got %llu",
         (unsigned long long)vk_wddm_fence_effective_value(3, 4));
   CHECK(vk_wddm_fence_effective_value(5, 4) == 5,
         "effective(5, 4) must be 5, got %llu",
         (unsigned long long)vk_wddm_fence_effective_value(5, 4));
   CHECK(vk_wddm_fence_effective_value(4, 4) == 4,
         "effective(4, 4) must be 4, got %llu",
         (unsigned long long)vk_wddm_fence_effective_value(4, 4));
   CHECK(vk_wddm_fence_effective_value(0, 0) == 0,
         "effective(0, 0) must be 0, got %llu",
         (unsigned long long)vk_wddm_fence_effective_value(0, 0));
   CHECK(vk_wddm_fence_effective_value(PAN_WDDM_FENCE_TDR_VALUE, 4) ==
         PAN_WDDM_FENCE_TDR_VALUE,
         "effective(TDR, 4) must stay the TDR saturation value");
   CHECK(vk_wddm_fence_effective_value(PAN_WDDM_FENCE_TDR_VALUE, 0) ==
         PAN_WDDM_FENCE_TDR_VALUE,
         "effective(TDR, 0) must stay the TDR saturation value");
}

/* ---- 两条完整序列（经类型回调，假原语记录点） ---- */

static void
run_sequence(uint64_t initial_signaled)
{
   struct vk_wddm_sync_type type = vk_wddm_fence_get_type(get_kmod_dev);
   struct vk_wddm_sync s;

   log_clear();
   fake_fail_reset();
   fake_value = 0;
   fence_init(&s, &type, initial_signaled,
              (enum vk_sync_flags)(VK_SYNC_IS_SHAREABLE));

   CHECK(log_count_of(REC_CREATE_SHARED) == 1 &&
         log_entries[0].value == initial_signaled,
         "init: expected one create_shared at %llu, got %u create_shared "
         "record(s)", (unsigned long long)initial_signaled,
         log_count_of(REC_CREATE_SHARED));

   /* 已发信号的栅栏上再发信号：写原因、不排信号、返回 VK_SUCCESS（栅栏本来
    * 就是已发信号状态） */
   VkResult result = type.base.signal(NULL, &s.base, 0);
   if (initial_signaled) {
      CHECK(result == VK_SUCCESS,
            "signal on a signaled fence: result=%d, expected VK_SUCCESS",
            (int)result);
      CHECK(log_count_of(REC_SIGNAL_CPU) == 0,
            "signal on a signaled fence must not queue a signal (got %u)",
            log_count_of(REC_SIGNAL_CPU));
      CHECK(strstr(last_log, "CPU signal skipped, already signaled") != NULL &&
            strstr(last_log, "hSyncObject=0x51F0") != NULL &&
            strstr(last_log, "current=1") != NULL,
            "the skip line must name the fence and its value, got \"%s\"",
            last_log);
   } else {
      CHECK(result == VK_SUCCESS,
            "signal on an unsignaled fence: result=%d, expected success",
            (int)result);
      const struct rec *last = log_last_of(REC_SIGNAL_CPU);
      CHECK(last != NULL && last->value == 1,
            "signal on an unsignaled fence must queue 1, got %llu",
            last ? (unsigned long long)last->value : 0);
   }

   /* CPU 等：目标 = 不小于当前值的最小奇数 */
   struct vk_sync_wait wait = make_wait(&s.base);
   result = type.base.wait_many(NULL, 1, &wait, VK_SYNC_WAIT_COMPLETE,
                                UINT64_MAX);
   CHECK(result == VK_SUCCESS,
         "wait: result=%d, expected success", (int)result);
   const struct rec *wait_rec = log_last_of(REC_WAIT_CPU);
   CHECK(wait_rec != NULL && wait_rec->value == 1,
         "wait must target 1, got %llu",
         wait_rec ? (unsigned long long)wait_rec->value : 0);

   /* 复位：奇数 → 信号到 v + 1；偶数 → 不变（不排信号） */
   result = type.base.reset(NULL, &s.base);
   CHECK(result == VK_SUCCESS, "reset: result=%d, expected success",
         (int)result);
   const struct rec *reset_rec = log_last_of(REC_SIGNAL_CPU);
   CHECK(reset_rec != NULL && reset_rec->value == 2,
         "reset must signal to 2, got %llu",
         reset_rec ? (unsigned long long)reset_rec->value : 0);

   unsigned signals = log_count_of(REC_SIGNAL_CPU);
   result = type.base.reset(NULL, &s.base);
   CHECK(result == VK_SUCCESS && log_count_of(REC_SIGNAL_CPU) == signals,
         "reset on an unsignaled fence must be a no-op (queued %u signal(s) "
         "more)", log_count_of(REC_SIGNAL_CPU) - signals);
   CHECK(log_last_of(REC_SIGNAL_CPU)->value == 2,
         "the no-op reset must leave the point at 2, got %llu",
         (unsigned long long)log_last_of(REC_SIGNAL_CPU)->value);

   /* 再发信号 → 3；奇数上再发 → 拒；复位 → 4；再发 → 5 */
   result = type.base.signal(NULL, &s.base, 0);
   CHECK(result == VK_SUCCESS && log_last_of(REC_SIGNAL_CPU)->value == 3,
         "signal must queue 3, result=%d point=%llu", (int)result,
         (unsigned long long)log_last_of(REC_SIGNAL_CPU)->value);

   unsigned queued = log_count_of(REC_SIGNAL_CPU);
   result = type.base.signal(NULL, &s.base, 0);
   CHECK(result == VK_SUCCESS && log_count_of(REC_SIGNAL_CPU) == queued &&
         fake_value == 3,
         "the second signal on an odd value must be skipped without a "
         "signal, result=%d value=%llu", (int)result,
         (unsigned long long)fake_value);

   result = type.base.reset(NULL, &s.base);
   CHECK(result == VK_SUCCESS && log_last_of(REC_SIGNAL_CPU)->value == 4,
         "reset must signal to 4, result=%d point=%llu", (int)result,
         (unsigned long long)log_last_of(REC_SIGNAL_CPU)->value);

   result = type.base.signal(NULL, &s.base, 0);
   CHECK(result == VK_SUCCESS && log_last_of(REC_SIGNAL_CPU)->value == 5 &&
         fake_value == 5,
         "signal must queue 5, result=%d point=%llu", (int)result,
         (unsigned long long)fake_value);

   uint64_t value_now = 0;
   CHECK(type.base.get_value(NULL, &s.base, &value_now) == VK_SUCCESS &&
         value_now == 5,
         "get_value must report the counter 5, got %llu",
         (unsigned long long)value_now);

   fence_finish(&s);
}

static void
test_sequence(void)
{
   run_sequence(0);   /* create=0 */
   run_sequence(1);   /* create=1（VK_FENCE_CREATE_SIGNALED_BIT） */
}

/* ---- GPU 信号走队列提交的真实入口 ---- */

static void
test_gpu_signal(void)
{
   struct vk_wddm_sync_type type = vk_wddm_fence_get_type(get_kmod_dev);
   struct vk_wddm_sync s;

   log_clear();
   fake_fail_reset();
   fake_value = 0;
   fence_init(&s, &type, 0, (enum vk_sync_flags)(VK_SYNC_IS_SHAREABLE));

   /* 队列提交对栅栏的信号经 vk_wddm_sync_gpu_signal 进来（signal_value = 0） */
   VkResult result = vk_wddm_sync_gpu_signal(0x1234, &s.base, 0);
   CHECK(result == VK_SUCCESS,
         "GPU signal on an unsignaled fence: result=%d, expected success",
         (int)result);
   const struct rec *rec = log_last_of(REC_SIGNAL_GPU);
   CHECK(rec != NULL && rec->value == 1 && rec->extra == 0x1234,
         "GPU signal must queue value 1 on context 0x1234, got value=%llu "
         "context=0x%llx", rec ? (unsigned long long)rec->value : 0,
         rec ? (unsigned long long)rec->extra : 0);

   /* 奇数上再发：写原因、不排信号、返回 VK_SUCCESS（队列不因此丢设备） */
   unsigned lines = log_lines;
   result = vk_wddm_sync_gpu_signal(0x1234, &s.base, 0);
   CHECK(result == VK_SUCCESS,
         "GPU signal on a signaled fence: result=%d, expected VK_SUCCESS",
         (int)result);
   CHECK(log_count_of(REC_SIGNAL_GPU) == 1,
         "the skipped GPU signal must not be queued, got %u",
         log_count_of(REC_SIGNAL_GPU));
   CHECK(log_lines == lines + 1 &&
         strstr(last_log, "GPU signal skipped, already signaled") != NULL &&
         strstr(last_log, "hSyncObject=0x51F0") != NULL &&
         strstr(last_log, "current=1") != NULL,
         "the skip must write one line naming the call, the fence and its "
         "value, got %u line(s), \"%s\"", log_lines - lines, last_log);

   /* 同一原因再来一次：不排信号，也不再写行（同一站点只写第一次） */
   lines = log_lines;
   result = vk_wddm_sync_gpu_signal(0x1234, &s.base, 0);
   CHECK(result == VK_SUCCESS && log_count_of(REC_SIGNAL_GPU) == 1 &&
         log_lines == lines,
         "the second skip must neither queue nor log, result=%d lines=%u",
         (int)result, log_lines - lines);

   /* 目标点会算成 UINT64_MAX（TDR 饱和值）：当前值 0xFFFFFFFFFFFFFFFE 上发信号
    * 被拒，原因行写出当前值 */
   fake_value = UINT64_C(0xFFFFFFFFFFFFFFFE);
   result = vk_wddm_sync_gpu_signal(0x1234, &s.base, 0);
   CHECK(result == VK_ERROR_UNKNOWN,
         "GPU signal at 0xFFFFFFFFFFFFFFFE: result=%d, expected "
         "VK_ERROR_UNKNOWN (the target would be the TDR value)", (int)result);
   CHECK(log_count_of(REC_SIGNAL_GPU) == 1,
         "the rejected GPU signal at 0xFFFFFFFFFFFFFFFE must not be queued, "
         "got %u", log_count_of(REC_SIGNAL_GPU));
   CHECK(strstr(last_log, "current=18446744073709551614") != NULL,
         "the rejection at 0xFFFFFFFFFFFFFFFE must name the current value, "
         "got \"%s\"", last_log);

   fence_finish(&s);
}

/* ---- 来宾 GPU-P 跨 VMBus 异步可见（A13.9）：原语返回成功但共享页暂未更新 ---- */

static void
test_vmbus_deferred_visibility(void)
{
   struct vk_wddm_sync_type type = vk_wddm_fence_get_type(get_kmod_dev);
   struct vk_wddm_sync s, s2;
   struct vk_sync_wait wait;
   uint64_t value_now = 0;
   VkResult result;
   unsigned lines;

   log_clear();
   fake_fail_reset();
   fake_shared_write_deferred = false;
   fake_value = 0;
   fence_init(&s, &type, 0, VK_SYNC_IS_SHAREABLE);
   CHECK(s.min_value == 0,
         "fence init at 0 must start min_value at 0, got %llu",
         (unsigned long long)s.min_value);

   /* 正常推进到已发信号值 3：CPU 信号 1、复位 2、GPU 信号 3 */
   result = type.base.signal(NULL, &s.base, 0);
   CHECK(result == VK_SUCCESS && fake_value == 1 && s.min_value == 1,
         "CPU signal to 1: result=%d hw=%llu min=%llu", (int)result,
         (unsigned long long)fake_value, (unsigned long long)s.min_value);
   result = type.base.reset(NULL, &s.base);
   CHECK(result == VK_SUCCESS && fake_value == 2 && s.min_value == 2,
         "reset to 2: result=%d hw=%llu min=%llu", (int)result,
         (unsigned long long)fake_value, (unsigned long long)s.min_value);
   result = vk_wddm_sync_gpu_signal(0x1234, &s.base, 0);
   CHECK(result == VK_SUCCESS && fake_value == 3 && s.min_value == 2,
         "GPU signal to 3 must not raise min_value: result=%d hw=%llu "
         "min=%llu", (int)result, (unsigned long long)fake_value,
         (unsigned long long)s.min_value);

   /* vkResetFences：3 → 4，CPU 信号原语成功返回但共享页仍是旧值 3（VMBus 延迟） */
   fake_shared_write_deferred = true;
   log_clear();
   lines = log_lines;
   result = type.base.reset(NULL, &s.base);
   CHECK(result == VK_SUCCESS,
         "deferred reset must return VK_SUCCESS, got %d", (int)result);
   CHECK(fake_value == 3,
         "the mock shared page must still read the stale 3, got %llu",
         (unsigned long long)fake_value);
   CHECK(s.min_value == 4,
         "reset must raise min_value to the committed 4, got %llu",
         (unsigned long long)s.min_value);
   CHECK(log_count_of(REC_SIGNAL_CPU) == 1 &&
         log_last_of(REC_SIGNAL_CPU)->value == 4,
         "reset must queue CPU signal 4");

   /* 紧接着的 vkQueueSubmit：不得把陈旧 3 误判成已发信号，目标是 5 */
   result = vk_wddm_sync_gpu_signal(0x1234, &s.base, 0);
   CHECK(result == VK_SUCCESS,
         "GPU signal after deferred reset: result=%d, expected VK_SUCCESS",
         (int)result);
   CHECK(log_lines == lines,
         "GPU signal after deferred reset must not log a skip, got \"%s\"",
         last_log);
   CHECK(log_count_of(REC_SIGNAL_GPU) == 1 &&
         log_last_of(REC_SIGNAL_GPU)->value == 5,
         "GPU signal must target 5 (effective current 4), got %llu",
         log_last_of(REC_SIGNAL_GPU)
            ? (unsigned long long)log_last_of(REC_SIGNAL_GPU)->value
            : 0);
   CHECK(fake_value == 3,
         "the deferred GPU write must leave the mock shared page at 3");
   CHECK(s.min_value == 4,
         "a queued GPU signal must not raise min_value above 4, got %llu",
         (unsigned long long)s.min_value);
   result = type.base.get_value(NULL, &s.base, &value_now);
   CHECK(result == VK_SUCCESS && value_now == 4,
         "get_value with stale hw=3 and min=4 must report 4, got %llu",
         (unsigned long long)value_now);

   /* CPU 等：目标必须是 5（有效当前值 4 之后的最小奇数），而不是陈旧 3；
    * 超时 0 只查一次，假原语记下等待点后回未到点，不推进共享页 */
   log_clear();
   wait = make_wait(&s.base);
   fake_wait_hang_slices = 1;
   result = type.base.wait_many(NULL, 1, &wait, VK_SYNC_WAIT_COMPLETE, 0);
   fake_wait_hang_slices = 0;
   CHECK(result == VK_TIMEOUT,
         "wait with the stale shared page still at 3 must report not ready, "
         "got %d", (int)result);
   CHECK(log_count_of(REC_WAIT_CPU) == 1 &&
         log_last_of(REC_WAIT_CPU)->value == 5,
         "wait must target 5, got %llu",
         log_last_of(REC_WAIT_CPU)
            ? (unsigned long long)log_last_of(REC_WAIT_CPU)->value
            : 0);
   CHECK(fake_value == 3,
         "the deadline-0 wait must not move the mock shared page");

   /* 最后 VMBus 把共享页更新为 4（复位）再 5（GPU 信号）：读数与等待验通 */
   fake_shared_write_deferred = false;
   fake_value = 4;
   result = type.base.get_value(NULL, &s.base, &value_now);
   CHECK(result == VK_SUCCESS && value_now == 4,
         "after the shared page flushes to 4 get_value must report 4, got %llu",
         (unsigned long long)value_now);
   fake_value = 5;
   result = type.base.get_value(NULL, &s.base, &value_now);
   CHECK(result == VK_SUCCESS && value_now == 5,
         "after the shared page flushes to 5 get_value must report 5, got %llu",
         (unsigned long long)value_now);
   log_clear();
   result = type.base.wait_many(NULL, 1, &wait, VK_SYNC_WAIT_COMPLETE,
                                UINT64_MAX);
   CHECK(result == VK_SUCCESS && log_last_of(REC_WAIT_CPU) != NULL &&
         log_last_of(REC_WAIT_CPU)->value == 5,
         "the wait must complete at 5, result=%d", (int)result);
   fence_finish(&s);

   /* 延迟的 CPU 信号同样推进 min_value；查询看到提交过的 1 而不是陈旧 0 */
   fake_shared_write_deferred = true;
   fake_value = 0;
   log_clear();
   fence_init(&s2, &type, 0, VK_SYNC_IS_SHAREABLE);
   result = type.base.signal(NULL, &s2.base, 0);
   CHECK(result == VK_SUCCESS && fake_value == 0 && s2.min_value == 1,
         "deferred CPU signal: result=%d hw=%llu min=%llu", (int)result,
         (unsigned long long)fake_value, (unsigned long long)s2.min_value);
   result = type.base.get_value(NULL, &s2.base, &value_now);
   CHECK(result == VK_SUCCESS && value_now == 1,
         "get_value after deferred CPU signal must report 1, got %llu",
         (unsigned long long)value_now);
   fence_finish(&s2);

   /* CPU 信号原语失败时不推进 min_value */
   fake_shared_write_deferred = false;
   fake_value = 0;
   fence_init(&s2, &type, 0, VK_SYNC_IS_SHAREABLE);
   fake_signal_cpu_status = -ENODEV;
   result = type.base.signal(NULL, &s2.base, 0);
   fake_signal_cpu_status = 0;
   CHECK(result == VK_ERROR_DEVICE_LOST && s2.min_value == 0,
         "a failed CPU signal must leave min_value at 0: result=%d min=%llu",
         (int)result, (unsigned long long)s2.min_value);
   fence_finish(&s2);

   fake_shared_write_deferred = false;
   fake_value = 0;
}

/* 导入外部句柄替换载荷时必须清零 min_value：不能再被本进程旧栅栏的 min 抬值 */
static void
test_import_resets_min_value(void)
{
   struct vk_wddm_sync_type type = vk_wddm_fence_get_type(get_kmod_dev);
   struct vk_wddm_sync s;
   uint64_t value_now = 0;
   VkResult result;

   log_clear();
   fake_fail_reset();
   fake_shared_write_deferred = false;
   fake_counters_mode = true;
   fake_counters_used = 0;
   fake_open_succeeds = false;
   fake_open_counter = NULL;

   fence_init(&s, &type, 0, VK_SYNC_IS_SHAREABLE);
   /* 本进程栅栏推进到 min_value = 4：信号 1、复位 2、信号 3、复位 4 */
   CHECK(type.base.signal(NULL, &s.base, 0) == VK_SUCCESS &&
         type.base.reset(NULL, &s.base) == VK_SUCCESS &&
         type.base.signal(NULL, &s.base, 0) == VK_SUCCESS &&
         type.base.reset(NULL, &s.base) == VK_SUCCESS &&
         fake_counters[0] == 4 && s.min_value == 4,
         "local fence setup: counter=%llu min=%llu",
         (unsigned long long)fake_counters[0],
         (unsigned long long)s.min_value);

   /* 外部进程的栅栏当前值 2（偶数、未发信号） */
   fake_counters[1] = 2;
   fake_open_counter = &fake_counters[1];
   fake_open_succeeds = true;
   result = type.base.import_win32_handle(NULL, &s.base, (void *)0x1234, NULL);
   CHECK(result == VK_SUCCESS,
         "import of the external fence: result=%d, expected VK_SUCCESS",
         (int)result);
   CHECK(s.fence.cpu_va == &fake_counters[1] && s.min_value == 0,
         "import must replace the payload and clear min_value, got min=%llu",
         (unsigned long long)s.min_value);

   result = type.base.get_value(NULL, &s.base, &value_now);
   CHECK(result == VK_SUCCESS && value_now == 2,
         "get_value on the imported fence must report 2 (not the old min 4), "
         "got %llu", (unsigned long long)value_now);
   result = vk_wddm_sync_gpu_signal(0x1234, &s.base, 0);
   CHECK(result == VK_SUCCESS && fake_counters[1] == 3,
         "GPU signal on the imported fence must target 3, result=%d value=%llu",
         (int)result, (unsigned long long)fake_counters[1]);

   fence_finish(&s);
   fake_open_succeeds = false;
   fake_open_counter = NULL;
   fake_counters_mode = false;
   fake_counters_used = 0;
}

/* ---- 同一提交的批量 GPU 信号入口 ---- */

static void
fake_signal_many_reset(void)
{
   memset(fake_signal_many_calls, 0, sizeof(fake_signal_many_calls));
   fake_signal_many_ncalls = 0;
   fake_signal_many_status = 0;
}

static void
test_gpu_signal_many(void)
{
   struct vk_wddm_sync_type timeline_type = vk_wddm_sync_get_type(get_kmod_dev);
   struct vk_wddm_sync_type fence_type = vk_wddm_fence_get_type(get_kmod_dev);
   struct vk_sync_binary_type binary_type =
      vk_sync_binary_get_type(&timeline_type.base);
   struct vk_wddm_sync tl0, tl1, f0, f_odd, f_bad;
   struct vk_sync_binary *bin;
   struct vk_wddm_sync *bin_timeline;
   const uint64_t ctx = 0xabcdef00ull;
   VkResult result;
   bool have_bin = false;

   log_clear();
   fake_fail_reset();
   fake_signal_many_reset();
   fake_counters_mode = true;
   fake_counters_used = 0;

   fence_init(&tl0, &timeline_type, 0, VK_SYNC_IS_TIMELINE);
   bin = calloc(1, binary_type.sync.size);
   CHECK(bin != NULL, "failed to allocate the binary wrapper");
   if (bin != NULL) {
      result = vk_sync_init(&fake_device.vk, &bin->sync, &binary_type.sync, 0, 0);
      CHECK(result == VK_SUCCESS,
            "binary wrapper vk_sync_init result=%d, expected VK_SUCCESS",
            (int)result);
      have_bin = result == VK_SUCCESS;
   }
   bin_timeline = have_bin ? payload_of(&bin->timeline) : NULL;
   fence_init(&f0, &fence_type, 0, VK_SYNC_IS_SHAREABLE);
   fence_init(&tl1, &timeline_type, 0, VK_SYNC_IS_TIMELINE);

   /* count == 0：边界直接回 VK_SUCCESS，不调底层 */
   fake_signal_many_reset();
   result = vk_wddm_sync_gpu_signal_many(ctx, 0, NULL, NULL);
   CHECK(result == VK_SUCCESS && fake_signal_many_ncalls == 0,
         "count=0: result=%d calls=%u, expected VK_SUCCESS and no call",
         (int)result, fake_signal_many_ncalls);

   /* 多时间线 + 二值包装（vk_sync_binary）+ 共享栅栏混合成一批：全部攒进一次
    * 底层调用，时间线取请求点、二值包装取 next_point、栅栏按奇偶取目标点 */
   if (have_bin) {
      struct vk_sync *syncs[4] = {
         &tl0.base, &bin->sync, &f0.base, &tl1.base,
      };
      const uint64_t values[4] = { 7, 999, 0, 12 };
      const struct fake_signal_many_call *call;

      fake_signal_many_reset();
      result = vk_wddm_sync_gpu_signal_many(ctx, 4, syncs, values);
      CHECK(result == VK_SUCCESS,
            "mixed batch: result=%d, expected VK_SUCCESS", (int)result);
      CHECK(fake_signal_many_ncalls == 1,
            "mixed batch: expected 1 underlying call, got %u",
            fake_signal_many_ncalls);
      call = fake_signal_many_ncalls ? &fake_signal_many_calls[0] : NULL;
      CHECK(call != NULL &&
            call->dev == (struct pan_kmod_dev *)&fake_dev_marker &&
            call->hcontext == ctx && call->count == 4,
            "mixed batch: recorded dev=%p ctx=0x%llx count=%u",
            call ? (void *)call->dev : NULL,
            call ? (unsigned long long)call->hcontext : 0,
            call ? call->count : 0);
      if (call != NULL && call->count == 4) {
         CHECK(call->fences[0].handle == tl0.fence.handle &&
               call->values[0] == 7,
               "batch[0] timeline: handle=0x%x value=%llu",
               (unsigned)call->fences[0].handle,
               (unsigned long long)call->values[0]);
         CHECK(call->fences[1].handle == bin_timeline->fence.handle &&
               call->values[1] == bin->next_point,
               "batch[1] binary wrapper: handle=0x%x value=%llu "
               "(expected 0x%x, %llu)",
               (unsigned)call->fences[1].handle,
               (unsigned long long)call->values[1],
               (unsigned)bin_timeline->fence.handle,
               (unsigned long long)bin->next_point);
         CHECK(call->fences[2].handle == f0.fence.handle &&
               call->values[2] == 1,
               "batch[2] shared fence: handle=0x%x value=%llu",
               (unsigned)call->fences[2].handle,
               (unsigned long long)call->values[2]);
         CHECK(call->fences[3].handle == tl1.fence.handle &&
               call->values[3] == 12,
               "batch[3] timeline: handle=0x%x value=%llu",
               (unsigned)call->fences[3].handle,
               (unsigned long long)call->values[3]);
      }
   }

   /* 已信号二值栅栏（奇数值）：单发与批量都跳过；批量里只留其余对象，整批都跳过
    * 时不调底层 */
   fence_init(&f_odd, &fence_type, 1, VK_SYNC_IS_SHAREABLE);
   {
      struct vk_sync *syncs[2] = { &f_odd.base, &tl0.base };
      const uint64_t values[2] = { 0, 20 };
      const struct fake_signal_many_call *call;

      char want_handle[64];

      log_clear();
      fake_fail_reset();
      fake_signal_many_reset();
      snprintf(want_handle, sizeof(want_handle), "hSyncObject=0x%X",
               (unsigned)f_odd.fence.handle);
      result = vk_wddm_sync_gpu_signal_many(ctx, 2, syncs, values);
      CHECK(result == VK_SUCCESS && fake_signal_many_ncalls == 1,
            "batch with signaled fence: result=%d calls=%u, expected success "
            "and one call", (int)result, fake_signal_many_ncalls);
      CHECK(strstr(last_log, "GPU signal skipped, already signaled") != NULL &&
            strstr(last_log, want_handle) != NULL,
            "the skipped signaled fence must be logged with %s, got \"%s\"",
            want_handle, last_log);
      call = fake_signal_many_ncalls ? &fake_signal_many_calls[0] : NULL;
      CHECK(call != NULL && call->count == 1 &&
            call->fences[0].handle == tl0.fence.handle &&
            call->values[0] == 20,
            "batch with signaled fence: kept count=%u handle=0x%x value=%llu",
            call ? call->count : 0,
            call ? (unsigned)call->fences[0].handle : 0,
            call ? (unsigned long long)call->values[0] : 0);

      syncs[0] = &f_odd.base;
      fake_signal_many_reset();
      result = vk_wddm_sync_gpu_signal_many(ctx, 1, syncs, values);
      CHECK(result == VK_SUCCESS && fake_signal_many_ncalls == 0,
            "all signaled skipped: result=%d calls=%u, expected success and "
            "no call", (int)result, fake_signal_many_ncalls);
   }

   /* 底层返回码到 VkResult 的映射 */
   {
      static const struct {
         int st;
         VkResult expect;
      } map[] = {
         { 0, VK_SUCCESS },
         { -ENODEV, VK_ERROR_DEVICE_LOST },
         { -ETIMEDOUT, VK_TIMEOUT },
         { -ENOMEM, VK_ERROR_OUT_OF_HOST_MEMORY },
         { -1, VK_ERROR_UNKNOWN },
      };
      struct vk_sync *one[1] = { &tl0.base };

      for (unsigned i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
         uint64_t v = 30 + i;

         fake_signal_many_reset();
         fake_signal_many_status = map[i].st;
         result = vk_wddm_sync_gpu_signal_many(ctx, 1, one, &v);
         CHECK(result == map[i].expect,
               "signal_many status %d: result=%d, expected %d", map[i].st,
               (int)result, (int)map[i].expect);
         CHECK(fake_signal_many_ncalls == 1 &&
               fake_signal_many_calls[0].count == 1 &&
               fake_signal_many_calls[0].values[0] == v,
               "signal_many status %d: recorded calls=%u count=%u value=%llu",
               map[i].st, fake_signal_many_ncalls,
               fake_signal_many_calls[0].count,
               (unsigned long long)fake_signal_many_calls[0].values[0]);
      }
      fake_signal_many_status = 0;
   }

   /* 批里某个二值栅栏的目标点落到 TDR 饱和值：取目标点阶段就拒绝，不调底层 */
   fence_init(&f_bad, &fence_type, 0, VK_SYNC_IS_SHAREABLE);
   fake_write(&f_bad.fence, UINT64_C(0xFFFFFFFFFFFFFFFE));
   {
      struct vk_sync *bad[1] = { &f_bad.base };
      const uint64_t v = 0;

      fake_signal_many_reset();
      result = vk_wddm_sync_gpu_signal_many(ctx, 1, bad, &v);
      CHECK(result == VK_ERROR_UNKNOWN && fake_signal_many_ncalls == 0,
            "TDR-target fence in batch: result=%d calls=%u, expected "
            "VK_ERROR_UNKNOWN and no call", (int)result,
            fake_signal_many_ncalls);
   }

   fence_finish(&tl0);
   fence_finish(&f0);
   fence_finish(&tl1);
   fence_finish(&f_odd);
   fence_finish(&f_bad);
   if (have_bin) {
      vk_sync_finish(&fake_device.vk, &bin->sync);
      free(bin);
   }
   fake_signal_many_reset();
   fake_counters_mode = false;
   fake_counters_used = 0;
}

/* ---- 从 vk_sync 取 monitored fence 句柄（读数/诊断共用） ---- */

static void
test_fence_of(void)
{
   struct vk_wddm_sync_type timeline_type = vk_wddm_sync_get_type(get_kmod_dev);
   struct vk_wddm_sync_type fence_type = vk_wddm_fence_get_type(get_kmod_dev);
   struct vk_sync_binary_type binary_type =
      vk_sync_binary_get_type(&timeline_type.base);
   struct vk_wddm_sync tl, f;
   const struct pan_wddm_fence *p;

   log_clear();
   fake_fail_reset();
   fake_value = 0;

   /* 有效 WDDM 时间线 sync：返回载荷里的 fence 指针，句柄与载荷一致 */
   fence_init(&tl, &timeline_type, 4, VK_SYNC_IS_TIMELINE);
   p = vk_wddm_sync_fence_of(&tl.base);
   CHECK(p != NULL && p == &tl.fence && p->handle == tl.fence.handle &&
         p->cpu_va == tl.fence.cpu_va,
         "timeline fence_of: pointer=%p expected=%p handle=0x%x/0x%x",
         (const void *)p, (const void *)&tl.fence,
         p ? (unsigned)p->handle : 0, (unsigned)tl.fence.handle);
   fence_finish(&tl);

   /* 有效 WDDM 共享栅栏 sync 同样返回非空指针且句柄一致 */
   fence_init(&f, &fence_type, 1, VK_SYNC_IS_SHAREABLE);
   p = vk_wddm_sync_fence_of(&f.base);
   CHECK(p != NULL && p == &f.fence && p->handle == f.fence.handle,
         "fence fence_of: pointer=%p expected=%p handle=0x%x/0x%x",
         (const void *)p, (const void *)&f.fence,
         p ? (unsigned)p->handle : 0, (unsigned)f.fence.handle);
   fence_finish(&f);

   /* NULL、type 为空、非 WDDM 类型都返回 NULL */
   CHECK(vk_wddm_sync_fence_of(NULL) == NULL,
         "fence_of(NULL) must be NULL");
   {
      struct vk_sync no_type = { .type = NULL };

      CHECK(vk_wddm_sync_fence_of(&no_type) == NULL,
            "fence_of(sync with NULL type) must be NULL");
   }
   {
      struct vk_sync foreign = { .type = glue_types[2] };

      CHECK(vk_wddm_sync_fence_of(&foreign) == NULL,
            "fence_of(a non-WDDM sync type) must be NULL");
   }

   /* 二值包装本身不是 WDDM sync 类型，返回 NULL；它内部的时间线载荷才是 */
   {
      struct vk_sync_binary *bin = calloc(1, binary_type.sync.size);

      CHECK(bin != NULL, "failed to allocate the binary wrapper");
      if (bin != NULL) {
         VkResult result =
            vk_sync_init(&fake_device.vk, &bin->sync, &binary_type.sync, 0, 0);

         CHECK(result == VK_SUCCESS,
               "binary wrapper vk_sync_init result=%d", (int)result);
         if (result == VK_SUCCESS) {
            const struct pan_wddm_fence *inner;

            CHECK(vk_wddm_sync_fence_of(&bin->sync) == NULL,
                  "fence_of(binary wrapper) must be NULL");
            inner = vk_wddm_sync_fence_of(&bin->timeline);
            CHECK(inner != NULL &&
                  inner == &payload_of(&bin->timeline)->fence &&
                  inner->handle == payload_of(&bin->timeline)->fence.handle,
                  "fence_of(inner timeline) must point at its payload");
            vk_sync_finish(&fake_device.vk, &bin->sync);
         }
         free(bin);
      }
   }
}

/* ---- 时间线类型的两条建法（时间线类型里安放） ---- */

static void
test_timeline_init_paths(void)
{
   struct vk_wddm_sync_type type = vk_wddm_sync_get_type(get_kmod_dev);
   struct vk_wddm_sync s;

   /* 带 VK_SYNC_IS_SHAREABLE（带导出或导入句柄的时间线信号量）：可共享的建法 */
   log_clear();
   fake_value = 0;
   fence_init(&s, &type, 0,
              (enum vk_sync_flags)(VK_SYNC_IS_TIMELINE | VK_SYNC_IS_SHAREABLE));
   CHECK(log_count_of(REC_CREATE_SHARED) == 1 &&
         log_count_of(REC_CREATE) == 0,
         "a shareable timeline must be built with create_shared (got %u "
         "shared, %u plain)", log_count_of(REC_CREATE_SHARED),
         log_count_of(REC_CREATE));
   fence_finish(&s);

   /* 不带：常规建法 */
   log_clear();
   fake_value = 0;
   fence_init(&s, &type, 0, VK_SYNC_IS_TIMELINE);
   CHECK(log_count_of(REC_CREATE) == 1 &&
         log_count_of(REC_CREATE_SHARED) == 0,
         "a non-shareable timeline must be built with create (got %u plain, "
         "%u shared)", log_count_of(REC_CREATE),
         log_count_of(REC_CREATE_SHARED));
   fence_finish(&s);
}

/* ---- 移动：句柄与已排队值的记账一起交给 dst；src 的新载荷按 src 的标志建 ---- */

static void
test_move_ownership(void)
{
   struct vk_wddm_sync_type type = vk_wddm_sync_get_type(get_kmod_dev);
   struct vk_wddm_sync src, dst;

   for (int shareable = 1; shareable >= 0; shareable--) {
      const enum vk_sync_flags src_flags = (enum vk_sync_flags)
         (VK_SYNC_IS_TIMELINE | (shareable ? VK_SYNC_IS_SHAREABLE : 0));
      uint32_t old_handle;
      uint64_t *old_queued;
      const struct rec *last;

      fake_counters_mode = true;
      fake_counters_used = 0;
      fence_init(&src, &type, 0, src_flags);
      fence_init(&dst, &type, 0, VK_SYNC_IS_TIMELINE);   /* 运行时建的临时对象 */
      old_handle = src.fence.handle;
      old_queued = src.fence.queued_max;
      *old_queued = 274;   /* src 已排进去的最大值 */
      src.min_value = 274;

      log_clear();
      CHECK(type.base.move(NULL, &dst.base, &src.base) == VK_SUCCESS,
            "move (shareable=%d) failed", shareable);
      last = log_count ? &log_entries[0] : NULL;
      CHECK(last != NULL &&
            last->kind == (shareable ? REC_CREATE_SHARED : REC_CREATE),
            "move (shareable=%d): the new src payload must be built with %s "
            "(got kind %d)", shareable, shareable ? "create_shared" : "create",
            last ? (int)last->kind : -1);
      CHECK(dst.fence.handle == old_handle && dst.fence.queued_max == old_queued &&
            *dst.fence.queued_max == 274,
            "move (shareable=%d): dst must take the old handle 0x%X and its "
            "queued-value record (got handle 0x%X)", shareable,
            (unsigned)old_handle, (unsigned)dst.fence.handle);
      CHECK(src.fence.handle != old_handle && src.fence.queued_max != NULL &&
            src.fence.queued_max != old_queued,
            "move (shareable=%d): src must get a new handle with its own record",
            shareable);
      CHECK(dst.min_value == 274 && src.min_value == 0,
            "move (shareable=%d): min_value must move with the fence to dst and "
            "start at 0 on src's new fence (dst=%llu src=%llu)", shareable,
            (unsigned long long)dst.min_value,
            (unsigned long long)src.min_value);
      fence_finish(&src);
      fence_finish(&dst);
      CHECK(src.fence.queued_max == NULL && dst.fence.queued_max == NULL,
            "finish must clear the queued-value pointer");
      fake_counters_mode = false;
   }
}

/* ---- 导出：留存一份，每次交回一份新副本 ---- */

static void
test_export_handle_copies(void)
{
   static const wchar_t name[] = L"vk-wddm-fence-test";
   const uint32_t access = 0x80000000u;   /* GENERIC_READ */
   struct vk_wddm_sync_type type = vk_wddm_sync_get_type(get_kmod_dev);
   struct vk_wddm_sync s;

   log_clear();
   fake_value = 0;
   fake_export_succeeds = true;
   fake_export_access_seen = 0;
   fake_export_name_seen = NULL;
   fence_init(&s, &type, 0,
              (enum vk_sync_flags)(VK_SYNC_IS_TIMELINE | VK_SYNC_IS_SHAREABLE));

   /* 创建时的导出参数：当场导出一次并留存 */
   VkResult result = type.base.set_win32_export_params(NULL, &s.base, NULL,
                                                       access, name);
   CHECK(result == VK_SUCCESS,
         "set_win32_export_params: result=%d, expected success", (int)result);
   CHECK(log_count_of(REC_EXPORT) == 1,
         "set_win32_export_params must export exactly once, got %u",
         log_count_of(REC_EXPORT));
   CHECK(fake_export_access_seen == access && fake_export_name_seen == name,
         "the export must carry the given access (0x%x) and name", access);

   const struct rec *export_rec = log_last_of(REC_EXPORT);
   HANDLE retained = export_rec ? (HANDLE)(uintptr_t)export_rec->extra : NULL;
   CHECK(retained != NULL, "the export must hand the driver a real handle");

   /* 两次导出：各交回一份新副本，留存的那一份只导出一次 */
   void *first = NULL, *second = NULL;
   result = type.base.export_win32_handle(NULL, &s.base, &first);
   CHECK(result == VK_SUCCESS && first != NULL,
         "the first export: result=%d, expected a duplicated handle",
         (int)result);
   result = type.base.export_win32_handle(NULL, &s.base, &second);
   CHECK(result == VK_SUCCESS && second != NULL,
         "the second export: result=%d, expected a duplicated handle",
         (int)result);
   CHECK(first != second,
         "each export must hand back a fresh copy, got %p and %p", first,
         second);
   CHECK(log_count_of(REC_EXPORT) == 1,
         "the retained handle must be exported only once, got %u export "
         "call(s)", log_count_of(REC_EXPORT));

   /* 应用关掉自己拿到的两份副本；留存的一份由 finish 关 */
   CloseHandle((HANDLE)first);
   CloseHandle((HANDLE)second);
   fence_finish(&s);

   HANDLE copy = NULL;
   CHECK(!DuplicateHandle(GetCurrentProcess(), retained, GetCurrentProcess(),
                          &copy, 0, FALSE, DUPLICATE_SAME_ACCESS),
         "finish must close the retained export handle (DuplicateHandle "
         "still succeeded on it)");
   if (copy != NULL)
      CloseHandle(copy);

   fake_export_succeeds = false;
}

/* ---- 导入：打开得到 UINT64_MAX 时拒绝并关掉刚打开的对象 ---- */

static void
test_import_tdr_reject(void)
{
   struct vk_wddm_sync_type type = vk_wddm_sync_get_type(get_kmod_dev);
   struct vk_wddm_sync s;

   log_clear();
   fake_fail_reset();
   fake_value = 0;
   fake_open_succeeds = true;
   fake_open_value = PAN_WDDM_FENCE_TDR_VALUE;
   fence_init(&s, &type, 0,
              (enum vk_sync_flags)(VK_SYNC_IS_TIMELINE | VK_SYNC_IS_SHAREABLE));

   VkResult result = type.base.import_win32_handle(NULL, &s.base,
                                                  (void *)0x1234, NULL);
   /* 导入入口的返回码不含 VK_ERROR_DEVICE_LOST */
   CHECK(result == VK_ERROR_INVALID_EXTERNAL_HANDLE,
         "importing a fence that reads UINT64_MAX: result=%d, expected "
         "VK_ERROR_INVALID_EXTERNAL_HANDLE", (int)result);
   CHECK(log_count_of(REC_OPEN) == 1,
         "the import must open the handle once, got %u open(s)",
         log_count_of(REC_OPEN));
   /* 只关刚打开又拒绝的那个对象；旧载荷保留，对象仍可用 */
   CHECK(log_count_of(REC_DESTROY) == 1,
         "the import must destroy only the rejected object, got %u destroy "
         "call(s)", log_count_of(REC_DESTROY));
   const struct rec *closed = log_last_of(REC_DESTROY);
   CHECK(closed != NULL && closed->extra == FAKE_OPENED_HANDLE,
         "the object closed must be the one just opened (handle 0x%X), "
         "got 0x%llx", FAKE_OPENED_HANDLE,
         closed ? (unsigned long long)closed->extra : 0);
   CHECK(s.fence.handle == FAKE_CREATE_HANDLE,
         "the rejected import must keep the old payload, handle=0x%X",
         (unsigned)s.fence.handle);
   CHECK(strstr(last_log, "UINT64_MAX") != NULL &&
         strstr(last_log, "hSyncObject=0x2345") != NULL &&
         strstr(last_log, "hSyncObject=0x51F0 is kept") != NULL &&
         strstr(last_log, "VK_ERROR_INVALID_EXTERNAL_HANDLE") != NULL,
         "the rejection must name the value, the opened object, the kept "
         "payload and the result, got \"%s\"", last_log);

   fake_open_succeeds = false;
   fence_finish(&s);
}

/* ---- 导入的其余拒绝：旧载荷保留 ---- */

static void
test_import_rejects_keep_payload(void)
{
   struct vk_wddm_sync_type type = vk_wddm_fence_get_type(get_kmod_dev);
   struct vk_wddm_sync s;
   VkResult result;

   log_clear();
   fake_value = 0;
   fence_init(&s, &type, 0, 0);

   /* 句柄与名字同时给：不打开、不拆旧载荷 */
   result = type.base.import_win32_handle(NULL, &s.base, (void *)0x1234,
                                          L"vkinterop-fence");
   CHECK(result == VK_ERROR_INVALID_EXTERNAL_HANDLE,
         "handle and name together: result=%d, expected "
         "VK_ERROR_INVALID_EXTERNAL_HANDLE", (int)result);
   CHECK(strstr(last_log, "both handle=") != NULL &&
         strstr(last_log, "name=vkinterop-fence") != NULL &&
         strstr(last_log, "hSyncObject=0x51F0 is kept") != NULL,
         "the rejection must name the handle, the name and the kept "
         "payload, got \"%s\"", last_log);

   /* 两者都不给 */
   result = type.base.import_win32_handle(NULL, &s.base, NULL, NULL);
   CHECK(result == VK_ERROR_INVALID_EXTERNAL_HANDLE,
         "neither handle nor name: result=%d, expected "
         "VK_ERROR_INVALID_EXTERNAL_HANDLE", (int)result);
   CHECK(strstr(last_log, "neither a handle nor a name") != NULL,
         "the rejection must say that nothing was given, got \"%s\"",
         last_log);

   /* 打开失败（fake_open_succeeds 为假）：旧载荷保留 */
   fake_open_succeeds = false;
   result = type.base.import_win32_handle(NULL, &s.base, (void *)0x1234, NULL);
   CHECK(result == VK_ERROR_INVALID_EXTERNAL_HANDLE,
         "a failed open: result=%d, expected VK_ERROR_INVALID_EXTERNAL_HANDLE",
         (int)result);

   /* 打开时设备已移除（原语返回 -ENODEV）：同样是 INVALID_EXTERNAL_HANDLE，
    * 导入入口的返回码不含 VK_ERROR_DEVICE_LOST */
   fake_open_status = -ENODEV;
   result = type.base.import_win32_handle(NULL, &s.base, (void *)0x1234, NULL);
   CHECK(result == VK_ERROR_INVALID_EXTERNAL_HANDLE,
         "an open on a removed device: result=%d, expected "
         "VK_ERROR_INVALID_EXTERNAL_HANDLE", (int)result);
   fake_open_status = -1;

   CHECK(log_count_of(REC_DESTROY) == 0 && log_count_of(REC_OPEN) == 0,
         "the rejected imports must neither open nor destroy anything (got "
         "%u open(s), %u destroy call(s))", log_count_of(REC_OPEN),
         log_count_of(REC_DESTROY));
   CHECK(s.fence.handle == FAKE_CREATE_HANDLE,
         "the rejected imports must keep the old payload, handle=0x%X",
         (unsigned)s.fence.handle);

    /* 旧载荷仍可用：发信号、复位仍可用 */
   result = type.base.signal(NULL, &s.base, 0);
   CHECK(result == VK_SUCCESS && fake_value == 1,
         "the kept payload must still signal to 1, result=%d value=%llu",
         (int)result, (unsigned long long)fake_value);
   result = type.base.reset(NULL, &s.base);
   CHECK(result == VK_SUCCESS && fake_value == 2,
         "the kept payload must still reset to 2, result=%d value=%llu",
         (int)result, (unsigned long long)fake_value);

   fence_finish(&s);
}

/* ---- 选类型与查询 ---- */

static void
test_type_selection(void)
{
   /* 类型表取自驱动的 panvk_wddm_sync_glue_create（物理设备注册的同一张），
    * 按回调认出每一项是哪个类型，再核对次序 */
   const struct vk_sync_type *const *types = glue_types;
   const struct vk_sync_type *timeline_t = types[0];
   const struct vk_sync_type *fence_t = types[1];
   const struct vk_sync_type *binary_t = types[2];

   CHECK(glue != NULL, "panvk_wddm_sync_glue_create failed");
   CHECK(types[3] == NULL, "the driver's sync type table must have 3 entries");
   CHECK(timeline_t != NULL &&
         timeline_t->init == vk_wddm_sync_get_type(get_kmod_dev).base.init,
         "entry 0 of the driver's table must be the timeline type");
   CHECK(fence_t != NULL &&
         fence_t->init == vk_wddm_fence_get_type(get_kmod_dev).base.init,
         "entry 1 of the driver's table must be the fence type");
   CHECK(binary_t != NULL && vk_sync_type_is_vk_sync_binary(binary_t),
         "entry 2 of the driver's table must be the binary wrapper");
   if (timeline_t == NULL || fence_t == NULL || binary_t == NULL)
      return;

   /* 不带句柄的栅栏（开发板的子进程的 VkFenceCreateInfo 不带 pNext）：选到能
    * 导入 Win32 句柄的栅栏类型，之后才能永久导入 */
   const struct vk_sync_type *plain = vk_win32_fence_select_type(types, 0);
   CHECK(plain == fence_t,
         "a fence without Win32 handle types must select the fence type");
   CHECK(plain != NULL && plain->import_win32_handle != NULL,
         "the type of a fence without Win32 handle types must import Win32 "
         "handles");
   /* 带 OPAQUE_WIN32：同一类型 */
   CHECK(vk_win32_fence_select_type(
            types, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT) ==
         fence_t,
         "a fence with OPAQUE_WIN32 must select the fence type");

   /* 信号量与运行时内部同步的选法（vk_semaphore.c 的 get_semaphore_sync_type、
    * vk_queue.c 的 get_cpu_wait_type）按同一张表、同一个次序：取第一个特征
    * 满足要求的类型。这里按各自的要求在表上走一遍 */
   const struct vk_sync_type *binary_sem = NULL, *timeline_sem = NULL,
                             *cpu_wait = NULL;
   for (const struct vk_sync_type *const *t = types; *t; t++) {
      const enum vk_sync_features f = (*t)->features;

      if (binary_sem == NULL &&
          (f & (VK_SYNC_FEATURE_BINARY | VK_SYNC_FEATURE_GPU_WAIT)) ==
          (VK_SYNC_FEATURE_BINARY | VK_SYNC_FEATURE_GPU_WAIT))
         binary_sem = *t;
      if (timeline_sem == NULL &&
          (f & (VK_SYNC_FEATURE_TIMELINE | VK_SYNC_FEATURE_GPU_WAIT |
                VK_SYNC_FEATURE_CPU_WAIT)) ==
          (VK_SYNC_FEATURE_TIMELINE | VK_SYNC_FEATURE_GPU_WAIT |
           VK_SYNC_FEATURE_CPU_WAIT))
         timeline_sem = *t;
      if (cpu_wait == NULL &&
          (f & (VK_SYNC_FEATURE_BINARY | VK_SYNC_FEATURE_CPU_WAIT)) ==
          (VK_SYNC_FEATURE_BINARY | VK_SYNC_FEATURE_CPU_WAIT))
         cpu_wait = *t;
   }
   CHECK(binary_sem == binary_t,
         "a binary semaphore (BINARY | GPU_WAIT) must still select the "
         "binary wrapper, not the fence type");
   CHECK(timeline_sem == timeline_t,
         "a timeline semaphore must still select the timeline type");
   CHECK(types[0] == timeline_t,
         "the timeline type must stay first (the queue takes "
         "supported_sync_types[0] as its timeline)");
   CHECK(cpu_wait == fence_t,
         "vkQueueWaitIdle's internal binary sync now selects the fence type");
   /* KMT 句柄与两种一起：没有类型可匹配 */
   CHECK(vk_win32_fence_select_type(
            types, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT) == NULL,
         "OPAQUE_WIN32_KMT must have no usable fence type");
   CHECK(vk_win32_fence_select_type(
            types, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT |
                   VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT) == NULL,
         "OPAQUE_WIN32 with OPAQUE_WIN32_KMT must have no usable fence type");

   /* 特征是 BINARY | CPU_WAIT | CPU_RESET | CPU_SIGNAL | WAIT_ANY：不带
    * GPU_WAIT（二值信号量要）与 TIMELINE（时间线信号量要），两者都选不到它 */
   const enum vk_sync_features expected =
      (enum vk_sync_features)(VK_SYNC_FEATURE_BINARY |
                              VK_SYNC_FEATURE_CPU_WAIT |
                              VK_SYNC_FEATURE_CPU_RESET |
                              VK_SYNC_FEATURE_CPU_SIGNAL |
                              VK_SYNC_FEATURE_WAIT_ANY);
   CHECK(fence_t->features == expected,
         "the shared fence features are 0x%x, expected 0x%x",
         (unsigned)fence_t->features, (unsigned)expected);
   CHECK((fence_t->features & VK_SYNC_FEATURE_GPU_WAIT) == 0,
         "the shared fence must not declare GPU_WAIT (binary semaphores "
         "require it)");
   CHECK((fence_t->features & VK_SYNC_FEATURE_TIMELINE) == 0,
         "the shared fence must not declare TIMELINE (timeline semaphores "
         "require it)");
   /* 信号量与时间线要继续能选到自己的类型 */
   CHECK((binary_t->features & VK_SYNC_FEATURE_GPU_WAIT) != 0,
         "the binary wrapper must keep GPU_WAIT");
   CHECK((timeline_t->features & VK_SYNC_FEATURE_TIMELINE) != 0,
         "the timeline type must keep TIMELINE");

   /* 查询：共享栅栏对 OPAQUE_WIN32 可导入、可导出，对 KMT 为 0 */
   const VkExternalFenceHandleTypeFlags import_types =
      vk_win32_fence_import_types(fence_t);
   const VkExternalFenceHandleTypeFlags export_types =
      vk_win32_fence_export_types(fence_t);

   CHECK(import_types == VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT,
         "import types are 0x%x, expected 0x2", import_types);
   CHECK(export_types == VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT,
         "export types are 0x%x, expected 0x2", export_types);
   CHECK((vk_win32_fence_handle_types(fence_t) &
          VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT) != 0,
         "OPAQUE_WIN32 must be compatible (import and export)");
   CHECK(vk_win32_fence_handle_types(fence_t) ==
         (import_types & export_types),
         "compatible handle types must be the intersection");
   CHECK((vk_win32_fence_handle_types(fence_t) &
          VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT) == 0,
         "OPAQUE_WIN32_KMT must not be reported (no usable type)");
   /* 二值包装没有 Win32 回调：不带句柄建的栅栏查不出可导入导出的类型 */
   CHECK(vk_win32_fence_handle_types(binary_t) == 0,
         "the binary wrapper must report no Win32 fence handle types");
}

/* ---- 栅栏类型的两条建法与不共享载荷的导出 ---- */

static void
test_fence_init_paths(void)
{
   struct vk_wddm_sync_type type = vk_wddm_fence_get_type(get_kmod_dev);
   struct vk_wddm_sync s;

   /* 不带 VK_SYNC_IS_SHAREABLE（不带导出信息的栅栏）：不共享的建法 */
   log_clear();
   fake_value = 0;
   fence_init(&s, &type, 0, 0);
   CHECK(log_count_of(REC_CREATE) == 1 &&
         log_count_of(REC_CREATE_SHARED) == 0,
         "a fence without export info must be built with create (got %u "
         "plain, %u shared)", log_count_of(REC_CREATE),
         log_count_of(REC_CREATE_SHARED));

   /* 这种载荷导出被拒并写原因（运行时入口先按 vk_fence.h 的判定拒绝，这里
    * 核对回调自己的防线） */
   void *handle = NULL;
   VkResult result = type.base.export_win32_handle(NULL, &s.base, &handle);
   CHECK(result == VK_ERROR_INVALID_EXTERNAL_HANDLE && handle == NULL,
         "exporting an unshared fence payload: result=%d, expected "
         "VK_ERROR_INVALID_EXTERNAL_HANDLE", (int)result);
   CHECK(strstr(last_log, "export_win32_handle on a sync created without "
                          "VK_SYNC_IS_SHAREABLE") != NULL &&
         strstr(last_log, "fence=0x51F0") != NULL,
         "the rejection must name the call and the object, got \"%s\"",
         last_log);
   CHECK(log_count_of(REC_EXPORT) == 0,
         "the rejected export must not call the export primitive");
   fence_finish(&s);

   /* 带 VK_SYNC_IS_SHAREABLE（VkExportFenceCreateInfo 含 OPAQUE_WIN32）与
    * VK_FENCE_CREATE_SIGNALED_BIT：可共享的建法，初值 1 */
   log_clear();
   fake_value = 0;
   fence_init(&s, &type, 1, VK_SYNC_IS_SHAREABLE);
   CHECK(log_count_of(REC_CREATE_SHARED) == 1 &&
         log_count_of(REC_CREATE) == 0 && log_entries[0].value == 1,
         "a fence with export info must be built with create_shared at 1 "
         "(got %u shared, %u plain)", log_count_of(REC_CREATE_SHARED),
         log_count_of(REC_CREATE));
   fence_finish(&s);
}

/* ---- 开发板 vkinterop -ext vk 的 vk_fence 一项，按原次序模拟 ---- */

static void
test_probe_vk_fence(void)
{
   /* 栅栏类型取驱动表里的一项（get_kmod_dev 经假设备取 kmod.dev） */
   const struct vk_sync_type *fence_t =
      vk_win32_fence_select_type(glue_types, 0);
   struct vk_device *dev = &fake_device.vk;
   struct vk_wddm_sync parent, child;
   VkResult result;

   CHECK(fence_t == glue_types[1],
         "a fence without export info must select the driver's fence type");
   log_clear();
   fake_counters_mode = true;
   fake_counters_used = 0;

   /* 父进程：VkExportFenceCreateInfo{OPAQUE_WIN32} 建栅栏，初值 0 */
   memset(&parent, 0, sizeof(parent));
   CHECK(vk_sync_init(dev, &parent.base, fence_t, VK_SYNC_IS_SHAREABLE, 0) ==
         VK_SUCCESS, "parent vk_sync_init failed");
   CHECK(log_count_of(REC_CREATE_SHARED) == 1,
         "the parent fence must be shareable");

   /* 父进程空提交发信号（队列提交的入口），计数值 1 */
   result = vk_wddm_sync_gpu_signal(0x1234, &parent.base, 0);
   CHECK(result == VK_SUCCESS && fake_counters[0] == 1,
         "parent GPU signal: result=%d value=%llu, expected success at 1",
         (int)result, (unsigned long long)fake_counters[0]);

   /* 子进程：VkFenceCreateInfo 不带 pNext、flags = 0（开发板实测），类型由表
    * 选出；不带 VK_SYNC_IS_SHAREABLE，建不共享的对象 */
   memset(&child, 0, sizeof(child));
   CHECK(vk_sync_init(dev, &child.base, fence_t, 0, 0) == VK_SUCCESS,
         "child vk_sync_init failed");
   CHECK(log_count_of(REC_CREATE) == 1,
         "the child fence must be built without a shareable object");

   /* 子进程永久导入（handleType = 0x2、flags = 0，开发板实测）：运行时的判定
    * 放行，类型回调打开父进程的对象 */
   CHECK(vk_win32_fence_import_reject_reason(
            child.base.type, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT) ==
         NULL,
         "the runtime must accept a permanent OPAQUE_WIN32 import into a "
         "fence created without export info");
   fake_open_succeeds = true;
   fake_open_counter = &fake_counters[0];
   result = vk_sync_import_win32_handle(dev, &child.base, (void *)0x1234,
                                        NULL);
   CHECK(result == VK_SUCCESS,
         "child permanent import: result=%d, expected VK_SUCCESS",
         (int)result);
   /* 运行时在导入成功后置上 SHAREABLE 与 SHARED：之后可以再导出 */
   CHECK((child.base.flags & VK_SYNC_IS_SHAREABLE) &&
         (child.base.flags & VK_SYNC_IS_SHARED),
         "the import must mark the payload shareable and shared, flags=0x%x",
         (unsigned)child.base.flags);
   CHECK(child.fence.handle == FAKE_OPENED_HANDLE &&
         child.fence.cpu_va == &fake_counters[0],
         "the child payload must be the opened parent object");
   const struct rec *destroyed = log_last_of(REC_DESTROY);
   CHECK(destroyed != NULL && destroyed->extra == FAKE_CREATE_HANDLE + 1,
         "the import must destroy the child's own object after the open");

   /* 子进程把导入的栅栏再导出一次（建时没有导出参数，按缺省参数导出：
    * 匿名、access 0），交回一份副本 */
   void *exported = NULL;
   fake_export_succeeds = true;
   fake_export_access_seen = 0xFFFFFFFFu;
   fake_export_name_seen = L"not-called";
   result = vk_sync_export_win32_handle(dev, &child.base, &exported);
   CHECK(result == VK_SUCCESS && exported != NULL,
         "re-exporting the imported fence: result=%d handle=%p", (int)result,
         exported);
   CHECK(log_count_of(REC_EXPORT) == 1 && fake_export_access_seen == 0 &&
         fake_export_name_seen == NULL,
         "the re-export must use the default parameters once (got %u "
         "export(s), access=0x%x)", log_count_of(REC_EXPORT),
         fake_export_access_seen);
   if (exported != NULL)
      CloseHandle((HANDLE)exported);
   fake_export_succeeds = false;

   /* 子进程等待：目标 1，已到 */
   struct vk_sync_wait wait = make_wait(&child.base);
   result = fence_t->wait_many(dev, 1, &wait, VK_SYNC_WAIT_COMPLETE,
                               UINT64_MAX);
   CHECK(result == VK_SUCCESS && log_last_of(REC_WAIT_CPU)->value == 1,
         "child wait: result=%d, expected success at 1", (int)result);

   /* 子进程复位：计数值 1 → 2 */
   result = vk_sync_reset(dev, &child.base);
   CHECK(result == VK_SUCCESS && fake_counters[0] == 2,
         "child reset: result=%d value=%llu, expected success at 2",
         (int)result, (unsigned long long)fake_counters[0]);

   /* 子进程销毁栅栏后退出；父进程 vkGetFenceStatus（超时 0 的等待） */
   vk_sync_finish(dev, &child.base);
   wait = make_wait(&parent.base);
   result = fence_t->wait_many(dev, 1, &wait, VK_SYNC_WAIT_COMPLETE, 0);
   CHECK(result == VK_TIMEOUT,
         "parent status after the child's reset: result=%d, expected "
         "VK_TIMEOUT (vkGetFenceStatus reports VK_NOT_READY)", (int)result);

   vk_sync_finish(dev, &parent.base);
   fake_open_succeeds = false;
   fake_open_counter = NULL;
   fake_counters_mode = false;
}

/* ---- 应用侧 CPU 等待的分片与设备丢失 ---- */

/* 设备丢失标志（vk_device_is_lost_no_report 读的就是它） */
static void
set_fake_lost(bool lost)
{
   p_atomic_set(&fake_device.vk._lost.lost, lost ? 1 : 0);
}

/* 应用侧 CPU 等待（vk_wddm_wait_sliced）：每片之后核一次设备是否丢失。
 * 应用给 UINT64_MAX（无限等）时，驱动里某条内部等待等满上限置了设备丢失之后，这条
 * 等待必须在有限时间内回来——一次把整段时间交给原语时它进的是内核等待，只在栅栏
 * 到点、读到 TDR 饱和值或设备被移除时回来（第一次上板的九分钟卡在这里）。 */
static void
test_wait_lost_slice(void)
{
   struct vk_wddm_sync_type type = vk_wddm_sync_get_type(get_kmod_dev);
   struct vk_wddm_sync s;
   VkResult result;

   fake_fail_reset();
   fake_value = 0;
   set_fake_lost(false);
   fence_init(&s, &type, 0, VK_SYNC_IS_TIMELINE);
   struct vk_sync_wait wait = make_wait(&s.base);

   /* 1. 无限等、设备没丢、前两片值没来：按片继续等，第三片到点即成功 */
   log_clear();
   fake_value = 0;
   fake_wait_hang_slices = 2;
   result = type.base.wait_many(&fake_device.vk, 1, &wait,
                                VK_SYNC_WAIT_COMPLETE, UINT64_MAX);
   fake_wait_hang_slices = 0;
   CHECK(result == VK_SUCCESS,
         "an infinite wait must keep slicing until the value arrives: result=%d",
         (int)result);
   CHECK(log_count_of(REC_WAIT_CPU) == 3,
         "two pending slices plus the one that arrives: %u primitive call(s), "
         "expected 3", log_count_of(REC_WAIT_CPU));

   /* 2. 无限等、设备已丢：一片之后回设备丢失，不等栅栏到点 */
   log_clear();
   set_fake_lost(true);
   fake_wait_hang_slices = 100;
   result = type.base.wait_many(&fake_device.vk, 1, &wait,
                                VK_SYNC_WAIT_COMPLETE, UINT64_MAX);
   fake_wait_hang_slices = 0;
   CHECK(result == VK_ERROR_DEVICE_LOST,
         "a lost device must end an infinite wait: result=%d, expected "
         "VK_ERROR_DEVICE_LOST", (int)result);
   CHECK(log_count_of(REC_WAIT_CPU) == 1,
         "the lost device is noticed after one slice: %u primitive call(s)",
         log_count_of(REC_WAIT_CPU));

   /* 3. 有限上限已过、设备没丢：按超时回 */
   log_clear();
   set_fake_lost(false);
   fake_wait_hang_slices = 100;
   result = type.base.wait_many(&fake_device.vk, 1, &wait,
                                VK_SYNC_WAIT_COMPLETE, os_time_get_nano());
   fake_wait_hang_slices = 0;
   CHECK(result == VK_TIMEOUT,
         "an expired deadline must report a timeout: result=%d, expected "
         "VK_TIMEOUT", (int)result);
   CHECK(log_count_of(REC_WAIT_CPU) == 1,
         "an expired deadline needs one slice: %u primitive call(s)",
         log_count_of(REC_WAIT_CPU));

   /* 4. 没有设备（类型自检与主机单测的调用形态）：不分片，照旧一次到点 */
   log_clear();
   fake_value = 0;
   fake_wait_hang_slices = 0;
   result = type.base.wait_many(NULL, 1, &wait, VK_SYNC_WAIT_COMPLETE,
                                UINT64_MAX);
   CHECK(result == VK_SUCCESS,
         "a wait without a device must keep the single-call behaviour: "
         "result=%d", (int)result);
   CHECK(log_count_of(REC_WAIT_CPU) == 1,
         "a wait without a device takes one primitive call: %u",
         log_count_of(REC_WAIT_CPU));

   set_fake_lost(false);
   fence_finish(&s);
}

/* ---- 运行时两个 Win32 入口的判定纯函数 ---- */

static void
test_runtime_reasons(void)
{
   struct vk_wddm_sync_type timeline = vk_wddm_sync_get_type(get_kmod_dev);
   struct vk_sync_binary_type binary = vk_sync_binary_get_type(&timeline.base);
   struct vk_wddm_sync_type fence = vk_wddm_fence_get_type(get_kmod_dev);
   const char *reason;

   /* 栅栏导入 */
   CHECK(vk_win32_fence_import_reject_reason(
            &fence.base, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT) == NULL,
         "a fence import of OPAQUE_WIN32 into the fence type must pass");
   reason = vk_win32_fence_import_reject_reason(
      &fence.base, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT);
   CHECK(reason != NULL && strstr(reason, "OPAQUE_WIN32_KMT") != NULL,
         "a KMT fence import must be rejected naming KMT, got \"%s\"",
         reason ? reason : "(null)");
   reason = vk_win32_fence_import_reject_reason(
      &fence.base, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_FD_BIT);
   CHECK(reason != NULL && strstr(reason, "not a Win32") != NULL,
         "an fd fence import must be rejected, got \"%s\"",
         reason ? reason : "(null)");
   reason = vk_win32_fence_import_reject_reason(
      NULL, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT);
   CHECK(reason != NULL && strstr(reason, "no fence sync type") != NULL,
         "a temporary import without a type must be rejected, got \"%s\"",
         reason ? reason : "(null)");
   /* 二值包装（不带导出信息的栅栏选到的类型）：没有 Win32 导入 */
   reason = vk_win32_fence_import_reject_reason(
      &binary.sync, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT);
   CHECK(reason != NULL && strstr(reason, "no Win32 import") != NULL,
         "an import into the binary wrapper must be rejected, got \"%s\"",
         reason ? reason : "(null)");

   /* 栅栏导出 */
   struct vk_sync payload = { .type = &fence.base, .flags = 0 };
   reason = vk_win32_fence_export_reject_reason(
      &payload, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT);
   CHECK(reason != NULL && strstr(reason, "was not imported") != NULL,
         "exporting an unshared fence payload must be rejected, got \"%s\"",
         reason ? reason : "(null)");
   payload.flags = VK_SYNC_IS_SHAREABLE;
   CHECK(vk_win32_fence_export_reject_reason(
            &payload, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT) == NULL,
         "exporting a shareable fence payload must pass");
   reason = vk_win32_fence_export_reject_reason(
      &payload, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT);
   CHECK(reason != NULL && strstr(reason, "not OPAQUE_WIN32") != NULL,
         "a KMT fence export must be rejected, got \"%s\"",
         reason ? reason : "(null)");
   payload.type = &binary.sync;
   reason = vk_win32_fence_export_reject_reason(
      &payload, VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT);
   CHECK(reason != NULL && strstr(reason, "no Win32 export") != NULL,
         "an export from a type without Win32 export must be rejected, got "
         "\"%s\"", reason ? reason : "(null)");

   /* 信号量导入：时间线收 OPAQUE_WIN32 与 D3D12_FENCE */
   CHECK(vk_win32_semaphore_import_reject_reason(
            &timeline.base,
            VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT) == NULL &&
         vk_win32_semaphore_import_reject_reason(
            &timeline.base,
            VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT) == NULL,
         "a timeline semaphore must import OPAQUE_WIN32 and D3D12_FENCE");
   /* 二值信号量永久导入 OPAQUE_WIN32：拒绝并给原因 */
   reason = vk_win32_semaphore_import_reject_reason(
      &binary.sync, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT);
   CHECK(reason != NULL && strstr(reason, "binary semaphores") != NULL,
         "a binary semaphore import must be rejected with a reason, got "
         "\"%s\"", reason ? reason : "(null)");
   reason = vk_win32_semaphore_import_reject_reason(
      &binary.sync, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT);
   CHECK(reason != NULL,
         "a D3D12_FENCE import into a binary semaphore must be rejected");
   /* 暂时导入进二值信号量：按句柄类型选不到类型 */
   reason = vk_win32_semaphore_import_reject_reason(
      NULL, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT);
   CHECK(reason != NULL && strstr(reason, "no semaphore sync type") != NULL,
         "a temporary import without a type must be rejected, got \"%s\"",
         reason ? reason : "(null)");
   reason = vk_win32_semaphore_import_reject_reason(
      &timeline.base, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT);
   CHECK(reason != NULL && strstr(reason, "OPAQUE_WIN32_KMT") != NULL,
         "a KMT semaphore import must be rejected naming KMT, got \"%s\"",
         reason ? reason : "(null)");

   /* 信号量导出 */
   struct vk_sync sem = { .type = &timeline.base,
                          .flags = VK_SYNC_IS_TIMELINE };
   reason = vk_win32_semaphore_export_reject_reason(
      &sem, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT);
   CHECK(reason != NULL && strstr(reason, "was not imported") != NULL,
         "exporting an unshared timeline must be rejected, got \"%s\"",
         reason ? reason : "(null)");
   sem.flags = (enum vk_sync_flags)(VK_SYNC_IS_TIMELINE | VK_SYNC_IS_SHAREABLE);
   CHECK(vk_win32_semaphore_export_reject_reason(
            &sem, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT) == NULL,
         "exporting D3D12_FENCE from a shareable timeline must pass");
   reason = vk_win32_semaphore_export_reject_reason(
      &sem, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT);
   CHECK(reason != NULL,
         "an fd semaphore export must be rejected, not reach UNREACHABLE");
   sem.type = &binary.sync;
   sem.flags = VK_SYNC_IS_SHAREABLE;
   reason = vk_win32_semaphore_export_reject_reason(
      &sem, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT);
   CHECK(reason != NULL && strstr(reason, "cannot export") != NULL,
         "exporting from a binary semaphore must be rejected, got \"%s\"",
         reason ? reason : "(null)");
}

/* ---- 运行时入口：暂时导入、TDR 之后的复位、导入与导出的返回码、"任一"等待 ----
 *
 * 栅栏对象按 vk_fence_create 的布局手工搭，类型取驱动表里的栅栏类型，调的是
 * vk_fence.c 的入口本身。 */

static void
test_entrypoints(void)
{
   const struct vk_sync_type *fence_t = glue_types[1];
   VkDevice device = fake_device_handle();
   VkResult result;

   log_clear();
   fake_fail_reset();
   fake_value = 0;

   /* 暂时导入进不带导出信息建的栅栏：永久载荷不动，临时载荷是打开的对象，
    * 置上 SHAREABLE；vkResetFences 恢复永久载荷 */
   struct vk_fence *f = make_fence(fence_t, 0, 0);
   fake_open_succeeds = true;
   fake_open_value = 1;
   const VkImportFenceWin32HandleInfoKHR temp_info = {
      .sType = VK_STRUCTURE_TYPE_IMPORT_FENCE_WIN32_HANDLE_INFO_KHR,
      .fence = fence_handle(f),
      .flags = VK_FENCE_IMPORT_TEMPORARY_BIT,
      .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT,
      .handle = (HANDLE)(uintptr_t)0x1234,
   };
   result = vk_common_ImportFenceWin32HandleKHR(device, &temp_info);
   CHECK(result == VK_SUCCESS,
         "temporary import: result=%d, expected VK_SUCCESS", (int)result);
   CHECK(f->temporary != NULL && f->temporary->type == fence_t &&
         (f->temporary->flags & VK_SYNC_IS_SHAREABLE) &&
         payload_of(f->temporary)->fence.handle == FAKE_OPENED_HANDLE,
         "the temporary payload must be the opened object, marked shareable");
   CHECK(payload_of(&f->permanent)->fence.handle == FAKE_CREATE_HANDLE,
         "the temporary import must leave the permanent payload alone");
   CHECK(vk_common_GetFenceStatus(device, fence_handle(f)) == VK_SUCCESS,
         "the temporarily imported fence (value 1) must read signaled");
   result = vk_common_ResetFences(device, 1, &temp_info.fence);
   CHECK(result == VK_SUCCESS && f->temporary == NULL,
         "vkResetFences must drop the temporary payload, result=%d",
         (int)result);
   fake_open_succeeds = false;

   /* 打开时设备已移除：入口回 INVALID_EXTERNAL_HANDLE，不回 DEVICE_LOST */
   fake_open_status = -ENODEV;
   VkImportFenceWin32HandleInfoKHR perm_info = temp_info;
   perm_info.flags = 0;
   result = vk_common_ImportFenceWin32HandleKHR(device, &perm_info);
   CHECK(result == VK_ERROR_INVALID_EXTERNAL_HANDLE,
         "a permanent import on a removed device: result=%d, expected "
         "VK_ERROR_INVALID_EXTERNAL_HANDLE", (int)result);
   fake_open_status = -1;

   /* 打开的对象读到 TDR 饱和值：同样 INVALID_EXTERNAL_HANDLE */
   fake_open_succeeds = true;
   fake_open_value = PAN_WDDM_FENCE_TDR_VALUE;
   result = vk_common_ImportFenceWin32HandleKHR(device, &perm_info);
   CHECK(result == VK_ERROR_INVALID_EXTERNAL_HANDLE,
         "importing a TDR-saturated fence: result=%d, expected "
         "VK_ERROR_INVALID_EXTERNAL_HANDLE", (int)result);
   fake_open_succeeds = false;

   /* TDR 之后复位：vkResetFences 返回 VK_SUCCESS，不排信号，栅栏保持饱和值，
    * 查状态与等待仍报设备丢失 */
   fake_value = PAN_WDDM_FENCE_TDR_VALUE;
   unsigned signals = log_count_of(REC_SIGNAL_CPU);
   /* 类型的复位回调本身就返回 VK_SUCCESS（vkResetFences 里另有一道换算，
    * 这里先单独核对回调） */
   result = fence_t->reset(&fake_device.vk, &f->permanent);
   CHECK(result == VK_SUCCESS && log_count_of(REC_SIGNAL_CPU) == signals,
         "the fence type's reset after a TDR: result=%d, expected VK_SUCCESS "
         "with no signal", (int)result);
   result = vk_common_ResetFences(device, 1, &perm_info.fence);
   CHECK(result == VK_SUCCESS && log_count_of(REC_SIGNAL_CPU) == signals &&
         fake_value == PAN_WDDM_FENCE_TDR_VALUE,
         "vkResetFences after a TDR: result=%d, expected VK_SUCCESS with no "
         "signal", (int)result);
   CHECK(vk_common_GetFenceStatus(device, perm_info.fence) ==
         VK_ERROR_DEVICE_LOST,
         "vkGetFenceStatus after a TDR must still report device lost");
   CHECK(vk_common_WaitForFences(device, 1, &perm_info.fence, VK_TRUE,
                                 UINT64_MAX) == VK_ERROR_DEVICE_LOST,
         "vkWaitForFences after a TDR must still report device lost");

   /* 已发信号的栅栏复位时 CPU 信号因设备已移除失败（-ENODEV）：写一次原因，
    * 返回 VK_SUCCESS。共享页值只增不减：前面临时导入后的复位已把永久载荷推到
    * 2，这里取下一个奇数 3 模拟已发信号 */
   fake_value = 3;
   fake_signal_cpu_status = -ENODEV;
   unsigned lines = log_lines;
   result = vk_common_ResetFences(device, 1, &perm_info.fence);
   CHECK(result == VK_SUCCESS,
         "vkResetFences with the CPU signal failing on a removed device: "
         "result=%d, expected VK_SUCCESS", (int)result);
   CHECK(log_lines == lines + 1 &&
         strstr(last_log, "reset skipped, device lost") != NULL &&
         strstr(last_log, "current=3") != NULL,
         "the failed reset must write one line, got %u, \"%s\"",
         log_lines - lines, last_log);
   lines = log_lines;
   result = vk_common_ResetFences(device, 1, &perm_info.fence);
   CHECK(result == VK_SUCCESS && log_lines == lines,
         "the second failed reset must not log again, result=%d lines=%u",
         (int)result, log_lines - lines);
   fake_signal_cpu_status = 0;
   free_fence(f);

   /* 导出的运行时失败（缺省导出失败）返回 VK_ERROR_UNKNOWN */
   fake_value = 0;
   struct vk_fence *shared = make_fence(fence_t, VK_SYNC_IS_SHAREABLE, 0);
   const VkFenceGetWin32HandleInfoKHR get_info = {
      .sType = VK_STRUCTURE_TYPE_FENCE_GET_WIN32_HANDLE_INFO_KHR,
      .fence = fence_handle(shared),
      .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT,
   };
   HANDLE out = NULL;
   fake_export_succeeds = false;
   result = vk_common_GetFenceWin32HandleKHR(device, &get_info, &out);
   CHECK(result == VK_ERROR_UNKNOWN && out == NULL,
         "a failed default export: result=%d, expected VK_ERROR_UNKNOWN",
         (int)result);
   free_fence(shared);

   /* "任一"等待：vkWaitForFences(waitAll = VK_FALSE) 一次交给类型的
    * wait_many，带"任一"标志 */
   fake_counters_mode = true;
   fake_counters_used = 0;
   struct vk_fence *a = make_fence(fence_t, 0, 0);
   struct vk_fence *b = make_fence(fence_t, 0, 1);
   const VkFence both[2] = { fence_handle(a), fence_handle(b) };
   fake_wait_any_seen = false;
   fake_wait_count_seen = 0;
   result = vk_common_WaitForFences(device, 2, both, VK_FALSE, UINT64_MAX);
   CHECK(result == VK_SUCCESS && fake_wait_any_seen &&
         fake_wait_count_seen == 2,
         "vkWaitForFences(waitAll = VK_FALSE): result=%d wait_any=%d "
         "count=%u, expected one wait-any over 2 fences", (int)result,
         (int)fake_wait_any_seen, fake_wait_count_seen);
   free_fence(a);
   free_fence(b);
   fake_counters_mode = false;
}

/* ---- 导出参数：bInheritHandle 生效；带名字导出失败时创建失败 ----
 *
 * 经运行时的 vk_fence_create（vkCreateFence 的实现）走真实的创建、
 * set_win32_export_params 与失败收尾：
 *   - bInheritHandle 为真：交给应用的副本带 HANDLE_FLAG_INHERIT；为假、pAttributes
 *     为空、没给导出参数（缺省导出）时副本不带；
 *   - 撞名：原语回失败（STATUS_OBJECT_NAME_COLLISION 归为 -1），创建回
 *     VK_ERROR_OUT_OF_DEVICE_MEMORY，对象已释放、载荷已销毁，原因行写名字与返回码；
 *   - 时间线类型的回调同样回错（vkCreateSemaphore 与 vkCreateFence 共用这一回调）。 */

static int
handle_inherits(HANDLE h)
{
   DWORD flags = 0;

   if (h == NULL || !GetHandleInformation(h, &flags))
      return -1;
   return (flags & HANDLE_FLAG_INHERIT) != 0;
}

static VkResult
create_export_fence(const SECURITY_ATTRIBUTES *sa, const wchar_t *name,
                    bool with_win32_info, struct vk_fence **out)
{
   const VkExportFenceWin32HandleInfoKHR win32_info = {
      .sType = VK_STRUCTURE_TYPE_EXPORT_FENCE_WIN32_HANDLE_INFO_KHR,
      .pAttributes = sa,
      .dwAccess = GENERIC_ALL,
      .name = name,
   };
   const VkExportFenceCreateInfo export_info = {
      .sType = VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO,
      .pNext = with_win32_info ? &win32_info : NULL,
      .handleTypes = VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT,
   };
   const VkFenceCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
      .pNext = &export_info,
   };

   *out = NULL;
   return vk_fence_create(&fake_device.vk, &info, NULL, out);
}

/* 建栅栏、取一份句柄、核副本的继承位，再销毁栅栏 */
static void
check_export_inherit(const char *what, const SECURITY_ATTRIBUTES *sa,
                     bool with_win32_info, int want_inherit)
{
   VkDevice device = fake_device_handle();
   struct vk_fence *f = NULL;
   HANDLE out = NULL;

   fake_export_succeeds = true;
   VkResult result = create_export_fence(sa, NULL, with_win32_info, &f);
   CHECK(result == VK_SUCCESS && f != NULL,
         "%s: vk_fence_create result=%d, expected VK_SUCCESS", what,
         (int)result);
   if (f == NULL) {
      fake_export_succeeds = false;
      return;
   }

   const VkFenceGetWin32HandleInfoKHR get_info = {
      .sType = VK_STRUCTURE_TYPE_FENCE_GET_WIN32_HANDLE_INFO_KHR,
      .fence = fence_handle(f),
      .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT,
   };
   result = vk_common_GetFenceWin32HandleKHR(device, &get_info, &out);
   CHECK(result == VK_SUCCESS && out != NULL,
         "%s: vkGetFenceWin32HandleKHR result=%d", what, (int)result);
   CHECK(handle_inherits(out) == want_inherit,
         "%s: the handle copy inherit flag is %d, expected %d", what,
         handle_inherits(out), want_inherit);
   if (out != NULL)
      CloseHandle(out);
   vk_fence_destroy(&fake_device.vk, f, NULL);
   fake_export_succeeds = false;
}

static void
test_export_params(void)
{
   static const wchar_t name[] = L"Local\\vk-wddm-fence-dup";
   SECURITY_ATTRIBUTES sa_inherit = {
      .nLength = sizeof(sa_inherit), .bInheritHandle = TRUE,
   };
   SECURITY_ATTRIBUTES sa_plain = {
      .nLength = sizeof(sa_plain), .bInheritHandle = FALSE,
   };
   const unsigned live_before = fake_objects_live;

   log_clear();
   fake_fail_reset();
   fake_value = 0;

   check_export_inherit("bInheritHandle=TRUE", &sa_inherit, true, 1);
   CHECK(fake_export_sa_seen == &sa_inherit,
         "the export must be given the application's SECURITY_ATTRIBUTES");
   check_export_inherit("bInheritHandle=FALSE", &sa_plain, true, 0);
   check_export_inherit("pAttributes=NULL", NULL, true, 0);
   check_export_inherit("no VkExportFenceWin32HandleInfoKHR", NULL, false, 0);
   CHECK(fake_objects_live == live_before,
         "every created fence must be freed, %u left",
         fake_objects_live - live_before);

   /* 撞名：创建失败，返回 VK_ERROR_OUT_OF_DEVICE_MEMORY，对象与载荷都已收尾 */
   struct vk_fence *f = (struct vk_fence *)(uintptr_t)0x1;

   log_clear();
   fake_export_succeeds = false;
   fake_export_status = -1;
   VkResult result = create_export_fence(&sa_inherit, name, true, &f);
   CHECK(result == VK_ERROR_OUT_OF_DEVICE_MEMORY,
         "a named export that collides: vk_fence_create result=%d, expected "
         "VK_ERROR_OUT_OF_DEVICE_MEMORY", (int)result);
   CHECK(f == NULL, "a failed creation must not hand back a fence");
   CHECK(fake_objects_live == live_before,
         "a failed creation must free the fence object, %u left",
         fake_objects_live - live_before);
   CHECK(log_count_of(REC_CREATE_SHARED) == 1 &&
         log_count_of(REC_DESTROY) == 1,
         "a failed creation must destroy the shareable payload it built "
         "(%u built, %u destroyed)", log_count_of(REC_CREATE_SHARED),
         log_count_of(REC_DESTROY));
   CHECK(strstr(last_log, "the Win32 export at creation failed") != NULL &&
         strstr(last_log, "status=-1") != NULL &&
         strstr(last_log, "name=Local\\vk-wddm-fence-dup") != NULL &&
         strstr(last_log, "bInheritHandle=1") != NULL &&
         strstr(last_log, "VK_ERROR_OUT_OF_DEVICE_MEMORY") != NULL,
         "the failure line must name the status, the name, the attributes and "
         "the result, got \"%s\"", last_log);

   /* 时间线类型（vkCreateSemaphore 的同一回调）：同样回错、不留句柄 */
   struct vk_wddm_sync_type type = vk_wddm_sync_get_type(get_kmod_dev);
   struct vk_wddm_sync s;

   fence_init(&s, &type, 0,
              (enum vk_sync_flags)(VK_SYNC_IS_TIMELINE | VK_SYNC_IS_SHAREABLE));
   result = type.base.set_win32_export_params(NULL, &s.base, &sa_plain,
                                              GENERIC_ALL, name);
   CHECK(result == VK_ERROR_OUT_OF_DEVICE_MEMORY && s.export_handle == NULL,
         "timeline set_win32_export_params on a collision: result=%d, "
         "expected VK_ERROR_OUT_OF_DEVICE_MEMORY", (int)result);
   fence_finish(&s);
}

/* "还在等"那一行的间隔（vk_wddm_wait_report_due）：第一次等满写一次，此后每满一次再写；
   不到间隔不写；reported 比 waited 大（片间复核失败）时按满一次算，不刷屏也不漏写。 */
static void
test_wait_report_due(void)
{
   const uint64_t step = (uint64_t)VK_WDDM_WAIT_REPORT_MS * 1000000ull;

   CHECK(!vk_wddm_wait_report_due(0, 0),
         "a wait that has just started must not write the line");
   CHECK(!vk_wddm_wait_report_due(step - 1, 0),
         "one nanosecond short of the interval must not write the line");
   CHECK(vk_wddm_wait_report_due(step, 0),
         "the first full interval must write the line");
   CHECK(!vk_wddm_wait_report_due(step + step / 2, step),
         "half an interval after the last line must not write it again");
   CHECK(vk_wddm_wait_report_due(2 * step, step),
         "a second full interval must write the line again");
   CHECK(!vk_wddm_wait_report_due(20 * step, 20 * step),
         "the same instant reported twice must not write it again");
}

/* "还在等"的两行读数（vk_wddm_wait_summary_text / vk_wddm_wait_object_text）。
 *
 * 卡住时这两行是用户态唯一能说出"在等哪一个对象的哪一个值、那个值有没有人排进过信号
 * 包"的地方，所以格式本身要在主机上钉住：换行与行首缩进由调用方加，两个函数只写一行；
 * 句柄印内核对象（fence->handle）而不是结构副本的地址；"已排进去的最大值"小于等的值
 * 时说明没有任何一次提交该发这个值，0 另有说法。 */
static void
test_wait_report_text(void)
{
   char line[512];
   uint64_t queued = 4;
   struct pan_wddm_fence fence = {
      .handle = 0x5ac0u,
      .cpu_va = &fake_value,
      .queued_max = &queued,
   };

   /* 摘要行：栅栏入口、全部、等 70385 毫秒、一个对象；视频队列的两个计数从全局活动
    * 计数里取（视频队列在提交与执行时各加一次） */
   vk_wddm_sync_activity.video_submitted = 6;
   vk_wddm_sync_activity.video_run = 6;
   CHECK(vk_wddm_wait_summary_text(line, sizeof line, 1, false,
                                   VK_WDDM_WAIT_SOURCE_FENCE,
                                   70385ull * 1000000ull) != 0,
         "the summary line must be written");
   CHECK(strstr(line, "still waiting after 70385 ms for 1 synchronization "
                      "object(s) (all, the application's VkFence wait)") == line,
         "the summary line names the interval, the count, all/any and the "
         "entry point: \"%s\"", line);
   CHECK(strstr(line, "the video queue took 6 submission(s) and ran 6 "
                      "segment(s) so far") != NULL,
         "the summary line carries the video queue counts: \"%s\"", line);

   /* 摘要行：信号量入口、任一 */
   CHECK(vk_wddm_wait_summary_text(line, sizeof line, 2, true,
                                   VK_WDDM_WAIT_SOURCE_SEMAPHORE,
                                   10000ull * 1000000ull) != 0 &&
         strstr(line, "(any, the application's VkSemaphore wait)") != NULL &&
         strstr(line, "for 2 synchronization object(s)") != NULL,
         "the summary line must name the VkSemaphore entry point and any: "
         "\"%s\"", line);

   /* 对象行：等的值、内核句柄、已排进去的最大值。这里排进去的最大值 4 小于等的值 5：
    * 没有任何一次提交该发 5 */
   CHECK(vk_wddm_wait_object_text(line, sizeof line, 0, &fence, 5) != 0,
         "the object line must be written");
   CHECK(strstr(line, "object 0: waiting for value 5 (handle 0x5ac0)") == line,
         "the object line names the index, the value and the kernel handle: "
         "\"%s\"", line);
   CHECK(strstr(line, "the highest value submitted to the kernel on it is 4") != NULL,
         "the object line carries the highest submitted value: \"%s\"", line);

   /* 记账为空（没记过排队值）：最大值按 0 印，并且同一行里说 0 是什么意思 */
   fence.queued_max = NULL;
   CHECK(vk_wddm_wait_object_text(line, sizeof line, 1, &fence, 1) != 0 &&
         strstr(line, "object 1: waiting for value 1 (handle 0x5ac0)") == line &&
         strstr(line, "is 0 (0 = no signal was ever scheduled on it)") != NULL,
         "an object without queued bookkeeping reports 0 and says what it "
         "means: \"%s\"", line);

   /* 没有对象（调用方给了 NULL）：句柄与最大值都按 0 印，不崩 */
   CHECK(vk_wddm_wait_object_text(line, sizeof line, 0, NULL, 1) != 0 &&
         strstr(line, "(handle 0x0)") != NULL,
         "a NULL object must print handle 0: \"%s\"", line);

   /* 缓冲区放不下：回 0（调用方按一行没写处理），不写半个句子 */
   CHECK(vk_wddm_wait_summary_text(line, 8, 1, false, VK_WDDM_WAIT_SOURCE_FENCE,
                                   10ull * 1000000000ull) == 0,
         "a buffer that is too small must report 0 bytes");
   CHECK(vk_wddm_wait_object_text(line, 8, 0, &fence, 5) == 0,
         "a buffer that is too small must report 0 bytes for an object line");

   vk_wddm_sync_activity.video_submitted = 0;
   vk_wddm_sync_activity.video_run = 0;

   /* 入口的名字：两个入口各一个，越界给 "?" */
   CHECK(strcmp(vk_wddm_wait_source_name(VK_WDDM_WAIT_SOURCE_FENCE),
                "the application's VkFence wait") == 0,
         "the fence entry point must be named");
   CHECK(strcmp(vk_wddm_wait_source_name(VK_WDDM_WAIT_SOURCE_SEMAPHORE),
                "the application's VkSemaphore wait") == 0,
         "the semaphore entry point must be named");
   CHECK(strcmp(vk_wddm_wait_source_name(VK_WDDM_WAIT_SOURCE_COUNT), "?") == 0,
         "a source past the enum must read \"?\", got \"%s\"",
         vk_wddm_wait_source_name(VK_WDDM_WAIT_SOURCE_COUNT));
}

/* 第三行读数：视频队列最近一次提交的快照。
 *
 * 摘要行与对象行只到"对象 + 已排进信号包的最大值"，分不开三种情形：驱动没收到带这个值的
 * 提交、收到了但那一笔自己要等的值也没来、收到了且信号包排上了。快照补的就是这一层：
 * 段号、两条时间线对象（句柄与值）、以及 handed（停在驱动里／包在主上下文上／这一段跑
 * 了／某一步失败）。 */
static void
test_wait_submit_text(void)
{
   char line[512];
   struct vk_wddm_sync_video_submit last = {
      .segment = 7,
      .wait_count = 2,
      .signal_count = 1,
      .wait_handle = 0x5ac0u,
      .wait_value = 5,
      .signal_handle = 0x53feu,
      .signal_value = 7,
      .handed = VK_WDDM_VIDEO_HANDED_YES,
   };

   /* 行文：段号、两条对象（各第一条）、handed 的说法 */
   CHECK(vk_wddm_wait_submit_text(line, sizeof line, &last) != 0,
         "the last-submission line must be written");
   CHECK(strstr(line, "the video queue's last submission is segment 7: the "
                      "application waits 2 value(s) (first: object 0x5ac0 >= 5) "
                      "and signals 1 value(s) (first: object 0x53fe = 7)") == line,
         "the line names the segment, both objects and their values: \"%s\"",
         line);
   CHECK(strstr(line, "its packets are scheduled on the main context") != NULL,
         "handed = YES must say the packets are scheduled: \"%s\"", line);

   /* 四种 handed 各有自己的说法；越界给 "?" */
   last.handed = VK_WDDM_VIDEO_HANDED_NO;
   CHECK(vk_wddm_wait_submit_text(line, sizeof line, &last) != 0 &&
         strstr(line, "it stopped in the driver before its packets reached the "
                      "kernel") != NULL,
         "handed = NO must say the driver stopped before the kernel: \"%s\"",
         line);

   last.handed = VK_WDDM_VIDEO_HANDED_RAN;
   CHECK(vk_wddm_wait_submit_text(line, sizeof line, &last) != 0 &&
         strstr(line, "the worker ran that segment") != NULL,
         "handed = RAN must say the worker ran it: \"%s\"", line);

   last.handed = VK_WDDM_VIDEO_HANDED_FAILED;
   CHECK(vk_wddm_wait_submit_text(line, sizeof line, &last) != 0 &&
         strstr(line, "a step of it failed, the queue is lost") != NULL,
         "handed = FAILED must say a step failed: \"%s\"", line);

   CHECK(strcmp(vk_wddm_video_handed_name(VK_WDDM_VIDEO_HANDED_COUNT), "?") == 0,
         "a handed past the enum must read \"?\", got \"%s\"",
         vk_wddm_video_handed_name(VK_WDDM_VIDEO_HANDED_COUNT));

   /* 没有等待与信号（一笔只有命令缓冲的提交）：两个计数按 0 印，两个句柄与两个值都按
    * 0 印 */
   last.wait_count = 0;
   last.signal_count = 0;
   last.wait_handle = 0;
   last.signal_handle = 0;
   last.wait_value = 0;
   last.signal_value = 0;
   last.handed = VK_WDDM_VIDEO_HANDED_YES;
   CHECK(vk_wddm_wait_submit_text(line, sizeof line, &last) != 0 &&
         strstr(line, "waits 0 value(s) (first: object 0x0 >= 0) and signals 0 "
                      "value(s) (first: object 0x0 = 0)") != NULL,
         "a submission without timeline objects must print 0/0x0: \"%s\"",
         line);

   /* 还没有提交过（段号为 0）：一行都不写（卡在设备初始化上的等待不该出现这一行） */
   last.segment = 0;
   CHECK(vk_wddm_wait_submit_text(line, sizeof line, &last) == 0,
         "a process that never submitted must not write the line");
   CHECK(vk_wddm_wait_submit_text(line, sizeof line, NULL) == 0,
         "a NULL snapshot must not write the line");

   /* 缓冲区放不下：回 0，不写半个句子 */
   last.segment = 7;
   CHECK(vk_wddm_wait_submit_text(line, 16, &last) == 0,
         "a buffer that is too small must report 0 bytes");
}

int
main(void)
{
   fake_device_init();
   test_sdk_constants();
   test_parity_table();
   test_tdr_value();
   test_effective_value();
   test_sequence();
   test_gpu_signal();
   test_vmbus_deferred_visibility();
   test_import_resets_min_value();
   test_gpu_signal_many();
   test_fence_of();
   test_timeline_init_paths();
   test_move_ownership();
   test_export_handle_copies();
   test_export_params();
   test_import_tdr_reject();
   test_import_rejects_keep_payload();
   test_type_selection();
   test_fence_init_paths();
   test_probe_vk_fence();
   test_wait_lost_slice();
   test_wait_report_due();
   test_wait_report_text();
   test_wait_submit_text();
   test_runtime_reasons();
   test_entrypoints();
   panvk_wddm_sync_glue_destroy(glue);

   if (failures) {
      printf("vk_wddm_sync_fence: %d check(s) failed\n", failures);
      return 1;
   }

   printf("vk_wddm_sync_fence: all checks passed\n");
   return 0;
}
