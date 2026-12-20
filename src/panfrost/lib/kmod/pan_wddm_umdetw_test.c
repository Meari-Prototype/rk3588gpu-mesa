/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 分配日志（provider Microsoft-Windows-D3DUmdLogging）的 PC 单测
 * （meson test，仅 x64 host）。
 *
 * 写法照已有的 kmod 单测（pan_wddm_xport_d3dddi_test.c）：把实现 .c 直接
 * #include 进本 TU（文件末尾），ETW 的三个入口（EventRegister / EventWrite /
 * EventUnregister）由本文件给出假实现——真实现要链 advapi32，而且没法核对事件
 * 序列。
 *
 * 覆盖：
 *   A. 描述符与负载：GUID 逐字段核对；事件 1/2/3 的
 *      Id/Version/Channel/Level/Opcode/Task/Keyword 逐字段核对；负载 40 字节、
 *      六个字段的偏移与取值逐一核对；改标签打"事件 3（旧值）+ 事件 1（新值）"，
 *      值没变不打。
 *   B. 注册计数：嵌套 register 只注册一次；计数回 0 才注销；注销后建删不写事件，
 *      但登记表照旧维护；多余的 unregister 不重复注销；EventRegister 失败时
 *      句柄留 0、不写事件。
 *   C. 开关：没开会话时建分配只登记不写事件；会话关键字不含 0x1 时也不置位；
 *      没设关键字时置位；DISABLE 关；rundown 不看开关；未知控制码不动状态。
 *   D. 真实取值：SDK 的 Semantic 全部取值（含"未定/未指定"的 0 与全 1、自定范围
 *      两端 5 与 0xFFFF）与 Usage 的位组合原样透传到负载
 *      [SDK: um/umdprovider.h]；句柄与大小的边界值。
 *   E. 并发：4 个线程反复建删分配，另一个线程用同一道闸门起运行、一直 rundown
 *      到建删线程全部退出——两者真正重叠，按句柄的 1→3 状态机成立、事件 2 的
 *      条数大于 0 且每条都对应存续中的记录、每次 rundown 里同一条记录不重复、
 *      线程停下后表空且不再有事件 2。结论不依赖调度快慢：rundown 只在建删有了
 *      新进展（或下面的一次请求）之后才做下一次，次数不超过建立总数加 2，事件
 *      总数因此有固定上界，放得进假后端的容量；"rundown 撞上存续中的记录"由
 *      0 号线程在第一条记录存续期间等两次 rundown 做完来保证，不靠恰好交错。
 *   F. 注册时同步回调：注册线程上同步运行一次 ENABLE + CAPTURE_STATE
 *      [推断]。注册若持登记表锁，rundown 就是自锁死。
 * 文档：D12-INTG-ETW
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "c11/threads.h"
#include "util/macros.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"

/* 单测是"实现"的一份 TU：头里只对这个宏声明三个 ETW 入口，假实现要覆盖它们 */
#define PAN_UMDETW_IMPL
#include "pan_wddm_umdetw.h"

#define FAKE_REGHANDLE 0x5aa5c0de5aa5c0deull
#define MAX_EVENTS     65536
#define NTHREADS       4
/* 每线程的建删轮数 */
#define NITER          1000
/* 并发段 rundown 次数的上界：每次 rundown 之前建删要有新的建立（至多
 * NTHREADS × NITER 次），另加 0 号线程请求的 2 次。 */
#define MAX_RUNDOWNS   (NTHREADS * NITER + 2)
/* 并发段事件总数的上界：每次建删两条（事件 1 与 3），每次 rundown 至多每线程
 * 一条事件 2。必须放得进假后端，否则记满就丢、判据失效。 */
#define MAX_CONCURRENT_EVENTS (2 * NTHREADS * NITER + NTHREADS * MAX_RUNDOWNS)
static_assert(MAX_CONCURRENT_EVENTS <= MAX_EVENTS,
              "the concurrency case must fit the fake event buffer");

/* 一条被记下的事件：描述符七个字段 + 负载（假的 EventWrite 按数据描述符的次序
 * 把字节拼起来，与 ETW 在采集文件里落的字节相同） */
struct evt {
   uint16_t id;
   uint8_t version;
   uint8_t channel;
   uint8_t level;
   uint8_t opcode;
   uint16_t task;
   uint64_t keyword;
   uint64_t reg_handle;
   uint32_t n_data;
   uint32_t payload_size;
   uint8_t payload[64];
};

static struct {
   simple_mtx_t lock;
   struct evt ev[MAX_EVENTS];
   unsigned count;
   unsigned dropped;
   unsigned register_calls;
   unsigned unregister_calls;
   uint32_t register_err;
   uint32_t write_err;      /* 非 0 时 EventWrite 回这个错，事件不落地 */
   pan_umdetw_enable_cb cb;
   void *cb_ctx;
   bool guid_ok;
   /* 照 ETW 的行为：注册成功时在这个线程上同步回调一次 ENABLE 与 CAPTURE_STATE */
   bool sync_callback_on_register;
} fake = { .lock = SIMPLE_MTX_INITIALIZER };

/* provider GUID a688ee40-d8d9-4736-b6f9-6b74935ba3b1 [SDK: um/umdetw.h] */
static const uint8_t expect_guid_d4[8] = { 0xb6, 0xf9, 0x6b, 0x74,
                                           0x93, 0x5b, 0xa3, 0xb1 };

/* ---- 假的 ETW 入口 ---------------------------------------------------- */

uint32_t PAN_UMDETW_API
EventRegister(const struct pan_umdetw_guid *provider_id,
              pan_umdetw_enable_cb enable_callback,
              const void *callback_context, uint64_t *reg_handle)
{
   fake.register_calls++;
   fake.guid_ok = provider_id != NULL &&
                  provider_id->d1 == 0xa688ee40u &&
                  provider_id->d2 == 0xd8d9u &&
                  provider_id->d3 == 0x4736u &&
                  memcmp(provider_id->d4, expect_guid_d4, 8) == 0;
   fake.cb = enable_callback;
   fake.cb_ctx = (void *)callback_context;

   if (fake.register_err != 0)
      return fake.register_err;

   /* 句柄先给出来再回调：ETW 就是这样（回调里要能写事件） */
   *reg_handle = FAKE_REGHANDLE;

   if (fake.sync_callback_on_register && enable_callback != NULL) {
      enable_callback(provider_id, 1 /* ENABLE_PROVIDER */, 0, 0x1, 0, NULL, NULL);
      enable_callback(provider_id, 2 /* CAPTURE_STATE */, 0, 0x1, 0, NULL, NULL);
   }
   return 0;
}

uint32_t PAN_UMDETW_API
EventUnregister(uint64_t reg_handle)
{
   (void)reg_handle;
   fake.unregister_calls++;
   return 0;
}

uint32_t PAN_UMDETW_API
EventWrite(uint64_t reg_handle, const struct pan_umdetw_event_desc *desc,
           uint32_t data_count, const struct pan_umdetw_data_desc *data)
{
   struct evt *e;
   uint32_t off = 0;
   unsigned i;

   if (fake.write_err != 0)
      return fake.write_err;

   simple_mtx_lock(&fake.lock);
   if (fake.count >= MAX_EVENTS) {
      fake.dropped++;   /* 记满就丢；判据里查 dropped == 0 */
      simple_mtx_unlock(&fake.lock);
      return 0;
   }

   e = &fake.ev[fake.count++];
   memset(e, 0, sizeof(*e));
   e->id = desc->id;
   e->version = desc->version;
   e->channel = desc->channel;
   e->level = desc->level;
   e->opcode = desc->opcode;
   e->task = desc->task;
   e->keyword = desc->keyword;
   e->reg_handle = reg_handle;
   e->n_data = data_count;

   for (i = 0; i < data_count; i++) {
      if (off + data[i].size > sizeof(e->payload))
         break;
      memcpy(e->payload + off, (const void *)(uintptr_t)data[i].ptr, data[i].size);
      off += data[i].size;
   }
   e->payload_size = off;

   simple_mtx_unlock(&fake.lock);
   return 0;
}

/* ---- 记录与判据的小工具 ------------------------------------------------ */

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

static void
ev_reset(void)
{
   simple_mtx_lock(&fake.lock);
   fake.count = 0;
   fake.dropped = 0;
   simple_mtx_unlock(&fake.lock);
}

static unsigned
ev_count(void)
{
   unsigned n;

   simple_mtx_lock(&fake.lock);
   n = fake.count;
   simple_mtx_unlock(&fake.lock);
   return n;
}

static struct evt
ev_at(unsigned i)
{
   struct evt e;

   simple_mtx_lock(&fake.lock);
   e = (i < fake.count) ? fake.ev[i] : (struct evt){ 0 };
   simple_mtx_unlock(&fake.lock);
   return e;
}

static uint64_t
pl_u64(const struct evt *e, unsigned off)
{
   uint64_t v;

   memcpy(&v, e->payload + off, sizeof(v));
   return v;
}

static uint32_t
pl_u32(const struct evt *e, unsigned off)
{
   uint32_t v;

   memcpy(&v, e->payload + off, sizeof(v));
   return v;
}

/* 手动传入一次开关回调（= ETW 在会话开始、停止、要状态时做的事） */
static void
fake_control(uint32_t is_enabled, uint64_t match_any_keyword)
{
   CHECK(fake.cb != NULL);
   if (fake.cb != NULL)
      fake.cb(NULL, is_enabled, 0, match_any_keyword, 0, NULL, fake.cb_ctx);
}

/* 触发一次 rundown，并核对这一次里同一条记录没有被打两次（判据要求 0）。 */
static unsigned
fake_capture_state(void)
{
   unsigned i, j, i0, i1, dup = 0;

   simple_mtx_lock(&fake.lock);
   i0 = fake.count;
   simple_mtx_unlock(&fake.lock);

   fake_control(PAN_UMDETW_CONTROL_CAPTURE_STATE, 0x1);

   simple_mtx_lock(&fake.lock);
   i1 = fake.count;
   for (i = i0; i < i1; i++) {
      if (fake.ev[i].id != PAN_UMDETW_EVENT_RUNDOWN)
         continue;
      for (j = i + 1; j < i1; j++) {
         if (fake.ev[j].id == PAN_UMDETW_EVENT_RUNDOWN &&
             memcmp(fake.ev[i].payload + 8, fake.ev[j].payload + 8, 8) == 0)
            dup++;
      }
   }
   simple_mtx_unlock(&fake.lock);

   return dup;
}

/* ---- E 的并发用例 ------------------------------------------------------ */

struct churn {
   thrd_t thread;
   struct pan_wddm_umdetw_rec rec;
   uint64_t h_d3d;
   uint64_t h_dxg;
   uint32_t semantic;
   unsigned maps;
   unsigned unmaps;
   /* 为真的线程在第一条记录存续期间请求并等完两次 rundown */
   bool wait_for_rundown;
};

/* 并发段的闸门与记账：建删线程与 rundown 线程等同一道闸门放行，rundown 一直运行
 * 到建删线程全部退出。rundown 每做一次之前要看到建删有新进展（progress 变了）或
 * 有未办的请求（requested），否则只让出 CPU：建删线程被调度得慢时 rundown 不会
 * 空转出无数次事件 2。 */
static struct {
   int go;             /* 0 = 闸门关着 */
   int churn_done;     /* 已退出的建删线程数 */
   unsigned progress;  /* 建删线程建立过的记录总数 */
   unsigned requested; /* 还没做的、0 号线程请求的 rundown 次数 */
   unsigned rundowns;  /* rundown 线程做完的次数 */
   unsigned dups;      /* 各次 rundown 内重复打出的记录条数（判据要求 0） */
} gate;

static int
churn_main(void *arg)
{
   struct churn *c = arg;
   unsigned i;

   /* 等闸门：和 rundown 线程同时起运行，才有重叠 */
   while (p_atomic_read(&gate.go) == 0)
      thrd_yield();

   for (i = 0; i < NITER; i++) {
      pan_wddm_umdetw_map(&c->rec, c->h_d3d, c->h_dxg, 0, 0x1000u + i, 0,
                          c->semantic);
      c->maps++;
      p_atomic_inc(&gate.progress);
      if (c->wait_for_rundown && i == 0) {
         /* 记录存续期间请求两次 rundown 并等它们做完。读 r0 在建立之后：第
          * r0 + 1 次可能在建立之前就已开始，第 r0 + 2 次一定在读 r0 之后开始，
          * 它的事件 2 必然含这条记录。 */
         const unsigned r0 = p_atomic_read(&gate.rundowns);

         p_atomic_add(&gate.requested, 2u);
         while (p_atomic_read(&gate.rundowns) < r0 + 2u)
            thrd_yield();
      }
      /* 记录在表里多待一个调度点：rundown 线程有机会在它存续期间拿到表锁 */
      thrd_yield();
      pan_wddm_umdetw_unmap(&c->rec);
      c->unmaps++;
   }

   p_atomic_inc(&gate.churn_done);
   return 0;
}

static int
rundown_main(void *arg)
{
   (void)arg;

   while (p_atomic_read(&gate.go) == 0)
      thrd_yield();

   /* 循环到建删线程全部退出。每次 rundown 之前要有新进展或未办的请求，否则只
    * 让出 CPU；每轮都让出，不让 rundown 独吞表锁（否则建删线程饿死）。 */
   unsigned last = 0;
   while (p_atomic_read(&gate.churn_done) < NTHREADS) {
      const unsigned now = p_atomic_read(&gate.progress);

      if (now != last) {
         last = now;
      } else if (p_atomic_read(&gate.requested) != 0) {
         p_atomic_dec(&gate.requested);
      } else {
         thrd_yield();
         continue;
      }
      gate.dups += fake_capture_state();
      p_atomic_inc(&gate.rundowns);
      thrd_yield();
   }

   return 0;
}

/* 并发段用到的句柄 → 下标（0x5000 + t）；不是本段的返回 -1 */
static int
churn_index(uint64_t h_dxg)
{
   unsigned t;

   for (t = 0; t < NTHREADS; t++) {
      if (h_dxg == 0x5000u + t)
         return (int)t;
   }
   return -1;
}

int
main(void)
{
   struct pan_wddm_umdetw_rec rec, rec2;
   struct churn ch[NTHREADS];
   struct evt e;
   thrd_t rd_thread;
   bool live[NTHREADS] = { false };
   unsigned i, t, idx, base = 0, n2 = 0, maps = 0, unmaps = 0, total = 0;
   int rc, res;
   /* UMDETW_ALLOCATION_SEMANTIC [SDK: um/umdprovider.h]：0 = NONE（未指定）、
    * 1～4 系统定义、5 = DRIVER_OTHER_MIN、0xFFFF = DRIVER_OTHER_MAX；
    * 另加两个超范围值（未定） */
   static const uint32_t semantics[] = {
      0, 1, 2, 3, 4, 5, 0xFFFF, 0x10000, 0xFFFFFFFFu,
   };
   /* UMDETW_ALLOCATION_USAGE 的位 [SDK: um/umdprovider.h]：0（未定）、
    * 位 0 Packed、位 1 Renamed、位 2～15 保留、位 16～31 驱动自用 */
   static const uint32_t usages[] = {
      0, 1, 2, 3, 0x0000FFFCu, 0xFFFF0000u, 0xFFFFFFFFu,
   };

   pan_wddm_umdetw_rec_init(&rec);
   pan_wddm_umdetw_rec_init(&rec2);

   /* ---- A. 注册、GUID、开关初值 ---- */
   pan_wddm_umdetw_register();
   CHECK(fake.register_calls == 1);
   CHECK(fake.guid_ok);
   CHECK(pan_wddm_umdetw_register_count() == 1);
   CHECK(!pan_wddm_umdetw_enabled());   /* 还没有会话 */
   ev_reset();

   /* 没开会话时建分配：只登记，不拼负载（C 条） */
   pan_wddm_umdetw_map(&rec, 0x11, 0x40000011u, 0, 4096,
                       PAN_UMDETW_USAGE_PACKED, PAN_UMDETW_SEMANTIC_DMA_BUFFER);
   CHECK(ev_count() == 0);
   CHECK(pan_wddm_umdetw_live_count() == 1);

   /* 开会话（关键字含 0x1）→ rundown 报出那一条：事件 2 的描述符与负载 */
   fake_control(PAN_UMDETW_CONTROL_ENABLE_PROVIDER, 0x1);
   CHECK(pan_wddm_umdetw_enabled());
   CHECK(fake_capture_state() == 0);
   CHECK(ev_count() == 1);
   e = ev_at(0);
   /* RundownAllocationEvent = {0x2, 0x0, 0x10, 0x0, 0x3, 0x1, 0x8000000000000001}
    * [SDK: um/umdetw.h] */
   CHECK(e.id == 0x2 && e.version == 0x0 && e.channel == 0x10 && e.level == 0x0 &&
         e.opcode == 0x3 && e.task == 0x1 &&
         e.keyword == 0x8000000000000001ull);
   CHECK(e.n_data == 6 && e.payload_size == PAN_UMDETW_PAYLOAD_SIZE);
   CHECK(e.reg_handle == FAKE_REGHANDLE);
   CHECK(pl_u64(&e, 0) == 0x11u && pl_u64(&e, 8) == 0x40000011u &&
         pl_u64(&e, 16) == 0 && pl_u64(&e, 24) == 4096 &&
         pl_u32(&e, 32) == PAN_UMDETW_USAGE_PACKED &&
         pl_u32(&e, 36) == PAN_UMDETW_SEMANTIC_DMA_BUFFER);

   /* 解除：事件 3 传同一组参数。
    * UnmapAllocationEvent = {0x3, 0x0, 0x10, 0x0, 0x2, 0x1, 0x8000000000000001}
    * [SDK: um/umdetw.h] */
   ev_reset();
   pan_wddm_umdetw_unmap(&rec);
   CHECK(ev_count() == 1);
   e = ev_at(0);
   CHECK(e.id == 0x3 && e.version == 0x0 && e.channel == 0x10 && e.level == 0x0 &&
         e.opcode == 0x2 && e.task == 0x1 &&
         e.keyword == 0x8000000000000001ull);
   CHECK(e.payload_size == PAN_UMDETW_PAYLOAD_SIZE);
   CHECK(pl_u64(&e, 0) == 0x11u && pl_u64(&e, 8) == 0x40000011u &&
         pl_u64(&e, 16) == 0 && pl_u64(&e, 24) == 4096 &&
         pl_u32(&e, 32) == PAN_UMDETW_USAGE_PACKED &&
         pl_u32(&e, 36) == PAN_UMDETW_SEMANTIC_DMA_BUFFER);
   CHECK(pan_wddm_umdetw_live_count() == 0);

   /* 建立：事件 1。
    * MapAllocationEvent = {0x1, 0x0, 0x10, 0x0, 0x1, 0x1, 0x8000000000000001}
    * [SDK: um/umdetw.h] */
   ev_reset();
   pan_wddm_umdetw_map(&rec, 0x22, 0x40000022u, 0, 0x2000, 0,
                       PAN_UMDETW_SEMANTIC_NONE);
   CHECK(ev_count() == 1);
   e = ev_at(0);
   CHECK(e.id == 0x1 && e.version == 0x0 && e.channel == 0x10 && e.level == 0x0 &&
         e.opcode == 0x1 && e.task == 0x1 &&
         e.keyword == 0x8000000000000001ull);
   CHECK(e.payload_size == PAN_UMDETW_PAYLOAD_SIZE);
   CHECK(pl_u64(&e, 0) == 0x22u && pl_u64(&e, 8) == 0x40000022u &&
         pl_u64(&e, 16) == 0 && pl_u64(&e, 24) == 0x2000 &&
         pl_u32(&e, 32) == 0 && pl_u32(&e, 36) == 0);

   /* 改标签：事件 3（旧值）+ 事件 1（新值）；值没变就不打 */
   ev_reset();
   pan_wddm_umdetw_relabel(&rec, 0x33, PAN_UMDETW_USAGE_RENAMED,
                           PAN_UMDETW_SEMANTIC_CONTEXT_SAVE);
   CHECK(ev_count() == 2);
   e = ev_at(0);
   CHECK(e.id == 0x3 && pl_u64(&e, 0) == 0x22u &&
         pl_u32(&e, 32) == 0 && pl_u32(&e, 36) == 0);
   e = ev_at(1);
   CHECK(e.id == 0x1 && pl_u64(&e, 0) == 0x33u &&
         pl_u32(&e, 32) == PAN_UMDETW_USAGE_RENAMED &&
         pl_u32(&e, 36) == PAN_UMDETW_SEMANTIC_CONTEXT_SAVE);
   ev_reset();
   pan_wddm_umdetw_relabel(&rec, 0x33, PAN_UMDETW_USAGE_RENAMED,
                           PAN_UMDETW_SEMANTIC_CONTEXT_SAVE);
   CHECK(ev_count() == 0);

   /* ---- B. 注册计数 ---- */
   pan_wddm_umdetw_register();
   CHECK(fake.register_calls == 1 && pan_wddm_umdetw_register_count() == 2);
   pan_wddm_umdetw_unregister();
   CHECK(fake.unregister_calls == 0 && pan_wddm_umdetw_register_count() == 1);
   ev_reset();
   pan_wddm_umdetw_unmap(&rec);          /* 还在注册：事件照写 */
   CHECK(ev_count() == 1 && ev_at(0).id == 0x3);

   pan_wddm_umdetw_unregister();         /* 回 0 → 注销 */
   CHECK(fake.unregister_calls == 1 && pan_wddm_umdetw_register_count() == 0);
   CHECK(!pan_wddm_umdetw_enabled());

   /* 注销后的建删：不写事件，但登记表照旧维护 */
   ev_reset();
   pan_wddm_umdetw_map(&rec, 0x44, 0x40000044u, 0, 0x800, 0,
                       PAN_UMDETW_SEMANTIC_UPLOAD_STAGING);
   CHECK(ev_count() == 0 && pan_wddm_umdetw_live_count() == 1);
   pan_wddm_umdetw_unmap(&rec);
   CHECK(ev_count() == 0 && pan_wddm_umdetw_live_count() == 0);

   /* 多余的注销：只记日志，不再调 EventUnregister */
   pan_wddm_umdetw_unregister();
   CHECK(fake.unregister_calls == 1 && pan_wddm_umdetw_register_count() == 0);

   /* 注册失败（EventRegister 回错）：句柄留 0，之后建删都不写事件 */
   fake.register_err = 87;
   pan_wddm_umdetw_register();
   CHECK(pan_wddm_umdetw_register_count() == 1 && fake.register_calls == 2);
   ev_reset();
   pan_wddm_umdetw_map(&rec, 0x55, 0x40000055u, 0, 0x800, 0, 0);
   CHECK(ev_count() == 0);
   pan_wddm_umdetw_unmap(&rec);
   fake.register_err = 0;
   pan_wddm_umdetw_unregister();
   CHECK(fake.unregister_calls == 1);

   pan_wddm_umdetw_register();
   CHECK(fake.register_calls == 3 && pan_wddm_umdetw_register_count() == 1);

   /* ---- C. 开关与关键字 ---- */
   fake_control(PAN_UMDETW_CONTROL_ENABLE_PROVIDER, 0x1);
   CHECK(pan_wddm_umdetw_enabled());

   fake_control(PAN_UMDETW_CONTROL_ENABLE_PROVIDER, 0x2);   /* 不含 0x1 */
   CHECK(!pan_wddm_umdetw_enabled());
   ev_reset();
   pan_wddm_umdetw_map(&rec, 0x66, 0x40000066u, 0, 0x800, 0, 0);
   CHECK(ev_count() == 0);             /* 只登记 */
   CHECK(pan_wddm_umdetw_live_count() == 1);

   fake_control(PAN_UMDETW_CONTROL_ENABLE_PROVIDER, 0x0);   /* 没设关键字 */
   CHECK(pan_wddm_umdetw_enabled());
   CHECK(fake_capture_state() == 0);
   CHECK(ev_count() == 1);
   e = ev_at(0);
   CHECK(e.id == 0x2 && pl_u64(&e, 8) == 0x40000066u);

   fake_control(PAN_UMDETW_CONTROL_DISABLE_PROVIDER, 0);
   CHECK(!pan_wddm_umdetw_enabled());
   ev_reset();
   pan_wddm_umdetw_unmap(&rec);
   CHECK(ev_count() == 0 && pan_wddm_umdetw_live_count() == 0);

   /* 未知控制码（ETW 以后加的）：不动状态、不崩 */
   fake_control(PAN_UMDETW_CONTROL_ENABLE_PROVIDER, 0x1);
   CHECK(pan_wddm_umdetw_enabled());
   fake_control(3, 0);
   CHECK(pan_wddm_umdetw_enabled());
   fake_control(0xFFFFFFFFu, 0);
   CHECK(pan_wddm_umdetw_enabled());

   /* ---- D. 真实取值（SDK 的枚举与位） ---- */
   for (i = 0; i < ARRAY_SIZE(semantics); i++) {
      ev_reset();
      pan_wddm_umdetw_map(&rec, 0, 0x2000u + i, 0, 0x1000, 0, semantics[i]);
      CHECK(ev_count() == 1);
      e = ev_at(0);
      CHECK(e.id == 0x1 && e.payload_size == PAN_UMDETW_PAYLOAD_SIZE);
      CHECK(pl_u64(&e, 0) == 0);                 /* 内部分配：属主 0 */
      CHECK(pl_u32(&e, 32) == 0);
      CHECK(pl_u32(&e, 36) == semantics[i]);      /* 原样透传 */

      ev_reset();
      pan_wddm_umdetw_unmap(&rec);
      CHECK(ev_count() == 1);
      e = ev_at(0);
      CHECK(e.id == 0x3 && pl_u32(&e, 36) == semantics[i]);  /* 解除传同一组参数 */
   }

   for (i = 0; i < ARRAY_SIZE(usages); i++) {
      ev_reset();
      pan_wddm_umdetw_map(&rec, 0x1234, 0x3000u + i, 0x40, 0x2000, usages[i],
                          PAN_UMDETW_SEMANTIC_DRIVER_OTHER_MIN);
      CHECK(ev_count() == 1);
      e = ev_at(0);
      CHECK(pl_u32(&e, 32) == usages[i]);
      CHECK(pl_u32(&e, 36) == PAN_UMDETW_SEMANTIC_DRIVER_OTHER_MIN);
      CHECK(pl_u64(&e, 16) == 0x40 && pl_u64(&e, 24) == 0x2000);
      pan_wddm_umdetw_unmap(&rec);
   }

   /* 句柄与大小的边界：句柄全 1、大小全 1、hD3DAllocation = 0 */
   ev_reset();
   pan_wddm_umdetw_map(&rec, 0, 0xFFFFFFFFu, 0, ~0ull, 0xFFFFFFFFu, 0xFFFFFFFFu);
   e = ev_at(0);
   CHECK(pl_u64(&e, 0) == 0 && pl_u64(&e, 8) == 0xFFFFFFFFu &&
         pl_u64(&e, 24) == ~0ull);
   pan_wddm_umdetw_unmap(&rec);
   CHECK(pan_wddm_umdetw_live_count() == 0);

   /* ---- F. 注册时同步回调（不能持登记表锁，否则这一步自锁死） ---- */
   pan_wddm_umdetw_map(&rec2, 0x77, 0x40000077u, 0, 0x4000, 0,
                       PAN_UMDETW_SEMANTIC_CONTEXT_SAVE);
   pan_wddm_umdetw_unregister();
   CHECK(pan_wddm_umdetw_register_count() == 0);
   ev_reset();
   fake.sync_callback_on_register = true;
   pan_wddm_umdetw_register();
   fake.sync_callback_on_register = false;
   CHECK(pan_wddm_umdetw_register_count() == 1 && pan_wddm_umdetw_enabled());
   CHECK(ev_count() == 1);                       /* 同步 rundown 报出 rec2 */
   e = ev_at(0);
   CHECK(e.id == 0x2 && pl_u64(&e, 8) == 0x40000077u);
   pan_wddm_umdetw_unmap(&rec2);
   CHECK(pan_wddm_umdetw_live_count() == 0);

   /* ---- E. 并发：建删分配（4 线程）与 rundown（独立线程）真正重叠 ---- */
   ev_reset();
   memset(&gate, 0, sizeof(gate));
   for (t = 0; t < NTHREADS; t++) {
      memset(&ch[t], 0, sizeof(ch[t]));
      pan_wddm_umdetw_rec_init(&ch[t].rec);
      ch[t].h_d3d = 0x9000u + t;
      ch[t].h_dxg = 0x5000u + t;
      ch[t].semantic = PAN_UMDETW_SEMANTIC_DRIVER_OTHER_MIN + t;
      ch[t].wait_for_rundown = t == 0;
      rc = thrd_create(&ch[t].thread, churn_main, &ch[t]);
      CHECK(rc == thrd_success);
   }

   /* rundown 放独立线程：与建删线程等同一道闸门，运行到建删线程全部退出为止 */
   rc = thrd_create(&rd_thread, rundown_main, NULL);
   CHECK(rc == thrd_success);
   p_atomic_set(&gate.go, 1);            /* 放行：两边同时起运行 */

   rc = thrd_join(rd_thread, &res);
   CHECK(rc == thrd_success);

   for (t = 0; t < NTHREADS; t++) {
      res = -1;
      rc = thrd_join(ch[t].thread, &res);
      CHECK(rc == thrd_success && res == 0);
      CHECK(ch[t].maps == NITER && ch[t].unmaps == NITER);
      maps += ch[t].maps;
      unmaps += ch[t].unmaps;
   }

   /* rundown 确实运行过（0 号线程至少等到两次），次数不超过上界。请求不一定都
    * 用掉：0 号线程等的两次 rundown 可能由别的线程的进展触发，余下的请求在
    * 建删线程退出后不再办，上界里已按 2 次计入。 */
   CHECK(gate.rundowns >= 2);
   CHECK(gate.rundowns <= MAX_RUNDOWNS);
   CHECK(gate.requested <= 2);
   /* 同一条记录在每一次 rundown 里恰好一次 */
   CHECK(gate.dups == 0);
   CHECK(fake.dropped == 0);
   total = ev_count();

   /* 按句柄的 1→3 状态机：每条事件 1 都有对应的事件 3，事件 2 只出现在映射
    * 存续期间（串行错乱、rundown 期间丢或重都会在这里翻车） */
   for (i = 0; i < ev_count(); i++) {
      e = ev_at(i);
      CHECK(e.payload_size == PAN_UMDETW_PAYLOAD_SIZE);
      CHECK(e.reg_handle == FAKE_REGHANDLE);
      idx = (unsigned)churn_index(pl_u64(&e, 8));
      CHECK(idx < NTHREADS);
      if (idx >= NTHREADS)
         continue;

      switch (e.id) {
      case PAN_UMDETW_EVENT_MAP:
         CHECK(!live[idx]);
         live[idx] = true;
         base++;
         break;
      case PAN_UMDETW_EVENT_UNMAP:
         CHECK(live[idx]);
         live[idx] = false;
         base++;
         break;
      case PAN_UMDETW_EVENT_RUNDOWN:
         CHECK(live[idx]);      /* 事件 2 一定对应存续中的记录 */
         n2++;
         break;
      default:
         CHECK(false);
         break;
      }
   }
   /* rundown 与建删真正交错：至少有一条事件 2 是在记录存续期间打出来的 */
   CHECK(n2 > 0);
   CHECK(base == maps + unmaps);
   CHECK(base + n2 == ev_count());
   for (t = 0; t < NTHREADS; t++)
      CHECK(!live[t]);

   /* 线程停下后表空：再 rundown 不产生事件 2 */
   CHECK(pan_wddm_umdetw_live_count() == 0);
   ev_reset();
   CHECK(fake_capture_state() == 0);
   CHECK(ev_count() == 0);

   /* ---- G. EventWrite 失败：事件丢掉、登记表照旧维护，恢复后照写 ---- */
   ev_reset();
   fake.write_err = 87;                  /* ERROR_INVALID_PARAMETER */
   pan_wddm_umdetw_map(&rec, 0x88, 0x40000088u, 0, 0x1000, 0, 0);
   CHECK(ev_count() == 0);               /* 失败的事件不落地 */
   CHECK(pan_wddm_umdetw_live_count() == 1);
   pan_wddm_umdetw_unmap(&rec);          /* 再失败一次：只计数，不再写首行 */
   CHECK(ev_count() == 0 && pan_wddm_umdetw_live_count() == 0);
   fake.write_err = 0;
   pan_wddm_umdetw_map(&rec, 0x89, 0x40000089u, 0, 0x1000, 0, 0);
   CHECK(ev_count() == 1);               /* 恢复后照写，并结算一行累计条数 */
   pan_wddm_umdetw_unmap(&rec);
   CHECK(pan_wddm_umdetw_live_count() == 0);

   pan_wddm_umdetw_unregister();
   CHECK(pan_wddm_umdetw_register_count() == 0);

   printf("pan_wddm_umdetw_test: %s (%d checks failed, %u events in the "
          "concurrency case: %u rundowns, %u rundown events)\n",
          fails ? "FAIL" : "PASS", fails, total, gate.rundowns, n2);
   return fails ? 1 : 0;
}

/* 实现编进本 TU：假 ETW 入口与模块同 TU，才能核对事件序列与内部状态 */
#include "pan_wddm_umdetw.c"
