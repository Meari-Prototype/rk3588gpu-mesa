/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pan_bo.c 里文件作用域的 _WIN32 代码（W3-10 第二期）：有上限复用的两个开关、只有 GPU
 * 地址的 BO、访问记录的回调与驱动循环一层、平铺资源的设备级访问记录、缓存有界等待前的
 * 候选块诊断、WDDM 与 NT 句柄导入。函数体内的钩子仍在 pan_bo.c 的 _WIN32 里。
 *
 * 本文件只由 meson 在 with_panthor_win 档编入（本目录 meson.build），所以不写平台
 * 条件。代码从 pan_bo.c 原样搬来，只去掉了五个函数的 static（pan_bo.c 的钩子跨文件调
 * 它们）；跨文件的原型、BO 缓存计数的结构与候选块诊断的类型在 pan_bo_wddm.h。include
 * 段照抄 pan_bo.c，让搬来的代码与原处的编译上下文（宏与内联函数）相同。
 */
// 文档：D3D-GAL-PANF、D3D-RES-SHR、D11-OPT-TGVA

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xf86drm.h>

#include "pan_bo.h"
#include "pan_device.h"
#include "pan_util.h"
#include "wrap.h"

/* 按 NT 句柄打开共享分配的入口与核对过的表面描述 */
#include "lib/kmod/pan_wddm_shared_import.h"
#include "lib/kmod/pan_wddm_kmod.h"   /* 设备已移除的标志 */
/* 访问记录里的提交栅栏持有者与 CPU 等待原语 */
#include "pan_fence.h"
/* 映射报忙与读回等待的诊断读数（panfrost_bo_sync_pending_note） */
#include "pan_resource_map_fail.h"

#include "util/os_misc.h"
#include "util/os_mman.h"
#include "util/os_time.h"
#include "util/simple_mtx.h"
#include "util/u_call_once.h"

#include "util/u_inlines.h"
#include "util/u_math.h"
#include "util/perf/cpu_trace.h"
#include "pan_bo_wddm.h"

/* 上游 static 的垫片：搬来的代码照写原名，由这个别名换成 pan_bo.c 末尾的 pan_bucket_shim */
#define pan_bucket pan_bucket_shim

/* 读出有上限的复用的一个开关（pan_bo.h 的"有上限的复用"）：name 是
 * PAN_BO_CACHE_BOUNDED_MAX（块数）或 PAN_BO_CACHE_BOUNDED_WAIT_MS（毫秒），def 是
 * 缺省值。取值不是非负整数时用缺省值，两个开关合计写一次原因。每次要用时读一次，
 * 设了之后下一次取块就生效。 */
int64_t
panfrost_bo_cache_bounded_option(const char *name, int64_t def)
{
   const char *env = os_get_option(name);
   bool bad = false;
   const int64_t value = panfrost_bo_cache_parse_count(env, def, &bad);

   if (bad) {
      static unsigned logged;

      if (logged++ == 0)
         mesa_loge("panfrost: %s=\"%s\" is not a non-negative integer, using "
                   "the default %" PRId64, name, env, def);
   }

   return value;
}

/* 读出缓存的大小上限（字节），0 = 不设上限。取值不是大小时用缺省值并写一次
 * 原因。每次放入读一次环境变量，设了之后下一次放入就生效。 */
uint64_t
panfrost_bo_cache_max_bytes(void)
{
   const char *env = os_get_option(PANFROST_BO_CACHE_MAX_BYTES_ENV);
   bool bad = false;
   uint64_t max_bytes = panfrost_bo_cache_parse_max_bytes(env, &bad);

   if (bad) {
      static unsigned logged;

      if (logged++ == 0)
         mesa_loge("panfrost: %s=\"%s\" is not a size, using the default "
                   "%" PRIu64 "-byte BO cache limit",
                   PANFROST_BO_CACHE_MAX_BYTES_ENV, env,
                   (uint64_t)PANFROST_BO_CACHE_MAX_BYTES_DEFAULT);
   }

   return max_bytes;
}

/* 只有 GPU 地址的 BO：平铺资源的身份分配，与大块平的资源一样建立、登记，
 * 但不做 vm_bind——GPU 地址来自 kmod 在建立时做的预留，映射由块到地址段
 * 的路径另做（见 rk3588gpu-win/docs/d3d11/optional/tile-gpuva/）。 */


struct panfrost_bo *
panfrost_bo_create_gpu_va(struct panfrost_device *dev, size_t size,
                          uint32_t flags, const char *label, uint64_t *out_va)
{
   struct pan_kmod_bo *kmod_bo;
   struct panfrost_bo *bo;
   uint64_t va = 0;

   if (!out_va) {
      mesa_loge("panfrost: GPU-address-only BO refused (out_va=NULL, size=%zu)",
                size);
      return NULL;
   }
   *out_va = 0;

   if (!size) {
      mesa_loge("panfrost: GPU-address-only BO refused (size=0)");
      return NULL;
   }

   /* 平铺资源不导出、不可执行；CPU 映射由块到地址段另行处理 */
   if (flags & (PAN_BO_EXECUTE | PAN_BO_SHAREABLE)) {
      mesa_loge("panfrost: GPU-address-only BO refused (flags=0x%x), executable "
                "or shareable is not supported", flags);
      return NULL;
   }

   kmod_bo = pan_wddm_kmod_bo_alloc_gpu_va(dev->kmod.dev, size, &va);
   if (!kmod_bo)
      return NULL;   /* kmod 那一行已写原因 */

   bo = pan_lookup_bo(dev, kmod_bo->handle);
   assert(!memcmp(bo, &((struct panfrost_bo){0}), sizeof(*bo)));
   bo->kmod_bo = kmod_bo;
   /* 与 panfrost_bo_alloc 同一处、同一理由：先把访问记录的锁初始化好，下面两行
    * 之后这块 BO 就在槽表里了 */
   simple_mtx_init(&bo->sync_lock, mtx_plain);
   bo->slot = util_idalloc_mt_alloc(&dev->bo_slots);
   *(struct panfrost_bo **)util_sparse_array_get(&dev->bo_slot_map, bo->slot) =
      bo;
   bo->flags = flags | PAN_BO_INVISIBLE | PAN_BO_GPU_VA_ONLY;
   bo->dev = dev;
   bo->ptr.gpu = va;
   bo->ptr.cpu = NULL;
   p_atomic_set(&bo->refcnt, 1);
   /* 从这里起各上下文的提交都记进设备的 gpu_va_sync（pan_device.h） */
   p_atomic_inc(&dev->gpu_va_live);

   panfrost_bo_cache_note_new_bo(kmod_bo->size);

   if (label)
      panfrost_bo_set_label(bo, label);

   *out_va = va;
   return bo;
}

/* 放掉访问记录持有的栅栏引用。只在 BO 不再被任何人引用、也不在缓存里时调用
 * （释放路径），这时没有并发的读写者，不取 sync_lock。 */
void
panfrost_bo_sync_release_all(struct panfrost_bo *bo)
{
   for (uint32_t i = 0; i < bo->sync.count; i++)
      panfrost_fence_holder_unref(
         (struct panfrost_fence_holder *)bo->sync.entries[i].owner);
   bo->sync.count = 0;
}

/* pan_bo_sync.h 驱动循环一层的回调：锁是这块 BO 的 sync_lock，栅栏持有者是
 * panfrost_fence_holder，等待原语是 pan_wddm_fence_wait_from_cpu。 */
static void
panfrost_bo_sync_lock(void *bo)
{
   simple_mtx_lock(&((struct panfrost_bo *)bo)->sync_lock);
}

static void
panfrost_bo_sync_unlock(void *bo)
{
   simple_mtx_unlock(&((struct panfrost_bo *)bo)->sync_lock);
}

static uint64_t
panfrost_bo_sync_read(const void *owner)
{
   const struct panfrost_fence_holder *holder = owner;

   return pan_wddm_fence_read(&holder->fence);
}

static void
panfrost_bo_sync_ref(const void *owner)
{
   panfrost_fence_holder_ref((struct panfrost_fence_holder *)owner);
}

static void
panfrost_bo_sync_unref(const void *owner)
{
   panfrost_fence_holder_unref((struct panfrost_fence_holder *)owner);
}

static int
panfrost_bo_sync_wait(void *pbo, uint32_t n, const void *const *owners,
                      const uint64_t *points, bool wait_any, uint64_t deadline)
{
   struct panfrost_bo *bo = pbo;
   struct pan_wddm_fence fences[PAN_BO_SYNC_SLOTS];

   assert(n <= PAN_BO_SYNC_SLOTS);
   for (uint32_t i = 0; i < n; i++)
      fences[i] = ((const struct panfrost_fence_holder *)owners[i])->fence;

   return pan_wddm_fence_wait_from_cpu(bo->dev->kmod.dev, n, fences, points,
                                       wait_any, deadline);
}

static bool
panfrost_bo_sync_deadline_passed(uint64_t deadline)
{
   return deadline != OS_TIMEOUT_INFINITE &&
          deadline <= (uint64_t)os_time_get_nano();
}

static void
panfrost_bo_sync_sleep_us(unsigned us)
{
   os_time_sleep(us);
}

static void
panfrost_bo_sync_note_full(void *pbo, uint32_t in_flight, uint64_t point)
{
   struct panfrost_bo *bo = pbo;
   const uint64_t nth = p_atomic_inc_return(&bo_cache_stats.sync_full_waits);

   if (nth <= PANFROST_BO_CACHE_LOG_FIRST)
      mesa_logi("panfrost: BO access record full (bo=%p alloc=0x%zx "
                "size=%zu, %u contexts in flight, slots=%u); waiting for one "
                "of them before recording point %" PRIu64 " (wait %" PRIu64
                ")", (void *)bo, panfrost_bo_handle(bo),
                panfrost_bo_size(bo), in_flight, PAN_BO_SYNC_SLOTS, point, nth);
}

static void
panfrost_bo_sync_note_dropped(void *pbo, uint64_t point, bool write, int ret)
{
   struct panfrost_bo *bo = pbo;
   const uint64_t dropped = p_atomic_inc_return(&bo_cache_stats.sync_dropped);

   if (dropped <= PANFROST_BO_CACHE_LOG_FIRST)
      mesa_loge("panfrost: BO access not recorded (bo=%p alloc=0x%zx, "
                "point %" PRIu64 " write=%u): waiting for a slot returned "
                "%d, device_removed=%u (dropped %" PRIu64 ")",
                (void *)bo, panfrost_bo_handle(bo), point, (unsigned)write, ret,
                (unsigned)pan_wddm_kmod_dev_is_removed(bo->dev->kmod.dev),
                dropped);
}

static const struct pan_bo_sync_ops panfrost_bo_sync_ops = {
   .lock = panfrost_bo_sync_lock,
   .unlock = panfrost_bo_sync_unlock,
   .read = panfrost_bo_sync_read,
   .ref = panfrost_bo_sync_ref,
   .unref = panfrost_bo_sync_unref,
   .wait = panfrost_bo_sync_wait,
   .deadline_passed = panfrost_bo_sync_deadline_passed,
   .sleep_us = panfrost_bo_sync_sleep_us,
   .note_full = panfrost_bo_sync_note_full,
   .note_dropped = panfrost_bo_sync_note_dropped,
};

/* 阻塞等待的绝对截止时刻。gallium 的超时是相对纳秒（INT64_MAX = 不限），等待原语
 * 要绝对纳秒、不限写 OS_TIMEOUT_INFINITE（pan_wddm_fence.h）。 */
static uint64_t
panfrost_bo_wait_deadline(int64_t timeout_ns)
{
   const int64_t now = os_time_get_nano();

   if (timeout_ns >= INT64_MAX - now)
      return OS_TIMEOUT_INFINITE;
   return (uint64_t)(now + MAX2(timeout_ns, 0));
}

/* 等访问记录里尚未到点的各项。做法见 pan_bo_sync.h：每个上下文的提交栅栏到点
 * 即该上下文此前的提交全部完成，逐项等到就是这块 BO 上记过的 GPU 访问全部完成。
 * 循环与判定在 pan_bo_sync_wait_records（主机单测驱动同一份）。超时 0 只读值，
 * 不进内核。 */
bool
panfrost_bo_wait_records(struct panfrost_bo *bo, int64_t timeout_ns,
                         bool wait_readers)
{
   const bool nonblocking = timeout_ns == 0;

   return pan_bo_sync_wait_records(
      &bo->sync, &panfrost_bo_sync_ops, bo, nonblocking,
      nonblocking ? 0 : panfrost_bo_wait_deadline(timeout_ns), wait_readers);
}

void
panfrost_bo_note_access(struct panfrost_bo *bo,
                        struct panfrost_fence_holder *holder, uint64_t point,
                        bool write)
{
   /* 点 0 = 本上下文没有成功提交过，没有可记的工作。记录已满时的等待、设备丢失时
    * 不记与两条日志都在 pan_bo_sync_note 与上面的回调里。 */
   (void)pan_bo_sync_note(&bo->sync, &panfrost_bo_sync_ops, bo, holder, point,
                          write, NULL);
}

void
panfrost_bo_sync_pending_note(struct panfrost_bo *bo,
                              const struct panfrost_fence_holder *self,
                              bool wait_readers, struct pan_map_wait_note *n)
{
   uint64_t points[PAN_BO_SYNC_SLOTS];
   uint64_t current[PAN_BO_SYNC_SLOTS];
   bool is_self[PAN_BO_SYNC_SLOTS];
   uint32_t count;

   /* 锁内只读各项的点与栅栏值（同 pan_bo_sync_wait_records 的锁内一段），不加
    * 引用、不等 */
   panfrost_bo_sync_lock(bo);
   count = bo->sync.count;
   for (uint32_t i = 0; i < count; i++) {
      const struct pan_bo_sync_entry *e = &bo->sync.entries[i];

      points[i] = pan_bo_sync_entry_point(e, wait_readers);
      current[i] = panfrost_bo_sync_read(e->owner);
      is_self[i] = e->owner == (const void *)self;
   }
   panfrost_bo_sync_unlock(bo);

   pan_map_wait_note_records(n, count, points, current, is_self);
}

static struct pan_bo_sync_wait_item *
panfrost_bo_wait_set_items(void *set, uint32_t *count)
{
   struct util_dynarray *items = set;

   *count = util_dynarray_num_elements(items, struct pan_bo_sync_wait_item);
   return util_dynarray_begin(items);
}

static struct pan_bo_sync_wait_item *
panfrost_bo_wait_set_grow(void *set)
{
   return util_dynarray_grow((struct util_dynarray *)set,
                             struct pan_bo_sync_wait_item, 1);
}

static const struct pan_bo_sync_wait_set_ops panfrost_bo_wait_set_ops = {
   .items = panfrost_bo_wait_set_items,
   .grow = panfrost_bo_wait_set_grow,
};

bool
panfrost_bo_collect_gpu_waits(struct panfrost_bo *bo,
                              struct panfrost_fence_holder *self, bool write,
                              struct util_dynarray *items)
{
   return pan_bo_sync_collect_gpu_waits(&bo->sync, &panfrost_bo_sync_ops, bo,
                                        self, write, &panfrost_bo_wait_set_ops,
                                        items);
}

void
panfrost_bo_wait_set_release(struct util_dynarray *items)
{
   util_dynarray_foreach(items, struct pan_bo_sync_wait_item, item)
      panfrost_fence_holder_unref((struct panfrost_fence_holder *)item->owner);
   util_dynarray_clear(items);
}

/* 只有 GPU 地址的资源的访问记录（panfrost_device 的 gpu_va_sync）：与 BO 的记录
 * 同一层（pan_bo_sync.h），锁是设备的 gpu_va_sync_lock，回调的 bo 参数是设备。 */
static void
panfrost_gpu_va_sync_lock(void *pdev)
{
   simple_mtx_lock(&((struct panfrost_device *)pdev)->gpu_va_sync_lock);
}

static void
panfrost_gpu_va_sync_unlock(void *pdev)
{
   simple_mtx_unlock(&((struct panfrost_device *)pdev)->gpu_va_sync_lock);
}

static int
panfrost_gpu_va_sync_wait(void *pdev, uint32_t n, const void *const *owners,
                          const uint64_t *points, bool wait_any,
                          uint64_t deadline)
{
   struct panfrost_device *dev = pdev;
   struct pan_wddm_fence fences[PAN_BO_SYNC_SLOTS];

   assert(n <= PAN_BO_SYNC_SLOTS);
   for (uint32_t i = 0; i < n; i++)
      fences[i] = ((const struct panfrost_fence_holder *)owners[i])->fence;

   return pan_wddm_fence_wait_from_cpu(dev->kmod.dev, n, fences, points,
                                       wait_any, deadline);
}

static void
panfrost_gpu_va_sync_note_full(void *pdev, uint32_t in_flight, uint64_t point)
{
   (void)pdev;
   if (panfrost_bo_stats_note(PANFROST_BO_STAT_GPU_VA_SYNC_FULL) == 1)
      mesa_logi("panfrost: tiled-resource access record full (%u contexts in "
                "flight, slots=%u); waiting for one of them before recording "
                "point %" PRIu64 "; later occurrences are counted in the BO "
                "cache stats line (gpu_va_sync_full)",
                in_flight, PAN_BO_SYNC_SLOTS, point);
}

static void
panfrost_gpu_va_sync_note_dropped(void *pdev, uint64_t point, bool write,
                                  int ret)
{
   struct panfrost_device *dev = pdev;

   (void)write;
   if (panfrost_bo_stats_note(PANFROST_BO_STAT_GPU_VA_SYNC_DROPPED) == 1)
      mesa_loge("panfrost: tiled-resource access not recorded (point %" PRIu64
                "): waiting for a slot returned %d, device_removed=%u; later "
                "occurrences are counted in the BO cache stats line "
                "(gpu_va_sync_dropped)",
                point, ret,
                (unsigned)pan_wddm_kmod_dev_is_removed(dev->kmod.dev));
}

static const struct pan_bo_sync_ops panfrost_gpu_va_sync_ops = {
   .lock = panfrost_gpu_va_sync_lock,
   .unlock = panfrost_gpu_va_sync_unlock,
   .read = panfrost_bo_sync_read,
   .ref = panfrost_bo_sync_ref,
   .unref = panfrost_bo_sync_unref,
   .wait = panfrost_gpu_va_sync_wait,
   .deadline_passed = panfrost_bo_sync_deadline_passed,
   .sleep_us = panfrost_bo_sync_sleep_us,
   .note_full = panfrost_gpu_va_sync_note_full,
   .note_dropped = panfrost_gpu_va_sync_note_dropped,
};

void
panfrost_device_note_gpu_va_access(struct panfrost_device *dev,
                                   struct panfrost_fence_holder *holder,
                                   uint64_t point)
{
   /* 没有只有 GPU 地址的资源时，批次不可能用到它们，不记 */
   if (!p_atomic_read(&dev->gpu_va_live))
      return;

   (void)pan_bo_sync_note(&dev->gpu_va_sync, &panfrost_gpu_va_sync_ops, dev,
                          holder, point, true, NULL);
}

bool
panfrost_device_wait_gpu_va_idle(struct panfrost_device *dev)
{
   return pan_bo_sync_wait_records(&dev->gpu_va_sync, &panfrost_gpu_va_sync_ops,
                                   dev, false, OS_TIMEOUT_INFINITE, true);
}

void
panfrost_device_gpu_va_sync_fini(struct panfrost_device *dev)
{
   for (uint32_t i = 0; i < dev->gpu_va_sync.count; i++)
      panfrost_fence_holder_unref(
         (struct panfrost_fence_holder *)dev->gpu_va_sync.entries[i].owner);
   dev->gpu_va_sync.count = 0;
}

/* 有界等待前在 bo_cache.lock 内找候选块并读诊断值：与取出循环同一桶、同一次
 * 序与判定（pan_bo.h 的 panfrost_bo_cache_entry_action），扫到第一块"大小、
 * 标志都合适但忙"的块就停下，锁内读它访问记录里最大的读写点、该记录项的
 * 监视栅栏当前值（pan_wddm_fence_read）与该时间线已提交给内核的最大点
 * （pan_wddm_fence_submitted_max）。扫到空闲块说明这一趟用不着等，返回 false；
 * 桶空或全不合适同样返回 false，调用方照旧等待，行为与不读时相同。判忙只读
 * 栅栏值，不进内核，锁内可调。 */
bool
panfrost_bo_cache_probe_busy(struct panfrost_device *dev, size_t size,
                             uint32_t flags,
                             struct panfrost_bo_cache_wait_info *out)
{
   struct list_head *bucket = pan_bucket(dev, size);
   bool found = false;

   memset(out, 0, sizeof(*out));

   simple_mtx_lock(&dev->bo_cache.lock);
   list_for_each_entry_safe(struct panfrost_bo, entry, bucket, bucket_link) {
      /* 判定次序与取出循环相同：先大小、再标志、最后判忙 */
      if (panfrost_bo_size(entry) < size)
         continue;
      if (entry->flags != flags)
         continue;
      if (panfrost_bo_wait(entry, 0, true))
         break;   /* 空闲：取出循环会取走它，不必等 */

      /* 忙块：锁内读访问记录（sync_lock 是最内层的锁，锁内只读栅栏值）。
       * 判忙已保证至少一项没到点，这里防御性处理没有记录的情形。 */
      simple_mtx_lock(&entry->sync_lock);
      const struct panfrost_fence_holder *pick = NULL;
      uint64_t max_point = 0;

      for (uint32_t i = 0; i < entry->sync.count; i++) {
         const struct pan_bo_sync_entry *e = &entry->sync.entries[i];

         if (e->read_point > max_point) {
            max_point = e->read_point;
            pick = (const struct panfrost_fence_holder *)e->owner;
         }
      }

      if (pick) {
         out->point = max_point;
         out->fence_now = pan_wddm_fence_read(&pick->fence);
         out->submitted = pan_wddm_fence_submitted_max(&pick->fence);
         found = true;
      }
      simple_mtx_unlock(&entry->sync_lock);
      break;
   }
   simple_mtx_unlock(&dev->bo_cache.lock);

   return found;
}

/* 导入的分配 CPU 映射不了时给 kmod BO 置 NO_MMAP。这是分配本身的属性：按句柄
 * 去重命中的既有 BO（先前的导入没有带这个属性）同样置上。 */
static void
panfrost_bo_mark_no_mmap(struct pan_kmod_bo *kmod_bo, bool no_mmap)
{
   if (no_mmap)
      kmod_bo->flags |= PAN_KMOD_BO_FLAG_NO_MMAP;
}

/* WDDM 分配句柄导入：kmod 层走 pan_kmod_bo_import_wddm（D3DKMT 分配句柄 + size +
 * 归属，按句柄去重），其余与 fd 导入共用 panfrost_bo_track_kmod_bo。
 * h_allocation 在 kmod 侧就是 pan_kmod_bo 的 handle。scanout_only 是分配的属主
 * 属性（只能放在扫描段），与 no_mmap 一起经 kmod BO 的标志带进驻留管理；kmod
 * 的"自有导入改为借来"注册点读的是同一个标志。 */
struct panfrost_bo *
panfrost_bo_import_wddm(struct panfrost_device *dev, uint32_t h_allocation,
                        uint64_t size, bool owned, void *h_rt_resource,
                        bool no_mmap, bool scanout_only)
{
   struct panfrost_bo *bo;
   struct pan_kmod_bo *kmod_bo;
   const uint32_t bo_flags =
      (no_mmap ? PAN_KMOD_BO_FLAG_NO_MMAP : 0) |
      (scanout_only ? PAN_KMOD_BO_FLAG_SCANOUT_ONLY : 0);

   simple_mtx_lock(&dev->bo_map_lock);
   kmod_bo = pan_kmod_bo_import_wddm(dev->kmod.dev, h_allocation, size, owned,
                                     h_rt_resource, bo_flags);
   if (!kmod_bo) {
      simple_mtx_unlock(&dev->bo_map_lock);
      return NULL;
   }

   panfrost_bo_mark_no_mmap(kmod_bo, no_mmap);
   bo = panfrost_bo_track_kmod_bo(dev, kmod_bo);
   simple_mtx_unlock(&dev->bo_map_lock);

   return bo;
}

/* 按 NT 句柄导入共享分配，建缓冲、线性二维纹理（D3D11 建的共享纹理）或按句柄
 * 给出的布局导入的图像（GL 互操作导出的分配）用。
 *
 * kmod 侧走 pan_wddm_kmod_bo_import_shared 的 VK 导入档：Query → Open → 核对两级
 * 私有数据（资源级私有数据 56 字节全 0 时只核分配级，头部有效时核行距、单采样与
 * 线性）→ 按分配句柄导入。回来的 BO 不拥有底层分配：最后一次放只关本进程这次
 * 打开得到的资源句柄（带键控互斥的资源另有关键字句柄），对方的分配归建侧。
 *
 * expected_size 传 0：以私有数据里的分配大小为准；装不装得下由调用方按对象大小
 * 判（pan_resource_ext_mem_win32_check_size / check_gl_size）。
 *
 * out 回填打开结果：head_valid 为假表示分配没有表面描述（GL 互操作导出的分配就是
 * 这样），此时 surf 只有 size 有效，布局由调用方按句柄与模板另算；为真时 surf 是
 * 核对过的表面描述（宽、高、行距、DXGI 格式、分配字节数），布局以它为准。 */
struct panfrost_bo *
panfrost_bo_import_shared_nt(struct panfrost_device *dev, void *nt_handle,
                             struct pan_wddm_shared_import *out, bool no_mmap)
{
   struct panfrost_bo *bo;
   struct pan_kmod_bo *kmod_bo;
   const struct pan_wddm_shared_src src = {
      .type = PAN_WDDM_SHARED_SRC_NT_HANDLE,
      .nt_handle = nt_handle,
   };

   simple_mtx_lock(&dev->bo_map_lock);
   kmod_bo = pan_wddm_kmod_bo_import_shared(dev->kmod.dev, &src, 0,
                                            WDDM_SHARED_PRIV_VK_IMPORT, out);
   if (!kmod_bo) {
      simple_mtx_unlock(&dev->bo_map_lock);
      return NULL;
   }

   panfrost_bo_mark_no_mmap(kmod_bo, no_mmap);
   bo = panfrost_bo_track_kmod_bo(dev, kmod_bo);
   simple_mtx_unlock(&dev->bo_map_lock);

   return bo;
}
