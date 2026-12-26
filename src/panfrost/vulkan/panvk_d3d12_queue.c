/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-QUE-QUEUE、D12-QUE-SUB、D12-QUE-TS、D12-PRES-FLIP
 *
 * D3D12 队列在 PanVK 一侧的表示：一条 D3D12 命令队列对应内部逻辑设备上的
 * 一条 PanVK GPU 队列（一个固件组、一个内核上下文），另有一条完成时间线。
 * D3D12 前端建队列时经本文件的入口建出这两样，拆队列时按相反次序拆掉。
 *
 * - 建：合成一个 queueCount 为 1、族为 PANVK_QUEUE_FAMILY_GPU 的
 *   VkDeviceQueueCreateInfo，pNext 带优先级；按架构调 PanVK 的 create_gpu_queue
 *   （它建内部时间线、tiler heap、内核上下文与子队列），再经设备分发表建一条
 *   时间线 VkSemaphore 作为完成时间线。
 * - 提交：经设备分发表 QueueSubmit2 把一批命令缓冲一次交给这条队列，信号完成
 *   时间线的下一个点。提交是同步的（设备的提交模式为 IMMEDIATE），返回时命令
 *   已经交到内核上下文。下一个点由 queue->point 加一取：平铺资源的页表更新排在
 *   这条时间线的某个点之后，由分页上下文把时间线信号到完成点。CPU 不等完成点：
 *   稀疏一节在排出页表更新之后，在本队列的内核上下文上 GPU 等时间线到达完成点，
 *   此后交到这个上下文的工作都排在页表更新之后。稀疏一节随即经
 *   panvk_d3d12_internal_queue_note_sparse_done 把 queue->point 推进到完成点，
 *   下一次提交的信号值因此从完成点加一起，前后两次的信号值不会重复或倒序。
 *   本批有要初始化的查询池时，先录一条队列自有的命令缓冲（整池复位；
 *   时间戳池逐下标写时间戳，遮挡与统计池空开空关），放在本批最前面（做法照 vkd3d-proton
 *   的 d3d12_command_queue_transition_pool_build，见 queue_record_query_init）。
 * - 拆：按调用方的 skip_wait 与 kmod 设备的移除标志决定要不要 CPU 等到最后一个
 *   提交点（上限 10 s，大于内核 5 s 的作业超时），再把等待的结果交回调用方；之后
 *   销毁查询池初始化用的命令池（建过时），按架构调 destroy_gpu_queue，最后销毁完成
 *   时间线。不等与等失败都仍然拆。
 * - 设备已移除：kmod 设备被标成移除之后（pan_wddm_kmod_dev_is_removed，只读标志）
 *   两处 CPU 等待都直接跳过——设备停掉后等待登记仍回成功、事件不再置位，等下去没有
 *   结果。查询池重录前那一处回 VK_ERROR_DEVICE_LOST，拆队列那一处也回它。
 * - 建拆的串行：create_gpu_queue 与 destroy_gpu_queue 改设备的队列链表，两步都在
 *   本文件的一把静态锁内调用（锁与锁次序见 panvk_d3d12_queue_list_lock）。
 * - 时间戳：读 kmod 设备的频率与当前计数，供 D3D12 前端的队列建成行使用；取不到
 *   时写原因，不影响队列本身。
 * - 呈现的两个句柄：按队列的内核组号向 kmod 查运行时上下文与硬件队列（翻页呈现
 *   的 pfnPresent 要把它们填进呈现回调的出参），只读，不建对象。
 * - 失败：任一步失败按相反次序收回已经建好的部分，写步名与 VkResult。
 * - 复用检查（ISS-VK-CMD-GFX-T560 的一次性探针，一直开、只计数）：每次提交后给
 *   每个命令缓冲记下最后一次提交，D3D12 命令分配器复位（panvk_d3d12_cmd.c 的池
 *   复位）之前比较 GPU 的进度，拆队列时写一行 umd reuse。见下面"复用检查"一节。
 *
 * 队列建在内部逻辑设备上，而逻辑设备建时不建队列（见
 * rk3588gpu-win/docs/d3d12/backend/device-mode/）。因此拆队列必须在拆逻辑设备之前完成：
 * PanVK 拆设备时只拆 queue_families[] 里的队列，看不到这里建的队列。
 *
 * 声明、调用规则与所有权在 panvk_d3d12.h（模块文档
 * rk3588gpu-win/docs/d3d12/backend/internal-api/ 与 rk3588gpu-win/docs/d3d12/queues/command-queues/）。
 * 本文件只被 D3D12 驱动编译（src/panfrost/d3d12/meson.build 的一份静态库），
 * Vulkan 驱动那一档的编译单元与产物不因本文件改变。
 */

#include <stdio.h>

#include "util/hash_table.h"
#include "util/list.h"
#include "util/macros.h"
#include "util/simple_mtx.h"
#include "util/stack_array.h"
#include "util/u_atomic.h"

#include "vk_alloc.h"
#include "vk_command_buffer.h"
#include "vk_command_pool.h"
#include "vk_log.h"
#include "vk_queue.h"

#include "panvk_d3d12.h"

#include "panvk_device.h"
#include "panvk_macros.h"
#include "panvk_physical_device.h"

#include "pan_props.h"

#include "lib/kmod/pan_wddm_kmod.h"

#ifdef PAN_WDDM

/* create_gpu_queue、destroy_gpu_queue 与记标记三项按架构各编一份，本文件只编一次，
 * 因此在这里声明用到的各架构原型，再经 panvk_arch_dispatch 调用。写法与
 * panvk_physical_device.c 的 PER_ARCH_FUNCS 相同。 */
#define PANVK_D3D12_QUEUE_PER_ARCH(_ver)                                      \
   VkResult panvk_v##_ver##_create_gpu_queue(                                 \
      struct panvk_device *dev, const VkDeviceQueueCreateInfo *create_info,  \
      uint32_t queue_idx, struct vk_queue **out_queue);                      \
   void panvk_v##_ver##_destroy_gpu_queue(struct vk_queue *vk_queue);        \
   void panvk_v##_ver##_gpu_queue_set_submit_markers(                        \
      struct vk_queue *vk_queue,                                            \
      const struct pan_wddm_submit_markers *markers);                       \
   uint32_t panvk_v##_ver##_gpu_queue_submit_markers_dropped_for_test(       \
      struct vk_queue *vk_queue)

PANVK_D3D12_QUEUE_PER_ARCH(6);
PANVK_D3D12_QUEUE_PER_ARCH(7);
PANVK_D3D12_QUEUE_PER_ARCH(10);
PANVK_D3D12_QUEUE_PER_ARCH(12);
PANVK_D3D12_QUEUE_PER_ARCH(13);

/* 拆队列时等最后一个提交点的上限：大于内核 5 s 的作业超时。超时恢复之后栅栏值
 * 是饱和值，等待会返回，不会无限等下去。 */
#define PANVK_D3D12_QUEUE_DESTROY_TIMEOUT_NS (10ull * 1000 * 1000 * 1000)

/* 建拆队列的锁。create_gpu_queue 经 vk_queue_init 把队列挂进
 * device->vk.queues，destroy_gpu_queue 经 vk_queue_finish 摘下，两处都不加锁：
 * 上游 Vulkan 只在 vkCreateDevice 与 vkDestroyDevice 里建拆队列，而 D3D12 的命令
 * 队列可以在任何线程随时建拆。因此这两步都在本锁内调用。
 *
 * 一把静态锁供本进程所有内部逻辑设备共用：建拆队列不频繁，各设备之间串行没有
 * 代价。
 *
 * 锁次序：建队列时调用方（d3d12_queue_panvk.c）先开传输的区段
 * （pan_wddm_xport_d3d12_queue_begin 取区段锁），再在这里取本锁；建上下文与建
 * 硬件队列在本锁内只取传输的记录表锁。拆队列只取本锁，拆上下文时传输只取记录表
 * 锁、不取区段锁。所以次序固定为 区段锁 → 本锁 → 记录表锁，不会反序。
 *
 * 不在本锁内的：拆队列前的 CPU 等待（放在锁外，等待期间别的队列仍然建拆）；
 * 上游运行时在设备丢失时从别的线程遍历 device->vk.queues
 * （_vk_device_report_lost），这条路径不经本文件，见
 * rk3588gpu-win/docs/d3d12/queues/command-queues/design.md 的"限制"。 */
static simple_mtx_t panvk_d3d12_queue_list_lock = SIMPLE_MTX_INITIALIZER;

/* 参数为空的拒绝各写第一次，之后只计数：同一原因重复出现时日志不被同样的行占满。
 * 计数走原子加：运行时可能从多个线程建拆队列与等待。 */
enum panvk_d3d12_queue_log_reason {
   PANVK_D3D12_QUEUE_LOG_CREATE_PARAMS = 0,
   PANVK_D3D12_QUEUE_LOG_WAIT_PARAMS,
   PANVK_D3D12_QUEUE_LOG_SUBMIT_PARAMS,
   PANVK_D3D12_QUEUE_LOG_TIMESTAMP_PARAMS,
   PANVK_D3D12_QUEUE_LOG_TIMESTAMP_UNAVAILABLE,
   PANVK_D3D12_QUEUE_LOG_PRESENT_PARAMS,
   PANVK_D3D12_QUEUE_LOG_PRESENT_ARCH,
   PANVK_D3D12_QUEUE_LOG_PRESENT_GROUP,
   PANVK_D3D12_QUEUE_LOG_SUBMIT_MARKERS,
   PANVK_D3D12_QUEUE_LOG_COUNT,
};

static uint32_t panvk_d3d12_queue_log_counts[PANVK_D3D12_QUEUE_LOG_COUNT];

static uint32_t
panvk_d3d12_queue_log_once(enum panvk_d3d12_queue_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_queue_log_counts[reason]) == 1;
}

/* 查询池初始化用的命令缓冲条数：照 vkd3d-proton 的
 * VKD3D_COMMAND_QUEUE_NUM_TRANSITION_BUFFERS（[参考: ext-src/vkd3d-proton/libs/
 * vkd3d/command.c:24990]）。轮到的一条上一次所在的提交还没有完成时，重录之前
 * CPU 等它。 */
#define PANVK_D3D12_QUEUE_INIT_CMDBUFS 16u

/* 一条 D3D12 命令队列在 PanVK 一侧的全部对象。字段只在建拆与提交时由本模块
 * 读写；D3D12 前端把它当不透明指针。
 *
 * init_pool 与 init_cmdbufs 是查询池初始化用的命令池与 16 条轮流使用的命令
 * 缓冲：命令池在第一次初始化时建，命令缓冲在第一次轮到时取，拆队列时随命令池
 * 一并收回。init_points[i] 是第 i 条最近一次所在提交的完成点，0 表示没有在
 * 执行中的提交；init_next 是下一次轮到的序号。 */
struct panvk_d3d12_queue {
   struct panvk_device *device;
   struct vk_queue *vk_queue;
   VkSemaphore completion;
   uint64_t point;
   unsigned arch;
   VkCommandPool init_pool;
   VkCommandBuffer init_cmdbufs[PANVK_D3D12_QUEUE_INIT_CMDBUFS];
   uint64_t init_points[PANVK_D3D12_QUEUE_INIT_CMDBUFS];
   uint32_t init_next;
   /* 复用检查（见"复用检查"一节）：进程内唯一的序号（从 1 起）与活队列链表的
    * 节点（两项都在建拆锁内写）；sync_targets 为真时按子队列比较，sync_total 是
    * 经本文件交到这条队列的命令缓冲让三条子队列同步对象累计加了几（复用检查的锁
    * 内写）。 */
   uint32_t serial;
   struct list_head link;
   bool sync_targets;
   uint64_t sync_total[3];
};

/* ---------------------------------------------------------------------------
 * 复用检查（ISS-VK-CMD-GFX-T560 的一次性探针，定因后删）
 *
 * D3D12 规定命令分配器 Reset 之前，从它录出的命令列表在 GPU 上都已执行完
 * （ID3D12CommandAllocator::Reset 的调用条件）。分配器在这里是一个 VkCommandPool，
 * 复位会让 PanVK 池的 cs_bo_pool 复用 CS 流块；应用若提前复位，GPU 还在读的流会被
 * 重录。本节只数这种情形，不改任何行为：
 *
 * - 记账：panvk_d3d12_internal_queue_submit_markers 提交成功后，队列累计本批每个
 *   命令缓冲（含最前面的查询池初始化那一条）让三条子队列同步对象加的条数
 *   （sync_total）；应用的每个命令缓冲记下最后一次提交：队列序号（不存队列指针，
 *   队列可能先拆）、完成时间线的点、目标序号 1 + 累计到它为止的条数（同步对象建队列
 *   时置 1，panvk_vX_gpu_queue.c 的 init_subqueue）。记录按 VkCommandBuffer 句柄放在
 *   一张进程级的表里。
 * - 比较：panvk_d3d12_cmd.c 的池复位在真正复位之前调 panvk_d3d12_internal_queue_
 *   reuse_check：对池里有记录的命令缓冲，在建拆锁内按序号找仍活着的队列，CPU 读三条
 *   子队列同步对象的当前序号，任一条小于目标计 early，并记下差得最多的子队列与差值；
 *   完成时间线小于记下的点另计 early_tl（时间线在整批的全部工作之后才信号，
 *   同步对象的最后一次加之后可能还有工作，early_tl 是对照）。找不到队列或 kmod
 *   设备已移除（移除后同步对象不再前进）时计 skipped、不比。比过的记录删掉。
 * - 按子队列比较要读按架构展开的两个结构，取值函数只编了 v10 一份
 *   （panvk_d3d12_queue_group.c），所以只在队列架构等于 10 时按子队列比，别的架构退而
 *   比完成时间线，max_lag 写 tl。
 * - 漏记：不经本文件交到同一条 PanVK 队列的提交只会让同步对象比目标多走，检查因此
 *   偏宽松（漏报），不会误报 early。D3D12 一侧所有命令列表的提交都经本文件。
 * - 输出：拆队列时（拆 PanVK 队列之前）用 mesa_logi 写一行，只在 checks 大于 0 时写；
 *   计数是进程级的累计值。
 *
 * 锁：复用检查的锁保护记录表、计数与各队列的 sync_total。池复位时先取它、再取建拆锁；
 * 建拆队列只取建拆锁，提交只取它，没有反序。 */
struct panvk_d3d12_reuse_rec {
   VkCommandPool pool;
   uint32_t queue_serial;
   bool has_target;
   uint64_t point;
   uint64_t target[3];
};

static simple_mtx_t panvk_d3d12_reuse_lock = SIMPLE_MTX_INITIALIZER;
/* VkCommandBuffer → struct panvk_d3d12_reuse_rec；第一次记账时建，空了就拆。 */
static struct hash_table *panvk_d3d12_reuse_recs;
static struct panvk_d3d12_reuse_stats panvk_d3d12_reuse_counts;
static uint32_t panvk_d3d12_queue_next_serial;
/* 活着的队列（建拆锁内增删），池复位时按序号在这里找。 */
static struct list_head panvk_d3d12_queue_live = {
   &panvk_d3d12_queue_live,
   &panvk_d3d12_queue_live,
};

/* 记录表空了就拆（复用检查的锁内调用）。 */
static void
queue_reuse_table_release_if_empty(void)
{
   if (panvk_d3d12_reuse_recs != NULL &&
       _mesa_hash_table_num_entries(panvk_d3d12_reuse_recs) == 0) {
      _mesa_hash_table_destroy(panvk_d3d12_reuse_recs, NULL);
      panvk_d3d12_reuse_recs = NULL;
   }
}

/* 提交成功之后记账。init_cmdbuf 是本批最前面的查询池初始化命令缓冲（没有时为
 * 空）：只计入累计条数，不记录（它由队列自己轮转复用，复用前已等到它的点）。 */
static void
queue_reuse_note_submit(struct panvk_d3d12_queue *queue,
                        VkCommandBuffer init_cmdbuf,
                        const VkCommandBuffer *cmdbufs, uint32_t count,
                        uint64_t point)
{
   uint64_t adds[3];

   simple_mtx_lock(&panvk_d3d12_reuse_lock);

   if (queue->sync_targets && init_cmdbuf != VK_NULL_HANDLE &&
       panvk_d3d12_internal_cmdbuf_sync_adds(init_cmdbuf, adds)) {
      for (uint32_t j = 0; j < 3; j++)
         queue->sync_total[j] += adds[j];
   }

   if (panvk_d3d12_reuse_recs == NULL && count > 0)
      panvk_d3d12_reuse_recs = _mesa_pointer_hash_table_create(NULL);

   for (uint32_t i = 0; i < count; i++) {
      const bool has_target =
         queue->sync_targets &&
         panvk_d3d12_internal_cmdbuf_sync_adds(cmdbufs[i], adds);

      if (has_target) {
         for (uint32_t j = 0; j < 3; j++)
            queue->sync_total[j] += adds[j];
      }

      /* 建表或分配记录失败时只是少记一条：检查偏宽松，不影响提交。 */
      if (panvk_d3d12_reuse_recs == NULL || cmdbufs[i] == VK_NULL_HANDLE)
         continue;

      struct hash_entry *entry =
         _mesa_hash_table_search(panvk_d3d12_reuse_recs, cmdbufs[i]);
      struct panvk_d3d12_reuse_rec *rec =
         entry != NULL ? entry->data : calloc(1, sizeof(*rec));

      if (rec == NULL)
         continue;

      const struct vk_command_buffer *vk_cmdbuf =
         vk_command_buffer_from_handle(cmdbufs[i]);

      rec->pool = vk_cmdbuf->pool != NULL
                     ? vk_command_pool_to_handle(vk_cmdbuf->pool)
                     : VK_NULL_HANDLE;
      rec->queue_serial = queue->serial;
      rec->point = point;
      rec->has_target = has_target;
      for (uint32_t j = 0; j < 3; j++)
         rec->target[j] = has_target ? 1 + queue->sync_total[j] : 0;

      if (entry == NULL &&
          _mesa_hash_table_insert(panvk_d3d12_reuse_recs, cmdbufs[i], rec) ==
             NULL)
         free(rec);
   }

   simple_mtx_unlock(&panvk_d3d12_reuse_lock);
}

/* 比较一条记录（两把锁都在手里）。 */
static void
queue_reuse_check_one(struct panvk_device *device,
                      const struct panvk_d3d12_reuse_rec *rec, bool removed)
{
   struct panvk_d3d12_reuse_stats *st = &panvk_d3d12_reuse_counts;
   struct panvk_d3d12_queue *queue = NULL;
   uint64_t seqnos[3];
   uint64_t value = 0;

   if (removed) {
      st->skipped++;
      return;
   }

   list_for_each_entry(struct panvk_d3d12_queue, q, &panvk_d3d12_queue_live,
                       link) {
      if (q->serial == rec->queue_serial) {
         queue = q;
         break;
      }
   }
   if (queue == NULL) {
      st->skipped++;
      return;
   }

   const bool tl_ok =
      device->vk.dispatch_table.GetSemaphoreCounterValue(
         panvk_device_to_handle(device), queue->completion, &value) ==
      VK_SUCCESS;
   const bool sq_ok =
      rec->has_target &&
      panvk_d3d12_internal_queue_sync_seqnos(queue->vk_queue, seqnos);

   if (!sq_ok && !tl_ok) {
      st->skipped++;
      return;
   }

   st->checks++;
   if (tl_ok && value < rec->point)
      st->early_tl++;

   if (sq_ok) {
      uint64_t lag = 0;
      uint32_t lag_sq = 0;

      st->mode = 's';
      for (uint32_t j = 0; j < 3; j++) {
         if (seqnos[j] < rec->target[j] && rec->target[j] - seqnos[j] > lag) {
            lag = rec->target[j] - seqnos[j];
            lag_sq = j;
         }
      }
      if (lag > 0) {
         st->early++;
         if (lag > st->max_lag || st->max_lag_kind == 0) {
            st->max_lag = lag;
            st->max_lag_kind = 's';
            st->max_lag_subqueue = lag_sq;
         }
      }
   } else {
      st->mode = 't';
      if (value < rec->point) {
         st->early++;
         if (rec->point - value > st->max_lag || st->max_lag_kind == 0) {
            st->max_lag = rec->point - value;
            st->max_lag_kind = 't';
            st->max_lag_subqueue = 0;
         }
      }
   }
}

void
panvk_d3d12_internal_queue_reuse_check(struct panvk_device *device,
                                       VkCommandPool pool)
{
   if (device == NULL || pool == VK_NULL_HANDLE)
      return;

   const bool removed = device->kmod.dev != NULL &&
                        pan_wddm_kmod_dev_is_removed(device->kmod.dev);

   simple_mtx_lock(&panvk_d3d12_reuse_lock);
   if (panvk_d3d12_reuse_recs != NULL) {
      simple_mtx_lock(&panvk_d3d12_queue_list_lock);
      hash_table_foreach(panvk_d3d12_reuse_recs, entry) {
         struct panvk_d3d12_reuse_rec *rec = entry->data;

         if (rec->pool != pool)
            continue;
         queue_reuse_check_one(device, rec, removed);
         _mesa_hash_table_remove(panvk_d3d12_reuse_recs, entry);
         free(rec);
      }
      simple_mtx_unlock(&panvk_d3d12_queue_list_lock);
      queue_reuse_table_release_if_empty();
   }
   simple_mtx_unlock(&panvk_d3d12_reuse_lock);
}

void
panvk_d3d12_internal_queue_reuse_forget(VkCommandPool pool)
{
   if (pool == VK_NULL_HANDLE)
      return;

   simple_mtx_lock(&panvk_d3d12_reuse_lock);
   if (panvk_d3d12_reuse_recs != NULL) {
      hash_table_foreach(panvk_d3d12_reuse_recs, entry) {
         struct panvk_d3d12_reuse_rec *rec = entry->data;

         if (rec->pool != pool)
            continue;
         _mesa_hash_table_remove(panvk_d3d12_reuse_recs, entry);
         free(rec);
      }
      queue_reuse_table_release_if_empty();
   }
   simple_mtx_unlock(&panvk_d3d12_reuse_lock);
}

int
panvk_d3d12_internal_queue_reuse_format(char *buf, size_t size,
                                        const struct panvk_d3d12_reuse_stats *stats,
                                        uint32_t queue_serial)
{
   if (buf == NULL || size == 0 || stats == NULL)
      return -1;

   const char kind = stats->max_lag_kind != 0 ? stats->max_lag_kind : stats->mode;

   return snprintf(buf, size,
                   "X-ISS-VK-CMD-GFX-T560 umd reuse checks=%" PRIu64
                   " early=%" PRIu64 " skipped=%" PRIu64 " max_lag=%s:%" PRIu64
                   " queue=%u early_tl=%" PRIu64 " lag_subqueue=%u",
                   stats->checks, stats->early, stats->skipped,
                   kind == 't' ? "tl" : "sq", stats->max_lag, queue_serial,
                   stats->early_tl, stats->max_lag_subqueue);
}

void
panvk_d3d12_internal_queue_reuse_stats_for_test(
   struct panvk_d3d12_reuse_stats *out)
{
   if (out == NULL)
      return;
   simple_mtx_lock(&panvk_d3d12_reuse_lock);
   *out = panvk_d3d12_reuse_counts;
   simple_mtx_unlock(&panvk_d3d12_reuse_lock);
}

uint32_t
panvk_d3d12_internal_queue_serial_for_test(struct panvk_d3d12_queue *queue)
{
   return queue != NULL ? queue->serial : 0;
}

void
panvk_d3d12_internal_queue_complete_for_test(struct panvk_d3d12_queue *queue)
{
   uint64_t seqnos[3];

   if (queue == NULL || !queue->sync_targets)
      return;
   simple_mtx_lock(&panvk_d3d12_reuse_lock);
   for (uint32_t j = 0; j < 3; j++)
      seqnos[j] = 1 + queue->sync_total[j];
   simple_mtx_unlock(&panvk_d3d12_reuse_lock);
   panvk_d3d12_internal_queue_sync_seqnos_set_for_test(queue->vk_queue, seqnos);
}

/* 拆队列时写计数（只在比较过时写）。在建拆锁之外调用：先取复用检查的锁读一份
 * 拷贝。 */
static void
queue_reuse_log(const struct panvk_d3d12_queue *queue)
{
   struct panvk_d3d12_reuse_stats stats;
   char line[256];

   simple_mtx_lock(&panvk_d3d12_reuse_lock);
   stats = panvk_d3d12_reuse_counts;
   simple_mtx_unlock(&panvk_d3d12_reuse_lock);

   if (stats.checks > 0 &&
       panvk_d3d12_internal_queue_reuse_format(line, sizeof(line), &stats,
                                               queue->serial) > 0)
      mesa_logi("%s", line);
}

VkResult
panvk_d3d12_internal_queue_create(struct panvk_device *device,
                                  VkQueueGlobalPriorityKHR priority,
                                  struct panvk_d3d12_queue **out_queue)
{
   /* 队列的调度优先级由 pNext 的 VkDeviceQueueGlobalPriorityCreateInfoKHR
    * 决定；pQueuePriorities 只用于 Vulkan 的队列优先级，取值不参与调度。 */
   static const float queue_priority = 1.0f;
   const VkDeviceQueueGlobalPriorityCreateInfoKHR priority_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR,
      .globalPriority = priority,
   };
   const VkDeviceQueueCreateInfo queue_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
      .pNext = &priority_info,
      .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
      .queueCount = 1,
      .pQueuePriorities = &queue_priority,
   };
   const VkSemaphoreTypeCreateInfo type_info = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
      .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
      .initialValue = 0,
   };
   const VkSemaphoreCreateInfo semaphore_info = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
      .pNext = &type_info,
   };
   struct panvk_d3d12_queue *queue;
   struct vk_queue *vk_queue = NULL;
   VkResult result;

   if (out_queue != NULL)
      *out_queue = NULL;

   if (device == NULL || device->kmod.dev == NULL || out_queue == NULL) {
      if (panvk_d3d12_queue_log_once(PANVK_D3D12_QUEUE_LOG_CREATE_PARAMS))
         mesa_loge("panvk_d3d12: queue create rejected: logical device is %s, "
                   "kmod device is %s, out_queue is %s",
                   device == NULL ? "NULL" : "valid",
                   (device != NULL && device->kmod.dev != NULL)
                      ? "valid"
                      : "NULL",
                   out_queue == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   queue = vk_zalloc(&device->vk.alloc, sizeof(*queue), 8,
                     VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (queue == NULL)
      return panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);

   queue->device = device;
   queue->arch = pan_arch(device->kmod.dev->props.gpu_id);

   /* 第一步：按架构建 PanVK GPU 队列。它内部依次建内部时间线、tiler heap、
    * 内核上下文与子队列；失败时它自己按相反次序收尾。挂进设备队列链表的一步在
    * 里面，因此在建拆锁内调用。 */
   simple_mtx_lock(&panvk_d3d12_queue_list_lock);
   panvk_arch_dispatch_ret(queue->arch, create_gpu_queue, result, device,
                           &queue_info, 0, &vk_queue);
   if (result == VK_SUCCESS) {
      /* 复用检查：序号与活队列链表（见"复用检查"一节）。 */
      queue->serial = ++panvk_d3d12_queue_next_serial;
      queue->sync_targets = queue->arch == 10;
      list_addtail(&queue->link, &panvk_d3d12_queue_live);
   }
   simple_mtx_unlock(&panvk_d3d12_queue_list_lock);
   if (result != VK_SUCCESS) {
      mesa_loge("panvk_d3d12: queue create: step 1 of 2 (create GPU queue) "
                "failed (VkResult %d), no object was built",
                (int)result);
      vk_free(&device->vk.alloc, queue);
      return result;
   }
   queue->vk_queue = vk_queue;

   /* 第二步：经设备分发表建完成时间线。提交时信号它的下一个点，拆队列时 CPU
    * 等到最后一个点。 */
   result = device->vk.dispatch_table.CreateSemaphore(
      panvk_device_to_handle(device), &semaphore_info, NULL,
      &queue->completion);
   if (result != VK_SUCCESS) {
      mesa_loge("panvk_d3d12: queue create: step 2 of 2 (create completion "
                "timeline) failed (VkResult %d), tearing down 1 built step in "
                "reverse order: GPU queue",
                (int)result);
      simple_mtx_lock(&panvk_d3d12_queue_list_lock);
      list_del(&queue->link);
      panvk_arch_dispatch(queue->arch, destroy_gpu_queue, queue->vk_queue);
      simple_mtx_unlock(&panvk_d3d12_queue_list_lock);
      vk_free(&device->vk.alloc, queue);
      return result;
   }

   *out_queue = queue;
   return VK_SUCCESS;
}

VkSemaphore
panvk_d3d12_internal_queue_completion(struct panvk_d3d12_queue *queue)
{
   return queue != NULL ? queue->completion : VK_NULL_HANDLE;
}

void
panvk_d3d12_internal_queue_note_sparse_done(struct panvk_d3d12_queue *queue,
                                            uint64_t done)
{
   /* 页表更新完成时分页上下文把这条时间线信号到完成点。CPU 没有等到完成点，
    * 次序由稀疏一节在本队列上下文里发的 GPU 等待保证（panvk_sparse.h 的
    * PANVK_SPARSE_BIND_QUEUED）。下一次提交的信号值必须从完成点加一起，所以把
    * 点推进到完成点。只增不减：完成点小于当前点（同时有别的提交）时不动。 */
   if (queue == NULL || done == 0)
      return;

   if (done > queue->point)
      queue->point = done;
}

/* kmod 设备是否已被标成移除：只读标志，不进内核、不发 Escape，可在任意线程调用
 * （pan_wddm_kmod_dev_is_removed）。本文件的两处 CPU 等待在它为真时都跳过。 */
static bool
queue_device_removed(const struct panvk_d3d12_queue *queue)
{
   return pan_wddm_kmod_dev_is_removed(queue->device->kmod.dev);
}

/* 录一条查询池初始化命令缓冲，经 out_slot 交出它在 init_cmdbufs 里的位置。
 *
 * 做法照 vkd3d-proton 的 d3d12_command_queue_transition_pool_build
 * （[参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:25148-25240]）：轮到的一条
 * 上一次所在的提交没有完成时先 CPU 等它，再复位、以 ONE_TIME_SUBMIT 开始录制，
 * 对每个池录整池初始化，结束录制。参考在提交线程启动时建命令池与全部命令缓冲；
 * 本文件没有提交线程，命令池在第一次初始化时建、命令缓冲在第一次轮到时取，
 * 没有用到查询的队列不建。参考等待上限不限；这里取拆队列同一个 10 s 上限：
 * 调用方在前端的队列锁内，超时按失败返回，不一直占着锁。
 *
 * 任何一步失败都写步名与 VkResult 并返回它；轮到的这条的完成点清 0（它已复位或
 * 从没有交出，不再有在执行中的提交）。 */
static VkResult
queue_record_query_init(struct panvk_d3d12_queue *queue,
                        void *const *pools, uint32_t pool_count,
                        uint32_t *out_slot)
{
   struct panvk_device *device = queue->device;
   const VkDevice vk_device = panvk_device_to_handle(device);
   const uint32_t slot = queue->init_next % PANVK_D3D12_QUEUE_INIT_CMDBUFS;
   const VkCommandBufferBeginInfo begin_info = {
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
   };
   VkCommandBuffer cmdbuf;
   VkResult result;

   if (queue->init_pool == VK_NULL_HANDLE) {
      /* 族与 D3D12 命令池相同（GPU 族）；每条命令缓冲单独复位。 */
      const VkCommandPoolCreateInfo pool_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
         .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
         .queueFamilyIndex = PANVK_QUEUE_FAMILY_GPU,
      };

      result = device->vk.dispatch_table.CreateCommandPool(
         vk_device, &pool_info, NULL, &queue->init_pool);
      if (result != VK_SUCCESS) {
         queue->init_pool = VK_NULL_HANDLE;
         mesa_loge("panvk_d3d12: queue %p: query pool init: creating the "
                   "command pool failed (VkResult %d), %u query pool(s) not "
                   "initialized",
                   (void *)queue, (int)result, pool_count);
         return result;
      }
   }

   if (queue->init_cmdbufs[slot] == VK_NULL_HANDLE) {
      const VkCommandBufferAllocateInfo alloc_info = {
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
         .commandPool = queue->init_pool,
         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
         .commandBufferCount = 1,
      };

      result = device->vk.dispatch_table.AllocateCommandBuffers(
         vk_device, &alloc_info, &queue->init_cmdbufs[slot]);
      if (result != VK_SUCCESS) {
         queue->init_cmdbufs[slot] = VK_NULL_HANDLE;
         mesa_loge("panvk_d3d12: queue %p: query pool init: allocating "
                   "command buffer %u failed (VkResult %d), %u query pool(s) "
                   "not initialized",
                   (void *)queue, slot, (int)result, pool_count);
         return result;
      }
   } else if (queue->init_points[slot] != 0) {
      /* 设备已移除时不等：等待登记不再置位，等下去只会占着调用方的队列锁。 */
      if (queue_device_removed(queue)) {
         result = VK_ERROR_DEVICE_LOST;
      } else {
         result = panvk_d3d12_internal_queue_wait(
            queue, queue->init_points[slot],
            PANVK_D3D12_QUEUE_DESTROY_TIMEOUT_NS);
      }
      if (result != VK_SUCCESS) {
         mesa_loge("panvk_d3d12: queue %p: query pool init: waiting for point "
                   "%" PRIu64 " of command buffer %u failed (VkResult %d), %u "
                   "query pool(s) not initialized",
                   (void *)queue, queue->init_points[slot], slot, (int)result,
                   pool_count);
         return result;
      }
   }

   cmdbuf = queue->init_cmdbufs[slot];
   queue->init_points[slot] = 0;

   result = device->vk.dispatch_table.ResetCommandBuffer(cmdbuf, 0);
   if (result == VK_SUCCESS)
      result = device->vk.dispatch_table.BeginCommandBuffer(cmdbuf,
                                                            &begin_info);
   if (result != VK_SUCCESS) {
      mesa_loge("panvk_d3d12: queue %p: query pool init: starting command "
                "buffer %u failed (VkResult %d), %u query pool(s) not "
                "initialized",
                (void *)queue, slot, (int)result, pool_count);
      return result;
   }

   for (uint32_t i = 0; i < pool_count; i++) {
      result = panvk_d3d12_internal_cmd_init_query_pool(device, cmdbuf,
                                                        pools[i]);
      if (result != VK_SUCCESS) {
         mesa_loge("panvk_d3d12: queue %p: query pool init: query pool %u "
                   "of %u (%p) rejected (VkResult %d)",
                   (void *)queue, i, pool_count, pools[i], (int)result);
         /* 结束录制只为把命令缓冲留在可复位的状态，返回码取上面那一步的。 */
         device->vk.dispatch_table.EndCommandBuffer(cmdbuf);
         return result;
      }
   }

   result = device->vk.dispatch_table.EndCommandBuffer(cmdbuf);
   if (result != VK_SUCCESS) {
      mesa_loge("panvk_d3d12: queue %p: query pool init: ending command "
                "buffer %u failed (VkResult %d), %u query pool(s) not "
                "initialized",
                (void *)queue, slot, (int)result, pool_count);
      return result;
   }

   *out_slot = slot;
   return VK_SUCCESS;
}

/* 把这次提交的标记数据记进队列对象，或清空（markers 为空）。只写字段，由
 * gpu_queue_submit 在分包时读。 */
static void
queue_set_submit_markers(struct panvk_d3d12_queue *queue,
                         const struct pan_wddm_submit_markers *markers)
{
   panvk_arch_dispatch(queue->arch, gpu_queue_set_submit_markers,
                       queue->vk_queue, markers);
}

VkResult
panvk_d3d12_internal_queue_submit_markers(
   struct panvk_d3d12_queue *queue, void *const *init_query_pools,
   uint32_t init_query_pool_count, const VkCommandBuffer *cmdbufs,
   uint32_t count, const struct pan_wddm_submit_markers *markers,
   uint64_t *out_point)
{
   const bool has_init = init_query_pool_count > 0;
   uint32_t init_slot = 0;

   if (queue == NULL || queue->completion == VK_NULL_HANDLE ||
       out_point == NULL || (count > 0 && cmdbufs == NULL) ||
       (has_init && init_query_pools == NULL)) {
      if (panvk_d3d12_queue_log_once(PANVK_D3D12_QUEUE_LOG_SUBMIT_PARAMS))
         mesa_loge("panvk_d3d12: queue submit rejected: queue is %s, completion "
                   "timeline is %s, out_point is %s, %u command buffer(s), "
                   "command buffer array is %s, %u query pool(s) to "
                   "initialize, query pool array is %s",
                   queue == NULL ? "NULL" : "valid",
                   (queue != NULL && queue->completion != VK_NULL_HANDLE)
                      ? "valid"
                      : "NULL",
                   out_point == NULL ? "NULL" : "valid", count,
                   (count > 0 && cmdbufs == NULL) ? "NULL" : "valid",
                   init_query_pool_count,
                   (has_init && init_query_pools == NULL) ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 标记数据只在立即提交模式下才在同一次 QueueSubmit2 里交到 kmod（先例
    * vulkan/panvk_keyed_mutex.c）。不是立即模式时丢弃标记、仍然提交，写一行
    * 原因（队列与提交模式的值，只写第一次）。 */
   const bool use_markers =
      markers != NULL &&
      queue->vk_queue->submit.mode == VK_QUEUE_SUBMIT_MODE_IMMEDIATE;

   if (markers != NULL && !use_markers) {
      if (panvk_d3d12_queue_log_once(PANVK_D3D12_QUEUE_LOG_SUBMIT_MARKERS))
         mesa_loge("panvk_d3d12: queue %p: markers dropped: the queue submit "
                   "mode is %u, not VK_QUEUE_SUBMIT_MODE_IMMEDIATE (log type "
                   "%u, RenderCBSequence %u, %u batch(es), %u history "
                   "buffer(s)); later drops for this reason are only counted",
                   (void *)queue, (unsigned)queue->vk_queue->submit.mode,
                   markers->log_type, markers->render_cb_sequence,
                   markers->batch_count, markers->history_buffer_count);
   }

   /* 本批要初始化的查询池先录进队列自有的一条命令缓冲，下面放在数组最前面。
    * 录制失败时整批不交。 */
   if (has_init) {
      VkResult init_result = queue_record_query_init(
         queue, init_query_pools, init_query_pool_count, &init_slot);

      if (init_result != VK_SUCCESS)
         return init_result;
   }

   /* 完成时间线的下一个点：调用方串行化同一条队列的提交，因此这里读到的
    * queue->point 就是上一次提交的点。 */
   const uint64_t point = queue->point + 1;
   const VkSemaphoreSubmitInfo signal_info = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
      .semaphore = queue->completion,
      .value = point,
      .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
   };
   const uint32_t first = has_init ? 1 : 0;
   const uint32_t total = first + count;
   VkResult result;

   /* 命令缓冲的数组按提交的条数临时建：一条 D3D12 队列一次可以收到很多张
    * 命令列表，超过栈上的 8 项时用堆。 */
   STACK_ARRAY(VkCommandBufferSubmitInfo, cmdbuf_infos, total);
   if (total > STACK_ARRAY_SIZE && cmdbuf_infos == NULL) {
      mesa_loge("panvk_d3d12: queue %p: submit of %u command buffer(s) failed: "
                "no host memory for the command buffer array",
                (void *)queue, total);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   /* 初始化命令缓冲在最前面：同一批里应用的 EndQuery 与 ResolveQueryData 按
    * 提交次序排在它之后（照 vkd3d-proton，[参考: ext-src/vkd3d-proton/libs/
    * vkd3d/command.c:25455-25470]）。参考把它放进单独的一个 VkSubmitInfo2、
    * 信号它自己的时间线；这里与应用的命令缓冲放在同一个 VkSubmitInfo2，用完成
    * 时间线的这次的点判断它执行完。 */
   if (has_init) {
      cmdbuf_infos[0] = (VkCommandBufferSubmitInfo){
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
         .commandBuffer = queue->init_cmdbufs[init_slot],
      };
   }
   for (uint32_t i = 0; i < count; i++) {
      cmdbuf_infos[first + i] = (VkCommandBufferSubmitInfo){
         .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
         .commandBuffer = cmdbufs[i],
      };
   }

   const VkSubmitInfo2 submit_info = {
      .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
      .commandBufferInfoCount = total,
      .pCommandBufferInfos = total > 0 ? cmdbuf_infos : NULL,
      .signalSemaphoreInfoCount = 1,
      .pSignalSemaphoreInfos = &signal_info,
   };

   /* 提交是同步的：返回时这批命令已经交到队列的内核上下文，运行时随后在同一
    * 上下文上发的 GPU 信号排在这批命令之后。标记数据在调 QueueSubmit2 之前记进
    * 队列对象，返回后不论成败都清空。 */
   if (use_markers)
      queue_set_submit_markers(queue, markers);

   result = queue->device->vk.dispatch_table.QueueSubmit2(
      vk_queue_to_handle(queue->vk_queue), 1, &submit_info, VK_NULL_HANDLE);

   if (use_markers)
      queue_set_submit_markers(queue, NULL);

   if (result != VK_SUCCESS) {
      mesa_loge("panvk_d3d12: queue %p: submit of %u command buffer(s) (%u "
                "query pool(s) to initialize) failed (VkResult %d), point "
                "stays at %" PRIu64,
                (void *)queue, total, init_query_pool_count, (int)result,
                queue->point);
      STACK_ARRAY_FINISH(cmdbuf_infos);
      return result;
   }

   /* 初始化命令缓冲记下这次的点，下一次轮到它时等这个点；轮转序号只在交出
    * 之后前进。 */
   if (has_init) {
      queue->init_points[init_slot] = point;
      queue->init_next++;
   }
   queue->point = point;
   queue_reuse_note_submit(queue,
                           has_init ? queue->init_cmdbufs[init_slot]
                                    : VK_NULL_HANDLE,
                           cmdbufs, count, point);
   *out_point = point;

   STACK_ARRAY_FINISH(cmdbuf_infos);
   return VK_SUCCESS;
}

/* 不带标记的入口：以空的 markers 调同一个函数体，提交逐字节
 * 不变。 */
VkResult
panvk_d3d12_internal_queue_submit(struct panvk_d3d12_queue *queue,
                                  void *const *init_query_pools,
                                  uint32_t init_query_pool_count,
                                  const VkCommandBuffer *cmdbufs,
                                  uint32_t count, uint64_t *out_point)
{
   return panvk_d3d12_internal_queue_submit_markers(
      queue, init_query_pools, init_query_pool_count, cmdbufs, count, NULL,
      out_point);
}

VkResult
panvk_d3d12_internal_queue_wait(struct panvk_d3d12_queue *queue,
                                uint64_t point, uint64_t timeout_ns)
{
   if (queue == NULL || queue->completion == VK_NULL_HANDLE) {
      if (panvk_d3d12_queue_log_once(PANVK_D3D12_QUEUE_LOG_WAIT_PARAMS))
         mesa_loge("panvk_d3d12: queue wait rejected: queue is %s, completion "
                   "timeline is %s, point %" PRIu64,
                   queue == NULL ? "NULL" : "valid",
                   (queue != NULL && queue->completion != VK_NULL_HANDLE)
                      ? "valid"
                      : "NULL",
                   point);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const VkSemaphoreWaitInfo wait_info = {
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
      .semaphoreCount = 1,
      .pSemaphores = &queue->completion,
      .pValues = &point,
   };

   return queue->device->vk.dispatch_table.WaitSemaphores(
      panvk_device_to_handle(queue->device), &wait_info, timeout_ns);
}

bool
panvk_d3d12_internal_timestamp_info(struct panvk_device *device,
                                    uint64_t *out_frequency,
                                    uint64_t *out_counter)
{
   uint64_t frequency, counter;

   if (out_frequency != NULL)
      *out_frequency = 0;
   if (out_counter != NULL)
      *out_counter = 0;

   if (device == NULL || device->kmod.dev == NULL ||
       out_frequency == NULL || out_counter == NULL) {
      if (panvk_d3d12_queue_log_once(PANVK_D3D12_QUEUE_LOG_TIMESTAMP_PARAMS))
         mesa_loge("panvk_d3d12: timestamp info rejected: logical device is "
                   "%s, kmod device is %s, out_frequency is %s, out_counter is "
                   "%s",
                   device == NULL ? "NULL" : "valid",
                   (device != NULL && device->kmod.dev != NULL) ? "valid"
                                                                : "NULL",
                   out_frequency == NULL ? "NULL" : "valid",
                   out_counter == NULL ? "NULL" : "valid");
      return false;
   }

   /* 两项都取自 kmod 设备：频率是 DEV_QUERY 报的 props.timestamp_frequency，计数
    * 是 pan_kmod_query_timestamp 读的 GPU_TIMESTAMP。内核给运行时的时钟校准用
    * 同一个频率与同一个计数器，因此两边是同一个时间基。 */
   frequency = device->kmod.dev->props.timestamp_frequency;
   counter = pan_kmod_query_timestamp(device->kmod.dev);

   if (frequency == 0) {
      if (panvk_d3d12_queue_log_once(
             PANVK_D3D12_QUEUE_LOG_TIMESTAMP_UNAVAILABLE))
         mesa_loge("panvk_d3d12: timestamp info unavailable: kmod device "
                   "reports timestamp frequency 0 (gpu_can_query_timestamp "
                   "%s), current counter %" PRIu64 "; the queue create line "
                   "reports 0",
                   device->kmod.dev->props.gpu_can_query_timestamp ? "true"
                                                                   : "false",
                   counter);
      return false;
   }

   *out_frequency = frequency;
   *out_counter = counter;
   return true;
}

bool
panvk_d3d12_internal_queue_present_handles(struct panvk_d3d12_queue *queue,
                                           void **out_rt_context,
                                           uint64_t *out_hw_queue,
                                           bool *out_has_hw_queue)
{
   struct pan_kmod_dev *dev;
   uint32_t group;
   uint64_t hw_queue = 0;
   void *rt_context;

   if (out_rt_context != NULL)
      *out_rt_context = NULL;
   if (out_hw_queue != NULL)
      *out_hw_queue = 0;
   if (out_has_hw_queue != NULL)
      *out_has_hw_queue = false;

   if (queue == NULL || queue->vk_queue == NULL || queue->device == NULL ||
       out_rt_context == NULL || out_hw_queue == NULL ||
       out_has_hw_queue == NULL) {
      if (panvk_d3d12_queue_log_once(PANVK_D3D12_QUEUE_LOG_PRESENT_PARAMS))
         mesa_loge("panvk_d3d12: queue present handles rejected: queue is %s, "
                   "PanVK GPU queue is %s, logical device is %s, "
                   "out_rt_context is %s, out_hw_queue is %s, "
                   "out_has_hw_queue is %s",
                   queue == NULL ? "NULL" : "valid",
                   (queue != NULL && queue->vk_queue != NULL) ? "valid"
                                                              : "NULL",
                   (queue != NULL && queue->device != NULL) ? "valid" : "NULL",
                   out_rt_context == NULL ? "NULL" : "valid",
                   out_hw_queue == NULL ? "NULL" : "valid",
                   out_has_hw_queue == NULL ? "NULL" : "valid");
      return false;
   }

   /* 组号是 CSF 的 struct panvk_gpu_queue 的成员，由带 PAN_ARCH 的那份库按结构
    * 读（panvk_d3d12_internal_queue_group）。Windows 档只有 CSF 建得出 GPU 队列：
    * JM 的 create_gpu_queue 在 PAN_WDDM 下返回 VK_ERROR_FEATURE_NOT_PRESENT。组号
    * 的范围由 kmod 的两个查询自己核对，这里只拒绝 0（没有组）。 */
   dev = queue->device->kmod.dev;
   if (queue->arch < 10) {
      if (panvk_d3d12_queue_log_once(PANVK_D3D12_QUEUE_LOG_PRESENT_ARCH))
         mesa_loge("panvk_d3d12: queue %p: present handles unavailable: the "
                   "queue is a v%u GPU queue, only CSF queues (v10 and later) "
                   "carry a kernel group",
                   (void *)queue, queue->arch);
      return false;
   }
   group = panvk_d3d12_internal_queue_group(queue->vk_queue);
   if (dev == NULL || group == 0) {
      if (panvk_d3d12_queue_log_once(PANVK_D3D12_QUEUE_LOG_PRESENT_GROUP))
         mesa_loge("panvk_d3d12: queue %p: present handles unavailable: kmod "
                   "device is %s, group %u (group ids start at 1)",
                   (void *)queue, dev == NULL ? "NULL" : "valid", group);
      return false;
   }

   /* 运行时上下文：kmod 按组号查回调传输的组句柄表，D3D12 传输的入口查的是内嵌
    * 那张表。设备不是回调传输建的（例如单测的假 kmod 设备）时回空，这里原样交
    * 给调用方：呈现的上下文字段照 0 填。 */
   rt_context = pan_wddm_kmod_group_runtime_handle(dev, group);

   /* 硬件队列：系统打开硬件调度、组有队列记录才有。取队列句柄不取进度值——翻页
    * 呈现的队列出参只带队列句柄，进度值由内核按队列推进。 */
   *out_has_hw_queue = pan_wddm_kmod_group_hw_queue(dev, group, &hw_queue);
   *out_rt_context = rt_context;
   *out_hw_queue = *out_has_hw_queue ? hw_queue : 0;
   return true;
}

/* 取队列的内核上下文（组的身份）：组号是 CSF 的 struct panvk_gpu_queue 的成员，
 * 由带 PAN_ARCH 的那份库按结构读。架构小于 10 的队列没有这个成员，回 0（内核组
 * 号从 1 起，0 不是合法句柄）。 */
uint32_t
panvk_d3d12_internal_queue_group_handle(struct panvk_d3d12_queue *queue)
{
   if (queue == NULL || queue->vk_queue == NULL || queue->arch < 10)
      return 0;
   return panvk_d3d12_internal_queue_group(queue->vk_queue);
}

/* 只供单测：这次提交一个包也没有而被丢弃的标记次数。读的是 CSF 队列对象里的
 * 计数，按架构各编一份。 */
uint32_t
panvk_d3d12_internal_queue_markers_dropped_for_test(
   struct panvk_d3d12_queue *queue)
{
   uint32_t dropped = 0;

   if (queue == NULL || queue->vk_queue == NULL)
      return 0;
   panvk_arch_dispatch_ret(queue->arch, gpu_queue_submit_markers_dropped_for_test,
                           dropped, queue->vk_queue);
   return dropped;
}

VkResult
panvk_d3d12_internal_queue_destroy(struct panvk_d3d12_queue *queue,
                                   bool skip_wait)
{
   struct panvk_device *device;
   VkResult result = VK_SUCCESS;

   if (queue == NULL)
      return VK_SUCCESS;

   device = queue->device;

   /* 先决定要不要等最后一个提交点，再拆队列。两种情形不等：调用方给了 skip_wait
    * （设备已移除、前端正在收尾），或 kmod 已把设备标成移除（等待登记不再置位，
    * 等下去没有结果）。等失败或超时也仍然拆：队列与设备仍要收尾，留下的对象比多等
    * 一会儿更糟。等待那一步的结果交回调用方。 */
   if (queue->point != 0) {
      if (skip_wait) {
         mesa_logi("panvk_d3d12: queue %p: skip_wait is set, the CPU wait for "
                   "point %" PRIu64 " is skipped", (void *)queue, queue->point);
      } else if (queue_device_removed(queue)) {
         result = VK_ERROR_DEVICE_LOST;
         mesa_loge("panvk_d3d12: queue %p: the CPU wait for point %" PRIu64
                   " is skipped: the kmod device is removed (VkResult %d), "
                   "destroying the queue anyway",
                   (void *)queue, queue->point, (int)result);
      } else {
         result = panvk_d3d12_internal_queue_wait(
            queue, queue->point, PANVK_D3D12_QUEUE_DESTROY_TIMEOUT_NS);

         if (result == VK_TIMEOUT) {
            mesa_loge("panvk_d3d12: queue %p: CPU wait for point %" PRIu64
                      " timed out after 10 s, destroying the queue anyway",
                      (void *)queue, queue->point);
         } else if (result != VK_SUCCESS) {
            mesa_loge("panvk_d3d12: queue %p: CPU wait for point %" PRIu64
                      " failed (VkResult %d), destroying the queue anyway",
                      (void *)queue, queue->point, (int)result);
         }
      }
   }

   /* 查询池初始化用的命令池连同它的命令缓冲在等到最后一个点之后收回（照
    * vkd3d-proton 的 d3d12_command_queue_transition_pool_deinit：先等最后一次
    * 初始化所在的提交，再销毁命令池，[参考: ext-src/vkd3d-proton/libs/vkd3d/
    * command.c:25076-25086]）。初始化命令缓冲所在的提交都不晚于最后一个点。
    * 等待超时时仍然销毁，与上面拆队列的取舍相同。不经建拆锁：命令池不在设备的
    * 队列链表上。 */
   if (queue->init_pool != VK_NULL_HANDLE)
      device->vk.dispatch_table.DestroyCommandPool(
         panvk_device_to_handle(device), queue->init_pool, NULL);

   /* 复用检查的计数（进程级累计，只在比较过时写），在拆 PanVK 队列之前。 */
   queue_reuse_log(queue);

   /* 从设备队列链表摘下的一步在 destroy_gpu_queue 里，在建拆锁内调用；上面的
    * CPU 等待在锁外。复用检查的活队列链表同在锁内摘下。 */
   simple_mtx_lock(&panvk_d3d12_queue_list_lock);
   list_del(&queue->link);
   panvk_arch_dispatch(queue->arch, destroy_gpu_queue, queue->vk_queue);
   simple_mtx_unlock(&panvk_d3d12_queue_list_lock);

   if (queue->completion != VK_NULL_HANDLE)
      device->vk.dispatch_table.DestroySemaphore(
         panvk_device_to_handle(device), queue->completion, NULL);

   vk_free(&device->vk.alloc, queue);
   return result;
}

#endif /* PAN_WDDM */
