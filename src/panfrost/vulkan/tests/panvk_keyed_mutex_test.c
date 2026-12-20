/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VK_KHR_win32_keyed_mutex 提交包装的主机单测。
 *
 * 假原语表记录每次调用（取得、释放、GPU 等、GPU 信号、提交）及其参数，核对
 * 次序：
 *   CPU 取得 -> GPU 等 -> 提交 -> GPU 信号 -> CPU 释放。
 * 另核对一次调用全成或全不成（先取得全部键再提交，任何一把取得失败一项都
 * 不提交）、已提交一段之后失败回设备丢失、跨队列释放先等取得队列的提交点、
 * 同一次调用里按同一键释放再取得合成继续持有、取得的返回状态归类，以及取得
 * 失败（含互斥已被遗弃）与提交失败、信号失败的收尾，跨提交保留的持有状态，
 * 核对类的拒绝（不调任何原语）与按项切段。另按开发板的次序在同一个模拟设备
 * 上连续运行持有方退出、全成或全不成、取得超时三段，核对遗弃按取得失败处理、
 * 释放回遗弃状态时按已释放处理、设备不丢失。
 *
 * 数值取开发板实测：句柄 0x40003780 / 0x400037c0、取得的 FenceValue 1、键 1 与
 * 2、超时 5000 ms（vkinterop 的 keyed_mutex_nt 与 km facts）；NT 句柄打开的
 * hKeyedMutex=0xc0001440、hSyncObject=0x80002f40，取得键 0 交回 FenceValue=1。
 * 不建设备，不调内核。
 */
// 文档：VK-DEV-W32X

#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <io.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <vulkan/vulkan_core.h>
#include <vulkan/vulkan_win32.h>

#include "vk_common_entrypoints.h"
#include "vk_queue.h"

#include "util/simple_mtx.h"

#include "kmod/pan_wddm_fence.h"
#include "kmod/pan_wddm_keyed_mutex_status.h"
#include "kmod/pan_wddm_xport.h"

#include "panvk_device_memory.h"
#include "panvk_keyed_mutex.h"
#include "vk_wddm_sync.h"

/* 开发板实测：keyed_mutex_nt / km_fact2 一行 */
#define BOARD_H_KEYED_MUTEX 0x40003780u
#define BOARD_H_SYNC_OBJECT 0x400037c0u
#define BOARD_FENCE_VALUE   1ull
#define BOARD_HCONTEXT      0x40002E00ull

/* 开发板实测：NT 句柄打开 D3D11 带键控互斥的纹理，取得键 0 交回 FenceValue=1 */
#define BOARD_NT_H_KEYED_MUTEX 0xc0001440u
#define BOARD_NT_H_SYNC_OBJECT 0x80002f40u

/* 第二个队列的组号（跨队列用例） */
#define OTHER_HCONTEXT      0x40003000ull

/* 两个队列的内部时间线：单测只比较指针，不解引用 */
#define QUEUE0_SYNC ((struct vk_sync *)(uintptr_t)0x7100)
#define QUEUE1_SYNC ((struct vk_sync *)(uintptr_t)0x7200)

#define MEM_A ((VkDeviceMemory)(uintptr_t)0x1000)
#define MEM_B ((VkDeviceMemory)(uintptr_t)0x2000)
#define MEM_C ((VkDeviceMemory)(uintptr_t)0x3000)
#define SUBMIT_FENCE ((VkFence)(uintptr_t)0x55)

#define CHECK(cond, ...)                                                       \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s", __LINE__, #cond);                    \
         fprintf(stderr, " " __VA_ARGS__);                                   \
         fprintf(stderr, "\n");                                             \
         (*fails)++;                                                         \
      }                                                                      \
   } while (0)

enum fake_call_kind {
   CALL_ACQUIRE = 0,
   CALL_RELEASE,
   CALL_WAIT_LEGACY,
   CALL_SIGNAL_LEGACY,
   CALL_SUBMIT,
   CALL_MARK_QUEUE,
   CALL_WAIT_QUEUE,
};

struct fake_call {
   enum fake_call_kind kind;
   uint32_t h;
   uint64_t key;
   uint32_t timeout;
   uint64_t fence;
   uint64_t value;
   uint32_t first;
   uint32_t count;
   VkFence submit_fence;
   /* 提交调用收到的第一批的 pNext 与它的 sType（v1 转换用例核对键控互斥
    * 结构被带进 VkSubmitInfo2；sType 当场读，指针在转换函数的栈上、返回后
    * 不可解引用） */
   const void *submit_pnext;
   VkStructureType submit_pnext_sType;
   /* 排在哪个上下文上（信号、提交点、跨队列等待）与跨队列等待的时间线 */
   uint64_t hcontext;
   struct vk_sync *sync;
   /* 释放调用时 A 的持有状态（核对先清状态、再调内核释放） */
   bool a_held;
};

struct fake_mem {
   VkDeviceMemory handle;
   uint32_t handle_type;
   struct panvk_ext_mem_win32_import import;
   struct panvk_keyed_mutex_state state;
};

static struct fake_mem fake_a = { .handle = MEM_A };
static struct fake_mem fake_b = { .handle = MEM_B };
static struct fake_mem fake_c = { .handle = MEM_C };

static struct {
   struct fake_call calls[64];
   unsigned call_count;

   /* 取得的返回码与交回的值，按取得的序号 */
   int acquire_ret[8];
   uint64_t acquire_value[8];
   unsigned acquire_calls;

   int release_ret;
   int wait_ret;
   int signal_ret;
   VkResult submit_ret;
   /* 按提交调用的序号给的返回码（不是 VK_SUCCESS 时优先于 submit_ret） */
   VkResult submit_ret_at[8];
   unsigned submit_calls;
   int mark_ret;
   int wait_queue_ret;
   bool hw_sch;
   /* 导入时没有打开键控互斥的原因（拒绝行按它写） */
   enum pan_wddm_keyed_mutex_skip skip;
   /* set_lost 的调用次数与最后一次的原因 */
   unsigned lost_calls;
   const char *lost_why;
} fake;

/* 日志抓取：mesa 的文件 logger 写 stderr（util/log.c），把 fd 2 换到临时文件 */
static FILE *cap_file;
static int cap_saved_fd = -1;
static char cap_buf[8192];

static void
cap_begin(void)
{
   fflush(stderr);
   cap_saved_fd = _dup(_fileno(stderr));
   cap_file = tmpfile();
   if (cap_file == NULL || cap_saved_fd < 0) {
      fprintf(stdout, "log capture setup failed\n");
      exit(1);
   }
   _dup2(_fileno(cap_file), _fileno(stderr));
}

static const char *
cap_end(void)
{
   size_t n;

   fflush(stderr);
   _dup2(cap_saved_fd, _fileno(stderr));
   _close(cap_saved_fd);
   cap_saved_fd = -1;

   fseek(cap_file, 0, SEEK_SET);
   n = fread(cap_buf, 1, sizeof(cap_buf) - 1, cap_file);
   cap_buf[n] = 0;
   fclose(cap_file);
   cap_file = NULL;
   return cap_buf;
}

static bool
cap_has(const char *s)
{
   return strstr(cap_buf, s) != NULL;
}

/* 抓到的日志里第一行含 s 的行末尾的累计次数（" count=<n>"）；没有时回 0 */
static unsigned
cap_count(const char *s)
{
   const char *line = strstr(cap_buf, s);

   if (line == NULL)
      return 0;
   const char *end = strchr(line, '\n');
   const char *c = strstr(line, " count=");
   if (c == NULL || (end != NULL && c > end))
      return 0;
   return (unsigned)strtoul(c + 7, NULL, 10);
}

/* ---- 假原语表 ------------------------------------------------------------ */

static struct fake_mem *
fake_find(VkDeviceMemory mem)
{
   if (mem == MEM_A)
      return &fake_a;
   if (mem == MEM_B)
      return &fake_b;
   if (mem == MEM_C)
      return &fake_c;
   return NULL;
}

static const struct panvk_ext_mem_win32_import *
fake_get_import(const struct panvk_keyed_mutex_ctx *ctx, VkDeviceMemory mem)
{
   (void)ctx;
   struct fake_mem *m = fake_find(mem);

   return m != NULL ? &m->import : NULL;
}

static struct panvk_keyed_mutex_state *
fake_get_state(const struct panvk_keyed_mutex_ctx *ctx, VkDeviceMemory mem)
{
   (void)ctx;
   struct fake_mem *m = fake_find(mem);

   return m != NULL ? &m->state : NULL;
}

static uint32_t
fake_get_handle_type(const struct panvk_keyed_mutex_ctx *ctx, VkDeviceMemory mem)
{
   (void)ctx;
   struct fake_mem *m = fake_find(mem);

   return m != NULL ? m->handle_type : 0;
}

static struct fake_call *
fake_record(enum fake_call_kind kind)
{
   struct fake_call *c = &fake.calls[fake.call_count++];

   *c = (struct fake_call){ .kind = kind };
   return c;
}

static int
fake_acquire(const struct panvk_keyed_mutex_ctx *ctx, uint32_t h_keyed_mutex,
             uint64_t key, uint32_t timeout_ms, uint64_t *out_fence)
{
   unsigned index = fake.acquire_calls++;
   struct fake_call *c = fake_record(CALL_ACQUIRE);
   int ret = index < 8 ? fake.acquire_ret[index] : 0;

   (void)ctx;
   c->h = h_keyed_mutex;
   c->key = key;
   c->timeout = timeout_ms;
   *out_fence = index < 8 ? fake.acquire_value[index] : 0;
   return ret;
}

static int
fake_release(const struct panvk_keyed_mutex_ctx *ctx, uint32_t h_keyed_mutex,
             uint64_t key, uint64_t fence)
{
   struct fake_call *c = fake_record(CALL_RELEASE);

   (void)ctx;
   c->h = h_keyed_mutex;
   c->key = key;
   c->fence = fence;
   simple_mtx_lock(&fake_a.state.lock);
   c->a_held = fake_a.state.held;
   simple_mtx_unlock(&fake_a.state.lock);
   return fake.release_ret;
}

static int
fake_wait_legacy(const struct panvk_keyed_mutex_ctx *ctx, uint32_t h_sync_object,
                 uint64_t value)
{
   struct fake_call *c = fake_record(CALL_WAIT_LEGACY);

   (void)ctx;
   c->h = h_sync_object;
   c->value = value;
   return fake.wait_ret;
}

static int
fake_signal_legacy(const struct panvk_keyed_mutex_ctx *ctx,
                   uint32_t h_sync_object, uint64_t value)
{
   struct fake_call *c = fake_record(CALL_SIGNAL_LEGACY);

   c->h = h_sync_object;
   c->value = value;
   c->hcontext = ctx->hcontext;
   return fake.signal_ret;
}

static int
fake_mark_queue(const struct panvk_keyed_mutex_ctx *ctx, uint64_t *out_point)
{
   struct fake_call *c = fake_record(CALL_MARK_QUEUE);

   c->hcontext = ctx->hcontext;
   c->sync = ctx->queue_sync;
   if (fake.mark_ret != 0)
      return fake.mark_ret;
   *out_point = ++*ctx->queue_point;
   c->value = *out_point;
   return 0;
}

static int
fake_wait_queue(const struct panvk_keyed_mutex_ctx *ctx, struct vk_sync *sync,
                uint64_t point)
{
   struct fake_call *c = fake_record(CALL_WAIT_QUEUE);

   c->hcontext = ctx->hcontext;
   c->sync = sync;
   c->value = point;
   return fake.wait_queue_ret;
}

static bool
fake_hw_sch_enabled(const struct panvk_keyed_mutex_ctx *ctx)
{
   (void)ctx;
   return fake.hw_sch;
}

static VkResult
fake_submit(const struct panvk_keyed_mutex_ctx *ctx, const VkSubmitInfo2 *submits,
            uint32_t first, uint32_t count, VkFence fence)
{
   struct fake_call *c = fake_record(CALL_SUBMIT);
   unsigned index = fake.submit_calls++;

   (void)ctx;
   c->first = first;
   c->count = count;
   c->submit_fence = fence;
   c->submit_pnext = submits != NULL && count > 0 ? submits[first].pNext : NULL;
   c->submit_pnext_sType =
      c->submit_pnext != NULL
         ? ((const VkBaseInStructure *)c->submit_pnext)->sType
         : (VkStructureType)0;
   if (index < 8 && fake.submit_ret_at[index] != VK_SUCCESS)
      return fake.submit_ret_at[index];
   return fake.submit_ret;
}

static enum pan_wddm_keyed_mutex_skip
fake_get_keyed_mutex_skip(const struct panvk_keyed_mutex_ctx *ctx,
                          VkDeviceMemory mem)
{
   (void)ctx;
   (void)mem;
   return fake.skip;
}

static void
fake_set_lost(const struct panvk_keyed_mutex_ctx *ctx, const char *why)
{
   (void)ctx;
   fake.lost_calls++;
   fake.lost_why = why;
}

/* ---- 生产路径链接所需的替代符号 ----------------------------------------- */

/* 生产原语表在单测里不调用；这些定义只为让 panvk_keyed_mutex.c 链接通过，
 * 调用即让用例失败 */
VKAPI_ATTR VkResult VKAPI_CALL
vk_common_QueueSubmit2(VkQueue queue, uint32_t submitCount,
                       const VkSubmitInfo2 *pSubmits, VkFence fence)
{
   fprintf(stderr, "FAIL: the production submit was called from the test\n");
   abort();
}

int
pan_wddm_kmod_keyed_mutex_acquire(struct pan_kmod_dev *dev,
                                  uint32_t h_keyed_mutex, uint64_t key,
                                  uint32_t timeout_ms, uint64_t *out_fence)
{
   fprintf(stderr, "FAIL: the production acquire was called from the test\n");
   abort();
}

int
pan_wddm_kmod_keyed_mutex_release(struct pan_kmod_dev *dev,
                                  uint32_t h_keyed_mutex, uint64_t key,
                                  uint64_t fence)
{
   fprintf(stderr, "FAIL: the production release was called from the test\n");
   abort();
}

int
pan_wddm_fence_wait_legacy_from_gpu(struct pan_kmod_dev *dev, uint64_t hcontext,
                                    uint32_t handle, uint64_t value)
{
   fprintf(stderr, "FAIL: the production wait was called from the test\n");
   abort();
}

int
pan_wddm_fence_signal_legacy_from_gpu(struct pan_kmod_dev *dev,
                                      uint64_t hcontext, uint32_t handle,
                                      uint64_t value)
{
   fprintf(stderr, "FAIL: the production signal was called from the test\n");
   abort();
}

bool
pan_wddm_fence_hw_sch_enabled(struct pan_kmod_dev *dev)
{
   return false;
}

uint32_t
pan_wddm_kmod_bo_keyed_mutex_skip(struct pan_kmod_dev *dev,
                                  const struct pan_kmod_bo *bo)
{
   fprintf(stderr, "FAIL: the production keyed mutex skip was called from the test\n");
   abort();
}

VkResult
_vk_queue_set_lost(struct vk_queue *queue, const char *file, int line,
                   const char *msg, ...)
{
   fprintf(stderr, "FAIL: the production set_lost was called from the test\n");
   abort();
}

VkResult
vk_wddm_sync_gpu_wait(D3DKMT_HANDLE hContext, uint32_t count,
                      struct vk_sync *const *syncs, const uint64_t *values)
{
   fprintf(stderr, "FAIL: the production queue wait was called from the test\n");
   abort();
}

VkResult
vk_wddm_sync_gpu_signal(D3DKMT_HANDLE hContext, struct vk_sync *sync,
                        uint64_t value)
{
   fprintf(stderr, "FAIL: the production queue signal was called from the test\n");
   abort();
}

/* ---- 用例辅助 ------------------------------------------------------------ */

static const struct panvk_keyed_mutex_ops fake_ops = {
   .get_import = fake_get_import,
   .get_state = fake_get_state,
   .get_handle_type = fake_get_handle_type,
   .acquire = fake_acquire,
   .release = fake_release,
   .wait_legacy = fake_wait_legacy,
   .signal_legacy = fake_signal_legacy,
   .mark_queue = fake_mark_queue,
   .wait_queue = fake_wait_queue,
   .hw_sch_enabled = fake_hw_sch_enabled,
   .submit = fake_submit,
   .get_keyed_mutex_skip = fake_get_keyed_mutex_skip,
   .set_lost = fake_set_lost,
};

static struct vk_queue fake_queue;
static uint64_t queue0_point;
static uint64_t queue1_point;

static void
fake_set_state(struct fake_mem *m, bool held, uint64_t fence)
{
   simple_mtx_lock(&m->state.lock);
   m->state.held = held;
   m->state.fence = fence;
   m->state.hcontext = held ? BOARD_HCONTEXT : 0;
   m->state.queue_sync = held ? QUEUE0_SYNC : NULL;
   m->state.queue_point = 0;
   simple_mtx_unlock(&m->state.lock);
}

static void
case_begin(void)
{
   memset(&fake, 0, sizeof(fake));
   fake.acquire_value[0] = BOARD_FENCE_VALUE;

   fake_set_state(&fake_a, false, 0);
   fake_set_state(&fake_b, false, 0);
   fake_set_state(&fake_c, false, 0);

   fake_a.import = (struct panvk_ext_mem_win32_import){
      .valid = true,
      .source = PANVK_EXT_MEM_WIN32_SOURCE_D3D_UMD,
      .h_keyed_mutex = BOARD_H_KEYED_MUTEX,
      .h_sync_object = BOARD_H_SYNC_OBJECT,
   };
   fake_a.handle_type = PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_BIT;

   fake_b.handle = MEM_B;
   fake_b.handle_type = fake_a.handle_type;
   fake_b.import = fake_a.import;

   fake_c.handle = MEM_C;
   fake_c.handle_type = fake_a.handle_type;
   fake_c.import = fake_a.import;

   fake_queue.submit.mode = VK_QUEUE_SUBMIT_MODE_IMMEDIATE;
   queue0_point = 0;
   queue1_point = 0;
}

/* 队列 0：开发板实测的组号 */
static struct panvk_keyed_mutex_ctx
make_ctx(void)
{
   return (struct panvk_keyed_mutex_ctx){
      .kmod_dev = NULL,
      .queue = &fake_queue,
      .hcontext = BOARD_HCONTEXT,
      .queue_sync = QUEUE0_SYNC,
      .queue_point = &queue0_point,
   };
}

/* 队列 1：同一设备的另一个队列 */
static struct panvk_keyed_mutex_ctx
make_ctx1(void)
{
   return (struct panvk_keyed_mutex_ctx){
      .kmod_dev = NULL,
      .queue = &fake_queue,
      .hcontext = OTHER_HCONTEXT,
      .queue_sync = QUEUE1_SYNC,
      .queue_point = &queue1_point,
   };
}

static int
count_of(enum fake_call_kind kind)
{
   int n = 0;

   for (unsigned i = 0; i < fake.call_count; i++) {
      if (fake.calls[i].kind == kind)
         n++;
   }
   return n;
}

static struct fake_call *
call_at(unsigned index)
{
   return index < fake.call_count ? &fake.calls[index] : NULL;
}

static bool
held(VkDeviceMemory mem)
{
   struct fake_mem *m = fake_find(mem);
   bool h = false;

   if (m == NULL)
      return false;

   simple_mtx_lock(&m->state.lock);
   h = m->state.held;
   simple_mtx_unlock(&m->state.lock);
   return h;
}

static uint64_t
held_fence(VkDeviceMemory mem)
{
   struct fake_mem *m = fake_find(mem);
   uint64_t value = 0;

   simple_mtx_lock(&m->state.lock);
   value = m->state.fence;
   simple_mtx_unlock(&m->state.lock);
   return value;
}

static int
submit_count_of_tests(void)
{
   int n = 0;

   for (unsigned i = 0; i < fake.call_count; i++) {
      if (fake.calls[i].kind == CALL_SUBMIT)
         n++;
   }
   return n;
}

/* ---- 用例 ---------------------------------------------------------------- */

static void
test_one_acquire_one_release(unsigned *fails)
{
   case_begin();

   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkSubmitInfo2 submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
      .pNext = &info,
   };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 1, &submit, SUBMIT_FENCE, &fake_ops);

   CHECK(result == VK_SUCCESS, "result=%d", (int)result);
   CHECK(fake.call_count == 5, "calls=%u", fake.call_count);

   struct fake_call *c = call_at(0);
   CHECK(c && c->kind == CALL_ACQUIRE, "call 0 is not acquire");
   CHECK(c && c->h == BOARD_H_KEYED_MUTEX && c->key == 1 && c->timeout == 5000,
         "acquire args h=0x%x key=0x%" PRIx64 " timeout=%u", c ? c->h : 0,
         c ? c->key : 0, c ? c->timeout : 0);
   c = call_at(1);
   CHECK(c && c->kind == CALL_WAIT_LEGACY && c->h == BOARD_H_SYNC_OBJECT &&
            c->value == BOARD_FENCE_VALUE,
         "wait args h=0x%x value=%" PRIu64, c ? c->h : 0, c ? c->value : 0);
   c = call_at(2);
   CHECK(c && c->kind == CALL_SUBMIT && c->first == 0 && c->count == 1 &&
            c->submit_fence == SUBMIT_FENCE,
         "submit first=%u count=%u fence=%p", c ? c->first : 0, c ? c->count : 0,
         c ? (void *)c->submit_fence : NULL);
   c = call_at(3);
   CHECK(c && c->kind == CALL_SIGNAL_LEGACY && c->h == BOARD_H_SYNC_OBJECT &&
            c->value == BOARD_FENCE_VALUE + 1,
         "signal args h=0x%x value=%" PRIu64, c ? c->h : 0, c ? c->value : 0);
   c = call_at(4);
   CHECK(c && c->kind == CALL_RELEASE && c->h == BOARD_H_KEYED_MUTEX &&
            c->key == 2 && c->fence == BOARD_FENCE_VALUE + 1,
         "release args h=0x%x key=0x%" PRIx64 " fence=%" PRIu64,
         c ? c->h : 0, c ? c->key : 0, c ? c->fence : 0);

   CHECK(!held(MEM_A), "A is still held");
}

static void
test_two_acquire_two_release(unsigned *fails)
{
   case_begin();
   fake.acquire_value[0] = 1;
   fake.acquire_value[1] = 3;

   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 2,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A, MEM_B },
      .pAcquireKeys = (const uint64_t[]){ 1, 5 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000, 5000 },
      .releaseCount = 2,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A, MEM_B },
      .pReleaseKeys = (const uint64_t[]){ 2, 6 },
   };
   VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .pNext = &info };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);

   CHECK(result == VK_SUCCESS, "result=%d", (int)result);
   CHECK(fake.call_count == 9, "calls=%u", fake.call_count);

   CHECK(call_at(0)->kind == CALL_ACQUIRE && call_at(0)->h == BOARD_H_KEYED_MUTEX,
         "acquire A");
   CHECK(call_at(1)->kind == CALL_ACQUIRE && call_at(1)->key == 5, "acquire B");
   CHECK(call_at(2)->kind == CALL_WAIT_LEGACY && call_at(2)->value == 1,
         "wait A");
   CHECK(call_at(3)->kind == CALL_WAIT_LEGACY && call_at(3)->value == 3,
         "wait B");
   CHECK(call_at(4)->kind == CALL_SUBMIT, "submit");
   CHECK(call_at(5)->kind == CALL_SIGNAL_LEGACY && call_at(5)->value == 2,
         "signal A");
   CHECK(call_at(6)->kind == CALL_RELEASE && call_at(6)->key == 2 &&
            call_at(6)->fence == 2, "release A");
   CHECK(call_at(7)->kind == CALL_SIGNAL_LEGACY && call_at(7)->value == 4,
         "signal B");
   CHECK(call_at(8)->kind == CALL_RELEASE && call_at(8)->key == 6 &&
            call_at(8)->fence == 4, "release B");
}

static void
test_second_acquire_timeout(unsigned *fails)
{
   case_begin();
   fake.acquire_ret[0] = 0;
   fake.acquire_ret[1] = -ETIMEDOUT;
   fake.acquire_value[0] = 1;

   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 2,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A, MEM_B },
      .pAcquireKeys = (const uint64_t[]){ 1, 5 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000, 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .pNext = &info };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();

   cap_begin();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);
   cap_end();

   /* 取得超时返回 VK_ERROR_UNKNOWN：VK_TIMEOUT 不是 vkQueueSubmit 的返回码 */
   CHECK(result == VK_ERROR_UNKNOWN, "result=%d", (int)result);
   CHECK(fake.call_count == 3, "calls=%u", fake.call_count);
   CHECK(call_at(0)->kind == CALL_ACQUIRE, "acquire A");
   CHECK(call_at(1)->kind == CALL_ACQUIRE && call_at(1)->key == 5,
         "acquire B");
   CHECK(call_at(2)->kind == CALL_RELEASE && call_at(2)->h == BOARD_H_KEYED_MUTEX &&
            call_at(2)->key == 1 && call_at(2)->fence == 1,
         "A released with its original key and value");
   CHECK(submit_count_of_tests() == 0, "the batch must not be submitted");
   CHECK(!held(MEM_A), "A is still held");
   CHECK(cap_has("keyed mutex acquire timed out on memory 0x2000"),
         "reason line object");
   CHECK(cap_has("key=0x5 timeout=5000 ms"), "reason line key and timeout");
}

static void
test_device_removed(unsigned *fails)
{
   case_begin();
   fake.acquire_ret[0] = -ENODEV;

   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
   };
   VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .pNext = &info };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();

   cap_begin();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);
   cap_end();

   CHECK(result == VK_ERROR_DEVICE_LOST, "result=%d", (int)result);
   CHECK(fake.call_count == 1, "calls=%u", fake.call_count);
   CHECK(submit_count_of_tests() == 0, "the batch must not be submitted");
   CHECK(cap_has("acquire failed on memory 0x1000: key=0x1 timeout=5000 ms "
                 "ret=-19"), "reason line object, key, timeout and ret");
}

static void
test_cross_submit(unsigned *fails)
{
   case_begin();

   /* 提交 1：只取不放 */
   VkWin32KeyedMutexAcquireReleaseInfoKHR acquire = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
   };
   VkSubmitInfo2 submit1 = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                             .pNext = &acquire };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 1, &submit1, VK_NULL_HANDLE, &fake_ops);

   CHECK(result == VK_SUCCESS, "submit 1 result=%d", (int)result);
   CHECK(fake.call_count == 4, "submit 1 calls=%u", fake.call_count);
   /* A 在调用结束时仍持有：提交之后在本队列上记一个提交点 */
   CHECK(call_at(3)->kind == CALL_MARK_QUEUE &&
            call_at(3)->hcontext == BOARD_HCONTEXT && call_at(3)->value == 1,
         "submit 1 records a submit point on queue 0");
   CHECK(held(MEM_A) && held_fence(MEM_A) == 1, "A is held after submit 1");
   CHECK(fake_a.state.hcontext == BOARD_HCONTEXT &&
            fake_a.state.queue_sync == QUEUE0_SYNC &&
            fake_a.state.queue_point == 1,
         "the hold records queue 0 and point 1");

   /* 提交 2：只放不取 */
   VkWin32KeyedMutexAcquireReleaseInfoKHR release = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkSubmitInfo2 submit2 = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                             .pNext = &release };
   fake.call_count = 0;
   result = panvk_keyed_mutex_submit2(&ctx, 1, &submit2, VK_NULL_HANDLE, &fake_ops);

   CHECK(result == VK_SUCCESS, "submit 2 result=%d", (int)result);
   CHECK(fake.call_count == 3, "submit 2 calls=%u", fake.call_count);
   CHECK(count_of(CALL_WAIT_QUEUE) == 0,
         "a release on the acquiring queue does not wait for a queue");
   CHECK(call_at(0)->kind == CALL_SUBMIT, "submit first");
   CHECK(call_at(1)->kind == CALL_SIGNAL_LEGACY && call_at(1)->value == 2,
         "signal to 2");
   CHECK(call_at(2)->kind == CALL_RELEASE && call_at(2)->key == 2 &&
            call_at(2)->fence == 2, "release to 2");
   CHECK(!held(MEM_A), "A is released");

   /* 提交 3：再放 A，被拒 */
   fake.call_count = 0;
   cap_begin();
   result = panvk_keyed_mutex_submit2(&ctx, 1, &submit2, VK_NULL_HANDLE, &fake_ops);
   cap_end();

   CHECK(result == VK_ERROR_UNKNOWN, "submit 3 result=%d", (int)result);
   CHECK(fake.call_count == 0, "no primitive may be called, calls=%u",
         fake.call_count);
   CHECK(cap_has("is not held"), "reason line not held");
}

static void
test_already_held(unsigned *fails)
{
   case_begin();

   VkWin32KeyedMutexAcquireReleaseInfoKHR acquire = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
   };
   VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .pNext = &acquire };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);

   CHECK(result == VK_SUCCESS, "first acquire result=%d", (int)result);
   CHECK(held(MEM_A), "A is held");

   fake.call_count = 0;
   cap_begin();
   result = panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);
   cap_end();

   CHECK(result == VK_ERROR_UNKNOWN, "second acquire result=%d", (int)result);
   CHECK(fake.call_count == 0, "no primitive may be called, calls=%u",
         fake.call_count);
   CHECK(cap_has("is already held"), "reason line already held");
}

static void
test_check_rejections(unsigned *fails)
{
   struct panvk_keyed_mutex_ctx ctx = make_ctx();

   /* 不是导入的内存 */
   case_begin();
   fake_a.import.valid = false;
   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
   };
   VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .pNext = &info };
   cap_begin();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);
   cap_end();
   CHECK(result == VK_ERROR_UNKNOWN, "not an import: result=%d", (int)result);
   CHECK(fake.call_count == 0, "not an import: calls=%u", fake.call_count);
   CHECK(cap_has("is not a Win32 import"), "not an import: reason line");

   /* 来源是 D3D12 建的资源 */
   case_begin();
   fake_a.import.source = PANVK_EXT_MEM_WIN32_SOURCE_D3D12_RESOURCE;
   cap_begin();
   result = panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);
   cap_end();
   CHECK(result == VK_ERROR_UNKNOWN, "D3D12 source: result=%d", (int)result);
   CHECK(fake.call_count == 0, "D3D12 source: calls=%u", fake.call_count);
   CHECK(cap_has("is not a D3D11 texture import"), "D3D12 source: reason line");

   /* KMT 导入：两个句柄都是 0 */
   case_begin();
   fake_a.import.h_keyed_mutex = 0;
   fake_a.import.h_sync_object = 0;
   fake_a.handle_type = PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT;
   cap_begin();
   result = panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);
   cap_end();
   CHECK(result == VK_ERROR_UNKNOWN, "KMT: result=%d", (int)result);
   CHECK(fake.call_count == 0, "KMT: calls=%u", fake.call_count);
   CHECK(cap_has("memory 0x1000 in pAcquireSyncs has no keyed mutex handle: "
                 "the shared resource was not created with a keyed mutex"),
         "KMT: reason line");
   CHECK(cap_has("handleType 0x10"), "KMT: handle type");

   /* KMT 导入、资源带键控互斥而系统运行时版本不在表内（kmod 记下原因）：
    * 拒绝行写这个原因，不写"不带键控互斥" */
   case_begin();
   fake_a.import.h_keyed_mutex = 0;
   fake_a.import.h_sync_object = 0;
   fake_a.handle_type = PANVK_EXT_MEM_WIN32_D3D11_TEXTURE_KMT_BIT;
   fake.skip = PAN_WDDM_KM_SKIP_RUNTIME_UNVERIFIED;
   cap_begin();
   result = panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);
   cap_end();
   CHECK(result == VK_ERROR_UNKNOWN, "KMT unverified: result=%d", (int)result);
   CHECK(fake.call_count == 0, "KMT unverified: calls=%u", fake.call_count);
   CHECK(cap_has("the import did not open it because the version of the "
                 "system D3D12 runtime is not in the verified table"),
         "KMT unverified: reason line");
   CHECK(!cap_has("was not created with a keyed mutex"),
         "KMT unverified: no wrong reason");

   /* 运行时私有数据的块不合格 */
   case_begin();
   fake_a.import.h_keyed_mutex = 0;
   fake_a.import.h_sync_object = 0;
   fake.skip = PAN_WDDM_KM_SKIP_MALFORMED;
   cap_begin();
   result = panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);
   cap_end();
   CHECK(result == VK_ERROR_UNKNOWN, "KMT malformed: result=%d", (int)result);
   CHECK(cap_has("runtime private data that carries its handles is "
                 "malformed"), "KMT malformed: reason line");

   /* 同一对象在 pAcquireSyncs 中出现两次 */
   case_begin();
   VkWin32KeyedMutexAcquireReleaseInfoKHR dup = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 2,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A, MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1, 3 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000, 5000 },
   };
   VkSubmitInfo2 dup_submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                                .pNext = &dup };
   cap_begin();
   result = panvk_keyed_mutex_submit2(&ctx, 1, &dup_submit, VK_NULL_HANDLE,
                                     &fake_ops);
   cap_end();
   CHECK(result == VK_ERROR_UNKNOWN, "duplicate: result=%d", (int)result);
   CHECK(fake.call_count == 0, "duplicate: calls=%u", fake.call_count);
   CHECK(cap_has("appears twice in pAcquireSyncs"), "duplicate: reason line");

   /* acquireCount 非 0 而 pAcquireKeys 为空 */
   case_begin();
   VkWin32KeyedMutexAcquireReleaseInfoKHR bad = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = NULL,
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
   };
   VkSubmitInfo2 bad_submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                                .pNext = &bad };
   cap_begin();
   result = panvk_keyed_mutex_submit2(&ctx, 1, &bad_submit, VK_NULL_HANDLE,
                                     &fake_ops);
   cap_end();
   CHECK(result == VK_ERROR_UNKNOWN, "NULL keys: result=%d", (int)result);
   CHECK(fake.call_count == 0, "NULL keys: calls=%u", fake.call_count);
   CHECK(cap_has("pAcquireKeys"), "NULL keys: reason line field");
   CHECK(cap_has("acquireCount=1"), "NULL keys: reason line count");
}

static void
test_timeout_values_forwarded(unsigned *fails)
{
   struct panvk_keyed_mutex_ctx ctx = make_ctx();

   /* UINT32_MAX 原样交给 kmod（kmod 换成无限）；0 交 0 */
   for (unsigned i = 0; i < 2; i++) {
      case_begin();
      uint32_t timeout = i == 0 ? UINT32_MAX : 0;
      VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
         .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
         .acquireCount = 1,
         .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
         .pAcquireKeys = (const uint64_t[]){ 1 },
         .pAcquireTimeouts = &timeout,
         .releaseCount = 1,
         .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
         .pReleaseKeys = (const uint64_t[]){ 2 },
      };
      VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                               .pNext = &info };
      VkResult result = panvk_keyed_mutex_submit2(&ctx, 1, &submit,
                                                  VK_NULL_HANDLE, &fake_ops);

      CHECK(result == VK_SUCCESS, "timeout %u: result=%d", timeout, (int)result);
      CHECK(call_at(0)->timeout == timeout, "timeout %u forwarded as %u", timeout,
            call_at(0)->timeout);
   }
}

static void
test_hw_sch_rejected(unsigned *fails)
{
   case_begin();
   fake.hw_sch = true;

   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
   };
   VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .pNext = &info };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();

   cap_begin();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);
   cap_end();

   CHECK(result == VK_ERROR_UNKNOWN, "result=%d", (int)result);
   CHECK(fake.call_count == 0, "no acquire may be called, calls=%u",
         fake.call_count);
   CHECK(cap_has("legacy fence"), "reason line legacy fence");
   CHECK(cap_has("hardware queues"), "reason line hardware queues");
}

static void
test_submit_failure(unsigned *fails)
{
   case_begin();
   fake.submit_ret = VK_ERROR_OUT_OF_DEVICE_MEMORY;

   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .pNext = &info };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);

   CHECK(result == VK_ERROR_OUT_OF_DEVICE_MEMORY, "result=%d", (int)result);
   CHECK(fake.call_count == 5, "calls=%u", fake.call_count);
   CHECK(call_at(0)->kind == CALL_ACQUIRE, "acquire");
   CHECK(call_at(1)->kind == CALL_WAIT_LEGACY, "wait");
   CHECK(call_at(2)->kind == CALL_SUBMIT, "submit");
   CHECK(call_at(3)->kind == CALL_SIGNAL_LEGACY &&
            call_at(3)->value == BOARD_FENCE_VALUE + 1,
         "signal to F + 1");
   CHECK(call_at(4)->kind == CALL_RELEASE && call_at(4)->key == 1 &&
            call_at(4)->fence == BOARD_FENCE_VALUE + 1,
         "release with the acquired key to F + 1");
   CHECK(!held(MEM_A), "A is released");
}

static void
test_signal_failure(unsigned *fails)
{
   case_begin();
   fake.signal_ret = -1;

   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .pNext = &info };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);

   CHECK(result == VK_ERROR_DEVICE_LOST, "result=%d", (int)result);
   CHECK(fake.call_count == 5, "calls=%u", fake.call_count);
   CHECK(call_at(3)->kind == CALL_SIGNAL_LEGACY, "signal");
   CHECK(call_at(4)->kind == CALL_RELEASE && call_at(4)->key == 2 &&
            call_at(4)->fence == BOARD_FENCE_VALUE,
         "release with the acquired value");
   CHECK(!held(MEM_A), "A is released");
}

static void
test_no_info(unsigned *fails)
{
   case_begin();

   VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2 };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 1, &submit, SUBMIT_FENCE, &fake_ops);

   CHECK(result == VK_SUCCESS, "result=%d", (int)result);
   CHECK(fake.call_count == 1, "calls=%u", fake.call_count);
   CHECK(call_at(0)->kind == CALL_SUBMIT && call_at(0)->first == 0 &&
         call_at(0)->count == 1 && call_at(0)->submit_fence == SUBMIT_FENCE,
         "the whole batch is submitted once");
}

static void
test_split(unsigned *fails)
{
   case_begin();
   fake.acquire_value[0] = 1;

   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkSubmitInfo2 submits[3] = {
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2 },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &info },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2 },
   };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 3, submits, SUBMIT_FENCE, &fake_ops);

   CHECK(result == VK_SUCCESS, "result=%d", (int)result);
   CHECK(submit_count_of_tests() == 3, "submits=%d", submit_count_of_tests());

   /* 先取得，再提交第 1 项、中间项、第 3 项各一次；fence 只在最后一次 */
   CHECK(call_at(0)->kind == CALL_ACQUIRE, "acquire before any submit");
   CHECK(call_at(1)->kind == CALL_SUBMIT && call_at(1)->first == 0 &&
         call_at(1)->count == 1 && call_at(1)->submit_fence == VK_NULL_HANDLE,
         "first segment");
   CHECK(call_at(2)->kind == CALL_WAIT_LEGACY, "wait after the first segment");
   CHECK(call_at(3)->kind == CALL_SUBMIT && call_at(3)->first == 1 &&
         call_at(3)->count == 1 && call_at(3)->submit_fence == VK_NULL_HANDLE,
         "middle item");
   CHECK(call_at(6)->kind == CALL_SUBMIT && call_at(6)->first == 2 &&
         call_at(6)->count == 1 && call_at(6)->submit_fence == SUBMIT_FENCE,
         "last segment carries the fence");
}

static void
test_wait_failure(unsigned *fails)
{
   case_begin();
   fake.wait_ret = -1;

   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .pNext = &info };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();

   cap_begin();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);
   cap_end();

   /* 还没有提交任何一段时等待失败：-1 返回 VK_ERROR_UNKNOWN；已取得的按原键、
    * 原值释放；本批不提交 */
   CHECK(result == VK_ERROR_UNKNOWN, "result=%d", (int)result);
   CHECK(fake.call_count == 3, "calls=%u", fake.call_count);
   CHECK(call_at(0)->kind == CALL_ACQUIRE, "acquire");
   CHECK(call_at(1)->kind == CALL_WAIT_LEGACY &&
            call_at(1)->h == BOARD_H_SYNC_OBJECT, "wait");
   CHECK(call_at(2)->kind == CALL_RELEASE && call_at(2)->h == BOARD_H_KEYED_MUTEX &&
            call_at(2)->key == 1 && call_at(2)->fence == BOARD_FENCE_VALUE,
         "release with the original key and value");
   CHECK(submit_count_of_tests() == 0, "the batch must not be submitted");
   CHECK(!held(MEM_A), "A is released");
   CHECK(cap_has("GPU wait failed"), "reason line");
}

static void
test_v1_submit(unsigned *fails)
{
   case_begin();

   /* v1 入口：VkSubmitInfo 的 pNext 上挂键控互斥结构，转换必须把它带到
    * VkSubmitInfo2，否则 submit2 看不到结构、不会取得 */
   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkSubmitInfo submit = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
      .pNext = &info,
   };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();
   VkResult result =
      panvk_keyed_mutex_submit_v1(&ctx, 1, &submit, SUBMIT_FENCE, &fake_ops);

   CHECK(result == VK_SUCCESS, "result=%d", (int)result);
   CHECK(fake.call_count == 5, "calls=%u", fake.call_count);
   CHECK(call_at(0)->kind == CALL_ACQUIRE, "acquire");
   CHECK(call_at(1)->kind == CALL_WAIT_LEGACY, "wait");
   CHECK(call_at(2)->kind == CALL_SUBMIT && call_at(2)->first == 0 &&
            call_at(2)->count == 1 && call_at(2)->submit_fence == SUBMIT_FENCE,
         "submit");
   CHECK(call_at(3)->kind == CALL_SIGNAL_LEGACY &&
            call_at(3)->value == BOARD_FENCE_VALUE + 1, "signal");
   CHECK(call_at(4)->kind == CALL_RELEASE && call_at(4)->key == 2 &&
            call_at(4)->fence == BOARD_FENCE_VALUE + 1, "release");
   CHECK(call_at(2)->submit_pnext != NULL,
         "the converted VkSubmitInfo2 carries no pNext");
   CHECK(call_at(2)->submit_pnext_sType ==
            VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
         "the converted VkSubmitInfo2 pNext is not the keyed mutex info");
   CHECK(!held(MEM_A), "A is released");
}

/* 三项提交：第 1 项不带结构，第 2 项带结构、第二把锁取得超时，第 3 项不带
 * 结构。一项都不交给提交，第二项此前取得的键按原键、原值释放 */
static void
test_all_or_nothing_timeout(unsigned *fails)
{
   case_begin();
   fake.acquire_ret[1] = -ETIMEDOUT;
   fake.acquire_value[0] = 7;

   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 2,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A, MEM_B },
      .pAcquireKeys = (const uint64_t[]){ 1, 5 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000, 100 },
      .releaseCount = 2,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A, MEM_B },
      .pReleaseKeys = (const uint64_t[]){ 2, 6 },
   };
   VkSubmitInfo2 submits[3] = {
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2 },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &info },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2 },
   };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();

   cap_begin();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 3, submits, SUBMIT_FENCE, &fake_ops);
   cap_end();

   CHECK(result == VK_ERROR_UNKNOWN, "result=%d", (int)result);
   CHECK(submit_count_of_tests() == 0, "submits=%d", submit_count_of_tests());
   CHECK(fake.call_count == 3, "calls=%u", fake.call_count);
   CHECK(call_at(2)->kind == CALL_RELEASE && call_at(2)->key == 1 &&
            call_at(2)->fence == 7,
         "A released with its original key and value");
   CHECK(!held(MEM_A) && !held(MEM_B), "nothing is held");
   /* 超时的原因行在 test_second_acquire_timeout 里核：同一原因只写第一次 */
}

/* 两项都带结构，第 2 项的第二把锁取得失败：第 1 项的锁也释放，不提交 */
static void
test_all_or_nothing_second_item(unsigned *fails)
{
   case_begin();
   fake.acquire_value[0] = 1;
   fake.acquire_value[1] = 3;
   fake.acquire_ret[2] = -1;

   VkWin32KeyedMutexAcquireReleaseInfoKHR first = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkWin32KeyedMutexAcquireReleaseInfoKHR second = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 2,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_B, MEM_C },
      .pAcquireKeys = (const uint64_t[]){ 3, 4 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000, 5000 },
   };
   VkSubmitInfo2 submits[2] = {
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &first },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &second },
   };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();

   cap_begin();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 2, submits, VK_NULL_HANDLE, &fake_ops);
   cap_end();

   CHECK(result == VK_ERROR_UNKNOWN, "result=%d", (int)result);
   CHECK(submit_count_of_tests() == 0, "submits=%d", submit_count_of_tests());
   CHECK(fake.call_count == 5, "calls=%u", fake.call_count);
   CHECK(call_at(3)->kind == CALL_RELEASE && call_at(3)->key == 3 &&
            call_at(3)->fence == 3, "B released first with key 3, value 3");
   CHECK(call_at(4)->kind == CALL_RELEASE && call_at(4)->key == 1 &&
            call_at(4)->fence == 1, "A released with key 1, value 1");
   CHECK(!held(MEM_A) && !held(MEM_B) && !held(MEM_C), "nothing is held");
   /* 取得失败的原因行第一次出现在 test_device_removed，之后只计数 */
}

/* 第 2 段提交失败：第 1 段已提交不能撤回，返回 VK_ERROR_DEVICE_LOST；第 2 项
 * 的锁按提交失败收尾释放 */
static void
test_second_segment_submit_failure(unsigned *fails)
{
   case_begin();
   fake.acquire_value[0] = 1;
   fake.acquire_value[1] = 3;
   fake.submit_ret_at[1] = VK_ERROR_OUT_OF_DEVICE_MEMORY;

   VkWin32KeyedMutexAcquireReleaseInfoKHR first = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkWin32KeyedMutexAcquireReleaseInfoKHR second = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_B },
      .pAcquireKeys = (const uint64_t[]){ 5 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_B },
      .pReleaseKeys = (const uint64_t[]){ 6 },
   };
   VkSubmitInfo2 submits[2] = {
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &first },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &second },
   };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();

   cap_begin();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 2, submits, SUBMIT_FENCE, &fake_ops);
   cap_end();

   CHECK(result == VK_ERROR_DEVICE_LOST, "result=%d", (int)result);
   CHECK(fake.call_count == 10, "calls=%u", fake.call_count);
   CHECK(call_at(0)->kind == CALL_ACQUIRE && call_at(1)->kind == CALL_ACQUIRE,
         "both keys are acquired before any submit");
   CHECK(call_at(3)->kind == CALL_SUBMIT && call_at(3)->first == 0,
         "segment 1 is submitted");
   CHECK(call_at(5)->kind == CALL_RELEASE && call_at(5)->key == 2 &&
            call_at(5)->fence == 2, "A released normally after segment 1");
   CHECK(call_at(7)->kind == CALL_SUBMIT && call_at(7)->first == 1 &&
            call_at(7)->submit_fence == SUBMIT_FENCE, "segment 2 is tried");
   CHECK(call_at(8)->kind == CALL_SIGNAL_LEGACY && call_at(8)->value == 4,
         "B signalled to F + 1 after the failed submit");
   CHECK(call_at(9)->kind == CALL_RELEASE && call_at(9)->key == 5 &&
            call_at(9)->fence == 4,
         "B released with its acquired key to F + 1");
   CHECK(!held(MEM_A) && !held(MEM_B), "nothing is held");
   CHECK(cap_has("after 1 segment(s) of this call were submitted"),
         "reason line segment count");
}

/* 取得在队列 0、释放在队列 1：释放前在队列 1 上排一次对队列 0 提交点的等待 */
static void
test_cross_queue_release(unsigned *fails)
{
   case_begin();

   VkWin32KeyedMutexAcquireReleaseInfoKHR acquire = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 0 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
   };
   VkWin32KeyedMutexAcquireReleaseInfoKHR release = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 1 },
   };
   VkSubmitInfo2 submit1 = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                             .pNext = &acquire };
   VkSubmitInfo2 submit2 = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                             .pNext = &release };
   struct panvk_keyed_mutex_ctx ctx0 = make_ctx();
   struct panvk_keyed_mutex_ctx ctx1 = make_ctx1();

   /* 开发板实测的句柄与取得值：键 0 交回 FenceValue=1 */
   fake_a.import.h_keyed_mutex = BOARD_NT_H_KEYED_MUTEX;
   fake_a.import.h_sync_object = BOARD_NT_H_SYNC_OBJECT;
   queue0_point = 4;

   VkResult result =
      panvk_keyed_mutex_submit2(&ctx0, 1, &submit1, VK_NULL_HANDLE, &fake_ops);
   CHECK(result == VK_SUCCESS, "acquire result=%d", (int)result);
   CHECK(call_at(3) && call_at(3)->kind == CALL_MARK_QUEUE &&
            call_at(3)->value == 5,
         "queue 0 signals its timeline to 5 after the acquiring submit");

   fake.call_count = 0;
   result =
      panvk_keyed_mutex_submit2(&ctx1, 1, &submit2, VK_NULL_HANDLE, &fake_ops);

   CHECK(result == VK_SUCCESS, "release result=%d", (int)result);
   CHECK(fake.call_count == 4, "calls=%u", fake.call_count);
   CHECK(call_at(0)->kind == CALL_SUBMIT, "submit first");
   CHECK(call_at(1)->kind == CALL_WAIT_QUEUE &&
            call_at(1)->hcontext == OTHER_HCONTEXT &&
            call_at(1)->sync == QUEUE0_SYNC && call_at(1)->value == 5,
         "queue 1 waits for queue 0 point 5 (ctx=0x%" PRIx64 " point=%" PRIu64
         ")", call_at(1) ? call_at(1)->hcontext : 0,
         call_at(1) ? call_at(1)->value : 0);
   CHECK(call_at(2)->kind == CALL_SIGNAL_LEGACY &&
            call_at(2)->hcontext == OTHER_HCONTEXT &&
            call_at(2)->h == BOARD_NT_H_SYNC_OBJECT && call_at(2)->value == 2,
         "signal on queue 1 to FenceValue + 1");
   CHECK(call_at(3)->kind == CALL_RELEASE &&
            call_at(3)->h == BOARD_NT_H_KEYED_MUTEX && call_at(3)->key == 1 &&
            call_at(3)->fence == 2, "release key 1 to 2");
   CHECK(!held(MEM_A), "A is released");
}

/* 同一次调用里前一项按键 1 释放、后一项按键 1 取得同一对象：合成继续持有，
 * 只调一次内核取得与一次释放；键不同时拒绝 */
static void
test_same_call_handoff(unsigned *fails)
{
   case_begin();

   VkWin32KeyedMutexAcquireReleaseInfoKHR first = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 0 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 1 },
   };
   VkWin32KeyedMutexAcquireReleaseInfoKHR second = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkSubmitInfo2 submits[2] = {
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &first },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &second },
   };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 2, submits, VK_NULL_HANDLE, &fake_ops);

   CHECK(result == VK_SUCCESS, "result=%d", (int)result);
   CHECK(fake.call_count == 6, "calls=%u", fake.call_count);
   CHECK(call_at(0)->kind == CALL_ACQUIRE && call_at(0)->key == 0,
         "one acquire with key 0");
   CHECK(call_at(1)->kind == CALL_WAIT_LEGACY, "wait");
   CHECK(call_at(2)->kind == CALL_SUBMIT && call_at(2)->first == 0, "submit 0");
   CHECK(call_at(3)->kind == CALL_SUBMIT && call_at(3)->first == 1, "submit 1");
   CHECK(call_at(4)->kind == CALL_SIGNAL_LEGACY &&
            call_at(4)->value == BOARD_FENCE_VALUE + 1, "signal once");
   CHECK(call_at(5)->kind == CALL_RELEASE && call_at(5)->key == 2 &&
            call_at(5)->fence == BOARD_FENCE_VALUE + 1,
         "one release with the last key");
   CHECK(!held(MEM_A), "A is released");

   CHECK(fake.lost_calls == 0, "no device loss");
}

/* 同一次调用里前一项按键 1 释放、后一项按键 5 取得同一对象（D3D 一侧在中间按
 * 键 1 取得、按键 5 释放）：调用在第 2 项之前切成两个阶段。第 1 阶段取得、
 * 提交、信号、释放做完之后，第 2 阶段才取得键 5；fence 只在最后一段 */
static void
test_same_call_key_chain(unsigned *fails)
{
   case_begin();
   fake.acquire_value[0] = 1;
   fake.acquire_value[1] = 3;

   VkWin32KeyedMutexAcquireReleaseInfoKHR first = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 0 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 1 },
   };
   VkWin32KeyedMutexAcquireReleaseInfoKHR second = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 5 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 6 },
   };
   VkSubmitInfo2 submits[3] = {
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &first },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2 },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &second },
   };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();

   cap_begin();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 3, submits, SUBMIT_FENCE, &fake_ops);
   cap_end();

   CHECK(result == VK_SUCCESS, "result=%d", (int)result);
   CHECK(fake.call_count == 11, "calls=%u", fake.call_count);
   CHECK(call_at(0)->kind == CALL_ACQUIRE && call_at(0)->key == 0,
         "phase 0 acquires key 0");
   CHECK(call_at(1)->kind == CALL_WAIT_LEGACY && call_at(1)->value == 1,
         "wait for 1");
   CHECK(call_at(2)->kind == CALL_SUBMIT && call_at(2)->first == 0 &&
            call_at(2)->submit_fence == VK_NULL_HANDLE, "submit 0");
   CHECK(call_at(3)->kind == CALL_SIGNAL_LEGACY && call_at(3)->value == 2,
         "signal to 2");
   CHECK(call_at(4)->kind == CALL_RELEASE && call_at(4)->key == 1 &&
            call_at(4)->fence == 2, "release key 1 before the next phase");
   CHECK(call_at(5)->kind == CALL_SUBMIT && call_at(5)->first == 1 &&
            call_at(5)->count == 1 && call_at(5)->submit_fence == VK_NULL_HANDLE,
         "the plain item is submitted in phase 0");
   CHECK(call_at(6)->kind == CALL_ACQUIRE && call_at(6)->key == 5,
         "phase 1 acquires key 5 after the release");
   CHECK(call_at(7)->kind == CALL_WAIT_LEGACY && call_at(7)->value == 3,
         "wait for 3");
   CHECK(call_at(8)->kind == CALL_SUBMIT && call_at(8)->first == 2 &&
            call_at(8)->submit_fence == SUBMIT_FENCE,
         "submit 2 carries the fence");
   CHECK(call_at(9)->kind == CALL_SIGNAL_LEGACY && call_at(9)->value == 4,
         "signal to 4");
   CHECK(call_at(10)->kind == CALL_RELEASE && call_at(10)->key == 6 &&
            call_at(10)->fence == 4, "release key 6");
   CHECK(!held(MEM_A), "A is released");
   CHECK(fake.lost_calls == 0, "no device loss");
   CHECK(cap_has("released with key=0x1 by submit 0 and acquired with "
                 "key=0x5 by submit 2 of the same call"),
         "phase note: objects and keys");
   CHECK(cap_has("split before submit 2 (phase 1)"), "phase note: split");

   /* 第 2 阶段取得超时：第 1 阶段已提交，回设备丢失并置丢失；fence 所在的段
    * 没有提交 */
   case_begin();
   fake.acquire_value[0] = 1;
   fake.acquire_ret[1] = -ETIMEDOUT;
   cap_begin();
   result = panvk_keyed_mutex_submit2(&ctx, 3, submits, SUBMIT_FENCE, &fake_ops);
   cap_end();

   CHECK(result == VK_ERROR_DEVICE_LOST, "phase 1 timeout: result=%d",
         (int)result);
   CHECK(fake.lost_calls == 1, "phase 1 timeout: set_lost calls=%u",
         fake.lost_calls);
   CHECK(submit_count_of_tests() == 2, "phase 1 timeout: submits=%d",
         submit_count_of_tests());
   for (unsigned i = 0; i < fake.call_count; i++) {
      CHECK(fake.calls[i].kind != CALL_SUBMIT ||
               fake.calls[i].submit_fence == VK_NULL_HANDLE,
            "phase 1 timeout: the fence is never submitted");
   }
   CHECK(call_at(6)->kind == CALL_ACQUIRE && call_at(6)->key == 5,
         "phase 1 timeout: the acquire is tried after phase 0");
   CHECK(fake.call_count == 7, "phase 1 timeout: calls=%u", fake.call_count);
   CHECK(!held(MEM_A), "phase 1 timeout: nothing is held");
   CHECK(cap_has("acquire for phase 1 (submits 2..2) failed"),
         "phase 1 timeout: reason line");

   /* 释放在更早的阶段里已做完时不再切：第 3 项按键 7 取得 A 不切新阶段（第 2
    * 项的释放与第 3 项的取得同一键 6 合成继续持有） */
   case_begin();
   fake.acquire_value[0] = 1;
   fake.acquire_value[1] = 3;
   VkWin32KeyedMutexAcquireReleaseInfoKHR third = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 6 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 7 },
   };
   VkSubmitInfo2 submits3[3] = {
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &first },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &second },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &third },
   };
   result = panvk_keyed_mutex_submit2(&ctx, 3, submits3, SUBMIT_FENCE, &fake_ops);
   CHECK(result == VK_SUCCESS, "handoff after a phase: result=%d", (int)result);
   CHECK(count_of(CALL_ACQUIRE) == 2, "handoff after a phase: acquires=%d",
         count_of(CALL_ACQUIRE));
   CHECK(count_of(CALL_RELEASE) == 2, "handoff after a phase: releases=%d",
         count_of(CALL_RELEASE));
   CHECK(fake.calls[fake.call_count - 1].kind == CALL_RELEASE &&
            fake.calls[fake.call_count - 1].key == 7,
         "handoff after a phase: the last release uses key 7");
   CHECK(!held(MEM_A), "handoff after a phase: A is released");
}

/* 返回 VK_ERROR_DEVICE_LOST 的路径都置丢失（应用的 VkFence 可能挂在没有提交的
 * 段上，vkWaitForFences 靠设备丢失提前返回）；返回 VK_ERROR_UNKNOWN 的不置 */
static void
test_device_lost_sets_lost(unsigned *fails)
{
   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkSubmitInfo2 submits[2] = {
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &info },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2 },
   };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();
   VkResult result;

   /* 最后一段（带 fence、不带结构）提交失败：第 1 段已提交 */
   case_begin();
   fake.submit_ret_at[1] = VK_ERROR_OUT_OF_DEVICE_MEMORY;
   result = panvk_keyed_mutex_submit2(&ctx, 2, submits, SUBMIT_FENCE, &fake_ops);
   CHECK(result == VK_ERROR_DEVICE_LOST, "tail failure: result=%d", (int)result);
   CHECK(fake.lost_calls == 1, "tail failure: set_lost calls=%u",
         fake.lost_calls);

   /* 提交之后 GPU 信号失败 */
   case_begin();
   fake.signal_ret = -1;
   result = panvk_keyed_mutex_submit2(&ctx, 1, submits, SUBMIT_FENCE, &fake_ops);
   CHECK(result == VK_ERROR_DEVICE_LOST, "signal failure: result=%d",
         (int)result);
   CHECK(fake.lost_calls == 1, "signal failure: set_lost calls=%u",
         fake.lost_calls);

   /* 还没有提交时设备移除 */
   case_begin();
   fake.acquire_ret[0] = -ENODEV;
   result = panvk_keyed_mutex_submit2(&ctx, 1, submits, SUBMIT_FENCE, &fake_ops);
   CHECK(result == VK_ERROR_DEVICE_LOST, "removed: result=%d", (int)result);
   CHECK(fake.lost_calls == 1, "removed: set_lost calls=%u", fake.lost_calls);

   /* 取得超时：什么都没提交，返回 VK_ERROR_UNKNOWN，不置丢失 */
   case_begin();
   fake.acquire_ret[0] = -ETIMEDOUT;
   result = panvk_keyed_mutex_submit2(&ctx, 1, submits, SUBMIT_FENCE, &fake_ops);
   CHECK(result == VK_ERROR_UNKNOWN, "timeout: result=%d", (int)result);
   CHECK(fake.lost_calls == 0, "timeout: set_lost calls=%u", fake.lost_calls);
}

/* 释放的次序：内核释放调用时持有状态已经清掉（另一个线程此后取得并写下的持有
 * 不会被这次释放清掉）；内核释放失败时状态写回，之后仍能按持有释放 */
static void
test_release_clears_state_first(unsigned *fails)
{
   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
      .releaseCount = 1,
      .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pReleaseKeys = (const uint64_t[]){ 2 },
   };
   VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .pNext = &info };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();
   VkResult result;

   case_begin();
   result = panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);
   CHECK(result == VK_SUCCESS, "result=%d", (int)result);
   CHECK(call_at(4) && call_at(4)->kind == CALL_RELEASE && !call_at(4)->a_held,
         "the hold is cleared before the kernel release");

   /* 内核释放失败：回设备丢失（工作已提交），A 的持有写回 */
   case_begin();
   fake.release_ret = -1;
   cap_begin();
   result = panvk_keyed_mutex_submit2(&ctx, 1, &submit, VK_NULL_HANDLE, &fake_ops);
   cap_end();
   CHECK(result == VK_ERROR_DEVICE_LOST, "release failure: result=%d",
         (int)result);
   CHECK(held(MEM_A) && held_fence(MEM_A) == BOARD_FENCE_VALUE,
         "release failure: the hold is restored");
   CHECK(cap_has("release failed on memory 0x1000: key=0x2 fence=2 ret=-1"),
         "release failure: reason line");

   /* 取得中途失败的收尾释放同样先清状态 */
   case_begin();
   fake.acquire_ret[1] = -1;
   VkWin32KeyedMutexAcquireReleaseInfoKHR two = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 2,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A, MEM_B },
      .pAcquireKeys = (const uint64_t[]){ 1, 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000, 5000 },
   };
   VkSubmitInfo2 submit2 = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                             .pNext = &two };
   result = panvk_keyed_mutex_submit2(&ctx, 1, &submit2, VK_NULL_HANDLE, &fake_ops);
   CHECK(result == VK_ERROR_UNKNOWN, "unwind: result=%d", (int)result);
   CHECK(call_at(2) && call_at(2)->kind == CALL_RELEASE && !call_at(2)->a_held,
         "unwind: A is not marked held at the kernel release");
   CHECK(!held(MEM_A) && !held(MEM_B), "unwind: nothing is held");
}

/* 取得的返回状态归类：成功、超时、设备移除、持有方退出（无开发板实测，按
 * shared/ntstatus.h 取 STATUS_ABANDONED 0x80）、失败类与其余成功类各一条 */
static void
test_acquire_status_class(unsigned *fails)
{
   static const struct {
      uint32_t nt;
      enum pan_wddm_km_acquire_class expect;
   } cases[] = {
      { 0x00000000u, PAN_WDDM_KM_ACQUIRED },
      { 0x00000102u, PAN_WDDM_KM_TIMEOUT },
      { 0xC00002B6u, PAN_WDDM_KM_DEVICE_REMOVED },
      { 0x00000080u, PAN_WDDM_KM_ACQUIRED_ABANDONED },
      /* 遗弃一段的另两个值与它之前的 STATUS_WAIT_63 */
      { 0x00000081u, PAN_WDDM_KM_ACQUIRED_ABANDONED },
      { 0x000000BFu, PAN_WDDM_KM_ACQUIRED_ABANDONED },
      { 0x0000003Fu, PAN_WDDM_KM_FAILED },
      /* STATUS_INVALID_PARAMETER：开发板对旧式栅栏的 CPU 等待回的码 */
      { 0xC000000Du, PAN_WDDM_KM_FAILED },
      /* STATUS_USER_APC、STATUS_ALERTED、STATUS_PENDING：成功类但没有取得 */
      { 0x000000C0u, PAN_WDDM_KM_FAILED },
      { 0x00000101u, PAN_WDDM_KM_FAILED },
      { 0x00000103u, PAN_WDDM_KM_FAILED },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      enum pan_wddm_km_acquire_class got =
         pan_wddm_keyed_mutex_acquire_class(cases[i].nt);
      CHECK(got == cases[i].expect, "nt=0x%08x class=%d expected=%d",
            cases[i].nt, (int)got, (int)cases[i].expect);
   }
}

/*
 * 取得遇到遗弃（kmod 回 -EOWNERDEAD，开发板实测：遗弃前取得交回 FenceValue=3，
 * 遗弃时状态 0x80、交回 0）按取得失败处理：被遗弃的一把不等、不发信号、不释放、
 * 不置持有；同一阶段已取得的按原键、原值释放；第一个阶段返回 VK_ERROR_UNKNOWN、
 * 不置丢失，后面的阶段按"已提交一段之后的失败"返回 VK_ERROR_DEVICE_LOST 并置丢失。
 * 原因行只在第一次写，本函数是进程里第一次遇到遗弃的用例。
 */
static void
test_acquire_abandoned(unsigned *fails)
{
   VkResult result;

   /* (1) 单键、第一个阶段遗弃 */
   case_begin();
   fake.acquire_ret[0] = -EOWNERDEAD;
   fake.acquire_value[0] = 0;
   {
      VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
         .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
         .acquireCount = 1,
         .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
         .pAcquireKeys = (const uint64_t[]){ 0 },
         .pAcquireTimeouts = (const uint32_t[]){ 2000 },
         .releaseCount = 1,
         .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
         .pReleaseKeys = (const uint64_t[]){ 0 },
      };
      VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                               .pNext = &info };
      struct panvk_keyed_mutex_ctx ctx = make_ctx();

      cap_begin();
      result = panvk_keyed_mutex_submit2(&ctx, 1, &submit, SUBMIT_FENCE,
                                         &fake_ops);
      cap_end();
   }
   CHECK(result == VK_ERROR_UNKNOWN, "abandoned: result=%d", (int)result);
   CHECK(fake.lost_calls == 0, "abandoned: set_lost calls=%u", fake.lost_calls);
   CHECK(count_of(CALL_ACQUIRE) == 1, "abandoned: acquires=%d",
         count_of(CALL_ACQUIRE));
   CHECK(count_of(CALL_WAIT_LEGACY) == 0, "abandoned: waits=%d",
         count_of(CALL_WAIT_LEGACY));
   CHECK(count_of(CALL_SIGNAL_LEGACY) == 0, "abandoned: signals=%d",
         count_of(CALL_SIGNAL_LEGACY));
   CHECK(count_of(CALL_RELEASE) == 0, "abandoned: releases=%d",
         count_of(CALL_RELEASE));
   CHECK(submit_count_of_tests() == 0, "abandoned: submits=%d",
         submit_count_of_tests());
   CHECK(!held(MEM_A), "abandoned: A is held");
   CHECK(cap_has("error: panvk: VK_KHR_win32_keyed_mutex: memory 0x1000 "
                 "key=0x0: keyed mutex was abandoned by its previous owner and "
                 "is no longer consistent; the application should recreate the "
                 "shared resource and keyed mutex; submit 0 and the rest of the "
                 "call are not submitted"),
         "abandoned: reason line");
   CHECK(!cap_has("acquired with status"), "abandoned: treated as acquired");

   /* (2) 同一阶段两键：第一键正常取得（FenceValue=3），第二键遗弃 */
   case_begin();
   fake.acquire_value[0] = 3;
   fake.acquire_ret[1] = -EOWNERDEAD;
   fake.acquire_value[1] = 0;
   {
      VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
         .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
         .acquireCount = 2,
         .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A, MEM_B },
         .pAcquireKeys = (const uint64_t[]){ 1, 0 },
         .pAcquireTimeouts = (const uint32_t[]){ 2000, 2000 },
         .releaseCount = 2,
         .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A, MEM_B },
         .pReleaseKeys = (const uint64_t[]){ 2, 0 },
      };
      VkSubmitInfo2 submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                               .pNext = &info };
      struct panvk_keyed_mutex_ctx ctx = make_ctx();

      cap_begin();
      result = panvk_keyed_mutex_submit2(&ctx, 1, &submit, SUBMIT_FENCE,
                                         &fake_ops);
      cap_end();
   }
   CHECK(result == VK_ERROR_UNKNOWN, "abandoned 2nd key: result=%d",
         (int)result);
   CHECK(fake.lost_calls == 0, "abandoned 2nd key: set_lost calls=%u",
         fake.lost_calls);
   CHECK(submit_count_of_tests() == 0, "abandoned 2nd key: submits=%d",
         submit_count_of_tests());
   CHECK(count_of(CALL_WAIT_LEGACY) == 0 && count_of(CALL_SIGNAL_LEGACY) == 0,
         "abandoned 2nd key: waits=%d signals=%d", count_of(CALL_WAIT_LEGACY),
         count_of(CALL_SIGNAL_LEGACY));
   CHECK(count_of(CALL_RELEASE) == 1, "abandoned 2nd key: releases=%d",
         count_of(CALL_RELEASE));
   CHECK(call_at(2) && call_at(2)->kind == CALL_RELEASE &&
            call_at(2)->h == BOARD_H_KEYED_MUTEX && call_at(2)->key == 1 &&
            call_at(2)->fence == 3,
         "abandoned 2nd key: A released with key 1 and the acquired value 3");
   CHECK(!held(MEM_A) && !held(MEM_B), "abandoned 2nd key: a hold remains");

   /* (3) 第二个阶段遗弃：第一个阶段按键 0 取得、按键 1 释放并已提交，第二个
    * 阶段按键 5 取得时遗弃 */
   case_begin();
   fake.acquire_value[0] = 3;
   fake.acquire_ret[1] = -EOWNERDEAD;
   fake.acquire_value[1] = 0;
   {
      VkWin32KeyedMutexAcquireReleaseInfoKHR first = {
         .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
         .acquireCount = 1,
         .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
         .pAcquireKeys = (const uint64_t[]){ 0 },
         .pAcquireTimeouts = (const uint32_t[]){ 2000 },
         .releaseCount = 1,
         .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
         .pReleaseKeys = (const uint64_t[]){ 1 },
      };
      VkWin32KeyedMutexAcquireReleaseInfoKHR second = {
         .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
         .acquireCount = 1,
         .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
         .pAcquireKeys = (const uint64_t[]){ 5 },
         .pAcquireTimeouts = (const uint32_t[]){ 2000 },
         .releaseCount = 1,
         .pReleaseSyncs = (const VkDeviceMemory[]){ MEM_A },
         .pReleaseKeys = (const uint64_t[]){ 6 },
      };
      VkSubmitInfo2 submits[2] = {
         { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &first },
         { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &second },
      };
      struct panvk_keyed_mutex_ctx ctx = make_ctx();

      cap_begin();
      result = panvk_keyed_mutex_submit2(&ctx, 2, submits, SUBMIT_FENCE,
                                         &fake_ops);
      cap_end();
   }
   CHECK(result == VK_ERROR_DEVICE_LOST, "abandoned phase 1: result=%d",
         (int)result);
   CHECK(fake.lost_calls == 1, "abandoned phase 1: set_lost calls=%u",
         fake.lost_calls);
   CHECK(submit_count_of_tests() == 1, "abandoned phase 1: submits=%d",
         submit_count_of_tests());
   /* 第一个阶段：取得、等 3、提交、信号到 4、按键 1 释放到 4；第二个阶段只有
    * 该次遗弃的取得 */
   CHECK(fake.call_count == 6, "abandoned phase 1: calls=%u", fake.call_count);
   CHECK(count_of(CALL_RELEASE) == 1 && call_at(4) &&
            call_at(4)->kind == CALL_RELEASE && call_at(4)->key == 1 &&
            call_at(4)->fence == 4,
         "abandoned phase 1: only the phase 0 release");
   CHECK(call_at(5) && call_at(5)->kind == CALL_ACQUIRE && call_at(5)->key == 5,
         "abandoned phase 1: the abandoned acquire is the last call");
   CHECK(!held(MEM_A), "abandoned phase 1: A is held");
}

/* 释放的返回状态归类：0 与遗弃一段 0x80～0xBF 算已释放（0x80 是开发板实测），
 * 设备移除另列，其余状态（失败类与其余成功类非 0 状态）算没有释放。输入与取得的
 * 表相同，另加遗弃一段的两端与它之前的 STATUS_WAIT_63 */
static void
test_release_status_class(unsigned *fails)
{
   static const struct {
      uint32_t nt;
      enum pan_wddm_km_release_class expect;
   } cases[] = {
      { 0x00000000u, PAN_WDDM_KM_RELEASED },
      /* 开发板实测：持有方遗弃过的互斥，释放回 STATUS_ABANDONED */
      { 0x00000080u, PAN_WDDM_KM_RELEASED_ABANDONED },
      { 0x00000081u, PAN_WDDM_KM_RELEASED_ABANDONED },
      { 0x000000BFu, PAN_WDDM_KM_RELEASED_ABANDONED },
      { 0x0000003Fu, PAN_WDDM_KM_RELEASE_FAILED },
      /* 等待没有完成或操作未完成：不说明释放已完成 */
      { 0x00000102u, PAN_WDDM_KM_RELEASE_FAILED },
      { 0x000000C0u, PAN_WDDM_KM_RELEASE_FAILED },
      { 0x00000101u, PAN_WDDM_KM_RELEASE_FAILED },
      { 0x00000103u, PAN_WDDM_KM_RELEASE_FAILED },
      { 0xC00002B6u, PAN_WDDM_KM_RELEASE_DEVICE_REMOVED },
      { 0xC000000Du, PAN_WDDM_KM_RELEASE_FAILED },
   };

   for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      enum pan_wddm_km_release_class got =
         pan_wddm_keyed_mutex_release_class(cases[i].nt);
      CHECK(got == cases[i].expect, "nt=0x%08x class=%d expected=%d",
            cases[i].nt, (int)got, (int)cases[i].expect);
   }
}

/* 同一个模拟设备上的下一段：只清调用记录与可编程的返回值，不清持有状态与
 * set_lost 的累计次数（前一段若把设备置为丢失，后面各段都能看到） */
static void
board_next_segment(void)
{
   memset(fake.calls, 0, sizeof(fake.calls));
   fake.call_count = 0;
   memset(fake.acquire_ret, 0, sizeof(fake.acquire_ret));
   memset(fake.acquire_value, 0, sizeof(fake.acquire_value));
   fake.acquire_calls = 0;
   fake.release_ret = 0;
   fake.submit_calls = 0;
}

/* 一项取 key 放 key 的提交，形同 vkinterop 的 vki_km_submit_empty（v1 入口） */
static VkResult
board_submit_acq_rel(VkDeviceMemory mem, uint64_t key, uint32_t timeout_ms,
                     bool release)
{
   VkDeviceMemory mems[1] = { mem };
   uint64_t keys[1] = { key };
   uint32_t timeouts[1] = { timeout_ms };
   VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = mems,
      .pAcquireKeys = keys,
      .pAcquireTimeouts = timeouts,
      .releaseCount = release ? 1u : 0u,
      .pReleaseSyncs = release ? mems : NULL,
      .pReleaseKeys = release ? keys : NULL,
   };
   VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                           .pNext = &info };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();

   return panvk_keyed_mutex_submit_v1(&ctx, 1, &submit, VK_NULL_HANDLE,
                                      &fake_ops);
}

/*
 * 按开发板 vkinterop -ext d3d11 的次序，在同一个模拟设备上连续运行三项
 * （s_km_holder_exit、s_km_all_or_none、keyed_mutex_timeout）。开发板实测：
 * 持有方遗弃后取得返回 0x80、FenceValue=0，之后每次取得仍返回 0x80。遗弃按取得
 * 失败处理，不置丢失，后两项不受影响。三段的期望都不依赖前一段。
 */
static void
test_board_sequence(unsigned *fails)
{
   VkResult result;

   case_begin();

   /* (a) 持有方退出（after_holder_exit）：kmod 对 0x80 回 -EOWNERDEAD。按
    * 取得失败处理：返回 VK_ERROR_UNKNOWN，不等、不发信号、不释放、不提交 */
   board_next_segment();
   fake.acquire_ret[0] = -EOWNERDEAD;
   result = board_submit_acq_rel(MEM_A, 0, 2000, true);
   CHECK(result == VK_ERROR_UNKNOWN, "holder exit: result=%d", (int)result);
   CHECK(fake.lost_calls == 0, "holder exit: set_lost calls=%u",
         fake.lost_calls);
   CHECK(!held(MEM_A), "holder exit: A is held");
   CHECK(fake.call_count == 1 && count_of(CALL_ACQUIRE) == 1,
         "holder exit: calls=%u", fake.call_count);

   /* (a) 的第二次取放（second_acquire）：遗弃之后每一次取得都回遗弃状态，
    * 每一次都同样拒绝 */
   board_next_segment();
   fake.acquire_ret[0] = -EOWNERDEAD;
   result = board_submit_acq_rel(MEM_A, 0, 2000, true);
   CHECK(result == VK_ERROR_UNKNOWN, "second acquire: result=%d", (int)result);
   CHECK(fake.lost_calls == 0, "second acquire: set_lost calls=%u",
         fake.lost_calls);
   CHECK(fake.call_count == 1 && count_of(CALL_ACQUIRE) == 1,
         "second acquire: calls=%u", fake.call_count);
   CHECK(!held(MEM_A), "second acquire: A is held");

   /* (b) 全成或全不成：第 1 项不带结构、带时间线信号，第 2 项取得超时，第 3 项
    * 为空。三项在同一个阶段，取得在提交之前做完，一项都不提交 */
   board_next_segment();
   fake.acquire_ret[0] = -ETIMEDOUT;
   {
      VkDeviceMemory mems[1] = { MEM_B };
      uint64_t keys[1] = { 0 };
      uint32_t timeouts[1] = { 100 };
      VkWin32KeyedMutexAcquireReleaseInfoKHR info = {
         .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
         .acquireCount = 1,
         .pAcquireSyncs = mems,
         .pAcquireKeys = keys,
         .pAcquireTimeouts = timeouts,
      };
      VkSemaphoreSubmitInfo signal = {
         .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
         .semaphore = (VkSemaphore)(uintptr_t)0x66,
         .value = 1,
      };
      VkSubmitInfo2 submits[3] = {
         { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
           .signalSemaphoreInfoCount = 1,
           .pSignalSemaphoreInfos = &signal },
         { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &info },
         { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2 },
      };
      struct panvk_keyed_mutex_ctx ctx = make_ctx();

      result = panvk_keyed_mutex_submit2(&ctx, 3, submits, VK_NULL_HANDLE,
                                         &fake_ops);
   }
   CHECK(result == VK_ERROR_UNKNOWN, "all or none: result=%d", (int)result);
   CHECK(submit_count_of_tests() == 0, "all or none: submits=%d",
         submit_count_of_tests());
   CHECK(fake.call_count == 1, "all or none: calls=%u", fake.call_count);
   CHECK(fake.lost_calls == 0, "all or none: set_lost calls=%u",
         fake.lost_calls);
   CHECK(!held(MEM_B), "all or none: B is held");

   /* (b) 之后的正常取放（vk_submit_after） */
   board_next_segment();
   result = board_submit_acq_rel(MEM_B, 0, 1000, true);
   CHECK(result == VK_SUCCESS, "after all or none: result=%d", (int)result);
   CHECK(!held(MEM_B), "after all or none: B is still held");

   /* (c) 取得超时：只取不放、100 ms，超时，不提交 */
   board_next_segment();
   fake.acquire_ret[0] = -ETIMEDOUT;
   result = board_submit_acq_rel(MEM_C, 0, 100, false);
   CHECK(result == VK_ERROR_UNKNOWN, "timeout: result=%d", (int)result);
   CHECK(submit_count_of_tests() == 0, "timeout: submits=%d",
         submit_count_of_tests());
   CHECK(!held(MEM_C), "timeout: C is held");

   /* (c) 之后的正常取放 */
   board_next_segment();
   result = board_submit_acq_rel(MEM_C, 0, 1000, true);
   CHECK(result == VK_SUCCESS, "after timeout: result=%d", (int)result);
   CHECK(!held(MEM_C), "after timeout: C is still held");
   CHECK(fake.lost_calls == 0, "sequence: set_lost calls=%u", fake.lost_calls);
}

/*
 * 撤回路径上释放回遗弃状态：两项取得，第 2 项超时，撤回第 1 项时释放返回 0x80。
 * 互斥已经放开：返回 VK_ERROR_UNKNOWN（一项都没提交），不置丢失，第 1 项不再持有，
 * 不写"撤回时释放失败"的行，只写遗弃警告
 */
static void
test_unwind_release_abandoned(unsigned *fails)
{
   case_begin();
   fake.acquire_value[0] = BOARD_FENCE_VALUE;
   fake.acquire_ret[1] = -ETIMEDOUT;
   fake.release_ret = 0x80;

   VkWin32KeyedMutexAcquireReleaseInfoKHR first = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_A },
      .pAcquireKeys = (const uint64_t[]){ 1 },
      .pAcquireTimeouts = (const uint32_t[]){ 5000 },
   };
   VkWin32KeyedMutexAcquireReleaseInfoKHR second = {
      .sType = VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR,
      .acquireCount = 1,
      .pAcquireSyncs = (const VkDeviceMemory[]){ MEM_B },
      .pAcquireKeys = (const uint64_t[]){ 3 },
      .pAcquireTimeouts = (const uint32_t[]){ 100 },
   };
   VkSubmitInfo2 submits[2] = {
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &first },
      { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .pNext = &second },
   };
   struct panvk_keyed_mutex_ctx ctx = make_ctx();

   cap_begin();
   VkResult result =
      panvk_keyed_mutex_submit2(&ctx, 2, submits, VK_NULL_HANDLE, &fake_ops);
   cap_end();

   CHECK(result == VK_ERROR_UNKNOWN, "unwind abandoned: result=%d", (int)result);
   CHECK(fake.lost_calls == 0, "unwind abandoned: set_lost calls=%u",
         fake.lost_calls);
   CHECK(submit_count_of_tests() == 0, "unwind abandoned: submits=%d",
         submit_count_of_tests());
   CHECK(count_of(CALL_RELEASE) == 1 && call_at(2) &&
            call_at(2)->kind == CALL_RELEASE && call_at(2)->key == 1 &&
            call_at(2)->fence == BOARD_FENCE_VALUE,
         "unwind abandoned: A released with key 1 and the acquired value");
   CHECK(!held(MEM_A) && !held(MEM_B), "unwind abandoned: a hold remains");
   CHECK(!cap_has("release of a keyed mutex whose submit was not made failed"),
         "unwind abandoned: release reported as failed");
   CHECK(cap_count("memory 0x1000 key=0x1 released with status 0x00000080") > 0,
         "unwind abandoned: warning line with a count");
}

/* 释放回失败类状态（kmod 对 0xC000000D 返回 -1）时仍按"提交之后释放失败"
 * 收尾：返回 VK_ERROR_DEVICE_LOST、置丢失、持有写回 */
static void
test_release_failure_status(unsigned *fails)
{
   case_begin();
   fake.acquire_value[0] = 0;
   fake.release_ret = -1;

   VkResult result = board_submit_acq_rel(MEM_A, 0, 2000, true);

   CHECK(result == VK_ERROR_DEVICE_LOST, "result=%d", (int)result);
   CHECK(fake.lost_calls == 1, "set_lost calls=%u", fake.lost_calls);
   CHECK(held(MEM_A) && held_fence(MEM_A) == 0, "the hold is not restored");
}

int
main(void)
{
   unsigned fails = 0;

   simple_mtx_init(&fake_a.state.lock, mtx_plain);
   simple_mtx_init(&fake_b.state.lock, mtx_plain);
   simple_mtx_init(&fake_c.state.lock, mtx_plain);
   fake_a.state.initialized = true;
   fake_b.state.initialized = true;
   fake_c.state.initialized = true;

   test_one_acquire_one_release(&fails);
   test_two_acquire_two_release(&fails);
   test_second_acquire_timeout(&fails);
   test_device_removed(&fails);
   test_cross_submit(&fails);
   test_already_held(&fails);
   test_check_rejections(&fails);
   test_timeout_values_forwarded(&fails);
   test_hw_sch_rejected(&fails);
   test_submit_failure(&fails);
   test_signal_failure(&fails);
   test_no_info(&fails);
   test_split(&fails);
   test_wait_failure(&fails);
   test_v1_submit(&fails);
   test_all_or_nothing_timeout(&fails);
   test_all_or_nothing_second_item(&fails);
   test_second_segment_submit_failure(&fails);
   test_cross_queue_release(&fails);
   test_same_call_handoff(&fails);
   test_same_call_key_chain(&fails);
   test_device_lost_sets_lost(&fails);
   test_release_clears_state_first(&fails);
   test_acquire_status_class(&fails);
   test_acquire_abandoned(&fails);
   test_release_status_class(&fails);
   test_board_sequence(&fails);
   test_unwind_release_abandoned(&fails);
   test_release_failure_status(&fails);

   simple_mtx_destroy(&fake_a.state.lock);
   simple_mtx_destroy(&fake_b.state.lock);
   simple_mtx_destroy(&fake_c.state.lock);

   if (fails) {
      printf("panvk_keyed_mutex: %u check(s) failed\n", fails);
      return 1;
   }

   printf("panvk_keyed_mutex: all checks passed\n");
   return 0;
}
