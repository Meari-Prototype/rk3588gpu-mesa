/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 编码反馈查询与编码一侧结果状态查询的单测。
 *
 * 覆盖三处：
 *   1. panvk_vX_query_pool.c：VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR 的池子建立
 *      （encodeFeedbackFlags 0x1、0x2、0x3、0x7 与含不支持位的 0x8；queryCount 1
 *      与 1024）、主机读取的结果个数与字节数（脚本第 7 节的十二种组合：flags 0x3、
 *      0x7、0x2 各配 WITH_STATUS 有/无与 32/64 位）、COMPLETE、ERROR 与
 *      INSUFFICIENT_BITSTREAM_BUFFER_RANGE 的 32/64 位表示、不可用与 PARTIAL、
 *      主机复位与视频队列 RESET_QUERY 之后不可用；两条查询按 stride 定位（vkvenc
 *      与 FFmpeg 的两种读法）。
 *   2. panvk_video_queue.c 的编码分支：工作线程按记录解释 BEGIN_QUERY 与 END_QUERY
 *      之间 0 条与 1 条编码命令，以及编码记录的内联查询（记录标为不合格，因此结局
 *      是 ERROR、反馈三项为 0：这一路核的是接线，不是编码库）。
 *   3. 反馈值的取值：开发板实测的一帧（判定 1、完成位 1、233 字节、QP 和 2970，反馈
 *      因此是偏移 0、233 字节、无覆盖），以及覆盖位的布尔化、状态不是 COMPLETE 时
 *      三项写 0。
 *
 * 设备用离线设备。查询池的显存池换成假的 BO 池（一块 1 MiB 的常驻映射，报告与状态
 * 在 WB 映射里、可用标志在非缓存映射里），因此分配、写报告后的 flush、读回的失效都
 * 走 panvk_priv_mem 的原样路径，不另写一份。执行一侧只看队列对象里的设备与内核设备
 * 的 GPU 号（按架构分派查询池写入），命令缓冲的记录由本文件直接建（生产路径的记录
 * 分配要命令池，执行一侧只按链表读）。
 *
 * 参考取值：VkQueryResultStatusKHR 的 COMPLETE 是 1、ERROR 是 -1、
 * INSUFFICIENT_BITSTREAM_BUFFER_RANGE 是 -1000299000；VkQueryPoolVideoEncodeFeedback
 * CreateInfoKHR 与反馈值的次序见 chapters/queries.adoc 的"Video Encode Feedback
 * Queries"一节。只输出文本，不建窗口。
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
#include "util/u_atomic.h"

#include "vk_command_buffer.h"
#include "vk_device.h"
#include "vk_object.h"

#include "kmod/pan_kmod.h"

#include "panvk_buffer.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_mempool.h"
#include "panvk_offline.h"
#include "panvk_query_copy.h"
#include "panvk_query_pool.h"
#include "panvk_video.h"
#include "panvk_video_cmd.h"
#include "panvk_video_queue.h"

#include "panvk_cs_eval.h"

#ifndef PAN_ARCH
#error "PAN_ARCH must be defined"
#endif

/* 假 BO 池的一块：够放 queryCount 1024、flags 0x7（三个报告）的池子的两个分配
 * （报告 24 KiB 与状态 8 KiB 从同一块 rw 池里切，可用标志 8 KiB 从 nc 池里切）。 */
#define FAKE_BO_SIZE (1024u * 1024u)

/* 读取时比对的哨兵字节：驱动只写它该写的那些字节。 */
#define SENTINEL 0xa5u

/* 用例 16 在应用缓冲前后各留的哨兵字节数：驱动写出结果之外的一个字节就会踩到它。 */
#define SENTINEL_GUARD 16u

/* 开发板实测的一帧（判定 1、完成位 1、233 字节、QP 和 2970）。反馈三项因此是偏移 0、
 * 233 字节、无覆盖。 */
#define BOARD_FRAME_BYTES 233u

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

   return 0;
}

static const struct pan_kmod_ops fake_kmod_ops = {
   .bo_free = fake_bo_free,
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
   memset(bytes, 0, FAKE_BO_SIZE);
}

static void
fake_priv_bo_init(struct panvk_priv_bo *priv, struct pan_kmod_bo *bo,
                  uint8_t *bytes, uint64_t dev_addr)
{
   memset(priv, 0, sizeof(*priv));
   priv->refcnt = 1;
   priv->dev = &offline->dev;
   priv->bo = bo;
   priv->addr.host = bytes;
   priv->addr.dev = dev_addr;
   list_inithead(&priv->node);
}

/* 离线设备 + 假显存池 + 假视频对象 + 假队列。查询池的三次分配（报告与状态在 rw
 * 池、可用标志在 rw_nc 池）都从预置的一块 BO 里切，切法与驱动自己的池相同。 */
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

   /* 池子的 BO 与主机映射走 WB 与非缓存两种，池按这两项决定写后 flush 与读前
    * 失效；物理设备上报的可用 BO 标志要含这两项，池才保留它们。 */
   offline->kmod_dev.props.supported_bo_flags =
      PAN_KMOD_BO_FLAG_WB_MMAP | PAN_KMOD_BO_FLAG_GPU_UNCACHED;
   offline->kmod_dev.ops = &fake_kmod_ops;
   offline->dev.kmod.dev = &offline->kmod_dev;
   offline->dev.kmod.vm = &fake_vm;

   fake_bo_init(&fake_bo_rw, fake_rw_bytes, PAN_KMOD_BO_FLAG_WB_MMAP);
   fake_bo_init(&fake_bo_nc, fake_nc_bytes, PAN_KMOD_BO_FLAG_GPU_UNCACHED);
   fake_priv_bo_init(&fake_priv_rw, &fake_bo_rw, fake_rw_bytes, 0x10000000ull);
   fake_priv_bo_init(&fake_priv_nc, &fake_bo_nc, fake_nc_bytes, 0x20000000ull);

   panvk_bo_pool_init(&fake_pool_rw);
   panvk_bo_pool_init(&fake_pool_nc);
   list_addtail(&fake_priv_rw.node, &fake_pool_rw.free_bos);
   list_addtail(&fake_priv_nc.node, &fake_pool_nc.free_bos);

   {
      const struct panvk_pool_properties rw_props = {
         .create_flags = PAN_KMOD_BO_FLAG_WB_MMAP,
         .slab_size = FAKE_BO_SIZE,
         .label = "test encode query rw memory",
         .owns_bos = false,
         .needs_locking = true,
         .prealloc = false,
      };
      const struct panvk_pool_properties nc_props = {
         .create_flags = PAN_KMOD_BO_FLAG_GPU_UNCACHED,
         .slab_size = FAKE_BO_SIZE,
         .label = "test encode query uncached memory",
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
}

/* ------------------------------------------------------------------ */
/* 查询池                                                              */
/* ------------------------------------------------------------------ */

/* 视频查询池的 pNext 上必须带 VkVideoProfileInfoKHR（VUID-VkQueryPoolCreateInfo-
 * queryType-07133）。编码反馈查询是 H.264 编码用途，取 Main 档的 4:2:0、8 位。 */
static VkVideoProfileInfoKHR
profile_info(VkStructureType s_type, const void *p_next)
{
   return (VkVideoProfileInfoKHR){
      .sType = s_type,
      .pNext = p_next,
      .videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H264_BIT_KHR,
      .chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR,
      .lumaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
      .chromaBitDepth = VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR,
   };
}

/* 一个编码反馈查询池：pNext 上带 VkVideoProfileInfoKHR 与
 * VkQueryPoolVideoEncodeFeedbackCreateInfoKHR。 */
static VkQueryPool
pool_new_encode(VkVideoEncodeFeedbackFlagsKHR flags, uint32_t query_count)
{
   VkQueryPoolVideoEncodeFeedbackCreateInfoKHR feedback = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_VIDEO_ENCODE_FEEDBACK_CREATE_INFO_KHR,
      .pNext = NULL,
      .encodeFeedbackFlags = flags,
   };
   const VkVideoProfileInfoKHR profile =
      profile_info(VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, &feedback);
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
         "CreateQueryPool(encode feedback 0x%x, count %u) returns %d",
         (unsigned)flags, query_count, (int)result);

   return pool;
}

/* 一个编码反馈查询池，但 pNext 上没有 VkQueryPoolVideoEncodeFeedbackCreateInfoKHR
 * （应用违反 VUID-VkQueryPoolCreateInfo-queryType-07906）：池子照建，一个反馈位
 * 都没有，只能读状态与可用位。profile 仍在，另一条 VUID 07133 不违背。 */
static VkQueryPool
pool_new_encode_no_info(uint32_t query_count)
{
   const VkVideoProfileInfoKHR profile =
      profile_info(VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR, NULL);
   const VkQueryPoolCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .pNext = &profile,
      .queryType = VK_QUERY_TYPE_VIDEO_ENCODE_FEEDBACK_KHR,
      .queryCount = query_count,
   };
   VkQueryPool pool = VK_NULL_HANDLE;

   CHECK(panvk_per_arch(CreateQueryPool)(device_handle(), &info, NULL, &pool) ==
            VK_SUCCESS,
         "a pool without the feedback create info (count %u) is not created",
         query_count);

   return pool;
}

/* 一个结果状态查询池（解码与编码都会用到这一种）。 */
static VkQueryPool
pool_new_status(uint32_t query_count)
{
   const VkQueryPoolCreateInfo info = {
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_RESULT_STATUS_ONLY_KHR,
      .queryCount = query_count,
   };
   VkQueryPool pool = VK_NULL_HANDLE;

   const VkResult result =
      panvk_per_arch(CreateQueryPool)(device_handle(), &info, NULL, &pool);

   CHECK(result == VK_SUCCESS, "CreateQueryPool(status, count %u) returns %d",
         query_count, (int)result);

   return pool;
}

static void
pool_destroy(VkQueryPool pool)
{
   panvk_per_arch(DestroyQueryPool)(device_handle(), pool, NULL);
}

/* 写一条编码反馈查询：反馈三项取自记录的换算块头，本测直接给这三项（与工作线程
 * 走同一个按架构的入口）。 */
static void
store_encode(VkQueryPool pool, uint32_t query, int32_t status, uint32_t offset,
             uint32_t bytes, uint32_t overrides)
{
   CHECK(panvk_per_arch(query_video_store_encode)(pool, query, status, offset,
                                                  bytes, overrides) == 0,
         "writing query %u (status %d) is refused", query, (int)status);
}

/* 读一条查询：dataSize 给得比结果大，剩下的字节要留着哨兵值，据此核对驱动写的
 * 结果个数与字节数。返回值写进 values[]（按 32 位字），回 VkResult。 */
static VkResult
read_query(VkQueryPool pool, uint32_t query, VkQueryResultFlags flags,
           uint32_t *values, uint32_t value_slots)
{
   uint8_t buf[64];
   uint32_t i;

   memset(buf, SENTINEL, sizeof(buf));

   const VkResult result = panvk_per_arch(GetQueryPoolResults)(
      device_handle(), pool, query, 1, sizeof(buf), buf, 0, flags);

   for (i = 0; i < value_slots && (i + 1) * 4u <= sizeof(buf); i++)
      memcpy(&values[i], buf + i * 4u, 4);

   return result;
}

/* 读回之后核对：结果占 bytes 字节，其后的字节仍是哨兵值。 */
static void
check_tail_untouched(VkQueryPool pool, uint32_t query, VkQueryResultFlags flags,
                     uint32_t bytes, const char *what)
{
   uint8_t buf[64];

   memset(buf, SENTINEL, sizeof(buf));
   (void)panvk_per_arch(GetQueryPoolResults)(device_handle(), pool, query, 1,
                                             sizeof(buf), buf, 0, flags);

   for (uint32_t i = bytes; i < sizeof(buf); i++) {
      if (buf[i] != SENTINEL) {
         CHECK(false, "%s: byte %u is 0x%x, want the sentinel 0x%x (%u bytes "
               "expected)", what, i, buf[i], SENTINEL, bytes);
         return;
      }
   }
}

/* ------------------------------------------------------------------ */
/* 3D 队列上的结果拷贝（真命令流 + 主机求值器）                        */
/* ------------------------------------------------------------------ */

/* 拷贝的目标缓冲（假的 VkBuffer）：设备地址与主机字节由本测给，页表不参与。地址
 * 与假 BO 的两段（0x10000000 / 0x20000000）不重叠。 */
#define COPY_DST_ADDR 0x30000000ull
#define COPY_DST_SIZE 4096u
static uint8_t copy_dst_bytes[COPY_DST_SIZE];
static struct panvk_buffer copy_dst_buffer;

/* 拷贝用的假命令缓冲：只给片元子队列一个 4096 字的根块（编码反馈查询与结果状态
 * 查询的复制都发在这条流上，见 panvk_subqueue_for_query_type）。 */
#define COPY_CS_WORDS 4096u
static uint64_t copy_cs[COPY_CS_WORDS];
static struct panvk_cmd_buffer copy_cmd;

static struct cs_builder *
copy_builder(void)
{
   return panvk_get_cs_builder(&copy_cmd, PANVK_SUBQUEUE_FRAGMENT);
}

/* 建一个空的命令缓冲：片元子队列的构建器预置一块根块（与生产路径的
 * init_cs_builders 同一份寄存器文件大小）。 */
static void
copy_cmd_init(void)
{
   const struct cs_builder_conf conf = {
      .nr_registers = 96,
      .nr_kernel_registers = 4,
   };
   const struct cs_buffer root = {
      .cpu = copy_cs,
      .gpu = 0x0,
      .capacity = COPY_CS_WORDS,
   };

   memset(&copy_cmd, 0, sizeof(copy_cmd));
   memset(copy_cs, 0, sizeof(copy_cs));
   copy_cmd.vk.base.type = VK_OBJECT_TYPE_COMMAND_BUFFER;
   cs_builder_init(copy_builder(), &conf, root);
}

/* 收尾并回条数。 */
static unsigned
copy_cmd_end(void)
{
   struct cs_builder *b = copy_builder();
   const bool valid = cs_is_valid(b);

   cs_end(b);
   const unsigned count = valid ? b->root_chunk.size : 0;

   cs_builder_fini(b);
   return count;
}

/* 通过驱动的入口（panvk_per_arch(CmdCopyQueryPoolResults)）录一段结果拷贝，再用
 * 主机求值器（panvk_cs_eval.h）执行录下的命令流。目标缓冲先填哨兵。返回 true 表示
 * 录下并执行完了。 */
static bool
copy_run(VkQueryPool pool, uint32_t first, uint32_t count,
         VkDeviceSize dst_offset, VkDeviceSize stride, VkQueryResultFlags flags,
         const char *name)
{
   struct panvk_query_pool *p = panvk_query_pool_from_handle(pool);
   struct panvk_cs_eval eval;
   unsigned instr_count;

   memset(copy_dst_bytes, SENTINEL, sizeof(copy_dst_bytes));
   memset(&copy_dst_buffer, 0, sizeof(copy_dst_buffer));
   copy_dst_buffer.vk.base.type = VK_OBJECT_TYPE_BUFFER;
   copy_dst_buffer.vk.size = COPY_DST_SIZE;
   copy_dst_buffer.vk.device_address = COPY_DST_ADDR;

   copy_cmd_init();
   panvk_per_arch(CmdCopyQueryPoolResults)(
      panvk_cmd_buffer_to_handle(&copy_cmd), pool, first, count,
      panvk_buffer_to_handle(&copy_dst_buffer), dst_offset, stride, flags);
   instr_count = copy_cmd_end();

   CHECK(instr_count != 0, "%s: the copy recorded no instruction", name);
   if (instr_count == 0)
      return false;

   panvk_cs_eval_init(&eval);
   if (!panvk_cs_eval_add_mem(&eval, COPY_DST_ADDR, copy_dst_bytes,
                              COPY_DST_SIZE) ||
       !panvk_cs_eval_add_mem(&eval, panvk_priv_mem_dev_addr(p->mem),
                              panvk_priv_mem_host_addr(p->mem),
                              (uint32_t)(p->query_stride * p->vk.query_count)) ||
       !panvk_cs_eval_add_mem(
          &eval, panvk_priv_mem_dev_addr(p->available_mem),
          panvk_priv_mem_host_addr(p->available_mem),
          (uint32_t)(sizeof(struct panvk_query_available_obj) *
                     p->vk.query_count)) ||
       !panvk_cs_eval_add_mem(&eval, panvk_priv_mem_dev_addr(p->status_mem),
                              panvk_priv_mem_host_addr(p->status_mem),
                              (uint32_t)(sizeof(struct panvk_query_report) *
                                         p->vk.query_count))) {
      CHECK(false, "%s: registering the test memory failed: %s", name,
            eval.error == NULL ? "(no reason)" : eval.error);
      return false;
   }

   if (!panvk_cs_eval_run(&eval, copy_cs, instr_count)) {
      CHECK(false, "%s: the evaluator stopped: %s", name,
            eval.error == NULL ? "(no reason)" : eval.error);
      return false;
   }

   return true;
}

/* 目标缓冲的第 i 个 32 位字 / 64 位字。 */
static uint32_t
copy_dst_u32(uint32_t index)
{
   uint32_t value;

   memcpy(&value, copy_dst_bytes + index * 4u, sizeof(value));
   return value;
}

static uint64_t
copy_dst_u64(uint32_t index)
{
   uint64_t value;

   memcpy(&value, copy_dst_bytes + index * 8u, sizeof(value));
   return value;
}

/* 从 byte 起的目标缓冲都还是哨兵。 */
static void
copy_dst_check_tail(uint32_t byte, const char *what)
{
   for (uint32_t i = byte; i < COPY_DST_SIZE; i++) {
      if (copy_dst_bytes[i] != SENTINEL) {
         CHECK(false, "%s: byte %u is 0x%x, want the sentinel 0x%x", what, i,
               copy_dst_bytes[i], SENTINEL);
         return;
      }
   }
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

/* 一条编码记录。本测不建会话：记录标为不合格（执行一侧不碰会话，写结局 ERROR、
 * 反馈三项 0），因此核的是查询那一侧的接线。inline_pool 不为空时带内联查询。 */
static void
record_encode(VkQueryPool inline_pool, uint32_t first_query)
{
   struct panvk_video_cmd_encode *encode = panvk_video_cmd_record_payload(
      record_add(PANVK_VIDEO_CMD_ENCODE, sizeof(struct panvk_video_cmd_encode)));

   encode->unqualified = true;
   snprintf(encode->why, sizeof(encode->why),
            "the test records no video coding scope");
   encode->dst_buffer = (VkBuffer)(uintptr_t)0x6000;
   encode->dst_offset = 0;
   encode->dst_range = 1024;

   if (inline_pool != VK_NULL_HANDLE) {
      encode->query.present = true;
      encode->query.pool = inline_pool;
      encode->query.first = first_query;
      encode->query.count = 1;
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
/* 用例 1：池子建立                                                    */
/* ------------------------------------------------------------------ */

static void
test_create(void)
{
   env_init();

   /* 0x1、0x2、0x3、0x7 的各一个池子：报告个数是启用的位数。 */
   {
      static const VkVideoEncodeFeedbackFlagsKHR flags[] = { 0x1, 0x2, 0x3, 0x7 };

      for (unsigned i = 0; i < ARRAY_SIZE(flags); i++) {
         VkQueryPool pool = pool_new_encode(flags[i], 1);

         if (pool == VK_NULL_HANDLE)
            continue;

         {
            const struct panvk_query_pool *p =
               panvk_query_pool_from_handle(pool);
            const uint32_t count = util_bitcount(flags[i]);

            CHECK(p->feedback_flags == flags[i],
                  "flags 0x%x: the pool keeps 0x%x", (unsigned)flags[i],
                  (unsigned)p->feedback_flags);
            CHECK(p->feedback_count == count,
                  "flags 0x%x: feedback_count %u, want %u", (unsigned)flags[i],
                  p->feedback_count, count);
            CHECK(p->reports_per_query == count && p->query_stride == count * 8,
                  "flags 0x%x: %u report(s), stride %u (want %u, %u)",
                  (unsigned)flags[i], p->reports_per_query, p->query_stride,
                  count, count * 8);
            CHECK(panvk_query_result_count(p) == count,
                  "flags 0x%x: result count %u, want %u", (unsigned)flags[i],
                  panvk_query_result_count(p), count);
         }

         pool_destroy(pool);
      }
   }

   /* 含不支持位（0x8）的池子：写一行原因后按不存在的位处理，池子仍建出来，只是
    * 一个反馈值都没有；reports_per_query 取 1 让地址与步长非 0。 */
   {
      VkQueryPool pool = pool_new_encode(0x8, 1);

      if (pool != VK_NULL_HANDLE) {
         const struct panvk_query_pool *p = panvk_query_pool_from_handle(pool);

         CHECK(p->feedback_flags == 0 && p->feedback_count == 0,
               "flags 0x8: flags 0x%x, feedback_count %u, want 0 and 0",
               (unsigned)p->feedback_flags, p->feedback_count);
         CHECK(p->reports_per_query == 1 && p->query_stride == 8,
               "flags 0x8: %u report(s), stride %u, want 1 and 8",
               p->reports_per_query, p->query_stride);

         /* 一个反馈值也没有时，状态与可用位都写在 0 号槽 */
         store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 7u,
                      9u, 1u);
         {
            uint32_t pair[2] = { 0, 0 };
            const VkResult r = read_query(
               pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, pair,
               ARRAY_SIZE(pair));

            CHECK(r == VK_SUCCESS && pair[0] == 1u,
                  "flags 0x8: the status read is %d, 0x%x, want COMPLETE",
                  (int)r, pair[0]);
            check_tail_untouched(pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, 4,
                                 "flags 0x8 status");
         }

         pool_destroy(pool);
      }
   }

   /* 合法用法：encodeFeedbackFlags = 0，但 pNext 上带着 feedback create info（
    * queries.adoc 只禁止未支持的位，VUID-VkQueryPoolCreateInfo-queryType-07907；
    * 0 位掩码本身合法）。池子照建，一个反馈值都没有，占位报告与其它 0 值池子
    * 相同。 */
   {
      VkQueryPool pool = pool_new_encode(0, 1);

      if (pool != VK_NULL_HANDLE) {
         const struct panvk_query_pool *p = panvk_query_pool_from_handle(pool);

         CHECK(p->feedback_flags == 0 && p->feedback_count == 0,
               "flags 0x0 with the create info: feedback flags 0x%x, count %u, "
               "want 0 and 0", (unsigned)p->feedback_flags, p->feedback_count);
         CHECK(p->reports_per_query == 1 && p->query_stride == 8,
               "flags 0x0: %u report(s), stride %u, want 1 and 8",
               p->reports_per_query, p->query_stride);
         CHECK(panvk_query_result_count(p) == 0,
               "flags 0x0: result count %u, want 0",
               panvk_query_result_count(p));

         pool_destroy(pool);
      }
   }

   /* pNext 上没有 VkQueryPoolVideoEncodeFeedbackCreateInfoKHR：同样按 0 位处理。 */
   {
      VkQueryPool pool = pool_new_encode_no_info(1);

      if (pool != VK_NULL_HANDLE) {
         const struct panvk_query_pool *p = panvk_query_pool_from_handle(pool);

         CHECK(p->feedback_count == 0 && p->reports_per_query == 1,
               "without the create info: feedback_count %u, %u report(s), want "
               "0 and 1", p->feedback_count, p->reports_per_query);
         pool_destroy(pool);
      }
   }

   /* queryCount 1024 与 flags 0x7：报告、状态与可用标志都从假的 BO 池里切得出。 */
   {
      VkQueryPool pool = pool_new_encode(0x7, 1024);

      if (pool != VK_NULL_HANDLE) {
         const struct panvk_query_pool *p = panvk_query_pool_from_handle(pool);

         CHECK(p->vk.query_count == 1024, "queryCount %u, want 1024",
               p->vk.query_count);
         CHECK(p->reports_per_query == 3 && p->query_stride == 24,
               "flags 0x7, 1024 queries: %u report(s), stride %u, want 3 and 24",
               p->reports_per_query, p->query_stride);

         /* 最后一条写得进、读得回（越界的下一条被拒绝） */
         store_encode(pool, 1023, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
                      0u, BOARD_FRAME_BYTES, 0u);
         {
            uint32_t values[8] = { 0 };
            const VkResult r = read_query(
               pool, 1023,
               VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
                  VK_QUERY_RESULT_64_BIT,
               values, ARRAY_SIZE(values));

            /* 64 位结果的字序：offset 的低/高、bytes 的低/高、覆盖位的低/高、
             * 状态的低/高 */
            CHECK(r == VK_SUCCESS, "reading query 1023 fails: %d", (int)r);
            CHECK(values[0] == 0u && values[2] == BOARD_FRAME_BYTES &&
                     values[4] == 0u && values[6] == 1u,
                  "query 1023 is (offset %u, bytes %u, overrides %u, status %u), "
                  "want (0, %u, 0, 1)", values[0], values[2], values[4],
                  values[6], BOARD_FRAME_BYTES);
         }

         CHECK(panvk_per_arch(query_video_store_encode)(
                  pool, 1024, (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR, 0u, 0u,
                  0u) == -1,
               "writing query 1024 of a 1024-query pool is not refused");

         pool_destroy(pool);
      }
   }
}

/* ------------------------------------------------------------------ */
/* 用例 2：脚本第 7 节的十二种组合                                      */
/* ------------------------------------------------------------------ */

/* 一种组合：flags 决定启用的反馈值（按位从低到高），WITH_STATUS 决定末尾接不接
 * 状态，64 位决定每个字 8 还是 4 字节。结果个数与字节数取自脚本第 7 节：
 *   flags 0x3：2 个值；0x7：3 个；0x2：1 个；带状态再加 1 个。
 */
static void
test_layout_combinations(void)
{
   static const struct {
      VkVideoEncodeFeedbackFlagsKHR flags;
      uint32_t values; /* 不含状态的反馈值个数 */
   } combos[] = {
      { 0x3, 2 },
      { 0x7, 3 },
      { 0x2, 1 },
   };

   env_init();

   for (unsigned c = 0; c < ARRAY_SIZE(combos); c++) {
      VkQueryPool pool = pool_new_encode(combos[c].flags, 2);

      if (pool == VK_NULL_HANDLE)
         continue;

      /* 偏移 11、字节数 22、覆盖位 1：三个取值互不相同，位序错了能看出来 */
      store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 11u,
                   22u, 1u);

      for (unsigned with_status = 0; with_status < 2; with_status++) {
         for (unsigned bits64 = 0; bits64 < 2; bits64++) {
            const uint32_t words = combos[c].values + with_status;
            const uint32_t bytes = words * (bits64 ? 8u : 4u);
            VkQueryResultFlags flags = 0;
            uint32_t values[8] = { 0 };
            VkResult r;
            char what[96];

            if (with_status)
               flags |= VK_QUERY_RESULT_WITH_STATUS_BIT_KHR;
            if (bits64)
               flags |= VK_QUERY_RESULT_64_BIT;

            snprintf(what, sizeof(what), "flags 0x%x, with_status %u, 64-bit %u",
                     (unsigned)combos[c].flags, with_status, bits64);

            r = read_query(pool, 0, flags, values, ARRAY_SIZE(values));
            CHECK(r == VK_SUCCESS, "%s: the read returns %d", what, (int)r);

            /* 值按位从低到高：0x2 只有字节数，0x3 是偏移与字节数，0x7 全有。每个值
             * 占 1 个（32 位结果）或 2 个（64 位结果，高字为 0）4 字节字。 */
            {
               const uint32_t stride = bits64 ? 2u : 1u;
               uint32_t slot = 0;

               if (combos[c].flags & 0x1) {
                  CHECK(values[slot * stride] == 11u,
                        "%s: value %u is %u, want 11", what, slot,
                        values[slot * stride]);
                  if (bits64)
                     CHECK(values[slot * stride + 1] == 0u,
                           "%s: the high half of value %u is 0x%x, want 0", what,
                           slot, values[slot * stride + 1]);
                  slot++;
               }
               if (combos[c].flags & 0x2) {
                  CHECK(values[slot * stride] == 22u,
                        "%s: value %u is %u, want 22", what, slot,
                        values[slot * stride]);
                  if (bits64)
                     CHECK(values[slot * stride + 1] == 0u,
                           "%s: the high half of value %u is 0x%x, want 0", what,
                           slot, values[slot * stride + 1]);
                  slot++;
               }
               if (combos[c].flags & 0x4) {
                  CHECK(values[slot * stride] == 1u,
                        "%s: value %u is %u, want 1", what, slot,
                        values[slot * stride]);
                  if (bits64)
                     CHECK(values[slot * stride + 1] == 0u,
                           "%s: the high half of value %u is 0x%x, want 0", what,
                           slot, values[slot * stride + 1]);
                  slot++;
               }

               CHECK(slot == combos[c].values, "%s: %u value(s), want %u", what,
                     slot, combos[c].values);

               if (with_status) {
                  /* 状态是 1（COMPLETE）：32 位读作 1，64 位读作 1（高 32 位 0） */
                  CHECK(values[slot * stride] == 1u,
                        "%s: the status is %u, want 1", what,
                        values[slot * stride]);
                  if (bits64)
                     CHECK(values[slot * stride + 1] == 0u,
                           "%s: the high half of the status is 0x%x, want 0",
                           what, values[slot * stride + 1]);
                  slot += 1;
               }

               CHECK(words == slot, "%s: %u value(s), want %u", what, slot, words);
            }

            check_tail_untouched(pool, 0, flags, bytes, what);
         }
      }

      pool_destroy(pool);
   }
}

/* ------------------------------------------------------------------ */
/* 用例 3：状态取值                                                    */
/* ------------------------------------------------------------------ */

/* VkQueryResultStatusKHR 的取值：COMPLETE 1、ERROR -1、
 * INSUFFICIENT_BITSTREAM_BUFFER_RANGE -1000299000（脚本第 7 节）。负值在 32 位读取
 * 时截成 32 位补码，64 位读取时符号扩展。 */
static void
test_status_values(void)
{
   static const struct {
      int32_t status;
      uint32_t as32;
      uint64_t as64;
      const char *name;
   } cases[] = {
      { (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 0x00000001u,
        0x0000000000000001ull, "COMPLETE" },
      { (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR, 0xffffffffu,
        0xffffffffffffffffull, "ERROR" },
      /* 未定取值（NOT_READY，0）也要有一遍：写入入口照收，读取按 0 回答。 */
      { 0, 0x00000000u, 0x0000000000000000ull, "NOT_READY" },
      { (int32_t)VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR,
        0xc460a608u, 0xffffffffc460a608ull, "INSUFFICIENT" },
   };

   env_init();

   CHECK((int32_t)VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR ==
            -1000299000,
         "INSUFFICIENT_BITSTREAM_BUFFER_RANGE is %d, want -1000299000",
         (int)VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR);

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      VkQueryPool pool = pool_new_encode(0x7, 1);

      if (pool == VK_NULL_HANDLE)
         continue;

      store_encode(pool, 0, cases[i].status, 11u, 22u, 1u);

      /* 状态不是 COMPLETE 时反馈三项写 0 */ {
         uint32_t values[8] = { 0 };
         const bool complete =
            cases[i].status == (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR;
         const VkResult r = read_query(
            pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, values,
            ARRAY_SIZE(values));

         CHECK(r == VK_SUCCESS, "%s: the read returns %d", cases[i].name,
               (int)r);
         CHECK(values[0] == (complete ? 11u : 0u) &&
                  values[1] == (complete ? 22u : 0u) &&
                  values[2] == (complete ? 1u : 0u),
               "%s: the feedback values are (%u, %u, %u), want %s", cases[i].name,
               values[0], values[1], values[2],
               complete ? "11, 22, 1" : "0, 0, 0");
         CHECK(values[3] == cases[i].as32, "%s: the 32-bit status is 0x%x, want "
               "0x%x", cases[i].name, values[3], cases[i].as32);
      }

      /* 64 位读取：状态符号扩展 */ {
         uint64_t values[8] = { 0 };
         const VkResult r = read_query(
            pool, 0,
            VK_QUERY_RESULT_WITH_STATUS_BIT_KHR | VK_QUERY_RESULT_64_BIT,
            (uint32_t *)values, ARRAY_SIZE(values));

         CHECK(r == VK_SUCCESS, "%s: the 64-bit read returns %d", cases[i].name,
               (int)r);
         CHECK(values[3] == cases[i].as64, "%s: the 64-bit status is 0x%" PRIx64
               ", want 0x%" PRIx64, cases[i].name, values[3], cases[i].as64);
      }

      /* 池子里的状态报告：存带符号的 64 位值，供诊断核对 */ {
         struct panvk_query_pool *p = panvk_query_pool_from_handle(pool);
         const struct panvk_query_report *status_report =
            (const struct panvk_query_report *)((const uint8_t *)
               panvk_priv_mem_host_addr(p->status_mem) +
               panvk_query_status_offset(p, 0));

         CHECK(status_report[0].value == cases[i].as64,
               "%s: the stored status is 0x%" PRIx64 ", want 0x%" PRIx64,
               cases[i].name, (uint64_t)status_report[0].value, cases[i].as64);
      }

      pool_destroy(pool);
   }
}

/* ------------------------------------------------------------------ */
/* 用例 4：可用、PARTIAL、复位                                         */
/* ------------------------------------------------------------------ */

static void
test_availability_and_reset(void)
{
   env_init();

   {
      VkQueryPool pool = pool_new_encode(0x7, 2);

      if (pool == VK_NULL_HANDLE)
         return;

      /* 没有写过的查询不可用：不带 PARTIAL 返回 VK_NOT_READY，三个反馈值不写（仍是
       * 哨兵值）；状态与可用位同类，照写 NOT_READY（0），其后的字节不动 */
      {
         uint32_t values[8];
         const uint32_t sentinel32 = SENTINEL * 0x01010101u;
         const VkResult r = read_query(
            pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, values,
            ARRAY_SIZE(values));

         CHECK(r == VK_NOT_READY, "the unused query returns %d, want "
               "VK_NOT_READY", (int)r);
         CHECK(values[0] == sentinel32 && values[1] == sentinel32 &&
                  values[2] == sentinel32,
               "the unused query wrote feedback values (0x%x, 0x%x, 0x%x) "
               "without PARTIAL", values[0], values[1], values[2]);
         CHECK(values[3] == 0, "the unused query writes status 0x%x, want "
               "NOT_READY (0)", values[3]);
         check_tail_untouched(pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, 16,
                              "the unused query");
      }

      /* 带 PARTIAL：反馈值与状态都写 0 */
      {
         uint32_t values[8] = { 0x5a5a5a5au, 0x5a5a5a5au, 0x5a5a5a5au,
                                0x5a5a5a5au };
         const VkResult r = read_query(
            pool, 0,
            VK_QUERY_RESULT_WITH_STATUS_BIT_KHR | VK_QUERY_RESULT_PARTIAL_BIT,
            values, ARRAY_SIZE(values));

         CHECK(r == VK_SUCCESS, "the unused query with PARTIAL returns %d",
               (int)r);
         CHECK(values[0] == 0 && values[1] == 0 && values[2] == 0 &&
                  values[3] == 0,
               "PARTIAL on an unavailable query writes (%u, %u, %u, %u), want 0",
               values[0], values[1], values[2], values[3]);
      }

      /* 可用的查询：反馈值之后是可用位（不与状态同用，规范不允许同时要） */
      store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 0u,
                   BOARD_FRAME_BYTES, 0u);
      {
         uint32_t values[8] = { 0 };
         const VkResult r = read_query(
            pool, 0, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT, values,
            ARRAY_SIZE(values));

         CHECK(r == VK_SUCCESS, "the available query returns %d", (int)r);
         CHECK(values[0] == 0u && values[1] == BOARD_FRAME_BYTES &&
                  values[2] == 0u,
               "the board frame is (%u, %u, %u), want (0, %u, 0)", values[0],
               values[1], values[2], BOARD_FRAME_BYTES);
         CHECK(values[3] != 0, "the availability after three values is 0, want "
               "non-zero");
         check_tail_untouched(pool, 0, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT, 16,
                              "values with availability");
      }

      /* 视频队列上的 RESET_QUERY：清可用标志，此后不可用 */
      cmd_reset();
      record_reset_query(pool, 0, 2);
      CHECK(run_cmd() == 0, "running vkCmdResetQueryPool fails");
      {
         uint32_t values[8];
         const VkResult r = read_query(
            pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, values,
            ARRAY_SIZE(values));

         CHECK(r == VK_NOT_READY, "after the video reset the query returns %d, "
               "want VK_NOT_READY", (int)r);
      }

      /* 再写一次，再用主机复位：同样不可用 */
      store_encode(pool, 1, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 0u,
                   7u, 0u);
      panvk_per_arch(ResetQueryPool)(device_handle(), pool, 0, 2);
      {
         uint32_t values[8];
         const VkResult r = read_query(
            pool, 1, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, values,
            ARRAY_SIZE(values));

         CHECK(r == VK_NOT_READY, "after the host reset the query returns %d, "
               "want VK_NOT_READY", (int)r);
      }

      pool_destroy(pool);
   }
}

/* ------------------------------------------------------------------ */
/* 用例 5：工作线程上的 BEGIN/END 与内联查询                           */
/* ------------------------------------------------------------------ */

static void
test_worker_queries(void)
{
   env_init();

   /* BEGIN_QUERY 与 END_QUERY 之间没有编码命令：COMPLETE，反馈三项为 0 */
   {
      VkQueryPool pool = pool_new_encode(0x7, 1);

      if (pool == VK_NULL_HANDLE)
         return;

      cmd_reset();
      record_begin_query(pool, 0, 0);
      record_end_query(pool, 0, 0);
      CHECK(run_cmd() == 0, "running an empty begin/end query fails");

      {
         uint32_t values[8] = { 0x5a5a5a5au, 0x5a5a5a5au, 0x5a5a5a5au,
                                0x5a5a5a5au };
         const VkResult r = read_query(
            pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, values,
            ARRAY_SIZE(values));

         CHECK(r == VK_SUCCESS, "reading the completed query fails: %d", (int)r);
         CHECK(values[0] == 0 && values[1] == 0 && values[2] == 0 &&
                  values[3] == (uint32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
               "the query over no encode is (%u, %u, %u, %u), want "
               "(0, 0, 0, COMPLETE)", values[0], values[1], values[2],
               values[3]);
      }

      pool_destroy(pool);
   }

   /* BEGIN_QUERY 与 END_QUERY 之间一条不合格的编码记录：ERROR，反馈三项为 0
    * （编码库没运行，记录里没有换算块）。 */
   {
      VkQueryPool pool = pool_new_encode(0x7, 1);

      if (pool == VK_NULL_HANDLE)
         return;

      cmd_reset();
      record_begin_query(pool, 0, 0);
      record_encode(VK_NULL_HANDLE, 0);
      record_end_query(pool, 0, 0);
      CHECK(run_cmd() == 0, "running a query over one encode fails");

      {
         uint32_t values[8] = { 0 };
         const VkResult r = read_query(
            pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, values,
            ARRAY_SIZE(values));

         CHECK(r == VK_SUCCESS, "reading the failed query fails: %d", (int)r);
         CHECK(values[0] == 0 && values[1] == 0 && values[2] == 0 &&
                  values[3] == 0xffffffffu,
               "the query over one failed encode is (%u, %u, %u, 0x%x), want "
               "(0, 0, 0, -1)", values[0], values[1], values[2], values[3]);
      }

      pool_destroy(pool);
   }

   /* 不在 BEGIN/END 之间的编码记录带内联查询：执行完这条命令即写 */
   {
      VkQueryPool pool = pool_new_encode(0x3, 2);

      if (pool == VK_NULL_HANDLE)
         return;

      cmd_reset();
      record_encode(pool, 1);
      CHECK(run_cmd() == 0, "running an inline encode query fails");

      {
         uint32_t values[4] = { 0 };
         const VkResult r = read_query(
            pool, 1, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, values,
            ARRAY_SIZE(values));

         CHECK(r == VK_SUCCESS, "reading query 1 written by an inline query "
               "fails: %d", (int)r);
         CHECK(values[0] == 0 && values[1] == 0 && values[2] == 0xffffffffu,
               "query 1 is (%u, %u, 0x%x), want (0, 0, -1)", values[0],
               values[1], values[2]);
      }

      pool_destroy(pool);
   }

   /* 结果状态查询在编码一侧照旧可用（状态报告写进 pool->mem 的 0 号报告） */
   {
      VkQueryPool pool = pool_new_status(1);

      if (pool == VK_NULL_HANDLE)
         return;

      cmd_reset();
      record_begin_query(pool, 0, 0);
      record_end_query(pool, 0, 0);
      CHECK(run_cmd() == 0, "running a status query on the encode side fails");

      {
         uint32_t value = 0;
         const VkResult r = read_query(pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                                       &value, 1);

         CHECK(r == VK_SUCCESS && value == 1u,
               "the encode-side status query is %d, 0x%x, want COMPLETE", (int)r,
               value);
      }

      pool_destroy(pool);
   }
}

/* ------------------------------------------------------------------ */
/* 用例 6：拒绝                                                        */
/* ------------------------------------------------------------------ */

static void
test_rejections(void)
{
   env_init();

   /* 不是结果状态查询、也不是编码反馈查询的池子：写一行原因，回 -1 */
   {
      const VkQueryPoolCreateInfo info = {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = VK_QUERY_TYPE_OCCLUSION,
         .queryCount = 1,
      };
      VkQueryPool pool = VK_NULL_HANDLE;

      CHECK(panvk_per_arch(CreateQueryPool)(device_handle(), &info, NULL,
                                            &pool) == VK_SUCCESS,
            "an occlusion pool is not created");

      if (pool != VK_NULL_HANDLE) {
         CHECK(panvk_per_arch(query_video_store_encode)(
                  pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 0u, 0u,
                  0u) == -1,
               "writing an encode query result into an occlusion pool is not "
               "refused");
         pool_destroy(pool);
      }
   }

   /* 结果状态查询的入口拒绝编码反馈查询的池子（解码一侧没有反馈可写） */
   {
      VkQueryPool pool = pool_new_encode(0x7, 1);

      if (pool != VK_NULL_HANDLE) {
         CHECK(panvk_per_arch(query_video_store)(
                  pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR) == -1,
               "the status-only entry accepts an encode feedback pool");
         pool_destroy(pool);
      }
   }
}

/* ------------------------------------------------------------------ */
/* 用例 7：布局与主机读取的槽号逐项对照                                */
/* ------------------------------------------------------------------ */

/* 直接调 GetQueryPoolResults 并把原始字节留在 buf（先填哨兵），便于按字节偏移核对
 * 槽号。 */
static VkResult
read_raw(VkQueryPool pool, uint32_t query, VkQueryResultFlags flags, uint8_t *buf,
         size_t size)
{
   memset(buf, SENTINEL, size);

   return panvk_per_arch(GetQueryPoolResults)(device_handle(), pool, query, 1,
                                              size, buf, 0, flags);
}

static uint64_t
buf_u64(const uint8_t *buf, uint32_t byte)
{
   uint64_t value;

   memcpy(&value, buf + byte, sizeof(value));
   return value;
}

/* 按结果的字宽读一个词：32 位结果只读 4 个字节（后面的哨兵不属于这个词）。 */
static uint64_t
buf_word(const uint8_t *buf, uint32_t byte, bool bits64)
{
   if (bits64)
      return buf_u64(buf, byte);

   {
      uint32_t value;

      memcpy(&value, buf + byte, sizeof(value));
      return value;
   }
}

/* 一种读取方式：只取值、带 WITH_STATUS、带 WITH_AVAILABILITY。 */
enum read_mode {
   READ_VALUES = 0,
   READ_STATUS = 1,
   READ_AVAIL = 2,
};

/* 启用的反馈值按位从低到高，每个占 word 字节。 */
static uint64_t
feedback_expect(VkVideoEncodeFeedbackFlagsKHR flags, uint32_t slot)
{
   if (flags & VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR) {
      if (slot == 0)
         return 11u;
      slot--;
   }
   if (flags & VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR) {
      if (slot == 0)
         return 22u;
      slot--;
   }
   if (flags & VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_HAS_OVERRIDES_BIT_KHR) {
      if (slot == 0)
         return 1u;
      slot--;
   }

   return UINT64_MAX;
}

/* 3D 拷贝的布局与 vkGetQueryPoolResults 实际写的槽号逐项对照：flags 0x1、0x3、
 * 0x7 × 32/64 位 × 取值/带状态/带可用位。断言"值的槽 + 状态或可用位的槽 + 其后
 * 的哨兵不变"：值与状态/可用位都落在 layout 给出的字节偏移上，最后写到的字节之后
 * 一个字节都没动。 */
static void
test_layout_slots(void)
{
   static const struct {
      VkVideoEncodeFeedbackFlagsKHR flags;
      uint32_t count;
   } combos[] = {
      {0x1, 1},
      {0x3, 2},
      {0x7, 3},
   };

   env_init();

   for (unsigned c = 0; c < ARRAY_SIZE(combos); c++) {
      VkQueryPool pool = pool_new_encode(combos[c].flags, 1);

      if (pool == VK_NULL_HANDLE)
         continue;

      store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 11u,
                   22u, 1u);

      for (unsigned mode = 0; mode < 3; mode++) {
         for (unsigned bits64 = 0; bits64 < 2; bits64++) {
            const uint32_t word = bits64 ? 8u : 4u;
            const uint32_t count = combos[c].count;
            const VkQueryResultFlags flags =
               (bits64 ? VK_QUERY_RESULT_64_BIT : 0) |
               (mode == READ_STATUS ? VK_QUERY_RESULT_WITH_STATUS_BIT_KHR : 0) |
               (mode == READ_AVAIL
                   ? VK_QUERY_RESULT_WITH_AVAILABILITY_BIT
                   : 0);
            const struct panvk_query_copy_layout l =
               panvk_query_copy_layout_get(flags, count, mode == READ_STATUS);
            uint8_t buf[64];
            char what[96];

            snprintf(what, sizeof(what),
                     "flags 0x%x mode %u 64-bit %u", (unsigned)combos[c].flags,
                     mode, bits64);

            CHECK(l.word_regs == (bits64 ? 2u : 1u), "%s: word_regs %u", what,
                  l.word_regs);
            CHECK(l.value_regs == count * l.word_regs, "%s: value_regs %u", what,
                  l.value_regs);
            CHECK(l.avail_offset == count * word,
                  "%s: the availability/status slot is at byte %u, want %u",
                  what, l.avail_offset, count * word);
            CHECK(l.avail_offset == l.value_regs * sizeof(uint32_t),
                  "%s: the slot is not right after the values (offset %u, "
                  "value bytes %u)", what, l.avail_offset,
                  l.value_regs * 4u);
            CHECK(mode == READ_STATUS ? l.store_status : !l.store_status,
                  "%s: store_status %d", what, l.store_status);
            CHECK(mode == READ_AVAIL ? l.store_avail : !l.store_avail,
                  "%s: store_avail %d", what, l.store_avail);

            {
               const VkResult r = read_raw(pool, 0, flags, buf, sizeof(buf));

               CHECK(r == VK_SUCCESS, "%s: the read returns %d", what,
                     (int)r);
            }

            /* 值的槽：第 j 个启用的反馈值在 byte j × word 处。 */
            for (uint32_t j = 0; j < count; j++) {
               const uint64_t want = feedback_expect(combos[c].flags, j);
               const uint64_t got = buf_word(buf, j * word, bits64);

               CHECK(got == want,
                     "%s: value %u is 0x%" PRIx64 ", want 0x%" PRIx64, what, j,
                     got, want);
            }

            /* 状态或可用位的槽：紧跟值之后，就是 layout 的 avail_offset。 */
            if (mode == READ_STATUS) {
               const uint64_t got = buf_word(buf, l.avail_offset, bits64);

               CHECK(got == 1u,
                     "%s: the status at byte %u is 0x%" PRIx64 ", want 1", what,
                     l.avail_offset, got);
            } else if (mode == READ_AVAIL) {
               const uint64_t got = buf_word(buf, l.avail_offset, bits64);

               CHECK(got == 1u,
                     "%s: the availability at byte %u is 0x%" PRIx64 ", want 1",
                     what, l.avail_offset, got);
            }

            /* 其后一个字节都没写。 */
            for (uint32_t b = l.avail_offset + (mode == READ_VALUES ? 0u : word);
                 b < sizeof(buf); b++) {
               if (buf[b] != SENTINEL) {
                  CHECK(false, "%s: byte %u after the result is 0x%x, want the "
                        "sentinel 0x%x", what, b, buf[b], SENTINEL);
                  break;
               }
            }
         }
      }

      /* 0 个反馈值的布局：value_regs 与 avail_offset 都是 0，槽 0 就是状态或可用
       * 位；regs_per_query 为一个字。主机读取与 3D 拷贝都按这个槽号。 */
      {
         const struct panvk_query_copy_layout status =
            panvk_query_copy_layout_get(VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, 0,
                                        true);
         const struct panvk_query_copy_layout avail =
            panvk_query_copy_layout_get(VK_QUERY_RESULT_WITH_AVAILABILITY_BIT, 0,
                                        false);

         CHECK(status.value_regs == 0 && status.avail_offset == 0 &&
                  status.regs_per_query == 1,
               "0 values with status: value_regs %u offset %u regs %u",
               status.value_regs, status.avail_offset, status.regs_per_query);
         CHECK(avail.value_regs == 0 && avail.avail_offset == 0 &&
                  avail.regs_per_query == 1,
               "0 values with availability: value_regs %u offset %u regs %u",
               avail.value_regs, avail.avail_offset, avail.regs_per_query);
      }

      pool_destroy(pool);
   }
}

/* ------------------------------------------------------------------ */
/* 用例 8：3D 队列上的结果拷贝（真命令流）                             */
/* ------------------------------------------------------------------ */

/* M1：带 WITH_STATUS 的编码反馈查询，3D 队列拷贝把状态字写在值之后的槽。实现
 * 一个字节都不写状态，这里第 4 个字（32 位）或第 4 个 64 位字会是哨兵。 */
static void
test_copy_status_word(void)
{
   env_init();

   {
      VkQueryPool pool = pool_new_encode(0x7, 2);

      if (pool == VK_NULL_HANDLE)
         return;

      store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 11u,
                   22u, 1u);

      /* 32 位：偏移、字节数、覆盖位、状态 */
      if (copy_run(pool, 0, 1, 0, 16, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                   "0x7 status, 32-bit"))
         CHECK(copy_dst_u32(0) == 11u && copy_dst_u32(1) == 22u &&
                  copy_dst_u32(2) == 1u && copy_dst_u32(3) == 1u,
               "0x7 status 32-bit: the words are (%u, %u, %u, %u), want "
               "(11, 22, 1, 1)", copy_dst_u32(0), copy_dst_u32(1),
               copy_dst_u32(2), copy_dst_u32(3));
      copy_dst_check_tail(16, "0x7 status, 32-bit");

      /* 64 位：每个字两个 32 位字；状态 ERROR（-1）符号扩展到整字 */
      store_encode(pool, 1, (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR, 0u, 0u,
                   0u);

      if (copy_run(pool, 1, 1, 0, 32,
                   VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
                      VK_QUERY_RESULT_64_BIT,
                   "0x7 ERROR, 64-bit"))
         CHECK(copy_dst_u64(0) == 0u && copy_dst_u64(1) == 0u &&
                  copy_dst_u64(2) == 0u &&
                  copy_dst_u64(3) == UINT64_C(0xffffffffffffffff),
               "0x7 ERROR 64-bit: the words are (0x%" PRIx64 ", 0x%" PRIx64
               ", 0x%" PRIx64 ", 0x%" PRIx64 "), want (0, 0, 0, -1)",
               copy_dst_u64(0), copy_dst_u64(1), copy_dst_u64(2),
               copy_dst_u64(3));
      copy_dst_check_tail(32, "0x7 ERROR, 64-bit");

      /* 同一池子带 WITH_AVAILABILITY：可用位仍在值之后的槽，状态不写 */
      if (copy_run(pool, 0, 1, 0, 16, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT,
                   "0x7 availability, 32-bit"))
         CHECK(copy_dst_u32(3) == 1u,
               "0x7 availability: the availability is %u, want 1",
               copy_dst_u32(3));

      /* INSUFFICIENT_BITSTREAM_BUFFER_RANGE（-1000299000）经 3D 拷贝：32 位取低字、
       * 64 位整字符号扩展。期望值用 (uint32_t)(uint64_t)value 与 (int32_t) 复算，
       * 不硬编码。状态不是 COMPLETE，前面的三个反馈值照规范写 0。 */
      {
         const int32_t insuf =
            (int32_t)VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR;
         const uint32_t insuf_lo = (uint32_t)(uint64_t)insuf;
         const uint64_t insuf_wide = (uint64_t)(int64_t)insuf;

         CHECK(insuf_lo == 0xc460a608u &&
                  insuf_wide == UINT64_C(0xffffffffc460a608),
               "the INSUFFICIENT value recomputes to 0x%x / 0x%" PRIx64
               ", want 0xc460a608 / 0xffffffffc460a608", insuf_lo, insuf_wide);

         store_encode(pool, 0, insuf, 0u, 0u, 0u);

         if (copy_run(pool, 0, 1, 0, 16, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                      "0x7 INSUFFICIENT, 32-bit"))
            CHECK(copy_dst_u32(0) == 0u && copy_dst_u32(1) == 0u &&
                     copy_dst_u32(2) == 0u && copy_dst_u32(3) == insuf_lo,
                  "0x7 INSUFFICIENT 32-bit: the words are (0x%x, 0x%x, 0x%x, "
                  "0x%x), want (0, 0, 0, 0x%x)", copy_dst_u32(0),
                  copy_dst_u32(1), copy_dst_u32(2), copy_dst_u32(3), insuf_lo);
         copy_dst_check_tail(16, "0x7 INSUFFICIENT, 32-bit");

         if (copy_run(pool, 0, 1, 0, 32,
                      VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
                         VK_QUERY_RESULT_64_BIT,
                      "0x7 INSUFFICIENT, 64-bit"))
            CHECK(copy_dst_u64(0) == 0u && copy_dst_u64(1) == 0u &&
                     copy_dst_u64(2) == 0u && copy_dst_u64(3) == insuf_wide,
                  "0x7 INSUFFICIENT 64-bit: the words are (0x%" PRIx64
                  ", 0x%" PRIx64 ", 0x%" PRIx64 ", 0x%" PRIx64 "), want "
                  "(0, 0, 0, 0x%" PRIx64 ")", copy_dst_u64(0), copy_dst_u64(1),
                  copy_dst_u64(2), copy_dst_u64(3), insuf_wide);
         copy_dst_check_tail(32, "0x7 INSUFFICIENT, 64-bit");
      }

      /* 非法用法（VUID-vkCmdCopyQueryPoolResults-flags-09443 不许 WITH_STATUS 与
       * WITH_AVAILABILITY 同用）：仅核两条路径最终字节一致。主机读取先写状态、
       * 再被同一槽的可用位覆盖；3D 拷贝按可用位处理，直接把可用位写进那个槽。 */
      {
         const VkQueryResultFlags both =
            VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
            VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;

         store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 11u,
                      22u, 1u);

         for (unsigned bits64 = 0; bits64 < 2; bits64++) {
            const uint32_t bytes = (3u + 1u) * (bits64 ? 8u : 4u);
            const VkQueryResultFlags flags = both |
               (bits64 ? VK_QUERY_RESULT_64_BIT : 0);
            uint8_t host[64];

            CHECK(read_raw(pool, 0, flags, host, bytes) == VK_SUCCESS,
                  "09443 64-bit %u: the host read fails", bits64);
            if (copy_run(pool, 0, 1, 0, bytes, flags, "09443 same flags")) {
               CHECK(memcmp(host, copy_dst_bytes, bytes) == 0,
                     "09443 64-bit %u: the host read and the copy end with "
                     "different bytes", bits64);
               CHECK(buf_word(host, bytes - (bits64 ? 8u : 4u), bits64) == 1u,
                     "09443 64-bit %u: the final word is 0x%" PRIx64
                     ", want the availability 1", bits64,
                     buf_word(host, bytes - (bits64 ? 8u : 4u), bits64));
            }
         }
      }

      pool_destroy(pool);
   }

   /* 0x2 的池子（只有字节数一个值）：值之后是状态 */
   {
      VkQueryPool pool = pool_new_encode(0x2, 1);

      if (pool != VK_NULL_HANDLE) {
         store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 0u,
                      9u, 0u);

         if (copy_run(pool, 0, 1, 0, 8, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                      "0x2 status, 32-bit"))
            CHECK(copy_dst_u32(0) == 9u && copy_dst_u32(1) == 1u,
                  "0x2 status 32-bit: the words are (%u, %u), want (9, 1)",
                  copy_dst_u32(0), copy_dst_u32(1));
         copy_dst_check_tail(8, "0x2 status, 32-bit");

         pool_destroy(pool);
      }
   }
}

/* M2：0 个反馈值的池子（flags 0x8 与 pNext 上没有 feedback create info）。主机
 * 读取把状态与可用位放在 0 号槽；3D 拷贝必须同样放在 0 号槽，且写出的字节数不超出
 * 应用必需的 4 个字节（32 位、每条结果 1 个字）。实现把占位的 1 个报告当结果值
 * 搬，状态/可用位落在 1 号槽：stride 4、queryCount 2 时下一条覆盖上一条的可用位，
 * queryCount 1 时也会写出 4 个字节之外的字。
 *
 * 合法 0 位池子（encodeFeedbackFlags = 0 且带 create info）也在这里：三条查询、
 * 32 位与 64 位下的写入区间从 q × stride 起、每条一个字（word_regs × 4 字节），
 * 总量是 stride × queryCount，其后哨兵不变。 */
static void
test_copy_zero_value_pool(void)
{
   env_init();

   {
      VkQueryPool pool = pool_new_encode(0x8, 2);

      if (pool == VK_NULL_HANDLE)
         return;

      {
         const struct panvk_query_pool *p = panvk_query_pool_from_handle(pool);

         CHECK(panvk_query_result_count(p) == 0,
               "flags 0x8: result count %u, want 0",
               panvk_query_result_count(p));
      }

      store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 7u,
                   9u, 1u);
      store_encode(pool, 1, (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR, 0u, 0u,
                   0u);

      /* 状态：两条查询、stride 4、32 位。槽 0 与槽 4 各 4 个字节。 */
      if (copy_run(pool, 0, 2, 0, 4, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                   "0x8 status, 32-bit"))
         CHECK(copy_dst_u32(0) == 1u && copy_dst_u32(1) == 0xffffffffu,
               "0x8 status 32-bit: the statuses are (0x%x, 0x%x), want "
               "(1, 0xffffffff)", copy_dst_u32(0), copy_dst_u32(1));
      copy_dst_check_tail(8, "0x8 status, 32-bit");

      /* 可用位：同样落在 0 号槽，两条不互相覆盖（实现第二条会把第一条的可用
       * 位盖掉）。 */
      if (copy_run(pool, 0, 2, 0, 4, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT,
                   "0x8 availability, 32-bit"))
         CHECK(copy_dst_u32(0) == 1u && copy_dst_u32(1) == 1u,
               "0x8 availability 32-bit: the words are (%u, %u), want (1, 1)",
               copy_dst_u32(0), copy_dst_u32(1));
      copy_dst_check_tail(8, "0x8 availability, 32-bit");

      /* 主机读取的槽号与拷贝布局一致：0 号槽，其后哨兵不变。 */
      {
         uint8_t buf[16];
         const struct panvk_query_copy_layout l = panvk_query_copy_layout_get(
            VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, 0, true);

         CHECK(read_raw(pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, buf,
                        sizeof(buf)) == VK_SUCCESS,
               "0x8 status: the host read fails");
         CHECK(buf_word(buf, l.avail_offset, false) == 1u,
               "0x8 status: the host wrote 0x%" PRIx64 " at byte %u, want 1",
               buf_word(buf, l.avail_offset, false), l.avail_offset);
         CHECK(buf[4] == SENTINEL && buf[8] == SENTINEL,
               "0x8 status: the host wrote past the one word (bytes 4 0x%x, "
               "8 0x%x)", buf[4], buf[8]);
      }

      pool_destroy(pool);
   }

   /* pNext 上没有 feedback create info 的池子：同样一个值都没有，槽号同样在 0。 */
   {
      VkQueryPool pool = pool_new_encode_no_info(1);

      if (pool != VK_NULL_HANDLE) {
         store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 0u,
                      0u, 0u);

         if (copy_run(pool, 0, 1, 0, 4,
                      VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                      "no create info, status 32-bit"))
            CHECK(copy_dst_u32(0) == 1u,
                  "no create info: the status is 0x%x, want 1",
                  copy_dst_u32(0));
         copy_dst_check_tail(4, "no create info, status 32-bit");

         pool_destroy(pool);
      }
   }

   /* 合法 0 位池子（encodeFeedbackFlags = 0 且 pNext 上带 feedback create info，
    * 07907 只禁未支持的位）：三条查询，主机读取与 3D 拷贝的槽号、字节账与上面两条
    * 0 值路径一致——状态/可用位在 0 号槽，32 位每条 4 个字节（stride 4）、64 位
    * 每条 8 个字节（stride 8），写到的总量是 stride × queryCount，其后哨兵不变。 */
   {
      VkQueryPool pool = pool_new_encode(0, 3);

      if (pool != VK_NULL_HANDLE) {
         const struct panvk_query_pool *p = panvk_query_pool_from_handle(pool);
         const int32_t insuf =
            (int32_t)VK_QUERY_RESULT_STATUS_INSUFFICIENT_BITSTREAM_BUFFER_RANGE_KHR;
         const uint32_t insuf_lo = (uint32_t)(uint64_t)insuf;
         const uint64_t insuf_wide = (uint64_t)(int64_t)insuf;

         CHECK(p->feedback_count == 0 && p->reports_per_query == 1 &&
                  p->query_stride == 8,
               "flags 0x0: feedback_count %u, %u report(s), stride %u, want "
               "0, 1, 8", p->feedback_count, p->reports_per_query,
               p->query_stride);

         store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 7u,
                      9u, 1u);
         store_encode(pool, 1, (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR, 0u, 0u,
                      0u);
         store_encode(pool, 2, insuf, 0u, 0u, 0u);

         /* 主机读取：一条查询仍是 0 号槽的 4 个字节（32 位），其后哨兵不变。 */
         {
            uint8_t buf[16];

            CHECK(read_raw(pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, buf,
                           sizeof(buf)) == VK_SUCCESS,
                  "flags 0x0: the host read fails");
            CHECK(buf_word(buf, 0, false) == 1u,
                  "flags 0x0: the host wrote 0x%" PRIx64 " at byte 0, want 1",
                  buf_word(buf, 0, false));
            CHECK(buf[4] == SENTINEL && buf[8] == SENTINEL,
                  "flags 0x0: the host wrote past the one word (bytes 4 0x%x, "
                  "8 0x%x)", buf[4], buf[8]);
         }

         /* 32 位、三条：每条 4 个字节，stride 4，写到的总量 12。 */
         if (copy_run(pool, 0, 3, 0, 4, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR,
                      "flags 0x0 status, 32-bit, 3 queries"))
            CHECK(copy_dst_u32(0) == 1u && copy_dst_u32(1) == 0xffffffffu &&
                     copy_dst_u32(2) == insuf_lo,
                  "flags 0x0 status 32-bit: the statuses are (0x%x, 0x%x, 0x%x), "
                  "want (1, 0xffffffff, 0x%x)", copy_dst_u32(0),
                  copy_dst_u32(1), copy_dst_u32(2), insuf_lo);
         copy_dst_check_tail(12, "flags 0x0 status, 32-bit, 3 queries");

         /* 64 位、两条：每条 8 个字节（整字符号扩展），stride 8，总量 16。 */
         if (copy_run(pool, 0, 2, 0, 8,
                      VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
                         VK_QUERY_RESULT_64_BIT,
                      "flags 0x0 status, 64-bit, 2 queries"))
            CHECK(copy_dst_u64(0) == 1u &&
                     copy_dst_u64(1) == UINT64_C(0xffffffffffffffff),
                  "flags 0x0 status 64-bit: the statuses are (0x%" PRIx64
                  ", 0x%" PRIx64 "), want (1, -1)", copy_dst_u64(0),
                  copy_dst_u64(1));
         copy_dst_check_tail(16, "flags 0x0 status, 64-bit, 2 queries");

         /* 64 位、三条：总量 24。 */
         if (copy_run(pool, 0, 3, 0, 8,
                      VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
                         VK_QUERY_RESULT_64_BIT,
                      "flags 0x0 status, 64-bit, 3 queries"))
            CHECK(copy_dst_u64(0) == 1u &&
                     copy_dst_u64(1) == UINT64_C(0xffffffffffffffff) &&
                     copy_dst_u64(2) == insuf_wide,
                  "flags 0x0 status 64-bit, 3 queries: (0x%" PRIx64 ", 0x%"
                  PRIx64 ", 0x%" PRIx64 "), want (1, -1, 0x%" PRIx64 ")",
                  copy_dst_u64(0), copy_dst_u64(1), copy_dst_u64(2),
                  insuf_wide);
         copy_dst_check_tail(24, "flags 0x0 status, 64-bit, 3 queries");

         /* 可用位同样在 0 号槽：32 位、三条、stride 4，总量 12。 */
         if (copy_run(pool, 0, 3, 0, 4, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT,
                      "flags 0x0 availability, 32-bit, 3 queries"))
            CHECK(copy_dst_u32(0) == 1u && copy_dst_u32(1) == 1u &&
                     copy_dst_u32(2) == 1u,
                  "flags 0x0 availability 32-bit: the words are (%u, %u, %u), "
                  "want (1, 1, 1)", copy_dst_u32(0), copy_dst_u32(1),
                  copy_dst_u32(2));
         copy_dst_check_tail(12, "flags 0x0 availability, 32-bit, 3 queries");

         pool_destroy(pool);
      }
   }
}

/* S5（建议）：64 位可用位的整字与哨兵，以及同一查询先 COMPLETE 后 ERROR 时旧反馈
 * 值被清掉。 */
static void
test_availability_word_and_stale_values(void)
{
   env_init();

   {
      VkQueryPool pool = pool_new_encode(0x7, 1);

      if (pool == VK_NULL_HANDLE)
         return;

      store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 11u,
                   22u, 1u);

      {
         uint8_t buf[64];
         const VkQueryResultFlags flags = VK_QUERY_RESULT_64_BIT |
                                          VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;

         CHECK(read_raw(pool, 0, flags, buf, sizeof(buf)) == VK_SUCCESS,
               "64-bit availability: the read fails");
         CHECK(buf_u64(buf, 0) == 11u && buf_u64(buf, 8) == 22u &&
                  buf_u64(buf, 16) == 1u,
               "64-bit availability: the values are (0x%" PRIx64 ", 0x%" PRIx64
               ", 0x%" PRIx64 "), want (11, 22, 1)", buf_u64(buf, 0),
               buf_u64(buf, 8), buf_u64(buf, 16));
         CHECK(buf_u64(buf, 24) == 1u,
               "64-bit availability: the whole 64-bit word is 0x%" PRIx64
               ", want 1 (low half 1, high half 0)", buf_u64(buf, 24));

         for (uint32_t i = 32; i < sizeof(buf); i++) {
            if (buf[i] != SENTINEL) {
               CHECK(false, "64-bit availability: byte %u after the result is "
                     "0x%x", i, buf[i]);
               break;
            }
         }
      }

      /* 同一查询先 COMPLETE 后 ERROR：反馈三项写 0，状态由 1 变 -1。 */
      {
         uint32_t values[8] = { 0 };

         store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_ERROR_KHR, 0u, 0u,
                      0u);
         CHECK(read_query(pool, 0, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, values,
                          ARRAY_SIZE(values)) == VK_SUCCESS,
               "stale values: the read fails");
         CHECK(values[0] == 0 && values[1] == 0 && values[2] == 0 &&
                  values[3] == 0xffffffffu,
               "after ERROR the query is (%u, %u, %u, 0x%x), want (0, 0, 0, -1)",
               values[0], values[1], values[2], values[3]);
      }

      pool_destroy(pool);
   }
}

/* ------------------------------------------------------------------ */
/* 用例 11：多条查询按 stride 定位                                     */
/* ------------------------------------------------------------------ */

/* 开发板实测的一帧编码（PanVK 日志 "frame done, frame type 0, 481 byte(s), average
 * QP 26, verdict 1"）：反馈是偏移 0、481 字节，状态 COMPLETE。 */
#define BOARD_ENC_FRAME_BYTES 481u

/* 读两条查询，第 q 条从 q × stride 字节起（queries.adoc 的 "each subsequent query's
 * result begins stride bytes later"）。三种读法：
 *   - flags 0x3、64 位、WITH_STATUS、stride 24：每条三个 64 位值；
 *   - flags 0x3、32 位、WITH_STATUS、stride 12：FFmpeg vulkan_encode.c 的读法
 *     （query_data[0] 偏移、[1] 字节数、[2] 状态）；
 *   - flags 0x7、64 位、WITH_STATUS、stride 32：vkvenc 的读法（偏移、字节数、覆盖位、
 *     状态）。
 * 每条结果之后、下一条之前没有空隙，最后一条之后的字节不动（哨兵）。stride 小于一条
 * 结果的字节数时规范说写入的值未定义，不设用例。 */
static void
test_two_queries_by_stride(void)
{
   static const struct {
      VkVideoEncodeFeedbackFlagsKHR feedback;
      VkQueryResultFlags flags;
      uint32_t word_bytes;
      uint32_t words_per_query;
      const char *what;
   } cases[] = {
      { 0x3, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, 8u, 3u,
        "flags 0x3, 64-bit, stride 24" },
      { 0x3, VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, 4u, 3u,
        "flags 0x3, 32-bit, stride 12 (FFmpeg)" },
      { 0x7, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, 8u, 4u,
        "flags 0x7, 64-bit, stride 32 (vkvenc)" },
   };

   env_init();

   for (uint32_t c = 0; c < ARRAY_SIZE(cases); c++) {
      VkQueryPool pool = pool_new_encode(cases[c].feedback, 2);
      uint8_t buf[128];
      const uint32_t stride = cases[c].word_bytes * cases[c].words_per_query;
      const uint32_t status_slot = cases[c].words_per_query - 1u;

      if (pool == VK_NULL_HANDLE)
         return;

      /* 第 1 条是开发板实测的一帧；第 2 条换一组可辨认的值，查出错位 */
      store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 0u,
                   BOARD_ENC_FRAME_BYTES, 1u);
      store_encode(pool, 1, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 0u,
                   33u, 1u);

      memset(buf, SENTINEL, sizeof(buf));
      const VkResult r = panvk_per_arch(GetQueryPoolResults)(
         device_handle(), pool, 0, 2, 2u * stride, buf, stride,
         cases[c].flags | VK_QUERY_RESULT_WAIT_BIT);

      CHECK(r == VK_SUCCESS, "%s: GetQueryPoolResults returns %d",
            cases[c].what, (int)r);

      for (uint32_t q = 0; q < 2; q++) {
         const uint64_t want_bytes = q == 0 ? BOARD_ENC_FRAME_BYTES : 33u;
         uint64_t got[4] = { 0 };

         for (uint32_t s = 0; s < cases[c].words_per_query; s++) {
            const uint8_t *p = buf + q * stride + s * cases[c].word_bytes;

            if (cases[c].word_bytes == 8u) {
               memcpy(&got[s], p, 8);
            } else {
               uint32_t v32;

               memcpy(&v32, p, 4);
               got[s] = v32;
            }
         }

         CHECK(got[0] == 0u && got[1] == want_bytes,
               "%s: query %u reads offset %" PRIu64 " bytes %" PRIu64
               ", want 0 and %" PRIu64,
               cases[c].what, q, got[0], got[1], want_bytes);
         if (cases[c].words_per_query == 4u)
            CHECK(got[2] == 1u, "%s: query %u reads overrides %" PRIu64
                  ", want 1", cases[c].what, q, got[2]);
         CHECK(got[status_slot] == (uint64_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
               "%s: query %u reads status 0x%" PRIx64 " in slot %u, want "
               "COMPLETE", cases[c].what, q, got[status_slot], status_slot);
      }

      for (uint32_t i = 2u * stride; i < sizeof(buf); i++) {
         if (buf[i] != SENTINEL) {
            CHECK(false, "%s: byte %u after the two results is 0x%x, want the "
                  "sentinel", cases[c].what, i, buf[i]);
            break;
         }
      }

      pool_destroy(pool);
   }
}


/* 一次读两条，第 0 条可用、第 1 条不可用，不带 WAIT 与 PARTIAL（应用轮询的读法）。
 * 不可用的那条不写反馈值，状态 NOT_READY（0）仍写在第 feedback_count 个槽
 * 即从 stride 字节起的第 2 个字，不落在 0 号槽；第 0 条整条仍然可用，返回 VK_NOT_READY。
 * 64 位 stride 24 与 FFmpeg 的 32 位 stride 12 各一遍。可用的一条取开发板实测的
 * 一帧。 */
static void
test_two_queries_one_unavailable(void)
{
   static const struct {
      VkQueryResultFlags flags;
      uint32_t word_bytes;
      const char *what;
   } cases[] = {
      { VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, 8u,
        "64-bit, stride 24" },
      { VK_QUERY_RESULT_WITH_STATUS_BIT_KHR, 4u, "32-bit, stride 12 (FFmpeg)" },
   };

   env_init();

   for (uint32_t c = 0; c < ARRAY_SIZE(cases); c++) {
      VkQueryPool pool = pool_new_encode(0x3, 2);
      const uint32_t wb = cases[c].word_bytes;
      const uint32_t stride = wb * 3u;
      uint8_t buf[96];

      if (pool == VK_NULL_HANDLE)
         return;

      panvk_per_arch(ResetQueryPool)(device_handle(), pool, 0, 2);
      store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 0u,
                   BOARD_ENC_FRAME_BYTES, 1u);

      memset(buf, SENTINEL, sizeof(buf));
      const VkResult r = panvk_per_arch(GetQueryPoolResults)(
         device_handle(), pool, 0, 2, 2u * stride, buf, stride, cases[c].flags);

      CHECK(r == VK_NOT_READY, "%s: GetQueryPoolResults returns %d, want "
            "VK_NOT_READY", cases[c].what, (int)r);

      for (uint32_t q = 0; q < 2; q++) {
         uint64_t got[3] = { 0 };

         for (uint32_t w = 0; w < 3u; w++) {
            const uint8_t *at = buf + q * stride + w * wb;

            if (wb == 8u) {
               memcpy(&got[w], at, 8);
            } else {
               uint32_t v32;

               memcpy(&v32, at, 4);
               got[w] = v32;
            }
         }

         if (q == 0) {
            CHECK(got[0] == 0u && got[1] == BOARD_ENC_FRAME_BYTES &&
                     got[2] == (uint64_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
                  "%s: the available query reads %" PRIu64 " %" PRIu64
                  " status %" PRIu64 ", want 0 %u status 1",
                  cases[c].what, got[0], got[1], got[2],
                  (unsigned)BOARD_ENC_FRAME_BYTES);
         } else {
            /* 反馈两个字不写（哨兵还在），状态 0 在第 2 个字。 */
            for (uint32_t i = 0; i < 2u * wb; i++) {
               if (buf[stride + i] != SENTINEL) {
                  CHECK(false, "%s: byte %u of the unavailable query's feedback "
                        "is 0x%x, want the sentinel (no value without PARTIAL)",
                        cases[c].what, i, buf[stride + i]);
                  break;
               }
            }
            CHECK(got[2] == 0u,
                  "%s: the unavailable query's status slot (word 2, byte %u) "
                  "reads 0x%" PRIx64 ", want NOT_READY (0)",
                  cases[c].what, stride + 2u * wb, got[2]);
         }
      }

      for (uint32_t i = 2u * stride; i < sizeof(buf); i++) {
         if (buf[i] != SENTINEL) {
            CHECK(false, "%s: byte %u after the two results is 0x%x, want the "
                  "sentinel", cases[c].what, i, buf[i]);
            break;
         }
      }

      pool_destroy(pool);
   }
}

/* 带 WAIT 的读取等过 2 秒：视频查询由工作线程写，可用前可以超过 3D 查询的 2 秒
 * 上限（积压、码率重编、分页等待）。另一个线程在 2.2 秒之后写入（与工作线程走同一个
 * 写入入口），读取一直等到它可用：返回 VK_SUCCESS、读到写入的值，设备不丢失。 */
struct delayed_store {
   VkQueryPool pool;
   uint32_t delay_us;
};

static int
delayed_store_main(void *data)
{
   const struct delayed_store *ds = data;

   os_time_sleep(ds->delay_us);
   store_encode(ds->pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 0u,
                BOARD_ENC_FRAME_BYTES, 0u);
   return 0;
}

static void
test_wait_past_two_seconds(void)
{
   struct delayed_store ds;
   thrd_t thread;
   uint64_t buf[3];

   env_init();

   ds.pool = pool_new_encode(0x3, 1);
   ds.delay_us = 2200000u;
   if (ds.pool == VK_NULL_HANDLE)
      return;
   panvk_per_arch(ResetQueryPool)(device_handle(), ds.pool, 0, 1);

   if (thrd_create(&thread, delayed_store_main, &ds) != thrd_success) {
      CHECK(false, "cannot start the writer thread");
      pool_destroy(ds.pool);
      return;
   }

   const int64_t start = os_time_get_nano();
   memset(buf, SENTINEL, sizeof(buf));
   const VkResult r = panvk_per_arch(GetQueryPoolResults)(
      device_handle(), ds.pool, 0, 1, sizeof(buf), buf, sizeof(buf),
      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
         VK_QUERY_RESULT_WAIT_BIT);
   const int64_t waited_ms = (os_time_get_nano() - start) / 1000000;

   thrd_join(thread, NULL);

   CHECK(r == VK_SUCCESS, "the WAIT read returns %d after %" PRId64 " ms, want "
         "VK_SUCCESS", (int)r, waited_ms);
   CHECK(waited_ms >= 2000, "the WAIT read returned after %" PRId64 " ms, "
         "before the writer stored the query", waited_ms);
   CHECK(buf[0] == 0u && buf[1] == BOARD_ENC_FRAME_BYTES &&
            buf[2] == (uint64_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
         "the WAIT read gets %" PRIu64 " %" PRIu64 " status %" PRIu64,
         buf[0], buf[1], buf[2]);
   CHECK(!vk_device_is_lost_no_report(&offline->dev.vk),
         "the device is lost after a WAIT read longer than 2 seconds");

   pool_destroy(ds.pool);
}

/* ------------------------------------------------------------------ */
/* 微贴图属性查询与屏障换算                                            */
/* ------------------------------------------------------------------ */

/* 两种微贴图属性查询与加速结构的四种属性查询同布局：建池子 → 直接把报告写进池子
 * 的内存 → 带 PARTIAL 读回。查询池的报告由 vkCmdWriteMicromapsPropertiesEXT 在
 * GPU 上搬；本测不在主机上执行那段命令流（cs_flush_caches/cs_sync32_set 不在主机
 * 求值器里），只核对查询池一侧的接受、报告布局与读取，字段偏移由 panvk_omm_test
 * 核对。另核对微贴图构建阶段落在计算子队列的阶段掩码里。 */
static void
test_omm_queries(void)
{
   static const struct {
      VkQueryType type;
      uint64_t base;
      const char *what;
   } cases[] = {
      {VK_QUERY_TYPE_MICROMAP_COMPACTED_SIZE_EXT, 0x1122334455667788ull,
       "micromap compacted size"},
      {VK_QUERY_TYPE_MICROMAP_SERIALIZATION_SIZE_EXT, 0x99aabbccddeeff00ull,
       "micromap serialization size"},
   };

#if PAN_ARCH >= 10
   CHECK((panvk_per_arch(barrier_subqueue_stages)(PANVK_SUBQUEUE_COMPUTE) &
          VK_PIPELINE_STAGE_2_MICROMAP_BUILD_BIT_EXT) != 0,
         "the compute subqueue does not cover the micromap build stage");
#endif

   env_init();

   for (unsigned c = 0; c < ARRAY_SIZE(cases); c++) {
      const VkQueryPoolCreateInfo info = {
         .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
         .queryType = cases[c].type,
         .queryCount = 2,
      };
      VkQueryPool pool = VK_NULL_HANDLE;
      struct panvk_query_pool *p;

      CHECK(panvk_query_is_micromap_property(cases[c].type),
            "%s: not classified as a micromap property query", cases[c].what);
      CHECK(panvk_per_arch(CreateQueryPool)(device_handle(), &info, NULL, &pool) ==
               VK_SUCCESS && pool != VK_NULL_HANDLE,
            "%s: the pool is not created", cases[c].what);
      if (pool == VK_NULL_HANDLE)
         continue;

      p = panvk_query_pool_from_handle(pool);
      CHECK(p->reports_per_query == 1 && p->query_stride == 8,
            "%s: %u report(s), stride %u, want 1 and 8", cases[c].what,
            p->reports_per_query, p->query_stride);

      for (uint32_t q = 0; q < 2; q++) {
         panvk_priv_mem_write(p->mem, panvk_query_offset(p, q),
                              struct panvk_query_report, report) {
            report->value = cases[c].base + q;
         }
      }

      uint8_t buf[32];
      uint64_t got[2];

      memset(buf, SENTINEL, sizeof(buf));
      const VkResult r = panvk_per_arch(GetQueryPoolResults)(
         device_handle(), pool, 0, 2, sizeof(buf), buf, 16,
         VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_PARTIAL_BIT);
      CHECK(r == VK_SUCCESS, "%s: read returns %d", cases[c].what, (int)r);
      memcpy(&got[0], buf, 8);
      memcpy(&got[1], buf + 16, 8);
      CHECK(got[0] == cases[c].base && got[1] == cases[c].base + 1,
            "%s: read %" PRIu64 " %" PRIu64 ", want %" PRIu64 " %" PRIu64,
            cases[c].what, got[0], got[1], cases[c].base, cases[c].base + 1);

      panvk_per_arch(DestroyQueryPool)(device_handle(), pool, NULL);
   }
}

/* ------------------------------------------------------------------ */

/* 用例 16：照 CTS 的读法（video.encode 的 query_with_status 那一族）
 *
 * CTS 的 VideoEncodeTestInstance 每编一帧做四步（vktVideoEncodeTests.cpp 的
 * encodeFrame 与 processQueryPoolResults）：命令缓冲上先 vkCmdResetQueryPool(池子, 0, 2)，
 * 再 vkCmdBeginQuery/vkCmdEndQuery 包住 vkCmdEncodeVideoKHR，等栅栏之后用
 *
 *    vkGetQueryPoolResults(池子, 查询 0, 1, sizeof(bytestreamWriteWithStatus),
 *                          &queryResultWithStatus, sizeof(bytestreamWriteWithStatus),
 *                          VK_QUERY_RESULT_WITH_STATUS_BIT_KHR |
 *                          VK_QUERY_RESULT_WAIT_BIT)
 *
 * 读回，池子用 VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET |
 * BYTES_WRITTEN 两位、两条查询建。bytestreamWriteWithStatus 是三个 32 位字段
 * （偏移、字节数、状态），因此 dataSize 与 stride 都是 12、不带 64 位：驱动写的是
 * 第 0、1 个槽的反馈值与第 feedback_count（= 2）个槽的状态，正好 12 字节。
 *
 * 本用例按这个形状逐帧写、逐帧读，并用前后哨兵盯住"一个字节都不多写"：12 字节之后
 * 的字节属于调用方栈上的下一个变量。
 */
static void
test_cts_query_with_status_read(void)
{
   /* 与 CTS 的 bytestreamWriteWithStatus 同布局。放在哨兵中间：驱动多写一个字节就
    * 会落到 guard 上，本用例当场报红（这是"照 CTS 的调用序列复现崩溃"的地址检查）。 */
   struct {
      uint8_t before[SENTINEL_GUARD];
      struct {
         uint32_t bitstream_offset;
         uint32_t bitstream_write;
         int32_t status;
      } result;
      uint8_t after[SENTINEL_GUARD];
   } buf;
   static const uint32_t frame_bytes[2] = {BOARD_ENC_FRAME_BYTES, 33u};
   VkQueryPool pool;

   env_init();

   pool = pool_new_encode(
      VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BUFFER_OFFSET_BIT_KHR |
         VK_VIDEO_ENCODE_FEEDBACK_BITSTREAM_BYTES_WRITTEN_BIT_KHR,
      2);

   if (pool == VK_NULL_HANDLE)
      return;

   CHECK(sizeof(buf.result) == 12,
         "the CTS result layout is %zu bytes, want 12",
         sizeof(buf.result));

   for (uint32_t frame = 0; frame < 2; frame++) {
      memset(&buf, SENTINEL, sizeof(buf));

      /* vkCmdResetQueryPool(池子, 0, 2)：清两条的可用标志，报告不动。 */
      CHECK(panvk_per_arch(query_video_reset)(pool, 0, 2) == 0,
            "frame %u: resetting the pool is refused", frame);

      /* 一帧编完：工作线程写反馈与状态，再置可用标志。 */
      store_encode(pool, 0, (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR, 0u,
                   frame_bytes[frame], 0u);

      /* CTS 的读法：一条查询、dataSize 与 stride 都是 12 字节、带 WAIT。 */
      const VkResult r = panvk_per_arch(GetQueryPoolResults)(
         device_handle(), pool, 0, 1, sizeof(buf.result), &buf.result,
         sizeof(buf.result),
         VK_QUERY_RESULT_WITH_STATUS_BIT_KHR | VK_QUERY_RESULT_WAIT_BIT);

      CHECK(r == VK_SUCCESS, "frame %u: the CTS read returns %d", frame,
            (int)r);
      CHECK(buf.result.bitstream_offset == 0u,
            "frame %u: reads bitstream offset %u, want 0", frame,
            buf.result.bitstream_offset);
      CHECK(buf.result.bitstream_write == frame_bytes[frame],
            "frame %u: reads %u written byte(s), want %u", frame,
            buf.result.bitstream_write, frame_bytes[frame]);
      CHECK(buf.result.status == (int32_t)VK_QUERY_RESULT_STATUS_COMPLETE_KHR,
            "frame %u: reads status %d, want COMPLETE (%d)", frame,
            (int)buf.result.status,
            (int)VK_QUERY_RESULT_STATUS_COMPLETE_KHR);

      for (uint32_t i = 0; i < SENTINEL_GUARD; i++) {
         CHECK(buf.before[i] == SENTINEL,
               "frame %u: byte %u before the result is 0x%x, want the sentinel "
               "0x%x (the driver wrote %zu bytes, the CTS buffer is 12)",
               frame, i, buf.before[i], SENTINEL, sizeof(buf.result));
         CHECK(buf.after[i] == SENTINEL,
               "frame %u: byte %u after the result is 0x%x, want the sentinel "
               "0x%x (the driver wrote %zu bytes, the CTS buffer is 12)",
               frame, i, buf.after[i], SENTINEL, sizeof(buf.result));
      }
   }

   pool_destroy(pool);
}

int
main(void)
{
   offline = calloc(1, sizeof(*offline));

   if (offline == NULL) {
      printf("FAIL: cannot allocate the offline device\n");
      return 1;
   }

   glsl_type_singleton_init_or_ref();

   test_create();
   test_layout_combinations();
   test_status_values();
   test_availability_and_reset();
   test_worker_queries();
   test_rejections();
   test_layout_slots();
   test_copy_status_word();
   test_copy_zero_value_pool();
   test_availability_word_and_stale_values();
   test_two_queries_by_stride();
   test_two_queries_one_unavailable();
   test_wait_past_two_seconds();
   test_omm_queries();
   test_cts_query_with_status_read();

   free(offline);
   glsl_type_singleton_decref();

   if (failures == 0)
      printf("panvk_video_enc_query: all checks passed\n");
   else
      printf("panvk_video_enc_query: %d check(s) failed\n", failures);

   return failures ? 1 : 0;
}
