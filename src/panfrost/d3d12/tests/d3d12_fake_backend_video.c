/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假后端的视频族：视频子表的映射两项、上下文组三项、执行器用的五项与延后段的四项，
 * VDPU121 计数的注入，视频子表对象 d3d12_fake_video_backend 与本族的访问器、reset。
 *
 * 从 d3d12_fake_backend.c 按原次序搬出；判据与用具见 d3d12_fake_backend.h，各族 .c
 * 之间的接口见 d3d12_fake_backend_priv.h。
 */
// 文档：D12-TEST-UNIT

#include "d3d12_fake_backend.h"
#include "d3d12_fake_backend_priv.h"

#include "d3d12_device.h"
#include "d3d12_video_backend.h"

/* 视频子表末尾六项装的真函数（与改成经子表调用之前前端直调的是同一批）：编码执行
 * 两项与 IEP2 四项。71 个单测目标的依赖里都有 d3d12_panvk_dev_deps，这些头都找得到。 */
#include "d3d12_video_enc.h"
#include "d3d12_video_vp.h"
#include "d3d12_vp_hw.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

/* ---- 视频子表两项 ----------------------------------------------------------- */

/* 视频子表的记录与失败注入。map32 交回的地址按成功映射的次序递增，可换成固定值。 */
static struct d3d12_fake_backend_video_call
   video_calls[D3D12_FAKE_BACKEND_VIDEO_CALLS];
static int video_call_count;
static int fail_video_map32_nth; /* 从 1 起按调用次序计；负数表示每次都失败 */
static HRESULT fail_video_map32_hr = S_OK;
static int video_map32_calls; /* 含失败的调用次序 */
static int video_map32_successes;
static uint64_t video_map32_va; /* 0 表示缺省按次序递增 */

/* 记一条视频子表的调用：先按调用次序记进 steps（与内存一节共用一条记录表，用例
 * 按它核对解映射发生在释放内存对象之前），再装进视频调用记录。上限之外的调用只
 * 计数。 */
static struct d3d12_fake_backend_video_call *
fake_video_record(const char *name)
{
   struct d3d12_fake_backend_video_call *rec = NULL;

   if (video_call_count < D3D12_FAKE_BACKEND_VIDEO_CALLS) {
      rec = &video_calls[video_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   video_call_count++;
   d3d12_fake_record(name);
   return rec;
}

static HRESULT
fake_video_map32(struct d3d12_device *dev, D3DKMT_HANDLE allocation,
                 uint64_t bytes, uint64_t *out_va32)
{
   struct d3d12_fake_backend_video_call *rec =
      fake_video_record("video:map32");
   uint64_t va = video_map32_va != 0
                   ? video_map32_va
                   : D3D12_FAKE_BACKEND_VIDEO_VA32_BASE +
                        D3D12_FAKE_BACKEND_VIDEO_VA32_STEP *
                           (uint64_t)video_map32_successes;
   bool fail;

   (void)dev;
   if (rec != NULL) {
      rec->h_allocation = allocation;
      rec->bytes = bytes;
   }
   video_map32_calls++;
   fail = fail_video_map32_nth < 0 ||
          (fail_video_map32_nth > 0 &&
           fail_video_map32_nth == video_map32_calls);
   if (fail) {
      if (out_va32 != NULL)
         *out_va32 = 0;
      return fail_video_map32_hr;
   }
   if (out_va32 != NULL)
      *out_va32 = va;
   if (rec != NULL) {
      rec->va32 = va;
      rec->returned = true;
   }
   video_map32_successes++;
   return S_OK;
}

static void
fake_video_unmap32(struct d3d12_device *dev, uint64_t va32, uint64_t bytes)
{
   struct d3d12_fake_backend_video_call *rec =
      fake_video_record("video:unmap32");

   (void)dev;
   if (rec != NULL) {
      rec->va32 = va32;
      rec->bytes = bytes;
   }
}

/* ---- 视频子表的上下文组三项 ------------------------------------------------ */

/* 建组与拆组的记录、按步骤的建拆次数与失败注入。三项单线程调用（同一队列的建拆
 * 由前端串行化），不加锁。 */
static struct d3d12_fake_backend_group_call
   group_calls[D3D12_FAKE_BACKEND_GROUP_CALLS];
static int group_call_count;
static struct d3d12_fake_backend_group_stats group_stats;
static int fail_group_step;
static HRESULT fail_group_hr = S_OK;
/* 延后段 CPU 等的失败注入：非 S_OK 时 group_cpu_wait 直接回它。 */
static HRESULT fail_group_cpu_wait_hr = S_OK;

/* 假组的槽：建成的组按指针找回计划与伴随队列，group_info 与 group_destroy 用它。
 * 组指针与伴随队列指针取槽号加固定的基址。 */
#define D3D12_FAKE_BACKEND_GROUPS 8
#define D3D12_FAKE_BACKEND_GROUP_BASE 0x8000u
#define D3D12_FAKE_BACKEND_GROUP_CONTEXT_BASE 0x7000u
#define D3D12_FAKE_BACKEND_GROUP_COMPANION_BASE 0x9000u
#define D3D12_FAKE_BACKEND_GROUP_WORKER_QUEUE_BASE 0xA000u

struct fake_group_object {
   bool used;
   uint32_t slot;
   struct d3d12_video_group_plan plan;
   void *companion;
   void *worker_queue;
};

static struct fake_group_object fake_groups[D3D12_FAKE_BACKEND_GROUPS];

/* 记一条组调用：先按调用次序记进 steps，再装进组调用记录。上限之外的调用只计数。 */
static struct d3d12_fake_backend_group_call *
fake_group_record(const char *name)
{
   struct d3d12_fake_backend_group_call *rec = NULL;

   if (group_call_count < D3D12_FAKE_BACKEND_GROUP_CALLS) {
      rec = &group_calls[group_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   group_call_count++;
   d3d12_fake_record(name);
   return rec;
}

/* 按相反次序记拆除：W 专用队列 → 伴随队列 → 栅栏 → 上下文。建组失败回退与拆组
 * 共用这一处，用例按建拆次数配对。 */
static void
fake_group_teardown(uint32_t contexts, uint32_t fences, bool companion,
                    bool worker_queue)
{
   uint32_t i;

   if (worker_queue) {
      group_stats.worker_queue_destroys++;
      d3d12_fake_record("video:group:worker_queue_destroy");
   }
   if (companion) {
      group_stats.companion_destroys++;
      d3d12_fake_record("video:group:companion_destroy");
   }
   for (i = fences; i > 0; i--) {
      group_stats.fence_destroys++;
      d3d12_fake_record("video:group:fence_destroy");
   }
   for (i = contexts; i > 0; i--) {
      group_stats.context_destroys++;
      d3d12_fake_record("video:group:context_destroy");
   }
}

static struct fake_group_object *
fake_group_find(void *group)
{
   uint32_t slot;

   if ((uintptr_t)group < D3D12_FAKE_BACKEND_GROUP_BASE)
      return NULL;
   slot = (uint32_t)((uintptr_t)group - D3D12_FAKE_BACKEND_GROUP_BASE);
   if (slot >= D3D12_FAKE_BACKEND_GROUPS ||
       (void *)(uintptr_t)(D3D12_FAKE_BACKEND_GROUP_BASE + slot) != group ||
       !fake_groups[slot].used)
      return NULL;
   return &fake_groups[slot];
}

/* 一次建成：按计划依次记每个上下文、三条栅栏、伴随队列与 W 专用队列；第 nth 步
 * 失败时把已建的步骤按相反次序拆掉，交回注入的码。上下文、栅栏与两条队列都不建
 * 真对象，只记步骤与句柄。 */
static HRESULT
fake_video_group_create(struct d3d12_device *dev, void *h_rt_command_queue,
                        const struct d3d12_video_group_plan *plan,
                        uint32_t priority, void **out_group)
{
   struct d3d12_fake_backend_group_call *rec;
   struct fake_group_object *obj;
   uint32_t step = 0, contexts = 0, fences = 0, slot, i;
   bool companion = false, worker_queue = false;
   HRESULT hr = S_OK;

   (void)dev;
   (void)h_rt_command_queue;
   if (out_group != NULL)
      *out_group = NULL;

   rec = fake_group_record("video:group_create");
   if (rec != NULL) {
      rec->priority = priority;
      if (plan != NULL)
         rec->plan = *plan;
   }

   if (plan == NULL || (plan->count == 0 && !plan->companion) ||
       plan->count > D3D12_VIDEO_GROUP_PLAN_MAX) {
      if (rec != NULL)
         rec->returned = false;
      return E_INVALIDARG;
   }

   for (i = 0; i < plan->count; i++) {
      step++;
      d3d12_fake_record("video:group:context");
      if (fail_group_step > 0 && step == (uint32_t)fail_group_step) {
         hr = fail_group_hr == S_OK ? E_FAIL : fail_group_hr;
         break;
      }
      group_stats.context_creates++;
      contexts++;
   }
   if (SUCCEEDED(hr)) {
      for (i = 0; i < 3; i++) {
         step++;
         d3d12_fake_record("video:group:fence");
         if (fail_group_step > 0 && step == (uint32_t)fail_group_step) {
            hr = fail_group_hr == S_OK ? E_FAIL : fail_group_hr;
            break;
         }
         group_stats.fence_creates++;
         fences++;
      }
   }
   if (SUCCEEDED(hr) && plan->companion) {
      step++;
      d3d12_fake_record("video:group:companion");
      if (fail_group_step > 0 && step == (uint32_t)fail_group_step) {
         hr = fail_group_hr == S_OK ? E_FAIL : fail_group_hr;
      } else {
         group_stats.companion_creates++;
         companion = true;
      }
   }

   /* W 专用队列在建组时与伴随队列一起建（计划带 companion 即建）：失败注入的
    * 步号排在伴随队列之后。 */
   if (SUCCEEDED(hr) && plan->companion) {
      step++;
      d3d12_fake_record("video:group:worker_queue");
      if (fail_group_step > 0 && step == (uint32_t)fail_group_step) {
         hr = fail_group_hr == S_OK ? E_FAIL : fail_group_hr;
      } else {
         group_stats.worker_queue_creates++;
         worker_queue = true;
      }
   }

   if (FAILED(hr)) {
      fake_group_teardown(contexts, fences, companion, worker_queue);
      if (rec != NULL)
         rec->returned = false;
      return hr;
   }

   for (slot = 0; slot < D3D12_FAKE_BACKEND_GROUPS; slot++) {
      if (!fake_groups[slot].used)
         break;
   }
   if (slot == D3D12_FAKE_BACKEND_GROUPS) {
      fake_group_teardown(contexts, fences, companion, worker_queue);
      if (rec != NULL)
         rec->returned = false;
      return E_FAIL;
   }

   obj = &fake_groups[slot];
   obj->used = true;
   obj->slot = slot;
   obj->plan = *plan;
   obj->companion = companion
                       ? (void *)(uintptr_t)(D3D12_FAKE_BACKEND_GROUP_COMPANION_BASE +
                                             slot)
                       : NULL;
   obj->worker_queue =
      worker_queue
         ? (void *)(uintptr_t)(D3D12_FAKE_BACKEND_GROUP_WORKER_QUEUE_BASE + slot)
         : NULL;
   if (rec != NULL) {
      rec->returned = true;
      rec->group = (void *)(uintptr_t)(D3D12_FAKE_BACKEND_GROUP_BASE + slot);
   }
   if (out_group != NULL)
      *out_group = (void *)(uintptr_t)(D3D12_FAKE_BACKEND_GROUP_BASE + slot);
   return S_OK;
}

/* 拆组：记调用与 skip_wait，再按相反次序记拆除、放掉槽。 */
static void
fake_video_group_destroy(struct d3d12_device *dev, void *group, bool skip_wait)
{
   struct d3d12_fake_backend_group_call *rec;
   struct fake_group_object *obj;

   (void)dev;
   rec = fake_group_record("video:group_destroy");
   obj = fake_group_find(group);
   if (rec != NULL) {
      rec->group = group;
      rec->skip_wait = skip_wait;
      if (obj != NULL)
         rec->plan = obj->plan;
   }
   if (obj == NULL)
      return;

   fake_group_teardown(obj->plan.count, 3, obj->companion != NULL,
                       obj->worker_queue != NULL);
   obj->used = false;
   obj->companion = NULL;
   obj->worker_queue = NULL;
}

/* 只读查询：按记录的计划交回每个角色的节点序、单元号与假句柄；伴随队列与 W 专用
 * 队列是建组时记下的哨兵指针。三条栅栏的值恒 0（假后端不模拟交付）。 */
static bool
fake_video_group_info(void *group, struct d3d12_video_group_info *info)
{
   struct fake_group_object *obj = fake_group_find(group);
   uint32_t i;

   if (info != NULL)
      memset(info, 0, sizeof(*info));
   if (obj == NULL || info == NULL)
      return false;

   for (i = 0; i < obj->plan.count && i < D3D12_VIDEO_GROUP_MAX_ROLES; i++) {
      info->role[i].role = obj->plan.entry[i].role;
      info->role[i].node = obj->plan.entry[i].node;
      info->role[i].unit = obj->plan.entry[i].unit;
      info->role[i].context =
         (void *)(uintptr_t)(D3D12_FAKE_BACKEND_GROUP_CONTEXT_BASE +
                             obj->slot * 16u + i);
      info->role[i].create_ns = 100ull * (i + 1u);
   }
   info->role_count = i;
   if (obj->companion != NULL &&
       info->role_count < D3D12_VIDEO_GROUP_MAX_ROLES) {
      struct d3d12_video_group_role *role = &info->role[info->role_count++];

      role->role = D3D12_VIDEO_ROLE_COMPANION;
      role->node = 0;
      role->unit = 0;
      role->context = obj->companion;
      role->create_ns = 1000u;
   }
   if (obj->worker_queue != NULL &&
       info->role_count < D3D12_VIDEO_GROUP_MAX_ROLES) {
      struct d3d12_video_group_role *role = &info->role[info->role_count++];

      role->role = D3D12_VIDEO_ROLE_WORKER_QUEUE;
      role->node = 0;
      role->unit = 0;
      role->context = obj->worker_queue;
      role->create_ns = 1100u;
   }
   return true;
}

void
d3d12_fake_backend_fail_group_create(int nth_step, long hr)
{
   fail_group_step = nth_step;
   fail_group_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_group_cpu_wait(long hr)
{
   fail_group_cpu_wait_hr = (HRESULT)hr;
}

int
d3d12_fake_backend_group_call_count(void)
{
   return group_call_count;
}

const struct d3d12_fake_backend_group_call *
d3d12_fake_backend_group_call(int i)
{
   return i >= 0 && i < group_call_count && i < D3D12_FAKE_BACKEND_GROUP_CALLS
             ? &group_calls[i]
             : NULL;
}

const struct d3d12_fake_backend_group_stats *
d3d12_fake_backend_group_stats(void)
{
   return &group_stats;
}

void *
d3d12_fake_backend_group_companion(void *group)
{
   struct fake_group_object *obj = fake_group_find(group);

   return obj != NULL ? obj->companion : NULL;
}

/* ---- 视频子表执行器用的五项与延后段的四项 -------------------------------- */

/* 各调用按次序记一条操作串（例如 `MAIN signal P=1`、`COMPANION wait P>=1`、
 * `COMPANION submit 1`、`MAIN wait AUX>=100`、`cpu signal X=1`），用例逐条比对。
 * 上限之外的调用只计数。三条组栅栏与四个作业栅栏的值也记下来：group_fence_read
 * 与 CPU 等按这些值回答。记录与值都由同一把锁保护：延后段的工作线程与提交它的
 * 主线程会同时调到这里。 */
static SRWLOCK video_op_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE video_op_cv = CONDITION_VARIABLE_INIT;
static char video_ops[D3D12_FAKE_BACKEND_VIDEO_OPS]
                     [D3D12_FAKE_BACKEND_VIDEO_OP_CHARS];
static int video_op_count;
static uint64_t video_job_fence = D3D12_FAKE_BACKEND_VIDEO_JOB_FENCE;
static uint64_t video_group_fence_value[3];
/* 六个视频角色的作业栅栏：MAIN、AUX、SHADOW_MAIN、SHADOW_AUX、SHADOW_LEG、
 * SHADOW_JPG，下标见 fake_video_job_fence_index。 */
static uint64_t video_job_fence_value[6];
/* 最近一次 group_submit 交进来的私有数据字节数与表头的 Format：用例据此核对
 * 编码表是 16408 字节、H.264 是 0x100、HEVC 是 0x101。 */
static uint32_t video_submit_table_bytes;
static uint32_t video_submit_format;
/* 编码提交私有数据：写表 16400 字节加 8 字节用户序号。这里只按契约头的偏移读
 * 头（Format 在 8、Count 在 10）与条目值（每条 8 字节、值在 +4）；本假件因此不
 * 依赖契约头，所有单测目标都能编。 */
#define FAKE_VIDEO_ENC_PRIV_BYTES 16408u
static uint8_t video_submit_table[FAKE_VIDEO_ENC_PRIV_BYTES];
/* 操作串或栅栏值每变一次加 1（持 video_op_lock）。用例等工作线程时先取这个数、
 * 再查条件，条件不满足就等它变化（d3d12_fake_backend_video_wait_change），不按
 * 1 ms 轮询，也不会漏掉查条件之后才发生的变化。 */
static unsigned video_change_count;

/* 记一次变化并唤醒等在 video_op_cv 上的线程。调用方持 video_op_lock。 */
static void
fake_video_changed_locked(void)
{
   video_change_count++;
   WakeAllConditionVariable(&video_op_cv);
}

static void
fake_video_op(const char *fmt, ...)
{
   va_list args;

   AcquireSRWLockExclusive(&video_op_lock);
   if (video_op_count < D3D12_FAKE_BACKEND_VIDEO_OPS) {
      va_start(args, fmt);
      vsnprintf(video_ops[video_op_count], D3D12_FAKE_BACKEND_VIDEO_OP_CHARS,
                fmt, args);
      va_end(args);
   }
   video_op_count++;
   fake_video_changed_locked();
   ReleaseSRWLockExclusive(&video_op_lock);
}

/* 栅栏在操作串里的名字：三条组栅栏是 P、X、Q，角色的作业栅栏是角色名。 */
static const char *
fake_video_fence_name(enum d3d12_video_fence_select which)
{
   switch (which) {
   case D3D12_VIDEO_FENCE_SEG_START:
      return "P";
   case D3D12_VIDEO_FENCE_DEFERRED_DONE:
      return "X";
   case D3D12_VIDEO_FENCE_COMPANION_DONE:
      return "Q";
   case D3D12_VIDEO_FENCE_JOB_SHADOW_MAIN:
      return "SHADOW_MAIN";
   case D3D12_VIDEO_FENCE_JOB_SHADOW_AUX:
      return "SHADOW_AUX";
   case D3D12_VIDEO_FENCE_JOB_SHADOW_LEG:
      return "SHADOW_LEG";
   case D3D12_VIDEO_FENCE_JOB_SHADOW_JPG:
      return "SHADOW_JPG";
   case D3D12_VIDEO_FENCE_JOB_AUX:
      return "AUX";
   case D3D12_VIDEO_FENCE_JOB_MAIN:
   default:
      return "MAIN";
   }
}

/* 组栅栏在 video_group_fence_value 里的下标；不是组栅栏时返回 -1。 */
static int
fake_video_group_fence_index(enum d3d12_video_fence_select which)
{
   switch (which) {
   case D3D12_VIDEO_FENCE_SEG_START:
      return 0;
   case D3D12_VIDEO_FENCE_DEFERRED_DONE:
      return 1;
   case D3D12_VIDEO_FENCE_COMPANION_DONE:
      return 2;
   default:
      return -1;
   }
}

/* 作业栅栏在 video_job_fence_value 里的下标；不是作业栅栏时返回 -1。 */
static int
fake_video_job_fence_index(enum d3d12_video_fence_select which)
{
   switch (which) {
   case D3D12_VIDEO_FENCE_JOB_MAIN:
      return 0;
   case D3D12_VIDEO_FENCE_JOB_AUX:
      return 1;
   case D3D12_VIDEO_FENCE_JOB_SHADOW_MAIN:
      return 2;
   case D3D12_VIDEO_FENCE_JOB_SHADOW_AUX:
      return 3;
   case D3D12_VIDEO_FENCE_JOB_SHADOW_LEG:
      return 4;
   case D3D12_VIDEO_FENCE_JOB_SHADOW_JPG:
      return 5;
   default:
      return -1;
   }
}

/* 一条栅栏的当前值（组栅栏或作业栅栏）；不是这两类时返回 0。调用方持锁。 */
static uint64_t
fake_video_fence_value_locked(enum d3d12_video_fence_select which)
{
   int index = fake_video_group_fence_index(which);

   if (index >= 0)
      return video_group_fence_value[index];
   index = fake_video_job_fence_index(which);
   return index >= 0 ? video_job_fence_value[index] : 0;
}

/* 角色的作业栅栏在 video_job_fence_value 里的下标。 */
static int
fake_video_job_fence_of_role(enum d3d12_video_role role)
{
   return fake_video_job_fence_index(d3d12_video_fence_job_of(role));
}

static HRESULT
fake_video_group_submit(void *group, enum d3d12_video_role role,
                        const void *table, uint32_t table_bytes,
                        uint32_t frame, const char *tag, uint64_t *out_fence)
{
   int index;

   (void)frame;
   (void)tag;

   if (fake_group_find(group) == NULL)
      return E_FAIL;
   video_submit_table_bytes = table_bytes;
   video_submit_format = 0;
   if (table != NULL) {
      const uint8_t *bytes = table;

      video_submit_format =
         (uint32_t)bytes[8] | ((uint32_t)bytes[9] << 8);
   }
   if (table != NULL && table_bytes <= sizeof(video_submit_table))
      memcpy(video_submit_table, table, table_bytes);
   fake_video_op("%s submit", d3d12_video_role_name(role));
   AcquireSRWLockExclusive(&video_op_lock);
   index = fake_video_job_fence_of_role(role);
   if (index >= 0)
      video_job_fence_value[index] = video_job_fence;
   fake_video_changed_locked();
   ReleaseSRWLockExclusive(&video_op_lock);
   if (out_fence != NULL)
      *out_fence = video_job_fence;
   return S_OK;
}

static HRESULT
fake_video_group_gpu_wait(void *group, enum d3d12_video_role role,
                          enum d3d12_video_fence_select which_fence,
                          uint64_t value)
{
   if (fake_group_find(group) == NULL)
      return E_FAIL;
   fake_video_op("%s wait %s>=%llu", d3d12_video_role_name(role),
                 fake_video_fence_name(which_fence),
                 (unsigned long long)value);
   return S_OK;
}

/* 在角色的上下文上 GPU 等一条 PanVK 队列的完成时间线（保留资源的初始化点）：记一条
 * 操作串 `MAIN wait queue 0xa0>=7`（队列按指针的十六进制写）。point 为 0 时与真实
 * 后端相同、不记；注入了失败码时照记一条，再回它。 */
static HRESULT fail_video_gpu_wait_queue_hr = S_OK;

static HRESULT
fake_video_group_gpu_wait_queue(void *group, enum d3d12_video_role role,
                                void *backend_queue, uint64_t point)
{
   if (fake_group_find(group) == NULL || backend_queue == NULL)
      return E_INVALIDARG;
   if (point == 0)
      return S_OK;
   fake_video_op("%s wait queue 0x%llx>=%llu", d3d12_video_role_name(role),
                 (unsigned long long)(uintptr_t)backend_queue,
                 (unsigned long long)point);
   return fail_video_gpu_wait_queue_hr;
}

void
d3d12_fake_backend_fail_video_gpu_wait_queue(long hr)
{
   fail_video_gpu_wait_queue_hr = (HRESULT)hr;
}

static HRESULT
fake_video_group_gpu_signal(void *group, enum d3d12_video_role role,
                            enum d3d12_video_fence_select which_fence,
                            uint64_t value)
{
   int index;

   if (fake_group_find(group) == NULL)
      return E_FAIL;
   fake_video_op("%s signal %s=%llu", d3d12_video_role_name(role),
                 fake_video_fence_name(which_fence),
                 (unsigned long long)value);
   index = fake_video_group_fence_index(which_fence);
   if (index >= 0) {
      AcquireSRWLockExclusive(&video_op_lock);
      video_group_fence_value[index] = value;
      fake_video_changed_locked();
      ReleaseSRWLockExclusive(&video_op_lock);
   }
   return S_OK;
}

static uint64_t
fake_video_group_fence_read(void *group,
                            enum d3d12_video_fence_select which_fence)
{
   int index;
   uint64_t value;

   if (fake_group_find(group) == NULL)
      return 0;
   index = fake_video_group_fence_index(which_fence);
   if (index < 0)
      return 0;
   AcquireSRWLockExclusive(&video_op_lock);
   value = video_group_fence_value[index];
   ReleaseSRWLockExclusive(&video_op_lock);
   return value;
}

static HRESULT
fake_video_companion_submit(void *group, void *const *cmdbufs, uint32_t count,
                            enum d3d12_video_fence_select which_wait_fence,
                            uint64_t wait_value, uint64_t signal_value)
{
   int index;

   (void)cmdbufs;
   if (fake_group_find(group) == NULL)
      return E_FAIL;
   fake_video_op("COMPANION wait %s>=%llu",
                 fake_video_fence_name(which_wait_fence),
                 (unsigned long long)wait_value);
   fake_video_op("COMPANION submit %u", (unsigned)count);
   fake_video_op("COMPANION signal Q=%llu", (unsigned long long)signal_value);
   index = fake_video_group_fence_index(D3D12_VIDEO_FENCE_COMPANION_DONE);
   if (index >= 0) {
      AcquireSRWLockExclusive(&video_op_lock);
      video_group_fence_value[index] = signal_value;
      fake_video_changed_locked();
      ReleaseSRWLockExclusive(&video_op_lock);
   }
   return S_OK;
}

/* 延后段的 CPU 信号：只接受三条组栅栏，与真后端同一口径。 */
static HRESULT
fake_video_group_cpu_signal(void *group,
                            enum d3d12_video_fence_select which_fence,
                            uint64_t value)
{
   int index;

   if (fake_group_find(group) == NULL)
      return E_FAIL;
   index = fake_video_group_fence_index(which_fence);
   if (index < 0)
      return E_INVALIDARG;
   fake_video_op("cpu signal %s=%llu", fake_video_fence_name(which_fence),
                 (unsigned long long)value);
   AcquireSRWLockExclusive(&video_op_lock);
   video_group_fence_value[index] = value;
   fake_video_changed_locked();
   ReleaseSRWLockExclusive(&video_op_lock);
   return S_OK;
}

/* 延后段的 CPU 等：等到值或超时。真的等，多线程用例靠它同步（拆队列时先由排空
 * 信号 X，任务里的等才返回）。timeout_ms 为 D3D12_VIDEO_CPU_WAIT_INFINITE 时
 * 不设上限。 */
static HRESULT
fake_video_group_cpu_wait(void *group,
                          enum d3d12_video_fence_select which_fence,
                          uint64_t value, uint32_t timeout_ms)
{
   uint64_t deadline = timeout_ms == D3D12_VIDEO_CPU_WAIT_INFINITE
                          ? UINT64_MAX
                          : (uint64_t)GetTickCount64() + timeout_ms;

   if (fake_group_find(group) == NULL)
      return E_FAIL;
   fake_video_op("cpu wait %s>=%llu", fake_video_fence_name(which_fence),
                 (unsigned long long)value);
   if (fail_group_cpu_wait_hr != S_OK)
      return fail_group_cpu_wait_hr;

   AcquireSRWLockExclusive(&video_op_lock);
   while (fake_video_fence_value_locked(which_fence) < value) {
      if (timeout_ms == D3D12_VIDEO_CPU_WAIT_INFINITE) {
         SleepConditionVariableSRW(&video_op_cv, &video_op_lock, INFINITE, 0);
      } else {
         uint64_t now = (uint64_t)GetTickCount64();
         DWORD left;

         if (now >= deadline) {
            ReleaseSRWLockExclusive(&video_op_lock);
            return DXGI_ERROR_WAIT_TIMEOUT;
         }
         left = (DWORD)(deadline - now);
         if (!SleepConditionVariableSRW(&video_op_cv, &video_op_lock, left, 0) &&
             GetLastError() == ERROR_TIMEOUT &&
             fake_video_fence_value_locked(which_fence) < value) {
            ReleaseSRWLockExclusive(&video_op_lock);
            return DXGI_ERROR_WAIT_TIMEOUT;
         }
      }
   }
   ReleaseSRWLockExclusive(&video_op_lock);
   return S_OK;
}

/* 延后段的暂存块：一块静态缓冲，交回的 GPU 地址按固定基址。暂存块不记操作串。 */
static _Alignas(16) unsigned char fake_scratch[D3D12_FAKE_BACKEND_VIDEO_SCRATCH];

static HRESULT
fake_video_scratch_create(void *group, uint64_t bytes, void **out_cpu,
                          uint64_t *out_gpu_va, void **out_handle)
{
   if (fake_group_find(group) == NULL || bytes == 0 ||
       bytes > sizeof(fake_scratch) || out_cpu == NULL || out_gpu_va == NULL ||
       out_handle == NULL)
      return E_INVALIDARG;
   *out_cpu = fake_scratch;
   *out_gpu_va = D3D12_FAKE_BACKEND_VIDEO_SCRATCH_VA;
   *out_handle = fake_scratch;
   return S_OK;
}

static void
fake_video_scratch_destroy(void *group, void *handle)
{
   (void)group;
   (void)handle;
}

/* W 专用队列的两项：提交记一条操作串 `WORKER submit <count>` 并按次序交出从 1 起
 * 每次加 1 的点；CPU 等一个点记一条 `WORKER wait point>=<n>` 并立即回成功（假后端
 * 不模拟执行）。两处都可注入失败：第 nth 次调用（从 1 起，nth 为 0 或负数时每一次）
 * 回注入的码。提交失败时点不前进（与 PanVK 的提交同一口径）。 */
static unsigned worker_submit_calls;
static unsigned worker_wait_calls;
static uint64_t worker_queue_point;
static HRESULT fail_worker_submit_hr = S_OK;
static int fail_worker_submit_nth;
static HRESULT fail_worker_wait_hr = S_OK;
static int fail_worker_wait_nth;

static HRESULT
fake_video_worker_queue_submit(void *group, void *const *cmdbufs, uint32_t count,
                               uint64_t *out_point)
{
   if (out_point != NULL)
      *out_point = 0;
   if (fake_group_find(group) == NULL || cmdbufs == NULL || count == 0 ||
       out_point == NULL)
      return E_INVALIDARG;
   fake_video_op("WORKER submit %u", (unsigned)count);
   worker_submit_calls++;
   if (fail_worker_submit_hr != S_OK &&
       (fail_worker_submit_nth <= 0 ||
        (unsigned)fail_worker_submit_nth == worker_submit_calls))
      return fail_worker_submit_hr;
   worker_queue_point++;
   *out_point = worker_queue_point;
   return S_OK;
}

static HRESULT
fake_video_worker_queue_wait(void *group, uint64_t point, uint32_t timeout_ms)
{
   (void)timeout_ms;
   if (fake_group_find(group) == NULL)
      return E_INVALIDARG;
   /* 点 0 是空操作：与真后端同一口径，不进等待、不记操作串。 */
   if (point == 0)
      return S_OK;
   fake_video_op("WORKER wait point>=%llu", (unsigned long long)point);
   worker_wait_calls++;
   if (fail_worker_wait_hr != S_OK &&
       (fail_worker_wait_nth <= 0 ||
        (unsigned)fail_worker_wait_nth == worker_wait_calls))
      return fail_worker_wait_hr;
   return S_OK;
}

void
d3d12_fake_backend_set_video_job_fence(uint64_t value)
{
   video_job_fence = value;
}

/* VDPU121 的七项作业计数：按调用次序取注入的快照，取完之后一直用最后一项；没有
 * 注入时按调用次数递增（ok 与 start 每次加 1，模拟每一次提交都正常执行），公共层
 * 因此判出"没有落在复位窗口内"。调用次数照记，用例按它核对旧格式每帧读两次（提交
 * 前与栅栏到点后）。失败注入回注入的码（旧格式按计数不可用处理）。这一项可整体
 * 摘掉（v121_counts 置空），用例据此核对"后端没有这一项"的一支。 */
static struct d3d12_video_v121_counts fake_v121_counts_list[8];
static unsigned fake_v121_counts_entries;
static unsigned fake_v121_counts_calls;
static HRESULT fail_v121_counts_hr = S_OK;

static HRESULT
fake_video_v121_counts(struct d3d12_device *dev,
                       struct d3d12_video_v121_counts *out)
{
   unsigned index;

   (void)dev;
   if (out == NULL)
      return E_INVALIDARG;
   memset(out, 0, sizeof *out);
   fake_v121_counts_calls++;
   if (fail_v121_counts_hr != S_OK)
      return fail_v121_counts_hr;
   if (fake_v121_counts_entries == 0) {
      out->ok = fake_v121_counts_calls;
      out->start = fake_v121_counts_calls;
      return S_OK;
   }
   index = fake_v121_counts_calls - 1u;
   if (index >= fake_v121_counts_entries)
      index = fake_v121_counts_entries - 1u;
   *out = fake_v121_counts_list[index];
   return S_OK;
}

void
d3d12_fake_backend_set_video_group_fence(
   enum d3d12_video_fence_select which_fence, uint64_t value)
{
   int index = fake_video_group_fence_index(which_fence);

   if (index < 0)
      return;
   AcquireSRWLockExclusive(&video_op_lock);
   video_group_fence_value[index] = value;
   fake_video_changed_locked();
   ReleaseSRWLockExclusive(&video_op_lock);
}

uint64_t
d3d12_fake_backend_video_group_fence(
   enum d3d12_video_fence_select which_fence)
{
   int index = fake_video_group_fence_index(which_fence);
   uint64_t value = 0;

   if (index < 0)
      return 0;
   AcquireSRWLockExclusive(&video_op_lock);
   value = video_group_fence_value[index];
   ReleaseSRWLockExclusive(&video_op_lock);
   return value;
}

unsigned
d3d12_fake_backend_video_changes(void)
{
   unsigned count;

   AcquireSRWLockExclusive(&video_op_lock);
   count = video_change_count;
   ReleaseSRWLockExclusive(&video_op_lock);
   return count;
}

int
d3d12_fake_backend_video_wait_change(unsigned seen, unsigned timeout_ms)
{
   ULONGLONG deadline = GetTickCount64() + timeout_ms;
   int changed;

   AcquireSRWLockExclusive(&video_op_lock);
   while (video_change_count == seen) {
      ULONGLONG now = GetTickCount64();

      if (now >= deadline)
         break;
      SleepConditionVariableSRW(&video_op_cv, &video_op_lock,
                                (DWORD)(deadline - now), 0);
   }
   changed = video_change_count != seen;
   ReleaseSRWLockExclusive(&video_op_lock);
   return changed;
}

int
d3d12_fake_backend_video_op_count(void)
{
   int count;

   AcquireSRWLockExclusive(&video_op_lock);
   count = video_op_count;
   ReleaseSRWLockExclusive(&video_op_lock);
   return count;
}

const char *
d3d12_fake_backend_video_op(int i)
{
   /* 记录在写入之后不再改动：不持锁返回串的指针（调用方在 count 之内读）。 */
   return i >= 0 && i < video_op_count && i < D3D12_FAKE_BACKEND_VIDEO_OPS
             ? video_ops[i]
             : NULL;
}

uint32_t
d3d12_fake_backend_video_submit_bytes(void)
{
   return video_submit_table_bytes;
}

uint32_t
d3d12_fake_backend_video_submit_format(void)
{
   return video_submit_format;
}

uint32_t
d3d12_fake_backend_video_submit_reg(uint32_t reg)
{
   const uint8_t *table = video_submit_table;
   uint32_t count, i;

   if (video_submit_table_bytes < 16u ||
       video_submit_table_bytes > (uint32_t)sizeof video_submit_table)
      return 0;
   /* 头 16 字节的最后两项是格式与条目数（条目在偏移 16，每项 8 字节，寄存器在
    * 项首的 16 位、值是低 32 位）。 */
   count = (uint32_t)table[10] | ((uint32_t)table[11] << 8);
   if (count > 2048u)
      count = 2048u;
   for (i = 0; i < count; ++i) {
      const uint8_t *entry = table + 16u + (size_t)i * 8u;

      if (((uint32_t)entry[0] | ((uint32_t)entry[1] << 8)) == reg * 4u)
         return (uint32_t)entry[4] | ((uint32_t)entry[5] << 8) |
                ((uint32_t)entry[6] << 16) | ((uint32_t)entry[7] << 24);
   }
   return 0;
}

uint32_t
d3d12_fake_backend_video_table_value_count(uint32_t value)
{   uint32_t i, count, values = 0;

   if (video_submit_table_bytes != FAKE_VIDEO_ENC_PRIV_BYTES)
      return 0;
   count = (uint32_t)video_submit_table[10] |
           ((uint32_t)video_submit_table[11] << 8);
   for (i = 0; i < count && i < 2048u; ++i) {
      const uint8_t *entry = video_submit_table + 16u + (size_t)i * 8u;

      if (((uint32_t)entry[4] | ((uint32_t)entry[5] << 8) |
           ((uint32_t)entry[6] << 16) | ((uint32_t)entry[7] << 24)) == value)
         values++;
   }
   return values;
}

struct d3d12_video_backend d3d12_fake_video_backend = {
   .map32 = fake_video_map32,
   .unmap32 = fake_video_unmap32,
   .group_create = fake_video_group_create,
   .group_destroy = fake_video_group_destroy,
   .group_info = fake_video_group_info,
   .group_submit = fake_video_group_submit,
   .group_gpu_wait = fake_video_group_gpu_wait,
   .group_gpu_signal = fake_video_group_gpu_signal,
   .group_fence_read = fake_video_group_fence_read,
   .companion_submit = fake_video_companion_submit,
   .group_cpu_signal = fake_video_group_cpu_signal,
   .group_cpu_wait = fake_video_group_cpu_wait,
   .scratch_create = fake_video_scratch_create,
   .scratch_destroy = fake_video_scratch_destroy,
   .worker_queue_submit = fake_video_worker_queue_submit,
   .worker_queue_wait = fake_video_worker_queue_wait,
   .v121_counts = fake_video_v121_counts,
   .group_gpu_wait_queue = fake_video_group_gpu_wait_queue,
   /* 编码执行两项与 IEP2 四项直接装真函数：与改成经子表调用之前前端直调的是同一个，
    * 单测走到的代码不变。 */
   .enc_encode_frame = d3d12_video_enc_exec_encode_frame,
   .enc_resolve_metadata = d3d12_video_enc_exec_resolve_metadata,
   .iep2_proc_destroy = d3d12_vp_iep2_proc_destroy,
   .iep2_session_get = d3d12_vp_iep2_session_get,
   .iep2_session_get_resources = d3d12_vp_iep2_session_get_resources,
   .iep2_seg_begin = d3d12_video_vp_iep2_seg_begin,
};

/* VDPU121 计数的注入：list 里的快照按调用次序交回（至多 8 项，取完一直用最后
 * 一项），count 为 0 时恢复全 0 的快照。present 为假时把这一项从子表里摘掉，
 * 模拟早期或裁剪过的后端。 */
void
d3d12_fake_backend_set_video_v121_counts(
   const struct d3d12_video_v121_counts *list, unsigned count)
{
   if (count > 8u)
      count = 8u;
   if (count != 0u && list != NULL)
      memcpy(fake_v121_counts_list, list,
             count * sizeof fake_v121_counts_list[0]);
   fake_v121_counts_entries = list != NULL ? count : 0u;
}

void
d3d12_fake_backend_fail_video_v121_counts(long hr)
{
   fail_v121_counts_hr = (HRESULT)hr;
}

unsigned
d3d12_fake_backend_video_v121_count_calls(void)
{
   return fake_v121_counts_calls;
}

void
d3d12_fake_backend_set_video_v121_counts_present(bool present)
{
   d3d12_fake_video_backend.v121_counts = present ? fake_video_v121_counts : NULL;
}


void
d3d12_fake_backend_fail_video_worker_submit(int nth, long hr)
{
   fail_worker_submit_nth = nth;
   fail_worker_submit_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_video_worker_wait(int nth, long hr)
{
   fail_worker_wait_nth = nth;
   fail_worker_wait_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_video_map32(int nth, long hr)
{
   fail_video_map32_nth = nth;
   fail_video_map32_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_video_map32_va(uint64_t va)
{
   video_map32_va = va;
}

int
d3d12_fake_backend_video_call_count(void)
{
   return video_call_count;
}

const struct d3d12_fake_backend_video_call *
d3d12_fake_backend_video_call(int i)
{
   return i >= 0 && i < video_call_count && i < D3D12_FAKE_BACKEND_VIDEO_CALLS
             ? &video_calls[i]
             : NULL;
}

/* d3d12_fake_backend_reset 里清本族状态的两段，原样搬来、次序不变；核心的 reset
 * 在末尾调它。 */
void
d3d12_fake_video_reset(void)
{
   worker_queue_point = 0;
   worker_submit_calls = 0;
   worker_wait_calls = 0;
   fail_worker_submit_nth = 0;
   fail_worker_submit_hr = S_OK;
   fail_worker_wait_nth = 0;
   fail_worker_wait_hr = S_OK;
   fake_v121_counts_entries = 0;
   fake_v121_counts_calls = 0;
   fail_v121_counts_hr = S_OK;
   d3d12_fake_video_backend.v121_counts = fake_video_v121_counts;
   fail_video_gpu_wait_queue_hr = S_OK;
   video_call_count = 0;
   fail_video_map32_nth = 0;
   fail_video_map32_hr = S_OK;
   video_map32_calls = 0;
   video_map32_successes = 0;
   video_map32_va = 0;
   group_call_count = 0;
   memset(&group_stats, 0, sizeof(group_stats));
   memset(fake_groups, 0, sizeof(fake_groups));
   fail_group_step = 0;
   fail_group_hr = S_OK;
   fail_group_cpu_wait_hr = S_OK;
   AcquireSRWLockExclusive(&video_op_lock);
   video_op_count = 0;
   memset(video_ops, 0, sizeof(video_ops));
   video_job_fence = D3D12_FAKE_BACKEND_VIDEO_JOB_FENCE;
   video_submit_table_bytes = 0;
   video_submit_format = 0;
   memset(video_group_fence_value, 0, sizeof(video_group_fence_value));
   memset(video_job_fence_value, 0, sizeof(video_job_fence_value));
   fake_video_changed_locked();
   ReleaseSRWLockExclusive(&video_op_lock);
}
