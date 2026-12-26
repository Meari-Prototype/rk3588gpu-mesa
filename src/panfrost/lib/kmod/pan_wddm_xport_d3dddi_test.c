/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 回调传输的 PC 单测（meson test，仅 x64 host）。假 D3DDDI
 * 回调表记录收到的参数、按用例回可编程的 HRESULT；#include 传输 .c —— 假表
 * 与真表共用同一份誊写布局（偏移一致由同一编译单元保证， §2）。覆盖：
 * Escape 带 hRTDevice（且首参 = hRTAdapter）、Submit 的 BroadcastContext[0]、
 * Create2 的 Info 拷回、hContext 64 位不截断（经 32 位组句柄映射）、4 码 +
 * E_PENDING 折算、建拆 5 入口 NULL 时 dev 建/毁不崩、缺回调拒绝建 dev。
 * 文档：UMC-KMOD
 */

/* 直接编入被测传输（连同它誊写的回调表 / D3DDDICB 布局与 rt_hr_to_nt） */
#include "pan_wddm_xport_d3dddi.c"

#include <errno.h>
#include <io.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c11/threads.h"
#include "pan_wddm_fence.h"
#include "pan_wddm_kmod_priv.h"

#define FAKE_RT_ADAPTER   ((HANDLE)(uintptr_t)0x1111222233330001ull)
#define FAKE_RT_DEVICE    ((HANDLE)(uintptr_t)0x1111222233330002ull)
#define FAKE_RT_CONTEXT   0x0000baadf00dcafeull      /* > 32 位：截断必现差异 */
#define FAKE_FENCE_CPUVA  0xdead0000beef0000ull

/* 回调侧硬件队列的值。进度栅栏句柄与 GPU 地址取开发板日志的
 * 建队列行；CPU 地址用本进程可读的映射（&hwq_progress_mem），开发板日志的 CPU
 * 地址只用在 KMT 用例。队列句柄本身没有在开发板打印，用设想值，但按回调侧的指针
 * 宽 HANDLE 取非 0 高 32 位，证明 64 位保存与传递不截断（同一数值）。 */
#define FAKE_HWQ64        0xFFFF910200000051ull
#define HWQ_FENCE_HANDLE  1073742528u
#define HWQ_FENCE_GPU     0x800000000040ull
static uint64_t hwq_progress_mem;

/* 并发探测用例：第一个建上下文线程在 Flags=0 的假回调里停住，主线程确认第二个
 * 建组线程已在 hw_sch_lock 上等待后放行。 */
static mtx_t probe_mtx;
static cnd_t probe_cnd;
static bool probe_entered;
static bool probe_release;

static struct {
   HRESULT hr, hr_submit, hr_ctx, hr_wait;   /* 可编程返回值 */
   int32_t esc_inner_status;                 /* 非 0 时写进 Escape 信封的 status */
   UINT64 paging_fence;
   /* 记录 */
   bool esc_param_ok;
   unsigned esc_calls, submit_calls, destroy_ctx_calls;
   HANDLE esc_hcontext, submit_bc0, destroy_ctx_seen, signal_gpu_hctx;
   UINT submit_bc_count;
   /* 让出与收回 */
   HRESULT hr_offer, hr_reclaim;
   bool offer_new, reclaim_new;         /* true = 走的是新版回调 */
   unsigned offer_calls, reclaim_calls;
   UINT offer_count, reclaim_count;
   D3DKMT_HANDLE offer_handle0, offer_handle1, reclaim_handle0;
   D3DDDI_OFFER_PRIORITY offer_priority;
   UINT offer_flags;
   D3DKMT_HANDLE reclaim_paging_queue;
   UINT64 fence_out;                    /* 回调回的分页 fence */
   D3DDDI_RECLAIM_RESULT cb_results[4]; /* 回调写回的结果（假回调按它填） */
   /* 建上下文的完整结构（未打开时整块比对）、探测的前几次失败 */
   unsigned ctx_calls, ctx_fail_first;
   bool ctx_no_handle;                  /* S_OK 却不填 hContext：按失败回滚 */
   HRESULT hr_destroy_ctx;              /* 拆上下文回调的 HRESULT */
   bool ctx_block;                      /* 第一次建上下文停在 probe 闸门上 */
   D3DDDICB_CREATECONTEXTVIRTUAL ctx_seen[4];
   RKG_CTX_PRIV cc_priv;
   UINT cc_priv_size;
   /* 未打开的提交、GPU 等与信号收到的完整结构（整块比对）；
    * GPU 信号是二版结构 */
   D3DDDICB_SUBMITCOMMAND sc;
   RKG_SUB_PRIV sc_priv;
   UINT sc_priv_size;
   D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wg;
   D3DKMT_HANDLE wg_obj[4];   /* 数组本体在被调方帧里，回调内快照 */
   UINT64 wg_val[4];
   D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sg;
   unsigned wait_gpu_calls;
   /* 硬件队列五项 */
   HRESULT hr_hwq_create, hr_hwq_destroy, hr_hwq_submit, hr_hwq_wait, hr_hwq_signal;
   bool hwq_create_no_handle;
   unsigned hwq_create_calls, hwq_destroy_calls, hwq_submit_calls;
   unsigned hwq_wait_calls, hwq_signal_calls;
   HANDLE hwq_context_seen, hwq_destroyed;
   D3DDDICB_CREATEHWQUEUE cq;
   RKG_HWQ_PRIV cq_priv;
   UINT cq_priv_size;
   D3DDDICB_SUBMITCOMMANDTOHWQUEUE qs;
   RKG_SUB_PRIV qs_priv;
   UINT qs_priv_size;
   D3DDDICB_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE qw;
   D3DKMT_HANDLE qw_obj[4];
   UINT64 qw_val[4];
   D3DDDICB_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE qg;
   D3DKMT_HANDLE qg_obj[4];   /* 数组本体在被调方帧里，回调内快照 */
   UINT64 qg_val[4];
   HANDLE qg_queue[2];
   /* 拆除顺序：1 = 拆队列、2 = 拆上下文 */
   unsigned seq[8], seq_n;
   /* 失败日志的用例：VM_GET_STATE 应答里的 state（vm_state_set 时写入）、
    * Lock2 交出的映射与 Unlock2 的返回值 */
   bool vm_state_set;
   uint32_t vm_state;
   HRESULT hr_unlock;
   unsigned lock_calls, unlock_calls;
   /* GPU 地址预留：4 GiB 以上的预留回 hr_reserve_high（S_OK 时正常成功），以下的
    * 回 S_OK；成功时回显请求的起点。记录次数与最后一次的起点 */
   HRESULT hr_reserve_high;
   unsigned reserve_calls;
   UINT64 reserve_last_base;
} fake;

static void
fake_seq(unsigned what)
{
   if (fake.seq_n < ARRAY_SIZE(fake.seq))
      fake.seq[fake.seq_n++] = what;
}

static void
fake_reset(void)
{
   memset(&fake, 0, sizeof(fake));
   fake.hr = fake.hr_submit = fake.hr_ctx = fake.hr_wait = S_OK;
   fake.hr_offer = fake.hr_reclaim = S_OK;
   fake.hr_hwq_create = fake.hr_hwq_destroy = S_OK;
   fake.hr_hwq_submit = fake.hr_hwq_wait = fake.hr_hwq_signal = S_OK;
   fake.hr_unlock = S_OK;
   fake.hr_destroy_ctx = S_OK;
   fake.esc_param_ok = true;
}

static HRESULT APIENTRY CALLBACK fake_escape(HANDLE ha, const D3DDDICB_ESCAPE *e)
{
   fake.esc_calls++;
   fake.esc_param_ok = fake.esc_param_ok && ha == FAKE_RT_ADAPTER &&
                       e->hDevice == FAKE_RT_DEVICE;
   fake.esc_hcontext = e->hContext;
   /* 通道成功、内核驱动在信封里回失败（组状态查询用例） */
   if (fake.hr == S_OK && fake.esc_inner_status != 0)
      ((rkgpu_esc_hdr *)e->pPrivateDriverData)->status = fake.esc_inner_status;
   /* VM 状态查询：按内核驱动的写法把 state 写进信封参数区 */
   if (fake.hr == S_OK && fake.vm_state_set &&
       ((rkgpu_esc_hdr *)e->pPrivateDriverData)->code == RKGPU_ESC_VM_GET_STATE) {
      struct rkgpu_panthor_vm_get_state st = { .state = fake.vm_state };

      memcpy((uint8_t *)e->pPrivateDriverData + RKGPU_ESC_ARGS_OFFSET, &st,
             sizeof(st));
   }
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK
fake_reserve(HANDLE hd, D3DDDI_RESERVEGPUVIRTUALADDRESS *r)
{
   (void)hd;
   fake.reserve_calls++;
   fake.reserve_last_base = r->BaseAddress;
   if (r->BaseAddress >= 0x100000000ull && fake.hr_reserve_high != S_OK)
      return fake.hr_reserve_high;
   r->VirtualAddress = r->BaseAddress;
   return S_OK;
}

/* Lock2 交出一块真内存；Unlock2 按 hr_unlock 返回 */
static uint64_t lock_mem;

static HRESULT APIENTRY CALLBACK fake_lock2(HANDLE hd, D3DDDICB_LOCK2 *l)
{
   (void)hd;
   fake.lock_calls++;
   l->pData = &lock_mem;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
fake_unlock2(HANDLE hd, const D3DDDICB_UNLOCK2 *u)
{
   (void)hd; (void)u;
   fake.unlock_calls++;
   return fake.hr_unlock;
}

/* 日志抓取：mesa 的文件 logger 写 stderr（util/log.c），把 fd 2 换到临时文件 */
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

/* 子串 needle 在 hay 中出现的次数 */
static unsigned
count_of(const char *hay, const char *needle)
{
   unsigned n = 0;
   for (const char *p = strstr(hay, needle); p; p = strstr(p + 1, needle))
      n++;
   return n;
}

static HRESULT APIENTRY CALLBACK fake_allocate(HANDLE hd, D3DDDICB_ALLOCATE *a)
{
   (void)hd;
   a->pAllocationInfo2[0].hAllocation = 0x1234;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_map(HANDLE hd, D3DDDI_MAPGPUVIRTUALADDRESS *m)
{
   (void)hd;
   m->VirtualAddress = m->BaseAddress;      /* 显式 VA：回显请求值 */
   m->PagingFenceValue = fake.paging_fence;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_make_resident(HANDLE hd, D3DDDI_MAKERESIDENT *mr)
{
   (void)hd;
   mr->PagingFenceValue = fake.paging_fence;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_wait_cpu(
   HANDLE hd, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *w)
{
   (void)hd;
   if (w->hAsyncEvent)
      SetEvent(w->hAsyncEvent);             /* 分页 fence 等待立即满足 */
   return fake.hr_wait;
}

static HRESULT APIENTRY CALLBACK fake_create_pq(HANDLE hd,
                                                 D3DDDICB_CREATEPAGINGQUEUE *pq)
{
   (void)hd;
   pq->hPagingQueue = 0x51;
   pq->hSyncObject = 0x52;
   pq->FenceValueCPUVirtualAddress = (VOID *)(uintptr_t)0x53ull;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_create_ctx(
   HANDLE hd, D3DDDICB_CREATECONTEXTVIRTUAL *cc)
{
   (void)hd;
   /* 探测的第一次（有时两次）按用例回 E_FAIL（折成 0xC0000001）；入参结构在
    * 写回 hContext 之前留存，供未打开的整块比对。私有数据指向调用方栈上的
    * RKG_CTX_PRIV，必须在调用当时拷出来（调用返回后那块栈已失效）。 */
   if (fake.ctx_calls < ARRAY_SIZE(fake.ctx_seen)) {
      fake.ctx_seen[fake.ctx_calls] = *cc;
      fake.cc_priv_size = cc->PrivateDriverDataSize;
      if (cc->pPrivateDriverData != NULL &&
          cc->PrivateDriverDataSize <= sizeof(fake.cc_priv))
         memcpy(&fake.cc_priv, cc->pPrivateDriverData,
                cc->PrivateDriverDataSize);
   }
   fake.ctx_calls++;
   /* 并发用例：第一次调用（Flags=0 的探测）停在这里，等主线程放行 */
   if (fake.ctx_block && fake.ctx_calls == 1) {
      mtx_lock(&probe_mtx);
      probe_entered = true;
      cnd_signal(&probe_cnd);
      while (!probe_release)
         cnd_wait(&probe_cnd, &probe_mtx);
      mtx_unlock(&probe_mtx);
   }
   if (fake.ctx_fail_first > 0) {
      fake.ctx_fail_first--;
      return E_FAIL;
   }
   if (!fake.ctx_no_handle)
      cc->hContext = (HANDLE)(uintptr_t)FAKE_RT_CONTEXT;
   return fake.hr_ctx;
}

static HRESULT APIENTRY CALLBACK fake_destroy_ctx(
   HANDLE hd, const D3DDDICB_DESTROYCONTEXT *d)
{
   (void)hd;
   fake.destroy_ctx_calls++;
   fake.destroy_ctx_seen = d->hContext;
   fake_seq(2);
   return fake.hr_destroy_ctx;
}

static HRESULT APIENTRY CALLBACK fake_submit(HANDLE hd,
                                              const D3DDDICB_SUBMITCOMMAND *sc)
{
   (void)hd;
   fake.submit_calls++;
   fake.submit_bc_count = sc->BroadcastContextCount;
   fake.submit_bc0 = sc->BroadcastContext[0];
   fake.sc = *sc;
   fake.sc_priv_size = sc->PrivateDriverDataSize;
   if (sc->pPrivateDriverData != NULL &&
       sc->PrivateDriverDataSize <= sizeof(fake.sc_priv))
      memcpy(&fake.sc_priv, sc->pPrivateDriverData, sc->PrivateDriverDataSize);
   return fake.hr_submit;
}

static HRESULT APIENTRY CALLBACK fake_create_sync2(
   HANDLE hd, D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *s)
{
   (void)hd;
   s->hSyncObject = 0x777;                  /* 出参三件套（Info 是进出参数） */
   s->Info.MonitoredFence.FenceValueCPUVirtualAddress =
      (VOID *)(uintptr_t)FAKE_FENCE_CPUVA;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_signal_gpu(
   HANDLE hd, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *sg)
{
   (void)hd;
   /* 二版结构没有 hContext：上下文经广播数组第 0 项携带（传输恒填 1 个） */
   fake.signal_gpu_hctx = sg->BroadcastContextCount ? sg->BroadcastContextArray[0]
                                                    : NULL;
   fake.sg = *sg;
   return fake.hr;
}

/* 未打开时的 GPU 等待结构（整块比对），返回 fake.hr */
static HRESULT APIENTRY CALLBACK fake_wait_gpu(
   HANDLE hd, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *wg)
{
   (void)hd;
   fake.wait_gpu_calls++;
   fake.wg = *wg;
   /* 对象与点值数组本体在被调方帧里，返回后不可解引用；趁回调还在帧内快照
    * （fake_wait_hwq 的 qw_obj/qw_val 同款） */
   for (UINT i = 0; i < wg->ObjectCount && i < ARRAY_SIZE(fake.wg_obj); i++) {
      fake.wg_obj[i] = wg->ObjectHandleArray[i];
      fake.wg_val[i] = wg->MonitoredFenceValueArray[i];
   }
   return fake.hr;
}

/* ---- 硬件队列五项。入参结构在写回出参之前留存 ---- */

static HRESULT APIENTRY CALLBACK fake_create_hwq(
   HANDLE hd, D3DDDICB_CREATEHWQUEUE *q)
{
   (void)hd;
   fake.hwq_create_calls++;
   fake.hwq_context_seen = q->hHwContext;
   fake.cq = *q;
   fake.cq_priv_size = q->PrivateDriverDataSize;
   if (q->pPrivateDriverData != NULL &&
       q->PrivateDriverDataSize <= sizeof(fake.cq_priv))
      memcpy(&fake.cq_priv, q->pPrivateDriverData, q->PrivateDriverDataSize);
   if (fake.hwq_create_no_handle)
      return fake.hr_hwq_create;   /* S_OK 但不填 hHwQueue：按失败 */
   q->hHwQueue = (HANDLE)(uintptr_t)FAKE_HWQ64;
   q->hHwQueueProgressFence = HWQ_FENCE_HANDLE;
   q->HwQueueProgressFenceCPUVirtualAddress = &hwq_progress_mem;
   q->HwQueueProgressFenceGPUVirtualAddress = HWQ_FENCE_GPU;
   return fake.hr_hwq_create;
}

static HRESULT APIENTRY CALLBACK fake_destroy_hwq(
   HANDLE hd, const D3DDDICB_DESTROYHWQUEUE *q)
{
   (void)hd;
   fake.hwq_destroy_calls++;
   fake.hwq_destroyed = q->hHwQueue;
   fake_seq(1);
   return fake.hr_hwq_destroy;
}

static HRESULT APIENTRY CALLBACK fake_submit_hwq(
   HANDLE hd, const D3DDDICB_SUBMITCOMMANDTOHWQUEUE *q)
{
   (void)hd;
   fake.hwq_submit_calls++;
   fake.qs = *q;
   fake.qs_priv_size = q->PrivateDriverDataSize;
   if (q->pPrivateDriverData != NULL &&
       q->PrivateDriverDataSize <= sizeof(fake.qs_priv))
      memcpy(&fake.qs_priv, q->pPrivateDriverData, q->PrivateDriverDataSize);
   return fake.hr_hwq_submit;
}

static HRESULT APIENTRY CALLBACK fake_wait_hwq(
   HANDLE hd, const D3DDDICB_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE *q)
{
   (void)hd;
   fake.hwq_wait_calls++;
   fake.qw = *q;
   for (UINT i = 0; i < q->ObjectCount && i < ARRAY_SIZE(fake.qw_obj); i++) {
      fake.qw_obj[i] = q->ObjectHandleArray[i];
      fake.qw_val[i] = q->FenceValueArray[i];
   }
   return fake.hr_hwq_wait;
}

static HRESULT APIENTRY CALLBACK fake_signal_hwq(
   HANDLE hd, const D3DDDICB_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE *q)
{
   (void)hd;
   fake.hwq_signal_calls++;
   fake.qg = *q;
   /* 对象与点值数组本体在被调方帧里，返回后不可解引用；趁回调还在帧内快照
    * （fake_wait_hwq 的 qw_obj/qw_val 同款） */
   for (UINT i = 0; i < q->ObjectCount && i < ARRAY_SIZE(fake.qg_obj); i++) {
      fake.qg_obj[i] = q->ObjectHandleArray[i];
      fake.qg_val[i] = q->FenceValueArray[i];
   }
   for (ULONG i = 0; i < q->BroadcastHwQueueCount &&
                    i < ARRAY_SIZE(fake.qg_queue); i++)
      fake.qg_queue[i] = q->BroadcastHwQueueArray[i];
   return fake.hr_hwq_signal;
}

static HRESULT APIENTRY CALLBACK fake_ok2(HANDLE hd, const void *p)
{
   (void)hd; (void)p;
   return S_OK;
}

/* 让出与收回的五个假回调。记录收到的参数，按 fake.cb_results /
 * fake.fence_out 写回出参，返回 fake.hr_offer / fake.hr_reclaim */

static HRESULT APIENTRY CALLBACK
fake_offer2(HANDLE hd, const D3DDDICB_OFFERALLOCATIONS2 *o)
{
   (void)hd;
   fake.offer_calls++;
   fake.offer_new = true;
   fake.offer_count = o->NumAllocations;
   fake.offer_handle0 = o->HandleList ? o->HandleList[0] : 0;
   fake.offer_handle1 = o->HandleList && o->NumAllocations > 1 ? o->HandleList[1] : 0;
   fake.offer_priority = o->Priority;
   fake.offer_flags = o->Flags.Value;
   return fake.hr_offer;
}

static HRESULT APIENTRY CALLBACK
fake_offer1(HANDLE hd, const D3DDDICB_OFFERALLOCATIONS *o)
{
   (void)hd;
   fake.offer_calls++;
   fake.offer_new = false;
   fake.offer_count = o->NumAllocations;
   fake.offer_handle0 = o->HandleList ? o->HandleList[0] : 0;
   fake.offer_priority = o->Priority;
   return fake.hr_offer;
}

static HRESULT APIENTRY CALLBACK
fake_reclaim3(HANDLE hd, D3DDDICB_RECLAIMALLOCATIONS3 *r)
{
   (void)hd;
   fake.reclaim_calls++;
   fake.reclaim_new = true;
   fake.reclaim_count = r->NumAllocations;
   fake.reclaim_paging_queue = r->PagingQueue;
   fake.reclaim_handle0 = r->HandleList ? r->HandleList[0] : 0;
   for (UINT i = 0; r->pResults && i < r->NumAllocations && i < 4; i++)
      r->pResults[i] = fake.cb_results[i];
   r->PagingFenceValue = fake.fence_out;
   return fake.hr_reclaim;
}

static HRESULT APIENTRY CALLBACK
fake_reclaim2(HANDLE hd, D3DDDICB_RECLAIMALLOCATIONS2 *r)
{
   (void)hd;
   fake.reclaim_calls++;
   fake.reclaim_new = false;
   fake.reclaim_count = r->NumAllocations;
   fake.reclaim_paging_queue = r->PagingQueue;
   fake.reclaim_handle0 = r->HandleList ? r->HandleList[0] : 0;
   for (UINT i = 0; r->pDiscarded && i < r->NumAllocations && i < 4; i++)
      r->pDiscarded[i] = fake.cb_results[i] != D3DDDI_RECLAIM_RESULT_OK;
   r->PagingFenceValue = fake.fence_out;
   return fake.hr_reclaim;
}

static HRESULT APIENTRY CALLBACK
fake_reclaim1(HANDLE hd, const D3DDDICB_RECLAIMALLOCATIONS *r)
{
   (void)hd;
   fake.reclaim_calls++;
   fake.reclaim_new = false;
   fake.reclaim_count = r->NumAllocations;
   fake.reclaim_handle0 = r->HandleList ? r->HandleList[0] : 0;
   for (UINT i = 0; r->pDiscarded && i < r->NumAllocations && i < 4; i++)
      r->pDiscarded[i] = fake.cb_results[i] != D3DDDI_RECLAIM_RESULT_OK;
   return fake.hr_reclaim;
}

static D3DDDI_DEVICECALLBACKS kt_fake;

static void
kt_fill(void)
{
   memset(&kt_fake, 0, sizeof(kt_fake));
   kt_fake.pfnAllocateCb = fake_allocate;
   kt_fake.pfnDeallocate2Cb = (rt_pfn_deallocate2_cb)fake_ok2;
   kt_fake.pfnLock2Cb = fake_lock2;
   kt_fake.pfnUnlock2Cb = fake_unlock2;
   kt_fake.pfnEscapeCb = fake_escape;
   kt_fake.pfnDestroyContextCb = fake_destroy_ctx;
   kt_fake.pfnCreateSynchronizationObject2Cb = fake_create_sync2;
   kt_fake.pfnDestroySynchronizationObjectCb = (rt_pfn_destroy_sync_cb)fake_ok2;
   kt_fake.pfnWaitForSynchronizationObjectFromCpuCb = fake_wait_cpu;
   kt_fake.pfnSignalSynchronizationObjectFromCpuCb = (rt_pfn_signal_sync_cpu_cb)fake_ok2;
   kt_fake.pfnWaitForSynchronizationObjectFromGpuCb = fake_wait_gpu;
   /* GPU 信号换二版回调（pfnSignalSynchronizationObjectFromGpuCb
    * 一版成员留空：本传输不再调用它） */
   kt_fake.pfnSignalSynchronizationObjectFromGpu2Cb = fake_signal_gpu;
   kt_fake.pfnCreatePagingQueueCb = fake_create_pq;
   kt_fake.pfnDestroyPagingQueueCb = (rt_pfn_destroy_paging_queue_cb)fake_ok2;
   kt_fake.pfnMapGpuVirtualAddressCb = fake_map;
   kt_fake.pfnFreeGpuVirtualAddressCb = (rt_pfn_free_gpuva_cb)fake_ok2;
   kt_fake.pfnMakeResidentCb = fake_make_resident;
   kt_fake.pfnCreateContextVirtualCb = fake_create_ctx;
   kt_fake.pfnSubmitCommandCb = fake_submit;
}

/* 补齐硬件队列五项。五项齐全时设备在建设备后仍是"未确定"，
 * 第一次建组按建上下文的结果探测；缺任一项时设备在建设备时定为未打开 */
static void
kt_fill_hwq(void)
{
   kt_fake.pfnCreateHwQueueCb = fake_create_hwq;
   kt_fake.pfnDestroyHwQueueCb = fake_destroy_hwq;
   kt_fake.pfnSubmitCommandToHwQueueCb = fake_submit_hwq;
   kt_fake.pfnSubmitWaitForSyncObjectsToHwQueueCb = fake_wait_hwq;
   kt_fake.pfnSubmitSignalSyncObjectsToHwQueueCb = fake_signal_hwq;
}

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 不带标记的提交的期望结构：尾部字段全 0
 * （MarkerLogType NONE、没有批量项、没有历史缓冲、pReserved 为 NULL），
 * pPrivateDriverData 的指针值由收到的结构原样取（它指向被测函数的栈）。 */
static void
check_plain_submit(const struct pan_wddm_queue_stream *stream,
                   const D3DDDICB_SUBMITCOMMAND *sc)
{
   D3DDDICB_SUBMITCOMMAND want;

   memset(&want, 0, sizeof(want));
   want.Commands = stream->stream_addr;
   want.CommandLength = stream->stream_size;
   want.BroadcastContextCount = 1;
   want.BroadcastContext[0] = (HANDLE)(uintptr_t)FAKE_RT_CONTEXT;
   want.pPrivateDriverData = sc->pPrivateDriverData;
   want.PrivateDriverDataSize = (UINT)sizeof(RKG_SUB_PRIV);
   CHECK(memcmp(&want, sc, sizeof(want)) == 0);
}

/* 次选呈现的假回调：替 D3D 前端的 PresentBltHwqSubmit 收下队列句柄与进度值，
 * 按用例回 0（系统接受）或拒绝码。拒绝码是运行时的 HRESULT 原值。 */
struct present_probe {
   int32_t ret;
   unsigned calls;
   uint64_t hwqueue;
   uint64_t progress;
};

static int32_t
probe_present(void *arg, uint64_t hhwqueue, uint64_t progress)
{
   struct present_probe *p = arg;

   p->calls++;
   p->hwqueue = hhwqueue;
   p->progress = progress;
   return p->ret;
}

/* 次选呈现回调不在进程级登记表锁内调用的探测：回调在另一线程里停住，主线程
 * 在它停住期间试取登记表锁、拆除设备的登记。回调最多等 5 s：主线程卡住时回调
 * 等到超时、记下 released 为假，用例报错而不停止响应。 */
static mtx_t hp_mtx;
static cnd_t hp_cnd;
static bool hp_entered;
static bool hp_release;
static bool hp_released;
static bool hp_returned;

static int32_t
probe_present_blocking(void *arg, uint64_t hhwqueue, uint64_t progress)
{
   struct timespec deadline;

   (void)arg;
   (void)hhwqueue;
   (void)progress;
   timespec_get(&deadline, TIME_UTC);
   deadline.tv_sec += 5;

   mtx_lock(&hp_mtx);
   hp_entered = true;
   cnd_broadcast(&hp_cnd);
   while (!hp_release) {
      if (cnd_timedwait(&hp_cnd, &hp_mtx, &deadline) == thrd_timedout)
         break;
   }
   hp_released = hp_release;
   hp_returned = true;
   mtx_unlock(&hp_mtx);
   /* 按系统拒绝返回（开发板实测的底层返回码），计数器保持原值 */
   return (int32_t)0xC0000002;
}

static int
hp_present_thread(void *p)
{
   *(bool *)p = pan_wddm_xport_d3dddi_group_hw_queue_present(
      (void *)(uintptr_t)FAKE_RT_CONTEXT, probe_present_blocking, NULL);
   return 0;
}

static void
hp_wait_entered(void)
{
   mtx_lock(&hp_mtx);
   while (!hp_entered)
      cnd_wait(&hp_cnd, &hp_mtx);
   mtx_unlock(&hp_mtx);
}

static void
hp_release_callback(void)
{
   mtx_lock(&hp_mtx);
   hp_release = true;
   cnd_broadcast(&hp_cnd);
   mtx_unlock(&hp_mtx);
}

struct hp_destroy_arg {
   void *xctx;
   bool callback_returned_first;
};

static int
hp_destroy_thread(void *p)
{
   struct hp_destroy_arg *a = p;

   pan_wddm_xport_d3dddi_dev_destroyed(a->xctx);
   mtx_lock(&hp_mtx);
   a->callback_returned_first = hp_returned;
   mtx_unlock(&hp_mtx);
   return 0;
}

struct probe_create_arg {
   struct pan_kmod_dev *dev;
   const struct pan_wddm_group_params *params;
   uint32_t group;
   int ret;
};

static int
probe_create_thread(void *p)
{
   struct probe_create_arg *a = p;

   a->ret = pan_wddm_kmod_group_create(a->dev, a->params, &a->group);
   return 0;
}

/* 预留用例的设备：回调传输，预留回调为 fake_reserve。h_adapter 互不相同的
 * 设备各用一份地址池（回调传输按运行时适配器句柄记账），用例之间不共用
 * "已退回 4 GiB 以下"的记录 */
static struct pan_kmod_dev *
reserve_case_dev(uintptr_t h_adapter, HRESULT hr_high, void **out_xctx)
{
   struct pan_kmod_dev *dev;

   fake_reset();
   fake.hr_reserve_high = hr_high;
   kt_fill();
   kt_fake.pfnReserveGpuVirtualAddressCb = fake_reserve;
   dev = pan_wddm_kmod_dev_create_from_rt((void *)h_adapter, FAKE_RT_DEVICE,
                                          &kt_fake, NULL, out_xctx, 0, NULL);
   CHECK(dev != NULL);
   return dev;
}

/* 按设备报的用户 VA 范围建一个显式 VA 的 VM（这样的 VM 才取 4 GiB 以上的整窗），
 * 堆下界留 32 MiB，与 PanVK 相同 */
static struct pan_kmod_vm *
reserve_case_vm(struct pan_kmod_dev *dev)
{
   const struct pan_kmod_va_range r = pan_kmod_dev_query_user_va_range(dev);

   return pan_kmod_vm_create(dev, 0, r.start + 0x2000000ull,
                             r.size - 0x2000000ull);
}

static void
test_reserve_codes(void)
{
   struct pan_kmod_dev *dev;
   struct pan_kmod_vm *vm;
   void *xctx = NULL;
   const char *log;

   /* 1. 运行时以 DXGI_ERROR_DEVICE_REMOVED（0x887A0005）拒绝第一窗：按设备移除
    *    处理。建 VM 失败，只试这一窗，不试下一窗也不进 4 GiB 以下的退路，没有
    *    not mapped 一行；之后本适配器仍报 4 GiB 以上的范围 */
   dev = reserve_case_dev(0x1111222233340001ull, (HRESULT)0x887A0005L, &xctx);
   if (dev) {
      CHECK(pan_kmod_dev_query_user_va_range(dev).start == 0x100000000ull);
      cap_begin();
      vm = reserve_case_vm(dev);
      log = cap_end();
      CHECK(vm == NULL);
      CHECK(fake.reserve_calls == 1);
      CHECK(fake.reserve_last_base == 0x100000000ull);
      CHECK(pan_wddm_kmod_dev_is_removed(dev));
      CHECK(count_of(log, "failed on a removed device (nt=0xC00002B6)") == 1);
      CHECK(count_of(log, "not mapped") == 0);
      CHECK(count_of(log, "falls back") == 0);
      CHECK(count_of(log, "not free") == 0);
      CHECK(pan_kmod_dev_query_user_va_range(dev).start == 0x100000000ull);
      if (vm)
         pan_kmod_vm_destroy(vm);
      pan_kmod_dev_destroy(dev);
   }
   pan_wddm_xport_d3dddi_ctx_free(xctx);

   /* 2. 第一窗回折算表里没有的码（E_NOTIMPL，0x80004001）：不当成区间不空闲，
    *    不试下一窗，直接进 4 GiB 以下的退路 [0x40000000, 0x100000000)；原因行的
    *    nt= 即原始 HRESULT；not mapped 写一行 */
   xctx = NULL;
   dev = reserve_case_dev(0x1111222233340002ull, E_NOTIMPL, &xctx);
   if (dev) {
      cap_begin();
      vm = reserve_case_vm(dev);
      log = cap_end();
      CHECK(vm != NULL);
      CHECK(fake.reserve_calls == 2);
      CHECK(fake.reserve_last_base == 0x40000000ull);
      CHECK(!pan_wddm_kmod_dev_is_removed(dev));
      CHECK(count_of(log, "HRESULT 0x80004001 not mapped") == 1);
      CHECK(count_of(log, "[0x100000000, 0x200000000) above 4 GiB failed "
                          "(nt=0x80004001") == 1);
      CHECK(count_of(log, "not free") == 0);
      CHECK(pan_kmod_dev_query_user_va_range(dev).start == 0x40000000ull);
      if (vm)
         pan_kmod_vm_destroy(vm);
      pan_kmod_dev_destroy(dev);
   }
   pan_wddm_xport_d3dddi_ctx_free(xctx);

   /* 3. 另一份地址池再遇到同一个码：同样只试一窗就进退路，not mapped 不再写
    *    （同一码只写第一次） */
   xctx = NULL;
   dev = reserve_case_dev(0x1111222233340003ull, E_NOTIMPL, &xctx);
   if (dev) {
      cap_begin();
      vm = reserve_case_vm(dev);
      log = cap_end();
      CHECK(vm != NULL);
      CHECK(fake.reserve_calls == 2);
      CHECK(count_of(log, "not mapped") == 0);
      CHECK(count_of(log, "above 4 GiB failed (nt=0x80004001") == 1);
      if (vm)
         pan_kmod_vm_destroy(vm);
      pan_kmod_dev_destroy(dev);
   }
   pan_wddm_xport_d3dddi_ctx_free(xctx);

   /* 4. 其余入口：表里没有的码报 STATUS_UNSUCCESSFUL，同一码连续两次只写一行，
    *    换一个码再写一行 */
   cap_begin();
   CHECK(rt_hr_to_nt((HRESULT)0x80070032L) == (NTSTATUS)0xC0000001L);
   CHECK(rt_hr_to_nt((HRESULT)0x80070032L) == (NTSTATUS)0xC0000001L);
   CHECK(rt_hr_to_nt((HRESULT)0x80004002L) == (NTSTATUS)0xC0000001L);
   log = cap_end();
   CHECK(count_of(log, "not mapped") == 2);
   CHECK(count_of(log, "HRESULT 0x80070032 not mapped, reported as "
                       "STATUS_UNSUCCESSFUL") == 1);
   CHECK(count_of(log, "HRESULT 0x80004002 not mapped") == 1);
}

/* 传输层安全网补充：19 个必备回调逐项缺失都拒绝建设备；上下文创建失败回滚
 * 与表满回滚、销毁计数；硬件队列创建失败回滚与销毁映射。 */
static void
test_xport_safety(void)
{
   /* A. 回调表完整性：NULL、19 个必备项逐项缺失都拒绝，且一个回调都不发 */
   {
      static const struct {
         size_t offset;
         const char *name;
      } req[] = {
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnAllocateCb), "pfnAllocateCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnDeallocate2Cb), "pfnDeallocate2Cb" },
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnLock2Cb), "pfnLock2Cb" },
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnUnlock2Cb), "pfnUnlock2Cb" },
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnEscapeCb), "pfnEscapeCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnDestroyContextCb),
           "pfnDestroyContextCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS,
                    pfnCreateSynchronizationObject2Cb),
           "pfnCreateSynchronizationObject2Cb" },
         { offsetof(D3DDDI_DEVICECALLBACKS,
                    pfnDestroySynchronizationObjectCb),
           "pfnDestroySynchronizationObjectCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS,
                    pfnWaitForSynchronizationObjectFromCpuCb),
           "pfnWaitForSynchronizationObjectFromCpuCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS,
                    pfnSignalSynchronizationObjectFromCpuCb),
           "pfnSignalSynchronizationObjectFromCpuCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS,
                    pfnWaitForSynchronizationObjectFromGpuCb),
           "pfnWaitForSynchronizationObjectFromGpuCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS,
                    pfnSignalSynchronizationObjectFromGpu2Cb),
           "pfnSignalSynchronizationObjectFromGpu2Cb" },
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnCreatePagingQueueCb),
           "pfnCreatePagingQueueCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnDestroyPagingQueueCb),
           "pfnDestroyPagingQueueCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnMapGpuVirtualAddressCb),
           "pfnMapGpuVirtualAddressCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnFreeGpuVirtualAddressCb),
           "pfnFreeGpuVirtualAddressCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnMakeResidentCb),
           "pfnMakeResidentCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnCreateContextVirtualCb),
           "pfnCreateContextVirtualCb" },
         { offsetof(D3DDDI_DEVICECALLBACKS, pfnSubmitCommandCb),
           "pfnSubmitCommandCb" },
      };

      /* NULL 回调表：建传输被拒，一个回调都不发，原因写在日志里。 */
      {
         struct pan_kmod_dev *d;
         void *x = (void *)1;
         const char *log;

         fake_reset();
         kt_fill();
         cap_begin();
         d = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              NULL, NULL, &x, 0, NULL);
         log = cap_end();
         CHECK(d == NULL && x == NULL);
         CHECK(fake.esc_calls == 0);
         CHECK(count_of(log, "a required runtime callback is NULL") == 1);
      }

      /* 完整回调表：能建出传输与设备，随后可正常释放。 */
      {
         struct pan_kmod_dev *d;
         void *x = NULL;

         fake_reset();
         kt_fill();
         d = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &x, 0, NULL);
         CHECK(d != NULL && x != NULL);
         if (d != NULL) {
            pan_kmod_dev_destroy(d);
            pan_wddm_xport_d3dddi_ctx_free(x);
         }
      }

      /* 19 个必备项逐项缺失：都拒绝建传输与设备，一个回调都不发。 */
      for (unsigned i = 0; i < ARRAY_SIZE(req); i++) {
         struct pan_kmod_dev *d;
         void *x = (void *)1;
         const char *log;

         fake_reset();
         kt_fill();
         *(void **)((char *)&kt_fake + req[i].offset) = NULL;
         cap_begin();
         d = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &x, 0, NULL);
         log = cap_end();
         CHECK(d == NULL && x == NULL);
         CHECK(fake.esc_calls == 0);
         CHECK(count_of(log, "a required runtime callback is NULL") == 1);
         (void)req[i].name;
      }
   }

   /* B. 上下文创建失败回滚、销毁失败仍注销、表满回滚与销毁计数 */
   {
      void *cx = pan_wddm_xport_d3dddi_ctx_create(FAKE_RT_ADAPTER,
                                                  FAKE_RT_DEVICE, &kt_fake,
                                                  NULL);
      D3DKMT_CREATECONTEXTVIRTUAL cc;
      uint64_t id = 0;

      CHECK(cx != NULL);
      if (cx == NULL)
         return;
      memset(&cc, 0, sizeof(cc));
      cc.NodeOrdinal = 0;
      cc.EngineAffinity = 1;

      fake_reset();
      fake.hr_ctx = E_OUTOFMEMORY;
      id = 0xdead;
      CHECK(pan_wddm_xport_d3dddi.create_context_virtual(cx, &cc, &id) ==
            (NTSTATUS)0xC0000017L);
      CHECK(id == 0 && fake.ctx_calls == 1 && fake.destroy_ctx_calls == 0);
      CHECK(!pan_wddm_xport_d3dddi_ctx_lookup(cx, 1));

      /* S_OK 却不填 hContext：按失败（0xC0000001），不占槽 */
      fake.hr_ctx = S_OK;
      fake.ctx_no_handle = true;
      id = 0xdead;
      CHECK(pan_wddm_xport_d3dddi.create_context_virtual(cx, &cc, &id) ==
            (NTSTATUS)0xC0000001L);
      CHECK(id == 0 && fake.destroy_ctx_calls == 0);
      CHECK(!pan_wddm_xport_d3dddi_ctx_lookup(cx, 1));
      fake.ctx_no_handle = false;

      /* 前面两次失败没有漏槽：第一次成功拿到组 id 1 */
      id = 0;
      CHECK(pan_wddm_xport_d3dddi.create_context_virtual(cx, &cc, &id) == 0);
      CHECK(id == 1 && fake.ctx_calls == 3);
      CHECK((uintptr_t)pan_wddm_xport_d3dddi_ctx_lookup(cx, 1) ==
            FAKE_RT_CONTEXT);

      /* 拆上下文回调失败：仍先注销、映射失败码、计数一次；再拆同一 id 被拒 */
      fake.hr_destroy_ctx = E_ACCESSDENIED;
      CHECK(pan_wddm_xport_d3dddi.destroy_context(cx, id) ==
            (NTSTATUS)0xC0000022L);
      CHECK(fake.destroy_ctx_calls == 1 &&
            (uintptr_t)fake.destroy_ctx_seen == FAKE_RT_CONTEXT);
      CHECK(!pan_wddm_xport_d3dddi_ctx_lookup(cx, 1));
      CHECK(pan_wddm_xport_d3dddi.destroy_context(cx, id) ==
            (NTSTATUS)0xC000000DL);
      CHECK(fake.destroy_ctx_calls == 1);
      fake.hr_destroy_ctx = S_OK;
      CHECK(pan_wddm_xport_d3dddi.destroy_context(cx, 0) ==
            (NTSTATUS)0xC000000DL);
      CHECK(fake.destroy_ctx_calls == 1);

      /* 组句柄表满：第 65 个上下文建完立即用运行时句柄拆掉，回资源不足 */
      fake_reset();
      for (uint32_t i = 0; i < PAN_WDDM_RT_MAX_CONTEXTS; i++) {
         id = 0;
         CHECK(pan_wddm_xport_d3dddi.create_context_virtual(cx, &cc, &id) == 0);
         CHECK(id == (uint64_t)i + 1);
      }
      id = 0xdead;
      CHECK(pan_wddm_xport_d3dddi.create_context_virtual(cx, &cc, &id) ==
            (NTSTATUS)0xC000009AL);
      CHECK(id == 0);
      CHECK(fake.ctx_calls == PAN_WDDM_RT_MAX_CONTEXTS + 1);
      CHECK(fake.destroy_ctx_calls == 1 &&
            (uintptr_t)fake.destroy_ctx_seen == FAKE_RT_CONTEXT);
      CHECK((uintptr_t)pan_wddm_xport_d3dddi_ctx_lookup(
               cx, PAN_WDDM_RT_MAX_CONTEXTS) == FAKE_RT_CONTEXT);

      pan_wddm_xport_d3dddi_ctx_free(cx);
   }

   /* C. 硬件队列创建失败回滚（失败码 / S_OK 无句柄 / 未知上下文 / 缺回调）、
    *    销毁回调的成功与失败映射及调用计数 */
   {
      void *cx = pan_wddm_xport_d3dddi_ctx_create(FAKE_RT_ADAPTER,
                                                  FAKE_RT_DEVICE, &kt_fake,
                                                  NULL);
      uint32_t cid;
      D3DKMT_CREATEHWQUEUE chq;
      uint64_t q;

      CHECK(cx != NULL);
      if (cx == NULL)
         return;
      fake_reset();
      kt_fill();
      kt_fill_hwq();
      cid = pan_wddm_xport_d3dddi_ctx_insert(
         cx, (void *)(uintptr_t)FAKE_RT_CONTEXT);
      CHECK(cid == 1);
      memset(&chq, 0, sizeof(chq));

      fake.hr_hwq_create = E_OUTOFMEMORY;
      q = 0xdead;
      CHECK(pan_wddm_xport_d3dddi.create_hw_queue(cx, &chq, cid, &q) ==
            (NTSTATUS)0xC0000017L);
      CHECK(q == 0 && fake.hwq_create_calls == 1);

      fake.hr_hwq_create = S_OK;
      fake.hwq_create_no_handle = true;
      q = 0xdead;
      CHECK(pan_wddm_xport_d3dddi.create_hw_queue(cx, &chq, cid, &q) ==
            (NTSTATUS)0xC0000001L);
      CHECK(q == 0 && fake.hwq_create_calls == 2);
      fake.hwq_create_no_handle = false;

      q = 0xdead;
      CHECK(pan_wddm_xport_d3dddi.create_hw_queue(cx, &chq, cid + 1, &q) ==
            (NTSTATUS)0xC000000DL);
      CHECK(q == 0 && fake.hwq_create_calls == 2);

      q = 0;
      CHECK(pan_wddm_xport_d3dddi.create_hw_queue(cx, &chq, cid, &q) == 0);
      CHECK(q == FAKE_HWQ64 && fake.hwq_create_calls == 3);
      CHECK(chq.hHwQueueProgressFence == HWQ_FENCE_HANDLE);

      fake.hr_hwq_destroy = E_ACCESSDENIED;
      CHECK(pan_wddm_xport_d3dddi.destroy_hw_queue(cx, q) ==
            (NTSTATUS)0xC0000022L);
      CHECK(fake.hwq_destroy_calls == 1 &&
            (uintptr_t)fake.hwq_destroyed == FAKE_HWQ64);
      fake.hr_hwq_destroy = S_OK;
      CHECK(pan_wddm_xport_d3dddi.destroy_hw_queue(cx, q) == 0);
      CHECK(fake.hwq_destroy_calls == 2 &&
            (uintptr_t)fake.hwq_destroyed == FAKE_HWQ64);

      kt_fake.pfnCreateHwQueueCb = NULL;
      q = 0xdead;
      CHECK(pan_wddm_xport_d3dddi.create_hw_queue(cx, &chq, cid, &q) ==
            (NTSTATUS)0xC0000002L);
      CHECK(q == 0 && fake.hwq_create_calls == 3);
      kt_fake.pfnDestroyHwQueueCb = NULL;
      CHECK(pan_wddm_xport_d3dddi.destroy_hw_queue(cx, 0x123u) ==
            (NTSTATUS)0xC0000002L);
      CHECK(fake.hwq_destroy_calls == 2);

      pan_wddm_xport_d3dddi_ctx_free(cx);
   }
}

/* 传输表尾四项（kind、caps、dev_destroyed、ctx_lookup）的取值。kmod 按这四项判
 * 驻留管理、共享栅栏、拆设备时摘登记与按组号查运行时上下文，不再比较表的地址；
 * 回调传输与 KMT 传输各核一遍（KMT 表取自 libpankmod_lib）。 */
static void
test_xport_table_fields(void)
{
   CHECK(pan_wddm_xport_d3dddi.kind == PAN_WDDM_KMOD_XPORT_D3DDDI);
   CHECK(pan_wddm_xport_d3dddi.caps ==
         (PAN_WDDM_XPORT_CAP_RESIDENCY | PAN_WDDM_XPORT_CAP_NO_SHARED_FENCE));
   CHECK(pan_wddm_xport_d3dddi.dev_destroyed ==
         pan_wddm_xport_d3dddi_dev_destroyed);
   CHECK(pan_wddm_xport_d3dddi.ctx_lookup == pan_wddm_xport_d3dddi_ctx_lookup);

   CHECK(pan_wddm_xport_kmt.kind == PAN_WDDM_KMOD_XPORT_KMT);
   CHECK(pan_wddm_xport_kmt.caps == 0);
   CHECK(pan_wddm_xport_kmt.dev_destroyed == NULL);
   CHECK(pan_wddm_xport_kmt.ctx_lookup == NULL);
}

/* 开不开驻留管理只看 caps 位，传输种类只看 kind 项（表里没填按 OTHER）。现有用例
 * 没有一处读 resid_enabled 或 pan_wddm_kmod_dev_xport_kind，这里补上：回调传输
 * 建的设备开驻留、报 D3DDDI；同一张表的拷贝只清 caps 时不开驻留、仍报 D3DDDI；
 * 再清 kind 时报 OTHER。拷贝建的设备与 rt_dev 共用同一个传输上下文，拷贝的
 * dev_destroyed 清成 NULL，拆它时不摘 rt_dev 在呈现登记表里的那一项。 */
static void
test_xport_table_dispatch(void)
{
   struct pan_kmod_dev *rt_dev, *cp_dev;
   struct pan_wddm_xport xp_copy;
   void *xctx = NULL;

   CHECK(pan_wddm_kmod_dev_xport_kind(NULL) == PAN_WDDM_KMOD_XPORT_NONE);

   fake_reset();
   kt_fill();
   rt_dev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                             &kt_fake, NULL, &xctx, 0, NULL);
   CHECK(rt_dev && xctx);
   if (!rt_dev)
      return;
   CHECK(to_wddm_dev(rt_dev)->resid_enabled);
   CHECK(pan_wddm_kmod_dev_xport_kind(rt_dev) == PAN_WDDM_KMOD_XPORT_D3DDDI);

   memcpy(&xp_copy, &pan_wddm_xport_d3dddi, sizeof(xp_copy));
   xp_copy.caps = 0;
   xp_copy.dev_destroyed = NULL;
   cp_dev = pan_wddm_kmod_dev_create_with_xport(&xp_copy, xctx, 0, 0, 0, 0,
                                                rt_dev->allocator);
   CHECK(cp_dev != NULL);
   if (cp_dev) {
      CHECK(!to_wddm_dev(cp_dev)->resid_enabled);
      CHECK(pan_wddm_kmod_dev_xport_kind(cp_dev) == PAN_WDDM_KMOD_XPORT_D3DDDI);
      /* kind 清 0：按 OTHER（离线传输与单测假表的口径） */
      xp_copy.kind = 0;
      CHECK(pan_wddm_kmod_dev_xport_kind(cp_dev) == PAN_WDDM_KMOD_XPORT_OTHER);
      pan_kmod_dev_destroy(cp_dev);
   }

   pan_kmod_dev_destroy(rt_dev);
   pan_wddm_xport_d3dddi_ctx_free(xctx);
}

int
main(void)
{
   struct pan_wddm_group_params params = {
      .group_priority = PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM,
      .queue_count = 1,
      .queues[0] = { .priority = 1, .ringbuf_size = 0x1000 },
   };
   struct pan_wddm_queue_stream stream = {
      .stream_addr = 0x40000000, .queue_index = 0, .stream_size = 24,
   };
   struct pan_kmod_dev *dev;
   struct pan_wddm_fence fence;
   void *xctx = NULL;
   uint32_t hctx = 0, state = 9, fatal = 9;
   static const struct {
      HRESULT hr; int expect;
   } folds[] = {
      { S_OK, 0 }, { E_PENDING, 0x103 }, { E_INVALIDARG, (int)0xC000000DL },
      { E_ACCESSDENIED, (int)0xC0000022L }, { MAKE_HRESULT(1, 0x876, 2160), (int)0xC00002B6L },
      /* 两种内存不足：显存不足时 pfnAllocateCb 回 0x8876017C
       *（D3DDDIERR_OUTOFVIDEOMEMORY），系统内存不足时回 E_OUTOFMEMORY */
      { (HRESULT)0x8876017CL, (int)0xC01E0100L }, { E_OUTOFMEMORY, (int)0xC0000017L },
      { E_FAIL, (int)0xC0000001L },
      /* DXGI 码族的设备移除（DXGI_ERROR_DEVICE_REMOVED）与 D3DDDI 码族的一样
       * 折成 STATUS_DEVICE_REMOVED；DXGI 的另外三个移除码（DEVICE_HUNG、
       * DEVICE_RESET、DRIVER_INTERNAL_ERROR）同样折成 STATUS_DEVICE_REMOVED */
      { (HRESULT)0x887A0005L, (int)0xC00002B6L },
      { (HRESULT)0x887A0006L, (int)0xC00002B6L },
      { (HRESULT)0x887A0007L, (int)0xC00002B6L },
      { (HRESULT)0x887A0020L, (int)0xC00002B6L },
   };

   /* 0. 传输表尾四项的取值 */
   test_xport_table_fields();

   /* 1. 折算表：S_OK / E_PENDING / 6 码 / 其余 */
   for (unsigned i = 0; i < ARRAY_SIZE(folds); i++)
      CHECK(rt_hr_to_nt(folds[i].hr) == (NTSTATUS)folds[i].expect);

   /* 2. 建 dev：DEV_QUERY × 4 与 VERSION × 1 共 5 次 Escape，每次首参 = hRTAdapter、
    *    D3DDDICB_ESCAPE.hDevice = hRTDevice；建拆 5 入口 NULL 不挡建立。VERSION 问
    *    内核有没有 RKGPU_CAP_BO_WB_MMAP（可缓存的 CPU 映射），假的回调回全 0 的
    *    信封参数区，按没有这项能力处理 */
   fake_reset();
   kt_fill();
   dev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                          &kt_fake, NULL, &xctx, 0, NULL);
   CHECK(dev && xctx);
   CHECK(fake.esc_calls == 5 && fake.esc_param_ok);
   CHECK(pan_wddm_kmod_dev_get_hdevice(dev) == 0);

   /* 3. 组：回调出 64 位 HANDLE → 对外 32 位 id（映射），非 0 且不等于截断值 */
   CHECK(pan_wddm_kmod_group_create(dev, &params, &hctx) == 0);
   CHECK(hctx != 0 && (uint64_t)hctx != FAKE_RT_CONTEXT);

   /* 4. 提交：BroadcastContextCount=1、[0] = 原始 64 位 HANDLE（不截断） */
   CHECK(pan_wddm_kmod_group_submit(dev, hctx, 1, &stream) == 0);
   CHECK(fake.submit_bc_count == 1 && (uintptr_t)fake.submit_bc0 == FAKE_RT_CONTEXT);

   /* 5. 组状态 Escape：hContext 反查回原始 64 位 HANDLE */
   CHECK(pan_wddm_kmod_group_get_state(dev, hctx, &state, &fatal) == 0);
   CHECK(state == 0 && (uintptr_t)fake.esc_hcontext == FAKE_RT_CONTEXT);

   /* 5a. 组状态查询失败的日志。驱动对 -ENOMEM 按"状态未知"不判丢、下一次检查
    *     重新查询，内存不足持续时每次检查都失败：_nt 入口对 -ENOMEM 不写日志、
    *     交回 NTSTATUS，由驱动首次写原因、此后计数。连续 6 次（通道回
    *     E_OUTOFMEMORY 3 次，信封回开发板实测的 STATUS_INSUFFICIENT_RESOURCES
    *     0xC000009A 3 次）不写一行；其余失败与不带 _nt 的入口仍各写一行。 */
   {
      uint32_t nt = 0, calls_before = fake.esc_calls;
      bool all_enomem = true, all_nt = true;
      const char *log;

      cap_begin();
      fake.hr = E_OUTOFMEMORY;
      for (unsigned i = 0; i < 3; i++) {
         all_enomem &= pan_wddm_kmod_group_get_state_nt(dev, hctx, &state,
                                                        &fatal, &nt) == -ENOMEM;
         all_nt &= nt == 0xC0000017u;
      }
      fake.hr = S_OK;
      fake.esc_inner_status = (int32_t)0xC000009Au;
      for (unsigned i = 0; i < 3; i++) {
         all_enomem &= pan_wddm_kmod_group_get_state_nt(dev, hctx, &state,
                                                        &fatal, &nt) == -ENOMEM;
         all_nt &= nt == 0xC000009Au;
      }
      log = cap_end();
      CHECK(all_enomem && all_nt);
      CHECK(fake.esc_calls == calls_before + 6);
      CHECK(count_of(log, "GROUP_GET_STATE") == 0);

      /* 不带 _nt 的入口：-ENOMEM 照旧写一行（带内层状态） */
      cap_begin();
      CHECK(pan_wddm_kmod_group_get_state(dev, hctx, &state, &fatal) == -ENOMEM);
      log = cap_end();
      CHECK(count_of(log, "Escape(GROUP_GET_STATE) inner status failed") == 1);
      CHECK(count_of(log, "nt=0xC000009A") == 1);

      /* _nt 入口的其余失败照旧写一行：拒绝访问（-EACCES）、参数无效（-1） */
      fake.esc_inner_status = 0;
      fake.hr = E_ACCESSDENIED;
      cap_begin();
      CHECK(pan_wddm_kmod_group_get_state_nt(dev, hctx, &state, &fatal, &nt) ==
            -EACCES);
      log = cap_end();
      CHECK(nt == 0xC0000022u);
      CHECK(count_of(log, "Escape(GROUP_GET_STATE) failed: access denied") == 1);

      fake.hr = S_OK;
      fake.esc_inner_status = (int32_t)0xC000000Du;
      cap_begin();
      CHECK(pan_wddm_kmod_group_get_state_nt(dev, hctx, &state, &fatal, &nt) == -1);
      log = cap_end();
      CHECK(nt == 0xC000000Du);
      CHECK(count_of(log, "inner status failed (nt=0xC000000D)") == 1);

      /* 恢复后查询成功，nt 清 0 */
      fake.esc_inner_status = 0;
      state = 9;
      CHECK(pan_wddm_kmod_group_get_state_nt(dev, hctx, &state, &fatal, &nt) == 0);
      CHECK(state == 0 && nt == 0);
   }

   /* 5b.：前端取 pfnPresentCb 的 hContext——组 id 反查回原始 64 位 HANDLE
    *     （不截断）；0 / 越界 / 空槽 / NULL dev / 非 wddm dev 都回 NULL */
   {
      struct pan_kmod_dev not_wddm = { .ops = NULL };

      CHECK((uintptr_t)pan_wddm_kmod_group_runtime_handle(dev, hctx) ==
            FAKE_RT_CONTEXT);
      CHECK(!pan_wddm_kmod_group_runtime_handle(dev, 0));
      CHECK(!pan_wddm_kmod_group_runtime_handle(dev, PAN_WDDM_RT_MAX_CONTEXTS + 1));
      CHECK(!pan_wddm_kmod_group_runtime_handle(dev, hctx + 1));   /* 空槽 */
      CHECK(!pan_wddm_kmod_group_runtime_handle(NULL, hctx));
      CHECK(!pan_wddm_kmod_group_runtime_handle(&not_wddm, hctx));
      CHECK(!pan_wddm_xport_d3dddi_ctx_lookup(NULL, hctx));
   }

   /* 5c. 失败日志写出原因：DEV_QUERY 写查询类型、nt 与信封 status，建设备失败
    *     时在汇总行之前；时间戳查询失败返回 0，失败持续时只写第一次；VM 状态
    *     查询的 Escape 失败与"不可用"各写出 nt、status 或 state；Unlock2 失败写
    *     出分配与 nt。信封 status 用开发板实测的 0xC000009A
    *     （STATUS_INSUFFICIENT_RESOURCES），通道失败用 E_ACCESSDENIED
    *     （折算为 0xC0000022）。 */
   {
      struct pan_kmod_dev *dev2;
      void *xctx2 = NULL;
      const char *log;
      bool all_zero = true;

      /* 建设备：第一类查询（GPU_INFO）就失败 */
      fake.hr = E_ACCESSDENIED;
      cap_begin();
      dev2 = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &xctx2, 0, NULL);
      log = cap_end();
      fake.hr = S_OK;
      CHECK(dev2 == NULL);
      CHECK(count_of(log, "Escape(PANTHOR_DEV_QUERY) type=0 (GPU_INFO) failed: "
                          "nt=0xC0000022, envelope status=0x00000000") == 1);
      CHECK(count_of(log, "PANTHOR_DEV_QUERY failed on the WDDM adapter") == 1);
      CHECK(strstr(log, "type=0 (GPU_INFO)") <
            strstr(log, "PANTHOR_DEV_QUERY failed on the WDDM adapter"));
      if (dev2)
         pan_kmod_dev_destroy(dev2);

      /* 时间戳：信封回 0xC000009A，连续 5 次只写一行，每次返回 0 */
      fake.esc_inner_status = (int32_t)0xC000009Au;
      cap_begin();
      for (unsigned i = 0; i < 5; i++)
         all_zero &= pan_kmod_query_timestamp(dev) == 0;
      log = cap_end();
      fake.esc_inner_status = 0;
      CHECK(all_zero);
      CHECK(count_of(log, "type=2 (TIMESTAMP_INFO) failed: nt=0x00000000, "
                          "envelope status=0xC000009A") == 1);
      CHECK(count_of(log, "PANTHOR_DEV_QUERY") == 1);

      /* VM 状态：通道失败、信封失败、内核驱动回不可用（state 1） */
      {
         struct pan_kmod_vm *vm = pan_kmod_vm_create(dev, 0, 0, 0);

         CHECK(vm != NULL);
         if (vm) {
            fake.hr = E_ACCESSDENIED;
            cap_begin();
            CHECK(pan_kmod_vm_query_state(vm) == PAN_KMOD_VM_FAULTY);
            log = cap_end();
            fake.hr = S_OK;
            CHECK(count_of(log, "Escape(VM_GET_STATE) failed") == 1);
            CHECK(count_of(log, "nt=0xC0000022, envelope status=0x00000000") == 1);

            /* 同一原因第二次只计数 */
            fake.esc_inner_status = (int32_t)0xC000009Au;
            cap_begin();
            CHECK(pan_kmod_vm_query_state(vm) == PAN_KMOD_VM_FAULTY);
            log = cap_end();
            fake.esc_inner_status = 0;
            CHECK(count_of(log, "VM_GET_STATE") == 0);

            fake.vm_state_set = true;
            fake.vm_state = RKGPU_PANTHOR_VM_STATE_UNUSABLE;
            cap_begin();
            CHECK(pan_kmod_vm_query_state(vm) == PAN_KMOD_VM_FAULTY);
            log = cap_end();
            CHECK(count_of(log, "not usable: state=1 (USABLE is 0)") == 1);

            fake.vm_state = RKGPU_PANTHOR_VM_STATE_USABLE;
            cap_begin();
            CHECK(pan_kmod_vm_query_state(vm) == PAN_KMOD_VM_USABLE);
            log = cap_end();
            CHECK(count_of(log, "VM_GET_STATE") == 0);
            fake.vm_state_set = false;
            pan_kmod_vm_destroy(vm);
         }
      }

      /* Unlock2 失败：释放映射过的 BO 时写出分配与 nt */
      {
         struct pan_kmod_bo *bo = pan_kmod_bo_alloc(dev, NULL, 4096, 0);

         CHECK(bo != NULL);
         if (bo) {
            CHECK(pan_kmod_bo_mmap(bo, 0, 4096, 0, 0, NULL) == (void *)&lock_mem);
            fake.hr_unlock = E_INVALIDARG;
            cap_begin();
            pan_kmod_bo_put(bo);
            log = cap_end();
            fake.hr_unlock = S_OK;
            CHECK(fake.unlock_calls == 1);
            CHECK(count_of(log, "D3DKMTUnlock2 failed on dropping the CPU "
                                "mapping") == 1);
            CHECK(count_of(log, "alloc=0x1234 size=4096, nt=0xC000000D") == 1);
         }
      }
   }

   /* 6. fence：Create2 的 Info（CPU VA）与 hSyncObject 拷回；GPU 信号带宽句柄。
    *    Flags 按对象记账的已排队最大值填：先排 3（排队里没有更大的值，Flags 0），
    *    再发 1（当前值 0 小于 1、不大于记账的 3 → AllowFenceRewind） */
   CHECK(pan_wddm_fence_create(dev, 0, &fence) == 0);
   CHECK(fence.handle == 0x777 && (uintptr_t)fence.cpu_va == FAKE_FENCE_CPUVA);
   CHECK(fence.gpu_va == 0);
   CHECK(pan_wddm_fence_signal_from_gpu(dev, hctx, &fence, 1) == 0);
   CHECK((uintptr_t)fake.signal_gpu_hctx == FAKE_RT_CONTEXT);
   CHECK(pan_wddm_fence_signal_from_gpu(dev, hctx, &fence, 3) == 0);
   CHECK(fake.sg.Flags.Value == 0x0);
   CHECK(pan_wddm_fence_signal_from_gpu(dev, hctx, &fence, 1) == 0);
   CHECK(fake.sg.Flags.Value == 0x4 && fake.sg.Flags.AllowFenceRewind == 1u);
   CHECK((uintptr_t)fake.signal_gpu_hctx == FAKE_RT_CONTEXT);
   CHECK(pan_wddm_fence_destroy(dev, &fence) == 0);

   /* 7. E_PENDING 端到端：Map/MakeResident 回 E_PENDING → STATUS_PENDING 被
    *    vm_bind 按"已受理"收下，分页 fence 等待由假回调放行 */
   {
      struct pan_kmod_bo *bo = pan_kmod_bo_alloc(dev, NULL, 4096, 0);
      struct pan_kmod_vm *vm = pan_kmod_vm_create(dev, 0, 0, 0);
      struct pan_kmod_vm_op op = {
         .type = PAN_KMOD_VM_OP_TYPE_MAP,
         .va = { .start = 0x40000000, .size = 4096 },
         .map = { .bo = bo, .bo_offset = 0 },
      };

      CHECK(bo && vm);
      fake.hr = E_PENDING;
      fake.paging_fence = 7;
      CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
      pan_kmod_bo_put(bo);
      pan_kmod_vm_destroy(vm);
      fake.hr = S_OK;
   }

   /* 8. 4 码折算经真实提交路径：DEVICEREMOVED → -ENODEV、ACCESSDENIED →
    *    -EACCES、INVALIDARG / E_PENDING → -1 */
   fake.hr_submit = E_INVALIDARG;
   CHECK(pan_wddm_kmod_group_submit(dev, hctx, 1, &stream) == -1);
   fake.hr_submit = MAKE_HRESULT(1, 0x876, 2160);
   CHECK(pan_wddm_kmod_group_submit(dev, hctx, 1, &stream) == -ENODEV);
   fake.hr_submit = E_ACCESSDENIED;
   CHECK(pan_wddm_kmod_group_submit(dev, hctx, 1, &stream) == -EACCES);
   fake.hr_submit = E_PENDING;
   CHECK(pan_wddm_kmod_group_submit(dev, hctx, 1, &stream) == -1);

   /* 8b. 让出：优先级 0～4 与越界 5。0 与 5 拒（0xC000000D），1～4 放行，
    *     新回调收到分配句柄、优先级与 AllowDecommit */
   {
      static const struct {
         D3DKMT_OFFER_PRIORITY prio;
         NTSTATUS expect;
      } prios[] = {
         { (D3DKMT_OFFER_PRIORITY)0, (NTSTATUS)0xC000000DL },
         { D3DKMT_OFFER_PRIORITY_LOW, 0 },
         { D3DKMT_OFFER_PRIORITY_NORMAL, 0 },
         { D3DKMT_OFFER_PRIORITY_HIGH, 0 },
         { D3DKMT_OFFER_PRIORITY_AUTO, 0 },
         { (D3DKMT_OFFER_PRIORITY)5, (NTSTATUS)0xC000000DL },
      };
      D3DKMT_HANDLE allocs[2] = { 0x1111, 0x2222 };

      kt_fake.pfnOfferAllocations2Cb = fake_offer2;
      kt_fake.pfnOfferAllocationsCb = fake_offer1;
      for (unsigned i = 0; i < ARRAY_SIZE(prios); i++) {
         D3DKMT_OFFERALLOCATIONS o;

         fake_reset();
         memset(&o, 0, sizeof(o));
         o.HandleList = allocs;
         o.NumAllocations = 2;
         o.Priority = prios[i].prio;
         o.Flags.AllowDecommit = 1;
         CHECK(pan_wddm_xport_d3dddi.offer_allocations(xctx, &o) ==
               prios[i].expect);
         if (prios[i].expect == 0) {
            CHECK(fake.offer_calls == 1 && fake.offer_new);
            CHECK(fake.offer_count == 2 && fake.offer_handle0 == 0x1111 &&
                  fake.offer_handle1 == 0x2222);
            CHECK(fake.offer_priority == (D3DDDI_OFFER_PRIORITY)prios[i].prio);
            CHECK(fake.offer_flags == 1);   /* AllowDecommit 传下去 */
         } else {
            CHECK(fake.offer_calls == 0);
         }
      }
   }

   /* 8c. 让出：新回调 NULL 退到旧回调；两个都 NULL 回 NOT_IMPLEMENTED；
    *     pResources 一律拒；开发板原值 0xC000000D（Lock2 映射在用时 VidMm 的
    *     回答，回调侧是 E_INVALIDARG）与 DEVICEREMOVED 原样回
 */
   {
      D3DKMT_HANDLE allocs[1] = { 0x3333 };
      D3DKMT_HANDLE rsrcs[1] = { 0x4444 };
      D3DKMT_OFFERALLOCATIONS o;

      memset(&o, 0, sizeof(o));
      o.HandleList = allocs;
      o.NumAllocations = 1;
      o.Priority = D3DKMT_OFFER_PRIORITY_LOW;

      fake_reset();
      kt_fake.pfnOfferAllocations2Cb = NULL;
      CHECK(pan_wddm_xport_d3dddi.offer_allocations(xctx, &o) == 0);
      CHECK(fake.offer_calls == 1 && !fake.offer_new);
      CHECK(fake.offer_handle0 == 0x3333);

      kt_fake.pfnOfferAllocationsCb = NULL;
      fake_reset();
      CHECK(pan_wddm_xport_d3dddi.offer_allocations(xctx, &o) ==
            (NTSTATUS)0xC0000002L);
      CHECK(fake.offer_calls == 0);

      kt_fake.pfnOfferAllocations2Cb = fake_offer2;
      kt_fake.pfnOfferAllocationsCb = fake_offer1;
      fake_reset();
      o.pResources = rsrcs;
      o.HandleList = NULL;
      CHECK(pan_wddm_xport_d3dddi.offer_allocations(xctx, &o) ==
            (NTSTATUS)0xC000000DL);
      CHECK(fake.offer_calls == 0);

      fake_reset();
      o.pResources = NULL;
      o.HandleList = allocs;
      /* 开发板原值：让出映射中的分配，VidMm 回 0xC000000D，回调侧对应 E_INVALIDARG
 */
      fake.hr_offer = E_INVALIDARG;
      CHECK(pan_wddm_xport_d3dddi.offer_allocations(xctx, &o) ==
            (NTSTATUS)0xC000000DL);
      fake.hr_offer = MAKE_HRESULT(1, 0x876, 2160);
      CHECK(pan_wddm_xport_d3dddi.offer_allocations(xctx, &o) ==
            (NTSTATUS)0xC00002B6L);
      CHECK(fake.offer_calls == 2);
   }

   /* 8d. 收回：结果 0～2 原样回；越界 3 当 DISCARDED；fence 0（开发板原值）
    *     与非 0 都回填；E_PENDING 折成开发板的 0x00000103，出参仍有效；失败时
    *     fence 清 0；DEVICEREMOVED / E_INVALIDARG 折算
 */
   {
      D3DKMT_HANDLE allocs[3] = { 0x10, 0x20, 0x30 };
      D3DDDI_RECLAIM_RESULT results[3];
      D3DKMT_RECLAIMALLOCATIONS2 r;

      kt_fake.pfnReclaimAllocations3Cb = fake_reclaim3;
      kt_fake.pfnReclaimAllocations2Cb = fake_reclaim2;
      kt_fake.pfnReclaimAllocationsCb = fake_reclaim1;

      /* 三态原样回；分页队列与句柄表传给新回调；fence 0 覆盖入参脏值 */
      fake_reset();
      fake.cb_results[0] = D3DDDI_RECLAIM_RESULT_OK;
      fake.cb_results[1] = D3DDDI_RECLAIM_RESULT_DISCARDED;
      fake.cb_results[2] = D3DDDI_RECLAIM_RESULT_NOT_COMMITTED;
      memset(&r, 0, sizeof(r));
      memset(results, 0xEE, sizeof(results));
      r.hPagingQueue = 0x77;
      r.NumAllocations = 3;
      r.HandleList = allocs;
      r.pResults = results;
      r.PagingFenceValue = 0xDEAD;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) == 0);
      CHECK(fake.reclaim_calls == 1 && fake.reclaim_new);
      CHECK(fake.reclaim_paging_queue == 0x77 && fake.reclaim_count == 3 &&
            fake.reclaim_handle0 == 0x10);
      CHECK(results[0] == D3DDDI_RECLAIM_RESULT_OK &&
            results[1] == D3DDDI_RECLAIM_RESULT_DISCARDED &&
            results[2] == D3DDDI_RECLAIM_RESULT_NOT_COMMITTED);
      CHECK(r.PagingFenceValue == 0);

      /* 非 0 的分页 fence 原样回 */
      fake.fence_out = 0x1234;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) == 0);
      CHECK(r.PagingFenceValue == 0x1234);

      /* 开发板原值：E_PENDING 折成 STATUS_PENDING(0x103)，三态结果与 fence 仍可读 */
      fake.hr_reclaim = E_PENDING;
      r.PagingFenceValue = 0xDEAD;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) ==
            (NTSTATUS)0x00000103L);
      CHECK(results[0] == D3DDDI_RECLAIM_RESULT_OK &&
            results[1] == D3DDDI_RECLAIM_RESULT_DISCARDED &&
            results[2] == D3DDDI_RECLAIM_RESULT_NOT_COMMITTED);
      CHECK(r.PagingFenceValue == 0x1234);
      fake.hr_reclaim = S_OK;

      /* 结果越界 3：按 DISCARDED（内容按无效处理），其余项不受影响 */
      fake.fence_out = 0;
      fake.cb_results[0] = (D3DDDI_RECLAIM_RESULT)3;
      fake.cb_results[1] = D3DDDI_RECLAIM_RESULT_OK;
      fake.cb_results[2] = D3DDDI_RECLAIM_RESULT_NOT_COMMITTED;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) == 0);
      CHECK(results[0] == D3DDDI_RECLAIM_RESULT_DISCARDED &&
            results[1] == D3DDDI_RECLAIM_RESULT_OK &&
            results[2] == D3DDDI_RECLAIM_RESULT_NOT_COMMITTED);

      /* 失败：fence 清 0；DEVICE_REMOVED 原样回、其它失败按折算 */
      fake.hr_reclaim = MAKE_HRESULT(1, 0x876, 2160);
      r.PagingFenceValue = 0x55;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) ==
            (NTSTATUS)0xC00002B6L);
      CHECK(r.PagingFenceValue == 0);
      fake.hr_reclaim = E_INVALIDARG;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) ==
            (NTSTATUS)0xC000000DL);
      fake.hr_reclaim = S_OK;
   }

   /* 8e. 收回的退路：Reclaim3 缺 → Reclaim2（二态 + fence）；再缺 →
    *     Reclaim1（无 fence，出参保持 0）；Reclaim2 的 E_PENDING 保留结果与 fence，
    *     Reclaim1 没有 fence，E_PENDING 按失败处理；三个都缺回 NOT_IMPLEMENTED；
    *     pResources 与空结果数组拒；NumAllocations 0 不调回调 */
   {
      D3DKMT_HANDLE allocs[2] = { 0x51, 0x52 };
      D3DDDI_RECLAIM_RESULT results[2];
      D3DKMT_HANDLE rsrcs[2] = { 0x61, 0x62 };
      D3DKMT_RECLAIMALLOCATIONS2 r;

      memset(&r, 0, sizeof(r));
      memset(results, 0, sizeof(results));
      r.NumAllocations = 2;
      r.HandleList = allocs;
      r.pResults = results;

      /* Reclaim2：BOOL 折成三态（TRUE → DISCARDED，FALSE → OK），fence 回填 */
      fake_reset();
      fake.cb_results[0] = D3DDDI_RECLAIM_RESULT_DISCARDED;
      fake.cb_results[1] = D3DDDI_RECLAIM_RESULT_OK;
      fake.fence_out = 0x99;
      kt_fake.pfnReclaimAllocations3Cb = NULL;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) == 0);
      CHECK(fake.reclaim_calls == 1 && !fake.reclaim_new);
      CHECK(results[0] == D3DDDI_RECLAIM_RESULT_DISCARDED &&
            results[1] == D3DDDI_RECLAIM_RESULT_OK);
      CHECK(r.PagingFenceValue == 0x99);

      /* Reclaim2 回 E_PENDING：BOOL 仍折成三态，fence 原样保留 */
      fake.hr_reclaim = E_PENDING;
      r.PagingFenceValue = 0xDEAD;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) ==
            (NTSTATUS)0x00000103L);
      CHECK(results[0] == D3DDDI_RECLAIM_RESULT_DISCARDED &&
            results[1] == D3DDDI_RECLAIM_RESULT_OK);
      CHECK(r.PagingFenceValue == 0x99);
      fake.hr_reclaim = S_OK;

      /* Reclaim1：没有分页队列与 fence，出参保持 0 */
      fake_reset();
      fake.cb_results[0] = D3DDDI_RECLAIM_RESULT_OK;
      fake.cb_results[1] = D3DDDI_RECLAIM_RESULT_DISCARDED;
      fake.fence_out = 0x99;
      kt_fake.pfnReclaimAllocations2Cb = NULL;
      r.PagingFenceValue = 0;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) == 0);
      CHECK(fake.reclaim_calls == 1 && !fake.reclaim_new);
      CHECK(results[0] == D3DDDI_RECLAIM_RESULT_OK &&
            results[1] == D3DDDI_RECLAIM_RESULT_DISCARDED);
      CHECK(r.PagingFenceValue == 0);

      /* Reclaim1 没有 fence：E_PENDING 不能按已受理处理 */
      fake.hr_reclaim = E_PENDING;
      r.PagingFenceValue = 0x99;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) ==
            (NTSTATUS)0xC0000001L);
      CHECK(r.PagingFenceValue == 0);
      fake.hr_reclaim = S_OK;

      /* 三个都缺 */
      kt_fake.pfnReclaimAllocationsCb = NULL;
      fake_reset();
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) ==
            (NTSTATUS)0xC0000002L);
      CHECK(fake.reclaim_calls == 0);

      /* 恢复新回调后：pResources 拒、结果数组 NULL 拒 */
      kt_fake.pfnReclaimAllocations3Cb = fake_reclaim3;
      fake_reset();
      r.pResources = rsrcs;
      r.HandleList = NULL;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) ==
            (NTSTATUS)0xC000000DL);
      CHECK(fake.reclaim_calls == 0);
      r.pResources = NULL;
      r.HandleList = allocs;
      r.pResults = NULL;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) ==
            (NTSTATUS)0xC000000DL);
      CHECK(fake.reclaim_calls == 0);

      /* 空批次：成功且不调回调 */
      fake_reset();
      r.pResults = results;
      r.NumAllocations = 0;
      CHECK(pan_wddm_xport_d3dddi.reclaim_allocations(xctx, &r) == 0);
      CHECK(fake.reclaim_calls == 0);
   }

   /* 9. 拆组：DestroyContext 收到原始 64 位 HANDLE；注销后旧 id 再提交被拒 */
   pan_wddm_kmod_group_destroy(dev, hctx);
   CHECK(fake.destroy_ctx_calls == 1 &&
         (uintptr_t)fake.destroy_ctx_seen == FAKE_RT_CONTEXT);
   fake.hr_submit = S_OK;
   CHECK(pan_wddm_kmod_group_submit(dev, hctx, 1, &stream) == -1);
   CHECK(!pan_wddm_kmod_group_runtime_handle(dev, hctx));   /* 注销后反查为空 */

   /* 10. 毁 dev：建拆 5 入口 NULL → wddm_dev_destroy 判空跳过，不崩；xctx 释放 */
   pan_kmod_dev_destroy(dev);
   pan_wddm_xport_d3dddi_ctx_free(xctx);
   pan_wddm_xport_d3dddi_ctx_free(NULL);

   /* 11. out_xctx 必填（ 验收）：表全但不取 xctx → 拒 */
   CHECK(!pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                           &kt_fake, NULL, NULL, 0, NULL));

   /* 12. 19 个必备回调缺一个（去 Escape）→ 拒绝建 dev，*out_xctx 置 NULL */
   kt_fake.pfnEscapeCb = NULL;
   xctx = (void *)1;
   CHECK(!pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                           &kt_fake, NULL, &xctx, 0, NULL));
   CHECK(xctx == NULL);

   /* ---- 13.：回调传输的能力探测与硬件队列五项 ----
    * 第一次建上下文回 0xC0000001（E_FAIL 折算），第二次带 0x10 成功：设备结论
    * 为打开，建一个队列，提交、GPU 等与信号都排在队列上，拆组先拆队列 */
   {
      struct pan_kmod_dev *hdev;
      void *x2 = NULL;
      uint32_t gh = 0;
      uint64_t q = 0;
      struct pan_wddm_fence f = {
         .handle = 0x777,
         .cpu_va = (volatile uint64_t *)&hwq_progress_mem,
      };
      uint64_t v = 5;

      fake_reset();
      kt_fill();
      kt_fill_hwq();
      hdev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &x2, 0, NULL);
      CHECK(hdev && x2);
      CHECK(pan_wddm_kmod_hw_sch_state(to_wddm_dev(hdev)) ==
            PAN_WDDM_HW_SCH_UNDETERMINED);

      fake.ctx_fail_first = 1;
      CHECK(pan_wddm_kmod_group_create(hdev, &params, &gh) == 0);
      CHECK(fake.ctx_calls == 2);
      CHECK(fake.ctx_seen[0].Flags.Value == 0 &&
            fake.ctx_seen[1].Flags.Value == 0x10);
      CHECK(pan_wddm_kmod_hw_sch_state(to_wddm_dev(hdev)) ==
            PAN_WDDM_HW_SCH_ENABLED);
      CHECK(fake.hwq_create_calls == 1);
      CHECK((uintptr_t)fake.hwq_context_seen == FAKE_RT_CONTEXT);
      CHECK(fake.cq.Flags.Value == 0);
      CHECK(fake.cq_priv_size == sizeof(RKG_HWQ_PRIV));
      CHECK(fake.cq_priv.Magic == RKG_HWQ_PRIV_MAGIC &&
            fake.cq_priv.Version == RKG_HWQ_PRIV_VERSION &&
            fake.cq_priv.Flags == 0 && fake.cq_priv.Priority == 1 &&
            fake.cq_priv.RingSize == 0x1000);

      /* 呈现取队列：只读时不动进度值 */
      CHECK(pan_wddm_xport_d3dddi_group_hw_queue(
               (void *)(uintptr_t)FAKE_RT_CONTEXT, &q));
      CHECK(q == FAKE_HWQ64);
      CHECK(!pan_wddm_xport_d3dddi_group_hw_queue(NULL, &q));
      CHECK(!pan_wddm_xport_d3dddi_group_hw_queue((void *)(uintptr_t)0x1234,
                                                  &q));

      /* 次选呈现被拒：开发板上次选回调的底层入口 DxgkSubmitPresentBltToHwQueue
       * 恒回 0xC0000002（STATUS_NOT_IMPLEMENTED，开发板实测）；运行时交给前端的
       * HRESULT 没有在开发板记录，按三种可能各输一遍：NTSTATUS 原值、E_FAIL，以及
       * HRESULT_FROM_NT 折法的 0xD0000002 [推断]。每一帧都取到 1、计数器保持 0：
       * 失败的呈现不让计数器每帧前移 */
      {
         static const int32_t refused[3] = {
            (int32_t)0xC0000002, (int32_t)0x80004005, (int32_t)0xD0000002,
         };
         struct pan_wddm_kmod_dev *hw = to_wddm_dev(hdev);
         struct pan_wddm_hwq_rec *hrec;

         for (unsigned r = 0; r < ARRAY_SIZE(refused); r++) {
            struct present_probe pp = { .ret = refused[r] };

            CHECK(pan_wddm_xport_d3dddi_group_hw_queue_present(
                     (void *)(uintptr_t)FAKE_RT_CONTEXT, probe_present, &pp));
            CHECK(pp.calls == 1);
            CHECK(pp.hwqueue == FAKE_HWQ64 && pp.progress == 1);
            hrec = pan_wddm_kmod_hwq_lookup(hw, gh);
            CHECK(hrec != NULL && hrec->queues[0].progress == 0);
         }

         /* 找不到组或没给回调：不调 present */
         {
            struct present_probe pp = { .ret = 0 };

            CHECK(!pan_wddm_xport_d3dddi_group_hw_queue_present(
                     NULL, probe_present, &pp));
            CHECK(!pan_wddm_xport_d3dddi_group_hw_queue_present(
                     (void *)(uintptr_t)0x1234, probe_present, &pp));
            CHECK(!pan_wddm_xport_d3dddi_group_hw_queue_present(
                     (void *)(uintptr_t)FAKE_RT_CONTEXT, NULL, &pp));
            CHECK(pp.calls == 0);
         }
      }

      /* 提交：每条流一次队列提交。三次被拒的呈现没有占号，进度值取到 1；
       * 私有数据只带一条子队列 */
      CHECK(pan_wddm_kmod_group_submit(hdev, gh, 1, &stream) == 0);
      CHECK(fake.hwq_submit_calls == 1 && fake.submit_calls == 0);
      CHECK((uintptr_t)fake.qs.hHwQueue == FAKE_HWQ64);
      CHECK(fake.qs.HwQueueProgressFenceId == 1);
      CHECK(fake.qs.Commands == stream.stream_addr &&
            fake.qs.CommandLength == stream.stream_size);
      CHECK(fake.qs.Flags.Value == 0 && fake.qs.NumPrimaries == 0 &&
            fake.qs.WrittenPrimaries == NULL);
      CHECK(fake.qs_priv_size == sizeof(RKG_SUB_PRIV));
      CHECK(fake.qs_priv.Magic == RKG_SUB_PRIV_MAGIC &&
            fake.qs_priv.Version == RKG_SUB_PRIV_VERSION &&
            fake.qs_priv.Flags == 0 && fake.qs_priv.QueueCount == 1 &&
            fake.qs_priv.Queues[0].LatestFlush == 0 &&
            fake.qs_priv.Queues[0].StreamAddr == stream.stream_addr &&
            fake.qs_priv.Queues[0].StreamSize == stream.stream_size);

      /* 次选呈现被接受：取到提交之后的下一号 2，计数器到 2；随后的提交取 3 */
      {
         struct present_probe pp = { .ret = 0 };
         struct pan_wddm_hwq_rec *hrec;

         CHECK(pan_wddm_xport_d3dddi_group_hw_queue_present(
                  (void *)(uintptr_t)FAKE_RT_CONTEXT, probe_present, &pp));
         CHECK(pp.calls == 1 && pp.hwqueue == FAKE_HWQ64 && pp.progress == 2);
         hrec = pan_wddm_kmod_hwq_lookup(to_wddm_dev(hdev), gh);
         CHECK(hrec != NULL && hrec->queues[0].progress == 2);

         CHECK(pan_wddm_kmod_group_submit(hdev, gh, 1, &stream) == 0);
         CHECK(fake.hwq_submit_calls == 2);
         CHECK(fake.qs.HwQueueProgressFenceId == 3);
      }

      /* GPU 等与信号排在队列上，对象与点值照旧 */
      CHECK(pan_wddm_fence_wait_from_gpu(hdev, gh, 1, &f, &v) == 0);
      CHECK(fake.hwq_wait_calls == 1 && fake.wait_gpu_calls == 0);
      CHECK((uintptr_t)fake.qw.hHwQueue == FAKE_HWQ64);
      CHECK(fake.qw.ObjectCount == 1 && fake.qw_obj[0] == 0x777 &&
            fake.qw_val[0] == 5);
      CHECK(pan_wddm_fence_signal_from_gpu(hdev, gh, &f, 3) == 0);
      CHECK(fake.hwq_signal_calls == 1 && fake.signal_gpu_hctx == NULL);
      CHECK(fake.qg.BroadcastHwQueueCount == 1 &&
            (uintptr_t)fake.qg_queue[0] == FAKE_HWQ64);
      /* 对象与点值数组本体在被调方已返回的帧里（fake 只存结构副本，数组指针
       * 已悬空，不能再解引用——与上面等待数组同款）；句柄与点值回调内已快照成
       * fake.qg_obj/fake.qg_val，这里只判快照 */
      CHECK(fake.qg_obj[0] == 0x777 && fake.qg_val[0] == 3);

      /* 次选呈现的回调在进程级登记表锁之外调用：回调停住期间登记表锁是空的
       * （同一设备的 hwq_lock 仍被占着，查本设备的队列要等，这是取号次序的
       * 要求）；拆除设备的登记要等回调返回之后才返回 */
      {
         thrd_t tp, td;
         bool present_ok = false;
         struct hp_destroy_arg da = { .xctx = x2 };
         struct pan_wddm_hwq_rec *hrec;
         uint64_t q2 = 0;

         mtx_init(&hp_mtx, mtx_plain);
         cnd_init(&hp_cnd);
         hp_entered = hp_release = hp_released = hp_returned = false;

         uint64_t progress0;

         hrec = pan_wddm_kmod_hwq_lookup(to_wddm_dev(hdev), gh);
         CHECK(hrec != NULL);
         progress0 = hrec ? hrec->queues[0].progress : 0;

         /* 第一次：回调停住时登记表锁可取。回调按拒绝返回，计数器保持原值 */
         CHECK(thrd_create(&tp, hp_present_thread, &present_ok) ==
               thrd_success);
         hp_wait_entered();
         {
            const bool free_lock = mtx_trylock(&rt_devs_lock) == thrd_success;

            CHECK(free_lock);
            if (free_lock)
               mtx_unlock(&rt_devs_lock);
         }
         hp_release_callback();
         thrd_join(tp, NULL);
         CHECK(present_ok);
         CHECK(hp_released);
         hrec = pan_wddm_kmod_hwq_lookup(to_wddm_dev(hdev), gh);
         CHECK(hrec != NULL && hrec->queues[0].progress == progress0);

         /* 第二次：回调停住时拆除设备的登记。拆除线程在回调返回之后才返回；
          * 摘掉之后呈现找不到这个设备 */
         hp_entered = hp_release = hp_released = hp_returned = false;
         CHECK(thrd_create(&tp, hp_present_thread, &present_ok) ==
               thrd_success);
         hp_wait_entered();
         CHECK(thrd_create(&td, hp_destroy_thread, &da) == thrd_success);
         thrd_sleep(&(struct timespec){ .tv_nsec = 50 * 1000 * 1000 }, NULL);
         hp_release_callback();
         thrd_join(tp, NULL);
         thrd_join(td, NULL);
         CHECK(hp_released);
         CHECK(da.callback_returned_first);
         CHECK(!pan_wddm_xport_d3dddi_group_hw_queue(
                  (void *)(uintptr_t)FAKE_RT_CONTEXT, &q2));

         cnd_destroy(&hp_cnd);
         mtx_destroy(&hp_mtx);
      }

      /* 拆组：先拆队列（64 位原值），再拆上下文 */
      pan_wddm_kmod_group_destroy(hdev, gh);
      CHECK(fake.hwq_destroy_calls == 1);
      CHECK((uintptr_t)fake.hwq_destroyed == FAKE_HWQ64);
      CHECK(fake.seq_n == 2 && fake.seq[0] == 1 && fake.seq[1] == 2);
      /* 拆组后呈现找不到队列 */
      CHECK(!pan_wddm_xport_d3dddi_group_hw_queue(
               (void *)(uintptr_t)FAKE_RT_CONTEXT, &q));

      /* 建队列失败（回调回 S_OK 但不给句柄）：上下文一并拆掉，建组失败；记录
       * 表没有残留（呈现仍查不到队列） */
      {
         unsigned ctx0 = fake.ctx_calls, dq0 = fake.hwq_create_calls;
         unsigned dc0 = fake.destroy_ctx_calls;

         fake.hwq_create_no_handle = true;
         CHECK(pan_wddm_kmod_group_create(hdev, &params, &gh) == -1);
         CHECK(fake.ctx_calls == ctx0 + 1);
         CHECK(fake.hwq_create_calls == dq0 + 1);
         CHECK(fake.destroy_ctx_calls == dc0 + 1);
         CHECK(!pan_wddm_xport_d3dddi_group_hw_queue(
                  (void *)(uintptr_t)FAKE_RT_CONTEXT, &q));
         fake.hwq_create_no_handle = false;
      }

      pan_kmod_dev_destroy(hdev);
      pan_wddm_xport_d3dddi_ctx_free(x2);
   }

   /* ---- 14. 探测的第一次成功 = 未打开：多一次调用也不产生。未打开时提交与
    * GPU 等的字段值与私有数据同改动前逐字节相同（验收要点 1）；GPU 信号按
    *  换二版结构。按填法重建后整块 memcmp；结构里的填充字节由
    * 未定改为 0（重建基准同样清零，运行时只读字段），指针字段取假回调记下的
    * 值对齐，指针目标另行比对 ---- */
   {
      struct pan_kmod_dev *hdev;
      void *x2 = NULL;
      uint32_t gh = 0;
      struct pan_wddm_fence f = {
         .handle = 0x777,
         .cpu_va = (volatile uint64_t *)&hwq_progress_mem,
      };
      uint64_t v = 5;
      D3DDDICB_CREATECONTEXTVIRTUAL want_cc;
      RKG_CTX_PRIV want_priv;
      D3DDDICB_SUBMITCOMMAND want_sc;
      RKG_SUB_PRIV want_sub;
      D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU want_wg;
      D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 want_sg;

      fake_reset();
      kt_fill();
      kt_fill_hwq();
      hdev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &x2, 0, NULL);
      CHECK(hdev && x2);
      CHECK(pan_wddm_kmod_group_create(hdev, &params, &gh) == 0 && gh);
      CHECK(fake.ctx_calls == 1);
      CHECK(pan_wddm_kmod_hw_sch_state(to_wddm_dev(hdev)) ==
            PAN_WDDM_HW_SCH_DISABLED);
      CHECK(fake.hwq_create_calls == 0);

      /* 建上下文：结构整块与改动前相同 */
      memset(&want_cc, 0, sizeof(want_cc));
      want_cc.NodeOrdinal = 0;
      want_cc.EngineAffinity = 1;
      want_cc.Flags.Value = 0;
      want_cc.pPrivateDriverData = fake.ctx_seen[0].pPrivateDriverData;
      want_cc.PrivateDriverDataSize = (UINT)sizeof(RKG_CTX_PRIV);
      CHECK(memcmp(&want_cc, &fake.ctx_seen[0], sizeof(want_cc)) == 0);
      memset(&want_priv, 0, sizeof(want_priv));
      want_priv.Magic = RKG_CTX_PRIV_MAGIC;
      want_priv.Version = (uint16_t)RKG_CTX_PRIV_VERSION;
      want_priv.GroupPriority = RKG_CTX_PRIO_MEDIUM;
      want_priv.QueueCount = 1;
      want_priv.Queues[0].Priority = 1;
      want_priv.Queues[0].RingSize = 0x1000;
      CHECK(fake.cc_priv_size == sizeof(RKG_CTX_PRIV));
      CHECK(memcmp(&want_priv, &fake.cc_priv, sizeof(want_priv)) == 0);

      /* 提交：一次 SubmitCommand，私有数据整块 */
      CHECK(pan_wddm_kmod_group_submit(hdev, gh, 1, &stream) == 0);
      CHECK(fake.submit_calls == 1 && fake.hwq_submit_calls == 0);
      memset(&want_sc, 0, sizeof(want_sc));
      want_sc.Commands = stream.stream_addr;
      want_sc.CommandLength = stream.stream_size;
      want_sc.BroadcastContextCount = 1;
      want_sc.BroadcastContext[0] = (HANDLE)(uintptr_t)FAKE_RT_CONTEXT;
      want_sc.pPrivateDriverData = fake.sc.pPrivateDriverData;
      want_sc.PrivateDriverDataSize = (UINT)sizeof(RKG_SUB_PRIV);
      CHECK(memcmp(&want_sc, &fake.sc, sizeof(want_sc)) == 0);
      memset(&want_sub, 0, sizeof(want_sub));
      want_sub.Magic = RKG_SUB_PRIV_MAGIC;
      want_sub.Version = (uint16_t)RKG_SUB_PRIV_VERSION;
      want_sub.QueueCount = 1;
      want_sub.Queues[0].QueueIndex = (uint8_t)stream.queue_index;
      want_sub.Queues[0].StreamAddr = stream.stream_addr;
      want_sub.Queues[0].StreamSize = stream.stream_size;
      CHECK(fake.sc_priv_size == sizeof(RKG_SUB_PRIV));
      CHECK(memcmp(&want_sub, &fake.sc_priv, sizeof(want_sub)) == 0);

      /* GPU 等：hContext = 运行时上下文 HANDLE，结构整块相同 */
      CHECK(pan_wddm_fence_wait_from_gpu(hdev, gh, 1, &f, &v) == 0);
      CHECK(fake.wait_gpu_calls == 1 && fake.hwq_wait_calls == 0);
      memset(&want_wg, 0, sizeof(want_wg));
      want_wg.hContext = (HANDLE)(uintptr_t)FAKE_RT_CONTEXT;
      want_wg.ObjectCount = 1;
      want_wg.ObjectHandleArray = fake.wg.ObjectHandleArray;
      want_wg.MonitoredFenceValueArray = fake.wg.MonitoredFenceValueArray;
      CHECK(memcmp(&want_wg, &fake.wg, sizeof(want_wg)) == 0);
      /* 对象与点值数组本体在被调方已返回的帧里（fake 只存结构副本，数组指针
       * 已悬空，不能再解引用——与下面广播数组同款， relink 后
       * 栈布局变化翻出来的同类隐患）；句柄与点值回调内已快照成
       * fake.wg_obj/fake.wg_val，这里只判快照 */
      CHECK(fake.wg_obj[0] == 0x777 && fake.wg_val[0] == 5);

      /* GPU 信号：二版结构，上下文经广播数组携带。Flags 为 0：f 是按句柄与映射
       * 临时拼出的快照，不记账；已排队值的记账挂在对象上，别的对象在同一 CPU
       * 映射上排过的值不算进来，系统不拒绝时不带标志 */
      CHECK(pan_wddm_fence_signal_from_gpu(hdev, gh, &f, 3) == 0);
      CHECK(fake.hwq_signal_calls == 0);
      CHECK((uintptr_t)fake.signal_gpu_hctx == FAKE_RT_CONTEXT);
      memset(&want_sg, 0, sizeof(want_sg));
      want_sg.ObjectCount = 1;
      want_sg.ObjectHandleArray = fake.sg.ObjectHandleArray;
      want_sg.Flags.Value = 0x0;
      want_sg.BroadcastContextCount = 1;
      want_sg.BroadcastContextArray = fake.sg.BroadcastContextArray;
      want_sg.MonitoredFenceValueArray = fake.sg.MonitoredFenceValueArray;
      CHECK(memcmp(&want_sg, &fake.sg, sizeof(want_sg)) == 0);
      /* 广播数组本体在被调方已返回的帧里（fake 只存结构副本，数组指针已悬空，
       * 不能再解引用—— relink 后栈布局变了才翻出来）；上下文
       * HANDLE 回调内已快照成 fake.signal_gpu_hctx（上面判过），这里只判
       * 传输恒填的广播个数 */
      CHECK(fake.sg.BroadcastContextCount == 1);

      /* 拆组只拆上下文；呈现没有队列可用 */
      pan_wddm_kmod_group_destroy(hdev, gh);
      CHECK(fake.hwq_destroy_calls == 0);
      CHECK(fake.seq_n == 1 && fake.seq[0] == 2);
      {
         uint64_t q = 0;

         CHECK(!pan_wddm_xport_d3dddi_group_hw_queue(
                  (void *)(uintptr_t)FAKE_RT_CONTEXT, &q));
      }

      pan_kmod_dev_destroy(hdev);
      pan_wddm_xport_d3dddi_ctx_free(x2);
   }

   /* ---- 15. 两次都失败：返回第一次的错误码，状态回到未确定；下一次建上下文
    * 重新探测（仍然先按 Flags=0） ---- */
   {
      struct pan_kmod_dev *hdev;
      void *x2 = NULL;
      uint32_t gh = 0;

      fake_reset();
      kt_fill();
      kt_fill_hwq();
      hdev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &x2, 0, NULL);
      CHECK(hdev && x2);

      fake.ctx_fail_first = 2;
      CHECK(pan_wddm_kmod_group_create(hdev, &params, &gh) == -1);
      CHECK(fake.ctx_calls == 2);
      CHECK(fake.ctx_seen[0].Flags.Value == 0 &&
            fake.ctx_seen[1].Flags.Value == 0x10);
      CHECK(pan_wddm_kmod_hw_sch_state(to_wddm_dev(hdev)) ==
            PAN_WDDM_HW_SCH_UNDETERMINED);
      CHECK(fake.hwq_create_calls == 0);

      fake.ctx_fail_first = 1;
      CHECK(pan_wddm_kmod_group_create(hdev, &params, &gh) == 0);
      CHECK(fake.ctx_calls == 4);
      CHECK(fake.ctx_seen[2].Flags.Value == 0 &&
            fake.ctx_seen[3].Flags.Value == 0x10);
      CHECK(pan_wddm_kmod_hw_sch_state(to_wddm_dev(hdev)) ==
            PAN_WDDM_HW_SCH_ENABLED);
      CHECK(fake.hwq_create_calls == 1);

      pan_wddm_kmod_group_destroy(hdev, gh);
      pan_kmod_dev_destroy(hdev);
      pan_wddm_xport_d3dddi_ctx_free(x2);
   }

   /* ---- 16. 并发首次建组：一个线程在 Flags=0 的探测调用里停住（状态为探测中），
    * 第二个线程进入建组必须等它写下结论，再按结论带 0x10 建上下文；不并发探测、
    * 也不用 Flags=0 建上下文 ---- */
   {
      struct pan_kmod_dev *hdev;
      void *x2 = NULL;
      struct probe_create_arg a = { 0 }, b = { 0 };
      thrd_t ta, tb;

      fake_reset();
      kt_fill();
      kt_fill_hwq();
      hdev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &x2, 0, NULL);
      CHECK(hdev && x2);
      fake.ctx_fail_first = 1;   /* 第一次 Flags=0 被拒，第二次带 0x10 成功 */
      fake.ctx_block = true;
      probe_entered = probe_release = false;
      mtx_init(&probe_mtx, mtx_plain);
      cnd_init(&probe_cnd);

      a.dev = hdev;
      a.params = &params;
      CHECK(thrd_create(&ta, probe_create_thread, &a) == thrd_success);
      mtx_lock(&probe_mtx);
      while (!probe_entered)
         cnd_wait(&probe_cnd, &probe_mtx);
      mtx_unlock(&probe_mtx);
      CHECK(pan_wddm_kmod_hw_sch_state(to_wddm_dev(hdev)) ==
            PAN_WDDM_HW_SCH_PROBING);
      CHECK(fake.ctx_calls == 1);

      b.dev = hdev;
      b.params = &params;
      CHECK(thrd_create(&tb, probe_create_thread, &b) == thrd_success);
      for (unsigned i = 0; i < 2000; i++)
         thrd_yield();
      /* 第二个线程没有进入回调：它在 hw_sch_lock 上等探测结论 */
      CHECK(fake.ctx_calls == 1);

      mtx_lock(&probe_mtx);
      probe_release = true;
      cnd_signal(&probe_cnd);
      mtx_unlock(&probe_mtx);
      CHECK(thrd_join(ta, NULL) == thrd_success);
      CHECK(thrd_join(tb, NULL) == thrd_success);

      CHECK(a.ret == 0 && a.group != 0);
      CHECK(b.ret == 0 && b.group != 0 && b.group != a.group);
      CHECK(fake.ctx_calls == 3);
      CHECK(fake.ctx_seen[0].Flags.Value == 0 &&
            fake.ctx_seen[1].Flags.Value == 0x10 &&
            fake.ctx_seen[2].Flags.Value == 0x10);
      CHECK(pan_wddm_kmod_hw_sch_state(to_wddm_dev(hdev)) ==
            PAN_WDDM_HW_SCH_ENABLED);
      CHECK(fake.hwq_create_calls == 2);

      cnd_destroy(&probe_cnd);
      mtx_destroy(&probe_mtx);
      pan_wddm_kmod_group_destroy(hdev, a.group);
      pan_wddm_kmod_group_destroy(hdev, b.group);
      pan_kmod_dev_destroy(hdev);
      pan_wddm_xport_d3dddi_ctx_free(x2);
   }

   /* ---- 17. 硬件队列回调缺一项：设备在建立时定为未打开，不探测、不建队列，
    * 建上下文与提交与改动前相同 ---- */
   {
      struct pan_kmod_dev *hdev;
      void *x2 = NULL;
      uint32_t gh = 0;

      fake_reset();
      kt_fill();
      kt_fill_hwq();
      kt_fake.pfnSubmitSignalSyncObjectsToHwQueueCb = NULL;
      hdev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &x2, 0, NULL);
      CHECK(hdev && x2);
      CHECK(pan_wddm_kmod_hw_sch_state(to_wddm_dev(hdev)) ==
            PAN_WDDM_HW_SCH_DISABLED);
      CHECK(pan_wddm_kmod_group_create(hdev, &params, &gh) == 0 && gh);
      CHECK(fake.ctx_calls == 1 && fake.ctx_seen[0].Flags.Value == 0);
      CHECK(fake.hwq_create_calls == 0);
      CHECK(pan_wddm_kmod_group_submit(hdev, gh, 1, &stream) == 0);
      CHECK(fake.submit_calls == 1 && fake.hwq_submit_calls == 0);

      pan_wddm_kmod_group_destroy(hdev, gh);
      pan_kmod_dev_destroy(hdev);
      pan_wddm_xport_d3dddi_ctx_free(x2);
   }

   /* ---- 18. 带标记的提交：kmod 核一遍后经回调传输填进
    *    D3DDDICB_SUBMITCOMMAND，假的 pfnSubmitCommandCb 记下整个结构 ---- */
   {
      struct pan_kmod_dev *hdev;
      struct pan_wddm_kmod_dev *hwdev;
      void *x2 = NULL;
      uint32_t gh = 0;
      static const uint32_t low0[3] = { 1, 2, 3 };
      static const uint32_t low1[1] = { 7 };
      /* 历史缓冲句柄：前一个是开发板实测的分配句柄（rk3588gpu-win/docs/d3d12/memory/heaps/
       * testing.md 的 0x40000740），后一个是设想值 */
      static const uint32_t history[2] = { 0x40000740u, 0x40000780u };
      struct pan_wddm_batched_marker batches[2] = {
         { .rt_command_list = (void *)(uintptr_t)0x1111, .apiseq_high = 1,
           .apiseq_low_count = 3, .apiseq_low = low0 },
         { .rt_command_list = (void *)(uintptr_t)0x2222, .apiseq_high = 1,
           .apiseq_low_count = 1, .apiseq_low = low1 },
      };
      struct pan_wddm_submit_markers markers;
      const char *log;

      fake_reset();
      kt_fill();              /* 不带硬件队列：走一次 SubmitCommand */
      hdev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &x2, 0, NULL);
      CHECK(hdev && x2);
      hwdev = to_wddm_dev(hdev);
      CHECK(pan_wddm_kmod_group_create(hdev, &params, &gh) == 0 && gh);
      CHECK(pan_wddm_kmod_hw_sch_state(hwdev) == PAN_WDDM_HW_SCH_DISABLED);

      /* 18.1 markers 为空：整个结构与改动前逐字节相同（尾部全 0）。原入口与
       * 带标记的入口都走同一份代码 */
      CHECK(pan_wddm_kmod_group_submit_markers(hdev, gh, 1, &stream, NULL) == 0);
      CHECK(fake.submit_calls == 1 && fake.hwq_submit_calls == 0);
      check_plain_submit(&stream, &fake.sc);
      CHECK(pan_wddm_kmod_group_submit(hdev, gh, 1, &stream) == 0);
      CHECK(fake.submit_calls == 2);
      check_plain_submit(&stream, &fake.sc);

      /* 18.2 批量两项：尾部六个字段与传入值相同，公共部分（Commands 到
       * WrittenPrimaries）与 18.1 相同，私有数据整块是 RKG_SUB_PRIV */
      memset(&markers, 0, sizeof(markers));
      markers.log_type = PAN_WDDM_MARKER_LOG_BATCHED;
      markers.render_cb_sequence = 1;
      markers.batch_count = 2;
      markers.batches = batches;
      markers.history_buffer_count = 2;
      markers.history_buffers = history;
      CHECK(pan_wddm_kmod_group_submit_markers(hdev, gh, 1, &stream,
                                               &markers) == 0);
      CHECK(fake.submit_calls == 3);
      CHECK(fake.sc.MarkerLogType == D3DDDIMLT_BATCHED);
      CHECK(fake.sc.RenderCBSequence == 1);
      CHECK(fake.sc.BatchedMarkerDataCount == 2);
      CHECK(fake.sc.pBatchedMarkerData ==
            (const D3DDDI_BATCHEDMARKERDATA *)batches);
      CHECK(fake.sc.NumHistoryBuffers == 2);
      CHECK(fake.sc.HistoryBufferArray == (D3DKMT_HANDLE *)(void *)history);
      CHECK(fake.sc.Reserved == 0 && fake.sc.pReserved == NULL);
      {
         D3DDDICB_SUBMITCOMMAND want;

         memset(&want, 0, sizeof(want));
         want.Commands = stream.stream_addr;
         want.CommandLength = stream.stream_size;
         want.BroadcastContextCount = 1;
         want.BroadcastContext[0] = (HANDLE)(uintptr_t)FAKE_RT_CONTEXT;
         want.pPrivateDriverData = fake.sc.pPrivateDriverData;
         want.PrivateDriverDataSize = (UINT)sizeof(RKG_SUB_PRIV);
         CHECK(memcmp(&want, &fake.sc,
                      offsetof(D3DDDICB_SUBMITCOMMAND, MarkerLogType)) == 0);
      }
      CHECK(fake.sc_priv_size == sizeof(RKG_SUB_PRIV) &&
            fake.sc_priv.Magic == RKG_SUB_PRIV_MAGIC &&
            fake.sc_priv.Version == RKG_SUB_PRIV_VERSION &&
            fake.sc_priv.QueueCount == 1);

      /* 18.3 log_type 取每个值一次：0（其余全 0）与 18.1 逐字节相同；1
       * （PROFILE）、2（FT_PROFILE）与越界的 4 丢弃标记、仍然提交。同一原因
       * 只写第一次原因行，之后只计数 */
      memset(&markers, 0, sizeof(markers));      /* log_type 0，其余全 0 */
      cap_begin();
      CHECK(pan_wddm_kmod_group_submit_markers(hdev, gh, 1, &stream,
                                               &markers) == 0);
      check_plain_submit(&stream, &fake.sc);
      for (uint32_t t = 1; t <= 4; t++) {
         if (t == 3)
            continue;                 /* BATCHED 由 18.2、18.4 覆盖 */
         markers.log_type = t;
         CHECK(pan_wddm_kmod_group_submit_markers(hdev, gh, 1, &stream,
                                                  &markers) == 0);
         check_plain_submit(&stream, &fake.sc);
      }
      log = cap_end();
      CHECK(count_of(log, "marker data dropped") == 1);
      CHECK(hwdev->marker_drop_calls[PAN_WDDM_MARKER_DROP_BAD_LOG_TYPE] == 3);

      /* 18.4 不合格的三种 BATCHED：各丢弃一次、仍然提交；同一原因第二次只
       * 计数、不再写行。三种是 batch_count 为 0、batches 为空、
       * history_buffer_count 与 batch_count 不等 */
      memset(&markers, 0, sizeof(markers));
      markers.log_type = PAN_WDDM_MARKER_LOG_BATCHED;
      markers.batches = batches;
      markers.history_buffers = history;
      cap_begin();
      markers.batch_count = 0;
      CHECK(pan_wddm_kmod_group_submit_markers(hdev, gh, 1, &stream,
                                               &markers) == 0);
      check_plain_submit(&stream, &fake.sc);
      markers.batch_count = 2;
      markers.history_buffer_count = 2;
      markers.batches = NULL;
      CHECK(pan_wddm_kmod_group_submit_markers(hdev, gh, 1, &stream,
                                               &markers) == 0);
      check_plain_submit(&stream, &fake.sc);
      markers.batches = batches;
      markers.history_buffer_count = 3;
      CHECK(pan_wddm_kmod_group_submit_markers(hdev, gh, 1, &stream,
                                               &markers) == 0);
      check_plain_submit(&stream, &fake.sc);
      CHECK(pan_wddm_kmod_group_submit_markers(hdev, gh, 1, &stream,
                                               &markers) == 0);
      check_plain_submit(&stream, &fake.sc);
      log = cap_end();
      CHECK(count_of(log, "marker data dropped") == 3);
      CHECK(hwdev->marker_drop_calls[PAN_WDDM_MARKER_DROP_BATCH_COUNT] == 1);
      CHECK(hwdev->marker_drop_calls[PAN_WDDM_MARKER_DROP_BATCHES_NULL] == 1);
      CHECK(hwdev->marker_drop_calls[PAN_WDDM_MARKER_DROP_HISTORY_COUNT] == 2);

      /* 18.5 低位数组为空、NONE 带载荷：各丢弃一次、仍然提交 */
      markers.batches = batches;
      markers.history_buffer_count = 2;
      cap_begin();
      batches[1].apiseq_low = NULL;
      CHECK(pan_wddm_kmod_group_submit_markers(hdev, gh, 1, &stream,
                                               &markers) == 0);
      check_plain_submit(&stream, &fake.sc);
      batches[1].apiseq_low = low1;
      markers.log_type = PAN_WDDM_MARKER_LOG_NONE;
      markers.render_cb_sequence = 1;
      CHECK(pan_wddm_kmod_group_submit_markers(hdev, gh, 1, &stream,
                                               &markers) == 0);
      check_plain_submit(&stream, &fake.sc);
      log = cap_end();
      CHECK(count_of(log, "marker data dropped") == 2);
      CHECK(hwdev->marker_drop_calls[PAN_WDDM_MARKER_DROP_LOW_ARRAY_NULL] == 1);
      CHECK(hwdev->marker_drop_calls[PAN_WDDM_MARKER_DROP_NONE_PAYLOAD] == 1);

      /* 18.6 WrittenPrimaries：带可显示分配的提交，
       * NumPrimaries 与句柄原样进 D3DDDICB_SUBMITCOMMAND，其余字段与 18.1 相同；
       * 带标记时同样搬。句柄取开发板实测的分配句柄形状（0x40005F00 是 ETW
       * Present 事件里 dwm 交帧的源分配 hSrcAllocHandle）与设想值。正好 16 项照交；
       * 17 项回 -EINVAL、不调回调、写一行原因；primaries 为空而个数非 0 按 0 项 */
      {
         static const uint32_t prim[2] = { 0x40005F00u, 0x40005F40u };
         uint32_t many[PAN_WDDM_MAX_WRITTEN_PRIMARIES + 1];
         D3DDDICB_SUBMITCOMMAND got;
         unsigned calls;

         CHECK(pan_wddm_kmod_group_submit_primaries(hdev, gh, 1, &stream, NULL,
                                                    prim, 2) == 0);
         got = fake.sc;
         CHECK(got.NumPrimaries == 2 && got.WrittenPrimaries[0] == prim[0] &&
               got.WrittenPrimaries[1] == prim[1] &&
               got.WrittenPrimaries[2] == 0);
         got.NumPrimaries = 0;
         got.WrittenPrimaries[0] = 0;
         got.WrittenPrimaries[1] = 0;
         check_plain_submit(&stream, &got);

         memset(&markers, 0, sizeof(markers));
         markers.log_type = PAN_WDDM_MARKER_LOG_BATCHED;
         markers.render_cb_sequence = 2;
         markers.batch_count = 2;
         markers.batches = batches;
         markers.history_buffer_count = 2;
         markers.history_buffers = history;
         CHECK(pan_wddm_kmod_group_submit_primaries(hdev, gh, 1, &stream,
                                                    &markers, prim, 1) == 0);
         CHECK(fake.sc.NumPrimaries == 1 &&
               fake.sc.WrittenPrimaries[0] == prim[0] &&
               fake.sc.WrittenPrimaries[1] == 0 &&
               fake.sc.MarkerLogType == D3DDDIMLT_BATCHED &&
               fake.sc.NumHistoryBuffers == 2);

         for (uint32_t k = 0; k < PAN_WDDM_MAX_WRITTEN_PRIMARIES + 1; k++)
            many[k] = 0x40006000u + 0x40u * k;
         CHECK(pan_wddm_kmod_group_submit_primaries(
                  hdev, gh, 1, &stream, NULL, many,
                  PAN_WDDM_MAX_WRITTEN_PRIMARIES) == 0);
         CHECK(fake.sc.NumPrimaries == PAN_WDDM_MAX_WRITTEN_PRIMARIES &&
               fake.sc.WrittenPrimaries[0] == many[0] &&
               fake.sc.WrittenPrimaries[15] == many[15]);
         calls = fake.submit_calls;
         cap_begin();
         CHECK(pan_wddm_kmod_group_submit_primaries(
                  hdev, gh, 1, &stream, NULL, many,
                  PAN_WDDM_MAX_WRITTEN_PRIMARIES + 1) == -EINVAL);
         log = cap_end();
         CHECK(fake.submit_calls == calls);
         CHECK(count_of(log, "more than the limit 16") == 1);
         CHECK(pan_wddm_kmod_group_submit_primaries(hdev, gh, 1, &stream, NULL,
                                                    NULL, 3) == 0);
         check_plain_submit(&stream, &fake.sc);
      }

      pan_wddm_kmod_group_destroy(hdev, gh);
      pan_kmod_dev_destroy(hdev);
      pan_wddm_xport_d3dddi_ctx_free(x2);
   }

   /* 18b. 硬件队列打开时带标记：仍然走队列提交、submit_command 不变、丢弃
    *     标记并记一次原因；不带标记的队列提交不记 */
   {
      struct pan_kmod_dev *qdev;
      void *qx = NULL;
      uint32_t qgh = 0;
      static const uint32_t low[1] = { 5 };
      static const uint32_t hist[1] = { 0x40000740u };
      struct pan_wddm_batched_marker one = {
         .rt_command_list = (void *)(uintptr_t)0x3333, .apiseq_high = 0,
         .apiseq_low_count = 1, .apiseq_low = low,
      };
      struct pan_wddm_submit_markers markers = {
         .log_type = PAN_WDDM_MARKER_LOG_BATCHED,
         .render_cb_sequence = 2,
         .batch_count = 1,
         .batches = &one,
         .history_buffer_count = 1,
         .history_buffers = hist,
      };
      unsigned hwq_before, submit_before;

      fake_reset();
      kt_fill();
      kt_fill_hwq();
      qdev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &qx, 0, NULL);
      CHECK(qdev && qx);
      /* 第一次建上下文（Flags=0）被拒、带 HwQueueSupported 重试成功：设备结论
       * 为打开（与第 13 组的探测同一开关） */
      fake.ctx_fail_first = 1;
      CHECK(pan_wddm_kmod_group_create(qdev, &params, &qgh) == 0 && qgh);
      CHECK(pan_wddm_kmod_hw_sch_state(to_wddm_dev(qdev)) ==
            PAN_WDDM_HW_SCH_ENABLED);

      hwq_before = fake.hwq_submit_calls;
      submit_before = fake.submit_calls;
      CHECK(pan_wddm_kmod_group_submit_markers(qdev, qgh, 1, &stream,
                                               &markers) == 0);
      CHECK(fake.hwq_submit_calls == hwq_before + 1);
      CHECK(fake.submit_calls == submit_before);
      CHECK(to_wddm_dev(qdev)->marker_drop_calls[
               PAN_WDDM_MARKER_DROP_HW_QUEUE] == 1);

      CHECK(pan_wddm_kmod_group_submit(qdev, qgh, 1, &stream) == 0);
      CHECK(to_wddm_dev(qdev)->marker_drop_calls[
               PAN_WDDM_MARKER_DROP_HW_QUEUE] == 1);

      pan_wddm_kmod_group_destroy(qdev, qgh);
      pan_kmod_dev_destroy(qdev);
      pan_wddm_xport_d3dddi_ctx_free(qx);
   }

   /* ---- 预留入口的返回码：设备移除与折算表里没有的码 ---- */
   test_reserve_codes();

   /* 回调表完整性、上下文/硬件队列失败回滚与销毁计数 */
   test_xport_safety();

   /* 驻留管理与传输种类按表尾的 caps、kind 判 */
   test_xport_table_dispatch();

   printf("pan_wddm_xport_d3dddi_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
