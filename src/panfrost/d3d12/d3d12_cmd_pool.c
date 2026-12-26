/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-CMD-ALLOC
 */

/*
 * 命令池与命令录制器对象的实现（模块文档 rk3588gpu-win/docs/d3d12/commands/allocators/）。
 *
 * 一个 D3D12 命令分配器（0040 起）对应两个对象：命令池提供录制用的命令缓冲，
 * 命令录制器指向录制目标的命令池。本文件实现八个设备核心表项与命令列表一方
 * 用的取用、结束与解除登记入口。池与录制器对象就地构造在运行时给的私有内存里；
 * 命令缓冲的登记结点从进程堆分配，随池销毁释放。
 *
 * 命令缓冲的归属（design.md"命令缓冲的归属"）：命令缓冲属于池。池记"已用"与
 * "空闲"两条单链表，取用时先取空闲的（后端按复用句柄复位后重新开始录制）、
 * 没有时经后端分配新的；列表复位与销毁都不交还旧命令缓冲——D3D12 允许列表
 * 执行之后、GPU 完成之前立即复位，旧命令缓冲可能仍在执行；池复位（后端
 * cmd_pool_reset，flags 0）把"已用"链表整体移入"空闲"链表，CS 流块由 PanVK
 * 池自带的内存池回收复用；池销毁经后端 cmd_pool_destroy 一并释放。池复位与
 * 池销毁因此是命令缓冲仅有的两个回收点。
 *
 * 同一个池同一时间只供一张正在录制的列表：第二张从同一池取用时写一行原因、
 * 返回 E_INVALIDARG；池在有列表正在录制时被复位，写一行原因、不复位。分配器与
 * 录制中的列表由应用外部同步，池自身的状态不加锁。唯一的例外是池的录制器链表
 * （见 struct d3d12_cmd_pool）：两张列表在两个线程上各自复位时，运行时把列表 1
 * 的录制器从池 A 改挂池 B、同时把列表 2 的录制器挂到池 A，两边都改池 A 的链表，
 * 而应用对这两次调用没有同步的义务。链表的挂、摘与池销毁时的遍历因此都在
 * cmd_recorder_link_lock 之内。
 *
 * 日志：建成行与销毁行第一次写关键行、之后只在详细开关下写（应用会建大量
 * 分配器）；复位、取用、复用与设目标池只在详细开关下写，写出对象地址与命令
 * 缓冲句柄；每个拒绝写出对象、字段与取值，同一原因只在第一次写出、之后计数
 * （tasks/process.md 第 4 节）。
 *
 * 临时缓冲（design.md"临时缓冲"）：池另持有若干驱动自建的堆分块，块上各有一个
 * 覆盖整块的缓冲。每块 64 KiB，请求更大时单独给一块；分配线性，每块在池复位时
 * 回到起点，整块在池销毁时拆掉。块结点从进程堆分配，堆对象就地构造在结点末尾。
 *
 * 查询池（模块文档 rk3588gpu-win/docs/d3d12/queries-indirect/occlusion/）：池另持有
 * 两组宿主的 Vulkan 查询池，按查询种类分开（遮挡与流输出统计），每组每池 256 个
 * 槽。命令列表把一次查询拆成跨渲染通道的若干段时，每段从对应种类的那一组取一个
 * 槽；当前池用完时新建一池，池复位时各组在主机上整池复位，池销毁时逐一拆掉。
 * 查询池的结点从进程堆分配。
 */

#include "d3d12_cmd_pool.h"

#include <malloc.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_heap_rules.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_video_list.h"

/* 临时缓冲的块大小：每块 64 KiB。 */
#define D3D12_CMD_SCRATCH_BLOCK_SIZE (64ull * 1024ull)

/* CPU 内存区的块大小：每块 64 KiB。记录与参数块按 16 字节对齐。 */
#define D3D12_CMD_CPU_BLOCK_SIZE (64ull * 1024ull)
#define D3D12_CMD_CPU_ALIGN 16ull

/* 池对象的魔数，取 "POOL" 的 ASCII 值。建出时置上，拆掉时清掉；销毁、复位与
 * 取用据此判断对象是否建出。 */
#define D3D12_CMD_POOL_MAGIC 0x504F4F4Cu

/* 录制器对象的魔数，取 "RECR" 的 ASCII 值。 */
#define D3D12_CMD_RECORDER_MAGIC 0x52454352u

/* 命令缓冲的登记结点：一条命令缓冲句柄加后继指针，挂在池的两条链表之一上。 */
struct d3d12_cmd_pool_cmdbuf {
   void *cmdbuf;
   struct d3d12_cmd_pool_cmdbuf *next;
};

/* 临时缓冲的一块：驱动自建的堆、覆盖整块的一个缓冲与块内的线性分配位置。堆
 * 对象就地构造在本结点末尾（见 d3d12_cmd_scratch_heap_offset）。 */
struct d3d12_cmd_scratch_block {
   struct d3d12_cmd_scratch_block *next;
   struct d3d12_heap *heap;
   void *buffer;
   uint64_t gpu_address;
   uint64_t size;
   uint64_t used;
};

/* 一组查询池的结点：宿主的 Vulkan 查询池与后继。链按建出的次序串起，池复位与
 * 池销毁都从头逐个走。 */
struct d3d12_cmd_query_pool {
   struct d3d12_cmd_query_pool *next;
   void *backend_pool;
};

/* 一种查询种类的槽分配状态：这类查询的池链表（pools 是第一个池，pools_last 是
 * 最后建出的）、下一个槽所在的池、它里面下一个空槽的下标与本次复位以来给出的
 * 槽数。命令池按种类各持一份，两组互不影响。 */
struct d3d12_cmd_query_set {
   struct d3d12_cmd_query_pool *pools;
   struct d3d12_cmd_query_pool *pools_last;
   struct d3d12_cmd_query_pool *current;
   uint32_t pool_count;
   uint32_t index;
   uint32_t slots;
};

/* 命令池持有的查询池组数：遮挡一组、流输出统计一组。 */
#define D3D12_CMD_QUERY_SET_COUNT 2u

/* CPU 内存区的一块：块内的线性分配位置。块的载荷紧跟本结构之后，起点按
 * D3D12_CMD_CPU_ALIGN 对齐；结点与载荷同在一块进程堆内存里，随块释放。 */
struct d3d12_cmd_cpu_block {
   struct d3d12_cmd_cpu_block *next;
   uint64_t size;
   uint64_t used;
};

/* 每池可记的后端队列条数：一台设备的 3D、计算、复制与视频队列合计在十几条
 * 以内；点写完满时先摘掉已完成的项，仍满则写一行原因并放弃这一条（不占更多
 * 私有内存，对象须装进单测给的 512 字节）。 */
#define D3D12_CMD_POOL_POINT_SLOTS 16u

/* 拆池等最后提交点的时限，与保留资源拆队列等的时限同值（10 秒）。 */
#define D3D12_CMD_POOL_WAIT_MS 10000u

/* 池对象：字段对模块外不透明。recording_list 是正在录制的 3D 列表，
 * video_recording 是正在录制的视频列表（两者互斥）：池销毁时分别经
 * d3d12_cmd_list_pool_destroyed 与 d3d12_video_list_pool_destroyed 通知它。
 * recorders 是以本池为目标的录制器
 * 链表（经录制器的 next_on_target 串起），池销毁时逐个清掉它们的目标：列表
 * 与录制器都不在池销毁之后持有池指针（照 vkd3d-proton 分配器销毁时调
 * d3d12_command_list_allocator_destroyed 清列表一侧的指针
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:2635-2642、2780-2781]）。
 * acquired 与 resets 是累计计数，进销毁行。scratch_blocks 是临时缓冲的块
 * 链表，scratch_current 是上次分配用到的 64 KiB 块（只作下一块的首选，不复用
 * 太大的块），scratch_bytes 是本次复位以来交出的字节数。
 *
 * cpu_blocks 是 CPU 内存区的块链表（视频命令列表的记录与参数块），cpu_current
 * 是上次分配用到的 64 KiB 块，cpu_bytes 是本次复位以来交出的字节数，
 * cpu_fail_for_test 是单测的分配失败注入。
 *
 * 查询池按种类分两组（query_sets），每组各记池链表与分配位置：遮挡一组、流输出
 * 统计一组。 */
struct d3d12_cmd_pool {
   uint32_t magic;
   struct d3d12_device *dev;
   void *backend_pool;
   struct d3d12_cmd_pool_cmdbuf *free_head;
   struct d3d12_cmd_pool_cmdbuf *used_head;
   struct d3d12_cmd_list *recording_list;
   void *video_recording; /* 正在录制的视频列表（与 recording_list 互斥） */
   struct d3d12_cmd_recorder *recorders;
   uint32_t acquired;
   uint32_t resets;
   struct d3d12_cmd_scratch_block *scratch_blocks;
   struct d3d12_cmd_scratch_block *scratch_current;
   uint64_t scratch_bytes;
   struct d3d12_cmd_cpu_block *cpu_blocks;
   struct d3d12_cmd_cpu_block *cpu_current;
   uint64_t cpu_bytes;
   int cpu_fail_for_test; /* 单测注入：非 0 时下一次分配返回 NULL */
   struct d3d12_cmd_query_set query_sets[D3D12_CMD_QUERY_SET_COUNT];
   /* 提交完成点（ISS-UMC-KMOD-T564）：队列在后端提交成功后按后端队列记下本池的
    * 最后提交点；池复位、取用与销毁据此判断 GPU 是否还可能读池里的命令缓冲。
    * points 每项记一个后端队列与该池在它上面最后一次提交的点（0 表示空项），
    * 由进程内 cmd_pool_registry_lock 保护；registry_next 把建出的池串成链表，
    * 拆队列时据此清掉指向该队列的点。pending_reset 表示一次被完成点闸推迟的
    * 池复位：pending_used_head 是当时待回收的"已用"链表，点完成后补做后端复位
    * 并把两条"已用"链表一并移入"空闲"。（字段放在对象末尾，保持对象在单测
    * 给的 512 字节私有内存之内。） */
   struct d3d12_cmd_pool_point {
      void *queue;        /* 队列键（真设备的稳定提交点槽地址，不随后端队列释放悬空；
                           * 单测假后端是假队列指针），也是日志里的队列 */
      uint64_t point;     /* 最后一次交出的提交点；0 表示空项 */
   } points[D3D12_CMD_POOL_POINT_SLOTS];
   struct d3d12_cmd_pool_cmdbuf *pending_used_head;
   struct d3d12_cmd_pool *registry_next;
   bool pending_reset;
   /* 提交点表满且摘不出已完成项（同一池被超过 D3D12_CMD_POOL_POINT_SLOTS 个不同
    * 后端队列提交，D3D12 下达不到）：被丢下的新点无法单独记录，这个池从此按"有未
    * 证明完成的提交"处理——复位与销毁一律走未完成路径，绝不提前释放（不丢点、
    * 不误判安全）。 */
   bool points_overflow;
   /* 复位世代号与已 Close 未提交列表计数（ISS-UMC-KMOD-T564 的 B2）：reset_gen
    * 建出时与每次 pfnResetCommandPool 被受理时取进程内单调计数的新值（不复用，
    * 防池销毁后私有内存被复用与旧列表相撞）；closed_unsubmitted 只用于复位/销毁
    * 的计数原因行。两者由 cmd_pool_registry_lock 保护读写（提交/关闭/复位可能
    * 在不同线程）。字段放末尾，保持对象在 512 字节私有内存之内。 */
   uint32_t reset_gen;
   uint32_t closed_unsubmitted;
};

/* 录制器对象：只记 QueueFlags 的原值与目标池，不持有后端对象。target 非空时
 * 本录制器挂在目标池的 recorders 链表上，next_on_target 是链表里的下一个。 */
struct d3d12_cmd_recorder {
   uint32_t magic;
   struct d3d12_device *dev;
   D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags;
   struct d3d12_cmd_pool *target;
   struct d3d12_cmd_recorder *next_on_target;
};

/* 录制器链表（池的 recorders 与录制器的 target、next_on_target）的锁，进程内
 * 一把。锁内只改链表与这两个字段，不写日志、不调其它模块。 */
static SRWLOCK cmd_recorder_link_lock = SRWLOCK_INIT;

/* 建出的池的进程内链表与每池提交点的锁（见 struct d3d12_cmd_pool 末尾）。
 * 锁内只改链表与 points/pending 标志；查完成点的后端调用也在锁内做（拆队列时
 * 清指向已释放队列的点与此互斥，调用方不会碰到已释放的后端队列）。 */
static SRWLOCK cmd_pool_registry_lock = SRWLOCK_INIT;
static struct d3d12_cmd_pool *cmd_pool_registry_head;

/* 池复位世代号的进程内单调来源（只增、跳过 0）：池建出与每次 pfnResetCommandPool
 * 被受理时取一个值，池销毁之后不复用。须持 cmd_pool_registry_lock 调用。 */
static LONG cmd_pool_generation_seq;

static uint32_t
cmd_pool_next_generation_locked(void)
{
   LONG v = InterlockedIncrement(&cmd_pool_generation_seq);

   if ((uint32_t)v == 0u)
      v = InterlockedIncrement(&cmd_pool_generation_seq);
   return (uint32_t)v;
}

/* 拆池等提交点的时限：缺省 D3D12_CMD_POOL_WAIT_MS，单测可注入更短的时限。 */
static unsigned cmd_pool_wait_limit_ms = D3D12_CMD_POOL_WAIT_MS;

/* 录制器从目标池的 recorders 链表上摘下，目标清空。目标池此时一定还在：池
 * 销毁时先清掉全部以它为目标的录制器。须持 cmd_recorder_link_lock。 */
static void
cmd_recorder_unlink_target(struct d3d12_cmd_recorder *recorder)
{
   struct d3d12_cmd_recorder **link;

   if (recorder->target == NULL)
      return;
   for (link = &recorder->target->recorders; *link != NULL;
        link = &(*link)->next_on_target) {
      if (*link == recorder) {
         *link = recorder->next_on_target;
         break;
      }
   }
   recorder->target = NULL;
   recorder->next_on_target = NULL;
}

/* 临时缓冲的复位与拆除：池复位成功后与池销毁时调用，定义在文件后半。 */
static void
d3d12_cmd_scratch_reset(struct d3d12_cmd_pool *pool);

static void
d3d12_cmd_scratch_teardown(struct d3d12_cmd_pool *pool);

/* CPU 内存区的复位与拆除：池复位成功后与池销毁时调用，定义在文件后半。 */
static void
d3d12_cmd_cpu_reset(struct d3d12_cmd_pool *pool);

static void
d3d12_cmd_cpu_teardown(struct d3d12_cmd_pool *pool);

/* 查询池（两种种类）的复位与拆除：池复位成功后与池销毁时调用，定义在文件后半。 */
static void
d3d12_cmd_query_pools_reset(struct d3d12_cmd_pool *pool);

static void
d3d12_cmd_query_pools_teardown(struct d3d12_cmd_pool *pool);

/* 提交完成点闸的助手（定义在文件后半）：建拆/复位要用的先在这里声明。 */
static void
cmd_pool_registry_link(struct d3d12_cmd_pool *pool);

static void
cmd_pool_registry_unlink(struct d3d12_cmd_pool *pool);

static HRESULT
cmd_pool_points_status(struct d3d12_cmd_pool *pool, void **out_queue,
                       uint64_t *out_point);

static void
cmd_pool_log_reset_gate(struct d3d12_cmd_pool *pool, void *queue, uint64_t point,
                        HRESULT hr);

static void
cmd_pool_log_closed_unsubmitted(const char *entry, struct d3d12_cmd_pool *pool,
                                uint32_t closed);

static HRESULT
cmd_pool_finish_reset(struct d3d12_cmd_pool *pool, const char *entry);

static bool
cmd_pool_wait_points(struct d3d12_cmd_pool *pool, struct d3d12_device *dev,
                     const char *entry);

SIZE_T
d3d12_cmd_pool_private_size(void)
{
   return sizeof(struct d3d12_cmd_pool);
}

SIZE_T APIENTRY
d3d12_cmd_pool_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_COMMAND_POOL_0040 *pArgs)
{
   (void)hDevice;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null pool desc",
                     "pfnCalcPrivateCommandPoolSize: invalid argument: pArgs "
                     "is NULL, return 0");
      return 0;
   }
   return d3d12_cmd_pool_private_size();
}

HRESULT APIENTRY
d3d12_cmd_pool_create(D3D12DDI_HDEVICE hDevice,
                      const D3D12DDIARG_CREATE_COMMAND_POOL_0040 *pArgs,
                      D3D12DDI_HCOMMANDPOOL_0040 hPool)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_cmd_pool *pool;
   struct d3d12_cmd_rules_error err;
   void *backend_pool = NULL;
   HRESULT hr;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateCommandPool: invalid argument: hDevice is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hPool.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null pool private memory",
                     "pfnCreateCommandPool: invalid argument: "
                     "hPool.pDrvPrivate is NULL, return E_INVALIDARG "
                     "(0x80070057)");
      return E_INVALIDARG;
   }
   pool = (struct d3d12_cmd_pool *)hPool.pDrvPrivate;
   /* 先清零：失败路径上运行时可能仍会调 pfnDestroyCommandPool，零值让它什么
    * 也不做。 */
   memset(pool, 0, sizeof(*pool));

   if (!d3d12_cmd_pool_desc_valid(pArgs, &err)) {
      /* 以原因短语作键：同一字段可能有多种原因，各写第一次；同一原因才只写
       * 第一次、之后计数。 */
      D3D12_LOG_ONCE(err.reason,
                     "pfnCreateCommandPool: command pool desc rejected: %s=%llu "
                     "(%s), return HRESULT 0x%08lx",
                     err.field, err.value, err.reason,
                     (unsigned long)err.hr);
      return err.hr;
   }

   if (dev->backend == NULL || dev->backend->cmd->cmd_pool_create == NULL) {
      D3D12_LOG_ONCE("no command pool backend",
                     "pfnCreateCommandPool: this build has no command backend, "
                     "command pool %p is not created, return E_FAIL "
                     "(0x80004005)", (void *)pool);
      return E_FAIL;
   }

   hr = dev->backend->cmd->cmd_pool_create(dev, &backend_pool);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend command pool create failed",
                     "pfnCreateCommandPool: command pool %p not created: "
                     "backend cmd_pool_create returned HRESULT 0x%08lx",
                     (void *)pool, (unsigned long)hr);
      /* 失败收尾也调一次后端拆池：后端对空池什么也不做，建与拆的调用因此
       * 总是成对（allocators/design.md"生命周期"）。 */
      if (dev->backend->cmd->cmd_pool_destroy != NULL)
         dev->backend->cmd->cmd_pool_destroy(dev, backend_pool);
      return hr;
   }

   pool->magic = D3D12_CMD_POOL_MAGIC;
   pool->dev = dev;
   pool->backend_pool = backend_pool;
   AcquireSRWLockExclusive(&cmd_pool_registry_lock);
   InterlockedExchange((volatile LONG *)&pool->reset_gen,
                       (LONG)cmd_pool_next_generation_locked());
   ReleaseSRWLockExclusive(&cmd_pool_registry_lock);
   cmd_pool_registry_link(pool);

   d3d12_log_first("pfnCreateCommandPool", "created",
                   "pfnCreateCommandPool: command pool %p "
                   "created", (void *)pool);
   return S_OK;
}

void APIENTRY
d3d12_cmd_pool_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDPOOL_0040 hPool)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_cmd_pool *pool;
   struct d3d12_cmd_pool_cmdbuf *node, *next;
   unsigned cleared = 0;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyCommandPool: invalid argument: hDevice is "
                     "NULL, the command pool is not destroyed");
      return;
   }
   if (hPool.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null pool private memory",
                     "pfnDestroyCommandPool: invalid argument: "
                     "hPool.pDrvPrivate is NULL, the command pool is not "
                     "destroyed");
      return;
   }
   pool = (struct d3d12_cmd_pool *)hPool.pDrvPrivate;
   if (pool->magic != D3D12_CMD_POOL_MAGIC) {
      D3D12_LOG_ONCE("command pool not created",
                     "pfnDestroyCommandPool: command pool %p was not created "
                     "(magic 0x%08x), the command pool is not destroyed",
                     (void *)pool, pool->magic);
      return;
   }

   /* 池里还有已 Close 未提交的列表：销毁合法（列表随池作废，之后提交由世代校验
    * 拒绝），写一行计数原因（关键行一次，之后详细行），不阻断销毁。 */
   {
      uint32_t closed = d3d12_cmd_pool_closed_unsubmitted(pool);

      if (closed != 0u)
         cmd_pool_log_closed_unsubmitted("pfnDestroyCommandPool", pool, closed);
   }

   /* 先等本池最后一个提交点：命令缓冲与它的 BO 仍可能在 GPU 上读（ISS-
    * UMK-KMOD-T564 的根因是池复位/销毁在完成点之前 unmap）。设备已移除时 GPU
    * 不再执行，跳过等待直接拆。等不到（查询失败或超时）按拆队列的惯例留下不
    * 拆：仍通知列表与录制器丢掉池指针（私有内存随后由运行时释放），但不调后端
    * 拆池、不拆临时缓冲/CPU 区/查询池，写一行原因后返回。 */
   if (pool->pending_reset && pool->used_head == NULL) {
      void *q = NULL;
      uint64_t p = 0u;

      if (cmd_pool_points_status(pool, &q, &p) == S_OK)
         (void)cmd_pool_finish_reset(pool, "pfnDestroyCommandPool");
   }
   if (!d3d12_device_is_removed(dev) &&
       !cmd_pool_wait_points(pool, dev, "pfnDestroyCommandPool")) {
      if (pool->recording_list != NULL) {
         struct d3d12_cmd_list *list = pool->recording_list;

         pool->recording_list = NULL;
         d3d12_cmd_list_pool_destroyed(list, pool);
      }
      if (pool->video_recording != NULL) {
         void *list = pool->video_recording;

         pool->video_recording = NULL;
         d3d12_video_list_pool_destroyed(list, pool);
      }
      AcquireSRWLockExclusive(&cmd_recorder_link_lock);
      while (pool->recorders != NULL) {
         struct d3d12_cmd_recorder *recorder = pool->recorders;

         pool->recorders = recorder->next_on_target;
         recorder->target = NULL;
         recorder->next_on_target = NULL;
         cleared++;
      }
      ReleaseSRWLockExclusive(&cmd_recorder_link_lock);
      if (cleared != 0)
         d3d12_log_verbose("pfnDestroyCommandPool: command pool %p: %u command "
                           "recorder(s) lose their target", (void *)pool,
                           cleared);
      cmd_pool_registry_unlink(pool);
      pool->magic = 0;
      pool->backend_pool = NULL;
      pool->free_head = NULL;
      pool->used_head = NULL;
      pool->pending_used_head = NULL;
      pool->recording_list = NULL;
      pool->video_recording = NULL;
      pool->scratch_blocks = NULL;
      pool->scratch_current = NULL;
      pool->scratch_bytes = 0;
      pool->cpu_blocks = NULL;
      pool->cpu_current = NULL;
      pool->cpu_bytes = 0;
      return;
   }

   /* 有列表正在录制时照样销毁：命令缓冲由后端随池一并收回（design.md"命令
    * 缓冲的归属"）。先通知这张列表丢掉池与命令缓冲的指针，再清掉以本池为
    * 目标的录制器的目标：池的私有内存在本入口返回之后由运行时释放，之后列表
    * 销毁与录制器复位都不能再读它。 */
   if (pool->recording_list != NULL) {
      struct d3d12_cmd_list *list = pool->recording_list;

      pool->recording_list = NULL;
      d3d12_cmd_list_pool_destroyed(list, pool);
   }
   if (pool->video_recording != NULL) {
      void *list = pool->video_recording;

      pool->video_recording = NULL;
      d3d12_video_list_pool_destroyed(list, pool);
   }
   AcquireSRWLockExclusive(&cmd_recorder_link_lock);
   while (pool->recorders != NULL) {
      struct d3d12_cmd_recorder *recorder = pool->recorders;

      pool->recorders = recorder->next_on_target;
      recorder->target = NULL;
      recorder->next_on_target = NULL;
      cleared++;
   }
   ReleaseSRWLockExclusive(&cmd_recorder_link_lock);
   if (cleared != 0)
      d3d12_log_verbose("pfnDestroyCommandPool: command pool %p: %u command "
                        "recorder(s) lose their target", (void *)pool,
                        cleared);

   cmd_pool_registry_unlink(pool);

   if (dev->backend != NULL && dev->backend->cmd->cmd_pool_destroy != NULL)
      dev->backend->cmd->cmd_pool_destroy(dev, pool->backend_pool);

   /* 临时缓冲的块不依赖 PanVK 命令池，随池一并拆掉：先拆缓冲、再拆堆、最后释放
    * 结点。 */
   d3d12_cmd_scratch_teardown(pool);

   /* CPU 内存区的块同样不依赖 PanVK 命令池：逐块释放。 */
   d3d12_cmd_cpu_teardown(pool);

   /* 两组查询池同样不依赖 PanVK 命令池：逐一拆掉、释放结点。 */
   d3d12_cmd_query_pools_teardown(pool);

   d3d12_log_first("pfnDestroyCommandPool", "destroyed",
                   "pfnDestroyCommandPool: command pool %p "
                   "destroyed: acquired %llu, resets %llu",
                   (void *)pool,
                   (unsigned long long)pool->acquired,
                   (unsigned long long)pool->resets);

   /* 两条链表的结点都在进程堆上，销毁时逐个释放。 */
   for (node = pool->free_head; node != NULL; node = next) {
      next = node->next;
      HeapFree(GetProcessHeap(), 0, node);
   }
   for (node = pool->used_head; node != NULL; node = next) {
      next = node->next;
      HeapFree(GetProcessHeap(), 0, node);
   }
   for (node = pool->pending_used_head; node != NULL; node = next) {
      next = node->next;
      HeapFree(GetProcessHeap(), 0, node);
   }

   pool->magic = 0;
   pool->backend_pool = NULL;
   pool->free_head = NULL;
   pool->used_head = NULL;
   pool->pending_used_head = NULL;
   pool->pending_reset = false;
   pool->recording_list = NULL;
   pool->video_recording = NULL;
   pool->scratch_blocks = NULL;
   pool->scratch_current = NULL;
   pool->scratch_bytes = 0;
   pool->cpu_blocks = NULL;
   pool->cpu_current = NULL;
   pool->cpu_bytes = 0;
}

void APIENTRY
d3d12_cmd_pool_reset(D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDPOOL_0040 hPool)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_cmd_pool *pool;
   void *queue = NULL;
   uint64_t point = 0u;
   HRESULT hr;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnResetCommandPool: invalid argument: hDevice is NULL, "
                     "the command pool is not reset");
      return;
   }
   if (hPool.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null pool private memory",
                     "pfnResetCommandPool: invalid argument: "
                     "hPool.pDrvPrivate is NULL, the command pool is not "
                     "reset");
      return;
   }
   pool = (struct d3d12_cmd_pool *)hPool.pDrvPrivate;
   if (pool->magic != D3D12_CMD_POOL_MAGIC) {
      D3D12_LOG_ONCE("command pool not created",
                     "pfnResetCommandPool: command pool %p was not created "
                     "(magic 0x%08x), the command pool is not reset",
                     (void *)pool, pool->magic);
      return;
   }

   /* 池在有列表正在录制时被复位：写一行原因、不复位。 */
   if (pool->recording_list != NULL || pool->video_recording != NULL) {
      D3D12_LOG_ONCE("command pool is recording",
                     "pfnResetCommandPool: command pool %p is recording for "
                     "command list %p, the command pool is not reset",
                     (void *)pool,
                     pool->recording_list != NULL ? (void *)pool->recording_list
                                                  : pool->video_recording);
      return;
   }

   /* 复位被受理（含下面被点闸推迟的情形）：池的逻辑世代前进，此前录制的列表
    * 此后提交按违约整批拒绝（B2）；已 Close 未提交的计数清零（旧列表随复位
    * 作废）。池里有已 Close 未提交的列表不阻断合法复位，只写一行计数原因。 */
   {
      uint32_t closed;

      AcquireSRWLockExclusive(&cmd_pool_registry_lock);
      closed = (uint32_t)InterlockedExchange(
         (volatile LONG *)&pool->closed_unsubmitted, 0);
      InterlockedExchange((volatile LONG *)&pool->reset_gen,
                          (LONG)cmd_pool_next_generation_locked());
      ReleaseSRWLockExclusive(&cmd_pool_registry_lock);
      if (closed != 0u)
         cmd_pool_log_closed_unsubmitted("pfnResetCommandPool", pool, closed);
   }

   /* 提交完成点闸（ISS-UMC-KMOD-T564）：本池最后一个提交点还没完成时不调后端
    * cmd_pool_reset，也不把"已用"移入"空闲"或复位临时缓冲/CPU 区/查询池——这些
    * 动作会把仍被 GPU 读的命令缓冲与 BO 交给下一张命令缓冲重写或直接 unmap。
    * 把待回收的"已用"链表挂到 pending_used_head（已有待回收的接在其后），记下
    * 待补做的复位；清掉录制登记，写一行 E 级原因（池、点、队列）。 */
   hr = cmd_pool_points_status(pool, &queue, &point);
   if (hr != S_OK) {
      if (pool->used_head != NULL) {
         struct d3d12_cmd_pool_cmdbuf *tail = pool->used_head;

         while (tail->next != NULL)
            tail = tail->next;
         tail->next = pool->pending_used_head;
         pool->pending_used_head = pool->used_head;
         pool->used_head = NULL;
      }
      pool->pending_reset = true;
      /* 复位已受理：录制登记清掉，应用此后从池里取用的新命令缓冲走 available
       * 的空闲链表或新建（不经待回收的已用缓冲）。 */
      pool->recording_list = NULL;
      pool->video_recording = NULL;
      cmd_pool_log_reset_gate(pool, queue, point, hr);
      return;
   }

   /* 点已完成（含没有记录）：正常复位。若此前有一次待补做的复位，它的待回收
    * 链表与本次的已用链表在这里一并移入空闲（一次后端复位就够）。 */
   hr = cmd_pool_finish_reset(pool, "pfnResetCommandPool");
   if (FAILED(hr))
      return;
}

SIZE_T
d3d12_cmd_recorder_private_size(void)
{
   return sizeof(struct d3d12_cmd_recorder);
}

SIZE_T APIENTRY
d3d12_cmd_recorder_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *pArgs)
{
   (void)hDevice;

   if (pArgs == NULL) {
      D3D12_LOG_ONCE("null recorder desc",
                     "pfnCalcPrivateCommandRecorderSize: invalid argument: "
                     "pArgs is NULL, return 0");
      return 0;
   }
   return d3d12_cmd_recorder_private_size();
}

HRESULT APIENTRY
d3d12_cmd_recorder_create(D3D12DDI_HDEVICE hDevice,
                          const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *pArgs,
                          D3D12DDI_HCOMMANDRECORDER_0040 hRecorder)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_cmd_recorder *recorder;
   struct d3d12_cmd_rules_error err;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateCommandRecorder: invalid argument: hDevice is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hRecorder.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null recorder private memory",
                     "pfnCreateCommandRecorder: invalid argument: "
                     "hRecorder.pDrvPrivate is NULL, return E_INVALIDARG "
                     "(0x80070057)");
      return E_INVALIDARG;
   }
   recorder = (struct d3d12_cmd_recorder *)hRecorder.pDrvPrivate;
   memset(recorder, 0, sizeof(*recorder));

   if (!d3d12_cmd_recorder_desc_valid(pArgs, &err)) {
      D3D12_LOG_ONCE(err.reason,
                     "pfnCreateCommandRecorder: command recorder desc "
                     "rejected: %s=%llu (%s), return HRESULT 0x%08lx",
                     err.field, err.value, err.reason,
                     (unsigned long)err.hr);
      return err.hr;
   }

   recorder->magic = D3D12_CMD_RECORDER_MAGIC;
   recorder->dev = dev;
   recorder->queue_flags = pArgs->QueueFlags;
   /* 目标池先为空：由 pfnCommandRecorderSetCommandPoolAsTarget 事后改。 */

   /* 建成行按队列类型各写第一次：三类录制器收到的 QueueFlags 原值都留在
    * 日志里。 */
   d3d12_log_first("pfnCreateCommandRecorder",
                   d3d12_queue_created_key(
                      recorder->queue_flags),
                   "pfnCreateCommandRecorder: command "
                   "recorder %p created: queue flags 0x%x",
                   (void *)recorder,
                   (unsigned)recorder->queue_flags);
   return S_OK;
}

void APIENTRY
d3d12_cmd_recorder_destroy(D3D12DDI_HDEVICE hDevice,
                           D3D12DDI_HCOMMANDRECORDER_0040 hRecorder)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_cmd_recorder *recorder;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyCommandRecorder: invalid argument: hDevice is "
                     "NULL, the command recorder is not destroyed");
      return;
   }
   if (hRecorder.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null recorder private memory",
                     "pfnDestroyCommandRecorder: invalid argument: "
                     "hRecorder.pDrvPrivate is NULL, the command recorder is "
                     "not destroyed");
      return;
   }
   recorder = (struct d3d12_cmd_recorder *)hRecorder.pDrvPrivate;
   if (recorder->magic != D3D12_CMD_RECORDER_MAGIC) {
      D3D12_LOG_ONCE("command recorder not created",
                     "pfnDestroyCommandRecorder: command recorder %p was not "
                     "created (magic 0x%08x), the command recorder is not "
                     "destroyed", (void *)recorder, recorder->magic);
      return;
   }

   d3d12_log_first("pfnDestroyCommandRecorder", "destroyed",
                   "pfnDestroyCommandRecorder: command "
                   "recorder %p destroyed",
                   (void *)recorder);

   /* 从目标池的录制器链表上摘下：池销毁时不再碰这块私有内存。 */
   AcquireSRWLockExclusive(&cmd_recorder_link_lock);
   cmd_recorder_unlink_target(recorder);
   ReleaseSRWLockExclusive(&cmd_recorder_link_lock);
   recorder->magic = 0;
}

void APIENTRY
d3d12_cmd_recorder_set_command_pool_as_target(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_HCOMMANDRECORDER_0040 hRecorder,
   D3D12DDI_HCOMMANDPOOL_0040 hPool)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_cmd_recorder *recorder;
   struct d3d12_cmd_pool *pool;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCommandRecorderSetCommandPoolAsTarget: invalid "
                     "argument: hDevice is NULL, the target is not changed");
      return;
   }
   if (hRecorder.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null recorder private memory",
                     "pfnCommandRecorderSetCommandPoolAsTarget: invalid "
                     "argument: hRecorder.pDrvPrivate is NULL, the target is "
                     "not changed");
      return;
   }
   recorder = (struct d3d12_cmd_recorder *)hRecorder.pDrvPrivate;
   if (recorder->magic != D3D12_CMD_RECORDER_MAGIC) {
      D3D12_LOG_ONCE("command recorder not created",
                     "pfnCommandRecorderSetCommandPoolAsTarget: command "
                     "recorder %p was not created (magic 0x%08x), the target "
                     "is not changed", (void *)recorder, recorder->magic);
      return;
   }

   /* 池句柄为空按清除目标处理：录制器回到没有目标池的状态。 */
   if (hPool.pDrvPrivate == NULL) {
      AcquireSRWLockExclusive(&cmd_recorder_link_lock);
      cmd_recorder_unlink_target(recorder);
      ReleaseSRWLockExclusive(&cmd_recorder_link_lock);
      d3d12_log_verbose("pfnCommandRecorderSetCommandPoolAsTarget: command "
                        "recorder %p: target cleared", (void *)recorder);
      return;
   }

   pool = (struct d3d12_cmd_pool *)hPool.pDrvPrivate;
   if (pool->magic != D3D12_CMD_POOL_MAGIC) {
      D3D12_LOG_ONCE("command pool not created",
                     "pfnCommandRecorderSetCommandPoolAsTarget: command pool "
                     "%p was not created (magic 0x%08x), the target is not "
                     "changed", (void *)pool, pool->magic);
      return;
   }

   /* 换目标：先从旧目标池的链表上摘下，再挂到新目标池上（同一个池时摘下再
    * 挂回，链表里仍只有一项）。 */
   AcquireSRWLockExclusive(&cmd_recorder_link_lock);
   cmd_recorder_unlink_target(recorder);
   recorder->target = pool;
   recorder->next_on_target = pool->recorders;
   pool->recorders = recorder;
   ReleaseSRWLockExclusive(&cmd_recorder_link_lock);
   d3d12_log_verbose("pfnCommandRecorderSetCommandPoolAsTarget: command "
                     "recorder %p: target pool %p", (void *)recorder,
                     (void *)pool);
}

/* ---- 提交完成点闸（ISS-UMC-KMOD-T564） ------------------------------------ */

/* 把建出的池挂上进程内链表。调用方刚写好魔数与设备、尚未返回成功。 */
static void
cmd_pool_registry_link(struct d3d12_cmd_pool *pool)
{
   AcquireSRWLockExclusive(&cmd_pool_registry_lock);
   pool->registry_next = cmd_pool_registry_head;
   cmd_pool_registry_head = pool;
   ReleaseSRWLockExclusive(&cmd_pool_registry_lock);
}

/* 从进程内链表摘下并清空提交点。池销毁（含超时留下不拆）与找池时都按它走；
 * 摘掉之后别的线程再经列表里的旧池指针来记点只会找不到、不碰内存。 */
static void
cmd_pool_registry_unlink(struct d3d12_cmd_pool *pool)
{
   struct d3d12_cmd_pool **link;
   uint32_t i;

   AcquireSRWLockExclusive(&cmd_pool_registry_lock);
   for (link = &cmd_pool_registry_head; *link != NULL;
        link = &(*link)->registry_next) {
      if (*link == pool) {
         *link = pool->registry_next;
         break;
      }
   }
   pool->registry_next = NULL;
   for (i = 0; i < D3D12_CMD_POOL_POINT_SLOTS; i++) {
      pool->points[i].queue = NULL;
      pool->points[i].point = 0u;
   }
   ReleaseSRWLockExclusive(&cmd_pool_registry_lock);
}

/* 查本池记录的全部提交点（调用方持 cmd_pool_registry_lock）：全部完成（或没有
 * 记录）返回 S_OK 并摘掉已完成的项；有点未完成返回 S_FALSE；后端查询失败返回
 * 失败码。未完成的（或失败的那个）队列与点在 *out_queue、*out_point 交出，供
 * 原因行使用。设备已没有点查询入口时按未完成处理（不能证明 GPU 已读完）。 */
/* 查本池全部提交点：点表的键是真设备的稳定提交点槽（不随后端队列释放悬空，
 * 判点直读完成时间线、纯 CPU 不进内核；单测假键走假后端替身）。锁内复制点表 →
 * 锁外逐条经 d3d12_queue_point_done_key 查 → 锁内把已完成的项清掉，不在全局
 * 注册表锁内做阻塞等待。并发新记的点不在本次副本里，下一次查询会看到（只保守
 * 不漏）。设备已没有点查询入口时按未完成处理（不能证明 GPU 已读完）；点表溢出
 * 的池保守按未完成上报，直到池摘出注册表（销毁）。未完成或查询失败的队列与点
 * 在 *out_queue、*out_point 交出，供原因行使用。 */
static HRESULT
cmd_pool_points_status(struct d3d12_cmd_pool *pool, void **out_queue,
                       uint64_t *out_point)
{
   struct {
      void *queue;
      uint64_t point;
   } snap[D3D12_CMD_POOL_POINT_SLOTS];
   bool completed[D3D12_CMD_POOL_POINT_SLOTS];
   struct d3d12_device *dev = pool->dev;
   HRESULT result = S_OK;
   void *q = NULL;
   uint64_t p = 0u;
   uint32_t n = 0, i;
   bool overflow;

   AcquireSRWLockExclusive(&cmd_pool_registry_lock);
   overflow = pool->points_overflow;
   for (i = 0; i < D3D12_CMD_POOL_POINT_SLOTS; i++) {
      if (pool->points[i].point == 0u)
         continue;
      snap[n].queue = pool->points[i].queue;
      snap[n].point = pool->points[i].point;
      completed[n] = false;
      n++;
   }
   ReleaseSRWLockExclusive(&cmd_pool_registry_lock);

   for (i = 0; i < n; i++) {
      HRESULT hr;

      if (dev == NULL || dev->backend == NULL ||
          dev->backend->queue_point_done == NULL)
         hr = S_FALSE;
      else
         hr = d3d12_queue_point_done_key(dev, snap[i].queue, snap[i].point);
      if (hr == S_OK) {
         completed[i] = true;
         continue;
      }
      if (hr == S_FALSE) {
         /* 点表溢出（result 已置 S_FALSE 但没有队列与点）时也补上第一个未完成
          * 的项，原因行据此写出真实的队列与点。 */
         if (result == S_OK)
            result = S_FALSE;
         if (q == NULL) {
            q = snap[i].queue;
            p = snap[i].point;
         }
      } else {
         /* 查询失败优先于未完成上报：调用方按"不能证明完成"处理，原因行里带
          * 失败的返回码。 */
         if (result == S_OK || result == S_FALSE) {
            result = hr;
            q = snap[i].queue;
            p = snap[i].point;
         }
      }
   }

   if (overflow && result == S_OK)
      result = S_FALSE;

   AcquireSRWLockExclusive(&cmd_pool_registry_lock);
   for (i = 0; i < n; i++) {
      uint32_t k;

      if (!completed[i])
         continue;
      for (k = 0; k < D3D12_CMD_POOL_POINT_SLOTS; k++) {
         if (pool->points[k].queue == snap[i].queue &&
             pool->points[k].point == snap[i].point) {
            pool->points[k].queue = NULL;
            pool->points[k].point = 0u;
            break;
         }
      }
   }
   ReleaseSRWLockExclusive(&cmd_pool_registry_lock);

   if (out_queue != NULL)
      *out_queue = q;
   if (out_point != NULL)
      *out_point = p;
   return result;
}

/* 池复位/销毁时池里有已 Close 未提交的列表的计数原因行：第一次写关键行，之后
 * 只在详细开关下写；汇总行照常计次。不是 E 级：合法复位/销毁不阻断，旧列表之后
 * 若被提交由提交入口的世代校验整批拒绝。 */
static void
cmd_pool_log_closed_unsubmitted(const char *entry, struct d3d12_cmd_pool *pool,
                                uint32_t closed)
{
   char key[96];

   snprintf(key, sizeof(key), "pool %p closed unsubmitted", (void *)pool);
   d3d12_log_first(entry, key,
                   "%s: command pool %p: %u closed command list(s) were not "
                   "submitted; the pool %s discards them and any later "
                   "submission of such a list is rejected",
                   entry, (void *)pool, closed,
                   strcmp(entry, "pfnDestroyCommandPool") == 0 ? "destroy"
                                                              : "reset");
}

/* 复位点的 E 级原因行：同一池、同一队列、同一点只写第一次（之后只计数；
 * 详细开关打开时写详细行）。键里带池、队列与点，不同的点各自留下第一行。 */
static void
cmd_pool_log_reset_gate(struct d3d12_cmd_pool *pool, void *queue, uint64_t point,
                        HRESULT hr)
{
   char key[128];

   if (SUCCEEDED(hr)) {
      snprintf(key, sizeof(key), "pool %p queue %p point %llu pending",
               (void *)pool, queue, (unsigned long long)point);
      if (d3d12_log_count("pfnResetCommandPool", key) > 1)
         return;
      d3d12_log_error("pfnResetCommandPool: command pool %p: the last "
                      "submission point %llu of queue %p is not complete, the "
                      "pool is not reset now: the reset is pending until that "
                      "point completes, the used command buffer(s) are kept",
                      (void *)pool, (unsigned long long)point, queue);
   } else {
      snprintf(key, sizeof(key), "pool %p queue %p point %llu hr 0x%08lx",
               (void *)pool, queue, (unsigned long long)point,
               (unsigned long)hr);
      if (d3d12_log_count("pfnResetCommandPool", key) > 1)
         return;
      d3d12_log_error("pfnResetCommandPool: command pool %p: reading the last "
                      "submission point %llu of queue %p failed (HRESULT "
                      "0x%08lx), the pool is not reset now: the reset is "
                      "pending, the used command buffer(s) are kept",
                      (void *)pool, (unsigned long long)point, queue,
                      (unsigned long)hr);
   }
}

/* 做一次后端池复位与池内收尾：经后端 cmd_pool_reset（flags 0）复位 PanVK
 * 命令池，把"已用"和推迟复位待回收的两条链表一并移入"空闲"，再复位临时缓冲、
 * CPU 内存区与两组查询池，累计复位次数加一，清掉 pending_reset。后端复位失败
 * 或后端缺失时写一行原因、什么都不动、返回失败（pending_reset 保持原状）。 */
static HRESULT
cmd_pool_finish_reset(struct d3d12_cmd_pool *pool, const char *entry)
{
   struct d3d12_device *dev = pool->dev;
   struct d3d12_cmd_pool_cmdbuf *node;
   uint32_t recycled = 0;
   HRESULT hr;

   if (dev == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_pool_reset == NULL) {
      D3D12_LOG_ONCE("no command pool backend",
                     "%s: this build has no command backend, command pool %p "
                     "is not reset", entry, (void *)pool);
      return E_FAIL;
   }
   hr = dev->backend->cmd->cmd_pool_reset(dev, pool->backend_pool);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend command pool reset failed",
                     "%s: command pool %p is not reset: backend cmd_pool_reset "
                     "returned HRESULT 0x%08lx", entry, (void *)pool,
                     (unsigned long)hr);
      return hr;
   }

   node = pool->used_head;
   while (node != NULL) {
      struct d3d12_cmd_pool_cmdbuf *next = node->next;

      node->next = pool->free_head;
      pool->free_head = node;
      recycled++;
      node = next;
   }
   pool->used_head = NULL;
   node = pool->pending_used_head;
   while (node != NULL) {
      struct d3d12_cmd_pool_cmdbuf *next = node->next;

      node->next = pool->free_head;
      pool->free_head = node;
      recycled++;
      node = next;
   }
   pool->pending_used_head = NULL;
   pool->pending_reset = false;
   pool->resets++;

   /* 临时缓冲、CPU 内存区与两组查询池同样在点完成后才回到起点（推迟复位期间
    * 它们在主机上保持原状，新的录制继续从当前位置往后分配）。 */
   d3d12_cmd_scratch_reset(pool);
   d3d12_cmd_cpu_reset(pool);
   d3d12_cmd_query_pools_reset(pool);

   d3d12_log_verbose("%s: command pool %p reset: %lu command buffer(s) "
                     "recycled", entry, (void *)pool,
                     (unsigned long)recycled);
   return S_OK;
}

/* 推迟复位的补做：点已完成、池里还没有复位之后新取用的命令缓冲（used_head 为
 * 空）时，补做后端复位并把待回收链表移入"空闲"。有 newer 命令缓冲时不补做：
 * 后端 cmd_pool_reset 会连同它们一起复位，而它们可能已录制好等提交；留下
 * pending_reset，下一次池复位或池销毁再收。返回真表示补做成功。 */
static bool
cmd_pool_complete_pending(struct d3d12_cmd_pool *pool, const char *entry)
{
   void *q = NULL;
   uint64_t p = 0u;
   HRESULT hr;

   if (!pool->pending_reset)
      return false;
   hr = cmd_pool_points_status(pool, &q, &p);
   if (hr != S_OK || pool->used_head != NULL)
      return false;
   return SUCCEEDED(cmd_pool_finish_reset(pool, entry));
}

/* 等本池全部提交点完成：时限内逐毫秒查一次（后端只提供点是否完成的查询）。
 * 没有记录时一次后端调用也不做（正常路径零额外开销）。全部完成返回真；查询
 * 失败或超过时限写一行 E 级原因行并返回假（调用方按"留下不拆"处理）。 */
static bool
cmd_pool_wait_points(struct d3d12_cmd_pool *pool, struct d3d12_device *dev,
                     const char *entry)
{
   unsigned long waited = 0;
   unsigned limit = cmd_pool_wait_limit_ms;
   void *q = NULL;
   uint64_t p = 0u;
   HRESULT hr;
   char key[128];

   for (;;) {
      hr = cmd_pool_points_status(pool, &q, &p);
      if (hr == S_OK)
         return true;
      if (hr != S_FALSE) {
         snprintf(key, sizeof(key), "pool %p queue %p point %llu hr 0x%08lx",
                  (void *)pool, q, (unsigned long long)p,
                  (unsigned long)hr);
         if (d3d12_log_count(entry, key) <= 1)
            d3d12_log_error("%s: command pool %p: reading the last submission "
                            "point %llu of queue %p failed (HRESULT 0x%08lx), "
                            "the pool is not dismantled: the GPU may still "
                            "read its command buffers", entry, (void *)pool,
                            (unsigned long long)p, q, (unsigned long)hr);
         return false;
      }
      if (waited >= limit) {
         snprintf(key, sizeof(key), "pool %p queue %p point %llu timeout",
                  (void *)pool, q, (unsigned long long)p);
         if (d3d12_log_count(entry, key) <= 1)
            d3d12_log_error("%s: command pool %p: the last submission point "
                            "%llu of queue %p is not complete after %u ms, "
                            "the pool is not dismantled: the GPU may still "
                            "read its command buffers", entry, (void *)pool,
                            (unsigned long long)p, q, limit);
         return false;
      }
      Sleep(1);
      waited++;
   }
}

void
d3d12_cmd_pool_note_submit(struct d3d12_cmd_pool *pool, void *queue,
                           uint64_t point)
{
   struct d3d12_cmd_pool *p;
   uint32_t i;
   int slot = -1;
   bool overflow = false;

   if (pool == NULL || queue == NULL || point == 0u)
      return;
   AcquireSRWLockExclusive(&cmd_pool_registry_lock);
   for (p = cmd_pool_registry_head; p != NULL; p = p->registry_next) {
      if (p == pool)
         break;
   }
   /* 找不到（池已销毁、私有内存被复用的旧列表指针）：不碰那块内存。 */
   if (p == NULL) {
      ReleaseSRWLockExclusive(&cmd_pool_registry_lock);
      return;
   }
   for (i = 0; i < D3D12_CMD_POOL_POINT_SLOTS; i++) {
      if (pool->points[i].point != 0u && pool->points[i].queue == queue) {
         if (point > pool->points[i].point)
            pool->points[i].point = point;
         ReleaseSRWLockExclusive(&cmd_pool_registry_lock);
         return;
      }
      if (pool->points[i].point == 0u && slot < 0)
         slot = (int)i;
   }
   if (slot < 0) {
      /* 满了：不在全局注册表锁内调后端查点（queue_point_done 会走 check_status
       * 可能进内核）；直接置溢出标志。不丢点：这个池从此按"有未证明完成的提交"
       * 处理，复位/销毁走未完成路径（见 cmd_pool_points_status），不提前释放。 */
      pool->points_overflow = true;
      overflow = true;
   } else {
      pool->points[slot].queue = queue;
      pool->points[slot].point = point;
   }
   ReleaseSRWLockExclusive(&cmd_pool_registry_lock);
   if (overflow) {
      D3D12_LOG_ONCE("submission point slots full",
                     "d3d12_cmd_pool_note_submit: command pool %p: no free "
                     "submission point slot for queue %p point %llu, the point "
                     "is not recorded; the pool is now treated as having an "
                     "unproven submission (resets stay pending, destroys wait)",
                     (void *)pool, queue, (unsigned long long)point);
   }
}

void
d3d12_cmd_pool_forget_queue(struct d3d12_device *dev, void *queue_key,
                            bool skip_wait, const char *entry)
{
   struct d3d12_cmd_pool *pool;
   uint64_t max_point = 0u;
   uint32_t count = 0u;
   unsigned long waited = 0;
   HRESULT done = S_OK;

   if (dev == NULL || queue_key == NULL)
      return;
   if (entry == NULL)
      entry = "pfnDestroyCommandQueue";

   AcquireSRWLockExclusive(&cmd_pool_registry_lock);
   for (pool = cmd_pool_registry_head; pool != NULL; pool = pool->registry_next) {
      uint32_t i;

      if (pool->dev != dev)
         continue;
      for (i = 0; i < D3D12_CMD_POOL_POINT_SLOTS; i++) {
         if (pool->points[i].point == 0u ||
             pool->points[i].queue != queue_key)
            continue;
         count++;
         if (pool->points[i].point > max_point)
            max_point = pool->points[i].point;
      }
   }
   ReleaseSRWLockExclusive(&cmd_pool_registry_lock);
   if (count == 0u)
      return;

   /* 队列还没交给后端拆：先在锁外等它上面最大的池提交点完成（skip_wait 为真
    * 即设备已移除时不等），再在锁内清掉记录；清掉之后池的复位与销毁看到的都是
    * 已完成，不会再访问这条即将释放的队列。判点走稳定队列键（真设备直读完成
    * 时间线，不进内核；队列拆掉后该键也只是 GONE 后按已完成）。 */
   if (!skip_wait && max_point != 0u && dev->backend != NULL &&
       dev->backend->queue_point_done != NULL) {
      for (;;) {
         done = d3d12_queue_point_done_key(dev, queue_key, max_point);
         if (done != S_FALSE || waited >= D3D12_CMD_POOL_WAIT_MS)
            break;
         Sleep(1);
         waited++;
      }
      if (done != S_OK) {
         d3d12_log_once(entry, "command pool point wait",
                        "%s: queue %p: command pool completion point %llu is "
                        "%s (HRESULT 0x%08lx); the records that name this queue "
                        "are cleared anyway, because the queue is released "
                        "next", entry, queue_key,
                        (unsigned long long)max_point,
                        done == S_FALSE ? "not completed in time"
                                        : "not readable",
                        (unsigned long)done);
      }
   }

   AcquireSRWLockExclusive(&cmd_pool_registry_lock);
   for (pool = cmd_pool_registry_head; pool != NULL; pool = pool->registry_next) {
      uint32_t i;

      if (pool->dev != dev)
         continue;
      for (i = 0; i < D3D12_CMD_POOL_POINT_SLOTS; i++) {
         if (pool->points[i].point == 0u ||
             pool->points[i].queue != queue_key)
            continue;
         pool->points[i].queue = NULL;
         pool->points[i].point = 0u;
      }
   }
   ReleaseSRWLockExclusive(&cmd_pool_registry_lock);
   d3d12_log("%s: queue %p: %u command pool completion point record(s) up to "
             "point %llu cleared before the queue is released", entry,
             queue_key, count, (unsigned long long)max_point);
}

/* ---- 复位世代号与已 Close 未提交计数（ISS-UMC-KMOD-T564 的 B2） ----------- */

uint32_t
d3d12_cmd_pool_reset_generation(const struct d3d12_cmd_pool *pool)
{
   if (pool == NULL || pool->magic != D3D12_CMD_POOL_MAGIC)
      return 0u;
   return (uint32_t)InterlockedCompareExchange(
      (volatile LONG *)&((struct d3d12_cmd_pool *)pool)->reset_gen, 0, 0);
}

bool
d3d12_cmd_pool_generation_current(const struct d3d12_cmd_pool *pool,
                                  uint32_t recorded_gen)
{
   struct d3d12_cmd_pool *p;
   bool ok = false;

   if (pool == NULL)
      return false;
   AcquireSRWLockExclusive(&cmd_pool_registry_lock);
   for (p = cmd_pool_registry_head; p != NULL; p = p->registry_next) {
      if (p == pool)
         break;
   }
   /* 注册表里找到的 p 一定存活：只读 p 的世代，不解引用调用方给的裸指针
    * （已 Close 列表所属池销毁之后 submit.pool 悬空）。找不到即池已销毁。 */
   if (p != NULL)
      ok = (uint32_t)InterlockedCompareExchange(
              (volatile LONG *)&p->reset_gen, 0, 0) == recorded_gen;
   ReleaseSRWLockExclusive(&cmd_pool_registry_lock);
   return ok;
}

void
d3d12_cmd_pool_closed_add(struct d3d12_cmd_pool *pool)
{
   struct d3d12_cmd_pool *p;

   if (pool == NULL)
      return;
   AcquireSRWLockExclusive(&cmd_pool_registry_lock);
   for (p = cmd_pool_registry_head; p != NULL; p = p->registry_next) {
      if (p == pool)
         break;
   }
   if (p != NULL)
      InterlockedIncrement((volatile LONG *)&p->closed_unsubmitted);
   ReleaseSRWLockExclusive(&cmd_pool_registry_lock);
}

void
d3d12_cmd_pool_closed_drop(struct d3d12_cmd_pool *pool, uint32_t recorded_gen)
{
   struct d3d12_cmd_pool *p;

   if (pool == NULL)
      return;
   AcquireSRWLockExclusive(&cmd_pool_registry_lock);
   for (p = cmd_pool_registry_head; p != NULL; p = p->registry_next) {
      if (p == pool)
         break;
   }
   /* 池已销毁（不在注册表）或期间复位过（世代不符，旧计数已随复位清零）：只清
    * 列表自己的标志，不碰池的计数。 */
   if (p != NULL &&
       (uint32_t)InterlockedCompareExchange((volatile LONG *)&p->reset_gen, 0,
                                            0) == recorded_gen) {
      if ((uint32_t)InterlockedCompareExchange(
             (volatile LONG *)&p->closed_unsubmitted, 0, 0) != 0u)
         InterlockedDecrement((volatile LONG *)&p->closed_unsubmitted);
   }
   ReleaseSRWLockExclusive(&cmd_pool_registry_lock);
}

uint32_t
d3d12_cmd_pool_closed_unsubmitted(const struct d3d12_cmd_pool *pool)
{
   if (pool == NULL || pool->magic != D3D12_CMD_POOL_MAGIC)
      return 0u;
   return (uint32_t)InterlockedCompareExchange(
      (volatile LONG *)&((struct d3d12_cmd_pool *)pool)->closed_unsubmitted, 0,
      0);
}

void
d3d12_cmd_pool_set_wait_ms_for_test(unsigned ms)
{
   cmd_pool_wait_limit_ms = ms != 0u ? ms : D3D12_CMD_POOL_WAIT_MS;
}

/* ---- 命令列表一方用的入口 ------------------------------------------------- */

struct d3d12_cmd_pool *
d3d12_cmd_recorder_target_pool(const struct d3d12_cmd_recorder *recorder)
{
   if (!d3d12_cmd_recorder_is_created(recorder))
      return NULL;
   return recorder->target;
}

D3D12DDI_COMMAND_QUEUE_FLAGS
d3d12_cmd_recorder_queue_flags(const struct d3d12_cmd_recorder *recorder)
{
   if (!d3d12_cmd_recorder_is_created(recorder))
      return (D3D12DDI_COMMAND_QUEUE_FLAGS)0;
   return recorder->queue_flags;
}

/* 池上正在录制的列表；没有时返回 NULL。3D 列表与视频列表互斥，两者至多一个。 */
static void *
cmd_pool_recording_owner(const struct d3d12_cmd_pool *pool)
{
   if (pool->recording_list != NULL)
      return pool->recording_list;
   return pool->video_recording;
}

/* 取用命令缓冲并登记的公共实现：video 为真时登记进 video_recording，否则登记进
 * recording_list。两条路径的校验、链表操作与后端调用相同。 */
static HRESULT
cmd_pool_acquire_owner(struct d3d12_cmd_pool *pool, void *owner, int video,
                       void **out_cmdbuf)
{
   struct d3d12_cmd_pool_cmdbuf *node, *fresh = NULL;
   void *reuse;
   HRESULT hr;

   if (out_cmdbuf != NULL)
      *out_cmdbuf = NULL;
   if (pool == NULL || pool->magic != D3D12_CMD_POOL_MAGIC) {
      D3D12_LOG_ONCE("command pool not created",
                     "d3d12_cmd_pool_acquire: command pool %p was not created "
                     "(magic 0x%08x), return E_FAIL (0x80004005)",
                     (void *)pool, pool != NULL ? pool->magic : 0);
      return E_FAIL;
   }
   if (out_cmdbuf == NULL) {
      D3D12_LOG_ONCE("null command buffer output",
                     "d3d12_cmd_pool_acquire: invalid argument: out_cmdbuf is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   /* 登记 NULL 会让"同一池一张录制中"与"录制中复位被拒"两道闸静默失效：
    * 写原因、拒绝。 */
   if (owner == NULL) {
      D3D12_LOG_ONCE("null recording command list",
                     "d3d12_cmd_pool_acquire: command pool %p: recording_list "
                     "is NULL, return E_INVALIDARG (0x80070057)",
                     (void *)pool);
      return E_INVALIDARG;
   }

   /* 同一个池同一时间只供一张正在录制的列表：第二张写原因被拒。 */
   if (cmd_pool_recording_owner(pool) != NULL) {
      D3D12_LOG_ONCE("command pool is recording",
                     "d3d12_cmd_pool_acquire: command pool %p is already "
                     "recording for command list %p, command list %p is "
                     "rejected, return E_INVALIDARG (0x80070057)",
                     (void *)pool, cmd_pool_recording_owner(pool),
                     (void *)owner);
      return E_INVALIDARG;
   }

   /* 先看有没有被完成点闸推迟的池复位：点已完成且复位之后没有新的命令缓冲时
    * 补做后端复位并把待回收的链表移入空闲；未完成时不从 pending_used_head 取
    * （空闲链表为空就新建命令缓冲，走 reuse=NULL 的新分配路径），这样仍可能被
    * GPU 读的旧命令缓冲不会交给下一张列表重写。 */
   if (pool->pending_reset)
      (void)cmd_pool_complete_pending(pool, "d3d12_cmd_pool_acquire");

   /* 先取空闲的：结点连同句柄一起摘下来，成功路径上进"已用"链表，失败路径上
    * 放回空闲链表。空闲链表为空时先取结点再调后端：后端交回新命令缓冲之后
    * 不应再因主机内存不足收不了场。 */
   if (pool->free_head != NULL) {
      node = pool->free_head;
      pool->free_head = node->next;
      reuse = node->cmdbuf;
   } else {
      fresh = HeapAlloc(GetProcessHeap(), 0, sizeof(*fresh));
      if (fresh == NULL) {
         D3D12_LOG_ONCE("no host memory for the command buffer entry",
                        "d3d12_cmd_pool_acquire: command pool %p: no host "
                        "memory for a command buffer entry, return "
                        "E_OUTOFMEMORY (0x8007000e)", (void *)pool);
         return E_OUTOFMEMORY;
      }
      node = fresh;
      reuse = NULL;
   }

   if (pool->dev->backend == NULL ||
       pool->dev->backend->cmd->cmdbuf_acquire == NULL) {
      D3D12_LOG_ONCE("no command pool backend",
                     "d3d12_cmd_pool_acquire: this build has no command "
                     "backend, command pool %p does not serve a command "
                     "buffer, return E_FAIL (0x80004005)", (void *)pool);
      if (fresh != NULL)
         HeapFree(GetProcessHeap(), 0, fresh);
      else {
         node->next = pool->free_head;
         pool->free_head = node;
      }
      return E_FAIL;
   }

   hr = pool->dev->backend->cmd->cmdbuf_acquire(pool->dev, pool->backend_pool,
                                           reuse, out_cmdbuf);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend command buffer acquire failed",
                     "d3d12_cmd_pool_acquire: command pool %p: backend "
                     "cmdbuf_acquire returned HRESULT 0x%08lx, return 0x%08lx",
                     (void *)pool, (unsigned long)hr, (unsigned long)hr);
      /* 复用的句柄仍是池里有效的命令缓冲，放回空闲链表；新取的结点退回。 */
      if (fresh != NULL)
         HeapFree(GetProcessHeap(), 0, fresh);
      else {
         node->next = pool->free_head;
         pool->free_head = node;
      }
      return hr;
   }

   node->cmdbuf = *out_cmdbuf;
   node->next = pool->used_head;
   pool->used_head = node;
   if (video)
      pool->video_recording = owner;
   else
      pool->recording_list = owner;
   pool->acquired++;

   d3d12_log_verbose("d3d12_cmd_pool_acquire: command pool %p: command buffer "
                     "%p acquired for command list %p (reuse %s, free %lu, "
                     "used %lu)",
                     (void *)pool, *out_cmdbuf, owner,
                     reuse != NULL ? "yes" : "no",
                     (unsigned long)d3d12_cmd_pool_free_count(pool),
                     (unsigned long)d3d12_cmd_pool_used_count(pool));
   return S_OK;
}

HRESULT
d3d12_cmd_pool_acquire(struct d3d12_cmd_pool *pool,
                       struct d3d12_cmd_list *recording_list,
                       void **out_cmdbuf)
{
   return cmd_pool_acquire_owner(pool, recording_list, 0, out_cmdbuf);
}

HRESULT
d3d12_cmd_pool_acquire_video(struct d3d12_cmd_pool *pool, void *recording_owner,
                             void **out_cmdbuf)
{
   return cmd_pool_acquire_owner(pool, recording_owner, 1, out_cmdbuf);
}

HRESULT
d3d12_cmd_pool_recording_end(struct d3d12_cmd_pool *pool, void *cmdbuf)
{
   HRESULT hr;

   if (pool == NULL || pool->magic != D3D12_CMD_POOL_MAGIC) {
      D3D12_LOG_ONCE("command pool not created",
                     "d3d12_cmd_pool_recording_end: command pool %p was not "
                     "created (magic 0x%08x), return E_FAIL (0x80004005)",
                     (void *)pool, pool != NULL ? pool->magic : 0);
      return E_FAIL;
   }
   if (cmdbuf == NULL) {
      D3D12_LOG_ONCE("null command buffer",
                     "d3d12_cmd_pool_recording_end: invalid argument: cmdbuf "
                     "is NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   /* 登记在结束时一律解除：后端结束失败时命令列表一方进入出错态，但"正在
    * 录制"的登记不再挡池复位与下一次取用。 */
   pool->recording_list = NULL;
   pool->video_recording = NULL;

   if (pool->dev->backend == NULL || pool->dev->backend->cmd->cmdbuf_end == NULL) {
      D3D12_LOG_ONCE("no command pool backend",
                     "d3d12_cmd_pool_recording_end: this build has no command "
                     "backend, command buffer %p is not ended, return E_FAIL "
                     "(0x80004005)", cmdbuf);
      return E_FAIL;
   }

   hr = pool->dev->backend->cmd->cmdbuf_end(pool->dev, cmdbuf);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend command buffer end failed",
                     "d3d12_cmd_pool_recording_end: command buffer %p: "
                     "backend cmdbuf_end returned HRESULT 0x%08lx, return "
                     "0x%08lx", cmdbuf, (unsigned long)hr, (unsigned long)hr);
      return hr;
   }

   d3d12_log_verbose("d3d12_cmd_pool_recording_end: command pool %p: command "
                     "buffer %p ended", (void *)pool, cmdbuf);
   return S_OK;
}

void
d3d12_cmd_pool_release_recording(struct d3d12_cmd_pool *pool,
                                 struct d3d12_cmd_list *recording_list)
{
   if (pool == NULL || pool->magic != D3D12_CMD_POOL_MAGIC) {
      D3D12_LOG_ONCE("command pool not created",
                     "d3d12_cmd_pool_release_recording: command pool %p was "
                     "not created (magic 0x%08x), the recording is not "
                     "released", (void *)pool,
                     pool != NULL ? pool->magic : 0);
      return;
   }

   /* 登记的不是这张列表（含登记已清）时不动链表，只写一行详细行。 */
   if (pool->recording_list != recording_list) {
      d3d12_log_verbose("d3d12_cmd_pool_release_recording: command pool %p: "
                        "recording list is %p, not %p, the recording is not "
                        "released", (void *)pool,
                        (void *)pool->recording_list, (void *)recording_list);
      return;
   }

   pool->recording_list = NULL;
   d3d12_log_verbose("d3d12_cmd_pool_release_recording: command pool %p: "
                     "command list %p released the recording", (void *)pool,
                     (void *)recording_list);
}

void
d3d12_cmd_pool_release_recording_video(struct d3d12_cmd_pool *pool,
                                       void *recording_owner)
{
   if (pool == NULL || pool->magic != D3D12_CMD_POOL_MAGIC) {
      D3D12_LOG_ONCE("command pool not created",
                     "d3d12_cmd_pool_release_recording_video: command pool %p "
                     "was not created (magic 0x%08x), the recording is not "
                     "released", (void *)pool,
                     pool != NULL ? pool->magic : 0);
      return;
   }

   /* 登记的与参数不同（含登记已清）时不动登记，只写一行详细行。 */
   if (pool->video_recording != recording_owner) {
      d3d12_log_verbose("d3d12_cmd_pool_release_recording_video: command pool "
                        "%p: recording list is %p, not %p, the recording is "
                        "not released", (void *)pool,
                        (void *)pool->video_recording, recording_owner);
      return;
   }

   pool->video_recording = NULL;
   d3d12_log_verbose("d3d12_cmd_pool_release_recording_video: command pool %p: "
                     "video command list %p released the recording",
                     (void *)pool, recording_owner);
}

/* ---- 临时缓冲 -------------------------------------------------------------- */

/* 堆对象在块结点里的起点：块头按 16 字节对齐，堆对象的锁与指针要有对齐的地
 * 址。 */
static size_t
d3d12_cmd_scratch_heap_offset(void)
{
   return (sizeof(struct d3d12_cmd_scratch_block) + 15u) & ~(size_t)15u;
}

/* 块结点的字节数：块头加堆对象的私有内存。 */
static size_t
d3d12_cmd_scratch_node_bytes(void)
{
   return d3d12_cmd_scratch_heap_offset() + d3d12_heap_private_size();
}

/* 块内的对齐：把 used 向上取整到 align 的倍数。align 是 1～65536 的 2 的幂，
 * 由调用方先校验。 */
static uint64_t
d3d12_cmd_scratch_align_up(uint64_t used, uint64_t align)
{
   return (used + (align - 1u)) & ~(align - 1u);
}

/* 在已有的块里找放得下一段的地方：只在 64 KiB 的块里找，按 align 对齐之后看
 * 剩余长度。找到时经 out_offset 交出块内偏移并返回块；找不到时返回 NULL。
 * 复位之后各块起点相同，因此同一个分配序列会落在同一批块的同一偏移上。 */
static struct d3d12_cmd_scratch_block *
d3d12_cmd_scratch_find(struct d3d12_cmd_pool *pool, uint64_t size,
                       uint64_t align, uint64_t *out_offset)
{
   struct d3d12_cmd_scratch_block *block;

   /* 上次用到的块先试：常见的连续小分配都落在同一块里。 */
   if (pool->scratch_current != NULL &&
       pool->scratch_current->size == D3D12_CMD_SCRATCH_BLOCK_SIZE) {
      uint64_t offset =
         d3d12_cmd_scratch_align_up(pool->scratch_current->used, align);

      if (offset <= pool->scratch_current->size &&
          pool->scratch_current->size - offset >= size) {
         *out_offset = offset;
         return pool->scratch_current;
      }
   }

   for (block = pool->scratch_blocks; block != NULL; block = block->next) {
      uint64_t offset;

      if (block->size != D3D12_CMD_SCRATCH_BLOCK_SIZE)
         continue;
      offset = d3d12_cmd_scratch_align_up(block->used, align);
      if (offset > block->size)
         continue;
      if (block->size - offset < size)
         continue;
      *out_offset = offset;
      return block;
   }
   return NULL;
}

/* 给大于 64 KiB 的请求找块：只收已空闲（used 为 0，即池复位之后还没用过的）
 * 且容量不小于 bytes 的块，按链表的次序取第一块。找到时整块归这次请求，块内
 * 偏移为 0；找不到时返回 NULL。小请求不走这里，只落在 64 KiB 的块里。 */
static struct d3d12_cmd_scratch_block *
d3d12_cmd_scratch_find_large(struct d3d12_cmd_pool *pool, uint64_t bytes)
{
   struct d3d12_cmd_scratch_block *block;

   for (block = pool->scratch_blocks; block != NULL; block = block->next) {
      if (block->used != 0 || block->size < bytes)
         continue;
      return block;
   }
   return NULL;
}

/* 建一块临时缓冲：从进程堆取结点、在结点末尾就地建堆、在堆上建覆盖整块的
 * 缓冲。建法与着色器可见堆相同（d3d12_heap_create、运行时堆资源句柄为空、块
 * 上建覆盖整块的缓冲）；本堆 CPU 不可见（临时缓冲只由 GPU 读写），标志
 * BUFFERS，单节点。
 * make_current 为真时把这一块记为下次分配的首选（64 KiB 的块）。
 *
 * 失败时按相反次序收尾：建堆失败只释放结点（d3d12_heap_create 已释放核心层
 * 分配）；建缓冲失败拆掉刚建的堆，再释放结点。 */
static HRESULT
d3d12_cmd_scratch_block_create(struct d3d12_cmd_pool *pool, uint64_t bytes,
                               int make_current,
                               struct d3d12_cmd_scratch_block **out_block)
{
   struct d3d12_cmd_scratch_block *block;
   D3D12DDIARG_CREATEHEAP_0001 desc;
   D3D12DDI_HDEVICE hDevice;
   D3D12DDI_HHEAP hHeap;
   D3D12DDI_HRTRESOURCE h_rt;
   void *buffer = NULL;
   uint64_t address = 0;
   size_t node_bytes = d3d12_cmd_scratch_node_bytes();
   HRESULT hr;

   *out_block = NULL;
   block = HeapAlloc(GetProcessHeap(), 0, node_bytes);
   if (block == NULL) {
      D3D12_LOG_ONCE("no host memory for a scratch block",
                     "d3d12_cmd_pool_scratch: command pool %p: no host memory "
                     "for a %llu byte scratch block, return E_OUTOFMEMORY "
                     "(0x8007000e)", (void *)pool, (unsigned long long)bytes);
      return E_OUTOFMEMORY;
   }
   memset(block, 0, node_bytes);

   memset(&desc, 0, sizeof(desc));
   desc.ByteSize = bytes;
   desc.Alignment = 0;
   desc.MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
   desc.Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc.CreationNodeMask = 1;
   desc.VisibleNodeMask = 1;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = pool->dev;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = (uint8_t *)block + d3d12_cmd_scratch_heap_offset();
   memset(&h_rt, 0, sizeof(h_rt));
   h_rt.handle = NULL;
   block->heap = (struct d3d12_heap *)hHeap.pDrvPrivate;

   hr = d3d12_heap_create(hDevice, hHeap, h_rt, &desc);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("scratch heap create failed",
                     "d3d12_cmd_pool_scratch: command pool %p: heap for a %llu "
                     "byte scratch block was not created (HRESULT 0x%08x), "
                     "return 0x%08x", (void *)pool, (unsigned long long)bytes,
                     (unsigned)hr, (unsigned)hr);
      HeapFree(GetProcessHeap(), 0, block);
      return hr;
   }

   block->size = d3d12_heap_byte_size(block->heap);
   hr = pool->dev->backend->buffer_create(pool->dev,
                                          d3d12_heap_memory(block->heap), 0,
                                          block->size, &buffer, &address);
   if (FAILED(hr) || buffer == NULL) {
      hr = FAILED(hr) ? hr : E_FAIL;
      D3D12_LOG_ONCE("scratch buffer create failed",
                     "d3d12_cmd_pool_scratch: command pool %p: buffer over the "
                     "%llu byte scratch heap %p at offset 0 was not created "
                     "(HRESULT 0x%08x), the heap is released, return 0x%08x",
                     (void *)pool, (unsigned long long)block->size,
                     (void *)block->heap, (unsigned)hr, (unsigned)hr);
      d3d12_heap_destroy(hDevice, hHeap);
      HeapFree(GetProcessHeap(), 0, block);
      return hr;
   }

   block->buffer = buffer;
   block->gpu_address = d3d12_heap_address(block->heap);
   block->next = pool->scratch_blocks;
   pool->scratch_blocks = block;
   if (make_current)
      pool->scratch_current = block;

   d3d12_log_verbose("d3d12_cmd_pool_scratch: command pool %p: %llu byte "
                     "scratch block %p created (heap %p, buffer %p, GPU "
                     "address=0x%016llx)",
                     (void *)pool, (unsigned long long)block->size,
                     (void *)block, (void *)block->heap, buffer,
                     (unsigned long long)block->gpu_address);
   *out_block = block;
   return S_OK;
}

/* 拆一块：先拆缓冲、再拆堆、最后释放结点。堆对象在结点末尾，拆堆之后不能再
 * 读结点里的字段。 */
static void
d3d12_cmd_scratch_block_destroy(struct d3d12_cmd_pool *pool,
                                struct d3d12_cmd_scratch_block *block)
{
   D3D12DDI_HDEVICE hDevice;
   D3D12DDI_HHEAP hHeap;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = pool->dev;
   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = block->heap;

   if (block->buffer != NULL && pool->dev->backend != NULL &&
       pool->dev->backend->buffer_destroy != NULL)
      pool->dev->backend->buffer_destroy(pool->dev, block->buffer);
   d3d12_heap_destroy(hDevice, hHeap);
   HeapFree(GetProcessHeap(), 0, block);
}

/* 池复位的收尾：每块的已用长度回到 0，下次分配从第一块 64 KiB 的块开始。 */
static void
d3d12_cmd_scratch_reset(struct d3d12_cmd_pool *pool)
{
   struct d3d12_cmd_scratch_block *block;

   pool->scratch_current = NULL;
   for (block = pool->scratch_blocks; block != NULL; block = block->next) {
      block->used = 0;
      if (pool->scratch_current == NULL &&
          block->size == D3D12_CMD_SCRATCH_BLOCK_SIZE)
         pool->scratch_current = block;
   }
   pool->scratch_bytes = 0;
}

/* 池销毁的收尾：逐块拆掉。 */
static void
d3d12_cmd_scratch_teardown(struct d3d12_cmd_pool *pool)
{
   struct d3d12_cmd_scratch_block *block, *next;

   for (block = pool->scratch_blocks; block != NULL; block = next) {
      next = block->next;
      d3d12_cmd_scratch_block_destroy(pool, block);
   }
   pool->scratch_blocks = NULL;
   pool->scratch_current = NULL;
   pool->scratch_bytes = 0;
}

HRESULT
d3d12_cmd_pool_scratch(struct d3d12_cmd_pool *pool, uint64_t size,
                       uint64_t align, void **out_buffer, uint64_t *out_offset,
                       uint64_t *out_gpu_address)
{
   struct d3d12_cmd_scratch_block *block;
   uint64_t offset = 0;
   uint64_t bytes;
   HRESULT hr;

   if (out_buffer != NULL)
      *out_buffer = NULL;
   if (out_offset != NULL)
      *out_offset = 0;
   if (out_gpu_address != NULL)
      *out_gpu_address = 0;

   if (pool == NULL || pool->magic != D3D12_CMD_POOL_MAGIC) {
      D3D12_LOG_ONCE("command pool not created",
                     "d3d12_cmd_pool_scratch: command pool %p was not created "
                     "(magic 0x%08x), return E_FAIL (0x80004005)",
                     (void *)pool, pool != NULL ? pool->magic : 0);
      return E_FAIL;
   }
   if (out_buffer == NULL || out_offset == NULL || out_gpu_address == NULL) {
      D3D12_LOG_ONCE("null scratch output",
                     "d3d12_cmd_pool_scratch: command pool %p: invalid "
                     "argument: buffer=%p offset=%p gpu_address=%p is NULL, "
                     "return E_INVALIDARG (0x80070057)", (void *)pool,
                     (void *)out_buffer, (void *)out_offset,
                     (void *)out_gpu_address);
      return E_INVALIDARG;
   }
   if (size == 0) {
      D3D12_LOG_ONCE("scratch size is zero",
                     "d3d12_cmd_pool_scratch: command pool %p: scratch desc "
                     "rejected: size=0 (is zero), return E_INVALIDARG "
                     "(0x80070057)", (void *)pool);
      return E_INVALIDARG;
   }
   /* align 只收 1～65536 的 2 的幂：块内偏移按它取整，超过块大小时任何块都放
    * 不下。间接执行的参数按 4 字节对齐。 */
   if (align == 0 || (align & (align - 1u)) != 0 ||
       align > D3D12_CMD_SCRATCH_BLOCK_SIZE) {
      D3D12_LOG_ONCE("scratch align",
                     "d3d12_cmd_pool_scratch: command pool %p: scratch desc "
                     "rejected: align=%llu (is not a power of two in 1..65536), "
                     "return E_INVALIDARG (0x80070057)", (void *)pool,
                     (unsigned long long)align);
      return E_INVALIDARG;
   }
   /* 单独成块的请求按 64 KiB 取整：取整会回绕时不建块。 */
   if (size > UINT64_MAX - (D3D12_HEAP_SIZE_GRANULARITY - 1u)) {
      D3D12_LOG_ONCE("scratch size overflow",
                     "d3d12_cmd_pool_scratch: command pool %p: scratch desc "
                     "rejected: size=%llu (rounding to 64 KiB overflows), return "
                     "E_INVALIDARG (0x80070057)", (void *)pool,
                     (unsigned long long)size);
      return E_INVALIDARG;
   }
   if (pool->dev->backend == NULL ||
       pool->dev->backend->buffer_create == NULL) {
      D3D12_LOG_ONCE("no buffer create",
                     "d3d12_cmd_pool_scratch: this build has no buffer create "
                     "backend, command pool %p does not serve a %llu byte "
                     "scratch block, return E_FAIL (0x80004005)", (void *)pool,
                     (unsigned long long)size);
      return E_FAIL;
   }

   if (size > D3D12_CMD_SCRATCH_BLOCK_SIZE) {
      /* 比一块大的请求：池复位之后已空闲、容量足够的块可以再用（逐帧复位分配器
       * 的同一请求因此不再建块）；没有时新建一块，整块只归这次请求，块内的偏移
       * 因此是 0。 */
      bytes = d3d12_heap_size_rounded(size);
      block = d3d12_cmd_scratch_find_large(pool, bytes);
      if (block == NULL) {
         hr = d3d12_cmd_scratch_block_create(pool, bytes, 0, &block);
         if (FAILED(hr))
            return hr;
      }
      block->used = block->size;
   } else {
      uint64_t found_offset = 0;
      struct d3d12_cmd_scratch_block *found =
         d3d12_cmd_scratch_find(pool, size, align, &found_offset);

      if (found != NULL) {
         block = found;
         offset = found_offset;
      } else {
         hr = d3d12_cmd_scratch_block_create(
            pool, D3D12_CMD_SCRATCH_BLOCK_SIZE, 1, &block);
         if (FAILED(hr))
            return hr;
         offset = 0;
      }
      block->used = offset + size;
      pool->scratch_current = block;
   }

   pool->scratch_bytes += size;
   *out_buffer = block->buffer;
   *out_offset = offset;
   *out_gpu_address = block->gpu_address + offset;

   d3d12_log_verbose("d3d12_cmd_pool_scratch: command pool %p: %llu byte(s) "
                     "at offset=%llu align=%llu in scratch block %p, GPU "
                     "address=0x%016llx",
                     (void *)pool, (unsigned long long)size,
                     (unsigned long long)offset, (unsigned long long)align,
                     (void *)block, (unsigned long long)(block->gpu_address +
                                                          offset));
   return S_OK;
}

/* ---- CPU 内存区 ------------------------------------------------------------ */

/* 块内载荷的起点：块头按 D3D12_CMD_CPU_ALIGN 取整，载荷要有对齐的地址。块首
 * 也必须按同一对齐给出，见下面的 d3d12_cmd_cpu_block_alloc。 */
static size_t
d3d12_cmd_cpu_payload_offset(void)
{
   return (sizeof(struct d3d12_cmd_cpu_block) + (size_t)(D3D12_CMD_CPU_ALIGN - 1u)) &
          ~(size_t)(D3D12_CMD_CPU_ALIGN - 1u);
}

/* 块内偏移向上取整到 align 的倍数。align 是 1～16 的 2 的幂，由入口先校验。 */
static uint64_t
d3d12_cmd_cpu_align_up(uint64_t used, uint64_t align)
{
   return (used + (align - 1u)) & ~(align - 1u);
}

/* 建块与拆块用同一对分配器。载荷的地址是块首加一个按 16 字节取整的块头，块首
 * 因此也要 16 字节对齐：64 位进程的 HeapAlloc 保证 16 字节对齐；32 位进程的
 * HeapAlloc 只保证 8 字节对齐（模块约定载荷 16 字节对齐，见 d3d12_video_list.c
 * 的文件头），32 位一支改用 _aligned_malloc 把块首对齐到 16。两支的分配字节数
 * 相同，载荷与块首的换算不变；64 位仍走 HeapAlloc，分配结果与块头布局不变。 */
#if defined(_WIN64)
static void *
d3d12_cmd_cpu_block_alloc(size_t node_bytes)
{
   return HeapAlloc(GetProcessHeap(), 0, node_bytes);
}

static void
d3d12_cmd_cpu_block_free(struct d3d12_cmd_cpu_block *block)
{
   HeapFree(GetProcessHeap(), 0, block);
}
#else
static void *
d3d12_cmd_cpu_block_alloc(size_t node_bytes)
{
   return _aligned_malloc(node_bytes, (size_t)D3D12_CMD_CPU_ALIGN);
}

static void
d3d12_cmd_cpu_block_free(struct d3d12_cmd_cpu_block *block)
{
   _aligned_free(block);
}
#endif

/* 建一块 CPU 内存：结点与载荷同一块内存，块首与载荷起点都按 16 字节对齐
 * （见 d3d12_cmd_cpu_block_alloc）。失败时写一行原因、返回 NULL。make_current 为
 * 真时记为下次分配的首选（64 KiB 的块）。 */
static struct d3d12_cmd_cpu_block *
d3d12_cmd_cpu_block_create(struct d3d12_cmd_pool *pool, uint64_t bytes,
                           int make_current)
{
   struct d3d12_cmd_cpu_block *block;
   size_t offset = d3d12_cmd_cpu_payload_offset();
   size_t node_bytes;

   if (bytes > SIZE_MAX - offset) {
      D3D12_LOG_ONCE("cpu block is too large",
                     "d3d12_cmd_pool_cpu_alloc: command pool %p: a %llu byte "
                     "CPU block does not fit the host allocator, return NULL",
                     (void *)pool, (unsigned long long)bytes);
      return NULL;
   }
   node_bytes = offset + (size_t)bytes;

   block = d3d12_cmd_cpu_block_alloc(node_bytes);
   if (block == NULL) {
      D3D12_LOG_ONCE("no host memory for a cpu block",
                     "d3d12_cmd_pool_cpu_alloc: command pool %p: no host "
                     "memory for a %llu byte CPU block, return NULL",
                     (void *)pool, (unsigned long long)bytes);
      return NULL;
   }
   memset(block, 0, node_bytes);
   block->size = bytes;
   block->used = 0;
   block->next = pool->cpu_blocks;
   pool->cpu_blocks = block;
   if (make_current)
      pool->cpu_current = block;

   d3d12_log_verbose("d3d12_cmd_pool_cpu_alloc: command pool %p: %llu byte CPU "
                     "block %p created", (void *)pool,
                     (unsigned long long)bytes, (void *)block);
   return block;
}

/* 池复位的收尾：64 KiB 的块回到起点并保留，单独的大块释放（块内的记录与参数
 * 块随池复位一起作废）。 */
static void
d3d12_cmd_cpu_reset(struct d3d12_cmd_pool *pool)
{
   struct d3d12_cmd_cpu_block **link = &pool->cpu_blocks;

   pool->cpu_current = NULL;
   while (*link != NULL) {
      struct d3d12_cmd_cpu_block *block = *link;

      if (block->size != D3D12_CMD_CPU_BLOCK_SIZE) {
         *link = block->next;
         d3d12_cmd_cpu_block_free(block);
         continue;
      }
      block->used = 0;
      if (pool->cpu_current == NULL)
         pool->cpu_current = block;
      link = &block->next;
   }
   pool->cpu_bytes = 0;
}

/* 池销毁的收尾：逐块释放。 */
static void
d3d12_cmd_cpu_teardown(struct d3d12_cmd_pool *pool)
{
   struct d3d12_cmd_cpu_block *block, *next;

   for (block = pool->cpu_blocks; block != NULL; block = next) {
      next = block->next;
      d3d12_cmd_cpu_block_free(block);
   }
   pool->cpu_blocks = NULL;
   pool->cpu_current = NULL;
   pool->cpu_bytes = 0;
}

void *
d3d12_cmd_pool_cpu_alloc(struct d3d12_cmd_pool *pool, size_t bytes,
                         size_t align)
{
   struct d3d12_cmd_cpu_block *block;
   uint64_t offset = 0;

   if (pool == NULL || pool->magic != D3D12_CMD_POOL_MAGIC) {
      D3D12_LOG_ONCE("command pool not created",
                     "d3d12_cmd_pool_cpu_alloc: command pool %p was not "
                     "created (magic 0x%08x), return NULL", (void *)pool,
                     pool != NULL ? pool->magic : 0);
      return NULL;
   }
   /* align 只收 1～16 的 2 的幂：块内载荷起点按 16 字节对齐，更大的对齐没有
    * 保证。 */
   if (align == 0 || (align & (align - 1u)) != 0 ||
       align > D3D12_CMD_CPU_ALIGN) {
      D3D12_LOG_ONCE("cpu alloc align",
                     "d3d12_cmd_pool_cpu_alloc: command pool %p: request "
                     "rejected: align=%llu (is not a power of two in 1..16), "
                     "return NULL", (void *)pool,
                     (unsigned long long)align);
      return NULL;
   }
   if (bytes == 0) {
      D3D12_LOG_ONCE("cpu alloc size is zero",
                     "d3d12_cmd_pool_cpu_alloc: command pool %p: request "
                     "rejected: size=0 (is zero), return NULL", (void *)pool);
      return NULL;
   }
   if (pool->cpu_fail_for_test) {
      pool->cpu_fail_for_test = 0;
      D3D12_LOG_ONCE("cpu alloc injected failure",
                     "d3d12_cmd_pool_cpu_alloc: command pool %p: a %llu byte "
                     "request failed by the test hook, return NULL",
                     (void *)pool, (unsigned long long)bytes);
      return NULL;
   }

   if ((uint64_t)bytes + (align - 1u) > D3D12_CMD_CPU_BLOCK_SIZE) {
      uint64_t wanted = d3d12_cmd_cpu_align_up((uint64_t)bytes, D3D12_CMD_CPU_BLOCK_SIZE);

      /* 比一块大（或对齐之后放不进一块）的请求：单独给一块，整块只归这次
       * 请求，块内偏移因此是 0。池复位之后已空闲的块可以再用。 */
      for (block = pool->cpu_blocks; block != NULL; block = block->next) {
         if (block->size != D3D12_CMD_CPU_BLOCK_SIZE && block->used == 0 &&
             block->size >= wanted)
            break;
      }
      if (block == NULL)
         block = d3d12_cmd_cpu_block_create(pool, wanted, 0);
      if (block == NULL)
         return NULL;
      block->used = block->size;
   } else {
      if (pool->cpu_current != NULL) {
         uint64_t offset_current =
            d3d12_cmd_cpu_align_up(pool->cpu_current->used, align);

         if (offset_current <= pool->cpu_current->size &&
             pool->cpu_current->size - offset_current >= (uint64_t)bytes) {
            offset = offset_current;
            block = pool->cpu_current;
         } else {
            block = NULL;
         }
      } else {
         block = NULL;
      }
      if (block != NULL) {
         block->used = offset + bytes;
      } else {
         for (block = pool->cpu_blocks; block != NULL; block = block->next) {
            uint64_t found;

            if (block->size != D3D12_CMD_CPU_BLOCK_SIZE)
               continue;
            found = d3d12_cmd_cpu_align_up(block->used, align);
            if (found > block->size)
               continue;
            if (block->size - found < (uint64_t)bytes)
               continue;
            offset = found;
            break;
         }
         if (block == NULL) {
            block = d3d12_cmd_cpu_block_create(pool, D3D12_CMD_CPU_BLOCK_SIZE, 1);
            if (block == NULL)
               return NULL;
            offset = 0;
         }
         block->used = offset + bytes;
         pool->cpu_current = block;
      }
   }

   pool->cpu_bytes += bytes;
   d3d12_log_verbose("d3d12_cmd_pool_cpu_alloc: command pool %p: %llu byte(s) "
                     "at offset=%llu align=%llu in CPU block %p",
                     (void *)pool, (unsigned long long)bytes,
                     (unsigned long long)offset, (unsigned long long)align,
                     (void *)block);
   return (uint8_t *)block + d3d12_cmd_cpu_payload_offset() + (size_t)offset;
}

uint32_t
d3d12_cmd_pool_cpu_block_count(const struct d3d12_cmd_pool *pool)
{
   const struct d3d12_cmd_cpu_block *block;
   uint32_t count = 0;

   if (pool == NULL || pool->magic != D3D12_CMD_POOL_MAGIC)
      return 0;
   for (block = pool->cpu_blocks; block != NULL; block = block->next)
      count++;
   return count;
}

uint64_t
d3d12_cmd_pool_cpu_bytes(const struct d3d12_cmd_pool *pool)
{
   if (pool == NULL || pool->magic != D3D12_CMD_POOL_MAGIC)
      return 0;
   return pool->cpu_bytes;
}

void
d3d12_cmd_pool_cpu_alloc_fail_for_test(struct d3d12_cmd_pool *pool, int fail)
{
   if (pool == NULL || pool->magic != D3D12_CMD_POOL_MAGIC)
      return;
   pool->cpu_fail_for_test = fail != 0;
}

/* ---- 遮挡查询池与流输出统计查询池（虚拟查询） ------------------------------ */

/* 查询种类到组下标的换算：遮挡 0、流输出统计 1。其余取值返回 -1，由调用方拒绝。 */
static int
cmd_query_set_index(uint32_t kind)
{
   switch (kind) {
   case D3D12_QUERY_KIND_OCCLUSION:
      return 0;
   case D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM:
      return 1;
   default:
      return -1;
   }
}

/* 查询种类的名字，只用于日志行；kind 已经过 cmd_query_set_index 校验。 */
static const char *
cmd_query_kind_name(uint32_t kind)
{
   return kind == D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM
             ? "stream output statistics"
             : "occlusion";
}

/* 建一个指定种类的查询池并在主机上整池复位，成功后挂到这一组的链表末尾。
 *
 * 失败时不留池、不留结点：建池失败只释放结点；整池复位失败时拆掉刚建的池再
 * 释放结点（后端建与拆的调用总是成对，单测按次数核对）。两种失败都写一行对象、
 * 字段与取值，回后端的 HRESULT；失败之后下次取槽重试建池。 */
static HRESULT
d3d12_cmd_query_pool_create(struct d3d12_cmd_pool *pool, uint32_t kind,
                            struct d3d12_cmd_query_pool **out_node)
{
   struct d3d12_device *dev = pool->dev;
   struct d3d12_cmd_query_set *set =
      &pool->query_sets[cmd_query_set_index(kind)];
   struct d3d12_cmd_query_pool *node;
   const char *what = cmd_query_kind_name(kind);
   const bool stream = kind == D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM;
   void *backend_pool = NULL;
   HRESULT hr;

   *out_node = NULL;

   node = HeapAlloc(GetProcessHeap(), 0, sizeof(*node));
   if (node == NULL) {
      D3D12_LOG_ONCE("no host memory for a query pool entry",
                     "d3d12_cmd_pool_query_slot: command pool %p: no host "
                     "memory for a %s query pool entry, return "
                     "E_OUTOFMEMORY (0x8007000e)", (void *)pool, what);
      return E_OUTOFMEMORY;
   }

   hr = dev->backend->query_pool_create(dev, kind, D3D12_CMD_QUERY_POOL_SLOTS,
                                        0, &backend_pool);
   if (FAILED(hr) || backend_pool == NULL) {
      hr = FAILED(hr) ? hr : E_FAIL;
      D3D12_LOG_ONCE(stream
                        ? "backend stream output query pool create failed"
                        : "backend occlusion query pool create failed",
                     "d3d12_cmd_pool_query_slot: command pool %p: %s query "
                     "pool with %u slot(s) was not created (kind %u, "
                     "statistics bits 0): backend query_pool_create returned "
                     "HRESULT 0x%08lx, return 0x%08lx",
                     (void *)pool, what, D3D12_CMD_QUERY_POOL_SLOTS,
                     (unsigned)kind, (unsigned long)hr, (unsigned long)hr);
      HeapFree(GetProcessHeap(), 0, node);
      return hr;
   }

   /* Vulkan 要求查询在开始之前复位过：新池的每个槽都在主机上复位一次。 */
   hr = dev->backend->query_pool_reset(dev, backend_pool, 0,
                                       D3D12_CMD_QUERY_POOL_SLOTS);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE(stream ? "stream output query pool reset failed"
                            : "occlusion query pool reset failed",
                     "d3d12_cmd_pool_query_slot: command pool %p: %s query "
                     "pool %p was not reset on the host (kind %u, first=0, "
                     "count=%u): backend query_pool_reset returned HRESULT "
                     "0x%08lx, the pool is destroyed, return 0x%08lx",
                     (void *)pool, what, backend_pool, (unsigned)kind,
                     D3D12_CMD_QUERY_POOL_SLOTS, (unsigned long)hr,
                     (unsigned long)hr);
      dev->backend->query_pool_destroy(dev, backend_pool);
      HeapFree(GetProcessHeap(), 0, node);
      return hr;
   }

   node->backend_pool = backend_pool;
   node->next = NULL;
   if (set->pools_last != NULL)
      set->pools_last->next = node;
   else
      set->pools = node;
   set->pools_last = node;
   set->pool_count++;

   d3d12_log_verbose("d3d12_cmd_query_pool_create: command pool %p: %s query "
                     "pool %p with %u slot(s) created",
                     (void *)pool, what, backend_pool,
                     D3D12_CMD_QUERY_POOL_SLOTS);
   *out_node = node;
   return S_OK;
}

HRESULT
d3d12_cmd_pool_query_slot_run(struct d3d12_cmd_pool *pool, uint32_t kind,
                              uint32_t count, void **out_backend_pool,
                              uint32_t *out_index)
{
   struct d3d12_cmd_query_set *set;
   struct d3d12_cmd_query_pool *node;
   const char *what;
   int set_index;
   uint32_t index;
   HRESULT hr;

   if (out_backend_pool != NULL)
      *out_backend_pool = NULL;
   if (out_index != NULL)
      *out_index = 0;

   if (pool == NULL || pool->magic != D3D12_CMD_POOL_MAGIC) {
      D3D12_LOG_ONCE("command pool not created",
                     "d3d12_cmd_pool_query_slot: command pool %p was not "
                     "created (magic 0x%08x), return E_FAIL (0x80004005)",
                     (void *)pool, pool != NULL ? pool->magic : 0);
      return E_FAIL;
   }
   set_index = cmd_query_set_index(kind);
   if (set_index < 0) {
      D3D12_LOG_ONCE("query slot kind",
                     "d3d12_cmd_pool_query_slot: command pool %p: rejected: "
                     "kind=%u (is neither occlusion %u nor transform feedback "
                     "stream %u), return E_INVALIDARG (0x80070057)",
                     (void *)pool, (unsigned)kind,
                     (unsigned)D3D12_QUERY_KIND_OCCLUSION,
                     (unsigned)D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM);
      return E_INVALIDARG;
   }
   set = &pool->query_sets[set_index];
   what = cmd_query_kind_name(kind);
   if (out_backend_pool == NULL || out_index == NULL) {
      D3D12_LOG_ONCE("null query slot output",
                     "d3d12_cmd_pool_query_slot: command pool %p: invalid "
                     "argument: pool=%p index=%p is NULL, return E_INVALIDARG "
                     "(0x80070057)", (void *)pool, (void *)out_backend_pool,
                     (void *)out_index);
      return E_INVALIDARG;
   }
   /* 一段要的连续槽数：多视图通道里的查询按视图数占 N 个连续槽（Vulkan 规定
    * 多视图的查询结果从首槽起按视图写 N 个下标）。0 个不成一段，多于一池的槽数
    * 取不出连续的一段。 */
   if (count == 0 || count > D3D12_CMD_QUERY_POOL_SLOTS) {
      D3D12_LOG_ONCE("query slot run count",
                     "d3d12_cmd_pool_query_slot: command pool %p: count=%u is "
                     "outside 1..%u, return E_INVALIDARG (0x80070057)",
                     (void *)pool, (unsigned)count,
                     (unsigned)D3D12_CMD_QUERY_POOL_SLOTS);
      return E_INVALIDARG;
   }
   if (pool->dev->backend == NULL ||
       pool->dev->backend->query_pool_create == NULL ||
       pool->dev->backend->query_pool_reset == NULL ||
       pool->dev->backend->query_pool_destroy == NULL) {
      D3D12_LOG_ONCE("no query pool backend",
                     "d3d12_cmd_pool_query_slot: this build has no query pool "
                     "backend, command pool %p does not serve a %s query slot, "
                     "return E_FAIL (0x80004005)", (void *)pool, what);
      return E_FAIL;
   }

   /* 当前池剩下的槽放不下这一段（或还没有池）：新建一池，从它的第 0 槽开始。
    * 连续槽要在同一个池里，因此不在两个池之间拆开。 */
   if (set->current == NULL ||
       set->index + count > D3D12_CMD_QUERY_POOL_SLOTS) {
      hr = d3d12_cmd_query_pool_create(pool, kind, &node);
      if (FAILED(hr))
         return hr;
      set->current = node;
      set->index = 0;
   }

   index = set->index;
   set->index += count;
   set->slots += count;
   *out_backend_pool = set->current->backend_pool;
   *out_index = index;

   d3d12_log_verbose("d3d12_cmd_pool_query_slot: command pool %p: %s query "
                     "pool %p slot %u for %u slot(s) (slot %u since the last "
                     "reset)",
                     (void *)pool, what, set->current->backend_pool,
                     (unsigned)index, (unsigned)count, (unsigned)set->slots);
   return S_OK;
}

HRESULT
d3d12_cmd_pool_query_slot(struct d3d12_cmd_pool *pool, uint32_t kind,
                          void **out_backend_pool, uint32_t *out_index)
{
   return d3d12_cmd_pool_query_slot_run(pool, kind, 1, out_backend_pool,
                                        out_index);
}

/* 池复位的收尾：两组查询池在主机上整池复位，下次取槽各组从自己的第一个池的第 0
 * 槽开始。某一个池复位失败时写一行原因，两组的分配位置与槽数都不动：没复位成的
 * 槽不能再用，下次池复位再试。 */
static void
d3d12_cmd_query_pools_reset(struct d3d12_cmd_pool *pool)
{
   const struct d3d12_cmd_query_pool *failed = NULL;
   uint32_t failed_kind = 0;
   HRESULT failed_hr = S_OK;
   uint32_t i;

   for (i = 0; i < D3D12_CMD_QUERY_SET_COUNT; i++) {
      struct d3d12_cmd_query_set *set = &pool->query_sets[i];
      struct d3d12_cmd_query_pool *node;

      for (node = set->pools; node != NULL; node = node->next) {
         HRESULT hr = pool->dev->backend->query_pool_reset(
            pool->dev, node->backend_pool, 0, D3D12_CMD_QUERY_POOL_SLOTS);

         if (FAILED(hr) && failed == NULL) {
            failed = node;
            failed_kind = i == 0 ? D3D12_QUERY_KIND_OCCLUSION
                                 : D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM;
            failed_hr = hr;
         }
      }
   }
   if (failed != NULL) {
      const bool stream =
         failed_kind == D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM;

      D3D12_LOG_ONCE(stream
                        ? "stream output query pool reset failed on pool reset"
                        : "occlusion query pool reset failed on pool reset",
                     "pfnResetCommandPool: command pool %p: %s query pool %p "
                     "was not reset on the host (kind %u, first=0, count=%u): "
                     "backend query_pool_reset returned HRESULT 0x%08lx, the "
                     "query slots are kept, the next pool reset retries",
                     (void *)pool, cmd_query_kind_name(failed_kind),
                     failed->backend_pool, (unsigned)failed_kind,
                     D3D12_CMD_QUERY_POOL_SLOTS, (unsigned long)failed_hr);
      return;
   }

   /* 复位之后可复用的槽是两组各池的全部槽：每组池数乘以每池槽数，按 64 位算，
    * 超出 32 位能写的范围时写上限（一个池要 256 个槽给完才新建，池数正常到不了
    * 上限）。 */
   for (i = 0; i < D3D12_CMD_QUERY_SET_COUNT; i++) {
      struct d3d12_cmd_query_set *set = &pool->query_sets[i];
      const uint32_t kind = i == 0 ? D3D12_QUERY_KIND_OCCLUSION
                                   : D3D12_QUERY_KIND_TRANSFORM_FEEDBACK_STREAM;
      const uint64_t reusable =
         (uint64_t)set->pool_count * D3D12_CMD_QUERY_POOL_SLOTS;
      const unsigned reusable32 =
         reusable > UINT32_MAX ? UINT32_MAX : (unsigned)reusable;

      d3d12_log_verbose("pfnResetCommandPool: command pool %p: %u %s "
                        "query pool(s) reset on the host, %u slot(s) reusable",
                        (void *)pool, (unsigned)set->pool_count,
                        cmd_query_kind_name(kind), reusable32);
      set->current = set->pools;
      set->index = 0;
      set->slots = 0;
   }
}

/* 池销毁的收尾：两组各逐个拆掉查询池、释放结点，分配状态归零。 */
static void
d3d12_cmd_query_pools_teardown(struct d3d12_cmd_pool *pool)
{
   uint32_t i;

   for (i = 0; i < D3D12_CMD_QUERY_SET_COUNT; i++) {
      struct d3d12_cmd_query_set *set = &pool->query_sets[i];
      struct d3d12_cmd_query_pool *node, *next;

      for (node = set->pools; node != NULL; node = next) {
         next = node->next;
         if (pool->dev->backend != NULL &&
             pool->dev->backend->query_pool_destroy != NULL)
            pool->dev->backend->query_pool_destroy(pool->dev,
                                                   node->backend_pool);
         HeapFree(GetProcessHeap(), 0, node);
      }
      set->pools = NULL;
      set->pools_last = NULL;
      set->current = NULL;
      set->pool_count = 0;
      set->index = 0;
      set->slots = 0;
   }
}

/* ---- 查询（只读，供命令列表一方与单测使用） -------------------------------- */

bool
d3d12_cmd_pool_is_created(const struct d3d12_cmd_pool *pool)
{
   return pool != NULL && pool->magic == D3D12_CMD_POOL_MAGIC;
}

uint32_t
d3d12_cmd_pool_free_count(const struct d3d12_cmd_pool *pool)
{
   const struct d3d12_cmd_pool_cmdbuf *node;
   uint32_t count = 0;

   if (!d3d12_cmd_pool_is_created(pool))
      return 0;
   for (node = pool->free_head; node != NULL; node = node->next)
      count++;
   return count;
}

uint32_t
d3d12_cmd_pool_used_count(const struct d3d12_cmd_pool *pool)
{
   const struct d3d12_cmd_pool_cmdbuf *node;
   uint32_t count = 0;

   if (!d3d12_cmd_pool_is_created(pool))
      return 0;
   for (node = pool->used_head; node != NULL; node = node->next)
      count++;
   /* 被完成点闸推迟复位、还没回收的命令缓冲仍算"已用"（还没进空闲链表）。 */
   for (node = pool->pending_used_head; node != NULL; node = node->next)
      count++;
   return count;
}

bool
d3d12_cmd_pool_reset_pending(const struct d3d12_cmd_pool *pool)
{
   if (!d3d12_cmd_pool_is_created(pool))
      return false;
   return pool->pending_reset;
}

uint32_t
d3d12_cmd_pool_point_count(const struct d3d12_cmd_pool *pool)
{
   uint32_t i, count = 0;

   if (!d3d12_cmd_pool_is_created(pool))
      return 0;
   AcquireSRWLockShared(&cmd_pool_registry_lock);
   for (i = 0; i < D3D12_CMD_POOL_POINT_SLOTS; i++) {
      if (pool->points[i].point != 0u)
         count++;
   }
   ReleaseSRWLockShared(&cmd_pool_registry_lock);
   return count;
}

struct d3d12_cmd_list *
d3d12_cmd_pool_recording_list(const struct d3d12_cmd_pool *pool)
{
   if (!d3d12_cmd_pool_is_created(pool))
      return NULL;
   return pool->recording_list;
}

uint32_t
d3d12_cmd_pool_scratch_block_count(const struct d3d12_cmd_pool *pool)
{
   const struct d3d12_cmd_scratch_block *block;
   uint32_t count = 0;

   if (!d3d12_cmd_pool_is_created(pool))
      return 0;
   for (block = pool->scratch_blocks; block != NULL; block = block->next)
      count++;
   return count;
}

uint64_t
d3d12_cmd_pool_scratch_bytes(const struct d3d12_cmd_pool *pool)
{
   if (!d3d12_cmd_pool_is_created(pool))
      return 0;
   return pool->scratch_bytes;
}

uint32_t
d3d12_cmd_pool_query_pool_count(const struct d3d12_cmd_pool *pool, uint32_t kind)
{
   int set_index;

   if (!d3d12_cmd_pool_is_created(pool))
      return 0;
   set_index = cmd_query_set_index(kind);
   if (set_index < 0)
      return 0;
   return pool->query_sets[set_index].pool_count;
}

uint32_t
d3d12_cmd_pool_query_slots(const struct d3d12_cmd_pool *pool, uint32_t kind)
{
   int set_index;

   if (!d3d12_cmd_pool_is_created(pool))
      return 0;
   set_index = cmd_query_set_index(kind);
   if (set_index < 0)
      return 0;
   return pool->query_sets[set_index].slots;
}

bool
d3d12_cmd_recorder_is_created(const struct d3d12_cmd_recorder *recorder)
{
   return recorder != NULL && recorder->magic == D3D12_CMD_RECORDER_MAGIC;
}
