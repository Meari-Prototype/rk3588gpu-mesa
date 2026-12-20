/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 不连适配器的 pan_wddm 传输的单测（meson test，只 x64 host）：用
 * pan_wddm_offline.h 建一张传输，再经 pan_wddm_kmod_dev_create_with_xport 建真
 * 的 kmod 设备。只输出文本，不建窗口，不碰开发板。
 *
 * 覆盖：
 *   1. 离线设备与假 kmod（tests/d3d12_fake_kmod.c，符合开发板实测值的应答）的
 *      props 逐字段相同：GPU 号 0xa8670005、核心掩码 0x50005 与其余全部字段。
 *   2. 64 KiB 分配：地址 64 字节对齐、写入图样读回相同、拆分配后未归还数为 0。
 *   3. 连续映射 3 段 GPU 虚拟地址：按页对齐、递增、互不重叠。
 *   4. 建上下文、提交 3 次并各信号一次：提交计数为 3，提交原因行只写一行，监视
 *      栅栏依次为 1、2、3。
 *   5. 适配器与共享入口返回 STATUS_NOT_SUPPORTED，各写一行原因，再调不再写。
 *   6. 两个线程各建拆 1000 个分配：未归还数为 0，句柄不重复。
 *
 * 末行 d3d12_offline_kmod_test: PASS (0 checks failed)，退出码 0 表示通过。
 */
// 文档：D12-CACH-PLUG

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c11/threads.h"

#include "lib/kmod/pan_wddm_kmod.h"
#include "lib/kmod/pan_wddm_offline.h"

#include "rk3588gpu_wddm.h"
#include "rk3588gpu_uapi.h"

#include "d3d12_fake_kmod.h"

/* 与内核同值的返回码（本测试不 include ntddk 的 STATUS_* 宏） */
#define TEST_STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)

#define TEST_PAGE_SIZE 4096u
#define TEST_ALLOC_SIZE (64u * 1024u)
#define TEST_THREAD_ALLOCS 1000

static int failures;

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
   } while (0)

/* 两份 props 逐字段比较。gpu_id 与其余每个字段都比：编译器只由这些输入与变体号
 * 决定，一项不同就说明离线参数没对上开发板。 */
static bool
props_equal(const struct pan_kmod_dev_props *a,
            const struct pan_kmod_dev_props *b)
{
   return a->gpu_id == b->gpu_id && a->gpu_variant == b->gpu_variant &&
          a->shader_present == b->shader_present &&
          a->tiler_features == b->tiler_features &&
          a->mem_features == b->mem_features &&
          a->mmu_features == b->mmu_features &&
          a->afbc_features == b->afbc_features &&
          a->gpu_can_query_timestamp == b->gpu_can_query_timestamp &&
          a->timestamp_device_coherent == b->timestamp_device_coherent &&
          a->timestamp_frequency == b->timestamp_frequency &&
          a->allowed_group_priorities_mask == b->allowed_group_priorities_mask &&
          a->supported_bo_flags == b->supported_bo_flags &&
          a->is_io_coherent == b->is_io_coherent &&
          a->max_threads_per_core == b->max_threads_per_core &&
          a->max_tasks_per_core == b->max_tasks_per_core &&
          a->max_threads_per_wg == b->max_threads_per_wg &&
          a->num_registers_per_core == b->num_registers_per_core &&
          a->max_tls_instance_per_core == b->max_tls_instance_per_core &&
          memcmp(a->texture_features, b->texture_features,
                 sizeof(a->texture_features)) == 0;
}

/* 建一块分配（私有数据与 kmod 的 wddm_bo_alloc 同形） */
static NTSTATUS
alloc_one(struct pan_wddm_xport *xport, uint64_t size, uint32_t *out_handle)
{
   RKG_ALLOC_PRIV2 priv;
   D3DDDI_ALLOCATIONINFO2 ai;
   D3DKMT_CREATEALLOCATION ca;

   memset(&priv, 0, sizeof(priv));
   priv.Base.Magic = RKG_ALLOC_PRIV_MAGIC;
   priv.Base.Version = (uint16_t)RKG_ALLOC_PRIV_VERSION_2;
   priv.Size = size;

   memset(&ai, 0, sizeof(ai));
   ai.pPrivateDriverData = &priv;
   ai.PrivateDriverDataSize = (UINT)sizeof(priv);

   memset(&ca, 0, sizeof(ca));
   ca.NumAllocations = 1;
   ca.pAllocationInfo2 = &ai;

   NTSTATUS nt = xport->create_allocation2(xport, &ca);

   *out_handle = ai.hAllocation;
   return nt;
}

static NTSTATUS
free_one(struct pan_wddm_xport *xport, uint32_t handle)
{
   const D3DKMT_HANDLE handles[1] = { handle };
   D3DKMT_DESTROYALLOCATION2 da;

   memset(&da, 0, sizeof(da));
   da.phAllocationList = handles;
   da.AllocationCount = 1;
   return xport->destroy_allocation2(xport, &da, 0);
}

struct alloc_thread {
   struct pan_wddm_xport *xport;
   uint32_t handles[TEST_THREAD_ALLOCS];
   bool ok;
};

static int
alloc_thread_main(void *arg)
{
   struct alloc_thread *t = arg;

   t->ok = true;
   for (unsigned i = 0; i < TEST_THREAD_ALLOCS; i++) {
      D3DKMT_LOCK2 lock;
      uint32_t handle = 0;

      if (alloc_one(t->xport, TEST_PAGE_SIZE, &handle) != 0 || handle == 0) {
         t->ok = false;
         return 1;
      }
      t->handles[i] = handle;

      memset(&lock, 0, sizeof(lock));
      lock.hAllocation = handle;
      if (t->xport->lock2(t->xport, &lock) != 0 || lock.pData == NULL ||
          ((uintptr_t)lock.pData & 63) != 0) {
         t->ok = false;
         return 1;
      }
      /* 每块写自己的一个字节：映射确实各归各的分配 */
      ((uint8_t *)lock.pData)[i % TEST_PAGE_SIZE] = (uint8_t)i;
      D3DKMT_UNLOCK2 unlock;

      memset(&unlock, 0, sizeof(unlock));
      unlock.hAllocation = handle;
      t->xport->unlock2(t->xport, &unlock);

      if (free_one(t->xport, handle) != 0) {
         t->ok = false;
         return 1;
      }
   }
   return 0;
}

int
main(void)
{
   /* 假 kmod 的状态含 1 MiB 的映射区，不放栈上 */
   static struct d3d12_fake_kmod fk;
   struct pan_kmod_dev *fake_dev = NULL;
   struct pan_wddm_xport *xport = NULL;
   struct pan_kmod_dev *dev = NULL;
   struct pan_wddm_offline_stats counts;
   uint32_t handle = 0;
   uint64_t va[3] = { 0, 0, 0 };
   uint64_t fenced[3] = { 0, 0, 0 };
   uint32_t reason_lines;

   d3d12_fake_kmod_init(&fk);
   fk.props = true;

   printf("D12-CACH: offline pan_wddm transport\n");

   /* 1. 与假 kmod 设备逐字段对照 */
   fake_dev = d3d12_fake_kmod_build_dev(&fk, &fk.full_xport);
   CHECK(fake_dev != NULL, "preset kmod device with the board DEV_QUERY values");
   CHECK(fake_dev != NULL && fake_dev->props.gpu_id == 0xa8670005u,
         "the board GPU id is 0xa8670005");
   CHECK(fake_dev != NULL && fake_dev->props.shader_present == 0x50005u,
         "the board core mask is 0x50005");

   xport = pan_wddm_offline_xport_create(pan_wddm_offline_props_g610());
   CHECK(xport != NULL, "offline transport created");
   if (xport == NULL)
      goto out;

   /* 传输表的每一项都要有实现，且都不能与 KMT 传输的同名项相同：相同就说明这一
    * 项落到真内核，离线传输在没有适配器的机器上会调 D3DKMT*。按 pan_wddm_xport
    * 的成员名逐项对照，不按字节偏移扫描；成员数与头文件一致，漏写一项时计数
    * 对不上 */
   {
      const struct pan_wddm_xport *kmt = &pan_wddm_xport_kmt;
      unsigned compared = 0;
      bool entries_ok = true;

#define CHECK_ENTRY(member)                                                \
   do {                                                                    \
      compared++;                                                          \
      if (xport->member == NULL || xport->member == kmt->member) {         \
         printf("  info transport entry %s is %s\n", #member,              \
                xport->member == NULL ? "NULL" : "the KMT entry");         \
         entries_ok = false;                                               \
      }                                                                    \
   } while (0)

      CHECK_ENTRY(enum_adapters);
      CHECK_ENTRY(open_adapter_from_luid);
      CHECK_ENTRY(create_device);
      CHECK_ENTRY(destroy_device);
      CHECK_ENTRY(close_adapter);
      CHECK_ENTRY(query_adapter_info);
      CHECK_ENTRY(create_allocation2);
      CHECK_ENTRY(destroy_allocation2);
      CHECK_ENTRY(lock2);
      CHECK_ENTRY(unlock2);
      CHECK_ENTRY(offer_allocations);
      CHECK_ENTRY(reclaim_allocations);
      CHECK_ENTRY(create_paging_queue);
      CHECK_ENTRY(destroy_paging_queue);
      CHECK_ENTRY(map_gpu_virtual_address);
      CHECK_ENTRY(free_gpu_virtual_address);
      CHECK_ENTRY(make_resident);
      CHECK_ENTRY(evict);
      CHECK_ENTRY(query_video_memory_info);
      CHECK_ENTRY(create_synchronization_object2);
      CHECK_ENTRY(destroy_synchronization_object);
      CHECK_ENTRY(signal_synchronization_object_from_cpu);
      CHECK_ENTRY(wait_for_synchronization_object_from_cpu);
      CHECK_ENTRY(wait_for_synchronization_object_from_gpu);
      CHECK_ENTRY(signal_synchronization_object_from_gpu);
      CHECK_ENTRY(escape);
      CHECK_ENTRY(create_context_virtual);
      CHECK_ENTRY(destroy_context);
      CHECK_ENTRY(submit_command);
      CHECK_ENTRY(query_resource_info_from_nt_handle);
      CHECK_ENTRY(open_resource_from_nt_handle);
      CHECK_ENTRY(reserve_gpu_virtual_address);
      CHECK_ENTRY(destroy_keyed_mutex);
      CHECK_ENTRY(create_hw_queue);
      CHECK_ENTRY(destroy_hw_queue);
      CHECK_ENTRY(submit_command_to_hw_queue);
      CHECK_ENTRY(submit_wait_for_sync_objects_to_hw_queue);
      CHECK_ENTRY(submit_signal_sync_objects_to_hw_queue);
      CHECK_ENTRY(va_share_key);
      CHECK_ENTRY(update_gpu_virtual_address);
      CHECK_ENTRY(query_resource_info);
      CHECK_ENTRY(open_resource2);
      CHECK_ENTRY(open_nt_handle_from_name);
      CHECK_ENTRY(share_objects);
      CHECK_ENTRY(acquire_keyed_mutex2);
      CHECK_ENTRY(release_keyed_mutex2);

#undef CHECK_ENTRY

      CHECK(entries_ok,
            "every transport entry has its own implementation");
      CHECK(compared == 46, "all 46 transport entries are compared");
   }

   dev = pan_wddm_kmod_dev_create_with_xport(xport, xport, 0, 0, 0, 0,
                                             &fk.allocator);
   CHECK(dev != NULL, "kmod device built on the offline transport");
   if (dev == NULL)
      goto out;

   CHECK(fake_dev != NULL && props_equal(&dev->props, &fake_dev->props),
         "every device prop matches the preset fake kmod device");
   CHECK(dev->props.gpu_id == 0xa8670005u &&
            dev->props.shader_present == 0x50005u,
         "offline device reports GPU id 0xa8670005 and core mask 0x50005");

   /* 假设备用完即拆：后面的计数都按离线传输自己的账 */
   pan_kmod_dev_destroy(fake_dev);
   fake_dev = NULL;

   /* 2. 64 KiB 分配 */
   CHECK(alloc_one(xport, TEST_ALLOC_SIZE, &handle) == 0 && handle != 0,
         "64 KiB allocation created");
   D3DKMT_LOCK2 lock;
   memset(&lock, 0, sizeof(lock));
   lock.hAllocation = handle;
   CHECK(handle != 0 && xport->lock2(xport, &lock) == 0 && lock.pData != NULL,
         "Lock2 returns the host memory of the allocation");
   CHECK(lock.pData != NULL && ((uintptr_t)lock.pData % 64) == 0,
         "the allocation address is 64-byte aligned");

   uint8_t *mem = lock.pData;
   for (unsigned i = 0; i < TEST_ALLOC_SIZE; i++)
      mem[i] = (uint8_t)(i * 7u + 3u);
   bool pattern_ok = true;
   for (unsigned i = 0; i < TEST_ALLOC_SIZE; i++) {
      if (mem[i] != (uint8_t)(i * 7u + 3u)) {
         pattern_ok = false;
         break;
      }
   }
   CHECK(pattern_ok, "64 KiB written and read back unchanged");

   CHECK(free_one(xport, handle) == 0, "the allocation is destroyed");
   pan_wddm_offline_counts(xport, &counts);
   CHECK(counts.allocations == 1 && counts.outstanding_allocations == 0,
         "one allocation made and none outstanding after the destroy");

   /* 3. 连续映射 3 段 GPU 虚拟地址 */
   bool mapped = true;
   for (unsigned i = 0; i < 3; i++) {
      D3DDDI_MAPGPUVIRTUALADDRESS m;
      const uint32_t pages = 16;

      memset(&m, 0, sizeof(m));
      m.SizeInPages = pages;
      if (xport->map_gpu_virtual_address(xport, &m) != 0) {
         mapped = false;
         break;
      }
      va[i] = m.VirtualAddress;
   }
   CHECK(mapped && va[0] != 0 && va[1] != 0 && va[2] != 0,
         "three GPU virtual ranges mapped");
   printf("  info GPU virtual ranges: 0x%llx 0x%llx 0x%llx\n",
          (unsigned long long)va[0], (unsigned long long)va[1],
          (unsigned long long)va[2]);
   CHECK(mapped && (va[0] % TEST_PAGE_SIZE) == 0 &&
            (va[1] % TEST_PAGE_SIZE) == 0 && (va[2] % TEST_PAGE_SIZE) == 0,
         "the GPU addresses are page aligned");
   CHECK(mapped && va[1] >= va[0] + 16 * TEST_PAGE_SIZE &&
            va[2] >= va[1] + 16 * TEST_PAGE_SIZE,
         "the GPU addresses increase without overlapping");

   /* 4. 上下文、三次提交与栅栏 */
   D3DKMT_CREATECONTEXTVIRTUAL cc;
   memset(&cc, 0, sizeof(cc));
   uint64_t hcontext64 = 0;
   CHECK(xport->create_context_virtual(xport, &cc, &hcontext64) == 0 &&
            hcontext64 != 0 && cc.hContext == hcontext64,
         "context created with a non-zero handle");

   D3DKMT_CREATESYNCHRONIZATIONOBJECT2 so;
   memset(&so, 0, sizeof(so));
   so.Info.Type = D3DDDI_MONITORED_FENCE;
   so.Info.MonitoredFence.InitialFenceValue = 0;
   CHECK(xport->create_synchronization_object2(xport, &so) == 0 &&
            so.hSyncObject != 0 &&
            so.Info.MonitoredFence.FenceValueCPUVirtualAddress != NULL,
         "monitored fence created with a CPU mapping");

   volatile uint64_t *fence =
      so.Info.MonitoredFence.FenceValueCPUVirtualAddress;
   bool submissions_ok = true;

   for (uint64_t i = 1; i <= 3; i++) {
      D3DKMT_SUBMITCOMMAND sc;
      D3DKMT_HANDLE objects[1] = { so.hSyncObject };
      UINT64 values[1] = { i };
      D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 sg;

      memset(&sc, 0, sizeof(sc));
      if (xport->submit_command(xport, &sc, hcontext64) != 0)
         submissions_ok = false;

      memset(&sg, 0, sizeof(sg));
      sg.ObjectCount = 1;
      sg.ObjectHandleArray = objects;
      sg.MonitoredFenceValueArray = values;
      if (xport->signal_synchronization_object_from_gpu(xport, &sg,
                                                        hcontext64) != 0)
         submissions_ok = false;

      fenced[i - 1] = fence != NULL ? *fence : 0;
   }

   pan_wddm_offline_counts(xport, &counts);
   CHECK(submissions_ok && counts.submissions == 3,
         "three submissions counted");
   CHECK(counts.submission_reason_lines == 1,
         "the submission reason line is written once");
   CHECK(fence != NULL && fenced[0] == 1 && fenced[1] == 2 && fenced[2] == 3,
         "the monitored fence reads 1, 2 and 3 after each submission");

   /* 5. 适配器与共享入口：STATUS_NOT_SUPPORTED，各写一行原因 */
   pan_wddm_offline_counts(xport, &counts);
   reason_lines = counts.reason_lines;

   D3DKMT_OPENADAPTERFROMLUID open_adapter;
   D3DKMT_OPENRESOURCEFROMNTHANDLE open_nt;
   memset(&open_adapter, 0, sizeof(open_adapter));
   memset(&open_nt, 0, sizeof(open_nt));

   CHECK(xport->open_adapter_from_luid(xport, &open_adapter) ==
            TEST_STATUS_NOT_SUPPORTED,
         "open_adapter_from_luid returns STATUS_NOT_SUPPORTED");
   CHECK(xport->open_resource_from_nt_handle(xport, &open_nt) ==
            TEST_STATUS_NOT_SUPPORTED,
         "open_resource_from_nt_handle returns STATUS_NOT_SUPPORTED");

   pan_wddm_offline_counts(xport, &counts);
   CHECK(counts.reason_lines == reason_lines + 2,
         "each unsupported entry wrote one reason line");

   reason_lines = counts.reason_lines;
   CHECK(xport->open_adapter_from_luid(xport, &open_adapter) ==
            TEST_STATUS_NOT_SUPPORTED &&
            xport->open_resource_from_nt_handle(xport, &open_nt) ==
               TEST_STATUS_NOT_SUPPORTED,
         "a second call is refused the same way");
   pan_wddm_offline_counts(xport, &counts);
   CHECK(counts.reason_lines == reason_lines,
         "the same reasons are not written again");

   /* 6. 两个线程各建拆 1000 个分配 */
   struct alloc_thread *threads = calloc(2, sizeof(*threads));
   thrd_t th[2];
   if (threads == NULL) {
      CHECK(false, "two allocation threads set up");
      goto out;
   }
   for (unsigned i = 0; i < 2; i++) {
      threads[i].xport = xport;
      CHECK(thrd_create(&th[i], alloc_thread_main, &threads[i]) == thrd_success,
            "allocation thread started");
   }
   for (unsigned i = 0; i < 2; i++)
      thrd_join(th[i], NULL);

   CHECK(threads[0].ok && threads[1].ok,
         "each thread made, locked, wrote and freed 1000 allocations");

   uint8_t *seen = calloc(1, TEST_THREAD_ALLOCS * 2 + 64);
   bool unique = seen != NULL;
   if (seen != NULL) {
      for (unsigned t = 0; t < 2; t++) {
         for (unsigned i = 0; i < TEST_THREAD_ALLOCS; i++) {
            const uint32_t h = threads[t].handles[i];

            if (h == 0 || h >= TEST_THREAD_ALLOCS * 2 + 64 || seen[h]) {
               unique = false;
               break;
            }
            seen[h] = 1;
         }
      }
   }
   free(seen);
   free(threads);
   CHECK(unique, "the 2000 allocation handles are all different");

   pan_wddm_offline_counts(xport, &counts);
   CHECK(counts.allocations == 1 + 2 * TEST_THREAD_ALLOCS,
         "the allocation count is 2001");
   CHECK(counts.outstanding_allocations == 0,
         "no allocation is left outstanding");

out:
   if (fake_dev != NULL)
      pan_kmod_dev_destroy(fake_dev);
   if (dev != NULL)
      pan_kmod_dev_destroy(dev);
   if (xport != NULL)
      pan_wddm_offline_xport_destroy(xport);

   printf("d3d12_offline_kmod_test: %s (%d checks failed)\n",
          failures == 0 ? "PASS" : "FAIL", failures);
   return failures == 0 ? 0 : 1;
}
