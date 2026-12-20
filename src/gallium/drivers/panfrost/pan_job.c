/*
 * Copyright (C) 2019-2020 Collabora, Ltd.
 * Copyright (C) 2019 Alyssa Rosenzweig
 * Copyright (C) 2014-2017 Broadcom
 * SPDX-License-Identifier: MIT
 */

#include <assert.h>

#include "util/format/u_format.h"
#include "util/hash_table.h"
#include "util/ralloc.h"
#include "util/rounding.h"
#include "util/u_atomic.h"
#include "util/u_framebuffer.h"
#include "util/u_pack_color.h"
#include "util/perf/cpu_trace.h"
#include "pan_batch_mem.h"
#include "pan_bo.h"
#include "pan_context.h"
#include "pan_fb_size.h"
#include "pan_gpu_va_only.h"
#include "pan_resource_access.h"
#include "pan_util.h"
#include "pan_viewport_array.h"

#define foreach_batch(ctx, idx)                                                \
   BITSET_FOREACH_SET(idx, ctx->batches.active, PAN_MAX_BATCHES)

static unsigned
panfrost_batch_idx(struct panfrost_batch *batch)
{
   return batch - batch->ctx->batches.slots;
}

static bool
panfrost_any_batch_other_than(struct panfrost_context *ctx, unsigned index)
{
   unsigned i;
   foreach_batch(ctx, i) {
      if (i != index)
         return true;
   }

   return false;
}

/* Adds the BO backing surface to a batch if the surface is non-null */

static void
panfrost_batch_add_surface(struct panfrost_batch *batch,
                           struct pipe_surface *surf)
{
   if (surf->texture) {
      struct panfrost_resource *rsrc = pan_resource(surf->texture);
      pan_legalize_format(batch->ctx, rsrc, surf->format, true, false);
      panfrost_batch_write_rsrc(batch, rsrc, MESA_SHADER_FRAGMENT);
   }
}

/* 帧缓冲的层数，不夹上限：绑定的颜色与深度/模板视图各自覆盖的层数取最小值，
 * 没有附件时为 1 层。批次的层数由它夹到 PAN_MAX_LAYERS 得到；panfrost_clear 用
 * 未夹的值判断整帧清除要不要分段。 */
unsigned
panfrost_fb_layer_count(const struct pipe_framebuffer_state *fb)
{
   unsigned layer_count = pan_batch_layer_count_begin();

   for (unsigned i = 0; i < fb->nr_cbufs; i++) {
      if (fb->cbufs[i].texture)
         layer_count = pan_batch_layer_count_add(
            layer_count, fb->cbufs[i].first_layer, fb->cbufs[i].last_layer);
   }
   if (fb->zsbuf.texture)
      layer_count = pan_batch_layer_count_add(
         layer_count, fb->zsbuf.first_layer, fb->zsbuf.last_layer);

   return pan_batch_layer_count_result(layer_count);
}

static int
panfrost_batch_init(struct panfrost_context *ctx,
                    const struct pipe_framebuffer_state *key,
                    struct panfrost_batch *batch)
{
   struct pipe_screen *pscreen = ctx->base.screen;
   struct panfrost_screen *screen = pan_screen(pscreen);
   struct panfrost_device *dev = &screen->dev;
   struct pan_batch_timing *tm = &dev->timing;
   const uint64_t timing_init = pan_batch_timing_begin();

   batch->ctx = ctx;

   batch->seqnum = ++ctx->batches.seqnum;

   batch->bos = UTIL_DYNARRAY_INIT;

   batch->minx = batch->miny = ~0;
   batch->maxx = batch->maxy = 0;

   util_copy_framebuffer_state(&batch->key, key);

   /* 分类计时：前端在两次绑定之间的工作与着色器 CSO 建立的读数转入本批，
    * 设备上随即清零，下一次建批取新的。计时开关关闭时这几行不读时钟。 */
   if (timing_init) {
      batch->timing.ns[PAN_BATCH_TIMING_FRONT] =
         tm->ns[PAN_BATCH_TIMING_FRONT];
      batch->timing.ns[PAN_BATCH_TIMING_SETFB] =
         tm->ns[PAN_BATCH_TIMING_SETFB];
      batch->timing.cso_ns = tm->cso_ns;
      batch->timing.cso_vs_new = tm->cso_vs_new;
      batch->timing.cso_fs_new = tm->cso_fs_new;
      tm->ns[PAN_BATCH_TIMING_FRONT] = 0;
      tm->ns[PAN_BATCH_TIMING_SETFB] = 0;
      tm->cso_ns = 0;
      tm->cso_vs_new = 0;
      tm->cso_fs_new = 0;
      tm->in_batch = true;
   }

   /* 本批的尺寸：前端交来的宽高，宽或高为 0 时取 1（描述符字段的下限）。描述符、
    * 绘制范围与片元作业的上下界都读这个尺寸，见 pan_fb_size.h。 */
   batch->fb_size = pan_fb_batch_size(key->width, key->height);

   /* 分层渲染：帧缓冲层数取绑定的最小值。颜色与深度/模板视图各自覆盖
    * [first_layer, last_layer]，取其中最小的层数；没有附件时为 1 层。层数为 1 时
    * 命令流逐条不变，大于 1 时每个层一个帧缓冲描述符、逐层发片元任务。
    *
    * 上限 256 层：帧缓冲描述符的层号字段与 tiler 描述符的 Layer count 都是 8 位，
    * 超过时只绑前 256 层（pan_viewport_array.h 的 pan_layer_count_cap）。原因由
    * pan_cmdstream.c 的 emit_fbd 每进程写一行。 */
   batch->layer_count =
      pan_layer_count_cap(panfrost_fb_layer_count(&batch->key));

   /* Preallocate the main pool, since every batch has at least one job
    * structure so it will be used */
   const uint64_t timing_pool = pan_batch_timing_begin();
   if (panfrost_pool_init(&batch->pool, NULL, dev, 0, 65536, "Batch pool",
                          true, true))
      goto fail;

   /* Don't preallocate the invisible pool, since not every batch will use
    * the pre-allocation, particularly if the varyings are larger than the
    * preallocation and a reallocation is needed after anyway. */
   if (panfrost_pool_init(&batch->invisible_pool, NULL, dev,
                          PAN_BO_INVISIBLE, 65536, "Varyings", false, true))
      goto fail;
   pan_batch_timing_add(&batch->timing.ns[PAN_BATCH_TIMING_POOL], timing_pool);

   for (unsigned i = 0; i < batch->key.nr_cbufs; ++i)
      panfrost_batch_add_surface(batch, &batch->key.cbufs[i]);

   panfrost_batch_add_surface(batch, &batch->key.zsbuf);

   const uint64_t timing_csf_init = pan_batch_timing_begin();
   const int ret = screen->vtbl.init_batch(batch);
   pan_batch_timing_add(&batch->timing.ns[PAN_BATCH_TIMING_CSF_INIT],
                        timing_csf_init);

   if (timing_init) {
      const uint64_t total = (uint64_t)os_time_get_nano() - timing_init;
      const uint64_t sub = batch->timing.ns[PAN_BATCH_TIMING_POOL] +
                           batch->timing.ns[PAN_BATCH_TIMING_CSF_INIT];

      batch->timing.ns[PAN_BATCH_TIMING_INIT] = total > sub ? total - sub : 0;
      tm->in_batch = false;
   }

   return ret;

fail:
   /* 建批失败：设备上的"正在建批"标记要清掉，否则后面的缓冲对象会记到这块
    * 无法创建的批上 */
   tm->in_batch = false;
   return -1;
}

static void
panfrost_batch_cleanup(struct panfrost_context *ctx,
                       struct panfrost_batch *batch)
{
   struct panfrost_screen *screen = pan_screen(ctx->base.screen);
   struct panfrost_device *dev = pan_device(ctx->base.screen);

   assert(batch->seqnum);

   if (ctx->batch == batch)
      ctx->batch = NULL;

   screen->vtbl.cleanup_batch(batch);

   unsigned batch_idx = panfrost_batch_idx(batch);

   pan_bo_access *flags = util_dynarray_begin(&batch->bos);
   unsigned end_bo = util_dynarray_num_elements(&batch->bos, pan_bo_access);

   for (int i = 0; i < end_bo; ++i) {
      if (!flags[i])
         continue;

#ifdef _WIN32
      struct panfrost_bo *bo = pan_lookup_bo_by_slot(dev, i);
#else
      struct panfrost_bo *bo = pan_lookup_bo(dev, i);
#endif
      panfrost_bo_unreference(bo);
   }

   /* There is no more writer for anything we wrote */
   hash_table_foreach(ctx->writers, ent) {
      if (ent->data == batch)
         _mesa_hash_table_remove(ctx->writers, ent);
   }

   panfrost_pool_cleanup(&batch->pool);
   panfrost_pool_cleanup(&batch->invisible_pool);

   util_unreference_framebuffer_state(&batch->key);

   util_dynarray_fini(&batch->bos);

   memset(batch, 0, sizeof(*batch));
   BITSET_CLEAR(ctx->batches.active, batch_idx);
}

static void panfrost_batch_submit(struct panfrost_context *ctx,
                                  struct panfrost_batch *batch);

static struct panfrost_batch *
panfrost_get_batch(struct panfrost_context *ctx,
                   const struct pipe_framebuffer_state *key)
{
   struct panfrost_batch *batch = NULL;
   const uint64_t timing_lookup = pan_batch_timing_begin();

   for (unsigned i = 0; i < PAN_MAX_BATCHES; i++) {
      if (ctx->batches.slots[i].seqnum &&
          util_framebuffer_state_equal(&ctx->batches.slots[i].key, key)) {
         /* We found a match, increase the seqnum for the LRU
          * eviction logic.
          */
         ctx->batches.slots[i].seqnum = ++ctx->batches.seqnum;
         return &ctx->batches.slots[i];
      }

      if (!batch || batch->seqnum > ctx->batches.slots[i].seqnum)
         batch = &ctx->batches.slots[i];
   }

   assert(batch);

   /* 取批的耗时：查表与选槽，不含下面被挤出去那一批的提交（那一批自己记）。
    * 命中已有批次时上面已经返回，不记。 */
   const uint64_t timing_lookup_end = timing_lookup ?
      (uint64_t)os_time_get_nano() : 0;

   /* The selected slot is used, we need to flush the batch */
   if (batch->seqnum) {
      perf_debug(ctx, "Flushing batch due to seqnum overflow");
      panfrost_batch_submit(ctx, batch);
   }

   if (panfrost_batch_init(ctx, key, batch)) {
      /* 写出对象与取值。批无法创建时这次绘制/派发没有进入任何
       * 批次，随后的等待会拿上一次的点去等（已到点）——不写这一行，日志里就
       * 只剩"输出没写入" */
      mesa_loge("panfrost_batch_init failed (group %u, context point %llu, "
                "is_init %d)", ctx->csf.group_handle,
                (unsigned long long)ctx->point, (int)ctx->csf.is_init);
      /* 这次绘制或派发丢了：按提交失败记进上下文，随后的等待报错而不是拿上一次
       * 的点当场成功（同 pan_csf.c 各分配失败处的口径） */
      panfrost_context_note_failed_submit(ctx, "batch init");
      panfrost_batch_cleanup(ctx, batch);
      /* prevent this batch from being reused without initializing */
      batch->seqnum = 0;
      return NULL;
   }

   batch->timing.ns[PAN_BATCH_TIMING_LOOKUP] =
      timing_lookup_end - timing_lookup;

   unsigned batch_idx = panfrost_batch_idx(batch);
   BITSET_SET(ctx->batches.active, batch_idx);

   return batch;
}

/* Get the job corresponding to the FBO we're currently rendering into */

struct panfrost_batch *
panfrost_get_batch_for_fbo(struct panfrost_context *ctx)
{
   /* If we already began rendering, use that */

   if (ctx->batch) {
      assert(util_framebuffer_state_equal(&ctx->batch->key,
                                          &ctx->pipe_framebuffer));
      return ctx->batch;
   }

   /* If not, look up the job */
   struct panfrost_batch *batch =
      panfrost_get_batch(ctx, &ctx->pipe_framebuffer);
   if (!batch)
      return NULL;

   /* Set this job as the current FBO job. Will be reset when updating the
    * FB state and when submitting or releasing a job.
    */
   ctx->batch = batch;
   panfrost_dirty_state_all(ctx);
   return batch;
}

struct panfrost_batch *
panfrost_get_fresh_batch_for_fbo(struct panfrost_context *ctx,
                                 const char *reason)
{
   struct panfrost_batch *batch;

   batch = panfrost_get_batch(ctx, &ctx->pipe_framebuffer);
   panfrost_dirty_state_all(ctx);

   /* 建批失败（设备已移除时无法创建批池的 BO）返回 NULL，调用方
    * 按失败处理；下面读 draw_count 会解引用空指针 */
   if (!batch)
      return NULL;

   /* We only need to submit and get a fresh batch if there is no
    * draw/clear queued. Otherwise we may reuse the batch. */

   if (batch->draw_count + batch->compute_count > 0) {
      perf_debug(ctx, "Flushing the current FBO due to: %s", reason);
      panfrost_batch_submit(ctx, batch);
      batch = panfrost_get_batch(ctx, &ctx->pipe_framebuffer);
   }

   ctx->batch = batch;
   return batch;
}

static bool panfrost_batch_uses_resource(struct panfrost_batch *batch,
                                         struct panfrost_resource *rsrc);

/* 按同一份分配上的另一个资源对象交出写批时写一行（第一次写全对象与原因，之后按 2
 * 的幂计数）。视频格式资源的平面别名共用一块 BO，这一行是"映射一个别名交出了别的
 * 别名上的写批"在日志里的判据 */
static void
panfrost_batch_alias_writer_note(struct panfrost_resource *rsrc,
                                 struct panfrost_resource *writer,
                                 const char *reason)
{
   static uint32_t alias_writers;

   const uint32_t n = p_atomic_inc_return(&alias_writers);

   if (n == 1)
      mesa_loge("panfrost: flushing the writer of another resource object on the "
                "same allocation (mapped rsc=%p %s, writer rsc=%p %s, alloc=0x%x, "
                "reason=%s); its writes are submitted before the caller goes on",
                (void *)rsrc, util_format_short_name(rsrc->base.format),
                (void *)writer, util_format_short_name(writer->base.format),
                (unsigned)panfrost_bo_handle(rsrc->bo), reason);
   else if (util_is_power_of_two_nonzero(n))
      mesa_loge("panfrost: flushed the writer of another resource object on the "
                "same allocation, %u times (same reason, only counted)", n);
}

/* 写这份分配（而不只是这个资源对象）的批：先按资源对象查（快路），没有再扫写者表里
 * 共用同一块 BO 的资源对象（视频格式资源的平面别名，判定见 pan_resource_access.h
 * 的 pan_writer_is_same_alloc）。*out_writer 给出命中项的资源对象，调用方据此判是
 * 不是按别名命中。 */
static struct panfrost_batch *
panfrost_batch_writing_rsrc(struct panfrost_context *ctx,
                            struct panfrost_resource *rsrc,
                            struct panfrost_resource **out_writer)
{
   struct hash_entry *entry = _mesa_hash_table_search(ctx->writers, rsrc);

   if (entry) {
      if (out_writer)
         *out_writer = rsrc;
      return entry->data;
   }

   /* 只有导入或导出过的 BO 才可能与别的资源对象共用（一份分配按平面导入时按分配
    * 句柄去重，pan_bo.c 的 panfrost_bo_attach_imported 置 PAN_BO_SHARED）。驱动自己
    * 建的 BO 没有别名，不扫表：这条查询在每次读写资源上都要走一遍 */
   if (rsrc->bo == NULL || !(rsrc->bo->flags & PAN_BO_SHARED)) {
      if (out_writer)
         *out_writer = NULL;
      return NULL;
   }

   hash_table_foreach(ctx->writers, ent) {
      struct panfrost_resource *writer = (struct panfrost_resource *)ent->key;

      if (pan_writer_is_same_alloc(writer, rsrc, writer->bo, rsrc->bo)) {
         if (out_writer)
            *out_writer = writer;
         return ent->data;
      }
   }

   if (out_writer)
      *out_writer = NULL;
   return NULL;
}

static void
panfrost_batch_update_access(struct panfrost_batch *batch,
                             struct panfrost_resource *rsrc, bool writes)
{
   struct panfrost_context *ctx = batch->ctx;
   uint32_t batch_idx = panfrost_batch_idx(batch);

   if (writes) {
      _mesa_hash_table_insert(ctx->writers, rsrc, batch);
   }

   /* The rest of this routine is just about flushing other batches. If there
    * aren't any, we can skip a lot of work.
    */
   if (!panfrost_any_batch_other_than(ctx, batch_idx))
      return;

   struct panfrost_batch *writer = panfrost_batch_writing_rsrc(ctx, rsrc, NULL);

   /* Both reads and writes flush the existing writer */
   if (writer != NULL && writer != batch)
      panfrost_batch_submit(ctx, writer);

   /* Writes (only) flush readers too */
   if (writes) {
      unsigned i;
      foreach_batch(ctx, i) {
         /* Skip the entry if this our batch. */
         if (i == batch_idx)
            continue;

         struct panfrost_batch *other_batch = &ctx->batches.slots[i];

         /* Submit if it's a user */
         if (panfrost_batch_uses_resource(other_batch, rsrc))
            panfrost_batch_submit(ctx, other_batch);
      }
   }
}

static pan_bo_access *
panfrost_batch_get_bo_access(struct panfrost_batch *batch, unsigned handle)
{
   unsigned size = util_dynarray_num_elements(&batch->bos, pan_bo_access);

   if (handle >= size) {
      unsigned grow = handle + 1 - size;

      memset(util_dynarray_grow(&batch->bos, pan_bo_access, grow), 0,
             grow * sizeof(pan_bo_access));
   }

   return util_dynarray_element(&batch->bos, pan_bo_access, handle);
}

static bool
panfrost_batch_uses_resource(struct panfrost_batch *batch,
                             struct panfrost_resource *rsrc)
{
   /* 只有 GPU 地址的资源（平铺资源）没有 BO，批次表里查不到它，按"可能用到"
    * 处理，见 pan_gpu_va_only.h */
   if (!rsrc->bo)
      return pan_batch_may_use_rsrc(false, false);

   /* A resource is used iff its current BO is used */
#ifdef _WIN32
   uint32_t handle = rsrc->bo->slot; /* batch->bos 按 BO 的槽号索引 */
#else
   uint32_t handle = panfrost_bo_handle(rsrc->bo);
#endif
   unsigned size = util_dynarray_num_elements(&batch->bos, pan_bo_access);

   /* If out of bounds, certainly not used */
   if (handle >= size)
      return false;

   /* Otherwise check if nonzero access */
   return !!(*util_dynarray_element(&batch->bos, pan_bo_access, handle));
}

static void
panfrost_batch_add_bo_old(struct panfrost_batch *batch, struct panfrost_bo *bo,
                          uint32_t flags)
{
   if (!bo)
      return;

#ifdef _WIN32
   pan_bo_access *entry = panfrost_batch_get_bo_access(batch, bo->slot);
#else
   pan_bo_access *entry =
      panfrost_batch_get_bo_access(batch, panfrost_bo_handle(bo));
#endif
   pan_bo_access old_flags = *entry;

   if (!old_flags) {
      batch->num_bos++;
      panfrost_bo_reference(bo);
   }

   if (old_flags == flags)
      return;

   flags |= old_flags;
   *entry = flags;
}

static uint32_t
panfrost_access_for_stage(mesa_shader_stage stage)
{
   return (stage == MESA_SHADER_FRAGMENT) ? PAN_BO_ACCESS_FRAGMENT
                                          : PAN_BO_ACCESS_VERTEX_TILER;
}

void
panfrost_batch_add_bo(struct panfrost_batch *batch, struct panfrost_bo *bo,
                      mesa_shader_stage stage)
{
   panfrost_batch_add_bo_old(
      batch, bo, PAN_BO_ACCESS_READ | panfrost_access_for_stage(stage));
}

void
panfrost_batch_write_bo(struct panfrost_batch *batch, struct panfrost_bo *bo,
                        mesa_shader_stage stage)
{
   panfrost_batch_add_bo_old(
      batch, bo, PAN_BO_ACCESS_WRITE | panfrost_access_for_stage(stage));
}

void
panfrost_batch_read_rsrc(struct panfrost_batch *batch,
                         struct panfrost_resource *rsrc,
                         mesa_shader_stage stage)
{
   uint32_t access = PAN_BO_ACCESS_READ | panfrost_access_for_stage(stage);

   pan_resource_update_access(batch->ctx, rsrc, false);

   panfrost_batch_add_bo_old(batch, rsrc->bo, access);

   if (rsrc->separate_stencil)
      panfrost_batch_add_bo_old(batch, rsrc->separate_stencil->bo, access);
   if (rsrc->shadow_image)
      panfrost_batch_add_bo_old(batch, rsrc->shadow_image->bo, access);

   panfrost_batch_update_access(batch, rsrc, false);
}

void
panfrost_batch_write_rsrc(struct panfrost_batch *batch,
                          struct panfrost_resource *rsrc,
                          mesa_shader_stage stage)
{
   uint32_t access = PAN_BO_ACCESS_WRITE | panfrost_access_for_stage(stage);

   pan_resource_update_access(batch->ctx, rsrc, true);

   panfrost_batch_add_bo_old(batch, rsrc->bo, access);

   if (rsrc->separate_stencil)
      panfrost_batch_add_bo_old(batch, rsrc->separate_stencil->bo, access);
   if (rsrc->shadow_image)
      panfrost_batch_add_bo_old(batch, rsrc->shadow_image->bo, access);

   panfrost_batch_update_access(batch, rsrc, true);
}

struct panfrost_bo *
panfrost_batch_create_bo(struct panfrost_batch *batch, size_t size,
                         uint32_t create_flags, mesa_shader_stage stage,
                         const char *label)
{
   struct panfrost_bo *bo;

   bo = panfrost_bo_create(pan_device(batch->ctx->base.screen), size,
                           create_flags, label);
   if (bo) {
      panfrost_batch_add_bo(batch, bo, stage);

      /* panfrost_batch_add_bo() has retained a reference and
       * panfrost_bo_create() initialize the refcnt to 1, so let's
       * unreference the BO here so it gets released when the batch is
       * destroyed (unless it's retained by someone else in the meantime).
       */
      panfrost_bo_unreference(bo);
   }
   return bo;
}

/* 按 pan_batch_mem.h 的处置取批次上的一块临时内存（线程栈或工作组共享内存）。slot
 * 指向批次上记这一块的字段，label 是块的名字（BO 标签与日志共用）。
 *
 * bo_flags 是建块的 BO 标志：两种块都带 PAN_BO_INVISIBLE，大线程栈块另带
 * PAN_BO_BOUNDED_REUSE。
 *
 * 沿用时原样返回已有块。新建与换块时按 size 建一块：panfrost_batch_create_bo 把它
 * 登记进批次的 BO 表，fragment 为真时再按片元阶段登记一次（线程栈片元作业也用），
 * 然后记进 slot。换下的旧块仍在批次的 BO 表里、随批次释放，先派发的作业的描述符仍指向
 * 它；*replaced_bytes 返回旧块的字节数（没有换块时为 0），换块的日志由调用方写。
 *
 * BO 无法创建时 slot 不变、返回 NULL，原因写对象（批次序号、哪一块）、字段与取值
 *（字节数），头 16 次与之后每 64 次。 */
static struct panfrost_bo *
panfrost_batch_get_temp_mem(struct panfrost_batch *batch,
                            struct panfrost_bo **slot, unsigned size,
                            uint32_t bo_flags, bool fragment,
                            const char *label, size_t *replaced_bytes)
{
   const size_t have = *slot ? panfrost_bo_size(*slot) : 0;

   *replaced_bytes = 0;

   switch (pan_batch_mem_decide(have, size)) {
   case PAN_BATCH_MEM_REUSE:
      return *slot;
   case PAN_BATCH_MEM_REPLACE:
      *replaced_bytes = have;
      break;
   case PAN_BATCH_MEM_CREATE:
      break;
   }

   struct panfrost_bo *bo = panfrost_batch_create_bo(
      batch, size, bo_flags, MESA_SHADER_VERTEX, label);

   if (!bo) {
      static unsigned fail_cnt;
      const unsigned nfail = p_atomic_inc_return(&fail_cnt);

      if (nfail <= 16 || (nfail % 64) == 0) {
         mesa_loge("panfrost: batch #%llu: %s block NOT allocated: %u bytes"
                   " requested, existing block %zu bytes (failure %u)",
                   (unsigned long long)batch->seqnum, label, size, have, nfail);
      }
      return NULL;
   }

   if (fragment)
      panfrost_batch_add_bo(batch, bo, MESA_SHADER_FRAGMENT);

   *slot = bo;
   return bo;
}

/* 线程栈块：按这一步的请求与批次已累计的 stack_size 中大的一个换算整块
 *（pan_batch_mem.h 的 pan_batch_stack_request）。派发时就取块的作业（预编译内核的
 * emit_tls、计算派发的 panfrost_emit_shared_memory）可能先于批提交、按较小的请求
 * 取块，批提交（get_tls_info）再按 stack_size 取同一块；第一次建块时 stack_size 已含
 * 本批派发前计入的线程栈，块就按它建。已有块仍小于这一步的需求（建块之后同批又计入了
 * 更大的线程栈）时另建一块换上。
 *
 * Windows 上不小于 PAN_BATCH_STACK_LARGE_BYTES 的块带 PAN_BO_BOUNDED_REUSE 建：
 * 提交积压时在途的每一批各占一块，BO 缓存里忙的同类块达到上限就等最早的一块
 * 空闲再复用，不再每批新建（规则与两个开关见 pan_bo.h 的"有上限的复用"）。等待
 * 发生在本函数里，即取块的那个线程上；最长 PAN_BO_CACHE_BOUNDED_WAIT_MS，之后照旧
 * 新建。别的后端新建一块的代价小，不带这个标志，行为与上游相同。
 *
 * 建块与换块各写一行信息级日志，限次各不同。建块那一行写这一步的每线程请求、批次的
 * stack_size 与整块字节数，开发板上据它核对细分各域的块大小（三角形域 152 MiB、四边形
 * 域 304 MiB，见 rk3588gpu-win/docs/d3d11/tessellation/dispatch-chain/design.md）：每线程不小于 4 KiB
 * 的块每建一块写一行，更小的块头 16 次、之后每 256 次。细分各域的块都在前一类里（三角
 * 形域按 4096 计入），开发板的判据因此不会被同一进程里前面的普通绘制挡住——那些绘制每
 * 线程只有几个字节到几百字节，很容易把头 16 次占满；后一类一进程约等于一批一行，仍限次
 * 以免日志被重复行占满。换块那一行写旧块与新块，头 16 次、之后每 256 次。 */
struct panfrost_bo *
panfrost_batch_get_scratchpad(struct panfrost_batch *batch,
                              unsigned size_per_thread,
                              unsigned thread_tls_alloc, unsigned core_id_range)
{
   const unsigned per_thread =
      pan_batch_stack_request(size_per_thread, batch->stack_size);
   const unsigned size =
      pan_get_total_stack_size(per_thread, thread_tls_alloc, core_id_range);
   const bool created = batch->scratchpad == NULL;
   size_t replaced = 0;
   uint32_t bo_flags = PAN_BO_INVISIBLE;

#ifdef _WIN32
   if (pan_batch_stack_block_is_large(size))
      bo_flags |= PAN_BO_BOUNDED_REUSE;
#endif

   struct panfrost_bo *bo = panfrost_batch_get_temp_mem(
      batch, &batch->scratchpad, size, bo_flags, true, "Thread local storage",
      &replaced);

   if (bo && created) {
      static unsigned new_cnt;
      const unsigned nnew = p_atomic_inc_return(&new_cnt);

      /* 每线程不小于 4 KiB 的块（细分各域的块都在这一档）每建一块写一行；其余按头
       * 16 次与之后每 256 次 */
      if (per_thread >= (4u << 10) || nnew <= 16 || (nnew % 256) == 0) {
         mesa_logi("panfrost: batch #%llu: thread local storage block created:"
                   " %u bytes per thread requested, batch stack %u bytes per"
                   " thread, %u bytes in all (0x%x); #%u of this kind",
                   (unsigned long long)batch->seqnum, size_per_thread,
                   batch->stack_size, size, size, nnew);
      }
   }

   if (bo && replaced) {
      static unsigned rep_cnt;
      const unsigned nrep = p_atomic_inc_return(&rep_cnt);

      if (nrep <= 16 || (nrep % 256) == 0) {
         mesa_logi("panfrost: batch #%llu: thread local storage block replaced:"
                   " the existing %zu-byte block is smaller than the %u bytes"
                   " this step needs (%u bytes per thread requested, batch"
                   " stack %u bytes per thread); jobs already dispatched keep"
                   " the old block (#%u of this kind)",
                   (unsigned long long)batch->seqnum, replaced, size,
                   size_per_thread, batch->stack_size, nrep);
      }
   }

   return bo;
}

/* 工作组共享内存块：size 是这一次派发要的整块（调用方按工作组数换算），批次上不累计。
 * 同批后一次派发的工作组更多、要的块更大时另建一块换上。 */
struct panfrost_bo *
panfrost_batch_get_shared_memory(struct panfrost_batch *batch, unsigned size,
                                 unsigned workgroup_count)
{
   size_t replaced = 0;

   struct panfrost_bo *bo =
      panfrost_batch_get_temp_mem(batch, &batch->shared_memory, size,
                                  PAN_BO_INVISIBLE, false,
                                  "Workgroup shared memory", &replaced);

   if (bo && replaced) {
      static unsigned rep_cnt;
      const unsigned nrep = p_atomic_inc_return(&rep_cnt);

      if (nrep <= 16 || (nrep % 256) == 0) {
         mesa_logi("panfrost: batch #%llu: workgroup shared memory block"
                   " replaced: the existing %zu-byte block is smaller than the"
                   " %u bytes this dispatch needs; jobs already dispatched keep"
                   " the old block (#%u of this kind)",
                   (unsigned long long)batch->seqnum, replaced, size, nrep);
      }
   }

   return bo;
}

static void
panfrost_batch_to_fb_info(const struct panfrost_batch *batch,
                          struct pan_fb_info *fb, struct pan_image_view *rts,
                          struct pan_image_view *zs, struct pan_image_view *s,
                          bool reserve)
{
   struct panfrost_device *dev = pan_device(batch->ctx->base.screen);
   struct panfrost_screen *screen = pan_screen(batch->ctx->base.screen);

   memset(fb, 0, sizeof(*fb));
   memset(rts, 0, sizeof(*rts) * 8);
   memset(zs, 0, sizeof(*zs));
   memset(s, 0, sizeof(*s));

   /* 宽高取 batch->fb_size（至少为 1，pan_fb_size.h）。两个描述符的宽高字段下限是 1，
    * 上界取尺寸减 1，按 0 算会得到 0xffffffff。 */
   fb->tile_buf_budget = dev->optimal_tib_size;
   fb->z_tile_buf_budget = dev->optimal_z_tib_size;
   fb->width = batch->fb_size.width;
   fb->height = batch->fb_size.height;
   fb->frame_bounding_box.maxx = batch->fb_size.width - 1;
   fb->frame_bounding_box.maxy = batch->fb_size.height - 1;
   fb->draw_extent.minx = batch->minx;
   fb->draw_extent.miny = batch->miny;
   fb->draw_extent.maxx = batch->maxx - 1;
   fb->draw_extent.maxy = batch->maxy - 1;
   fb->nr_samples = util_framebuffer_get_num_samples(&batch->key);
   /* 本批的强制采样数（D3D11_1 的 ForcedSampleCount，
    * panfrost_compatible_batch_state 记的）；0 = 按目标采样数。线平滑也要把
    * 光栅化采样数设为 16，两者同时出现时以强制采样数为准（应用显式要的值
    * 优先于 GL 的线平滑近似），记一行说明。 */
   fb->force_samples = batch->force_samples;
   /* 前端对 ForcedSampleCount=1 仍然送 1。1 配单采样帧缓冲时只有一个采样，
    * 与 0 等价，描述符里按 0 填，dwm 送 1 时命令流不变；1 配多重采样帧缓冲
    * 时保留 1（按单采样图样定候选像素）。无附件帧缓冲的采样数由前端取强制
    * 采样数（0 与 1 都按 1），所以只绑可读写资源时 1 同样归 0。归一放在
    * 线平滑之前：1 相当于不强制，线平滑仍要把光栅化采样数设为 16。 */
   if (fb->force_samples == 1 && fb->nr_samples <= 1)
      fb->force_samples = 0;
   if (batch->line_smoothing == U_TRISTATE_YES) {
      if (!fb->force_samples) {
         fb->force_samples = 16;
      } else {
         static unsigned log_cnt;
         if (++log_cnt <= 1) {
            mesa_logw("panfrost: line smoothing ignored for this batch, "
                      "ForcedSampleCount=%u takes precedence (logged once per "
                      "process)", fb->force_samples);
         }
      }
   }
   fb->rt_count = batch->key.nr_cbufs;
   fb->pls_enabled = batch->key.pls_enabled;
   fb->sprite_coord_origin = (batch->sprite_coord_origin == U_TRISTATE_YES);
   fb->first_provoking_vertex =
      (batch->first_provoking_vertex == U_TRISTATE_YES);

   static const unsigned char id_swz[] = {
      PIPE_SWIZZLE_X,
      PIPE_SWIZZLE_Y,
      PIPE_SWIZZLE_Z,
      PIPE_SWIZZLE_W,
   };

   for (unsigned i = 0; i < fb->rt_count; i++) {
      const struct pipe_surface *surf = &batch->key.cbufs[i];

      if (!surf->texture)
         continue;

      struct panfrost_resource *prsrc = pan_resource(surf->texture);
      unsigned mask = PIPE_CLEAR_COLOR0 << i;

      if (batch->clear & mask) {
         fb->rts[i].clear = true;
         memcpy(fb->rts[i].clear_value, batch->clear_color[i],
                sizeof((fb->rts[i].clear_value)));
      }

      fb->rts[i].discard = !reserve && !(batch->resolve & mask);

      /* Clamp the rendering area to the damage extent. The
       * KHR_partial_update spec states that trying to render outside of
       * the damage region is "undefined behavior", so we should be safe.
       */
      if (!fb->rts[i].discard) {
         fb->draw_extent.minx =
            MAX2(fb->draw_extent.minx, prsrc->damage.extent.minx);
         fb->draw_extent.miny =
            MAX2(fb->draw_extent.miny, prsrc->damage.extent.miny);
         fb->draw_extent.maxx =
            MIN2(fb->draw_extent.maxx, prsrc->damage.extent.maxx - 1);
         fb->draw_extent.maxy =
            MIN2(fb->draw_extent.maxy, prsrc->damage.extent.maxy - 1);
         assert(fb->draw_extent.minx <= fb->draw_extent.maxx);
         assert(fb->draw_extent.miny <= fb->draw_extent.maxy);
      }

      rts[i].format = surf->format;
      rts[i].dim = MALI_TEXTURE_DIMENSION_2D;
      rts[i].last_level = rts[i].first_level = surf->level;
      rts[i].first_layer = surf->first_layer;
      /* 分层渲染的 256 层上限：视图的层范围也夹到前 256 层，纹理描述符的数组
       * 长度与预载的层号都落在这个范围里（原因由 pan_cmdstream.c 的 emit_fbd
       * 每进程写一行）。 */
      rts[i].last_layer =
         MIN2(surf->last_layer, surf->first_layer + PAN_MAX_LAYERS - 1);
      panfrost_set_image_view_planes(&rts[i], surf->texture);
      rts[i].nr_samples =
         surf->nr_samples ?: MAX2(surf->texture->nr_samples, 1);
      memcpy(rts[i].swizzle, id_swz, sizeof(rts[i].swizzle));
      fb->rts[i].crc_valid = &prsrc->valid.crc;
      fb->rts[i].view = &rts[i];

      /* Preload if the RT is read or updated */
      if (!(batch->clear & mask) &&
          ((batch->read & mask) ||
           ((batch->draws & mask) &&
            BITSET_TEST(prsrc->valid.data, fb->rts[i].view->first_level))))
         fb->rts[i].preload = true;
   }

   const struct pan_image_view *s_view = NULL, *z_view = NULL;
   struct panfrost_resource *z_rsrc = NULL, *s_rsrc = NULL;

   if (batch->key.zsbuf.texture) {
      const struct pipe_surface *surf = &batch->key.zsbuf;
      const struct util_format_description *fdesc =
         util_format_description(surf->format);

      if (util_format_has_depth(fdesc)) {
         z_rsrc = pan_resource(surf->texture);

         zs->format = surf->format == PIPE_FORMAT_Z32_FLOAT_S8X24_UINT
                         ? PIPE_FORMAT_Z32_FLOAT
                         : surf->format;
         zs->dim = MALI_TEXTURE_DIMENSION_2D;
         zs->last_level = zs->first_level = surf->level;
         zs->first_layer = surf->first_layer;
         zs->last_layer =
            MIN2(surf->last_layer, surf->first_layer + PAN_MAX_LAYERS - 1);
         zs->planes[0] = (struct pan_image_plane_ref){
            .image = &z_rsrc->image,
            .plane_idx = 0,
         };
         zs->nr_samples = surf->nr_samples ?: MAX2(surf->texture->nr_samples, 1);
         memcpy(zs->swizzle, id_swz, sizeof(zs->swizzle));
         fb->zs.view.zs = zs;
         z_view = zs;

         if (util_format_has_stencil(fdesc)) {
            s_view = zs;
            s_rsrc = z_rsrc;
         }

         if (z_rsrc->separate_stencil) {
            s_rsrc = z_rsrc->separate_stencil;
            s->format = PIPE_FORMAT_S8_UINT;
            s->dim = MALI_TEXTURE_DIMENSION_2D;
            s->last_level = s->first_level = surf->level;
            s->first_layer = surf->first_layer;
            s->last_layer =
               MIN2(surf->last_layer, surf->first_layer + PAN_MAX_LAYERS - 1);
            s->planes[0] = (struct pan_image_plane_ref){
               .image = &s_rsrc->image,
               .plane_idx = 0,
            };
            s->nr_samples =
               surf->nr_samples ?: MAX2(surf->texture->nr_samples, 1);
            memcpy(s->swizzle, id_swz, sizeof(s->swizzle));
            fb->zs.view.s = s;
            s_view = s;
         }
      } else if (util_format_has_stencil(fdesc)) {
         s_rsrc = pan_resource(surf->texture);
         s->format = surf->format;
         s->dim = MALI_TEXTURE_DIMENSION_2D;
         s->last_level = s->first_level = surf->level;
         s->first_layer = surf->first_layer;
         s->last_layer =
            MIN2(surf->last_layer, surf->first_layer + PAN_MAX_LAYERS - 1);
         s->planes[0] = (struct pan_image_plane_ref){
            .image = &s_rsrc->image,
            .plane_idx = 0,
         };
         s->nr_samples = surf->nr_samples ?: MAX2(surf->texture->nr_samples, 1);
         memcpy(s->swizzle, id_swz, sizeof(s->swizzle));
         fb->zs.view.s = s;
         s_view = s;
      }
   }

   if (batch->clear & PIPE_CLEAR_DEPTH) {
      fb->zs.clear.z = true;
      fb->zs.clear_value.depth = batch->clear_depth;
   }

   if (batch->clear & PIPE_CLEAR_STENCIL) {
      fb->zs.clear.s = true;
      fb->zs.clear_value.stencil = batch->clear_stencil;
   }

   fb->zs.discard.z = !reserve && !(batch->resolve & PIPE_CLEAR_DEPTH);
   fb->zs.discard.s = !reserve && !(batch->resolve & PIPE_CLEAR_STENCIL);

   if (!fb->zs.clear.z && z_rsrc &&
       ((batch->read & PIPE_CLEAR_DEPTH) ||
        ((batch->draws & PIPE_CLEAR_DEPTH) &&
         BITSET_TEST(z_rsrc->valid.data, z_view->first_level))))
      fb->zs.preload.z = true;

   if (!fb->zs.clear.s && s_rsrc &&
       ((batch->read & PIPE_CLEAR_STENCIL) ||
        ((batch->draws & PIPE_CLEAR_STENCIL) &&
         BITSET_TEST(s_rsrc->valid.data, s_view->first_level))))
      fb->zs.preload.s = true;

   /* Preserve both component if we have a combined ZS view and
    * one component needs to be preserved.
    */
   if (z_view && z_view == s_view && fb->zs.discard.z != fb->zs.discard.s) {
      bool valid = BITSET_TEST(z_rsrc->valid.data, z_view->first_level);

      fb->zs.discard.z = false;
      fb->zs.discard.s = false;
      fb->zs.preload.z = !fb->zs.clear.z && valid;
      fb->zs.preload.s = !fb->zs.clear.s && valid;
   }

   screen->vtbl.select_tile_size(fb);

#if PAN_ARCH != 6
   if (fb->cbuf_allocation > fb->tile_buf_budget) {
      perf_debug(batch->ctx,
                 "Using too much tile-memory, disabling pipelining");
   }
#endif
}

static void
panfrost_emit_tile_map(struct panfrost_batch *batch, struct pan_fb_info *fb)
{
   if (batch->key.nr_cbufs < 1 || !batch->key.cbufs[0].texture)
      return;

   struct pipe_surface *surf = &batch->key.cbufs[0];
   struct panfrost_resource *pres = pan_resource(surf->texture);

   if (pres && pres->damage.tile_map.enable) {
      fb->tile_map.base =
         pan_pool_upload_aligned(&batch->pool.base, pres->damage.tile_map.data,
                                 pres->damage.tile_map.size, 64);
      fb->tile_map.stride = pres->damage.tile_map.stride;
   }
}

/* 一行一个批次（= 一次批次切换）的分类计时。字段与判读见
 * rk3588gpu-win/docs/d3d9/testing/apps/testing.md 的"绘制计时"一节。只在开关打开时写。 */
static void
panfrost_batch_report_timing(const struct pan_batch_timing *timing,
                             uint64_t seqnum, unsigned width, unsigned height,
                             unsigned draws, uint64_t cleanup_ns)
{
   mesa_logi("panfrost timing: batch seq=%llu fb=%ux%u draws=%u top=%s "
             "front_us=%llu setfb_us=%llu cso_us=%llu cso_vs=%u cso_fs=%u "
             "lookup_us=%llu init_us=%llu pool_us=%llu csf_init_us=%llu "
             "submit_us=%llu wait_us=%llu cleanup_us=%llu bo_new=%u bo_hit=%u "
             "bo_bytes=%llu bo_us=%llu bo_map_us=%llu bo_wait_us=%llu",
             (unsigned long long)seqnum, width, height, draws,
             pan_batch_timing_segment_name(pan_batch_timing_dominant(timing)),
             (unsigned long long)(timing->ns[PAN_BATCH_TIMING_FRONT] / 1000),
             (unsigned long long)(timing->ns[PAN_BATCH_TIMING_SETFB] / 1000),
             (unsigned long long)(timing->cso_ns / 1000), timing->cso_vs_new,
             timing->cso_fs_new,
             (unsigned long long)(timing->ns[PAN_BATCH_TIMING_LOOKUP] / 1000),
             (unsigned long long)(timing->ns[PAN_BATCH_TIMING_INIT] / 1000),
             (unsigned long long)(timing->ns[PAN_BATCH_TIMING_POOL] / 1000),
             (unsigned long long)(timing->ns[PAN_BATCH_TIMING_CSF_INIT] / 1000),
             (unsigned long long)(timing->ns[PAN_BATCH_TIMING_SUBMIT] / 1000),
             (unsigned long long)(timing->ns[PAN_BATCH_TIMING_WAIT] / 1000),
             (unsigned long long)(cleanup_ns / 1000), timing->bo_new,
             timing->bo_hit, (unsigned long long)timing->bo_bytes,
             (unsigned long long)(timing->bo_ns / 1000),
             (unsigned long long)(timing->bo_map_ns / 1000),
             (unsigned long long)(timing->bo_wait_ns / 1000));
}

static void
panfrost_batch_submit(struct panfrost_context *ctx,
                      struct panfrost_batch *batch)
{
   MESA_TRACE_FUNC();

   struct pipe_screen *pscreen = ctx->base.screen;
   struct panfrost_screen *screen = pan_screen(pscreen);
   bool has_frag = panfrost_has_fragment_job(batch);
   int ret;
   const uint64_t timing_submit = pan_batch_timing_begin();

   /* Nothing to do! */
   if (!has_frag && batch->compute_count == 0 && !batch->has_time_query)
      goto out;

   if (batch->key.zsbuf.texture && has_frag) {
      struct pipe_surface *surf = &batch->key.zsbuf;
      struct panfrost_resource *z_rsrc = pan_resource(surf->texture);

      /* if there are multiple levels or layers, we optimize only the first */
      if (surf->level == 0 && surf->first_layer == 0) {
         /* Shared depth/stencil resources are not supported, and would
          * break this optimisation. */
         assert(!(z_rsrc->base.bind & PAN_BIND_SHARED_MASK));

         if (batch->clear & PIPE_CLEAR_STENCIL) {
            z_rsrc->stencil_value = batch->clear_stencil;
            z_rsrc->constant_stencil = true;
         } else if (z_rsrc->constant_stencil) {
            batch->clear_stencil = z_rsrc->stencil_value;
            batch->clear |= PIPE_CLEAR_STENCIL;
         }
      }

      if (batch->draws & PIPE_CLEAR_STENCIL)
         z_rsrc->constant_stencil = false;
   }

   struct pan_fb_info fb;
   struct pan_image_view rts[8], zs, s;

   panfrost_batch_to_fb_info(batch, &fb, rts, &zs, &s, false);
   panfrost_emit_tile_map(batch, &fb);

   /* 只数真正提交的命令流，空批在上面已经 goto out。
    * 计数与设备销毁时的总数行对比，判一秒有多少批。 */
   panfrost_bo_cache_note_batch_submit();

   ret = screen->vtbl.submit_batch(batch, &fb);
   if (ret)
      mesa_loge("panfrost_batch_submit failed: %d\n", ret);

   /* We must reset the damage info of our render targets here even
    * though a damage reset normally happens when the DRI layer swaps
    * buffers. That's because there can be implicit flushes the GL
    * app is not aware of, and those might impact the damage region: if
    * part of the damaged portion is drawn during those implicit flushes,
    * you have to reload those areas before next draws are pushed, and
    * since the driver can't easily know what's been modified by the draws
    * it flushed, the easiest solution is to reload everything.
    */
   for (unsigned i = 0; i < batch->key.nr_cbufs; i++) {
      if (!batch->key.cbufs[i].texture)
         continue;

      panfrost_resource_set_damage_region(
         ctx->base.screen, batch->key.cbufs[i].texture, 0, NULL);
   }

out:
   if (timing_submit) {
      /* 回收会把批次清零，先把读数与标识取出来；提交段不含等待与回收 */
      struct pan_batch_timing timing = batch->timing;
      const uint64_t seqnum = batch->seqnum;
      const unsigned width = batch->key.width;
      const unsigned height = batch->key.height;
      const unsigned draws = batch->draw_count + batch->compute_count;
      const uint64_t submit_end = (uint64_t)os_time_get_nano();
      const uint64_t timing_cleanup = pan_batch_timing_begin();

      panfrost_batch_cleanup(ctx, batch);

      const uint64_t cleanup_ns =
         (uint64_t)os_time_get_nano() - timing_cleanup;
      const uint64_t submit_ns = submit_end - timing_submit;
      const uint64_t wait_ns = timing.ns[PAN_BATCH_TIMING_WAIT];

      timing.ns[PAN_BATCH_TIMING_SUBMIT] =
         submit_ns > wait_ns ? submit_ns - wait_ns : 0;
      panfrost_batch_report_timing(&timing, seqnum, width, height, draws,
                                   cleanup_ns);
   } else {
      panfrost_batch_cleanup(ctx, batch);
   }
}

/* Submit all batches */

void
panfrost_flush_all_batches(struct panfrost_context *ctx, const char *reason)
{
   assert(reason);
   MESA_TRACE_SCOPE("%s reason=\"%s\"", __func__, reason);
   perf_debug(ctx, "Flushing everything due to: %s", reason);

#ifdef _WIN32
   /* 没有当前批时不为"交一个空批"去建批。get_batch_for_fbo
    * 在 ctx->batch 为空时会 panfrost_batch_init，CS chunk 池要新 BO；缓存里
    * 同尺寸的 BO 若刚被未完成批用过（忙），就走 panfrost_bo_alloc → vm_bind
    * IMMEDIATE，WDDM 后端 CPU 等分页 fence，而分页包排在 node 0 的未完成批后面
    * ——像素着色器挂死时 Flush 因此一直等到 TDR（开发板实测 3.3 s）。空批提交本来
    * 就是 no-op（panfrost_batch_submit 无内容直接 cleanup），批之间的读写
    * 依赖在记访问时已冲（panfrost_batch_update_access），先后顺序无关。 */
   if (ctx->batch)
      panfrost_batch_submit(ctx, ctx->batch);
#else
   struct panfrost_batch *batch = panfrost_get_batch_for_fbo(ctx);
   if (!batch)
      return;

   panfrost_batch_submit(ctx, batch);
#endif

   for (unsigned i = 0; i < PAN_MAX_BATCHES; i++) {
      if (ctx->batches.slots[i].seqnum)
         panfrost_batch_submit(ctx, &ctx->batches.slots[i]);
   }
}

void
panfrost_flush_writer(struct panfrost_context *ctx,
                      struct panfrost_resource *rsrc, const char *reason)
{
   assert(reason);
   MESA_TRACE_SCOPE("%s reason=\"%s\"", __func__, reason);

   /* 按整份分配查写者：视频格式资源的平面别名共用一块 BO，映射亮度别名时色度别名上
    * 的写批也要交出（否则 CPU 读到旧色度） */
   struct panfrost_resource *writer_rsrc = NULL;
   struct panfrost_batch *batch =
      panfrost_batch_writing_rsrc(ctx, rsrc, &writer_rsrc);

   if (batch) {
      if (writer_rsrc != rsrc && rsrc->bo != NULL)
         panfrost_batch_alias_writer_note(rsrc, writer_rsrc, reason);
      perf_debug(ctx, "Flushing writer due to: %s", reason);
      panfrost_batch_submit(ctx, batch);
   }
}

void
panfrost_flush_batches_accessing_rsrc(struct panfrost_context *ctx,
                                      struct panfrost_resource *rsrc,
                                      const char *reason)
{
   assert(reason);
   MESA_TRACE_SCOPE("%s reason=\"%s\"", __func__, reason);

   unsigned i;
   foreach_batch(ctx, i) {
      struct panfrost_batch *batch = &ctx->batches.slots[i];

      if (!panfrost_batch_uses_resource(batch, rsrc))
         continue;

      perf_debug(ctx, "Flushing user due to: %s", reason);
      panfrost_batch_submit(ctx, batch);
   }
}

bool
panfrost_any_batch_reads_rsrc(struct panfrost_context *ctx,
                              struct panfrost_resource *rsrc)
{
   unsigned i;
   foreach_batch(ctx, i) {
      struct panfrost_batch *batch = &ctx->batches.slots[i];

      if (panfrost_batch_uses_resource(batch, rsrc))
         return true;
   }

   return false;
}

bool
panfrost_any_batch_writes_rsrc(struct panfrost_context *ctx,
                               struct panfrost_resource *rsrc)
{
   return panfrost_batch_writing_rsrc(ctx, rsrc, NULL) != NULL;
}

uint32_t
panfrost_count_batches_using_bo(struct panfrost_context *ctx,
                                const struct panfrost_bo *bo)
{
   uint32_t count = 0;
   unsigned i;

   if (!bo)
      return 0;

#ifdef _WIN32
   const uint32_t handle = bo->slot; /* 同 panfrost_batch_uses_resource */
#else
   const uint32_t handle = panfrost_bo_handle((struct panfrost_bo *)bo);
#endif

   foreach_batch(ctx, i) {
      struct panfrost_batch *batch = &ctx->batches.slots[i];
      const unsigned size = util_dynarray_num_elements(&batch->bos, pan_bo_access);

      if (handle < size &&
          *util_dynarray_element(&batch->bos, pan_bo_access, handle))
         count++;
   }
   return count;
}

void
panfrost_batch_adjust_stack_size(struct panfrost_batch *batch)
{
   struct panfrost_context *ctx = batch->ctx;

   for (unsigned i = 0; i < MESA_SHADER_STAGES; ++i) {
      struct panfrost_compiled_shader *ss = ctx->prog[i];
      struct panfrost_compiled_shader *xfb_ss =
         ctx->uncompiled[i] ? ctx->uncompiled[i]->xfb : NULL;

      batch->stack_size = MAX3(batch->stack_size,
                               ss ? ss->info.tls_size : 0,
                               xfb_ss ? xfb_ss->info.tls_size : 0);
   }
}

void
panfrost_batch_clear(struct panfrost_batch *batch, unsigned buffers,
                     const union pipe_color_union *color, double depth,
                     unsigned stencil)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_device *dev = pan_device(ctx->base.screen);

   if (buffers & PIPE_CLEAR_COLOR) {
      for (unsigned i = 0; i < ctx->pipe_framebuffer.nr_cbufs; ++i) {
         if (!(buffers & (PIPE_CLEAR_COLOR0 << i)))
            continue;

         enum pipe_format format = ctx->pipe_framebuffer.cbufs[i].format;
         pan_pack_color(dev->blendable_formats, batch->clear_color[i], color,
                        format, false);
      }
   }

   if (buffers & PIPE_CLEAR_DEPTH) {
      batch->clear_depth = depth;
   }

   if (buffers & PIPE_CLEAR_STENCIL) {
      batch->clear_stencil = stencil;
   }

   batch->clear |= buffers;
   batch->resolve |= buffers;

   /* Clearing affects the entire framebuffer (by definition -- this is
    * the Gallium clear callback, which clears the whole framebuffer. If
    * the scissor test were enabled from the GL side, the gallium frontend
    * would emit a quad instead and we wouldn't go down this code path) */

   panfrost_batch_union_scissor(batch, 0, 0, batch->fb_size.width,
                                batch->fb_size.height);
}

/* Given a new bounding rectangle (scissor), let the job cover the union of the
 * new and old bounding rectangles */

void
panfrost_batch_union_scissor(struct panfrost_batch *batch, unsigned minx,
                             unsigned miny, unsigned maxx, unsigned maxy)
{
   struct pan_fb_range range = pan_fb_union_range(
      (struct pan_fb_range){.minx = batch->minx,
                            .miny = batch->miny,
                            .maxx = batch->maxx,
                            .maxy = batch->maxy},
      (struct pan_fb_range){.minx = minx,
                            .miny = miny,
                            .maxx = maxx,
                            .maxy = maxy});

   batch->minx = range.minx;
   batch->miny = range.miny;
   batch->maxx = range.maxx;
   batch->maxy = range.maxy;
}

/**
 * Checks if rasterization should be skipped. If not, a TILER job must be
 * created for each draw, or the IDVS flow must be used.
 *
 * As a special case, if there is no vertex shader, no primitives are generated,
 * meaning the whole pipeline (including rasterization) should be skipped.
 */
bool
panfrost_batch_skip_rasterization(struct panfrost_batch *batch)
{
   struct panfrost_context *ctx = batch->ctx;
   struct pipe_rasterizer_state *rast = (void *)ctx->rasterizer;

   return (rast->rasterizer_discard || batch->scissor_culls_everything ||
           !batch->rsd[MESA_SHADER_VERTEX]);
}
