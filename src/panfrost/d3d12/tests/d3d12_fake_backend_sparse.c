/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假后端的稀疏族：稀疏缓冲与图像的建拆、布局与格式问答、绑定两项，稀疏子表对象
 * d3d12_fake_sparse_backend 与本族的访问器、reset。
 *
 * 从 d3d12_fake_backend.c 按原次序搬出；判据与用具见 d3d12_fake_backend.h，各族 .c
 * 之间的接口见 d3d12_fake_backend_priv.h。
 */
// 文档：D12-TEST-UNIT

#include "d3d12_fake_backend.h"
#include "d3d12_fake_backend_priv.h"

#include "d3d12_device.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_sparse_backend.h"

#include <stdint.h>
#include <string.h>
#include <windows.h>

/* ---- 稀疏一节 -------------------------------------------------------------- */

/* 一个由假后端交出的稀疏对象。句柄是静态对象里一个字符的地址（只当标识，不解
 * 引用）；块表只按整块（64 KiB）记不透明区间，图像区域表记区域起点那一块。 */
struct fake_sparse_object {
   bool used;
   bool image;
   char handle;
   uint32_t tile_count;
   uint64_t base;
   struct d3d12_fake_backend_sparse_tile tiles[D3D12_FAKE_BACKEND_SPARSE_TILES];
   struct d3d12_fake_backend_sparse_region
      regions[D3D12_FAKE_BACKEND_SPARSE_REGIONS];
   uint32_t region_count;
};

static struct fake_sparse_object
   sparse_objects[D3D12_FAKE_BACKEND_SPARSE_OBJECTS];
static struct d3d12_fake_backend_sparse_call
   sparse_calls[D3D12_FAKE_BACKEND_SPARSE_CALLS];
static uint32_t sparse_call_count;
static uint32_t sparse_base = 0x50000000u;

/* 缺省回答：512×512 R8G8B8A8 3 级的稀疏查询（块 128×128、标准、mip 尾从第 3
 * 级起 64 KiB、层距 64 KiB、单份 mip 尾、每切片 1 块）与 v10、RK_VK_SPARSE 不设
 * 时的特性报告。 */
static struct d3d12_sparse_image_layout sparse_layout = {
   .granularity_width = 128,
   .granularity_height = 128,
   .granularity_depth = 1,
   .standard = true,
   .single_miptail = false,
   .mip_tail_first_lod = 3,
   .mip_tail_size = 65536,
   .mip_tail_offset = 0,
   .mip_tail_stride = 65536,
   .packed_tiles_per_slice = 1,
};
static struct d3d12_sparse_format_props sparse_format = {
   .supported = true,
   .standard = true,
   .granularity_width = 128,
   .granularity_height = 128,
   .granularity_depth = 1,
};
static struct d3d12_sparse_features sparse_features = {
   .sparse_binding = true,
   .sparse_residency_buffer = true,
   .sparse_residency_image_2d = true,
   .residency_standard_2d_block_shape = true,
   .sparse_residency_4_samples = false,
   .filter_minmax_single_component_formats = true,
};
static int fail_sparse_bind_nth;
static long fail_sparse_bind_hr;
/* 注入的失败那一次已排出的操作数（d3d12_fake_backend_fail_sparse_bind_queued）。 */
static uint32_t fail_sparse_bind_queued;

/* 注入的失败而已排出 fail_sparse_bind_queued 项时，照 PanVK 一侧的约定交回已排出
 * 部分的完成点 after_value + 已排出项数，并把下一个提交点推进到它。 */
static void
fake_sparse_bind_fail_done(void *queue, uint64_t after_value,
                           uint64_t *out_done)
{
   if (fail_sparse_bind_queued == 0 || queue == NULL || out_done == NULL)
      return;
   *out_done = after_value + fail_sparse_bind_queued;
   d3d12_fake_queue_raise_point(*out_done);
}
static int sparse_bind_calls;

static struct d3d12_fake_backend_sparse_call *
fake_sparse_record(const char *name, bool image, void *object)
{
   struct d3d12_fake_backend_sparse_call *rec = NULL;

   if (sparse_call_count < D3D12_FAKE_BACKEND_SPARSE_CALLS) {
      rec = &sparse_calls[sparse_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
      rec->image = image;
      rec->object = object;
   }
   sparse_call_count++;
   d3d12_fake_record(name);
   return rec;
}

static struct fake_sparse_object *
fake_sparse_object_find(void *object)
{
   if (object == NULL)
      return NULL;

   for (uint32_t i = 0; i < D3D12_FAKE_BACKEND_SPARSE_OBJECTS; i++) {
      if (sparse_objects[i].used && &sparse_objects[i].handle == object)
         return &sparse_objects[i];
   }
   return NULL;
}

static void *
fake_sparse_object_alloc(bool image)
{
   for (uint32_t i = 0; i < D3D12_FAKE_BACKEND_SPARSE_OBJECTS; i++) {
      struct fake_sparse_object *obj = &sparse_objects[i];

      if (obj->used)
         continue;
      *obj = (struct fake_sparse_object){};
      obj->used = true;
      obj->image = image;
      obj->base = sparse_base;
      sparse_base += 0x100000;
      return &obj->handle;
   }
   return NULL;
}

static HRESULT
fake_sparse_buffer_create(struct d3d12_device *dev, uint32_t usage,
                          uint64_t size, void **out_buffer,
                          struct d3d12_sparse_buffer_info *out_info)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:buffer_create", false, NULL);
   struct fake_sparse_object *obj;
   void *handle;

   (void)dev;

   if (out_buffer != NULL)
      *out_buffer = NULL;
   if (out_info != NULL)
      *out_info = (struct d3d12_sparse_buffer_info){};
   if (out_buffer == NULL || out_info == NULL || size == 0)
      return E_FAIL;

   handle = fake_sparse_object_alloc(false);
   if (handle == NULL) {
      if (rec != NULL)
         rec->hr = E_FAIL;
      return E_FAIL;
   }

   obj = fake_sparse_object_find(handle);
   obj->tile_count =
      (uint32_t)((size + D3D12_SPARSE_TILE_BYTES - 1) / D3D12_SPARSE_TILE_BYTES);

   if (rec != NULL) {
      rec->object = handle;
      rec->usage = usage;
      rec->size = size;
      rec->hr = S_OK;
   }
   *out_buffer = handle;
   *out_info = (struct d3d12_sparse_buffer_info){
      .address = obj->base,
      .tile_count = obj->tile_count,
   };
   return S_OK;
}

static void
fake_sparse_buffer_destroy(struct d3d12_device *dev, void *buffer)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:buffer_destroy", false, buffer);
   struct fake_sparse_object *obj = fake_sparse_object_find(buffer);

   (void)dev;

   if (obj != NULL)
      *obj = (struct fake_sparse_object){};
   if (rec != NULL)
      rec->hr = S_OK;
}

static HRESULT
fake_sparse_image_create(struct d3d12_device *dev,
                         const struct d3d12_image_params *params,
                         void **out_image, uint64_t *out_address)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:image_create", true, NULL);
   struct fake_sparse_object *obj;
   void *handle;

   (void)dev;

   if (out_image != NULL)
      *out_image = NULL;
   if (out_address != NULL)
      *out_address = 0;
   if (params == NULL || out_image == NULL || out_address == NULL)
      return E_FAIL;

   handle = fake_sparse_object_alloc(true);
   if (handle == NULL) {
      if (rec != NULL)
         rec->hr = E_FAIL;
      return E_FAIL;
   }

   obj = fake_sparse_object_find(handle);
   /* 图像的标准块数由前端的规则头按块形状算，假后端不知道；绑定按区域记录，
    * 块数按 mip 尾之前的级数与 1 层估一个上限，留 0 表示"按区域记录"。 */
   obj->tile_count = 0;

   if (rec != NULL) {
      rec->object = handle;
      rec->width = params->width;
      rec->height = params->height;
      rec->mip_levels = params->mip_levels;
      rec->sample_count = params->sample_count;
      rec->format = (uint32_t)params->format;
      rec->hr = S_OK;
   }
   *out_image = handle;
   *out_address = obj->base;
   return S_OK;
}

static void
fake_sparse_image_destroy(struct d3d12_device *dev, void *image)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:image_destroy", true, image);
   struct fake_sparse_object *obj = fake_sparse_object_find(image);

   (void)dev;

   if (obj != NULL)
      *obj = (struct fake_sparse_object){};
   if (rec != NULL)
      rec->hr = S_OK;
}

static HRESULT
fake_sparse_image_layout(struct d3d12_device *dev, void *image,
                         struct d3d12_sparse_image_layout *out)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:image_layout", true, image);

   (void)dev;

   if (out != NULL)
      *out = (struct d3d12_sparse_image_layout){};
   if (image == NULL || out == NULL || fake_sparse_object_find(image) == NULL)
      return E_FAIL;

   *out = sparse_layout;
   if (rec != NULL)
      rec->hr = S_OK;
   return S_OK;
}

static HRESULT
fake_sparse_format_props(struct d3d12_device *dev, uint32_t pipe_format,
                         uint32_t sample_count, uint32_t usage,
                         struct d3d12_sparse_format_props *out)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:format_props", false, NULL);

   (void)dev;

   if (rec != NULL) {
      rec->format = pipe_format;
      rec->sample_count = sample_count;
      rec->usage = usage;
   }
   if (out == NULL)
      return E_FAIL;

   *out = (struct d3d12_sparse_format_props){};
   if (pipe_format != 0u && sparse_format.supported) {
      *out = sparse_format;
      /* 采样数不为 1 时与 PanVK 一致：不出答案。 */
      if (sample_count != 1u)
         *out = (struct d3d12_sparse_format_props){};
   }
   if (rec != NULL)
      rec->hr = S_OK;
   return S_OK;
}

static bool
fake_sparse_features(struct d3d12_device *dev,
                     struct d3d12_sparse_features *out)
{
   struct d3d12_fake_backend_sparse_call *rec =
      fake_sparse_record("sparse:features", false, NULL);

   (void)dev;

   if (out == NULL)
      return false;
   *out = sparse_features;
   if (rec != NULL)
      rec->hr = S_OK;
   return true;
}

/* 把一批绑定记进块表与区域表。失败时（返回 E_FAIL）两块表都不改：两个循环先写
 * 到临时表，整批核对通过后再提交，这样失败注入那一次的记录与真实后端"整批不
 * 提交"一致。 */
static HRESULT
fake_sparse_apply_binds(struct fake_sparse_object *obj,
                        const struct d3d12_sparse_bind *batch)
{
   struct d3d12_fake_backend_sparse_tile
      tiles[D3D12_FAKE_BACKEND_SPARSE_TILES];
   struct d3d12_fake_backend_sparse_region
      regions[D3D12_FAKE_BACKEND_SPARSE_REGIONS];
   uint32_t tile_count;
   uint32_t region_count;

   if (obj == NULL || batch == NULL)
      return E_FAIL;

   memcpy(tiles, obj->tiles, sizeof(tiles));
   memcpy(regions, obj->regions, sizeof(regions));
   tile_count = obj->tile_count;
   region_count = obj->region_count;

   for (uint32_t i = 0; i < batch->opaque_count; i++) {
      const struct d3d12_sparse_opaque_bind *in = &batch->opaque[i];
      const uint32_t first = (uint32_t)(in->resource_offset /
                                        D3D12_SPARSE_TILE_BYTES);
      const uint32_t count =
         (uint32_t)((in->size + D3D12_SPARSE_TILE_BYTES - 1) /
                    D3D12_SPARSE_TILE_BYTES);

      for (uint32_t k = 0; k < count; k++) {
         const uint32_t tile = first + k;

         if (tile >= D3D12_FAKE_BACKEND_SPARSE_TILES)
            return E_FAIL;
         tiles[tile] = (struct d3d12_fake_backend_sparse_tile){
            .used = true,
            .memory = (uint64_t)(uintptr_t)in->memory,
            .memory_offset = in->memory_offset + (uint64_t)k *
                               D3D12_SPARSE_TILE_BYTES,
         };
         if (tile + 1 > tile_count)
            tile_count = tile + 1;
      }
   }

   for (uint32_t i = 0; i < batch->image_bind_count; i++) {
      const struct d3d12_sparse_image_bind *in = &batch->image_binds[i];
      const uint32_t tile_x =
         sparse_layout.granularity_width != 0
            ? in->offset_x / sparse_layout.granularity_width
            : 0;
      const uint32_t tile_y =
         sparse_layout.granularity_height != 0
            ? in->offset_y / sparse_layout.granularity_height
            : 0;
      /* 同一块以后一次为准：先找已记的项，没有时占一项（region_count 之后）。 */
      uint32_t slot = region_count;

      for (uint32_t s = 0; s < region_count; s++) {
         const struct d3d12_fake_backend_sparse_region *r = &regions[s];

         if (r->used && r->mip_level == in->mip_level &&
             r->array_layer == in->array_layer && r->tile_x == tile_x &&
             r->tile_y == tile_y) {
            slot = s;
            break;
         }
      }
      if (slot >= D3D12_FAKE_BACKEND_SPARSE_REGIONS)
         return E_FAIL;

      regions[slot] = (struct d3d12_fake_backend_sparse_region){
         .used = true,
         .mip_level = in->mip_level,
         .array_layer = in->array_layer,
         .tile_x = tile_x,
         .tile_y = tile_y,
         .memory = (uint64_t)(uintptr_t)in->memory,
         .memory_offset = in->memory_offset,
      };
      if (slot == region_count)
         region_count++;
   }

   memcpy(obj->tiles, tiles, sizeof(tiles));
   memcpy(obj->regions, regions, sizeof(regions));
   obj->tile_count = tile_count;
   obj->region_count = region_count;
   return S_OK;
}

static HRESULT
fake_sparse_bind(struct d3d12_device *dev, void *queue, uint64_t after_value,
                 const struct d3d12_sparse_bind *batch, uint64_t *out_done)
{
   const char *name;
   struct d3d12_fake_backend_sparse_call *rec;
   struct fake_sparse_object *obj;
   HRESULT hr = S_OK;

   (void)dev;

   if (out_done != NULL)
      *out_done = 0;

   if (queue == NULL && after_value != 0) {
      d3d12_log_once(__func__, "queue",
                     "fake sparse bind rejected: queue is NULL, after value "
                     "%llu: a nonzero completion point needs the queue that "
                     "owns it, return E_INVALIDARG (0x80070057)",
                     (unsigned long long)after_value);
      return E_INVALIDARG;
   }

   name = batch != NULL && batch->image != NULL ? "sparse:image_bind"
                                                : "sparse:buffer_bind";
   rec = fake_sparse_record(name, batch != NULL && batch->image != NULL,
                            batch != NULL ? (batch->image != NULL ? batch->image
                                                                   : batch->buffer)
                                          : NULL);

   sparse_bind_calls++;
   if (fail_sparse_bind_hr != S_OK &&
       (fail_sparse_bind_nth <= 0 || fail_sparse_bind_nth == sparse_bind_calls)) {
      hr = (HRESULT)fail_sparse_bind_hr;
      fake_sparse_bind_fail_done(queue, after_value, out_done);
   }

   if (batch == NULL || out_done == NULL ||
       ((batch->buffer == NULL) == (batch->image == NULL)))
      hr = E_FAIL;

   obj = batch != NULL
            ? fake_sparse_object_find(batch->image != NULL ? batch->image
                                                           : batch->buffer)
            : NULL;
   if (hr == S_OK)
      hr = fake_sparse_apply_binds(obj, batch);

   if (hr == S_OK && out_done != NULL)
      *out_done = after_value + batch->opaque_count + batch->image_bind_count;

   /* 与 PanVK 一侧相同：绑定完成之后把这条队列的下一个信号点推进到完成点，下一次
    * 提交的点从完成点加一起。假后端的提交点各队列共用一个计数。 */
   if (hr == S_OK && queue != NULL && out_done != NULL) {
      d3d12_fake_queue_raise_point(*out_done);
   }

   if (rec != NULL) {
      rec->queue = queue;
      rec->after_value = after_value;
      rec->done = out_done != NULL ? *out_done : 0;
      rec->hr = hr;
      if (batch != NULL) {
         rec->opaque_count = batch->opaque_count;
         rec->image_bind_count = batch->image_bind_count;
      }
   }
   return hr;
}

static HRESULT
fake_sparse_bind_repeat(struct d3d12_device *dev, void *queue,
                        uint64_t after_value, void *buffer, void *image,
                        void *memory, uint64_t memory_offset, uint64_t range,
                        uint64_t *out_done)
{
   struct d3d12_fake_backend_sparse_call *rec;
   struct fake_sparse_object *obj;
   HRESULT hr = S_OK;

   (void)dev;

   if (out_done != NULL)
      *out_done = 0;

   if (queue == NULL && after_value != 0) {
      d3d12_log_once(__func__, "queue",
                     "fake sparse repeat bind rejected: queue is NULL, after "
                     "value %llu: a nonzero completion point needs the queue "
                     "that owns it, return E_INVALIDARG (0x80070057)",
                     (unsigned long long)after_value);
      return E_INVALIDARG;
   }

   rec = fake_sparse_record("sparse:repeat_bind", image != NULL,
                            image != NULL ? image : buffer);
   obj = fake_sparse_object_find(image != NULL ? image : buffer);

   sparse_bind_calls++;
   if (fail_sparse_bind_hr != S_OK &&
       (fail_sparse_bind_nth <= 0 || fail_sparse_bind_nth == sparse_bind_calls)) {
      hr = (HRESULT)fail_sparse_bind_hr;
      fake_sparse_bind_fail_done(queue, after_value, out_done);
   }

   if (obj == NULL || memory == NULL || out_done == NULL ||
       ((buffer == NULL) == (image == NULL)) ||
       range == 0 || range % D3D12_SPARSE_TILE_BYTES != 0)
      hr = E_FAIL;

   if (hr == S_OK) {
      /* 整段重复映射：把已知的块全部记成同一个内存与偏移。图对象的块表按区域
       * 记录，这里也把已记的区域指向同一块内存。 */
      for (uint32_t i = 0; i < D3D12_FAKE_BACKEND_SPARSE_TILES; i++) {
         if (obj->tiles[i].used)
            obj->tiles[i] = (struct d3d12_fake_backend_sparse_tile){
               .used = true,
               .memory = (uint64_t)(uintptr_t)memory,
               .memory_offset = memory_offset,
            };
      }
      for (uint32_t i = 0; i < obj->region_count; i++) {
         obj->regions[i].memory = (uint64_t)(uintptr_t)memory;
         obj->regions[i].memory_offset = memory_offset;
      }
      *out_done = after_value + 1;
   }

   if (rec != NULL) {
      rec->memory = (uint64_t)(uintptr_t)memory;
      rec->memory_offset = memory_offset;
      rec->range = range;
      rec->after_value = after_value;
      rec->done = out_done != NULL ? *out_done : 0;
      rec->hr = hr;
   }
   return hr;
}

void
d3d12_fake_backend_set_sparse_layout(
   const struct d3d12_sparse_image_layout *layout)
{
   if (layout != NULL)
      sparse_layout = *layout;
   else
      sparse_layout = (struct d3d12_sparse_image_layout){
         .granularity_width = 128,
         .granularity_height = 128,
         .granularity_depth = 1,
         .standard = true,
         .mip_tail_first_lod = 3,
         .mip_tail_size = 65536,
         .mip_tail_stride = 65536,
         .packed_tiles_per_slice = 1,
      };
}

void
d3d12_fake_backend_set_sparse_format_props(bool supported,
                                           uint32_t granularity_width,
                                           uint32_t granularity_height)
{
   sparse_format = (struct d3d12_sparse_format_props){
      .supported = supported,
      .standard = true,
      .granularity_width = granularity_width,
      .granularity_height = granularity_height,
      .granularity_depth = 1,
   };
}

void
d3d12_fake_backend_set_sparse_features(
   const struct d3d12_sparse_features *features)
{
   if (features != NULL)
      sparse_features = *features;
   else
      sparse_features = (struct d3d12_sparse_features){
         .sparse_binding = true,
         .sparse_residency_buffer = true,
         .sparse_residency_image_2d = true,
         .residency_standard_2d_block_shape = true,
         .sparse_residency_4_samples = false,
         .filter_minmax_single_component_formats = true,
      };
}

void
d3d12_fake_backend_fail_sparse_bind(int nth, long hr)
{
   fail_sparse_bind_nth = nth;
   fail_sparse_bind_hr = (long)hr;
}

void
d3d12_fake_backend_fail_sparse_bind_queued(uint32_t queued)
{
   fail_sparse_bind_queued = queued;
}

int
d3d12_fake_backend_sparse_call_count(void)
{
   return sparse_call_count;
}

const struct d3d12_fake_backend_sparse_call *
d3d12_fake_backend_sparse_call(int i)
{
   return i >= 0 && i < sparse_call_count && i < D3D12_FAKE_BACKEND_SPARSE_CALLS
             ? &sparse_calls[i]
             : NULL;
}

int
d3d12_fake_backend_sparse_object_count(void)
{
   int count = 0;

   for (uint32_t i = 0; i < D3D12_FAKE_BACKEND_SPARSE_OBJECTS; i++) {
      if (sparse_objects[i].used)
         count++;
   }
   return count;
}

void *
d3d12_fake_backend_sparse_object(int i, bool *is_image, uint32_t *tile_count)
{
   int seen = 0;

   for (uint32_t k = 0; k < D3D12_FAKE_BACKEND_SPARSE_OBJECTS; k++) {
      if (!sparse_objects[k].used)
         continue;
      if (seen++ != i)
         continue;
      if (is_image != NULL)
         *is_image = sparse_objects[k].image;
      if (tile_count != NULL)
         *tile_count = sparse_objects[k].tile_count;
      return &sparse_objects[k].handle;
   }
   return NULL;
}

uint32_t
d3d12_fake_backend_sparse_object_tile_count(void *object)
{
   struct fake_sparse_object *obj = fake_sparse_object_find(object);

   return obj != NULL ? obj->tile_count : 0;
}

bool
d3d12_fake_backend_sparse_tile(void *object, uint32_t tile,
                               uint64_t *memory, uint64_t *memory_offset)
{
   struct fake_sparse_object *obj = fake_sparse_object_find(object);

   if (obj == NULL || tile >= D3D12_FAKE_BACKEND_SPARSE_TILES ||
       !obj->tiles[tile].used)
      return false;
   if (memory != NULL)
      *memory = obj->tiles[tile].memory;
   if (memory_offset != NULL)
      *memory_offset = obj->tiles[tile].memory_offset;
   return true;
}

bool
d3d12_fake_backend_sparse_region(void *object, uint32_t mip_level,
                                 uint32_t array_layer, uint32_t tile_x,
                                 uint32_t tile_y, uint64_t *memory,
                                 uint64_t *memory_offset)
{
   struct fake_sparse_object *obj = fake_sparse_object_find(object);

   if (obj == NULL)
      return false;
   for (uint32_t i = 0; i < obj->region_count; i++) {
      const struct d3d12_fake_backend_sparse_region *r = &obj->regions[i];

      if (!r->used || r->mip_level != mip_level ||
          r->array_layer != array_layer || r->tile_x != tile_x ||
          r->tile_y != tile_y)
         continue;
      if (memory != NULL)
         *memory = r->memory;
      if (memory_offset != NULL)
         *memory_offset = r->memory_offset;
      return true;
   }
   return false;
}

const struct d3d12_sparse_backend d3d12_fake_sparse_backend = {
   .sparse_buffer_create = fake_sparse_buffer_create,
   .sparse_buffer_destroy = fake_sparse_buffer_destroy,
   .sparse_image_create = fake_sparse_image_create,
   .sparse_image_destroy = fake_sparse_image_destroy,
   .sparse_image_layout = fake_sparse_image_layout,
   .sparse_format_props = fake_sparse_format_props,
   .sparse_features = fake_sparse_features,
   .sparse_bind = fake_sparse_bind,
   .sparse_bind_repeat = fake_sparse_bind_repeat,
};

/* d3d12_fake_backend_reset 里清本族状态的一段，原样搬来；核心的 reset 在末尾调它。 */
void
d3d12_fake_sparse_reset(void)
{
    sparse_call_count = 0;
    memset(sparse_objects, 0, sizeof(sparse_objects));
    memset(sparse_calls, 0, sizeof(sparse_calls));
    sparse_base = 0x50000000u;
    sparse_bind_calls = 0;
    fail_sparse_bind_nth = 0;
    fail_sparse_bind_hr = 0;
    fail_sparse_bind_queued = 0;
    d3d12_fake_backend_set_sparse_layout(NULL);
    d3d12_fake_backend_set_sparse_format_props(true, 128, 128);
    d3d12_fake_backend_set_sparse_features(NULL);
}
