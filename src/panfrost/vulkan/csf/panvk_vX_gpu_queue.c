/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifdef PAN_WDDM
/* rk3588gpu-win：vk_wddm_sync.h 带进 windows.h/d3dkmthk.h，
 * WIN32_LEAN_AND_MEAN + NOMINMAX 必须先于任何可能引入 windows.h 的头
 *（panvk_wddm_sync_glue.c 同约；本文件是 per-arch .c 非共享头，可包含） */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#endif

#include "drm-uapi/panthor_drm.h"

#include "genxml/cs_builder.h"
#include "genxml/decode.h"

#include "panvk_buffer.h"
#include "panvk_cmd_buffer.h"
#include "panvk_cmd_gs_params.h"
#include "panvk_cmd_query_ts.h"
#include "panvk_device_init.h"
#include "panvk_device_memory.h"
#include "panvk_frag_diag.h"
#include "panvk_macros.h"
#include "panvk_queue.h"
#include "panvk_tiler_oom_diag.h"
#include "panvk_utrace.h"

#include "poly/geometry.h"

#include <inttypes.h>
#include <string.h>

#include "util/bitscan.h"
#include "util/log.h"
#include "util/os_misc.h"
#include "util/os_time.h"
#include "util/stack_array.h"
#include "util/u_atomic.h"
#include "util/u_call_once.h"
#include "vk_drm_syncobj.h"
#include "vk_log.h"

#ifdef PAN_WDDM
/* rk3588gpu-win：WDDM 提交层（组/提交/组状态/tiler heap）
 * 与上下文级同步助手（顺序纪律 = waits → SubmitCommand → signals，
 * 开发板已验） */
#include <errno.h>

#include "util/log.h"
#include "util/os_time.h"

#include "vk_wddm_sync.h"
#include "panvk_keyed_mutex.h"

#include "lib/kmod/pan_wddm_kmod.h"

#include "panvk_group_state.h"
#include "panvk_submit_batch.h"

/* 分包用的每包流数上限必须与提交层的上限一致 */
static_assert(PANVK_SUBMIT_MAX_STREAMS == PAN_WDDM_MAX_GROUP_QUEUES,
              "packet limit must match the submit layer");
#endif

#define MIN_DESC_TRACEBUF_SIZE (128 * 1024)
#define DEFAULT_DESC_TRACEBUF_SIZE (2 * 1024 * 1024)
#define MIN_CS_TRACEBUF_SIZE (512 * 1024)
#define DEFAULT_CS_TRACEBUF_SIZE (2 * 1024 * 1024)

static void
finish_render_desc_ringbuf(struct panvk_gpu_queue *queue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   const bool tracing_enabled = PANVK_DEBUG(TRACE);
   struct panvk_desc_ringbuf *ringbuf = &queue->render_desc_ringbuf;

   panvk_pool_free_mem(&ringbuf->syncobj);

   if (dev->debug.decode_ctx && ringbuf->addr.dev) {
      pandecode_inject_free(dev->debug.decode_ctx, ringbuf->addr.dev,
                            ringbuf->size);
      if (!tracing_enabled)
         pandecode_inject_free(dev->debug.decode_ctx,
                               ringbuf->addr.dev + ringbuf->size,
                               ringbuf->size);
   }

   if (ringbuf->addr.dev) {
      struct pan_kmod_vm_op op = {
         .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
         .va = {
            .start = ringbuf->addr.dev,
            .size = ringbuf->size * (tracing_enabled ? 2 : 1),
         },
      };

      ASSERTED int ret =
         pan_kmod_vm_bind(dev->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1);
      assert(!ret);

      panvk_as_free(dev, ringbuf->addr.dev, ringbuf->size * 2);
   }

   if (ringbuf->addr.host) {
      ASSERTED int ret =
         pan_kmod_bo_munmap(ringbuf->bo, ringbuf->addr.host, ringbuf->size);
      assert(!ret);
   }

   pan_kmod_bo_put(ringbuf->bo);
}

static VkResult
init_render_desc_ringbuf(struct panvk_gpu_queue *queue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   const bool tracing_enabled = PANVK_DEBUG(TRACE);
   uint32_t flags =
      panvk_device_adjust_internal_bo_flags(dev, PAN_KMOD_BO_FLAG_NO_MMAP);
   struct panvk_desc_ringbuf *ringbuf = &queue->render_desc_ringbuf;
   uint64_t dev_addr = 0;
   int ret;

   if (tracing_enabled) {
      ringbuf->size = debug_get_num_option("PANVK_DESC_TRACEBUF_SIZE",
                                           DEFAULT_DESC_TRACEBUF_SIZE);
      flags |= PAN_KMOD_BO_FLAG_GPU_UNCACHED;
      assert(ringbuf->size > MIN_DESC_TRACEBUF_SIZE &&
             util_is_power_of_two_nonzero(ringbuf->size));
   } else {
      ringbuf->size = RENDER_DESC_RINGBUF_SIZE;
   }

   VkResult bo_error;

   ringbuf->bo = panvk_kmod_bo_alloc(dev, dev->kmod.vm, ringbuf->size, flags,
                                     "descriptor ring buffer", &bo_error);
   if (!ringbuf->bo)
      return panvk_kmod_errorf(
         dev, bo_error, "Failed to create a descriptor ring buffer context");

   if (!(flags & PAN_KMOD_BO_FLAG_NO_MMAP)) {
      ringbuf->addr.host =
         pan_kmod_bo_mmap(ringbuf->bo, 0, ringbuf->size, PROT_READ | PROT_WRITE,
                          MAP_SHARED, NULL);
      if (ringbuf->addr.host == MAP_FAILED)
         return panvk_kmod_errorf(dev, VK_ERROR_OUT_OF_HOST_MEMORY,
                                  "Failed to CPU map ringbuf BO");
   }

   /* We choose the alignment to guarantee that we won't ever cross a 4G
    * boundary when accessing the mapping. This way we can encode the wraparound
    * using 32-bit operations. */
   dev_addr = panvk_as_alloc(dev, ringbuf->size * 2, ringbuf->size * 2);

   if (!dev_addr)
      return panvk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                          "Failed to allocate virtual address for ringbuf BO");

   struct pan_kmod_vm_op vm_ops[] = {
      {
         .type = PAN_KMOD_VM_OP_TYPE_MAP,
         .va = {
            .start = dev_addr,
            .size = ringbuf->size,
         },
         .map = {
            .bo = ringbuf->bo,
            .bo_offset = 0,
         },
      },
      {
         .type = PAN_KMOD_VM_OP_TYPE_MAP,
         .va = {
            .start = dev_addr + ringbuf->size,
            .size = ringbuf->size,
         },
         .map = {
            .bo = ringbuf->bo,
            .bo_offset = 0,
         },
      },
   };

   /* If tracing is enabled, we keep the second part of the mapping unmapped
    * to serve as a guard region. */
   ret = pan_kmod_vm_bind(dev->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, vm_ops,
                          tracing_enabled ? 1 : ARRAY_SIZE(vm_ops));
   if (ret) {
      panvk_as_free(dev, dev_addr, ringbuf->size * 2);
      return panvk_kmod_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                               "Failed to GPU map ringbuf BO");
   }

   ringbuf->addr.dev = dev_addr;

   if (dev->debug.decode_ctx) {
      pandecode_inject_mmap(dev->debug.decode_ctx, ringbuf->addr.dev,
                            ringbuf->addr.host, ringbuf->size, NULL);
      if (!tracing_enabled)
         pandecode_inject_mmap(dev->debug.decode_ctx,
                               ringbuf->addr.dev + ringbuf->size,
                               ringbuf->addr.host, ringbuf->size, NULL);
   }

   struct panvk_pool_alloc_info alloc_info = {
      .size = sizeof(struct panvk_cs_sync32),
      .alignment = 64,
   };

   ringbuf->syncobj = panvk_pool_alloc_mem(&dev->mempools.rw, alloc_info);
   if (!panvk_priv_mem_check_alloc(ringbuf->syncobj))
      return panvk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                          "Failed to create the render desc ringbuf context");

   panvk_priv_mem_write(ringbuf->syncobj, 0, struct panvk_cs_sync32, syncobj) {
      *syncobj = (struct panvk_cs_sync32){
         .seqno = RENDER_DESC_RINGBUF_SIZE,
      };
   }

   return VK_SUCCESS;
}

static void
finish_subqueue_tracing(struct panvk_gpu_queue *queue,
                        enum panvk_subqueue_id subqueue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   struct panvk_subqueue *subq = &queue->subqueues[subqueue];

   if (subq->tracebuf.addr.dev) {
      uint64_t pgsize = panvk_get_gpu_page_size(dev);

      pandecode_inject_free(dev->debug.decode_ctx, subq->tracebuf.addr.dev,
                            subq->tracebuf.size);

      struct pan_kmod_vm_op op = {
         .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
         .va = {
            .start = subq->tracebuf.addr.dev,
            .size = subq->tracebuf.size,
         },
      };

      ASSERTED int ret =
         pan_kmod_vm_bind(dev->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1);
      assert(!ret);

      panvk_as_free(dev, subq->tracebuf.addr.dev,
                         subq->tracebuf.size + pgsize);
   }

   if (subq->tracebuf.addr.host) {
      ASSERTED int ret =
         pan_kmod_bo_munmap(subq->tracebuf.bo, subq->tracebuf.addr.host,
                            subq->tracebuf.size);
      assert(!ret);
   }

   pan_kmod_bo_put(subq->tracebuf.bo);

   vk_free(&dev->vk.alloc, subq->reg_file);
}

static VkResult
init_subqueue_tracing(struct panvk_gpu_queue *queue,
                      enum panvk_subqueue_id subqueue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   struct panvk_subqueue *subq = &queue->subqueues[subqueue];
   uint64_t dev_addr;

   if (!PANVK_DEBUG(TRACE))
      return VK_SUCCESS;

   subq->reg_file =
      vk_zalloc(&dev->vk.alloc, sizeof(uint32_t) * 256, sizeof(uint64_t),
                VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!subq->reg_file)
      return panvk_errorf(dev->vk.physical, VK_ERROR_OUT_OF_HOST_MEMORY,
                          "Failed to allocate reg file cache");

   subq->tracebuf.size = debug_get_num_option("PANVK_CS_TRACEBUF_SIZE",
                                              DEFAULT_CS_TRACEBUF_SIZE);
   assert(subq->tracebuf.size > MIN_CS_TRACEBUF_SIZE &&
          util_is_power_of_two_nonzero(subq->tracebuf.size));

   VkResult bo_error;

   subq->tracebuf.bo =
      panvk_kmod_bo_alloc(dev, dev->kmod.vm, subq->tracebuf.size,
                          PAN_KMOD_BO_FLAG_GPU_UNCACHED, "CS tracebuf",
                          &bo_error);
   if (!subq->tracebuf.bo)
      return panvk_kmod_errorf(dev, bo_error,
                               "Failed to create a CS tracebuf");

   subq->tracebuf.addr.host =
      pan_kmod_bo_mmap(subq->tracebuf.bo, 0, subq->tracebuf.size,
                       PROT_READ | PROT_WRITE, MAP_SHARED, NULL);
   if (subq->tracebuf.addr.host == MAP_FAILED) {
      subq->tracebuf.addr.host = NULL;
      return panvk_kmod_errorf(dev, VK_ERROR_OUT_OF_HOST_MEMORY,
                               "Failed to CPU map tracebuf");
   }

   /* Add a guard page. */
   uint64_t pgsize = panvk_get_gpu_page_size(dev);
   dev_addr = panvk_as_alloc(dev, subq->tracebuf.size + pgsize, pgsize);

   if (!dev_addr)
      return panvk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                          "Failed to allocate virtual address for tracebuf");

   struct pan_kmod_vm_op vm_op = {
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va = {
         .start = dev_addr,
         .size = subq->tracebuf.size,
      },
      .map = {
         .bo = subq->tracebuf.bo,
         .bo_offset = 0,
      },
   };

   /* If tracing is enabled, we keep the second part of the mapping unmapped
    * to serve as a guard region. */
   int ret =
      pan_kmod_vm_bind(dev->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &vm_op, 1);
   if (ret) {
      panvk_as_free(dev, dev_addr, subq->tracebuf.size + pgsize);
      return panvk_kmod_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                               "Failed to GPU map ringbuf BO");
   }

   subq->tracebuf.addr.dev = dev_addr;

   if (dev->debug.decode_ctx) {
      pandecode_inject_mmap(dev->debug.decode_ctx, subq->tracebuf.addr.dev,
                            subq->tracebuf.addr.host, subq->tracebuf.size,
                            NULL);
   }

   return VK_SUCCESS;
}

/* 增量渲染的诊断缓冲（panvk_tiler_oom_diag.h）。只给片元子队列建：tiler OOM 异常
 * 处理程序在片元子队列上执行。GPU 一侧不经缓存，拆队列时 CPU 直接读到处理程序
 * 写的内容；内核后端不支持这个标志时 panvk_device_adjust_internal_bo_flags 把它
 * 去掉，读到的记录可能不全。 */
static VkResult
init_subqueue_tiler_oom_diag(struct panvk_gpu_queue *queue,
                             enum panvk_subqueue_id subqueue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   struct panvk_subqueue *subq = &queue->subqueues[subqueue];

   if (subqueue != PANVK_SUBQUEUE_FRAGMENT || !PANVK_DEBUG(TILER_OOM_DIAG))
      return VK_SUCCESS;

   VkResult result = panvk_priv_bo_create_labeled(
      dev, PANVK_TILER_OOM_DIAG_SIZE,
      panvk_device_adjust_internal_bo_flags(dev, PAN_KMOD_BO_FLAG_GPU_UNCACHED),
      VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, "Tiler OOM diag", &subq->tiler_oom_diag);
   if (result != VK_SUCCESS)
      return result;

   memset(subq->tiler_oom_diag->addr.host, 0, PANVK_TILER_OOM_DIAG_SIZE);
   panvk_priv_bo_flush(subq->tiler_oom_diag, 0, PANVK_TILER_OOM_DIAG_SIZE);
   mesa_logi("panvk: tiler OOM diag enabled on queue %p: %u round(s) of %u "
             "tiler descriptor(s) at most, buffer 0x%" PRIx64 " (%u bytes)",
             (void *)queue, PANVK_TILER_OOM_DIAG_ROUNDS,
             PANVK_TILER_OOM_DIAG_MAX_TDS, subq->tiler_oom_diag->addr.dev,
             (unsigned)PANVK_TILER_OOM_DIAG_SIZE);
   return VK_SUCCESS;
}

/* 把诊断缓冲里的记录写进日志。每轮一行汇总；前 PANVK_TILER_OOM_DIAG_DETAIL_ROUNDS
 * 轮与最后一轮另写各描述符的取值（只写不全为 0 的描述符）。一轮也没有记录时不
 * 写。读法见 rk3588gpu-win/docs/vulkan/commands/graphics/troubleshooting.md。 */
#define PANVK_TILER_OOM_DIAG_DETAIL_ROUNDS 4u

static void
log_subqueue_tiler_oom_diag(struct panvk_gpu_queue *queue,
                            const struct panvk_subqueue *subq)
{
   const struct panvk_tiler_oom_diag_round *rounds =
      subq->tiler_oom_diag->addr.host;
   uint32_t round_count = 0;

   while (round_count < PANVK_TILER_OOM_DIAG_ROUNDS &&
          rounds[round_count].td_count != 0)
      round_count++;

   for (uint32_t r = 0; r < round_count; r++) {
      const struct panvk_tiler_oom_diag_round *round = &rounds[r];
      struct panvk_tiler_oom_diag_summary sum;

      panvk_tiler_oom_diag_summarize(round, &sum);
      mesa_logi("panvk: tiler OOM diag: queue %p round %u of %u: counter %u, "
                "%u tiler descriptor(s) at 0x%" PRIx64 "; at entry %u with a "
                "polygon list (first %d, last %d), %u with completed chunks, "
                "%u with a polygon list but no completed chunks; before "
                "release %u with completed chunks",
                (void *)queue, r, round_count, round->counter, round->td_count,
                round->td_base, sum.tiled, sum.first_tiled, sum.last_tiled,
                sum.entry_completed, sum.tiled_without_completed,
                sum.release_completed);

      if (r >= PANVK_TILER_OOM_DIAG_DETAIL_ROUNDS && r + 1 != round_count)
         continue;

      for (uint32_t i = 0;
           i < MIN2(round->td_count, PANVK_TILER_OOM_DIAG_MAX_TDS); i++) {
         if (!panvk_tiler_oom_diag_td_used(round, i))
            continue;
         mesa_logi("panvk: tiler OOM diag: queue %p round %u td %u: entry "
                   "polygon_list 0x%" PRIx64 " top 0x%" PRIx64 " bottom 0x%"
                   PRIx64 "; release top 0x%" PRIx64 " bottom 0x%" PRIx64,
                   (void *)queue, r, i, round->entry[i].polygon_list,
                   round->entry[i].completed_top,
                   round->entry[i].completed_bottom,
                   round->release[i].completed_top,
                   round->release[i].completed_bottom);
      }
   }
}

static void
finish_subqueue(struct panvk_gpu_queue *queue, enum panvk_subqueue_id subqueue)
{
   if (queue->subqueues[subqueue].tiler_oom_diag) {
      log_subqueue_tiler_oom_diag(queue, &queue->subqueues[subqueue]);
      panvk_priv_bo_unref(queue->subqueues[subqueue].tiler_oom_diag);
      queue->subqueues[subqueue].tiler_oom_diag = NULL;
   }
   panvk_pool_free_mem(&queue->subqueues[subqueue].context);
   panvk_pool_free_mem(&queue->subqueues[subqueue].req_resource.buf);
   panvk_pool_free_mem(&queue->subqueues[subqueue].regs_save);
   finish_subqueue_tracing(queue, subqueue);
}

/* rk3588gpu-win：这条队列的 poly heap。64 MiB 本体与一页描述符都是
 * 独立的 BO，建队列时分配、拆队列时释放（建拆配平，不走设备内存池：池的块到
 * 拆设备才释放）；描述符与本体的地址写进该队列每条子队列的上下文
 * （init_subqueue），命令流在执行时从上下文取。D3D12 在同一台内部逻辑设备上为
 * 每条命令队列建一条 GPU 队列（不经 queueCount），各持一块堆：并发画几何、细分
 * 或多边形模式时，一条队列的清零与分块不会再覆盖另一条正在读的块。设备级堆已
 * 删，原因写进 rk3588gpu-win/docs/vulkan/gs-tess-so/geometry/design.md 的"设计选择"。 */
static VkResult
init_queue_poly_heap(struct panvk_gpu_queue *queue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

   VkResult result =
      panvk_priv_bo_create(dev, PANVK_POLY_HEAP_SIZE,
                           PAN_KMOD_BO_FLAG_NO_MMAP,
                           VK_SYSTEM_ALLOCATION_SCOPE_DEVICE,
                           &queue->poly_heap.buffer);
   if (result != VK_SUCCESS)
      return result;

   result = panvk_priv_bo_create(dev, panvk_get_gpu_page_size(dev),
                                 panvk_device_adjust_internal_bo_flags(
                                    dev, PAN_KMOD_BO_FLAG_WB_MMAP),
                                 VK_SYSTEM_ALLOCATION_SCOPE_DEVICE,
                                 &queue->poly_heap.state);
   if (result != VK_SUCCESS) {
      panvk_priv_bo_unref(queue->poly_heap.buffer);
      queue->poly_heap.buffer = NULL;
      return result;
   }

   struct poly_heap *state_cpu =
      (struct poly_heap *)queue->poly_heap.state->addr.host;
   state_cpu->base = queue->poly_heap.buffer->addr.dev;
   state_cpu->bottom = 0;
   state_cpu->size = PANVK_POLY_HEAP_SIZE;
   panvk_priv_bo_flush(queue->poly_heap.state, 0, sizeof(*state_cpu));

   return VK_SUCCESS;
}

static void
cleanup_queue_poly_heap(struct panvk_gpu_queue *queue)
{
   panvk_priv_bo_unref(queue->poly_heap.state);
   panvk_priv_bo_unref(queue->poly_heap.buffer);
}

static VkResult
init_utrace(struct panvk_gpu_queue *queue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);
   VkResult result;

   const struct vk_sync_type *sync_type = phys_dev->sync_types[0];
#ifdef PAN_WDDM
   /* rk3588gpu-win：Win 的 sync_types[0] = vk_wddm_sync 时间线
    *（panvk_physical_device.c 注册顺序），不是 drm_syncobj */
   assert(sync_type && (sync_type->features & VK_SYNC_FEATURE_TIMELINE));
#else
   assert(sync_type && vk_sync_type_is_drm_syncobj(sync_type) &&
          (sync_type->features & VK_SYNC_FEATURE_TIMELINE));
#endif

   result = vk_sync_create(&dev->vk, sync_type, VK_SYNC_IS_TIMELINE, 0,
                           &queue->utrace.sync);
   if (result != VK_SUCCESS)
      return result;

   queue->utrace.next_value = 1;

   return VK_SUCCESS;
}

static uint32_t
get_resource_mask(enum panvk_subqueue_id subqueue)
{
   switch (subqueue) {
   case PANVK_SUBQUEUE_VERTEX_TILER:
      return CS_IDVS_RES | CS_TILER_RES;
   case PANVK_SUBQUEUE_FRAGMENT:
      return CS_FRAG_RES;
   case PANVK_SUBQUEUE_COMPUTE:
      return CS_COMPUTE_RES;
   default:
      UNREACHABLE("Unknown subqueue");
   }
}

/* rk3588gpu-win：几何各段、软件顶点着色器、统计与按字节数绘制的预编译内核都在
 * 顶点/分块命令流上发计算。这几项能力都随 geometryShader 一起开关，所以只有报
 * geometryShader 的设备，这条子队列才可能追加计算资源。
 *
 * rk3588gpu-win：追加要真的写进提交的 REQ_RESOURCE 流。此前只改了记账
 * 的掩码，流里仍只申请 IDVS 与分块，RUN_COMPUTE 一直等不到计算资源，第一次几何
 * 绘制就卡住。现在 init_subqueue 为这条子队列多录一条带计算资源的流，提交时按
 * 掩码选。 */
static uint32_t
get_optional_resource_mask(const struct panvk_physical_device *phys_dev,
                           enum panvk_subqueue_id subqueue)
{
   if (subqueue == PANVK_SUBQUEUE_VERTEX_TILER &&
       phys_dev->vk.supported_features.geometryShader)
      return CS_COMPUTE_RES;

   return 0;
}

/* 一条子队列的 REQ_RESOURCE 流最多两条（只申请 base；再加 optional），各占
 * 64 字节：内核要求流的起点 64 字节对齐。 */
#define REQ_RESOURCE_STREAM_STRIDE 64

static uint64_t
get_req_resource_stream_addr(const struct panvk_physical_device *phys_dev,
                             const struct panvk_subqueue *subq,
                             enum panvk_subqueue_id subqueue)
{
   uint32_t optional = get_optional_resource_mask(phys_dev, subqueue);

   return subq->req_resource.cs_buffer_addr +
          REQ_RESOURCE_STREAM_STRIDE *
             panvk_req_resource_stream_index(subq->req_resource.mask, optional);
}

/* rk3588gpu-win：RK_VK_QUEUE_DIAG=1 时，每次有子队列要申请资源的提交写一行日志：哪条
 * 子队列、命令流用到的资源、提交前已持有的、这次申请的掩码、选中的 REQ_RESOURCE
 * 流的编号与地址。掩码的位：1 计算、2 片元、4 分块、8 IDVS，与内核日志里
 * CS_STATUS_REQ_RESOURCE 的位相同，两边可以直接对照。缺省不写。每个进程最多写
 * PANVK_QUEUE_DIAG_MAX_LINES 行，到上限时再写一行说明，之后不写。 */
#define PANVK_QUEUE_DIAG_MAX_LINES 256

static bool queue_diag_enabled;
static util_once_flag queue_diag_once = UTIL_ONCE_FLAG_INIT;
static uint32_t queue_diag_lines;

static void
queue_diag_init(void)
{
   const char *env = os_get_option("RK_VK_QUEUE_DIAG");

   queue_diag_enabled = env != NULL && strcmp(env, "1") == 0;
   if (queue_diag_enabled) {
      mesa_logi("panvk: RK_VK_QUEUE_DIAG=1: each submit that requests "
                "resources for a subqueue logs the mask and the REQ_RESOURCE "
                "stream it runs (first %u lines)",
                PANVK_QUEUE_DIAG_MAX_LINES);
   } else if (env != NULL && env[0] != '\0' && strcmp(env, "0") != 0) {
      mesa_logw("panvk: RK_VK_QUEUE_DIAG=\"%s\" ignored: only 0 and 1 are "
                "accepted", env);
   }
}

static void
queue_diag_req_resource(const struct panvk_physical_device *phys_dev,
                        const struct panvk_gpu_queue *queue,
                        const struct panvk_subqueue *subq,
                        enum panvk_subqueue_id subqueue, uint32_t used,
                        uint32_t held, uint32_t base, uint32_t optional)
{
   util_call_once(&queue_diag_once, queue_diag_init);
   if (!queue_diag_enabled)
      return;

   const uint32_t line = p_atomic_inc_return(&queue_diag_lines);

   if (line > PANVK_QUEUE_DIAG_MAX_LINES) {
      if (line == PANVK_QUEUE_DIAG_MAX_LINES + 1)
         mesa_logi("panvk: queue diag: %u lines written, no more "
                   "REQ_RESOURCE lines from this process",
                   PANVK_QUEUE_DIAG_MAX_LINES);
      return;
   }

   mesa_logi("panvk: queue diag #%u: queue %p subqueue %u requests resources "
             "0x%x (stream uses 0x%x, held before 0x%x, base 0x%x, optional "
             "0x%x): REQ_RESOURCE stream %u at 0x%" PRIx64,
             line, (const void *)queue, (unsigned)subqueue,
             subq->req_resource.mask, used, held, base, optional,
             panvk_req_resource_stream_index(subq->req_resource.mask, optional),
             get_req_resource_stream_addr(phys_dev, subq, subqueue));
}

#ifdef PAN_WDDM
/* rk3588gpu-win：提交前在 GPU 侧等分页点。vm_bind（MAP/MakeResident）不再 CPU
 * 等分页 fence（lib/kmod 只记最大点），本批流引用的 BO 映射在 SubmitCommand
 * 之前等生效——WDK d3dukmdt.h：分页 fence 是"提交使用这些资源的命令
 * 之前"要同步的点。查询回 false（没有点/已完成/TDR 饱和）时零内核调用。
 * 0 = 不用等或等已排上；负值 = WaitFromGpu 失败（-ENODEV 等） */
static int
panvk_gpu_queue_wait_paging(const struct panvk_device *dev,
                            uint32_t group_handle)
{
   struct pan_wddm_fence paging_fence;
   uint64_t paging_point = 0;

   if (!pan_wddm_kmod_vm_paging_point(dev->kmod.vm, &paging_fence,
                                      &paging_point))
      return 0;

   return pan_wddm_fence_wait_from_gpu(dev->kmod.dev, group_handle, 1,
                                       &paging_fence, &paging_point);
}
#endif

static VkResult
init_subqueue(struct panvk_gpu_queue *queue, enum panvk_subqueue_id subqueue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   struct panvk_subqueue *subq = &queue->subqueues[subqueue];
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(queue->vk.base.device->physical);

   VkResult result = init_subqueue_tracing(queue, subqueue);
   if (result != VK_SUCCESS)
      return result;

   result = init_subqueue_tiler_oom_diag(queue, subqueue);
   if (result != VK_SUCCESS)
      return result;

   struct panvk_pool_alloc_info alloc_info;

   if (dev->dump_region_size[subqueue]) {
      alloc_info.size = dev->dump_region_size[subqueue];
      alloc_info.alignment = sizeof(uint32_t);
      subq->regs_save = panvk_pool_alloc_mem(&dev->mempools.rw, alloc_info);
      if (!panvk_priv_mem_check_alloc(subq->regs_save)) {
         return panvk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                             "Failed to allocate register save area");
      }
   }

   /* When tracing is enabled, we want to use a non-cached pool, so can get
    * up-to-date context even if the CS crashed in the middle. */
   struct panvk_pool *mempool =
      PANVK_DEBUG(TRACE) ? &dev->mempools.rw_nc : &dev->mempools.rw;

   /* rk3588gpu-win：能追加资源的子队列录两条流，0 号只申请 base，
    * 1 号再加 optional，提交时由 get_req_resource_stream_addr 选。其它子队列
    * 只录 0 号，分配与原来一样是 8 字节。 */
   const uint32_t optional = get_optional_resource_mask(phys_dev, subqueue);
   const unsigned stream_count = optional ? 2 : 1;

   alloc_info.size =
      (stream_count - 1) * REQ_RESOURCE_STREAM_STRIDE + sizeof(uint64_t);
   alloc_info.alignment = REQ_RESOURCE_STREAM_STRIDE;
   subq->req_resource.buf = panvk_pool_alloc_mem(mempool, alloc_info);
   if (!panvk_priv_mem_check_alloc(subq->req_resource.buf))
      return panvk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                          "Failed to create a req_resource buffer");

   const struct drm_panthor_csif_info *csif_info =
      panthor_kmod_get_csif_props(dev->kmod.dev);
   struct cs_builder_conf conf = {
      .nr_registers = csif_info->cs_reg_count,
      .nr_kernel_registers = MAX2(csif_info->unpreserved_cs_reg_count, 4),
      .ls_sb_slot = SB_ID(LS),
   };

   for (unsigned i = 0; i < stream_count; i++) {
      const uint32_t offset = i * REQ_RESOURCE_STREAM_STRIDE;
      struct cs_builder b;
      struct cs_buffer root_cs = {
         .cpu = (uint64_t *)((uint8_t *)panvk_priv_mem_host_addr(
                                subq->req_resource.buf) +
                             offset),
         .gpu = panvk_priv_mem_dev_addr(subq->req_resource.buf) + offset,
         .capacity = 1,
      };

      cs_builder_init(&b, &conf, root_cs);
      cs_req_res(&b, get_resource_mask(subqueue) | (i ? optional : 0));
      cs_end(&b);
      assert(cs_is_valid(&b));
      if (i == 0) {
         subq->req_resource.cs_buffer_size = cs_root_chunk_size(&b);
         subq->req_resource.cs_buffer_addr = cs_root_chunk_gpu_addr(&b);
      }
      /* 两条流一样长，提交时共用 cs_buffer_size。 */
      assert(cs_root_chunk_size(&b) == subq->req_resource.cs_buffer_size);
      cs_builder_fini(&b);
      panvk_priv_mem_flush(subq->req_resource.buf, offset,
                           subq->req_resource.cs_buffer_size);
   }

   alloc_info.size = sizeof(struct panvk_cs_subqueue_context);
   alloc_info.alignment = 64;

   subq->context = panvk_pool_alloc_mem(mempool, alloc_info);
   if (!panvk_priv_mem_check_alloc(subq->context))
      return panvk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                          "Failed to create a queue context");

   panvk_priv_mem_write(subq->context, 0, struct panvk_cs_subqueue_context,
                        cs_ctx) {
      *cs_ctx = (struct panvk_cs_subqueue_context){
         .syncobjs = panvk_priv_mem_dev_addr(queue->syncobjs),
         .debug.tracebuf.cs = subq->tracebuf.addr.dev,
#if PAN_ARCH == 10
         /* On the VT/COMPUTE queue, the first iter_sb will skipped since
          * cs_next_iter_sb() is called before the first use, but that's okay,
          * because the next slot will be equally free, and the skipped one will
          * be re-used at some point.
          * On the fragment queue, we increment the iterator when the
          * FINISH_FRAGMENT job is issued, which is why we need this value
          * to point to a valid+free scoreboard from the start.
          */
         .iter_sb = SB_ITER(0),
#endif
         .reg_dump_addr = panvk_priv_mem_dev_addr(subq->regs_save),
         /* rk3588gpu-win：本队列的 poly heap 两个地址，命令流在执行
          * 时从子队列上下文装载。 */
         .poly_heap_state = queue->poly_heap.state->addr.dev,
         .poly_heap_buffer = queue->poly_heap.buffer->addr.dev,
      };

      if (subqueue != PANVK_SUBQUEUE_COMPUTE) {
         cs_ctx->render.tiler_heap =
            panvk_priv_mem_dev_addr(queue->tiler_heap.desc);
         /* Our geometry buffer comes 4k after the tiler heap, and we encode the
          * size in the lower 12 bits so the address can be copied directly
          * to the tiler descriptors. */
         cs_ctx->render.geom_buf =
            (cs_ctx->render.tiler_heap + 4096) | (PANVK_CSF_GEOM_BUF_SIZE >> 12);

         /* Initialize the ringbuf */
         cs_ctx->render.desc_ringbuf = (struct panvk_cs_desc_ringbuf){
            .syncobj =
               panvk_priv_mem_dev_addr(queue->render_desc_ringbuf.syncobj),
            .ptr = queue->render_desc_ringbuf.addr.dev,
            .pos = 0,
         };
      }

      if (subq->tiler_oom_diag) {
         const uint64_t diag = subq->tiler_oom_diag->addr.dev;

         cs_ctx->tiler_oom_ctx.diag_rounds_left = PANVK_TILER_OOM_DIAG_ROUNDS;
         cs_ctx->tiler_oom_ctx.diag_next = diag;
         cs_ctx->tiler_oom_ctx.diag_release =
            diag + PANVK_TILER_OOM_DIAG_TRASH_OFFSET;
         cs_ctx->tiler_oom_ctx.diag_trash =
            diag + PANVK_TILER_OOM_DIAG_TRASH_OFFSET;
      }
   }

   struct cs_builder b;
   struct cs_buffer root_cs;

   /* We use the geometry buffer for our temporary CS buffer. */
   root_cs = (struct cs_buffer){
      .cpu = panvk_priv_mem_host_addr(queue->tiler_heap.desc) + 4096,
      .gpu = panvk_priv_mem_dev_addr(queue->tiler_heap.desc) + 4096,
      .capacity = PANVK_CSF_GEOM_BUF_SIZE / sizeof(uint64_t),
   };
   conf = (struct cs_builder_conf){
      .nr_registers = csif_info->cs_reg_count,
      .nr_kernel_registers = MAX2(csif_info->unpreserved_cs_reg_count, 4),
      .ls_sb_slot = SB_ID(LS),
   };

   assert(panvk_priv_mem_dev_addr(queue->tiler_heap.desc) != 0);

   cs_builder_init(&b, &conf, root_cs);
   /* Pass the context. */
   cs_move64_to(&b, cs_subqueue_ctx_reg(&b),
                panvk_priv_mem_dev_addr(subq->context));

   /* Intialize scoreboard slots used for asynchronous operations. */
#if PAN_ARCH >= 11
   cs_set_state_imm32(&b, MALI_CS_SET_STATE_TYPE_SB_SEL_ENDPOINT, SB_ITER(0));
   cs_set_state_imm32(&b, MALI_CS_SET_STATE_TYPE_SB_MASK_WAIT, SB_WAIT_ITER(0));
   cs_set_state_imm32(&b, MALI_CS_SET_STATE_TYPE_SB_SEL_OTHER, SB_ID(LS));
   cs_set_state_imm32(&b, MALI_CS_SET_STATE_TYPE_SB_SEL_DEFERRED,
                      SB_ID(DEFERRED_SYNC));
   cs_set_state_imm32(&b, MALI_CS_SET_STATE_TYPE_SB_MASK_STREAM,
                      dev->csf.sb.all_iters_mask & ~SB_WAIT_ITER(0));
#else
   cs_set_scoreboard_entry(&b, SB_ITER(0), SB_ID(LS));
#endif

   /* We do greater than test on sync objects, and given the reference seqno
    * registers are all zero at init time, we need to initialize all syncobjs
    * with a seqno of one. */
   panvk_priv_mem_write(queue->syncobjs,
                        subqueue * sizeof(struct panvk_cs_sync64),
                        struct panvk_cs_sync64, syncobj) {
      syncobj->seqno = 1;
   }

   if (subqueue != PANVK_SUBQUEUE_COMPUTE) {
      struct cs_index heap_ctx_addr = cs_scratch_reg64(&b, 0);

      /* Pre-set the heap context on the vertex-tiler/fragment queues. */
      cs_move64_to(&b, heap_ctx_addr, queue->tiler_heap.context.dev_addr);
      cs_heap_set(&b, heap_ctx_addr);
   }
   cs_end(&b);

   assert(cs_is_valid(&b));

   panvk_priv_mem_flush(queue->tiler_heap.desc, 4096, cs_root_chunk_size(&b));

   /* rk3588gpu-win：流地址/大小先存本地变量，pandecode 块两分支共用 */
   uint64_t init_stream_addr = cs_root_chunk_gpu_addr(&b);
   uint32_t init_stream_size = cs_root_chunk_size(&b);

#ifdef PAN_WDDM
   /* rk3588gpu-win：init CS = 一条流
    * group_submit → gpu_signal 内部时间线新点 → CPU vk_sync_wait 等该点
    * */
   struct pan_wddm_queue_stream init_stream = {
      .stream_addr = init_stream_addr,
      .queue_index = subqueue,
      .stream_size = init_stream_size,
   };
#else
   struct drm_panthor_sync_op syncop = {
      .flags =
         DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ | DRM_PANTHOR_SYNC_OP_SIGNAL,
      .handle = queue->syncobj_handle,
      .timeline_value = 0,
   };
   struct drm_panthor_queue_submit qsubmit = {
      .queue_index = subqueue,
      .stream_size = init_stream_size,
      .stream_addr = init_stream_addr,
      .latest_flush = panthor_kmod_get_flush_id(dev->kmod.dev),
      .syncs = DRM_PANTHOR_OBJ_ARRAY(1, &syncop),
   };
   struct drm_panthor_group_submit gsubmit = {
      .group_handle = queue->group_handle,
      .queue_submits = DRM_PANTHOR_OBJ_ARRAY(1, &qsubmit),
   };
#endif

   cs_builder_fini(&b);

   pan_kmod_flush_bo_map_syncs(dev->kmod.dev);

#ifdef PAN_WDDM
   /* TDR 窗口里（-ENODEV = DEVICE_REMOVED、fence 饱和
    * UINT64_MAX → DEVICE_LOST）原样上抛 VK_ERROR_DEVICE_LOST
    *（vkCreateDevice 允许回它），应用才知道该重建设备；内存不足同样原样
    * 上抛；其它失败仍 INITIALIZATION_FAILED（开发板专项：
    * 之前一律改写成 INITIALIZATION_FAILED，vkcompute -r 不走重建）。三处的
    * 错误码都由 panvk_device_init.h 的两张表给出，不各自改写。 */
   /* rk3588gpu-win：init CS 的流刚经 vm_bind 映射（分页可能未完成），先在
    * GPU 侧等分页点再提交（建队列路径，一次性，不在提交/Flush 热路径上） */
   int ret = panvk_gpu_queue_wait_paging(dev, queue->group_handle);
   if (!ret)
      ret = pan_wddm_kmod_group_submit(dev->kmod.dev, queue->group_handle, 1,
                                       &init_stream);
   /* 以下三处失败时，内核设备已移除而返回值不是 -ENODEV / VK_ERROR_DEVICE_LOST
    * 的情况由 panvk_kmod_errorf 查出，同样报设备丢失。 */
   if (ret)
      return panvk_kmod_errorf(
         dev, panvk_kmod_ret_to_result(ret),
         "Failed to initialized subqueue (group_submit: %d)", ret);

   VkResult sres =
      vk_wddm_sync_gpu_signal(queue->group_handle, queue->internal_sync,
                              ++queue->internal_point);
   if (sres != VK_SUCCESS)
      return panvk_kmod_errorf(dev, panvk_create_step_result(sres),
                               "Failed to signal the init CS fence (%d)", sres);

   sres = vk_sync_wait(&dev->vk, queue->internal_sync, queue->internal_point,
                       VK_SYNC_WAIT_COMPLETE, OS_TIMEOUT_INFINITE);
   if (sres != VK_SUCCESS)
      return panvk_kmod_errorf(dev, panvk_create_step_result(sres),
                               "Failed to wait for the init CS fence (%d)", sres);
#else
   int ret = pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_PANTHOR_GROUP_SUBMIT,
                            &gsubmit);
   if (ret)
      return panvk_errorf(dev->vk.physical, VK_ERROR_INITIALIZATION_FAILED,
                          "Failed to initialized subqueue: %m");

   ret = drmSyncobjWait(dev->drm_fd, &queue->syncobj_handle, 1, INT64_MAX, 0,
                        NULL);
   if (ret)
      return panvk_errorf(dev->vk.physical, VK_ERROR_INITIALIZATION_FAILED,
                          "SyncobjWait failed: %m");

   drmSyncobjReset(dev->drm_fd, &queue->syncobj_handle, 1);
#endif

   if (PANVK_DEBUG(TRACE)) {
      pandecode_user_msg(dev->debug.decode_ctx, "Init subqueue %d binary\n\n",
                         subqueue);
      pandecode_cs_binary(dev->debug.decode_ctx, init_stream_addr,
                          init_stream_size,
                          phys_dev->kmod.dev->props.gpu_id);
   }

   return VK_SUCCESS;
}

static void
cleanup_queue(struct panvk_gpu_queue *queue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++)
      finish_subqueue(queue, i);

   if (queue->utrace.sync)
      vk_sync_destroy(&dev->vk, queue->utrace.sync);

   finish_render_desc_ringbuf(queue);

   panvk_pool_free_mem(&queue->syncobjs);
}

static VkResult
init_queue(struct panvk_gpu_queue *queue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   VkResult result;

   /* 队列进度账本与 prelude 回收表显式初始化（不依赖将来分配方式保持清零）。 */
   panvk_queue_progress_init(&queue->progress);
   list_inithead(&queue->prelude.retired);
#ifdef PAN_WDDM
   queue->prelude.point = 0;
#else
   memset(queue->prelude.points, 0, sizeof(queue->prelude.points));
#endif

   /* 上板实验 frag_plist_snap（panvk_frag_diag.h）：标志打开时这块分配加长到能放下
    * frag_diag 之后的快照头与 8 个槽，并写头；关时大小与内容都与没有这个标志时
    * 相同。 */
   bool plist_snap = false;
   bool start_delay = false;
#ifdef PAN_WDDM
   const uint32_t coh_diag = pan_wddm_kmod_coherency_diag(dev->kmod.dev);

   plist_snap = (coh_diag & PAN_WDDM_COHERENCY_DIAG_FRAG_PLIST_SNAP) != 0;
   /* 快照的对照空转（frag_start_delay）用同一块内存与同样的大小；与快照同开时
    * 只做快照 */
   start_delay = !plist_snap &&
                 (coh_diag & PAN_WDDM_COHERENCY_DIAG_FRAG_START_DELAY) != 0;
#endif

   const size_t syncobjs_size =
      ALIGN_POT(sizeof(struct panvk_cs_sync64), 64) * PANVK_SUBQUEUE_COUNT;
   struct panvk_pool_alloc_info alloc_info = {
      .size = (plist_snap || start_delay) ? PANVK_FRAG_SYNCOBJS_ALLOC
                                          : syncobjs_size,
      .alignment = 64,
   };

   queue->syncobjs = panvk_pool_alloc_mem(&dev->mempools.rw, alloc_info);
   if (!panvk_priv_mem_check_alloc(queue->syncobjs))
      return panvk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                          "Failed to allocate subqueue sync objects");

   /* 片元一侧的诊断记录（panvk_frag_diag.h）占这块分配里同步对象之后的一行：
    * 同步对象按 16 字节一个排在前面，不得伸进这一行；这一行不得超出分配。建队列
    * 时清零，诊断标志关时它一直是 0，KMD 的转储读到的也是 0。 */
   static_assert(PANVK_SUBQUEUE_COUNT * sizeof(struct panvk_cs_sync64) <=
                    PANVK_FRAG_DIAG_OFFSET,
                 "the sync objects must end before the frag_diag line");
   static_assert(PANVK_FRAG_DIAG_OFFSET + sizeof(struct panvk_frag_diag) <=
                    ALIGN_POT(sizeof(struct panvk_cs_sync64), 64) *
                       PANVK_SUBQUEUE_COUNT,
                 "the frag_diag line must fit in the sync object allocation");
   panvk_priv_mem_write(queue->syncobjs, PANVK_FRAG_DIAG_OFFSET,
                        struct panvk_frag_diag, diag) {
      memset(diag, 0, sizeof(*diag));
   }
   if (plist_snap || start_delay) {
      panvk_priv_mem_write_array(queue->syncobjs, PANVK_FRAG_PLIST_SNAP_SLOT0,
                                 struct panvk_frag_plist_snap_slot,
                                 PANVK_FRAG_PLIST_SNAP_SLOTS, slot) {
         memset(slot, 0, sizeof(*slot) * PANVK_FRAG_PLIST_SNAP_SLOTS);
      }
      panvk_priv_mem_write(queue->syncobjs, PANVK_FRAG_PLIST_SNAP_OFFSET,
                           struct panvk_frag_plist_snap_hdr, hdr) {
         memset(hdr, 0, sizeof(*hdr));
         hdr->magic = plist_snap ? PANVK_FRAG_PLIST_SNAP_MAGIC
                                 : PANVK_FRAG_START_DELAY_MAGIC;
         hdr->slots = PANVK_FRAG_PLIST_SNAP_SLOTS;
         hdr->slot_bytes = sizeof(struct panvk_frag_plist_snap_slot);
      }
   }

   result = init_render_desc_ringbuf(queue);
   if (result != VK_SUCCESS)
      goto err_cleanup_queue;

   result = init_utrace(queue);
   if (result != VK_SUCCESS)
      goto err_cleanup_queue;

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      result = init_subqueue(queue, i);
      if (result != VK_SUCCESS)
         goto err_cleanup_queue;
   }

   if (PANVK_DEBUG(TRACE))
      pandecode_next_frame(dev->debug.decode_ctx);

   return VK_SUCCESS;

err_cleanup_queue:
   cleanup_queue(queue);
   return result;
}

/* rk3588gpu-win：组优先级类型按平台分——Win 收 PAN_KMOD_GROUP_ALLOW_PRIORITY_*
 * 单值位（pan_kmod.h；pan_wddm_kmod.h：LOW/MEDIUM →
 * RKG_CTX_PRIO_* 同值，HIGH/RT 原值透传、KMD 回 ACCESS_DENIED → 降级重试） */
#ifdef PAN_WDDM
typedef enum pan_kmod_group_allow_priority_flags panvk_group_priority;
#else
typedef enum drm_panthor_group_priority panvk_group_priority;
#endif

static panvk_group_priority
get_group_priority(const VkDeviceQueueCreateInfo *create_info)
{
   const VkDeviceQueueGlobalPriorityCreateInfoKHR *priority_info =
      vk_find_struct_const(create_info->pNext,
                           DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR);
   const VkQueueGlobalPriorityKHR priority =
      priority_info ? priority_info->globalPriority
                    : VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR;

   switch (priority) {
   case VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR:
#ifdef PAN_WDDM
      return PAN_KMOD_GROUP_ALLOW_PRIORITY_LOW;
#else
      return PANTHOR_GROUP_PRIORITY_LOW;
#endif
   case VK_QUEUE_GLOBAL_PRIORITY_MEDIUM_KHR:
#ifdef PAN_WDDM
      return PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM;
#else
      return PANTHOR_GROUP_PRIORITY_MEDIUM;
#endif
   case VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR:
#ifdef PAN_WDDM
      return PAN_KMOD_GROUP_ALLOW_PRIORITY_HIGH;
#else
      return PANTHOR_GROUP_PRIORITY_HIGH;
#endif
   case VK_QUEUE_GLOBAL_PRIORITY_REALTIME_KHR:
#ifdef PAN_WDDM
      return PAN_KMOD_GROUP_ALLOW_PRIORITY_REALTIME;
#else
      return PANTHOR_GROUP_PRIORITY_REALTIME;
#endif
   default:
      UNREACHABLE("Invalid global priority");
   }
}

#ifdef PAN_WDDM
static VkResult
create_group(struct panvk_gpu_queue *queue, panvk_group_priority group_priority)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(queue->vk.base.device->physical);

   STATIC_ASSERT(PANVK_SUBQUEUE_COUNT <= PAN_WDDM_MAX_GROUP_QUEUES);

   /* params = Linux 分支填 drm_panthor_group_create 的那组值
    * */
   struct pan_wddm_group_params params = {
      .group_priority = group_priority,
      .queue_count = PANVK_SUBQUEUE_COUNT,
      .compute_mask = phys_dev->compute_core_mask,
      .fragment_mask = phys_dev->fragment_core_mask,
      .tiler_mask = 1,
      .max_compute_cores = util_bitcount64(phys_dev->compute_core_mask),
      .max_fragment_cores = util_bitcount64(phys_dev->fragment_core_mask),
      .max_tiler_cores = 1,
   };
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      params.queues[i].priority = 1;
      params.queues[i].ringbuf_size = 64 * 1024;
   }

   int ret = pan_wddm_kmod_group_create(dev->kmod.dev, &params,
                                        &queue->group_handle);
   if (ret == -EACCES &&
       group_priority != PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM) {
      /* HIGH/RT 被 KMD 拒（wddm.h）→ 降 MEDIUM 重试一次
       *（-EACCES 归 4b 降级，kmod 层不代劳） */
      mesa_logw("panvk: group priority 0x%x denied by KMD, retrying MEDIUM",
                group_priority);
      params.group_priority = PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM;
      ret = pan_wddm_kmod_group_create(dev->kmod.dev, &params,
                                       &queue->group_handle);
   }

   /* -ENODEV = DEVICE_REMOVED。返回别的值而内核设备
    * 已移除时，由 panvk_kmod_errorf 查出，同样报设备丢失。-ENOMEM 是内核驱动
    * 分不出组的命令环或同步对象，报设备内存不足。 */
   if (ret == -ENODEV)
      return panvk_kmod_errorf(
         dev, VK_ERROR_DEVICE_LOST,
         "Device removed when creating a scheduling group");
   if (ret)
      return panvk_kmod_errorf(
         dev, panvk_kmod_ret_to_result(ret),
         "Failed to create a scheduling group (priority 0x%x, %u queues, "
         "ring %u bytes each, kmod ret %d)",
         (unsigned)params.group_priority, (unsigned)params.queue_count,
         (unsigned)params.queues[0].ringbuf_size, ret);

   return VK_SUCCESS;
}
#else
static VkResult
create_group(struct panvk_gpu_queue *queue, panvk_group_priority group_priority)
{
   const struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(queue->vk.base.device->physical);

   struct drm_panthor_queue_create qc[] = {
      [PANVK_SUBQUEUE_VERTEX_TILER] =
         {
            .priority = 1,
            .ringbuf_size = 64 * 1024,
         },
      [PANVK_SUBQUEUE_FRAGMENT] =
         {
            .priority = 1,
            .ringbuf_size = 64 * 1024,
         },
      [PANVK_SUBQUEUE_COMPUTE] =
         {
            .priority = 1,
            .ringbuf_size = 64 * 1024,
         },
   };

   struct drm_panthor_group_create gc = {
      .compute_core_mask = phys_dev->compute_core_mask,
      .fragment_core_mask = phys_dev->fragment_core_mask,
      .tiler_core_mask = 1,
      .max_compute_cores = util_bitcount64(phys_dev->compute_core_mask),
      .max_fragment_cores = util_bitcount64(phys_dev->fragment_core_mask),
      .max_tiler_cores = 1,
      .priority = group_priority,
      .queues = DRM_PANTHOR_OBJ_ARRAY(ARRAY_SIZE(qc), qc),
      .vm_id = pan_kmod_vm_handle(dev->kmod.vm),
   };

   int ret = pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_PANTHOR_GROUP_CREATE, &gc);
   if (ret)
      return panvk_errorf(dev, VK_ERROR_INITIALIZATION_FAILED,
                          "Failed to create a scheduling group");

   queue->group_handle = gc.group_handle;
   return VK_SUCCESS;
}
#endif

static void
destroy_group(struct panvk_gpu_queue *queue)
{
   const struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

#ifdef PAN_WDDM
   /* rk3588gpu-win：= D3DKMTDestroyContext（pan_wddm_kmod.h；
    * 失败只 mesa_loge，无回滚可做） */
   pan_wddm_kmod_group_destroy(dev->kmod.dev, queue->group_handle);
#else
   struct drm_panthor_group_destroy gd = {
      .group_handle = queue->group_handle,
   };

   ASSERTED int ret =
      pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_PANTHOR_GROUP_DESTROY, &gd);
   assert(!ret);
#endif
}

#ifdef PAN_WDDM
/* 建 tiler 堆失败的次数。发布构建里 panvk_errorf 的文字只交给应用登记的调试
 * 回调，不进标准错误，所以原因另写一行：进程里第一次写全，之后只计数。 */
static uint32_t tiler_heap_fail_count;

static void
log_tiler_heap_failure(const struct pan_wddm_tiler_heap_params *thp, int ret,
                       VkResult result)
{
   const uint32_t n = p_atomic_inc_return(&tiler_heap_fail_count);

   if (n == 1)
      mesa_loge("panvk: tiler heap not created (chunk size %u, initial chunks "
                "%u, max chunks %u, kmod ret %d); vkCreateDevice returns "
                "VkResult %d; later occurrences of this reason are only "
                "counted",
                (unsigned)thp->chunk_size, (unsigned)thp->initial_chunks,
                (unsigned)thp->max_chunks, ret, (int)result);
   else if (n % 64 == 0)
      mesa_loge("panvk: tiler heap creation failed %u times", n);
}
#endif

static VkResult
init_tiler(struct panvk_gpu_queue *queue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   const struct panvk_physical_device *phys_dev =
      to_panvk_physical_device(dev->vk.physical);
   struct panvk_tiler_heap *tiler_heap = &queue->tiler_heap;
   VkResult result;

   /* We allocate the tiler heap descriptor and geometry buffer in one go,
    * so we can pass it through a single 64-bit register to the VERTEX_TILER
    * command streams. */
   struct panvk_pool_alloc_info alloc_info = {
      .size = PANVK_CSF_GEOM_BUF_SIZE + 4096,
      .alignment = 4096,
   };

   tiler_heap->desc = panvk_pool_alloc_mem(&dev->mempools.rw, alloc_info);
   if (!panvk_priv_mem_check_alloc(tiler_heap->desc)) {
      result = panvk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY,
                            "Failed to create a tiler heap context");
      goto err_free_desc;
   }

   tiler_heap->chunk_size = phys_dev->csf.tiler.chunk_size;

#ifdef PAN_WDDM
   /* rk3588gpu-win：Escape 0xC0B（vm_id 无对应由
    * kmod 层填 0）；出参三值 = handle / heap ctx VA / 首 chunk VA */
   struct pan_wddm_tiler_heap_params thp = {
      .chunk_size = tiler_heap->chunk_size,
      .initial_chunks = phys_dev->csf.tiler.initial_chunks,
      .max_chunks = phys_dev->csf.tiler.max_chunks,
      .target_in_flight = 65535,
   };
   struct pan_wddm_tiler_heap_info thi = {0};

   int ret = pan_wddm_kmod_tiler_heap_create(dev->kmod.dev, &thp, &thi);
   if (ret) {
      /* 内核设备已移除时报设备丢失，应用才知道应当销毁重建：返回 -ENODEV 的
       * 直接按丢失报，返回别的值的由 panvk_kmod_errorf 查出。-ENOMEM 是内核
       * 驱动分不出初始块（本进程的内核对象地址预留区或内存用尽），报设备
       * 内存不足。 */
      result = panvk_kmod_errorf(
         dev, panvk_kmod_ret_to_result(ret),
         "Failed to create a tiler heap context (chunk size %u, initial "
         "chunks %u, max chunks %u, kmod ret %d)",
         (unsigned)thp.chunk_size, (unsigned)thp.initial_chunks,
         (unsigned)thp.max_chunks, ret);
      log_tiler_heap_failure(&thp, ret, result);
      goto err_free_desc;
   }

   tiler_heap->context.handle = thi.handle;
   tiler_heap->context.dev_addr = thi.tiler_heap_ctx_gpu_va;
   const uint64_t first_chunk_gpu_va = thi.first_heap_chunk_gpu_va;
#else
   struct drm_panthor_tiler_heap_create thc = {
      .vm_id = pan_kmod_vm_handle(dev->kmod.vm),
      .chunk_size = tiler_heap->chunk_size,
      .initial_chunk_count = phys_dev->csf.tiler.initial_chunks,
      .max_chunks = phys_dev->csf.tiler.max_chunks,
      .target_in_flight = 65535,
   };

   int ret = pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_PANTHOR_TILER_HEAP_CREATE,
                            &thc);
   if (ret) {
      result = panvk_errorf(dev, VK_ERROR_INITIALIZATION_FAILED,
                            "Failed to create a tiler heap context");
      goto err_free_desc;
   }

   tiler_heap->context.handle = thc.handle;
   tiler_heap->context.dev_addr = thc.tiler_heap_ctx_gpu_va;
   const uint64_t first_chunk_gpu_va = thc.first_heap_chunk_gpu_va;
#endif

   panvk_priv_mem_write_desc(tiler_heap->desc, 0, TILER_HEAP, cfg) {
      cfg.size = tiler_heap->chunk_size;
      cfg.base = first_chunk_gpu_va;
      cfg.bottom = cfg.base + 64;
      cfg.top = cfg.base + cfg.size;
   }

   return VK_SUCCESS;

err_free_desc:
   panvk_pool_free_mem(&tiler_heap->desc);
   return result;
}

static void
cleanup_tiler(struct panvk_gpu_queue *queue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   struct panvk_tiler_heap *tiler_heap = &queue->tiler_heap;

#ifdef PAN_WDDM
   /* rk3588gpu-win：Escape 0xC0C，destroy 传回 create 出参的 handle。
    * 失败不 assert——TDR 后同进程 hDevice 全判 REMOVED，
    * Escape 必回 0xC00002B6，heap 随 VM/设备一起没了；开发板
    * 撞上 vkCreateDevice 时这里 assert
    * 把进程 abort 了。kmod 层已 mesa_loge，这里只补一条 debug */
   int ret = pan_wddm_kmod_tiler_heap_destroy(dev->kmod.dev,
                                              tiler_heap->context.handle);
   if (ret)
      mesa_logd("panvk: tiler heap destroy failed (%d), ignored", ret);
#else
   struct drm_panthor_tiler_heap_destroy thd = {
      .handle = tiler_heap->context.handle,
   };
   ASSERTED int ret =
      pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_PANTHOR_TILER_HEAP_DESTROY, &thd);
   assert(!ret);
#endif

   panvk_pool_free_mem(&tiler_heap->desc);
}

struct panvk_queue_submit {
   const struct panvk_physical_device *phys_dev;
   struct panvk_device *dev;
   struct panvk_gpu_queue *queue;

   bool process_utrace;
   bool force_sync;

   uint32_t qsubmit_count;
   uint32_t wait_queue_mask;
   uint32_t signal_queue_mask;
   uint32_t req_resource_subqueue_mask;

#ifdef PAN_WDDM
   /* rk3588gpu-win：Win 版 = streams[] + waits 两数组（等待/信号
    * 是上下文级排序点不占流，sync-only qsubmit 不建、signal_ops 整删）。
    * qsubmit_count 在 Win 下计流条数 */
   struct pan_wddm_queue_stream *streams;
   /* 第 i 条流之后分包（panvk_submit_batch.h）。段末、带段的命令缓冲的最后一条
    * 流，以及相邻命令缓冲结束时的累计段长之和超过目标段长处标；都不标时分包与
    * 与"每 8 条一包"逐包相同 */
   bool *cut_after;
   uint32_t wait_count;
   struct vk_sync **wait_syncs;
   uint64_t *wait_values;
#else
   struct drm_panthor_queue_submit *qsubmits;
   struct drm_panthor_sync_op *wait_ops;
   struct drm_panthor_sync_op *signal_ops;
#endif

   struct {
      uint32_t queue_mask;
      enum panvk_subqueue_id first_subqueue;
      enum panvk_subqueue_id last_subqueue;
      bool needs_clone;
      const struct u_trace *last_ut;
      struct panvk_utrace_flush_data *data_storage;

      struct panvk_utrace_flush_data *data[PANVK_SUBQUEUE_COUNT];
   } utrace;

   /* 本次提交专用的进度补偿 prelude 临时缓冲（来自 dev->mempools.rw，每次
    * 提交独立分配；同一 cmdbuf 重复/并发提交各拿各的 slice，不覆盖原字节）。 */
   struct panvk_priv_mem prelude_mem;
   struct panvk_queue_prelude_retire *prelude_retire;
   uint32_t prelude_next_slot;
   uint32_t prelude_max_slots;
   uint64_t prelude_fence_point;
   uint32_t prelude_subqueue_mask;
   uint32_t saved_req_resource[PANVK_SUBQUEUE_COUNT];
#ifndef PAN_WDDM
   uint64_t prelude_fence_points[PANVK_SUBQUEUE_COUNT];
   struct drm_panthor_sync_op prelude_signal_ops[PANVK_SUBQUEUE_COUNT];
#endif
};

struct panvk_queue_submit_stack_storage {
#ifdef PAN_WDDM
   /* rk3588gpu-win：8/8 对照原 qsubmits[8]/syncops[8] */
   struct pan_wddm_queue_stream streams[8];
   bool cut_after[8];
   struct vk_sync *wait_syncs[8];
   uint64_t wait_values[8];
#else
   struct drm_panthor_queue_submit qsubmits[8];
   struct drm_panthor_sync_op syncops[8];
#endif
};

static void
panvk_queue_submit_init(struct panvk_queue_submit *submit,
                        struct vk_queue *vk_queue)
{
   MESA_TRACE_FUNC();
   struct vk_device *vk_dev = vk_queue->base.device;

   *submit = (struct panvk_queue_submit){
      .phys_dev = to_panvk_physical_device(vk_dev->physical),
      .dev = to_panvk_device(vk_dev),
      .queue = container_of(vk_queue, struct panvk_gpu_queue, vk),
   };

   submit->process_utrace =
      u_trace_should_process(&submit->dev->utrace.utctx) &&
      submit->phys_dev->kmod.dev->props.timestamp_frequency;

   submit->force_sync = PANVK_DEBUG(TRACE) || PANVK_DEBUG(SYNC);

   for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
      submit->saved_req_resource[j] =
         submit->queue->subqueues[j].req_resource.mask;
}

/* 销毁时等 prelude 信号完成的有界超时（ns）：正常设备空闲时立即返回；
 * 设备异常/队列丢失时不能无限挂住销毁路径。 */
#define PANVK_PRELUDE_WAIT_TIMEOUT_NS (5000ull * 1000 * 1000)

/* 查询一个 prelude 时间线是否已到 point。wait=true（销毁路径）用有界超时
 * 等一次；wait=false 用读数/零超时探测。返回 false 时可能只是未到点或等待
 * 超时，也可能是设备丢失（*lost 置 true）。绝不把未确认的完成说成完成。 */
static bool
panvk_queue_prelude_sync_done(struct panvk_device *dev, struct vk_sync *sync,
                              uint64_t point, bool wait, uint64_t *done,
                              bool *lost)
{
   *done = 0;
   if (!sync || !point)
      return false;

   if (wait) {
      VkResult res = vk_sync_wait(&dev->vk, sync, point, VK_SYNC_WAIT_COMPLETE,
                                  os_time_get_absolute_timeout(
                                     PANVK_PRELUDE_WAIT_TIMEOUT_NS));
      if (res == VK_ERROR_DEVICE_LOST) {
         *lost = true;
         return false;
      }
      if (res != VK_SUCCESS)
         return false;
      *done = point;
      return true;
   }

   if (sync->type->get_value) {
      VkResult res = vk_sync_get_value(&dev->vk, sync, done);
      if (res == VK_ERROR_DEVICE_LOST) {
         *lost = true;
         return false;
      }
      return res == VK_SUCCESS;
   }

   VkResult res = vk_sync_wait(&dev->vk, sync, point, VK_SYNC_WAIT_COMPLETE,
                               os_time_get_absolute_timeout(0));
   if (res == VK_ERROR_DEVICE_LOST) {
      *lost = true;
      return false;
   }
   if (res != VK_SUCCESS)
      return false;
   *done = point;
   return true;
}

static void
panvk_queue_prelude_free_entry(struct panvk_device *dev,
                               struct panvk_queue_prelude_retire *ent)
{
   list_del(&ent->node);
   panvk_pool_free_mem(&ent->mem);
   vk_free(&dev->vk.alloc, ent);
}

static void
panvk_queue_prelude_free_all(struct panvk_gpu_queue *queue)
{
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

   list_for_each_entry_safe(struct panvk_queue_prelude_retire, ent,
                            &queue->prelude.retired, node)
      panvk_queue_prelude_free_entry(dev, ent);
}

static void
panvk_queue_prelude_prune(struct panvk_gpu_queue *queue, bool wait_all)
{
   if (list_is_empty(&queue->prelude.retired))
      return;

   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

   /* 队列/设备已丢失：GPU 上排进的完成信号不会再来了（WDDM 丢失后的 signal
    * 被拒，非 WDDM 的 timeline 点也不会推进），不能等；设备已无执行保证，直接
    * 释放退休内存，避免销毁路径挂死。 */
   if (vk_queue_is_lost(&queue->vk)) {
      panvk_queue_prelude_free_all(queue);
      return;
   }

#ifdef PAN_WDDM
   if (!queue->prelude.sync || !queue->prelude.point)
      return;

   uint64_t done = 0;
   bool lost = false;
   bool known = panvk_queue_prelude_sync_done(
      dev, queue->prelude.sync, queue->prelude.point, wait_all, &done, &lost);
   if (lost) {
      panvk_queue_prelude_free_all(queue);
      return;
   }
   if (!known)
      return;

   list_for_each_entry_safe(struct panvk_queue_prelude_retire, ent,
                            &queue->prelude.retired, node) {
      if (ent->fence_point > done)
         continue;
      panvk_queue_prelude_free_entry(dev, ent);
   }
#else
   uint64_t done[PANVK_SUBQUEUE_COUNT] = {0};
   bool known[PANVK_SUBQUEUE_COUNT] = {0};
   bool any_sync = false;
   bool lost = false;

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      if (!queue->prelude.syncs[i] || !queue->prelude.points[i])
         continue;
      any_sync = true;
      known[i] = panvk_queue_prelude_sync_done(
         dev, queue->prelude.syncs[i], queue->prelude.points[i], wait_all,
         &done[i], &lost);
      if (lost)
         break;
   }

   if (lost) {
      panvk_queue_prelude_free_all(queue);
      return;
   }
   if (!any_sync)
      return;

   uint32_t known_mask = 0;
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      if (known[i])
         known_mask |= BITFIELD_BIT(i);
   }

   list_for_each_entry_safe(struct panvk_queue_prelude_retire, ent,
                            &queue->prelude.retired, node) {
      /* 必须所有实际放了 prelude 流的子队列都确认到点才回收。 */
      if (ent->subqueue_mask & ~known_mask)
         continue;
      if (!panvk_queue_prelude_retire_ready(ent->subqueue_mask,
                                             ent->fence_points, done))
         continue;
      panvk_queue_prelude_free_entry(dev, ent);
   }
#endif
}

static void
panvk_queue_submit_cleanup_prelude(struct panvk_queue_submit *submit)
{
   if (panvk_priv_mem_check_alloc(submit->prelude_mem))
      panvk_pool_free_mem(&submit->prelude_mem);
   vk_free(&submit->dev->vk.alloc, submit->prelude_retire);
   submit->prelude_retire = NULL;
}

/* 提交用的数组超过栈上容量时从堆上分配；分配失败时写一行原因（第一次写全文，
 * 之后每 1024 次写一行累计次数） */
static unsigned submit_storage_oom_logs;

/* 单测观察：仍由提交准备层持有的 utrace.data_storage 个数（成功后转交
 * u_trace / 失败路径释放都会减掉；用于断言失败路径不泄漏）。 */
static uint32_t submit_utrace_storage_live;

static VkResult
panvk_queue_submit_init_storage(
   struct panvk_queue_submit *submit, const struct vk_queue_submit *vk_submit,
   struct panvk_queue_submit_stack_storage *stack_storage)
{
   MESA_TRACE_FUNC();
   /* 下面的循环会提高各子队列已申请的资源掩码；数组分配失败时这次提交不发出
    * 申请资源的流，掩码要退回原值，否则后续提交以为资源已经申请过 */
   uint32_t held_req_resource[PANVK_SUBQUEUE_COUNT];
   for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
      held_req_resource[j] = submit->queue->subqueues[j].req_resource.mask;

   submit->utrace.first_subqueue = PANVK_SUBQUEUE_COUNT;
   VkPipelineStageFlags2 cmd_stage_mask = VK_PIPELINE_STAGE_2_NONE;
   for (uint32_t i = 0; i < vk_submit->command_buffer_count; i++) {
      struct panvk_cmd_buffer *cmdbuf = container_of(
         vk_submit->command_buffers[i], struct panvk_cmd_buffer, vk);

      /* rk3588gpu-win：切出的段各占一条流 */
      const unsigned nsegs = panvk_cmdbuf_segment_stream_count(cmdbuf);
      const struct panvk_cs_segment *segs = cmdbuf->segments.data;
      uint32_t seg_subqueues = 0;

      for (unsigned s = 0; s < nsegs; s++)
         seg_subqueues |= BITFIELD_BIT(segs[s].subqueue);

      submit->qsubmit_count += nsegs;

      for (uint32_t j = 0; j < ARRAY_SIZE(cmdbuf->state.cs); j++) {
         struct cs_builder *b = panvk_get_cs_builder(cmdbuf, j);
         assert(cs_is_valid(b));

         /* 根块为空时子队列不出流。切过段的子队列例外：段里的工作要运行在这条
          * 子队列上，它即使根块是空的也可能要请求资源 */
         const bool has_stream = !cs_is_empty(b);
         const bool has_segments = seg_subqueues & BITFIELD_BIT(j);

         if (!has_stream && !has_segments)
            continue;

         cmd_stage_mask |= panvk_get_subqueue_stages(j);

         if (has_stream)
            submit->qsubmit_count++;

         struct panvk_subqueue *subq = &submit->queue->subqueues[j];
         /* rk3588gpu-win：要申请的掩码由 panvk_req_resource_mask 算，
          * 已经申请的不降；运行哪一条流在 panvk_queue_submit_init_req_resource
          * 按最后的掩码选。 */
         const uint32_t base = get_resource_mask(j);
         const uint32_t optional =
            get_optional_resource_mask(submit->phys_dev, j);
         const uint32_t resource_mask = panvk_req_resource_mask(
            b->req_resource_mask, subq->req_resource.mask, base, optional);
         /* If we need a resource the subqueue has not requested yet. */
         if (resource_mask) {
            /* Ensure we do not need a resource not expected for this subqueue. */
            assert(!(b->req_resource_mask & ~(base | optional)));
            submit->qsubmit_count++;
            submit->req_resource_subqueue_mask |= BITFIELD_BIT(j);
            const uint32_t held = subq->req_resource.mask;
            subq->req_resource.mask = resource_mask;
            queue_diag_req_resource(submit->phys_dev, submit->queue, subq, j,
                                    b->req_resource_mask, held, base,
                                    optional);
         }

         struct u_trace *ut = &cmdbuf->utrace.uts[j];
         if (submit->process_utrace && u_trace_has_points(ut)) {
            submit->utrace.queue_mask |= BITFIELD_BIT(j);
            if (submit->utrace.first_subqueue == PANVK_SUBQUEUE_COUNT)
               submit->utrace.first_subqueue = j;
            submit->utrace.last_subqueue = j;
            submit->utrace.last_ut = ut;

            if (!(cmdbuf->flags &
                  VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT)) {
               /* we will follow the user cs with a timestamp copy cs */
               submit->qsubmit_count++;
               submit->utrace.needs_clone = true;
            }
         }
      }
   }

   /* wait_stages_mask is pipeline stages which limit
    * the second synchronization scope of a semaphore wait operation */
   VkPipelineStageFlags2 wait_stages_mask = cmd_stage_mask;
   for (uint32_t i = 0; i < vk_submit->wait_count; i++) {
      wait_stages_mask |= vk_submit->waits[i].stage_mask;
   }

   /* signal_stages_mask is pipeline stages which limit
    * the first synchronization scope of a semaphore signal operation */
   VkPipelineStageFlags2 signal_stages_mask = cmd_stage_mask;
   for (uint32_t i = 0; i < vk_submit->signal_count; i++) {
      signal_stages_mask |= vk_submit->signals[i].stage_mask;
   }

   /* if there is no cs in any subqueue */
   if (cmd_stage_mask == VK_PIPELINE_STAGE_2_NONE) {
      /* signal stage mask is TOP_OF_PIPE/NONE, signal immediately */
      if (signal_stages_mask == VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT ||
          signal_stages_mask == VK_PIPELINE_STAGE_2_NONE) {
         signal_stages_mask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
      }

      /* wait stage mask is BOTTOM_OF_PIPE/NONE, wait deferred */
      if (wait_stages_mask == VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT ||
          wait_stages_mask == VK_PIPELINE_STAGE_2_NONE) {
         wait_stages_mask = panvk_get_subqueue_stages(PANVK_SUBQUEUE_FRAGMENT) |
                            panvk_get_subqueue_stages(PANVK_SUBQUEUE_COMPUTE);
      }
   }

   submit->wait_queue_mask =
      vk_stages_to_subqueue_mask(wait_stages_mask, SYNC_SCOPE_SECOND);

   submit->signal_queue_mask =
      vk_stages_to_subqueue_mask(signal_stages_mask, SYNC_SCOPE_FIRST) |
      submit->utrace.queue_mask;

   /* Signal all subqueues if force_sync */
   if (submit->force_sync) {
      submit->signal_queue_mask |= BITFIELD_MASK(PANVK_SUBQUEUE_COUNT);
   }

   /* prelude 容量/槽位与 WDDM 无关，公共路径初始化：非 WDDM 也要靠它分配
    * 本次提交的独立 prelude 缓冲（否则任何需要补偿的提交直接 OOM）。 */
   submit->prelude_max_slots =
      PANVK_SUBQUEUE_COUNT * vk_submit->command_buffer_count;
   submit->prelude_next_slot = 0;
   submit->prelude_fence_point = 0;

#ifdef PAN_WDDM
   /* rk3588gpu-win：等待/信号是上下文级排序点不占流，
    * qsubmit_count 只计流（req_resource + cmdbuf + utrace 克隆） */
   const uint32_t stream_count =
      submit->qsubmit_count +
      PANVK_SUBQUEUE_COUNT * vk_submit->command_buffer_count;

   submit->wait_count = vk_submit->wait_count;

   submit->streams =
      stream_count <= ARRAY_SIZE(stack_storage->streams)
         ? stack_storage->streams
         : malloc(sizeof(*submit->streams) * stream_count);

   submit->cut_after =
      stream_count <= ARRAY_SIZE(stack_storage->cut_after)
         ? stack_storage->cut_after
         : calloc(stream_count, sizeof(*submit->cut_after));

   submit->wait_syncs =
      vk_submit->wait_count <= ARRAY_SIZE(stack_storage->wait_syncs)
         ? stack_storage->wait_syncs
         : malloc(sizeof(*submit->wait_syncs) * vk_submit->wait_count);
   submit->wait_values =
      vk_submit->wait_count <= ARRAY_SIZE(stack_storage->wait_values)
         ? stack_storage->wait_values
         : malloc(sizeof(*submit->wait_values) * vk_submit->wait_count);

   const bool arrays_ok = submit->streams && submit->cut_after &&
                          submit->wait_syncs && submit->wait_values;

   /* reset so that we can initialize submit->streams incrementally */
   submit->qsubmit_count = 0;
#else
   uint32_t syncop_count = 0;

   /* We add sync-only queue submits to place our wait/signal operations. */
   submit->qsubmit_count += util_bitcount(submit->wait_queue_mask);
   syncop_count += vk_submit->wait_count;

   submit->qsubmit_count += util_bitcount(submit->signal_queue_mask);
   /* 每个实际放了 prelude 流的子队列各一条 signal-only qsubmit（最多
    * PANVK_SUBQUEUE_COUNT 条），每提交一条 prelude 信号 op。 */
   const uint32_t prelude_signal_slots =
      vk_submit->command_buffer_count ? PANVK_SUBQUEUE_COUNT : 0;
   syncop_count += util_bitcount(submit->signal_queue_mask) +
                   prelude_signal_slots;

   const uint32_t stream_count =
      submit->qsubmit_count +
      PANVK_SUBQUEUE_COUNT * vk_submit->command_buffer_count +
      (vk_submit->command_buffer_count ? PANVK_SUBQUEUE_COUNT : 1);

   submit->qsubmits =
      stream_count <= ARRAY_SIZE(stack_storage->qsubmits)
         ? stack_storage->qsubmits
         : malloc(sizeof(*submit->qsubmits) * stream_count);

   submit->wait_ops = syncop_count <= ARRAY_SIZE(stack_storage->syncops)
                         ? stack_storage->syncops
                         : malloc(sizeof(*submit->wait_ops) * syncop_count);
   submit->signal_ops = submit->wait_ops + vk_submit->wait_count;

   const bool arrays_ok = submit->qsubmits && submit->wait_ops;

   /* reset so that we can initialize submit->qsubmits incrementally */
   submit->qsubmit_count = 0;
#endif

   if (submit->utrace.queue_mask) {
      submit->utrace.data_storage =
         malloc(sizeof(*submit->utrace.data_storage) *
                util_bitcount(submit->utrace.queue_mask));
      if (submit->utrace.data_storage)
         p_atomic_inc(&submit_utrace_storage_live);
   }

   if (!arrays_ok || (submit->utrace.queue_mask && !submit->utrace.data_storage)) {
      const unsigned n = p_atomic_inc_return(&submit_storage_oom_logs);

      if (n == 1 || (n % 1024) == 0)
         mesa_loge("panvk: queue submit on queue %p not sent: host memory "
                   "allocation failed for the submit arrays (%u streams, "
                   "%u waits, utrace mask 0x%x); #%u of this kind",
                   (void *)submit->queue, stream_count, vk_submit->wait_count,
                   submit->utrace.queue_mask, n);

      for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
         submit->queue->subqueues[j].req_resource.mask = held_req_resource[j];
      if (submit->utrace.data_storage) {
         free(submit->utrace.data_storage);
         p_atomic_dec(&submit_utrace_storage_live);
      }
      submit->utrace.data_storage = NULL;
      return panvk_error(submit->dev, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

#ifdef PAN_WDDM
   /* 栈上的数组没有清零；堆上的由 calloc 清零 */
   memset(submit->cut_after, 0, sizeof(*submit->cut_after) * stream_count);
#endif

   return VK_SUCCESS;
}

static void
panvk_queue_submit_cleanup_storage(
   struct panvk_queue_submit *submit,
   const struct panvk_queue_submit_stack_storage *stack_storage)
{
#ifdef PAN_WDDM
   if (submit->streams != stack_storage->streams)
      free(submit->streams);
   if (submit->cut_after != stack_storage->cut_after)
      free(submit->cut_after);
   if (submit->wait_syncs != stack_storage->wait_syncs)
      free(submit->wait_syncs);
   if (submit->wait_values != stack_storage->wait_values)
      free(submit->wait_values);
#else
   if (submit->qsubmits != stack_storage->qsubmits)
      free(submit->qsubmits);
   if (submit->wait_ops != stack_storage->syncops)
      free(submit->wait_ops);
#endif

   /* 正常路径 utrace flush data 已转交 u_trace（data_storage 置空）；任何提前
    * 退出的路径仍归提交准备层所有，在这里兜底释放，不泄漏。 */
   if (submit->utrace.data_storage) {
      free(submit->utrace.data_storage);
      p_atomic_dec(&submit_utrace_storage_live);
      submit->utrace.data_storage = NULL;
   }

   panvk_queue_submit_cleanup_prelude(submit);
}

static void
panvk_queue_submit_init_utrace(struct panvk_queue_submit *submit,
                               const struct vk_queue_submit *vk_submit)
{
   MESA_TRACE_FUNC();

   if (!submit->utrace.queue_mask)
      return;

   /* u_trace_context processes trace events in order.  We want to make sure
    * it waits for the timestamp writes before processing the first event and
    * it can free the flush data after processing the last event.
    */
   struct panvk_utrace_flush_data *next = submit->utrace.data_storage;
   submit->utrace.data[submit->utrace.last_subqueue] = next++;
   submit->utrace.data[submit->utrace.last_subqueue]->free_self = true;

   u_foreach_bit(i, submit->utrace.queue_mask) {
      if (i != submit->utrace.last_subqueue)
         submit->utrace.data[i] = next++;

      const bool wait = i == submit->utrace.first_subqueue;
      *submit->utrace.data[i] = (struct panvk_utrace_flush_data){
         .subqueue = i,
         .sync = wait ? submit->queue->utrace.sync : NULL,
         .wait_value = wait ? submit->queue->utrace.next_value : 0,
         .free_self = false,
      };
   }
}

static void
panvk_queue_submit_init_req_resource(struct panvk_queue_submit *submit)
{
   if (!submit->req_resource_subqueue_mask)
      return;

#ifndef PAN_WDDM
   struct panvk_device *dev = submit->dev;
   uint32_t flush_id = panthor_kmod_get_flush_id(dev->kmod.dev);
#endif
   /* rk3588gpu-win：Win 流无 latest_flush 字段，kmod 后端传 0，由内核驱动在收下
    * 提交时读 LATEST_FLUSH 寄存器代取（wddm.h） */

   u_foreach_bit(i, submit->req_resource_subqueue_mask) {
      struct panvk_subqueue *subq = &submit->queue->subqueues[i];
      /* rk3588gpu-win：按 subq->req_resource.mask 选带不带计算资源的
       * 那条流。 */
      const uint64_t stream_addr =
         get_req_resource_stream_addr(submit->phys_dev, subq, i);
#ifdef PAN_WDDM
      submit->streams[submit->qsubmit_count++] =
         (struct pan_wddm_queue_stream){
            .queue_index = i,
            .stream_size = subq->req_resource.cs_buffer_size,
            .stream_addr = stream_addr,
         };
#else
      submit->qsubmits[submit->qsubmit_count++] =
         (struct drm_panthor_queue_submit){
            .queue_index = i,
            .stream_size = subq->req_resource.cs_buffer_size,
            .stream_addr = stream_addr,
            .latest_flush = flush_id,
         };
#endif
   }
}

static void
panvk_queue_submit_init_waits(struct panvk_queue_submit *submit,
                              const struct vk_queue_submit *vk_submit)
{
   MESA_TRACE_FUNC();
#ifdef PAN_WDDM
   /* rk3588gpu-win：sync-only qsubmit 不建；
    * waits 拆成两数组，提交前一次 vk_wddm_sync_gpu_wait 带全部对象
    * */
   for (uint32_t i = 0; i < vk_submit->wait_count; i++) {
      submit->wait_syncs[i] = vk_submit->waits[i].sync;
      submit->wait_values[i] = vk_submit->waits[i].wait_value;
   }
   submit->wait_count = vk_submit->wait_count;
#else
   if (!submit->wait_queue_mask)
      return;

   for (uint32_t i = 0; i < vk_submit->wait_count; i++) {
      const struct vk_sync_wait *wait = &vk_submit->waits[i];
      const struct vk_drm_syncobj *syncobj = vk_sync_as_drm_syncobj(wait->sync);
      assert(syncobj);

      submit->wait_ops[i] = (struct drm_panthor_sync_op){
         .flags = (syncobj->base.flags & VK_SYNC_IS_TIMELINE
                      ? DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ
                      : DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ) |
                  DRM_PANTHOR_SYNC_OP_WAIT,
         .handle = syncobj->syncobj,
         .timeline_value = wait->wait_value,
      };
   }

   u_foreach_bit(i, submit->wait_queue_mask) {
      submit->qsubmits[submit->qsubmit_count++] =
         (struct drm_panthor_queue_submit){
            .queue_index = i,
            .syncs =
               DRM_PANTHOR_OBJ_ARRAY(vk_submit->wait_count, submit->wait_ops),
         };
   }
#endif
}

/* rk3588gpu-win：把队列账本里该子队列落后的进度增量写成一条只含 ADD_IMM64 的
 * prelude 流，写进本次提交自己的临时缓冲 slice 里（容量 PANVK_PRELUDE_SLOT_BYTES）。 */
static bool
panvk_cmdbuf_write_progress_prelude(struct panvk_cmd_buffer *cmdbuf,
                                    struct panvk_priv_mem mem,
                                    uint32_t slot_bytes,
                                    const uint64_t delta[3],
                                    uint32_t *size_out)
{
   if (!panvk_priv_mem_check_alloc(mem))
      return false;

   const struct cs_builder_conf *src_conf = &cmdbuf->state.cs[0].builder.conf;
   struct cs_builder b;
   const struct cs_builder_conf conf = {
      .nr_registers = src_conf->nr_registers,
      .nr_kernel_registers = MAX2(src_conf->nr_kernel_registers, 4),
      .ls_sb_slot = SB_ID(LS),
   };
   const struct cs_buffer root_cs = {
      .cpu = panvk_priv_mem_host_addr(mem),
      .gpu = panvk_priv_mem_dev_addr(mem),
      .capacity = slot_bytes / sizeof(uint64_t),
   };

   if (!root_cs.cpu)
      return false;

   cs_builder_init(&b, &conf, root_cs);
   panvk_emit_progress_prelude(&b, delta);
   cs_end(&b);
   if (!cs_is_valid(&b)) {
      cs_builder_fini(&b);
      return false;
   }

   *size_out = cs_root_chunk_size(&b);
   cs_builder_fini(&b);
   /* 测试用假 priv_bo 没有真实 kmod bo；生产 BO 走正常 CPU->GPU flush。 */
   if (panvk_priv_mem_bo(mem)->bo)
      panvk_priv_mem_flush(mem, 0, *size_out);
   return true;
}

static void
panvk_queue_submit_add_stream(struct panvk_queue_submit *submit, uint32_t sq,
                              uint64_t addr, uint32_t size)
{
#ifdef PAN_WDDM
   submit->streams[submit->qsubmit_count++] = (struct pan_wddm_queue_stream){
      .queue_index = sq,
      .stream_size = size,
      .stream_addr = addr,
   };
#else
   submit->qsubmits[submit->qsubmit_count++] =
      (struct drm_panthor_queue_submit){
         .queue_index = sq,
         .stream_size = size,
         .stream_addr = addr,
         .latest_flush = panthor_kmod_get_flush_id(submit->dev->kmod.dev),
      };
#endif
}

/* 本次提交的 prelude 临时缓冲只在第一次确实需要补进度增量时分配；容量覆盖
 * 所有命令缓冲的全部子队列，失败时调用方恢复队列进度账本并由 cleanup 释放。 */
static VkResult
panvk_queue_submit_ensure_prelude_storage(struct panvk_queue_submit *submit)
{
   if (panvk_priv_mem_check_alloc(submit->prelude_mem))
      return VK_SUCCESS;

   struct panvk_device *dev = submit->dev;
   if (submit->prelude_max_slots == 0)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   if (!submit->prelude_retire) {
      submit->prelude_retire = vk_alloc(&dev->vk.alloc,
                                        sizeof(*submit->prelude_retire),
                                        8, VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);
      if (!submit->prelude_retire)
         return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   const struct panvk_pool_alloc_info info = {
      .size = (size_t)submit->prelude_max_slots * PANVK_PRELUDE_SLOT_BYTES,
      .alignment = 64,
   };
   submit->prelude_mem = panvk_pool_alloc_mem(&dev->mempools.rw, info);
   if (!panvk_priv_mem_check_alloc(submit->prelude_mem))
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   return VK_SUCCESS;
}

/* 本命令缓冲要在这条子队列上出流时，把它在队列账本里落后的进度号基准补成一条
 * prelude 流排在所有段/根块之前。失败时返回错误，由调用方中止整次提交并恢复
 * 队列进度账本；不改写命令缓冲共享内存。 */
static VkResult
panvk_cmdbuf_place_progress_prelude(struct panvk_queue_submit *submit,
                                    struct panvk_cmd_buffer *cmdbuf,
                                    uint32_t sq, bool has_stream)
{
   if (!has_stream)
      return VK_SUCCESS;

   uint64_t delta[3];
   if (!panvk_queue_progress_take_prelude(&submit->queue->progress, sq, delta))
      return VK_SUCCESS;

   VkResult result = panvk_queue_submit_ensure_prelude_storage(submit);
   if (result != VK_SUCCESS)
      return result;

   if (submit->prelude_next_slot >= submit->prelude_max_slots)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   struct panvk_priv_mem slot = submit->prelude_mem;
   slot.offset += submit->prelude_next_slot * PANVK_PRELUDE_SLOT_BYTES;

   uint32_t size = 0;
   if (!panvk_cmdbuf_write_progress_prelude(cmdbuf, slot,
                                            PANVK_PRELUDE_SLOT_BYTES, delta,
                                            &size))
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;

   submit->prelude_next_slot++;
   submit->prelude_subqueue_mask |= BITFIELD_BIT(sq);
   panvk_queue_submit_add_stream(submit, sq,
                                 panvk_priv_mem_dev_addr(slot), size);
   return VK_SUCCESS;
}

/* 进入命令缓冲循环前模拟进度账本，把本次提交会用到的 prelude 资源全部提前
 * 分配并校验可写。循环里的 place_progress_prelude 因此不会再失败；任何失败
 * 都发生在第一次 u_trace_flush 之前，失败路径才能安全释放 utrace.data_storage
 * 而不会留下仍被 u_trace 引用/等待的数组（悬挂指针/UAF/挂起）。 */
static VkResult
panvk_queue_submit_prepare_preludes(struct panvk_queue_submit *submit,
                                    const struct vk_queue_submit *vk_submit)
{
   struct panvk_queue_progress sim = submit->queue->progress;
   uint32_t needed_slots = 0;

   for (uint32_t i = 0; i < vk_submit->command_buffer_count; i++) {
      struct panvk_cmd_buffer *cmdbuf = container_of(
         vk_submit->command_buffers[i], struct panvk_cmd_buffer, vk);
#ifdef PAN_WDDM
      const unsigned nsegs = panvk_cmdbuf_segment_stream_count(cmdbuf);
      const struct panvk_cs_segment *segs = cmdbuf->segments.data;
      uint32_t segment_subqueues = 0;
      for (unsigned s = 0; s < nsegs; s++)
         segment_subqueues |= BITFIELD_BIT(segs[s].subqueue);
#endif

      for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++) {
#ifdef PAN_WDDM
         const bool has_stream =
            !cs_is_empty(panvk_get_cs_builder(cmdbuf, j)) ||
            (segment_subqueues & BITFIELD_BIT(j)) != 0;
#else
         const bool has_stream =
            !cs_is_empty(panvk_get_cs_builder(cmdbuf, j));
#endif
         if (!has_stream)
            continue;
         uint64_t delta[3];
         if (panvk_queue_progress_take_prelude(&sim, j, delta))
            needed_slots++;
      }
      panvk_queue_progress_account(&sim, cmdbuf->state.sync_adds_total,
                                   cmdbuf->state.progress_emitted);
   }

   if (!needed_slots)
      return VK_SUCCESS;

   VkResult result = panvk_queue_submit_ensure_prelude_storage(submit);
   if (result != VK_SUCCESS)
      return result;

   if (needed_slots > submit->prelude_max_slots)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   /* 第二次模拟按真实顺序预写每个 prelude 槽，确认不会在循环中途因编译/容量
    * 失败而中止（那时已有 utrace 被 flush 转交）。主循环会按相同输入重写同一槽。 */
   sim = submit->queue->progress;
   uint32_t slot_idx = 0;
   for (uint32_t i = 0; i < vk_submit->command_buffer_count; i++) {
      struct panvk_cmd_buffer *cmdbuf = container_of(
         vk_submit->command_buffers[i], struct panvk_cmd_buffer, vk);
#ifdef PAN_WDDM
      const unsigned nsegs = panvk_cmdbuf_segment_stream_count(cmdbuf);
      const struct panvk_cs_segment *segs = cmdbuf->segments.data;
      uint32_t segment_subqueues = 0;
      for (unsigned s = 0; s < nsegs; s++)
         segment_subqueues |= BITFIELD_BIT(segs[s].subqueue);
#endif

      for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++) {
#ifdef PAN_WDDM
         const bool has_stream =
            !cs_is_empty(panvk_get_cs_builder(cmdbuf, j)) ||
            (segment_subqueues & BITFIELD_BIT(j)) != 0;
#else
         const bool has_stream =
            !cs_is_empty(panvk_get_cs_builder(cmdbuf, j));
#endif
         if (!has_stream)
            continue;
         uint64_t delta[3];
         if (!panvk_queue_progress_take_prelude(&sim, j, delta))
            continue;

         struct panvk_priv_mem slot = submit->prelude_mem;
         slot.offset += (size_t)slot_idx * PANVK_PRELUDE_SLOT_BYTES;
         uint32_t size = 0;
         if (!panvk_cmdbuf_write_progress_prelude(cmdbuf, slot,
                                                  PANVK_PRELUDE_SLOT_BYTES,
                                                  delta, &size) ||
             size == 0 || size > PANVK_PRELUDE_SLOT_BYTES)
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
         slot_idx++;
      }
      panvk_queue_progress_account(&sim, cmdbuf->state.sync_adds_total,
                                   cmdbuf->state.progress_emitted);
   }

   return VK_SUCCESS;
}

static VkResult
panvk_queue_submit_init_cmdbufs(struct panvk_queue_submit *submit,
                                const struct vk_queue_submit *vk_submit)
{
   MESA_TRACE_FUNC();
   struct panvk_device *dev = submit->dev;
   VkResult result = VK_SUCCESS;
   const struct panvk_queue_progress saved_progress =
      submit->queue->progress;
#ifdef PAN_WDDM
   /* rk3588gpu-win：本批里已放的命令缓冲结束时的累计段长之和。切段只在一个命令缓冲
    * 之内累计，几个各自接近目标段长、没有切过段的命令缓冲不能合成一个包 */
   const uint64_t split_target_ns =
      (uint64_t)dev->split.cfg.target_ms * 1000000ull;
   uint64_t packet_carry_ns = 0;
#endif

   result = panvk_queue_submit_prepare_preludes(submit, vk_submit);
   if (result != VK_SUCCESS)
      goto fail;

   for (uint32_t i = 0; i < vk_submit->command_buffer_count; i++) {
      struct panvk_cmd_buffer *cmdbuf = container_of(
         vk_submit->command_buffers[i], struct panvk_cmd_buffer, vk);

      /* rk3588gpu-win：本命令缓冲的第一条流记在 first_stream，带段的命令缓冲最后要
       * 按它标一个分包 */
#ifdef PAN_WDDM
      const uint32_t first_stream = submit->qsubmit_count;
      const unsigned nsegs = panvk_cmdbuf_segment_stream_count(cmdbuf);
      const struct panvk_cs_segment *segs = cmdbuf->segments.data;
      const uint64_t carry_ns = cmdbuf->state.split_carry_ns;
      const bool cut_before = panvk_submit_cut_before_cmdbuf(
         packet_carry_ns, carry_ns, nsegs != 0, split_target_ns);

      /* 本批已有的累计加上这个命令缓冲会超过目标段长：在上一个命令缓冲的最后一条
       * 流之后分包。累计大于 0 说明前面已放过流 */
      if (cut_before && first_stream > 0)
         submit->cut_after[first_stream - 1] = true;
      packet_carry_ns = panvk_submit_running_after_cmdbuf(
         packet_carry_ns, cut_before, carry_ns, nsegs != 0);

      uint32_t wddm_seg_subqueues = 0;
      for (unsigned s = 0; s < nsegs; s++)
         wddm_seg_subqueues |= BITFIELD_BIT(segs[s].subqueue);

      /* 段与根块之前：先把该子队列落后的进度号基准补进 prelude 流。 */
      for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++) {
         const bool has_stream =
            !cs_is_empty(panvk_get_cs_builder(cmdbuf, j)) ||
            (wddm_seg_subqueues & BITFIELD_BIT(j)) != 0;
         result = panvk_cmdbuf_place_progress_prelude(submit, cmdbuf, j,
                                                      has_stream);
         if (result != VK_SUCCESS)
            goto fail;
      }

      /* 段先放：它们录在根块之前，根块里是最后一段。段表已按录制顺序排好，
       * 段内按子队列号升序，照序放即可。每段之后分包：一段的工作完成时系统才
       * 推进进展，与下一段同包就白拆了 */
      for (unsigned s = 0; s < nsegs; s++) {
         const bool last_of_segment =
            s + 1 == nsegs || segs[s + 1].index != segs[s].index;

         submit->streams[submit->qsubmit_count] =
            (struct pan_wddm_queue_stream){
               .queue_index = segs[s].subqueue,
               .stream_size = segs[s].size,
               .stream_addr = segs[s].addr,
            };
         submit->cut_after[submit->qsubmit_count] = last_of_segment;
         submit->qsubmit_count++;
      }
#else
      /* rk3588gpu-win：Win 流无 latest_flush 字段，kmod 后端传 0，由内核驱动在收下
       * 提交时读 LATEST_FLUSH 寄存器代取（wddm.h） */
      uint32_t flush_id = panthor_kmod_get_flush_id(dev->kmod.dev);

      /* 切段只在 PAN_WDDM 构建里发生，这里的分包按固定条数 */
      assert(panvk_cmdbuf_segment_stream_count(cmdbuf) == 0);

      for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++) {
         result = panvk_cmdbuf_place_progress_prelude(
            submit, cmdbuf, j,
            !cs_is_empty(panvk_get_cs_builder(cmdbuf, j)));
         if (result != VK_SUCCESS)
            goto fail;
      }
#endif

      for (uint32_t j = 0; j < ARRAY_SIZE(cmdbuf->state.cs); j++) {
         struct cs_builder *b = panvk_get_cs_builder(cmdbuf, j);
         if (cs_is_empty(b))
            continue;

#ifdef PAN_WDDM
         submit->streams[submit->qsubmit_count++] =
            (struct pan_wddm_queue_stream){
               .queue_index = j,
               .stream_size = cs_root_chunk_size(b),
               .stream_addr = cs_root_chunk_gpu_addr(b),
            };
#else
         submit->qsubmits[submit->qsubmit_count++] =
            (struct drm_panthor_queue_submit){
               .queue_index = j,
               .stream_size = cs_root_chunk_size(b),
               .stream_addr = cs_root_chunk_gpu_addr(b),
               .latest_flush = flush_id,
            };
#endif
      }

      /* 本命令缓冲提交后更新队列进度账本：源侧 sync_adds_total 与每条硬件子队列
       * 流里真正写进进度号寄存器的增量之差，就是该子队列下次出流前要补的欠账。 */
      panvk_queue_progress_account(&submit->queue->progress,
                                   cmdbuf->state.sync_adds_total,
                                   cmdbuf->state.progress_emitted);

#ifndef PAN_WDDM
      if (util_bitcount(submit->utrace.queue_mask) > 0)
         flush_id = panthor_kmod_get_flush_id(dev->kmod.dev);
#endif

      u_foreach_bit(j, submit->utrace.queue_mask) {
         struct u_trace *ut = &cmdbuf->utrace.uts[j];

         if (!u_trace_has_points(ut))
            continue;

         /* The last subqueue frees the flush data itself. */
         bool free_data = ut == submit->utrace.last_ut;

         struct u_trace clone_ut;
         if (!(cmdbuf->flags & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT)) {
            u_trace_init(&clone_ut, &dev->utrace.utctx);

            const uint64_t root_buf_size = sizeof(uint64_t) * 1024;
            struct panvk_utrace_buf *cs_root_buf =
               panvk_utrace_create_buffer(&dev->utrace.utctx, root_buf_size);
            assert(cs_root_buf);
            /* For every sq, the cs buffer needs to be freed. */
            free_data = true;

            const struct cs_buffer cs_root = (struct cs_buffer){
               .cpu = cs_root_buf->host,
               .gpu = cs_root_buf->dev,
               .capacity = root_buf_size / sizeof(uint64_t),
            };

            submit->utrace.data[j]->clone_cs_root = cs_root_buf;
            struct cs_builder clone_builder;
            panvk_per_arch(utrace_clone_init_builder)(&clone_builder, dev,
                                                      &cs_root);

            u_trace_clone_append(
               u_trace_begin_iterator(ut), u_trace_end_iterator(ut), &clone_ut,
               &clone_builder, panvk_per_arch(utrace_copy_buffer));

            panvk_per_arch(utrace_clone_finish_builder)(&clone_builder);

#ifdef PAN_WDDM
            submit->streams[submit->qsubmit_count++] =
               (struct pan_wddm_queue_stream){
                  .queue_index = j,
                  .stream_size = cs_root_chunk_size(&clone_builder),
                  .stream_addr = cs_root_chunk_gpu_addr(&clone_builder),
               };
#else
            submit->qsubmits[submit->qsubmit_count++] =
               (struct drm_panthor_queue_submit){
                  .queue_index = j,
                  .stream_size = cs_root_chunk_size(&clone_builder),
                  .stream_addr = cs_root_chunk_gpu_addr(&clone_builder),
                  .latest_flush = flush_id,
               };
#endif

            ut = &clone_ut;
         }

         u_trace_flush(ut, submit->utrace.data[j], dev->vk.current_frame,
                       free_data);
      }

#ifdef PAN_WDDM
      /* 带段的命令缓冲在它的最后一条流之后也分包：下一个命令缓冲的流录在这条
       * 之后，与这一段不是同一批工作，合成一个包会让这段的完成多等它 */
      if (nsegs && submit->qsubmit_count > first_stream)
         submit->cut_after[submit->qsubmit_count - 1] = true;
#endif
   }

   /* we've transferred the data ownership to utrace, if any */
   if (submit->utrace.data_storage) {
      p_atomic_dec(&submit_utrace_storage_live);
      submit->utrace.data_storage = NULL;
   }
   return VK_SUCCESS;

fail:
   submit->queue->progress = saved_progress;
   for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
      submit->queue->subqueues[j].req_resource.mask =
         submit->saved_req_resource[j];
   /* 失败时 utrace 还没拿到所有权（成功路径才由 utrace_flush 消耗），
    * 这里必须释放已分配的 data_storage 再置空。 */
   if (submit->utrace.data_storage) {
      free(submit->utrace.data_storage);
      p_atomic_dec(&submit_utrace_storage_live);
      submit->utrace.data_storage = NULL;
   }
   return result;
}

#ifndef PAN_WDDM
/* 为本次提交实际放了 prelude 流的每个子队列各分配一个递增信号点。 */
static void
panvk_queue_submit_assign_prelude_points(struct panvk_queue_submit *submit)
{
   struct panvk_gpu_queue *queue = submit->queue;

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      if (!(submit->prelude_subqueue_mask & BITFIELD_BIT(i)))
         continue;
      submit->prelude_fence_points[i] = ++queue->prelude.points[i];
   }
}

/* 提交失败未发出时回退本次分配的递增点（只在队列点仍停在该值时回退）。 */
static void
panvk_queue_submit_revert_prelude_points(struct panvk_queue_submit *submit)
{
   struct panvk_gpu_queue *queue = submit->queue;

   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      if (!(submit->prelude_subqueue_mask & BITFIELD_BIT(i)))
         continue;
      const uint64_t point = submit->prelude_fence_points[i];
      if (point && queue->prelude.points[i] == point)
         queue->prelude.points[i]--;
   }
}

/* 每个放了 prelude 的子队列各补一条 signal-only qsubmit：只有该子队列上排在
 * 它前面的 prelude（以及同队列流）执行完，该子队列的时间线点才推进。 */
static void
panvk_queue_submit_init_prelude_signals(struct panvk_queue_submit *submit)
{
   struct panvk_gpu_queue *queue = submit->queue;

   u_foreach_bit(i, submit->prelude_subqueue_mask) {
      struct vk_drm_syncobj *syncobj =
         vk_sync_as_drm_syncobj(queue->prelude.syncs[i]);
      assert(syncobj);
      submit->prelude_signal_ops[i] = (struct drm_panthor_sync_op){
         .flags = DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ |
                  DRM_PANTHOR_SYNC_OP_SIGNAL,
         .handle = syncobj->syncobj,
         .timeline_value = submit->prelude_fence_points[i],
      };
      submit->qsubmits[submit->qsubmit_count++] =
         (struct drm_panthor_queue_submit){
            .queue_index = i,
            .syncs =
               DRM_PANTHOR_OBJ_ARRAY(1, &submit->prelude_signal_ops[i]),
         };
   }
}

static void
panvk_queue_submit_init_signals(struct panvk_queue_submit *submit,
                                const struct vk_queue_submit *vk_submit)
{
   MESA_TRACE_FUNC();
   struct panvk_gpu_queue *queue = submit->queue;

   uint32_t signal_op = 0;
   u_foreach_bit(i, submit->signal_queue_mask) {
      submit->signal_ops[signal_op] = (struct drm_panthor_sync_op){
         .flags = DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ |
                  DRM_PANTHOR_SYNC_OP_SIGNAL,
         .handle = queue->syncobj_handle,
         .timeline_value = signal_op + 1,
      };

      submit->qsubmits[submit->qsubmit_count++] =
         (struct drm_panthor_queue_submit){
            .queue_index = i,
            .syncs = DRM_PANTHOR_OBJ_ARRAY(1, &submit->signal_ops[signal_op++]),
         };
   }

   panvk_queue_submit_init_prelude_signals(submit);
}
#endif
/* rk3588gpu-win：Win 没有 signal_ops 可预建——提交后直接对用户对象
 * vk_wddm_sync_gpu_signal */

static VkResult
panvk_queue_submit_ioctl(struct panvk_queue_submit *submit)
{
   const struct panvk_device *dev = submit->dev;
   struct panvk_gpu_queue *queue = submit->queue;
   int ret;

   if (PANVK_DEBUG(TRACE)) {
      /* If we're tracing, we need to reset the desc ringbufs and the CS
       * tracebuf. */
      for (uint32_t i = 0; i < ARRAY_SIZE(queue->subqueues); i++) {
         panvk_priv_mem_rmw(queue->subqueues[i].context, 0,
                            struct panvk_cs_subqueue_context, ctx) {
            if (ctx->render.desc_ringbuf.ptr) {
               ctx->render.desc_ringbuf.ptr =
                  queue->render_desc_ringbuf.addr.dev;
               ctx->render.desc_ringbuf.pos = 0;
            }

            if (ctx->debug.tracebuf.cs)
               ctx->debug.tracebuf.cs = queue->subqueues[i].tracebuf.addr.dev;
         }
      }
   }

   /* Flush pending synchronization requests before submitting the job, to
    * make sure things are GPU-visible. */
   pan_kmod_flush_bo_map_syncs(dev->kmod.dev);

#ifdef PAN_WDDM
   /* rk3588gpu-win：顺序纪律 = waits（GPU 等）→ SubmitCommand → signals
    *（先于信号的 WaitFromGpu 被接受，VidSch 扣住
    * 该上下文后续提交）。等待一次调用带全部对象（d3dkmthk.h） */
   if (submit->wait_count) {
      VkResult wres = vk_wddm_sync_gpu_wait(queue->group_handle,
                                            submit->wait_count,
                                            (struct vk_sync *const *)
                                               submit->wait_syncs,
                                            submit->wait_values);
      if (wres != VK_SUCCESS)
         return vk_queue_set_lost(&queue->vk, "WaitFromGpu failed: %d", wres);
   }

   /* rk3588gpu-win：分页点并进 GPU 等（vm_bind 不再 CPU 等，本批流引用的
    * BO 映射在提交前等生效；没有点/已完成时零内核调用） */
   ret = panvk_gpu_queue_wait_paging(dev, queue->group_handle);
   if (ret)
      return vk_queue_set_lost(&queue->vk,
                               "WaitFromGpu(paging) failed: %d", ret);

   /* 一次 SubmitCommand 至多 PAN_WDDM_MAX_GROUP_QUEUES(=8) 条流，
    * > 8 按顺序分多次。
    * rk3588gpu-win：有段时在段末也分包，一段一个包，让系统的进展与超时按段计 */
   /* 这次提交一个包也没有（例如零条命令缓冲的提交）：标记没有提交包可挂，
    * 丢弃并写一次原因。 */
   if (submit->qsubmit_count == 0 && queue->submit_markers != NULL) {
      if (p_atomic_inc_return(&queue->submit_markers_dropped) == 1)
         mesa_loge("panvk: queue %p (hContext=0x%x): markers dropped: this "
                   "submission has no packet (log type %u, "
                   "RenderCBSequence %u, %u batch(es), %u history buffer(s)); "
                   "later drops for this reason are only counted",
                   (void *)queue, queue->group_handle,
                   queue->submit_markers->log_type,
                   queue->submit_markers->render_cb_sequence,
                   queue->submit_markers->batch_count,
                   queue->submit_markers->history_buffer_count);
      queue->submit_markers = NULL;
   }

   for (uint32_t off = 0; off < submit->qsubmit_count;) {
      const uint32_t n = panvk_submit_packet_streams(
         submit->cut_after, submit->qsubmit_count, off,
         PAN_WDDM_MAX_GROUP_QUEUES);
      /* 标记数据只挂在这次提交的最后一个包上：系统在一个包完成的 DPC 里读这个
       * 包所带历史缓冲的时间戳，挂在前面的包上时后面的包还没写（模块文档
       * rk3588gpu-win/docs/d3d12/integration/etw-markers/）。最后一个包是 off + n 到达
       * qsubmit_count 的那一个。用过即清空：同一次 QueueSubmit2 被拆成几次驱动
       * 提交时，标记不会挂两次。 */
      const bool last = off + n == submit->qsubmit_count;
      const struct pan_wddm_submit_markers *markers =
         last ? queue->submit_markers : NULL;

      if (last)
         queue->submit_markers = NULL;

      ret = markers != NULL
               ? pan_wddm_kmod_group_submit_markers(
                    dev->kmod.dev, queue->group_handle, n,
                    &submit->streams[off], markers)
               : pan_wddm_kmod_group_submit(dev->kmod.dev,
                                            queue->group_handle, n,
                                            &submit->streams[off]);
      if (ret)
         return vk_queue_set_lost(&queue->vk, "GROUP_SUBMIT failed: %d", ret);

      off += n;
   }

   return VK_SUCCESS;
#else
   struct drm_panthor_group_submit gsubmit = {
      .group_handle = queue->group_handle,
      .queue_submits =
         DRM_PANTHOR_OBJ_ARRAY(submit->qsubmit_count, submit->qsubmits),
   };

   ret = pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_PANTHOR_GROUP_SUBMIT, &gsubmit);
   if (ret)
      return vk_queue_set_lost(&queue->vk, "GROUP_SUBMIT: %m");

   return VK_SUCCESS;
#endif
}

static void
panvk_queue_submit_process_signals(struct panvk_queue_submit *submit,
                                   const struct vk_queue_submit *vk_submit)
{
   struct panvk_device *dev = submit->dev;
   struct panvk_gpu_queue *queue = submit->queue;

   if (!submit->signal_queue_mask)
      return;

#ifdef PAN_WDDM
   /* rk3588gpu-win：信号直挂用户对象（drmSyncobjTransfer/Reset 块整删）。顺序纪律：
    * 全在 SubmitCommand 之后，VidSch 保证排在本次各流之后执行
    */
   if (submit->force_sync) {
      /* 原 :1183-1187 的 TimelineWait = gpu_signal 内部时间线新点 + CPU 等 */
      VkResult res = vk_wddm_sync_gpu_signal(queue->group_handle,
                                             queue->internal_sync,
                                             ++queue->internal_point);
      if (res != VK_SUCCESS) {
         vk_queue_set_lost(&queue->vk, "force_sync signal failed: %d", res);
         return;
      }
      res = vk_sync_wait(&dev->vk, queue->internal_sync,
                         queue->internal_point, VK_SYNC_WAIT_COMPLETE,
                         OS_TIMEOUT_INFINITE);
      /* TDR 后 fence 饱和 → DEVICE_LOST，不 assert */
      if (res != VK_SUCCESS) {
         vk_queue_set_lost(&queue->vk, "force_sync wait failed: %d", res);
         return;
      }
   }

   /* 同一次提交里要发的信号合并成一个信号包（一次 syscall；换算与"已发信号"
    * 跳过见 vk_wddm_sync_gpu_signal_many，最终落到
    * pan_wddm_fence_signal_many_from_gpu）。失败时仍照原来的口径按队列丢失上报。 */
   if (vk_submit->signal_count > 0) {
      STACK_ARRAY(struct vk_sync *, syncs, vk_submit->signal_count);
      STACK_ARRAY(uint64_t, values, vk_submit->signal_count);

      for (uint32_t i = 0; i < vk_submit->signal_count; i++) {
         syncs[i] = vk_submit->signals[i].sync;
         values[i] = vk_submit->signals[i].signal_value;
      }

      VkResult res = vk_wddm_sync_gpu_signal_many(
         queue->group_handle, vk_submit->signal_count, syncs, values);

      STACK_ARRAY_FINISH(syncs);
      STACK_ARRAY_FINISH(values);

      if (res != VK_SUCCESS)
         vk_queue_set_lost(&queue->vk, "SignalFromGpu failed: %d", res);
   }

   if (submit->utrace.queue_mask) {
      /* 点值同原 :1202-1206（utrace.next_value 递增；flush data 的 CPU 等走
       * 通用 vk_sync_wait，panvk_utrace.c 不需要改） */
      VkResult res = vk_wddm_sync_gpu_signal(queue->group_handle,
                                             queue->utrace.sync,
                                             queue->utrace.next_value++);
      if (res != VK_SUCCESS)
         vk_queue_set_lost(&queue->vk, "SignalFromGpu(utrace) failed: %d", res);

      /* process flushed events after the syncobj is set up */
      u_trace_context_process(&dev->utrace.utctx, false);
   }
#else
   int ret;

   if (submit->force_sync) {
      uint64_t point = util_bitcount(submit->signal_queue_mask);
      ret = drmSyncobjTimelineWait(dev->drm_fd, &queue->syncobj_handle,
                                   &point, 1, INT64_MAX,
                                   DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL, NULL);
      assert(!ret);
   }

   for (uint32_t i = 0; i < vk_submit->signal_count; i++) {
      const struct vk_sync_signal *signal = &vk_submit->signals[i];
      const struct vk_drm_syncobj *syncobj =
         vk_sync_as_drm_syncobj(signal->sync);
      assert(syncobj);

      drmSyncobjTransfer(dev->drm_fd, syncobj->syncobj, signal->signal_value,
                         queue->syncobj_handle, 0, 0);
   }

   if (submit->utrace.queue_mask) {
      const struct vk_drm_syncobj *syncobj =
         vk_sync_as_drm_syncobj(queue->utrace.sync);

      drmSyncobjTransfer(dev->drm_fd, syncobj->syncobj,
                         queue->utrace.next_value++, queue->syncobj_handle, 0,
                         0);

      /* process flushed events after the syncobj is set up */
      u_trace_context_process(&dev->utrace.utctx, false);
   }

   drmSyncobjReset(dev->drm_fd, &queue->syncobj_handle, 1);
#endif
}

static void
panvk_queue_submit_process_debug(const struct panvk_queue_submit *submit,
                                 const struct vk_queue_submit *vk_submit)
{
   struct panvk_gpu_queue *queue = submit->queue;
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);
   struct pandecode_context *decode_ctx = submit->dev->debug.decode_ctx;

   if (PANVK_DEBUG(TRACE)) {
      const struct pan_kmod_dev_props *props =
         &submit->phys_dev->kmod.dev->props;

      /* First we invalidate all desc buffers to make sure we see GPU updates
       * on those. */
      for (uint32_t i = 0; i < vk_submit->command_buffer_count; i++) {
         struct panvk_cmd_buffer *cmdbuf = container_of(
            vk_submit->command_buffers[i], struct panvk_cmd_buffer, vk);

         panvk_pool_invalidate_maps(&cmdbuf->desc_pool);
      }

      pan_kmod_flush_bo_map_syncs(dev->kmod.dev);

      for (uint32_t i = 0; i < submit->qsubmit_count; i++) {
#ifdef PAN_WDDM
         /* rk3588gpu-win：改读流表；pan_wddm_queue_stream 与
          * drm_panthor_queue_submit 的 stream_size/queue_index/stream_addr
          * 同名，循环体不用分。pandecode 在 Win 构建里仍然链接
          *（vulkan/meson.build:208 libpanfrost_decode 无条件） */
         const struct pan_wddm_queue_stream *qsubmit = &submit->streams[i];
#else
         const struct drm_panthor_queue_submit *qsubmit = &submit->qsubmits[i];
#endif
         if (!qsubmit->stream_size)
            continue;

         pandecode_user_msg(decode_ctx, "CS %d on subqueue %d binaries\n\n", i,
                            qsubmit->queue_index);
         pandecode_cs_binary(decode_ctx, qsubmit->stream_addr,
                             qsubmit->stream_size, props->gpu_id);
         pandecode_user_msg(decode_ctx, "\n");
      }

      for (uint32_t i = 0; i < ARRAY_SIZE(queue->subqueues); i++) {
         panvk_priv_mem_readback(queue->subqueues[i].context, 0,
                                 struct panvk_cs_subqueue_context, ctx) {
            size_t trace_size =
               ctx->debug.tracebuf.cs - queue->subqueues[i].tracebuf.addr.dev;

            if (trace_size) {
               assert(
                  trace_size <= queue->subqueues[i].tracebuf.size ||
                  !"OOB access on the CS tracebuf, pass a bigger PANVK_CS_TRACEBUF_SIZE");

               assert(
                  !ctx->render.desc_ringbuf.ptr ||
                  ctx->render.desc_ringbuf.pos <=
                     queue->render_desc_ringbuf.size ||
                  !"OOB access on the desc tracebuf, pass a bigger PANVK_DESC_TRACEBUF_SIZE");

               uint64_t trace = queue->subqueues[i].tracebuf.addr.dev;

               pandecode_user_msg(decode_ctx, "\nCS traces on subqueue %d\n\n",
                                  i);
               pandecode_cs_trace(decode_ctx, trace, trace_size, props->gpu_id);
               pandecode_user_msg(decode_ctx, "\n");
            }
         }
      }
   }

   if (PANVK_DEBUG(DUMP))
      pandecode_dump_mappings(decode_ctx);

   if (PANVK_DEBUG(TRACE))
      pandecode_next_frame(decode_ctx);

   /* validate last after the command streams are dumped */
   if (submit->force_sync)
      panvk_per_arch(gpu_queue_check_status)(&queue->vk);
}

#ifdef PAN_WDDM
/* D3D12 一侧在 QueueSubmit2 之前记下这次提交的标记数据，之后清空。本函数只写
 * 队列对象的字段，不加锁：同一条队列的提交由 D3D12 前端串行化。 */
void
panvk_per_arch(gpu_queue_set_submit_markers)(
   struct vk_queue *vk_queue, const struct pan_wddm_submit_markers *markers)
{
   struct panvk_gpu_queue *queue =
      container_of(vk_queue, struct panvk_gpu_queue, vk);

   queue->submit_markers = markers;
}

uint32_t
panvk_per_arch(gpu_queue_submit_markers_dropped_for_test)(
   struct vk_queue *vk_queue)
{
   struct panvk_gpu_queue *queue =
      container_of(vk_queue, struct panvk_gpu_queue, vk);

   return p_atomic_read(&queue->submit_markers_dropped);
}
#endif

VkResult
panvk_per_arch(gpu_queue_submit)(struct vk_queue *vk_queue, struct vk_queue_submit *vk_submit)
{
   MESA_TRACE_FUNC();
   struct panvk_queue_submit_stack_storage stack_storage;
   struct panvk_queue_submit submit;
   VkResult result = VK_SUCCESS;

   struct panvk_gpu_queue *gpu_queue =
      container_of(vk_queue, struct panvk_gpu_queue, vk);

   if (vk_queue_is_lost(vk_queue)) {
      /* 丢失后不再有新提交，但已挂的 prelude 退休项要趁这里按丢失路径释放，
       * 不等这些再也不会到点的信号。 */
      panvk_queue_prelude_prune(gpu_queue, false);
      return VK_ERROR_DEVICE_LOST;
   }

   panvk_queue_prelude_prune(gpu_queue, false);
   const struct panvk_queue_progress saved_progress = gpu_queue->progress;
   uint32_t saved_req_resource[PANVK_SUBQUEUE_COUNT];

   for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
      saved_req_resource[j] = gpu_queue->subqueues[j].req_resource.mask;

   panvk_queue_submit_init(&submit, vk_queue);
   result = panvk_queue_submit_init_storage(&submit, vk_submit, &stack_storage);
   if (result != VK_SUCCESS)
      goto out;
   panvk_queue_submit_init_utrace(&submit, vk_submit);
   panvk_queue_submit_init_req_resource(&submit);
   panvk_queue_submit_init_waits(&submit, vk_submit);
   result = panvk_queue_submit_init_cmdbufs(&submit, vk_submit);
   if (result != VK_SUCCESS)
      goto out;

   if (panvk_priv_mem_check_alloc(submit.prelude_mem)) {
#ifdef PAN_WDDM
      submit.prelude_fence_point = ++submit.queue->prelude.point;
#else
      panvk_queue_submit_assign_prelude_points(&submit);
#endif
   }

#ifndef PAN_WDDM
   /* rk3588gpu-win：Win 没有 signal_ops 预建（见 process_signals） */
   panvk_queue_submit_init_signals(&submit, vk_submit);
#endif

   result = panvk_queue_submit_ioctl(&submit);
   if (result != VK_SUCCESS) {
#ifdef PAN_WDDM
      if (submit.prelude_fence_point &&
          submit.queue->prelude.point == submit.prelude_fence_point)
         submit.queue->prelude.point--;
#else
      panvk_queue_submit_revert_prelude_points(&submit);
#endif
      gpu_queue->progress = saved_progress;
      for (uint32_t j = 0; j < PANVK_SUBQUEUE_COUNT; j++)
         gpu_queue->subqueues[j].req_resource.mask = saved_req_resource[j];
      goto out;
   }

   if (panvk_priv_mem_check_alloc(submit.prelude_mem)) {
#ifdef PAN_WDDM
      VkResult sres = vk_wddm_sync_gpu_signal(
         submit.queue->group_handle, submit.queue->prelude.sync,
         submit.prelude_fence_point);
      if (sres != VK_SUCCESS) {
         /* 信号未发出：这个点永远不会被 signal，不能挂进可等待的退休项。
          * 队列已按丢失标记，直接回退本次点并让 cleanup 释放 prelude 内存。 */
         result = vk_queue_set_lost(
            &submit.queue->vk, "prelude fence signal failed: %d", sres);
         if (submit.queue->prelude.point == submit.prelude_fence_point)
            submit.queue->prelude.point--;
         goto out;
      }
      submit.prelude_retire->mem = submit.prelude_mem;
      submit.prelude_retire->fence_point = submit.prelude_fence_point;
      submit.prelude_retire->subqueue_mask = submit.prelude_subqueue_mask;
#else
      submit.prelude_retire->mem = submit.prelude_mem;
      submit.prelude_retire->subqueue_mask = submit.prelude_subqueue_mask;
      memcpy(submit.prelude_retire->fence_points,
             submit.prelude_fence_points,
             sizeof(submit.prelude_retire->fence_points));
#endif
      list_addtail(&submit.prelude_retire->node,
                   &submit.queue->prelude.retired);
      submit.prelude_mem = (struct panvk_priv_mem){0};
      submit.prelude_retire = NULL;
   }

   panvk_queue_submit_process_signals(&submit, vk_submit);
   panvk_queue_submit_process_debug(&submit, vk_submit);

out:
   panvk_queue_submit_cleanup_storage(&submit, &stack_storage);
   return result;
}

static uint32_t
panvk_queue_prelude_retired_count(struct panvk_gpu_queue *queue)
{
   uint32_t n = 0;

   list_for_each_entry(struct panvk_queue_prelude_retire, ent,
                       &queue->prelude.retired, node)
      n++;
   return n;
}

void
panvk_per_arch(gpu_queue_prelude_add_retire_for_test)(
   struct vk_queue *vk_queue, uint32_t subqueue_mask, uint64_t fence_point,
   const uint64_t fence_points[PANVK_SUBQUEUE_COUNT])
{
   struct panvk_gpu_queue *queue =
      container_of(vk_queue, struct panvk_gpu_queue, vk);
   struct panvk_device *dev = to_panvk_device(vk_queue->base.device);
   struct panvk_queue_prelude_retire *ent =
      vk_zalloc(&dev->vk.alloc, sizeof(*ent), 8,
                VK_SYSTEM_ALLOCATION_SCOPE_COMMAND);

   if (!ent)
      return;
   ent->fence_point = fence_point;
   ent->subqueue_mask = subqueue_mask;
   if (fence_points) {
      memcpy(ent->fence_points, fence_points,
             sizeof(ent->fence_points));
   }
   list_addtail(&ent->node, &queue->prelude.retired);
}

uint32_t
panvk_per_arch(gpu_queue_prelude_prune_for_test)(struct vk_queue *vk_queue,
                                                  bool wait_all)
{
   struct panvk_gpu_queue *queue =
      container_of(vk_queue, struct panvk_gpu_queue, vk);

   panvk_queue_prelude_prune(queue, wait_all);
   return panvk_queue_prelude_retired_count(queue);
}

uint32_t
panvk_per_arch(gpu_queue_prelude_destroy_cleanup_for_test)(
   struct vk_queue *vk_queue)
{
   struct panvk_gpu_queue *queue =
      container_of(vk_queue, struct panvk_gpu_queue, vk);

   panvk_queue_prelude_prune(queue, true);
   /* destroy_gpu_queue 在 prune 有界等待超时/失败后不会再次 prune；队列销毁
    * 必须无条件释放剩余退休项，不能把 prelude 内存和链表项泄漏到进程退出。 */
   panvk_queue_prelude_free_all(queue);
   return panvk_queue_prelude_retired_count(queue);
}

uint32_t
panvk_per_arch(gpu_queue_submit_utrace_storage_live_for_test)(void)
{
   return p_atomic_read(&submit_utrace_storage_live);
}

VkResult
panvk_per_arch(gpu_queue_submit_prepare_for_test)(
   struct vk_queue *vk_queue, struct vk_queue_submit *vk_submit,
   struct panvk_queue_submit_test_result *out)
{
   struct panvk_queue_submit_stack_storage stack_storage = {0};
   struct panvk_queue_submit submit;

   struct panvk_gpu_queue *queue =
      container_of(vk_queue, struct panvk_gpu_queue, vk);
   const struct panvk_queue_progress saved_progress = queue->progress;

   memset(out, 0, sizeof(*out));
   panvk_queue_submit_init(&submit, vk_queue);

   VkResult result =
      panvk_queue_submit_init_storage(&submit, vk_submit, &stack_storage);
   if (result != VK_SUCCESS)
      return result;

   panvk_queue_submit_init_utrace(&submit, vk_submit);
   panvk_queue_submit_init_req_resource(&submit);
   panvk_queue_submit_init_waits(&submit, vk_submit);
   result = panvk_queue_submit_init_cmdbufs(&submit, vk_submit);
   if (result == VK_SUCCESS) {
      const bool has_prelude = panvk_priv_mem_check_alloc(submit.prelude_mem);
      const uint64_t prelude_base =
         has_prelude ? panvk_priv_mem_dev_addr(submit.prelude_mem) : 0;
      const uint64_t prelude_end =
         prelude_base +
         (uint64_t)submit.prelude_max_slots * PANVK_PRELUDE_SLOT_BYTES;
      const uint32_t count =
         MIN2(submit.qsubmit_count, (uint32_t)ARRAY_SIZE(out->streams));

      out->stream_count = submit.qsubmit_count;
      out->prelude_max_slots = submit.prelude_max_slots;
      out->prelude_slots_used = submit.prelude_next_slot;
      out->prelude_subqueue_mask = submit.prelude_subqueue_mask;
      out->progress_after = queue->progress;
      queue->progress = saved_progress;
      for (uint32_t i = 0; i < count; i++) {
#ifdef PAN_WDDM
         const struct pan_wddm_queue_stream *s = &submit.streams[i];
         out->streams[i].queue_index = s->queue_index;
         out->streams[i].stream_size = s->stream_size;
         out->streams[i].stream_addr = s->stream_addr;
#else
         const struct drm_panthor_queue_submit *s = &submit.qsubmits[i];
         out->streams[i].queue_index = s->queue_index;
         out->streams[i].stream_size = s->stream_size;
         out->streams[i].stream_addr = s->stream_addr;
#endif
         if (has_prelude && out->streams[i].stream_addr >= prelude_base &&
             out->streams[i].stream_addr < prelude_end) {
            out->streams[i].is_prelude = true;
            out->prelude_count++;
            const uint64_t off = out->streams[i].stream_addr - prelude_base;
            const uint8_t *src =
               (const uint8_t *)panvk_priv_mem_host_addr(submit.prelude_mem) +
               off;
            const uint32_t n = MIN2(out->streams[i].stream_size,
                                    (uint32_t)sizeof(out->streams[i].head));
            memcpy(out->streams[i].head, src, n);
         }
      }

#ifndef PAN_WDDM
      /* 走真实非 WDDM 的 prelude 信号规划：按实际放了 prelude 的子队列分配
       * 时间线点并构造 signal-only qsubmit，把 qsubmit 的 queue_index 集合与
       * 信号点回报给单测核对。测试不真正提交，回退本次点。 */
      if (has_prelude) {
         uint64_t saved_points[PANVK_SUBQUEUE_COUNT];

         memcpy(saved_points, queue->prelude.points, sizeof(saved_points));
         panvk_queue_submit_assign_prelude_points(&submit);
         const uint32_t signal_start = submit.qsubmit_count;
         panvk_queue_submit_init_prelude_signals(&submit);
         for (uint32_t k = signal_start; k < submit.qsubmit_count; k++) {
            const struct drm_panthor_queue_submit *q = &submit.qsubmits[k];
            out->prelude_signal_queue_mask |=
               BITFIELD_BIT(q->queue_index);
            if (q->syncs.count == 1) {
               const struct drm_panthor_sync_op *op =
                  (const struct drm_panthor_sync_op *)(uintptr_t)q->syncs.array;
               out->prelude_signal_values[q->queue_index] =
                  op->timeline_value;
            }
         }
         memcpy(queue->prelude.points, saved_points, sizeof(saved_points));
      }
#endif
   }

   panvk_queue_submit_cleanup_storage(&submit, &stack_storage);
   return result;
}

VkResult
panvk_per_arch(create_gpu_queue)(struct panvk_device *dev,
                                 const VkDeviceQueueCreateInfo *create_info,
                                 uint32_t queue_idx,
                                 struct vk_queue **out_queue)
{
   struct panvk_gpu_queue *queue = vk_zalloc(&dev->vk.alloc, sizeof(*queue), 8,
                                         VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!queue)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   VkResult result =
      vk_queue_init(&queue->vk, &dev->vk, create_info, queue_idx);
   if (result != VK_SUCCESS)
      goto err_free_queue;

#ifdef PAN_WDDM
   /* rk3588gpu-win：内部同步对象 = vk_wddm_sync 时间线（每队列裸 monitored
    * fence），代替 drmSyncobjCreate（WDDM 没有 fd/Syncobj）。
    * 时间线类型 = supported_sync_types[0]（4a 的 glue 注册顺序，
    * panvk_physical_device.c；init_utrace 同口径） */
   const struct vk_sync_type *sync_type =
      dev->vk.physical->supported_sync_types[0];
   assert(sync_type && (sync_type->features & VK_SYNC_FEATURE_TIMELINE));

   result = vk_sync_create(&dev->vk, sync_type, VK_SYNC_IS_TIMELINE, 0,
                           &queue->internal_sync);
   if (result != VK_SUCCESS)
      goto err_finish_queue;

   queue->internal_point = 0;

   result = vk_sync_create(&dev->vk, sync_type, VK_SYNC_IS_TIMELINE, 0,
                           &queue->prelude.sync);
   if (result != VK_SUCCESS)
      goto err_destroy_syncobj;
#else
   int ret = drmSyncobjCreate(dev->drm_fd, 0, &queue->syncobj_handle);
   if (ret) {
      result = panvk_errorf(dev, VK_ERROR_INITIALIZATION_FAILED,
                            "Failed to create our internal sync object");
      goto err_finish_queue;
   }

   const struct vk_sync_type *sync_type =
      to_panvk_physical_device(dev->vk.physical)->sync_types[0];
   assert(sync_type && (sync_type->features & VK_SYNC_FEATURE_TIMELINE));
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      result = vk_sync_create(&dev->vk, sync_type, VK_SYNC_IS_TIMELINE, 0,
                              &queue->prelude.syncs[i]);
      if (result != VK_SUCCESS)
         goto err_destroy_prelude_sync;
   }
#endif

   result = init_tiler(queue);
   if (result != VK_SUCCESS)
      goto err_destroy_prelude_sync;

   result = init_queue_poly_heap(queue);
   if (result != VK_SUCCESS)
      goto err_cleanup_tiler;

   result = create_group(queue, get_group_priority(create_info));
   if (result != VK_SUCCESS)
      goto err_cleanup_poly_heap;

   result = init_queue(queue);
   if (result != VK_SUCCESS)
      goto err_destroy_group;

   queue->vk.driver_submit = panvk_per_arch(gpu_queue_submit);
   *out_queue = &queue->vk;
   return VK_SUCCESS;

err_destroy_group:
   destroy_group(queue);

err_cleanup_poly_heap:
   cleanup_queue_poly_heap(queue);

err_cleanup_tiler:
   cleanup_tiler(queue);

err_destroy_prelude_sync:
#ifdef PAN_WDDM
   vk_sync_destroy(&dev->vk, queue->prelude.sync);
#else
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      if (queue->prelude.syncs[i])
         vk_sync_destroy(&dev->vk, queue->prelude.syncs[i]);
   }
#endif

err_destroy_syncobj:
#ifdef PAN_WDDM
   vk_sync_destroy(&dev->vk, queue->internal_sync);
#else
   drmSyncobjDestroy(dev->drm_fd, queue->syncobj_handle);
#endif

err_finish_queue:
   vk_queue_finish(&queue->vk);

err_free_queue:
   vk_free(&dev->vk.alloc, queue);
   return result;
}

void
panvk_per_arch(destroy_gpu_queue)(struct vk_queue *vk_queue)
{
   struct panvk_gpu_queue *queue = container_of(vk_queue, struct panvk_gpu_queue, vk);
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

#ifdef PAN_WDDM
   const uint32_t unknown = p_atomic_read(&queue->group_state_unknown_count);
   if (unknown > 1)
      mesa_logw("panvk: queue %p (hContext=0x%x): group state query failed "
                "with err=-ENOMEM %u times in total",
                (void *)queue, queue->group_handle, unknown);
#endif

   panvk_queue_prelude_prune(queue, true);
   /* 有界 prune 超时/失败时链表仍可能有未确认的退休项；队列马上销毁，无条件
    * 释放剩余项，避免宿主项与 prelude 内存泄漏。 */
   panvk_queue_prelude_free_all(queue);
   cleanup_queue(queue);
   destroy_group(queue);
   cleanup_queue_poly_heap(queue);
   cleanup_tiler(queue);
#ifdef PAN_WDDM
   vk_sync_destroy(&dev->vk, queue->prelude.sync);
#else
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      if (queue->prelude.syncs[i])
         vk_sync_destroy(&dev->vk, queue->prelude.syncs[i]);
   }
#endif
#ifdef PAN_WDDM
   /* rk3588gpu-win：内部时间线走 runtime 通用接口 */
   vk_sync_destroy(&dev->vk, queue->internal_sync);
#else
   drmSyncobjDestroy(dev->drm_fd, queue->syncobj_handle);
#endif
   vk_queue_finish(&queue->vk);
   vk_free(&dev->vk.alloc, queue);
}

void
panvk_per_arch(gpu_queue_poly_heap_addrs)(const struct vk_queue *vk_queue,
                                          uint64_t *state, uint64_t *buffer)
{
   if (vk_queue == NULL) {
      *state = 0;
      *buffer = 0;
      return;
   }

   const struct panvk_gpu_queue *queue =
      container_of(vk_queue, const struct panvk_gpu_queue, vk);

   *state = queue->poly_heap.state ? queue->poly_heap.state->addr.dev : 0;
   *buffer = queue->poly_heap.buffer ? queue->poly_heap.buffer->addr.dev : 0;
}

VkResult
panvk_per_arch(gpu_queue_check_status)(struct vk_queue *vk_queue)
{
   struct panvk_gpu_queue *queue = container_of(vk_queue, struct panvk_gpu_queue, vk);
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

   /* check for CS error and treat it as device lost */
   for (uint32_t i = 0; i < PANVK_SUBQUEUE_COUNT; i++) {
      panvk_priv_mem_readback(queue->subqueues[i].context, 0,
                              struct panvk_cs_subqueue_context, subq_ctx) {
         if (subq_ctx->last_error != 0)
            return vk_queue_set_lost(&queue->vk, "CS_FAULT");
      }
   }

#ifdef PAN_WDDM
   /* rk3588gpu-win：Escape 0xC0A 按 hContext 定位（见 driver/escape.c）
    * RKGPU_PANTHOR_GROUP_STATE_* 与 DRM_PANTHOR_GROUP_STATE_*
    * 同值（rk3588gpu_uapi.h） */
   uint32_t state = 0, fatal_queues = 0, nt = 0;
   int ret = pan_wddm_kmod_group_get_state_nt(dev->kmod.dev,
                                              queue->group_handle, &state,
                                              &fatal_queues, &nt);

   /* 三种结果的取舍见 panvk_group_state.h。运行时要求返回 VK_ERROR_DEVICE_LOST
    * 之前已标记丢失，所以判丢的分支一律经 vk_queue_set_lost 返回。 */
   switch (panvk_group_state_judge(ret, state)) {
   case PANVK_GROUP_STATE_OK:
      return VK_SUCCESS;

   case PANVK_GROUP_STATE_UNKNOWN:
      panvk_group_state_note_unknown(&queue->group_state_unknown_count, queue,
                                     queue->group_handle, ret, nt);
      return VK_SUCCESS;

   case PANVK_GROUP_STATE_LOST:
   default:
      return vk_queue_set_lost(&queue->vk,
                               "group state: hContext=0x%x, err=%d, nt=0x%08x, "
                               "state=0x%x, fatal_queues=0x%x",
                               queue->group_handle, ret, nt, state,
                               fatal_queues);
   }
#else
   struct drm_panthor_group_get_state state = {
      .group_handle = queue->group_handle,
   };

   int ret = pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_PANTHOR_GROUP_GET_STATE,
                            &state);
   if (!ret && !state.state)
      return VK_SUCCESS;

   vk_queue_set_lost(&queue->vk,
                     "group state: err=%d, state=0x%x, fatal_queues=0x%x", ret,
                     state.state, state.fatal_queues);

   return VK_ERROR_DEVICE_LOST;
#endif
}

/*
 * VK_KHR_win32_keyed_mutex 的入口。只在 Windows 档定义：其余档没有 D3DKMT 的
 * 键控互斥原语，vk_common_QueueSubmit2 照旧接管入口。
 *
 * 队列上的提交可能来自 GPU 队列（有 WDDM 组号，keyed mutex 的 GPU 等与信号
 * 排在它的上下文上）或绑定队列（没有组号，带 keyed mutex 结构的提交拒绝）。
 * 用 driver_submit 区分两者，不按对象类型判：两个队列都是 VkQueue。
 */
#ifdef _WIN32
/* 键控互斥的提交上下文：GPU 队列交组号与内部时间线（跨队列释放时，释放队列
 * 等取得队列在取得那次提交之后信号的点）；绑定队列三项都是空 */
static struct panvk_keyed_mutex_ctx
panvk_per_arch(keyed_mutex_ctx)(struct vk_queue *queue)
{
   struct panvk_device *device = to_panvk_device(queue->base.device);
   struct panvk_keyed_mutex_ctx ctx = {
      .kmod_dev = device->kmod.dev,
      .queue = queue,
   };

   if (queue->driver_submit == panvk_per_arch(gpu_queue_submit)) {
      struct panvk_gpu_queue *gpu_queue =
         panvk_gpu_queue_from_handle((VkQueue)queue);

      ctx.hcontext = gpu_queue->group_handle;
      ctx.queue_sync = gpu_queue->internal_sync;
      ctx.queue_point = &gpu_queue->internal_point;
   }
   return ctx;
}

VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(QueueSubmit2)(VkQueue _queue, uint32_t submitCount,
                             const VkSubmitInfo2 *pSubmits, VkFence _fence)
{
   VK_FROM_HANDLE(vk_queue, queue, _queue);
   const struct panvk_keyed_mutex_ctx ctx =
      panvk_per_arch(keyed_mutex_ctx)(queue);

   return panvk_keyed_mutex_submit2(&ctx, submitCount, pSubmits, _fence,
                                    &panvk_keyed_mutex_kmod_ops);
}

/*
 * v1 入口。VK_KHR_win32_keyed_mutex 的结构可以挂在 VkSubmitInfo 与
 * VkSubmitInfo2 上；上游 vk_common_QueueSubmit 转 VkSubmitInfo2 时只复制
 * VkPerformanceQuerySubmitInfoKHR，不复制键控互斥结构，因此 v1 提交的键控
 * 互斥到不了 QueueSubmit2，必须在入口这一层转一次。
 *
 * 转换（字段口径照 vk_common_QueueSubmit）与键控互斥结构的复制在
 * panvk_keyed_mutex_submit_v1 里，本函数只取队列的提交上下文。
 */
VKAPI_ATTR VkResult VKAPI_CALL
panvk_per_arch(QueueSubmit)(VkQueue _queue, uint32_t submitCount,
                            const VkSubmitInfo *pSubmits, VkFence _fence)
{
   VK_FROM_HANDLE(vk_queue, queue, _queue);
   const struct panvk_keyed_mutex_ctx ctx =
      panvk_per_arch(keyed_mutex_ctx)(queue);

   return panvk_keyed_mutex_submit_v1(&ctx, submitCount, pSubmits, _fence,
                                      &panvk_keyed_mutex_kmod_ops);
}
#endif /* _WIN32 */
