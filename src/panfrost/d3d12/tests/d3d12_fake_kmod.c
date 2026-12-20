/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-DXIL-HOOK
 *
 * 单测共用的假 kmod 设备的实现。原为 d3d12_panvk_device_test.c 的公共部分，
 * 编译接入的单测也要用，移到这里；行为与原实现相同，另加 allocs / alloc_frees
 * 两个分配记账。接口与状态的说明在 d3d12_fake_kmod.h。
 */

#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_fake_kmod.h"

#include "lib/kmod/pan_wddm_kmod.h"

/* 假适配器回的 DEV_QUERY 应答：GPU 号 0xa8670005、核心掩码 0x50005 与
 * MEM_FEATURES 0x301（L2 4 切片）为开发板实测。mmu_features 0x00002830、
 * thread_features 0x04010000、max_threads 2048、thread_max_workgroup_size 1024、
 * cs_slot_count 8、cs_reg_count 96、scoreboard_slot_count 8 与
 * timestamp_frequency 24000000 取模块文档记录的开发板实测值
 * （rk3588gpu-win/docs/external/mali-g610/board.md、rk3588gpu-win/docs/d3d11/compute/group-limits/README.md
 * ）；gpu_rev、csg_slot_count、
 * thread_max_barrier_size、l2_present、tiler_present、current_timestamp 与
 * allowed_mask 是假设值。信封与结构的定义在
 * driver/rk3588gpu_wddm.h 与 driver/rk3588gpu_uapi.h（-I driver/ 由 meson 给）。 */
#define BOARD_GPU_ID         0xa8670005u
#define BOARD_SHADER_PRESENT 0x50005u
#define BOARD_MEM_FEATURES   0x301u
#define BOARD_MMU_FEATURES   0x00002830u

#include "rk3588gpu_wddm.h"
#include "rk3588gpu_uapi.h"

/* 传输：只实现建设备与建拆逻辑设备用到的入口，其余入口留 NULL（假设备的
 * hAdapter/hDevice 都是 0，销毁路径不会调它们）。应答区保持全 0 = KMD 回的 status 0
 * = 成功。fk->props 为真时按 DEV_QUERY 的类型填开发板实测的应答。 */
static NTSTATUS
fake_escape(void *ctx, D3DKMT_ESCAPE *args, uint64_t hcontext)
{
   struct d3d12_fake_kmod *fk = ctx;
   (void)hcontext;
   fk->escapes++;

   /* 呈现时长查询（0xC42）：按 fk 里的应答回两个最接近值、原因码，或按通道失败 /
    * 信封拒绝返回。这一项先判，避免下面的 DEV_QUERY 分支把 0xC42 的载荷当查询结构读。 */
   if (args->pPrivateDriverData != NULL &&
       args->PrivateDriverDataSize >=
          RKGPU_ESC_ARGS_OFFSET + sizeof(RKG_PRESENT_DURATION_QUERY)) {
      rkgpu_esc_hdr *h = args->pPrivateDriverData;

      if (h->code == RKGPU_FN_PRESENT_DURATION_QUERY) {
         RKG_PRESENT_DURATION_QUERY *q =
            (RKG_PRESENT_DURATION_QUERY *)((uint8_t *)args->pPrivateDriverData +
                                           RKGPU_ESC_ARGS_OFFSET);

         fk->present_duration_calls++;
         if (fk->present_duration_nt != 0)
            return (NTSTATUS)fk->present_duration_nt;
         if (fk->present_duration_status != 0) {
            h->status = fk->present_duration_status;
            return 0;
         }
         q->ClosestSmallerDuration = fk->present_duration_smaller;
         q->ClosestLargerDuration = fk->present_duration_larger;
         q->Reason = fk->present_duration_reason;
         return 0;
      }
   }

   if (fk->props && args->pPrivateDriverData != NULL &&
       args->PrivateDriverDataSize >=
          RKGPU_ESC_ARGS_OFFSET + sizeof(struct rkgpu_panthor_dev_query)) {
      struct rkgpu_panthor_dev_query *q =
         (void *)((uint8_t *)args->pPrivateDriverData + RKGPU_ESC_ARGS_OFFSET);

      if (q->pointer + q->size <= args->PrivateDriverDataSize) {
         uint8_t *out = (uint8_t *)args->pPrivateDriverData + q->pointer;

         switch (q->type) {
         case RKGPU_PANTHOR_DEV_QUERY_GPU_INFO:
            *(struct rkgpu_panthor_gpu_info *)out =
               (struct rkgpu_panthor_gpu_info){
                  .gpu_id = BOARD_GPU_ID,
                  .gpu_rev = 5,
                  .mem_features = BOARD_MEM_FEATURES,
                  .mmu_features = BOARD_MMU_FEATURES,
                  /* thread_features 的低 22 位为每核 65536 个寄存器 */
                  .thread_features = 0x04010000u,
                  .max_threads = 2048,
                  .thread_max_workgroup_size = 1024,
                  .thread_max_barrier_size = 256,
                  .shader_present = BOARD_SHADER_PRESENT,
                  .l2_present = 0xfu,
                  .tiler_present = 0x1u,
                  /* GPU_TILER_FEATURES 的开发板实测原值 0x00000809（bin_size
                   * 2^9、max_levels 8）：同一颗 GPU（id a8670005）的内核
                   * gpu 信息行 tiler 00000809，日志
                   * 开发板实测；
                   * 该寄存器经 DEV_QUERY 原样交给用户态，绘制用例的 tiler
                   * 层级掩码从这里取 max_levels。 */
                  .tiler_features = 0x0809u,
                  /* 开发板实测 GPU_COHERENCY_PROTOCOL 为 31（NONE），内核驱动经
                   * GPU_INFO 原样报这个值 */
                  .selected_coherency = RKGPU_PANTHOR_GPU_COHERENCY_NONE,
               };
            break;
         case RKGPU_PANTHOR_DEV_QUERY_CSIF_INFO:
            *(struct rkgpu_panthor_csif_info *)out =
               (struct rkgpu_panthor_csif_info){
                  .csg_slot_count = 8,
                  .cs_slot_count = 8,
                  .cs_reg_count = 96,
                  .scoreboard_slot_count = 8,
               };
            break;
         case RKGPU_PANTHOR_DEV_QUERY_TIMESTAMP_INFO:
            *(struct rkgpu_panthor_timestamp_info *)out =
               (struct rkgpu_panthor_timestamp_info){
                  .timestamp_frequency = 24000000u,
                  .current_timestamp = 1,
               };
            break;
         case RKGPU_PANTHOR_DEV_QUERY_GROUP_PRIORITIES_INFO:
            *(struct rkgpu_panthor_group_priorities_info *)out =
               (struct rkgpu_panthor_group_priorities_info){ .allowed_mask = 0xfu };
            break;
         default:
            break;
         }
      }
   }
   return 0;
}

/* 分配句柄在进程内唯一：同一进程里可以有多台假设备（每台一个
 * struct d3d12_fake_kmod 作传输上下文），各自从 1 往上数会让不同设备的分配拿到
 * 同一个句柄，而队列部分的 CPU 映射表是进程内一份、按句柄查找，一台设备拆分配
 * 时就会释放另一台设备仍在用的映射。真内核的句柄由同一个 VidMm 发，不重复。 */
static uint32_t next_allocation_handle;

static NTSTATUS
fake_create_allocation2(void *ctx, D3DKMT_CREATEALLOCATION *args)
{
   struct d3d12_fake_kmod *fk = ctx;
   if (args->pAllocationInfo2 == NULL || args->NumAllocations == 0)
      return (NTSTATUS)0xC000000DL;
   args->pAllocationInfo2[0].hAllocation = ++next_allocation_handle;
   fk->allocs += args->NumAllocations;
   return 0;
}

static NTSTATUS
fake_destroy_allocation2(void *ctx, D3DKMT_DESTROYALLOCATION2 *args,
                         uint64_t h_rt_resource)
{
   struct d3d12_fake_kmod *fk = ctx;
   (void)h_rt_resource;
   /* kmod 的自有 BO 按句柄表销毁，一次一个；带 hResource 的关资源调用没有
    * 句柄表，也记一次。单测里只有前者。 */
   fk->alloc_frees += args->AllocationCount ? args->AllocationCount : 1;
   return 0;
}

/* Lock2 回同一块真内存：用例只判建拆路径，不读这些映射的内容 */
static NTSTATUS
fake_lock2(void *ctx, D3DKMT_LOCK2 *args)
{
   struct d3d12_fake_kmod *fk = ctx;
   args->pData = fk->map_mem;
   return 0;
}

static NTSTATUS
fake_unlock2(void *ctx, D3DKMT_UNLOCK2 *args)
{
   (void)ctx;
   (void)args;
   return 0;
}

static NTSTATUS
fake_create_pq(void *ctx, D3DKMT_CREATEPAGINGQUEUE *args)
{
   struct d3d12_fake_kmod *fk = ctx;
   args->hPagingQueue = 0x51;
   args->hSyncObject = 0x52;
   args->FenceValueCPUVirtualAddress = &fk->fence_mem;
   return 0;
}

static NTSTATUS
fake_destroy_pq(void *ctx, D3DDDI_DESTROYPAGINGQUEUE *args)
{
   (void)ctx;
   (void)args;
   return 0;
}

/* 预留与映射都回请求的起点；分页 fence 由 paging_pending 开关决定：关时返回 0
 * （用例不核对 VidMm 的记账），开时返回 paging_fence_value，让本 VM 记下一个
 * 尚未完成的分页点。 */
static NTSTATUS
fake_reserve_va(void *ctx, D3DDDI_RESERVEGPUVIRTUALADDRESS *args)
{
   (void)ctx;
   args->VirtualAddress = args->BaseAddress;
   return 0;
}

static NTSTATUS
fake_map_va(void *ctx, D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
   struct d3d12_fake_kmod *fk = ctx;
   args->VirtualAddress = args->BaseAddress;
   args->PagingFenceValue = fk->paging_pending ? fk->paging_fence_value : 0;
   return 0;
}

static NTSTATUS
fake_free_va(void *ctx, D3DKMT_FREEGPUVIRTUALADDRESS *args)
{
   (void)ctx;
   (void)args;
   return 0;
}

static NTSTATUS
fake_make_resident(void *ctx, D3DDDI_MAKERESIDENT *args)
{
   struct d3d12_fake_kmod *fk = ctx;
   fk->make_residents++;
   args->PagingFenceValue = fk->paging_pending ? fk->paging_fence_value : 0;
   return 0;
}

/* 分配器：记下每一次 free，用来判"交出去的设备被谁收尾"。
 *
 * 返回的块是 BO 的 CPU 映射，PanVK 只把块内偏移按 64 字节对齐，并假设映射的
 * 起点是页对齐的（真内核映射按页对齐），于是直接写 16 字节对齐的单元。32 位
 * 进程的 calloc 只保证 8 字节对齐，写这种单元会触发对齐异常，因此按 64 字节
 * 对齐分配（比页对齐更小的 64 字节已够），释放走同一对函数。 */
static void *
fake_zalloc(const struct pan_kmod_allocator *allocator, size_t size,
            bool transient)
{
   void *data;

   (void)allocator;
   (void)transient;
   data = _aligned_malloc(size, 64);
   if (data != NULL)
      memset(data, 0, size);
   return data;
}

static void
fake_free(const struct pan_kmod_allocator *allocator, void *data)
{
   struct d3d12_fake_kmod *fk = allocator->priv;
   fk->frees++;
   fk->freed_dev = data;
   if (data == fk->watched_dev)
      fk->watched_frees++;
   _aligned_free(data);
}

void
d3d12_fake_kmod_init(struct d3d12_fake_kmod *fk)
{
   memset(fk, 0, sizeof(*fk));

   fk->escape_xport = (struct pan_wddm_xport){
      .escape = fake_escape,
   };

   /* 建成物理设备与逻辑设备要用到的全表：VM（分页队列、整窗预留、映射）、分配、
    * CPU 映射、首次映射时的驻留 */
   fk->full_xport = (struct pan_wddm_xport){
      .escape = fake_escape,
      .create_allocation2 = fake_create_allocation2,
      .destroy_allocation2 = fake_destroy_allocation2,
      .lock2 = fake_lock2,
      .unlock2 = fake_unlock2,
      .create_paging_queue = fake_create_pq,
      .destroy_paging_queue = fake_destroy_pq,
      .reserve_gpu_virtual_address = fake_reserve_va,
      .map_gpu_virtual_address = fake_map_va,
      .free_gpu_virtual_address = fake_free_va,
      .make_resident = fake_make_resident,
   };

   fk->allocator = (struct pan_kmod_allocator){
      .zalloc = fake_zalloc,
      .free = fake_free,
      .priv = fk,
   };
}

struct pan_kmod_dev *
d3d12_fake_kmod_build_dev(struct d3d12_fake_kmod *fk,
                          const struct pan_wddm_xport *xport)
{
   return pan_wddm_kmod_dev_create_with_xport(xport, fk, 0, 0,
                                              D3D12_FAKE_KMOD_ADAPTER_LUID, 0,
                                              &fk->allocator);
}
