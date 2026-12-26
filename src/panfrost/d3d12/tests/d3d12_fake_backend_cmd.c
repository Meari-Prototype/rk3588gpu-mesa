/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 假后端的命令族：绑定、命令、绘制与解析（主表 5 项、d3d12_fake_cmd_backend、
 * 3 条 ISTAT 编译期断言、供呈现子表引用的 d3d12_fake_cmd_present_order 与供光追
 * 子表引用的 d3d12_fake_cmd_trace_rays_indirect_state），本族的状态、访问器与
 * reset。
 *
 * 从 d3d12_fake_backend.c 按原次序搬出；判据与用具见 d3d12_fake_backend.h，各族 .c
 * 之间的接口见 d3d12_fake_backend_priv.h。
 */
// 文档：D12-TEST-UNIT

#include "d3d12_fake_backend.h"
#include "d3d12_fake_backend_priv.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_device.h"
#include "d3d12_pipeline_gfx.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <windows.h>

/* 绑定一节的记录。建立按第几次调用注入失败。句柄是哨兵，前端不读。 */
static struct d3d12_fake_backend_bind_call
   bind_calls[D3D12_FAKE_BACKEND_BIND_CALLS];
static int bind_call_count;
static int heap_set_create_calls;
static int fail_heap_set_create_nth;
static HRESULT fail_heap_set_create_hr = S_OK;
static uint32_t next_bind_set_id = 1;

/* 命令一节的记录。上限之外的调用只把条数加一，不再记录。同一池的取用、结束
 * 与复位由前端外部同步，用例单线程调，记录不加锁。 */
static struct d3d12_fake_backend_cmd_call cmd_calls[D3D12_FAKE_BACKEND_CMD_CALLS];
static int cmd_call_count;
/* 强制采样数一项最后一次收下的取值：绘制一侧的用例按它核对下发次序，不必逐条
 * 翻记录。还没有调用过时为 0。 */
static uint32_t cmd_last_forced_sample_count;

/* 命令的失败注入：非 S_OK 时建命令池、取用、屏障、建查询池、主机复位查询池、
 * 查询的开始与结束、设谓词、变换反馈三项返回它且不交回输出。0 表示成功路径。 */
static HRESULT fail_cmd_pool_create_hr = S_OK;
static HRESULT fail_cmdbuf_acquire_hr = S_OK;
static HRESULT fail_cmd_barrier_hr = S_OK;
static HRESULT fail_query_pool_create_hr = S_OK;
static HRESULT fail_query_pool_reset_hr = S_OK;
static HRESULT fail_cmd_begin_query_hr = S_OK;
static HRESULT fail_cmd_end_query_hr = S_OK;
static HRESULT fail_cmd_set_predicate_hr = S_OK;
/* 呈现次序一项（cmd_present_order）：调用次数与失败注入。 */
static int cmd_present_order_calls;
static HRESULT fail_cmd_present_order_hr = S_OK;
static HRESULT fail_cmd_bind_xfb_buffers_hr = S_OK;
static HRESULT fail_cmd_begin_xfb_hr = S_OK;
static HRESULT fail_cmd_end_xfb_hr = S_OK;

/* 绘制一节与解析一项的记录与开通道、设补丁控制点数、纹理拷贝三项、间接绘制、改写属
 * 性格式的失败注入。 */
static struct d3d12_fake_backend_draw_call
   draw_calls[D3D12_FAKE_BACKEND_DRAW_CALLS];
static int draw_call_count;
static HRESULT fail_cmd_begin_rendering_hr = S_OK;
static HRESULT fail_cmd_set_patch_control_points_hr = S_OK;
static HRESULT fail_cmd_copy_image_to_buffer_hr = S_OK;
static HRESULT fail_cmd_copy_buffer_to_image_hr = S_OK;
static HRESULT fail_cmd_copy_image_hr = S_OK;
static HRESULT fail_cmd_resolve_image_hr = S_OK;
static HRESULT fail_cmd_draw_indirect_hr = S_OK;
static HRESULT fail_cmd_draw_indirect_state_hr = S_OK;
static HRESULT fail_cmd_draw_mesh_indirect_state_hr = S_OK;
/* 绑图形各段的失败注入：前 fail_cmd_bind_gfx_shaders_after 次仍然成功，其后返回
 * fail_cmd_bind_gfx_shaders_hr（S_OK 表示不注入）。 */
static HRESULT fail_cmd_bind_gfx_shaders_hr = S_OK;
static int fail_cmd_bind_gfx_shaders_after;
static HRESULT fail_cmd_dispatch_indirect_state_hr = S_OK;
static HRESULT fail_cmd_trace_rays_indirect_state_hr = S_OK;
static HRESULT fail_cmd_set_vertex_attribute_formats_hr = S_OK;

/* 命令一节交回的哨兵：一个命令池、一张命令缓冲与一个查询池。复用句柄时交回
 * 调进来的那个句柄，与真的实现一致（复用把同一句柄退回初始状态再开始录制）。 */
static char fake_cmd_pool_object;
static char fake_cmd_cmdbuf_object;
static char fake_cmd_query_pool_object;

static struct d3d12_fake_backend_bind_call *
fake_bind_record(const char *name)
{
   struct d3d12_fake_backend_bind_call *rec = NULL;

   if (bind_call_count < D3D12_FAKE_BACKEND_BIND_CALLS) {
      rec = &bind_calls[bind_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   bind_call_count++;
   d3d12_fake_record(name);
   return rec;
}

static void *
fake_bind_set_handle(void)
{
   uint32_t id = next_bind_set_id++;

   /* 32 字节对齐的哨兵。前端只保存这个指针，不读它指向的内存。 */
   return (void *)(uintptr_t)(0xD12B0000ull + (uint64_t)id * 32u);
}

HRESULT
d3d12_fake_heap_set_create(struct d3d12_device *dev, uint32_t set_index,
                     uint64_t gpu_address, void *cpu_address,
                     uint32_t desc_count, void **out)
{
   struct d3d12_fake_backend_bind_call *rec =
      fake_bind_record("bind:heap_set_create");
   int attempt;

   (void)dev;
   heap_set_create_calls++;
   attempt = heap_set_create_calls;
   if (rec != NULL) {
      rec->set_index = set_index;
      rec->gpu_address = gpu_address;
      rec->cpu_address = cpu_address;
      rec->desc_count = desc_count;
   }
   if (out == NULL)
      return E_FAIL;
   if (fail_heap_set_create_hr != S_OK &&
       (fail_heap_set_create_nth == 0 || fail_heap_set_create_nth == attempt))
      return fail_heap_set_create_hr;
   *out = fake_bind_set_handle();
   if (rec != NULL)
      rec->handle = *out;
   return S_OK;
}

void
d3d12_fake_heap_set_destroy(struct d3d12_device *dev, void *set)
{
   struct d3d12_fake_backend_bind_call *rec =
      fake_bind_record("bind:heap_set_destroy");

   (void)dev;
   if (rec != NULL)
      rec->handle = set;
}

static HRESULT
fake_cmd_bind_heap_sets(struct d3d12_device *dev, void *cmdbuf, uint32_t stages,
                        void *const sets[4])
{
   struct d3d12_fake_backend_bind_call *rec =
      fake_bind_record("bind:cmd_bind_heap_sets");
   uint32_t i;

   (void)dev;
   if (rec != NULL) {
      rec->stages = stages;
      if (sets != NULL) {
         for (i = 0; i < 4; i++)
            rec->sets[i] = sets[i];
      }
   }
   if (cmdbuf == NULL || sets == NULL)
      return E_FAIL;
   return S_OK;
}

static HRESULT
fake_cmd_push_root(struct d3d12_device *dev, void *cmdbuf, uint32_t stages,
                   const uint32_t *push, uint32_t dwords)
{
   struct d3d12_fake_backend_bind_call *rec =
      fake_bind_record("bind:cmd_push_root");

   (void)dev;
   (void)push;
   if (rec != NULL) {
      rec->stages = stages;
      rec->dwords = dwords;
   }
   if (cmdbuf == NULL || (dwords != 0 && push == NULL) || dwords > 64u)
      return E_FAIL;
   return S_OK;
}

/* 记一条命令项的调用：先按调用次序记进 steps（与各步的建立、拆除共用一条
 * 记录表），再装进命令调用记录。上限之外的调用只计数。 */
static struct d3d12_fake_backend_cmd_call *
fake_cmd_record(const char *name)
{
   struct d3d12_fake_backend_cmd_call *rec = NULL;

   if (cmd_call_count < D3D12_FAKE_BACKEND_CMD_CALLS) {
      rec = &cmd_calls[cmd_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   cmd_call_count++;
   d3d12_fake_record(name);
   return rec;
}

/* 下面的二十个假实现只记调用与交回哨兵，不碰 PanVK：PC 上没有本驱动的适配器，
 * 真的命令池与命令缓冲无法创建。判据是调用次序、参数与交回的取值。取用带
 * reuse 时按真的实现交回同一句柄（前端据此核对复用路径），为空时交回哨兵。 */
static HRESULT
fake_cmd_pool_create(struct d3d12_device *dev, void **out_pool)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:pool_create");

   (void)dev;
   /* 注入的失败按真实现的做法不写输出。 */
   if (out_pool != NULL)
      *out_pool = NULL;
   if (fail_cmd_pool_create_hr != S_OK)
      return fail_cmd_pool_create_hr;
   if (out_pool != NULL) {
      *out_pool = &fake_cmd_pool_object;
      if (rec != NULL)
         rec->pool = *out_pool;
   }
   return S_OK;
}

static HRESULT
fake_cmd_pool_reset(struct d3d12_device *dev, void *pool)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:pool_reset");

   (void)dev;
   if (rec != NULL)
      rec->pool = pool;
   return S_OK;
}

static void
fake_cmd_pool_destroy(struct d3d12_device *dev, void *pool)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:pool_destroy");

   (void)dev;
   if (rec != NULL)
      rec->pool = pool;
}

static HRESULT
fake_cmdbuf_acquire(struct d3d12_device *dev, void *pool, void *reuse,
                    void **out_cmdbuf)
{
   struct d3d12_fake_backend_cmd_call *rec;

   (void)dev;
   rec = fake_cmd_record("cmd:cmdbuf_acquire");
   if (rec != NULL) {
      rec->pool = pool;
      rec->reuse = reuse;
   }
   if (out_cmdbuf != NULL)
      *out_cmdbuf = NULL;
   /* 注入的失败按真实现的做法不写输出。 */
   if (fail_cmdbuf_acquire_hr != S_OK)
      return fail_cmdbuf_acquire_hr;
   if (out_cmdbuf != NULL) {
      *out_cmdbuf = reuse != NULL ? reuse : &fake_cmd_cmdbuf_object;
      if (rec != NULL)
         rec->cmdbuf = *out_cmdbuf;
   }
   return S_OK;
}

static HRESULT
fake_cmdbuf_end(struct d3d12_device *dev, void *cmdbuf)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:cmdbuf_end");

   (void)dev;
   if (rec != NULL)
      rec->cmdbuf = cmdbuf;
   return S_OK;
}

static HRESULT
fake_cmd_barrier(struct d3d12_device *dev, void *cmdbuf, uint64_t src_stages,
                 uint64_t src_access, uint64_t dst_stages, uint64_t dst_access)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:barrier");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->src_stages = src_stages;
      rec->src_access = src_access;
      rec->dst_stages = dst_stages;
      rec->dst_access = dst_access;
   }
   return fail_cmd_barrier_hr;
}

static HRESULT
fake_cmd_copy_buffer(struct d3d12_device *dev, void *cmdbuf, void *dst_buffer,
                     uint64_t dst_offset, void *src_buffer, uint64_t src_offset,
                     uint64_t size)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:copy_buffer");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->dst_buffer = dst_buffer;
      rec->src_buffer = src_buffer;
      rec->dst_offset = dst_offset;
      rec->src_offset = src_offset;
      rec->size = size;
   }
   return S_OK;
}

static HRESULT
fake_cmd_update_buffer(struct d3d12_device *dev, void *cmdbuf, void *buffer,
                       uint64_t offset, uint64_t size, const void *data)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:update_buffer");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->dst_buffer = buffer;
      rec->offset = offset;
      rec->size = size;
      rec->data = data;
      rec->data_copy_bytes =
         size < sizeof(rec->data_copy) ? (uint32_t)size
                                       : (uint32_t)sizeof(rec->data_copy);
      if (data != NULL)
         memcpy(rec->data_copy, data, rec->data_copy_bytes);
      else
         rec->data_copy_bytes = 0u;
   }
   return S_OK;
}

static HRESULT
fake_cmd_fill_buffer(struct d3d12_device *dev, void *cmdbuf, void *buffer,
                     uint64_t offset, uint64_t size, uint32_t value)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:fill_buffer");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->dst_buffer = buffer;
      rec->offset = offset;
      rec->size = size;
      rec->value = value;
   }
   return S_OK;
}

HRESULT
d3d12_fake_query_pool_create(struct d3d12_device *dev, uint32_t kind, uint32_t count,
                       uint32_t statistics, void **out_pool)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:query_pool_create");

   (void)dev;
   if (out_pool != NULL)
      *out_pool = NULL;
   if (fail_query_pool_create_hr != S_OK)
      return fail_query_pool_create_hr;
   if (out_pool != NULL) {
      *out_pool = &fake_cmd_query_pool_object;
      if (rec != NULL) {
         rec->pool = *out_pool;
         rec->size = count;
         rec->query_kind = kind;
         rec->statistics = statistics;
      }
   }
   return S_OK;
}

void
d3d12_fake_query_pool_destroy(struct d3d12_device *dev, void *pool)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:query_pool_destroy");

   (void)dev;
   if (rec != NULL)
      rec->pool = pool;
}

HRESULT
d3d12_fake_query_pool_reset(struct d3d12_device *dev, void *pool, uint32_t first,
                      uint32_t count)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:query_pool_reset");

   (void)dev;
   if (rec != NULL) {
      rec->query_pool = pool;
      rec->first = first;
      rec->count = count;
   }
   return fail_query_pool_reset_hr;
}

static HRESULT
fake_cmd_write_timestamp(struct d3d12_device *dev, void *cmdbuf, void *pool,
                         uint32_t index)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:write_timestamp");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->query_pool = pool;
      rec->index = index;
   }
   return S_OK;
}

static HRESULT
fake_cmd_begin_query(struct d3d12_device *dev, void *cmdbuf, void *pool,
                     uint32_t index, bool precise, bool reset, uint32_t stream)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:begin_query");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->query_pool = pool;
      rec->index = index;
      rec->precise = precise;
      rec->reset = reset;
      rec->stream = stream;
   }
   return fail_cmd_begin_query_hr;
}

static HRESULT
fake_cmd_end_query(struct d3d12_device *dev, void *cmdbuf, void *pool,
                   uint32_t index, uint32_t stream)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:end_query");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->query_pool = pool;
      rec->index = index;
      rec->stream = stream;
   }
   return fail_cmd_end_query_hr;
}

static HRESULT
fake_cmd_copy_query_results(struct d3d12_device *dev, void *cmdbuf, void *pool,
                            uint32_t first, uint32_t count, void *buffer,
                            uint64_t offset, uint64_t stride)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:copy_query_results");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->query_pool = pool;
      rec->first = first;
      rec->count = count;
      rec->dst_buffer = buffer;
      rec->offset = offset;
      rec->stride = stride;
   }
   return S_OK;
}

static HRESULT
fake_cmd_bind_compute_shader(struct d3d12_device *dev, void *cmdbuf,
                             void *shader)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:bind_compute_shader");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->data = shader;
   }
   return S_OK;
}

static HRESULT
fake_cmd_dispatch(struct d3d12_device *dev, void *cmdbuf, uint32_t x,
                  uint32_t y, uint32_t z)
{
   struct d3d12_fake_backend_cmd_call *rec = fake_cmd_record("cmd:dispatch");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->group[0] = x;
      rec->group[1] = y;
      rec->group[2] = z;
   }
   return S_OK;
}

static HRESULT
fake_cmd_dispatch_indirect(struct d3d12_device *dev, void *cmdbuf,
                           void *buffer, uint64_t offset)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:dispatch_indirect");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->dst_buffer = buffer;
      rec->offset = offset;
   }
   return S_OK;
}

/* 改状态的间接执行两项的补丁表：记录里存前 D3D12_FAKE_BACKEND_ISTAT_OPS 项与
 * 32 个取零格式。两项的上限与后端表（d3d12_device.h）相同，假后端的两份结构
 * （d3d12_fake_backend_istat_op 与 d3d12_istat_op）同布局：这里在编译期钉住，
 * 两边改了一处而没改另一处时本文件编译失败。 */
_Static_assert(D3D12_FAKE_BACKEND_ISTAT_OPS == D3D12_ISTAT_MAX_OPS,
               "the fake istat op limit matches the backend table");
_Static_assert(D3D12_FAKE_BACKEND_ISTAT_ZERO_FORMATS ==
                  D3D12_ISTAT_ZERO_FORMAT_COUNT,
               "the fake istat zero format count matches the backend table");
_Static_assert(sizeof(struct d3d12_fake_backend_istat_op) ==
                  sizeof(struct d3d12_istat_op) &&
                  offsetof(struct d3d12_fake_backend_istat_op, kind) ==
                     offsetof(struct d3d12_istat_op, kind) &&
                  offsetof(struct d3d12_fake_backend_istat_op, src_offset) ==
                     offsetof(struct d3d12_istat_op, src_offset) &&
                  offsetof(struct d3d12_fake_backend_istat_op, dst) ==
                     offsetof(struct d3d12_istat_op, dst) &&
                  offsetof(struct d3d12_fake_backend_istat_op, reserved) ==
                     offsetof(struct d3d12_istat_op, reserved),
               "the fake istat op has the backend table layout");

/* 把补丁表与空视图参数复制进记录：项数照记，项与取零格式各取前几项。desc 为空时
 * 这一段写 0（真后端收到空指针时由 PanVK 一侧写原因拒绝，假后端不判定取值）。 */
static void
fake_istat_record(struct d3d12_fake_backend_istat_record *rec,
                  const struct d3d12_istat_desc *desc)
{
   memset(rec, 0, sizeof(*rec));

   if (desc == NULL)
      return;

   rec->op_count = desc->op_count;
   rec->restart16 = desc->restart16;
   rec->restart32 = desc->restart32;
   rec->zero_vb = desc->zero_vb;
   rec->zero_vb_size = desc->zero_vb_size;

   const uint32_t items = desc->op_count < D3D12_FAKE_BACKEND_ISTAT_OPS
                             ? desc->op_count
                             : D3D12_FAKE_BACKEND_ISTAT_OPS;

   for (uint32_t i = 0; desc->ops != NULL && i < items; i++) {
      rec->ops[i] = (struct d3d12_fake_backend_istat_op){
         .kind = desc->ops[i].kind,
         .src_offset = desc->ops[i].src_offset,
         .dst = desc->ops[i].dst,
         .reserved = desc->ops[i].reserved,
      };
   }

   for (unsigned i = 0; i < D3D12_FAKE_BACKEND_ISTAT_ZERO_FORMATS; i++)
      rec->zero_formats[i] = desc->zero_formats[i];
}

/* 改状态的间接派发：两个缓冲与四个取值、条数与补丁表照记；失败注入照记一条。 */
static HRESULT
fake_cmd_dispatch_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, void *args_buffer,
   uint64_t args_offset, uint32_t args_stride, void *buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count, const struct d3d12_istat_desc *desc)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:dispatch_indirect_state");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->istat_args_buffer = args_buffer;
      rec->istat_args_offset = args_offset;
      rec->istat_args_stride = args_stride;
      rec->istat_buffer = buffer;
      rec->istat_offset = offset;
      rec->istat_stride = stride;
      rec->istat_max_count = max_count;
      fake_istat_record(&rec->istat, desc);
   }
   return fail_cmd_dispatch_indirect_state_hr;
}

/* 改状态的间接光追派发：与上面一项同一套参数与补丁表照记；失败注入照记一条。 */
HRESULT
d3d12_fake_cmd_trace_rays_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, void *args_buffer,
   uint64_t args_offset, uint32_t args_stride, void *buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count, const struct d3d12_istat_desc *desc)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:trace_rays_indirect_state");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->istat_args_buffer = args_buffer;
      rec->istat_args_offset = args_offset;
      rec->istat_args_stride = args_stride;
      rec->istat_buffer = buffer;
      rec->istat_offset = offset;
      rec->istat_stride = stride;
      rec->istat_max_count = max_count;
      fake_istat_record(&rec->istat, desc);
   }
   return fail_cmd_trace_rays_indirect_state_hr;
}

/* 设或清谓词：缓冲、偏移与覆盖位照记；失败注入照记一条。 */
static HRESULT
fake_cmd_set_predicate(struct d3d12_device *dev, void *cmdbuf, void *buffer,
                       uint64_t offset, bool cover_meta)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:set_predicate");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->predicate_buffer = buffer;
      rec->predicate_offset = offset;
      rec->predicate_cover_meta = cover_meta;
   }
   return fail_cmd_set_predicate_hr;
}

/* 强制采样数一项：记下命令缓冲与取值，并留一份最后一次的取值供绘制一侧的用例
 * 读（d3d12_fake_backend_last_forced_sample_count）。真实现把取值写进 PanVK 的
 * 命令缓冲，假后端不改命令缓冲。 */
static HRESULT
fake_cmd_set_forced_sample_count(struct d3d12_device *dev, void *cmdbuf,
                                 uint32_t count)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:set_forced_sample_count");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->forced_sample_count = count;
   }
   cmd_last_forced_sample_count = count;
   return S_OK;
}

/* 呈现次序一项：记下命令缓冲与调用次数（步骤名 cmd:present_order，D12-PRES-FLIP
 * 据此核对它排在 Blt 呈现的拷贝前屏障之前）。真实现把 PanVK 的命令缓冲切到三流
 * 模式，假后端不改命令缓冲。 */
HRESULT
d3d12_fake_cmd_present_order(struct d3d12_device *dev, void *cmdbuf)
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:present_order");

   (void)dev;
   if (rec != NULL)
      rec->cmdbuf = cmdbuf;
   cmd_present_order_calls++;
   return fail_cmd_present_order_hr;
}

/* 变换反馈三项：绑缓冲记四个槽的句柄、偏移与窗口大小；开始与结束记四个计数
 * 缓冲的句柄与计数偏移（偏移数组可以为空）。三项各有失败注入。 */
static void
fake_cmd_record_xfb(struct d3d12_fake_backend_cmd_call *rec, void *cmdbuf,
                    void *const slots[4], const uint64_t offsets[4])
{
   uint32_t i;

   if (rec == NULL || slots == NULL)
      return;
   rec->cmdbuf = cmdbuf;
   for (i = 0; i < 4; i++) {
      rec->xfb_slots[i] = slots[i];
      if (offsets != NULL)
         rec->xfb_offsets[i] = offsets[i];
   }
}

static HRESULT
fake_cmd_bind_xfb_buffers(struct d3d12_device *dev, void *cmdbuf,
                          void *const buffers[4], const uint64_t offsets[4],
                          const uint64_t sizes[4])
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:bind_xfb_buffers");
   uint32_t i;

   (void)dev;
   fake_cmd_record_xfb(rec, cmdbuf, buffers, offsets);
   if (rec != NULL) {
      for (i = 0; i < 4; i++)
         rec->xfb_sizes[i] = sizes[i];
   }
   return fail_cmd_bind_xfb_buffers_hr;
}

static HRESULT
fake_cmd_begin_xfb(struct d3d12_device *dev, void *cmdbuf,
                   void *const counters[4], const uint64_t counter_offsets[4])
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:begin_xfb");

   (void)dev;
   fake_cmd_record_xfb(rec, cmdbuf, counters, counter_offsets);
   return fail_cmd_begin_xfb_hr;
}

static HRESULT
fake_cmd_end_xfb(struct d3d12_device *dev, void *cmdbuf,
                 void *const counters[4], const uint64_t counter_offsets[4])
{
   struct d3d12_fake_backend_cmd_call *rec =
      fake_cmd_record("cmd:end_xfb");

   (void)dev;
   fake_cmd_record_xfb(rec, cmdbuf, counters, counter_offsets);
   return fail_cmd_end_xfb_hr;
}

/* ---- 绘制与解析 -------------------------------------------------------------- */

static struct d3d12_fake_backend_draw_call *
fake_draw_record(const char *name)
{
   struct d3d12_fake_backend_draw_call *rec = NULL;

   if (draw_call_count < D3D12_FAKE_BACKEND_DRAW_CALLS) {
      rec = &draw_calls[draw_call_count];
      memset(rec, 0, sizeof(*rec));
      rec->name = name;
   }
   draw_call_count++;
   d3d12_fake_record(name);
   return rec;
}

/* 渲染参数逐字段记进记录。参数为空时记录里只留名字；视图句柄按不透明指针
 * 存，颜色附件取前 D3D12_FAKE_BACKEND_DRAW_ITEMS 个槽位。 */
static void
fake_draw_record_render(struct d3d12_fake_backend_draw_call *rec,
                        const struct d3d12_draw_render_params *params)
{
   if (rec == NULL || params == NULL)
      return;

   rec->color_count = params->color_count;
   for (uint32_t i = 0; i < params->color_count &&
        i < D3D12_FAKE_BACKEND_DRAW_ITEMS;
        i++) {
      rec->color_views[i] = params->color[i].view;
      rec->color_load_ops[i] = params->color[i].load_op;
      memcpy(rec->color_clears[i], params->color[i].clear_value,
             sizeof(rec->color_clears[i]));
   }
   rec->depth_stencil_view = params->depth_stencil_view;
   rec->depth_attach = params->depth.attach;
   rec->depth_read_only = params->depth.read_only;
   rec->depth_load_op = params->depth.load_op;
   rec->depth_clear = params->depth.clear_depth;
   rec->stencil_attach = params->stencil.attach;
   rec->stencil_read_only = params->stencil.read_only;
   rec->stencil_load_op = params->stencil.load_op;
   rec->stencil_clear = params->stencil.clear_stencil;
   rec->area_x = params->area_x;
   rec->area_y = params->area_y;
   rec->area_width = params->area_width;
   rec->area_height = params->area_height;
   rec->layers = params->layer_count;
   rec->view_mask = params->view_mask;
}

/* 开通道：记渲染参数。注入失败时回注入的 HRESULT，仍然记一条。 */
static HRESULT
fake_cmd_begin_rendering(struct d3d12_device *dev, void *cmdbuf,
                         const struct d3d12_draw_render_params *params)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:begin_rendering");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      fake_draw_record_render(rec, params);
   }
   if (fail_cmd_begin_rendering_hr != S_OK)
      return fail_cmd_begin_rendering_hr;
   return S_OK;
}

static HRESULT
fake_cmd_end_rendering(struct d3d12_device *dev, void *cmdbuf)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:end_rendering");

   (void)dev;
   if (rec != NULL)
      rec->cmdbuf = cmdbuf;
   return S_OK;
}

/* 清附件：附件与矩形取前几项。 */
static HRESULT
fake_cmd_clear_attachments(
   struct d3d12_device *dev, void *cmdbuf, uint32_t count,
   const struct d3d12_draw_clear_attachment *attachments, uint32_t rect_count,
   const struct d3d12_draw_clear_rect *rects)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:clear_attachments");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->attachment_count = count;
      for (uint32_t i = 0;
           i < count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
         rec->aspects[i] = attachments[i].aspects;
         rec->clear_slots[i] = attachments[i].color_attachment;
         memcpy(rec->clear_colors[i], attachments[i].color,
                sizeof(rec->clear_colors[i]));
         rec->clear_depths[i] = attachments[i].depth;
         rec->clear_stencils[i] = attachments[i].stencil;
      }
      rec->rect_count = rect_count;
      for (uint32_t i = 0;
           i < rect_count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
         rec->rects[i][0] = rects[i].x;
         rec->rects[i][1] = rects[i].y;
         rec->rects[i][2] = rects[i].width;
         rec->rects[i][3] = rects[i].height;
         rec->rects[i][4] = rects[i].base_layer;
         rec->rects[i][5] = rects[i].layer_count;
      }
   }
   return S_OK;
}

/* 整张清颜色图像：图像、布局、四个 32 位清除值与子资源范围逐字段记。后端表
 * 一项只收一个范围，范围数记 1（范围为空时记 0）。 */
static HRESULT
fake_cmd_clear_color_image(struct d3d12_device *dev, void *cmdbuf,
                           void *image, uint32_t layout,
                           const uint32_t clear_value[4],
                           const struct d3d12_draw_image_range *range)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:clear_color_image");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->clear_image = image;
      rec->clear_image_layout = layout;
      if (clear_value != NULL) {
         memcpy(rec->clear_image_value, clear_value,
                sizeof(rec->clear_image_value));
      }
      if (range != NULL) {
         rec->clear_image_range_count = 1;
         rec->clear_image_range[0][0] = range->aspects;
         rec->clear_image_range[0][1] = range->mip_level;
         rec->clear_image_range[0][2] = range->level_count;
         rec->clear_image_range[0][3] = range->base_array_layer;
         rec->clear_image_range[0][4] = range->layer_count;
      }
   }
   return S_OK;
}

/* 纹理拷贝三项：区域个数与前几项的区域字段，缓冲与图像句柄照记。注入失败
 * 时回注入的 HRESULT，仍然记一条。 */
static void
fake_draw_record_copy_regions(struct d3d12_fake_backend_draw_call *rec,
                              uint32_t region_count,
                              const struct d3d12_draw_image_copy_region *regions)
{
   if (rec == NULL)
      return;

   rec->copy_region_count = region_count;
   for (uint32_t i = 0;
        i < region_count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
      rec->copy_regions[i].buffer_offset = regions[i].buffer_offset;
      rec->copy_regions[i].row_length = regions[i].buffer_row_length;
      rec->copy_regions[i].image_height = regions[i].buffer_image_height;
      rec->copy_regions[i].aspects = regions[i].aspects;
      rec->copy_regions[i].mip_level = regions[i].mip_level;
      rec->copy_regions[i].base_layer = regions[i].base_array_layer;
      rec->copy_regions[i].layer_count = regions[i].layer_count;
      memcpy(rec->copy_regions[i].offset, regions[i].image_offset,
             sizeof(rec->copy_regions[i].offset));
      memcpy(rec->copy_regions[i].extent, regions[i].image_extent,
             sizeof(rec->copy_regions[i].extent));
   }
}

static HRESULT
fake_cmd_copy_image_to_buffer(
   struct d3d12_device *dev, void *cmdbuf, void *image, void *buffer,
   uint32_t region_count, const struct d3d12_draw_image_copy_region *regions)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:copy_image_to_buffer");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->copy_src_image = image;
      rec->copy_buffer = buffer;
      fake_draw_record_copy_regions(rec, region_count, regions);
   }
   if (fail_cmd_copy_image_to_buffer_hr != S_OK)
      return fail_cmd_copy_image_to_buffer_hr;
   return S_OK;
}

static HRESULT
fake_cmd_copy_buffer_to_image(
   struct d3d12_device *dev, void *cmdbuf, void *buffer, void *image,
   uint32_t region_count, const struct d3d12_draw_image_copy_region *regions)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:copy_buffer_to_image");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->copy_buffer = buffer;
      rec->copy_dst_image = image;
      fake_draw_record_copy_regions(rec, region_count, regions);
   }
   if (fail_cmd_copy_buffer_to_image_hr != S_OK)
      return fail_cmd_copy_buffer_to_image_hr;
   return S_OK;
}

/* 图像之间：两端的子资源与偏移分开记（dst_* 一组）。 */
static HRESULT
fake_cmd_copy_image(struct d3d12_device *dev, void *cmdbuf, void *src_image,
                    void *dst_image, uint32_t region_count,
                    const struct d3d12_draw_image_copy *regions)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:copy_image");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->copy_src_image = src_image;
      rec->copy_dst_image = dst_image;
      rec->copy_region_count = region_count;
      for (uint32_t i = 0;
           i < region_count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
         rec->copy_regions[i].aspects = regions[i].src_aspects;
         rec->copy_regions[i].mip_level = regions[i].src_mip_level;
         rec->copy_regions[i].base_layer = regions[i].src_base_array_layer;
         rec->copy_regions[i].layer_count = regions[i].src_layer_count;
         memcpy(rec->copy_regions[i].offset, regions[i].src_offset,
                sizeof(rec->copy_regions[i].offset));
         rec->copy_regions[i].dst_aspects = regions[i].dst_aspects;
         rec->copy_regions[i].dst_mip_level = regions[i].dst_mip_level;
         rec->copy_regions[i].dst_base_layer = regions[i].dst_base_array_layer;
         rec->copy_regions[i].dst_layer_count = regions[i].dst_layer_count;
         memcpy(rec->copy_regions[i].dst_offset, regions[i].dst_offset,
                sizeof(rec->copy_regions[i].dst_offset));
         memcpy(rec->copy_regions[i].extent, regions[i].extent,
                sizeof(rec->copy_regions[i].extent));
      }
   }
   if (fail_cmd_copy_image_hr != S_OK)
      return fail_cmd_copy_image_hr;
   return S_OK;
}

/* 解析一项：两个图像与区域的全部字段（源一侧记在 aspects、mip_level、
 * base_layer、layer_count、offset，目的一侧记在 dst_*，尺寸记在 extent）、
 * 两种方式与转换位照记。region 为空时只记名字并返回 E_INVALIDARG；注入失败
 * 时回注入的 HRESULT，仍然记一条。 */
static HRESULT
fake_cmd_resolve_image(struct d3d12_device *dev, void *cmdbuf, void *src_image,
                       void *dst_image,
                       const struct d3d12_draw_image_resolve *region)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:resolve_image");

   (void)dev;
   if (rec != NULL && region != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->resolve_src_image = src_image;
      rec->resolve_dst_image = dst_image;
      rec->resolve_region.aspects = region->src_aspects;
      rec->resolve_region.mip_level = region->src_mip_level;
      rec->resolve_region.base_layer = region->src_base_array_layer;
      rec->resolve_region.layer_count = region->src_layer_count;
      memcpy(rec->resolve_region.offset, region->src_offset,
             sizeof(rec->resolve_region.offset));
      rec->resolve_region.dst_aspects = region->dst_aspects;
      rec->resolve_region.dst_mip_level = region->dst_mip_level;
      rec->resolve_region.dst_base_layer = region->dst_base_array_layer;
      rec->resolve_region.dst_layer_count = region->dst_layer_count;
      memcpy(rec->resolve_region.dst_offset, region->dst_offset,
             sizeof(rec->resolve_region.dst_offset));
      memcpy(rec->resolve_region.extent, region->extent,
             sizeof(rec->resolve_region.extent));
      rec->resolve_mode = region->mode;
      rec->resolve_stencil_mode = region->stencil_mode;
      rec->resolve_flags = region->flags;
   }
   if (region == NULL)
      return E_INVALIDARG;
   if (fail_cmd_resolve_image_hr != S_OK)
      return fail_cmd_resolve_image_hr;
   return S_OK;
}

/* 绑顶点缓冲：起点、个数与前几项的四个数组。 */
static HRESULT
fake_cmd_bind_vertex_buffers(struct d3d12_device *dev, void *cmdbuf,
                             uint32_t first, uint32_t count,
                             void *const *buffers, const uint64_t *offsets,
                             const uint64_t *sizes, const uint64_t *strides)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:bind_vertex_buffers");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->vb_first = first;
      rec->vb_count = count;
      for (uint32_t i = 0;
           i < count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
         rec->buffers[i] = buffers[i];
         rec->vb_offsets[i] = offsets[i];
         rec->vb_sizes[i] = sizes[i];
         rec->vb_strides[i] = strides[i];
      }
   }
   return S_OK;
}

static HRESULT
fake_cmd_bind_index_buffer(struct d3d12_device *dev, void *cmdbuf,
                           void *buffer, uint64_t offset, uint64_t size,
                           uint32_t index_type)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:bind_index_buffer");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->index_buffer = buffer;
      rec->index_offset = offset;
      rec->index_size = size;
      rec->index_type = index_type;
   }
   return S_OK;
}

static HRESULT
fake_cmd_set_topology(struct d3d12_device *dev, void *cmdbuf, uint32_t topology,
                      bool restart_enable)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_topology");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->topology = topology;
      rec->restart_enable = restart_enable;
   }
   return S_OK;
}

/* 设视口：个数与前几项。 */
static HRESULT
fake_cmd_set_viewports(struct d3d12_device *dev, void *cmdbuf, uint32_t count,
                       const struct d3d12_draw_viewport *viewports)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_viewports");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->viewport_count = count;
      for (uint32_t i = 0;
           i < count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
         rec->viewports[i][0] = viewports[i].x;
         rec->viewports[i][1] = viewports[i].y;
         rec->viewports[i][2] = viewports[i].width;
         rec->viewports[i][3] = viewports[i].height;
         rec->viewports[i][4] = viewports[i].min_depth;
         rec->viewports[i][5] = viewports[i].max_depth;
      }
   }
   return S_OK;
}

/* 设裁剪框：个数与前几项。 */
static HRESULT
fake_cmd_set_scissors(struct d3d12_device *dev, void *cmdbuf, uint32_t count,
                      const struct d3d12_draw_scissor *scissors)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_scissors");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->scissor_count = count;
      for (uint32_t i = 0;
           i < count && i < D3D12_FAKE_BACKEND_DRAW_ITEMS; i++) {
         rec->scissors[i][0] = scissors[i].x;
         rec->scissors[i][1] = scissors[i].y;
         rec->scissors[i][2] = scissors[i].width;
         rec->scissors[i][3] = scissors[i].height;
      }
   }
   return S_OK;
}

static HRESULT
fake_cmd_set_blend_constants(struct d3d12_device *dev, void *cmdbuf,
                             const float blend_constants[4])
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_blend_constants");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      memcpy(rec->blend_constants, blend_constants,
             sizeof(rec->blend_constants));
   }
   return S_OK;
}

static HRESULT
fake_cmd_set_depth_bounds(struct d3d12_device *dev, void *cmdbuf,
                          float min_depth_bounds, float max_depth_bounds)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_depth_bounds");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->depth_bounds_min = min_depth_bounds;
      rec->depth_bounds_max = max_depth_bounds;
   }
   return S_OK;
}

static HRESULT
fake_cmd_set_stencil_reference(struct d3d12_device *dev, void *cmdbuf,
                               uint32_t front, uint32_t back)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_stencil_reference");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->stencil_reference_front = front;
      rec->stencil_reference_back = back;
   }
   return S_OK;
}

/* 设深度偏移：开关与三个值照记。 */
static HRESULT
fake_cmd_set_depth_bias(struct d3d12_device *dev, void *cmdbuf,
                        bool depth_bias_enable, float depth_bias_constant,
                        float depth_bias_clamp, float depth_bias_slope)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_depth_bias");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->depth_bias_enable = depth_bias_enable;
      rec->depth_bias_constant = depth_bias_constant;
      rec->depth_bias_clamp = depth_bias_clamp;
      rec->depth_bias_slope = depth_bias_slope;
   }
   return S_OK;
}

static HRESULT
fake_cmd_set_depth_stencil_write(struct d3d12_device *dev, void *cmdbuf,
                                 bool depth_write_enable,
                                 uint32_t stencil_write_mask)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_depth_stencil_write");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->depth_write_enable = depth_write_enable;
      rec->stencil_write_mask = stencil_write_mask;
   }
   return S_OK;
}

/* 非索引绘制：个数、实例数、首顶点与首实例。 */
static HRESULT
fake_cmd_draw(struct d3d12_device *dev, void *cmdbuf, uint32_t vertex_count,
              uint32_t instance_count, uint32_t first_vertex,
              uint32_t first_instance)
{
   struct d3d12_fake_backend_draw_call *rec = fake_draw_record("draw:draw");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->draw_count = vertex_count;
      rec->instance_count = instance_count;
      rec->first = first_vertex;
      rec->first_instance = first_instance;
   }
   return S_OK;
}

/* 带索引绘制：个数、实例数、首索引、顶点偏移与首实例。 */
static HRESULT
fake_cmd_draw_indexed(struct d3d12_device *dev, void *cmdbuf,
                      uint32_t index_count, uint32_t instance_count,
                      uint32_t first_index, int32_t vertex_offset,
                      uint32_t first_instance)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_indexed");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->draw_count = index_count;
      rec->instance_count = instance_count;
      rec->first = first_index;
      rec->vertex_offset = vertex_offset;
      rec->first_instance = first_instance;
   }
   return S_OK;
}

/* 网格绘制：三个方向的组数照记。 */
static HRESULT
fake_cmd_draw_mesh(struct d3d12_device *dev, void *cmdbuf,
                   uint32_t group_count_x, uint32_t group_count_y,
                   uint32_t group_count_z)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_mesh");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->mesh_group_count[0] = group_count_x;
      rec->mesh_group_count[1] = group_count_y;
      rec->mesh_group_count[2] = group_count_z;
   }
   return S_OK;
}

/* 间接网格绘制（不带计数）：参数缓冲与偏移、条数上限与步长照记。 */
static HRESULT
fake_cmd_draw_mesh_indirect(struct d3d12_device *dev, void *cmdbuf,
                            void *buffer, uint64_t offset, uint32_t max_count,
                            uint32_t stride)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_mesh_indirect");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->mesh_indirect_buffer = buffer;
      rec->mesh_indirect_offset = offset;
      rec->mesh_indirect_max_count = max_count;
      rec->mesh_indirect_stride = stride;
   }
   return S_OK;
}

/* 带计数的间接网格绘制：两个缓冲、两个偏移、条数上限与步长照记。 */
static HRESULT
fake_cmd_draw_mesh_indirect_count(struct d3d12_device *dev, void *cmdbuf,
                                  void *buffer, uint64_t offset,
                                  void *count_buffer, uint64_t count_offset,
                                  uint32_t max_count, uint32_t stride)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_mesh_indirect_count");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->mesh_indirect_counted = true;
      rec->mesh_indirect_buffer = buffer;
      rec->mesh_indirect_offset = offset;
      rec->mesh_indirect_count_buffer = count_buffer;
      rec->mesh_indirect_count_offset = count_offset;
      rec->mesh_indirect_max_count = max_count;
      rec->mesh_indirect_stride = stride;
   }
   return S_OK;
}

/* 间接绘制：带索引、两个缓冲与四个取值照记；失败注入照记一条。 */
static HRESULT
fake_cmd_draw_indirect(struct d3d12_device *dev, void *cmdbuf, bool indexed,
                       void *buffer, uint64_t offset, void *count_buffer,
                       uint64_t count_offset, uint32_t max_count, uint32_t stride)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_indirect");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->indirect_indexed = indexed;
      rec->indirect_buffer = buffer;
      rec->indirect_offset = offset;
      rec->indirect_count_buffer = count_buffer;
      rec->indirect_count_offset = count_offset;
      rec->indirect_max_count = max_count;
      rec->indirect_stride = stride;
   }
   return fail_cmd_draw_indirect_hr;
}

/* 改状态的间接绘制：全部入参、条数与补丁表照记；失败注入照记一条。 */
static HRESULT
fake_cmd_draw_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, bool indexed, void *buffer,
   uint64_t offset, uint32_t stride, uint32_t action_offset, uint32_t max_count,
   void *count_buffer, uint64_t count_offset,
   const struct d3d12_istat_desc *desc)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_indirect_state");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->istat_indexed = indexed;
      rec->istat_buffer = buffer;
      rec->istat_offset = offset;
      rec->istat_stride = stride;
      rec->istat_action_offset = action_offset;
      rec->istat_max_count = max_count;
      rec->istat_count_buffer = count_buffer;
      rec->istat_count_offset = count_offset;
      fake_istat_record(&rec->istat, desc);
   }
   return fail_cmd_draw_indirect_state_hr;
}

/* 改状态的间接网格绘制：参数缓冲与偏移、步长、动作偏移、条数上限、计数缓冲与偏移，
 * 以及补丁表照记。网格签名不带顶点与索引缓冲项，istat_indexed 照调用交来的假
 * （前端从不传）。 */
static HRESULT
fake_cmd_draw_mesh_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, void *buffer, uint64_t offset,
   uint32_t stride, uint32_t action_offset, uint32_t max_count,
   void *count_buffer, uint64_t count_offset,
   const struct d3d12_istat_desc *desc)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:draw_mesh_indirect_state");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->istat_buffer = buffer;
      rec->istat_offset = offset;
      rec->istat_stride = stride;
      rec->istat_action_offset = action_offset;
      rec->istat_max_count = max_count;
      rec->istat_count_buffer = count_buffer;
      rec->istat_count_offset = count_offset;
      fake_istat_record(&rec->istat, desc);
   }
   return fail_cmd_draw_mesh_indirect_state_hr;
}

/* 改写属性格式与字节偏移：位置号掩码与按位置号下标的 32 个格式、32 个偏移照记；
 * 失败注入照记一条。 */
static HRESULT
fake_cmd_set_vertex_attribute_formats(struct d3d12_device *dev, void *cmdbuf,
                                      uint32_t location_mask,
                                      const uint32_t *formats,
                                      const uint32_t *offsets)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_vertex_attribute_formats");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->vaf_location_mask = location_mask;
      if (formats != NULL)
         memcpy(rec->vaf_formats, formats, sizeof(rec->vaf_formats));
      if (offsets != NULL)
         memcpy(rec->vaf_offsets, offsets, sizeof(rec->vaf_offsets));
   }
   return fail_cmd_set_vertex_attribute_formats_hr;
}

/* 绑图形各段：五段（顶点管线）或七段（网格管线）的参数照记，着色器指针不解
 * 引用（空外壳、域、几何与片元段是合法的，假后端不模拟着色器对象，传进的指针
 * 由用例自取哨兵值核对）；失败注入照记一条。 */
static HRESULT
fake_cmd_bind_gfx_shaders(struct d3d12_device *dev, void *cmdbuf,
                          void *vertex_shader, void *task_shader,
                          void *mesh_shader, void *hull_shader,
                          void *domain_shader, void *geometry_shader,
                          void *fragment_shader)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:bind_gfx_shaders");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->vertex_shader = vertex_shader;
      rec->task_shader = task_shader;
      rec->mesh_shader = mesh_shader;
      rec->hull_shader = hull_shader;
      rec->domain_shader = domain_shader;
      rec->geometry_shader = geometry_shader;
      rec->fragment_shader = fragment_shader;
   }
   if (fail_cmd_bind_gfx_shaders_hr != S_OK) {
      if (fail_cmd_bind_gfx_shaders_after > 0)
         fail_cmd_bind_gfx_shaders_after--;
      else
         return fail_cmd_bind_gfx_shaders_hr;
   }
   return S_OK;
}

/* 设补丁控制点数：个数照记；失败注入时返回注入的返回码，记录照记。 */
static HRESULT
fake_cmd_set_patch_control_points(struct d3d12_device *dev, void *cmdbuf,
                                  uint32_t count)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_patch_control_points");

   (void)dev;
   if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->patch_control_points = count;
   }
   return fail_cmd_set_patch_control_points_hr;
}

/* 设图形状态：摘要按指针记（换算处不改它），另记几个标量字段供核对到达的
 * 摘要是用例交下的那一份。整份不解引用，标量按定义读（本文件带
 * d3d12_pipeline_gfx.h 的定义）。视图掩码照记。 */
static HRESULT
fake_cmd_set_gfx_state(struct d3d12_device *dev, void *cmdbuf,
                       const struct d3d12_pipeline_gfx_info *info,
                       uint32_t view_mask)
{
   struct d3d12_fake_backend_draw_call *rec =
      fake_draw_record("draw:set_gfx_state");

   (void)dev;
   if (rec != NULL && info != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->gfx_info = info;
      rec->gfx_render_target_count = info->render_target_count;
      rec->gfx_sample_count = info->sample_count;
      rec->gfx_topology_type = info->topology_type;
      rec->gfx_has_pixel = info->has_pixel;
      rec->gfx_view_mask = view_mask;
   } else if (rec != NULL) {
      rec->cmdbuf = cmdbuf;
      rec->gfx_view_mask = view_mask;
   }
   return S_OK;
}

/* 命令子表（各子表头见 d3d12_device_backend.h 主表里子表指针前的说明）。用例要
 * 改子表里的一项时，先拷主表、再拷子表，改子表的拷贝，最后把主表拷贝的子表指针
 * 指向它（tests 里 fail_cmd 一类的写法）。假 shader 子表只有 7 项：没有
 * shader_cache_info、gfx_shader_cache_info 与 gfx_shader_pair_interface。cmd、
 * present、shader、rt、sparse 五个 const 子表在各族文件里
 * （d3d12_fake_backend_cmd.c、_queue.c、_shader.c、_raytrace.c、_sparse.c），
 * 去掉了 static 供核心主表引用；video 子表在 d3d12_fake_backend_video.c（不是
 * const）。 */
const struct d3d12_cmd_backend d3d12_fake_cmd_backend = {
   .cmd_bind_heap_sets = fake_cmd_bind_heap_sets,
   .cmd_push_root = fake_cmd_push_root,
   .cmd_pool_create = fake_cmd_pool_create,
   .cmd_pool_reset = fake_cmd_pool_reset,
   .cmd_pool_destroy = fake_cmd_pool_destroy,
   .cmdbuf_acquire = fake_cmdbuf_acquire,
   .cmdbuf_end = fake_cmdbuf_end,
   .cmd_barrier = fake_cmd_barrier,
   .cmd_copy_buffer = fake_cmd_copy_buffer,
   .cmd_update_buffer = fake_cmd_update_buffer,
   .cmd_fill_buffer = fake_cmd_fill_buffer,
   .cmd_write_timestamp = fake_cmd_write_timestamp,
   .cmd_begin_query = fake_cmd_begin_query,
   .cmd_end_query = fake_cmd_end_query,
   .cmd_copy_query_results = fake_cmd_copy_query_results,
   .cmd_bind_compute_shader = fake_cmd_bind_compute_shader,
   .cmd_dispatch = fake_cmd_dispatch,
   .cmd_dispatch_indirect = fake_cmd_dispatch_indirect,
   .cmd_dispatch_indirect_state = fake_cmd_dispatch_indirect_state,
   .cmd_set_predicate = fake_cmd_set_predicate,
   .cmd_set_forced_sample_count = fake_cmd_set_forced_sample_count,
   .cmd_bind_xfb_buffers = fake_cmd_bind_xfb_buffers,
   .cmd_begin_xfb = fake_cmd_begin_xfb,
   .cmd_end_xfb = fake_cmd_end_xfb,
   .cmd_begin_rendering = fake_cmd_begin_rendering,
   .cmd_end_rendering = fake_cmd_end_rendering,
   .cmd_clear_attachments = fake_cmd_clear_attachments,
   .cmd_clear_color_image = fake_cmd_clear_color_image,
   .cmd_copy_image_to_buffer = fake_cmd_copy_image_to_buffer,
   .cmd_copy_buffer_to_image = fake_cmd_copy_buffer_to_image,
   .cmd_copy_image = fake_cmd_copy_image,
   .cmd_bind_vertex_buffers = fake_cmd_bind_vertex_buffers,
   .cmd_bind_index_buffer = fake_cmd_bind_index_buffer,
   .cmd_set_topology = fake_cmd_set_topology,
   .cmd_set_patch_control_points = fake_cmd_set_patch_control_points,
   .cmd_set_viewports = fake_cmd_set_viewports,
   .cmd_set_scissors = fake_cmd_set_scissors,
   .cmd_set_blend_constants = fake_cmd_set_blend_constants,
   .cmd_set_depth_bounds = fake_cmd_set_depth_bounds,
   .cmd_set_stencil_reference = fake_cmd_set_stencil_reference,
   .cmd_set_depth_bias = fake_cmd_set_depth_bias,
   .cmd_set_depth_stencil_write = fake_cmd_set_depth_stencil_write,
   .cmd_draw = fake_cmd_draw,
   .cmd_draw_indexed = fake_cmd_draw_indexed,
   .cmd_draw_mesh = fake_cmd_draw_mesh,
   .cmd_draw_mesh_indirect = fake_cmd_draw_mesh_indirect,
   .cmd_draw_mesh_indirect_count = fake_cmd_draw_mesh_indirect_count,
   .cmd_bind_gfx_shaders = fake_cmd_bind_gfx_shaders,
   .cmd_set_gfx_state = fake_cmd_set_gfx_state,
   .cmd_resolve_image = fake_cmd_resolve_image,
   .cmd_draw_indirect = fake_cmd_draw_indirect,
   .cmd_draw_indirect_state = fake_cmd_draw_indirect_state,
   .cmd_draw_mesh_indirect_state = fake_cmd_draw_mesh_indirect_state,
   .cmd_set_vertex_attribute_formats = fake_cmd_set_vertex_attribute_formats,
};

/* 命令记录里属于这一次提交的命令缓冲、还没交出的各条记下交出的队列。
 * 由队列族的提交路径（d3d12_fake_backend_queue.c）在持 queue_lock 时调用。 */
void
d3d12_fake_cmd_mark_submitted(void *queue, void *const *cmdbufs, uint32_t count)
{
   if (cmdbufs != NULL) {
      int n = cmd_call_count < D3D12_FAKE_BACKEND_CMD_CALLS
                 ? cmd_call_count
                 : D3D12_FAKE_BACKEND_CMD_CALLS;

      for (int c = 0; c < n; c++) {
         if (cmd_calls[c].submit_queue != NULL || cmd_calls[c].cmdbuf == NULL)
            continue;
         for (uint32_t i = 0; i < count; i++) {
            if (cmdbufs[i] == cmd_calls[c].cmdbuf) {
               cmd_calls[c].submit_queue = queue;
               break;
            }
         }
      }
   }
}

void
d3d12_fake_cmd_clear_calls(void)
{
   cmd_call_count = 0;
   cmd_last_forced_sample_count = 0;
   draw_call_count = 0;
}

void
d3d12_fake_cmd_reset(void)
{
   bind_call_count = 0;
   heap_set_create_calls = 0;
   fail_heap_set_create_nth = 0;
   fail_heap_set_create_hr = S_OK;
   cmd_call_count = 0;
   cmd_last_forced_sample_count = 0;
   cmd_present_order_calls = 0;
   fail_cmd_present_order_hr = S_OK;
   fail_cmd_pool_create_hr = S_OK;
   fail_cmdbuf_acquire_hr = S_OK;
   fail_cmd_barrier_hr = S_OK;
   fail_query_pool_create_hr = S_OK;
   fail_query_pool_reset_hr = S_OK;
   fail_cmd_begin_query_hr = S_OK;
   fail_cmd_end_query_hr = S_OK;
   fail_cmd_set_predicate_hr = S_OK;
   fail_cmd_bind_xfb_buffers_hr = S_OK;
   fail_cmd_begin_xfb_hr = S_OK;
   fail_cmd_end_xfb_hr = S_OK;
   draw_call_count = 0;
   fail_cmd_begin_rendering_hr = S_OK;
   fail_cmd_set_patch_control_points_hr = S_OK;
   fail_cmd_copy_image_to_buffer_hr = S_OK;
   fail_cmd_copy_buffer_to_image_hr = S_OK;
   fail_cmd_copy_image_hr = S_OK;
   fail_cmd_resolve_image_hr = S_OK;
   fail_cmd_draw_indirect_state_hr = S_OK;
   fail_cmd_draw_mesh_indirect_state_hr = S_OK;
   fail_cmd_bind_gfx_shaders_hr = S_OK;
   fail_cmd_bind_gfx_shaders_after = 0;
   fail_cmd_dispatch_indirect_state_hr = S_OK;
   fail_cmd_trace_rays_indirect_state_hr = S_OK;
   fail_cmd_set_vertex_attribute_formats_hr = S_OK;
}

void
d3d12_fake_backend_fail_heap_set_create(int nth, long hr)
{
   fail_heap_set_create_nth = nth;
   fail_heap_set_create_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_pool_create(long hr)
{
   fail_cmd_pool_create_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmdbuf_acquire(long hr)
{
   fail_cmdbuf_acquire_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_barrier(long hr)
{
   fail_cmd_barrier_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_query_pool_create(long hr)
{
   fail_query_pool_create_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_query_pool_reset(long hr)
{
   fail_query_pool_reset_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_begin_query(long hr)
{
   fail_cmd_begin_query_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_end_query(long hr)
{
   fail_cmd_end_query_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_set_predicate(long hr)
{
   fail_cmd_set_predicate_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_present_order(long hr)
{
   fail_cmd_present_order_hr = (HRESULT)hr;
}

int
d3d12_fake_backend_present_order_calls(void)
{
   return cmd_present_order_calls;
}

void
d3d12_fake_backend_fail_cmd_bind_xfb_buffers(long hr)
{
   fail_cmd_bind_xfb_buffers_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_begin_xfb(long hr)
{
   fail_cmd_begin_xfb_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_end_xfb(long hr)
{
   fail_cmd_end_xfb_hr = (HRESULT)hr;
}

int
d3d12_fake_backend_bind_call_count(void)
{
   return bind_call_count;
}

const struct d3d12_fake_backend_bind_call *
d3d12_fake_backend_bind_call(int i)
{
   if (i < 0 || i >= bind_call_count || i >= D3D12_FAKE_BACKEND_BIND_CALLS)
      return NULL;
   return &bind_calls[i];
}

int
d3d12_fake_backend_cmd_call_count(void)
{
   return cmd_call_count;
}

const struct d3d12_fake_backend_cmd_call *
d3d12_fake_backend_cmd_call(int i)
{
   if (i < 0 || i >= cmd_call_count || i >= D3D12_FAKE_BACKEND_CMD_CALLS)
      return NULL;
   return &cmd_calls[i];
}

uint32_t
d3d12_fake_backend_last_forced_sample_count(void)
{
   return cmd_last_forced_sample_count;
}

void
d3d12_fake_backend_fail_cmd_begin_rendering(long hr)
{
   fail_cmd_begin_rendering_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_copy_image_to_buffer(long hr)
{
   fail_cmd_copy_image_to_buffer_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_copy_buffer_to_image(long hr)
{
   fail_cmd_copy_buffer_to_image_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_copy_image(long hr)
{
   fail_cmd_copy_image_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_set_patch_control_points(long hr)
{
   fail_cmd_set_patch_control_points_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_resolve_image(long hr)
{
   fail_cmd_resolve_image_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_draw_indirect(long hr)
{
   fail_cmd_draw_indirect_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_draw_indirect_state(long hr)
{
   fail_cmd_draw_indirect_state_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_draw_mesh_indirect_state(long hr)
{
   fail_cmd_draw_mesh_indirect_state_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_bind_gfx_shaders(int ok_calls, long hr)
{
   fail_cmd_bind_gfx_shaders_after = ok_calls;
   fail_cmd_bind_gfx_shaders_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_dispatch_indirect_state(long hr)
{
   fail_cmd_dispatch_indirect_state_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_trace_rays_indirect_state(long hr)
{
   fail_cmd_trace_rays_indirect_state_hr = (HRESULT)hr;
}

void
d3d12_fake_backend_fail_cmd_set_vertex_attribute_formats(long hr)
{
   fail_cmd_set_vertex_attribute_formats_hr = (HRESULT)hr;
}

int
d3d12_fake_backend_draw_call_count(void)
{
   return draw_call_count;
}

const struct d3d12_fake_backend_draw_call *
d3d12_fake_backend_draw_call(int i)
{
   if (i < 0 || i >= draw_call_count || i >= D3D12_FAKE_BACKEND_DRAW_CALLS)
      return NULL;
   return &draw_calls[i];
}

