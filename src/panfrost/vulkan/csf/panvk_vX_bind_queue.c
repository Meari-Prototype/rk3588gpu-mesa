/*
 * Copyright © 2024 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#ifdef PAN_WDDM
/* vk_wddm_sync.h 在 Windows 档带进 windows.h 与 d3dkmthk.h，这两个宏必须先于
 * 任何可能引入 windows.h 的头（csf/panvk_vX_gpu_queue.c 同样的约定）。 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include <inttypes.h>

#include "drm-uapi/panthor_drm.h"

#include "genxml/cs_builder.h"
#include "genxml/decode.h"

#include "panvk_buffer.h"
#include "panvk_cmd_buffer.h"
#include "panvk_device_memory.h"
#include "panvk_macros.h"
#include "panvk_queue.h"
#include "panvk_utrace.h"
#include "panvk_sparse.h"

#include "util/bitscan.h"
#include "util/log.h"
#include "util/os_time.h"
#include "util/u_atomic.h"
#include "vk_drm_syncobj.h"
#include "vk_log.h"
#ifdef PAN_WDDM
#include <errno.h>

#include "lib/kmod/pan_wddm_fence.h"
#include "panvk_sparse_ops.h"
#include "vk_sync_binary.h"
#include "vk_sync_dummy.h"
#include "vk_sync_timeline.h"
#include "vk_wddm_sync.h"
#endif

#ifndef PAN_WDDM
struct panvk_bind_queue_submit_sync_ops {
   struct drm_panthor_sync_op *all;
   size_t all_count;
   struct drm_panthor_sync_op *waits;
   size_t wait_count;
   struct drm_panthor_sync_op *signals;
   size_t signal_count;

   struct drm_panthor_sync_op small_storage[4];
};

static void
panvk_bind_queue_submit_sync_ops_init(
   struct panvk_bind_queue_submit_sync_ops *sync_ops,
   const struct vk_queue_submit *vk_submit,
   const struct drm_panthor_sync_op *extra_signal)
{
   size_t signal_count = vk_submit->signal_count;
   if (extra_signal)
      signal_count++;

   size_t all_count = vk_submit->wait_count + signal_count;

   sync_ops->all = all_count <= ARRAY_SIZE(sync_ops->small_storage)
                         ? sync_ops->small_storage
                         : malloc(sizeof(*sync_ops->all) * all_count);
   sync_ops->all_count = all_count;

   sync_ops->waits = sync_ops->all;
   sync_ops->wait_count = vk_submit->wait_count;

   sync_ops->signals = sync_ops->all + vk_submit->wait_count;
   sync_ops->signal_count = signal_count;

   for (uint32_t i = 0; i < vk_submit->wait_count; i++) {
      const struct vk_sync_wait *wait = &vk_submit->waits[i];
      const struct vk_drm_syncobj *syncobj = vk_sync_as_drm_syncobj(wait->sync);
      assert(syncobj);

      sync_ops->waits[i] = (struct drm_panthor_sync_op){
         .flags = (syncobj->base.flags & VK_SYNC_IS_TIMELINE
                      ? DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ
                      : DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ) |
                  DRM_PANTHOR_SYNC_OP_WAIT,
         .handle = syncobj->syncobj,
         .timeline_value = wait->wait_value,
      };
   }

   uint32_t signal_idx = 0;
   for (uint32_t i = 0; i < vk_submit->signal_count; i++) {
      const struct vk_sync_signal *signal = &vk_submit->signals[i];
      const struct vk_drm_syncobj *syncobj =
         vk_sync_as_drm_syncobj(signal->sync);
      assert(syncobj);

      sync_ops->signals[signal_idx++] = (struct drm_panthor_sync_op){
         .flags = (syncobj->base.flags & VK_SYNC_IS_TIMELINE
                      ? DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ
                      : DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ) |
                  DRM_PANTHOR_SYNC_OP_SIGNAL,
         .handle = syncobj->syncobj,
         .timeline_value = signal->signal_value,
      };
   }
   if (extra_signal)
      sync_ops->signals[signal_idx++] = *extra_signal;
   assert(signal_idx == signal_count);
}

static void
panvk_bind_queue_submit_sync_ops_cleanup(
   struct panvk_bind_queue_submit_sync_ops *sync_ops)
{
   if (sync_ops->all != sync_ops->small_storage)
      free(sync_ops->all);
}
#endif

#ifdef PAN_WDDM
/*
 * Windows 上绑定队列的一次提交（一个 vk_queue_submit）全部排在设备稀疏上下文
 * 上，提交线程不在 CPU 上等：GPU 等全部等待信号量 → GPU 信号稀疏上下文的栅栏
 * 到 N → 各对象的页表更新以 N 起为同步点只排队、随后在同一上下文上 GPU 等完成点
 * D → GPU 信号全部信号信号量与栅栏。次序与理由见 panvk_sparse_ops.h 的
 * panvk_sparse_queue_run；页表更新只排队的模式见 panvk_sparse.h 的
 * PANVK_SPARSE_BIND_QUEUED。
 *
 * 信号量与栅栏在上下文里于 D 之后才被 GPU 信号，因此在 GPU 侧等这些信号量的
 * 队列（PanVK 是原生时间线加立即提交，等待可以先于信号提交）看到信号时，页表
 * 更新已经执行完。
 *
 * 一次 vkQueueBindSparse 的多个 VkBindSparseInfo 由运行时拆成多次提交（或在
 * 前一次没有信号、后一次没有等待时合成一次），各次依次排在同一上下文上，次序由
 * 上下文保证。
 */
struct panvk_bind_queue_submit {
   struct panvk_device *dev;
   const struct vk_queue_submit *vk_submit;

   /* 设备稀疏上下文的上下文与栅栏；value 是取得时的当前点 */
   struct panvk_sparse_sync_point ctx;

   /* 失败一步的结果：result 交给调用方，ret 是原语的返回码（没有时为 0），
    * object 是失败的对象（信号量、栅栏或绑定的 Vulkan 对象），value 是该步的点 */
   VkResult result;
   int ret;
   const void *object;
   uint64_t value;
};

static void
panvk_bind_queue_submit_init(struct panvk_bind_queue_submit *submit,
                             struct vk_queue *vk_queue,
                             struct vk_queue_submit *vk_submit)
{
   *submit = (struct panvk_bind_queue_submit){
      .dev = to_panvk_device(vk_queue->base.device),
      .vk_submit = vk_submit,
      .result = VK_SUCCESS,
   };
}

static void
panvk_bind_queue_submit_cleanup(struct panvk_bind_queue_submit *submit)
{
   (void)submit;
}

/* vk_sync 类型的名字，写进原因行。vk_sync_type 没有名字字段，按运行时与本驱动
 * 登记的类型逐个比较。 */
static const char *
panvk_bind_queue_sync_type_name(const struct panvk_device *dev,
                                const struct vk_sync_type *type)
{
   const struct vk_sync_type *const *types = dev->vk.physical->supported_sync_types;

   if (vk_sync_type_is_dummy(type))
      return "vk_sync_dummy";
   if (vk_sync_type_is_vk_sync_binary(type))
      return "vk_sync_binary";
   if (vk_sync_type_is_vk_sync_timeline(type))
      return "vk_sync_timeline";
   for (uint32_t i = 0; types != NULL && types[i] != NULL; i++) {
      if (types[i] == type)
         return i == 0 ? "vk_wddm_sync timeline" : "vk_wddm_sync registered type";
   }
   return "unregistered";
}

/*
 * GPU 等待与信号只对 vk_wddm_sync 成立。到这里时运行时已把二值包装换成底层时间线
 * 与点、把 vk_sync_dummy 的等待去掉（vk_queue_submit_final 调 vk_sync_wait_unwrap
 * 与 vk_sync_signal_unwrap），物理设备登记的类型只有 vk_wddm_sync 时间线、栅栏
 * 类型与二值包装（panvk_physical_device.c 的 get_device_sync_types），因此其它
 * 类型不应出现。出现时写一行原因（下标、类型名、特征）并返回 VK_ERROR_UNKNOWN，
 * 一个操作都不排。
 */
static VkResult
panvk_bind_queue_check_syncs(const struct panvk_device *dev,
                             const struct vk_queue_submit *vk_submit)
{
   const struct vk_sync_type *const *types = dev->vk.physical->supported_sync_types;
   static uint32_t refused;

   for (uint32_t i = 0; i < vk_submit->wait_count; i++) {
      struct vk_sync *sync = vk_submit->waits[i].sync;
      struct vk_wddm_sync *wsync;
      uint64_t value;

      if (vk_wddm_sync_resolve(sync, vk_submit->waits[i].wait_value, &wsync,
                               &value) == VK_SUCCESS)
         continue;

      if (p_atomic_inc_return(&refused) == 1)
         mesa_loge("panvk: sparse bind queue submit refused (object=wait "
                   "semaphore index=%u field=sync type value=%s features=0x%x "
                   "wait_value=%" PRIu64 "): the device sparse context can only "
                   "GPU-wait for vk_wddm_sync objects; nothing is queued",
                   i, panvk_bind_queue_sync_type_name(dev, sync->type),
                   (unsigned)sync->type->features,
                   vk_submit->waits[i].wait_value);
      return VK_ERROR_UNKNOWN;
   }

   for (uint32_t i = 0; i < vk_submit->signal_count; i++) {
      struct vk_sync *sync = vk_submit->signals[i].sync;
      bool registered = false;

      /* 信号对象可以是时间线信号量（二值信号量已换成它）或栅栏类型；两者都是
       * 物理设备登记的类型，二值包装此时已不出现。 */
      for (uint32_t t = 0; types != NULL && types[t] != NULL; t++) {
         if (types[t] == sync->type && !vk_sync_type_is_vk_sync_binary(types[t]))
            registered = true;
      }
      if (registered)
         continue;

      if (p_atomic_inc_return(&refused) == 1)
         mesa_loge("panvk: sparse bind queue submit refused (object=signal "
                   "semaphore or fence index=%u field=sync type value=%s "
                   "features=0x%x signal_value=%" PRIu64 "): the device sparse "
                   "context can only GPU-signal vk_wddm_sync objects; nothing "
                   "is queued",
                   i, panvk_bind_queue_sync_type_name(dev, sync->type),
                   (unsigned)sync->type->features,
                   vk_submit->signals[i].signal_value);
      return VK_ERROR_UNKNOWN;
   }

   return VK_SUCCESS;
}

static VkResult
panvk_bind_queue_ret_to_result(int ret)
{
   return ret == -ENODEV ? VK_ERROR_DEVICE_LOST : VK_ERROR_UNKNOWN;
}

/* 第 1 步：一次 WaitForSynchronizationObjectFromGpu 带全部等待对象。 */
static int
panvk_bind_queue_op_wait_all(void *data)
{
   struct panvk_bind_queue_submit *submit = data;
   const struct vk_queue_submit *vk_submit = submit->vk_submit;
   VkResult result;

   /* 没有等待对象时这一步什么也不做：vk_wddm_sync_gpu_wait 对 count 为 0 直接返回
    * 成功，两个数组不会被读（panvk_sparse_queue_run 也只在有等待对象时调本回调）。
    * 提前返回还让 gcc 不再对这两个栈数组报 -Wmaybe-uninitialized，见
    * util/stack_array.h 文件头的说明。 */
   if (vk_submit->wait_count == 0)
      return 0;

   STACK_ARRAY(struct vk_sync *, syncs, vk_submit->wait_count);
   STACK_ARRAY(uint64_t, values, vk_submit->wait_count);

   for (uint32_t i = 0; i < vk_submit->wait_count; i++) {
      syncs[i] = vk_submit->waits[i].sync;
      values[i] = vk_submit->waits[i].wait_value;
   }

   result = vk_wddm_sync_gpu_wait((D3DKMT_HANDLE)submit->ctx.hcontext,
                                  vk_submit->wait_count, syncs, values);

   STACK_ARRAY_FINISH(syncs);
   STACK_ARRAY_FINISH(values);

   if (result != VK_SUCCESS) {
      submit->result = result;
      submit->object = vk_submit->waits[0].sync;
      submit->value = vk_submit->waits[0].wait_value;
      return -1;
   }
   return 0;
}

/* 第 2 步：在稀疏上下文上 GPU 信号它自己的栅栏到 value。 */
static int
panvk_bind_queue_op_signal_ctx(void *data, uint64_t value)
{
   struct panvk_bind_queue_submit *submit = data;
   const int ret = pan_wddm_fence_signal_from_gpu(
      submit->dev->kmod.dev, submit->ctx.hcontext, &submit->ctx.fence, value);

   if (ret != 0) {
      submit->result = panvk_bind_queue_ret_to_result(ret);
      submit->ret = ret;
      submit->value = value;
      return ret;
   }
   return 0;
}

/* 第 3 步：下标按缓冲、图像不透明区间、图像区域的次序排；每个对象一个 batch。 */
static int
panvk_bind_queue_op_bind(void *data, uint32_t index, uint64_t after,
                         uint64_t *done)
{
   struct panvk_bind_queue_submit *submit = data;
   const struct vk_queue_submit *vk_submit = submit->vk_submit;
   struct panvk_sparse_bind_batch batch = { 0 };
   const struct panvk_sparse_sync_point sync = {
      .hcontext = submit->ctx.hcontext,
      .fence = submit->ctx.fence,
      .value = after,
   };
   uint64_t out = 0;
   VkResult result;

   if (index < vk_submit->buffer_bind_count) {
      const VkSparseBufferMemoryBindInfo *in = &vk_submit->buffer_binds[index];

      batch.buffer = panvk_buffer_from_handle(in->buffer);
      batch.opaque = in->pBinds;
      batch.opaque_count = in->bindCount;
      submit->object = batch.buffer;
   } else if (index - vk_submit->buffer_bind_count <
              vk_submit->image_opaque_bind_count) {
      const VkSparseImageOpaqueMemoryBindInfo *in =
         &vk_submit->image_opaque_binds[index - vk_submit->buffer_bind_count];

      batch.image = panvk_image_from_handle(in->image);
      batch.opaque = in->pBinds;
      batch.opaque_count = in->bindCount;
      submit->object = batch.image;
   } else {
      const VkSparseImageMemoryBindInfo *in =
         &vk_submit->image_binds[index - vk_submit->buffer_bind_count -
                                 vk_submit->image_opaque_bind_count];

      batch.image = panvk_image_from_handle(in->image);
      batch.image_binds = in->pBinds;
      batch.image_bind_count = in->bindCount;
      submit->object = batch.image;
   }

   /* 只排队：Flags.DoNotWait 为 0、入口不在 CPU 上等，排出之后在同一上下文上
    * GPU 等完成点。失败时 out 为 0 表示一块都没有排出。 */
   result = panvk_sparse_bind_after(submit->dev, &batch, &sync,
                                    PANVK_SPARSE_BIND_QUEUED, &out);
   if (out > after)
      *done = out;
   else
      *done = after;

   if (result != VK_SUCCESS) {
      submit->result = result;
      submit->value = after;
      return -1;
   }
   return 0;
}

/* 第 4 步：逐个 GPU 信号；栅栏按奇偶编码的目标点在 vk_wddm_sync_gpu_signal 里
 * 取（规范保证发信号时栅栏未发信号且没有排队的信号）。 */
static int
panvk_bind_queue_op_signal_all(void *data)
{
   struct panvk_bind_queue_submit *submit = data;
   const struct vk_queue_submit *vk_submit = submit->vk_submit;

   for (uint32_t i = 0; i < vk_submit->signal_count; i++) {
      const struct vk_sync_signal *signal = &vk_submit->signals[i];
      const VkResult result = vk_wddm_sync_gpu_signal(
         (D3DKMT_HANDLE)submit->ctx.hcontext, signal->sync,
         signal->signal_value);

      if (result != VK_SUCCESS) {
         submit->result = result;
         submit->object = signal->sync;
         submit->value = signal->signal_value;
         return -1;
      }
   }
   return 0;
}

static const struct panvk_sparse_queue_ops panvk_bind_queue_ops = {
   .wait_all = panvk_bind_queue_op_wait_all,
   .signal_ctx = panvk_bind_queue_op_signal_ctx,
   .bind = panvk_bind_queue_op_bind,
   .signal_all = panvk_bind_queue_op_signal_all,
};
#endif /* PAN_WDDM */

#ifndef PAN_WDDM
struct panvk_bind_queue_submit {
   struct panvk_bind_queue *queue;

   bool force_sync;

   struct panvk_bind_queue_submit_sync_ops sync_ops;

   struct drm_panthor_vm_bind_op *bind_ops;
   size_t bind_op_count; /* number of bind ops buffered */
   size_t bind_op_cap;   /* size of the bind op buffer */

   struct drm_panthor_vm_bind_op bind_op_small_storage[16];
};

static void
panvk_bind_queue_submit_init(struct panvk_bind_queue_submit *submit,
                             struct vk_queue *vk_queue,
                             struct vk_queue_submit *vk_submit)
{
   struct panvk_bind_queue *queue =
      container_of(vk_queue, struct panvk_bind_queue, vk);

   const bool force_sync = PANVK_DEBUG(SYNC);

   *submit = (struct panvk_bind_queue_submit){
      .queue = queue,
      .force_sync = force_sync,
   };

   struct drm_panthor_sync_op syncobj_signal = {
      .flags =
         DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ | DRM_PANTHOR_SYNC_OP_SIGNAL,
      .handle = queue->syncobj_handle,
   };

   panvk_bind_queue_submit_sync_ops_init(&submit->sync_ops, vk_submit,
                                         force_sync ? &syncobj_signal : NULL);

   /* TODO: guess how many bind ops we'll need and allocate that much, unless
    * it's too much
    */
   uint32_t bind_op_cap = ARRAY_SIZE(submit->bind_op_small_storage);

   submit->bind_ops = bind_op_cap <= ARRAY_SIZE(submit->bind_op_small_storage)
                         ? submit->bind_op_small_storage
                         : malloc(sizeof(*submit->bind_ops) * bind_op_cap);
   submit->bind_op_cap = bind_op_cap;
}

static void
panvk_bind_queue_submit_cleanup(struct panvk_bind_queue_submit *submit)
{
   panvk_bind_queue_submit_sync_ops_cleanup(&submit->sync_ops);

   if (submit->bind_ops != submit->bind_op_small_storage)
      free(submit->bind_ops);
}

static int
panvk_bind_queue_submit_flush(struct panvk_bind_queue_submit *submit)
{
   struct panvk_device *dev = to_panvk_device(submit->queue->vk.base.device);

   if (submit->bind_op_count == 0)
      return 0;

   struct drm_panthor_vm_bind req = {
      .vm_id = dev->kmod.vm->handle,
      .flags = DRM_PANTHOR_VM_BIND_ASYNC,
      .ops = DRM_PANTHOR_OBJ_ARRAY(submit->bind_op_count, submit->bind_ops),
   };
   int ret = pan_kmod_ioctl(dev->drm_fd, DRM_IOCTL_PANTHOR_VM_BIND, &req);
   submit->bind_op_count = 0;
   return ret;
}

static int
panvk_bind_queue_submit_vm_bind(
   struct panvk_bind_queue_submit *submit,
   const struct drm_panthor_vm_bind_op *op)
{
   if (submit->bind_op_count == submit->bind_op_cap) {
      int ret = panvk_bind_queue_submit_flush(submit);
      if (ret)
         return ret;
   }

   struct drm_panthor_vm_bind_op tmp = *op;
   assert(!tmp.syncs.array);
   if (submit->sync_ops.wait_count > 0) {
      tmp.syncs = (struct drm_panthor_obj_array)DRM_PANTHOR_OBJ_ARRAY(
         submit->sync_ops.wait_count, submit->sync_ops.waits);
      submit->sync_ops.wait_count = 0;
   }

   assert(submit->bind_op_count < submit->bind_op_cap);
   submit->bind_ops[submit->bind_op_count++] = tmp;

   return 0;
}

static int
panvk_bind_queue_submit_process_signals(struct panvk_bind_queue_submit *submit)
{
   struct panvk_bind_queue *queue = submit->queue;
   struct panvk_device *device =
      to_panvk_device(queue->vk.base.device);

   struct drm_panthor_vm_bind_op tmp = {
      .flags = DRM_PANTHOR_VM_BIND_OP_TYPE_SYNC_ONLY,
   };

   struct drm_panthor_vm_bind_op *op = submit->bind_op_count > 0
      ? &submit->bind_ops[submit->bind_op_count - 1]
      : &tmp;

   assert(!op->syncs.array ||
          (op->syncs.array == (__u64)(uintptr_t)submit->sync_ops.waits &&
           op->syncs.count > 0));

   /* If we
    * - have not processed waits (i.e. have not done any bind ops at all), or
    * - the op we're about to make do signals already waits
    *
    * the op will be made to do all the sync ops.
    */
   op->syncs = submit->sync_ops.wait_count > 0 || op->syncs.array
         ? (struct drm_panthor_obj_array)DRM_PANTHOR_OBJ_ARRAY(
            submit->sync_ops.all_count, submit->sync_ops.all)
         : (struct drm_panthor_obj_array)DRM_PANTHOR_OBJ_ARRAY(
            submit->sync_ops.signal_count, submit->sync_ops.signals);

   if (op == &tmp && op->syncs.count > 0) {
      /* If we were filling out tmp, it wasn't in the bind op buffer. Now is a
       * good time to plop it into there.
       */
      assert(submit->bind_op_count < submit->bind_op_cap);
      submit->bind_ops[submit->bind_op_count++] = tmp;
   }

   int ret = panvk_bind_queue_submit_flush(submit);
   if (ret)
      return ret;

   if (submit->force_sync) {
      int ret = drmSyncobjWait(device->drm_fd, &queue->syncobj_handle, 1,
                               INT64_MAX, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL,
                               NULL);
      assert(!ret);

      drmSyncobjReset(device->drm_fd, &queue->syncobj_handle, 1);
   }

   return 0;
}
#endif /* PAN_WDDM */

#ifndef PAN_WDDM
static int
panvk_bind_queue_submit_map_to_blackhole(
   struct panvk_bind_queue_submit *submit,
   uint64_t base_va, uint64_t size)
{
   struct panvk_device *dev = to_panvk_device(submit->queue->vk.base.device);

   struct pan_kmod_bo *blackhole = panvk_get_blackhole(dev);

   /* 黑洞 BO 无法创建时（显存不足、内核设备已移除）是空指针：按绑定失败返回，
    * 调用方把队列标成丢失 */
   if (!blackhole)
      return -1;

   uint64_t blackhole_size = blackhole->size;

   uint64_t off = 0;
   while (off < size) {
      uint64_t bo_offset = base_va & (blackhole_size - 1);
      uint64_t va = base_va + off;
      uint64_t va_range = MIN2(blackhole_size - bo_offset, size - off);

      struct drm_panthor_vm_bind_op op = {
         .flags = DRM_PANTHOR_VM_BIND_OP_TYPE_MAP,
         .bo_handle = blackhole->handle,
         .bo_offset = bo_offset,
         .va = va,
         .size = va_range,
      };
      int ret = panvk_bind_queue_submit_vm_bind(submit, &op);
      if (!ret)
         return ret;

      off += va_range;
   }

   return 0;
}

static int
panvk_bind_queue_submit_sparse_memory_bind(
   struct panvk_bind_queue_submit *submit,
   VkDeviceAddress resource_va, const VkSparseMemoryBind *in)
{
   VK_FROM_HANDLE(panvk_device_memory, mem, in->memory);

   if (mem) {
      struct drm_panthor_vm_bind_op op = {
         .flags = DRM_PANTHOR_VM_BIND_OP_TYPE_MAP,
         .bo_handle = mem->bo->handle,
         .bo_offset = in->memoryOffset,
         .va = resource_va + in->resourceOffset,
         .size = in->size,
      };
      return panvk_bind_queue_submit_vm_bind(submit, &op);
   } else {
      return panvk_bind_queue_submit_map_to_blackhole(submit, resource_va, in->size);
   }
}

struct panvk_sparse_block_memory_bind {
   uint32_t plane_index;
   uint32_t layer;
   uint32_t level;
   VkOffset3D offset; /* must be a multiple of extent */
   VkExtent3D extent;
   VkDeviceMemory mem;
   VkDeviceSize mem_offset;
};

/* 一个稀疏图像块映到内存：64 KiB 交错布局下一块是地址连续的 64 KiB，每块一段
 * （照上游 panvk_async_bind.c 的 image_to_mem_bind）。上游在这里断言修饰符与块
 * 尺寸；这里不按断言结束，不合时写原因并返回失败，调用方把队列标成丢失。原因
 * 只写第一次。 */
static int
panvk_bind_queue_submit_sparse_block_memory_bind(
   struct panvk_bind_queue_submit *submit,
   const struct panvk_image *image,
   const struct panvk_sparse_block_memory_bind *in)
{
   static uint32_t refused;
   uint64_t resource_va = image->sparse.device_address;
   const struct panvk_image_plane *plane = &image->planes[in->plane_index];

   /* 3D images are not yet supported. See
    * https://gitlab.freedesktop.org/panfrost/mesa/-/issues/242 */
   assert(image->vk.image_type == VK_IMAGE_TYPE_2D);

   if (image->vk.drm_format_mod != DRM_FORMAT_MOD_ARM_INTERLEAVED_64K) {
      if (p_atomic_inc_return(&refused) == 1)
         mesa_loge("panvk: sparse image block bind refused (object=image "
                   "format=%d field=modifier value=0x%" PRIx64 "): only the "
                   "64 KiB interleaved layout is bound per sparse block",
                   image->vk.format, image->vk.drm_format_mod);
      return -1;
   }

   const struct pan_image_block_size tile_el =
      pan_interleaved_64k_tile_size_el(vk_format_to_pipe_format(image->vk.format));
   const VkExtent3D tile_px = {
      tile_el.width * vk_format_get_blockwidth(image->vk.format),
      tile_el.height * vk_format_get_blockheight(image->vk.format),
      1,
   };

   if (in->extent.width != tile_px.width ||
       in->extent.height != tile_px.height || in->extent.depth != 1) {
      if (p_atomic_inc_return(&refused) == 1)
         mesa_loge("panvk: sparse image block bind refused (object=image "
                   "format=%d field=extent value=%ux%ux%u): the sparse block "
                   "is not one %ux%u 64 KiB tile",
                   image->vk.format, in->extent.width, in->extent.height,
                   in->extent.depth, tile_px.width, tile_px.height);
      return -1;
   }

   const uint32_t tile_size_B = 65536;
   const struct pan_image_slice_layout *slayout =
      &plane->plane.layout.slices[in->level];
   const VkSparseMemoryBind bind = {
      .resourceOffset =
         in->layer * plane->plane.layout.array_stride_B +
         slayout->offset_B +
         in->offset.z * slayout->tiled_or_linear.surface_stride_B +
         (in->offset.y / tile_px.height) * slayout->tiled_or_linear.row_stride_B +
         (in->offset.x / tile_px.width) * tile_size_B,
      .size = tile_size_B,
      .memory = in->mem,
      .memoryOffset = in->mem_offset,
   };

   return panvk_bind_queue_submit_sparse_memory_bind(submit, resource_va, &bind);
}

static int
panvk_bind_queue_submit_do(struct panvk_bind_queue_submit *submit,
                           const struct vk_queue_submit *vk_submit)
{
   int ret;

   for (uint32_t i = 0; i < vk_submit->buffer_bind_count; i++) {
      VK_FROM_HANDLE(panvk_buffer, buf, vk_submit->buffer_binds[i].buffer);
      assert(buf->vk.create_flags & VK_BUFFER_CREATE_SPARSE_BINDING_BIT);

      uint64_t resource_va = buf->vk.device_address;

      for (uint32_t j = 0; j < vk_submit->buffer_binds[i].bindCount; j++) {
         const VkSparseMemoryBind *in = &vk_submit->buffer_binds[i].pBinds[j];

         ret = panvk_bind_queue_submit_sparse_memory_bind(submit, resource_va, in);
         if (ret)
            return ret;
      }
   }
   for (uint32_t i = 0; i < vk_submit->image_opaque_bind_count; i++) {
      VK_FROM_HANDLE(panvk_image, image,
                     vk_submit->image_opaque_binds[i].image);
      assert(image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT);

      uint64_t resource_va = image->sparse.device_address;

      for (uint32_t j = 0; j < vk_submit->image_opaque_binds[i].bindCount;
           j++) {
         const VkSparseMemoryBind *in =
            &vk_submit->image_opaque_binds[i].pBinds[j];

         ret = panvk_bind_queue_submit_sparse_memory_bind(submit, resource_va, in);
         if (ret)
            return ret;
      }
   }
   for (uint32_t i = 0; i < vk_submit->image_bind_count; i++) {
      VK_FROM_HANDLE(panvk_image, image, vk_submit->image_binds[i].image);
      assert(image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT);
      assert(image->vk.create_flags & VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT);

      struct panvk_sparse_block_desc sblock = panvk_get_sparse_block_desc(image->vk.image_type, image->vk.format);

      for (uint32_t j = 0; j < vk_submit->image_binds[i].bindCount; j++) {
         const VkSparseImageMemoryBind *in =
            &vk_submit->image_binds[i].pBinds[j];

         VkOffset3D max = {
            in->offset.x + in->extent.width,
            in->offset.y + in->extent.height,
            in->offset.z + in->extent.depth,
         };
         struct panvk_sparse_block_memory_bind bind = {
            /* We only support single-plane images right now. See
             * https://gitlab.freedesktop.org/panfrost/mesa/-/issues/243 details. */
            .plane_index = 0,
            .level = in->subresource.mipLevel,
            .layer = in->subresource.arrayLayer,
            .offset = {},
            .extent = sblock.extent,
            .mem = in->memory,
            .mem_offset = in->memoryOffset,
         };
         for (bind.offset.z = in->offset.z;
              bind.offset.z < max.z; bind.offset.z += sblock.extent.depth) {
            for (bind.offset.y = in->offset.y;
                 bind.offset.y < max.y; bind.offset.y += sblock.extent.height) {
               for (bind.offset.x = in->offset.x;
                    bind.offset.x < max.x; bind.offset.x += sblock.extent.width) {
                  ret = panvk_bind_queue_submit_sparse_block_memory_bind(submit, image, &bind);
                  if (ret)
                     return ret;
                  bind.mem_offset += sblock.size_B;
               }
            }
         }
      }
   }

   return panvk_bind_queue_submit_process_signals(submit);
}

#else /* PAN_WDDM */

/*
 * 一次提交按 panvk_sparse_queue_run 排在设备稀疏上下文上，返回 VK_SUCCESS 或
 * 失败一步的 VkResult。
 *
 * 没有等待、没有绑定的提交（只有信号，例如 vkQueueWaitIdle 与只带栅栏的
 * vkQueueBindSparse）在设备稀疏上下文还没建过时直接在 CPU 上发信号：那时上下文
 * 上没有任何工作，不必为这次信号建一个内核上下文。
 *
 * 失败时已排出的部分不回滚（与 D3D12 一侧相同），写一行原因（失败的一步、上下文、
 * 对象、点、返回码），调用方把队列标成丢失。
 */
static VkResult
panvk_bind_queue_submit_do(struct panvk_bind_queue_submit *submit,
                           const struct vk_queue_submit *vk_submit)
{
   struct panvk_device *dev = submit->dev;
   const uint32_t bind_count = vk_submit->buffer_bind_count +
                               vk_submit->image_opaque_bind_count +
                               vk_submit->image_bind_count;
   const bool only_signals = vk_submit->wait_count == 0 && bind_count == 0;
   enum panvk_sparse_queue_step step;
   uint32_t index;
   uint64_t point;
   VkResult result;
   int ret;

   if (only_signals && vk_submit->signal_count == 0)
      return VK_SUCCESS;

   result = panvk_bind_queue_check_syncs(dev, vk_submit);
   if (result != VK_SUCCESS)
      return result;

   result = panvk_sparse_ctx_acquire(dev, !only_signals, &submit->ctx);
   if (result == VK_NOT_READY) {
      for (uint32_t i = 0; i < vk_submit->signal_count; i++) {
         const struct vk_sync_signal *signal = &vk_submit->signals[i];

         result = vk_sync_signal(&dev->vk, signal->sync, signal->signal_value);
         if (result != VK_SUCCESS) {
            mesa_loge("panvk: sparse bind queue CPU signal failed (object=%s "
                      "index=%u field=signal_value value=%" PRIu64
                      " VkResult=%d); the device sparse context was never "
                      "built, so nothing is ordered before this signal",
                      panvk_bind_queue_sync_type_name(dev, signal->sync->type),
                      i, signal->signal_value, (int)result);
            return result;
         }
      }
      return VK_SUCCESS;
   }
   if (result != VK_SUCCESS) {
      /* 建立失败的原因已由 panvk_sparse.c 写出（每种原因第一次） */
      mesa_loge("panvk: sparse bind queue submit failed (object=device sparse "
                "context field=VkResult value=%d waits=%u binds=%u signals=%u): "
                "the context could not be acquired, nothing is queued",
                (int)result, vk_submit->wait_count, bind_count,
                vk_submit->signal_count);
      return result;
   }

   point = submit->ctx.value;
   ret = panvk_sparse_queue_run(&panvk_bind_queue_ops, submit,
                                vk_submit->wait_count, bind_count,
                                vk_submit->signal_count, &point, &step, &index);
   panvk_sparse_ctx_release(dev, point);

   if (ret == 0)
      return VK_SUCCESS;

   if (step == PANVK_SPARSE_QUEUE_STEP_POINT)
      submit->result = VK_ERROR_UNKNOWN;

   mesa_loge("panvk: sparse bind queue submit failed at the %s (object=%p "
             "index=%u field=point value=%" PRIu64 " context=0x%" PRIx64
             " fence=0x%x point=%" PRIu64 " ret=%d VkResult=%d waits=%u "
             "binds=%u signals=%u); the queued part is not rolled back",
             panvk_sparse_queue_step_name(step), submit->object, index,
             submit->value, submit->ctx.hcontext, submit->ctx.fence.handle,
             point, submit->ret ? submit->ret : ret, (int)submit->result,
             vk_submit->wait_count, bind_count, vk_submit->signal_count);
   return submit->result != VK_SUCCESS ? submit->result : VK_ERROR_UNKNOWN;
}

#endif /* PAN_WDDM */

VkResult
panvk_per_arch(bind_queue_submit)(struct vk_queue *vk_queue,
                                  struct vk_queue_submit *vk_submit)
{
   struct panvk_bind_queue_submit submit;
   VkResult result = VK_SUCCESS;

   if (vk_queue_is_lost(vk_queue))
      return VK_ERROR_DEVICE_LOST;

#ifdef PAN_WDDM
   /* 失败按设备丢失处理：已排出的部分不回滚，队列标成丢失（原因行已写出） */
   panvk_bind_queue_submit_init(&submit, vk_queue, vk_submit);

   result = panvk_bind_queue_submit_do(&submit, vk_submit);
   if (result != VK_SUCCESS)
      result = vk_queue_set_lost(vk_queue, "BIND_QUEUE_SUBMIT failed: %d",
                                 (int)result);

   panvk_bind_queue_submit_cleanup(&submit);

   return result;
#else
   panvk_bind_queue_submit_init(&submit, vk_queue, vk_submit);

   int ret = panvk_bind_queue_submit_do(&submit, vk_submit);
   if (ret)
      result = vk_queue_set_lost(vk_queue, "GROUP_SUBMIT: %m");

   panvk_bind_queue_submit_cleanup(&submit);

   return result;
#endif
}

VkResult
panvk_per_arch(create_bind_queue)(struct panvk_device *dev,
                                  const VkDeviceQueueCreateInfo *create_info,
                                  uint32_t queue_idx,
                                  struct vk_queue **out_queue)
{
   struct panvk_bind_queue *queue = vk_zalloc(
      &dev->vk.alloc, sizeof(*queue), 8, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!queue)
      return panvk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);

   VkResult result =
      vk_queue_init(&queue->vk, &dev->vk, create_info, queue_idx);
   if (result != VK_SUCCESS)
      goto err_free_queue;

#ifndef PAN_WDDM
   /* syncobj_handle 是 Linux 异步 VM_BIND 的内部 signal 载体（force_sync
    * 路径用）；Windows 上等待与信号排在设备稀疏上下文上（见
    * panvk_bind_queue_submit_do），不建，字段留给 Linux */
   int ret = drmSyncobjCreate(dev->drm_fd, 0, &queue->syncobj_handle);
   if (ret) {
      result = panvk_errorf(dev, VK_ERROR_INITIALIZATION_FAILED,
                            "Failed to create our internal sync object");
      goto err_finish_queue;
   }
#endif

   queue->vk.driver_submit = panvk_per_arch(bind_queue_submit);
   *out_queue = &queue->vk;
   return VK_SUCCESS;

#ifndef PAN_WDDM
err_finish_queue:
   vk_queue_finish(&queue->vk);
#endif

err_free_queue:
   vk_free(&dev->vk.alloc, queue);
   return result;
}

void
panvk_per_arch(destroy_bind_queue)(struct vk_queue *vk_queue)
{
   struct panvk_bind_queue *queue =
      container_of(vk_queue, struct panvk_bind_queue, vk);
   struct panvk_device *dev = to_panvk_device(queue->vk.base.device);

#ifndef PAN_WDDM
   drmSyncobjDestroy(dev->drm_fd, queue->syncobj_handle);
#endif

   vk_queue_finish(&queue->vk);
   vk_free(&dev->vk.alloc, queue);
}

VkResult
panvk_per_arch(bind_queue_check_status)(struct vk_queue *vk_queue)
{
   return VK_SUCCESS;
}
