/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 分页 fence 不再 CPU 等的 PC 单测（meson test，仅 x64 host）。
 * 复用既有的假回调表写法（#include 传输 .c 拿誊写布局）；分页 fence 的
 * CPU VA 用真内存（fake_create_pq 交出 &paging_mem）。覆盖：
 *   1  vm_bind 的 MAP（Map + 首次 MakeResident）之后没有任何 CPU 等待回调
 *      （分页点只记账：wddm_vm_record_paging_fence 取 max）；
 *   2  pan_wddm_kmod_vm_paging_point 的对象与值（hQueueSync / fence_cpu / 最大
 *      分页点），GPU 等（pan_wddm_fence_wait_from_gpu）带上的对象与值都对，
 *      "值 0 跳过"让调用方的两元等待集（VM fence + 分页点）退化正确；
 *   3 分页点已完成 / TDR 饱和 / 失败批不记 → 查询回 false，不重复等；
 *   4  pan_wddm_fence_wait_from_cpu 超时点已过（含相对 0，bo_wait(…,0) 的缓存
 *      查找路径）：未到点回 -ETIMEDOUT、不进内核；已到点回成功。
 * 保留 CPU 等待的路径无对应用例：
 * 现有代码里没有 UMD VA 在提交前被 KMD / 固件访问（suspend buffer / tiler
 * heap 都是 KMD 侧分配），没有路径保留 CPU 等待。
 *  验收：PanVK bind 队列发 signal 前补了一处 CPU 等分页点（WBS 下 GPU 队列
 * 可能先于 bind 查点），在 panvk_vX_bind_queue.c，本单测（lib/kmod 层）管不到；
 * gallium csf_init_context 的 init 批补了 GPU 侧分页等待，同样只能上板验。
 *  此后加入第 13 组（BO 级让出与收回：丢映射、重复让出、收回结果、提交拒绝），
 *  加了第 14 组（BO 缓存的可驱逐钩子：阈值、丢弃、收回失败时释放 BO）。
 *  加了第 15 组（设备移除后 CPU 等待不挂死：分段等待与复查、
 * 内核调用回 STATUS_DEVICE_REMOVED 即标记、已移除就不进内核等）。
 * UMC-KMOD-HWQ 加了第 16 组（打开时的用例：另建一个带硬件队列五项的设备，
 * 分页点的 GPU 等与上下文时间线屏障的信号排在队列上）。
 * 第 19 组是 BO 映射锁：两个线程同时首次映射同一 BO 时只做一次 Lock2；19b 是同一
 * BO 上让出与映射并发，映射等让出整段做完，先收回再重新 Lock2。
 * 第 20 组是视频提交之前的分页同步：分页点没有确认完成（GPU 等待失败后 CPU 等待
 * 失败或超时）时 pan_wddm_kmod_video_submit 不调 SubmitCommand、回负值；就绪时正常
 * 提交；表记不下的点记为溢出点；无从确认完成的点按设备丢失回 -ENODEV；进程 VM
 * 拆除之前删掉它的分页栅栏的点；32 位视频映射的点在表满时同样记为溢出点、溢出槽
 * 也记不下时映射失败并按设备丢失处理，经未登记的同步对象映射时 CPU 等待有上限；
 * 建视频命令缓冲时它自身映射的分页点记进待等表、不当场等，分页队列表满时 CPU 等待
 * 有上限，超时、失败或没有同步对象时建命令缓冲失败并回滚已建的对象。
 * 记录栅栏不可读的情况经公开入口造不出来（记点时
 * 已拒绝），由
 * pan_wddm_kmod_video_test.c 按纯判定 pan_wddm_kmod_video_paging_status 核对。
 * 第 21 组是视频分页登记与设备的生命周期：两台设备的视频上下文同号时按上下文
 * 句柄取解码结果拒绝；设备不拆视频对象就销毁时它的登记随设备摘掉。其中 21b 核对
 * 编码与 IEP2 结果读回在内核按信封拒绝时由 *out_nt 带出信封里的码；21c 核对按设备
 * 取解码结果时 Escape 发往各自的运行时设备，没有设备时拒绝、不发 Escape。
 * 第 22 组是视频钉住的快路：对象已在驻留名单上但所在 VM 的分页点还没完成时，
 * 钉住同样交回该点。
 * 文档：UMC-KMOD-SYNC
 */

#include "pan_wddm_xport_d3dddi.c"

#include "pan_wddm_kmod_priv.h"   /* 打开时的用例：设备结构、硬件调度状态 */
#include "pan_wddm_kmod_video.h"  /* 第 20 组：视频命令缓冲、上下文与提交入口 */

#include <fcntl.h>
#include <io.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "c11/threads.h"
#include "util/os_time.h"
#include "util/u_atomic.h"

#define FAKE_RT_ADAPTER   ((HANDLE)(uintptr_t)0x1111222233330001ull)
#define FAKE_RT_DEVICE    ((HANDLE)(uintptr_t)0x1111222233330002ull)
/* 第 21 组的第二台设备：与第一台区分 Escape 发往哪台运行时设备 */
#define FAKE_RT_DEVICE2   ((HANDLE)(uintptr_t)0x1111222233330003ull)

#define FAKE_HQUEUE_SYNC  0x52u      /* fake_create_pq 给的分页 fence 句柄 */
#define FAKE_AUTO_VA      0x40000000ull

static struct {
   HRESULT hr;
   unsigned wait_cpu, wait_gpu, map_cnt, make_resident_cnt, create2, destroy_sync;
   UINT64 map_paging_fence;       /* 假 Map 回的 PagingFenceValue */
   UINT64 resident_paging_fence;  /* 假 MakeResident 回的 PagingFenceValue */
   bool map_fail;                 /* Map 回 VirtualAddress 0 造失败 */
   bool set_event;                /* 假 WaitFromCpu 放不放行 */
   UINT64 next_alloc;
   UINT wait_gpu_handles[8];
   UINT64 wait_gpu_values[8];
   unsigned wait_gpu_count;
   /* 屏障（signal_from_gpu → wait_from_cpu）的调用记录 */
   unsigned signal_gpu, seq, signal_seq, wait_cpu_seq;
   HANDLE signal_ctx;
   UINT signal_handle;
   UINT64 signal_value, wait_cpu_value;
   HRESULT signal_hr;
   bool signal_executes;          /* 假信号包当场执行（写 fence 内存） */
   /* BO 让出与收回的调用记录 */
   unsigned lock_cnt, unlock_cnt, submit_cnt;
   unsigned offer_cnt, offer_n, offer_refusals;
   D3DKMT_HANDLE offer_handle, reclaim_handle, reclaim_queue;
   UINT offer_priority, offer_allow_decommit;
   unsigned offer_unlock_cnt;     /* 让出时已做过的 Unlock2 次数（断言顺序） */
   unsigned offer_lock_cnt;       /* 让出时已做过的 Lock2 次数（第 19b 组） */
   bool offer_mapped;             /* 让出时分配还被映射（开发板回 0xC000000D 的形状） */
   unsigned reclaim_cnt;
   UINT64 reclaim_fence;          /* 假收回回的 PagingFenceValue */
   int reclaim_result;            /* 假收回回的结果（D3DDDI_RECLAIM_RESULT_*） */
   HRESULT reclaim_hr;
   /* 销毁分配的次数——收回失败时 BO 缓存释放 BO 的判据 */
   unsigned dealloc_cnt;
   /* UMC-KMOD-HWQ：未打开时提交、GPU 等、GPU 信号收到的完整结构（整块比对
    * 用；指针字段的值由假回调记下，测试按它对齐期望结构） */
   D3DDDICB_SUBMITCOMMAND sc;
   uint8_t sc_priv[sizeof(RKG_SUB_PRIV)];
   UINT sc_priv_size;
   D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wg;
   D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sg;
   /* Escape 次数（等待途中只有问设备的那一个）与 Escape、
    * 建分配单独回的 HRESULT（S_OK = 照 fake.hr） */
   unsigned escapes;
   HRESULT escape_hr, alloc_hr;
   /* 非 0：Escape 成功返回，但把信封的 status 写成这个值（内核按信封拒绝） */
   int32_t escape_status;
   HANDLE escape_dev;             /* 最后一次 Escape 的 D3DDDICB_ESCAPE.hDevice */
   UINT64 wait_cpu_store;        /* 非 0：假 WaitFromCpu 把它写进 fence 内存、不置事件 */
   /* 视频提交之前的分页同步（第 20 组）：GPU 等与 CPU 等回调单独回的 HRESULT
    * （S_OK = 成功），以及 Lock2 交出 64 KiB 的命令缓冲内存 */
   HRESULT wait_gpu_hr, wait_cpu_hr;
   bool lock_cmdbuf;
   /* 建视频命令缓冲的回滚核对：建与拆分页队列的次数；pq_sync_next 非 0 时建分页
    * 队列依次交出这个同步对象句柄（否则 FAKE_HQUEUE_SYNC），pq_no_sync 时交出 0 */
   unsigned create_pq, destroy_pq;
   UINT pq_sync_next;
   bool pq_no_sync;
   /* 32 位视频映射的项数（第 20s 组）：map_auto_next 非 0 时，BaseAddress 为 0
    * 的 Map 从它起按页数紧排地给地址（开发板上 VidMm 给的起点只按 4 KiB 对齐）；
    * 释放地址的次数与最后一次的起点、字节数 */
   UINT64 map_auto_next;
   unsigned free_cnt;
   UINT64 free_base, free_size;
} fake = { .hr = S_OK, .map_paging_fence = 0, .resident_paging_fence = 0,
           .set_event = true, .next_alloc = 0x1300, .signal_hr = S_OK,
           .reclaim_hr = S_OK };

static UINT64 paging_mem;         /* 真内存：分页 fence 的 CPU VA */
static UINT64 lock_mem;           /* 真内存：假 Lock2 交出的 CPU VA */
/* 真内存：视频命令缓冲的 Lock2 交出它（建命令缓冲时清零整块 64 KiB） */
static uint8_t cmdbuf_mem[65536];

static HRESULT APIENTRY CALLBACK fake_escape(HANDLE ha, const D3DDDICB_ESCAPE *e)
{
   (void)ha;                  /* DEV_QUERY ×4：buf 全 0 = st 0，即成功 */
   fake.escapes++;
   fake.escape_dev = e->hDevice;
   if (fake.escape_status != 0 && e->pPrivateDriverData != NULL &&
       e->PrivateDriverDataSize >= sizeof(rkgpu_esc_hdr))
      ((rkgpu_esc_hdr *)e->pPrivateDriverData)->status = fake.escape_status;
   return FAILED(fake.escape_hr) ? fake.escape_hr : fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_allocate(HANDLE hd, D3DDDICB_ALLOCATE *a)
{
   (void)hd;
   if (FAILED(fake.alloc_hr))
      return fake.alloc_hr;
   a->pAllocationInfo2[0].hAllocation = ++fake.next_alloc;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_create_pq(HANDLE hd,
                                                D3DDDICB_CREATEPAGINGQUEUE *pq)
{
   (void)hd;
   fake.create_pq++;
   pq->hPagingQueue = 0x51;
   pq->hSyncObject = fake.pq_no_sync ? 0u
                     : fake.pq_sync_next != 0u ? fake.pq_sync_next++
                                               : FAKE_HQUEUE_SYNC;
   pq->FenceValueCPUVirtualAddress = &paging_mem;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK
fake_destroy_pq(HANDLE hd, const D3DDDI_DESTROYPAGINGQUEUE *d)
{
   (void)hd; (void)d;
   fake.destroy_pq++;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
fake_create_sync2(HANDLE hd, D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *s)
{
   (void)hd;
   fake.create2++;
   s->hSyncObject = 0x777;
   s->Info.MonitoredFence.FenceValueCPUVirtualAddress = &paging_mem;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK
fake_destroy_sync(HANDLE hd, const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *d)
{
   (void)hd; (void)d;
   fake.destroy_sync++;
   return S_OK;
}

/* CPU 等回调：此后 vm_bind 不该再访问它（计数值就是判据） */
static HRESULT APIENTRY CALLBACK
fake_wait_cpu(HANDLE hd, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *w)
{
   (void)hd;
   fake.wait_cpu++;
   fake.wait_cpu_seq = ++fake.seq;
   fake.wait_cpu_value = w->ObjectCount ? w->FenceValueArray[0] : 0;
   if (FAILED(fake.wait_cpu_hr))
      return fake.wait_cpu_hr;
   if (fake.wait_cpu_store)
      paging_mem = fake.wait_cpu_store;
   if (fake.set_event && w->hAsyncEvent)
      SetEvent(w->hAsyncEvent);
   return S_OK;
}

/* GPU 信号回调（现为 二版结构，上下文经广播数组携带）——
 * 记录上下文 / 对象 / 值与先后；signal_executes 时把值写进 fence 内存（= VidSch
 * 当场处理了信号包，上下文上没有挡着的等待） */
static HRESULT APIENTRY CALLBACK
fake_signal_gpu(HANDLE hd, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *s)
{
   (void)hd;
   fake.signal_gpu++;
   fake.sg = *s;
   fake.signal_seq = ++fake.seq;
   fake.signal_ctx = s->BroadcastContextCount ? s->BroadcastContextArray[0] : NULL;
   fake.signal_handle = s->ObjectCount ? s->ObjectHandleArray[0] : 0;
   fake.signal_value = s->ObjectCount ? s->MonitoredFenceValueArray[0] : 0;
   if (SUCCEEDED(fake.signal_hr) && fake.signal_executes)
      paging_mem = fake.signal_value;
   return fake.signal_hr;
}

/* GPU 等回调：记录收到的对象与点值（对象与值都对） */
static HRESULT APIENTRY CALLBACK
fake_wait_gpu(HANDLE hd, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *w)
{
   (void)hd;
   fake.wait_gpu++;
   fake.wg = *w;
   fake.wait_gpu_count = w->ObjectCount;
   for (UINT i = 0; i < w->ObjectCount && i < 8; i++) {
      fake.wait_gpu_handles[i] = w->ObjectHandleArray[i];
      fake.wait_gpu_values[i] = w->MonitoredFenceValueArray[i];
   }
   return FAILED(fake.wait_gpu_hr) ? fake.wait_gpu_hr : S_OK;
}

static HRESULT APIENTRY CALLBACK fake_ok2(HANDLE hd, const void *p)
{
   (void)hd; (void)p;
   return S_OK;
}

/* 销毁分配（Deallocate2）。收回失败时调用方释放 BO，判据是它被调到 */
static HRESULT APIENTRY CALLBACK fake_deallocate2(HANDLE hd, const void *p)
{
   (void)hd; (void)p;
   fake.dealloc_cnt++;
   return S_OK;
}

/* 映射锁的用例（第 19 组）：race_hold_lock2 或 race_hold_unlock2 为真时，第一个
 * 进入 Lock2 或 Unlock2 的线程在回调里停住：先等 race_need 个映射线程报到
 * （报到之后它们马上调映射入口），再多等 50 ms，让它们走到映射锁前；最多等
 * 2 s。映射锁生效时报到的线程在锁上等，回调返回、持锁的一方做完整段之后才
 * 进得去；没有锁时它们在这 50 ms 里越过映射缓存的检查。计数在多个线程里同时
 * 增加，用原子操作。 */
static bool race_hold_lock2, race_hold_unlock2;
static unsigned race_lock2_in;      /* 竞争期间进入 Lock2 的次数 */
static unsigned race_unlock2_in;    /* 竞争期间进入 Unlock2 的次数 */
static unsigned race_in_hook;       /* 已在回调里停住的线程数 */
static unsigned race_started;       /* 已报到的映射线程数 */
static unsigned race_need;

static void
race_hold(void)
{
   const int64_t deadline = os_time_get_nano() + 2000000000ll;

   p_atomic_inc(&race_in_hook);
   while (p_atomic_read(&race_started) < race_need &&
          os_time_get_nano() < deadline)
      Sleep(1);
   Sleep(50);
}

/* Lock2 / Unlock2。映射的指针用真内存（收回后按"已丢映射"重锁一遍，
 * 计数即判据） */
static HRESULT APIENTRY CALLBACK fake_lock2(HANDLE hd, D3DDDICB_LOCK2 *l)
{
   (void)hd;
   p_atomic_inc(&fake.lock_cnt);
   if (race_hold_lock2 && p_atomic_inc_return(&race_lock2_in) == 1)
      race_hold();
   if (fake.lock_cmdbuf) {
      l->pData = cmdbuf_mem;
      return S_OK;
   }
   l->pData = &lock_mem;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
fake_unlock2(HANDLE hd, const D3DDDICB_UNLOCK2 *u)
{
   (void)hd;
   (void)u;
   p_atomic_inc(&fake.unlock_cnt);
   if (race_hold_unlock2 && p_atomic_inc_return(&race_unlock2_in) == 1)
      race_hold();
   return S_OK;
}

/* 映射线程：after_hook 为真时先等另一个线程在回调里停住，再报到、映射 */
struct map_race_arg {
   struct pan_kmod_bo *bo;
   bool after_hook;
   void *ptr;
};

static int
map_race_thread(void *p)
{
   struct map_race_arg *a = p;

   if (a->after_hook) {
      const int64_t deadline = os_time_get_nano() + 2000000000ll;

      while (p_atomic_read(&race_in_hook) < 1 && os_time_get_nano() < deadline)
         Sleep(1);
   }
   p_atomic_inc(&race_started);
   a->ptr = pan_kmod_bo_mmap(a->bo, 0, a->bo->size, 0, 0, NULL);
   return 0;
}

/* 让出线程（第 19b 组） */
struct offer_race_arg {
   struct pan_kmod_dev *dev;
   struct pan_kmod_bo *bo;
   bool ok;
};

static int
offer_race_thread(void *p)
{
   struct offer_race_arg *a = p;

   a->ok = pan_wddm_kmod_bo_offer(a->dev, a->bo, D3DKMT_OFFER_PRIORITY_LOW);
   return 0;
}

/* 让出（新版回调 D3DDDICB_OFFERALLOCATIONS2）。offer_mapped 时按开发板的
 * 行为回 E_INVALIDARG——折算后正是 0xC000000D
 */
static HRESULT APIENTRY CALLBACK
fake_offer2(HANDLE hd, const D3DDDICB_OFFERALLOCATIONS2 *o)
{
   (void)hd;
   fake.offer_cnt++;
   /* 顺序判据：让出调进来时 kmod 必须已经 Unlock2 过（丢映射在让出之前） */
   fake.offer_unlock_cnt = fake.unlock_cnt;
   fake.offer_lock_cnt = fake.lock_cnt;
   fake.offer_n = o->NumAllocations;
   fake.offer_handle = o->NumAllocations ? o->HandleList[0] : 0;
   fake.offer_priority = (UINT)o->Priority;
   fake.offer_allow_decommit = o->Flags.AllowDecommit;
   if (fake.offer_mapped) {
      fake.offer_refusals++;
      return E_INVALIDARG;
   }
   return S_OK;
}

/* 收回（新版回调 D3DDDICB_RECLAIMALLOCATIONS3，带分页队列与三态结果） */
static HRESULT APIENTRY CALLBACK
fake_reclaim3(HANDLE hd, D3DDDICB_RECLAIMALLOCATIONS3 *r)
{
   (void)hd;
   fake.reclaim_cnt++;
   fake.reclaim_queue = r->PagingQueue;
   fake.reclaim_handle = r->NumAllocations ? r->HandleList[0] : 0;
   /* E_PENDING 表示收回已受理，结果和 fence 与成功时一样有效 */
   if (FAILED(fake.reclaim_hr) && fake.reclaim_hr != E_PENDING)
      return fake.reclaim_hr;
   for (UINT i = 0; i < r->NumAllocations; i++)
      r->pResults[i] = (D3DDDI_RECLAIM_RESULT)fake.reclaim_result;
   r->PagingFenceValue = fake.reclaim_fence;
   return fake.reclaim_hr;
}

/* 提交数次数（拒绝时不该被调到）。UMC-KMOD-HWQ：另记完整结构与私有
 * 数据，供未打开时与改动前整块比对 */
static HRESULT APIENTRY CALLBACK
fake_submit(HANDLE hd, const D3DDDICB_SUBMITCOMMAND *s)
{
   (void)hd;
   fake.submit_cnt++;
   fake.sc = *s;
   fake.sc_priv_size = s->PrivateDriverDataSize;
   if (s->pPrivateDriverData != NULL &&
       s->PrivateDriverDataSize <= sizeof(fake.sc_priv))
      memcpy(fake.sc_priv, s->pPrivateDriverData, s->PrivateDriverDataSize);
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
fake_map_gpuva(HANDLE hd, D3DDDI_MAPGPUVIRTUALADDRESS *m)
{
   (void)hd;
   fake.map_cnt++;
   if (!fake.map_fail && m->BaseAddress == 0 && fake.map_auto_next != 0) {
      m->VirtualAddress = fake.map_auto_next;
      fake.map_auto_next += m->SizeInPages * 4096ull;
   } else {
      m->VirtualAddress = fake.map_fail ? 0 : (m->BaseAddress ? m->BaseAddress
                                                              : FAKE_AUTO_VA);
   }
   m->PagingFenceValue = fake.map_paging_fence;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK
fake_free_gpuva(HANDLE hd, const D3DDDICB_FREEGPUVIRTUALADDRESS *f)
{
   (void)hd;
   fake.free_cnt++;
   fake.free_base = f->BaseAddress;
   fake.free_size = f->Size;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
fake_make_resident(HANDLE hd, D3DDDI_MAKERESIDENT *mr)
{
   (void)hd;
   fake.make_resident_cnt++;
   mr->PagingFenceValue = fake.resident_paging_fence;
   return fake.hr;
}

/* 建组：回一个非空 hContext（回调传输把它登进映射表、发 32 位 id——
 * wait_from_gpu 按这个 id 查回句柄，所以测试必须经 group_create 拿组句柄） */
static HRESULT APIENTRY CALLBACK
fake_create_context_virtual(HANDLE hd, D3DDDICB_CREATECONTEXTVIRTUAL *cc)
{
   (void)hd;
   cc->hContext = (HANDLE)(uintptr_t)0xABCD0001ull;
   return fake.hr;
}

static D3DDDI_DEVICECALLBACKS kt_fake;

static void kt_fill(void)
{
   memset(&kt_fake, 0, sizeof(kt_fake));
   kt_fake.pfnAllocateCb = fake_allocate;
   kt_fake.pfnDeallocate2Cb = (rt_pfn_deallocate2_cb)fake_deallocate2;
   kt_fake.pfnLock2Cb = fake_lock2;
   kt_fake.pfnUnlock2Cb = fake_unlock2;
   kt_fake.pfnEscapeCb = fake_escape;
   kt_fake.pfnDestroyContextCb = (rt_pfn_destroy_context_cb)fake_ok2;
   kt_fake.pfnCreateSynchronizationObject2Cb = fake_create_sync2;
   kt_fake.pfnDestroySynchronizationObjectCb = fake_destroy_sync;
   kt_fake.pfnWaitForSynchronizationObjectFromCpuCb = fake_wait_cpu;
   kt_fake.pfnSignalSynchronizationObjectFromCpuCb = (rt_pfn_signal_sync_cpu_cb)fake_ok2;
   kt_fake.pfnWaitForSynchronizationObjectFromGpuCb = fake_wait_gpu;
   /* GPU 信号换二版回调（pfnSignalSynchronizationObjectFromGpu2Cb） */
   kt_fake.pfnSignalSynchronizationObjectFromGpu2Cb = fake_signal_gpu;
   kt_fake.pfnCreatePagingQueueCb = fake_create_pq;
   kt_fake.pfnDestroyPagingQueueCb = fake_destroy_pq;
   kt_fake.pfnMapGpuVirtualAddressCb = fake_map_gpuva;
   kt_fake.pfnFreeGpuVirtualAddressCb = (rt_pfn_free_gpuva_cb)fake_free_gpuva;
   kt_fake.pfnMakeResidentCb = fake_make_resident;
   kt_fake.pfnCreateContextVirtualCb = fake_create_context_virtual;
   kt_fake.pfnSubmitCommandCb = fake_submit;
   /* 让出与收回只挂新版回调（传输层优先用它；旧回调的退路归
    * 的单测） */
   kt_fake.pfnOfferAllocations2Cb = fake_offer2;
   kt_fake.pfnReclaimAllocations3Cb = fake_reclaim3;
}

/*
 * UMC-KMOD-HWQ：打开时的用例。回调传输的硬件队列五项是 NULL（回调侧未接），
 * 这里复制一张带五项假入口的传输表，用同一个传输上下文另建一个设备；状态直接
 * 置为打开（D3D 路径的能力探测只接了一半，测试直接写状态）。
 *
 * 值取开发板实测：进度栅栏句柄 1073742528、CPU 地址 FFFF9102F2510040、GPU 地址
 * 800000000040，进度值从 1 起，队列提交的 dma 是 0x10000+24。队列句柄本身没有
 * 在开发板打印，用设想值 0x51；回调侧的队列句柄是指针宽 HANDLE，假入口另交一个
 * 带高 32 位的值，证明 64 位保存与传递不截断。
 */
#define FAKE_HWQUEUE      0x51u
#define FAKE_HWQUEUE64    0xFFFF910200000051ull
#define HWQ_FENCE_HANDLE  1073742528u
#define HWQ_FENCE_GPU     0x800000000040ull

static uint64_t hwq_progress_mem;   /* 真内存：进度值的 CPU 只读映射 */

static struct {
   unsigned create_q, destroy_q, submit_q, wait_q, signal_q;
   uint64_t hwcontext;
   uint64_t destroyed_q;
   uint64_t wait_hhwqueue;
   uint64_t signal_hhwqueue;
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

/* 只在打开时被调用：未打开的提交走 pfnSubmitCommandCb（fake_submit） */
static NTSTATUS
fake_submit_hwq(void *ctx, D3DKMT_SUBMITCOMMANDTOHWQUEUE *args,
                uint64_t hhwqueue)
{
   (void)ctx;

   hwq.submit_q++;
   args->hHwQueue = (D3DKMT_HANDLE)hhwqueue;
   return 0;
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
   return S_OK;
}

static NTSTATUS
fake_signal_hwq(void *ctx, D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE *args,
                uint64_t hhwqueue)
{
   (void)ctx;

   hwq.signal_q++;
   hwq.signal_hhwqueue = hhwqueue;
   if (args->BroadcastHwQueueArray != NULL && args->BroadcastHwQueueCount > 0)
      ((D3DKMT_HANDLE *)(uintptr_t)args->BroadcastHwQueueArray)[0] =
         (D3DKMT_HANDLE)hhwqueue;
   hwq.sq = *args;
   hwq.sq_queue = args->BroadcastHwQueueCount > 0 ?
      ((D3DKMT_HANDLE *)(uintptr_t)args->BroadcastHwQueueArray)[0] : 0;
   hwq.sq_object = args->ObjectCount > 0 ? args->ObjectHandleArray[0] : 0;
   hwq.sq_value = args->ObjectCount > 0 ? args->FenceValueArray[0] : 0;
   return S_OK;
}

/*
 * 收回大块 BO 之后设备进入错误态的用例用的假入口。结构是 KMT 侧的定义，返回值
 * 直接是 NTSTATUS：回调传输的 HRESULT 折算表里没有 0xC01E0200，所以这四项
 * 不经回调，其余入口沿用回调传输。取值是开发板实测：图像 BO 1073741824 字节，
 * 分配句柄 0x80001dc0、0x80001e00（从缓存取出并收回的两块）与 0x40000bc0（被
 * 读回的资源），收回的分页栅栏值 0x1E0F。
 */
#define LOST_IMAGE_BYTES 1073741824ull

static const D3DKMT_HANDLE lost_handles[] = {
   0x80001dc0u, 0x80001e00u, 0x40000bc0u, 0x80003880u,
};

static struct {
   unsigned creates, reclaims, submits;
   D3DKMT_HANDLE reclaim_handle;
   NTSTATUS submit_nt;      /* 假提交的返回值 */
   NTSTATUS resident_nt;    /* 假驻留的返回值 */
} lost;

static struct pan_wddm_xport xp_lost;
static UINT64 lost_ctx_mem;       /* 真内存：上下文栅栏的 CPU VA */

static NTSTATUS
lost_create_allocation2(void *ctx, D3DKMT_CREATEALLOCATION *args)
{
   (void)ctx;
   if (lost.creates >= ARRAY_SIZE(lost_handles))
      return (NTSTATUS)0xC0000017L;
   args->pAllocationInfo2[0].hAllocation = lost_handles[lost.creates++];
   return 0;
}

/* 收回：STATUS_PENDING，逐分配结果 DISCARDED，分页栅栏值 0x1E0F */
static NTSTATUS
lost_reclaim(void *ctx, D3DKMT_RECLAIMALLOCATIONS2 *args)
{
   (void)ctx;
   lost.reclaims++;
   lost.reclaim_handle = args->NumAllocations ? args->HandleList[0] : 0;
   for (UINT i = 0; i < args->NumAllocations; i++)
      args->pResults[i] = D3DDDI_RECLAIM_RESULT_DISCARDED;
   args->PagingFenceValue = 0x1E0F;
   return (NTSTATUS)0x00000103L;
}

static NTSTATUS
lost_make_resident(void *ctx, D3DDDI_MAKERESIDENT *args)
{
   (void)ctx;
   args->PagingFenceValue = 0;
   /* 预算不足时系统在这里给出要让出的字节数；取被拒的那一块的大小 */
   args->NumBytesToTrim = lost.resident_nt ? LOST_IMAGE_BYTES : 0;
   return lost.resident_nt;
}

static NTSTATUS
lost_submit(void *ctx, D3DKMT_SUBMITCOMMAND *args, uint64_t hcontext)
{
   (void)ctx;
   (void)args;
   (void)hcontext;
   lost.submits++;
   return lost.submit_nt;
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

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

static struct pan_kmod_vm_op
map_op(struct pan_kmod_bo *bo, uint64_t va, uint64_t size)
{
   return (struct pan_kmod_vm_op){
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va = {.start = va, .size = size},
      .map = {.bo = bo, .bo_offset = 0},
   };
}

/* ---- 第 20s 组的辅助 ---- */

/* 驻留管理里分配句柄 key 的钉住计数；不在管理里时回 UINT32_MAX。 */
static uint32_t
resid_pins_of(struct pan_wddm_kmod_dev *wdev, uint64_t key)
{
   uint32_t pins = UINT32_MAX;

   simple_mtx_lock(&wdev->resid.lock);
   for (struct pan_wddm_resid_entry *e = wdev->resid.oldest; e != NULL;
        e = e->newer) {
      if (e->key == key) {
         pins = e->pins;
         break;
      }
   }
   simple_mtx_unlock(&wdev->resid.lock);
   return pins;
}

/* 视频映射登记表的扩容函数：数调用次数，第 grow_fail_at 次回 NULL（模拟内存
 * 不足），其余照 realloc。 */
static unsigned grow_calls, grow_fail_at;

static void *
grow_count_fail(void *ptr, size_t bytes)
{
   if (++grow_calls == grow_fail_at)
      return NULL;
   return realloc(ptr, bytes);
}

/* 数一行日志写了几次：驱动的日志写到标准错误，把它的文件描述符暂时指到临时
 * 文件，结束时指回去，数出含 needle 的行数，并把这一段日志原样补写到标准错误。
 * 打不开临时文件时 begin 回 false，调用方记一次失败。 */
static int stderr_saved_fd = -1;
static char stderr_capture_path[600];

static bool
stderr_capture_begin(void)
{
   const char *tmp = getenv("TEMP");
   int fd;

   snprintf(stderr_capture_path, sizeof(stderr_capture_path),
            "%s\\pan_wddm_kmod_paging_test_%d.log", tmp ? tmp : ".",
            (int)_getpid());
   fflush(stderr);
   fd = _open(stderr_capture_path, _O_CREAT | _O_TRUNC | _O_WRONLY,
              _S_IREAD | _S_IWRITE);
   if (fd < 0)
      return false;
   stderr_saved_fd = _dup(_fileno(stderr));
   _dup2(fd, _fileno(stderr));
   _close(fd);
   return true;
}

static unsigned
stderr_capture_end(const char *needle)
{
   char line[1024];
   unsigned hits = 0;
   FILE *f;

   fflush(stderr);
   _dup2(stderr_saved_fd, _fileno(stderr));
   _close(stderr_saved_fd);
   stderr_saved_fd = -1;

   f = fopen(stderr_capture_path, "r");
   if (!f)
      return 0;
   while (fgets(line, sizeof(line), f)) {
      if (strstr(line, needle))
         hits++;
      fputs(line, stderr);
   }
   fclose(f);
   remove(stderr_capture_path);
   return hits;
}

int
main(void)
{
   struct pan_kmod_dev *dev;
   struct pan_kmod_vm *vm;
   struct pan_kmod_bo *bo;
   struct pan_wddm_fence pf;
   uint64_t pt;
   void *xctx = NULL;
   uint32_t group_h = 0;
   int ret;

   kt_fill();
   dev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                          &kt_fake, NULL, &xctx, 0, NULL);
   CHECK(dev && xctx);
   vm = pan_kmod_vm_create(dev, PAN_KMOD_VM_FLAG_TRACK_ACTIVITY, 0, 0);
   bo = pan_kmod_bo_alloc(dev, vm, 4096, 0);
   CHECK(vm && bo);

   /* 组句柄经 group_create 拿（wait_from_gpu 的 hcontext 要能查回回调句柄） */
   {
      struct pan_wddm_group_params gp = {
         .group_priority = PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM,
         .queue_count = 1,
         .queues[0] = { .priority = 1, .ringbuf_size = 4096 },
         .compute_mask = 1,
         .fragment_mask = 1,
         .tiler_mask = 1,
         .max_compute_cores = 1,
         .max_fragment_cores = 1,
         .max_tiler_cores = 1,
      };

      CHECK(pan_wddm_kmod_group_create(dev, &gp, &group_h) == 0 && group_h);
   }

   /* 1. MAP 之后没有 CPU 等待回调：首次 MAP = Map（分页点 7）+ MakeResident
    *    （分页点 9），bind 回 0，wait_cpu 计数 0——分页点只记账不等待 */
   fake.map_paging_fence = 7;
   fake.resident_paging_fence = 9;
   struct pan_kmod_vm_op op = map_op(bo, PAN_KMOD_VM_MAP_AUTO_VA, 4096);
   CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
   CHECK(op.va.start == FAKE_AUTO_VA);
   CHECK(fake.wait_cpu == 0 && fake.map_cnt == 1 && fake.make_resident_cnt == 1);

   /* 2. 第二次 MAP（BO 已驻留，显式 VA 走 BaseAddress 分支）：只有 Map 的分页点
    *    12——记账取 max（9 → 12） */
   fake.map_paging_fence = 12;
   op = map_op(bo, 0x40001000, 4096);
   CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
   CHECK(fake.wait_cpu == 0 && fake.make_resident_cnt == 1);

   /* 2b. 验收补：之后的 bind 回更小的点（多线程 bind 乱序记账的形状）不覆盖
    *     最大值——下面 3 仍查到 12；"后写覆盖"的实现在这里会变成 10 */
   fake.map_paging_fence = 10;
   op = map_op(bo, 0x40003000, 4096);
   CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
   CHECK(fake.wait_cpu == 0);

   /* 3. 查询：对象与值都对（分页 fence = CreatePagingQueue 的 hSyncObject /
    *    FenceValueCPUVirtualAddress；点 = 记账最大值 12；fence 当前 0 < 12） */
   pt = 0;
   CHECK(pan_wddm_kmod_vm_paging_point(vm, &pf, &pt) == true);
   CHECK(pf.handle == FAKE_HQUEUE_SYNC &&
         pf.cpu_va == (volatile uint64_t *)&paging_mem && pt == 12);

   /* 4. GPU 等带上分页点：对象 0x52、值 12 进 WaitFromGpu（pan_csf.c 提交路径
    *    的形状：查询 false 时点保持 0、由原语跳过——见 6） */
   ret = pan_wddm_fence_wait_from_gpu(dev, group_h, 1, &pf, &pt);
   CHECK(ret == 0 && fake.wait_gpu == 1 && fake.wait_gpu_count == 1 &&
         fake.wait_gpu_handles[0] == FAKE_HQUEUE_SYNC &&
         fake.wait_gpu_values[0] == 12);

   /* 5. 两元等待集（VM fence + 分页点）里值 0 的对象跳过：只有 VM fence 进内核 */
   {
      struct pan_wddm_fence w[2] = {
         { .handle = 0x777, .cpu_va = (volatile uint64_t *)&paging_mem },
         pf,
      };
      uint64_t vals[2] = { 5, 0 };

      ret = pan_wddm_fence_wait_from_gpu(dev, group_h, 2, w, vals);
      CHECK(ret == 0 && fake.wait_gpu == 2 && fake.wait_gpu_count == 1 &&
            fake.wait_gpu_handles[0] == 0x777 && fake.wait_gpu_values[0] == 5);
   }

   /* 6. 分页点已完成（fence 当前值过点）→ 查询 false、点不动（仍 0）、不重复等 */
   paging_mem = 12;
   pt = 0;
   CHECK(pan_wddm_kmod_vm_paging_point(vm, &pf, &pt) == false && pt == 0);
   ret = pan_wddm_fence_wait_from_gpu(dev, group_h, 2,
                                      (struct pan_wddm_fence[2]){ pf, pf },
                                      (uint64_t[2]){ 0, pt });
   CHECK(ret == 0 && fake.wait_gpu == 2);   /* 值全 0：没进内核 */

   /* 7. TDR 饱和 → 查询 false（读点 >= 待等点），提交自身去撞 -ENODEV */
   paging_mem = PAN_WDDM_FENCE_TDR_VALUE;
   pt = 0;
   CHECK(pan_wddm_kmod_vm_paging_point(vm, &pf, &pt) == false && pt == 0);

   /* 8. 批失败不记：Map 回 VirtualAddress 0 → bind -1，分页点 20 不入账 */
   paging_mem = 0;
   fake.map_fail = true;
   fake.map_paging_fence = 20;
   op = map_op(bo, 0x40002000, 4096);
   CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == -1);
   pt = 0;
   CHECK(pan_wddm_kmod_vm_paging_point(vm, &pf, &pt) == true && pt == 12);
   fake.map_fail = false;

   /* 9. wait_from_cpu 超时点已过（绝对 ns <= 现在）且 fence 未到 → -ETIMEDOUT，
    *    不进内核（wait_cpu 计数不变） */
   {
      struct pan_wddm_fence f = {
         .handle = FAKE_HQUEUE_SYNC,
         .cpu_va = (volatile uint64_t *)&paging_mem,
      };

      CHECK(pan_wddm_fence_wait_from_cpu(dev, 1, &f, (uint64_t[]){ 12 }, false,
                                         os_time_get_nano()) == -ETIMEDOUT);
      CHECK(fake.wait_cpu == 0);

      /* 9b. fence 已到点 → 回成功（快路径，同样不进内核） */
      paging_mem = 12;
      CHECK(pan_wddm_fence_wait_from_cpu(dev, 1, &f, (uint64_t[]){ 12 }, false,
                                         os_time_get_nano()) == 0);
      CHECK(fake.wait_cpu == 0);
      paging_mem = 0;
   }

   /* 10. op 表的 bo_wait 回 false、不进内核：本后端不在 BO 上记读写点 */
   CHECK(!pan_kmod_bo_wait(bo, 0, false) && fake.wait_cpu == 0);
   CHECK(!pan_kmod_bo_wait(bo, INT64_MAX, true) && fake.wait_cpu == 0);

   /* 11. 超时未过照旧进内核等（回归：早退只挡"已过期"）——假回调不放行造真超时 */
   {
      struct pan_wddm_fence f = {
         .handle = FAKE_HQUEUE_SYNC,
         .cpu_va = (volatile uint64_t *)&paging_mem,
      };

      paging_mem = 0;
      fake.set_event = false;
      CHECK(pan_wddm_fence_wait_from_cpu(dev, 1, &f, (uint64_t[]){ 12 }, false,
                                         os_time_get_nano() +
                                            50ull * 1000 * 1000) != 0 &&
            fake.wait_cpu == 1);
      fake.set_event = true;
      CHECK(pan_wddm_fence_wait_from_cpu(dev, 1, &f, (uint64_t[]){ 12 }, false,
                                         os_time_get_nano() +
                                            50ull * 1000 * 1000) == 0 &&
            fake.wait_cpu == 2);
   }

   /* 11b. 上下文时间线屏障（pan_wddm_fence_context_barrier）。fence 用
    *      fake_create_sync2 建的那个（句柄 0x777，CPU VA = paging_mem） */
   {
      struct pan_wddm_fence bf;
      uint64_t deadline = os_time_get_nano() + 50ull * 1000 * 1000;

      paging_mem = 0;
      CHECK(pan_wddm_fence_create(dev, 0, &bf) == 0 && bf.handle == 0x777);

      /* 先信号、后等，同一值；信号落在组的回调上下文上（group_create 回的
       * 0xABCD0001）。信号包没当场执行（上下文上有挡着的等待）→ 进内核等，
       * 假回调放行 → 0 */
      unsigned w0 = fake.wait_cpu;
      CHECK(pan_wddm_fence_context_barrier(dev, group_h, &bf, 1, deadline) == 0);
      CHECK(fake.signal_gpu == 1 && fake.signal_handle == 0x777 &&
            fake.signal_value == 1 &&
            fake.signal_ctx == (HANDLE)(uintptr_t)0xABCD0001ull);
      CHECK(fake.wait_cpu == w0 + 1 && fake.wait_cpu_value == 1 &&
            fake.signal_seq < fake.wait_cpu_seq);

      /* 信号包当场执行（fence 内存被写到 2）→ 快路径，不进内核等 */
      fake.signal_executes = true;
      w0 = fake.wait_cpu;
      CHECK(pan_wddm_fence_context_barrier(dev, group_h, &bf, 2, deadline) == 0);
      CHECK(fake.signal_gpu == 2 && fake.signal_value == 2 && paging_mem == 2 &&
            fake.wait_cpu == w0);
      fake.signal_executes = false;

      /* fence 先前的值已经过点，也照样排信号包（屏障不能靠旧值短路） */
      paging_mem = 100;
      CHECK(pan_wddm_fence_context_barrier(dev, group_h, &bf, 3, deadline) == 0);
      CHECK(fake.signal_gpu == 3 && fake.signal_value == 3);
      paging_mem = 2;

      /* 信号失败 → 回错、不再等。用不表示设备移除的 E_FAIL：设备移除的码
       * （DXGI_ERROR_DEVICE_REMOVED 等）会把本设备记成已移除，本组后面的用例
       * 都要在没移除的设备上运行 */
      fake.signal_hr = E_FAIL;
      w0 = fake.wait_cpu;
      ret = pan_wddm_fence_context_barrier(dev, group_h, &bf, 4, deadline);
      CHECK(ret != 0 && fake.signal_gpu == 4 && fake.wait_cpu == w0);
      fake.signal_hr = S_OK;

      /* 等不到点（假回调不放行）→ 到时 -ETIMEDOUT；调用方据此按"照旧读"处理 */
      fake.set_event = false;
      CHECK(pan_wddm_fence_context_barrier(dev, group_h, &bf, 5,
                                           os_time_get_nano() +
                                              20ull * 1000 * 1000) == -ETIMEDOUT);
      fake.set_event = true;

      /* TDR 饱和 → -ENODEV（等待前后都会查） */
      paging_mem = PAN_WDDM_FENCE_TDR_VALUE;
      CHECK(pan_wddm_fence_context_barrier(dev, group_h, &bf, 6, deadline) == -ENODEV);
      paging_mem = 0;

      /* 未知组 id → 传输层拒（回错），不进 CPU 等 */
      w0 = fake.wait_cpu;
      CHECK(pan_wddm_fence_context_barrier(dev, 0x7777, &bf, 7, deadline) != 0 &&
            fake.wait_cpu == w0);

      CHECK(pan_wddm_fence_destroy(dev, &bf) == 0);
   }

   /* 11c. 诊断小函数 pan_wddm_fence_points_behind */
   CHECK(pan_wddm_fence_points_behind(0, 0) == 0);
   CHECK(pan_wddm_fence_points_behind(5, 3) == 2);
   CHECK(pan_wddm_fence_points_behind(5, 5) == 0);
   CHECK(pan_wddm_fence_points_behind(5, 7) == 0);
   CHECK(pan_wddm_fence_points_behind(5, PAN_WDDM_FENCE_TDR_VALUE) == 0);

   /* 13. rk3588gpu-win：BO 级让出与收回（真 pan_wddm_kmod.c + 假回调表） */

   /* 13a. 带映射让出：先丢 Lock2 映射（开发板带映射让出回 0xC000000D，解除映射后
    *      才成功），再按分配句柄调让出——优先级 LOW(1)、不 AllowDecommit、只
    *      1 个分配。顺序单独断言：让出回调里看到的 Unlock2 次数必须是 1，写反
    *      顺序（先让出、后丢映射）这里就过不了 */
   CHECK(pan_kmod_bo_mmap(bo, 0, 4096, 0, 0, NULL) == (void *)&lock_mem);
   CHECK(fake.lock_cnt == 1);
   CHECK(pan_wddm_kmod_bo_offer(dev, bo, D3DKMT_OFFER_PRIORITY_LOW));
   CHECK(fake.unlock_cnt == 1);
   CHECK(fake.offer_cnt == 1 && fake.offer_unlock_cnt == 1 &&
         fake.offer_n == 1 &&
         fake.offer_handle == (D3DKMT_HANDLE)bo->handle &&
         fake.offer_priority == D3DKMT_OFFER_PRIORITY_LOW &&
         fake.offer_allow_decommit == 0);

   /* 13b. 重复让出：直接算成功，不再调内核 */
   CHECK(pan_wddm_kmod_bo_offer(dev, bo, D3DKMT_OFFER_PRIORITY_LOW));
   CHECK(fake.offer_cnt == 1);

   /* 13c. 让出中又被映射：先收回（分页 fence 0 不记点，paging_pending 仍是 12），
    *      再重新 Lock2。fence 0 是开发板的原值
 */
   CHECK(pan_kmod_bo_mmap(bo, 0, 4096, 0, 0, NULL) == (void *)&lock_mem);
   CHECK(fake.reclaim_cnt == 1 && fake.lock_cnt == 2);
   CHECK(fake.reclaim_queue == 0x51);   /* 分页队列取自 VM（fake_create_pq） */
   pt = 0;
   CHECK(pan_wddm_kmod_vm_paging_point(vm, &pf, &pt) == true && pt == 12);

   /* 13c2. 优先级原样传下去：资源级的让出要送运行时给的值，不再一律
    *      LOW。按 NORMAL(2) 让出，回调里看到的优先级是 2。 */
   CHECK(pan_wddm_kmod_bo_offer(dev, bo, D3DKMT_OFFER_PRIORITY_NORMAL));
   CHECK(fake.offer_cnt == 2 &&
         fake.offer_priority == D3DKMT_OFFER_PRIORITY_NORMAL);
   CHECK(pan_wddm_kmod_bo_reclaim(dev, bo) == PAN_WDDM_KMOD_RECLAIM_OK);

   /* 13c3. 收回回 S_OK 却带非 0 的分页栅栏值：不是内核写的值，不记点，分页点
    *       仍是 12，提交前的 GPU 等待也只等 12。取值是开发板实测的 32 位 d3d9.dll
    *       栈残留：TrackMania 两次（146538496 = 0x08BC0000、143392768 =
    *       0x088C0000，当时分页栅栏当前值约 7100）与 d3d9probe -ff2 一次
    *       （45547712 = 0x02B700C0）。另加 UINT64 最大值与 1 两个边界 */
   {
      static const UINT64 stale[] = {
         146538496ull, 143392768ull, 45547712ull, ~0ull, 1ull,
      };
      struct pan_wddm_kmod_offer_stats before, after;
      unsigned wait0 = fake.wait_gpu;

      pan_wddm_kmod_offer_stats_get(&before);
      for (unsigned i = 0; i < ARRAY_SIZE(stale); i++) {
         CHECK(pan_wddm_kmod_bo_offer(dev, bo, D3DKMT_OFFER_PRIORITY_LOW));
         fake.reclaim_fence = stale[i];
         fake.reclaim_hr = S_OK;
         CHECK(pan_wddm_kmod_bo_reclaim(dev, bo) == PAN_WDDM_KMOD_RECLAIM_OK);
         pt = 0;
         CHECK(pan_wddm_kmod_vm_paging_point(vm, &pf, &pt) == true && pt == 12);
      }
      pan_wddm_kmod_offer_stats_get(&after);
      CHECK(after.reclaim_fence_ignored ==
            before.reclaim_fence_ignored + ARRAY_SIZE(stale));
      CHECK(after.reclaim_pending == before.reclaim_pending);
      CHECK(pan_wddm_fence_wait_from_gpu(dev, group_h, 1, &pf, &pt) == 0);
      CHECK(fake.wait_gpu == wait0 + 1 && fake.wait_gpu_count == 1 &&
            fake.wait_gpu_values[0] == 12);
      fake.reclaim_fence = 0;
   }

   /* 13d. 收回回 E_PENDING 与 fence 0x23：并进 VM 的 paging_pending（提交前在 GPU
    *      上等的点） */
   CHECK(pan_wddm_kmod_bo_offer(dev, bo, D3DKMT_OFFER_PRIORITY_LOW));
   fake.reclaim_fence = 0x23;
   fake.reclaim_hr = E_PENDING;
   CHECK(pan_wddm_kmod_bo_reclaim(dev, bo) == PAN_WDDM_KMOD_RECLAIM_OK);
   pt = 0;
   CHECK(pan_wddm_kmod_vm_paging_point(vm, &pf, &pt) == true && pt == 0x23);

   /* 13e. 收回回 E_PENDING 与比现值小的 fence（0x10 < 0x23）：不倒退 */
   CHECK(pan_wddm_kmod_bo_offer(dev, bo, D3DKMT_OFFER_PRIORITY_LOW));
   fake.reclaim_fence = 0x10;
   CHECK(pan_wddm_kmod_bo_reclaim(dev, bo) == PAN_WDDM_KMOD_RECLAIM_OK);
   pt = 0;
   CHECK(pan_wddm_kmod_vm_paging_point(vm, &pf, &pt) == true && pt == 0x23);
   fake.reclaim_hr = S_OK;
   fake.reclaim_fence = 0;

   /* 13f. 收回结果原样交给调用方：SDK 三态里的 DISCARDED(1) 与 NOT_COMMITTED(2)
    *      各传入一遍 [SDK: shared/d3dukmdt.h] */
   CHECK(pan_wddm_kmod_bo_offer(dev, bo, D3DKMT_OFFER_PRIORITY_LOW));
   fake.reclaim_result = D3DDDI_RECLAIM_RESULT_DISCARDED;
   CHECK(pan_wddm_kmod_bo_reclaim(dev, bo) == PAN_WDDM_KMOD_RECLAIM_DISCARDED);
   CHECK(pan_wddm_kmod_bo_offer(dev, bo, D3DKMT_OFFER_PRIORITY_LOW));
   fake.reclaim_result = D3DDDI_RECLAIM_RESULT_NOT_COMMITTED;
   CHECK(pan_wddm_kmod_bo_reclaim(dev, bo) == PAN_WDDM_KMOD_RECLAIM_NOT_COMMITTED);
   fake.reclaim_result = D3DDDI_RECLAIM_RESULT_OK;

   /* 13g. 没让出就收回：不再调内核，回 OK（VidMm 那边本来就驻留） */
   {
      unsigned n = fake.reclaim_cnt;

      CHECK(pan_wddm_kmod_bo_reclaim(dev, bo) == PAN_WDDM_KMOD_RECLAIM_OK);
      CHECK(fake.reclaim_cnt == n);
   }

   /* 13h. 让出回 0xC000000D（开发板带映射让出的原值，回调侧是 E_INVALIDARG）：
    *      按"没让出"处理——状态不变、下一次收回不再调内核、BO 正常映射 */
   fake.offer_mapped = true;
   CHECK(!pan_wddm_kmod_bo_offer(dev, bo, D3DKMT_OFFER_PRIORITY_LOW));
   CHECK(fake.offer_refusals == 1);
   fake.offer_mapped = false;
   {
      unsigned n = fake.reclaim_cnt;

      CHECK(pan_wddm_kmod_bo_reclaim(dev, bo) == PAN_WDDM_KMOD_RECLAIM_OK);
      CHECK(fake.reclaim_cnt == n);
   }
   CHECK(pan_kmod_bo_mmap(bo, 0, 4096, 0, 0, NULL) == (void *)&lock_mem);

   /* 13i. 已让出的 BO 被批次引用 → 提交被拒（SubmitCommand 不发），日志写出
    *      BO、分配句柄与原因；收回后同一提交就过了 */
   {
      struct pan_wddm_queue_stream s = {
         .stream_addr = FAKE_AUTO_VA,
         .queue_index = 0,
         .stream_size = 64,
      };
      CHECK(pan_wddm_kmod_bo_offer(dev, bo, D3DKMT_OFFER_PRIORITY_LOW));
      pan_wddm_kmod_note_offered_ref(bo);
      CHECK(pan_wddm_kmod_group_submit(dev, group_h, 1, &s) == -1);
      CHECK(fake.submit_cnt == 0);

      /* 拒绝只挡有引用的那一次：收回后同一提交正常发出 */
      CHECK(pan_wddm_kmod_bo_reclaim(dev, bo) != PAN_WDDM_KMOD_RECLAIM_FAILED);
      CHECK(pan_wddm_kmod_group_submit(dev, group_h, 1, &s) == 0);
      CHECK(fake.submit_cnt == 1);
   }

   /* 13j. 开发板原值：壳层的 241664 字节与 dwm 的 7925760 字节分配都先回
    *     STATUS_PENDING(0x103)，重复收回才回 INVALID_PARAMETER(0xC000000D)。
    *     第一次必须按已受理处理，fence 进提交前的 GPU 等待；第二次不得再进回调。
 */
   {
      static const struct {
         uint64_t size;
         D3DDDI_RECLAIM_RESULT result;
      } pending_cases[] = {
         { 241664, D3DDDI_RECLAIM_RESULT_OK },
         { 7925760, D3DDDI_RECLAIM_RESULT_DISCARDED },
      };
      struct pan_wddm_kmod_offer_stats before, after;
      struct pan_wddm_queue_stream s = {
         .stream_addr = FAKE_AUTO_VA,
         .queue_index = 0,
         .stream_size = 64,
      };

      pan_wddm_kmod_offer_stats_get(&before);
      for (unsigned i = 0; i < ARRAY_SIZE(pending_cases); i++) {
         struct pan_kmod_bo *pending_bo =
            pan_kmod_bo_alloc(dev, vm, pending_cases[i].size, 0);
         unsigned reclaim0 = fake.reclaim_cnt;
         unsigned wait0 = fake.wait_gpu;
         unsigned submit0 = fake.submit_cnt;

         CHECK(pending_bo && pending_bo->size == pending_cases[i].size);
         if (!pending_bo)
            continue;
         CHECK(pan_wddm_kmod_bo_offer(dev, pending_bo,
                                      D3DKMT_OFFER_PRIORITY_LOW));
         fake.reclaim_result = pending_cases[i].result;
         fake.reclaim_fence = 0x34 + i;
         fake.reclaim_hr = E_PENDING;
         CHECK(pan_wddm_kmod_bo_reclaim(dev, pending_bo) ==
               (enum pan_wddm_kmod_reclaim_result)pending_cases[i].result);
         CHECK(fake.reclaim_cnt == reclaim0 + 1);

         /* 紧接着摆上下一次的 INVALID_PARAMETER；正确状态机不会再次调回调 */
         fake.reclaim_hr = E_INVALIDARG;
         CHECK(pan_wddm_kmod_bo_reclaim(dev, pending_bo) ==
               PAN_WDDM_KMOD_RECLAIM_OK);
         CHECK(fake.reclaim_cnt == reclaim0 + 1);
         fake.reclaim_hr = S_OK;

         pt = 0;
         CHECK(pan_wddm_kmod_vm_paging_point(vm, &pf, &pt) == true &&
               pt == 0x34 + i);
         CHECK(pan_wddm_fence_wait_from_gpu(dev, group_h, 1, &pf, &pt) == 0);
         CHECK(fake.wait_gpu == wait0 + 1 && fake.wait_gpu_count == 1 &&
               fake.wait_gpu_values[0] == 0x34 + i);
         pan_wddm_kmod_note_offered_ref(pending_bo);
         CHECK(pan_wddm_kmod_group_submit(dev, group_h, 1, &s) == 0);
         CHECK(fake.submit_cnt == submit0 + 1);
         pan_kmod_bo_put(pending_bo);
      }
      fake.reclaim_result = D3DDDI_RECLAIM_RESULT_OK;
      fake.reclaim_fence = 0;
      fake.reclaim_hr = S_OK;
      pan_wddm_kmod_offer_stats_get(&after);
      CHECK(after.reclaim_pending == before.reclaim_pending + 2);
   }

   /* 14. rk3588gpu-win：BO 缓存的可驱逐钩子（阈值、丢弃、收回失败）。
    *     被测对象是与 pan_bo.c 的 BO 缓存同一对入口：放入调
    *     pan_kmod_bo_make_evictable、取出调 pan_kmod_bo_make_unevictable
。 */
   {
      struct pan_wddm_kmod_offer_stats before, after;
      struct pan_kmod_bo *small_bo, *big_bo;
      unsigned n, refusals;

      /* 14a. 阈值解析：环境变量没设 = 缺省 1 MiB；带单位、带尾巴、空串、负号都
       *      不算数，回缺省值；0x 开头的十六进制收；前导 0 按十进制读 */
      SetEnvironmentVariableA("PAN_WDDM_OFFER_MIN_BYTES", NULL);
      CHECK(pan_wddm_kmod_offer_min_bytes() == 1024 * 1024);
      SetEnvironmentVariableA("PAN_WDDM_OFFER_MIN_BYTES", "1MiB");
      CHECK(pan_wddm_kmod_offer_min_bytes() == 1024 * 1024);
      SetEnvironmentVariableA("PAN_WDDM_OFFER_MIN_BYTES", "");
      CHECK(pan_wddm_kmod_offer_min_bytes() == 1024 * 1024);
      SetEnvironmentVariableA("PAN_WDDM_OFFER_MIN_BYTES", "0x200000");
      CHECK(pan_wddm_kmod_offer_min_bytes() == 2 * 1024 * 1024);
      SetEnvironmentVariableA("PAN_WDDM_OFFER_MIN_BYTES", "2097152");
      CHECK(pan_wddm_kmod_offer_min_bytes() == 2 * 1024 * 1024);
      /* 负号不是大小：strtoull 会把它读成 ULLONG_MAX，等于悄悄关掉让出还不写日志 */
      SetEnvironmentVariableA("PAN_WDDM_OFFER_MIN_BYTES", "-1");
      CHECK(pan_wddm_kmod_offer_min_bytes() == 1024 * 1024);
      /* 前导 0 按十进制读，不按八进制：0100000 是 100000，不是 32768 */
      SetEnvironmentVariableA("PAN_WDDM_OFFER_MIN_BYTES", "0100000");
      CHECK(pan_wddm_kmod_offer_min_bytes() == 100000);
      SetEnvironmentVariableA("PAN_WDDM_OFFER_MIN_BYTES", NULL);

      /* 14b. 阈值以下不让出：4 KiB 的 BO 在缺省阈值下一次让出都不发 */
      small_bo = pan_kmod_bo_alloc(dev, vm, 4096, 0);
      CHECK(small_bo != NULL);
      pan_wddm_kmod_offer_stats_get(&before);
      n = fake.offer_cnt;
      pan_kmod_bo_make_evictable(small_bo);
      CHECK(fake.offer_cnt == n);
      pan_wddm_kmod_offer_stats_get(&after);
      CHECK(after.offer_skipped == before.offer_skipped + 1);

      /* 没让出过的 BO 取出时不调内核：它本来就驻留，直接可用 */
      n = fake.reclaim_cnt;
      CHECK(pan_kmod_bo_make_unevictable(small_bo));
      CHECK(fake.reclaim_cnt == n);

      /* 14c. 阈值 0 = 一次让出都不发（回退开关）：4 MiB 的 BO 也不让出 */
      big_bo = pan_kmod_bo_alloc(dev, vm, 4u << 20, 0);
      CHECK(big_bo != NULL);
      SetEnvironmentVariableA("PAN_WDDM_OFFER_MIN_BYTES", "0");
      CHECK(pan_wddm_kmod_offer_min_bytes() == 0);
      pan_wddm_kmod_offer_stats_get(&before);
      n = fake.offer_cnt;
      pan_kmod_bo_make_evictable(big_bo);
      CHECK(fake.offer_cnt == n);
      pan_wddm_kmod_offer_stats_get(&after);
      CHECK(after.offer_skipped == before.offer_skipped + 1);
      SetEnvironmentVariableA("PAN_WDDM_OFFER_MIN_BYTES", NULL);

      /* 14d. 缺省阈值下同样的 4 MiB BO 让出：按分配句柄、优先级 LOW */
      pan_wddm_kmod_offer_stats_get(&before);
      n = fake.offer_cnt;
      pan_kmod_bo_make_evictable(big_bo);
      CHECK(fake.offer_cnt == n + 1 &&
            fake.offer_handle == (D3DKMT_HANDLE)big_bo->handle &&
            fake.offer_priority == D3DKMT_OFFER_PRIORITY_LOW);
      pan_wddm_kmod_offer_stats_get(&after);
      CHECK(after.offered == before.offered + 1);

      /* 14e. 收回报丢弃：钩子回 true（缓存正常交出这块 BO），内容按无效处理；
       *      取出后映射与提交都不再被让出挡着 */
      fake.reclaim_result = D3DDDI_RECLAIM_RESULT_DISCARDED;
      pan_wddm_kmod_offer_stats_get(&before);
      n = fake.reclaim_cnt;
      CHECK(pan_kmod_bo_make_unevictable(big_bo));
      CHECK(fake.reclaim_cnt == n + 1 &&
            fake.reclaim_handle == (D3DKMT_HANDLE)big_bo->handle);
      pan_wddm_kmod_offer_stats_get(&after);
      CHECK(after.discarded == before.discarded + 1);
      fake.reclaim_result = D3DDDI_RECLAIM_RESULT_OK;

      /* BO 仍可用之一：CPU 映射重新做（让出丢掉的 Lock2），没再走收回 */
      n = fake.reclaim_cnt;
      {
         unsigned l0 = fake.lock_cnt;

         CHECK(pan_kmod_bo_mmap(big_bo, 0, big_bo->size, 0, 0, NULL) ==
               (void *)&lock_mem);
         CHECK(fake.lock_cnt == l0 + 1 && fake.reclaim_cnt == n);
      }

      /* BO 仍可用之二：进批次不再被拒，提交正常发出 */
      {
         struct pan_wddm_queue_stream s = {
            .stream_addr = FAKE_AUTO_VA,
            .queue_index = 0,
            .stream_size = 64,
         };
         unsigned sub0 = fake.submit_cnt;

         pan_wddm_kmod_note_offered_ref(big_bo);
         CHECK(pan_wddm_kmod_group_submit(dev, group_h, 1, &s) == 0);
         CHECK(fake.submit_cnt == sub0 + 1);
      }

      /* 14e2. 收回结果传入遍 SDK 头文件的三态 [SDK: shared/d3dukmdt.h 的
       *      D3DDDI_RECLAIM_RESULT]：OK(0) 已在 13f、DISCARDED(1) 在 14e，
       *      这里传入 NOT_COMMITTED(2)。钩子同样当"内容无效但 BO 可用"。 */
      pan_kmod_bo_make_evictable(big_bo);   /* 重新让出，供这次收回 */
      fake.reclaim_result = D3DDDI_RECLAIM_RESULT_NOT_COMMITTED;
      pan_wddm_kmod_offer_stats_get(&before);
      CHECK(pan_kmod_bo_make_unevictable(big_bo));
      pan_wddm_kmod_offer_stats_get(&after);
      CHECK(after.discarded == before.discarded + 1);

      /* 14e3. 收回回 OK：内容完好，计 reclaimed，钩子同样回 true */
      pan_kmod_bo_make_evictable(big_bo);
      fake.reclaim_result = D3DDDI_RECLAIM_RESULT_OK;
      pan_wddm_kmod_offer_stats_get(&before);
      n = fake.reclaim_cnt;
      CHECK(pan_kmod_bo_make_unevictable(big_bo));
      CHECK(fake.reclaim_cnt == n + 1);
      pan_wddm_kmod_offer_stats_get(&after);
      CHECK(after.reclaimed == before.reclaimed + 1);

      /* 14e4. 缓存收回回 E_PENDING：BO 不释放，OK 仍计 reclaimed，pending 另计 */
      {
         unsigned dealloc0 = fake.dealloc_cnt;

         pan_kmod_bo_make_evictable(big_bo);
         fake.reclaim_hr = E_PENDING;
         fake.reclaim_fence = 0x36;
         pan_wddm_kmod_offer_stats_get(&before);
         n = fake.reclaim_cnt;
         CHECK(pan_kmod_bo_make_unevictable(big_bo));
         CHECK(fake.reclaim_cnt == n + 1 && fake.dealloc_cnt == dealloc0);
         fake.reclaim_hr = S_OK;
         fake.reclaim_fence = 0;
         pan_wddm_kmod_offer_stats_get(&after);
         CHECK(after.reclaimed == before.reclaimed + 1 &&
               after.reclaim_pending == before.reclaim_pending + 1 &&
               after.reclaim_failed == before.reclaim_failed);
      }

      /* 14e5. 让出被拒（开发板带映射让出的原值 0xC000000D，回调侧是 E_INVALIDARG
）：钩子
       *      没有返回值，BO 正常可用——取出时不调内核，计 offer_failed */
      fake.offer_mapped = true;
      pan_wddm_kmod_offer_stats_get(&before);
      n = fake.offer_cnt;
      refusals = fake.offer_refusals;
      pan_kmod_bo_make_evictable(big_bo);
      fake.offer_mapped = false;
      CHECK(fake.offer_cnt == n + 1 && fake.offer_refusals == refusals + 1);
      pan_wddm_kmod_offer_stats_get(&after);
      CHECK(after.offer_failed == before.offer_failed + 1);
      n = fake.reclaim_cnt;
      CHECK(pan_kmod_bo_make_unevictable(big_bo));
      CHECK(fake.reclaim_cnt == n);

      /* 14f. 真失败：开发板第二次收回的 0xC000000D（回调侧 E_INVALIDARG）。
       *      钩子回 false，BO 缓存的取出路径随即释放这块 BO
。这里照调用方做：放掉最后一份引用，
       *      分配被销毁（Deallocate2 计数 +1） */
      pan_kmod_bo_make_evictable(big_bo);
      fake.reclaim_hr = E_INVALIDARG;
      pan_wddm_kmod_offer_stats_get(&before);
      CHECK(!pan_kmod_bo_make_unevictable(big_bo));
      fake.reclaim_hr = S_OK;
      pan_wddm_kmod_offer_stats_get(&after);
      CHECK(after.reclaim_failed == before.reclaim_failed + 1);

      n = fake.dealloc_cnt;
      pan_kmod_bo_put(big_bo);
      CHECK(fake.dealloc_cnt == n + 1);

      pan_kmod_bo_put(small_bo);
      CHECK(fake.dealloc_cnt == n + 2);
   }

   /* 17. 只改 BO 状态的让出与收回。D3D12 的应用级让出由前端直调运行时的核心层
    *     回调，kmod 这一侧只丢 CPU 映射并置/清已让出位，不再经传输调一次内核
    *     （模块文档 rk3588gpu-win/docs/d3d12/memory/offer-reclaim/ 与
    *     rk3588gpu-win/docs/d3d-umd/resources/offer-reclaim/README.md）。 */
   {
      struct pan_kmod_bo *state_bo =
         pan_kmod_bo_alloc(dev, vm, 65536, 0);
      struct pan_wddm_queue_stream s = {
         .stream_addr = FAKE_AUTO_VA,
         .queue_index = 0,
         .stream_size = 64,
      };
      unsigned offer0 = fake.offer_cnt;
      unsigned reclaim0 = fake.reclaim_cnt;
      unsigned unlock0 = fake.unlock_cnt;
      unsigned submit0 = fake.submit_cnt;

      CHECK(state_bo != NULL);

      /* 17a. 带映射让出：先丢整块 BO 的 Lock2 映射，置已让出位；不调让出回调 */
      CHECK(pan_kmod_bo_mmap(state_bo, 0, state_bo->size, 0, 0, NULL) ==
            (void *)&lock_mem);
      CHECK(pan_wddm_kmod_bo_mark_offered(dev, state_bo) ==
            PAN_WDDM_KMOD_OFFER_MARK_NEW);
      CHECK(fake.unlock_cnt == unlock0 + 1);
      CHECK(fake.offer_cnt == offer0);

      /* 17b. 重复让出：本来就让出，状态不变，不再 Unlock2、不再调内核 */
      CHECK(pan_wddm_kmod_bo_mark_offered(dev, state_bo) ==
            PAN_WDDM_KMOD_OFFER_MARK_ALREADY);
      CHECK(fake.unlock_cnt == unlock0 + 1);
      CHECK(fake.offer_cnt == offer0);

      /* 17c. 已让出的 BO 进批次被拒：状态位与 pan_wddm_kmod_bo_offer 让出时相同 */
      pan_wddm_kmod_note_offered_ref(state_bo);
      CHECK(pan_wddm_kmod_group_submit(dev, group_h, 1, &s) == -1);
      CHECK(fake.submit_cnt == submit0);

      /* 17d. 收回：清已让出位，不调收回回调，也不把栅栏记进 VM 的分页点 */
      pt = 0;
      CHECK(pan_wddm_kmod_vm_paging_point(vm, &pf, &pt) == true);
      CHECK(pan_wddm_kmod_bo_mark_reclaimed(dev, state_bo));
      CHECK(fake.reclaim_cnt == reclaim0);
      {
         uint64_t pt_after = 0;

         CHECK(pan_wddm_kmod_vm_paging_point(vm, &pf, &pt_after) == true &&
               pt_after == pt);
      }

      /* 没让出就收回同样算成功：不改状态、不调内核 */
      CHECK(pan_wddm_kmod_bo_mark_reclaimed(dev, state_bo));
      CHECK(fake.reclaim_cnt == reclaim0);

      /* 17e. 收回后同一提交正常发出 */
      CHECK(pan_wddm_kmod_group_submit(dev, group_h, 1, &s) == 0);
      CHECK(fake.submit_cnt == submit0 + 1);

      /* 17f. 参数不合法：空设备与空 BO 直接按失败给出；用例没有装日志 sink，
       *      不核对原因行 */
      CHECK(pan_wddm_kmod_bo_mark_offered(NULL, state_bo) ==
            PAN_WDDM_KMOD_OFFER_MARK_FAILED);
      CHECK(pan_wddm_kmod_bo_mark_offered(dev, NULL) ==
            PAN_WDDM_KMOD_OFFER_MARK_FAILED);
      CHECK(!pan_wddm_kmod_bo_mark_reclaimed(NULL, state_bo));
      CHECK(!pan_wddm_kmod_bo_mark_reclaimed(dev, NULL));

      pan_kmod_bo_put(state_bo);
   }

   /* 18. 驻留归属：VidMm 对同一分配只有一个驻留计数，运行时的堆由 D3D12 运行时
    *     驻留与逐出，kmod 不能再取一份。带 PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY 导入
    *     的 BO 第一次映射、再映射、只改状态的让出与收回之后再映射都不调驻留回调，
    *     也不进共享分配驻留管理；不带标志的导入与 pan_kmod_bo_alloc 建的 BO
    *     第一次映射各调一次。分配句柄 0x40000a40 与运行时堆资源句柄
    *     0x195911156A0 取开发板实测值（d3d12probe -mem 的 64 KiB 提交缓冲）。 */
   {
      struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
      const unsigned mr0 = fake.make_resident_cnt;
      const uint32_t resid0 = wdev->resid.count;
      struct pan_kmod_bo *rt_bo = pan_kmod_bo_import_wddm(
         dev, 0x40000a40u, 65536, true, (void *)(uintptr_t)0x195911156A0ull,
         PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY);
      struct pan_kmod_bo *rt_open = pan_kmod_bo_import_wddm(
         dev, 0x40000a41u, 65536, false, NULL,
         PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY);
      struct pan_kmod_bo *in_bo = pan_kmod_bo_import_wddm(
         dev, 0x40000a42u, 65536, true, (void *)(uintptr_t)0x195911156A1ull, 0);
      struct pan_kmod_bo *in_open =
         pan_kmod_bo_import_wddm(dev, 0x40000a43u, 65536, false, NULL, 0);
      struct pan_kmod_bo *alloc_bo = pan_kmod_bo_alloc(dev, vm, 65536, 0);

      CHECK(rt_bo && rt_open && in_bo && in_open && alloc_bo);
      if (rt_bo && rt_open && in_bo && in_open && alloc_bo) {
         /* 18a. 运行时的堆：第一次映射只有 Map，没有驻留回调 */
         op = map_op(rt_bo, PAN_KMOD_VM_MAP_AUTO_VA, 65536);
         CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
         CHECK(fake.make_resident_cnt == mr0);

         /* 18b. 再映射同一块（显式地址）：仍不驻留 */
         op = map_op(rt_bo, 0x40010000, 65536);
         CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
         CHECK(fake.make_resident_cnt == mr0);

         /* 18c. 只改状态的让出与收回（D3D12 的 pfnOfferResources 与
          *      pfnReclaimResources 之后）再映射：仍不驻留 */
         CHECK(pan_wddm_kmod_bo_mark_offered(dev, rt_bo) ==
               PAN_WDDM_KMOD_OFFER_MARK_NEW);
         CHECK(pan_wddm_kmod_bo_mark_reclaimed(dev, rt_bo));
         op = map_op(rt_bo, 0x40020000, 65536);
         CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
         CHECK(fake.make_resident_cnt == mr0);

         /* 18d. 打开的堆（借来的分配）带标志：不驻留，也不进驻留管理（本设备
          *      是回调传输建的，驻留管理启用，不带标志的借来分配会注册） */
         op = map_op(rt_open, PAN_KMOD_VM_MAP_AUTO_VA, 65536);
         CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
         CHECK(fake.make_resident_cnt == mr0);
         CHECK(wdev->resid.count == resid0 + 1);   /* 只有 in_open 注册了 */

         /* 18e. 不带标志的导入（驱动内部的堆）：第一次映射驻留一次，再映射
          *      不再驻留 */
         op = map_op(in_bo, PAN_KMOD_VM_MAP_AUTO_VA, 65536);
         CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
         CHECK(fake.make_resident_cnt == mr0 + 1);
         op = map_op(in_bo, 0x40030000, 65536);
         CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
         CHECK(fake.make_resident_cnt == mr0 + 1);

         /* 18f. 不带标志的借来分配与 kmod 自建的 BO：各驻留一次 */
         op = map_op(in_open, PAN_KMOD_VM_MAP_AUTO_VA, 65536);
         CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
         CHECK(fake.make_resident_cnt == mr0 + 2);
         op = map_op(alloc_bo, PAN_KMOD_VM_MAP_AUTO_VA, 65536);
         CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0);
         CHECK(fake.make_resident_cnt == mr0 + 3);

         /* 18g. 自有导入改为借来（pan_wddm_kmod_bo_disown，前端在导入之后一步
          *      失败时用）：带标志的不补登记驻留管理，不带标志的补登记一次 */
         {
            struct pan_kmod_bo *rt_own = pan_kmod_bo_import_wddm(
               dev, 0x40000a44u, 65536, true,
               (void *)(uintptr_t)0x195911156A2ull,
               PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY);
            struct pan_kmod_bo *in_own = pan_kmod_bo_import_wddm(
               dev, 0x40000a45u, 65536, true,
               (void *)(uintptr_t)0x195911156A3ull, 0);

            CHECK(rt_own && in_own);
            if (rt_own && in_own) {
               CHECK(wdev->resid.count == resid0 + 1);
               CHECK(pan_wddm_kmod_bo_disown(rt_own));
               CHECK(wdev->resid.count == resid0 + 1);
               CHECK(pan_wddm_kmod_bo_disown(in_own));
               CHECK(wdev->resid.count == resid0 + 2);
               CHECK(fake.make_resident_cnt == mr0 + 3);
            }
            if (in_own)
               pan_kmod_bo_put(in_own);
            if (rt_own)
               pan_kmod_bo_put(rt_own);
         }
      }

      if (alloc_bo)
         pan_kmod_bo_put(alloc_bo);
      if (in_open)
         pan_kmod_bo_put(in_open);
      if (in_bo)
         pan_kmod_bo_put(in_bo);
      if (rt_open)
         pan_kmod_bo_put(rt_open);
      if (rt_bo)
         pan_kmod_bo_put(rt_bo);
      CHECK(wdev->resid.count == resid0);
   }

   /* ---- 15f. UMC-KMOD-HWQ：未打开的提交与 GPU 等与改动前逐字节相同（验收要点
    * 1）；GPU 信号换二版结构：对象与值照旧，上下文经
    * BroadcastContextCount=1 + BroadcastContextArray[0] 携带，Flags 按"已排队的
    * 最大值"记账置位（11b 在同一 CPU 映射上排到过 7）。按填法重建结构后整块
    * memcmp；指针字段取假回调记下的值对齐（它们指向调用方的栈数组），指针目标
    * 另行比对。 */
   {
      struct pan_wddm_queue_stream stream = {
         .stream_addr = 0x10000,   /* 开发板实测：队列提交的 dma 0x10000+24 */
         .queue_index = 0,
         .stream_size = 24,
      };
      struct pan_wddm_fence f = {
         .handle = 0x777,
         .cpu_va = (volatile uint64_t *)&paging_mem,
      };
      uint64_t v = 5;
      HANDLE rt = (HANDLE)(uintptr_t)0xABCD0001ull;   /* 组 1 的运行时句柄 */
      D3DDDICB_SUBMITCOMMAND want_sc;
      D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU want_wg;
      D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 want_sg;
      RKG_SUB_PRIV want_priv;
      unsigned s0 = fake.submit_cnt, wg0 = fake.wait_gpu, sg0 = fake.signal_gpu;

      /* 提交：一次 SubmitCommand，私有数据 336 字节整块 */
      CHECK(pan_wddm_kmod_group_submit(dev, group_h, 1, &stream) == 0);
      CHECK(fake.submit_cnt == s0 + 1);
      memset(&want_sc, 0, sizeof(want_sc));
      want_sc.Commands = stream.stream_addr;
      want_sc.CommandLength = stream.stream_size;
      want_sc.BroadcastContextCount = 1;
      want_sc.BroadcastContext[0] = rt;
      want_sc.pPrivateDriverData = fake.sc.pPrivateDriverData;
      want_sc.PrivateDriverDataSize = (UINT)sizeof(RKG_SUB_PRIV);
      CHECK(memcmp(&want_sc, &fake.sc, sizeof(want_sc)) == 0);
      memset(&want_priv, 0, sizeof(want_priv));
      want_priv.Magic = RKG_SUB_PRIV_MAGIC;
      want_priv.Version = (uint16_t)RKG_SUB_PRIV_VERSION;
      want_priv.QueueCount = 1;
      want_priv.Queues[0].QueueIndex = (uint8_t)stream.queue_index;
      want_priv.Queues[0].LatestFlush = 0;
      want_priv.Queues[0].StreamAddr = stream.stream_addr;
      want_priv.Queues[0].StreamSize = stream.stream_size;
      CHECK(fake.sc_priv_size == sizeof(RKG_SUB_PRIV));
      CHECK(memcmp(&want_priv, fake.sc_priv, sizeof(want_priv)) == 0);

      /* GPU 等：一次 WaitFromGpu，hContext 是运行时上下文句柄 */
      CHECK(pan_wddm_fence_wait_from_gpu(dev, group_h, 1, &f, &v) == 0);
      CHECK(fake.wait_gpu == wg0 + 1);
      memset(&want_wg, 0, sizeof(want_wg));
      want_wg.hContext = rt;
      want_wg.ObjectCount = 1;
      want_wg.ObjectHandleArray = fake.wg.ObjectHandleArray;
      want_wg.MonitoredFenceValueArray = fake.wg.MonitoredFenceValueArray;
      CHECK(memcmp(&want_wg, &fake.wg, sizeof(want_wg)) == 0);
      CHECK(fake.wait_gpu_count == 1 && fake.wait_gpu_handles[0] == 0x777 &&
            fake.wait_gpu_values[0] == 5);

      /* GPU 信号：单对象，上下文经广播数组携带（二版结构）。Flags 为 0：f 是按
       * 句柄与映射临时拼出的快照，不记账；已排队值的记账挂在对象上，别的对象在
       * 同一 CPU 映射上排过的值不算进来，系统不拒绝时不带标志 */
      CHECK(pan_wddm_fence_signal_from_gpu(dev, group_h, &f, 3) == 0);
      CHECK(fake.signal_gpu == sg0 + 1);
      memset(&want_sg, 0, sizeof(want_sg));
      want_sg.ObjectCount = 1;
      want_sg.ObjectHandleArray = fake.sg.ObjectHandleArray;
      want_sg.Flags.Value = 0x0;
      want_sg.BroadcastContextCount = 1;
      want_sg.BroadcastContextArray = fake.sg.BroadcastContextArray;
      want_sg.MonitoredFenceValueArray = fake.sg.MonitoredFenceValueArray;
      CHECK(memcmp(&want_sg, &fake.sg, sizeof(want_sg)) == 0);
      CHECK(fake.signal_ctx == rt);
      CHECK(fake.signal_handle == 0x777 && fake.signal_value == 3);
   }

   /* ---- 16. UMC-KMOD-HWQ：打开时的用例 ----
    * 另建一个设备（传输表复制回调传输的表、硬件队列五项换成假入口），状态直接
    * 置为打开。分页点的 GPU 等与上下文时间线屏障的信号都排在组的硬件队列上；
    * 未打开时的 WaitFromGpu / SignalFromGpu 一次都不调。自建 VM 与 BO，分页点
    * 由本批自己的 Map 给出（Map 回 12、MakeResident 回 0）。 */
   {
      struct pan_kmod_dev *dev_hwq;
      struct pan_kmod_vm *vm_hwq;
      struct pan_kmod_bo *bo_hwq;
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
      struct pan_wddm_fence pf2 = {0};
      struct pan_wddm_fence barrier_f = {
         .handle = 0x777,
         .cpu_va = (volatile uint64_t *)&paging_mem,
      };
      uint64_t pt2 = 0;
      uint32_t group_h2 = 0;
      unsigned wg0, sg0, wc0;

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
         pan_wddm_kmod_hw_sch_set(to_wddm_dev(dev_hwq), PAN_WDDM_HW_SCH_ENABLED);
         CHECK(pan_wddm_kmod_group_create(dev_hwq, &gp, &group_h2) == 0);
         CHECK(group_h2 != 0 && hwq.create_q == 1);
         CHECK(hwq.hwcontext == (uint64_t)group_h2);

         vm_hwq = pan_kmod_vm_create(dev_hwq, PAN_KMOD_VM_FLAG_TRACK_ACTIVITY, 0, 0);
         bo_hwq = vm_hwq ? pan_kmod_bo_alloc(dev_hwq, vm_hwq, 4096, 0) : NULL;
         CHECK(vm_hwq && bo_hwq);

         if (bo_hwq) {
            paging_mem = 0;
            fake.map_paging_fence = 12;
            fake.resident_paging_fence = 0;

            /* 16a. 分页点的 GPU 等排在队列上：对象 0x52、值 12（待同步点），
             *      队列句柄按 64 位原值传；未打开的 WaitFromGpu 不调 */
            op = map_op(bo_hwq, PAN_KMOD_VM_MAP_AUTO_VA, 4096);
            CHECK(pan_kmod_vm_bind(vm_hwq, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op,
                                   1) == 0);
            CHECK(pan_wddm_kmod_vm_paging_point(vm_hwq, &pf2, &pt2) == true &&
                  pt2 == 12);
            wg0 = fake.wait_gpu;
            CHECK(pan_wddm_fence_wait_from_gpu(dev_hwq, group_h2, 1, &pf2,
                                               &pt2) == 0);
            CHECK(fake.wait_gpu == wg0 && hwq.wait_q == 1);
            CHECK(hwq.wait_hhwqueue == FAKE_HWQUEUE64);
            CHECK(hwq.wq.hHwQueue == (D3DKMT_HANDLE)FAKE_HWQUEUE);
            CHECK(hwq.wq_count == 1 && hwq.wq_objects[0] == FAKE_HQUEUE_SYNC &&
                  hwq.wq_values[0] == 12);

            /* 16b. 上下文时间线屏障：信号排在队列上（一个广播队列、一个对象），
             *      CPU 等待仍在监视栅栏上；未打开的 SignalFromGpu 不调。
             *      Flags 为 0：屏障栅栏是不记账的快照，15f 在同一 CPU 映射上排过的
             *      值不算进来 */
            sg0 = fake.signal_gpu;
            wc0 = fake.wait_cpu;
            paging_mem = 0;
            CHECK(pan_wddm_fence_context_barrier(dev_hwq, group_h2, &barrier_f, 3,
                                                 OS_TIMEOUT_INFINITE) == 0);
            CHECK(fake.signal_gpu == sg0 && hwq.signal_q == 1);
            CHECK(hwq.signal_hhwqueue == FAKE_HWQUEUE64);
            CHECK(hwq.sq.BroadcastHwQueueCount == 1);
            CHECK(hwq.sq_queue == (D3DKMT_HANDLE)FAKE_HWQUEUE);
            CHECK(hwq.sq_object == 0x777 && hwq.sq_value == 3);
            CHECK(hwq.sq.Flags.Value == 0x0 && hwq.sq.Flags.AllowFenceRewind == 0u);
            CHECK(fake.wait_cpu == wc0 + 1);

            pan_kmod_bo_put(bo_hwq);
         }
         if (vm_hwq)
            pan_kmod_vm_destroy(vm_hwq);

         /* 16c. 拆组：先拆队列（64 位原值）、后拆上下文 */
         pan_wddm_kmod_group_destroy(dev_hwq, group_h2);
         CHECK(hwq.destroy_q == 1 && hwq.destroyed_q == FAKE_HWQUEUE64);
         pan_kmod_dev_destroy(dev_hwq);
      }
      paging_mem = 0;
      fake.map_paging_fence = 0;
   }

   /* 19. 两个线程同时首次映射同一 BO：映射锁让 Lock2 只做一次。先进 Lock2 的
    *     线程在回调里停住（见 race_hold），另一个线程这时报到并调映射入口，在
    *     映射锁上等；先到的线程写好缓存、放锁之后，它拿到缓存里的指针，不再
    *     Lock2。两个线程都拿到 lock_mem；Lock2 一次、Unlock2 零次，释放 BO 时
    *     Unlock2 一次配平。 */
   {
      struct pan_kmod_bo *rbo = pan_kmod_bo_alloc(dev, vm, 4096, 0);
      struct map_race_arg a[2];
      thrd_t t[2];
      unsigned lock0 = fake.lock_cnt, unlock0 = fake.unlock_cnt;

      CHECK(rbo != NULL);
      if (rbo) {
         race_lock2_in = 0;
         race_in_hook = 0;
         race_started = 0;
         race_need = 2;
         race_hold_lock2 = true;
         for (unsigned i = 0; i < 2; i++) {
            a[i] = (struct map_race_arg){ .bo = rbo };
            CHECK(thrd_create(&t[i], map_race_thread, &a[i]) == thrd_success);
         }
         for (unsigned i = 0; i < 2; i++)
            thrd_join(t[i], NULL);
         race_hold_lock2 = false;

         CHECK(race_started == 2);
         CHECK(race_lock2_in == 1);   /* 只有一个线程进了 Lock2 */
         CHECK(a[0].ptr == (void *)&lock_mem && a[1].ptr == (void *)&lock_mem);
         CHECK(fake.lock_cnt - lock0 == 1);
         CHECK(fake.unlock_cnt - unlock0 == 0);

         pan_kmod_bo_put(rbo);
         CHECK(fake.unlock_cnt - unlock0 == 1);
      }
   }

   /* 19b. 同一 BO 上让出与映射并发。BO 先映射一次（缓存里有指针），让出线程在
    *      映射锁里丢映射，停在 Unlock2 回调里（见 race_hold）；映射线程这时报到
    *      并调映射入口。映射锁让映射线程等到让出整段做完：它看到缓存已空、BO
    *      已让出，先收回再 Lock2，拿到的是新做的映射。判据：让出时 Lock2 次数
    *      未变（分配不带映射）；收回一次、Lock2 一次、Unlock2 一次；最后 BO
    *      不是已让出。没有映射锁时映射线程在 Unlock2 与清缓存之间取走已解除的
    *      旧指针，不收回、不 Lock2，BO 停在已让出。 */
   {
      struct pan_kmod_bo *rbo = pan_kmod_bo_alloc(dev, vm, 4096, 0);
      struct map_race_arg m;
      struct offer_race_arg o;
      thrd_t tm, to;

      CHECK(rbo != NULL);
      if (rbo) {
         unsigned lock0, unlock0, offer0, reclaim0;

         CHECK(pan_kmod_bo_mmap(rbo, 0, rbo->size, 0, 0, NULL) ==
               (void *)&lock_mem);
         fake.offer_mapped = false;
         fake.reclaim_hr = S_OK;
         fake.reclaim_result = 0;   /* D3DDDI_RECLAIM_RESULT_OK */
         fake.reclaim_fence = 0;
         lock0 = fake.lock_cnt;
         unlock0 = fake.unlock_cnt;
         offer0 = fake.offer_cnt;
         reclaim0 = fake.reclaim_cnt;

         race_unlock2_in = 0;
         race_in_hook = 0;
         race_started = 0;
         race_need = 1;
         race_hold_unlock2 = true;
         o = (struct offer_race_arg){ .dev = dev, .bo = rbo };
         m = (struct map_race_arg){ .bo = rbo, .after_hook = true };
         CHECK(thrd_create(&to, offer_race_thread, &o) == thrd_success);
         CHECK(thrd_create(&tm, map_race_thread, &m) == thrd_success);
         thrd_join(to, NULL);
         thrd_join(tm, NULL);
         race_hold_unlock2 = false;

         CHECK(race_in_hook == 1 && race_started == 1);
         CHECK(o.ok);
         CHECK(fake.offer_cnt - offer0 == 1);
         CHECK(fake.offer_lock_cnt == lock0);
         CHECK(fake.offer_unlock_cnt == unlock0 + 1);
         CHECK(fake.reclaim_cnt - reclaim0 == 1);
         CHECK(fake.lock_cnt - lock0 == 1);
         CHECK(fake.unlock_cnt - unlock0 == 1);
         CHECK(m.ptr == (void *)&lock_mem);
         /* 已经收回：再收回不调内核 */
         CHECK(pan_wddm_kmod_bo_reclaim(dev, rbo) == PAN_WDDM_KMOD_RECLAIM_OK);
         CHECK(fake.reclaim_cnt - reclaim0 == 1);

         pan_kmod_bo_put(rbo);
         CHECK(fake.unlock_cnt - unlock0 == 2);
      }
   }

   /* 20. 视频提交之前的分页同步（pan_wddm_kmod_video_submit）：分页点没有确认完成
    *     时不调 SubmitCommand。建一个视频命令缓冲（登记它的分页队列，之后才收记
    *     点）与一个视频上下文，把分页点经 pan_wddm_kmod_video_note_paging 记入。
    *     分页点取开发板内核日志的分页栅栏序号：待等 22342，已完成 22341。写表取
    *     解码单元 VDPU381 的 3088 字节表头。视频栅栏另给一块内存，不与分页栅栏
    *     共用。 */
   {
      struct pan_wddm_kmod_video_cmdbuf vcb;
      static UINT64 vfence_mem;
      const struct pan_wddm_fence vfence = {
         .handle = 0x999u, .cpu_va = (volatile uint64_t *)&vfence_mem,
      };
      const struct pan_wddm_fence pq_fence = {
         .handle = FAKE_HQUEUE_SYNC, .cpu_va = (volatile uint64_t *)&paging_mem,
      };
      RKG_VID_SUB_PRIV table;
      uint64_t hctx = 0, out_fence = 0;
      int32_t out_nt = -1;
      unsigned sub0, wg0, wc0;

      memset(&table, 0, sizeof(table));
      table.Magic = (uint32_t)RKG_VID_SUB_PRIV_MAGIC;
      table.Version = (uint16_t)RKG_VID_SUB_PRIV_VERSION;
      table.Unit = (uint16_t)RKG_VID_SUB_UNIT_VDPU381;

      fake.map_paging_fence = 0;
      fake.lock_cmdbuf = true;
      CHECK(pan_wddm_kmod_video_cmdbuf_create(dev, &vcb) == 0);
      fake.lock_cmdbuf = false;
      CHECK(pan_wddm_kmod_video_create_context_node(
               dev, 1, RKG_VID_SUB_UNIT_VDPU381, &hctx) == 0 && hctx != 0);

#define VIDEO_SUBMIT()                                                        \
   pan_wddm_kmod_video_submit(dev, hctx, vcb.gpu_va, vcb.size, &table,        \
                              (uint32_t)sizeof(table), &vfence, 5, &out_fence, \
                              &out_nt)

      /* 20a. 就绪：GPU 等待排上 → 正常提交，次序同改动前（先 GPU 等、后提交） */
      paging_mem = 22341;
      pan_wddm_kmod_video_note_paging(dev, &pq_fence, 22342);
      sub0 = fake.submit_cnt; wg0 = fake.wait_gpu; wc0 = fake.wait_cpu;
      CHECK(VIDEO_SUBMIT() == 0);
      CHECK(fake.wait_gpu == wg0 + 1 && fake.wait_gpu_count == 1 &&
            fake.wait_gpu_handles[0] == FAKE_HQUEUE_SYNC &&
            fake.wait_gpu_values[0] == 22342);
      CHECK(fake.submit_cnt == sub0 + 1 && fake.wait_cpu == wc0);
      CHECK(out_fence == 6 && out_nt == 0);

      /* 20b. GPU 等待排不上（回调失败），退回的 CPU 等待等到了点 → 分页已完成，
       *      正常提交 */
      fake.wait_gpu_hr = E_FAIL;
      fake.wait_cpu_store = 22342;
      sub0 = fake.submit_cnt; wc0 = fake.wait_cpu;
      CHECK(VIDEO_SUBMIT() == 0);
      CHECK(fake.wait_cpu == wc0 + 1 && fake.submit_cnt == sub0 + 1);
      fake.wait_cpu_store = 0;

      /* 之后的用例等一个新的点：上一个点已读到完成，提交前删除 */
      paging_mem = 22341;
      pan_wddm_kmod_video_note_paging(dev, &pq_fence, 22343);

      /* 20c. GPU 等待失败，CPU 等待也失败（回调回 E_FAIL）→ 不提交，回负值且不是
       *      -ENODEV（调用方按提交失败上报），*out_nt 为 0、*out_fence 不变。连续
       *      两次：原因行只在第一次写（看输出里 "CPU wait for paging fences
       *      failed" 只有一行） */
      fake.wait_cpu_hr = E_FAIL;
      for (unsigned k = 0; k < 2; k++) {
         sub0 = fake.submit_cnt;
         out_fence = 77;
         out_nt = -1;
         ret = VIDEO_SUBMIT();
         CHECK(ret < 0 && ret != -ENODEV);
         CHECK(fake.submit_cnt == sub0);
         CHECK(out_fence == 5 && out_nt == 0);
      }
      fake.wait_cpu_hr = S_OK;

      /* 20d. GPU 等待失败，CPU 等待到上限 250 ms 仍未到点 → 不提交，回 -ETIMEDOUT */
      fake.set_event = false;
      sub0 = fake.submit_cnt;
      ret = VIDEO_SUBMIT();
      CHECK(ret == -ETIMEDOUT);
      CHECK(fake.submit_cnt == sub0);
      fake.set_event = true;

      /* 20e. 没有确认完成的点留在表里：GPU 等待恢复后，下一次提交仍等 22343，
       *      然后正常提交 */
      fake.wait_gpu_hr = S_OK;
      sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
      CHECK(VIDEO_SUBMIT() == 0);
      CHECK(fake.wait_gpu == wg0 + 1 && fake.wait_gpu_values[0] == 22343);
      CHECK(fake.submit_cnt == sub0 + 1);

      /* 20f. 点已完成：不等，正常提交（记录删除） */
      paging_mem = 22343;
      sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
      CHECK(VIDEO_SUBMIT() == 0);
      CHECK(fake.wait_gpu == wg0 && fake.submit_cnt == sub0 + 1);

      /* 20g～20l：待等表记不下的点。表的容量是 32 个分页栅栏；另造 32 个栅栏
       * （句柄 0x7000 起，已完成值 100，待等 101）把表填满。 */
      static UINT64 fill_mem[PAN_WDDM_VIDEO_PAGING_MAX];
      static UINT64 extra_mem;
      struct pan_wddm_fence fill[PAN_WDDM_VIDEO_PAGING_MAX];

      for (uint32_t k = 0; k < PAN_WDDM_VIDEO_PAGING_MAX; k++) {
         fill_mem[k] = 100;
         fill[k] = (struct pan_wddm_fence){
            .handle = 0x7000u + k, .cpu_va = (volatile uint64_t *)&fill_mem[k],
         };
         pan_wddm_kmod_video_note_paging(dev, &fill[k], 101);
      }

      /* 20g. 表满而有一条已完成：先删已完成的记录再记，不当场等。提交时 GPU 等齐
       *      32 个栅栏后正常提交。 */
      const struct pan_wddm_fence extra = {
         .handle = 0x7100u, .cpu_va = (volatile uint64_t *)&extra_mem,
      };
      fill_mem[0] = 101;
      extra_mem = 0;
      wc0 = fake.wait_cpu;
      pan_wddm_kmod_video_note_paging(dev, &extra, 5);
      CHECK(fake.wait_cpu == wc0);
      sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
      CHECK(VIDEO_SUBMIT() == 0);
      CHECK(fake.wait_gpu == wg0 + 1 &&
            fake.wait_gpu_count == PAN_WDDM_VIDEO_PAGING_MAX);
      CHECK(fake.submit_cnt == sub0 + 1);

      /* 20h. 表满且没有已完成的记录：新点记为溢出点（挂在命令缓冲的分页队列项上），
       *      不当场等。新点用分页队列的栅栏（已完成 22343，待等 22344）。提交时
       *      表里 32 条与溢出点一起 GPU 等，分两批（32 + 1）；溢出点读到已完成
       *      之后清掉，下一次只等表里的 32 条。 */
      wc0 = fake.wait_cpu;
      pan_wddm_kmod_video_note_paging(dev, &pq_fence, 22344);
      CHECK(fake.wait_cpu == wc0);
      sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
      CHECK(VIDEO_SUBMIT() == 0);
      CHECK(fake.wait_gpu == wg0 + 2 && fake.wait_gpu_count == 1 &&
            fake.wait_gpu_handles[0] == FAKE_HQUEUE_SYNC &&
            fake.wait_gpu_values[0] == 22344);
      CHECK(fake.submit_cnt == sub0 + 1 && fake.wait_cpu == wc0);
      paging_mem = 22344;
      wg0 = fake.wait_gpu;
      CHECK(VIDEO_SUBMIT() == 0);
      CHECK(fake.wait_gpu == wg0 + 1 &&
            fake.wait_gpu_count == PAN_WDDM_VIDEO_PAGING_MAX);

      /* 20i. 再建一个视频命令缓冲：本设备有两个溢出槽。另造 4 个栅栏（句柄
       *      0x7200 起，已完成值 0）。
       *      · 0x7200 点 1、0x7201 点 1 → 各占一槽；0x7200 再交点 3 → 并入同一槽；
       *        提交时 GPU 等 32 + 2，第二批里 0x7200 等 3。
       *      · 0x7200 到点 3 后交 0x7202 点 1 → 换掉已完成的那一槽；第二批等
       *        0x7201 与 0x7202，不再等 0x7200。
       *      · 再交 0x7203 点 1：两槽都被未完成的栅栏占着 → 按设备丢失处理，提交回
       *        -ENODEV，不等、不提交，*out_nt 为 0、*out_fence 不变。之后点全部完成、
       *        拆掉第二个命令缓冲，仍回 -ENODEV（不出现拒绝一次后放行）。 */
      static UINT64 ov_mem[4];
      struct pan_wddm_fence ov[4];
      struct pan_wddm_kmod_video_cmdbuf vcb2;

      for (uint32_t k = 0; k < 4; k++) {
         ov_mem[k] = 0;
         ov[k] = (struct pan_wddm_fence){
            .handle = 0x7200u + k, .cpu_va = (volatile uint64_t *)&ov_mem[k],
         };
      }
      fake.lock_cmdbuf = true;
      CHECK(pan_wddm_kmod_video_cmdbuf_create(dev, &vcb2) == 0);
      fake.lock_cmdbuf = false;
      wc0 = fake.wait_cpu;
      pan_wddm_kmod_video_note_paging(dev, &ov[0], 1);
      pan_wddm_kmod_video_note_paging(dev, &ov[1], 1);
      pan_wddm_kmod_video_note_paging(dev, &ov[0], 3);
      CHECK(fake.wait_cpu == wc0);
      sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
      CHECK(VIDEO_SUBMIT() == 0);
      CHECK(fake.wait_gpu == wg0 + 2 && fake.wait_gpu_count == 2);
      CHECK((fake.wait_gpu_handles[0] == 0x7200u && fake.wait_gpu_values[0] == 3 &&
             fake.wait_gpu_handles[1] == 0x7201u && fake.wait_gpu_values[1] == 1) ||
            (fake.wait_gpu_handles[1] == 0x7200u && fake.wait_gpu_values[1] == 3 &&
             fake.wait_gpu_handles[0] == 0x7201u && fake.wait_gpu_values[0] == 1));
      CHECK(fake.submit_cnt == sub0 + 1);

      ov_mem[0] = 3;
      pan_wddm_kmod_video_note_paging(dev, &ov[2], 1);
      sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
      CHECK(VIDEO_SUBMIT() == 0);
      CHECK(fake.wait_gpu == wg0 + 2 && fake.wait_gpu_count == 2);
      CHECK(fake.wait_gpu_handles[0] != 0x7200u &&
            fake.wait_gpu_handles[1] != 0x7200u &&
            (fake.wait_gpu_handles[0] == 0x7202u ||
             fake.wait_gpu_handles[1] == 0x7202u));
      CHECK(fake.submit_cnt == sub0 + 1);

      pan_wddm_kmod_video_note_paging(dev, &ov[3], 1);
      CHECK(fake.wait_cpu == wc0);
      sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
      out_fence = 77;
      out_nt = -1;
      CHECK(VIDEO_SUBMIT() == -ENODEV);
      CHECK(fake.submit_cnt == sub0 && fake.wait_gpu == wg0);
      CHECK(out_fence == 5 && out_nt == 0);

      for (uint32_t k = 0; k < PAN_WDDM_VIDEO_PAGING_MAX; k++)
         fill_mem[k] = 101;
      for (uint32_t k = 0; k < 4; k++)
         ov_mem[k] = 3;
      extra_mem = 5;
      CHECK(VIDEO_SUBMIT() == -ENODEV && fake.submit_cnt == sub0);
      pan_wddm_kmod_video_cmdbuf_destroy(dev, &vcb2);
      CHECK(VIDEO_SUBMIT() == -ENODEV && fake.submit_cnt == sub0);

      /* 20j. 拆掉本设备最后一个视频命令缓冲：记录、溢出点与设备丢失记号一起清除
       *      （此时本设备没有视频提交）。重建之后正常提交。 */
      pan_wddm_kmod_video_cmdbuf_destroy(dev, &vcb);
      fake.lock_cmdbuf = true;
      CHECK(pan_wddm_kmod_video_cmdbuf_create(dev, &vcb) == 0);
      fake.lock_cmdbuf = false;
      sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
      CHECK(VIDEO_SUBMIT() == 0);
      CHECK(fake.submit_cnt == sub0 + 1 && fake.wait_gpu == wg0);

      /* 20k. 栅栏没有句柄：这个点无从等待 → 按设备丢失处理，提交回 -ENODEV，不当场
       *      等。 */
      {
         const struct pan_wddm_fence no_handle = {
            .handle = 0u, .cpu_va = (volatile uint64_t *)&extra_mem,
         };

         wc0 = fake.wait_cpu;
         pan_wddm_kmod_video_note_paging(dev, &no_handle, 9);
         CHECK(fake.wait_cpu == wc0);
         sub0 = fake.submit_cnt;
         CHECK(VIDEO_SUBMIT() == -ENODEV && fake.submit_cnt == sub0);
      }

      /* 20l. 进程 VM 拆除之前删掉它的分页栅栏（句柄 0x7300，已完成 0，待等 1）：
       *      表里的记录与溢出点都删掉，此后的提交不再读它的已完成值映射。先拆掉
       *      重建命令缓冲清掉 20k 的记号。 */
      {
         static UINT64 vm_mem;
         const struct pan_wddm_fence vm_fence = {
            .handle = 0x7300u, .cpu_va = (volatile uint64_t *)&vm_mem,
         };

         pan_wddm_kmod_video_cmdbuf_destroy(dev, &vcb);
         fake.lock_cmdbuf = true;
         CHECK(pan_wddm_kmod_video_cmdbuf_create(dev, &vcb) == 0);
         fake.lock_cmdbuf = false;
         vm_mem = 0;

         /* 表里的记录 */
         pan_wddm_kmod_video_note_paging(dev, &vm_fence, 1);
         pan_wddm_kmod_video_forget_paging_fence(dev, 0x7300u);
         sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
         CHECK(VIDEO_SUBMIT() == 0);
         CHECK(fake.submit_cnt == sub0 + 1 && fake.wait_gpu == wg0);

         /* 溢出点：先用 32 个未完成的栅栏填满表 */
         for (uint32_t k = 0; k < PAN_WDDM_VIDEO_PAGING_MAX; k++) {
            fill_mem[k] = 100;
            pan_wddm_kmod_video_note_paging(dev, &fill[k], 101);
         }
         pan_wddm_kmod_video_note_paging(dev, &vm_fence, 1);
         pan_wddm_kmod_video_forget_paging_fence(dev, 0x7300u);
         sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
         CHECK(VIDEO_SUBMIT() == 0);
         CHECK(fake.wait_gpu == wg0 + 1 &&
               fake.wait_gpu_count == PAN_WDDM_VIDEO_PAGING_MAX);
         CHECK(fake.submit_cnt == sub0 + 1);
         for (uint32_t k = 0; k < PAN_WDDM_VIDEO_PAGING_MAX; k++)
            fill_mem[k] = 101;
      }

      /* 20m～20o：32 位视频映射（pan_wddm_kmod_video_map）的分页点。分配句柄
       * 0x4321 不受驻留管理（不钉住、没有再驻留的点），假 Map 回地址
       * FAKE_AUTO_VA 与 fake.map_paging_fence。 */
      {
         struct pan_wddm_kmod_video_map_result mr;
         uint64_t t0, waited_ms;

         /* 20m. 待等表满（32 个未完成的栅栏）：映射的点记为溢出点，映射成功，不
          *      调 CPU 等待。提交时 GPU 等 32 + 1，第二批是分页队列栅栏的 22345。 */
         for (uint32_t k = 0; k < PAN_WDDM_VIDEO_PAGING_MAX; k++) {
            fill_mem[k] = 100;
            pan_wddm_kmod_video_note_paging(dev, &fill[k], 101);
         }
         paging_mem = 22344;
         fake.map_paging_fence = 22345;
         wc0 = fake.wait_cpu;
         CHECK(pan_wddm_kmod_video_map(dev, 0x4321u, 4096, vcb.paging_queue,
                                       vcb.sync_object, &mr) == 0);
         CHECK(mr.gpu_va == FAKE_AUTO_VA && fake.wait_cpu == wc0);
         sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
         CHECK(VIDEO_SUBMIT() == 0);
         CHECK(fake.wait_gpu == wg0 + 2 && fake.wait_gpu_count == 1 &&
               fake.wait_gpu_handles[0] == FAKE_HQUEUE_SYNC &&
               fake.wait_gpu_values[0] == 22345);
         CHECK(fake.submit_cnt == sub0 + 1 && fake.wait_cpu == wc0);
         paging_mem = 22345;
         pan_wddm_kmod_video_unmap(dev, mr.gpu_va, 4096, vcb.paging_queue);

         /* 20n. 待等表满，本设备唯一的溢出槽被另一个未完成的栅栏（0x7200 点 1）
          *      占着：映射的点无从确认 → 本设备记上设备丢失，映射失败（回 -1、
          *      地址为 0），不调 CPU 等待；此后提交回 -ENODEV、不提交。 */
         ov_mem[0] = 0;
         pan_wddm_kmod_video_note_paging(dev, &ov[0], 1);
         fake.map_paging_fence = 22346;
         wc0 = fake.wait_cpu;
         CHECK(pan_wddm_kmod_video_map(dev, 0x4321u, 4096, vcb.paging_queue,
                                       vcb.sync_object, &mr) == -1);
         CHECK(mr.gpu_va == 0 && fake.wait_cpu == wc0);
         sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
         CHECK(VIDEO_SUBMIT() == -ENODEV);
         CHECK(fake.submit_cnt == sub0 && fake.wait_gpu == wg0);

         /* 清掉记号：点全部完成，拆掉重建命令缓冲 */
         for (uint32_t k = 0; k < PAN_WDDM_VIDEO_PAGING_MAX; k++)
            fill_mem[k] = 101;
         ov_mem[0] = 1;
         paging_mem = 22346;
         pan_wddm_kmod_video_cmdbuf_destroy(dev, &vcb);
         fake.lock_cmdbuf = true;
         CHECK(pan_wddm_kmod_video_cmdbuf_create(dev, &vcb) == 0);
         fake.lock_cmdbuf = false;

         /* 20o. sync_object 不是本设备登记的分页队列（0x9999，分页队列表满时建的
          *      命令缓冲就是这样）：映射在返回之前 CPU 等点 7，等待带异步事件、
          *      有上限。
          *      · 事件置位 → 映射成功，CPU 等待调一次，等的值是 7；
          *      · 事件不置位 → 约 250 ms 后超时，映射失败、地址为 0（上限 2 s 内
          *        返回即证明不是无限等）；
          *      · sync_object 为 0 而映射有分页点 → 映射失败，不等。 */
         fake.map_paging_fence = 7;
         wc0 = fake.wait_cpu;
         CHECK(pan_wddm_kmod_video_map(dev, 0x4321u, 4096, vcb.paging_queue,
                                       0x9999u, &mr) == 0);
         CHECK(mr.gpu_va == FAKE_AUTO_VA && fake.wait_cpu == wc0 + 1 &&
               fake.wait_cpu_value == 7);
         pan_wddm_kmod_video_unmap(dev, mr.gpu_va, 4096, vcb.paging_queue);

         fake.set_event = false;
         wc0 = fake.wait_cpu;
         t0 = os_time_get_nano();
         CHECK(pan_wddm_kmod_video_map(dev, 0x4321u, 4096, vcb.paging_queue,
                                       0x9999u, &mr) == -1);
         waited_ms = (os_time_get_nano() - t0) / 1000000u;
         CHECK(mr.gpu_va == 0 && fake.wait_cpu == wc0 + 1);
         CHECK(waited_ms >= PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS - 20u &&
               waited_ms < 2000u);
         fake.set_event = true;

         wc0 = fake.wait_cpu;
         CHECK(pan_wddm_kmod_video_map(dev, 0x4321u, 4096, vcb.paging_queue, 0u,
                                       &mr) == -1);
         CHECK(mr.gpu_va == 0 && fake.wait_cpu == wc0);

         /* 失败的映射没有留下登记：同一地址可以再映射 */
         fake.map_paging_fence = 0;
         CHECK(pan_wddm_kmod_video_map(dev, 0x4321u, 4096, vcb.paging_queue,
                                       vcb.sync_object, &mr) == 0);
         CHECK(mr.gpu_va == FAKE_AUTO_VA);
         pan_wddm_kmod_video_unmap(dev, mr.gpu_va, 4096, vcb.paging_queue);
         sub0 = fake.submit_cnt;
         CHECK(VIDEO_SUBMIT() == 0 && fake.submit_cnt == sub0 + 1);
      }

      /* 20s. 同时活着的 32 位视频映射没有固定项数上限；解映射按登记带回的分配
       *      句柄解除钉住；登记失败时映射回滚。分配取受驻留管理的借来分配（每次
       *      视频映射钉住、解映射解除钉住），句柄取开发板实测的 0x80002540 并按
       *      0x40 递增，大小取开发板实测的 640×480 NV12 一份 589824 字节；假 Map
       *      从开发板实测的首块 0x10200000 起按页紧排给地址。
       *      · 70 块全部映射成功、地址各不相同、每块钉住计数为 1；
       *      · 按地址逆序解映射 70 块：每块解完钉住计数回 0，前一块仍为 1，每次
       *        释放的是这一块的地址与字节数；同一地址再解映射一次不释放；
       *      · 登记表扩容失败（表空时第 1 次扩容成功、满 32 项时第 2 次扩容失败）：
       *        第 33 次映射回 -1、地址为 0，释放的是刚映射的地址，钉住计数回 0，
       *        写一行原因（records=32，第 1 次）；这一地址随后解映射不释放（没有
       *        登记）；同一原因第 2 次照样回滚、原因行限频不写；其余 32 块正常
       *        解映射；
       *      · 设备销毁时摘掉本设备的登记：只删簿记，不释放、不解除钉住。 */
      {
         struct pan_wddm_kmod_dev *wdev = to_wddm_dev(dev);
         enum { VN = 70 };
         const uint64_t vsize = 589824;
         struct pan_kmod_bo *vbo[VN];
         uint64_t vva[VN];
         struct pan_wddm_kmod_video_map_result mr;
         struct pan_kmod_vm_op vop;
         bool all = true;
         unsigned free0, lines;

         fake.map_paging_fence = 0;
         fake.resident_paging_fence = 0;
         for (uint32_t i = 0; i < VN; i++) {
            vbo[i] = pan_kmod_bo_import_wddm(dev, 0x80002540u + i * 0x40u, vsize,
                                             false, NULL, 0);
            all &= vbo[i] != NULL;
            if (vbo[i] != NULL) {
               vop = map_op(vbo[i], 0x60000000ull + i * 0x100000ull, vsize);
               all &= pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &vop,
                                       1) == 0;
            }
         }
         CHECK(all);

         if (all) {
            fake.map_auto_next = 0x10200000ull;
            for (uint32_t i = 0; i < VN; i++) {
               all &= pan_wddm_kmod_video_map(dev, 0x80002540u + i * 0x40u,
                                              vsize, vcb.paging_queue,
                                              vcb.sync_object, &mr) == 0;
               vva[i] = mr.gpu_va;
               all &= vva[i] == 0x10200000ull + i * vsize;
               all &= resid_pins_of(wdev, 0x80002540u + i * 0x40u) == 1;
            }
            CHECK(all);   /* 70 块全部映射、地址紧排、各钉住一次 */

            all = true;
            for (uint32_t k = 0; k < VN; k++) {
               const uint32_t i = VN - 1 - k;

               free0 = fake.free_cnt;
               pan_wddm_kmod_video_unmap(dev, vva[i], vsize, vcb.paging_queue);
               all &= fake.free_cnt == free0 + 1 && fake.free_base == vva[i] &&
                      fake.free_size == vsize;
               all &= resid_pins_of(wdev, 0x80002540u + i * 0x40u) == 0;
               if (i > 0)
                  all &= resid_pins_of(wdev, 0x80002540u + (i - 1) * 0x40u) == 1;
            }
            CHECK(all);   /* 逆序解映射：各自解除钉住、释放自己的地址 */

            /* 原因行按次数限频（第 1、10 次与 100 的倍数次写），前面各组也走过
             * 这一路，这里只核对没有释放 */
            free0 = fake.free_cnt;
            pan_wddm_kmod_video_unmap(dev, vva[VN - 1], vsize, vcb.paging_queue);
            CHECK(fake.free_cnt == free0);
            CHECK(resid_pins_of(wdev, 0x80002540u + (VN - 1) * 0x40u) == 0);

            /* 扩容失败：表已摘空、内存已释放，第 1 次扩容（32 项）成功，第 2 次
             * 失败 */
            grow_calls = 0;
            grow_fail_at = 2;
            CHECK(pan_wddm_kmod_video_set_va_grow(grow_count_fail) == NULL);
            fake.map_auto_next = 0x10200000ull;
            all = true;
            for (uint32_t i = 0; i < 32; i++) {
               all &= pan_wddm_kmod_video_map(dev, 0x80002540u + i * 0x40u,
                                              vsize, vcb.paging_queue,
                                              vcb.sync_object, &mr) == 0;
               vva[i] = mr.gpu_va;
            }
            CHECK(all && grow_calls == 1);
            {
               const uint64_t want_va = fake.map_auto_next;
               const uint32_t h33 = 0x80002540u + 32 * 0x40u;

               free0 = fake.free_cnt;
               CHECK(stderr_capture_begin());
               CHECK(pan_wddm_kmod_video_map(dev, h33, vsize, vcb.paging_queue,
                                             vcb.sync_object, &mr) == -1);
               lines = stderr_capture_end(
                  "cannot record the mapping, out of memory (object=video map "
                  "field=VirtualAddress value=0x11400000 allocation=0x80002D40 "
                  "size=589824 records=32) (1 times)");
               CHECK(lines == 1);
               CHECK(mr.gpu_va == 0 && grow_calls == 2);
               CHECK(want_va == 0x11400000ull);
               CHECK(fake.free_cnt == free0 + 1 && fake.free_base == want_va &&
                     fake.free_size == vsize);
               CHECK(resid_pins_of(wdev, h33) == 0);

               /* 回滚的地址没有登记：解映射被拒、不释放 */
               free0 = fake.free_cnt;
               pan_wddm_kmod_video_unmap(dev, want_va, vsize, vcb.paging_queue);
               CHECK(fake.free_cnt == free0);

               /* 同一原因第 2 次：照样回滚（释放刚映射的地址、解除钉住），原因行
                * 按次数限频不写（第 1、10 次与 100 的倍数次才写） */
               grow_fail_at = grow_calls + 1u;
               free0 = fake.free_cnt;
               CHECK(stderr_capture_begin());
               CHECK(pan_wddm_kmod_video_map(dev, h33, vsize, vcb.paging_queue,
                                             vcb.sync_object, &mr) == -1);
               lines = stderr_capture_end("cannot record the mapping");
               CHECK(lines == 0);
               CHECK(mr.gpu_va == 0 && grow_calls == 3);
               CHECK(fake.free_cnt == free0 + 1 && fake.free_size == vsize);
               CHECK(resid_pins_of(wdev, h33) == 0);
            }
            CHECK(pan_wddm_kmod_video_set_va_grow(NULL) == grow_count_fail);

            all = true;
            for (uint32_t i = 0; i < 32; i++) {
               free0 = fake.free_cnt;
               pan_wddm_kmod_video_unmap(dev, vva[i], vsize, vcb.paging_queue);
               all &= fake.free_cnt == free0 + 1 && fake.free_base == vva[i];
               all &= resid_pins_of(wdev, 0x80002540u + i * 0x40u) == 0;
            }
            CHECK(all);

            /* 设备销毁时摘掉本设备的登记（pan_wddm_kmod_video_dev_destroyed，
             * wddm_dev_destroy 在设备内存释放之前调它）：映射两块不解映射，直接调
             * 这一入口。回 2、写一行原因；只删簿记：不释放地址、钉住计数不变（钉住
             * 随设备的驻留管理一起释放）。此后这两个起点解映射按"没有登记"拒绝，
             * 不释放、不解除钉住；再调一次回 0、不写。最后由本用例自己解除钉住，
             * 后面各组照旧。 */
            fake.map_auto_next = 0x10200000ull;
            all = true;
            for (uint32_t i = 0; i < 2; i++) {
               all &= pan_wddm_kmod_video_map(dev, 0x80002540u + i * 0x40u,
                                              vsize, vcb.paging_queue,
                                              vcb.sync_object, &mr) == 0;
               vva[i] = mr.gpu_va;
            }
            CHECK(all);
            free0 = fake.free_cnt;
            CHECK(stderr_capture_begin());
            CHECK(pan_wddm_kmod_video_dev_destroyed(dev) == 2);
            lines = stderr_capture_end(
               "device destroyed with 2 live 32-bit video mapping(s) still "
               "recorded");
            CHECK(lines == 1);
            CHECK(fake.free_cnt == free0);
            CHECK(resid_pins_of(wdev, 0x80002540u) == 1 &&
                  resid_pins_of(wdev, 0x80002580u) == 1);
            for (uint32_t i = 0; i < 2; i++)
               pan_wddm_kmod_video_unmap(dev, vva[i], vsize, vcb.paging_queue);
            CHECK(fake.free_cnt == free0);
            CHECK(resid_pins_of(wdev, 0x80002540u) == 1 &&
                  resid_pins_of(wdev, 0x80002580u) == 1);
            CHECK(stderr_capture_begin());
            CHECK(pan_wddm_kmod_video_dev_destroyed(dev) == 0);
            lines = stderr_capture_end("device destroyed with");
            CHECK(lines == 0);
            pan_wddm_kmod_resid_unpin(dev, 0x80002540u);
            pan_wddm_kmod_resid_unpin(dev, 0x80002580u);
            CHECK(resid_pins_of(wdev, 0x80002540u) == 0 &&
                  resid_pins_of(wdev, 0x80002580u) == 0);
            fake.map_auto_next = 0;
         }

         for (uint32_t i = 0; i < VN; i++) {
            if (vbo[i] != NULL)
               pan_kmod_bo_put(vbo[i]);
         }
      }

      /* 20p～20r：建视频命令缓冲时它自身映射的分页点（假 Map 回
       * fake.map_paging_fence）。建命令缓冲不再当场无上限 CPU 等。失败时的回滚
       * 按计数核对：建与拆分页队列、建与销毁分配（next_alloc 与 dealloc_cnt）、
       * Lock2 与 Unlock2 各自配平，出参清零。 */
      {
         struct pan_wddm_kmod_video_cmdbuf extra_cb, fill_cb[63];
         unsigned cpq0, dpq0, dal0, lk0, ulk0;
         UINT64 nal0;
         uint64_t t0, waited_ms;

#define CMDBUF_SNAP()                                                         \
   do {                                                                       \
      cpq0 = fake.create_pq; dpq0 = fake.destroy_pq;                          \
      nal0 = fake.next_alloc; dal0 = fake.dealloc_cnt;                        \
      lk0 = fake.lock_cnt; ulk0 = fake.unlock_cnt;                            \
   } while (0)
#define CMDBUF_ROLLED_BACK(cb)                                                \
   (fake.create_pq == cpq0 + 1 && fake.destroy_pq == dpq0 + 1 &&              \
    fake.next_alloc == nal0 + 1 && fake.dealloc_cnt == dal0 + 1 &&            \
    fake.lock_cnt - lk0 == fake.unlock_cnt - ulk0 &&                          \
    (cb).paging_queue == 0 && (cb).sync_object == 0 &&                        \
    (cb).allocation == 0 && (cb).gpu_va == 0 && (cb).cpu == NULL &&           \
    (cb).size == 0)

         /* 20p. 正常路径：分页队列登记上，命令缓冲的点（22350，已完成 22346）记进
          *      待等表，建命令缓冲不调 CPU 等待；下一次提交 GPU 等这个点，点完成之后
          *      不再等。 */
         paging_mem = 22346;
         fake.map_paging_fence = 22350;
         wc0 = fake.wait_cpu;
         fake.lock_cmdbuf = true;
         CHECK(pan_wddm_kmod_video_cmdbuf_create(dev, &extra_cb) == 0);
         fake.lock_cmdbuf = false;
         CHECK(fake.wait_cpu == wc0 && extra_cb.cpu != NULL &&
               extra_cb.gpu_va == FAKE_AUTO_VA);
         sub0 = fake.submit_cnt; wg0 = fake.wait_gpu;
         CHECK(VIDEO_SUBMIT() == 0);
         CHECK(fake.wait_gpu == wg0 + 1 && fake.wait_gpu_count == 1 &&
               fake.wait_gpu_handles[0] == FAKE_HQUEUE_SYNC &&
               fake.wait_gpu_values[0] == 22350);
         CHECK(fake.submit_cnt == sub0 + 1 && fake.wait_cpu == wc0);
         paging_mem = 22350;
         wg0 = fake.wait_gpu;
         CHECK(VIDEO_SUBMIT() == 0 && fake.wait_gpu == wg0);
         pan_wddm_kmod_video_cmdbuf_destroy(dev, &extra_cb);

         /* 20q. 分页队列没有同步对象（hSyncObject 为 0）而映射有分页点：没有可等的
          *      对象，建命令缓冲失败，不调 CPU 等待，已建的对象全部回滚。 */
         fake.pq_no_sync = true;
         fake.map_paging_fence = 22351;
         wc0 = fake.wait_cpu;
         CMDBUF_SNAP();
         CHECK(pan_wddm_kmod_video_cmdbuf_create(dev, &extra_cb) == -1);
         CHECK(fake.wait_cpu == wc0 && CMDBUF_ROLLED_BACK(extra_cb));
         fake.pq_no_sync = false;

         /* 20r. 分页队列表满（本设备已有 vcb，再建 63 个、同步对象 0x8000 起，点
          *      为 0）：新命令缓冲的分页队列没有登记，它的点（22351，已完成 22350）
          *      在建命令缓冲时 CPU 等，带异步事件、上限 250 ms。
          *      · CPU 等待回 E_FAIL → 建命令缓冲失败并回滚；
          *      · 事件不置位 → 约 250 ms 后超时，建命令缓冲失败并回滚（2 s 内返回
          *        即证明不是无限等）；
          *      · 事件置位 → 建成，CPU 等待调一次、等的值是 22351。
          *      拆掉 63 个之后表有空位，再建时点记进待等表、不调 CPU 等待。 */
         fake.map_paging_fence = 0;
         fake.pq_sync_next = 0x8000u;
         fake.lock_cmdbuf = true;
         for (uint32_t k = 0; k < 63u; k++)
            CHECK(pan_wddm_kmod_video_cmdbuf_create(dev, &fill_cb[k]) == 0);
         fake.map_paging_fence = 22351;

         fake.wait_cpu_hr = E_FAIL;
         wc0 = fake.wait_cpu;
         CMDBUF_SNAP();
         CHECK(pan_wddm_kmod_video_cmdbuf_create(dev, &extra_cb) == -1);
         CHECK(fake.wait_cpu == wc0 + 1 && fake.wait_cpu_value == 22351);
         CHECK(CMDBUF_ROLLED_BACK(extra_cb));
         fake.wait_cpu_hr = S_OK;

         fake.set_event = false;
         wc0 = fake.wait_cpu;
         CMDBUF_SNAP();
         t0 = os_time_get_nano();
         CHECK(pan_wddm_kmod_video_cmdbuf_create(dev, &extra_cb) == -1);
         waited_ms = (os_time_get_nano() - t0) / 1000000u;
         CHECK(fake.wait_cpu == wc0 + 1 && CMDBUF_ROLLED_BACK(extra_cb));
         CHECK(waited_ms >= PAN_WDDM_VIDEO_PAGING_CPU_WAIT_MS - 20u &&
               waited_ms < 2000u);
         fake.set_event = true;

         wc0 = fake.wait_cpu;
         CHECK(pan_wddm_kmod_video_cmdbuf_create(dev, &extra_cb) == 0);
         CHECK(fake.wait_cpu == wc0 + 1 && fake.wait_cpu_value == 22351 &&
               extra_cb.cpu != NULL);
         pan_wddm_kmod_video_cmdbuf_destroy(dev, &extra_cb);

         for (uint32_t k = 0; k < 63u; k++)
            pan_wddm_kmod_video_cmdbuf_destroy(dev, &fill_cb[k]);
         fake.pq_sync_next = 0;
         wc0 = fake.wait_cpu;
         CHECK(pan_wddm_kmod_video_cmdbuf_create(dev, &extra_cb) == 0);
         CHECK(fake.wait_cpu == wc0);
         fake.lock_cmdbuf = false;
         paging_mem = 22351;
         sub0 = fake.submit_cnt;
         CHECK(VIDEO_SUBMIT() == 0 && fake.submit_cnt == sub0 + 1);
         pan_wddm_kmod_video_cmdbuf_destroy(dev, &extra_cb);
         fake.map_paging_fence = 0;
#undef CMDBUF_ROLLED_BACK
#undef CMDBUF_SNAP
      }
#undef VIDEO_SUBMIT

      /* 拆：汇总行写出 not-submitted=8（20c 两次、20d 一次、20i 三次、20k 一次、
       * 20n 一次） */
      pan_wddm_kmod_video_destroy_context(dev, hctx);
      pan_wddm_kmod_video_cmdbuf_destroy(dev, &vcb);
      paging_mem = 0;
   }

   /* 12. 组毁 / BO 放 / VM 毁 / dev 拆（拆序同 gallium） */
   pan_wddm_kmod_group_destroy(dev, group_h);
   pan_kmod_bo_put(bo);
   pan_kmod_vm_destroy(vm);
   pan_kmod_dev_destroy(dev);
   pan_wddm_xport_d3dddi_ctx_free(xctx);

   /* 15.：设备移除后 CPU 等待不挂死。用新建的设备（移除标志不清，
    *     不能和上面的用例共用）。开发板原值：探针在点 0x4f8 前等（栅栏句柄
    *     0x40000780 停在 0x4f7），dwm 拆上下文在点 0x272d 前等（句柄 0x400046c0
    *     停在 0x272a）；两处等待登记都回成功、事件不再置位；建分配回
    *     D3DDDIERR_DEVICEREMOVED（日志里折成 0xC00002B6，size 65536）
 */
   {
      const HRESULT hr_removed = MAKE_HRESULT(1, 0x876, 2160);
      struct pan_wddm_fence probe_f = {
         .handle = 0x40000780,
         .cpu_va = (volatile uint64_t *)&paging_mem,
      };
      struct pan_wddm_fence dwm_f = {
         .handle = 0x400046c0,
         .cpu_va = (volatile uint64_t *)&paging_mem,
      };
      struct pan_kmod_dev *dev2;
      void *xctx2 = NULL;
      uint64_t t0, ms;
      unsigned w0, e0;

      fake.hr = S_OK;
      fake.set_event = false;   /* 开发板的样子：登记成功，事件不置位 */
      dev2 = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &xctx2, 0, NULL);
      CHECK(dev2 && !pan_wddm_kmod_dev_is_removed(dev2));

      /* 15a. 设备还在：250 ms 的等待到点回 -ETIMEDOUT（不多等），分段时问过
       *      设备（100 + 100 + 50 ms 三段，三次 Escape），标志不置位 */
      paging_mem = 0x4f7;
      e0 = fake.escapes;
      w0 = fake.wait_cpu;
      t0 = os_time_get_nano();
      CHECK(pan_wddm_fence_wait_from_cpu(dev2, 1, &probe_f,
                                         (uint64_t[]){ 0x4f8 }, false,
                                         t0 + 250ull * 1000 * 1000) == -ETIMEDOUT);
      ms = (os_time_get_nano() - t0) / 1000000;
      CHECK(ms >= 240 && ms < 1000);
      CHECK(fake.wait_cpu == w0 + 1 && fake.escapes >= e0 + 2);
      CHECK(!pan_wddm_kmod_dev_is_removed(dev2));

      /* 15b. 登记之后栅栏到点、事件却没置位：第一段到点复查栅栏回成功，不问设备 */
      fake.wait_cpu_store = 0x4f8;
      e0 = fake.escapes;
      w0 = fake.wait_cpu;
      CHECK(pan_wddm_fence_wait_from_cpu(dev2, 1, &probe_f,
                                         (uint64_t[]){ 0x4f8 }, false,
                                         OS_TIMEOUT_INFINITE) == 0);
      CHECK(fake.wait_cpu == w0 + 1 && fake.escapes == e0);
      fake.wait_cpu_store = 0;

      /* 15c. 无限等待途中设备被移除（问设备的 Escape 回 DEVICEREMOVED）：dwm 拆
       *      上下文的那次等待在第一段到点后回 -ENODEV，设备标成已移除 */
      paging_mem = 0x272a;
      fake.escape_hr = hr_removed;
      w0 = fake.wait_cpu;
      t0 = os_time_get_nano();
      CHECK(pan_wddm_fence_wait_from_cpu(dev2, 1, &dwm_f,
                                         (uint64_t[]){ 0x272d }, false,
                                         OS_TIMEOUT_INFINITE) == -ENODEV);
      ms = (os_time_get_nano() - t0) / 1000000;
      CHECK(ms < 1000);
      CHECK(fake.wait_cpu == w0 + 1);
      CHECK(pan_wddm_kmod_dev_is_removed(dev2));

      /* 15d. 已移除后再等：不登记、不问设备，立即 -ENODEV；已到点的照样回成功 */
      w0 = fake.wait_cpu;
      e0 = fake.escapes;
      CHECK(pan_wddm_fence_wait_from_cpu(dev2, 1, &dwm_f,
                                         (uint64_t[]){ 0x272d }, false,
                                         OS_TIMEOUT_INFINITE) == -ENODEV);
      CHECK(fake.wait_cpu == w0 && fake.escapes == e0);
      paging_mem = 0x272d;
      CHECK(pan_wddm_fence_wait_from_cpu(dev2, 1, &dwm_f,
                                         (uint64_t[]){ 0x272d }, false,
                                         OS_TIMEOUT_INFINITE) == 0);
      fake.escape_hr = S_OK;

      pan_kmod_dev_destroy(dev2);
      pan_wddm_xport_d3dddi_ctx_free(xctx2);
   }

   /* 15e. 探针那条路：BO 还在 GPU 上用（等的点 0x4f8，栅栏 0x4f7），建分配回
    *      DEVICEREMOVED → 设备标成已移除；随后对这一点的无限等待（pan_bo.c 分配失败
    *      后按访问记录等的那一次走同一个原语）不进内核，立即回失败。Escape 一直回
    *      成功：只靠建分配的返回值 */
   {
      struct pan_kmod_dev *dev3;
      struct pan_kmod_vm *vm3;
      struct pan_kmod_bo *bo3;
      void *xctx3 = NULL;
      uint64_t t0;
      unsigned w0;

      fake.set_event = false;
      fake.alloc_hr = S_OK;
      dev3 = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                              &kt_fake, NULL, &xctx3, 0, NULL);
      vm3 = dev3 ? pan_kmod_vm_create(dev3, PAN_KMOD_VM_FLAG_TRACK_ACTIVITY, 0, 0)
                 : NULL;
      bo3 = vm3 ? pan_kmod_bo_alloc(dev3, vm3, 65536, 0) : NULL;
      CHECK(dev3 && vm3 && bo3);
      if (bo3) {
         struct pan_wddm_fence f3 = {
            .handle = FAKE_HQUEUE_SYNC,
            .cpu_va = (volatile uint64_t *)&paging_mem,
         };

         paging_mem = 0x4f7;

         fake.alloc_hr = MAKE_HRESULT(1, 0x876, 2160);
         CHECK(pan_kmod_bo_alloc(dev3, vm3, 65536, 0) == NULL);
         CHECK(pan_wddm_kmod_dev_is_removed(dev3));
         fake.alloc_hr = S_OK;

         w0 = fake.wait_cpu;
         t0 = os_time_get_nano();
         CHECK(pan_wddm_fence_wait_from_cpu(dev3, 1, &f3, (uint64_t[]){ 0x4f8 },
                                            false, OS_TIMEOUT_INFINITE) != 0);
         CHECK((os_time_get_nano() - t0) / 1000000 < 1000);
         CHECK(fake.wait_cpu == w0);
         pan_kmod_bo_put(bo3);
      }
      if (vm3)
         pan_kmod_vm_destroy(vm3);
      if (dev3)
         pan_kmod_dev_destroy(dev3);
      pan_wddm_xport_d3dddi_ctx_free(xctx3);
      fake.set_event = true;
      paging_mem = 0;
   }

   /* 18. 收回 1 GiB 的图像 BO 之后设备进入错误态（开发板实测，OpenCL 一致性测试
    *     读回 16383×16384 的 RGBA8 图像）。先后与取值照开发板日志：
    *       - 两块 1073741824 字节的 BO（分配句柄 0x80001dc0、0x80001e00）从 BO
    *         缓存取出，收回返回 STATUS_PENDING、分页栅栏值 0x1E0F，结果 DISCARDED；
    *       - 本上下文点 453 的提交成功，随后上下文栅栏读到 UINT64_MAX，CPU 等待
    *         返回 -ENODEV，此时没有任何调用回过 STATUS_DEVICE_REMOVED；
    *       - 下一次 D3DKMTSubmitCommand 返回 0xC01E0200；另一个上下文的栅栏
    *         （句柄 0x40000540，等待点 1）同样不再到点。
    *     核对：收回的分页点进提交前的 GPU 等待；提交返回 0xC01E0200 时 kmod 把
    *     设备标成丢失、提交返回 -ENODEV；此后要阻塞的 CPU 等待不进内核、立即
    *     返回 -ENODEV；释放类调用的处理不变（removed 仍是 0）；用量计数随分配
    *     的建立与销毁增减。 */
   {
      struct pan_wddm_group_params gp = {
         .group_priority = PAN_KMOD_GROUP_ALLOW_PRIORITY_MEDIUM,
         .queue_count = 1,
         .queues[0] = { .priority = 1, .ringbuf_size = 4096 },
         .compute_mask = 1,
         .fragment_mask = 1,
         .tiler_mask = 1,
         .max_compute_cores = 1,
         .max_fragment_cores = 1,
         .max_tiler_cores = 1,
      };
      const struct pan_wddm_queue_stream s = {
         .stream_addr = FAKE_AUTO_VA,
         .queue_index = 0,
         .stream_size = 64,
      };
      struct pan_kmod_dev *dev_rt, *dev_lost;
      struct pan_kmod_vm *vm_lost = NULL;
      struct pan_kmod_bo *img[3] = { NULL, NULL, NULL };
      struct pan_wddm_kmod_mem_usage usage;
      struct pan_wddm_kmod_offer_stats before, after;
      struct pan_wddm_fence ctx_f = {
         .handle = 0x40000540,
         .cpu_va = (volatile uint64_t *)&lost_ctx_mem,
      };
      void *xctx_lost = NULL;
      uint32_t group_lost = 0;
      unsigned w0, e0, wg0;
      uint64_t t0;

      fake.set_event = true;
      fake.reclaim_hr = S_OK;
      fake.map_paging_fence = 0;
      fake.resident_paging_fence = 0;
      paging_mem = 0x1E00;   /* 分页栅栏的当前值在收回的点 0x1E0F 之前 */
      lost_ctx_mem = 0;
      memset(&lost, 0, sizeof(lost));

      dev_rt = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                                &kt_fake, NULL, &xctx_lost, 0,
                                                NULL);
      CHECK(dev_rt && xctx_lost);

      memcpy(&xp_lost, &pan_wddm_xport_d3dddi, sizeof(xp_lost));
      /* 拷贝出的表不算回调传输（改前按表的地址判，拷贝与原表地址不同）：清掉表尾四项，用例原意不变 */
      xp_lost.kind = 0;
      xp_lost.caps = 0;
      xp_lost.dev_destroyed = NULL;
      xp_lost.ctx_lookup = NULL;
      xp_lost.create_allocation2 = lost_create_allocation2;
      xp_lost.reclaim_allocations = lost_reclaim;
      xp_lost.make_resident = lost_make_resident;
      xp_lost.submit_command = lost_submit;
      dev_lost = pan_wddm_kmod_dev_create_with_xport(&xp_lost, xctx_lost, 0, 0,
                                                    0, 0, &test_allocator);
      CHECK(dev_lost != NULL);
      if (dev_lost)
         vm_lost = pan_kmod_vm_create(dev_lost, PAN_KMOD_VM_FLAG_TRACK_ACTIVITY,
                                      0, 0);
      CHECK(vm_lost != NULL);

      if (vm_lost) {
         CHECK(pan_wddm_kmod_group_create(dev_lost, &gp, &group_lost) == 0 &&
               group_lost);

         /* 18a. 三块 1 GiB 的图像 BO：用量计数 3 块、3 GiB */
         for (unsigned i = 0; i < 3; i++) {
            img[i] = pan_kmod_bo_alloc(dev_lost, vm_lost, LOST_IMAGE_BYTES, 0);
            CHECK(img[i] && img[i]->handle == lost_handles[i]);
            if (img[i]) {
               op = map_op(img[i], PAN_KMOD_VM_MAP_AUTO_VA, LOST_IMAGE_BYTES);
               CHECK(pan_kmod_vm_bind(vm_lost, PAN_KMOD_VM_OP_MODE_IMMEDIATE,
                                      &op, 1) == 0);
            }
         }
         pan_wddm_kmod_dev_mem_usage(dev_lost, &usage);
         CHECK(usage.bo_count == 3 && usage.bo_bytes == 3 * LOST_IMAGE_BYTES);
      }

      if (img[0] && img[1] && img[2]) {
         /* 18b. 前两块进缓存被让出，取出时收回：STATUS_PENDING、DISCARDED、
          *      分页栅栏值 0x1E0F。钩子回 true，分页点进提交前的 GPU 等待 */
         pan_wddm_kmod_offer_stats_get(&before);
         for (unsigned i = 0; i < 2; i++) {
            pan_kmod_bo_make_evictable(img[i]);
            CHECK(pan_kmod_bo_make_unevictable(img[i]));
            CHECK(lost.reclaim_handle == lost_handles[i]);
         }
         pan_wddm_kmod_offer_stats_get(&after);
         CHECK(lost.reclaims == 2);
         CHECK(after.discarded == before.discarded + 2 &&
               after.reclaim_pending == before.reclaim_pending + 2);

         pt = 0;
         CHECK(pan_wddm_kmod_vm_paging_point(vm_lost, &pf, &pt) == true &&
               pt == 0x1E0F);
         wg0 = fake.wait_gpu;
         CHECK(pan_wddm_fence_wait_from_gpu(dev_lost, group_lost, 1, &pf,
                                            &pt) == 0);
         CHECK(fake.wait_gpu == wg0 + 1 && fake.wait_gpu_count == 1 &&
               fake.wait_gpu_handles[0] == FAKE_HQUEUE_SYNC &&
               fake.wait_gpu_values[0] == 0x1E0F);

         /* 18c. 点 453 的提交成功；随后上下文栅栏读到饱和值，等待返回 -ENODEV。
          *      没有调用回过错误码，设备还没有被标成丢失（与开发板那一行的
          *      device_removed=0 相同） */
         lost.submit_nt = 0;
         CHECK(pan_wddm_kmod_group_submit(dev_lost, group_lost, 1, &s) == 0);
         CHECK(lost.submits == 1);
         lost_ctx_mem = PAN_WDDM_FENCE_TDR_VALUE;
         CHECK(pan_wddm_fence_wait_from_cpu(dev_lost, 1, &ctx_f,
                                            (uint64_t[]){ 453 }, false,
                                            OS_TIMEOUT_INFINITE) == -ENODEV);
         CHECK(!pan_wddm_kmod_dev_is_removed(dev_lost));

         /* 18d. 下一次提交返回 0xC01E0200：提交返回 -ENODEV，设备标成丢失；
          *      removed 仍是 0，释放类调用失败时的处理不变 */
         lost.submit_nt = (NTSTATUS)0xC01E0200L;
         CHECK(pan_wddm_kmod_group_submit(dev_lost, group_lost, 1, &s) ==
               -ENODEV);
         CHECK(lost.submits == 2);
         CHECK(pan_wddm_kmod_dev_is_removed(dev_lost));
         CHECK(p_atomic_read(&to_wddm_dev(dev_lost)->removed) == 0);
         CHECK(!pan_wddm_kmod_nt_on_removed(to_wddm_dev(dev_lost),
                                            (NTSTATUS)0xC000000DL));

         /* 18e. 另一个上下文的栅栏停在 0、等待点 1：要阻塞的等待不进内核、
          *      不问设备，立即返回 -ENODEV */
         lost_ctx_mem = 0;
         w0 = fake.wait_cpu;
         e0 = fake.escapes;
         t0 = os_time_get_nano();
         CHECK(pan_wddm_fence_wait_from_cpu(dev_lost, 1, &ctx_f,
                                            (uint64_t[]){ 1 }, false,
                                            OS_TIMEOUT_INFINITE) == -ENODEV);
         CHECK((os_time_get_nano() - t0) / 1000000 < 1000);
         CHECK(fake.wait_cpu == w0 && fake.escapes == e0);
         CHECK(pan_wddm_kmod_dev_probe_removed(dev_lost));
         CHECK(fake.escapes == e0);

         /* 18f. 驻留因内存不足失败（STATUS_NO_MEMORY）：映射返回 -1，用量计数
          *      不含没建成的映射；BO 仍在计数里，销毁后归零 */
         lost.resident_nt = (NTSTATUS)0xC0000017L;
         {
            struct pan_kmod_bo *extra =
               pan_kmod_bo_alloc(dev_lost, vm_lost, LOST_IMAGE_BYTES, 0);

            CHECK(extra != NULL);
            if (extra) {
               op = map_op(extra, PAN_KMOD_VM_MAP_AUTO_VA, LOST_IMAGE_BYTES);
               CHECK(pan_kmod_vm_bind(vm_lost, PAN_KMOD_VM_OP_MODE_IMMEDIATE,
                                      &op, 1) == -1);
               pan_wddm_kmod_dev_mem_usage(dev_lost, &usage);
               CHECK(usage.bo_count == 4 &&
                     usage.bo_bytes == 4 * LOST_IMAGE_BYTES);
               pan_kmod_bo_put(extra);
            }
         }
         lost.resident_nt = 0;
      }

      for (unsigned i = 0; i < 3; i++) {
         if (img[i])
            pan_kmod_bo_put(img[i]);
      }
      if (dev_lost) {
         pan_wddm_kmod_dev_mem_usage(dev_lost, &usage);
         CHECK(usage.bo_count == 0 && usage.bo_bytes == 0);
      }
      /* 不是 wddm 设备或空指针：用量全 0，不读设备 */
      usage.bo_count = 7;
      usage.bo_bytes = 7;
      pan_wddm_kmod_dev_mem_usage(NULL, &usage);
      CHECK(usage.bo_count == 0 && usage.bo_bytes == 0);

      if (vm_lost)
         pan_kmod_vm_destroy(vm_lost);
      if (dev_lost)
         pan_kmod_dev_destroy(dev_lost);
      if (dev_rt)
         pan_kmod_dev_destroy(dev_rt);
      pan_wddm_xport_d3dddi_ctx_free(xctx_lost);
      paging_mem = 0;
   }

   /* 21. 视频分页登记与设备的生命周期。回调传输的上下文句柄是每台设备各自从 1
    *     起编的槽位号，两台设备（各在一台运行时设备上）的第一个视频上下文同号：
    *     · 按上下文句柄取解码结果时无法判定设备，拒绝，不发 Escape；
    *     · 按设备取解码结果时各自发一次 Escape，发往各自的运行时设备；
    *     · 第一台设备不拆视频命令缓冲与视频上下文就销毁（应用泄漏）：它的分页
    *       登记随设备摘掉，再按同一句柄取解码结果时只剩第二台设备，Escape 发出
    *       一次（不再取到已释放的第一台设备）。 */
   {
      struct pan_kmod_dev *da, *db;
      void *xa = NULL, *xb = NULL;
      struct pan_wddm_kmod_video_cmdbuf ca, cb;
      uint64_t ha = 0, hb = 0;
      rkgpu_video_dec_result res;
      int32_t res_nt = -1;
      unsigned e0;

      fake.hr = S_OK;
      fake.map_paging_fence = 0;
      da = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                            &kt_fake, NULL, &xa, 0, NULL);
      db = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE2,
                                            &kt_fake, NULL, &xb, 0, NULL);
      CHECK(da && db);
      if (da && db) {
         fake.lock_cmdbuf = true;
         CHECK(pan_wddm_kmod_video_cmdbuf_create(da, &ca) == 0);
         CHECK(pan_wddm_kmod_video_cmdbuf_create(db, &cb) == 0);
         fake.lock_cmdbuf = false;
         CHECK(pan_wddm_kmod_video_create_context_node(
                  da, 1, RKG_VID_SUB_UNIT_VDPU381, &ha) == 0);
         CHECK(pan_wddm_kmod_video_create_context_node(
                  db, 1, RKG_VID_SUB_UNIT_VDPU381, &hb) == 0);
         CHECK(ha != 0 && ha == hb);

         e0 = fake.escapes;
         CHECK(pan_wddm_kmod_video_dec_result(ha, 1, &res, &res_nt) == -1);
         CHECK(fake.escapes == e0);

         /* 21c. 按设备取解码结果：同号的两个上下文各自发一次 Escape，hDevice 是
          *      各自的运行时设备。假 Escape 不写回结果项（args_size 为 0），读回按
          *      布局不符返回，*out_nt 为 0。没有设备时拒绝，不发 Escape，*out_nt
          *      同样写 0（出参先写成非 0 哨兵，核对确实被改写）。 */
         e0 = fake.escapes;
         fake.escape_dev = NULL;
         res_nt = 0x5A5A5A5A;
         CHECK(pan_wddm_kmod_video_dec_result_dev(da, ha, 1, &res, &res_nt) ==
               PAN_WDDM_KMOD_VIDEO_DEC_RESULT_LAYOUT);
         CHECK(res_nt == 0);
         CHECK(fake.escapes == e0 + 1);
         CHECK(fake.escape_dev == FAKE_RT_DEVICE);
         res_nt = 0x5A5A5A5A;
         CHECK(pan_wddm_kmod_video_dec_result_dev(db, hb, 1, &res, &res_nt) ==
               PAN_WDDM_KMOD_VIDEO_DEC_RESULT_LAYOUT);
         CHECK(res_nt == 0);
         CHECK(fake.escapes == e0 + 2);
         CHECK(fake.escape_dev == FAKE_RT_DEVICE2);
         res_nt = 0x5A5A5A5A;
         CHECK(pan_wddm_kmod_video_dec_result_dev(NULL, ha, 1, &res, &res_nt) ==
               -1);
         CHECK(res_nt == 0);
         CHECK(fake.escapes == e0 + 2);

         /* 21b. 编码与 IEP2 结果读回在内核按信封拒绝时回 -1，*out_nt 带出信封里的
          *      码。取值是内核在上下文的结果环里找不到这个用户序号时回的
          *      STATUS_NOT_FOUND（0xC0000225，driver/escape.c 的 RkgEscVideoEncResult），
          *      以及上下文不符时回的 STATUS_INVALID_PARAMETER（0xC000000D，同文件的
          *      RkgEscVideoResLocate）。出参先写成非 0 哨兵，核对确实被改写 */
         {
            static const int32_t refusals[2] = { (int32_t)0xC0000225,
                                                 (int32_t)0xC000000D };
            rkgpu_video_enc_result enc_res;
            rkgpu_video_iep_result iep_res;
            int32_t enc_nt, iep_nt;

            for (unsigned r = 0; r < 2; r++) {
               fake.escape_status = refusals[r];
               e0 = fake.escapes;
               enc_nt = 0x5A5A5A5A;
               CHECK(pan_wddm_kmod_video_enc_result(da, ha, 7, &enc_res,
                                                    &enc_nt) == -1);
               CHECK(enc_nt == refusals[r]);
               iep_nt = 0x5A5A5A5A;
               CHECK(pan_wddm_kmod_video_iep_result(da, ha, 7, &iep_res,
                                                    &iep_nt) == -1);
               CHECK(iep_nt == refusals[r]);
               CHECK(fake.escapes == e0 + 2);
            }
            fake.escape_status = 0;
         }

         pan_kmod_dev_destroy(da);
         da = NULL;
         e0 = fake.escapes;
         (void)pan_wddm_kmod_video_dec_result(hb, 1, &res, &res_nt);
         CHECK(fake.escapes == e0 + 1);

         pan_wddm_kmod_video_destroy_context(db, hb);
         pan_wddm_kmod_video_cmdbuf_destroy(db, &cb);
      }
      if (da)
         pan_kmod_dev_destroy(da);
      if (db)
         pan_kmod_dev_destroy(db);
      pan_wddm_xport_d3dddi_ctx_free(xa);
      pan_wddm_xport_d3dddi_ctx_free(xb);
      paging_mem = 0;
   }

   /* 22. 视频钉住与未完成的分页点。受驻留管理的借来分配（句柄与大小取开发板实测的
    *     0x80002540、589824）第一次映射时 MakeResident 回分页点 0x30，已完成值停在
    *     0x2f，对象标为在驻留名单上：
    *     · 视频钉住走快路、不再调 MakeResident，仍交回该 VM 的分页栅栏与点 0x30；
    *     · 已完成值到 0x30 之后钉住交回 0；
    *     · 不受管的自建 BO 不交点（出参清零）。 */
   {
      struct pan_kmod_dev *d4;
      struct pan_kmod_vm *v4 = NULL;
      struct pan_kmod_bo *ibo = NULL, *sbo = NULL;
      struct pan_kmod_vm_op vop;
      struct pan_wddm_fence pf;
      uint64_t pt = 0;
      void *x4 = NULL;
      unsigned mr0;

      fake.hr = S_OK;
      fake.map_paging_fence = 0;
      fake.resident_paging_fence = 0x30;
      paging_mem = 0x2f;
      d4 = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                            &kt_fake, NULL, &x4, 0, NULL);
      v4 = d4 ? pan_kmod_vm_create(d4, PAN_KMOD_VM_FLAG_TRACK_ACTIVITY, 0, 0)
              : NULL;
      ibo = v4 ? pan_kmod_bo_import_wddm(d4, 0x80002540u, 589824, false, NULL, 0)
               : NULL;
      sbo = v4 ? pan_kmod_bo_alloc(d4, v4, 65536, 0) : NULL;
      CHECK(d4 && v4 && ibo && sbo);
      if (ibo && sbo) {
         vop = map_op(ibo, 0x60000000ull, 589824);
         CHECK(pan_kmod_vm_bind(v4, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &vop, 1) == 0);
         vop = map_op(sbo, 0x61000000ull, 65536);
         CHECK(pan_kmod_vm_bind(v4, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &vop, 1) == 0);

         mr0 = fake.make_resident_cnt;
         CHECK(pan_wddm_kmod_resid_pin(d4, 0x80002540u, &pf, &pt));
         CHECK(fake.make_resident_cnt == mr0);
         CHECK(pt == 0x30 && pf.handle == FAKE_HQUEUE_SYNC &&
               pf.cpu_va == (volatile uint64_t *)&paging_mem);
         pan_wddm_kmod_resid_unpin(d4, 0x80002540u);

         CHECK(pan_wddm_kmod_resid_pin(d4, sbo->handle, &pf, &pt));
         CHECK(pt == 0 && pf.handle == 0);

         paging_mem = 0x30;
         CHECK(pan_wddm_kmod_resid_pin(d4, 0x80002540u, &pf, &pt));
         CHECK(pt == 0);
         pan_wddm_kmod_resid_unpin(d4, 0x80002540u);
      }
      if (sbo)
         pan_kmod_bo_put(sbo);
      if (ibo)
         pan_kmod_bo_put(ibo);
      if (v4)
         pan_kmod_vm_destroy(v4);
      if (d4)
         pan_kmod_dev_destroy(d4);
      pan_wddm_xport_d3dddi_ctx_free(x4);
      fake.resident_paging_fence = 0;
      paging_mem = 0;
   }

   printf("pan_wddm_kmod_paging_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
