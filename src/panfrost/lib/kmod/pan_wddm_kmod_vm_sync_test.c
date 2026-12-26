/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VM 时间线的 PC 单测（meson test，仅 x64 host）。复用 假回调表写法
 * （#include 传输 .c 拿誊写布局）；fence 的 CPU VA 用真内存（ 验收提醒：假地址读不到
 * 值，快路径 / TDR 判定先要能读值）。覆盖懒建、lock/unlock 点值、op 表的 bo_wait 回失败
 * （本后端不在 BO 上记读写点）、按 VM 时间线的点在 CPU 上等的四路（不进内核/按点等/TDR/
 * 超时）、快照三件套、VM 毁时 fence 毁（建过才毁）。
 * rk3588gpu-win （验收方案 B）：DEFER_TO_NEXT_IDLE_POINT 的 UNMAP 零内核调用、不读 fence，
 * 同批 MAP 正常；无 TRACK 拒；IMMEDIATE 基线与 ASYNC / 未知模式照旧。
 * fence 直读的 SEH 保护用例（PAGE_NOACCESS / PAGE_GUARD 页：返 0 不死进程，
 * pan_wddm_fence.c 需 /EHa 编译，。
 * UMC-KMOD-HWQ：打开时的用例——另建一个设备，传输表带硬件队列五项，覆盖
 * 建队列、经队列提交（进度值只前进）、队列上的 GPU 等与信号，以及组拆掉后回到
 * 上下文路径。值取开发板实测。
 * 文档：UMC-KMOD-SYNC
 */

#include "pan_wddm_xport_d3dddi.c"

#include "pan_wddm_kmod_priv.h"   /* 打开时的用例：设备结构、硬件调度状态、RKG_SUB_PRIV */

#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/os_time.h"

#define FAKE_RT_ADAPTER   ((HANDLE)(uintptr_t)0x1111222233330001ull)
#define FAKE_RT_DEVICE    ((HANDLE)(uintptr_t)0x1111222233330002ull)

static struct {
   HRESULT hr;
   bool set_event;              /* 假 WaitFromCpu 放不放行（造超时用） */
   unsigned create2, destroy_sync, wait_cpu;
   UINT destroy_handle;
   UINT64 wait_value;           /* 收到的点值 */
   UINT next_alloc;             /* BO 句柄递增（同句柄撞 sparse 数组） */
   unsigned free_cnt, map_cnt, ok2;   /* Free / Map / fake_ok2 调用计数 */
   struct fake_free { UINT64 va, size; } frees[16];
} fake = { .hr = S_OK, .set_event = true, .next_alloc = 0x1200 };

/*
 * UMC-KMOD-HWQ：打开时的用例。回调传输的硬件队列五项是 NULL（回调侧未接），
 * 这里另造一张传输表：复制回调传输的表、只把五项换成下面的假入口，再用同一个
 * 传输上下文建第二个设备。设备状态直接置为打开——D3D 路径的能力探测只接了一半，测试直接写状态。
 *
 * 值取开发板实测：建队列回的进度栅栏句柄 1073742528、CPU 地址
 * FFFF9102F2510040、GPU 地址 800000000040，进度值从 1 起（驱动日志的
 * "create hw queue ... progress fence h ..."与"submit to hw queue ... progress
 * fence 1..4"）。队列句柄本身没有在开发板打印，用设想值 0x51；回调侧的队列句柄
 * 是指针宽 HANDLE，假入口另交一个带高 32 位的值，证明 64 位保存与传递不截断。
 */
#define FAKE_HWQUEUE      0x51u
#define FAKE_HWQUEUE64    0xFFFF910200000051ull
#define HWQ_FENCE_HANDLE  1073742528u
#define HWQ_FENCE_GPU     0x800000000040ull

static uint64_t hwq_progress_mem;   /* 真内存：进度值的 CPU 只读映射 */

static struct {
   NTSTATUS create_nt, submit_nt, wait_nt, signal_nt;
   unsigned create_q, destroy_q, submit_q, wait_q, signal_q;
   uint64_t hwcontext;          /* 建队列收到的 64 位上下文句柄 */
   uint64_t destroyed_q;        /* 拆队列收到的 64 位句柄 */
   uint64_t submit_hhwqueue;    /* 队列提交收到的 64 位队列句柄 */
   uint64_t wait_hhwqueue;
   uint64_t signal_hhwqueue;
   D3DKMT_SUBMITCOMMANDTOHWQUEUE sc;
   RKG_SUB_PRIV sub_priv;
   UINT sub_priv_size;
   D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE wq;
   D3DKMT_HANDLE wq_objects[8];
   UINT64 wq_values[8];
   UINT wq_count;
   D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE sq;
   D3DKMT_HANDLE sq_queue;
   D3DKMT_HANDLE sq_object;
   UINT64 sq_value;
} hwq;

static struct pan_wddm_xport xp_hwq;

static NTSTATUS
fake_create_hw_queue(void *ctx, D3DKMT_CREATEHWQUEUE *args, uint64_t hhwcontext,
                     uint64_t *out_hhwqueue)
{
   (void)ctx;

   hwq.create_q++;
   hwq.hwcontext = hhwcontext;
   if (hwq.create_nt != 0)
      return hwq.create_nt;

   /* 传输按参数填 hHwContext（调用方不写 32 位句柄） */
   args->hHwContext = (D3DKMT_HANDLE)hhwcontext;
   args->hHwQueue = FAKE_HWQUEUE;
   args->hHwQueueProgressFence = HWQ_FENCE_HANDLE;
   args->HwQueueProgressFenceCPUVirtualAddress = &hwq_progress_mem;
   args->HwQueueProgressFenceGPUVirtualAddress = HWQ_FENCE_GPU;
   *out_hhwqueue = FAKE_HWQUEUE64;
   return 0;
}

static NTSTATUS
fake_destroy_hw_queue(void *ctx, uint64_t hhwqueue)
{
   (void)ctx;

   hwq.destroy_q++;
   hwq.destroyed_q = hhwqueue;
   return 0;
}

static NTSTATUS
fake_submit_hwq(void *ctx, D3DKMT_SUBMITCOMMANDTOHWQUEUE *args,
                uint64_t hhwqueue)
{
   (void)ctx;

   hwq.submit_q++;
   hwq.submit_hhwqueue = hhwqueue;
   args->hHwQueue = (D3DKMT_HANDLE)hhwqueue;
   hwq.sc = *args;
   hwq.sub_priv_size = args->PrivateDriverDataSize;
   if (args->pPrivateDriverData != NULL &&
       args->PrivateDriverDataSize <= sizeof(hwq.sub_priv))
      memcpy(&hwq.sub_priv, args->pPrivateDriverData, args->PrivateDriverDataSize);
   return hwq.submit_nt;
}

static NTSTATUS
fake_wait_hwq(void *ctx, D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE *args,
              uint64_t hhwqueue)
{
   (void)ctx;

   hwq.wait_q++;
   hwq.wait_hhwqueue = hhwqueue;
   args->hHwQueue = (D3DKMT_HANDLE)hhwqueue;
   hwq.wq = *args;
   hwq.wq_count = args->ObjectCount;
   for (UINT i = 0; i < args->ObjectCount && i < 8; i++) {
      hwq.wq_objects[i] = args->ObjectHandleArray[i];
      hwq.wq_values[i] = args->FenceValueArray[i];
   }
   return hwq.wait_nt;
}

static NTSTATUS
fake_signal_hwq(void *ctx, D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE *args,
                uint64_t hhwqueue)
{
   (void)ctx;

   hwq.signal_q++;
   hwq.signal_hhwqueue = hhwqueue;
   /* 传输按参数填广播数组的第 0 项（KMT 侧是这次赋值） */
   if (args->BroadcastHwQueueArray != NULL && args->BroadcastHwQueueCount > 0)
      ((D3DKMT_HANDLE *)(uintptr_t)args->BroadcastHwQueueArray)[0] =
         (D3DKMT_HANDLE)hhwqueue;
   hwq.sq = *args;
   hwq.sq_queue = args->BroadcastHwQueueCount > 0 ?
      ((D3DKMT_HANDLE *)(uintptr_t)args->BroadcastHwQueueArray)[0] : 0;
   hwq.sq_object = args->ObjectCount > 0 ? args->ObjectHandleArray[0] : 0;
   hwq.sq_value = args->ObjectCount > 0 ? args->FenceValueArray[0] : 0;
   return hwq.signal_nt;
}

/* 建组要回一个非空的运行时上下文句柄，否则回调传输按失败处理 */
static HRESULT APIENTRY CALLBACK
fake_create_ctx(HANDLE hd, D3DDDICB_CREATECONTEXTVIRTUAL *cc)
{
   (void)hd;
   cc->hContext = (HANDLE)(uintptr_t)0xABCD0001ull;
   return S_OK;
}

/* 打开时用例的设备用这个分配器（建 xport 设备时不给默认值） */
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

static UINT64 fence_mem;        /* 真内存：假 fence 的 CPU VA */
static UINT64 *fence_cpu = &fence_mem;   /* 建 fence 时交出的 CPU VA（可换 guard 页） */

#define FAKE_AUTO_VA 0x40000000ull      /* 假 VidMm 给 AUTO MAP 选的 VA */

static HRESULT APIENTRY CALLBACK fake_escape(HANDLE ha, const D3DDDICB_ESCAPE *e)
{
   (void)ha; (void)e;         /* DEV_QUERY ×4：buf 全 0 = st 0，即成功 */
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_allocate(HANDLE hd, D3DDDICB_ALLOCATE *a)
{
   (void)hd;
   a->pAllocationInfo2[0].hAllocation = ++fake.next_alloc;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_create_pq(HANDLE hd, D3DDDICB_CREATEPAGINGQUEUE *pq)
{
   (void)hd;
   pq->hPagingQueue = 0x51;
   pq->hSyncObject = 0x52;
   pq->FenceValueCPUVirtualAddress = &fence_mem;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK
fake_create_sync2(HANDLE hd, D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *s)
{
   (void)hd;
   fake.create2++;
   s->hSyncObject = 0x777;
   s->Info.MonitoredFence.FenceValueCPUVirtualAddress = fence_cpu;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK
fake_destroy_sync(HANDLE hd, const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *d)
{
   (void)hd;
   fake.destroy_sync++;
   fake.destroy_handle = d->hSyncObject;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
fake_wait_cpu(HANDLE hd, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *w)
{
   (void)hd;
   fake.wait_cpu++;
   fake.wait_value = w->FenceValueArray[0];
   if (fake.set_event && w->hAsyncEvent)
      SetEvent(w->hAsyncEvent);      /* "已满足"：立即放行 */
   return S_OK;
}

static HRESULT APIENTRY CALLBACK fake_ok2(HANDLE hd, const void *p)
{
   (void)hd; (void)p;
   fake.ok2++;
   return S_OK;
}

/* 记录 Free 的 (BaseAddress, Size) */
static HRESULT APIENTRY CALLBACK
fake_free_gpuva(HANDLE hd, const D3DDDICB_FREEGPUVIRTUALADDRESS *f)
{
   (void)hd;
   if (fake.free_cnt < 16)
      fake.frees[fake.free_cnt] = (struct fake_free){f->BaseAddress, f->Size};
   fake.free_cnt++;
   return S_OK;
}

/* AUTO MAP 回填 VA（PagingFenceValue 留 0 = 不等分页 fence）；显式地址
 * （数据窗里的映射）按传入的 BaseAddress 原地回填，与真 VidMm 相同 */
static HRESULT APIENTRY CALLBACK
fake_map_gpuva(HANDLE hd, D3DDDI_MAPGPUVIRTUALADDRESS *m)
{
   (void)hd;
   fake.map_cnt++;
   m->VirtualAddress = m->BaseAddress ? m->BaseAddress : FAKE_AUTO_VA;
   return S_OK;
}

/* GPU VA 整窗预留代理：只接受 4 GiB 对齐的 4 GiB 整窗，原地回填 */
static HRESULT APIENTRY CALLBACK
fake_reserve_gpuva(HANDLE hd, D3DDDI_RESERVEGPUVIRTUALADDRESS *r)
{
   (void)hd;
   if (!r->BaseAddress || (r->BaseAddress & 0xffffffffull) != 0 ||
       r->Size != 0x100000000ull)
      return E_INVALIDARG;
   r->VirtualAddress = r->BaseAddress;
   return S_OK;
}

/* vm_bind 能走到的全部回调次数之和（建/毁/等 fence、Map、Free、MakeResident 等） */
static unsigned
kcalls(void)
{
   return fake.create2 + fake.destroy_sync + fake.wait_cpu + fake.free_cnt +
          fake.map_cnt + fake.ok2;
}

/* fence 读探针——fence 的 CPU VA 换成 PAGE_GUARD 页，任何读都先进这个 VEH，计数后
 * 放行（OS 已清 guard 位，重执行即读到真值）。不靠 pan_wddm_fence_read 自带的 __try：
 * clang-cl 无 /EHa 时接不住本函数体内的访存异常（实测进程以 0x80000001 退出） */
static volatile LONG guard_hits;
static LONG CALLBACK
guard_veh(EXCEPTION_POINTERS *e)
{
   if (e->ExceptionRecord->ExceptionCode != (DWORD)STATUS_GUARD_PAGE_VIOLATION)
      return EXCEPTION_CONTINUE_SEARCH;
   guard_hits++;
   return EXCEPTION_CONTINUE_EXECUTION;
}

static D3DDDI_DEVICECALLBACKS kt_fake;

static void kt_fill(void)
{
   memset(&kt_fake, 0, sizeof(kt_fake));
   kt_fake.pfnAllocateCb = fake_allocate;
   kt_fake.pfnDeallocate2Cb = (rt_pfn_deallocate2_cb)fake_ok2;
   kt_fake.pfnLock2Cb = (rt_pfn_lock2_cb)fake_ok2;
   kt_fake.pfnUnlock2Cb = (rt_pfn_unlock2_cb)fake_ok2;
   kt_fake.pfnEscapeCb = fake_escape;
   kt_fake.pfnDestroyContextCb = (rt_pfn_destroy_context_cb)fake_ok2;
   kt_fake.pfnCreateSynchronizationObject2Cb = fake_create_sync2;
   kt_fake.pfnDestroySynchronizationObjectCb = fake_destroy_sync;
   kt_fake.pfnWaitForSynchronizationObjectFromCpuCb = fake_wait_cpu;
   kt_fake.pfnSignalSynchronizationObjectFromCpuCb = (rt_pfn_signal_sync_cpu_cb)fake_ok2;
   kt_fake.pfnWaitForSynchronizationObjectFromGpuCb = (rt_pfn_wait_sync_gpu_cb)fake_ok2;
   kt_fake.pfnSignalSynchronizationObjectFromGpuCb = (rt_pfn_signal_sync_gpu_cb)fake_ok2;
   /* GPU 信号换二版回调 */
   kt_fake.pfnSignalSynchronizationObjectFromGpu2Cb =
      (rt_pfn_signal_sync_gpu2_cb)fake_ok2;
   kt_fake.pfnCreatePagingQueueCb = fake_create_pq;
   kt_fake.pfnDestroyPagingQueueCb = (rt_pfn_destroy_paging_queue_cb)fake_ok2;
   kt_fake.pfnMapGpuVirtualAddressCb = fake_map_gpuva;
   kt_fake.pfnFreeGpuVirtualAddressCb = (rt_pfn_free_gpuva_cb)fake_free_gpuva;
   kt_fake.pfnReserveGpuVirtualAddressCb = fake_reserve_gpuva;
   kt_fake.pfnMakeResidentCb = (rt_pfn_make_resident_cb)fake_ok2;
   kt_fake.pfnCreateContextVirtualCb = fake_create_ctx;
   kt_fake.pfnSubmitCommandCb = (rt_pfn_submit_command_cb)fake_ok2;
}

static int fails;

/* 单 op UNMAP 批（gallium pan_bo.c 只发这种） */
static struct pan_kmod_vm_op
unmap_op(uint64_t va, uint64_t size)
{
   return (struct pan_kmod_vm_op){
      .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
      .va = {.start = va, .size = size},
   };
}

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 日志抓取：mesa 的文件 logger 写 stderr（util/log.c），把 fd 2 换到临时文件。
 * 失败用例用它核对写了对象与取值，并核对同一原因只写第一次 */
static FILE *cap_file;
static int cap_saved_fd = -1;
static char cap_buf[8192];

static void
cap_begin(void)
{
   fflush(stderr);
   cap_saved_fd = _dup(_fileno(stderr));
   cap_file = tmpfile();
   if (cap_file == NULL || cap_saved_fd < 0) {
      fprintf(stdout, "log capture setup failed\n");
      exit(1);
   }
   _dup2(_fileno(cap_file), _fileno(stderr));
}

static const char *
cap_end(void)
{
   size_t n;

   fflush(stderr);
   _dup2(cap_saved_fd, _fileno(stderr));
   _close(cap_saved_fd);
   cap_saved_fd = -1;

   fseek(cap_file, 0, SEEK_SET);
   n = fread(cap_buf, 1, sizeof(cap_buf) - 1, cap_file);
   cap_buf[n] = 0;
   fclose(cap_file);
   cap_file = NULL;
   return cap_buf;
}

static bool
cap_has(const char *s)
{
   return strstr(cap_buf, s) != NULL;
}

/* CPU 信号的回调：前 sig_cpu_fail 次按 sig_cpu_hr 拒绝（rt_hr_to_nt 折成
 * NTSTATUS），之后受理；记录收到要发的值 */
static unsigned sig_cpu_calls;
static HRESULT sig_cpu_hr;
static unsigned sig_cpu_fail;
static uint64_t sig_cpu_last_value;

static HRESULT APIENTRY CALLBACK
fake_signal_cpu(HANDLE hd, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *s)
{
   (void)hd;

   if (s->ObjectCount > 0)
      sig_cpu_last_value = s->FenceValueArray[0];
   if (sig_cpu_calls++ < sig_cpu_fail)
      return sig_cpu_hr;
   return S_OK;
}

int
main(void)
{
   struct pan_kmod_dev *dev;
   struct pan_kmod_vm *vm, *vm2, *vm3, *vm4;
   struct pan_kmod_bo *bo, *bo2;
   struct pan_wddm_fence snap;
   struct pan_kmod_vm_op op, ops[2];
   UINT64 *gpage;
   DWORD old_prot;
   PVOID veh;
   unsigned k;
   void *xctx = NULL;

   kt_fill();
   dev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                          &kt_fake, NULL, &xctx, 0, NULL);
   CHECK(dev && xctx);

   /* 1. 懒建：VM 建好（分页队列走了）但没访问 vm_sync → 建 fence 零调用；首次
    * vm_sync_handle 才建，之后 lock/handle/快照都不再建 */
   vm = pan_kmod_vm_create(dev, PAN_KMOD_VM_FLAG_TRACK_ACTIVITY, 0, 0);
   CHECK(vm && fake.create2 == 0);
   CHECK(panthor_kmod_vm_sync_handle(vm) == 0x777 && fake.create2 == 1);
   CHECK(panthor_kmod_vm_sync_lock(vm) == 0 && fake.create2 == 1);
   panthor_kmod_vm_sync_unlock(vm, 1);
   CHECK(panthor_kmod_vm_sync_lock(vm) == 1);
   panthor_kmod_vm_sync_unlock(vm, 2);
   CHECK(fake.create2 == 1);

   /* 2. 快照三件套（cpu_va 是真内存），不重复建 */
   CHECK(pan_wddm_kmod_vm_sync_snapshot(vm, &snap) && fake.create2 == 1);
   CHECK(snap.handle == 0x777 && snap.cpu_va == (volatile uint64_t *)&fence_mem &&
         snap.gpu_va == 0);
   /* 3. 本后端不在 BO 上记 VM 时间线的读写点：op 表的 bo_wait 一律回 false（"没
    * 等到"），不进内核。读写、只读、超时 0 与无限各输一次 */
   bo = pan_kmod_bo_alloc(dev, vm, 4096, 0);
   bo2 = pan_kmod_bo_alloc(dev, vm, 4096, 0);
   CHECK(bo && bo2);
   CHECK(!pan_kmod_bo_wait(bo, INT64_MAX, false) && !pan_kmod_bo_wait(bo, 0, true));
   CHECK(!pan_kmod_bo_wait(bo2, INT64_MAX, true) && !pan_kmod_bo_wait(bo2, 0, false));
   CHECK(fake.wait_cpu == 0);

   /* 4~6. 按 VM 时间线的点在 CPU 上等（快照 fence）：未到点进内核等（点 5、点 7），
    * 值已过点走快路径、不进内核 */
   CHECK(pan_wddm_fence_wait_from_cpu(dev, 1, &snap, (uint64_t[]){ 5 }, false,
                                      OS_TIMEOUT_INFINITE) == 0 &&
         fake.wait_cpu == 1 && fake.wait_value == 5);
   CHECK(pan_wddm_fence_wait_from_cpu(dev, 1, &snap, (uint64_t[]){ 7 }, false,
                                      OS_TIMEOUT_INFINITE) == 0 &&
         fake.wait_value == 7);
   fence_mem = 7;
   CHECK(pan_wddm_fence_wait_from_cpu(dev, 1, &snap, (uint64_t[]){ 7 }, false,
                                      OS_TIMEOUT_INFINITE) == 0 &&
         fake.wait_cpu == 2);

   /* 7. TDR 饱和值 → 失败（快路径读到即报设备丢失）；8. 超时 → 失败（50 ms 到点） */
   fence_mem = PAN_WDDM_FENCE_TDR_VALUE;
   CHECK(pan_wddm_fence_wait_from_cpu(dev, 1, &snap, (uint64_t[]){ 5 }, false,
                                      OS_TIMEOUT_INFINITE) != 0 &&
         fake.wait_cpu == 2);
   fence_mem = 0;
   fake.set_event = false;
   CHECK(pan_wddm_fence_wait_from_cpu(dev, 1, &snap, (uint64_t[]){ 7 }, false,
                                      os_time_get_nano() + 50ull * 1000 * 1000) != 0 &&
         fake.wait_cpu == 3);
   fake.set_event = true;
   /* 9. VM 毁时 fence 毁（建过才毁；先放 BO 再毁 VM = gallium 拆序）；没访问过 vm_sync
    * 的 VM（PanVK 形态）不毁 */
   pan_kmod_bo_put(bo);
   pan_kmod_bo_put(bo2);
   pan_kmod_vm_destroy(vm);
   CHECK(fake.destroy_sync == 1 && fake.destroy_handle == 0x777);
   vm2 = pan_kmod_vm_create(dev, PAN_KMOD_VM_FLAG_TRACK_ACTIVITY, 0, 0);
   CHECK(vm2);
   pan_kmod_vm_destroy(vm2);
   CHECK(fake.destroy_sync == 1);

   /* ---- （验收方案 B）：vm_bind 的 DEFER_TO_NEXT_IDLE_POINT（vm3 全程 TRACK_ACTIVITY） ---- */

   /* 10. IMMEDIATE 基线（路径未动）、ASYNC 与未知模式照旧 -1 零调用 */
   vm3 = pan_kmod_vm_create(dev, PAN_KMOD_VM_FLAG_TRACK_ACTIVITY, 0, 0);
   CHECK(vm3 && fake.create2 == 1);
   op = unmap_op(0x1000, 8192);
   CHECK(pan_kmod_vm_bind(vm3, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
   CHECK(fake.free_cnt == 1 && fake.frees[0].va == 0x1000 && fake.frees[0].size == 8192);
   k = kcalls();
   CHECK(pan_kmod_vm_bind(vm3, PAN_KMOD_VM_OP_MODE_ASYNC, &op, 1) == -1);
   CHECK(pan_kmod_vm_bind(vm3, (enum pan_kmod_vm_op_mode)7, &op, 1) == -1);   /* 未知模式同口径 */
   CHECK(kcalls() == k);

   /* 11. DEFER UNMAP（fence 没建过）：回 0、零内核调用——不 Free、不建 fence */
   op = unmap_op(0x2000, 4096);
   CHECK(pan_kmod_vm_bind(vm3, PAN_KMOD_VM_OP_MODE_DEFER_TO_NEXT_IDLE_POINT, &op, 1) == 0);
   CHECK(kcalls() == k && fake.free_cnt == 1 && fake.create2 == 1);

   /* 12. fence 建过且值已过点（TDR 饱和值 ≥ 点 3）：DEFER 照样零调用（没有"到点当场
    *    Free"的快路），也不读 fence（guard_veh 探针 0 次） */
   gpage = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
   CHECK(gpage);
   *gpage = PAN_WDDM_FENCE_TDR_VALUE;
   fence_cpu = gpage;
   CHECK(panthor_kmod_vm_sync_handle(vm3) == 0x777 && fake.create2 == 2);
   fence_cpu = &fence_mem;
   CHECK(panthor_kmod_vm_sync_lock(vm3) == 0);
   panthor_kmod_vm_sync_unlock(vm3, 3);            /* gallium 提交后记点 3 */
   veh = AddVectoredExceptionHandler(1, guard_veh);
   CHECK(veh && VirtualProtect(gpage, 4096, PAGE_READWRITE | PAGE_GUARD, &old_prot));
   k = kcalls();
   op = unmap_op(0x3000, 4096);
   CHECK(pan_kmod_vm_bind(vm3, PAN_KMOD_VM_OP_MODE_DEFER_TO_NEXT_IDLE_POINT, &op, 1) == 0);
   CHECK(kcalls() == k && guard_hits == 0);
   /* 探针自检：真读一次 fence 应计 1 次并读到真值（否则上一条 guard_hits == 0 是空断言） */
   CHECK(pan_wddm_kmod_vm_sync_snapshot(vm3, &snap) &&
         snap.cpu_va == (volatile uint64_t *)gpage);
   CHECK(pan_wddm_fence_read(&snap) == PAN_WDDM_FENCE_TDR_VALUE && guard_hits == 1);
   RemoveVectoredExceptionHandler(veh);

   /* 13. 同批 [DEFER UNMAP, AUTO MAP]：UNMAP 那条零调用、不打断批；MAP 照 IMMEDIATE
    *    执行（Map + 首次 MakeResident 共两次调用）并回填 VA */
   bo = pan_kmod_bo_alloc(dev, vm3, 4096, 0);
   CHECK(bo);
   ops[0] = unmap_op(0x4000, 4096);
   ops[1] = (struct pan_kmod_vm_op){
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va = {.start = PAN_KMOD_VM_MAP_AUTO_VA, .size = 4096},
      .map = {.bo = bo, .bo_offset = 0},
   };
   k = kcalls();
   CHECK(pan_kmod_vm_bind(vm3, PAN_KMOD_VM_OP_MODE_DEFER_TO_NEXT_IDLE_POINT, ops, 2) == 0);
   CHECK(ops[1].va.start == FAKE_AUTO_VA && fake.map_cnt == 1);
   CHECK(kcalls() == k + 2 && fake.free_cnt == 1);
   pan_kmod_bo_put(bo);
   pan_kmod_vm_destroy(vm3);
   CHECK(fake.free_cnt == 1 && fake.destroy_sync == 2);   /* VM 毁不补 Free；fence 毁了 */
   VirtualFree(gpage, 0, MEM_RELEASE);

   /* 14. DEFER 要求 TRACK_ACTIVITY（panthor :953-958）：无 TRACK 的 VM 回 -1 零调用、
    *    IMMEDIATE 正常 */
   vm4 = pan_kmod_vm_create(dev, 0, 0, 0);
   CHECK(vm4);
   op = unmap_op(0x1000, 4096);
   k = kcalls();
   CHECK(pan_kmod_vm_bind(vm4, PAN_KMOD_VM_OP_MODE_DEFER_TO_NEXT_IDLE_POINT, &op, 1) == -1);
   CHECK(kcalls() == k);
   CHECK(pan_kmod_vm_bind(vm4, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
   CHECK(fake.free_cnt == 2 && fake.frees[1].va == 0x1000);
   pan_kmod_vm_destroy(vm4);

   /* 15/16.：fence 直读的 SEH 保护。CPU VA 指向 PAGE_NOACCESS / PAGE_GUARD 页时
    *    pan_wddm_fence_read 返回 0、进程不死（pan_wddm_fence.c 以 /EHa 编译；修前这两处
    *    分别以 0xC0000005 / 0x80000001 杀死本进程，meson 记异常退出）。 */
   {
      struct pan_wddm_fence fr = {.handle = 1};
      void *np = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
      DWORD op;

      CHECK(np && VirtualProtect(np, 4096, PAGE_NOACCESS, &op));
      fr.cpu_va = (volatile uint64_t *)np;
      CHECK(pan_wddm_fence_read(&fr) == 0);               /* 15. NOACCESS：__except 接住 */
      fr.cpu_va = NULL;
      CHECK(pan_wddm_fence_read(&fr) == 0);               /* cpu_va NULL / fence NULL 恒 0 */
      CHECK(pan_wddm_fence_read(NULL) == 0);
      CHECK(VirtualProtect(np, 4096, PAGE_READWRITE, &op));   /* 恢复后正常读（热路径不变量） */
      *(volatile uint64_t *)np = 5;
      fr.cpu_va = (volatile uint64_t *)np;
      CHECK(pan_wddm_fence_read(&fr) == 5);
      CHECK(VirtualProtect(np, 4096, PAGE_READWRITE | PAGE_GUARD, &op));
      CHECK(pan_wddm_fence_read(&fr) == 0);               /* 16. GUARD：__except 接住（OS 已清 guard 位） */
      CHECK(pan_wddm_fence_read(&fr) == 5);               /* 一次性 guard：再读即真值 */
      VirtualFree(np, 0, MEM_RELEASE);
   }

   /* ---- UMC-KMOD-HWQ：打开时的用例 ----
    * 另建一个设备：传输表复制回调传输的表，只把硬件队列五项换成假入口；状态
    * 直接置为打开（D3D 路径的能力探测只接了一半，测试直接写状态）。建组时建一个队列，随后的提交、
    * GPU 等与 GPU 信号都排在队列上，未打开时的调用一次都不出现。 */
   {
      struct pan_kmod_dev *dev_hwq;
      struct pan_wddm_kmod_dev *wdev_hwq;
      struct pan_wddm_group_params gp = {
         .group_priority = PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM,
         .queue_count = 1,
         .queues[0] = { .priority = 0, .ringbuf_size = 4096 },
         .compute_mask = 1,
         .fragment_mask = 1,
         .tiler_mask = 1,
         .max_compute_cores = 1,
         .max_fragment_cores = 1,
         .max_tiler_cores = 1,
      };
      struct pan_wddm_queue_stream stream = {
         .stream_addr = 0x10000,   /* 开发板实测：队列提交的 dma 0x10000+24 */
         .queue_index = 0,
         .stream_size = 24,
      };
      /* 已排队值的记账随对象走（真原语建对象时分配）：这里给两个对象各一个字 */
      static uint64_t w_queued[2];
      struct pan_wddm_fence w[2] = {
         { .handle = 0x777, .cpu_va = &fence_mem, .queued_max = &w_queued[0] },
         { .handle = 0x778, .cpu_va = &fence_mem, .queued_max = &w_queued[1] },
      };
      uint64_t vals[2] = { 5, 9 };
      uint32_t hctx_open = 0;
      unsigned ok2_before;

      memset(&hwq, 0, sizeof(hwq));
      hwq_progress_mem = 0;
      memcpy(&xp_hwq, &pan_wddm_xport_d3dddi, sizeof(xp_hwq));
      /* 拷贝出的表不算回调传输（改前按表的地址判，拷贝与原表地址不同）：清掉表尾四项，用例原意不变 */
      xp_hwq.kind = 0;
      xp_hwq.caps = 0;
      xp_hwq.dev_destroyed = NULL;
      xp_hwq.ctx_lookup = NULL;
      xp_hwq.create_hw_queue = fake_create_hw_queue;
      xp_hwq.destroy_hw_queue = fake_destroy_hw_queue;
      xp_hwq.submit_command_to_hw_queue = fake_submit_hwq;
      xp_hwq.submit_wait_for_sync_objects_to_hw_queue = fake_wait_hwq;
      xp_hwq.submit_signal_sync_objects_to_hw_queue = fake_signal_hwq;

      dev_hwq = pan_wddm_kmod_dev_create_with_xport(&xp_hwq, xctx, 0, 0, 0, 0,
                                                   &test_allocator);
      CHECK(dev_hwq != NULL);
      if (dev_hwq != NULL) {
         wdev_hwq = to_wddm_dev(dev_hwq);
         pan_wddm_kmod_hw_sch_set(wdev_hwq, PAN_WDDM_HW_SCH_ENABLED);

         /* 17. 建组：上下文带 HwQueueSupported 建成后建一个队列 */
         CHECK(pan_wddm_kmod_group_create(dev_hwq, &gp, &hctx_open) == 0);
         CHECK(hctx_open != 0 && hwq.create_q == 1);
         CHECK(hwq.hwcontext == (uint64_t)hctx_open);

         /* 18. 提交经队列：每条流一次，私有数据只带一条子队列，进度值 1
          *     （进度栅栏从 0 起，开发板实测首条提交的进度值是 1） */
         ok2_before = fake.ok2;
         CHECK(pan_wddm_kmod_group_submit(dev_hwq, hctx_open, 1, &stream) == 0);
         CHECK(hwq.submit_q == 1 && fake.ok2 == ok2_before);
         CHECK(hwq.submit_hhwqueue == FAKE_HWQUEUE64);   /* 64 位原值，不截断 */
         CHECK(hwq.sc.hHwQueue == (D3DKMT_HANDLE)FAKE_HWQUEUE);
         CHECK(hwq.sc.HwQueueProgressFenceId == 1);
         CHECK(hwq.sc.CommandBuffer == stream.stream_addr &&
               hwq.sc.CommandLength == stream.stream_size);
         CHECK(hwq.sc.PrivateDriverDataSize == sizeof(RKG_SUB_PRIV));
         CHECK(hwq.sub_priv_size == sizeof(RKG_SUB_PRIV));
         CHECK(hwq.sub_priv.Magic == RKG_SUB_PRIV_MAGIC);
         CHECK(hwq.sub_priv.Version == (uint16_t)RKG_SUB_PRIV_VERSION);
         CHECK(hwq.sub_priv.QueueCount == 1 && hwq.sub_priv.Flags == 0);
         CHECK(hwq.sub_priv.Queues[0].QueueIndex == stream.queue_index);
         CHECK(hwq.sub_priv.Queues[0].LatestFlush == 0);
         CHECK(hwq.sub_priv.Queues[0].StreamAddr == stream.stream_addr);
         CHECK(hwq.sub_priv.Queues[0].StreamSize == stream.stream_size);
         CHECK(hwq.sc.NumPrimaries == 0 && hwq.sc.WrittenPrimaries == NULL);

         /* 19. 进度值只前进：系统已推到 3 时取 4，系统回到 0 时仍取 5
          *     （计数器），不倒退 */
         hwq_progress_mem = 3;
         CHECK(pan_wddm_kmod_group_submit(dev_hwq, hctx_open, 1, &stream) == 0);
         CHECK(hwq.submit_q == 2 && hwq.sc.HwQueueProgressFenceId == 4);
         hwq_progress_mem = 0;
         CHECK(pan_wddm_kmod_group_submit(dev_hwq, hctx_open, 1, &stream) == 0);
         CHECK(hwq.submit_q == 3 && hwq.sc.HwQueueProgressFenceId == 5);

         /* 19b. 系统已把进度栅栏推到 TDR 饱和值：不再加一（否则回绕到 0），
          *      按原值提交，提交仍只调一次 */
         hwq_progress_mem = PAN_WDDM_FENCE_TDR_VALUE;
         CHECK(pan_wddm_kmod_group_submit(dev_hwq, hctx_open, 1, &stream) == 0);
         CHECK(hwq.submit_q == 4 &&
               hwq.sc.HwQueueProgressFenceId == UINT64_MAX);

         /* 20. GPU 等排在队列上：两个非 0 值对象一次带过去，队列句柄按 64 位
          *     原值传；未打开时的 WaitFromGpu 一次都不调（fake.ok2 不动） */
         ok2_before = fake.ok2;
         CHECK(pan_wddm_fence_wait_from_gpu(dev_hwq, hctx_open, 2, w, vals) == 0);
         CHECK(hwq.wait_q == 1 && fake.ok2 == ok2_before);
         CHECK(hwq.wait_hhwqueue == FAKE_HWQUEUE64);
         CHECK(hwq.wq.hHwQueue == (D3DKMT_HANDLE)FAKE_HWQUEUE);
         CHECK(hwq.wq_count == 2);
         CHECK(hwq.wq_objects[0] == 0x777 && hwq.wq_values[0] == 5);
         CHECK(hwq.wq_objects[1] == 0x778 && hwq.wq_values[1] == 9);

         /* 21. GPU 信号排在队列上：广播数组一个元素、一个对象；Flags 为 0——
          *     排队里没有更大的值（要发的值大于对象记账的已排队最大值时不带标志） */
         ok2_before = fake.ok2;
         CHECK(pan_wddm_fence_signal_from_gpu(dev_hwq, hctx_open, &w[0], 7) == 0);
         CHECK(hwq.signal_q == 1 && fake.ok2 == ok2_before);
         CHECK(hwq.signal_hhwqueue == FAKE_HWQUEUE64);
         CHECK(hwq.sq.BroadcastHwQueueCount == 1);
         CHECK(hwq.sq_queue == (D3DKMT_HANDLE)FAKE_HWQUEUE);
         CHECK(hwq.sq.Flags.Value == 0);
         CHECK(hwq.sq.ObjectCount == 1 && hwq.sq_object == 0x777 &&
               hwq.sq_value == 7);

         /* 21a. 队列提交失败（0xC000000D → -1）：入口只调一次，未打开时的
          *      SubmitCommand 不调；失败行写对象与取值，同一原因只写第一次 */
         {
            int rc;

            ok2_before = fake.ok2;
            hwq.submit_nt = (NTSTATUS)0xC000000D;
            cap_begin();
            rc = pan_wddm_kmod_group_submit(dev_hwq, hctx_open, 1, &stream);
            cap_end();
            CHECK(rc == -1 && hwq.submit_q == 5);
            CHECK(fake.ok2 == ok2_before);
            CHECK(cap_has("submit to hw queue failed") &&
                  cap_has("0xC000000D") && cap_has("progress=") &&
                  cap_has("command=0x10000+24"));
            cap_begin();
            rc = pan_wddm_kmod_group_submit(dev_hwq, hctx_open, 1, &stream);
            cap_end();
            CHECK(rc == -1 && hwq.submit_q == 6);
            CHECK(!cap_has("submit to hw queue failed"));
            hwq.submit_nt = 0;
         }

         /* 21b. 队列等待失败（0xC000000D → -1）：入口只调一次，未打开时的
          *      WaitFromGpu 不调；失败行写对象句柄与点值，只写第一次 */
         {
            int rc;

            ok2_before = fake.ok2;
            hwq.wait_nt = (NTSTATUS)0xC000000D;
            cap_begin();
            rc = pan_wddm_fence_wait_from_gpu(dev_hwq, hctx_open, 1, &w[0],
                                              &vals[0]);
            cap_end();
            CHECK(rc == -1 && hwq.wait_q == 2);
            CHECK(fake.ok2 == ok2_before);
            CHECK(cap_has("wait on hw queue failed") &&
                  cap_has("0xC000000D") && cap_has("handles=[0x777") &&
                  cap_has("values=[5"));
            cap_begin();
            rc = pan_wddm_fence_wait_from_gpu(dev_hwq, hctx_open, 1, &w[0],
                                              &vals[0]);
            cap_end();
            CHECK(rc == -1 && hwq.wait_q == 3);
            CHECK(!cap_has("wait on hw queue failed"));
            hwq.wait_nt = 0;
         }

         /* 21c. 队列信号失败（0xC000000D → -1）：入口只调一次，未打开时的
          *      SignalFromGpu 不调；失败行写对象与点值，只写第一次。这次信号
          *      带 AllowFenceRewind：用例 21 在同一对象上排过 7（记账值 7），
          *      当前值 0 小于 7，带标志的信号被拒时不再重发 */
         {
            int rc;

            ok2_before = fake.ok2;
            hwq.signal_nt = (NTSTATUS)0xC000000D;
            cap_begin();
            rc = pan_wddm_fence_signal_from_gpu(dev_hwq, hctx_open, &w[0], 7);
            cap_end();
            CHECK(rc == -1 && hwq.signal_q == 2);
            CHECK(fake.ok2 == ok2_before);
            CHECK(hwq.sq.Flags.Value == 0x4 && hwq.sq.Flags.AllowFenceRewind == 1u);
            CHECK(cap_has("signal on hw queue failed") &&
                  cap_has("0xC000000D") && cap_has("object=0x777") &&
                  cap_has("value=7"));
            cap_begin();
            rc = pan_wddm_fence_signal_from_gpu(dev_hwq, hctx_open, &w[0], 7);
            cap_end();
            CHECK(rc == -1 && hwq.signal_q == 3);
            CHECK(!cap_has("signal on hw queue failed"));
            hwq.signal_nt = 0;
         }

         /* 22. 拆组：先拆队列（64 位句柄原值）、后拆上下文 */
         pan_wddm_kmod_group_destroy(dev_hwq, hctx_open);
         CHECK(hwq.destroy_q == 1 && hwq.destroyed_q == FAKE_HWQUEUE64);

         /* 23. 队列没了（组已拆）：GPU 等改走上下文那一路，队列计数不动。
          *     上下文也已拆掉，回调传输对未登记的组句柄直接回参数无效
          *     （0xC000000D），所以返回值不是 0 */
         CHECK(pan_wddm_fence_wait_from_gpu(dev_hwq, hctx_open, 1, &w[0],
                                            &vals[0]) != 0);
         CHECK(hwq.wait_q == 3);

         /* 23a. 建队列失败（0xC000000D → -1）：上下文建好后拆掉，队列入口
          *      只调一次，提交与等、信号都不调；失败行只写第一次 */
         {
            uint32_t hctx_fail = 0xDEADBEEFu;
            int rc;

            hwq.create_nt = (NTSTATUS)0xC000000D;
            cap_begin();
            rc = pan_wddm_kmod_group_create(dev_hwq, &gp, &hctx_fail);
            cap_end();
            /* 上下文已拆，出参清零，不留它的句柄 */
            CHECK(rc == -1 && hctx_fail == 0);
            CHECK(hwq.create_q == 2 && hwq.submit_q == 6 &&
                  hwq.wait_q == 3 && hwq.signal_q == 3);
            CHECK(cap_has("hw queue create failed") &&
                  cap_has("0xC000000D"));
            cap_begin();
            rc = pan_wddm_kmod_group_create(dev_hwq, &gp, &hctx_fail);
            cap_end();
            CHECK(rc == -1 && hwq.create_q == 3);
            CHECK(!cap_has("hw queue create failed"));
            hwq.create_nt = 0;
         }

         pan_kmod_dev_destroy(dev_hwq);
      }
   }

   /* ---- 24. 同一 VM 按需增配数据窗（pan_kmod_vm_add_va_window）：首窗 + 第 2/3
    * 窗互不重叠，新窗里显式映射与 VM 时间线照常工作，销毁时全部归还 ---- */
   {
      struct pan_kmod_vm *vw;
      struct pan_wddm_kmod_vm *wvm;
      uint64_t ws1 = 0, wz1 = 0, ws2 = 0, wz2 = 0;
      uint64_t hs = 0x100000000ull, hsz = 0x100000000ull;

      /* 带显式 VA 请求区间的 VM：并进共用池，取首窗 [4 GiB, 8 GiB) */
      vw = pan_kmod_vm_create(dev, PAN_KMOD_VM_FLAG_TRACK_ACTIVITY, hs, hsz);
      CHECK(vw != NULL);
      if (vw != NULL) {
         wvm = to_wddm_vm(vw);
         pan_wddm_kmod_vm_explicit_va_range(vw, &hs, &hsz);
         CHECK(hs == 0x102000000ull && hsz == 0xfe000000ull);

         CHECK(pan_kmod_vm_add_va_window(vw, &ws1, &wz1) == 0);
         CHECK(ws1 == 0x200000000ull && wz1 == 0x100000000ull);
         CHECK(pan_kmod_vm_add_va_window(vw, &ws2, &wz2) == 0);
         CHECK(ws2 == 0x300000000ull && wz2 == 0x100000000ull);
         CHECK(ws1 >= hs + hsz && ws2 >= ws1 + wz1);
         CHECK(wvm->resv.n_data_windows == 2 &&
               wvm->resv.data_windows[0] == ws1 &&
               wvm->resv.data_windows[1] == ws2);

         /* 同一 VM 的懒建时间线照常工作 */
         CHECK(panthor_kmod_vm_sync_handle(vw) == 0x777);
         CHECK(panthor_kmod_vm_sync_lock(vw) == 0);
         panthor_kmod_vm_sync_unlock(vw, 1);

         /* 在新数据窗里显式映射，vm_bind 接受并原样回填地址 */
         bo = pan_kmod_bo_alloc(dev, vw, 4096, 0);
         CHECK(bo != NULL);
         if (bo != NULL) {
            struct pan_kmod_vm_op mop = {
               .type = PAN_KMOD_VM_OP_TYPE_MAP,
               .va = { .start = ws1 + 0x10000, .size = 4096 },
               .map = { .bo = bo, .bo_offset = 0 },
            };
            unsigned maps_before = fake.map_cnt;

            CHECK(pan_kmod_vm_bind(vw, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &mop,
                                   1) == 0);
            CHECK(fake.map_cnt == maps_before + 1);
            pan_kmod_bo_put(bo);
         }

         /* 唯一的 VM 销毁：池里 3 个窗（首窗 + 2 个数据窗）全部 Free */
         unsigned frees_before = fake.free_cnt;

         pan_kmod_vm_destroy(vw);
         CHECK(fake.free_cnt == frees_before + 3);
         CHECK(fake.frees[frees_before].va == 0x100000000ull &&
               fake.frees[frees_before + 1].va == ws1 &&
               fake.frees[frees_before + 2].va == ws2);
      }
   }

   /* ---- 25. CPU 信号的倒回重试（fence_rewind_retry）与已排队值的记账：
    *    被系统按"已排队的值"拒绝（STATUS_INVALID_PARAMETER）且重读的当前值
    *    仍小于要发的值时带 AllowFenceRewind 重发一次；当前值已到点、别的
    *    状态码、第一次就带标志的都不重发。记账（pan_wddm_fence_submitted_max）
    *    在进内核之前记最大值。 ---- */
   {
      static uint64_t q0;
      static uint64_t cur;
      struct pan_wddm_fence f = { .handle = 0x778, .cpu_va = &cur,
                                  .queued_max = &q0 };
      unsigned wait_before;

      kt_fake.pfnSignalSynchronizationObjectFromCpuCb =
         (rt_pfn_signal_sync_cpu_cb)fake_signal_cpu;
      sig_cpu_calls = 0;
      sig_cpu_fail = 0;
      sig_cpu_last_value = 0;

      /* 25a. 第一次拒绝、当前值 0 小于要发的 5：带标志重发一次，回 0 */
      cur = 0;
      q0 = 0;
      sig_cpu_fail = 1;
      sig_cpu_hr = E_INVALIDARG;   /* → STATUS_INVALID_PARAMETER */
      CHECK(pan_wddm_fence_signal_from_cpu(dev, &f, 5) == 0);
      CHECK(sig_cpu_calls == 2 && sig_cpu_last_value == 5);
      CHECK(pan_wddm_fence_submitted_max(&f) == 5);

      /* 25b. 当前值已不小于要发的值：重读不满足重发条件，回 -1、只调一次 */
      cur = 10;
      q0 = 5;
      sig_cpu_calls = 0;
      sig_cpu_fail = 1;
      CHECK(pan_wddm_fence_signal_from_cpu(dev, &f, 5) == -1);
      CHECK(sig_cpu_calls == 1);
      CHECK(pan_wddm_fence_submitted_max(&f) == 5);   /* 记账只增不减 */

      /* 25c. 别的状态码（拒绝的访问）不触发重发：回 -1、只调一次 */
      cur = 0;
      sig_cpu_calls = 0;
      sig_cpu_fail = 1;
      sig_cpu_hr = E_ACCESSDENIED;   /* → 0xC0000022，不是参数无效 */
      CHECK(pan_wddm_fence_signal_from_cpu(dev, &f, 5) == -1);
      CHECK(sig_cpu_calls == 1);

      /* 25d. 第一次就带标志（要发的值不大于记账的已排队值）：登记一次 CPU
       *     观察等待（fence_rewind_watch_begin），被拒后不再重发 */
      cur = 0;
      q0 = 9;
      sig_cpu_calls = 0;
      sig_cpu_fail = 1;
      sig_cpu_hr = E_INVALIDARG;
      wait_before = fake.wait_cpu;
      CHECK(pan_wddm_fence_signal_from_cpu(dev, &f, 5) == -1);
      CHECK(sig_cpu_calls == 1);
      CHECK(fake.wait_cpu == wait_before + 1);
      CHECK(pan_wddm_fence_submitted_max(&f) == 9);

      /* 25e. 不记账的栅栏（queued_max 为空）：submitted_max 回 0 */
      {
         struct pan_wddm_fence g = { .handle = 0x779, .cpu_va = &cur };

         cur = 0;
         sig_cpu_calls = 0;
         sig_cpu_fail = 1;
         CHECK(pan_wddm_fence_signal_from_cpu(dev, &g, 5) == 0);
         CHECK(pan_wddm_fence_submitted_max(&g) == 0u);
         CHECK(pan_wddm_fence_submitted_max(NULL) == 0u);
      }

      kt_fake.pfnSignalSynchronizationObjectFromCpuCb =
         (rt_pfn_signal_sync_cpu_cb)fake_ok2;
      sig_cpu_fail = 0;
   }

   pan_kmod_dev_destroy(dev);
   pan_wddm_xport_d3dddi_ctx_free(xctx);
   printf("pan_wddm_kmod_vm_sync_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
