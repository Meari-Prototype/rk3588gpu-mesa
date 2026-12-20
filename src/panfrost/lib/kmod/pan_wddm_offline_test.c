/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 离线传输（pan_wddm_offline.c）的 PC 单测（meson test，仅 x64 host）。不发
 * D3DKMT 调用：所有内核入口经传输表打到本文件建的离线传输上。
 *
 * 覆盖：
 *   1. 交 KMT 传输的常量表 pan_wddm_xport_kmt（驱动建设备时实际用的那一张）：
 *      counts 不读不写，出参保持哨兵字节 0x5A；destroy 不释放这张表。两个入口
 *      各调两次，同一原因只写第一行（原文在标准错误输出里，可人工核对只有一行）。
 *      两个入口不核传输类型时，counts 按离线传输的私有结构对常量表加锁，写进
 *      只读数据，进程崩溃；destroy 释放不是堆上分配的表。
 *   2. 真的离线传输（Mali-G610 参数表）：counts 回建表之后的初值，提交数、分配数、
 *      未归还的分配数与两种原因行数都是 0；destroy 正常释放。
 *   3. 空指针：counts 的出参为空、传输为空，destroy 的传输为空，都什么都不做。
 *
 * 其后各节按传输表的真实入口（kmod 与前端在运行时用的同一批函数指针）核对
 * 可观察结果：分页队列回填的句柄与栅栏地址、GPU VA 发放的确定值与顺序（显式
 * 起点不占号、按页对齐、区间用尽回 STATUS_INSUFFICIENT_RESOURCES）、映射与释放
 * 对发放计数的影响、分配的主机内存（Lock2 交出的地址与清零内容）、让出/收回/
 * 驻留/逐出的回填字段、监视栅栏的值与 CPU 等的结果（含 WaitAny 与 TIMEOUT）、
 * 上下文与硬件队列的句柄发放、提交只计数、Escape DEV_QUERY 的四类答案（按参数
 * 表逐字段核对）以及不支持入口的返回码与"同一原因只写一行"计数（counts 的
 * reason_lines 是唯一可观察的计数；同一站点的两类原因共用这一个计数器）。
 *
 * 只输出文本，不建窗口，不访问开发板。末行 RESULT PASS，退出码非 0 表示失败。
 * 文档：D12-CACH-PLUG
 */

#include "pan_wddm_offline.h"
#include "pan_wddm_xport.h"

#include "rk3588gpu_wddm.h"   /* RKG_ALLOC_PRIV2、rkgpu_esc_hdr、RKGPU_ESC_* */
#include "rk3588gpu_uapi.h"   /* DEV_QUERY / VM / GROUP 的答案结构 */

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                            \
   do {                                                                        \
      if (!(cond)) {                                                           \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
         fails++;                                                              \
      }                                                                        \
   } while (0)

/* 与 pan_wddm_offline.c 同值的返回码（该文件按值写，头文件里没有这些宏） */
#define OFF_NOT_SUPPORTED   ((NTSTATUS)0xC00000BBL)
#define OFF_INVALID         ((NTSTATUS)0xC000000DL)
#define OFF_NO_RESOURCES    ((NTSTATUS)0xC000009AL)
#define OFF_TIMEOUT         ((NTSTATUS)0x00000102L)

/* 离线传输的固定发放区间（pan_wddm_offline.c 的 OFFLINE_VA_START/END 与页大小；
 * 本文件按同一组值核对发放的确定结果） */
#define OFF_VA_START   0x0000010000000000ull
#define OFF_VA_END     0x0000020000000000ull
#define OFF_PAGE       4096ull

/* 出参的每个字节都还是哨兵值时回真 */
static int
stats_untouched(const struct pan_wddm_offline_stats *s)
{
   const unsigned char *p = (const unsigned char *)s;

   for (size_t i = 0; i < sizeof(*s); i++) {
      if (p[i] != 0x5Au)
         return 0;
   }
   return 1;
}

/* 一块 RKG_ALLOC_PRIV2 私有数据，size 字节、对齐 0（4 KiB 页） */
static void
fill_priv(RKG_ALLOC_PRIV2 *priv, uint64_t size)
{
   memset(priv, 0, sizeof(*priv));
   priv->Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   priv->Base.Version = (uint16_t)RKG_ALLOC_PRIV_VERSION_2;
   priv->Size = size;
   priv->Alignment = 0;
}

/* 一次 CreateAllocation2，count 个分配；每个分配的私有数据先按 size 填好 */
static NTSTATUS
create_allocs(struct pan_wddm_xport *x, RKG_ALLOC_PRIV2 *privs,
              D3DDDI_ALLOCATIONINFO2 *ais, uint32_t count)
{
   D3DKMT_CREATEALLOCATION ca;

   memset(&ca, 0, sizeof(ca));
   memset(ais, 0, sizeof(*ais) * count);
   for (uint32_t i = 0; i < count; i++) {
      ais[i].pPrivateDriverData = &privs[i];
      ais[i].PrivateDriverDataSize = (UINT)sizeof(privs[i]);
   }
   ca.NumAllocations = count;
   ca.pAllocationInfo2 = ais;
   return x->create_allocation2(x, &ca);
}

static struct pan_wddm_offline_stats
counts(const struct pan_wddm_xport *x)
{
   struct pan_wddm_offline_stats st;

   memset(&st, 0x5A, sizeof(st));
   pan_wddm_offline_counts(x, &st);
   return st;
}

int
main(void)
{
   struct pan_wddm_offline_stats st;
   struct pan_wddm_xport *kmt = (struct pan_wddm_xport *)&pan_wddm_xport_kmt;
   struct pan_wddm_xport *off;

   /* 1. 不是离线传输的表 */
   for (int i = 0; i < 2; i++) {
      memset(&st, 0x5A, sizeof(st));
      pan_wddm_offline_counts(kmt, &st);
      CHECK(stats_untouched(&st));
      pan_wddm_offline_xport_destroy(kmt);
   }
   /* 常量表仍可读，入口没有被改写 */
   CHECK(pan_wddm_xport_kmt.enum_adapters != NULL);

   /* 2. 真的离线传输 */
   off = pan_wddm_offline_xport_create(pan_wddm_offline_props_g610());
   CHECK(off != NULL);
   if (off != NULL) {
      memset(&st, 0x5A, sizeof(st));
      pan_wddm_offline_counts(off, &st);
      CHECK(st.submissions == 0u);
      CHECK(st.allocations == 0u);
      CHECK(st.outstanding_allocations == 0u);
      CHECK(st.reason_lines == 0u);
      CHECK(st.submission_reason_lines == 0u);
      pan_wddm_offline_xport_destroy(off);
   }

   /* 3. 空指针 */
   memset(&st, 0x5A, sizeof(st));
   pan_wddm_offline_counts(NULL, &st);
   CHECK(stats_untouched(&st));
   pan_wddm_offline_counts(kmt, NULL);
   pan_wddm_offline_xport_destroy(NULL);

   /* ---- 4. 分页队列：回填句柄 1/1 与一个本传输的栅栏字，初值 0 ---- */
   off = pan_wddm_offline_xport_create(NULL);   /* 空参数 = G610 */
   CHECK(off != NULL);
   if (off != NULL) {
      D3DKMT_CREATEPAGINGQUEUE pq;
      D3DDDI_DESTROYPAGINGQUEUE dpq;
      D3DDDI_RESERVEGPUVIRTUALADDRESS r;
      D3DDDI_MAPGPUVIRTUALADDRESS m;
      D3DKMT_FREEGPUVIRTUALADDRESS fva;
      uint64_t first_va, second_va;
      uint32_t reasons;

      memset(&pq, 0xA5, sizeof(pq));
      CHECK(off->create_paging_queue(off, &pq) == 0);
      CHECK(pq.hPagingQueue == 1 && pq.hSyncObject == 1);
      CHECK(pq.FenceValueCPUVirtualAddress != NULL &&
            *(volatile uint64_t *)pq.FenceValueCPUVirtualAddress == 0ull);
      CHECK(off->create_paging_queue(off, NULL) == OFF_INVALID);

      memset(&dpq, 0, sizeof(dpq));
      dpq.hPagingQueue = pq.hPagingQueue;
      CHECK(off->destroy_paging_queue(off, &dpq) == 0);
      CHECK(off->destroy_paging_queue(off, NULL) == 0);

      /* ---- 5. GPU VA 预留：按页递增、显式起点不占号、区间用尽回资源不足 ---- */
      memset(&r, 0, sizeof(r));
      r.Size = 0x2000;
      CHECK(off->reserve_gpu_virtual_address(off, &r) == 0);
      CHECK(r.VirtualAddress == OFF_VA_START);
      first_va = r.VirtualAddress;

      r.Size = 0x1000;
      CHECK(off->reserve_gpu_virtual_address(off, &r) == 0);
      CHECK(r.VirtualAddress == OFF_VA_START + 0x2000);
      second_va = r.VirtualAddress;

      /* 非整页的大小按页取整占号：0x1800 占 0x2000 字节 */
      r.Size = 0x1800;
      CHECK(off->reserve_gpu_virtual_address(off, &r) == 0);
      CHECK(r.VirtualAddress == OFF_VA_START + 0x3000 &&
            (r.VirtualAddress & (OFF_PAGE - 1)) == 0);

      /* 显式起点：原样回，不占发放号 */
      r.BaseAddress = 0x40000000ull;
      r.Size = 0x1000;
      CHECK(off->reserve_gpu_virtual_address(off, &r) == 0);
      CHECK(r.VirtualAddress == 0x40000000ull);

      /* 大小为 0 与超出区间：都拒绝，且不占号 */
      r.Size = 0;
      CHECK(off->reserve_gpu_virtual_address(off, &r) == OFF_INVALID);
      r.BaseAddress = 0;
      r.Size = OFF_VA_END - OFF_VA_START + OFF_PAGE;
      st = counts(off);
      reasons = st.reason_lines;
      CHECK(off->reserve_gpu_virtual_address(off, &r) == OFF_NO_RESOURCES);
      CHECK(counts(off).reason_lines == reasons + 1u);

      /* 下一次仍从上一个号继续（失败与显式起点都不动计数器） */
      r.Size = 0x1000;
      CHECK(off->reserve_gpu_virtual_address(off, &r) == 0);
      CHECK(r.VirtualAddress == OFF_VA_START + 0x5000);

      /* ---- 6. 映射同样发放、分页栅栏回 0；显式起点不占号 ---- */
      memset(&m, 0, sizeof(m));
      m.PagingFenceValue = 0xFFFFFFFFFFFFFFFFull;
      m.SizeInPages = 1;
      CHECK(off->map_gpu_virtual_address(off, &m) == 0);
      CHECK(m.VirtualAddress == OFF_VA_START + 0x6000);
      CHECK(m.PagingFenceValue == 0);

      m.BaseAddress = 0;
      m.SizeInPages = 2;
      CHECK(off->map_gpu_virtual_address(off, &m) == 0);
      CHECK(m.VirtualAddress == OFF_VA_START + 0x7000);

      m.BaseAddress = 0x80000000ull;
      m.SizeInPages = 1;
      CHECK(off->map_gpu_virtual_address(off, &m) == 0);
      CHECK(m.VirtualAddress == 0x80000000ull);

      m.BaseAddress = 0;
      m.SizeInPages = 0;
      CHECK(off->map_gpu_virtual_address(off, &m) == OFF_INVALID);
      CHECK(off->map_gpu_virtual_address(off, NULL) == OFF_INVALID);

      /* ---- 7. 释放只记账：发放计数器不回收，下一号继续前进 ---- */
      memset(&fva, 0, sizeof(fva));
      fva.BaseAddress = first_va;
      fva.Size = 0x2000;
      CHECK(off->free_gpu_virtual_address(off, &fva) == 0);
      CHECK(off->free_gpu_virtual_address(off, NULL) == 0);
      r.BaseAddress = 0;
      r.Size = 0x1000;
      CHECK(off->reserve_gpu_virtual_address(off, &r) == 0);
      CHECK(r.VirtualAddress == OFF_VA_START + 0x9000);
      CHECK(second_va == OFF_VA_START + 0x2000);

      /* 页表更新按已完成：不动参数、回 0 */
      {
         struct pan_wddm_update_va_args ua;

         memset(&ua, 0xA5, sizeof(ua));
         CHECK(off->update_gpu_virtual_address(off, &ua) == 0);
         CHECK(off->update_gpu_virtual_address(off, NULL) == 0);
         CHECK(ua.op_count == 0xA5A5A5A5u);
      }

      /* ---- 8. 进程级 VA 记账的键：每个传输一份、互不相同、非 0 ---- */
      {
         struct pan_wddm_xport *off2 =
            pan_wddm_offline_xport_create(pan_wddm_offline_props_g610());
         uint64_t k1 = off->va_share_key(off);

         CHECK(off2 != NULL);
         if (off2 != NULL) {
            uint64_t k2 = off2->va_share_key(off2);

            CHECK(k1 != 0 && k2 != 0 && k1 != k2);
            CHECK(k2 == k1 + 1ull);   /* 键 = 基址 + 递增序号 */
            CHECK((k1 & ~0xffffull) == 0x4f464c0000000000ull);
            pan_wddm_offline_xport_destroy(off2);
         }
         CHECK(off->va_share_key(off) == k1);   /* 只读，不变 */
      }

      /* ---- 9. 分配：主机内存、清零、64 字节对齐、Lock2 交出同一块、写回的
       *      内容再从 Lock2 读得到；计数按建成的分配累加 ---- */
      {
         static const uint64_t sizes[2] = { 0x1000, 0x2000 };
         RKG_ALLOC_PRIV2 privs[2];
         D3DDDI_ALLOCATIONINFO2 ais[2];
         D3DKMT_LOCK2 lk;
         D3DKMT_UNLOCK2 ulk;
         uint8_t *p0, *p1;

         for (int i = 0; i < 2; i++)
            fill_priv(&privs[i], sizes[i]);
         CHECK(create_allocs(off, privs, ais, 2) == 0);
         st = counts(off);
         CHECK(st.allocations == 2u && st.outstanding_allocations == 2u);
         CHECK(ais[0].hAllocation != 0 && ais[1].hAllocation != 0 &&
               ais[0].hAllocation != ais[1].hAllocation);

         memset(&lk, 0, sizeof(lk));
         lk.hAllocation = ais[0].hAllocation;
         CHECK(off->lock2(off, &lk) == 0);
         p0 = lk.pData;
         CHECK(p0 != NULL && ((uintptr_t)p0 & 63u) == 0u);
         CHECK(p0[0] == 0 && p0[sizes[0] - 1] == 0 && p0[0x800] == 0);
         p0[0] = 0x5A;
         p0[0x800] = 0xA5;

         /* 第二次 Lock 给出同一块的地址，写回的内容还在 */
         CHECK(off->lock2(off, &lk) == 0);
         CHECK(lk.pData == (void *)p0);
         CHECK(p0[0] == 0x5A && p0[0x800] == 0xA5);

         memset(&lk, 0, sizeof(lk));
         lk.hAllocation = ais[1].hAllocation;
         CHECK(off->lock2(off, &lk) == 0);
         p1 = lk.pData;
         CHECK(p1 != NULL && p1 != p0 && ((uintptr_t)p1 & 63u) == 0u);

         memset(&ulk, 0, sizeof(ulk));
         ulk.hAllocation = ais[0].hAllocation;
         CHECK(off->unlock2(off, &ulk) == 0);
         CHECK(off->unlock2(off, NULL) == 0);

         /* 未知句柄的 Lock2：拒绝并计一次原因（同一站点之后只计数） */
         st = counts(off);
         reasons = st.reason_lines;
         lk.hAllocation = 0xF00D;
         lk.pData = NULL;
         CHECK(off->lock2(off, &lk) == OFF_INVALID);
         CHECK(lk.pData == NULL);
         CHECK(counts(off).reason_lines == reasons + 1u);

         /* ---- 10. 让出/收回/驻留/逐出：回填字段与返回值 ---- */
         {
            D3DKMT_OFFERALLOCATIONS ofr;
            D3DKMT_RECLAIMALLOCATIONS2 rcl;
            D3DDDI_RECLAIM_RESULT results[2];
            D3DDDI_MAKERESIDENT mr;
            struct pan_wddm_evict_args ev;

            memset(&ofr, 0, sizeof(ofr));
            CHECK(off->offer_allocations(off, &ofr) == 0);
            CHECK(off->offer_allocations(off, NULL) == 0);

            memset(results, 0xFF, sizeof(results));
            memset(&rcl, 0, sizeof(rcl));
            rcl.NumAllocations = 2;
            rcl.pResults = results;
            rcl.PagingFenceValue = 0x5A5A5A5A5A5A5A5Aull;
            CHECK(off->reclaim_allocations(off, &rcl) == 0);
            CHECK(results[0] == D3DDDI_RECLAIM_RESULT_OK &&
                  results[1] == D3DDDI_RECLAIM_RESULT_OK);
            CHECK(rcl.PagingFenceValue == 0);
            CHECK(off->reclaim_allocations(off, NULL) == OFF_INVALID);

            memset(&mr, 0, sizeof(mr));
            mr.PagingFenceValue = 0x123456789ull;
            CHECK(off->make_resident(off, &mr) == 0);
            CHECK(mr.PagingFenceValue == 0);
            CHECK(off->make_resident(off, NULL) == 0);

            memset(&ev, 0xA5, sizeof(ev));
            CHECK(off->evict(off, &ev) == 0);
            CHECK(ev.num_bytes_to_trim == 0);
            CHECK(off->evict(off, NULL) == 0);
         }

         /* 拆分配：按句柄表逐个摘链，未归还计数归零；未知句柄只计数 */
         {
            D3DKMT_DESTROYALLOCATION2 da;
            D3DKMT_HANDLE hs[2] = { ais[0].hAllocation, ais[1].hAllocation };
            uint32_t reasons2;

            memset(&da, 0, sizeof(da));
            da.AllocationCount = 2;
            da.phAllocationList = hs;
            CHECK(off->destroy_allocation2(off, &da, 0) == 0);
            st = counts(off);
            CHECK(st.outstanding_allocations == 0u);
            CHECK(st.allocations == 2u);

            /* 未知句柄：回 0；这个站点的原因已在 Lock2 那条写过，只计数 */
            reasons2 = st.reason_lines;
            da.AllocationCount = 1;
            CHECK(off->destroy_allocation2(off, &da, 0) == 0);
            CHECK(counts(off).reason_lines == reasons2);
            da.AllocationCount = 0;
            CHECK(off->destroy_allocation2(off, NULL, 0) == OFF_INVALID);
         }
      }

      /* ---- 11. 分配参数拒绝与回滚：私有数据不是 RKG_ALLOC_PRIV2 时整批不留；
       *      可共享分配按不支持拒绝并计一次原因 ---- */
      {
         RKG_ALLOC_PRIV2 privs[2];
         D3DDDI_ALLOCATIONINFO2 ais[2];

         fill_priv(&privs[0], 0x1000);
         fill_priv(&privs[1], 0x1000);
         privs[1].Base.Version = RKG_ALLOC_PRIV_VERSION;   /* 版本 1：无尺寸 */
         CHECK(create_allocs(off, privs, ais, 2) == OFF_INVALID);
         CHECK(ais[0].hAllocation == 0 && ais[1].hAllocation == 0);
         CHECK(counts(off).outstanding_allocations == 0u);   /* 第一份已收回 */

         fill_priv(&privs[0], 0x1000);
         CHECK(create_allocs(off, privs, ais, 1) == 0);
         {
            D3DKMT_DESTROYALLOCATION2 da;

            memset(&da, 0, sizeof(da));
            da.AllocationCount = 1;
            da.phAllocationList = (D3DKMT_HANDLE *)&ais[0].hAllocation;
            CHECK(off->destroy_allocation2(off, &da, 0) == 0);
         }
         CHECK(counts(off).outstanding_allocations == 0u);

         fill_priv(&privs[0], 0x1000);
         st = counts(off);
         reasons = st.reason_lines;
         {
            D3DKMT_CREATEALLOCATION ca2;

            memset(&ca2, 0, sizeof(ca2));
            memset(&ais[0], 0, sizeof(ais[0]));
            ais[0].pPrivateDriverData = &privs[0];
            ais[0].PrivateDriverDataSize = (UINT)sizeof(privs[0]);
            ca2.NumAllocations = 1;
            ca2.pAllocationInfo2 = &ais[0];
            ca2.Flags.CreateShared = 1;
            CHECK(off->create_allocation2(off, &ca2) == OFF_NOT_SUPPORTED);
         }
         CHECK(counts(off).reason_lines == reasons + 1u);
         CHECK(off->create_allocation2(off, NULL) == OFF_INVALID);
         CHECK(counts(off).outstanding_allocations == 0u);
      }

      /* ---- 12. 监视栅栏：建/信号/等/毁的值与状态 ---- */
      {
         D3DKMT_CREATESYNCHRONIZATIONOBJECT2 cs;
         D3DKMT_DESTROYSYNCHRONIZATIONOBJECT ds;
         D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU sig;
         D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wt;
         D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sigg;
         D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMGPU wtg;
         D3DKMT_HANDLE hs[2];
         volatile uint64_t *f0, *f1;
         uint64_t sig_vals[2];
         uint64_t wt_vals[2];
         HANDLE ev;

         memset(&cs, 0, sizeof(cs));
         cs.Info.Type = D3DDDI_MONITORED_FENCE;
         cs.Info.MonitoredFence.InitialFenceValue = 7;
         CHECK(off->create_synchronization_object2(off, &cs) == 0);
         CHECK(cs.hSyncObject != 0 &&
               cs.Info.MonitoredFence.FenceValueCPUVirtualAddress != NULL);
         CHECK(*(volatile uint64_t *)cs.Info.MonitoredFence.FenceValueCPUVirtualAddress == 7ull);
         CHECK(cs.Info.MonitoredFence.FenceValueGPUVirtualAddress == 0);
         hs[0] = cs.hSyncObject;
         f0 = cs.Info.MonitoredFence.FenceValueCPUVirtualAddress;

         cs.Info.MonitoredFence.InitialFenceValue = 0;
         CHECK(off->create_synchronization_object2(off, &cs) == 0 &&
               cs.hSyncObject != hs[0]);
         hs[1] = cs.hSyncObject;
         f1 = cs.Info.MonitoredFence.FenceValueCPUVirtualAddress;
         CHECK(f1 != NULL && f1 != f0 && *f1 == 0ull);

         /* 只支持监视栅栏：别的类型回不支持并计一次原因 */
         st = counts(off);
         reasons = st.reason_lines;
         cs.Info.Type = D3DDDI_SYNCHRONIZATION_MUTEX;
         CHECK(off->create_synchronization_object2(off, &cs) == OFF_NOT_SUPPORTED);
         CHECK(counts(off).reason_lines == reasons + 1u);
         CHECK(off->create_synchronization_object2(off, NULL) == OFF_INVALID);

         /* CPU 信号：两个对象一次写成给定值 */
         sig_vals[0] = 11;
         sig_vals[1] = 4;
         memset(&sig, 0, sizeof(sig));
         sig.ObjectCount = 2;
         sig.ObjectHandleArray = hs;
         sig.FenceValueArray = sig_vals;
         CHECK(off->signal_synchronization_object_from_cpu(off, &sig) == 0);
         CHECK(*f0 == 11ull && *f1 == 4ull);

         /* 未知句柄：回参数无效，已找到的对象照样写成新值（同一站点只计一次） */
         sig.ObjectCount = 1;
         sig.ObjectHandleArray = (D3DKMT_HANDLE[]){ 0xBEEF };
         sig.FenceValueArray = (uint64_t[]){ 5 };
         CHECK(off->signal_synchronization_object_from_cpu(off, &sig) == OFF_INVALID);
         CHECK(off->signal_synchronization_object_from_cpu(off, NULL) == OFF_INVALID);
         CHECK(*f0 == 11ull && *f1 == 4ull);

         /* GPU 信号立即写成给定值（提交不执行） */
         memset(&sigg, 0, sizeof(sigg));
         sigg.ObjectCount = 2;
         sigg.ObjectHandleArray = hs;
         sigg.MonitoredFenceValueArray = (uint64_t[]){ 20, 21 };
         CHECK(off->signal_synchronization_object_from_gpu(off, &sigg, 1) == 0);
         CHECK(*f0 == 20ull && *f1 == 21ull);
         CHECK(off->signal_synchronization_object_from_gpu(off, NULL, 1) == OFF_INVALID);

         /* CPU 等：全部满足回 0 并置位异步事件 */
         ev = CreateEventA(NULL, TRUE, FALSE, NULL);
         CHECK(ev != NULL);
         if (ev != NULL) {
            memset(&wt, 0, sizeof(wt));
            wt.ObjectCount = 1;
            wt.ObjectHandleArray = hs;
            wt_vals[0] = 20;
            wt.FenceValueArray = wt_vals;
            wt.hAsyncEvent = ev;
            CHECK(off->wait_for_synchronization_object_from_cpu(off, &wt) == 0);
            CHECK(WaitForSingleObject(ev, 0) == WAIT_OBJECT_0);

            /* 未到点：回 STATUS_TIMEOUT，事件不置位 */
            ResetEvent(ev);
            wt_vals[0] = 21;
            CHECK(off->wait_for_synchronization_object_from_cpu(off, &wt) == OFF_TIMEOUT);
            CHECK(WaitForSingleObject(ev, 0) == WAIT_TIMEOUT);

            /* WaitAny：任一满足即回 0 */
            ResetEvent(ev);
            wt.ObjectCount = 2;
            wt_vals[0] = 20;
            wt_vals[1] = 99;
            wt.Flags.WaitAny = 1;
            CHECK(off->wait_for_synchronization_object_from_cpu(off, &wt) == 0);
            CHECK(WaitForSingleObject(ev, 0) == WAIT_OBJECT_0);

            /* 没有任何对象满足的 WaitAny 同样超时 */
            ResetEvent(ev);
            wt_vals[0] = 99;
            wt_vals[1] = 99;
            CHECK(off->wait_for_synchronization_object_from_cpu(off, &wt) == OFF_TIMEOUT);
            CHECK(WaitForSingleObject(ev, 0) == WAIT_TIMEOUT);
            CloseHandle(ev);
         }
         CHECK(off->wait_for_synchronization_object_from_cpu(off, NULL) == OFF_INVALID);

         /* GPU 等：任务不执行，等待本身立即满足 */
         memset(&wtg, 0, sizeof(wtg));
         wtg.ObjectCount = 1;
         wtg.ObjectHandleArray = hs;
         wtg.MonitoredFenceValueArray = (uint64_t[]){ 100 };
         CHECK(off->wait_for_synchronization_object_from_gpu(off, &wtg, 1) == 0);
         CHECK(off->wait_for_synchronization_object_from_gpu(off, NULL, 1) == 0);

         /* 毁：之后按句柄信号回参数无效（原因站点与上面共用，只计数） */
         memset(&ds, 0, sizeof(ds));
         ds.hSyncObject = hs[1];
         CHECK(off->destroy_synchronization_object(off, &ds) == 0);
         CHECK(off->destroy_synchronization_object(off, NULL) == OFF_INVALID);
         st = counts(off);
         reasons = st.reason_lines;
         sig.ObjectCount = 1;
         sig.ObjectHandleArray = &hs[1];
         sig.FenceValueArray = (uint64_t[]){ 30 };
         CHECK(off->signal_synchronization_object_from_cpu(off, &sig) == OFF_INVALID);
         CHECK(counts(off).reason_lines == reasons);
         CHECK(*f0 == 20ull);   /* 别的对象不受影响 */

         ds.hSyncObject = hs[0];
         CHECK(off->destroy_synchronization_object(off, &ds) == 0);
      }

      /* ---- 13. 上下文、硬件队列与提交：句柄发放与只计数 ---- */
      {
         D3DKMT_CREATECONTEXTVIRTUAL cc;
         D3DKMT_CREATEHWQUEUE cq;
         D3DKMT_SUBMITCOMMAND sc;
         D3DKMT_SUBMITCOMMANDTOHWQUEUE sq;
         D3DKMT_SUBMITWAITFORSYNCOBJECTSTOHWQUEUE sw;
         D3DKMT_SUBMITSIGNALSYNCOBJECTSTOHWQUEUE ss;
         uint64_t hc0 = 0, hc1 = 0;
         uint64_t q0 = 0, q1 = 0;
         uint32_t subs, sub_lines;

         memset(&cc, 0, sizeof(cc));
         CHECK(off->create_context_virtual(off, &cc, &hc0) == 0);
         CHECK(cc.hContext == 1 && hc0 == 1);
         CHECK(off->create_context_virtual(off, &cc, &hc1) == 0);
         CHECK(cc.hContext == 2 && hc1 == 2);
         CHECK(off->create_context_virtual(off, NULL, &hc1) == OFF_INVALID);
         CHECK(off->create_context_virtual(off, &cc, NULL) == OFF_INVALID);
         CHECK(off->destroy_context(off, hc0) == 0);

         memset(&cq, 0, sizeof(cq));
         CHECK(off->create_hw_queue(off, &cq, hc0, &q0) == 0);
         CHECK(cq.hHwQueue == 1 && q0 == 1);
         CHECK(cq.hHwQueueProgressFence != 0);
         CHECK(cq.HwQueueProgressFenceCPUVirtualAddress != NULL &&
               *(volatile uint64_t *)cq.HwQueueProgressFenceCPUVirtualAddress == 0ull);
         CHECK(cq.HwQueueProgressFenceGPUVirtualAddress == 0);
         CHECK(off->create_hw_queue(off, &cq, hc0, &q1) == 0 && q1 == 2);
         CHECK(off->create_hw_queue(off, NULL, hc0, &q1) == OFF_INVALID);
         CHECK(off->create_hw_queue(off, &cq, hc0, NULL) == OFF_INVALID);

         st = counts(off);
         subs = st.submissions;
         sub_lines = st.submission_reason_lines;

         memset(&sc, 0, sizeof(sc));
         sc.Commands = 0x10000;
         CHECK(off->submit_command(off, &sc, hc0) == 0);
         memset(&sq, 0, sizeof(sq));
         CHECK(off->submit_command_to_hw_queue(off, &sq, q0) == 0);
         st = counts(off);
         CHECK(st.submissions == subs + 2u);
         /* 提交只写第一行原因，之后只计数 */
         CHECK(st.submission_reason_lines == sub_lines + 1u);

         /* 队列上的等与信号：等的返回 0；信号遇到未知句柄回参数无效 */
         memset(&sw, 0, sizeof(sw));
         sw.ObjectCount = 1;
         sw.ObjectHandleArray = (D3DKMT_HANDLE[]){ 0x4242 };
         sw.FenceValueArray = (uint64_t[]){ 1 };
         CHECK(off->submit_wait_for_sync_objects_to_hw_queue(off, &sw, q0) == 0);
         CHECK(off->submit_wait_for_sync_objects_to_hw_queue(off, NULL, q0) == 0);

         memset(&ss, 0, sizeof(ss));
         ss.ObjectCount = 1;
         ss.ObjectHandleArray = (D3DKMT_HANDLE[]){ 0x4242 };
         ss.FenceValueArray = (uint64_t[]){ 1 };
         CHECK(off->submit_signal_sync_objects_to_hw_queue(off, &ss, q1) == OFF_INVALID);
         CHECK(off->submit_signal_sync_objects_to_hw_queue(off, NULL, q1) == OFF_INVALID);

         CHECK(off->destroy_hw_queue(off, q0) == 0);
         CHECK(off->destroy_hw_queue(off, q1) == 0);
      }

      /* ---- 14. Escape：DEV_QUERY 四类答案与参数表逐字段一致；VM/GROUP 状态；
       *      未知类型与未知码回不支持并计一次原因（两者共用同一原因站点） ---- */
      {
         uint8_t buf[256];
         D3DKMT_ESCAPE esc;
         rkgpu_esc_hdr *hdr = (rkgpu_esc_hdr *)buf;
         struct rkgpu_panthor_dev_query *q =
            (struct rkgpu_panthor_dev_query *)(buf + RKGPU_ESC_ARGS_OFFSET);

#define ESC_BEGIN(code_)                                                      \
         do {                                                                 \
            memset(buf, 0x5A, sizeof(buf));                                   \
            hdr->magic = RKGPU_ESC_MAGIC;                                     \
            hdr->abi = RKGPU_WDDM_ABI_VERSION;                                \
            hdr->total_size = (uint32_t)sizeof(buf);                          \
            hdr->code = (code_);                                              \
            memset(&esc, 0, sizeof(esc));                                     \
            esc.pPrivateDriverData = buf;                                     \
            esc.PrivateDriverDataSize = (UINT)sizeof(buf);                    \
         } while (0)

         /* GPU_INFO：全部字段取参数表 */ {
            const struct pan_wddm_offline_props *p =
               pan_wddm_offline_props_g610();
            struct rkgpu_panthor_gpu_info *gi =
               (struct rkgpu_panthor_gpu_info *)(buf + RKGPU_ESC_ARGS_OFFSET + 16);

            ESC_BEGIN(RKGPU_ESC_PANTHOR_DEV_QUERY);
            q->type = RKGPU_PANTHOR_DEV_QUERY_GPU_INFO;
            q->size = (uint32_t)sizeof(*gi);
            q->pointer = RKGPU_ESC_ARGS_OFFSET + 16;
            hdr->args_size = sizeof(*q);
            CHECK(off->escape(off, &esc, 0) == 0);
            CHECK(gi->gpu_id == p->gpu_id && gi->gpu_id == 0xa8670005u);
            CHECK(gi->tiler_features == p->tiler_features);
            CHECK(gi->mem_features == p->mem_features);
            CHECK(gi->mmu_features == p->mmu_features);
            CHECK(gi->shader_present == p->shader_present &&
                  gi->shader_present == 0x50005ull);
            CHECK(gi->selected_coherency == RKGPU_PANTHOR_GPU_COHERENCY_NONE);
         }

         /* CSIF_INFO：cs_reg_count 96 */ {
            struct rkgpu_panthor_csif_info *ci =
               (struct rkgpu_panthor_csif_info *)(buf + RKGPU_ESC_ARGS_OFFSET + 16);

            ESC_BEGIN(RKGPU_ESC_PANTHOR_DEV_QUERY);
            q->type = RKGPU_PANTHOR_DEV_QUERY_CSIF_INFO;
            q->size = (uint32_t)sizeof(*ci);
            q->pointer = RKGPU_ESC_ARGS_OFFSET + 16;
            CHECK(off->escape(off, &esc, 0) == 0);
            CHECK(ci->cs_reg_count == 96 && ci->csg_slot_count == 8 &&
                  ci->cs_slot_count == 8 && ci->scoreboard_slot_count == 8);
         }

         /* 时间戳与组优先级 */ {
            struct rkgpu_panthor_timestamp_info *ti =
               (struct rkgpu_panthor_timestamp_info *)(buf + RKGPU_ESC_ARGS_OFFSET + 16);
            struct rkgpu_panthor_group_priorities_info *pi =
               (struct rkgpu_panthor_group_priorities_info *)(buf + RKGPU_ESC_ARGS_OFFSET + 16);

            ESC_BEGIN(RKGPU_ESC_PANTHOR_DEV_QUERY);
            q->type = RKGPU_PANTHOR_DEV_QUERY_TIMESTAMP_INFO;
            q->size = (uint32_t)sizeof(*ti);
            q->pointer = RKGPU_ESC_ARGS_OFFSET + 16;
            CHECK(off->escape(off, &esc, 0) == 0);
            CHECK(ti->timestamp_frequency == 24000000ull && ti->current_timestamp == 1);

            ESC_BEGIN(RKGPU_ESC_PANTHOR_DEV_QUERY);
            q->type = RKGPU_PANTHOR_DEV_QUERY_GROUP_PRIORITIES_INFO;
            q->size = (uint32_t)sizeof(*pi);
            q->pointer = RKGPU_ESC_ARGS_OFFSET + 16;
            CHECK(off->escape(off, &esc, 0) == 0);
            CHECK(pi->allowed_mask == 0xF);
         }

         /* size = 0 只问大小：不写输出区 */ {
            ESC_BEGIN(RKGPU_ESC_PANTHOR_DEV_QUERY);
            q->type = RKGPU_PANTHOR_DEV_QUERY_GPU_INFO;
            q->size = 0;
            q->pointer = 0;
            CHECK(off->escape(off, &esc, 0) == 0);
            CHECK(buf[RKGPU_ESC_ARGS_OFFSET + 16] == 0x5A);
         }

         /* 未知类型回不支持并计一次原因；pointer 越界回参数无效 */ {
            uint32_t reasons2;

            ESC_BEGIN(RKGPU_ESC_PANTHOR_DEV_QUERY);
            q->type = 7;
            q->size = 16;
            q->pointer = RKGPU_ESC_ARGS_OFFSET + 16;
            st = counts(off);
            reasons2 = st.reason_lines;
            CHECK(off->escape(off, &esc, 0) == OFF_NOT_SUPPORTED);
            CHECK(counts(off).reason_lines == reasons2 + 1u);

            ESC_BEGIN(RKGPU_ESC_PANTHOR_DEV_QUERY);
            q->type = RKGPU_PANTHOR_DEV_QUERY_GPU_INFO;
            q->size = 16;
            q->pointer = sizeof(buf) - 8;   /* 8 字节放不下 16 字节的答案 */
            CHECK(off->escape(off, &esc, 0) == OFF_INVALID);
            q->pointer = 4;                 /* 落在信封里 */
            CHECK(off->escape(off, &esc, 0) == OFF_INVALID);
         }

         /* 信封本身不合格：magic、total_size、空指针 */
         {
            D3DKMT_ESCAPE bad;

            memset(&bad, 0, sizeof(bad));
            CHECK(off->escape(off, &bad, 0) == OFF_INVALID);
            ESC_BEGIN(RKGPU_ESC_PANTHOR_DEV_QUERY);
            hdr->magic = 0;
            CHECK(off->escape(off, &esc, 0) == OFF_INVALID);
            ESC_BEGIN(RKGPU_ESC_PANTHOR_DEV_QUERY);
            hdr->total_size = (uint32_t)sizeof(buf) - 8;
            CHECK(off->escape(off, &esc, 0) == OFF_INVALID);
         }

         /* VM 与组状态：USABLE / 无故障 */
         {
            struct rkgpu_panthor_vm_get_state *vm =
               (struct rkgpu_panthor_vm_get_state *)(buf + RKGPU_ESC_ARGS_OFFSET);
            struct rkgpu_panthor_group_get_state *gs =
               (struct rkgpu_panthor_group_get_state *)(buf + RKGPU_ESC_ARGS_OFFSET);

            ESC_BEGIN(RKGPU_ESC_VM_GET_STATE);
            CHECK(off->escape(off, &esc, 0) == 0);
            CHECK(vm->state == RKGPU_PANTHOR_VM_STATE_USABLE);

            ESC_BEGIN(RKGPU_ESC_GROUP_GET_STATE);
            CHECK(off->escape(off, &esc, 0) == 0);
            CHECK(gs->state == 0 && gs->fatal_queues == 0);

            /* 装入长度不足：回参数无效 */
            ESC_BEGIN(RKGPU_ESC_VM_GET_STATE);
            esc.PrivateDriverDataSize = RKGPU_ESC_ARGS_OFFSET + 4;
            CHECK(off->escape(off, &esc, 0) == OFF_INVALID);
         }

         /* 其余 escape 码回不支持；与上面的未知查询共用原因站点，不再计数 */
         {
            uint32_t reasons3;

            ESC_BEGIN(0xC99u);
            st = counts(off);
            reasons3 = st.reason_lines;
            CHECK(off->escape(off, &esc, 0) == OFF_NOT_SUPPORTED);
            CHECK(off->escape(off, &esc, 0) == OFF_NOT_SUPPORTED);
            CHECK(counts(off).reason_lines == reasons3);
            CHECK(off->escape(off, NULL, 0) == OFF_INVALID);
         }
#undef ESC_BEGIN
      }

      /* ---- 15. 没有适配器/显示/共享/视频的入口：回不支持，出参清零，
       *      同一入口只计一次原因 ---- */
      {
         D3DKMT_ADAPTERINFO *adapters = (D3DKMT_ADAPTERINFO *)0x1;
         ULONG n = 0xBEEF;
         struct pan_wddm_memory_info_args mi;
         uint32_t reasons4;

         st = counts(off);
         reasons4 = st.reason_lines;

         CHECK(off->enum_adapters(off, &adapters, &n) == -1);
         CHECK(adapters == NULL && n == 0);
         CHECK(off->enum_adapters(off, &adapters, &n) == -1);
         CHECK(counts(off).reason_lines == reasons4 + 1u);

         memset(&mi, 0x5A, sizeof(mi));
         mi.budget = 0x1111;
         mi.current_usage = 0x2222;
         CHECK(off->query_video_memory_info(off, &mi) == OFF_NOT_SUPPORTED);
         CHECK(mi.budget == 0 && mi.current_usage == 0);
         CHECK(counts(off).reason_lines == reasons4 + 2u);

         CHECK(off->query_adapter_info(off, NULL) == OFF_NOT_SUPPORTED);
         CHECK(off->create_device(off, NULL) == OFF_NOT_SUPPORTED);
         CHECK(off->destroy_device(off, NULL) == OFF_NOT_SUPPORTED);
         CHECK(off->close_adapter(off, NULL) == OFF_NOT_SUPPORTED);
         CHECK(off->open_adapter_from_luid(off, NULL) == OFF_NOT_SUPPORTED);
         CHECK(off->query_resource_info(off, NULL) == OFF_NOT_SUPPORTED);
         CHECK(off->open_resource2(off, NULL) == OFF_NOT_SUPPORTED);
         CHECK(off->share_objects(off, NULL) == OFF_NOT_SUPPORTED);
         CHECK(off->acquire_keyed_mutex2(off, NULL) == OFF_NOT_SUPPORTED);
         CHECK(off->release_keyed_mutex2(off, NULL) == OFF_NOT_SUPPORTED);
         CHECK(off->destroy_keyed_mutex(off, NULL) == OFF_NOT_SUPPORTED);
         CHECK(off->query_resource_info_from_nt_handle(off, NULL) == OFF_NOT_SUPPORTED);
         CHECK(off->open_resource_from_nt_handle(off, NULL) == OFF_NOT_SUPPORTED);
         /* 精确 15 行，不是"至少 15 行"：offline_reason（pan_wddm_offline.c:133-145）
          * 只在每个站点首次记录时 +1（p_atomic_inc_return(&logged) 回 1 才写行并
          * 加计数），所以这里数的就是"每个站点各一行"——enum_adapters 两次调用共用
          * OFFLINE_UNSUP_ENUM_ADAPTERS 只记 1 行，query_video_memory_info 1 行，
          * 其余 13 个不支持入口各 1 行（open_nt_handle_from_name 在下面才调，不在
          * 这一批里），合计 15。>= 只要求"不少于 15"，某处多记一行（16）就全绿；
          * == 要求净额正好 15，多记或少记都红（实测：单站漏记 14 红、单站多记
          * 16 红；同一份多记变异下旧 >= 全绿）。能力边界：一对恰好抵消的"漏记 +
          * 多记"（净额仍是 15）任何总数断言都看不出，要抓那种只能给每个站点单独
          * 计数，这里不假装能覆盖。 */
         CHECK(counts(off).reason_lines == reasons4 + 15u);

         /* 按名字取 NT 句柄：出参清零（句柄 NULL、会话号 UINT32_MAX） */
         {
            struct pan_wddm_open_nt_name_args na;

            memset(&na, 0x5A, sizeof(na));
            na.nt_handle = (void *)0x1;
            na.session_id = 0;
            CHECK(off->open_nt_handle_from_name(off, &na) == OFF_NOT_SUPPORTED);
            CHECK(na.nt_handle == NULL && na.session_id == UINT32_MAX);
         }
      }

      /* ---- 16. 计数按操作累加：两次提交、四次分配、无未归还分配 ---- */
      st = counts(off);
      CHECK(st.allocations == 4u);   /* 第 9 节 2 个 + 第 11 节 2 个（含回滚前建成的那份） */
      CHECK(st.outstanding_allocations == 0u);
      CHECK(st.submissions == 2u);
      CHECK(st.submission_reason_lines == 1u);
      CHECK(st.reason_lines > 0u);

      /* 带仍未归还的分配与栅栏销毁：一并收回，不崩溃 */
      {
         RKG_ALLOC_PRIV2 priv;
         D3DDDI_ALLOCATIONINFO2 ai;
         D3DKMT_CREATESYNCHRONIZATIONOBJECT2 cs;

         fill_priv(&priv, 0x1000);
         CHECK(create_allocs(off, &priv, &ai, 1) == 0);
         memset(&cs, 0, sizeof(cs));
         cs.Info.Type = D3DDDI_MONITORED_FENCE;
         CHECK(off->create_synchronization_object2(off, &cs) == 0);
         CHECK(counts(off).outstanding_allocations == 1u);
      }
      pan_wddm_offline_xport_destroy(off);
   }

   printf("RESULT %s\n", fails ? "FAIL" : "PASS");
   return fails ? 1 : 0;
}
