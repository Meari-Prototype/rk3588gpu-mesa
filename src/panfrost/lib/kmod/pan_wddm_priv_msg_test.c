/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 *一条消息的私有数据上限（128 KB）的 PC 单测（meson test，只 x64
 * host）。
 *
 * 判定是 pan_wddm_kmod_priv.h 的三个纯函数，这里直接传入字段表里的结构长度与分配
 * 个数：1 个、刚好不超、刚好超、远超。字段表与换算见
 * rk3588gpu-win/docs/virtualization/kmd-pv 的 submit-private/design.md"128 KB 上限的换算"，
 * 七个结构的长度就是那里的 20 / 32 / 48 / 56 / 88 / 104 / 336 B。
 *
 * 另一组用例走假回调表（写法照 pan_wddm_kmod_umdetw_test.c）：建一次真的分配，
 * 核对送出的私有数据只有一个分配、长度 48 B，且 Label 与 ExclusiveVmSeq 为 0
 * ——这两个是字段表里标"进程相关"的字段，kmod 这条路上不填任何值。
 *
 * 只输出文本，不建窗口，不访问开发板。末行 RESULT PASS，退出码非 0 表示失败。
 * 文档：UMC-KMOD-DEV
 */

#include "pan_wddm_xport_d3dddi.c"

#include <stdio.h>
#include <string.h>

#include "pan_wddm_kmod.h"
#include "pan_wddm_kmod_priv.h"   /* 三个纯函数与 RKG_ALLOC_PRIV2 */

#define FAKE_RT_ADAPTER     ((HANDLE)(uintptr_t)0x1111222233330001ull)
#define FAKE_RT_DEVICE      ((HANDLE)(uintptr_t)0x1111222233330002ull)
#define FAKE_CREATED_HALLOC 0x400u

/* 字段表里的结构长度（B） */
#define QAI_HDR_BYTES     20u
#define ALLOC_PRIV_BYTES  32u
#define ALLOC_PRIV2_BYTES 48u
#define SURF_PRIV_BYTES   56u
#define STD_ALLOC_BYTES   88u
#define CTX_PRIV_BYTES    104u
#define SUB_PRIV_BYTES    336u

/* 上面的字面量逐个核到实际结构：五个在共享头 driver/rk3588gpu_wddm.h 里，标准
 * 分配只在 KMD 的 driver/alloc.c（不进共享头，故按它的字段算）。 */
RKGPU_W_STATIC_ASSERT(QAI_HDR_BYTES == sizeof(RKG_QAI_PRIV_HDR),
                      "20 B: RKG_QAI_PRIV_HDR");
RKGPU_W_STATIC_ASSERT(ALLOC_PRIV_BYTES == sizeof(RKG_ALLOC_PRIV),
                      "32 B: RKG_ALLOC_PRIV");
RKGPU_W_STATIC_ASSERT(SURF_PRIV_BYTES == sizeof(RKG_SURF_PRIV),
                      "56 B: RKG_SURF_PRIV");
RKGPU_W_STATIC_ASSERT(CTX_PRIV_BYTES == sizeof(RKG_CTX_PRIV),
                      "104 B: RKG_CTX_PRIV");
RKGPU_W_STATIC_ASSERT(SUB_PRIV_BYTES == sizeof(RKG_SUB_PRIV),
                      "336 B: RKG_SUB_PRIV");
/* RKG_ALLOC_PRIV2 之后是 StdMagic、StdType、Width、Height、Format、Pitch、
 * GdiType 七个 4 B 字段，再加 8 B 的刷新率，尾部对齐到 8 补 4 B */
RKGPU_W_STATIC_ASSERT(STD_ALLOC_BYTES ==
                      sizeof(RKG_ALLOC_PRIV2) + 7u * 4u + 8u + 4u,
                      "88 B: RKG_STD_ALLOC_PRIV (driver/alloc.c:131-143)");

static unsigned fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* ---- 纯函数：字节数与上限 ---- */

static void
check_bytes(const char *name, uint32_t num_allocs, uint32_t alloc_priv,
            uint32_t resource_priv, uint64_t want_bytes, bool want_over)
{
   const uint64_t got_bytes =
      pan_wddm_priv_msg_bytes(num_allocs, alloc_priv, resource_priv);
   const bool got_over =
      pan_wddm_priv_msg_over(num_allocs, alloc_priv, resource_priv);
   const bool pass = got_bytes == want_bytes && got_over == want_over;

   printf("%s  %-42s n=%-6u alloc=%3u res=%3u -> %llu bytes, over=%u "
          "(want %llu, over=%u)\n", pass ? "PASS" : "FAIL", name,
          (unsigned)num_allocs, (unsigned)alloc_priv, (unsigned)resource_priv,
          (unsigned long long)got_bytes, (unsigned)got_over,
          (unsigned long long)want_bytes, (unsigned)want_over);

   if (!pass)
      fails++;
}

static void
check_max(const char *name, uint32_t struct_bytes, uint32_t want)
{
   const uint32_t got = pan_wddm_priv_msg_max_allocs(struct_bytes);
   const bool pass = got == want;

   printf("%s  %-42s %3u B -> %u per message (want %u)\n",
          pass ? "PASS" : "FAIL", name, (unsigned)struct_bytes, (unsigned)got,
          (unsigned)want);

   if (!pass)
      fails++;
}

/* ---- 假回调表：只记建分配收到的私有数据，其余回调回成功 ---- */

static struct {
   unsigned alloc_calls;
   UINT alloc_num;
   UINT alloc_priv_size;
   RKG_ALLOC_PRIV2 alloc_priv;
   UINT resource_priv_size;
} fake;

static HRESULT APIENTRY CALLBACK fake_escape(HANDLE ha, const D3DDDICB_ESCAPE *e)
{
   (void)ha; (void)e;      /* DEV_QUERY ×4：buf 全 0 = st 0，即成功 */
   return S_OK;
}

static HRESULT APIENTRY CALLBACK fake_allocate(HANDLE hd, D3DDDICB_ALLOCATE *a)
{
   (void)hd;
   fake.alloc_calls++;
   fake.alloc_num = a->NumAllocations;
   fake.resource_priv_size = a->PrivateDriverDataSize;
   if (a->NumAllocations == 1 && a->pAllocationInfo2) {
      fake.alloc_priv_size = a->pAllocationInfo2[0].PrivateDriverDataSize;
      if (a->pAllocationInfo2[0].pPrivateDriverData &&
          fake.alloc_priv_size >= sizeof(fake.alloc_priv))
         memcpy(&fake.alloc_priv, a->pAllocationInfo2[0].pPrivateDriverData,
                sizeof(fake.alloc_priv));
      a->pAllocationInfo2[0].hAllocation = FAKE_CREATED_HALLOC;
   }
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
   kt_fake.pfnDeallocate2Cb = (rt_pfn_deallocate2_cb)fake_ok2;
   kt_fake.pfnLock2Cb = (rt_pfn_lock2_cb)fake_ok2;
   kt_fake.pfnUnlock2Cb = (rt_pfn_unlock2_cb)fake_ok2;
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

int
main(void)
{
   struct pan_kmod_dev *dev;
   struct pan_kmod_bo *bo;
   void *xctx = NULL;

   /* ---- A. 一条消息最多装几个：按字段表逐行核对 ---- */
   check_max("RKG_QAI_PRIV_HDR", QAI_HDR_BYTES, 6553u);
   check_max("RKG_ALLOC_PRIV", ALLOC_PRIV_BYTES, 4096u);
   check_max("RKG_ALLOC_PRIV2", ALLOC_PRIV2_BYTES, 2730u);
   check_max("RKG_SURF_PRIV", SURF_PRIV_BYTES, 2340u);
   check_max("RKG_STD_ALLOC_PRIV", STD_ALLOC_BYTES, 1489u);
   check_max("RKG_CTX_PRIV", CTX_PRIV_BYTES, 1260u);
   check_max("RKG_SUB_PRIV", SUB_PRIV_BYTES, 390u);
   /* 长度为 0 时回 0，不做除零 */
   check_max("zero-length structure", 0u, 0u);

   /* ---- B. 字节数：kmod 现在的唯一调用（1 个分配、48 B、无资源级私有数据） */
   check_bytes("kmod create, one allocation", 1u, ALLOC_PRIV2_BYTES, 0u,
               ALLOC_PRIV2_BYTES, false);
   /* D3D 用户态驱动建共享资源：资源级 56 B + 一个分配 48 B */
   check_bytes("shared resource, one allocation", 1u, ALLOC_PRIV2_BYTES,
               SURF_PRIV_BYTES, 104u, false);
   /* 刚好不超：2730 x 48 = 131040；再带 32 B 资源级私有数据 = 131072 正好到上限 */
   check_bytes("2730 allocations", 2730u, ALLOC_PRIV2_BYTES, 0u, 131040u, false);
   check_bytes("2730 allocations + 32 B", 2730u, ALLOC_PRIV2_BYTES, 32u,
               131072u, false);
   /* 刚好超：多 1 B，或多一个分配 */
   check_bytes("2730 allocations + 33 B", 2730u, ALLOC_PRIV2_BYTES, 33u,
               131073u, true);
   check_bytes("2731 allocations", 2731u, ALLOC_PRIV2_BYTES, 0u, 131088u, true);
   /* 远超：两个字节宽度的最大值相乘也不溢出 64 位 */
   check_bytes("65535 allocations", 65535u, ALLOC_PRIV2_BYTES, 0u, 3145680u,
               true);
   check_bytes("UINT32_MAX allocations", 0xffffffffu, ALLOC_PRIV2_BYTES, 0u,
               206158430160ull, true);

   /* ---- C. 假回调表：真建一次分配，核对送出的私有数据 ---- */
   kt_fill();
   dev = pan_wddm_kmod_dev_create_from_rt(FAKE_RT_ADAPTER, FAKE_RT_DEVICE,
                                          &kt_fake, NULL, &xctx, 0, NULL);
   CHECK(dev != NULL && xctx != NULL);

   bo = pan_kmod_bo_alloc(dev, NULL, 4096, 0);
   CHECK(bo != NULL && bo->handle == FAKE_CREATED_HALLOC);
   CHECK(fake.alloc_calls == 1);
   /* 一次只建一个分配；私有数据 48 B；没有资源级私有数据 */
   CHECK(fake.alloc_num == 1);
   CHECK(fake.alloc_priv_size == sizeof(RKG_ALLOC_PRIV2));
   CHECK(fake.resource_priv_size == 0);
   /* 字段表里两个进程相关的字段都是 0：kmod 这条路上不填 */
   CHECK(fake.alloc_priv.Base.Magic == RKG_ALLOC_PRIV_MAGIC);
   CHECK(fake.alloc_priv.Base.Version == RKG_ALLOC_PRIV_VERSION_2);
   CHECK(fake.alloc_priv.Base.Label == 0);
   CHECK(fake.alloc_priv.Base.ExclusiveVmSeq == 0);
   CHECK(fake.alloc_priv.Base.BoFlags == 0);
   CHECK(fake.alloc_priv.Size == 4096u);
   printf("PASS  kmod create: NumAllocations=%u per-allocation=%u B "
          "resource=%u B Label=%llu ExclusiveVmSeq=%llx\n",
          (unsigned)fake.alloc_num, (unsigned)fake.alloc_priv_size,
          (unsigned)fake.resource_priv_size,
          (unsigned long long)fake.alloc_priv.Base.Label,
          (unsigned long long)fake.alloc_priv.Base.ExclusiveVmSeq);

   pan_kmod_bo_put(bo);
   pan_kmod_dev_destroy(dev);
   pan_wddm_xport_d3dddi_ctx_free(xctx);

   printf("%s\n", fails == 0 ? "RESULT PASS" : "RESULT FAIL");
   return fails == 0 ? 0 : 1;
}
