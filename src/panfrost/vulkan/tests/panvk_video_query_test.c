/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 结果状态查询与视频队列事件的单测。
 *
 * 覆盖三处：
 *   1. panvk_vX_query_pool.c：VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR 的池子建立
 *      （queryCount 1 与 1024）、主机读取（VK_QUERY_RESULT_WITH_STATUS_BIT_KHR，
 *      32 位与 64 位）、不可用与 PARTIAL、负状态（ERROR 是 -1）的符号扩展、主机
 *      复位与视频队列上的 RESET_QUERY 之后不可用，以及不是结果状态查询的池子在视频
 *      队列上被拒（结果不写、可用标志保持 0）。
 *   2. panvk_video_queue.c：工作线程按记录解释 BEGIN_QUERY／END_QUERY（之间 0、1、2
 *      条解码命令）、解码记录的内联查询、RESET_QUERY、SET_EVENT／RESET_EVENT 与
 *      WAIT_EVENTS（事件由另一线程置位；设备丢失时退出）。
 *   3. panvk_video_cmd.h 的记录载荷与执行一侧的取值一致（记录由本文件按同一布局
 *      建出，执行走驱动自己的 worker 入口）。
 *
 * 设备用离线设备。查询池的显存池换成假的 BO 池（一块 16 KiB 的常驻映射，报告在
 * WB 映射里、可用标志在非缓存映射里），因此分配、写报告后的 flush、读回的失效都走
 * panvk_priv_mem 的原样路径，不另写一份。执行一侧只看队列对象里的设备与内核设备的
 * GPU 号（按架构分派查询池写入），命令缓冲的记录由本文件直接建（生产路径的记录
 * 分配要命令池，执行一侧只按链表读）。
 *
 * 参考取值：VkQueryResultStatusKHR 的 COMPLETE 是 1、ERROR 是 -1
 * （vulkan_core.h）；VkQueryResultStatusKHR 与 VkQueryPoolCreateInfo 的字段见
 * chapters/queries.adoc 的"Result Status Queries"一节。只输出文本，不建窗口。
 */
// 文档：VID-VKV-DEC、VID-VKV-ENC

#define PANVK_VIDEO_DEVICE_IMPL 1

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "genxml/gen_macros.h"
#include "genxml/cs_builder.h"

#include "compiler/glsl_types.h"

#include "c11/threads.h"

#include "util/list.h"
#include "util/macros.h"
#include "util/os_time.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"

#include "vk_command_buffer.h"
#include "vk_device.h"
#include "vk_object.h"

#include "kmod/pan_kmod.h"

#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_mempool.h"
#include "panvk_offline.h"
/* panvk_cmd_buffer.h 里有些只给驱动源文件用的 static 函数，本测只用到命令缓冲
 * 状态结构与 cs_builder；未用函数的告警在编译单元末尾报出，因此对整个文件关掉
 * （与 panvk_copy_mem_indirect_test.c 同一写法）。 */
#ifdef __clang__
#pragma clang diagnostic ignored "-Wunused-function"
#endif
#include "csf/panvk_cmd_buffer.h"
#include "panvk_buffer.h"
#include "panvk_query_pool.h"
#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_dec.h"
#include "panvk_video_queue.h"

#include "panvk_cs_eval.h"

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

/* 假 BO 池的一块：够放 queryCount 1024 的两个分配（报告与可用标志各 8 KiB）。 */
#define FAKE_BO_SIZE 16384u

static struct panvk_offline *offline;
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

/* ------------------------------------------------------------------ */
/* 环境：离线设备、假显存池与假视频对象                                */
/* ------------------------------------------------------------------ */

static struct pan_kmod_vm fake_vm;
static struct panvk_video_device fake_video;
static struct panvk_video_queue queue;

/* The query pools allocate a backing BO from the two mempools; a second pool
 * needs a second BO. Provide a real bo_alloc/bo_mmap pair on the fake kmod
 * device so the pool can grow past the single pre-warmed BO. */
#define FAKE_EXTRA_BO_MAX 8u
static struct pan_kmod_bo fake_extra_bos[FAKE_EXTRA_BO_MAX];
static uint8_t fake_extra_bytes[FAKE_EXTRA_BO_MAX][FAKE_BO_SIZE];
static unsigned fake_extra_used;
static uint64_t fake_next_va = 0x20000000ull;

static struct pan_kmod_bo *
fake_bo_alloc(struct pan_kmod_dev *dev, struct pan_kmod_vm *exclusive_vm,
              uint64_t size, uint32_t flags,
              struct pan_kmod_alloc_failure *why)
{
   (void)exclusive_vm;
   (void)why;
   if (size > FAKE_BO_SIZE || fake_extra_used >= FAKE_EXTRA_BO_MAX)
      return NULL;

   const unsigned i = fake_extra_used++;
   struct pan_kmod_bo *bo = &fake_extra_bos[i];

   memset(bo, 0, sizeof(*bo));
   bo->refcnt = 1000;
   bo->size = size;
   bo->handle = 0x100u + i;
   bo->flags = flags;
   bo->dev = dev;
   bo->user_priv = fake_extra_bytes[i];
   memset(fake_extra_bytes[i], 0, sizeof(fake_extra_bytes[i]));
   return bo;
}

static void *
fake_bo_mmap(struct pan_kmod_bo *bo, off_t bo_offset, size_t size, int prot,
             int flags, void *host_addr)
{
   (void)prot;
   (void)flags;
   (void)host_addr;
   if (bo->user_priv == NULL ||
       (uint64_t)bo_offset + (uint64_t)size > bo->size)
      return MAP_FAILED;
   return (uint8_t *)bo->user_priv + bo_offset;
}

/* 假的内核入口：读回时的缓存失效会攒下 BO 的同步项，由 flush_bo_map_syncs 交给
 * 内核（单测没有内核，回 0）。BO 的销毁路径不走（引用计数不归零），两项仍给上，
 * 避免别的路径取到空指针。 */
static void
fake_bo_free(struct pan_kmod_bo *bo)
{
   (void)bo;
}

static int
fake_flush_bo_map_syncs(struct pan_kmod_dev *dev)
{
   (void)dev;

   return 0;
}

static int
fake_vm_bind(struct pan_kmod_vm *vm, enum pan_kmod_vm_op_mode mode,
             struct pan_kmod_vm_op *ops, uint32_t op_count)
{
   (void)vm;
   (void)mode;
   (void)ops;
   (void)op_count;

   for (uint32_t i = 0; i < op_count; i++) {
      if (ops[i].type == PAN_KMOD_VM_OP_TYPE_MAP &&
          ops[i].va.start == PAN_KMOD_VM_MAP_AUTO_VA) {
         ops[i].va.start = fake_next_va;
         fake_next_va += ops[i].va.size;
      }
   }
   return 0;
}

static const struct pan_kmod_ops fake_kmod_ops = {
   .bo_alloc = fake_bo_alloc,
   .bo_free = fake_bo_free,
   .bo_mmap = fake_bo_mmap,
   .flush_bo_map_syncs = fake_flush_bo_map_syncs,
   .vm_bind = fake_vm_bind,
};

static struct pan_kmod_bo fake_bo_rw;
static struct pan_kmod_bo fake_bo_nc;
static struct panvk_priv_bo fake_priv_rw;
static struct panvk_priv_bo fake_priv_nc;
static uint8_t fake_rw_bytes[FAKE_BO_SIZE];
static uint8_t fake_nc_bytes[FAKE_BO_SIZE];
static struct panvk_bo_pool fake_pool_rw;
static struct panvk_bo_pool fake_pool_nc;

static VkDevice
device_handle(void)
{
   return panvk_device_to_handle(&offline->dev);
}

/* 一块假 BO：常驻主机映射与设备地址由本文件给，引用计数永远不归零（单测不拆
 * 设备的显存池，BO 的销毁路径不在这里走）。 */
static void
fake_bo_init(struct pan_kmod_bo *bo, uint8_t *bytes, uint32_t flags)
{
   memset(bo, 0, sizeof(*bo));
   bo->refcnt = 1000;
   bo->size = FAKE_BO_SIZE;
   bo->flags = flags;
   bo->dev = &offline->kmod_dev;
   bo->user_priv = bytes;
   memset(bytes, 0, FAKE_BO_SIZE);
}

static void
fake_priv_bo_init(struct panvk_priv_bo *priv, struct pan_kmod_bo *bo,
                  uint8_t *bytes, uint64_t dev_addr)
{
   memset(priv, 0, sizeof(*priv));
   /* Static test BOs must never reach panvk_priv_bo_destroy(), which would
    * vk_free() this non-heap object. */
   priv->refcnt = 1000;
   priv->dev = &offline->dev;
   priv->bo = bo;
   priv->addr.host = bytes;
   priv->addr.dev = dev_addr;
   list_inithead(&priv->node);
}

/* 离线设备 + 假显存池 + 假视频对象 + 假队列。查询池的两次分配（报告在 rw 池、
 * 可用标志在 rw_nc 池）都从预置的一块 BO 里切，切法与驱动自己的池相同。 */
static void
env_init(void)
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

   memset(&fake_vm, 0, sizeof(fake_vm));
   fake_vm.dev = &offline->kmod_dev;
   fake_vm.flags = PAN_KMOD_VM_FLAG_AUTO_VA;
   fake_vm.pgsize_bitmap = PAN_PGSIZE_4K;

   memset(fake_extra_bos, 0, sizeof(fake_extra_bos));
   fake_extra_used = 0;
   fake_next_va = 0x20000000ull;

   /* 池子的 BO 与主机映射走 WB 与非缓存两种，池按这两项决定写后 flush 与读前
    * 失效；物理设备上报的可用 BO 标志要含这两项，池才保留它们。 */
   offline->kmod_dev.props.supported_bo_flags =
      PAN_KMOD_BO_FLAG_WB_MMAP | PAN_KMOD_BO_FLAG_GPU_UNCACHED;
   offline->kmod_dev.ops = &fake_kmod_ops;
   simple_mtx_init(&offline->kmod_dev.handle_to_bo.lock, mtx_plain);
   util_sparse_array_init(&offline->kmod_dev.handle_to_bo.array,
                          sizeof(struct pan_kmod_bo *), 512);
   simple_mtx_init(&offline->kmod_dev.pending_bo_syncs.lock, mtx_plain);
   util_dynarray_init(&offline->kmod_dev.pending_bo_syncs.array, NULL);
   offline->dev.kmod.dev = &offline->kmod_dev;
   offline->dev.kmod.vm = &fake_vm;

   fake_bo_init(&fake_bo_rw, fake_rw_bytes, PAN_KMOD_BO_FLAG_WB_MMAP);
   fake_bo_init(&fake_bo_nc, fake_nc_bytes, PAN_KMOD_BO_FLAG_GPU_UNCACHED);
   fake_priv_bo_init(&fake_priv_rw, &fake_bo_rw, fake_rw_bytes, 0x10000000ull);
   fake_priv_bo_init(&fake_priv_nc, &fake_bo_nc, fake_nc_bytes, 0x10004000ull);

   panvk_bo_pool_init(&fake_pool_rw);
   panvk_bo_pool_init(&fake_pool_nc);
   list_addtail(&fake_priv_rw.node, &fake_pool_rw.free_bos);
   list_addtail(&fake_priv_nc.node, &fake_pool_nc.free_bos);

   {
      const struct panvk_pool_properties rw_props = {
         .create_flags = PAN_KMOD_BO_FLAG_WB_MMAP,
         .slab_size = FAKE_BO_SIZE,
         .label = "test query rw memory",
         .owns_bos = false,
         .needs_locking = true,
         .prealloc = false,
      };
      const struct panvk_pool_properties nc_props = {
         .create_flags = PAN_KMOD_BO_FLAG_GPU_UNCACHED,
         .slab_size = FAKE_BO_SIZE,
         .label = "test query uncached memory",
         .owns_bos = false,
         .needs_locking = true,
         .prealloc = false,
      };

      panvk_pool_init(&offline->dev.mempools.rw, &offline->dev, &fake_pool_rw,
                      NULL, &rw_props);
      panvk_pool_init(&offline->dev.mempools.rw_nc, &offline->dev, &fake_pool_nc,
                      NULL, &nc_props);
   }

   memset(&fake_video, 0, sizeof(fake_video));
   fake_video.device = &offline->dev;
   fake_video.kmod = &offline->kmod_dev;
   offline->dev.video = &fake_video;

   memset(&queue, 0, sizeof(queue));
   queue.video = &fake_video;
   queue.vk.base.device = &offline->dev.vk;
   p_atomic_set(&queue.worker.accepting, 1);

   /* 事件的内存 CPU 可写：工作线程按 CPU 侧的同一写法写，因此把分派表里的三项
    * 指向驱动自己的入口（生产上 vk_device_init 装的就是它们）。 */
   offline->dev.vk.dispatch_table.SetEvent = panvk_per_arch(SetEvent);
   offline->dev.vk.dispatch_table.ResetEvent = panvk_per_arch(ResetEvent);
   offline->dev.vk.dispatch_table.GetEventStatus = panvk_per_arch(GetEventStatus);
}

/* ------------------------------------------------------------------ */
/* 查询池                                                              */
/* ------------------------------------------------------------------ */

static VkQueryPool
pool_new(VkQueryType type, uint32_t query_count)
{
   const VkQueryPoolCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = type,
      .queryCount = query_count,
   };
   VkQueryPool pool = VK_NULL_HANDLE;

   const VkResult result =
      panvk_per_arch(CreateQueryPool)(device_handle(), &info, NULL, &pool);

   CHECK(result == VK_SUCCESS, "CreateQueryPool(type %d, count %u) returns %d",
         (int)type, query_count, (int)result);

   return pool;
}

static void
pool_destroy(VkQueryPool pool)
{
   panvk_per_arch(DestroyQueryPool)(device_handle(), pool, NULL);
}

/* 一个带三个反馈位的编码反馈查询池（pNext 带 profile 与 feedback create info，
 * 合法用法；feedback_count = 3）。 */
static VkQueryPool
pool_new_encode_feedback(uint32_t query_count)
{
   VkQueryPoolVideoEncodeFeedbackCreateInfoKHR feedback = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_VIDEO_ENCODE_FEEDBACK_CREATE_INFO_KHR,
      .pNext = NULL,
      .encodeFeedbackFlags =
         (VkVideoEncodeFeedbackFlagsKHR)PANVK_ENCODE_FEEDBACK_SUPPORTED_BITS,
   };
   const VkVideoProfileInfoKHR profile = {
      .sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR,
      .pNext = &feedback,
      .videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR,
      .chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
      .lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
      .chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
   };
   const VkQueryPoolCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .pNext = &profile,
      .queryType = VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR,
      .queryCount = query_count,
   };
   VkQueryPool pool = VK_NULL_HANDLE;

   const VkResult result =
      panvk_per_arch(CreateQueryPool)(device_handle(), &info, NULL, &pool);

   CHECK(result == VK_SUCCESS,
         "CreateQueryPool(encode feedback, count %u) returns %d", query_count,
         (int)result);

   return pool;
}

/* ------------------------------------------------------------------ */
/* 命令流上的查询复位（vkCmdResetQueryPool）的主机求值                */
/* ------------------------------------------------------------------ */

#define QUERY_RESET_CODE_WORDS 1024u

struct query_reset_fake {
   struct panvk_cmd_buffer *c;
   struct u_trace_context utctx;
   uint64_t code[PANVK_SUBQUEUE_COUNT][QUERY_RESET_CODE_WORDS];
};

static struct query_reset_fake *
query_reset_fake_create(void)
{
   struct query_reset_fake *f = calloc(1, sizeof(*f));

   if (f == NULL)
      return NULL;

   f->c = calloc(1, sizeof(*f->c));
   if (f->c == NULL) {
      free(f);
      return NULL;
   }

   f->c->vk.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   f->c->vk.base.type = VK_OBJECT_TYPE_COMMAND_BUFFER;

   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
      .ls_sb_slot = SB_ID(LS),
   };

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      const struct cs_buffer buffer = {
         .cpu = f->code[i],
         .gpu = 0x100000u + i * 0x10000u,
         .capacity = QUERY_RESET_CODE_WORDS,
      };

      cs_builder_init(&f->c->state.cs[i].builder, &conf, buffer);
      u_trace_init(&f->c->utrace.uts[i], &f->utctx);
   }

   return f;
}

static void
query_reset_fake_destroy(struct query_reset_fake *f)
{
   if (f == NULL)
      return;

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      u_trace_fini(&f->c->utrace.uts[i]);
      cs_builder_fini(&f->c->state.cs[i].builder);
   }

   free(f->c);
   free(f);
}

static bool
query_bytes_are(const void *p, size_t size, uint8_t value)
{
   const uint8_t *bytes = p;

   for (size_t i = 0; i < size; i++) {
      if (bytes[i] != value)
         return false;
   }

   return true;
}

/* 把池子三块内存全填成脏值（模拟 rw_nc 池复用残留）。 */
static void
query_pool_dirty(struct panvk_query_pool *pool, uint8_t value)
{
   memset(panvk_priv_mem_host_addr(pool->mem), value,
          pool->vk.query_count * pool->query_stride);
   memset(panvk_priv_mem_host_addr(pool->available_mem), value,
          pool->vk.query_count * sizeof(struct panvk_query_available_obj));
   if (pool->vk.query_type == VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR &&
       pool->status_mem.bo != 0) {
      memset(panvk_priv_mem_host_addr(pool->status_mem), value,
             pool->vk.query_count * sizeof(struct panvk_query_report));
   }
}

/* 在主机求值器上执行 vkCmdResetQueryPool 录进 FRAGMENT 流的清零指令。 */
static bool
query_reset_eval(struct query_reset_fake *f, struct panvk_query_pool *pool)
{
   struct cs_builder *b = &f->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder;
   struct panvk_cs_eval eval;

   cs_end(b);

   panvk_cs_eval_init(&eval);
   CHECK(panvk_cs_eval_add_mem(&eval, panvk_priv_mem_dev_addr(pool->mem),
                               panvk_priv_mem_host_addr(pool->mem),
                               pool->vk.query_count * pool->query_stride),
         "register query report memory");
   CHECK(panvk_cs_eval_add_mem(&eval,
                               panvk_priv_mem_dev_addr(pool->available_mem),
                               panvk_priv_mem_host_addr(pool->available_mem),
                               pool->vk.query_count *
                                  sizeof(struct panvk_query_available_obj)),
         "register query availability memory");
   if (pool->vk.query_type == VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR &&
       pool->status_mem.bo != 0) {
      CHECK(panvk_cs_eval_add_mem(&eval,
                                  panvk_priv_mem_dev_addr(pool->status_mem),
                                  panvk_priv_mem_host_addr(pool->status_mem),
                                  pool->vk.query_count *
                                     sizeof(struct panvk_query_report)),
            "register query status memory");
   }

   if (!panvk_cs_eval_run(&eval, f->code[PANVK_SUBQUEUE_FRAGMENT],
                          b->root_chunk.size)) {
      CHECK(false, "query reset stream failed: %s",
            eval.error ? eval.error : "unknown");
      return false;
   }

   return true;
}

/* 读一条查询。stride 0：只有一条。 */
static VkResult
read_status(VkQueryPool pool, uint32_t query, VkQueryResultFlags flags,
            void *data, size_t bytes)
{
   return panvk_per_arch(GetQueryPoolResults)(device_handle(), pool, query, 1,
                                              bytes, data, 0, flags);
}

/* ------------------------------------------------------------------ */
/* 命令缓冲的记录                                                      */
/* ------------------------------------------------------------------ */

/* 一条记录：与生产路径（panvk_video_cmd.c 的 record_new）同一布局，只是这里由
 * calloc 分配——执行一侧只按链表读记录，不看命令池。 */
static struct panvk_video_cmd_buffer cmd;
static struct vk_command_buffer *cmd_pointer[1] = { &cmd.vk };

static void
cmd_records_free(void)
{
   struct panvk_video_cmd_record *record = cmd.records.head;

   while (record != NULL) {
      struct panvk_video_cmd_record *next = record->next;

      free(record);
      record = next;
   }
}

static void
cmd_reset(void)
{
   cmd_records_free();
   memset(&cmd, 0, sizeof(cmd));
   cmd.vk.ops = &panvk_video_cmd_buffer_ops;
}

static struct panvk_video_cmd_record *
record_add(uint32_t kind, uint32_t payload_size)
{
   const uint32_t size = (payload_size + 7u) & ~7u;
   struct panvk_video_cmd_record *record = calloc(1, sizeof(*record) + size);

   if (record == NULL) {
      printf("FAIL: no host memory for a record of kind %u\n", kind);
      failures++;
      exit(1);
   }

   record->kind = kind;
   record->payload_size = size;

   if (cmd.records.tail != NULL)
      cmd.records.tail->next = record;
   else
      cmd.records.head = record;
   cmd.records.tail = record;
   cmd.records.count++;

   return record;
}

static void
record_begin_query(VkQueryPool pool, uint32_t query, uint32_t index)
{
   struct panvk_video_cmd_begin_query *begin = panvk_video_cmd_record_payload(
      record_add(PANVK_VIDEO_CMD_BEGIN_QUERY,
                 sizeof(struct panvk_video_cmd_begin_query)));

   /* 精确位是应用常用的一位（遮挡查询的用法）；视频队列不解释它 */
   begin->pool = pool;
   begin->query = query;
   begin->flags = VK_QUERY_CONTROL_PRECISE_BIT;
   begin->index = index;
}

static void
record_end_query(VkQueryPool pool, uint32_t query, uint32_t index)
{
   struct panvk_video_cmd_end_query *end = panvk_video_cmd_record_payload(
      record_add(PANVK_VIDEO_CMD_END_QUERY,
                 sizeof(struct panvk_video_cmd_end_query)));

   end->pool = pool;
   end->query = query;
   end->index = index;
}

static void
record_reset_query(VkQueryPool pool, uint32_t first_query, uint32_t query_count)
{
   struct panvk_video_cmd_reset_query *reset = panvk_video_cmd_record_payload(
      record_add(PANVK_VIDEO_CMD_RESET_QUERY,
                 sizeof(struct panvk_video_cmd_reset_query)));

   reset->pool = pool;
   reset->first_query = first_query;
   reset->query_count = query_count;
}

static void
record_set_event(VkEvent event)
{
   struct panvk_video_cmd_set_event *set = panvk_video_cmd_record_payload(
      record_add(PANVK_VIDEO_CMD_SET_EVENT,
                 sizeof(struct panvk_video_cmd_set_event)));

   set->event = event;
}

static void
record_reset_event(VkEvent event)
{
   struct panvk_video_cmd_reset_event *reset = panvk_video_cmd_record_payload(
      record_add(PANVK_VIDEO_CMD_RESET_EVENT,
                 sizeof(struct panvk_video_cmd_reset_event)));

   reset->event = event;
   reset->stage_mask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
}

static void
record_wait_events(uint32_t count, const VkEvent *events)
{
   struct panvk_video_cmd_wait_events *wait = panvk_video_cmd_record_payload(
      record_add(PANVK_VIDEO_CMD_WAIT_EVENTS,
                 sizeof(struct panvk_video_cmd_wait_events) +
                    count * sizeof(VkEvent)));

   wait->event_count = count;
   if (count != 0)
      memcpy(wait->events, events, count * sizeof(VkEvent));
}

/* 一条解码记录。本测不建会话：记录标为不合格（执行一侧不碰会话与队列，直接写
 * 结果 ERROR），因此这里只核查询那一侧。inline_pool 不为空时带内联查询，个数按
 * 生产路径的录制口径记 1。 */
static void
record_decode(VkQueryPool inline_pool, uint32_t first_query)
{
   const uint32_t payload_size = sizeof(struct panvk_video_cmd_decode);
   struct panvk_video_cmd_decode *decode = panvk_video_cmd_record_payload(
      record_add(PANVK_VIDEO_CMD_DECODE, payload_size));

   decode->unqualified = true;
   snprintf(decode->why, sizeof(decode->why),
            "the test records no video coding scope");
   decode->src_buffer = (VkBuffer)(uintptr_t)0x6000;
   decode->src_range = 1024;

   if (inline_pool != VK_NULL_HANDLE) {
      decode->query.present = true;
      decode->query.pool = inline_pool;
      decode->query.first = first_query;
      decode->query.count = 1;
   }
}

/* 一段任务：一条命令缓冲。 */
static struct panvk_video_task task;

static int
run_cmd(void)
{
   memset(&task, 0, sizeof(task));
   task.segment = 1;
   task.command_buffer_count = 1;
   task.command_buffers = cmd_pointer;

   return panvk_video_worker_execute(&queue, &task);
}

/* ------------------------------------------------------------------ */
/* 用例 1：池子建立与主机读取                                          */
/* ------------------------------------------------------------------ */

static void
test_create_and_read(void)
{
   env_init();

   VkQueryPool pool1 = pool_new(VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR, 1);
   VkQueryPool pool1024 = pool_new(VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR, 1024);

   if (pool1 == VK_NULL_HANDLE || pool1024 == VK_NULL_HANDLE)
      return;

   {
      const struct panvk_query_pool *p = panvk_query_pool_from_handle(pool1);
      const struct panvk_query_pool *q = panvk_query_pool_from_handle(pool1024);

      CHECK(p->reports_per_query == 1 && p->query_stride == 8,
            "query pool: %u report(s), stride %u (want 1, 8)",
            p->reports_per_query, p->query_stride);
      CHECK(p->vk.query_count == 1, "queryCount %u, want 1", p->vk.query_count);
      CHECK(q->vk.query_count == 1024, "queryCount %u, want 1024",
            q->vk.query_count);
   }

   /* 没有执行过的查询不可用：不带 PARTIAL 返回 VK_NOT_READY；状态与可用位同类，
    * 带不带 PARTIAL 都写 NOT_READY（0）。 */
   {
      uint64_t value = 0x5a5a5a5a5a5a5a5aull;
      VkResult result = read_status(pool1, 0,
                                    VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
                                       VK_QUERY_RESULT_64_BIT,
                                    &value, sizeof(value));

      CHECK(result == VK_NOT_READY, "the unused query returns %d, want "
            "VK_NOT_READY", (int)result);
      CHECK(value == 0, "the unused query without PARTIAL writes 0x%" PRIx64
            ", want NOT_READY (0)", (uint64_t)value);
   }
   {
      uint64_t value = 0x5a5a5a5a5a5a5a5aull;
      VkResult result = read_status(pool1, 0,
                                    VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
                                       VK_QUERY_RESULT_64_BIT |
                                       VK_QUERY_RESULT_PARTIAL_BIT,
                                    &value, sizeof(value));

      CHECK(result == VK_SUCCESS, "the unused query with PARTIAL returns %d",
            (int)result);
      CHECK(value == 0, "PARTIAL on an unavailable query writes 0x%" PRIx64
            ", want 0", (uint64_t)value);
   }

   /* BEGIN_QUERY 与 END_QUERY 之间没有解码命令：COMPLETE。 */
   {
      uint64_t value = 0;
      uint32_t value32 = 0;

      cmd_reset();
      record_begin_query(pool1, 0, 0);
      record_end_query(pool1, 0, 0);

      CHECK(run_cmd() == 0, "running an empty begin/end query fails");

      CHECK(read_status(pool1, 0,
                        VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
                           VK_QUERY_RESULT_64_BIT,
                        &value, sizeof(value)) == VK_SUCCESS,
            "reading the completed query fails");
      CHECK(value == VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
            "the completed query reads 0x%" PRIx64 ", want COMPLETE (%d)",
            (uint64_t)value, (int)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);

      CHECK(read_status(pool1, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                        &value32, sizeof(value32)) == VK_SUCCESS,
            "reading the completed query as 32 bits fails");
      CHECK(value32 == (uint32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
            "the 32-bit read is 0x%x, want %d", value32,
            (int)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);

      {
         const struct panvk_query_pool *p = panvk_query_pool_from_handle(pool1);
         const struct panvk_query_report *report =
            panvk_priv_mem_host_addr(p->mem);

         CHECK(report[0].value == (uint64_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
               "the stored report is 0x%" PRIx64 ", want COMPLETE (%d)",
               (uint64_t)report[0].value,
               (int)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);
      }
   }

   /* 可用位：结果值之后的一个字（64 位结果是 8 字节）。 */
   {
      uint64_t pair64[2] = { 0xdeadbeefull, 0xdeadbeefull };
      uint32_t pair32[2] = { 0xdeadbeefu, 0xdeadbeefu };

      CHECK(read_status(pool1, 0,
                        VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
                           VK_QUERY_RESULT_WITH_AVAILABILITY_BIT |
                           VK_QUERY_RESULT_64_BIT,
                        pair64, sizeof(pair64)) == VK_SUCCESS,
            "reading the completed query with availability (64-bit) fails");
      CHECK(pair64[0] == VK_QUERY_RESULT_STATUS_COMPLETE_KHR && pair64[1] != 0,
            "64-bit pair is (0x%" PRIx64 ", 0x%" PRIx64 "), want COMPLETE and "
            "a non-zero availability", pair64[0], pair64[1]);

      CHECK(read_status(pool1, 0,
                        VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
                           VK_QUERY_RESULT_WITH_AVAILABILITY_BIT,
                        pair32, sizeof(pair32)) == VK_SUCCESS,
            "reading the completed query with availability (32-bit) fails");
      CHECK(pair32[0] == (uint32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR &&
               pair32[1] != 0,
            "32-bit pair is (0x%x, 0x%x), want COMPLETE and a non-zero "
            "availability", pair32[0], pair32[1]);
   }

   /* BEGIN_QUERY 与 END_QUERY 之间一条解码命令（不合格 → ERROR）：负状态在 32 位与
    * 64 位读取时都符号扩展。 */
   {
      uint64_t value64 = 0;
      uint32_t value32 = 0;

      cmd_reset();
      record_begin_query(pool1, 0, 0);
      record_decode(VK_NULL_HANDLE, 0);
      record_end_query(pool1, 0, 0);

      CHECK(run_cmd() == 0, "running a query with one decode fails");

      CHECK(read_status(pool1, 0,
                        VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
                           VK_QUERY_RESULT_64_BIT,
                        &value64, sizeof(value64)) == VK_SUCCESS,
            "reading a failed query fails");
      CHECK(value64 == UINT64_MAX,
            "the failed status as 64 bits is 0x%" PRIx64 ", want -1 sign "
            "extended", (uint64_t)value64);

      CHECK(read_status(pool1, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                        &value32, sizeof(value32)) == VK_SUCCESS,
            "reading a failed query as 32 bits fails");
      CHECK((int32_t)value32 == (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR,
            "the failed status as 32 bits is 0x%x, want -1", value32);

      /* 报告本身：3D 队列的结果拷贝按报告与可用标志搬字，因此 64 位报告要是带
       * 符号的 -1（高 32 位也是 1），不是零扩展的 0x00000000FFFFFFFF。 */
      {
         const struct panvk_query_pool *p = panvk_query_pool_from_handle(pool1);
         const struct panvk_query_report *report =
            panvk_priv_mem_host_addr(p->mem);

         CHECK(report[0].value == UINT64_MAX,
               "the stored report is 0x%" PRIx64 ", want -1 sign extended",
               (uint64_t)report[0].value);
      }
   }

   /* 两条解码命令：一条 ERROR 即 ERROR（合并规则）。 */
   {
      uint32_t value32 = 0;

      cmd_reset();
      record_begin_query(pool1, 0, 0);
      record_decode(VK_NULL_HANDLE, 0);
      record_decode(VK_NULL_HANDLE, 0);
      record_end_query(pool1, 0, 0);

      CHECK(run_cmd() == 0, "running a query with two decodes fails");
      CHECK(read_status(pool1, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                        &value32, sizeof(value32)) == VK_SUCCESS,
            "reading a query over two decodes fails");
      CHECK((int32_t)value32 == (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR,
            "the status over two decodes is 0x%x, want -1", value32);
   }

   /* 不在 BEGIN/END 之间的解码记录带内联查询：执行完这条命令即写。 */
   {
      uint32_t value32 = 0;

      cmd_reset();
      record_decode(pool1024, 3);
      CHECK(run_cmd() == 0, "running an inline query fails");
      CHECK(read_status(pool1024, 3, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                        &value32, sizeof(value32)) == VK_SUCCESS,
            "reading query 3 written by an inline query fails");
      CHECK((int32_t)value32 == (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR,
            "query 3 is 0x%x, want -1", value32);

      /* 1024 条一池的最后一条同样可写 */
      cmd_reset();
      record_decode(pool1024, 1023);
      CHECK(run_cmd() == 0, "running the last inline query fails");
      value32 = 0;
      CHECK(read_status(pool1024, 1023, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                        &value32, sizeof(value32)) == VK_SUCCESS,
            "reading query 1023 fails");
      CHECK((int32_t)value32 == (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR,
            "query 1023 is 0x%x, want -1", value32);

      /* 越界的一条被按架构的写入入口拒绝（回 -1，原因已写）；有效的一条直接写
       * COMPLETE 之后可读（工作线程走的是同一个入口）。 */
      CHECK(panvk_per_arch(query_video_store)(
               pool1024, 1024, (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR) == -1,
            "writing query 1024 of a 1024-query pool is not refused");
      CHECK(panvk_per_arch(query_video_store)(
               pool1024, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR) == 0,
            "writing query 0 is refused");
      value32 = 0;
      CHECK(read_status(pool1024, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                        &value32, sizeof(value32)) == VK_SUCCESS &&
               value32 == (uint32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
            "query 0 written directly is 0x%x, want COMPLETE", value32);
   }

   pool_destroy(pool1);
   pool_destroy(pool1024);
}

/* ------------------------------------------------------------------ */
/* 用例 2：复位（主机与视频队列上的 RESET_QUERY）                      */
/* ------------------------------------------------------------------ */

static void
test_reset(void)
{
   env_init();

   VkQueryPool pool = pool_new(VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR, 2);

   if (pool == VK_NULL_HANDLE)
      return;

   /* 写两条：0 是 COMPLETE（没有解码），1 是 ERROR（一条解码） */
   cmd_reset();
   record_begin_query(pool, 0, 0);
   record_end_query(pool, 0, 0);
   record_begin_query(pool, 1, 1);
   record_decode(VK_NULL_HANDLE, 0);
   record_end_query(pool, 1, 1);
   CHECK(run_cmd() == 0, "running the two queries fails");

   {
      uint32_t value32 = 0;

      CHECK(read_status(pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                        &value32, sizeof(value32)) == VK_SUCCESS &&
               value32 == (uint32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
            "query 0 before the reset is 0x%x, want COMPLETE", value32);
   }

   /* 视频队列上的 RESET_QUERY 清可用标志；报告不动，但不可用的查询不读报告 */
   cmd_reset();
   record_reset_query(pool, 0, 2);
   CHECK(run_cmd() == 0, "running vkCmdResetQueryPool fails");

   {
      uint32_t value32 = 0x5a5a5a5a;
      VkResult result = read_status(pool, 0,
                                    VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                                    &value32, sizeof(value32));

      CHECK(result == VK_NOT_READY, "after the video reset the query returns "
            "%d, want VK_NOT_READY", (int)result);
      CHECK(value32 == 0, "the unavailable query writes 0x%x, want NOT_READY "
            "(0)", value32);

      value32 = 0x5a5a5a5a;
      CHECK(read_status(pool, 0,
                        VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
                           VK_QUERY_RESULT_PARTIAL_BIT,
                        &value32, sizeof(value32)) == VK_SUCCESS,
            "reading the reset query with PARTIAL fails");
      CHECK(value32 == 0, "the reset query reads 0x%x, want 0", value32);
   }

   /* 主机复位走驱动现有的 vkResetQueryPool */
   cmd_reset();
   record_begin_query(pool, 0, 0);
   record_end_query(pool, 0, 0);
   CHECK(run_cmd() == 0, "running the query again fails");

   panvk_per_arch(ResetQueryPool)(device_handle(), pool, 0, 2);

   {
      uint32_t value32 = 0x5a5a5a5a;
      VkResult result = read_status(pool, 0,
                                    VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                                    &value32, sizeof(value32));

      CHECK(result == VK_NOT_READY,
            "after the host reset the query returns %d, want VK_NOT_READY",
            (int)result);
   }

   pool_destroy(pool);
}

/* ------------------------------------------------------------------ */
/* 用例 3：不是结果状态查询的池子在视频队列上的结果                    */
/* ------------------------------------------------------------------ */

static void
test_other_query_type(void)
{
   env_init();

   /* 遮挡查询在视频队列上没有可执行的操作：BEGIN/END 之后结果不写（执行一侧按池子
    * 的类型拒绝并写一行原因） */
   VkQueryPool pool = pool_new(VK_QUERY_TYPE_OCCLUSION, 1);

   if (pool == VK_NULL_HANDLE)
      return;

   cmd_reset();
   record_begin_query(pool, 0, 0);
   record_decode(VK_NULL_HANDLE, 0);
   record_end_query(pool, 0, 0);
   CHECK(run_cmd() == 0, "running a begin/end pair on an occlusion pool fails");

   {
      /* 遮挡查询的结果与可用位各占一个字：可用位在 1 号槽 */
      uint32_t pair32[2] = { 0x5a5a5a5a, 0x5a5a5a5a };
      VkResult result = read_status(pool, 0,
                                    VK_QUERY_RESULT_WITH_AVAILABILITY_BIT,
                                    pair32, sizeof(pair32));

      CHECK(result == VK_NOT_READY, "the occlusion pool returns %d, want "
            "VK_NOT_READY", (int)result);
      CHECK(pair32[0] == 0x5a5a5a5a, "the occlusion pool result is 0x%x, want "
            "untouched", pair32[0]);
      CHECK(pair32[1] == 0, "the occlusion pool availability is 0x%x, want 0",
            pair32[1]);
   }

   /* 同一入口直接写也拒绝这种类型（回 -1，原因已写） */
   CHECK(panvk_per_arch(query_video_store)(
            pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR) == -1,
         "writing a result status into an occlusion pool is not refused");

   pool_destroy(pool);
}

/* ------------------------------------------------------------------ */
/* 用例 4：BEGIN 与 END 不成对                                          */
/* ------------------------------------------------------------------ */

static void
test_unpaired_queries(void)
{
   env_init();

   VkQueryPool pool = pool_new(VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR, 2);

   if (pool == VK_NULL_HANDLE)
      return;

   /* 只有 END_QUERY：不写结果 */
   cmd_reset();
   record_end_query(pool, 0, 0);
   CHECK(run_cmd() == 0, "running an end without a begin fails");
   {
      uint32_t value32 = 0x5a5a5a5a;
      VkResult result = read_status(pool, 0,
                                    VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                                    &value32, sizeof(value32));

      CHECK(result == VK_NOT_READY, "the unmatched end returns %d",
            (int)result);
   }

   /* 只有 BEGIN_QUERY：命令缓冲结束时仍进行中，不写结果 */
   cmd_reset();
   record_begin_query(pool, 1, 1);
   CHECK(run_cmd() == 0, "running a begin without an end fails");
   {
      uint32_t value32 = 0x5a5a5a5a;
      VkResult result = read_status(pool, 1,
                                    VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                                    &value32, sizeof(value32));

      CHECK(result == VK_NOT_READY, "the open begin returns %d", (int)result);
   }

   pool_destroy(pool);
}

/* ------------------------------------------------------------------ */
/* 用例 5：事件                                                        */
/* ------------------------------------------------------------------ */

static VkEvent
event_new(void)
{
   const VkEventCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO,
   };
   VkEvent event = VK_NULL_HANDLE;

   const VkResult result =
      panvk_per_arch(CreateEvent)(device_handle(), &info, NULL, &event);

   CHECK(result == VK_SUCCESS, "CreateEvent returns %d", (int)result);
   return event;
}

/* WAIT_EVENTS 的等待线程：运行这一段的任务。 */
static int
run_cmd_thread(void *data)
{
   (void)data;

   return run_cmd();
}

static void
test_events(void)
{
   env_init();

   VkEvent e1 = event_new();
   VkEvent e2 = event_new();

   if (e1 == VK_NULL_HANDLE || e2 == VK_NULL_HANDLE)
      return;

   /* SET_EVENT／RESET_EVENT 由工作线程按 CPU 侧的同一写法写 */
   cmd_reset();
   record_set_event(e1);
   record_reset_event(e2);
   CHECK(run_cmd() == 0, "running set/reset event fails");
   CHECK(panvk_per_arch(GetEventStatus)(device_handle(), e1) == VK_EVENT_SET,
         "the set event reads back as reset");
   CHECK(panvk_per_arch(GetEventStatus)(device_handle(), e2) == VK_EVENT_RESET,
         "the reset event reads back as set");

   /* WAIT_EVENTS：另一线程在等待开始之后置位，工作线程的轮询看到它 */
   cmd_reset();
   record_wait_events(1, &e2);

   {
      thrd_t thread;
      int result = 1;

      CHECK(thrd_create(&thread, run_cmd_thread, NULL) == thrd_success,
            "starting the waiting thread fails");

      /* 事件还没置位时工作线程在轮询：睡 2 毫秒再置位（轮询间隔 1 毫秒） */
      os_time_sleep(2000);
      panvk_per_arch(SetEvent)(device_handle(), e2);

      thrd_join(thread, &result);
      CHECK(result == 0, "the event wait returns %d, want 0", result);
      CHECK(panvk_per_arch(GetEventStatus)(device_handle(), e2) == VK_EVENT_SET,
            "the event set by the other thread is not set");
   }

   panvk_per_arch(DestroyEvent)(device_handle(), e1, NULL);
   panvk_per_arch(DestroyEvent)(device_handle(), e2, NULL);
}

/* WAIT_EVENTS 在设备丢失时退出（事件一直不置位）。放在最后：设备丢失之后这个
 * 环境不再用。 */
static void
test_wait_events_device_lost(void)
{
   env_init();

   VkEvent e = event_new();

   if (e == VK_NULL_HANDLE)
      return;

   cmd_reset();
   record_wait_events(1, &e);

   vk_device_set_lost(&offline->dev.vk, "test: the device is lost");

   {
      const int result = run_cmd();

      CHECK(result == -ENODEV, "the event wait on a lost device returns %d, "
            "want -ENODEV", result);
   }

   panvk_per_arch(DestroyEvent)(device_handle(), e, NULL);
}

/* ------------------------------------------------------------------ */
/* 用例 6：9 条以上查询的命令流复位（reset_queries_batch 的偏移）     */
/* ------------------------------------------------------------------ */

static void
test_cmd_reset_large_query_count(void)
{
   static const uint32_t counts[] = {13u, 30u};
   static const VkQueryType types[] = {
      VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR,
      VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR,
   };

   env_init();

   for (unsigned t = 0; t < ARRAY_SIZE(types); t++) {
      for (unsigned c = 0; c < ARRAY_SIZE(counts); c++) {
         const uint32_t count = counts[c];
         VkQueryPool vkpool = types[t] == VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR
                                 ? pool_new(types[t], count)
                                 : pool_new_encode_feedback(count);

         if (vkpool == VK_NULL_HANDLE)
            continue;

         struct panvk_query_pool *pool = panvk_query_pool_from_handle(vkpool);
         struct query_reset_fake *f = query_reset_fake_create();

         query_pool_dirty(pool, 0xA5u);
         CHECK(f != NULL, "no host memory for the query reset stream");
         if (f != NULL) {
            panvk_per_arch(CmdResetQueryPool)(panvk_cmd_buffer_to_handle(f->c),
                                               vkpool, 0, count);
            if (query_reset_eval(f, pool)) {
               const uint32_t report_bytes = count * pool->query_stride;
               const uint32_t avail_bytes =
                  count * (uint32_t)sizeof(struct panvk_query_available_obj);
               const uint8_t *reports = panvk_priv_mem_host_addr(pool->mem);
               const uint8_t *available =
                  panvk_priv_mem_host_addr(pool->available_mem);

               /* 整个池都清回 0（不只是前 8 条）。 */
               CHECK(query_bytes_are(reports, report_bytes, 0),
                     "type %u count %u: the reset reports are not all zero",
                     (unsigned)types[t], count);
               CHECK(query_bytes_are(available, avail_bytes, 0),
                     "type %u count %u: the reset availabilities are not all "
                     "zero", (unsigned)types[t], count);

               /* 第 9..N 条（下标 8..count-1）逐槽核对：漏乘 regs_per_query
                * 时这一段完全没被清。 */
               CHECK(query_bytes_are(reports + 8u * pool->query_stride,
                                     (count - 8u) * pool->query_stride, 0),
                     "type %u count %u: report slots 9..%u are not zero",
                     (unsigned)types[t], count, count);
               CHECK(query_bytes_are(available +
                                        8u * sizeof(struct panvk_query_available_obj),
                                     avail_bytes -
                                        8u * (uint32_t)sizeof(struct panvk_query_available_obj),
                                     0),
                     "type %u count %u: availability slots 9..%u are not zero",
                     (unsigned)types[t], count, count);

               if (types[t] == VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR) {
                  CHECK(pool->status_mem.bo != 0 &&
                           query_bytes_are(
                              panvk_priv_mem_host_addr(pool->status_mem),
                              count * (uint32_t)sizeof(struct panvk_query_report),
                              0),
                        "count %u: encode feedback status_mem is not zero "
                        "after the command reset", count);
               }
            }

            query_reset_fake_destroy(f);
         }

         pool_destroy(vkpool);
      }
   }
}

/* ------------------------------------------------------------------ */
/* 用例 6b：结果状态查询的 3D 拷贝（vkCmdCopyQueryPoolResults）       */
/* ------------------------------------------------------------------ */

#define QUERY_COPY_DST_ADDR 0x50000000ull

static bool
query_copy_eval(struct query_reset_fake *f, struct panvk_query_pool *pool,
                uint8_t *dst, uint32_t dst_size)
{
   struct cs_builder *b = &f->c->state.cs[PANVK_SUBQUEUE_FRAGMENT].builder;
   struct panvk_cs_eval eval;

   cs_end(b);

   panvk_cs_eval_init(&eval);
   CHECK(panvk_cs_eval_add_mem(&eval, panvk_priv_mem_dev_addr(pool->mem),
                               panvk_priv_mem_host_addr(pool->mem),
                               pool->vk.query_count * pool->query_stride),
         "register query report memory");
   CHECK(panvk_cs_eval_add_mem(&eval,
                               panvk_priv_mem_dev_addr(pool->available_mem),
                               panvk_priv_mem_host_addr(pool->available_mem),
                               pool->vk.query_count *
                                  sizeof(struct panvk_query_available_obj)),
         "register query availability memory");
   CHECK(panvk_cs_eval_add_mem(&eval, QUERY_COPY_DST_ADDR, dst, dst_size),
         "register copy destination memory");

   if (!panvk_cs_eval_run(&eval, f->code[PANVK_SUBQUEUE_FRAGMENT],
                          b->root_chunk.size)) {
      CHECK(false, "query copy stream failed: %s",
            eval.error ? eval.error : "unknown");
      return false;
   }

   return true;
}

static void
test_copy_result_status_only_status_word(void)
{
   env_init();

   for (unsigned bits64 = 0; bits64 < 2; bits64++) {
      const uint32_t word = bits64 ? 8u : 4u;
      const uint64_t stride = 2u * word;
      VkQueryPool vkpool = pool_new(VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR, 2);

      if (vkpool == VK_NULL_HANDLE)
         continue;

      struct panvk_query_pool *pool = panvk_query_pool_from_handle(vkpool);
      struct panvk_query_report *reports =
         panvk_priv_mem_host_addr(pool->mem);
      struct panvk_query_available_obj *avail =
         panvk_priv_mem_host_addr(pool->available_mem);
      struct panvk_buffer buf;
      uint8_t dst[64];
      struct query_reset_fake *f = query_reset_fake_create();

      memset(reports, 0, 2u * sizeof(*reports));
      memset(avail, 0, 2u * sizeof(*avail));
      /* 查询 0 未就绪，但报告里留着旧的 ERROR（-1）：拷贝必须写 NOT_READY（0），
       * 既不能照搬旧报告，也不能放 0xff 不理。查询 1 已就绪：写 COMPLETE（1）。 */
      reports[0].value = UINT64_MAX;
      reports[1].value = VK_QUERY_RESULT_STATUS_COMPLETE_KHR;
      avail[1].sync_obj.seqno = 1;

      memset(&buf, 0, sizeof(buf));
      buf.vk.base.type = VK_OBJECT_TYPE_BUFFER;
      buf.vk.device_address = QUERY_COPY_DST_ADDR;
      buf.vk.size = sizeof(dst);
      memset(dst, 0xff, sizeof(dst));

      CHECK(f != NULL, "no host memory for the query copy stream");
      if (f != NULL) {
         panvk_per_arch(CmdCopyQueryPoolResults)(
            panvk_cmd_buffer_to_handle(f->c), vkpool, 0, 2,
            panvk_buffer_to_handle(&buf), 0, stride,
            VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
               (bits64 ? VK_QUERY_RESULT_64_BIT : 0));
         if (query_copy_eval(f, pool, dst, sizeof(dst))) {
            if (bits64) {
               uint64_t w0 = 0, w1 = 0;

               memcpy(&w0, dst + 0, 8);
               memcpy(&w1, dst + stride, 8);
               CHECK(w0 == 0,
                     "copy result-status 64-bit unavailable: 0x%" PRIx64
                     ", want NOT_READY (0)", w0);
               CHECK(w1 == VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
                     "copy result-status 64-bit available: 0x%" PRIx64
                     ", want COMPLETE (1)", w1);
            } else {
               uint32_t w0 = 0, w1 = 0;

               memcpy(&w0, dst + 0, 4);
               memcpy(&w1, dst + stride, 4);
               CHECK(w0 == 0,
                     "copy result-status 32-bit unavailable: 0x%x, want "
                     "NOT_READY (0)", w0);
               CHECK(w1 == VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
                     "copy result-status 32-bit available: 0x%x, want "
                     "COMPLETE (1)", w1);
            }
            CHECK(query_bytes_are(dst + word, stride - word, 0xff) &&
                     query_bytes_are(dst + stride + word, stride - word, 0xff),
                  "copy result-status %u-bit wrote past the status word",
                  bits64 ? 64u : 32u);
         }
         query_reset_fake_destroy(f);
      }

      pool_destroy(vkpool);
   }
}

/* ------------------------------------------------------------------ */
/* 用例 7：主机复位清结果状态查询的 pool->mem 与编码反馈的 status_mem */
/* ------------------------------------------------------------------ */

static void
test_host_reset_clears_pool_mem(void)
{
   env_init();

   {
      VkQueryPool pool = pool_new(VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR, 3);

      if (pool != VK_NULL_HANDLE) {
         struct panvk_query_pool *p = panvk_query_pool_from_handle(pool);
         const uint32_t report_bytes = p->vk.query_count * p->query_stride;

         query_pool_dirty(p, 0xA5u);
         panvk_per_arch(ResetQueryPool)(device_handle(), pool, 0,
                                        p->vk.query_count);
         CHECK(query_bytes_are(panvk_priv_mem_host_addr(p->mem), report_bytes,
                               0),
               "host reset left RESULT_STATUS_ONLY pool->mem dirty");
         CHECK(query_bytes_are(panvk_priv_mem_host_addr(p->available_mem),
                               p->vk.query_count *
                                  (uint32_t)sizeof(struct panvk_query_available_obj),
                               0),
               "host reset left RESULT_STATUS_ONLY available_mem dirty");
         pool_destroy(pool);
      }
   }

   {
      VkQueryPool pool = pool_new_encode_feedback(3);

      if (pool != VK_NULL_HANDLE) {
         struct panvk_query_pool *p = panvk_query_pool_from_handle(pool);

         query_pool_dirty(p, 0x5Au);
         panvk_per_arch(ResetQueryPool)(device_handle(), pool, 0,
                                        p->vk.query_count);
         CHECK(p->status_mem.bo != 0 &&
                  query_bytes_are(panvk_priv_mem_host_addr(p->status_mem),
                                  p->vk.query_count *
                                     (uint32_t)sizeof(struct panvk_query_report),
                                  0),
               "host reset left VIDEO_ENCODE_FEEDBACK status_mem dirty");
         CHECK(query_bytes_are(panvk_priv_mem_host_addr(p->available_mem),
                               p->vk.query_count *
                                  (uint32_t)sizeof(struct panvk_query_available_obj),
                               0),
               "host reset left VIDEO_ENCODE_FEEDBACK available_mem dirty");
         pool_destroy(pool);
      }
   }
}

/* ------------------------------------------------------------------ */

int
main(void)
{
   offline = calloc(1, sizeof(*offline));

   if (offline == NULL) {
      printf("FAIL: cannot allocate the offline device\n");
      return 1;
   }

   glsl_type_singleton_init_or_ref();

   test_create_and_read();
   test_reset();
   test_other_query_type();
   test_unpaired_queries();
   test_events();
   test_cmd_reset_large_query_count();
   test_copy_result_status_only_status_word();
   test_host_reset_clears_pool_mem();
   test_wait_events_device_lost();

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_video_query: all checks passed\n");
   else
      printf("panvk_video_query: %d check(s) failed\n", failures);

   return failures ? 1 : 0;
}
