/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * kmod 的分配日志挂点与 bo_set_label 的 PC 单测（meson test，
 * 仅 x64 host）。
 *
 * 写法照 pan_wddm_kmod_bo_import_test.c：本文件 #include 回调传输
 * （pan_wddm_xport_d3ddi.c）拿运行时回调表，dev 用 pan_wddm_kmod_dev_create_from_rt
 * 建，BO 走真正的 pan_kmod_bo_alloc / pan_kmod_bo_import_wddm / pan_kmod_bo_put，
 * 标签走 pan_kmod_set_bo_label。ETW 的三个入口由本文件给假实现（真实现要链
 * advapi32，而且没法核对事件序列）。
 *
 * 覆盖：
 *   A. 建、改标签、释放的完整事件序列：事件 1 →（事件 3 + 事件 1）→ 事件 3；
 *      负载的 Offset 恒 0、Size = BO 大小、不置 Packed；标签没变不打事件。
 *   B. 导入分配成功后也登记（事件 1，hDxgAllocation = 导入的句柄）。
 *   C. 属主非 0 时 Semantic = 0；重命名（renamed = true）置 Usage 的 Renamed 位；
 *      属主清 0 后回到标签对应的用途；进 BO 缓存时属主与 Renamed 位一起清 0、
 *      用途改成缓存。
 *   D. 标签 → 用途：gallium 里实际出现的标签逐个传入一遍（每个标出代码位置）；
 *      资源标签（"<类型> format=…"，含 user_label 尾巴）落 8；NULL 与没见过的
 *      标签落 7。
 *   E. 生命周期次序：内核调用与事件记在同一条轨迹里逐条核对——内核调用序列与
 *      此前相同（建分配 → Deallocate2；释放时 Unlock2 之前多一条事件 3），
 *      事件不增减内核调用。这是"停下来"一节要求的依据。
 *
 * 真实输入：标签取自 gallium 的实际调用点（逐条标 ），不是设想的串；
 * Semantic 的取值按 [SDK: um/umdprovider.h]，自定值 5～8 与
 * rk3588gpu-win/docs/kmd/diagnostics/etw/design.md"内部分配的用途"一致。SDK 枚举自身的透传
 * （Semantic 全取值、Usage 位组合）由 pan_wddm_umdetw_test.c 覆盖，本文件不重复。
 * 文档：UMC-KMOD-DEV
 */

#include "pan_wddm_xport_d3dddi.c"

#include <stdio.h>
#include <string.h>

#include "util/macros.h"

/* 头里只对定义了这个宏的 TU 声明三个 ETW 入口，假实现要覆盖它们 */
#define PAN_UMDETW_IMPL
#include "pan_wddm_umdetw.h"

#include "pan_wddm_kmod.h"

#define FAKE_RT_ADAPTER     ((HANDLE)(uintptr_t)0x1111222233330001ull)
#define FAKE_RT_DEVICE      ((HANDLE)(uintptr_t)0x1111222233330002ull)
#define FAKE_REGHANDLE      0x5aa5c0de5aa5c0deull
/* kmod 自建 BO 的分配句柄（假 pfnAllocateCb 回的值） */
#define FAKE_CREATED_HALLOC 0x400u
#define MAX_TRACE           8192

/* ---- 一条轨迹：内核调用与 ETW 事件按发生次序记在一起 ------------------- */

enum trace_kind {
   TRACE_ALLOCATE = 1,   /* pfnAllocateCb 回来 */
   TRACE_DEALLOCATE2,    /* pfnDeallocate2Cb 回来 */
   TRACE_LOCK2,
   TRACE_UNLOCK2,
   TRACE_EVENT,          /* EventWrite 回来 */
};

struct trace_ent {
   uint8_t kind;
   uint16_t event_id;
   uint64_t h_d3d;
   uint64_t h_dxg;
   uint64_t offset;
   uint64_t size;
   uint32_t usage;
   uint32_t semantic;
   uint32_t payload_size;
};

static struct {
   struct trace_ent ent[MAX_TRACE];
   unsigned count;
   unsigned dropped;
   unsigned total_events;   /* 全程写出去的事件条数（不随 trace_reset 清零） */
   unsigned register_calls;
   unsigned unregister_calls;
   uint32_t register_err;
   pan_umdetw_enable_cb cb;
} trace;

static void
trace_add(enum trace_kind kind)
{
   struct trace_ent *e;

   if (trace.count >= MAX_TRACE) {
      trace.dropped++;
      return;
   }

   e = &trace.ent[trace.count++];
   memset(e, 0, sizeof(*e));
   e->kind = (uint8_t)kind;
}

static struct trace_ent *
ev_at(unsigned i)
{
   return (i < trace.count) ? &trace.ent[i] : NULL;
}

static unsigned
kind_count(enum trace_kind kind)
{
   unsigned i, n = 0;

   for (i = 0; i < trace.count; i++) {
      if (trace.ent[i].kind == (uint8_t)kind)
         n++;
   }

   return n;
}

static void
trace_reset(void)
{
   trace.count = 0;
   trace.dropped = 0;
}

/* ---- 假的 ETW 入口 ---------------------------------------------------- */

uint32_t PAN_UMDETW_API
EventRegister(const struct pan_umdetw_guid *provider_id,
              pan_umdetw_enable_cb enable_callback,
              const void *callback_context, uint64_t *reg_handle)
{
   (void)provider_id;
   (void)callback_context;

   trace.register_calls++;
   trace.cb = enable_callback;

   if (trace.register_err != 0)
      return trace.register_err;

   *reg_handle = FAKE_REGHANDLE;
   return 0;
}

uint32_t PAN_UMDETW_API
EventUnregister(uint64_t reg_handle)
{
   (void)reg_handle;
   trace.unregister_calls++;
   return 0;
}

uint32_t PAN_UMDETW_API
EventWrite(uint64_t reg_handle, const struct pan_umdetw_event_desc *desc,
           uint32_t data_count, const struct pan_umdetw_data_desc *data)
{
   struct trace_ent *e;
   uint8_t payload[64];
   uint32_t off = 0;
   unsigned i;

   if (trace.count >= MAX_TRACE) {
      trace.dropped++;
      return 0;
   }

   trace.total_events++;

   e = &trace.ent[trace.count++];
   memset(e, 0, sizeof(*e));
   e->kind = TRACE_EVENT;
   e->event_id = desc->id;

   /* 按数据描述符的次序拼负载：与 ETW 在采集文件里落的字节相同 */
   memset(payload, 0, sizeof(payload));
   for (i = 0; i < data_count; i++) {
      if (off + data[i].size > sizeof(payload))
         break;
      memcpy(payload + off, (const void *)(uintptr_t)data[i].ptr, data[i].size);
      off += data[i].size;
   }
   e->payload_size = off;

   memcpy(&e->h_d3d, payload + 0, 8);
   memcpy(&e->h_dxg, payload + 8, 8);
   memcpy(&e->offset, payload + 16, 8);
   memcpy(&e->size, payload + 24, 8);
   memcpy(&e->usage, payload + 32, 4);
   memcpy(&e->semantic, payload + 36, 4);

   return 0;
}

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 手动传入一次开关回调（= ETW 在会话开始、停止、要状态时做的事） */
static void
fake_control(uint32_t is_enabled, uint64_t match_any_keyword)
{
   CHECK(trace.cb != NULL);
   if (trace.cb != NULL)
      trace.cb(NULL, is_enabled, 0, match_any_keyword, 0, NULL, NULL);
}

/* ---- 假的运行时回调表（照 pan_wddm_kmod_bo_import_test.c 的填法） ------ */

static HRESULT APIENTRY CALLBACK fake_escape(HANDLE ha, const D3DDDICB_ESCAPE *e)
{
   (void)ha; (void)e;      /* DEV_QUERY ×4：buf 全 0 = st 0，即成功 */
   return S_OK;
}

static HRESULT APIENTRY CALLBACK fake_allocate(HANDLE hd, D3DDDICB_ALLOCATE *a)
{
   (void)hd;
   trace_add(TRACE_ALLOCATE);
   if (a->NumAllocations == 1 && a->pAllocationInfo2)
      a->pAllocationInfo2[0].hAllocation = FAKE_CREATED_HALLOC;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
fake_deallocate2(HANDLE hd, const D3DDDICB_DEALLOCATE2 *d)
{
   (void)hd; (void)d;
   trace_add(TRACE_DEALLOCATE2);
   return S_OK;
}

static HRESULT APIENTRY CALLBACK fake_lock2(HANDLE hd, D3DDDICB_LOCK2 *l)
{
   (void)hd;
   trace_add(TRACE_LOCK2);
   l->pData = NULL;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK fake_unlock2(HANDLE hd, const D3DDDICB_UNLOCK2 *u)
{
   (void)hd; (void)u;
   trace_add(TRACE_UNLOCK2);
   return S_OK;
}

static HRESULT APIENTRY CALLBACK fake_ok2(HANDLE hd, const void *p)
{
   (void)hd; (void)p;
   return S_OK;
}

static D3DDDI_DEVICECALLBACKS kt_fake;

static void
kt_fill(void)
{
   memset(&kt_fake, 0, sizeof(kt_fake));
   kt_fake.pfnAllocateCb = fake_allocate;
   kt_fake.pfnDeallocate2Cb = fake_deallocate2;
   kt_fake.pfnLock2Cb = fake_lock2;
   kt_fake.pfnUnlock2Cb = fake_unlock2;
   kt_fake.pfnEscapeCb = fake_escape;
   kt_fake.pfnDestroyContextCb = (rt_pfn_destroy_context_cb)fake_ok2;
   kt_fake.pfnCreateSynchronizationObject2Cb = (rt_pfn_create_sync2_cb)fake_ok2;
   kt_fake.pfnDestroySynchronizationObjectCb = (rt_pfn_destroy_sync_cb)fake_ok2;
   kt_fake.pfnWaitForSynchronizationObjectFromCpuCb =
      (rt_pfn_wait_sync_cpu_cb)fake_ok2;
   kt_fake.pfnSignalSynchronizationObjectFromCpuCb =
      (rt_pfn_signal_sync_cpu_cb)fake_ok2;
   kt_fake.pfnWaitForSynchronizationObjectFromGpuCb =
      (rt_pfn_wait_sync_gpu_cb)fake_ok2;
   kt_fake.pfnSignalSynchronizationObjectFromGpuCb =
      (rt_pfn_signal_sync_gpu_cb)fake_ok2;
   /* 设备建起的必需回调换成二版 GPU 信号回调 */
   kt_fake.pfnSignalSynchronizationObjectFromGpu2Cb =
      (rt_pfn_signal_sync_gpu2_cb)fake_ok2;
   kt_fake.pfnCreatePagingQueueCb = (rt_pfn_create_paging_queue_cb)fake_ok2;
   kt_fake.pfnDestroyPagingQueueCb = (rt_pfn_destroy_paging_queue_cb)fake_ok2;
   kt_fake.pfnMapGpuVirtualAddressCb = (rt_pfn_map_gpuva_cb)fake_ok2;
   kt_fake.pfnFreeGpuVirtualAddressCb = (rt_pfn_free_gpuva_cb)fake_ok2;
   kt_fake.pfnMakeResidentCb = (rt_pfn_make_resident_cb)fake_ok2;
   kt_fake.pfnCreateContextVirtualCb = (rt_pfn_create_context_virtual_cb)fake_ok2;
   kt_fake.pfnSubmitCommandCb = (rt_pfn_submit_command_cb)fake_ok2;
}

/* 一条事件的负载：六个字段逐条核对（40 字节） */
static bool
ev_payload_is(const struct trace_ent *e, uint64_t h_d3d, uint64_t h_dxg,
              uint64_t offset, uint64_t size, uint32_t usage, uint32_t semantic)
{
   return e != NULL && e->kind == TRACE_EVENT &&
          e->payload_size == PAN_UMDETW_PAYLOAD_SIZE && e->h_d3d == h_d3d &&
          e->h_dxg == h_dxg && e->offset == offset && e->size == size &&
          e->usage == usage && e->semantic == semantic;
}

int
main(void)
{
   struct pan_kmod_dev *dev;
   struct pan_kmod_bo *bo;
   struct trace_ent *e;
   void *xctx = NULL;
   unsigned i;
   /* gallium 里实际出现的标签与预期用途。表与 rk3588gpu-win/docs/kmd/diagnostics/etw/
    * design.md"内部分配的用途"一致；每个标签标出代码位置 */
   static const struct {
      const char *label;
      uint32_t semantic;
   } labels[] = {
      /* 1 = DMA 缓冲 */
      { "Temporary CS buffer", PAN_UMDETW_SEMANTIC_DMA_BUFFER },   /* pan_csf.c、2180 */
      { "CS chunk pool", PAN_UMDETW_SEMANTIC_DMA_BUFFER },         /* pan_csf.c */
      { "Batch pool", PAN_UMDETW_SEMANTIC_DMA_BUFFER },            /* pan_job.c */
      /* 4 = 上下文保存区 */
      { "reg save bo", PAN_UMDETW_SEMANTIC_CONTEXT_SAVE },         /* pan_csf.c */
      /* 5 = BO 缓存 */
      { "Unused (BO cache)", PAN_UMDETW_SEMANTIC_BO_CACHE },       /* pan_bo.c */
      /* 6 = tiler 堆（两处拼法不同） */
      { "Tiler Heap", PAN_UMDETW_SEMANTIC_TILER_HEAP },            /* pan_csf.c */
      { "Tiler heap", PAN_UMDETW_SEMANTIC_TILER_HEAP },            /* pan_device.c */
      /* 7 = 其它内部 */
      { "Descriptors", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },       /* pan_context.c */
      { "Shaders", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },           /* pan_context.c */
      { "Printf Buffer", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },     /* pan_context.c */
      { "Temporary Geometry buffer",                               /* pan_csf.c */
        PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },
      { "Sample positions", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },  /* pan_device.c */
      { "Varyings", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },          /* pan_job.c */
      { "Thread local storage",                                    /* pan_job.c */
        PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },
      { "Workgroup shared memory",                                 /* pan_job.c */
        PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },
      { "Preload shaders", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },   /* pan_screen.c */
      { "Preload RSDs", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },      /* pan_screen.c */
      { "Geometry shader heap",                                    /* pan_gs.c */
        PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },
      { "Polygon list", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },      /* pan_cmdstream.c */
      { "AFBC-P payload layout",                                   /* pan_resource.c */
        PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },
      /* 8 = 资源标签，属主还没设（panfrost_resource_new_label 拼的串，
       * pan_resource.c；带与不带 user_label 尾巴各一条） */
      { "Texture format=R8G8B8A8_UNORM extent=1024x1024x1 array_size=1 "
        "mip_count=0 samples=1 modifier=0x0",
        PAN_UMDETW_SEMANTIC_RESOURCE_UNOWNED },
      { "Render target format=B8G8R8A8_UNORM extent=1920x1080x1 array_size=1 "
        "mip_count=0 samples=1 modifier=0x600000000000001 "
        "user_label=swapchain",
        PAN_UMDETW_SEMANTIC_RESOURCE_UNOWNED },
      /* 没见过的标签与空标签：落"其它内部"，不崩 */
      { "Some future pool", PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },
      { NULL, PAN_UMDETW_SEMANTIC_INTERNAL_OTHER },
   };

   kt_fill();
   dev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                          &kt_fake, NULL, &xctx, 0, NULL);
   CHECK(dev && xctx);

   /* provider 注册 + 会话开：事件只在会话里写（登记表一直维护） */
   pan_wddm_umdetw_register();
   CHECK(trace.register_calls == 1 && trace.cb != NULL);
   fake_control(PAN_UMDETW_CONTROL_ENABLE_PROVIDER, 0x1);
   CHECK(pan_wddm_umdetw_enabled());
   CHECK(pan_wddm_umdetw_live_count() == 0);

   /* ---- A. 建、改标签、释放 ---------------------------------------------
    * 事件 1 → 事件 3 + 事件 1 → 事件 3；内核调用只有建分配与 Deallocate2，
    * 次序与此前相同。 */
   trace_reset();
   bo = pan_kmod_bo_alloc(dev, NULL, 4096, 0);
   CHECK(bo != NULL && bo->handle == FAKE_CREATED_HALLOC && bo->size == 4096);
   /* 建分配：先内核调用，再事件 1（属主 0、用途 = 建时的标签 = "其它内部"） */
   CHECK(trace.count == 2);
   CHECK(ev_at(0) != NULL && ev_at(0)->kind == TRACE_ALLOCATE);
   e = ev_at(1);
   CHECK(e != NULL && e->event_id == PAN_UMDETW_EVENT_MAP);
   CHECK(ev_payload_is(e, 0, FAKE_CREATED_HALLOC, 0, 4096, 0,
                       PAN_UMDETW_SEMANTIC_INTERNAL_OTHER));

   /* 改标签（panfrost_bo_create 建好之后设的那一次）：事件 3（旧值）+ 事件 1 */
   trace_reset();
   pan_kmod_set_bo_label(dev, bo, "Temporary CS buffer");
   CHECK(trace.count == 2);
   CHECK(ev_at(0) != NULL && ev_at(0)->event_id == PAN_UMDETW_EVENT_UNMAP);
   CHECK(ev_payload_is(ev_at(0), 0, FAKE_CREATED_HALLOC, 0, 4096, 0,
                       PAN_UMDETW_SEMANTIC_INTERNAL_OTHER));
   CHECK(ev_at(1) != NULL && ev_at(1)->event_id == PAN_UMDETW_EVENT_MAP);
   CHECK(ev_payload_is(ev_at(1), 0, FAKE_CREATED_HALLOC, 0, 4096, 0,
                       PAN_UMDETW_SEMANTIC_DMA_BUFFER));

   /* 同一个标签再来一次：不打事件（改标签的时机很多，重复的值不该产生事件对） */
   trace_reset();
   pan_kmod_set_bo_label(dev, bo, "Temporary CS buffer");
   CHECK(trace.count == 0);

   /* 设属主（D3D 资源句柄）：Semantic 变 0 */
   trace_reset();
   pan_wddm_kmod_bo_set_owner(dev, bo, 0xd3d00010ull, false);
   CHECK(trace.count == 2);
   CHECK(ev_payload_is(ev_at(0), 0, FAKE_CREATED_HALLOC, 0, 4096, 0,
                       PAN_UMDETW_SEMANTIC_DMA_BUFFER));
   CHECK(ev_payload_is(ev_at(1), 0xd3d00010ull, FAKE_CREATED_HALLOC, 0, 4096, 0,
                       PAN_UMDETW_SEMANTIC_NONE));
   CHECK(pan_wddm_kmod_bo_owner(dev, bo) == 0xd3d00010ull);

   /* 进 BO 缓存：属主与 Renamed 位清 0，用途改成缓存（5） */
   trace_reset();
   pan_kmod_set_bo_label(dev, bo, "Unused (BO cache)");
   CHECK(trace.count == 2);
   CHECK(ev_payload_is(ev_at(0), 0xd3d00010ull, FAKE_CREATED_HALLOC, 0, 4096, 0,
                       PAN_UMDETW_SEMANTIC_NONE));
   CHECK(ev_payload_is(ev_at(1), 0, FAKE_CREATED_HALLOC, 0, 4096, 0,
                       PAN_UMDETW_SEMANTIC_BO_CACHE));
   CHECK(pan_wddm_kmod_bo_owner(dev, bo) == 0);

   /* 释放：事件 3（参数与建立时相同）在 Deallocate2 之前，内核调用次序不变 */
   trace_reset();
   pan_kmod_bo_put(bo);
   CHECK(trace.count == 2);
   CHECK(ev_at(0) != NULL && ev_at(0)->kind == TRACE_EVENT &&
         ev_at(0)->event_id == PAN_UMDETW_EVENT_UNMAP);
   CHECK(ev_payload_is(ev_at(0), 0, FAKE_CREATED_HALLOC, 0, 4096, 0,
                       PAN_UMDETW_SEMANTIC_BO_CACHE));
   CHECK(ev_at(1) != NULL && ev_at(1)->kind == TRACE_DEALLOCATE2);
   CHECK(pan_wddm_umdetw_live_count() == 0);

   /* ---- E. 生命周期次序：此前 BO 的分配与释放只有这两次内核调用 ---- */
   trace_reset();
   bo = pan_kmod_bo_alloc(dev, NULL, 8192, 0);
   pan_kmod_set_bo_label(dev, bo, "Shaders");
   pan_kmod_bo_put(bo);
   /* 内核调用：建分配 → Deallocate2（各一次，没有多出来的调用） */
   CHECK(kind_count(TRACE_ALLOCATE) == 1);
   CHECK(kind_count(TRACE_DEALLOCATE2) == 1);
   CHECK(kind_count(TRACE_LOCK2) == 0 && kind_count(TRACE_UNLOCK2) == 0);
   /* 事件：1（建）→ 3 + 1（改标签 7 → 7 不变，不打）→ 3（释放）。"Shaders" 的
    * 用途就是 7，所以这里只有事件 1 与事件 3。 */
   CHECK(kind_count(TRACE_EVENT) == 2);
   CHECK(trace.ent[0].kind == TRACE_ALLOCATE);
   CHECK(trace.ent[1].kind == TRACE_EVENT &&
         trace.ent[1].event_id == PAN_UMDETW_EVENT_MAP);
   CHECK(trace.ent[2].kind == TRACE_EVENT &&
         trace.ent[2].event_id == PAN_UMDETW_EVENT_UNMAP);
   CHECK(trace.ent[3].kind == TRACE_DEALLOCATE2);

   /* ---- B. 导入分配：成功后登记（事件 1，句柄 = 导入的分配句柄） ---- */
   trace_reset();
   bo = pan_kmod_bo_import_wddm(dev, 0x9100, 8192, true,
                                (void *)(uintptr_t)0x7ea1, 0);
   CHECK(bo != NULL && bo->handle == 0x9100);
   CHECK(trace.count == 1);
   e = ev_at(0);
   CHECK(e != NULL && e->event_id == PAN_UMDETW_EVENT_MAP);
   CHECK(ev_payload_is(e, 0, 0x9100, 0, 8192, 0,
                       PAN_UMDETW_SEMANTIC_INTERNAL_OTHER));

   /* 属主非 0：Semantic 变 0（导入的 BO 还没有标签，用途先不管） */
   trace_reset();
   pan_wddm_kmod_bo_set_owner(dev, bo, 0xd3d00020ull, false);
   CHECK(trace.count == 2);
   CHECK(ev_payload_is(ev_at(1), 0xd3d00020ull, 0x9100, 0, 8192, 0,
                       PAN_UMDETW_SEMANTIC_NONE));

   /* ---- C. 重命名：同一个属主 + Renamed 位（Usage 的位 1） ---- */
   trace_reset();
   pan_wddm_kmod_bo_set_owner(dev, bo, 0xd3d00020ull, true);
   CHECK(trace.count == 2);
   CHECK(ev_payload_is(ev_at(0), 0xd3d00020ull, 0x9100, 0, 8192, 0,
                       PAN_UMDETW_SEMANTIC_NONE));
   CHECK(ev_payload_is(ev_at(1), 0xd3d00020ull, 0x9100, 0, 8192,
                       PAN_UMDETW_USAGE_RENAMED, PAN_UMDETW_SEMANTIC_NONE));

   /* 属主还在时改标签：Semantic 恒 0，值没变就不打事件 */
   trace_reset();
   pan_kmod_set_bo_label(dev, bo, "reg save bo");
   CHECK(trace.count == 0);

   /* 属主清 0（销毁资源）：回到标签对应的用途，Renamed 位一起清 */
   trace_reset();
   pan_wddm_kmod_bo_set_owner(dev, bo, 0, false);
   CHECK(trace.count == 2);
   CHECK(ev_payload_is(ev_at(0), 0xd3d00020ull, 0x9100, 0, 8192,
                       PAN_UMDETW_USAGE_RENAMED, PAN_UMDETW_SEMANTIC_NONE));
   CHECK(ev_payload_is(ev_at(1), 0, 0x9100, 0, 8192, 0,
                       PAN_UMDETW_SEMANTIC_CONTEXT_SAVE));

   /* 释放导入的 BO：先事件 3，再（自有）Deallocate2；这里没 mmap，没有 Unlock2 */
   trace_reset();
   pan_kmod_bo_put(bo);
   CHECK(trace.count == 2);
   CHECK(ev_at(0) != NULL && ev_at(0)->kind == TRACE_EVENT &&
         ev_at(0)->event_id == PAN_UMDETW_EVENT_UNMAP);
   CHECK(ev_payload_is(ev_at(0), 0, 0x9100, 0, 8192, 0,
                       PAN_UMDETW_SEMANTIC_CONTEXT_SAVE));
   CHECK(ev_at(1) != NULL && ev_at(1)->kind == TRACE_DEALLOCATE2);
   CHECK(pan_wddm_umdetw_live_count() == 0);

   /* ---- D. 真实标签逐个传入一遍：改标签后的 Semantic ---------------------- */
   for (i = 0; i < ARRAY_SIZE(labels); i++) {
      bo = pan_kmod_bo_alloc(dev, NULL, 4096, 0);
      CHECK(bo != NULL);

      trace_reset();
      pan_kmod_set_bo_label(dev, bo, labels[i].label);
      if (labels[i].semantic == PAN_UMDETW_SEMANTIC_INTERNAL_OTHER) {
         /* 与建分配时的缺省用途相同：不打事件 */
         CHECK(trace.count == 0);
      } else {
         CHECK(trace.count == 2);
         CHECK(ev_at(0) != NULL && ev_at(0)->event_id == PAN_UMDETW_EVENT_UNMAP);
         CHECK(ev_at(1) != NULL && ev_at(1)->event_id == PAN_UMDETW_EVENT_MAP);
         CHECK(ev_payload_is(ev_at(1), 0, FAKE_CREATED_HALLOC, 0, 4096, 0,
                             labels[i].semantic));
      }

      pan_kmod_bo_put(bo);
      CHECK(pan_wddm_umdetw_live_count() == 0);
   }

   /* ---- 没用登记过的 dev / BO：直接返回，不崩、不打事件 ---- */
   {
      struct pan_kmod_bo fake_bo;

      memset(&fake_bo, 0, sizeof(fake_bo));
      trace_reset();
      pan_wddm_kmod_bo_set_owner(NULL, NULL, 0xd3d0ull, false);
      pan_wddm_kmod_bo_set_owner(dev, NULL, 0xd3d0ull, false);
      pan_wddm_kmod_bo_set_owner(NULL, &fake_bo, 0xd3d0ull, false);
      CHECK(pan_wddm_kmod_bo_owner(NULL, NULL) == 0);
      CHECK(pan_wddm_kmod_bo_owner(dev, NULL) == 0);
      CHECK(trace.count == 0);
   }

   /* ---- 注销后：登记表照旧维护，但不再写事件 ---- */
   pan_wddm_umdetw_unregister();
   CHECK(trace.unregister_calls == 1 && !pan_wddm_umdetw_enabled());
   trace_reset();
   bo = pan_kmod_bo_alloc(dev, NULL, 4096, 0);
   CHECK(bo != NULL);
   CHECK(ev_at(0) != NULL && ev_at(0)->kind == TRACE_ALLOCATE);
   CHECK(kind_count(TRACE_EVENT) == 0);        /* 没写事件 */
   CHECK(pan_wddm_umdetw_live_count() == 1);   /* 但登记了 */
   pan_kmod_bo_put(bo);
   CHECK(pan_wddm_umdetw_live_count() == 0);
   CHECK(kind_count(TRACE_EVENT) == 0);
   CHECK(trace.dropped == 0);

   pan_kmod_dev_destroy(dev);
   pan_wddm_xport_d3dddi_ctx_free(xctx);

   printf("pan_wddm_kmod_umdetw_test: %s (%d checks failed, %u events, "
          "%u labels)\n",
          fails ? "FAIL" : "PASS", fails, trace.total_events,
          (unsigned)ARRAY_SIZE(labels));
   return fails ? 1 : 0;
}
