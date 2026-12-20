/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 二值信号量记账（pan_fence_sem.h）的主机单测。
 *
 * 判定是 pan_fence_sem.h 的纯函数，pan_context.c 的 panfrost_fence_server_signal 与
 * panfrost_fence_server_sync 用同一份。测试用一个小的调度模型重放 OpenCL CTS
 * cl_khr_semaphore 各子测试排进 GPU 的操作序列：
 *   - 每个上下文一条先进先出的队列，队首是等待且栅栏未到点时，整条队列停住
 *     （VidSch 扣住同一上下文后面的提交，pan_wddm_fence.h 的 wait_from_gpu 约定）。
 *   - 信号把共享栅栏推到给定的点；作业只记一次"已执行"。
 *   - 应用在主机上等某个作业（clWaitForEvents、clFinish）时，模型一直运行到没有
 *     队列能前进为止，再看那个作业执行了没有；没有执行即为死锁。
 * 每个序列按改前的写法（等待等 next，即下一轮还没排的信号）与改后的写法各运行一遍。
 *
 * 只覆盖本进程建的信号量。按句柄导入的信号量（CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR）的
 * 等待与信号的点由调用方给（pan_context.c 的 panfrost_fence_wait_point 在 value 非 0 时
 * 直接返回）；调用方没给取值时驱动按 sem_next 走同一份规则，而 sem_next 取自导入时读到
 * 的外部值，没有固定的初值可断言，因此没有对应的组。
 *
 * 开发板实测（semaphores_reuse 挂住的那一遍）：
 *   - 信号量建时初值 0（驱动日志里 pan_wddm_fence_create_shared 一行的 initial=0）。
 *   - 挂住时最后一行提交记录是 point=2 current=1：本上下文第二个作业（循环第 1 次迭代的
 *     task）已提交、栅栏停在第一个作业上。legacy 模型必须停在同一处。
 * 文档：CMP-FEAT-EXTM
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "pan_fence_sem.h"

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

/* ---- 调度模型 ---- */

enum op_kind { OP_WORK, OP_SIGNAL, OP_WAIT };

struct op {
   enum op_kind kind;
   unsigned sem;      /* OP_SIGNAL / OP_WAIT：第几个信号量 */
   uint64_t value;    /* OP_SIGNAL：推到的点；OP_WAIT：等的点 */
   bool done;
};

#define MAX_OPS 64
#define MAX_CTX 2
#define MAX_SEM 2

struct gpu_ctx {
   struct op ops[MAX_OPS];
   unsigned count;
   unsigned head;          /* 下一个要执行的操作 */
   uint64_t submitted;     /* 本上下文提交过的作业数（作业的提交点） */
   uint64_t completed;     /* 已执行的作业数 */
};

struct sem {
   uint64_t next;
   uint64_t value;         /* 共享栅栏的当前值 */
};

struct model {
   struct gpu_ctx ctx[MAX_CTX];
   struct sem sem[MAX_SEM];
   bool legacy;            /* 改前的等待点：一律等 next */
};

static unsigned
push(struct gpu_ctx *c, enum op_kind kind, unsigned sem, uint64_t value)
{
   const unsigned i = c->count++;

   c->ops[i] = (struct op){ kind, sem, value, false };
   if (kind == OP_WORK)
      c->submitted++;
   return i;
}

/* 驱动一侧：信号与等待各怎么落点 */
static void
drv_signal(struct model *m, unsigned ctx, unsigned s)
{
   struct sem *sem = &m->sem[s];
   const uint64_t point = pan_fence_sem_signal_point(sem->next);

   push(&m->ctx[ctx], OP_SIGNAL, s, point);
   sem->next = pan_fence_sem_next_after_signal(point);
}

static uint64_t
drv_wait(struct model *m, unsigned ctx, unsigned s)
{
   const struct sem *sem = &m->sem[s];
   const uint64_t point = m->legacy ? sem->next
                                    : pan_fence_sem_wait_point(sem->next);

   push(&m->ctx[ctx], OP_WAIT, s, point);
   return point;
}

/* GPU 一直运行到没有队列能前进 */
static void
gpu_run(struct model *m)
{
   bool progress;

   do {
      progress = false;
      for (unsigned c = 0; c < MAX_CTX; c++) {
         struct gpu_ctx *q = &m->ctx[c];

         while (q->head < q->count) {
            struct op *op = &q->ops[q->head];

            if (op->kind == OP_WAIT && m->sem[op->sem].value < op->value)
               break;
            if (op->kind == OP_SIGNAL && m->sem[op->sem].value < op->value)
               m->sem[op->sem].value = op->value;
            if (op->kind == OP_WORK)
               q->completed++;
            op->done = true;
            q->head++;
            progress = true;
         }
      }
   } while (progress);
}

/* 主机等某个操作执行完：运行到不能前进，回它执行了没有 */
static bool
host_wait(struct model *m, unsigned ctx, unsigned op)
{
   gpu_run(m);
   return m->ctx[ctx].ops[op].done;
}

static bool
all_drained(const struct model *m)
{
   for (unsigned c = 0; c < MAX_CTX; c++) {
      if (m->ctx[c].head != m->ctx[c].count)
         return false;
   }
   return true;
}

static void
model_init(struct model *m, bool legacy)
{
   *m = (struct model){ 0 };
   m->legacy = legacy;
   for (unsigned s = 0; s < MAX_SEM; s++) {
      m->sem[s].value = 0;   /* 开发板实测：建时初值 0 */
      m->sem[s].next = 1;    /* 初值 + 1，pan_fence.c 的 panfrost_semaphore_create */
   }
}

/* ---- 各子测试的序列 ---- */

/*
 * semaphores_reuse（test_semaphores.cpp 的 SemaphoreReuse，一条乱序队列）：
 *   task_0；signal（依赖 task_0）；循环 9 轮 { wait；task_k（依赖 wait）；
 *   clWaitForEvents(wait)；signal（依赖 task_k） }；wait；clFinish。
 * rusticl 对乱序队列与顺序队列一样按入队顺序在队列线程上执行，循环里的
 * clWaitForEvents 冲刷队列，wait 与随后的 task_k 落在同一次冲刷里，wait 的事件要等
 * 这次冲刷的栅栏，即 task_k 执行完才完成。返回死锁发生的轮次，0 = 没有死锁。
 */
static unsigned
run_reuse(struct model *m)
{
   struct gpu_ctx *q = &m->ctx[0];

   push(q, OP_WORK, 0, 0);
   drv_signal(m, 0, 0);
   for (unsigned loop = 1; loop < 10; loop++) {
      drv_wait(m, 0, 0);
      const unsigned task = push(q, OP_WORK, 0, 0);

      if (!host_wait(m, 0, task))
         return loop;
      drv_signal(m, 0, 0);
   }
   drv_wait(m, 0, 0);
   gpu_run(m);
   return all_drained(m) ? 0 : 10;
}

static void
test_reuse(void)
{
   struct model m;

   model_init(&m, true);
   const unsigned legacy_round = run_reuse(&m);

   /* legacy 模型：第 1 次迭代的 task 已提交（提交点 2），栅栏停在 task_0（1），与开发板最后
    * 一行提交记录 point=2 current=1 相同；信号量停在 1，等待等的是 2 */
   CHECK(legacy_round == 1, "legacy reuse should hang in round 1, got %u",
         legacy_round);
   CHECK(m.ctx[0].submitted == 2 && m.ctx[0].completed == 1,
         "legacy reuse should stop at point=2 current=1, got point=%" PRIu64
         " current=%" PRIu64, m.ctx[0].submitted, m.ctx[0].completed);
   CHECK(m.sem[0].value == 1, "legacy reuse: semaphore value %" PRIu64,
         m.sem[0].value);
   CHECK(m.ctx[0].ops[m.ctx[0].head].kind == OP_WAIT &&
         m.ctx[0].ops[m.ctx[0].head].value == 2,
         "legacy reuse should be blocked by a wait for point 2");

   model_init(&m, false);
   const unsigned round = run_reuse(&m);

   CHECK(round == 0, "reuse hangs in round %u", round);
   CHECK(m.ctx[0].completed == 10, "reuse ran %" PRIu64 " tasks, want 10",
         m.ctx[0].completed);
   CHECK(m.sem[0].value == 10, "reuse semaphore value %" PRIu64 ", want 10",
         m.sem[0].value);
}

/*
 * semaphores_simple_1：signal；wait；clFinish。clFinish 等的是本上下文最后一个作业，
 * 没有作业时立即返回，所以改前的写法也"通过"了，只是等待一直挂在队列里。
 */
static void
test_simple_1(void)
{
   struct model m;

   model_init(&m, true);
   drv_signal(&m, 0, 0);
   CHECK(drv_wait(&m, 0, 0) == 2, "legacy simple_1 waits on point 2");
   gpu_run(&m);
   CHECK(!all_drained(&m), "legacy simple_1 should leave the wait pending");

   model_init(&m, false);
   drv_signal(&m, 0, 0);
   CHECK(drv_wait(&m, 0, 0) == 1, "simple_1 waits on point 1");
   gpu_run(&m);
   CHECK(all_drained(&m), "simple_1 left an operation pending");
}

/* semaphores_multi_signal：一条信号命令发两个；两条等待各等一个；再排一个作业，
 * 看等待之后的作业能执行 */
static void
test_multi_signal_wait(void)
{
   struct model m;

   model_init(&m, false);
   drv_signal(&m, 0, 0);
   drv_signal(&m, 0, 1);
   drv_wait(&m, 0, 0);
   drv_wait(&m, 0, 1);
   unsigned task = push(&m.ctx[0], OP_WORK, 0, 0);
   CHECK(host_wait(&m, 0, task), "multi_signal: work after the waits hangs");

   /* semaphores_multi_wait：两条信号各发一个；一条等待等两个 */
   model_init(&m, false);
   drv_signal(&m, 0, 0);
   drv_signal(&m, 0, 1);
   drv_wait(&m, 0, 0);
   drv_wait(&m, 0, 1);
   task = push(&m.ctx[0], OP_WORK, 0, 0);
   CHECK(host_wait(&m, 0, task), "multi_wait: work after the wait hangs");

   /* 改前同一序列：等待之后的作业停住 */
   model_init(&m, true);
   drv_signal(&m, 0, 0);
   drv_signal(&m, 0, 1);
   drv_wait(&m, 0, 0);
   drv_wait(&m, 0, 1);
   task = push(&m.ctx[0], OP_WORK, 0, 0);
   CHECK(!host_wait(&m, 0, task), "legacy multi_signal should hang");
}

/*
 * semaphores_cross_queues_io / _ooo：队列 1 发信号，队列 2 等待，两条队列各是
 * 一个上下文。semaphores_ooo_ops_cross_queue：生产者先填两块缓冲再发信号，
 * 消费者等待后运行两次内核，阻塞读回。_single_queue 时生产者与消费者是同一
 * 个上下文。
 */
static void
test_cross_queue(void)
{
   for (unsigned legacy = 0; legacy < 2; legacy++) {
      struct model m;

      model_init(&m, legacy);
      push(&m.ctx[0], OP_WORK, 0, 0);   /* 填 A */
      push(&m.ctx[0], OP_WORK, 0, 0);   /* 填 B */
      drv_signal(&m, 0, 0);
      drv_wait(&m, 1, 0);
      push(&m.ctx[1], OP_WORK, 0, 0);
      const unsigned k = push(&m.ctx[1], OP_WORK, 0, 0);
      const bool ok = host_wait(&m, 1, k);

      if (legacy)
         CHECK(!ok, "legacy cross queue should hang");
      else
         CHECK(ok && all_drained(&m), "cross queue hangs");

      model_init(&m, legacy);
      push(&m.ctx[0], OP_WORK, 0, 0);
      push(&m.ctx[0], OP_WORK, 0, 0);
      drv_signal(&m, 0, 0);
      drv_wait(&m, 0, 0);
      const unsigned k1 = push(&m.ctx[0], OP_WORK, 0, 0);
      const bool ok1 = host_wait(&m, 0, k1);

      if (legacy)
         CHECK(!ok1, "legacy single queue should hang");
      else
         CHECK(ok1 && all_drained(&m), "single queue hangs");
   }
}

/* 纯函数的边界：从未发过信号时等第一次信号 */
static void
test_points(void)
{
   CHECK(pan_fence_sem_wait_point(1) == 1, "unsignalled local waits 1");
   CHECK(pan_fence_sem_wait_point(2) == 1, "local after one signal waits 1");
   CHECK(pan_fence_sem_wait_point(11) == 10, "local after ten signals");
   CHECK(pan_fence_sem_signal_point(1) == 1, "first signal goes to 1");
   CHECK(pan_fence_sem_next_after_signal(1) == 2, "next after signal 1");
}

int
main(void)
{
   test_points();
   test_reuse();
   test_simple_1();
   test_multi_signal_wait();
   test_cross_queue();

   if (failures) {
      printf("pan_fence_sem: %d failure(s)\n", failures);
      return 1;
   }
   printf("pan_fence_sem OK\n");
   return 0;
}
