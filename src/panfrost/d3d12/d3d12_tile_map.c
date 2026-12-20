/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 块映射的实现（模块文档 rk3588gpu-win/docs/d3d12/tiled/tile-mappings/；接口与两段的
 * 分工见 d3d12_tile_map.h）。
 *
 * 结构照本项目 D3D11 一侧的块映射（rk3588gpu-win/docs/d3d11/optional/tile-mapping/design.md 的
 * "映射变化的应用"）与 vkd3d-proton 的 UpdateTileMappings（libs/vkd3d/command.c
 * 的 d3d12_command_queue_update_tile_mappings 一路：区域与范围同步遍历、同一块
 * 多次写取最后一次、NULL 映射绑到空内存）：入口先把调用解析成块级结果，再与调用
 * 前的表比较，只对变化的块下发页表更新。与 D3D11 不同处：D3D12 的块可以来自多个
 * 堆，没有平铺池，也没有"换池时整表清空"一条；NULL 块绑本资源的零页，不绑共用
 * 黑洞。
 *
 * 队列次序：页表更新排在本队列此前全部提交之后、此后提交之前。本驱动的提交是
 * 同步的（pfnExecuteCommandLists 返回时这一批已交到内核上下文，模块文档
 * queues/submission/ 的"提交是同步的"），队列上没有"已录制、未交出"的工作，
 * 所以不带 NO_HAZARD 时也没有要先交出的东西：两种取值都以本队列最后一个信号点
 * 为同步点，不打乱队列次序。
 *
 * 完成点：后端的 sparse_bind 只把页表更新排进队列（排在同步点之后，由分页上下文
 * 执行，完成时把队列的完成时间线信号到完成点），随后在本队列的内核上下文上发一次
 * GPU 等待接住完成点，此后进入这个上下文的工作（驱动的提交与运行时发的 Signal、
 * Wait）都排在页表更新之后。入口不在 CPU 上等完成点，所以本队列上排着一个要等
 * "以后由 CPU 发信号的栅栏"的 GPU 等待时，入口仍然立即返回。WDK 对
 * pfnUpdateGpuVirtualAddressCb 的说明是 "operations will be queued behind the
 * rendering fence" [参考: ext-src\ms-ddi-updategpuva\
 * nc-d3dumddi-pfnd3dddi_updategpuvirtualaddresscb.md]。后端交回的完成点无论绑定
 * 成功与否都先写回本队列（非 0 表示已排出部分的完成点，后端表 sparse_bind 的
 * 约定）：分页上下文会把时间线信号到它，本队列此后的同步点与信号值都要从它算起，
 * 否则信号值会重复。
 *
 * 已知限度：唯一可能阻塞的是系统的节流。WDK 原文："When the number of queued
 * update operations exceeds 128, the calling thread will be blocked until the
 * previous operations are processed by the video memory manager."（同上文件的
 * Remarks）。
 *
 * 锁：本队列的提交锁 → 设备的 reserved_lock，与提交入口同一次序。映射表在
 * reserved_lock 内读（共享）与写（独占）；绑定本身在提交锁内、reserved_lock 外：
 * 绑定不读写映射表，放在 reserved_lock 外让别的队列的入口读表时不必等这一段。
 * 同一资源在两条队列上同时改映射属于应用的竞争（规范要求应用自己同步），这里只
 * 保证不读写越界。
 *
 * 文档：D12-TILE-MAP
 */

#include "d3d12_tile_map.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_removed_rules.h"
#include "d3d12_reserved.h"
#include "d3d12_resource.h"
#include "d3d12_resource_rules.h"
#include "d3d12_tile_rules.h"

/* 队列对象对外不透明，这三项实现在 d3d12_queue.c（与 d3d12_video_exec.c 的同一
 * 组声明相同）。 */
struct d3d12_device *
d3d12_queue_device(const struct d3d12_queue *queue);

void
d3d12_queue_lock_submit(struct d3d12_queue *queue);

void
d3d12_queue_unlock_submit(struct d3d12_queue *queue);

/* ---- 小工具 ---------------------------------------------------------------- */

/* 经核心层回调把错误交给运行时。两个块映射入口返回 VOID，与
 * pfnExecuteCommandLists 同属可能内存不足的一类，只报 E_OUTOFMEMORY 与
 * D3DDDIERR_DEVICEREMOVED（模块文档 integration/device-removed/）。 */
static void
tile_map_report(struct d3d12_device *dev, const char *entry, HRESULT hr)
{
   if (dev->um_callbacks.pfnSetErrorCb != NULL)
      dev->um_callbacks.pfnSetErrorCb(dev->hRTDevice, hr);
   else
      d3d12_log_once(entry, "no pfnSetErrorCb",
                     "%s: cannot report HRESULT 0x%08lx: the core layer "
                     "callback table has no pfnSetErrorCb", entry,
                     (unsigned long)hr);
}

/* 置设备移除并按认领报一次 D3DDDIERR_DEVICEREMOVED。 */
static void
tile_map_report_removed(struct d3d12_device *dev, const char *entry,
                        HRESULT hr)
{
   d3d12_device_mark_removed(dev, "tile mapping page table update", hr);
   if (d3d12_device_claim_removed_report(dev))
      tile_map_report(dev, entry, D3DDDIERR_DEVICEREMOVED);
}

static bool
tile_map_same(const struct d3d12_reserved_mapping *a,
              const struct d3d12_reserved_mapping *b)
{
   if (a->heap != b->heap)
      return false;
   return a->heap == NULL || a->heap_tile == b->heap_tile;
}

/* 原因行的去重键："<what> <reason>"。同一个拒绝点对应多种原因（例如堆为空与堆
 * 未建出、内存不足已绑回与绑回失败），键只取拒绝点时后出现的原因永远不写，所以
 * 键带上原因。原因长于缓冲时截断，末尾 9 个字符换成空格加两段全文的 FNV-1a 散列
 * （8 位十六进制），截断后不同原因仍是不同的键。 */
static void
tile_map_key(char *key, size_t size, const char *what, const char *reason)
{
   const char *parts[2];
   uint32_t hash = 2166136261u;
   int n;

   if (reason == NULL)
      reason = "";
   n = snprintf(key, size, "%s %s", what, reason);
   if (n >= 0 && (size_t)n < size)
      return;
   parts[0] = what;
   parts[1] = reason;
   for (int i = 0; i < 2; i++) {
      for (const unsigned char *p = (const unsigned char *)parts[i];
           *p != '\0'; p++) {
         hash ^= *p;
         hash *= 16777619u;
      }
      hash ^= (unsigned char)' ';
      hash *= 16777619u;
   }
   snprintf(key + size - 10u, 10u, " %08x", (unsigned)hash);
}

/* ---- 挂点 ------------------------------------------------------------------ */

/* 堆的反向计数：为 tiles 里各块的新映射涉及的每个不同的堆备一项记录
 * （d3d12_heap_tiles_add 在堆上还没有本资源的项时取用），经 next 串成链交回。
 * 锁内不分配，所以在绑定之前备好；用不完的由 tile_map_spares_free 放掉。没有
 * 映射到堆的块时返回 NULL 并置 *out_ok 为真；内存不足时放掉已备的、置 *out_ok 为假。 */
static struct d3d12_heap_tile_ref *
tile_map_spares_alloc(const struct d3d12_reserved_mapping *after,
                      const uint32_t *tiles, uint32_t count, bool *out_ok)
{
   struct d3d12_heap_tile_ref *spares = NULL;
   struct d3d12_heap **seen;
   uint32_t seen_count = 0u;
   uint32_t i, j;

   *out_ok = true;
   seen = malloc((size_t)(count != 0u ? count : 1u) * sizeof(*seen));
   if (seen == NULL) {
      *out_ok = false;
      return NULL;
   }
   for (i = 0; i < count; i++) {
      struct d3d12_heap *heap = after[tiles[i]].heap;
      struct d3d12_heap_tile_ref *ref;

      if (heap == NULL)
         continue;
      for (j = 0; j < seen_count && seen[j] != heap; j++)
         ;
      if (j < seen_count)
         continue;
      seen[seen_count++] = heap;
      ref = d3d12_heap_tile_ref_alloc();
      if (ref == NULL) {
         *out_ok = false;
         break;
      }
      ref->next = spares;
      spares = ref;
   }
   free(seen);
   if (!*out_ok) {
      while (spares != NULL) {
         struct d3d12_heap_tile_ref *next = spares->next;

         free(spares);
         spares = next;
      }
   }
   return spares;
}

static void
tile_map_spares_free(struct d3d12_heap_tile_ref *spares)
{
   while (spares != NULL) {
      struct d3d12_heap_tile_ref *next = spares->next;

      free(spares);
      spares = next;
   }
}

/* 写表的一块并同步堆的反向计数：旧值取表里此刻的值（不是调用前拷出的副本：拆堆
 * 可能已在同一把锁内把它改成 NULL），新旧堆不同时旧堆减一块、新堆加一块。调用方
 * 持 reserved_lock 独占。 */
static void
tile_map_write_tile(struct d3d12_resource *resource,
                    struct d3d12_reserved_mapping *table, uint32_t tile,
                    const struct d3d12_reserved_mapping *value,
                    struct d3d12_heap_tile_ref **spares)
{
   struct d3d12_heap *old_heap = table[tile].heap;

   table[tile] = *value;
   if (table[tile].heap == NULL)
      table[tile].heap_tile = 0u;
   if (old_heap == value->heap)
      return;
   d3d12_heap_tiles_remove(old_heap, resource, 1u);
   (void)d3d12_heap_tiles_add(value->heap, resource, 1u, spares);
}

/* 映射表写好之后把驻留表写进去：取 queue 的提交锁，经
 * d3d12_reserved_residency_flush 在本队列上交一次小拷贝。页表更新在前一段提交锁
 * 内已经排出，本队列的上下文上随后有一次 GPU 等待接住它的完成点，拷贝进入同一
 * 上下文，因此排在页表更新之后；同一队列此后的提交
 * 排在拷贝之后，读表的着色器看到新表。两段提交锁之间别的队列进入入口时不代写这张
 * 表（资源记着该由本队列写，d3d12_reserved_residency_mark_locked）。写表失败时表
 * 保持待写（本队列的下一个入口再写），并按提交入口的口径报告：内存不足报
 * E_OUTOFMEMORY，其余置设备移除报一次。 */
static void
tile_map_residency_write(struct d3d12_queue *queue,
                         struct d3d12_resource *resource, const char *entry)
{
   struct d3d12_device *dev = d3d12_queue_device(queue);
   HRESULT hr;
   HRESULT reported;
   bool mark = false;

   if (dev == NULL)
      return;
   d3d12_queue_lock_submit(queue);
   hr = d3d12_reserved_residency_flush(dev, queue, entry);
   d3d12_queue_unlock_submit(queue);
   if (SUCCEEDED(hr))
      return;
   reported = d3d12_removed_submit_report(hr, &mark);
   d3d12_log_once(entry, mark ? "residency write failed: device removed"
                              : "residency write failed: not removed",
                  "%s: queue %p, resource %p: the page table update succeeded "
                  "but writing the residency table failed (HRESULT 0x%08lx), "
                  "the table is written at the next queue entry, %s 0x%08lx via "
                  "pfnSetErrorCb", entry, (void *)queue, (void *)resource,
                  (unsigned long)hr, mark ? "reporting" : "reported",
                  (unsigned long)reported);
   if (mark)
      tile_map_report_removed(dev, entry, hr);
   else
      tile_map_report(dev, entry, reported);
}

/* ---- 生成绑定 -------------------------------------------------------------- */

/* 一批绑定的数组：changed 项的块号，以及同样多的不透明区间与图像区域两组空位
 * （每块只占其中一组）。一次分配，失败时回假。 */
struct tile_map_ops {
   uint32_t *tiles;
   uint32_t count;
   struct d3d12_sparse_opaque_bind *opaque;
   uint32_t opaque_count;
   struct d3d12_sparse_image_bind *images;
   uint32_t image_count;
};

static bool
tile_map_ops_alloc(struct tile_map_ops *ops, uint32_t count)
{
   size_t bytes = (size_t)count * (sizeof(*ops->tiles) + sizeof(*ops->opaque) +
                                   sizeof(*ops->images));
   char *block;

   memset(ops, 0, sizeof(*ops));
   block = malloc(bytes != 0 ? bytes : 1u);
   if (block == NULL)
      return false;
   /* 两组绑定在前（8 字节对齐），块号在后。 */
   ops->opaque = (struct d3d12_sparse_opaque_bind *)block;
   ops->images = (struct d3d12_sparse_image_bind *)(ops->opaque + count);
   ops->tiles = (uint32_t *)(ops->images + count);
   return true;
}

static void
tile_map_ops_free(struct tile_map_ops *ops)
{
   free(ops->opaque);
   memset(ops, 0, sizeof(*ops));
}

/* 按 table（每块的目标映射）为 ops->tiles 里的每块填绑定项。按块号次序：每块的
 * 绑定目标是图像区域或不透明区间之一（d3d12_reserved_target），内存是堆的内存
 * 对象加 64 KiB × 堆内块号，NULL 块是零页的内存对象加 d3d12_reserved_zero_page
 * 交回的偏移。堆没有内存对象时回假并写 *out_bad_tile。 */
static bool
tile_map_ops_fill(struct tile_map_ops *ops, struct d3d12_resource *resource,
                  const struct d3d12_reserved_mapping *table, void *zero_memory,
                  uint64_t zero_offset, uint32_t *out_bad_tile)
{
   uint32_t i;

   ops->opaque_count = 0u;
   ops->image_count = 0u;
   for (i = 0; i < ops->count; i++) {
      uint32_t tile = ops->tiles[i];
      const struct d3d12_reserved_mapping *m = &table[tile];
      struct d3d12_reserved_target t;
      void *memory = zero_memory;
      uint64_t memory_offset = zero_offset;

      if (!d3d12_reserved_target(resource, tile, &t)) {
         *out_bad_tile = tile;
         return false;
      }
      if (m->heap != NULL) {
         memory = d3d12_heap_memory(m->heap);
         memory_offset = (uint64_t)m->heap_tile * D3D12_TILE_SIZE_BYTES;
      }
      if (memory == NULL) {
         *out_bad_tile = tile;
         return false;
      }

      if (t.is_image) {
         ops->images[ops->image_count++] = (struct d3d12_sparse_image_bind){
            .memory = memory,
            .memory_offset = memory_offset,
            .mip_level = t.mip_level,
            .array_layer = t.array_layer,
            .offset_x = t.offset_x,
            .offset_y = t.offset_y,
            .offset_z = 0u,
            .width = t.width,
            .height = t.height,
            .depth = 1u,
         };
      } else {
         ops->opaque[ops->opaque_count++] = (struct d3d12_sparse_opaque_bind){
            .resource_offset = t.resource_offset,
            .size = t.size,
            .memory = memory,
            .memory_offset = memory_offset,
         };
      }
   }
   return true;
}

/* ---- 目标表的应用 ---------------------------------------------------------- */

HRESULT
d3d12_tile_map_apply(struct d3d12_queue *queue, struct d3d12_resource *resource,
                     const struct d3d12_reserved_mapping *after,
                     uint32_t tile_count, D3D12DDI_TILE_MAPPING_FLAGS flags,
                     const char *entry)
{
   struct d3d12_device *dev;
   const struct d3d12_tile_space *space;
   struct d3d12_reserved_mapping *table;
   struct d3d12_reserved_mapping *before = NULL;
   struct d3d12_texture_rules_error err;
   struct tile_map_ops ops;
   struct d3d12_sparse_bind batch;
   struct d3d12_heap_tile_ref *spares = NULL;
   bool spares_ok = true;
   void *zero_memory;
   void *backend_queue;
   uint64_t zero_offset;
   uint64_t after_point = 0u;
   uint64_t rb_after = 0u;
   uint64_t done = 0u;
   uint64_t rb_done = 0u;
   uint32_t count = 0u;
   uint32_t bad_tile = 0u;
   uint32_t i;
   bool *mapped = NULL;
   bool mark = false;
   bool rolled_back = false;
   bool sent = false;
   const char *stage = "the pending zero-page bindings";
   HRESULT hr;
   HRESULT rb_hr = S_OK;

   if (entry == NULL)
      entry = "tile mapping";
   dev = d3d12_queue_device(queue);
   space = d3d12_reserved_space(resource);
   table = d3d12_reserved_mappings(resource, &count);
   if (dev == NULL || space == NULL || table == NULL || after == NULL ||
       tile_count != count) {
      char key[96];

      /* 键带上每个入参的结论，不同的入参错误各写第一次。 */
      snprintf(key, sizeof(key), "apply args queue=%d resource=%d table=%d "
               "count=%d", dev != NULL, space != NULL, after != NULL,
               tile_count == count);
      d3d12_log_once(entry, key,
                     "%s: queue %p, resource %p: mapping change rejected: "
                     "queue is %s, resource is %s, target table is %s, "
                     "tile_count=%u (resource has %u tiles), nothing changed",
                     entry, (void *)queue, (void *)resource,
                     dev == NULL ? "not a created queue" : "valid",
                     space == NULL ? "not a reserved resource" : "reserved",
                     after == NULL ? "NULL" : "valid", tile_count, count);
      return E_INVALIDARG;
   }
   /* 视频上下文组的队列：最后一个点是段号，不是后端时间线上的点，没有可用的
    * 同步点（同一原因见 d3d12_queue_run_reserved_pending_locked）。 */
   if (d3d12_queue_video_group(queue) != NULL) {
      d3d12_log_once(entry, "video queue",
                     "%s: queue %p, resource %p: mapping change rejected: the "
                     "queue has a video context group, its last point is a "
                     "segment number and cannot order a page table update; "
                     "update tile mappings on a 3D, compute or copy queue, "
                     "nothing changed", entry, (void *)queue, (void *)resource);
      return E_INVALIDARG;
   }

   /* 1. 打包段整体检查，按调用后的表。 */
   mapped = malloc((size_t)count * sizeof(*mapped));
   before = malloc((size_t)count * sizeof(*before));
   if (mapped == NULL || before == NULL) {
      free(mapped);
      free(before);
      d3d12_log_error("%s: queue %p, resource %p: no host memory for the "
                      "mapping tables of %u tiles, nothing changed, reporting "
                      "E_OUTOFMEMORY via pfnSetErrorCb", entry, (void *)queue,
                      (void *)resource, count);
      tile_map_report(dev, entry, E_OUTOFMEMORY);
      return E_OUTOFMEMORY;
   }
   for (i = 0; i < count; i++)
      mapped[i] = after[i].heap != NULL;
   memset(&err, 0, sizeof(err));
   if (!d3d12_tile_check_packed(space, mapped, &err)) {
      d3d12_log_once(entry, err.reason,
                     "%s: queue %p, resource %p: mapping change rejected: "
                     "%s=%llu (%s; %u packed tiles per slice, %u slices), "
                     "nothing changed", entry, (void *)queue, (void *)resource,
                     err.field, err.value, err.reason,
                     space->packed_tiles_per_slice, space->array_size);
      free(mapped);
      free(before);
      return E_INVALIDARG;
   }
   free(mapped);

   /* 2. 差分：调用前的表在锁内拷出，只取变化的块。 */
   AcquireSRWLockShared(&dev->reserved_lock);
   memcpy(before, table, (size_t)count * sizeof(*before));
   ReleaseSRWLockShared(&dev->reserved_lock);

   if (!tile_map_ops_alloc(&ops, count)) {
      free(before);
      d3d12_log_error("%s: queue %p, resource %p: no host memory for the "
                      "bindings of %u tiles, nothing changed, reporting "
                      "E_OUTOFMEMORY via pfnSetErrorCb", entry, (void *)queue,
                      (void *)resource, count);
      tile_map_report(dev, entry, E_OUTOFMEMORY);
      return E_OUTOFMEMORY;
   }
   for (i = 0; i < count; i++) {
      if (!tile_map_same(&before[i], &after[i]))
         ops.tiles[ops.count++] = i;
   }
   if (ops.count == 0u) {
      tile_map_ops_free(&ops);
      free(before);
      return S_OK;
   }

   /* 3. 生成绑定（调用后的目标）。 */
   zero_memory = d3d12_reserved_zero_page(resource, &zero_offset);
   if (zero_memory == NULL ||
       !tile_map_ops_fill(&ops, resource, after, zero_memory, zero_offset,
                          &bad_tile)) {
      const char *why = zero_memory == NULL ? "the zero page is missing"
                                            : "the heap has no memory object";
      char key[96];

      tile_map_key(key, sizeof(key), "no binding memory", why);
      d3d12_log_once(entry, key,
                     "%s: queue %p, resource %p: mapping change rejected: tile "
                     "%u has no memory to bind (%s), nothing changed", entry,
                     (void *)queue, (void *)resource, bad_tile, why);
      tile_map_ops_free(&ops);
      free(before);
      return E_INVALIDARG;
   }
   spares = tile_map_spares_alloc(after, ops.tiles, ops.count, &spares_ok);
   if (!spares_ok) {
      d3d12_log_error("%s: queue %p, resource %p: no host memory for the heap "
                      "reverse records of %u tiles, nothing changed, reporting "
                      "E_OUTOFMEMORY via pfnSetErrorCb", entry, (void *)queue,
                      (void *)resource, ops.count);
      tile_map_report(dev, entry, E_OUTOFMEMORY);
      tile_map_ops_free(&ops);
      free(before);
      return E_OUTOFMEMORY;
   }
   backend_queue = d3d12_queue_backend_queue(queue);
   batch = (struct d3d12_sparse_bind){
      .buffer = NULL,
      .image = NULL,
      .opaque = ops.opaque,
      .opaque_count = ops.opaque_count,
      .image_binds = ops.images,
      .image_bind_count = ops.image_count,
      .what = entry,
   };
   {
      bool is_buffer = false;
      void *object = d3d12_reserved_object(resource, &is_buffer);

      if (is_buffer)
         batch.buffer = object;
      else
         batch.image = object;
   }

   /* 4. 提交：提交锁内先做待做的按映射表整份绑定，再以本队列最后一个点为同步点
    *    交这一批。带不带 NO_HAZARD 都走这一条（文件头"队列次序"）。 */
   (void)flags;
   d3d12_queue_lock_submit(queue);
   hr = d3d12_queue_run_reserved_pending_locked(queue, entry);
   if (SUCCEEDED(hr)) {
      if (dev->backend == NULL || dev->backend->sparse_bind == NULL ||
          backend_queue == NULL) {
         stage = "the backend, which has no sparse bind or no queue";
         hr = E_FAIL;
      } else {
         after_point = d3d12_queue_last_point_locked(queue);
         sent = true;
         stage = "this batch";
         hr = dev->backend->sparse_bind(dev, backend_queue, after_point, &batch,
                                        &done);
         /* 成功与失败同一处写回完成点（文件头"完成点"）：失败而 done 不为 0
          * 时已排出的部分照样会把时间线信号到 done。 */
         d3d12_queue_note_point_locked(queue, done);
         if (hr == E_OUTOFMEMORY) {
            /* 内存不足不移除设备：把这一批涉及的块（含可能已部分生效的）按调用
             * 前的表绑回，页表与表保持一致。绑回的内存都是调用前已映射的堆或
             * 零页，仍然有效。绑回以写回之后的最后一个点为同步点，排在已排出
             * 部分之后，信号值从它加一起。 */
            rb_after = d3d12_queue_last_point_locked(queue);
            if (tile_map_ops_fill(&ops, resource, before, zero_memory,
                                  zero_offset, &bad_tile)) {
               batch.opaque_count = ops.opaque_count;
               batch.image_bind_count = ops.image_count;
               rb_hr = dev->backend->sparse_bind(dev, backend_queue, rb_after,
                                                 &batch, &rb_done);
            } else {
               rb_hr = E_FAIL;
            }
            d3d12_queue_note_point_locked(queue, rb_done);
            if (SUCCEEDED(rb_hr))
               rolled_back = true;
         }
      }
   }
   d3d12_queue_unlock_submit(queue);

   /* 资源按后端队列分别记（队列，完成点），同一队列只留最大的点，销毁时逐项都等
    * （d3d12_reserved_note_bind_locked）。 */
   if (SUCCEEDED(hr)) {
      /* 5. 成功：同一段锁内写表、加减堆的反向计数、记完成点，再调驻留表挂点。
       *    计数与表在同一把锁内改，拆堆按计数与反向记录找到的块与表一致。 */
      AcquireSRWLockExclusive(&dev->reserved_lock);
      for (i = 0; i < ops.count; i++)
         tile_map_write_tile(resource, table, ops.tiles[i],
                             &after[ops.tiles[i]], &spares);
      d3d12_reserved_note_bind_locked(resource, backend_queue, done);
      d3d12_reserved_residency_mark_locked(resource, backend_queue);
      ReleaseSRWLockExclusive(&dev->reserved_lock);
      tile_map_residency_write(queue, resource, entry);
      d3d12_log_first(entry, "mappings applied",
                      "%s: queue %p, resource %p: %u tile(s) rebound (%u image "
                      "region(s), %u opaque range(s)) after point %llu, done at "
                      "point %llu", entry, (void *)queue, (void *)resource,
                      ops.count, ops.image_count, ops.opaque_count,
                      (unsigned long long)after_point,
                      (unsigned long long)done);
   } else {
      /* 6. 失败：表不变。这一批没有交出（待做的整份绑定先失败）时按提交入口的
       *    口径报；交出后内存不足且绑回成功时只报 E_OUTOFMEMORY；其余置移除。 */
      uint32_t first = ops.tiles[0];
      HRESULT reported = d3d12_removed_submit_report(hr, &mark);
      const char *outcome;
      char what[96];
      char key[160];

      if (sent && hr == E_OUTOFMEMORY && !rolled_back) {
         mark = true;
         reported = D3DDDIERR_DEVICEREMOVED;
      }
      /* 已排出的页表更新（这一批的已排出部分与绑回）记下最大的完成点，销毁资源
       * 时先等它：绑回成功时页表已恢复成调用前的样子；未绑回时页表可能只改了
       * 一部分，设备随之移除，销毁仍要等这些更新执行完。 */
      if (rb_done != 0u || done != 0u)
         d3d12_reserved_note_bind(resource, backend_queue,
                                  rb_done > done ? rb_done : done);
      /* 键带上失败的阶段与结果：内存不足已绑回不移除设备，可能先出现；之后真正
       * 导致设备移除的失败仍要写出原因。 */
      if (rolled_back)
         outcome = "bound back";
      else if (sent && hr == E_OUTOFMEMORY)
         outcome = "binding back failed, device removed";
      else
         outcome = mark ? "device removed" : "device not removed";
      snprintf(what, sizeof(what), "page table update failed at %s:", stage);
      tile_map_key(key, sizeof(key), what, outcome);
      d3d12_log_once(entry, key,
                     "%s: queue %p, resource %p: page table update of %u "
                     "tile(s) (first tile %u to heap %p tile %u) after point "
                     "%llu failed at %s (HRESULT 0x%08lx)%s, the mapping table "
                     "is unchanged, %s 0x%08lx via pfnSetErrorCb; the part "
                     "already queued completes at point %llu (0: nothing "
                     "queued; a bind back is ordered after it)", entry,
                     (void *)queue, (void *)resource, ops.count, first,
                     (void *)after[first].heap, after[first].heap_tile,
                     (unsigned long long)after_point,
                     stage,
                     (unsigned long)hr,
                     sent && hr == E_OUTOFMEMORY
                        ? (rolled_back ? ", the tiles were bound back"
                                       : ", binding the tiles back failed")
                        : "",
                     mark ? "reporting" : "reported", (unsigned long)reported,
                     (unsigned long long)done);
      if (mark)
         tile_map_report_removed(dev, entry, FAILED(rb_hr) ? rb_hr : hr);
      else
         tile_map_report(dev, entry, reported);
   }

   tile_map_spares_free(spares);
   tile_map_ops_free(&ops);
   free(before);
   return hr;
}

/* 堆的类别是否允许放 resource（缓冲、渲染目标或深度模板纹理、其余纹理三类，资源
 * 堆层级 1 时按三类分开核，规则同放置资源）。不允许时写原因（队列、资源的类型与
 * 标志、堆、字段与取值）回假。heap 已建出。 */
static bool
tile_map_heap_category_ok(const char *entry, struct d3d12_queue *queue,
                          struct d3d12_resource *resource,
                          struct d3d12_heap *heap)
{
   const D3D12DDIARG_CREATEHEAP_0001 *heap_desc = d3d12_heap_desc(heap);
   struct d3d12_resource_rules_error rerr;
   const char *field;
   const char *why;
   char what[64];
   char key[128];

   memset(&rerr, 0, sizeof(rerr));
   if (heap_desc != NULL &&
       d3d12_resource_heap_allows_category(
          heap_desc->Flags, d3d12_resource_placement_category(&resource->desc),
          &rerr))
      return true;

   field = rerr.field != NULL ? rerr.field : "desc";
   why = rerr.reason != NULL ? rerr.reason : "is missing";
   /* 每个字段的每种原因各写第一次（缓冲放进纹理堆与纹理放进缓冲堆是同一字段的
    * 两种原因）。 */
   snprintf(what, sizeof(what), "heap category %s", field);
   tile_map_key(key, sizeof(key), what, why);
   d3d12_log_once(entry, key,
                  "%s: queue %p, resource %p (ResourceType=%u Flags=0x%x): "
                  "rejected: heap %p %s=0x%llx %s, nothing changed", entry,
                  (void *)queue, (void *)resource,
                  (unsigned)resource->desc.ResourceType,
                  (unsigned)resource->desc.Flags, (void *)heap, field,
                  rerr.value, why);
   return false;
}

/* ---- pfnUpdateTileMappings ------------------------------------------------- */

/* 解析失败时找出是第几个区域或第几个范围不合格，原因行写下标。全部单项都合格时
 * 是总数不符一类，下标写 -1。 */
static void
tile_map_locate(const struct d3d12_tile_space *space, UINT region_count,
                const D3D12DDI_TILED_RESOURCE_COORDINATE *coords,
                const D3D12DDI_TILE_REGION_SIZE *sizes, UINT range_count,
                const D3D12DDI_TILE_RANGE_FLAGS *range_flags,
                const char **out_kind, int *out_index)
{
   UINT i;

   *out_kind = "call";
   *out_index = -1;
   if (region_count > 1u && coords == NULL)
      return;
   for (i = 0; i < region_count; i++) {
      D3D12DDI_TILED_RESOURCE_COORDINATE coord;
      D3D12DDI_TILE_REGION_SIZE size;

      d3d12_tile_resolve_region(space, region_count, coords, sizes, i, &coord,
                                &size);
      if (!d3d12_tile_validate_region(space, &coord, &size, NULL, NULL)) {
         *out_kind = "region";
         *out_index = (int)i;
         return;
      }
   }
   for (i = 0; range_flags != NULL && i < range_count; i++) {
      if (!d3d12_tile_range_flag_valid((unsigned)range_flags[i], NULL)) {
         *out_kind = "range";
         *out_index = (int)i;
         return;
      }
   }
}

void
d3d12_tile_map_update(D3D12DDI_HCOMMANDQUEUE hCommandQueue,
                      D3D12DDI_HRESOURCE hResource,
                      UINT NumTiledResourceRegions,
                      const D3D12DDI_TILED_RESOURCE_COORDINATE *pResourceRegionStartCoords,
                      const D3D12DDI_TILE_REGION_SIZE *pResourceRegionSizes,
                      D3D12DDI_HHEAP hHeap, UINT NumRanges,
                      const D3D12DDI_TILE_RANGE_FLAGS *pRangeFlags,
                      const UINT *pHeapStartOffsets,
                      const UINT *pRangeTileCounts,
                      D3D12DDI_TILE_MAPPING_FLAGS Flags)
{
   static const char entry[] = "pfnUpdateTileMappings";
   struct d3d12_queue *queue = (struct d3d12_queue *)hCommandQueue.pDrvPrivate;
   struct d3d12_resource *resource =
      (struct d3d12_resource *)hResource.pDrvPrivate;
   struct d3d12_heap *heap = (struct d3d12_heap *)hHeap.pDrvPrivate;
   struct d3d12_device *dev;
   const struct d3d12_tile_space *space;
   struct d3d12_reserved_mapping *table;
   struct d3d12_reserved_mapping *after;
   struct d3d12_tile_update *updates;
   struct d3d12_texture_rules_error err;
   uint32_t count = 0u;
   uint32_t update_count = 0u;
   uint32_t i;
   bool any_mapped = false;

   if (!d3d12_queue_is_created(queue)) {
      d3d12_log_once(entry, "queue",
                     "%s: rejected: hCommandQueue %p is not a created queue, "
                     "nothing changed", entry, (void *)queue);
      return;
   }
   dev = d3d12_queue_device(queue);

   /* 设备已移除：与提交入口同一处理，不再改页表，按认领只报一次。 */
   if (d3d12_device_is_removed(dev)) {
      d3d12_log_once(entry, "device removed",
                     "%s: queue %p: device %p is removed, the mapping change "
                     "of resource %p is dropped", entry, (void *)queue,
                     (void *)dev, (void *)resource);
      if (d3d12_device_claim_removed_report(dev))
         tile_map_report(dev, entry, D3DDDIERR_DEVICEREMOVED);
      return;
   }

   if (!d3d12_reserved_is(resource)) {
      const char *why = resource == NULL ? "NULL" : "not a reserved resource";
      char key[64];

      tile_map_key(key, sizeof(key), "not reserved", why);
      d3d12_log_once(entry, key,
                     "%s: queue %p: rejected: hResource %p is %s, only reserved "
                     "resources have tile mappings, nothing changed", entry,
                     (void *)queue, (void *)resource, why);
      return;
   }
   space = d3d12_reserved_space(resource);
   table = d3d12_reserved_mappings(resource, &count);

   memset(&err, 0, sizeof(err));
   if (!d3d12_tile_mapping_flags_valid(Flags, &err)) {
      d3d12_log_once(entry, err.reason,
                     "%s: queue %p, resource %p: rejected: %s=0x%llx (%s), "
                     "nothing changed", entry, (void *)queue, (void *)resource,
                     err.field, err.value, err.reason);
      return;
   }

   /* 1. 区域与范围解析成块级结果。去重之后每块至多一项，块数是上限。 */
   updates = malloc((size_t)(count != 0u ? count : 1u) * sizeof(*updates));
   after = malloc((size_t)(count != 0u ? count : 1u) * sizeof(*after));
   if (updates == NULL || after == NULL) {
      free(updates);
      free(after);
      d3d12_log_error("%s: queue %p, resource %p: no host memory to resolve %u "
                      "tiles, nothing changed, reporting E_OUTOFMEMORY via "
                      "pfnSetErrorCb", entry, (void *)queue, (void *)resource,
                      count);
      tile_map_report(dev, entry, E_OUTOFMEMORY);
      return;
   }
   if (!d3d12_tile_plan_update(space, NumTiledResourceRegions,
                               pResourceRegionStartCoords, pResourceRegionSizes,
                               NumRanges, pRangeFlags, pHeapStartOffsets,
                               pRangeTileCounts, updates, count, &update_count,
                               &err)) {
      const char *kind;
      int index;

      tile_map_locate(space, NumTiledResourceRegions,
                      pResourceRegionStartCoords, pResourceRegionSizes,
                      NumRanges, pRangeFlags, &kind, &index);
      d3d12_log_once(entry, err.reason,
                     "%s: queue %p, resource %p: rejected at %s %d: %s=%llu "
                     "(%s); NumTiledResourceRegions=%u NumRanges=%u, resource "
                     "has %u tiles, nothing changed", entry, (void *)queue,
                     (void *)resource, kind, index, err.field, err.value,
                     err.reason, (unsigned)NumTiledResourceRegions,
                     (unsigned)NumRanges, count);
      goto out;
   }

   /* 2. 堆的核对：有映射到堆的块时堆必须建出、类别允许本资源，每块的堆内块号
    *    落在堆里。只有 NULL 与 SKIP 时不看堆。 */
   for (i = 0; i < update_count; i++) {
      if (updates[i].mapped) {
         any_mapped = true;
         break;
      }
   }
   if (any_mapped) {
      uint64_t heap_tiles;

      if (heap == NULL || !d3d12_heap_is_created(heap) ||
          d3d12_heap_memory(heap) == NULL) {
         const char *why = heap == NULL ? "NULL"
                           : !d3d12_heap_is_created(heap)
                              ? "not a created heap"
                              : "a created heap without a memory object";
         char key[96];

         tile_map_key(key, sizeof(key), "heap missing", why);
         d3d12_log_once(entry, key,
                        "%s: queue %p, resource %p: rejected: hHeap %p is %s "
                        "while tile %u is mapped to heap tile %u, nothing "
                        "changed", entry, (void *)queue, (void *)resource,
                        (void *)heap, why, updates[i].resource_tile,
                        updates[i].heap_tile);
         goto out;
      }
      if (!tile_map_heap_category_ok(entry, queue, resource, heap))
         goto out;
      heap_tiles = d3d12_heap_byte_size(heap) / D3D12_TILE_SIZE_BYTES;
      for (i = 0; i < update_count; i++) {
         if (updates[i].mapped &&
             (uint64_t)updates[i].heap_tile + 1u > heap_tiles) {
            d3d12_log_once(entry, "heap tile out of range",
                           "%s: queue %p, resource %p: rejected: tile %u is "
                           "mapped to heap tile %u, heap %p has %llu tiles "
                           "(%llu bytes), nothing changed", entry,
                           (void *)queue, (void *)resource,
                           updates[i].resource_tile, updates[i].heap_tile,
                           (void *)heap, (unsigned long long)heap_tiles,
                           (unsigned long long)d3d12_heap_byte_size(heap));
            goto out;
         }
      }
   }

   /* 3. 调用后的目标表：调用前的表叠上块级结果，再交给共用的应用过程。 */
   AcquireSRWLockShared(&dev->reserved_lock);
   memcpy(after, table, (size_t)count * sizeof(*after));
   ReleaseSRWLockShared(&dev->reserved_lock);
   for (i = 0; i < update_count; i++) {
      struct d3d12_reserved_mapping *m = &after[updates[i].resource_tile];

      m->heap = updates[i].mapped ? heap : NULL;
      m->heap_tile = updates[i].mapped ? updates[i].heap_tile : 0u;
   }
   (void)d3d12_tile_map_apply(queue, resource, after, count, Flags, entry);

out:
   free(updates);
   free(after);
}

/* ---- pfnCopyTileMappings ------------------------------------------------ */

/* 校验一个区域在 space 里能展开，并展开成块号（*out_tiles 由本函数分配，调用方
 * free）。区域不合格时写原因（队列、资源、哪一侧、字段与取值）回假；内存不足时
 * 报 E_OUTOFMEMORY 回假。 */
static bool
tile_map_copy_expand(struct d3d12_device *dev, const char *entry,
                     struct d3d12_queue *queue, struct d3d12_resource *resource,
                     const char *side, const struct d3d12_tile_space *space,
                     const D3D12DDI_TILED_RESOURCE_COORDINATE *coord,
                     const D3D12DDI_TILE_REGION_SIZE *size, uint32_t **out_tiles)
{
   struct d3d12_texture_rules_error err;
   uint32_t count = 0u;
   uint32_t *tiles;

   *out_tiles = NULL;
   memset(&err, 0, sizeof(err));
   if (!d3d12_tile_expand_region(space, coord, size, NULL, 0u, &count, &err)) {
      char what[48];
      char key[128];

      snprintf(what, sizeof(what), "%s region %s", side, err.field);
      tile_map_key(key, sizeof(key), what, err.reason);
      d3d12_log_once(entry, key,
                     "%s: queue %p, %s resource %p: rejected: %s region "
                     "%s=%llu (%s); coord=(%u,%u,%u,sub=%u) size=(tiles=%u,"
                     "box=%u,%ux%ux%u), resource has %u tiles, nothing changed",
                     entry, (void *)queue, side, (void *)resource, side,
                     err.field, err.value, err.reason, (unsigned)coord->X,
                     (unsigned)coord->Y, (unsigned)coord->Z,
                     (unsigned)coord->Subresource, (unsigned)size->NumTiles,
                     (unsigned)(size->UseBox ? 1u : 0u), (unsigned)size->Width,
                     (unsigned)size->Height, (unsigned)size->Depth,
                     space->total_tiles);
      return false;
   }
   tiles = malloc((size_t)(count != 0u ? count : 1u) * sizeof(*tiles));
   if (tiles == NULL) {
      d3d12_log_error("%s: queue %p, %s resource %p: no host memory to expand "
                      "%u tiles, nothing changed, reporting E_OUTOFMEMORY via "
                      "pfnSetErrorCb", entry, (void *)queue, side,
                      (void *)resource, count);
      tile_map_report(dev, entry, E_OUTOFMEMORY);
      return false;
   }
   if (!d3d12_tile_expand_region(space, coord, size, tiles, count, &count,
                                 &err)) {
      /* 第一遍已校验通过，同一组入参不会在这里失败；防御写一行。 */
      d3d12_log_error("%s: queue %p, %s resource %p: expanding the region "
                      "failed on the second pass (%s=%llu, %s)", entry,
                      (void *)queue, side, (void *)resource, err.field,
                      err.value, err.reason);
      free(tiles);
      return false;
   }
   *out_tiles = tiles;
   return true;
}

void
d3d12_tile_map_copy(D3D12DDI_HCOMMANDQUEUE hCommandQueue,
                    D3D12DDI_HRESOURCE hDstResource,
                    const D3D12DDI_TILED_RESOURCE_COORDINATE *pDstRegionStartCoord,
                    D3D12DDI_HRESOURCE hSrcResource,
                    const D3D12DDI_TILED_RESOURCE_COORDINATE *pSrcRegionStartCoord,
                    const D3D12DDI_TILE_REGION_SIZE *pRegionSize,
                    D3D12DDI_TILE_MAPPING_FLAGS Flags)
{
   static const char entry[] = "pfnCopyTileMappings";
   struct d3d12_queue *queue = (struct d3d12_queue *)hCommandQueue.pDrvPrivate;
   struct d3d12_resource *dst =
      (struct d3d12_resource *)hDstResource.pDrvPrivate;
   struct d3d12_resource *src =
      (struct d3d12_resource *)hSrcResource.pDrvPrivate;
   struct d3d12_device *dev;
   struct d3d12_reserved_mapping *dst_table;
   struct d3d12_reserved_mapping *src_table;
   struct d3d12_reserved_mapping *src_copy = NULL;
   struct d3d12_reserved_mapping *after = NULL;
   struct d3d12_heap **checked = NULL;
   struct d3d12_texture_rules_error err;
   uint32_t *dst_tiles = NULL;
   uint32_t *src_tiles = NULL;
   uint32_t dst_count = 0u;
   uint32_t src_count = 0u;
   uint32_t checked_count = 0u;
   uint32_t n, k, j;

   if (!d3d12_queue_is_created(queue)) {
      d3d12_log_once(entry, "queue",
                     "%s: rejected: hCommandQueue %p is not a created queue, "
                     "nothing changed", entry, (void *)queue);
      return;
   }
   dev = d3d12_queue_device(queue);

   /* 设备已移除：与提交入口同一处理，不再改页表，按认领只报一次。 */
   if (d3d12_device_is_removed(dev)) {
      d3d12_log_once(entry, "device removed",
                     "%s: queue %p: device %p is removed, the mapping copy to "
                     "resource %p is dropped", entry, (void *)queue,
                     (void *)dev, (void *)dst);
      if (d3d12_device_claim_removed_report(dev))
         tile_map_report(dev, entry, D3DDDIERR_DEVICEREMOVED);
      return;
   }

   if (!d3d12_reserved_is(dst) || !d3d12_reserved_is(src)) {
      bool dst_bad = !d3d12_reserved_is(dst);
      struct d3d12_resource *bad = dst_bad ? dst : src;
      const char *why = bad == NULL ? "NULL" : "not a reserved resource";
      char what[32];
      char key[64];

      snprintf(what, sizeof(what), "not reserved %s", dst_bad ? "dst" : "src");
      tile_map_key(key, sizeof(key), what, why);
      d3d12_log_once(entry, key,
                     "%s: queue %p: rejected: %s %p is %s, only reserved "
                     "resources have tile mappings, nothing changed", entry,
                     (void *)queue, dst_bad ? "hDstResource" : "hSrcResource",
                     (void *)bad, why);
      return;
   }

   memset(&err, 0, sizeof(err));
   if (!d3d12_tile_mapping_flags_valid(Flags, &err)) {
      d3d12_log_once(entry, err.reason,
                     "%s: queue %p, resource %p: rejected: %s=0x%llx (%s), "
                     "nothing changed", entry, (void *)queue, (void *)dst,
                     err.field, err.value, err.reason);
      return;
   }

   /* 三个指针在 API 上都是必填的（copytilemappings.md 的参数表），没有缺省规则。 */
   if (pDstRegionStartCoord == NULL || pSrcRegionStartCoord == NULL ||
       pRegionSize == NULL) {
      const char *field = pDstRegionStartCoord == NULL ? "pDstRegionStartCoord"
                          : pSrcRegionStartCoord == NULL
                             ? "pSrcRegionStartCoord"
                             : "pRegionSize";
      char key[64];

      tile_map_key(key, sizeof(key), "null pointer", field);
      d3d12_log_once(entry, key,
                     "%s: queue %p, dst %p, src %p: rejected: %s is NULL, the "
                     "API requires the start coordinates and the region size, "
                     "nothing changed", entry, (void *)queue, (void *)dst,
                     (void *)src, field);
      return;
   }

   /* 1. 源与目的各按自己的块号空间展开同一个区域大小。 */
   if (!tile_map_copy_expand(dev, entry, queue, src, "src",
                             d3d12_reserved_space(src), pSrcRegionStartCoord,
                             pRegionSize, &src_tiles) ||
       !tile_map_copy_expand(dev, entry, queue, dst, "dst",
                             d3d12_reserved_space(dst), pDstRegionStartCoord,
                             pRegionSize, &dst_tiles))
      goto out;
   n = pRegionSize->NumTiles;
   if (n == 0u)
      goto out;

   /* 2. 锁内拷出源区域与整张目的表，锁外按块写目的表的副本：先读全部源，再整体
    *    写目的，源与目的重叠时等同经过临时表。 */
   src_table = d3d12_reserved_mappings(src, &src_count);
   dst_table = d3d12_reserved_mappings(dst, &dst_count);
   src_copy = malloc((size_t)n * sizeof(*src_copy));
   after = malloc((size_t)dst_count * sizeof(*after));
   checked = malloc((size_t)n * sizeof(*checked));
   if (src_copy == NULL || after == NULL || checked == NULL) {
      d3d12_log_error("%s: queue %p, dst %p: no host memory for the mapping "
                      "copy of %u tiles, nothing changed, reporting "
                      "E_OUTOFMEMORY via pfnSetErrorCb", entry, (void *)queue,
                      (void *)dst, n);
      tile_map_report(dev, entry, E_OUTOFMEMORY);
      goto out;
   }
   AcquireSRWLockShared(&dev->reserved_lock);
   for (k = 0; k < n; k++)
      src_copy[k] = src_table[src_tiles[k]];
   memcpy(after, dst_table, (size_t)dst_count * sizeof(*after));
   ReleaseSRWLockShared(&dev->reserved_lock);
   for (k = 0; k < n; k++)
      after[dst_tiles[k]] = src_copy[k];

   /* 3. 拷来的每个堆都要允许目的资源的类别（源与目的的类别可以不同，例如源是
    *    缓冲、目的是纹理）。每个堆只核一次。 */
   for (k = 0; k < n; k++) {
      struct d3d12_heap *heap = src_copy[k].heap;

      if (heap == NULL)
         continue;
      for (j = 0; j < checked_count && checked[j] != heap; j++)
         ;
      if (j < checked_count)
         continue;
      if (!tile_map_heap_category_ok(entry, queue, dst, heap))
         goto out;
      checked[checked_count++] = heap;
   }

   (void)d3d12_tile_map_apply(queue, dst, after, dst_count, Flags, entry);

out:
   free(checked);
   free(after);
   free(src_copy);
   free(dst_tiles);
   free(src_tiles);
}

/* ---- 拆堆 ---------------------------------------------------------------- */

/* 把 resource 映射表里指向 heap 的块改成 NULL，改了的块号写进 ops->tiles（ops 为
 * 空时只改不记）。回改了的块数。调用方持 reserved_lock 独占。 */
static uint32_t
tile_map_unmap_heap(struct d3d12_resource *resource, struct d3d12_heap *heap,
                    struct tile_map_ops *ops)
{
   uint32_t count = 0u;
   uint32_t changed = 0u;
   struct d3d12_reserved_mapping *table =
      d3d12_reserved_mappings(resource, &count);
   uint32_t t;

   for (t = 0; table != NULL && t < count; t++) {
      if (table[t].heap != heap)
         continue;
      table[t].heap = NULL;
      table[t].heap_tile = 0u;
      if (ops != NULL)
         ops->tiles[ops->count++] = t;
      changed++;
   }
   return changed;
}

/* 在借到的队列上把 ops 里的块按（已改成 NULL 的）映射表绑回零页，排在队列最后一个
 * 信号点之后，完成点写回队列与资源。失败而后端交回的完成点不为 0（已排出一部分）
 * 时同样写回：队列此后的同步点与信号值从它算起，销毁资源时等它。调用方持队列的
 * 提交锁与 reserved_lock 独占。回后端的返回码，*out_after 写同步点、*out_done 写
 * 完成点。 */
static HRESULT
tile_map_bind_back(struct d3d12_device *dev, struct d3d12_queue *queue,
                   struct d3d12_resource *resource, struct tile_map_ops *ops,
                   uint64_t *out_after, uint64_t *out_done)
{
   const struct d3d12_reserved_mapping *table;
   struct d3d12_sparse_bind batch;
   void *zero_memory;
   void *object;
   void *backend_queue = d3d12_queue_backend_queue(queue);
   uint64_t zero_offset;
   uint32_t count = 0u;
   uint32_t bad_tile = 0u;
   bool is_buffer = false;
   HRESULT hr;

   *out_after = d3d12_queue_last_point_locked(queue);
   *out_done = 0u;
   table = d3d12_reserved_mappings(resource, &count);
   zero_memory = d3d12_reserved_zero_page(resource, &zero_offset);
   object = d3d12_reserved_object(resource, &is_buffer);
   if (table == NULL || zero_memory == NULL || object == NULL ||
       backend_queue == NULL || dev->backend == NULL ||
       dev->backend->sparse_bind == NULL ||
       !tile_map_ops_fill(ops, resource, table, zero_memory, zero_offset,
                          &bad_tile))
      return E_FAIL;

   batch = (struct d3d12_sparse_bind){
      .buffer = is_buffer ? object : NULL,
      .image = is_buffer ? NULL : object,
      .opaque = ops->opaque,
      .opaque_count = ops->opaque_count,
      .image_binds = ops->images,
      .image_bind_count = ops->image_count,
      .what = "pfnDestroyHeapAndResource",
   };
   hr = dev->backend->sparse_bind(dev, backend_queue, *out_after, &batch,
                                  out_done);
   if (*out_done != 0u) {
      d3d12_queue_note_point_locked(queue, *out_done);
      d3d12_reserved_note_bind_locked(resource, backend_queue, *out_done);
   }
   if (FAILED(hr)) {
      d3d12_log_once("pfnDestroyHeapAndResource", "heap bind back failed",
                     "pfnDestroyHeapAndResource: reserved resource %p: binding "
                     "%u tile(s) back to the zero page on queue %p after point "
                     "%llu failed (HRESULT 0x%08lx; the part already queued "
                     "completes at point %llu, 0: nothing queued), the "
                     "resource is rebound by its mapping table at the next "
                     "queue entry instead",
                     (void *)resource, ops->count, (void *)queue,
                     (unsigned long long)*out_after, (unsigned long)hr,
                     (unsigned long long)*out_done);
   }
   return hr;
}

/* 拆堆的两种情况都在本入口放掉堆的内存：释放要用建堆时运行时交下的堆资源句柄
 * （hRTResource），而运行时的 pfnDestroyHeapAndResource 返回之后这个句柄不再有效，
 * 内存不能留到以后再放。
 *
 * 放掉内存之后页表不会继续指向它：WDK 的说明是 "All virtual addresses associated
 * with an allocation are automatically freed when the allocation is destroyed"
 * [参考: ext-src/windows-driver-docs/windows-driver-docs-pr/display/
 * per-process-gpu-virtual-address-spaces.md]。本驱动保留资源的页表更新经
 * kmod 交给 VidMm（UpdateGpuVirtualAddress 的 MAP 项按分配句柄映射），页表由 VidMm
 * 维护，这一条因此适用。它只保证页表不再指向被释放的分配，不说明之后那些块指向
 * 哪里；本驱动的 NULL 块必须指向本资源的零页，所以：
 *
 * - 能借到 3D、计算或复制队列时，在放内存之前把这些块绑回零页。绑回只排队，不在
 *   CPU 上等完成。两句原文各支持一点：此前排队、仍指向本堆的页表更新执行之前，
 *   系统让本堆保持驻留——"as long as there are queued page table updates
 *   referencing a particular tile pool, the video memory manager will keep that
 *   tile pool in the residency requirement for the application" [参考:
 *   ext-src/windows-driver-docs/windows-driver-docs-pr/display/tile-resources.md
 *   ]；分配销毁时指向它的地址随之释放（上一段引的原文）。绑回本身引用的
 *   是零页，不是本堆。由这两点推出"排队之后随即放内存，页表最终指向零页，不会
 *   指向已释放的内存"[推断：原文没有写分配销毁之后排队中的更新怎样处理]。等完成
 *   不可行：绑回排在借到的队列当前的点之后，这条队列上可能排着要等"以后由 CPU
 *   发信号的栅栏"的 GPU 等待，而内存必须在本入口放掉。
 * - 借不到队列、或绑回失败时，资源挂回待做链表，在下一个队列入口按映射表整份
 *   重绑（这些块已是 NULL，指回零页）。在重绑之前这些块的地址处于系统收回后的
 *   状态，应用按规范在拆堆后不再访问它们。
 *
 * 不需要排在设备上全部队列的当前提交点之后：应用在拆堆之前必须保证 GPU 不再使用
 * 它（D3D12 对象生存期的规则；保留资源的块映射与放置资源同一规则，
 * updatetilemappings.md 的 "same rules ... as placed resources"），只要页表在内存
 * 放掉之前不再指向它，借任意一条 3D、计算或复制队列的当前点排序即可。视频上下文组
 * 的队列不借：它的最后一个点是段号，不是后端时间线上的点。
 *
 * 锁：设备的队列链表锁（共享）→ 借到的队列的提交锁 → 设备的 reserved_lock → 堆的
 * tile_lock，与提交入口"提交锁 → reserved_lock"同序。改表与绑回都在 reserved_lock
 * 内：销毁保留资源在同一把锁内拆稀疏对象、摘反向记录，所以这里取到的资源在绑回
 * 期间稀疏对象一直在。绑回只排队，锁内不等待。 */
void
d3d12_tile_map_heap_destroy(struct d3d12_device *dev, struct d3d12_heap *heap)
{
   static const char entry[] = "pfnDestroyHeapAndResource";
   struct d3d12_queue *queue;
   struct d3d12_heap_tile_ref *refs;
   struct d3d12_heap_tile_ref *ref;
   void *backend_queue = NULL;
   uint64_t tiles = 0u;
   uint64_t first_after = 0u;
   uint64_t last_done = 0u;
   unsigned resources = 0u;
   unsigned bound = 0u;
   unsigned deferred = 0u;
   unsigned skipped = 0u;

   if (dev == NULL || heap == NULL)
      return;

   queue = d3d12_queue_borrow_any(dev);
   if (queue != NULL) {
      /* 先执行待做的整份绑定，与块映射入口同一次序：之后的绑回排在它们之后。
       * 失败时原因已由它写出，这里照样绑回本堆的块。 */
      (void)d3d12_queue_run_reserved_pending_locked(queue, entry);
      backend_queue = d3d12_queue_backend_queue(queue);
      first_after = d3d12_queue_last_point_locked(queue);
   }

   AcquireSRWLockExclusive(&dev->reserved_lock);
   refs = d3d12_heap_tile_refs_take(heap, &tiles);
   for (ref = refs; ref != NULL; ref = ref->next) {
      uint32_t count = 0u;
      struct tile_map_ops ops;
      bool have_ops;

      resources++;
      (void)d3d12_reserved_mappings(ref->resource, &count);
      have_ops = queue != NULL && tile_map_ops_alloc(&ops, count);
      if (tile_map_unmap_heap(ref->resource, heap, have_ops ? &ops : NULL) ==
          0u) {
         if (have_ops)
            tile_map_ops_free(&ops);
         continue;
      }
      /* 这些块成了 NULL：驻留表待写。借到队列并绑回时由那条队列在绑回之后写；
       * 挂回待做链表时记空，由执行整份重绑的那条队列在重绑之后写。 */
      if (have_ops) {
         uint64_t after = 0u;
         uint64_t done = 0u;
         HRESULT hr = tile_map_bind_back(dev, queue, ref->resource, &ops,
                                         &after, &done);

         tile_map_ops_free(&ops);
         if (SUCCEEDED(hr)) {
            d3d12_reserved_residency_mark_locked(ref->resource, backend_queue);
            if (done > last_done)
               last_done = done;
            bound++;
            continue;
         }
      }
      /* 借不到队列、没有内存记绑定或绑回失败：挂上待做链表，下一个队列入口按
       * 映射表整份重绑。内存照样在本入口放（见函数前的说明）。 */
      d3d12_reserved_residency_mark_locked(ref->resource, NULL);
      if (d3d12_reserved_rebind_later_locked(ref->resource))
         deferred++;
      else
         skipped++;
   }
   ReleaseSRWLockExclusive(&dev->reserved_lock);

   /* 借到的队列上、绑回之后写驻留表（仍持它的提交锁）。失败时表保持待写，原因
    * 已写出；拆堆入口不经 pfnSetErrorCb 报告，下一个队列入口再写。 */
   if (queue != NULL && bound != 0u)
      (void)d3d12_reserved_residency_flush(dev, queue, entry);

   /* 绑回只排队、不等完成（函数前的说明），随即还队列、放内存。 */
   if (queue != NULL)
      d3d12_queue_return_borrowed(queue);
   while (refs != NULL) {
      ref = refs->next;
      free(refs);
      refs = ref;
   }

   /* 只有每个改了块的资源都在借到的队列上绑回时才写"rebound"一行。有资源没有
    * 绑回（绑回失败或借不到队列）时写另一行：绑回数、挂上待做链表数与跳过数
    * （正在销毁的资源不挂链表，它随后拆稀疏对象，段里的映射随之放掉）。 */
   if (queue != NULL && deferred == 0u && skipped == 0u) {
      d3d12_log_once(entry, "heap destroyed while mapped: rebound",
                     "%s: heap %p destroyed while %llu tile(s) of %u reserved "
                     "resource(s) still map to it (the application must remove "
                     "those mappings before destroying the heap); rebound on "
                     "queue %p: the tiles of %u resource(s) are bound to their "
                     "zero pages after point %llu, done at point %llu, then the "
                     "heap memory is released", entry, (void *)heap,
                     (unsigned long long)tiles, resources, (void *)queue, bound,
                     (unsigned long long)first_after,
                     (unsigned long long)last_done);
      return;
   }
   d3d12_log_once(entry,
                  queue != NULL ? "heap destroyed while mapped: bind failed"
                                : "heap destroyed while mapped: deferred",
                  "%s: heap %p destroyed while %llu tile(s) of %u reserved "
                  "resource(s) still map to it (the application must remove "
                  "those mappings before destroying the heap); %s, rebinding "
                  "%u resource(s) by their mapping tables at the next queue "
                  "entry; %u resource(s) bound back on the borrowed queue, %u "
                  "resource(s) skipped because they are being destroyed; the "
                  "heap memory is released now, its GPU virtual addresses are "
                  "reclaimed by the system",
                  entry, (void *)heap, (unsigned long long)tiles, resources,
                  queue != NULL ? "binding the tiles back on the borrowed queue "
                                  "failed"
                                : "no 3D, compute or copy queue",
                  deferred, bound, skipped);
}
