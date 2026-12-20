/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 页表更新（平铺资源的 GPU 地址更新）的 PC 单测（meson test，仅 x64 host）。
 * 用真的 pan_wddm_kmod.c / pan_kmod.c（链 libpankmod_lib），传输层换成下面
 * 这张假表。假表的更新入口按两条路的形状记录调用：回调路（hcontext 是
 * 32 位组 id，xport 再按组 id 查表换成运行时 HANDLE）与 KMT 路（hcontext
 * 是 32 位上下文句柄），两者都只有一个中立参数结构，区别由记录字段核对。
 * 两种传输的 hcontext 都是 32 位值，回调路的取值为 1～64。退回立即映射时
 * 用假 Map / MakeResident / WaitForSynchronizationObjectFromCpu。
 *
 * 输入按开发板实测与 kmtsmoke -UpdateVa 的实际形态：
 *   - GPU 号 0xa8670005、纹理特性 0xc1ffff9e（开发板实测，rk3588gpu-win/docs/d3d11/
 *     feature-level/formats/README.md）；
 *   - updva_map：预留 1 MiB，分配的第 2 个 64 KiB 映到预留的第 3 个 64 KiB；
 *   - updva_rows：64 KiB 分 8 段，每段 8 KiB，行距 1 MiB；
 *   - updva_repeat：64 KiB 分配重复映到 512 KiB；
 *   - 栅栏值先由渲染上下文信号到 N，更新完成后分页上下文推进到 N+1。
 *
 * 覆盖：两路各自成功与失败、回调为空、回错时退路、128 项边界（127/128/129）、
 * 按段组、重复块映射、栅栏次序（N 之后执行、N+1 之后下一批）、DoNotWait 与
 * 只排队不在 CPU 上等两种模式、非法参数与表外取值、主路径在交出之前驻留映射项
 * 引用的分配。验证记录见 rk3588gpu-win/docs/d3d11/optional/tile-gpuva/testing.md。
 * 文档：UMC-KMOD-DEV
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/macros.h"

#include "rk3588gpu_uapi.h"
#include "rk3588gpu_wddm.h"

#include "pan_kmod.h"
#include "pan_wddm_kmod.h"
#include "pan_wddm_xport.h"

/* 开发板实测值 */
#define BOARD_GPU_ID            0xa8670005u
#define BOARD_TEXTURE_FEATURES  0xc1ffff9eu

/* 上下文句柄：回调路是 xport 的 32 位组 id（1～64，取第 3 个槽），KMT 路
 * 是 32 位 D3DKMT 上下文句柄。传输层收到的都是 32 位值。 */
#define CB_HCONTEXT   3u
#define CB_MAX_GROUP  64u
#define KMT_HCONTEXT  7u

/* 渲染上下文的监视栅栏与 VM 分页队列的栅栏 */
#define RENDER_FENCE_HANDLE  0x9001u
#define PAGING_FENCE_HANDLE  0x9002u

#define LUID_CASE  0x0000000100000002ull
#define SEG_BASE   0x10000000ull

#define PAGE       4096ull
#define BLOCK      0x10000ull   /* 一个平铺块 = 64 KiB */

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 假传输表 ----------------------------------------------------------- */

#define FAKE_MAX_UPDATE_CALLS  8u
#define FAKE_MAX_OPS           160u
#define FAKE_MAX_MAPS          64u
#define FAKE_MAX_EVENTS        64u

enum fake_event_type {
   FAKE_EV_UPDATE = 0,
   FAKE_EV_WAIT_RENDER,
   FAKE_EV_WAIT_PAGING,
};

struct fake_event {
   enum fake_event_type type;
   uint64_t value;
};

struct fake_update_rec {
   uint64_t fence;
   uint32_t count;
   bool do_not_wait;   /* 交给传输层的 Flags.DoNotWait */
};

struct fake_op_rec {
   uint32_t type;
   uint64_t base;
   uint64_t size;
   uint64_t offset;
   uint64_t alloc_size;
   uint64_t source;
   uint32_t handle;
};

struct fake_map_rec {
   uint64_t base;
   uint64_t size;
   uint64_t offset;
   uint32_t handle;
   bool noaccess;
};

struct fake {
   /* 两条路各用一个入口，两者都走下面的公共记录 */
   bool kmt_route;
   bool hcontext_shape_ok;

   /* 可编程 */
   NTSTATUS update_nt;        /* 更新入口失败时回的状态码 */
   NTSTATUS resident_nt;       /* MakeResident 回的状态码，0 = 成功 */
   unsigned fail_at_call;      /* 第几次调用失败（1 起），0 = 一直成功 */
   bool advance_on_update;     /* 更新成功时把栅栏推进到 FenceValue+1 */

   /* 记录 */
   unsigned update_calls;
   unsigned map_calls;
   unsigned noaccess_calls;
   unsigned resident_calls;
   unsigned wait_calls;
   struct fake_update_rec upd[FAKE_MAX_UPDATE_CALLS];
   struct fake_op_rec ops[FAKE_MAX_OPS];
   unsigned op_n;
   struct fake_map_rec maps[FAKE_MAX_MAPS];
   unsigned map_n;
   struct fake_event ev[FAKE_MAX_EVENTS];
   unsigned ev_n;
};

static struct fake F;
static struct pan_wddm_xport xp;
static uint64_t render_mem;
static uint64_t paging_mem;
static uint64_t paging_seq;

static void
ev_add(enum fake_event_type type, uint64_t value)
{
   if (F.ev_n < FAKE_MAX_EVENTS) {
      F.ev[F.ev_n].type = type;
      F.ev[F.ev_n].value = value;
      F.ev_n++;
   }
}

static void
reset_fake(void)
{
   memset(&F, 0, sizeof(F));
   render_mem = 0;
   paging_mem = 0;
   paging_seq = 0;
}

/* DEV_QUERY 四类：GPU_INFO 填开发板实测值，其余回全 0。四类都回成功，设备
 * 才建得出来。 */
static NTSTATUS
fake_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   rkgpu_esc_hdr *h = (rkgpu_esc_hdr *)args->pPrivateDriverData;

   (void)ctx;
   (void)hcontext;
   if (h && h->code == RKGPU_ESC_PANTHOR_DEV_QUERY) {
      struct rkgpu_panthor_dev_query *q =
         (struct rkgpu_panthor_dev_query *)((uint8_t *)h +
                                            RKGPU_ESC_ARGS_OFFSET);
      uint8_t *out = (uint8_t *)h + q->pointer;

      if (q->type == RKGPU_PANTHOR_DEV_QUERY_GPU_INFO) {
         struct rkgpu_panthor_gpu_info info;

         memset(&info, 0, sizeof(info));
         info.gpu_id = BOARD_GPU_ID;
         info.texture_features[0] = BOARD_TEXTURE_FEATURES;
         memcpy(out, &info, MIN2(q->size, sizeof(info)));
      } else {
         memset(out, 0, q->size);
      }
   }
   return 0;
}

static NTSTATUS
fake_create_paging_queue(void *ctx, D3DKMT_CREATEPAGINGQUEUE *args)
{
   (void)ctx;
   args->hPagingQueue = 0x51;
   args->hSyncObject = PAGING_FENCE_HANDLE;
   args->FenceValueCPUVirtualAddress = &paging_mem;
   return 0;
}

static NTSTATUS
fake_destroy_paging_queue(void *ctx, D3DDDI_DESTROYPAGINGQUEUE *args)
{
   (void)ctx;
   (void)args;
   return 0;
}

static D3DKMT_HANDLE fake_next_alloc = 0x9100;

static NTSTATUS
fake_create_allocation2(void *ctx, D3DKMT_CREATEALLOCATION *args)
{
   (void)ctx;
   for (UINT i = 0; i < args->NumAllocations; i++)
      args->pAllocationInfo2[i].hAllocation = fake_next_alloc++;
   return 0;
}

static NTSTATUS
fake_destroy_allocation2(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                         uint64_t h_rt_resource)
{
   (void)ctx;
   (void)args;
   (void)h_rt_resource;
   return 0;
}

static NTSTATUS
fake_unlock2(void *ctx, D3DKMT_UNLOCK2 *args)
{
   (void)ctx;
   (void)args;
   return 0;
}

/* 立即映射（退路）：记下映射的地址、分配与保护；分页点按调用次序递增。 */
static NTSTATUS
fake_map_gpu_virtual_address(void *ctx, D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
   struct fake *f = ctx;

   if (f->map_n < FAKE_MAX_MAPS) {
      struct fake_map_rec *m = &f->maps[f->map_n];

      m->base = args->BaseAddress;
      m->size = (uint64_t)args->SizeInPages * PAGE;
      m->offset = (uint64_t)args->OffsetInPages * PAGE;
      m->handle = (uint32_t)args->hAllocation;
      m->noaccess = args->Protection.NoAccess != 0;
      f->map_n++;
   }
   if (args->Protection.NoAccess)
      f->noaccess_calls++;
   else
      f->map_calls++;

   args->VirtualAddress = args->BaseAddress;
   args->PagingFenceValue = ++paging_seq;
   return 0;
}

static NTSTATUS
fake_free_gpu_virtual_address(void *ctx, D3DKMT_FREEGPUVIRTUALADDRESS *args)
{
   (void)ctx;
   (void)args;
   return 0;
}

/* 给 VA 窗预留一个假的接受口：只接受 4 GiB 对齐的 4 GiB 整窗，原样回填。只在
 * test_update_va_in_data_window 用例里挂上，不影响其它用例的 xp 形状 */
static NTSTATUS
fake_reserve_gpu_virtual_address(void *ctx,
                                 D3DDDI_RESERVEGPUVIRTUALADDRESS *args)
{
   (void)ctx;
   if (!args->BaseAddress || (args->BaseAddress & 0xffffffffull) != 0 ||
       args->Size != 0x100000000ull)
      return (NTSTATUS)0xC0000001L;
   args->VirtualAddress = args->BaseAddress;
   return 0;
}

static NTSTATUS
fake_make_resident(void *ctx, D3DDDI_MAKERESIDENT *args)
{
   struct fake *f = ctx;

   f->resident_calls++;
   if (f->resident_nt != 0)
      return f->resident_nt;
   args->PagingFenceValue = ++paging_seq;
   return 0;
}

/* CPU 等：按对象句柄把假栅栏推进到请求值，并记录次序。渲染栅栏的等是
 * "页表更新排在 N 之后"的那一步；分页栅栏的等是立即映射后的那一步。 */
static NTSTATUS
fake_wait_from_cpu(void *ctx,
                   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   struct fake *f = ctx;

   f->wait_calls++;
   for (UINT i = 0; i < args->ObjectCount; i++) {
      const uint64_t value = args->FenceValueArray[i];

      if (args->ObjectHandleArray[i] == RENDER_FENCE_HANDLE) {
         ev_add(FAKE_EV_WAIT_RENDER, value);
         if (render_mem < value)
            render_mem = value;
      } else if (args->ObjectHandleArray[i] == PAGING_FENCE_HANDLE) {
         ev_add(FAKE_EV_WAIT_PAGING, value);
         if (paging_mem < value)
            paging_mem = value;
      }
   }
   /* 栅栏已推进到请求值，等待即已满足：与内核相同，置位调用方交下的异步事件。
    * 不置位时共享代码要等满一个等待分段（100 ms）才复查栅栏。 */
   if (args->hAsyncEvent != NULL)
      SetEvent(args->hAsyncEvent);
   return 0;
}

static NTSTATUS
fake_update_common(void *ctx, const struct pan_wddm_update_va_args *args)
{
   struct fake *f = ctx;
   const unsigned call = ++f->update_calls;

   /* 两条路传给传输层的都是 32 位值；回调路的组 id 还要在 1～64 内。 */
   f->hcontext_shape_ok =
      args->hcontext <= UINT32_MAX &&
      (f->kmt_route || args->hcontext <= CB_MAX_GROUP);

   if (call <= FAKE_MAX_UPDATE_CALLS) {
      f->upd[call - 1].fence = args->fence_value;
      f->upd[call - 1].count = args->op_count;
      f->upd[call - 1].do_not_wait = args->do_not_wait;
   }
   ev_add(FAKE_EV_UPDATE, args->fence_value);

   for (uint32_t i = 0; i < args->op_count && f->op_n < FAKE_MAX_OPS; i++) {
      const struct pan_kmod_va_update_op *op = &args->ops[i];
      struct fake_op_rec *r = &f->ops[f->op_n++];

      r->type = (uint32_t)op->type;
      r->base = op->va.start;
      r->size = op->va.size;
      if (op->type == PAN_KMOD_VA_UPDATE_MAP ||
          op->type == PAN_KMOD_VA_UPDATE_MAP_PROTECT) {
         r->handle = op->map.bo ? op->map.bo->handle : 0;
         r->offset = op->map.offset;
         r->alloc_size = op->map.alloc_size;
      } else if (op->type == PAN_KMOD_VA_UPDATE_COPY) {
         r->source = op->copy.source;
      }
   }

   if (f->fail_at_call == call)
      return f->update_nt;

   if (f->advance_on_update)
      render_mem = args->fence_value + 1;
   return 0;
}

static NTSTATUS
fake_update_cb(void *ctx, const struct pan_wddm_update_va_args *args)
{
   return fake_update_common(ctx, args);
}

static NTSTATUS
fake_update_kmt(void *ctx, const struct pan_wddm_update_va_args *args)
{
   return fake_update_common(ctx, args);
}

static void
xp_fill(bool with_update, bool kmt_route)
{
   memset(&xp, 0, sizeof(xp));
   F.kmt_route = kmt_route;
   xp.escape = fake_escape;
   xp.create_paging_queue = fake_create_paging_queue;
   xp.destroy_paging_queue = fake_destroy_paging_queue;
   xp.create_allocation2 = fake_create_allocation2;
   xp.destroy_allocation2 = fake_destroy_allocation2;
   xp.unlock2 = fake_unlock2;
   xp.map_gpu_virtual_address = fake_map_gpu_virtual_address;
   xp.free_gpu_virtual_address = fake_free_gpu_virtual_address;
   xp.make_resident = fake_make_resident;
   xp.wait_for_synchronization_object_from_cpu = fake_wait_from_cpu;
   xp.update_gpu_virtual_address = with_update
                                      ? (kmt_route ? fake_update_kmt
                                                   : fake_update_cb)
                                      : NULL;
}

static void *
test_zalloc(const struct pan_kmod_allocator *a, size_t size, bool transient)
{
   (void)a;
   (void)transient;
   return calloc(1, size);
}

static void
test_free(const struct pan_kmod_allocator *a, void *ptr)
{
   (void)a;
   free(ptr);
}

static const struct pan_kmod_allocator test_allocator = {
   .zalloc = test_zalloc,
   .free = test_free,
};

struct test_dev {
   struct pan_kmod_dev *dev;
   struct pan_kmod_vm *vm;
};

static bool
open_test_dev(struct test_dev *t, bool with_update, bool kmt_route)
{
   memset(t, 0, sizeof(*t));

   xp_fill(with_update, kmt_route);
   t->dev = pan_wddm_kmod_dev_create_with_xport(&xp, &F, 0, 0, LUID_CASE, 0,
                                                &test_allocator);
   if (!t->dev)
      return false;

   t->vm = pan_kmod_vm_create(t->dev, 0, 0, 0);
   return t->vm != NULL;
}

static void
close_test_dev(struct test_dev *t)
{
   if (t->vm)
      pan_kmod_vm_destroy(t->vm);
   if (t->dev)
      pan_kmod_dev_destroy(t->dev);
   memset(t, 0, sizeof(*t));
}

/* 一批一操作（MAP）的更新参数。hAllocationSize 为 0 时按整段映射。 */
static void
set_map_update(struct pan_kmod_va_update *u, struct pan_kmod_va_update_op *op,
               struct pan_kmod_va_range segment, uint64_t base, uint64_t size,
               struct pan_kmod_bo *bo, uint64_t offset, uint64_t alloc_size,
               uint64_t fence_value, uint64_t hcontext, bool do_not_wait)
{
   memset(u, 0, sizeof(*u));
   memset(op, 0, sizeof(*op));
   op->type = PAN_KMOD_VA_UPDATE_MAP;
   op->va.start = base;
   op->va.size = size;
   op->map.bo = bo;
   op->map.offset = offset;
   op->map.alloc_size = alloc_size;

   u->ops = op;
   u->op_count = 1;
   u->segment = segment;
   u->hcontext = hcontext;
   u->fence_handle = RENDER_FENCE_HANDLE;
   u->fence_value = fence_value;
   u->fence_cpu_va = &render_mem;
   u->do_not_wait = do_not_wait;
}

/* ---- 用例 --------------------------------------------------------------- */

/* 0. 设备属性用开发板实测值；两张真实传输表都接上了页表更新入口。 */
static void
test_tables_and_props(void)
{
   struct test_dev t;

   reset_fake();
   CHECK(open_test_dev(&t, true, false));
   if (!t.dev)
      return;
   CHECK(t.dev->props.gpu_id == BOARD_GPU_ID);
   CHECK(t.dev->props.texture_features[0] == BOARD_TEXTURE_FEATURES);
   CHECK(pan_wddm_xport_kmt.update_gpu_virtual_address != NULL);
   CHECK(pan_wddm_xport_d3dddi.update_gpu_virtual_address != NULL);
   close_test_dev(&t);
}

/* 1. 回调路成功：updva_map 的形状（分配第 2 块映到预留第 3 块），完成栅栏
 * 推进到 N+1。 */
static void
test_cb_map_success(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op op;
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 0x100000 };
   uint64_t done = 0;

   reset_fake();
   CHECK(open_test_dev(&t, true, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, 2 * BLOCK,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   set_map_update(&u, &op, seg, SEG_BASE + 2 * BLOCK, BLOCK, bo, BLOCK, BLOCK,
                  5, CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 6);
   CHECK(F.update_calls == 1);
   CHECK(F.hcontext_shape_ok);
   CHECK(F.upd[0].fence == 5 && F.upd[0].count == 1);
   CHECK(F.ops[0].base == SEG_BASE + 2 * BLOCK);
   CHECK(F.ops[0].size == BLOCK && F.ops[0].offset == BLOCK);
   CHECK(F.ops[0].alloc_size == BLOCK);
   CHECK(F.ev_n >= 2);
   CHECK(F.ev[0].type == FAKE_EV_UPDATE && F.ev[0].value == 5);
   CHECK(F.ev[1].type == FAKE_EV_WAIT_RENDER && F.ev[1].value == 6);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 2. KMT 路成功：updva_rows 的形状（8 段 8 KiB，行距 1 MiB），hcontext 是
 * 32 位句柄。 */
static void
test_kmt_rows_success(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op ops[8];
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 8 * 0x100000ull };
   uint64_t done = 0;

   reset_fake();
   CHECK(open_test_dev(&t, true, true));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, BLOCK,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   memset(&u, 0, sizeof(u));
   for (unsigned i = 0; i < 8; i++) {
      memset(&ops[i], 0, sizeof(ops[i]));
      ops[i].type = PAN_KMOD_VA_UPDATE_MAP;
      ops[i].va.start = SEG_BASE + i * 0x100000ull;
      ops[i].va.size = 0x2000;
      ops[i].map.bo = bo;
      ops[i].map.offset = i * 0x2000;
   }
   u.ops = ops;
   u.op_count = 8;
   u.segment = seg;
   u.hcontext = KMT_HCONTEXT;
   u.fence_handle = RENDER_FENCE_HANDLE;
   u.fence_value = 5;
   u.fence_cpu_va = &render_mem;

   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 6);
   CHECK(F.update_calls == 1 && F.hcontext_shape_ok);
   CHECK(F.upd[0].count == 8);
   for (unsigned i = 0; i < 8; i++) {
      CHECK(F.ops[i].base == SEG_BASE + i * 0x100000ull);
      CHECK(F.ops[i].size == 0x2000 && F.ops[i].offset == i * 0x2000);
   }

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 3. 回调路失败后退回立即映射：先等渲染栅栏 N（GPU 空闲），映射后等分页
 * 栅栏；完成值仍是 N（立即路径没有 N+1 的分页信号）。 */
static void
test_cb_failure_fallback(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op op;
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 0x100000 };
   uint64_t done = 0;

   reset_fake();
   F.update_nt = (NTSTATUS)0xC0000001L;
   F.fail_at_call = 1;
   CHECK(open_test_dev(&t, true, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, 2 * BLOCK,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   set_map_update(&u, &op, seg, SEG_BASE + 2 * BLOCK, BLOCK, bo, BLOCK, BLOCK,
                  5, CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 5);
   CHECK(F.update_calls == 1);
   CHECK(F.map_calls == 1 && F.resident_calls == 1);
   CHECK(F.maps[0].base == SEG_BASE + 2 * BLOCK);
   CHECK(F.maps[0].size == BLOCK && F.maps[0].offset == BLOCK);
   CHECK(F.maps[0].handle == bo->handle && !F.maps[0].noaccess);
   CHECK(F.ev[0].type == FAKE_EV_UPDATE);
   CHECK(F.ev[1].type == FAKE_EV_WAIT_RENDER && F.ev[1].value == 5);
   CHECK(F.ev[2].type == FAKE_EV_WAIT_PAGING && F.ev[2].value >= 1);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 4. KMT 路失败后退回：一批里的 MAP 与 UNMAP 都按立即路径重放（UNMAP 走
 * NoAccess）。 */
static void
test_kmt_failure_fallback_map_unmap(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op ops[2];
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 0x100000 };
   uint64_t done = 0;

   reset_fake();
   F.update_nt = (NTSTATUS)0xC0000001L;
   F.fail_at_call = 1;
   CHECK(open_test_dev(&t, true, true));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, BLOCK,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   memset(&u, 0, sizeof(u));
   memset(ops, 0, sizeof(ops));
   ops[0].type = PAN_KMOD_VA_UPDATE_MAP;
   ops[0].va.start = SEG_BASE;
   ops[0].va.size = BLOCK;
   ops[0].map.bo = bo;
   ops[1].type = PAN_KMOD_VA_UPDATE_UNMAP;
   ops[1].va.start = SEG_BASE + BLOCK;
   ops[1].va.size = BLOCK;
   ops[1].protect.no_access = 1;
   u.ops = ops;
   u.op_count = 2;
   u.segment = seg;
   u.hcontext = KMT_HCONTEXT;
   u.fence_handle = RENDER_FENCE_HANDLE;
   u.fence_value = 5;
   u.fence_cpu_va = &render_mem;

   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 5);
   CHECK(F.update_calls == 1 && F.hcontext_shape_ok);
   CHECK(F.map_calls == 1 && F.noaccess_calls == 1);
   CHECK(F.maps[0].base == SEG_BASE && F.maps[0].size == BLOCK);
   CHECK(F.maps[1].base == SEG_BASE + BLOCK && F.maps[1].size == BLOCK);
   CHECK(F.maps[1].noaccess);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 5. 回调为空：共享代码直接退回立即映射；Flags.DoNotWait 时无法保证 GPU
 * 空闲，拒绝并写原因。 */
static void
test_missing_callback(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op op;
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 0x100000 };
   uint64_t done = 0;

   reset_fake();
   CHECK(open_test_dev(&t, false, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, BLOCK,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   set_map_update(&u, &op, seg, SEG_BASE, BLOCK, bo, 0, 0, 5,
                  CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 5);
   CHECK(F.update_calls == 0 && F.map_calls == 1);
   CHECK(F.ev[0].type == FAKE_EV_WAIT_RENDER && F.ev[0].value == 5);

   /* DoNotWait：退路要先等 GPU 空闲，不能静默地立即映射 */
   reset_fake();
   set_map_update(&u, &op, seg, SEG_BASE, BLOCK, bo, 0, 0, 5,
                  CB_HCONTEXT, true);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);
   CHECK(F.update_calls == 0 && F.map_calls == 0);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 5b. 退路的立即映射与 vm_bind 一样按驻留归属决定第一次映射驻不驻留：平铺
 * 资源的瓦片池若是运行时的堆（带 PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY 导入），
 * 映射之后不调 MakeResident；kmod 自建的 BO 第一次映射驻留一次，再映射不再
 * 驻留。分配句柄与运行时堆资源句柄取开发板实测的 64 KiB 提交缓冲
 * （0x40000a40、0x195911156A0）。 */
static void
test_fallback_runtime_residency(void)
{
   struct test_dev t;
   struct pan_kmod_bo *rt_bo;
   struct pan_kmod_bo *own_bo;
   struct pan_kmod_va_update_op op;
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 0x100000 };
   uint64_t done = 0;

   reset_fake();
   CHECK(open_test_dev(&t, false, false));
   if (!t.vm)
      return;
   rt_bo = pan_kmod_bo_import_wddm(t.dev, 0x40000a40u, BLOCK, true,
                                   (void *)(uintptr_t)0x195911156A0ull,
                                   PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY);
   own_bo = pan_kmod_bo_alloc(t.dev, NULL, BLOCK, PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(rt_bo != NULL && own_bo != NULL);
   if (rt_bo && own_bo) {
      set_map_update(&u, &op, seg, SEG_BASE, BLOCK, rt_bo, 0, 0, 5,
                     CB_HCONTEXT, false);
      CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
      CHECK(F.map_calls == 1 && F.maps[0].handle == 0x40000a40u);
      CHECK(F.resident_calls == 0);

      set_map_update(&u, &op, seg, SEG_BASE + BLOCK, BLOCK, own_bo, 0, 0, 5,
                     CB_HCONTEXT, false);
      CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
      CHECK(F.map_calls == 2 && F.resident_calls == 1);
      set_map_update(&u, &op, seg, SEG_BASE + 2 * BLOCK, BLOCK, own_bo, 0, 0,
                     5, CB_HCONTEXT, false);
      CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
      CHECK(F.map_calls == 3 && F.resident_calls == 1);
   }
   if (own_bo)
      pan_kmod_bo_put(own_bo);
   if (rt_bo)
      pan_kmod_bo_put(rt_bo);
   close_test_dev(&t);
}

/* 5c. 主路径同样在第一次映射时驻留：页表更新只建映射、不驻留分配，一块从没经
 * vm_bind 映射过的 kmod 自建 BO（PanVK 稀疏绑定的黑洞页就是这种）在交出第一块
 * 之前 MakeResident 一次，分页点（假 MakeResident 回 1）记入 VM 的待等点；同一
 * BO 再更新不再驻留；驻留归运行时的 BO 不驻留；MakeResident 回
 * STATUS_NO_MEMORY 时一块都不交出、返回失败。 */
static void
test_main_path_residency(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo, *bo2, *rt_bo;
   struct pan_kmod_va_update_op op;
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 0x100000 };
   struct pan_wddm_fence pf;
   uint64_t point = 0, done = 0;

   reset_fake();
   CHECK(open_test_dev(&t, true, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, BLOCK,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   bo2 = pan_kmod_bo_alloc(t.dev, NULL, BLOCK,
                           PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                              PAN_KMOD_BO_FLAG_NO_MMAP);
   rt_bo = pan_kmod_bo_import_wddm(t.dev, 0x40000a40u, BLOCK, true,
                                   (void *)(uintptr_t)0x195911156A0ull,
                                   PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY);
   CHECK(bo != NULL && bo2 != NULL && rt_bo != NULL);
   if (bo && bo2 && rt_bo) {
      set_map_update(&u, &op, seg, SEG_BASE, BLOCK, bo, 0, 0, 5, CB_HCONTEXT,
                     false);
      CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
      CHECK(F.update_calls == 1 && F.resident_calls == 1 && F.map_calls == 0);
      CHECK(pan_wddm_kmod_vm_paging_point(t.vm, &pf, &point) && point == 1);

      set_map_update(&u, &op, seg, SEG_BASE + BLOCK, BLOCK, bo, 0, 0, 6,
                     CB_HCONTEXT, false);
      CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
      CHECK(F.update_calls == 2 && F.resident_calls == 1);

      set_map_update(&u, &op, seg, SEG_BASE + 2 * BLOCK, BLOCK, rt_bo, 0, 0,
                     7, CB_HCONTEXT, false);
      CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
      CHECK(F.update_calls == 3 && F.resident_calls == 1);

      F.resident_nt = (NTSTATUS)0xC0000017L;
      set_map_update(&u, &op, seg, SEG_BASE + 3 * BLOCK, BLOCK, bo2, 0, 0, 8,
                     CB_HCONTEXT, false);
      CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);
      CHECK(F.update_calls == 3 && F.resident_calls == 2 && F.map_calls == 0);
      F.resident_nt = 0;
   }
   if (bo)
      pan_kmod_bo_put(bo);
   if (bo2)
      pan_kmod_bo_put(bo2);
   if (rt_bo)
      pan_kmod_bo_put(rt_bo);
   close_test_dev(&t);
}

/* 6. 128 项边界：127/128 一次调用，129 分 128 + 1 两次；第二块在 N+1 之后
 * 才提交，最后等 N+2。 */
static void
test_chunk_boundary(unsigned count, unsigned expected_calls,
                    uint64_t expected_done)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op ops[129];
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, count * PAGE };
   uint64_t done = 0;

   reset_fake();
   CHECK(open_test_dev(&t, true, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, PAGE,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   memset(&u, 0, sizeof(u));
   memset(ops, 0, sizeof(ops));
   for (unsigned i = 0; i < count; i++) {
      ops[i].type = PAN_KMOD_VA_UPDATE_MAP;
      ops[i].va.start = SEG_BASE + i * PAGE;
      ops[i].va.size = PAGE;
      ops[i].map.bo = bo;
   }
   u.ops = ops;
   u.op_count = count;
   u.segment = seg;
   u.hcontext = CB_HCONTEXT;
   u.fence_handle = RENDER_FENCE_HANDLE;
   u.fence_value = 5;
   u.fence_cpu_va = &render_mem;

   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == expected_done);
   CHECK(F.update_calls == expected_calls);
   CHECK(F.upd[0].fence == 5);
   CHECK(F.upd[0].count == (count > 128 ? 128 : count));
   if (expected_calls == 2) {
      CHECK(F.upd[1].fence == 6 && F.upd[1].count == count - 128);
      CHECK(F.ev[0].type == FAKE_EV_UPDATE && F.ev[0].value == 5);
      CHECK(F.ev[1].type == FAKE_EV_WAIT_RENDER && F.ev[1].value == 6);
      CHECK(F.ev[2].type == FAKE_EV_UPDATE && F.ev[2].value == 6);
      CHECK(F.ev[3].type == FAKE_EV_WAIT_RENDER && F.ev[3].value == 7);
   }

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 7. 按段组：目的地址出了段就拒绝，不调更新入口也不调立即映射。COPY 的
 * 源地址要落在 copy_source 段里。未知操作类型按表外取值拒绝。 */
static void
test_segment_grouping(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op ops[2];
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 0x100000 };
   uint64_t done = 0;

   reset_fake();
   CHECK(open_test_dev(&t, true, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, BLOCK,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   /* 第二个目的地址在段外 */
   memset(&u, 0, sizeof(u));
   memset(ops, 0, sizeof(ops));
   ops[0].type = PAN_KMOD_VA_UPDATE_MAP;
   ops[0].va.start = SEG_BASE;
   ops[0].va.size = PAGE;
   ops[0].map.bo = bo;
   ops[1] = ops[0];
   ops[1].va.start = SEG_BASE + 0x200000;
   u.ops = ops;
   u.op_count = 2;
   u.segment = seg;
   u.hcontext = CB_HCONTEXT;
   u.fence_handle = RENDER_FENCE_HANDLE;
   u.fence_value = 5;
   u.fence_cpu_va = &render_mem;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);
   CHECK(F.update_calls == 0 && F.map_calls == 0);

   /* COPY 的源地址在 copy_source 段外 */
   reset_fake();
   memset(&u, 0, sizeof(u));
   memset(ops, 0, sizeof(ops));
   ops[0].type = PAN_KMOD_VA_UPDATE_COPY;
   ops[0].va.start = SEG_BASE;
   ops[0].va.size = PAGE;
   ops[0].copy.source = SEG_BASE + 0x200000;
   u.ops = ops;
   u.op_count = 1;
   u.segment = seg;
   u.copy_source = (struct pan_kmod_va_range){ SEG_BASE + 0x100000, 0x100000 };
   u.hcontext = CB_HCONTEXT;
   u.fence_handle = RENDER_FENCE_HANDLE;
   u.fence_value = 5;
   u.fence_cpu_va = &render_mem;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);
   CHECK(F.update_calls == 0 && F.map_calls == 0);

   /* 表外操作类型 */
   reset_fake();
   ops[0].type = (enum pan_kmod_va_update_type)4;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);
   CHECK(F.update_calls == 0 && F.map_calls == 0);

   /* 负值也是表外取值：不能落进退路的"按 MAP 处理"分支 */
   reset_fake();
   ops[0].type = (enum pan_kmod_va_update_type)-1;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);
   CHECK(F.update_calls == 0 && F.map_calls == 0);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 8. 重复块映射：AllocationSizeInBytes 为 64 KiB、SizeInBytes 为 512 KiB。
 * 回调路原样传这两个字段；退路按 8 个 64 KiB 分别映射到同一分配范围。 */
static void
test_repeat_mapping(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op op;
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 0x80000 };
   uint64_t done = 0;

   reset_fake();
   CHECK(open_test_dev(&t, true, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, BLOCK,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   set_map_update(&u, &op, seg, SEG_BASE, 0x80000, bo, 0, BLOCK, 5,
                  CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 6);
   CHECK(F.update_calls == 1);
   CHECK(F.ops[0].size == 0x80000 && F.ops[0].alloc_size == BLOCK);
   /* 主路径在交出之前驻留了这块 BO */
   CHECK(F.resident_calls == 1);

   /* 退路按重复块分开映射。BO 已在上面的主路径驻留，退路不再驻留 */
   reset_fake();
   F.update_nt = (NTSTATUS)0xC0000001L;
   F.fail_at_call = 1;
   set_map_update(&u, &op, seg, SEG_BASE, 0x80000, bo, 0, BLOCK, 5,
                  CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 5);
   CHECK(F.update_calls == 1 && F.map_calls == 8 && F.resident_calls == 0);
   for (unsigned i = 0; i < 8; i++) {
      CHECK(F.maps[i].base == SEG_BASE + i * BLOCK);
      CHECK(F.maps[i].size == BLOCK && F.maps[i].offset == 0);
      CHECK(F.maps[i].handle == bo->handle);
   }

   /* SizeInBytes 不是 AllocationSizeInBytes 的整数倍：拒绝 */
   reset_fake();
   set_map_update(&u, &op, seg, SEG_BASE, 0x80000, bo, 0, 0x18000, 5,
                  CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);
   CHECK(F.update_calls == 0 && F.map_calls == 0);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 9. COPY：先核中立操作 → SDK 结构的逐字段转换，再核入口的成功与退路。
 * 立即路径拿不到源地址的映射表，退路对 COPY 写原因后拒绝。 */
static void
test_copy(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op op;
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 0x100000 };
   struct pan_kmod_va_range src = { SEG_BASE + 0x100000, 0x100000 };
   D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION ddi;
   uint64_t done = 0;

   /* 中立操作 → D3DDI 结构 */
   memset(&op, 0, sizeof(op));
   op.type = PAN_KMOD_VA_UPDATE_COPY;
   op.va.start = SEG_BASE;
   op.va.size = 0x2000;
   op.copy.source = SEG_BASE + 0x100000;
   pan_wddm_update_va_op_to_ddi(&op, &ddi);
   CHECK(ddi.OperationType == D3DDDI_UPDATEGPUVIRTUALADDRESS_COPY);
   CHECK(ddi.Copy.SourceAddress == SEG_BASE + 0x100000);
   CHECK(ddi.Copy.SizeInBytes == 0x2000);
   CHECK(ddi.Copy.DestAddress == SEG_BASE);

   reset_fake();
   CHECK(open_test_dev(&t, true, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, BLOCK,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   memset(&u, 0, sizeof(u));
   memset(&op, 0, sizeof(op));
   op.type = PAN_KMOD_VA_UPDATE_COPY;
   op.va.start = SEG_BASE;
   op.va.size = BLOCK;
   op.copy.source = SEG_BASE + 0x100000;
   u.ops = &op;
   u.op_count = 1;
   u.segment = seg;
   u.copy_source = src;
   u.hcontext = CB_HCONTEXT;
   u.fence_handle = RENDER_FENCE_HANDLE;
   u.fence_value = 5;
   u.fence_cpu_va = &render_mem;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 6);
   CHECK(F.update_calls == 1);
   CHECK(F.ops[0].type == PAN_KMOD_VA_UPDATE_COPY);
   CHECK(F.ops[0].base == SEG_BASE && F.ops[0].source == SEG_BASE + 0x100000);

   /* 回错后退路重放 COPY：拒绝，且不调立即映射 */
   reset_fake();
   F.update_nt = (NTSTATUS)0xC0000001L;
   F.fail_at_call = 1;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);
   CHECK(F.update_calls == 1 && F.map_calls == 0);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 10. 非法参数与表外取值：每项回 -1，且不调更新入口。 */
static void
test_invalid_args(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op op;
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 0x100000 };
   uint64_t done = 0;

   reset_fake();
   CHECK(open_test_dev(&t, true, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, BLOCK,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   set_map_update(&u, &op, seg, SEG_BASE + 1, BLOCK, bo, 0, 0, 5,
                  CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);

   set_map_update(&u, &op, seg, SEG_BASE, 0, bo, 0, 0, 5, CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);

   set_map_update(&u, &op, seg, SEG_BASE, BLOCK, bo, 1, 0, 5,
                  CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);

   set_map_update(&u, &op, seg, SEG_BASE, BLOCK, bo, 0, 2 * BLOCK, 5,
                  CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);

   /* 分配的偏移加长度超出分配本身（bo 只有一块） */
   set_map_update(&u, &op, seg, SEG_BASE, BLOCK, bo, BLOCK, 0, 5,
                  CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);

   set_map_update(&u, &op, seg, SEG_BASE, BLOCK, NULL, 0, 0, 5,
                  CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);

   /* 负的操作类型按表外取值拒绝，未进具体字段检查 */
   set_map_update(&u, &op, seg, SEG_BASE, BLOCK, bo, 0, 0, 5,
                  CB_HCONTEXT, false);
   op.type = (enum pan_kmod_va_update_type)-1;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);

   set_map_update(&u, &op, seg, SEG_BASE, BLOCK, bo, 0, 0, 5, 0, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);

   u.fence_handle = 0;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);

   u.ops = NULL;
   u.op_count = 1;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);

   /* 完成栅栏回绕：N 加操作数越过 64 位 */
   set_map_update(&u, &op, seg, SEG_BASE, BLOCK, bo, 0, 0, UINT64_MAX,
                  CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);

   /* 空批：不动内核，完成值原样返回 */
   u.ops = &op;
   u.op_count = 0;
   u.hcontext = CB_HCONTEXT;
   u.fence_handle = RENDER_FENCE_HANDLE;
   u.fence_value = 5;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 5);
   CHECK(F.update_calls == 0 && F.map_calls == 0);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 11. DoNotWait：129 项分两次排队，不等待任何栅栏；完成值推进到 N+2。 */
static void
test_do_not_wait(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op ops[129];
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 129 * PAGE };
   uint64_t done = 0;

   reset_fake();
   CHECK(open_test_dev(&t, true, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, PAGE,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   memset(&u, 0, sizeof(u));
   memset(ops, 0, sizeof(ops));
   for (unsigned i = 0; i < 129; i++) {
      ops[i].type = PAN_KMOD_VA_UPDATE_MAP;
      ops[i].va.start = SEG_BASE + i * PAGE;
      ops[i].va.size = PAGE;
      ops[i].map.bo = bo;
   }
   u.ops = ops;
   u.op_count = 129;
   u.segment = seg;
   u.hcontext = CB_HCONTEXT;
   u.fence_handle = RENDER_FENCE_HANDLE;
   u.fence_value = 5;
   u.fence_cpu_va = &render_mem;
   u.do_not_wait = true;

   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 7);
   CHECK(F.update_calls == 2);
   CHECK(F.upd[0].fence == 5 && F.upd[1].fence == 6);
   CHECK(F.upd[0].do_not_wait && F.upd[1].do_not_wait);
   CHECK(F.wait_calls == 0);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 129 项同一块分配、每项 4 KiB 的更新参数（第 11 例与第 11b 例共用）。 */
static void
set_129_update(struct pan_kmod_va_update *u, struct pan_kmod_va_update_op *ops,
               struct pan_kmod_bo *bo, uint64_t fence_value)
{
   memset(u, 0, sizeof(*u));
   memset(ops, 0, sizeof(*ops) * 129);
   for (unsigned i = 0; i < 129; i++) {
      ops[i].type = PAN_KMOD_VA_UPDATE_MAP;
      ops[i].va.start = SEG_BASE + i * PAGE;
      ops[i].va.size = PAGE;
      ops[i].map.bo = bo;
   }
   u->ops = ops;
   u->op_count = 129;
   u->segment = (struct pan_kmod_va_range){ SEG_BASE, 129 * PAGE };
   u->hcontext = CB_HCONTEXT;
   u->fence_handle = RENDER_FENCE_HANDLE;
   u->fence_value = fence_value;
   u->fence_cpu_va = &render_mem;
}

/* 11b. 只排队、不在 CPU 上等（no_cpu_wait）：Flags.DoNotWait 保持 0，系统在
 * GPU 上按 FenceValue 排序；kmod 不调任何 CPU 等待。
 * - 129 项、N = 7：两次调用，FenceValue 依次 7、8，完成点 9；
 * - 1 项、N = 7：一次调用，完成点 8；
 * - 没有更新入口：返回 -1，不退回立即映射，交回的完成点为 7；
 * - 第二块回错：返回 -1，不退回，第一块已排出，交回的完成点为 8；
 * - 与 do_not_wait 同时为真：返回 -1，不调传输。 */
static void
test_no_cpu_wait(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op ops[129];
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 0x100000 };
   uint64_t done = 0;

   reset_fake();
   CHECK(open_test_dev(&t, true, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, PAGE,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   /* 129 项分两块 */
   set_129_update(&u, ops, bo, 7);
   u.no_cpu_wait = true;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 9);
   CHECK(F.update_calls == 2);
   CHECK(F.upd[0].fence == 7 && F.upd[1].fence == 8);
   CHECK(F.upd[0].count == 128 && F.upd[1].count == 1);
   CHECK(!F.upd[0].do_not_wait && !F.upd[1].do_not_wait);
   CHECK(F.wait_calls == 0);
   CHECK(F.map_calls == 0);

   /* 1 项 */
   reset_fake();
   done = 0;
   set_map_update(&u, &ops[0], seg, SEG_BASE, PAGE, bo, 0, 0, 7, CB_HCONTEXT,
                  false);
   u.no_cpu_wait = true;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 8);
   CHECK(F.update_calls == 1);
   CHECK(F.upd[0].fence == 7 && !F.upd[0].do_not_wait);
   CHECK(F.wait_calls == 0);

   /* 第二块回错：第一块已交给传输层，不退回立即映射 */
   reset_fake();
   F.update_nt = (NTSTATUS)0xC0000001L;
   F.fail_at_call = 2;
   set_129_update(&u, ops, bo, 7);
   u.no_cpu_wait = true;
   done = 0;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);
   CHECK(F.update_calls == 2);
   CHECK(F.upd[0].fence == 7 && F.upd[1].fence == 8);
   CHECK(F.map_calls == 0 && F.wait_calls == 0);
   /* 第一块已排出，分页上下文会把栅栏信号到 8：返回 -1 时仍交回 8 */
   CHECK(done == 8);

   /* 与 do_not_wait 同时为真 */
   reset_fake();
   set_map_update(&u, &ops[0], seg, SEG_BASE, PAGE, bo, 0, 0, 7, CB_HCONTEXT,
                  true);
   u.no_cpu_wait = true;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);
   CHECK(F.update_calls == 0 && F.map_calls == 0 && F.wait_calls == 0);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);

   /* 没有更新入口 */
   reset_fake();
   CHECK(open_test_dev(&t, false, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, PAGE,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);
   set_map_update(&u, &ops[0], seg, SEG_BASE, PAGE, bo, 0, 0, 7, CB_HCONTEXT,
                  false);
   u.no_cpu_wait = true;
   done = 0;
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);
   CHECK(F.update_calls == 0 && F.map_calls == 0 && F.wait_calls == 0);
   /* 一块都没排出：交回的完成点等于同步点 */
   CHECK(done == 7);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 12. 部分成功后的退路：第二块更新回错，只对剩下的操作做立即映射；完成值
 * 停在前一块的 N+1。 */
static void
test_partial_fallback(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op ops[129];
   struct pan_kmod_va_update u;
   struct pan_kmod_va_range seg = { SEG_BASE, 129 * PAGE };
   uint64_t done = 0;

   reset_fake();
   F.update_nt = (NTSTATUS)0xC0000001L;
   F.fail_at_call = 2;
   CHECK(open_test_dev(&t, true, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, PAGE,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);

   memset(&u, 0, sizeof(u));
   memset(ops, 0, sizeof(ops));
   for (unsigned i = 0; i < 129; i++) {
      ops[i].type = PAN_KMOD_VA_UPDATE_MAP;
      ops[i].va.start = SEG_BASE + i * PAGE;
      ops[i].va.size = PAGE;
      ops[i].map.bo = bo;
   }
   u.ops = ops;
   u.op_count = 129;
   u.segment = seg;
   u.hcontext = CB_HCONTEXT;
   u.fence_handle = RENDER_FENCE_HANDLE;
   u.fence_value = 5;
   u.fence_cpu_va = &render_mem;

   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 6);
   CHECK(F.update_calls == 2);
   CHECK(F.map_calls == 1);
   CHECK(F.maps[0].base == SEG_BASE + 128 * PAGE);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
}

/* 12b. vm_bind 的 MAP 带 2 GiB 以上的 BO 内偏移（3 GiB 的 BO 里偏移 0x80010000 处
 * 的 64 KiB）：偏移按 64 位传到 Map，OffsetInPages × 4 KiB 仍是 0x80010000。
 * 偏移字段是 32 位 off_t 时这个值变成负数，页数按符号扩展后截断。 */
static void
test_vm_bind_offset_above_2g(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_vm_op op;

   reset_fake();
   CHECK(open_test_dev(&t, true, false));
   if (!t.vm)
      return;
   bo = pan_kmod_bo_alloc(t.dev, NULL, 0xC0000000ull,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);
   if (bo) {
      memset(&op, 0, sizeof(op));
      op.type = PAN_KMOD_VM_OP_TYPE_MAP;
      op.va.start = 0x40000000ull;   /* 显式地址：假 Map 回显请求值 */
      op.va.size = BLOCK;
      op.map.bo = bo;
      op.map.bo_offset = 0x80010000ull;
      CHECK(pan_kmod_vm_bind(t.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
      CHECK(F.map_n == 1);
      CHECK(F.maps[0].offset == 0x80010000ull && F.maps[0].size == BLOCK);
      CHECK(F.maps[0].handle == bo->handle);
      pan_kmod_bo_put(bo);
   }
   close_test_dev(&t);
}

/* 13. 中立操作 → SDK 结构：MAP / MAP_PROTECT / UNMAP 的字段与保护位。 */
static void
test_converter_fields(void)
{
   struct pan_kmod_bo bo = { .handle = 0x4321, .size = BLOCK };
   struct pan_kmod_va_update_op op;
   D3DDDI_UPDATEGPUVIRTUALADDRESS_OPERATION ddi;

   memset(&op, 0, sizeof(op));
   op.type = PAN_KMOD_VA_UPDATE_MAP;
   op.va.start = SEG_BASE;
   op.va.size = BLOCK;
   op.map.bo = &bo;
   op.map.offset = 0x1000;
   op.map.alloc_size = PAGE;
   pan_wddm_update_va_op_to_ddi(&op, &ddi);
   CHECK(ddi.OperationType == D3DDDI_UPDATEGPUVIRTUALADDRESS_MAP);
   CHECK(ddi.Map.BaseAddress == SEG_BASE);
   CHECK(ddi.Map.SizeInBytes == BLOCK);
   CHECK(ddi.Map.hAllocation == 0x4321);
   CHECK(ddi.Map.AllocationOffsetInBytes == 0x1000);
   CHECK(ddi.Map.AllocationSizeInBytes == PAGE);

   /* alloc_size 为 0 表示与 va.size 相同；交给内核的是 va.size，不是 0 */
   op.map.alloc_size = 0;
   pan_wddm_update_va_op_to_ddi(&op, &ddi);
   CHECK(ddi.Map.AllocationSizeInBytes == BLOCK);

   memset(&op, 0, sizeof(op));
   op.type = PAN_KMOD_VA_UPDATE_MAP_PROTECT;
   op.va.start = SEG_BASE;
   op.va.size = BLOCK;
   op.map.bo = &bo;
   op.map.offset = 0x1000;
   op.map.alloc_size = PAGE;
   op.protect.write = 1;
   op.protect.execute = 1;
   op.protect.driver_protection = 0x55;
   pan_wddm_update_va_op_to_ddi(&op, &ddi);
   CHECK(ddi.OperationType == D3DDDI_UPDATEGPUVIRTUALADDRESS_MAP_PROTECT);
   CHECK(ddi.MapProtect.BaseAddress == SEG_BASE);
   CHECK(ddi.MapProtect.SizeInBytes == BLOCK);
   CHECK(ddi.MapProtect.hAllocation == 0x4321);
   CHECK(ddi.MapProtect.AllocationOffsetInBytes == 0x1000);
   CHECK(ddi.MapProtect.AllocationSizeInBytes == PAGE);
   CHECK(ddi.MapProtect.Protection.Write == 1);
   CHECK(ddi.MapProtect.Protection.Execute == 1);
   CHECK(ddi.MapProtect.Protection.Zero == 0);
   CHECK(ddi.MapProtect.Protection.NoAccess == 0);
   CHECK(ddi.MapProtect.DriverProtection == 0x55);

   memset(&op, 0, sizeof(op));
   op.type = PAN_KMOD_VA_UPDATE_UNMAP;
   op.va.start = SEG_BASE;
   op.va.size = BLOCK;
   op.protect.zero = 1;
   op.protect.no_access = 1;
   pan_wddm_update_va_op_to_ddi(&op, &ddi);
   CHECK(ddi.OperationType == D3DDDI_UPDATEGPUVIRTUALADDRESS_UNMAP);
   CHECK(ddi.Unmap.BaseAddress == SEG_BASE);
   CHECK(ddi.Unmap.SizeInBytes == BLOCK);
   CHECK(ddi.Unmap.Protection.Zero == 1);
   CHECK(ddi.Unmap.Protection.NoAccess == 1);
}

/* 按需增配的数据窗（pan_kmod_vm_add_va_window）内的页表更新与 vm_bind：
 * 同一 VM 首窗之外的 4 GiB 数据窗是合法段：update_va 的 segment 取新窗时
 * 校验通过并把操作交给传输层，vm_bind 在新窗里显式映射也通过；段外地址
 * 仍被拒绝（校验不会因数据窗存在而放宽） */
static void
test_update_va_in_data_window(void)
{
   struct test_dev t;
   struct pan_kmod_bo *bo;
   struct pan_kmod_va_update_op op;
   struct pan_kmod_va_update u;
   uint64_t done = 0, ws = 0, wz = 0;

   reset_fake();
   xp_fill(true, false);
   xp.reserve_gpu_virtual_address = fake_reserve_gpu_virtual_address;
   t.dev = pan_wddm_kmod_dev_create_with_xport(&xp, &F, 0, 0, LUID_CASE, 0,
                                               &test_allocator);
   CHECK(t.dev != NULL);
   t.vm = pan_kmod_vm_create(t.dev, 0, 0x100000000ull, 0x100000000ull);
   CHECK(t.vm != NULL);
   if (!t.vm) {
      close_test_dev(&t);
      return;
   }

   CHECK(pan_kmod_vm_add_va_window(t.vm, &ws, &wz) == 0);
   CHECK(ws == 0x200000000ull && wz == 0x100000000ull);

   bo = pan_kmod_bo_alloc(t.dev, NULL, 2 * BLOCK,
                          PAN_KMOD_BO_FLAG_GPU_VA_ONLY |
                             PAN_KMOD_BO_FLAG_NO_MMAP);
   CHECK(bo != NULL);
   if (!bo) {
      close_test_dev(&t);
      return;
   }

   struct pan_kmod_va_range seg = { ws, wz };

   set_map_update(&u, &op, seg, ws + 2 * BLOCK, BLOCK, bo, BLOCK, BLOCK, 5,
                  CB_HCONTEXT, false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == 0);
   CHECK(done == 6 && F.update_calls == 1);
   CHECK(F.ops[0].base == ws + 2 * BLOCK && F.ops[0].size == BLOCK &&
         F.ops[0].offset == BLOCK);

   /* vm_bind 在新窗里的显式映射也接受 */
   struct pan_kmod_vm_op vop = {
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va = { .start = ws + 0x100000, .size = BLOCK },
      .map = { .bo = bo, .bo_offset = 0 },
   };

   CHECK(pan_kmod_vm_bind(t.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &vop, 1) == 0);
   CHECK(F.map_calls == 1 && F.maps[0].base == ws + 0x100000 &&
         F.maps[0].size == BLOCK);

   /* 段外的地址仍然拒绝 */
   struct pan_kmod_va_update_op bad;

   set_map_update(&u, &bad, seg, ws + wz, BLOCK, bo, 0, 0, 5, CB_HCONTEXT,
                  false);
   CHECK(pan_kmod_vm_update_va(t.vm, &u, &done) == -1);
   CHECK(F.update_calls == 1);

   pan_kmod_bo_put(bo);
   close_test_dev(&t);
   xp.reserve_gpu_virtual_address = NULL;
}

int
main(void)
{
   test_tables_and_props();
   test_cb_map_success();
   test_kmt_rows_success();
   test_cb_failure_fallback();
   test_kmt_failure_fallback_map_unmap();
   test_missing_callback();
   test_fallback_runtime_residency();
   test_main_path_residency();
   test_chunk_boundary(127, 1, 6);
   test_chunk_boundary(128, 1, 6);
   test_chunk_boundary(129, 2, 7);
   test_segment_grouping();
   test_repeat_mapping();
   test_copy();
   test_invalid_args();
   test_do_not_wait();
   test_no_cpu_wait();
   test_partial_fallback();
   test_vm_bind_offset_above_2g();
   test_converter_fields();
   test_update_va_in_data_window();

   printf("pan_wddm_kmod_update_va_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
