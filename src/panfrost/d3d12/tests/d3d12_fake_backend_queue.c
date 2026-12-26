/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假后端的队列与呈现族：队列、时间戳、设备丢失、提交点完成、跨队列 GPU 等待与
 * 呈现子表（主表 8 项与 d3d12_fake_present_backend），本族的状态、访问器与
 * reset。
 *
 * 从 d3d12_fake_backend.c 按原次序搬出；判据与用具见 d3d12_fake_backend.h，各族 .c
 * 之间的接口见 d3d12_fake_backend_priv.h。
 */
// 文档：D12-TEST-UNIT

#include "d3d12_fake_backend.h"
#include "d3d12_fake_backend_priv.h"

#include "d3d12_device.h"
#include "d3d12_present_backend.h"

#include "../lib/kmod/pan_wddm_markers.h"

#include "util/simple_mtx.h"

#include <stdint.h>
#include <string.h>
#include <windows.h>

/* 队列三项的记录。三项从多个线程调用（同一队列的提交由前端串行化，不同队列
 * 可以并行），因此记录与计数都在 queue_lock 内改。 */
static struct d3d12_fake_backend_queue_call
   queue_calls[D3D12_FAKE_BACKEND_QUEUE_CALLS];
static int queue_call_count;
static simple_mtx_t queue_lock = SIMPLE_MTX_INITIALIZER;

/* 提交交回的信号点：从 1 起每次加 1。假后端不模拟完成时间线，只保证同一队列的
 * 并发提交拿到严格递增的点。 */
static uint64_t next_queue_point;

/* 队列的失败注入：非 S_OK 时建队列、拆队列或提交返回它且不交回输出。0 表示成功
 * 路径。最近一次拆队列的 skip_wait 单独记下，用例核对前端传的是哪一个。 */
static HRESULT fail_queue_create_hr = S_OK;
static HRESULT fail_queue_submit_hr = S_OK;
static HRESULT fail_queue_destroy_hr = S_OK;
static bool last_queue_destroy_skip_wait;

/* 时间戳一项：调用次数与失败注入。取值用头文件的常量，用例据此核对建成行。 */
static int timestamp_call_count;
static bool fail_timestamp_info;

/* 设备丢失查询一项：缺省回假，用例可置真。 */
static bool fake_device_lost_state;

/* 建队列交回的哨兵。用例据此判断前端存下、传回的是不是后端交回的那一个。
 * 缺省每次交回同一个 fake_queue_object；打开"各队列不同"后按建立次序轮流交回
 * fake_queue_objects 的各项，用例据此区分两条队列（保留资源的零页绑定按队列
 * 记完成点）。 */
static char fake_queue_object;
#define D3D12_FAKE_BACKEND_DISTINCT_QUEUES 4
static char fake_queue_objects[D3D12_FAKE_BACKEND_DISTINCT_QUEUES];
static bool distinct_queues;
static unsigned distinct_queue_next;
/* 各队列不同时，每个哨兵是否已拆（建立时清、拆队列时置）；已拆的哨兵再收到
 * queue_point_done 即是前端访问了已释放的队列，计入 gone_point_done_calls 并返回
 * E_FAIL。 */
static bool fake_queue_gone[D3D12_FAKE_BACKEND_DISTINCT_QUEUES];
static int gone_point_done_calls;

/* queue 是 fake_queue_objects 的哪一项；不是时返回 -1。 */
static int
fake_queue_index(const void *queue)
{
   const char *q = queue;

   if (q < &fake_queue_objects[0] ||
       q >= &fake_queue_objects[D3D12_FAKE_BACKEND_DISTINCT_QUEUES])
      return -1;
   return (int)(q - &fake_queue_objects[0]);
}

/* 记一条队列三项的调用：先按调用次序记进 steps（与五步的建立、拆除共用一条
 * 记录表），再装进队列调用记录。上限之外的调用只计数。调用方持 queue_lock。 */
static struct d3d12_fake_backend_queue_call *
fake_queue_record(const char *name)
{
   struct d3d12_fake_backend_queue_call *rec = NULL;

   if (queue_call_count < D3D12_FAKE_BACKEND_QUEUE_CALLS) {
      rec = &queue_calls[queue_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   queue_call_count++;
   d3d12_fake_record(name);
   return rec;
}

/* 下面的三个假实现只记调用与交回哨兵，不碰 PanVK：PC 上没有本驱动的适配器，
 * 真的队列无法创建。判据是调用次序、参数与交回的取值。 */
HRESULT
d3d12_fake_queue_create(struct d3d12_device *dev, void *h_rt_command_queue,
                  uint32_t priority, void **out_queue)
{
   struct d3d12_fake_backend_queue_call *rec;

   (void)dev;
   simple_mtx_lock(&queue_lock);
   rec = fake_queue_record("queue:create");
   if (rec != NULL) {
      rec->h_rt_command_queue = h_rt_command_queue;
      rec->priority = priority;
   }
   /* 注入的失败按真实建队列的做法不写输出。 */
   if (out_queue != NULL)
      *out_queue = NULL;
   if (fail_queue_create_hr != S_OK) {
      simple_mtx_unlock(&queue_lock);
      return fail_queue_create_hr;
   }
   if (out_queue != NULL) {
      *out_queue = distinct_queues
                      ? &fake_queue_objects[distinct_queue_next++ %
                                            D3D12_FAKE_BACKEND_DISTINCT_QUEUES]
                      : &fake_queue_object;
      if (fake_queue_index(*out_queue) >= 0)
         fake_queue_gone[fake_queue_index(*out_queue)] = false;
      if (rec != NULL)
         rec->queue = *out_queue;
   }
   simple_mtx_unlock(&queue_lock);
   return S_OK;
}

/* 假 kmod 的拆队列：记一条调用记录与本次的 skip_wait，按注入的码返回。 */
HRESULT
d3d12_fake_queue_destroy(struct d3d12_device *dev, void *queue, bool skip_wait)
{
   struct d3d12_fake_backend_queue_call *rec;
   HRESULT hr;

   (void)dev;
   simple_mtx_lock(&queue_lock);
   rec = fake_queue_record("queue:destroy");
   if (rec != NULL)
      rec->queue = queue;
   last_queue_destroy_skip_wait = skip_wait;
   if (distinct_queues && fake_queue_index(queue) >= 0)
      fake_queue_gone[fake_queue_index(queue)] = true;
   hr = fail_queue_destroy_hr;
   simple_mtx_unlock(&queue_lock);
   return hr;
}

/* 时间戳一项：只记调用次数与失败注入，交回头文件里的两个固定值。取不到时按真实
 * 后端的做法不交回输出（两项为 0）。 */
bool
d3d12_fake_timestamp_info(struct d3d12_device *dev, uint64_t *out_frequency,
                    uint64_t *out_counter)
{
   bool fail;

   (void)dev;
   simple_mtx_lock(&queue_lock);
   timestamp_call_count++;
   fail = fail_timestamp_info;
   simple_mtx_unlock(&queue_lock);

   if (out_frequency != NULL)
      *out_frequency = 0;
   if (out_counter != NULL)
      *out_counter = 0;

   if (fail)
      return false;

   if (out_frequency != NULL)
      *out_frequency = D3D12_FAKE_BACKEND_TIMESTAMP_FREQUENCY;
   if (out_counter != NULL)
      *out_counter = D3D12_FAKE_BACKEND_TIMESTAMP_COUNTER;
   return true;
}

/* 设备丢失查询一项：只回可设的取值，不记调用、不碰 PanVK。 */
bool
d3d12_fake_device_lost(struct d3d12_device *dev)
{
   bool lost;

   (void)dev;
   simple_mtx_lock(&queue_lock);
   lost = fake_device_lost_state;
   simple_mtx_unlock(&queue_lock);
   return lost;
}

static HRESULT
fake_queue_submit_impl(struct d3d12_device *dev, void *queue,
                       void *const *init_query_pools,
                       uint32_t init_query_pool_count, void *const *cmdbufs,
                       uint32_t count, const char *name,
                       const struct pan_wddm_submit_markers *markers,
                       uint64_t *out_point)
{
   struct d3d12_fake_backend_queue_call *rec;
   uint32_t i;

   (void)dev;
   simple_mtx_lock(&queue_lock);
   rec = fake_queue_record(name);
   if (rec != NULL) {
      rec->queue = queue;
      rec->cmdbufs = cmdbufs;
      rec->count = count;
      /* 本批要初始化的查询池：前端的数组在提交返回后释放，记前几项的原值。 */
      rec->init_count = init_query_pool_count;
      if (init_query_pools != NULL) {
         rec->init_pool_values_count =
            init_query_pool_count < D3D12_FAKE_BACKEND_QUEUE_CMDBUFS
               ? init_query_pool_count
               : D3D12_FAKE_BACKEND_QUEUE_CMDBUFS;
         for (i = 0; i < rec->init_pool_values_count; i++)
            rec->init_pool_values[i] = init_query_pools[i];
      }
      /* 前端交来的数组在提交返回后释放，记录前几项的原值供用例核对拼接次序。 */
      if (cmdbufs != NULL) {
         rec->cmdbuf_values_count =
            count < D3D12_FAKE_BACKEND_QUEUE_CMDBUFS
               ? count
               : D3D12_FAKE_BACKEND_QUEUE_CMDBUFS;
         for (i = 0; i < rec->cmdbuf_values_count; i++)
            rec->cmdbuf_values[i] = cmdbufs[i];
      }
      /* 标记数据的数组与结构在提交返回后失效，这里深拷贝：项数、低位数组与历史
       * 缓冲句柄都照原值记下（超出记录容量的只记原个数）。 */
      if (markers != NULL) {
         uint32_t b;

         rec->has_markers = true;
         rec->markers.log_type = markers->log_type;
         rec->markers.render_cb_sequence = markers->render_cb_sequence;
         rec->markers.batch_count = markers->batch_count;
         rec->markers.history_buffer_count = markers->history_buffer_count;
         rec->markers.batches_recorded =
            markers->batch_count < D3D12_FAKE_BACKEND_MARKER_BATCHES
               ? markers->batch_count
               : D3D12_FAKE_BACKEND_MARKER_BATCHES;
         for (b = 0; b < rec->markers.batches_recorded; b++) {
            const struct pan_wddm_batched_marker *src = &markers->batches[b];
            struct d3d12_fake_backend_marker_batch *dst =
               &rec->markers.batches[b];
            uint32_t l;

            dst->rt_command_list = src->rt_command_list;
            dst->apiseq_high = src->apiseq_high;
            dst->apiseq_low_count = src->apiseq_low_count;
            if (src->apiseq_low != NULL) {
               const uint32_t n =
                  src->apiseq_low_count < D3D12_FAKE_BACKEND_MARKER_LOWS
                     ? src->apiseq_low_count
                     : D3D12_FAKE_BACKEND_MARKER_LOWS;

               for (l = 0; l < n; l++)
                  dst->apiseq_low[l] = src->apiseq_low[l];
            }
         }
         rec->markers.history_buffers_recorded =
            markers->history_buffer_count < D3D12_FAKE_BACKEND_MARKER_BATCHES
               ? markers->history_buffer_count
               : D3D12_FAKE_BACKEND_MARKER_BATCHES;
         if (markers->history_buffers != NULL) {
            for (i = 0; i < rec->markers.history_buffers_recorded; i++)
               rec->markers.history_buffers[i] = markers->history_buffers[i];
         }
      }
   }
   /* 注入的失败按真实提交的做法不写输出、不推进点。 */
   if (fail_queue_submit_hr != S_OK) {
      simple_mtx_unlock(&queue_lock);
      return fail_queue_submit_hr;
   }
   next_queue_point++;
   if (out_point != NULL)
      *out_point = next_queue_point;
   if (rec != NULL)
      rec->point = next_queue_point;
   d3d12_fake_cmd_mark_submitted(queue, cmdbufs, count);
   simple_mtx_unlock(&queue_lock);
   return S_OK;
}

/* 持 queue_lock 把下一个提交点推进到 point（只升不降）。稀疏族的绑定完成之后用它
 * （d3d12_fake_backend_sparse.c），锁与计数留在本文件。 */
void
d3d12_fake_queue_raise_point(uint64_t point)
{
   simple_mtx_lock(&queue_lock);
   if (point > next_queue_point)
      next_queue_point = point;
   simple_mtx_unlock(&queue_lock);
}

/* 队列三项里的提交：不带标记，名字记成 "queue:submit"。 */
HRESULT
d3d12_fake_queue_submit(struct d3d12_device *dev, void *queue,
                  void *const *init_query_pools,
                  uint32_t init_query_pool_count, void *const *cmdbufs,
                  uint32_t count, uint64_t *out_point)
{
   return fake_queue_submit_impl(dev, queue, init_query_pools,
                                 init_query_pool_count, cmdbufs, count,
                                 "queue:submit", NULL, out_point);
}

/* 带标记的提交：markers 为空时与前一项相同（记成 "queue:submit"）；非空时记成
 * "queue:submit_markers" 并深拷贝标记数据，供后面的标记单测读。 */
HRESULT
d3d12_fake_queue_submit_markers(
   struct d3d12_device *dev, void *queue, void *const *init_query_pools,
   uint32_t init_query_pool_count, void *const *cmdbufs, uint32_t count,
   const struct pan_wddm_submit_markers *markers, uint64_t *out_point)
{
   return fake_queue_submit_impl(dev, queue, init_query_pools,
                                 init_query_pool_count, cmdbufs, count,
                                 markers != NULL ? "queue:submit_markers"
                                                 : "queue:submit",
                                 markers, out_point);
}

/* ---- 呈现一项 ---- */

/* 交回的两项句柄与失败注入；缺省取头文件的常量与真。记录同一队列的调用可以并行，
 * 因此在 queue_lock 内改。 */
static void *present_rt_context = D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT;
static uint64_t present_hw_queue = D3D12_FAKE_BACKEND_PRESENT_HW_QUEUE;
static bool present_has_hw_queue = true;
static bool fail_present_handles;
/* Blt 呈现两项（拷贝模板登记、提交点是否完成）的计数与注入。 */
static int present_blt_register_calls;
static HRESULT fail_present_blt_register_hr;
static uint32_t fail_present_blt_register_nt;
static uint64_t completed_queue_point = UINT64_MAX;
static HRESULT queue_point_done_hr = S_OK;
static int queue_point_done_calls;
/* 接下来这么多次 queue_point_done 不论点是多少都返回 S_FALSE（之后正常），以及
 * 最后一次调用收到的队列与点。 */
static int queue_point_pending_queries;
static void *queue_point_last_queue;
static uint64_t queue_point_last_point;

static struct d3d12_fake_backend_present_call
   present_calls[D3D12_FAKE_BACKEND_PRESENT_CALLS];
static int present_call_count;

/* blit 一项的失败注入与记录。录制由调用方串行化，不加锁。 */
static HRESULT fail_blit_image_hr = S_OK;
static struct d3d12_fake_backend_blit_call
   blit_calls[D3D12_FAKE_BACKEND_BLIT_CALLS];
static int blit_call_count;

/* 记一条呈现句柄的调用：先按调用次序记进 steps（与五步的建立、拆除共用一条记录
 * 表），再装进调用记录。上限之外的调用只计数。调用方持 queue_lock。 */
static struct d3d12_fake_backend_present_call *
fake_present_record(const char *name)
{
   struct d3d12_fake_backend_present_call *rec = NULL;

   if (present_call_count < D3D12_FAKE_BACKEND_PRESENT_CALLS) {
      rec = &present_calls[present_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   present_call_count++;
   d3d12_fake_record(name);
   return rec;
}

/* Blt 呈现的拷贝模板登记：计次；注入失败时回注入的码与 NTSTATUS。 */
static HRESULT
fake_present_blt_register(struct d3d12_device *dev, void *queue,
                          uint32_t *out_nt)
{
   HRESULT hr;

   (void)dev;
   (void)queue;
   simple_mtx_lock(&queue_lock);
   present_blt_register_calls++;
   hr = fail_present_blt_register_hr;
   if (out_nt != NULL)
      *out_nt = FAILED(hr) ? fail_present_blt_register_nt : 0;
   simple_mtx_unlock(&queue_lock);
   return hr;
}

/* 提交点是否完成：注入了回答码时回它；否则不大于用例给的已完成点即完成。记进
 * 步骤表，用例可据它与内存、稀疏两项的次序核对"等完成点在解绑定之前"。 */
HRESULT
d3d12_fake_queue_point_done(struct d3d12_device *dev, void *queue, uint64_t point)
{
   HRESULT hr;

   (void)dev;
   d3d12_fake_record("queue:point_done");
   simple_mtx_lock(&queue_lock);
   queue_point_done_calls++;
   queue_point_last_queue = queue;
   queue_point_last_point = point;
   if (distinct_queues && fake_queue_index(queue) >= 0 &&
       fake_queue_gone[fake_queue_index(queue)]) {
      gone_point_done_calls++;
      hr = E_FAIL;
   } else if (queue_point_done_hr != S_OK) {
      hr = queue_point_done_hr;
   } else if (queue_point_pending_queries > 0) {
      queue_point_pending_queries--;
      hr = S_FALSE;
   } else {
      hr = point <= completed_queue_point ? S_OK : S_FALSE;
   }
   simple_mtx_unlock(&queue_lock);
   return hr;
}

/* 跨队列 GPU 等待（后端表的 queue_gpu_wait_queue）的记录与注入。 */
static struct d3d12_fake_backend_gpu_wait_call
   gpu_wait_calls[D3D12_FAKE_BACKEND_GPU_WAIT_CALLS];
static int gpu_wait_call_count;
static HRESULT fail_gpu_wait_hr = S_OK;

/* 跨队列 GPU 等待：记进步骤表（"queue:gpu_wait_queue"）与调用记录。参数为空或两条
 * 队列相同时返回 E_INVALIDARG；point 为 0 时不记、返回 S_OK；注入了失败码时回它、
 * *inout_point 不变；否则与真实后端相同，*inout_point 加一（等待之后的信号），并把
 * 各队列共用的下一个提交点推进到它。不查点是否已完成：前端在调用之前已查过。 */
HRESULT
d3d12_fake_queue_gpu_wait_queue(struct d3d12_device *dev, void *queue, void *other,
                          uint64_t point, uint64_t *inout_point)
{
   struct d3d12_fake_backend_gpu_wait_call *rec = NULL;
   HRESULT hr;

   (void)dev;
   if (queue == NULL || other == NULL || inout_point == NULL || queue == other)
      return E_INVALIDARG;
   if (point == 0)
      return S_OK;
   d3d12_fake_record("queue:gpu_wait_queue");
   simple_mtx_lock(&queue_lock);
   if (gpu_wait_call_count < D3D12_FAKE_BACKEND_GPU_WAIT_CALLS) {
      rec = &gpu_wait_calls[gpu_wait_call_count];
      *rec = (struct d3d12_fake_backend_gpu_wait_call){
         .queue = queue,
         .other = other,
         .point = point,
         .point_before = *inout_point,
      };
   }
   gpu_wait_call_count++;
   hr = fail_gpu_wait_hr;
   if (hr == S_OK) {
      *inout_point += 1;
      if (*inout_point > next_queue_point)
         next_queue_point = *inout_point;
   }
   if (rec != NULL) {
      rec->point_after = *inout_point;
      rec->hr = hr;
   }
   simple_mtx_unlock(&queue_lock);
   return hr;
}

/* 取队列的呈现句柄：记下交下来的队列，交回头文件的两项或注入的失败。三项输出按
 * 真实后端的做法先清零，失败时不写。 */
static HRESULT
fake_queue_present_handles(struct d3d12_device *dev, void *queue,
                           void **out_rt_context, uint64_t *out_hw_queue,
                           bool *out_has_hw_queue)
{
   struct d3d12_fake_backend_present_call *rec;
   bool fail;

   (void)dev;
   simple_mtx_lock(&queue_lock);
   rec = fake_present_record("present:queue_handles");
   if (rec != NULL)
      rec->queue = queue;
   fail = fail_present_handles;
   simple_mtx_unlock(&queue_lock);

   if (out_rt_context != NULL)
      *out_rt_context = NULL;
   if (out_hw_queue != NULL)
      *out_hw_queue = 0;
   if (out_has_hw_queue != NULL)
      *out_has_hw_queue = false;

   if (fail)
      return E_FAIL;

   simple_mtx_lock(&queue_lock);
   if (rec != NULL) {
      rec->rt_context = present_rt_context;
      rec->hw_queue = present_has_hw_queue ? present_hw_queue : 0;
      rec->has_hw_queue = present_has_hw_queue;
      rec->returned = true;
   }
   if (out_rt_context != NULL)
      *out_rt_context = present_rt_context;
   if (out_has_hw_queue != NULL)
      *out_has_hw_queue = present_has_hw_queue;
   if (out_hw_queue != NULL)
      *out_hw_queue = present_has_hw_queue ? present_hw_queue : 0;
   simple_mtx_unlock(&queue_lock);
   return S_OK;
}

/* 记一条 blit 的调用：按调用次序记进 steps，再装进调用记录。上限之外的调用只
 * 计数。 */
static struct d3d12_fake_backend_blit_call *
fake_blit_record(const char *name)
{
   struct d3d12_fake_backend_blit_call *rec = NULL;

   if (blit_call_count < D3D12_FAKE_BACKEND_BLIT_CALLS) {
      rec = &blit_calls[blit_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   blit_call_count++;
   d3d12_fake_record(name);
   return rec;
}

/* 图像的 blit：记下两个图像、区域个数、过滤方式与前几项区域字段，注入失败时返回
 * 注入的 HRESULT。字段逐个按前端结构的取值存，不解引用图像。 */
static HRESULT
fake_cmd_blit_image(struct d3d12_device *dev, void *cmdbuf, void *src_image,
                    void *dst_image, uint32_t region_count,
                    const struct d3d12_present_image_blit *regions,
                    uint32_t filter)
{
   struct d3d12_fake_backend_blit_call *rec =
      fake_blit_record("present:blit_image");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->src_image = src_image;
      rec->dst_image = dst_image;
      rec->region_count = region_count;
      rec->filter = filter;
      for (uint32_t i = 0;
           i < region_count && i < D3D12_FAKE_BACKEND_BLIT_REGIONS; i++) {
         rec->regions[i].src_aspects = regions[i].src_aspects;
         rec->regions[i].src_mip_level = regions[i].src_mip_level;
         rec->regions[i].src_base_layer = regions[i].src_base_array_layer;
         rec->regions[i].src_layer_count = regions[i].src_layer_count;
         memcpy(rec->regions[i].src_rect, regions[i].src_rect,
                sizeof(rec->regions[i].src_rect));
         rec->regions[i].dst_aspects = regions[i].dst_aspects;
         rec->regions[i].dst_mip_level = regions[i].dst_mip_level;
         rec->regions[i].dst_base_layer = regions[i].dst_base_array_layer;
         rec->regions[i].dst_layer_count = regions[i].dst_layer_count;
         memcpy(rec->regions[i].dst_rect, regions[i].dst_rect,
                sizeof(rec->regions[i].dst_rect));
      }
   }
   if (fail_blit_image_hr != S_OK)
      return fail_blit_image_hr;
   return S_OK;
}

/* 多平面叠加要问的显示适配器：回固定的一台。LUID 0x2222 是用例取的值；显示源
 * 2 个，按开发板实测的两个输出（\\.\DISPLAY1 与 \\.\DISPLAY2）。 */
static HRESULT
fake_display_adapter(struct d3d12_device *dev, LUID *out_luid,
                     unsigned *out_num_sources)
{
   (void)dev;
   d3d12_fake_record("present:display_adapter");
   out_luid->LowPart = 0x2222;
   out_luid->HighPart = 0;
   *out_num_sources = 2;
   return S_OK;
}

const struct d3d12_present_backend d3d12_fake_present_backend = {
   .cmd_present_order = d3d12_fake_cmd_present_order,
   .queue_present_handles = fake_queue_present_handles,
   .present_blt_register = fake_present_blt_register,
   .cmd_blit_image = fake_cmd_blit_image,
   .display_adapter = fake_display_adapter,
};

void
d3d12_fake_queue_reset(void)
{
   queue_call_count = 0;
   next_queue_point = 0;
   fail_queue_create_hr = S_OK;
   fail_queue_submit_hr = S_OK;
   fail_queue_destroy_hr = S_OK;
   last_queue_destroy_skip_wait = false;
   timestamp_call_count = 0;
   fail_timestamp_info = false;
   fake_device_lost_state = false;
   present_call_count = 0;
   present_rt_context = D3D12_FAKE_BACKEND_PRESENT_RT_CONTEXT;
   present_hw_queue = D3D12_FAKE_BACKEND_PRESENT_HW_QUEUE;
   present_has_hw_queue = true;
   fail_present_handles = false;
   present_blt_register_calls = 0;
   fail_present_blt_register_hr = S_OK;
   fail_present_blt_register_nt = 0;
   completed_queue_point = UINT64_MAX;
   queue_point_done_hr = S_OK;
   queue_point_done_calls = 0;
   queue_point_pending_queries = 0;
   queue_point_last_queue = NULL;
   queue_point_last_point = 0;
   gpu_wait_call_count = 0;
   memset(gpu_wait_calls, 0, sizeof(gpu_wait_calls));
   fail_gpu_wait_hr = S_OK;
   distinct_queues = false;
   distinct_queue_next = 0;
   memset(fake_queue_gone, 0, sizeof(fake_queue_gone));
   gone_point_done_calls = 0;
   blit_call_count = 0;
   fail_blit_image_hr = S_OK;
}

void
d3d12_fake_backend_fail_queue_create(long hr)
{
   fail_queue_create_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_queue_submit(long hr)
{
   fail_queue_submit_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_set_queue_destroy_hr(long hr)
{
   simple_mtx_lock(&queue_lock);
   fail_queue_destroy_hr = (HRESULT)hr;
   simple_mtx_unlock(&queue_lock);
}

bool
d3d12_fake_backend_last_queue_destroy_skip_wait(void)
{
   bool skip_wait;

   simple_mtx_lock(&queue_lock);
   skip_wait = last_queue_destroy_skip_wait;
   simple_mtx_unlock(&queue_lock);
   return skip_wait;
}

void
d3d12_fake_backend_set_device_lost(bool lost)
{
   simple_mtx_lock(&queue_lock);
   fake_device_lost_state = lost;
   simple_mtx_unlock(&queue_lock);
}

void
d3d12_fake_backend_fail_timestamp_info(bool fail)
{
   fail_timestamp_info = fail;
}

int
d3d12_fake_backend_queue_call_count(void)
{
   return queue_call_count;
}

const struct d3d12_fake_backend_queue_call *
d3d12_fake_backend_queue_call(int i)
{
   if (i < 0 || i >= queue_call_count ||
       i >= D3D12_FAKE_BACKEND_QUEUE_CALLS)
      return NULL;
   return &queue_calls[i];
}

int
d3d12_fake_backend_timestamp_call_count(void)
{
   return timestamp_call_count;
}

void
d3d12_fake_backend_set_present_handles(void *rt_context, uint64_t hw_queue,
                                       bool has_hw_queue)
{
   simple_mtx_lock(&queue_lock);
   present_rt_context = rt_context;
   present_hw_queue = hw_queue;
   present_has_hw_queue = has_hw_queue;
   simple_mtx_unlock(&queue_lock);
}

void
d3d12_fake_backend_fail_present_blt_register(long hr, uint32_t nt)
{
   simple_mtx_lock(&queue_lock);
   fail_present_blt_register_hr = (HRESULT)hr;
   fail_present_blt_register_nt = nt;
   simple_mtx_unlock(&queue_lock);
}

int
d3d12_fake_backend_present_blt_register_calls(void)
{
   return present_blt_register_calls;
}

void
d3d12_fake_backend_set_completed_point(uint64_t point)
{
   simple_mtx_lock(&queue_lock);
   completed_queue_point = point;
   simple_mtx_unlock(&queue_lock);
}

void
d3d12_fake_backend_set_queue_point_done_hr(long hr)
{
   simple_mtx_lock(&queue_lock);
   queue_point_done_hr = (HRESULT)hr;
   simple_mtx_unlock(&queue_lock);
}

int
d3d12_fake_backend_queue_point_done_calls(void)
{
   return queue_point_done_calls;
}

void
d3d12_fake_backend_set_point_pending_queries(int count)
{
   simple_mtx_lock(&queue_lock);
   queue_point_pending_queries = count;
   simple_mtx_unlock(&queue_lock);
}

void
d3d12_fake_backend_last_point_done(void **out_queue, uint64_t *out_point)
{
   simple_mtx_lock(&queue_lock);
   if (out_queue != NULL)
      *out_queue = queue_point_last_queue;
   if (out_point != NULL)
      *out_point = queue_point_last_point;
   simple_mtx_unlock(&queue_lock);
}

void
d3d12_fake_backend_set_distinct_queues(bool distinct)
{
   simple_mtx_lock(&queue_lock);
   distinct_queues = distinct;
   distinct_queue_next = 0;
   memset(fake_queue_gone, 0, sizeof(fake_queue_gone));
   gone_point_done_calls = 0;
   simple_mtx_unlock(&queue_lock);
}

int
d3d12_fake_backend_gpu_wait_call_count(void)
{
   return gpu_wait_call_count;
}

const struct d3d12_fake_backend_gpu_wait_call *
d3d12_fake_backend_gpu_wait_call(int i)
{
   if (i < 0 || i >= gpu_wait_call_count ||
       i >= D3D12_FAKE_BACKEND_GPU_WAIT_CALLS)
      return NULL;
   return &gpu_wait_calls[i];
}

void
d3d12_fake_backend_fail_gpu_wait_queue(long hr)
{
   simple_mtx_lock(&queue_lock);
   fail_gpu_wait_hr = (HRESULT)hr;
   simple_mtx_unlock(&queue_lock);
}

int
d3d12_fake_backend_gone_queue_point_done_calls(void)
{
   int calls;

   simple_mtx_lock(&queue_lock);
   calls = gone_point_done_calls;
   simple_mtx_unlock(&queue_lock);
   return calls;
}

void
d3d12_fake_backend_fail_present_handles(long hr)
{
   simple_mtx_lock(&queue_lock);
   fail_present_handles = FAILED((HRESULT)hr);
   simple_mtx_unlock(&queue_lock);
}

int
d3d12_fake_backend_present_call_count(void)
{
   return present_call_count;
}

const struct d3d12_fake_backend_present_call *
d3d12_fake_backend_present_call(int i)
{
   if (i < 0 || i >= present_call_count || i >= D3D12_FAKE_BACKEND_PRESENT_CALLS)
      return NULL;
   return &present_calls[i];
}

void
d3d12_fake_backend_fail_blit_image(long hr)
{
   fail_blit_image_hr = FAILED((HRESULT)hr) ? (HRESULT)hr : S_OK;
}

int
d3d12_fake_backend_blit_call_count(void)
{
   return blit_call_count;
}

const struct d3d12_fake_backend_blit_call *
d3d12_fake_backend_blit_call(int i)
{
   if (i < 0 || i >= blit_call_count || i >= D3D12_FAKE_BACKEND_BLIT_CALLS)
      return NULL;
   return &blit_calls[i];
}
