/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * WDDM 分配句柄导入的电脑单测（meson test，只在 x64 主机上运行）。按回调传输
 * 单测的假回调表写法（#include 传输 .c 取回调表与 D3DDDICB 布局；libpankmod_lib
 * 提供 pan_kmod.c 与 pan_wddm_kmod.c 的真实现）。覆盖：
 *   1. 同句柄导入两次 → 同一 BO、引用 2；放两次后才销毁（Deallocate 只在最后
 *      一次放时出现一次）；
 *   2. 借来 BO 最后一次放：回调里只有 Unlock2，没有 Deallocate2，也没有
 *      FreeGpuVirtualAddress（VA 随运行时关打开侧分配回收，
 *      见 pan_wddm_kmod.c wddm_bo_free 注）；
 *   3. 自有 BO 最后一次放：Deallocate2 恰好一次、参数 = hResource 非 NULL +
 *      NumAllocations 0 + HandleList NULL（按资源销毁；无 hResource 时退回按
 *      句柄表一条，也验）；
 *   4. 无效句柄 / size 0 → NULL 且不留残余表项（随后同句柄合法导入 refcnt 1）；
 *   5. 导入后 mmap 拿到 CPU 指针（假 Lock2）、重复 mmap 同指针（缓存）；
 *   6. 同进程导入 kmod 自建 BO 的句柄：命中 pan_kmod_bo_alloc
 *      登记的表项 → 同一 BO、引用 2，归属保持自建（导入参数忽略），最后一次放
 *      按句柄表 Deallocate 恰好一次，不按资源。
 *   7. 放弃归属：自有导入只有一次引用时改为借来，最后一次放不 Deallocate2；
 *      重复导入命中、借来与自建的 BO 不改。
 *   8. 借来导入的驻留分类：只能放在扫描段的判定经
 *      PAN_KMOD_BO_FLAG_SCANOUT_ONLY 交下，NO_MMAP 单独带时为普通对象。
 *   9. 改销毁句柄：自有导入改句柄后读回新句柄、最后一次放按新句柄 Deallocate2；
 *      借来、自建、没有句柄的自有导入不改，借来读回空。
 *  10. 忘掉句柄：仍以被回收句柄为销毁句柄的自有 BO 改为按句柄表销毁，最后一次放
 *      按句柄表 Deallocate2；已放掉的、别的句柄不受影响。
 *  11. 同一进程打开自己建的分配（A6.1）：运行时回同一个分配句柄，去重按首次的
 *      归属当自有。创建方先销毁时最后一次放交还归属、只 Unlock2，不发
 *      Deallocate2（不拿运行时已回收的 hRTResource 去销毁）；打开方先销毁时
 *      创建方仍是最后一次放，按 hRTResource 销毁恰好一次。
 * 文档：UMC-KMOD-DEV
 */

#include "pan_wddm_xport_d3dddi.c"

#include <stdio.h>

#define FAKE_RT_ADAPTER   ((HANDLE)(uintptr_t)0x1111222233330001ull)
#define FAKE_RT_DEVICE    ((HANDLE)(uintptr_t)0x1111222233330002ull)
#define FAKE_CPU_MAP      ((void *)(uintptr_t)0x2222333344445555ull)
#define FAKE_MAP_VA       0x40000000ull      /* 显式 VA：假回调回显请求值 */

struct fake_free {
   UINT64 va, size;
};

static struct {
   HRESULT hr;                  /* 可编程返回值（各回调共用） */
   /* 记录 */
   unsigned dealloc_calls, unlock_calls, free_cnt, lock_calls, map_calls;
   HANDLE dealloc_hres;         /* Deallocate2 收到的 hResource */
   UINT dealloc_num;            /* 收到的 NumAllocations */
   D3DKMT_HANDLE dealloc_h0;    /* HandleList[0] 的值（拷贝——回调返回后源结构会拆） */
   UINT unlock_halloc;
   struct fake_free frees[8];
} fake = { .hr = S_OK };

/* vm_bind 能走到的回调次数之和（DEFER UNMAP 的"零内核调用"判据） */
static unsigned
kcalls(void)
{
   return fake.lock_calls + fake.unlock_calls + fake.map_calls +
          fake.free_cnt + fake.dealloc_calls;
}

static HRESULT APIENTRY CALLBACK fake_escape(HANDLE ha, const D3DDDICB_ESCAPE *e)
{
   (void)ha; (void)e;            /* DEV_QUERY ×4：buf 全 0 = st 0，即成功 */
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK
fake_deallocate2(HANDLE hd, const D3DDDICB_DEALLOCATE2 *d)
{
   (void)hd;
   fake.dealloc_calls++;
   fake.dealloc_hres = d->hResource;
   fake.dealloc_num = d->NumAllocations;
   fake.dealloc_h0 = (d->HandleList && d->NumAllocations) ? d->HandleList[0] : 0;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_lock2(HANDLE hd, D3DDDICB_LOCK2 *l)
{
   (void)hd;
   fake.lock_calls++;
   l->pData = FAKE_CPU_MAP;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_unlock2(HANDLE hd, const D3DDDICB_UNLOCK2 *u)
{
   (void)hd;
   fake.unlock_calls++;
   fake.unlock_halloc = u->hAllocation;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK
fake_free_gpuva(HANDLE hd, const D3DDDICB_FREEGPUVIRTUALADDRESS *f)
{
   (void)hd;
   if (fake.free_cnt < 8)
      fake.frees[fake.free_cnt] = (struct fake_free){f->BaseAddress, f->Size};
   fake.free_cnt++;
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK
fake_map_gpuva(HANDLE hd, D3DDDI_MAPGPUVIRTUALADDRESS *m)
{
   (void)hd;
   fake.map_calls++;
   m->VirtualAddress = m->BaseAddress;    /* 显式 VA 回显；PagingFenceValue 留 0 = 不等 */
   return fake.hr;
}

static HRESULT APIENTRY CALLBACK fake_ok2(HANDLE hd, const void *p)
{
   (void)hd; (void)p;
   return fake.hr;
}

/* kmod 自建 BO（wddm_bo_alloc → create_allocation2 → 回调
 * pfnAllocateCb）回一个固定句柄，供"同进程导入自建 BO 的句柄"用例 */
#define FAKE_CREATED_HALLOC 0x400u

static HRESULT APIENTRY CALLBACK fake_allocate(HANDLE hd, D3DDDICB_ALLOCATE *a)
{
   (void)hd;
   if (a->NumAllocations == 1 && a->pAllocationInfo2)
      a->pAllocationInfo2[0].hAllocation = FAKE_CREATED_HALLOC;
   return fake.hr;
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
   kt_fake.pfnWaitForSynchronizationObjectFromCpuCb = (rt_pfn_wait_sync_cpu_cb)fake_ok2;
   kt_fake.pfnSignalSynchronizationObjectFromCpuCb = (rt_pfn_signal_sync_cpu_cb)fake_ok2;
   kt_fake.pfnWaitForSynchronizationObjectFromGpuCb = (rt_pfn_wait_sync_gpu_cb)fake_ok2;
   kt_fake.pfnSignalSynchronizationObjectFromGpuCb = (rt_pfn_signal_sync_gpu_cb)fake_ok2;
   /* 设备建起的必需回调换成二版 GPU 信号回调 */
   kt_fake.pfnSignalSynchronizationObjectFromGpu2Cb =
      (rt_pfn_signal_sync_gpu2_cb)fake_ok2;
   kt_fake.pfnCreatePagingQueueCb = (rt_pfn_create_paging_queue_cb)fake_ok2;
   kt_fake.pfnDestroyPagingQueueCb = (rt_pfn_destroy_paging_queue_cb)fake_ok2;
   kt_fake.pfnMapGpuVirtualAddressCb = fake_map_gpuva;
   kt_fake.pfnFreeGpuVirtualAddressCb = fake_free_gpuva;
   kt_fake.pfnMakeResidentCb = (rt_pfn_make_resident_cb)fake_ok2;
   kt_fake.pfnCreateContextVirtualCb = (rt_pfn_create_context_virtual_cb)fake_ok2;
   kt_fake.pfnSubmitCommandCb = (rt_pfn_submit_command_cb)fake_ok2;
}

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

int
main(void)
{
   struct pan_kmod_dev *dev;
   struct pan_kmod_vm *vm;
   struct pan_kmod_bo *bo, *bo2;
   struct pan_kmod_vm_op op, unmap;
   void *xctx = NULL;
   void *ptr;
   unsigned n, dealloc_before;
   uint32_t hres = 0x7ea1;      /* 假的 hRTResource（指针宽 HANDLE 语义） */

   kt_fill();
   dev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                          &kt_fake, NULL, &xctx, 0, NULL);
   CHECK(dev && xctx);

   /* ---- 1/3/5. 自有：同句柄导入两次 = 同一 BO、refcnt 2；mmap 缓存；放两次
    * 才销毁，且最后一次放的 Deallocate2 按资源（hResource 非 NULL、
    * NumAllocations 0、HandleList NULL——运行时忽略句柄表） ---- */
   bo = pan_kmod_bo_import_wddm(dev, 0x100, 4096, true, (void *)(uintptr_t)hres, 0);
   CHECK(bo && bo->handle == 0x100 && bo->size == 4096);
   bo2 = pan_kmod_bo_import_wddm(dev, 0x100, 4096, true, (void *)(uintptr_t)hres, 0);
   CHECK(bo2 == bo && p_atomic_read(&bo->refcnt) == 2);

   ptr = pan_kmod_bo_mmap(bo, 0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, NULL);
   CHECK(ptr == FAKE_CPU_MAP && fake.lock_calls == 1);
   CHECK(pan_kmod_bo_mmap(bo, 0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, NULL) ==
            FAKE_CPU_MAP && fake.lock_calls == 1);   /* 缓存：不再 Lock2 */
   CHECK(pan_kmod_bo_mmap(bo, 0, 2048, PROT_READ | PROT_WRITE, MAP_SHARED, NULL) ==
            MAP_FAILED);                             /* 子区间不支持（后端挡） */

   pan_kmod_bo_put(bo2);        /* 放一次：refcnt 1，不销毁 */
   CHECK(fake.dealloc_calls == 0 && fake.unlock_calls == 0);
   pan_kmod_bo_put(bo);         /* 放两次：销毁 */
   CHECK(fake.dealloc_calls == 1 && fake.unlock_calls == 1 &&
         fake.unlock_halloc == 0x100);
   CHECK(fake.dealloc_hres == (HANDLE)(uintptr_t)hres &&
         fake.dealloc_num == 0 && fake.dealloc_h0 == 0);
   CHECK(fake.free_cnt == 0);   /* 自有：VA 随按资源的销毁收回，不单独 Free */

   /* ---- 2. 借来：mmap + 绑 VA + gallium 拆序（DEFER UNMAP 零内核调用）+
    * 最后一次放 = 只有 Unlock2：没有 Deallocate2，也没有 FreeGpuVirtualAddress
    * （立即 Free 违反 pfnFreeGpuVirtualAddressCb"正在渲染
    * 用的分配不得映射在被 Free 的区间"，VA 交给运行时关打开侧分配回收） ---- */
   vm = pan_kmod_vm_create(dev, PAN_KMOD_VM_FLAG_TRACK_ACTIVITY, 0, 0);
   CHECK(vm);
   bo = pan_kmod_bo_import_wddm(dev, 0x200, 8192, false, NULL, 0);
   CHECK(bo && p_atomic_read(&bo->refcnt) == 1);
   CHECK(bo && (bo->flags & PAN_KMOD_BO_FLAG_IMPORTED));
   CHECK(pan_kmod_bo_mmap(bo, 0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, NULL) ==
            FAKE_CPU_MAP);

   op = (struct pan_kmod_vm_op){
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va = { .start = FAKE_MAP_VA, .size = 8192 },
      .map = { .bo = bo, .bo_offset = 0 },
   };
   CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE, &op, 1) == 0 &&
         fake.map_calls == 1);

   unmap = (struct pan_kmod_vm_op){
      .type = PAN_KMOD_VM_OP_TYPE_UNMAP,
      .va = { .start = FAKE_MAP_VA, .size = 8192 },
   };
   n = kcalls();
   CHECK(pan_kmod_vm_bind(vm, PAN_KMOD_VM_OP_MODE_DEFER_TO_NEXT_IDLE_POINT,
                          &unmap, 1) == 0);
   CHECK(kcalls() == n);                                        /* DEFER：零内核调用 */

   dealloc_before = fake.dealloc_calls;
   pan_kmod_bo_put(bo);
   CHECK(fake.dealloc_calls == dealloc_before);                 /* 借来：不 Deallocate */
   CHECK(fake.unlock_calls == 2 && fake.unlock_halloc == 0x200);
   CHECK(fake.free_cnt == 0);                                   /* 借来：不显式 Free VA */
   CHECK(kcalls() == n + 1);                                    /* 只多了那次 Unlock2 */

   pan_kmod_vm_destroy(vm);

   /* ---- 4. 无效句柄 / size 0 → NULL；随后同句柄合法导入 refcnt 1 =
    * 失败没在 handle_to_bo 表里留残余（有残余会命中旧表项回 refcnt 2） ---- */
   CHECK(!pan_kmod_bo_import_wddm(dev, 0, 4096, true, NULL, 0));
   CHECK(!pan_kmod_bo_import_wddm(dev, 0x300, 0, true, NULL, 0));
   bo = pan_kmod_bo_import_wddm(dev, 0x300, 4096, true, NULL, 0);
   CHECK(bo && p_atomic_read(&bo->refcnt) == 1);
   /* 自有但没给 h_rt_resource（退路）：按句柄表销毁，行为与此前相同 */
   pan_kmod_bo_put(bo);
   CHECK(fake.dealloc_calls == dealloc_before + 1 &&
         fake.dealloc_hres == NULL && fake.dealloc_num == 1 &&
         fake.dealloc_h0 == 0x300);

   /* ---- 6. 同进程导入 kmod 自建 BO 的句柄：pan_kmod_bo_alloc
    * 已把自建 BO 登记进 handle_to_bo，导入命中同一 BO、引用 2，不会出现两个
    * pan_kmod_bo 指同一分配；归属保持自建（导入给的 owned / hRTResource 忽略），
    * 最后一次放按句柄表 Deallocate 恰好一次 ---- */
   bo = pan_kmod_bo_alloc(dev, NULL, 4096, 0);
   CHECK(bo && bo->handle == FAKE_CREATED_HALLOC &&
         !(bo->flags & PAN_KMOD_BO_FLAG_IMPORTED));
   bo2 = pan_kmod_bo_import_wddm(dev, FAKE_CREATED_HALLOC, 4096, true,
                                 (void *)(uintptr_t)hres, 0);
   CHECK(bo2 == bo && p_atomic_read(&bo->refcnt) == 2);
   dealloc_before = fake.dealloc_calls;
   pan_kmod_bo_put(bo2);
   CHECK(fake.dealloc_calls == dealloc_before);
   pan_kmod_bo_put(bo);
   CHECK(fake.dealloc_calls == dealloc_before + 1 &&
         fake.dealloc_hres == NULL && fake.dealloc_num == 1 &&
         fake.dealloc_h0 == FAKE_CREATED_HALLOC);

   /* ---- 7. 放弃归属（pan_kmod_bo_disown_wddm）：自有导入、只有一次引用时改为
    * 借来，最后一次放不发 Deallocate2（有 CPU 映射时只 Unlock2）——调用方自己收回分配；有两次
    * 引用（重复导入命中）时不改，放到最后仍按资源销毁一次；借来与自建的 BO
    * 不改 ---- */
   bo = pan_kmod_bo_import_wddm(dev, 0x400, 4096, true, (void *)(uintptr_t)hres, 0);
   CHECK(bo && p_atomic_read(&bo->refcnt) == 1);
   CHECK(pan_kmod_bo_disown_wddm(bo));
   CHECK(!pan_kmod_bo_disown_wddm(bo));        /* 已是借来：不再改 */
   dealloc_before = fake.dealloc_calls;
   n = kcalls();
   pan_kmod_bo_put(bo);
   CHECK(fake.dealloc_calls == dealloc_before);
   CHECK(kcalls() == n);                       /* 没有 CPU 映射：借来的放不调回调 */
   /* 放掉之后同句柄再导入：表项已清，新 BO 引用 1 */
   bo = pan_kmod_bo_import_wddm(dev, 0x400, 4096, true, (void *)(uintptr_t)hres, 0);
   CHECK(bo && p_atomic_read(&bo->refcnt) == 1);
   bo2 = pan_kmod_bo_import_wddm(dev, 0x400, 4096, true, (void *)(uintptr_t)hres, 0);
   CHECK(bo2 == bo && p_atomic_read(&bo->refcnt) == 2);
   CHECK(!pan_kmod_bo_disown_wddm(bo2));       /* 两次引用：不改 */
   pan_kmod_bo_put(bo2);
   CHECK(fake.dealloc_calls == dealloc_before);
   pan_kmod_bo_put(bo);
   CHECK(fake.dealloc_calls == dealloc_before + 1 &&
         fake.dealloc_hres == (HANDLE)(uintptr_t)hres && fake.dealloc_num == 0);
   bo = pan_kmod_bo_import_wddm(dev, 0x500, 4096, false, NULL, 0);
   CHECK(bo && !pan_kmod_bo_disown_wddm(bo));  /* 借来：不改 */
   pan_kmod_bo_put(bo);
   bo = pan_kmod_bo_alloc(dev, NULL, 4096, 0);
   CHECK(bo && !pan_kmod_bo_disown_wddm(bo));  /* 自建：不改 */
   dealloc_before = fake.dealloc_calls;
   pan_kmod_bo_put(bo);
   CHECK(fake.dealloc_calls == dealloc_before + 1 && fake.dealloc_num == 1);

   /* ---- 8. 借来导入的驻留分类：只能放在扫描段的判定经导入标志交到 kmod
    * （PAN_KMOD_BO_FLAG_SCANOUT_ONLY），与 NO_MMAP 分开带；驻留管理的两个注册点
    * （非自有导入与改为借来）读的是同一个标志。 ---- */
   {
      /* 传真：可显示与不可 CPU 访问两位都带（私有标志 0x21，开发板实测）的
       * 分配只能放在扫描段；前端同时置 NO_MMAP（CPU 映射不了）后经标志交下来 */
      bo = pan_kmod_bo_import_wddm(dev, 0x600, 4096, false, NULL,
                                   PAN_KMOD_BO_FLAG_NO_MMAP |
                                   PAN_KMOD_BO_FLAG_SCANOUT_ONLY);
      CHECK(bo && p_atomic_read(&bo->refcnt) == 1);
      CHECK(bo && (bo->flags & PAN_KMOD_BO_FLAG_SCANOUT_ONLY));
      CHECK(bo && (bo->flags & PAN_KMOD_BO_FLAG_NO_MMAP));
      pan_kmod_bo_put(bo);

      /* 传假：CPU 不可访问但可显示与不可 CPU 访问两位不齐的分配（d3d12 建的
       * 堆里 CPUPageProperty 为 NOT_AVAILABLE 的一类，私有标志由
       * d3d12_heap_rules.h 的 d3d12_heap_alloc_priv2 得出）被打开时前端只有
       * NO_MMAP：按普通对象注册，按显存压力取宽限期。 */
      bo = pan_kmod_bo_import_wddm(dev, 0x601, 4096, false, NULL,
                                   PAN_KMOD_BO_FLAG_NO_MMAP);
      CHECK(bo && !(bo->flags & PAN_KMOD_BO_FLAG_SCANOUT_ONLY));
      CHECK(bo && (bo->flags & PAN_KMOD_BO_FLAG_NO_MMAP));
      pan_kmod_bo_put(bo);

      /* 自有导入改为借来：标志随导入交下、留在 BO 上，改为借来时按同一个标志
       * 注册（不自有时不注册） */
      bo = pan_kmod_bo_import_wddm(dev, 0x602, 4096, true, NULL,
                                   PAN_KMOD_BO_FLAG_SCANOUT_ONLY);
      CHECK(bo && (bo->flags & PAN_KMOD_BO_FLAG_SCANOUT_ONLY));
      CHECK(bo && pan_kmod_bo_disown_wddm(bo));
      CHECK(bo && (bo->flags & PAN_KMOD_BO_FLAG_SCANOUT_ONLY));
      pan_kmod_bo_put(bo);
   }

   /* ---- 9. 改销毁句柄（pan_wddm_kmod_bo_set_rt_resource）：交换链缓冲轮换身份
    * 之后，自有 BO 最后一次放按新所在槽的运行时资源句柄发 Deallocate2。开发板
    * 实测：离开独占全屏时，全屏缓冲 0x40000ec0（建它的槽的句柄
    * 0x00000212D9A0E2A0）换进临时缓冲的槽（句柄 0x00000212D96C06A0）后随该槽
    * 销毁，运行时销毁的是该槽当前关联的这块分配。借来、自建、没有句柄的自有
    * 导入不改。 ---- */
   {
      void *const rt_born = (void *)(uintptr_t)0x00000212D9A0E2A0ull;
      void *const rt_temp = (void *)(uintptr_t)0x00000212D96C06A0ull;

      bo = pan_kmod_bo_import_wddm(dev, 0x40000ec0u, 0x818000, true, rt_born,
                                   PAN_KMOD_BO_FLAG_SCANOUT_ONLY);
      CHECK(bo && p_atomic_read(&bo->refcnt) == 1);
      CHECK(pan_wddm_kmod_bo_rt_resource(bo) == rt_born);
      CHECK(pan_wddm_kmod_bo_set_rt_resource(bo, rt_temp));
      CHECK(pan_wddm_kmod_bo_rt_resource(bo) == rt_temp);
      CHECK(!pan_wddm_kmod_bo_set_rt_resource(bo, NULL));   /* 空句柄：不改 */
      dealloc_before = fake.dealloc_calls;
      pan_kmod_bo_put(bo);
      CHECK(fake.dealloc_calls == dealloc_before + 1 &&
            fake.dealloc_hres == (HANDLE)rt_temp && fake.dealloc_num == 0);

      bo = pan_kmod_bo_import_wddm(dev, 0x700, 4096, false, NULL, 0);
      CHECK(bo && !pan_wddm_kmod_bo_set_rt_resource(bo, rt_temp));   /* 借来 */
      CHECK(pan_wddm_kmod_bo_rt_resource(bo) == NULL);
      dealloc_before = fake.dealloc_calls;
      pan_kmod_bo_put(bo);
      CHECK(fake.dealloc_calls == dealloc_before);

      bo = pan_kmod_bo_import_wddm(dev, 0x701, 4096, true, NULL, 0);
      CHECK(bo && !pan_wddm_kmod_bo_set_rt_resource(bo, rt_temp));   /* 没有句柄 */
      pan_kmod_bo_put(bo);
      CHECK(fake.dealloc_hres == NULL && fake.dealloc_h0 == 0x701);

      bo = pan_kmod_bo_alloc(dev, NULL, 4096, 0);
      CHECK(bo && !pan_wddm_kmod_bo_set_rt_resource(bo, rt_temp));   /* 自建 */
      pan_kmod_bo_put(bo);
      CHECK(fake.dealloc_hres == NULL && fake.dealloc_num == 1);

      CHECK(!pan_wddm_kmod_bo_set_rt_resource(NULL, rt_temp));
      CHECK(pan_wddm_kmod_bo_rt_resource(NULL) == NULL);
   }

   /* ---- 9b. 可显示分配的标记：前端对带
    * MISC_DISPLAYABLE_SURFACE 的资源标过之后，pan_wddm_kmod_bo_written_primary
    * 回分配句柄（提交时填进 WrittenPrimaries）；没标过的、空指针回 0。标记跟着
    * BO：改销毁句柄（轮换身份）之后照旧。句柄取开发板实测的交换链缓冲形状。 ---- */
   {
      void *const rt_born = (void *)(uintptr_t)0x00000212D9A0E2A0ull;
      void *const rt_temp = (void *)(uintptr_t)0x00000212D96C06A0ull;

      bo = pan_kmod_bo_import_wddm(dev, 0x40000ec0u, 0x818000, true, rt_born, 0);
      CHECK(bo && pan_wddm_kmod_bo_written_primary(bo) == 0);
      pan_wddm_kmod_bo_set_displayable(bo);
      CHECK(pan_wddm_kmod_bo_written_primary(bo) == 0x40000ec0u);
      CHECK(pan_wddm_kmod_bo_set_rt_resource(bo, rt_temp));
      CHECK(pan_wddm_kmod_bo_written_primary(bo) == 0x40000ec0u);
      pan_kmod_bo_put(bo);

      bo = pan_kmod_bo_alloc(dev, NULL, 4096, 0);       /* 自建、没标：0 */
      CHECK(bo && pan_wddm_kmod_bo_written_primary(bo) == 0);
      pan_kmod_bo_put(bo);

      pan_wddm_kmod_bo_set_displayable(NULL);           /* 空指针：不做 */
      CHECK(pan_wddm_kmod_bo_written_primary(NULL) == 0);
   }

   /* ---- 10. 忘掉句柄（pan_wddm_kmod_dev_forget_rt_resource）：拷贝式轮换之后应用
    * 缓冲 0x40000ec0 的销毁句柄是临时缓冲的 0x00000212D96C06A0，临时缓冲
    * 0x40001200 的是应用缓冲的 0x00000212D9A0E2A0（开发板实测的句柄）。临时缓冲
    * 销毁：它的 BO 按应用缓冲的句柄 Deallocate2，随后忘掉临时缓冲的句柄——应用
    * 缓冲的 BO 改为按句柄表销毁，最后一次放按句柄表 Deallocate2 一次、不再带
    * 已回收的句柄。别的句柄、空句柄、空设备不改。 ---- */
   {
      void *const rt_app = (void *)(uintptr_t)0x00000212D9A0E2A0ull;
      void *const rt_temp = (void *)(uintptr_t)0x00000212D96C06A0ull;
      struct pan_kmod_bo *app, *temp;

      app = pan_kmod_bo_import_wddm(dev, 0x40000ec0u, 0x818000, true, rt_app, 0);
      temp = pan_kmod_bo_import_wddm(dev, 0x40001200u, 0x7e9000, true, rt_temp, 0);
      CHECK(app && temp);
      CHECK(pan_wddm_kmod_bo_set_rt_resource(app, rt_temp));
      CHECK(pan_wddm_kmod_bo_set_rt_resource(temp, rt_app));

      dealloc_before = fake.dealloc_calls;
      pan_kmod_bo_put(temp);
      CHECK(fake.dealloc_calls == dealloc_before + 1 &&
            fake.dealloc_hres == (HANDLE)rt_app && fake.dealloc_num == 0);
      CHECK(pan_wddm_kmod_dev_forget_rt_resource(dev, rt_app) == 0);   /* 已没有 */
      CHECK(pan_wddm_kmod_dev_forget_rt_resource(dev, rt_temp) == 1);
      CHECK(pan_wddm_kmod_bo_rt_resource(app) == NULL);
      CHECK(!pan_wddm_kmod_bo_set_rt_resource(app, rt_app));         /* 忘掉后不再改 */
      CHECK(pan_wddm_kmod_dev_forget_rt_resource(dev, rt_temp) == 0);
      CHECK(pan_wddm_kmod_dev_forget_rt_resource(dev, NULL) == 0);
      CHECK(pan_wddm_kmod_dev_forget_rt_resource(NULL, rt_temp) == 0);

      dealloc_before = fake.dealloc_calls;
      pan_kmod_bo_put(app);
      CHECK(fake.dealloc_calls == dealloc_before + 1 &&
            fake.dealloc_hres == NULL && fake.dealloc_num == 1 &&
            fake.dealloc_h0 == 0x40000ec0u);
   }

   /* ---- 11. 同一进程打开自己建的分配（A6.1）：运行时回同一个分配句柄，去重按
    * 首次的归属把它当自有（hRTResource 是创建方的）。创建方先销毁时，最后一次放
    * 落在打开来的那份手上：不能拿已被运行时回收的 hRTResource 发 Deallocate2，
    * 交还归属、只放引用。打开方先销毁时创建方仍是最后一次放，按 hRTResource 销毁
    * 恰好一次。两个分配句柄取开发板实测：创建方 0x80000540（投屏宿主的视频暂存
    * 资源）、打开方 0x40001a80（IddCx 交出的帧）。 ---- */
   {
      void *const rt_own = (void *)(uintptr_t)0x00000212D9A0E2A0ull;

      /* 11a. 创建方先销毁 */
      bo = pan_kmod_bo_import_wddm(dev, 0x80000540u, 4096, true, rt_own, 0);
      CHECK(bo != NULL);
      bo2 = pan_kmod_bo_import_wddm(dev, 0x80000540u, 4096, false, NULL, 0);
      CHECK(bo2 == bo && p_atomic_read(&bo->refcnt) == 2);
      dealloc_before = fake.dealloc_calls;
      pan_kmod_bo_put(bo);                     /* 创建方销毁：还有打开来的一份 */
      CHECK(fake.dealloc_calls == dealloc_before);
      CHECK(pan_wddm_kmod_dev_forget_rt_resource(dev, rt_own) == 1);
      CHECK(pan_wddm_kmod_bo_rt_resource(bo2) == NULL);
      pan_kmod_bo_put(bo2);                    /* 最后一次放：只放引用 */
      CHECK(fake.dealloc_calls == dealloc_before);
   }
   {
      void *const rt_own = (void *)(uintptr_t)0x00000212D96C06A0ull;

      /* 11b. 打开方先销毁 */
      bo = pan_kmod_bo_import_wddm(dev, 0x40001a80u, 4096, true, rt_own, 0);
      bo2 = pan_kmod_bo_import_wddm(dev, 0x40001a80u, 4096, false, NULL, 0);
      CHECK(bo != NULL && bo2 == bo && p_atomic_read(&bo->refcnt) == 2);
      dealloc_before = fake.dealloc_calls;
      pan_kmod_bo_put(bo2);                    /* 打开来的那份先放 */
      CHECK(fake.dealloc_calls == dealloc_before);
      CHECK(pan_wddm_kmod_bo_rt_resource(bo) == rt_own);
      pan_kmod_bo_put(bo);                     /* 创建方是最后一次放 */
      CHECK(fake.dealloc_calls == dealloc_before + 1 &&
            fake.dealloc_hres == (HANDLE)rt_own && fake.dealloc_num == 0);
      CHECK(pan_wddm_kmod_dev_forget_rt_resource(dev, rt_own) == 0);
   }

   pan_kmod_dev_destroy(dev);
   pan_wddm_xport_d3dddi_ctx_free(xctx);

   printf("pan_wddm_kmod_bo_import_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
