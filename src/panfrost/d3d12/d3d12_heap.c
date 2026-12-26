/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 堆对象的实现（模块文档 rk3588gpu-win/docs/d3d12/memory/heaps/）。
 *
 * 一个堆是一块运行时分配加一块 PanVK 内存对象，对象本身就地构造在运行时给的
 * 私有内存里。建立次序是：校验堆描述（纯函数头 d3d12_heap_rules.h；ByteSize 取整
 * 会回绕时返回 E_OUTOFMEMORY，其余拒绝返回 E_INVALIDARG）→ 判定堆放不
 * 放得进逻辑设备的地址堆（放不进返回 E_OUTOFMEMORY）→ 核心层 pfnAllocateCb 建一个
 * 分配（hResource 为运行时堆资源句柄；RKG_ALLOC_PRIV2 放在这一条分配的私有数据
 * 里，资源一级的私有数据为空）→ 后端导入为内存对象（owned 导入，BO 归 kmod）。
 *
 * 带 D3D12DDI_HEAP_FLAG_PRIMARY 的堆是交换链缓冲的堆，它的分配要带资源一级的
 * 表面描述 RKG_SURF_PRIV、分配私有标志与更下限的分配大小，这三项都由可显示计划
 * 算出（d3d12_present_rules.h 的 d3d12_displayable_plan），而计划要等同一次
 * pfnCreateHeapAndResource 交下的资源描述。这样的堆因此分两步建：建堆入口只校验
 * 描述并记下它，分配留给资源入口（d3d12_displayable.c 算好计划之后经
 * d3d12_heap_create_displayable 建出）。其余堆一步建完，两级私有数据、标志与
 * 大小与加入可显示资源之前逐字节相同。只有堆、没有资源描述时没有第二步，这样的
 * 堆不建分配，拆除时写一行原因（运行时建交换链缓冲总是一起交下两份描述，开发板
 * 实测）。
 *
 * 放缓冲的堆：运行时经 pfnCreateHeapAndResource 建的堆，Flags 含
 * D3D12DDI_HEAP_FLAG_BUFFERS 时（d3d12_heap_create_runtime），在整块内存上建一个
 * VkBuffer，并把堆的地址区间登记进设备的地址查找表。放在这个堆里的缓冲资源都
 * 引用这一个 VkBuffer 加自己在堆里的偏移，不另建 VkBuffer、不另登记。这与
 * vkd3d-proton 相同：放置缓冲从堆的分配里切出一段
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:4774-4786]，地址表每块分配
 * 一条 [参考: ext-src/vkd3d-proton/libs/vkd3d/memory.c:1271]。堆的分配大小超过
 * 单个 VkBuffer 的上限（D3D12_HEAP_MAX_BUFFER_SIZE）时无法创建，返回 E_OUTOFMEMORY
 * 并写出取值。驱动自己建的内部堆（命令池、描述符堆、根签名的内嵌内存）经
 * d3d12_heap_create，不建这个 VkBuffer、不登记：它们的使用者各自建缓冲，应用也
 * 不会按地址访问它们（vkd3d-proton 同样不把应用看不到的内部临时缓冲登记进地址表
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/memory.c:1269-1271]）。描述符堆与根签
 * 名的内嵌内存共用 d3d12_heap_create_embedded 与 d3d12_heap_destroy_embedded
 * 这一对函数：固定的堆描述、建立、映射、清零与失败收尾只写在这里。
 * 不放缓冲的堆在驱动第一次要按字节写它的内存时，按需建一个不登记地址的整块
 * VkBuffer，供增强屏障等内部写路径使用。
 *
 * 驻留归属（模块文档 rk3588gpu-win/docs/d3d12/memory/residency/ 的"驻留归属"）：带运行时
 * 堆句柄的堆、打开的堆与着色器可见描述符堆的内嵌堆由运行时驻留（建立与打开时
 * 运行时调 pfnMakeResident，应用经运行时逐出），导入时告诉后端
 * runtime_residency，kmod 第一次映射时不再取驻留引用；驱动内部的其余堆由 kmod
 * 在第一次映射时驻留。VidMm 对同一分配只有一个驻留计数，两方都取时应用的逐出
 * 不生效。建堆到运行时驻留之间本模块与前端不提交 GPU 作业。
 *
 * 失败时按相反次序收尾：核心层分配失败时没有可收的东西；导入在 BO 被 kmod
 * 接管之前失败时调核心层 pfnDeallocateCb 收回分配，被接管之后失败时 PanVK 已经
 * 把 BO 放掉、分配随之由 kmod 拆掉，本模块不再调一次（后端经
 * out_allocation_owned 回答这两种）。
 *
 * 销毁时先拆掉仍挂在堆上的资源（正常次序下运行时先拆资源，链是空的），再注销
 * 地址查找表的条目、销毁堆的 VkBuffer，最后放内存对象：BO 归 kmod 时由它按运行时堆资源句柄拆分配；没归 kmod 时
 * 由本模块调核心层 pfnDeallocateCb。打开的堆不拆分配，只按打开成功后记下的运行时
 * 堆资源句柄调 pfnDeallocateCb 关本进程的这次打开。三类对象里的分配计数在建成时
 * 加一、销毁时减一，销毁设备时写出的未释放计数据此归零。
 *
 * 映射与解除映射不另建对象：堆对象记映射计数与第一次映射交回的 CPU 指针。重复
 * 映射只加计数、不调后端；计数归 0 才调后端解除映射。运行时可能从多个线程映射
 * 同一个堆，计数与指针在同一把锁里改。CPUPageProperty 只决定堆能否映射，三种
 * 能映射的情况都按写合并映射（模块文档 rk3588gpu-win/docs/d3d12/memory/cpu-access/）。
 *
 * 分配日志的属主（模块文档 rk3588gpu-win/docs/d3d12/integration/etw-markers/）：运行时建
 * 的堆与打开的堆在分配建成、导入成功之后经后端表的 memory_set_log_owner 设成本堆
 * 的地址；驱动自己建的内部堆不设（属主保持 0，用途照 kmod 的标签）。与堆一起建出
 * 的资源随后把同一分配的属主改成本资源（d3d12_resource.c）。销毁时在放掉内存对象
 * 之前把属主清 0。属主记在 kmod 的 BO 记录里，堆对象不另存。
 *
 * GPU 地址从哪本账取（模块文档 rk3588gpu-win/docs/d3d12/memory/gpu-va/）：运行时交下
 * 的应用堆（create_at 为 0 且带运行时堆句柄：CreateHeap、提交资源的隐含堆、放置
 * 资源所在的堆、交换链的可显示堆）导入时交 app_data，地址从数据窗取，数据窗不可用
 * 或用尽时退回首窗；驱动自建的堆（句柄为空）、按给定地址重建的堆与打开的堆留在
 * 首窗或预留池。容纳判定对应用堆按单个数据窗判。
 *
 * 日志：每个拒绝写出对象、字段与取值，按"只写一次再计数"登记；导入失败、
 * pfnAllocateCb 失败与放不下三类失败行前 8 次逐条写、之后在 2 的幂次写（E 级），
 * 导入失败行带原因与两个地址堆的水位；两个地址堆的已用量第一次跨过
 * 50/75/90/95% 时各写一行跨档行。建成行与销毁行写出大小、内存池、CPU 页属性、
 * 标志、分配句柄与 GPU 地址，建成行另写地址来自哪本账，供开发板上核对（模块文档
 * reference.md 的"日志行"）。
 *
 * 文档：D12-MEM-HEAP
 */

#include "d3d12_heap.h"

#include <stdlib.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_heap_rules.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_resource.h"
#include "d3d12_resource_rules.h"
#include "d3d12_shared.h"
#include "d3d12_tile_map.h"
#include "d3d12_va_map.h"
#include "d3d12_video_backend.h"
#include "kmod/pan_wddm_keylog.h"

/* 缓冲 Width 的上限与放缓冲的堆的 VkBuffer 上限同一口径：Width 按 64 KiB 取整后
 * 的分配大小必须放得进一个 VkBuffer。 */
_Static_assert(D3D12_RESOURCE_MAX_WIDTH ==
                  (D3D12_HEAP_MAX_BUFFER_SIZE &
                   ~((uint64_t)D3D12_HEAP_SIZE_GRANULARITY - 1)),
               "the buffer width limit is the VkBuffer limit rounded down to "
               "the heap granularity");

/* 堆对象：描述副本、分配大小与三方记账的句柄。三方是运行时（运行时堆资源
 * 句柄与核心层分配）、kmod（owned 导入的 BO）与 PanVK（内存对象与 GPU 地址）。
 * memory 与 gpu_address 由后端导入交回；h_rt_resource 在销毁时交回 kmod 或核心层
 * 拆分配，因此原值留着。map_lock 保护 map_count 与 map_ptr：运行时可能从多个
 * 线程映射同一个堆，计数与指针必须一起改，否则重复映射会调两次后端。字段对
 * 模块外不透明。resources 是建在这个堆上的资源的链，由资源模块在它的锁里
 * 读写（d3d12_heap_resource_list）。 */
struct d3d12_heap {
   D3D12DDIARG_CREATEHEAP_0001 desc;
   UINT64 size;
   HANDLE h_rt_resource;
   D3DKMT_HANDLE h_allocation;
   void *memory;
   UINT64 gpu_address;
   bool allocation_owned;
   /* 这块分配的分配日志属主由本模块设过（运行时建的堆与打开的堆为真，驱动自己
    * 建的堆为假）：销毁时按它决定要不要调 memory_set_log_owner 把属主清 0。属主
    * 本身记在 kmod 的 BO 记录里，堆对象不另存。 */
   bool log_owned;
   /* 这一块堆是 pfnOpenHeapAndResource 打开的（借来的分配）：分配归创建方，不计入
    * 分配计数。h_rt_resource 是运行时为本进程这次打开给的堆资源句柄，打开入口在
    * 整个打开成功之后经 d3d12_heap_adopt_open 记下；销毁时放掉内存对象，再按它
    * 调 pfnDeallocateCb 关掉这次打开。打开失败时为空，不关。 */
   bool opened;
   /* 分配还没建：带 D3D12DDI_HEAP_FLAG_PRIMARY 的堆在建堆入口只记下描述，分配
    * 留给同一次调用的资源入口（可显示资源的计划要资源描述）。这一步之后
    * h_allocation 仍为 0，d3d12_heap_is_created 回假。 */
   bool allocation_pending;
   /* 这块分配的驻留归运行时（为真）还是 kmod（为假），建堆入口在分配之前定下，
    * 导入时交给后端（见文件头的"驻留归属"）。 */
   bool runtime_residency;
   /* 这一块堆与它的提交资源要带的共享描述（另一进程的 D3D12 用户态驱动与 D3D
    * 用户态驱动按它打开）。由建堆入口在分配建出之后经
    * d3d12_heap_set_shared 记下；内嵌堆、放置资源与可显示资源的堆没有。 */
   struct d3d12_heap_shared shared;
   /* 建分配时交给内核的 RKG_ALLOC_PRIV2.Base.Flags（按 CPU 页属性写的位与分配
    * 附加项叠加之后），供日志写出与内核的 priv flags 对得上的值。 */
   uint16_t alloc_priv_flags;
   /* 这一块堆按给定的 GPU 地址建成（重建时运行时经资源描述的
    * CreateAtVirtualAddress 交下地址）。建成行的详细行据此多写 create_at=1；
    * 地址本身记在 gpu_address。 */
   bool create_at;
   SRWLOCK map_lock;
   UINT32 map_count;
   void *map_ptr;
   /* 这一块堆背后的 BO 已让出给 VidMm（让出成功之后才置）。已让出的堆不能映射：
   * kmod 让出时丢掉了整块 BO 的 CPU 映射，应用手里的指针已经失效。收回成功后
   * 清掉（模块文档 rk3588gpu-win/docs/d3d12/memory/offer-reclaim/）。 */
   bool offered;
   struct list_head resources;
   /* 放缓冲的堆在整块内存上建的 VkBuffer 与它在地址查找表里的条目；内部堆、
    * 不放缓冲的堆与 PRIMARY 堆为空。 */
   void *buffer;
   struct d3d12_va_map_entry *va_entry;
   /* 不放缓冲的堆按需建的整块 VkBuffer，不登记地址查找表；放缓冲的堆与没有
    * 调用过 d3d12_heap_whole_buffer 的堆为空。 */
   void *fill_buffer;
   /* 护 fill_buffer 的检查与建立，几个列表录制线程不能重复建同一个对象。 */
   SRWLOCK fill_lock;
   /* 32 位视频地址的映射（按堆一份，第一次被要时建）：va32 是映射到的地址，
    * va32_bytes 是映射的字节数（分配大小），va32_mapped 表示映射已在。失败不
    * 缓存：三个字段保持原样，下一次调用重试。va32_lock 护检查与映射，几个
    * 线程同时要同一个堆的地址时串行化。 */
   SRWLOCK va32_lock;
   uint64_t va32;
   uint64_t va32_bytes;
   bool va32_mapped;
   /* 块映射的反向记录（见 d3d12_heap.h 的"块映射的反向记录"）：mapped_tiles 是
    * 保留资源映到本堆的块数，tile_refs 是每个资源一项的单链表。tile_lock 保护
    * 两者的改写；调用方都已持设备的 reserved_lock，锁次序 reserved_lock →
    * tile_lock。mapped_tiles 另可不取锁原子读（拆堆时先判有没有映射）。零值即
    * 空表与 SRWLOCK_INIT。 */
   SRWLOCK tile_lock;
   volatile LONG64 mapped_tiles;
   struct d3d12_heap_tile_ref *tile_refs;
   /* rk3588gpu-win（UMC-KMOD.T564）：关键通道 heap-destroy 行的释放原因，
    * enum pan_wddm_keylog_heap_destroy_reason；0 表示由 d3d12_heap_destroy
    * 按设备是否已移除自动判（app 或 device-teardown）。回滚路径经
    * d3d12_heap_set_destroy_reason 标成 create-rollback 等。 */
   unsigned keylog_destroy_reason;
};

SIZE_T
d3d12_heap_private_size(void)
{
   return sizeof(struct d3d12_heap);
}

/* 把这块内存的分配日志属主改成 owner：0 表示不再是哪个资源，非 0 是运行时私有
 * 内存里那个对象（堆、资源、描述符堆、查询堆）的地址。后端没有这一项（只编前端
 * 库的构建）或内存为空时什么都不做。属主本身记在 kmod 的 BO 记录里，堆对象不另
 * 存。 */
static void
d3d12_heap_set_log_owner(struct d3d12_device *dev, void *memory, uint64_t owner)
{
   if (dev != NULL && dev->backend != NULL &&
       dev->backend->memory_set_log_owner != NULL && memory != NULL)
      dev->backend->memory_set_log_owner(dev, memory, owner);
}

/* 核心层 pfnDeallocateCb 收一个分配。运行时堆资源句柄非空时按资源释放，只填
 * hResource，句柄表为空：D3DKMT_DESTROYALLOCATION2 给了资源句柄就不能再给分配表，
 * 两项都填时运行时返回 E_INVALIDARG（开发板实测）；kmod 的 D3D12 传输拆运行时建的
 * 堆也是这一写法。打开的堆的 hRTHeap 由运行时换成它为本进程打开的内核资源句柄，
 * 这次打开整份关掉。句柄为空时（驱动自己建的堆）按句柄表释放那一个分配。失败
 * 只写一行原因，不改变建堆或销毁的返回值。 */
static void
d3d12_heap_deallocate(D3D12DDI_HDEVICE hDevice, HANDLE h_rt_resource,
                      D3DKMT_HANDLE h_allocation)
{
   struct d3d12_device *dev =
      (struct d3d12_device *)hDevice.pDrvPrivate;
   D3D12DDICB_DEALLOCATE_0022 deallocate;
   HRESULT hr;

   if (dev->um_callbacks.pfnDeallocateCb == NULL) {
      D3D12_LOG_ONCE("no pfnDeallocateCb",
                     "pfnDeallocateCb: the core layer callbacks have no "
                     "pfnDeallocateCb, hAllocation=0x%08x hResource=%p is not "
                     "released",
                     (unsigned)h_allocation, h_rt_resource);
      return;
   }

   memset(&deallocate, 0, sizeof(deallocate));
   if (h_rt_resource != NULL) {
      deallocate.hResource = h_rt_resource;
   } else {
      deallocate.NumAllocations = 1;
      deallocate.HandleList = &h_allocation;
   }
   deallocate.Flags = D3D12DDI_DEALLOCATE_FLAGS_0022_NONE;

   hr = dev->um_callbacks.pfnDeallocateCb(dev->hRTDevice, &deallocate);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("deallocate failed",
                     "pfnDeallocateCb: releasing hAllocation=0x%08x "
                     "hResource=%p failed (HRESULT 0x%08x)",
                     (unsigned)h_allocation, h_rt_resource, (unsigned)hr);
      d3d12_device_note_callback_hr(dev, "pfnDeallocateCb", hr);
   }
}

/* 后端两个地址堆的统计（memory/gpu-va/ 的 address_stats）。后端没有这一项或回假
 * 时返回假，调用方按首窗口径处理。 */
static bool
d3d12_heap_address_stats(struct d3d12_device *dev, bool with_largest_free,
                         struct d3d12_address_stats *out)
{
   memset(out, 0, sizeof(*out));
   if (dev->backend == NULL || dev->backend->address_stats == NULL)
      return false;
   return dev->backend->address_stats(dev, with_largest_free, out);
}

/* 导入失败的原因（struct d3d12_memory_import_info 的 fail）写进失败行的名字。 */
static const char *
d3d12_heap_import_fail_name(uint32_t fail)
{
   switch (fail) {
   case D3D12_MEMORY_IMPORT_FAIL_PARAMS:
      return "params";
   case D3D12_MEMORY_IMPORT_FAIL_MEMORY_TYPE:
      return "memory_type";
   case D3D12_MEMORY_IMPORT_FAIL_HOST_MEMORY:
      return "host_memory";
   case D3D12_MEMORY_IMPORT_FAIL_VA_HEAP:
      return "va_heap";
   case D3D12_MEMORY_IMPORT_FAIL_VA_AT:
      return "va_at";
   case D3D12_MEMORY_IMPORT_FAIL_BO_IMPORT:
      return "bo_import";
   case D3D12_MEMORY_IMPORT_FAIL_BO_SIZE:
      return "bo_size";
   case D3D12_MEMORY_IMPORT_FAIL_VM_BIND:
      return "vm_bind";
   default:
      return "unknown";
   }
}

/* 地址取自哪本账（struct d3d12_memory_import_info 的 heap）的名字。应用堆自选地址
 * 失败时后端交 DATA（数据堆与首窗都试过），失败行写 data+first。成功时没有来源
 * （旧路或 kmod 自选地址）写 unknown。 */
static const char *
d3d12_heap_va_heap_name(uint32_t heap, bool failed, uint32_t fail)
{
   switch (heap) {
   case D3D12_MEMORY_VA_HEAP_FIRST:
      return "first";
   case D3D12_MEMORY_VA_HEAP_DATA:
      return failed && fail == D3D12_MEMORY_IMPORT_FAIL_VA_HEAP ? "data+first"
                                                                 : "data";
   case D3D12_MEMORY_VA_HEAP_POOL:
      return "pool";
   default:
      return failed ? "none" : "unknown";
   }
}

/* 导入失败行追加的一段：原因、本该取址的那本账与两个地址堆的水位（memory/gpu-va/
 * reference.md 的"导入失败行"）。info 为空（后端没有 memory_import_ex，走旧的两项）
 * 时只写 reason=unknown。 */
static void
d3d12_heap_import_detail(char *buf, size_t size,
                         const struct d3d12_memory_import_info *info)
{
   int n;

   if (info == NULL) {
      snprintf(buf, size, "; reason=unknown");
      return;
   }

   n = snprintf(
      buf, size,
      "; reason=%s heap=%s; first window 0x%016llx+0x%llx used 0x%llx peak "
      "0x%llx largest free 0x%llx; data heap windows %u/%u size 0x%llx used "
      "0x%llx peak 0x%llx largest free 0x%llx",
      d3d12_heap_import_fail_name(info->fail),
      d3d12_heap_va_heap_name(info->heap, true, info->fail),
      (unsigned long long)info->stats.as_start,
      (unsigned long long)info->stats.as_size,
      (unsigned long long)info->stats.as_used,
      (unsigned long long)info->stats.as_peak,
      (unsigned long long)info->stats.as_largest_free,
      (unsigned)info->stats.data_windows,
      (unsigned)info->stats.data_window_max,
      (unsigned long long)info->stats.data_size,
      (unsigned long long)info->stats.data_used,
      (unsigned long long)info->stats.data_peak,
      (unsigned long long)info->stats.data_largest_free);
   if (info->fail == D3D12_MEMORY_IMPORT_FAIL_BO_SIZE && n > 0 &&
       (size_t)n < size)
      snprintf(buf + n, size - (size_t)n,
               "; the BO is 0x%llx bytes, the GPU address range was 0x%llx",
               (unsigned long long)info->bo_size,
               (unsigned long long)info->va_size);
}

/* 一个地址堆跨档的那一行（memory/gpu-va/ reference.md 的"跨档行"）。 */
static void
d3d12_heap_log_va_level(const char *which, uint64_t used, uint64_t capacity,
                        unsigned level, uint64_t peak, uint64_t largest_free,
                        const struct d3d12_address_stats *st,
                        const struct d3d12_heap *heap, uint64_t size)
{
   const unsigned percent =
      capacity != 0 ? (unsigned)((double)used * 100.0 / (double)capacity) : 0;

   d3d12_log("pfnCreateHeapAndResource: GPU address heap level: %s used 0x%llx "
             "of 0x%llx (%u%%) crossed %u%%: peak 0x%llx, largest free 0x%llx, "
             "data windows %u/%u; after heap %p size=%llu",
             which, (unsigned long long)used, (unsigned long long)capacity,
             percent, level, (unsigned long long)peak,
             (unsigned long long)largest_free, (unsigned)st->data_windows,
             (unsigned)st->data_window_max, (void *)heap,
             (unsigned long long)size);
}

/* 每次导入之后（成功与失败都算）调一次：按两个地址堆的已用量算出已到的档
 * （d3d12_heap_va_level_bits），新跨过的位用 InterlockedOr 占住，占到的每一位写
 * 一行跨档行（每位每台设备一行）。首窗按 as_used / as_size 算，数据堆按
 * data_used / (data_window_max × data_window_size) 算，容量为 0 时不算这个堆的
 * 档。内部对象（着色器、命令池）引起的跨档在下一次建堆时报出。要写时再取一次
 * 带最大空洞的统计。 */
static void
d3d12_heap_log_va_levels(struct d3d12_device *dev,
                         const struct d3d12_heap *heap, uint64_t size)
{
   struct d3d12_address_stats st;
   const unsigned *percents = d3d12_heap_va_level_percents();
   uint64_t data_capacity;
   LONG want, fresh, prev;

   if (!d3d12_heap_address_stats(dev, false, &st))
      return;

   data_capacity = (uint64_t)st.data_window_max * st.data_window_size;
   want = (LONG)(d3d12_heap_va_level_bits(st.as_used, st.as_size) |
                 (d3d12_heap_va_level_bits(st.data_used, data_capacity)
                  << D3D12_HEAP_VA_LEVEL_COUNT));
   fresh = want & ~dev->va_levels_logged;
   if (fresh == 0)
      return;
   prev = InterlockedOr(&dev->va_levels_logged, fresh);
   fresh &= ~prev;
   if (fresh == 0)
      return;

   /* 写行之前再取一次带最大空洞的统计（遍历空洞链表只在要写时做） */
   if (!d3d12_heap_address_stats(dev, true, &st))
      return;
   data_capacity = (uint64_t)st.data_window_max * st.data_window_size;
   for (unsigned i = 0; i < D3D12_HEAP_VA_LEVEL_COUNT; i++) {
      if (fresh & (1L << i))
         d3d12_heap_log_va_level("first window", st.as_used, st.as_size,
                                 percents[i], st.as_peak, st.as_largest_free,
                                 &st, heap, size);
   }
   for (unsigned i = 0; i < D3D12_HEAP_VA_LEVEL_COUNT; i++) {
      if (fresh & (1L << (i + D3D12_HEAP_VA_LEVEL_COUNT)))
         d3d12_heap_log_va_level("data heap", st.data_used, data_capacity,
                                 percents[i], st.data_peak,
                                 st.data_largest_free, &st, heap, size);
   }
}

/* 建这一块堆的核心层分配与后端内存对象，并把它记进堆对象。extras 为空时两级
 * 私有数据、私有标志与大小与加入可显示资源之前逐字节相同；非空时可显示资源的
 * 资源级私有数据、私有标志、分配的 PRIMARY 位与显示源号都按它填（分配附加项，
 * d3d12_heap_rules.h）。调用前堆描述已校验、h_rt_resource 已记下。
 *
 * create_at 非 0 时把堆建在这个 GPU 地址上（重建）：先按 d3d12_heap_create_at_check
 * 判对齐与地址堆，再建分配，最后由后端按给定地址导入（memory_import_ex，旧表是
 * memory_import_at）。两条判定都在建分配之前；后端取址失败在分配建出之后，按导入
 * 失败的收尾拆掉分配。后端能扩数据窗时（address_stats 的 data_window_size 非 0）
 * 给定地址可以在首窗外（数据窗里的预留范围），这一步只判对齐与回绕，其余交给
 * PanVK。
 *
 * create_at 为 0 且带运行时堆句柄的是应用堆：导入时交 app_data，地址从数据窗取；
 * 容纳判定按单个数据窗判（d3d12_heap_fits_app_range）。其余照旧按首窗。
 *
 * 成功时分配计数加一并写一行建成行。失败时堆对象的分配字段保持 0（没有可拆的
 * 东西）；导入在 BO 被 kmod 接管之前失败时收回分配。 */
static HRESULT
d3d12_heap_allocate(struct d3d12_device *dev, D3D12DDI_HDEVICE hDevice,
                    struct d3d12_heap *heap,
                    const struct d3d12_heap_alloc_extras *extras,
                    uint64_t create_at)
{
   const D3D12DDIARG_CREATEHEAP_0001 *desc = &heap->desc;
   HANDLE h_rt_resource = heap->h_rt_resource;
   RKG_ALLOC_PRIV2 priv;
   D3D12DDI_ALLOCATION_INFO_0022 info;
   D3D12DDICB_ALLOCATE_0022 allocate;
   struct d3d12_memory_import_info import_info;
   void *memory = NULL;
   UINT64 address = 0;
   bool owned = false;
   HRESULT hr;
   /* 应用堆与驱动自建的堆的分界只有这一条：运行时交下的堆都带运行时堆句柄，驱动
    * 自建的一律传空句柄；按给定地址重建的堆不经数据窗自选地址 */
   const bool app_heap = create_at == 0 && heap->h_rt_resource != NULL;
   const bool have_import_ex =
      dev->backend != NULL && dev->backend->memory_import_ex != NULL;
   unsigned long fail_count;

   if (dev->um_callbacks.pfnAllocateCb == NULL) {
      D3D12_LOG_ONCE("no pfnAllocateCb",
                     "pfnCreateHeapAndResource: the core layer callbacks have "
                     "no pfnAllocateCb, hResource=%p size=%llu is not allocated, "
                     "return E_FAIL (0x80004005)",
                     h_rt_resource,
                     (unsigned long long)d3d12_heap_size_rounded(desc->ByteSize));
      return E_FAIL;
   }
   if (create_at != 0) {
      if (dev->backend == NULL ||
          (!have_import_ex && dev->backend->memory_import_at == NULL)) {
         D3D12_LOG_ONCE("no import at a given address",
                        "pfnCreateHeapAndResource: this build has no import at a "
                        "given GPU address backend, hResource=%p "
                        "CreateAtVirtualAddress=0x%016llx size=%llu is not "
                        "allocated, return E_INVALIDARG (0x80070057)",
                        h_rt_resource, (unsigned long long)create_at,
                        (unsigned long long)d3d12_heap_size_rounded(
                           desc->ByteSize));
         return E_INVALIDARG;
      }
   } else if (dev->backend == NULL ||
              (!have_import_ex && dev->backend->memory_import == NULL)) {
      D3D12_LOG_ONCE("no memory import",
                     "pfnCreateHeapAndResource: this build has no memory "
                     "import backend, hResource=%p size=%llu is not allocated, "
                     "return E_FAIL (0x80004005)",
                     h_rt_resource,
                     (unsigned long long)d3d12_heap_size_rounded(desc->ByteSize));
      return E_FAIL;
   }

   memset(&priv, 0, sizeof(priv));
   d3d12_heap_alloc_priv2(desc, &priv);
   /* 可显示资源的分配附加项叠加：不传时这一步不写一个字节。 */
   d3d12_heap_alloc_priv2_extras(&priv, extras);
   heap->alloc_priv_flags = priv.Base.Flags;

   /* 放不进逻辑设备的地址堆时返回 E_OUTOFMEMORY：一块堆放不进地址堆就取不到 GPU
    * 地址，先判再建分配，避免为一块注定失败的堆调一次核心层与一次释放。对齐与
    * 大小都取上面算好的值；地址堆区间由后端读（模块文档 memory/gpu-va/）。后端
    * 读不到区间时跳过判定，由导入拒绝并写出原因。
    *
    * 按给定地址建堆时改判"这个地址放不放得下"（d3d12_heap_create_at_check）：
    * 先判对齐，再判地址加大小在地址堆里。这一步代替上面的容纳判定。地址堆读
    * 不到时按原因拒绝：没有区间就判不出地址合不合法，而地址是运行时指定的，
    * 不能由后端另选一个。
    *
    * 数据窗口径（后端的 address_stats 回真且 data_window_size 非 0）：应用堆的
    * 地址从数据窗取，容纳判定按"放得进一个数据窗"判；按给定地址建堆只判对齐与
    * 回绕（区间传整个 64 位地址空间），地址在首窗外时由 PanVK 按预留范围与数据窗
    * 判。"后端读不到区间时跳过判定"仍以 address_range 为门。 */
   {
      uint64_t as_start = 0, as_size = 0;
      struct d3d12_address_stats st;
      bool have_range = dev->backend->address_range != NULL &&
                        dev->backend->address_range(dev, &as_start, &as_size);
      const bool have_stats =
         have_range && d3d12_heap_address_stats(dev, false, &st);
      const uint64_t data_window_size = have_stats ? st.data_window_size : 0;

      if (create_at != 0) {
         struct d3d12_heap_create_at_error at_err;
         const bool by_window = data_window_size != 0;
         const uint64_t check_start = by_window ? 0 : as_start;
         const uint64_t check_size = by_window ? ~(uint64_t)0 : as_size;

         if (have_range &&
             d3d12_heap_create_at_check(create_at, priv.Size,
                                        d3d12_heap_gpu_va_alignment(desc),
                                        check_start, check_size,
                                        &at_err) == 0) {
            D3D12_LOG_ONCE(at_err.key,
                           "pfnCreateHeapAndResource: heap desc rejected: %s; "
                           "heap ByteSize=%llu rounds to %llu, Alignment=%u "
                           "gives the GPU address alignment %llu, the device's "
                           "GPU address heap is 0x%016llx + 0x%016llx, "
                           "hResource=%p is not allocated, return E_INVALIDARG "
                           "(0x80070057)",
                           at_err.reason, (unsigned long long)desc->ByteSize,
                           (unsigned long long)priv.Size,
                           (unsigned)desc->Alignment,
                           (unsigned long long)d3d12_heap_gpu_va_alignment(desc),
                           (unsigned long long)as_start,
                           (unsigned long long)as_size, h_rt_resource);
            return E_INVALIDARG;
         }
         if (!have_range) {
            D3D12_LOG_ONCE("no GPU address heap for create at",
                           "pfnCreateHeapAndResource: heap desc rejected: the "
                           "backend cannot report the device's GPU address heap, "
                           "CreateAtVirtualAddress=0x%016llx size=%llu cannot be "
                           "checked, hResource=%p is not allocated, return "
                           "E_INVALIDARG (0x80070057)",
                           (unsigned long long)create_at,
                           (unsigned long long)priv.Size, h_rt_resource);
            return E_INVALIDARG;
         }
      } else if (have_range) {
         /* 应用堆在数据窗口径下按单个数据窗判，其余（内部堆、后端没有统计、
          * 退路单窗）按首窗判 */
         const bool by_window = app_heap && have_stats && data_window_size != 0;
         const bool fits =
            app_heap && have_stats
               ? d3d12_heap_fits_app_range(priv.Size,
                                           d3d12_heap_gpu_va_alignment(desc),
                                           data_window_size, as_start, as_size)
               : d3d12_heap_fits_address_range(
                    priv.Size, d3d12_heap_gpu_va_alignment(desc), as_start,
                    as_size);

         if (!fits) {
            fail_count =
               d3d12_log_count(__func__, "heap does not fit the address heap");
            if (d3d12_log_burst_wanted(fail_count))
               d3d12_log_error(
                  "pfnCreateHeapAndResource: heap desc rejected: "
                  "ByteSize=%llu rounds to %llu, Alignment=%u gives the GPU "
                  "address alignment %llu, the device's GPU address heap is "
                  "0x%016llx + 0x%016llx: the heap does not fit, hResource=%p "
                  "is not allocated, return E_OUTOFMEMORY (0x8007000e); "
                  "checked against %s 0x%016llx bytes; failure #%lu",
                  (unsigned long long)desc->ByteSize,
                  (unsigned long long)priv.Size, (unsigned)desc->Alignment,
                  (unsigned long long)d3d12_heap_gpu_va_alignment(desc),
                  (unsigned long long)as_start, (unsigned long long)as_size,
                  h_rt_resource,
                  by_window ? "one data window of"
                            : "the first-window GPU address heap of",
                  (unsigned long long)(by_window ? data_window_size : as_size),
                  fail_count);
            return E_OUTOFMEMORY;
         }
      }
   }

   /* 私有数据放在每条分配里：内核驱动按每条分配读 RKG_ALLOC_PRIV2，读不到就
    * 拒绝这次建分配。资源一级的私有数据只用于共享表面的描述：普通堆不带（指针
    * 为空、长度 0），可显示资源带计划的 RKG_SURF_PRIV。其余字段取零值，与 kmod
    * 自己建 BO 的调用相同：不给系统内存、不指定优先级、不指定 GPU 地址（地址由
    * 后端导入时映射）。 */
   memset(&info, 0, sizeof(info));
   info.pPrivateDriverData = &priv;
   info.PrivateDriverDataSize = (UINT)sizeof(priv);
   info.Flags = D3D12DDI_ALLOCATION_INFO_FLAGS_0022_NONE;
   info.VidPnSourceId = 0;
   info.Priority = 0;
   if (extras != NULL) {
      if (extras->allocation_primary)
         info.Flags = D3D12DDI_ALLOCATION_INFO_FLAGS_0022_PRIMARY;
      info.VidPnSourceId = extras->vidpn_source_id;
   }

   memset(&allocate, 0, sizeof(allocate));
   allocate.pPrivateDriverData =
      extras != NULL ? extras->resource_private_data : NULL;
   allocate.PrivateDriverDataSize =
      extras != NULL ? extras->resource_private_data_size : 0;
   allocate.hResource = h_rt_resource;
   allocate.NumAllocations = 1;
   allocate.pAllocationInfo = &info;

   hr = dev->um_callbacks.pfnAllocateCb(dev->hRTDevice, &allocate);
   if (FAILED(hr)) {
      fail_count = d3d12_log_count(__func__, "allocate failed");
      if (d3d12_log_burst_wanted(fail_count))
         d3d12_log_error("pfnCreateHeapAndResource: pfnAllocateCb failed for "
                         "hResource=%p size=%llu (HRESULT 0x%08x), no "
                         "allocation was created, return 0x%08x; failure #%lu",
                         h_rt_resource, (unsigned long long)priv.Size,
                         (unsigned)hr, (unsigned)hr, fail_count);
      d3d12_device_note_callback_hr(dev, "pfnAllocateCb", hr);
      return hr;
   }
   if (info.hAllocation == 0) {
      D3D12_LOG_ONCE("no allocation handle",
                     "pfnCreateHeapAndResource: pfnAllocateCb returned S_OK but "
                     "hAllocation is 0 (hResource=%p size=%llu), return E_FAIL "
                     "(0x80004005)",
                     h_rt_resource, (unsigned long long)priv.Size);
      return E_FAIL;
   }

   /* 导入：有 memory_import_ex 时自选地址与给定地址都经它，应用堆交 app_data；
    * 没有时（单测自带的后端表、只编前端库的构建）照旧分两项。 */
   memset(&import_info, 0, sizeof(import_info));
   if (have_import_ex)
      hr = dev->backend->memory_import_ex(
         dev, info.hAllocation, h_rt_resource, priv.Size, create_at,
         d3d12_heap_gpu_va_alignment(desc),
         d3d12_heap_vk_memory_properties(desc), heap->runtime_residency, &memory,
         &address, &owned, app_heap, &import_info);
   else if (create_at != 0)
      hr = dev->backend->memory_import_at(
         dev, info.hAllocation, h_rt_resource, priv.Size, create_at,
         d3d12_heap_gpu_va_alignment(desc),
         d3d12_heap_vk_memory_properties(desc), heap->runtime_residency, &memory,
         &address, &owned);
   else
      hr = dev->backend->memory_import(
         dev, info.hAllocation, h_rt_resource, priv.Size,
         d3d12_heap_gpu_va_alignment(desc),
         d3d12_heap_vk_memory_properties(desc), heap->runtime_residency, &memory,
         &address, &owned);
   /* 跨档行：每次导入之后（成功与失败都算）按两个地址堆的已用量判一次 */
   d3d12_heap_log_va_levels(dev, heap, priv.Size);
   if (FAILED(hr) || memory == NULL) {
      /* 十六进制字段都取满 16 位时，BO_SIZE 的后缀也放得下 */
      char detail[512];

      d3d12_heap_import_detail(detail, sizeof(detail),
                               have_import_ex ? &import_info : NULL);
      /* 现有原文逐字保留，原因与水位追加在后面；前 8 次逐条写，之后只在 2 的
       * 幂次写，其余只计数 */
      fail_count = d3d12_log_count(__func__, create_at != 0
                                                ? "memory import at failed"
                                                : "memory import failed");
      if (d3d12_log_burst_wanted(fail_count) && create_at != 0)
         d3d12_log_error("pfnCreateHeapAndResource: importing "
                         "hAllocation=0x%08x hResource=%p size=%llu at "
                         "CreateAtVirtualAddress=0x%016llx alignment=%llu "
                         "failed (HRESULT 0x%08x, memory is %s); the address "
                         "is taken, straddles a reserved range or is outside "
                         "the device's GPU address heap%s; failure #%lu",
                         (unsigned)info.hAllocation, h_rt_resource,
                         (unsigned long long)priv.Size,
                         (unsigned long long)create_at,
                         (unsigned long long)d3d12_heap_gpu_va_alignment(desc),
                         (unsigned)(FAILED(hr) ? hr : E_FAIL),
                         memory == NULL ? "NULL" : "valid", detail, fail_count);
      else if (d3d12_log_burst_wanted(fail_count))
         d3d12_log_error("pfnCreateHeapAndResource: importing "
                         "hAllocation=0x%08x hResource=%p size=%llu "
                         "alignment=%llu failed (HRESULT 0x%08x, memory is "
                         "%s)%s; failure #%lu",
                         (unsigned)info.hAllocation, h_rt_resource,
                         (unsigned long long)priv.Size,
                         (unsigned long long)d3d12_heap_gpu_va_alignment(desc),
                         (unsigned)(FAILED(hr) ? hr : E_FAIL),
                         memory == NULL ? "NULL" : "valid", detail, fail_count);
      /* BO 被 kmod 接管之前失败：分配还在核心层，本模块收回。接管之后失败：
       * PanVK 已经把 BO 放掉，kmod 随最后一次放 BO 拆分配。 */
      if (!owned)
         d3d12_heap_deallocate(hDevice, h_rt_resource, info.hAllocation);
      return FAILED(hr) ? hr : E_FAIL;
   }

   /* 按给定地址导入时后端交回的地址应就是那个地址：堆、缓冲与它们上面的资源
    * 的 GPU 地址都按它算，交回别的地址等于在另一处重建，回放读不到原内容。
    * 不一致时按失败收尾（先放内存对象，分配没被 kmod 接管时再收回分配），
    * 不把这个堆交出去。 */
   if (create_at != 0 && address != create_at) {
      D3D12_LOG_ONCE("create at address differs",
                     "pfnCreateHeapAndResource: the backend returned GPU "
                     "address 0x%016llx for hAllocation=0x%08x hResource=%p "
                     "CreateAtVirtualAddress=0x%016llx size=%llu, the heap is "
                     "not created, return E_FAIL (0x80004005)",
                     (unsigned long long)address, (unsigned)info.hAllocation,
                     h_rt_resource, (unsigned long long)create_at,
                     (unsigned long long)priv.Size);
#ifdef PAN_WDDM
      /* rk3588gpu-win（UMC-KMOD.T564）：重建堆因地址不一致回滚，关键通道记
       * 一行释放记录（没有建成行，只有这次失败收尾）。 */
      {
         struct pan_wddm_keylog_heap_destroy_info kd = {
            .heap = heap,
            .size = priv.Size,
            .address = address,
            .h_allocation = info.hAllocation,
            .live_alloc = 0,
            .reason = PAN_WDDM_KEYLOG_HEAP_DESTROY_MISMATCH,
            .opened = 0,
            .runtime_residency = heap->runtime_residency ? 1 : 0,
         };

         pan_wddm_keylog_heap_destroy(&kd);
      }
#endif
      if (dev->backend->memory_free != NULL)
         dev->backend->memory_free(dev, memory);
      if (!owned)
         d3d12_heap_deallocate(hDevice, h_rt_resource, info.hAllocation);
      return E_FAIL;
   }

   heap->size = priv.Size;
   heap->h_allocation = info.hAllocation;
   heap->memory = memory;
   heap->gpu_address = address;
   heap->allocation_owned = owned;
   heap->create_at = create_at != 0;

   /* 分配日志的属主：运行时建的堆（带运行时堆资源句柄）记成这个堆，驱动自己建
    * 的堆（句柄为空）保持 0、用途照 kmod 的标签。与堆一起建出的资源随后把同一个
    * 分配的属主改成本资源（d3d12_resource.c）。 */
   if (heap->h_rt_resource != NULL)
      d3d12_heap_set_log_owner(dev, memory, (uint64_t)(uintptr_t)heap);
   heap->log_owned = heap->h_rt_resource != NULL;

   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_ALLOCATION, 1);
   {
      const char *heap_name =
         have_import_ex
            ? d3d12_heap_va_heap_name(import_info.heap, false, import_info.fail)
            : "unknown";

      d3d12_log("pfnCreateHeapAndResource: heap %p created: size=%llu, "
                "MemoryPool=%u, CPUPageProperty=%u, Flags=0x%08x, "
                "hAllocation=0x%08x, GPU address=0x%016llx, hResource=%p, "
                "allocation owned by kmod=%s, residency=%s, GPU address heap=%s",
                (void *)heap, (unsigned long long)heap->size,
                (unsigned)desc->MemoryPool, (unsigned)desc->CPUPageProperty,
                (unsigned)desc->Flags, (unsigned)info.hAllocation,
                (unsigned long long)address, h_rt_resource,
                owned ? "yes" : "no",
                heap->runtime_residency ? "runtime" : "kmod", heap_name);
#ifdef PAN_WDDM
      /* rk3588gpu-win（UMC-KMOD.T564）：关键级独立通道的建堆记录（不受主日志
       * 64 MiB 详细上限影响；字段含原 K 行的全部信息）。 */
      {
         struct pan_wddm_keylog_heap_create_info kc = {
            .dev = dev,
            .heap = heap,
            .h_rt_resource = h_rt_resource,
            .size = heap->size,
            .address = address,
            .pool = (uint32_t)desc->MemoryPool,
            .cpu_page = (uint32_t)desc->CPUPageProperty,
            .flags = (uint32_t)desc->Flags,
            .h_allocation = (uint32_t)info.hAllocation,
            .create_at = heap->create_at ? 1u : 0u,
            .heap_name = heap_name,
            .owned = owned ? 1 : 0,
            .runtime_residency = heap->runtime_residency ? 1 : 0,
         };

         pan_wddm_keylog_heap_create(&kc);
      }
#endif
   }
   /* 按给定地址建成的堆另在详细开关下记一行：重建时堆的地址来自运行时，排障
    * 要与抓帧文件里的地址对照。 */
   if (heap->create_at)
      d3d12_log_verbose("pfnCreateHeapAndResource: heap %p created at a given "
                        "GPU address: create_at=1, address=0x%016llx, "
                        "hResource=%p",
                        (void *)heap, (unsigned long long)address,
                        h_rt_resource);
   return S_OK;
}

/* 建堆的公共实现。extras 为空时两级私有数据、私有标志与分配大小与加入共享描述
 * 之前逐字节相同；非空时只叠资源级私有数据（或可显示计划的其余各项）。
 * runtime_residency 是这块分配的驻留归属（文件头的"驻留归属"），导入时交给后端。
 * create_at 非 0 时分配建在给定的 GPU 地址上（见 d3d12_heap_allocate）。 */
static HRESULT
d3d12_heap_create_with_extras(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                              D3D12DDI_HRTRESOURCE hRTHeap,
                              const D3D12DDIARG_CREATEHEAP_0001 *desc,
                              const struct d3d12_heap_alloc_extras *extras,
                              bool runtime_residency, uint64_t create_at)
{
   struct d3d12_device *dev =
      (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_heap *heap;
   struct d3d12_heap_rules_error err;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateHeapAndResource: invalid argument: hDevice is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null heap private memory",
                     "pfnCreateHeapAndResource: invalid argument: "
                     "hHeap.pDrvPrivate is NULL, return E_INVALIDARG "
                     "(0x80070057)");
      return E_INVALIDARG;
   }
   heap = (struct d3d12_heap *)hHeap.pDrvPrivate;
   /* 先清零：失败路径上运行时可能仍会调 pfnDestroyHeapAndResource，零值让它
    * 什么也不做。映射的锁与计数也是零值；SRWLOCK 的零值就是 SRWLOCK_INIT。 */
   memset(heap, 0, sizeof(*heap));
   InitializeSRWLock(&heap->map_lock);
   InitializeSRWLock(&heap->fill_lock);
   InitializeSRWLock(&heap->va32_lock);
   list_inithead(&heap->resources);

   if (!d3d12_heap_desc_valid(desc, &err)) {
      char text[D3D12_HEAP_DESC_TEXT_SIZE];

      /* 第一个不合格的字段之后写出整份描述：只看一个字段判断不出运行时这一次
       * 调用的用意。同一原因只写第一次，按原因短语登记（同一字段可以有几种
       * 原因）。 */
      D3D12_LOG_ONCE(err.reason,
                     "pfnCreateHeapAndResource: heap desc rejected: %s=%llu "
                     "(%s); heap desc %s; hResource=%p, return %s (0x%08x)",
                     err.field, err.value, err.reason,
                     d3d12_heap_desc_text(desc, text, sizeof(text)),
                     hRTHeap.handle,
                     err.hr == E_OUTOFMEMORY ? "E_OUTOFMEMORY" : "E_INVALIDARG",
                     (unsigned)err.hr);
      return err.hr;
   }

   /* 私有内存里的对象已在上面的校验之前清零。描述与运行时堆资源句柄先记下：
    * 分配的两步都要用（PRIMARY 堆的分配留给资源入口）。 */
   heap->desc = *desc;
   heap->h_rt_resource = hRTHeap.handle;
   heap->runtime_residency = runtime_residency;

   /* PRIMARY 堆的分配要带资源一级的表面描述、私有标志与分配大小，三项都来自
    * 可显示计划，计划要等这一次调用一起交下的资源描述。分配因此不在这里建，
    * 由资源入口算好计划之后经 d3d12_heap_create_displayable 建出。 */
   if (((unsigned)desc->Flags & (unsigned)D3D12DDI_HEAP_FLAG_PRIMARY) != 0) {
      heap->allocation_pending = true;
      d3d12_log_verbose("pfnCreateHeapAndResource: heap %p waits for the "
                        "resource of the same call: Flags=0x%08x has "
                        "D3D12DDI_HEAP_FLAG_PRIMARY and the allocation carries "
                        "the displayable surface description, hResource=%p",
                        (void *)heap, (unsigned)desc->Flags, hRTHeap.handle);
      return S_OK;
   }

   return d3d12_heap_allocate(dev, hDevice, heap, extras, create_at);
}

HRESULT
d3d12_heap_create(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                  D3D12DDI_HRTRESOURCE hRTHeap,
                  const D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   /* 有运行时堆句柄的是运行时的堆，运行时在建立时驻留它；驱动自己建的堆
    * （句柄为空）由 kmod 驻留。 */
   return d3d12_heap_create_with_extras(hDevice, hHeap, hRTHeap, desc, NULL,
                                        hRTHeap.handle != NULL, 0);
}

HRESULT
d3d12_heap_create_displayable(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                              const struct d3d12_heap_alloc_extras *extras)
{
   struct d3d12_device *dev =
      (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_heap *heap;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateHeapAndResource: invalid argument: hDevice is "
                     "NULL, the displayable heap is not allocated, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null heap private memory",
                     "pfnCreateHeapAndResource: invalid argument: "
                     "hHeap.pDrvPrivate is NULL, the displayable heap is not "
                     "allocated, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   heap = (struct d3d12_heap *)hHeap.pDrvPrivate;
   if (!heap->allocation_pending) {
      D3D12_LOG_ONCE("no pending allocation",
                     "pfnCreateHeapAndResource: heap %p has no allocation "
                     "pending (hAllocation=0x%08x), the displayable extras are "
                     "not applied, return E_INVALIDARG (0x80070057)",
                     (void *)heap, (unsigned)heap->h_allocation);
      return E_INVALIDARG;
   }
   if (extras == NULL) {
      D3D12_LOG_ONCE("no allocation extras",
                     "pfnCreateHeapAndResource: heap %p is a PRIMARY heap but "
                     "the caller gave no allocation extras (resource private "
                     "data, private flags and the size floor), the heap is not "
                     "allocated, return E_INVALIDARG (0x80070057)",
                     (void *)heap);
      return E_INVALIDARG;
   }

   heap->allocation_pending = false;
   return d3d12_heap_allocate(dev, hDevice, heap, extras, 0);
}

/* 在放缓冲的堆的整块内存上建 VkBuffer 并登记地址区间。调用前堆已建出。entry 是
 * 调用方入口名（建堆与打开各写自己的行）。失败时堆的这两项保持为空，由调用方拆
 * 掉堆。 */
static HRESULT
d3d12_heap_create_buffer(struct d3d12_device *dev, struct d3d12_heap *heap,
                         const char *entry)
{
   void *buffer = NULL;
   uint64_t address = 0;
   HRESULT hr;

   if (!d3d12_heap_buffer_size_fits(heap->size)) {
      d3d12_log_once(entry, "buffer heap larger than a VkBuffer",
                     "%s: heap desc rejected: the buffer heap is larger than a "
                     "single VkBuffer: heap %p ByteSize=%llu allocates %llu "
                     "bytes, Flags=0x%08x has D3D12DDI_HEAP_FLAG_BUFFERS, the "
                     "VkBuffer limit is %llu bytes, return E_OUTOFMEMORY "
                     "(0x8007000e)",
                     entry, (void *)heap,
                     (unsigned long long)heap->desc.ByteSize,
                     (unsigned long long)heap->size,
                     (unsigned)heap->desc.Flags,
                     (unsigned long long)D3D12_HEAP_MAX_BUFFER_SIZE);
      return E_OUTOFMEMORY;
   }
   if (dev->backend == NULL || dev->backend->buffer_create == NULL) {
      d3d12_log_once(entry, "no buffer create",
                     "%s: this build has no buffer create backend, the buffer "
                     "heap %p size=%llu gets no VkBuffer, return E_FAIL "
                     "(0x80004005)",
                     entry, (void *)heap, (unsigned long long)heap->size);
      return E_FAIL;
   }

   hr = dev->backend->buffer_create(dev, heap->memory, 0, heap->size, &buffer,
                                    &address);
   if (FAILED(hr) || buffer == NULL) {
      hr = FAILED(hr) ? hr : E_FAIL;
      d3d12_log_once(entry, "buffer create failed",
                     "%s: creating the VkBuffer over heap %p size=%llu failed "
                     "(HRESULT 0x%08x, buffer is %s), return 0x%08x",
                     entry, (void *)heap, (unsigned long long)heap->size,
                     (unsigned)hr, buffer == NULL ? "NULL" : "valid",
                     (unsigned)hr);
      return hr;
   }
   /* 堆里的缓冲地址按堆地址加偏移计算；后端交回的缓冲地址应与堆地址相同。不同
    * 时只写一行，仍以堆地址为准（两者的一致性由 PanVK 一侧的绑定保证）。 */
   if (address != heap->gpu_address) {
      d3d12_log_once(entry, "buffer address differs",
                     "%s: the backend returned buffer address 0x%016llx for heap "
                     "%p, the heap address is 0x%016llx; the heap address is "
                     "used",
                     entry, (unsigned long long)address, (void *)heap,
                     (unsigned long long)heap->gpu_address);
   }

   heap->buffer = buffer;
   /* 登记不成（条目内存不足）只写一行：堆与它的缓冲仍然可用，只是按地址查不到
    * （立即写入与输入装配视图写原因跳过）。 */
   heap->va_entry = d3d12_va_map_register(&dev->va_map, heap->gpu_address,
                                          heap->size, buffer);
   d3d12_log("%s: heap %p VkBuffer %p covers the whole heap: size=%llu, GPU "
             "address=0x%016llx",
             entry, (void *)heap, buffer, (unsigned long long)heap->size,
             (unsigned long long)heap->gpu_address);
   return S_OK;
}

HRESULT
d3d12_heap_create_runtime(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                          D3D12DDI_HRTRESOURCE hRTHeap,
                          const D3D12DDIARG_CREATEHEAP_0001 *desc,
                          const struct d3d12_heap_alloc_extras *extras)
{
   return d3d12_heap_create_runtime_at(hDevice, hHeap, hRTHeap, desc, extras, 0);
}

HRESULT
d3d12_heap_create_runtime_at(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                             D3D12DDI_HRTRESOURCE hRTHeap,
                             const D3D12DDIARG_CREATEHEAP_0001 *desc,
                             const struct d3d12_heap_alloc_extras *extras,
                             uint64_t create_at)
{
   struct d3d12_heap *heap;
   HRESULT hr;

   hr = d3d12_heap_create_with_extras(hDevice, hHeap, hRTHeap, desc, extras,
                                      hRTHeap.handle != NULL, create_at);
   if (FAILED(hr))
      return hr;

   /* PRIMARY 堆的分配留给资源入口，那里只放可显示的纹理，不建 VkBuffer。 */
   heap = (struct d3d12_heap *)hHeap.pDrvPrivate;
   if (!d3d12_heap_is_created(heap) ||
       ((unsigned)heap->desc.Flags & (unsigned)D3D12DDI_HEAP_FLAG_BUFFERS) == 0)
      return S_OK;

   hr = d3d12_heap_create_buffer((struct d3d12_device *)hDevice.pDrvPrivate,
                                 heap, "pfnCreateHeapAndResource");
   if (FAILED(hr)) {
      heap->keylog_destroy_reason = PAN_WDDM_KEYLOG_HEAP_DESTROY_ROLLBACK;
      d3d12_heap_destroy(hDevice, hHeap);
   }
   return hr;
}

HRESULT
d3d12_heap_open(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                const D3D12DDIARG_CREATEHEAP_0001 *desc,
                D3DKMT_HANDLE h_allocation, D3DKMT_HANDLE h_km_resource,
                uint64_t alloc_size, unsigned alloc_priv_flags, bool no_mmap)
{
   struct d3d12_device *dev =
      (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_heap *heap;
   struct d3d12_heap_rules_error err;
   void *memory = NULL;
   uint64_t address = 0;
   HRESULT hr;

   if (dev == NULL) {
      D3D12_LOG_ONCE("open null device",
                     "pfnOpenHeapAndResource: invalid argument: hDevice is "
                     "NULL, the opened heap is not built, return E_OUTOFMEMORY "
                     "(0x8007000e)");
      return E_OUTOFMEMORY;
   }
   if (hHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("open null heap private memory",
                     "pfnOpenHeapAndResource: invalid argument: "
                     "hHeap.pDrvPrivate is NULL, the opened heap is not built, "
                     "return E_OUTOFMEMORY (0x8007000e)");
      return E_OUTOFMEMORY;
   }
   heap = (struct d3d12_heap *)hHeap.pDrvPrivate;
   /* 先清零：失败路径上运行时可能仍会调 pfnDestroyHeapAndResource，零值让它
    * 什么也不做。 */
   memset(heap, 0, sizeof(*heap));
   InitializeSRWLock(&heap->map_lock);
   InitializeSRWLock(&heap->fill_lock);
   InitializeSRWLock(&heap->va32_lock);
   list_inithead(&heap->resources);

   if (desc == NULL) {
      D3D12_LOG_ONCE("open null heap desc",
                     "pfnOpenHeapAndResource: invalid argument: the heap "
                     "description is NULL, the opened heap is not built, return "
                     "E_OUTOFMEMORY (0x8007000e)");
      memset(heap, 0, sizeof(*heap));
      return E_OUTOFMEMORY;
   }
   if (!d3d12_heap_desc_valid(desc, &err)) {
      D3D12_LOG_ONCE(err.reason,
                     "pfnOpenHeapAndResource: opened heap rejected: "
                     "hAllocation=0x%08x hKMResource=0x%08x: %s=%llu (%s), the "
                     "heap description restored from the description block is "
                     "not usable, return E_OUTOFMEMORY (0x8007000e)",
                     (unsigned)h_allocation, (unsigned)h_km_resource, err.field,
                     err.value, err.reason);
      memset(heap, 0, sizeof(*heap));
      return E_OUTOFMEMORY;
   }
   if (h_allocation == 0 || alloc_size == 0) {
      D3D12_LOG_ONCE("open no allocation",
                     "pfnOpenHeapAndResource: opened heap rejected: "
                     "hAllocation=0x%08x hKMResource=0x%08x size=%llu, the "
                     "borrowed allocation is not usable, return E_OUTOFMEMORY "
                     "(0x8007000e)",
                     (unsigned)h_allocation, (unsigned)h_km_resource,
                     (unsigned long long)alloc_size);
      memset(heap, 0, sizeof(*heap));
      return E_OUTOFMEMORY;
   }
   if (dev->backend == NULL || dev->backend->memory_open == NULL) {
      D3D12_LOG_ONCE("open no memory open",
                     "pfnOpenHeapAndResource: this build has no memory open "
                     "backend, hAllocation=0x%08x hKMResource=0x%08x size=%llu "
                     "is not opened, return E_OUTOFMEMORY (0x8007000e)",
                     (unsigned)h_allocation, (unsigned)h_km_resource,
                     (unsigned long long)alloc_size);
      memset(heap, 0, sizeof(*heap));
      return E_OUTOFMEMORY;
   }

   /* 借来的分配不由 kmod 接管：kmod 侧 owned=false，放 BO 只 Unlock2。
    * h_rt_resource 先记空，整个打开成功之后由打开入口经 d3d12_heap_adopt_open
    * 记下。 */
   heap->desc = *desc;
   heap->h_rt_resource = NULL;
   heap->alloc_priv_flags = (uint16_t)alloc_priv_flags;
   /* 打开的堆由运行时在打开时驻留（后端打开入口按这一点导入，这里只记下供
    * 日志写出）。 */
   heap->runtime_residency = true;
   hr = dev->backend->memory_open(
      dev, (uint32_t)h_allocation, alloc_size,
      d3d12_heap_gpu_va_alignment(desc),
      d3d12_heap_vk_memory_properties(desc), no_mmap, &memory, &address);
   if (FAILED(hr) || memory == NULL) {
      hr = FAILED(hr) ? hr : E_FAIL;
      D3D12_LOG_ONCE("open memory open failed",
                     "pfnOpenHeapAndResource: opening the borrowed allocation "
                     "hAllocation=0x%08x hKMResource=0x%08x size=%llu "
                     "alignment=%llu no_mmap=%s failed (HRESULT 0x%08x, memory "
                     "is %s), no heap is built, return E_OUTOFMEMORY "
                     "(0x8007000e)",
                     (unsigned)h_allocation, (unsigned)h_km_resource,
                     (unsigned long long)alloc_size,
                     (unsigned long long)d3d12_heap_gpu_va_alignment(desc),
                     no_mmap ? "yes" : "no", (unsigned)hr,
                     memory == NULL ? "NULL" : "valid");
      memset(heap, 0, sizeof(*heap));
      return E_OUTOFMEMORY;
   }

   heap->size = alloc_size;
   heap->h_allocation = h_allocation;
   heap->memory = memory;
   heap->gpu_address = address;
   heap->allocation_owned = false;
   heap->opened = true;

   /* 打开的堆是运行时或别的进程建的：分配日志的属主记成打开出的这个堆。打开出的
    * 资源随后把同一分配的属主改成本资源（d3d12_resource_open）。 */
   d3d12_heap_set_log_owner(dev, memory, (uint64_t)(uintptr_t)heap);
   heap->log_owned = true;

   /* Flags 含 BUFFERS 时照建堆入口建整块 VkBuffer 并登记地址：堆里的缓冲都引用
    * 这一个对象加自己在堆里的偏移。 */
   if (((unsigned)desc->Flags & (unsigned)D3D12DDI_HEAP_FLAG_BUFFERS) != 0) {
      hr = d3d12_heap_create_buffer(dev, heap, "pfnOpenHeapAndResource");
      if (FAILED(hr)) {
         /* 相反次序：刚打开的堆只放内存对象（不调核心层分配回调）。 */
         heap->keylog_destroy_reason = PAN_WDDM_KEYLOG_HEAP_DESTROY_ROLLBACK;
         d3d12_heap_destroy(hDevice, hHeap);
         return E_OUTOFMEMORY;
      }
   }

   d3d12_log_verbose(
      "pfnOpenHeapAndResource: heap %p opened: size=%llu, MemoryPool=%u, "
      "CPUPageProperty=%u, Flags=0x%08x, hAllocation=0x%08x, GPU "
      "address=0x%016llx, the borrowed allocation is not released by this "
      "process",
      (void *)heap, (unsigned long long)heap->size, (unsigned)desc->MemoryPool,
      (unsigned)desc->CPUPageProperty, (unsigned)desc->Flags,
      (unsigned)h_allocation, (unsigned long long)address);
   return S_OK;
}

void
d3d12_heap_adopt_open(struct d3d12_heap *heap, HANDLE h_rt_heap)
{
   if (heap == NULL || !heap->opened)
      return;
   if (h_rt_heap == NULL) {
      D3D12_LOG_ONCE("open no runtime heap handle",
                     "pfnOpenHeapAndResource: hRTHeap is NULL, the open of "
                     "hAllocation=0x%08x is not closed when heap %p is "
                     "destroyed",
                     (unsigned)heap->h_allocation, (void *)heap);
      return;
   }
   heap->h_rt_resource = h_rt_heap;
}

bool
d3d12_heap_is_opened(const struct d3d12_heap *heap)
{
   return heap != NULL && heap->opened;
}

void
d3d12_heap_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap)
{
   struct d3d12_device *dev =
      (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_heap *heap;
   struct d3d12_device_live_counts counts;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyHeapAndResource: invalid argument: hDevice is "
                     "NULL, the heap is not released");
      return;
   }
   if (hHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null heap private memory",
                     "pfnDestroyHeapAndResource: invalid argument: "
                     "hHeap.pDrvPrivate is NULL, the heap is not released");
      return;
   }
   heap = (struct d3d12_heap *)hHeap.pDrvPrivate;
   if (heap->allocation_pending) {
      /* PRIMARY 堆记下了描述、分配还没建：同一次调用里的可显示资源在建分配
       * 之前失败（判定不过、后端不在、查询失败），由建堆与资源入口拆到这里。
       * 没有可拆的东西，只清标志；失败的原因已在失败处写过。没有资源描述的
       * PRIMARY 堆在建堆与资源入口就被拒绝，不会走到这里。 */
      heap->allocation_pending = false;
      return;
   }
   if (heap->h_allocation == 0) {
      /* 没有建出的堆：失败路径上运行时会调本入口，这里不改变计数。 */
      return;
   }

   /* rk3588gpu-win（UMC-KMOD.T564）：应用堆的 BO 在下面解除映射并销毁，WDDM 的
    * UNMAP 是立即改页表，必须等引用它的已提交工作完成。最多等 10 秒；超时照旧
    * 继续拆（不挂死），写一行原因。 */
   if (!d3d12_queue_wait_all_points(dev, 10000u))
      D3D12_LOG_ONCE("heap destroy wait timeout",
                     "pfnDestroyHeapAndResource: heap %p: the device last "
                     "submission points did not complete within 10000 ms, the "
                     "heap is still released and the GPU may still reference it",
                     (void *)heap);

   /* 仍挂在堆上的资源先拆：它们的缓冲与图像绑在下面要放掉的内存对象上，资源
    * 对象里还存着本堆的指针。 */
   d3d12_resource_destroy_all_in_heap(hDevice, heap);

   /* 保留资源的块仍映到本堆（应用在映射仍存在时拆了堆）：先把映射表里指向本堆的
    * 块改成 NULL，能借到队列时当场把它们绑回零页，借不到时改为在下一个队列入口
    * 重绑。两种情况下内存都在本入口放掉（做法与理由见
    * d3d12_tile_map_heap_destroy）。 */
   if (d3d12_heap_mapped_tiles(heap) != 0)
      d3d12_tile_map_heap_destroy(dev, heap);

   /* 先注销再销毁 VkBuffer：注销之后别的线程的查找不再交出它。 */
   if (heap->buffer != NULL) {
      d3d12_va_map_unregister(&dev->va_map, heap->va_entry);
      heap->va_entry = NULL;
      if (dev->backend != NULL && dev->backend->buffer_destroy != NULL) {
         dev->backend->buffer_destroy(dev, heap->buffer);
      } else {
         D3D12_LOG_ONCE("no buffer destroy",
                        "pfnDestroyHeapAndResource: this build has no buffer "
                        "destroy backend, the VkBuffer %p of heap %p is not "
                        "released",
                        heap->buffer, (void *)heap);
      }
      heap->buffer = NULL;
   }

   /* 按需建的 VkBuffer 不在地址查找表里，直接随堆销毁。运行时拆堆时，列表录制
    * 已经不再使用这个堆，无需再取 fill_lock。 */
   if (heap->fill_buffer != NULL) {
      if (dev->backend != NULL && dev->backend->buffer_destroy != NULL) {
         dev->backend->buffer_destroy(dev, heap->fill_buffer);
      } else {
         D3D12_LOG_ONCE("no whole buffer destroy",
                        "pfnDestroyHeapAndResource: this build has no buffer "
                        "destroy backend, the whole-heap VkBuffer %p of heap %p "
                        "is not released",
                        heap->fill_buffer, (void *)heap);
      }
      heap->fill_buffer = NULL;
   }

   /* 32 位视频地址的映射在释放内存对象之前解掉：视频作业按这段地址访问分配，
    * 内存对象放掉之后地址不再归这个堆。调用前提由运行时保证：应用在 GPU 用完
    * （栅栏 signaling）之前不得拆堆。没被要过 32 位地址的堆不调内核。 */
   if (heap->va32_mapped) {
      if (dev->backend != NULL && dev->backend->video != NULL &&
          dev->backend->video->unmap32 != NULL) {
         dev->backend->video->unmap32(dev, heap->va32, heap->va32_bytes);
      } else {
         D3D12_LOG_ONCE("no video unmap backend",
                        "pfnDestroyHeapAndResource: this build has no video "
                        "unmap backend, the 32-bit video address 0x%llx of "
                        "heap %p is not unmapped",
                        (unsigned long long)heap->va32, (void *)heap);
      }
      heap->va32 = 0;
      heap->va32_bytes = 0;
      heap->va32_mapped = false;
   }

   /* 分配日志的属主在放掉内存对象之前清 0：这块分配不再是哪个堆、资源、描述符堆
    * 或查询堆的。只有设过属主的堆才调（驱动自己建的堆一直是 0，kmod 也不出事件）。
    */
   if (heap->log_owned)
      d3d12_heap_set_log_owner(dev, heap->memory, 0);

   if (dev->backend == NULL || dev->backend->memory_free == NULL) {
      D3D12_LOG_ONCE("no memory free",
                     "pfnDestroyHeapAndResource: this build has no memory free "
                     "backend, hAllocation=0x%08x memory=%p is not released",
                     (unsigned)heap->h_allocation, heap->memory);
   } else {
      dev->backend->memory_free(dev, heap->memory);
   }
   /* 内存对象释放之后，owned 的分配已由 kmod 按运行时堆资源句柄拆掉；没被
    * kmod 接管的分配由本模块收回。
    *
    * 打开的堆：分配归创建方，本进程只关自己的这次打开。运行时打开时为本进程
    * 开了一份内核资源句柄，挂在 hRTHeap 下，拆堆时运行时不代关；不关的话每打开
    * 一次就多留一份，直到设备拆掉。按 hRTHeap 释放只关这一份，创建方的分配在
    * 所有打开都关掉之后才拆；VidMm 等已排队的命令运行完再关。借来的 BO 在上面
    * 放内存对象时已解除内核的锁，之后不再用这个分配句柄。 */
   if (heap->opened) {
      if (heap->h_rt_resource != NULL)
         d3d12_heap_deallocate(hDevice, heap->h_rt_resource,
                               heap->h_allocation);
   } else if (!heap->allocation_owned) {
      d3d12_heap_deallocate(hDevice, heap->h_rt_resource, heap->h_allocation);
   }

   /* 打开的堆没有建分配，不计入分配计数。 */
   if (!heap->opened)
      d3d12_device_live_remove(dev, D3D12_DEVICE_LIVE_ALLOCATION, 1);
   d3d12_device_live_objects(dev, &counts);
   d3d12_log("pfnDestroyHeapAndResource: heap %p destroyed: size=%llu, "
             "hAllocation=0x%08x, GPU address=0x%016llx, opened=%s, "
             "allocations=%u, residency=%s",
             (void *)heap, (unsigned long long)heap->size,
             (unsigned)heap->h_allocation,
             (unsigned long long)heap->gpu_address,
             heap->opened ? "yes" : "no", (unsigned)counts.allocations,
             heap->runtime_residency ? "runtime" : "kmod");
#ifdef PAN_WDDM
   /* rk3588gpu-win（UMC-KMOD.T564）：关键级独立通道的拆堆记录（保留原 K 行的
    * 字段，另带释放原因与释放前等待的栅栏值；今天驱动拆堆不等栅栏，记 none，
    * 没等这件事本身写进日志）。 */
   {
      unsigned reason = heap->keylog_destroy_reason;

      if (reason == 0)
         reason = InterlockedCompareExchange(&dev->removed, 0, 0) != 0
                     ? PAN_WDDM_KEYLOG_HEAP_DESTROY_DEVICE
                     : PAN_WDDM_KEYLOG_HEAP_DESTROY_APP;
      struct pan_wddm_keylog_heap_destroy_info kd = {
         .heap = heap,
         .size = heap->size,
         .address = heap->gpu_address,
         .h_allocation = (uint32_t)heap->h_allocation,
         .live_alloc = (uint32_t)counts.allocations,
         .reason = reason,
         .opened = heap->opened ? 1 : 0,
         .runtime_residency = heap->runtime_residency ? 1 : 0,
         .has_wait_fence = 0,
         .wait_fence = 0,
         .has_wait_queue = 0,
         .wait_queue = 0,
      };

      pan_wddm_keylog_heap_destroy(&kd);
   }
#endif
   memset(heap, 0, sizeof(*heap));
}

void
d3d12_heap_set_destroy_reason(D3D12DDI_HHEAP hHeap, unsigned reason)
{
   struct d3d12_heap *heap = (struct d3d12_heap *)hHeap.pDrvPrivate;

   if (heap != NULL)
      heap->keylog_destroy_reason = reason;
}

HRESULT APIENTRY
d3d12_heap_map(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
               void **ppData)
{
   struct d3d12_device *dev =
      (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_heap *heap;
   HRESULT hr;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnMapHeap: invalid argument: hDevice is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null heap private memory",
                     "pfnMapHeap: invalid argument: hHeap.pDrvPrivate is NULL, "
                     "return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (ppData == NULL) {
      D3D12_LOG_ONCE("null output pointer",
                     "pfnMapHeap: invalid argument: ppData is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   heap = (struct d3d12_heap *)hHeap.pDrvPrivate;
   if (!d3d12_heap_is_created(heap)) {
      D3D12_LOG_ONCE("heap not created",
                     "pfnMapHeap: heap %p hAllocation=0 has not been created, "
                     "return E_INVALIDARG (0x80070057)",
                     (void *)heap);
      return E_INVALIDARG;
   }
   if (!d3d12_heap_cpu_visible(&heap->desc)) {
      D3D12_LOG_ONCE("cpu not visible",
                     "pfnMapHeap: heap %p hAllocation=0x%08x CPUPageProperty=%u "
                     "(D3D12DDI_CPU_PAGE_PROPERTY_NOT_AVAILABLE), the heap is "
                     "not CPU visible, return E_INVALIDARG (0x80070057)",
                     (void *)heap, (unsigned)heap->h_allocation,
                     (unsigned)heap->desc.CPUPageProperty);
      return E_INVALIDARG;
   }

   /* 计数与指针在同一把锁里改：重复映射交回第一次的指针，并且只让第一次调
    * 后端。运行时可能从多个线程映射同一个堆。 */
   AcquireSRWLockExclusive(&heap->map_lock);
   if (heap->offered) {
      /* BO 已经让出给 VidMm：kmod 丢掉整块 BO 的 CPU 映射之后应用手里的指针已
       * 经失效，收回之前不能再映射。 */
      D3D12_LOG_ONCE("heap offered",
                     "pfnMapHeap: invalid argument: heap %p hAllocation=0x%08x "
                     "is offered to VidMm, its CPU mapping was dropped and the "
                     "heap cannot be mapped until it is reclaimed, return "
                     "E_INVALIDARG (0x80070057)",
                     (void *)heap, (unsigned)heap->h_allocation);
      ReleaseSRWLockExclusive(&heap->map_lock);
      return E_INVALIDARG;
   }
   if (heap->map_count != 0) {
      heap->map_count++;
      *ppData = heap->map_ptr;
      d3d12_log_verbose("pfnMapHeap: heap %p hAllocation=0x%08x -> CPU "
                        "pointer %p (map count %u)",
                        (void *)heap, (unsigned)heap->h_allocation,
                        heap->map_ptr, (unsigned)heap->map_count);
      ReleaseSRWLockExclusive(&heap->map_lock);
      return S_OK;
   }
   if (dev->backend == NULL || dev->backend->memory_map == NULL) {
      D3D12_LOG_ONCE("no memory map",
                     "pfnMapHeap: this build has no memory map backend, heap "
                     "%p hAllocation=0x%08x is not mapped, return E_FAIL "
                     "(0x80004005)",
                     (void *)heap, (unsigned)heap->h_allocation);
      ReleaseSRWLockExclusive(&heap->map_lock);
      return E_FAIL;
   }

   hr = dev->backend->memory_map(dev, heap->memory, &heap->map_ptr);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("map failed",
                     "pfnMapHeap: mapping heap %p hAllocation=0x%08x failed "
                     "(HRESULT 0x%08x), return 0x%08x",
                     (void *)heap, (unsigned)heap->h_allocation,
                     (unsigned)hr, (unsigned)hr);
      heap->map_ptr = NULL;
      ReleaseSRWLockExclusive(&heap->map_lock);
      return hr;
   }
   if (heap->map_ptr == NULL) {
      D3D12_LOG_ONCE("map returned null",
                     "pfnMapHeap: the memory map backend returned S_OK but the "
                     "CPU pointer is NULL (heap %p hAllocation=0x%08x), return "
                     "E_FAIL (0x80004005)",
                     (void *)heap, (unsigned)heap->h_allocation);
      ReleaseSRWLockExclusive(&heap->map_lock);
      return E_FAIL;
   }

   heap->map_count = 1;
   *ppData = heap->map_ptr;
   /* 诊断：运行时的 CPU 读写按这一指针加资源在堆里的偏移与子资源信息换算地址，
    * 与 pfnCheckSubresourceInfo 的详细行一起读。 */
   d3d12_log_verbose("pfnMapHeap: heap %p hAllocation=0x%08x -> CPU pointer %p "
                     "(map count 1), size=%llu, CPUPageProperty=%u",
                     (void *)heap, (unsigned)heap->h_allocation, heap->map_ptr,
                     (unsigned long long)heap->desc.ByteSize,
                     (unsigned)heap->desc.CPUPageProperty);
   /* WRITE_BACK 的堆照写合并映射：结果正确，CPU 读慢。内核驱动补缓存映射是另
    * 一张单，本工作流不做；第一次映射时写一行说明（模块文档
    * rk3588gpu-win/docs/d3d12/memory/cpu-access/）。 */
   if (heap->desc.CPUPageProperty == D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK) {
      D3D12_LOG_ONCE("write back mapped write combined",
                     "pfnMapHeap: heap %p hAllocation=0x%08x "
                     "CPUPageProperty=%u (D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK) "
                     "is mapped write-combined: CPU writes are correct and CPU "
                     "reads are slow, the kernel driver has no cached mapping",
                     (void *)heap, (unsigned)heap->h_allocation,
                     (unsigned)heap->desc.CPUPageProperty);
   }
   ReleaseSRWLockExclusive(&heap->map_lock);
   return S_OK;
}

void APIENTRY
d3d12_heap_unmap(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap)
{
   struct d3d12_device *dev =
      (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_heap *heap;
   HRESULT hr;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnUnmapHeap: invalid argument: hDevice is NULL, the heap "
                     "is not unmapped");
      return;
   }
   if (hHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null heap private memory",
                     "pfnUnmapHeap: invalid argument: hHeap.pDrvPrivate is NULL, "
                     "the heap is not unmapped");
      return;
   }
   heap = (struct d3d12_heap *)hHeap.pDrvPrivate;
   if (!d3d12_heap_is_created(heap)) {
      D3D12_LOG_ONCE("heap not created",
                     "pfnUnmapHeap: heap %p hAllocation=0 has not been created, "
                     "nothing is unmapped",
                     (void *)heap);
      return;
   }

   AcquireSRWLockExclusive(&heap->map_lock);
   if (heap->map_count == 0) {
      ReleaseSRWLockExclusive(&heap->map_lock);
      D3D12_LOG_ONCE("heap not mapped",
                     "pfnUnmapHeap: heap %p hAllocation=0x%08x is not mapped "
                     "(map count 0), nothing is unmapped",
                     (void *)heap, (unsigned)heap->h_allocation);
      return;
   }
   heap->map_count--;
   if (heap->map_count != 0) {
      ReleaseSRWLockExclusive(&heap->map_lock);
      return;
   }

   /* 计数归 0 才真正解除映射。后端没有解除映射入口时映射那一步也不会成功，
    * 这里只写一行原因。 */
   if (dev->backend == NULL || dev->backend->memory_unmap == NULL) {
      D3D12_LOG_ONCE("no memory unmap",
                     "pfnUnmapHeap: this build has no memory unmap backend, heap "
                     "%p hAllocation=0x%08x keeps the CPU pointer, no cached "
                     "mapping is released",
                     (void *)heap, (unsigned)heap->h_allocation);
      ReleaseSRWLockExclusive(&heap->map_lock);
      return;
   }

   hr = dev->backend->memory_unmap(dev, heap->memory);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("unmap failed",
                     "pfnUnmapHeap: unmapping heap %p hAllocation=0x%08x failed "
                     "(HRESULT 0x%08x)",
                     (void *)heap, (unsigned)heap->h_allocation, (unsigned)hr);
   }
   heap->map_ptr = NULL;
   ReleaseSRWLockExclusive(&heap->map_lock);
}

/* 内嵌 GPU 内存的堆描述：L0 与写合并，只当缓冲用，节点 1，对齐 0。描述符与采
 * 样器描述按 32 字节对齐，堆按 64 KiB 取整，满足这一点。 */
static void
d3d12_heap_fill_embedded_desc(UINT64 bytes, D3D12DDIARG_CREATEHEAP_0001 *desc)
{
   memset(desc, 0, sizeof(*desc));
   desc->ByteSize = bytes;
   desc->Alignment = 0;
   desc->MemoryPool = D3D12DDI_MEMORY_POOL_L0;
   desc->CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE;
   desc->Flags = D3D12DDI_HEAP_FLAG_BUFFERS;
   desc->CreationNodeMask = 1;
   desc->VisibleNodeMask = 1;
}

HRESULT
d3d12_heap_create_embedded_with_extras(D3D12DDI_HDEVICE hDevice,
                                       D3D12DDI_HHEAP hHeap, UINT64 bytes,
                                       const struct d3d12_heap_alloc_extras *extras,
                                       const char *entry,
                                       const char *owner_kind,
                                       const void *owner,
                                       bool runtime_residency, void **out_map)
{
   D3D12DDIARG_CREATEHEAP_0001 desc;
   D3D12DDI_HRTRESOURCE h_rt;
   struct d3d12_heap *heap = (struct d3d12_heap *)hHeap.pDrvPrivate;
   void *map_ptr = NULL;
   UINT64 map_bytes;
   HRESULT hr;

   *out_map = NULL;
   d3d12_heap_fill_embedded_desc(bytes, &desc);
   memset(&h_rt, 0, sizeof(h_rt));

   /* 内嵌堆没有运行时堆句柄，驻留归属由调用方给出：着色器可见描述符堆的内嵌堆
    * 随描述符堆由运行时驻留，其余（根签名、视频编码堆的块、命令列表的历史缓冲）
    * 由 kmod 驻留。extras 是分配附加项：历史缓冲要带
    * RKG_ALLOC_PRIV_F_HISTORY_BUFFER，其余调用方传 NULL。 */
   hr = d3d12_heap_create_with_extras(hDevice, hHeap, h_rt, &desc, extras,
                                      runtime_residency, 0);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "embedded create",
                     "%s: %s %p embedded heap create failed (HRESULT 0x%08x), "
                     "%llu bytes",
                     entry, owner_kind, owner, (unsigned)hr,
                     (unsigned long long)bytes);
      return hr;
   }

   hr = d3d12_heap_map(hDevice, hHeap, &map_ptr);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "embedded map",
                     "%s: %s %p embedded heap %p map failed (HRESULT 0x%08x), "
                     "the embedded heap is released",
                     entry, owner_kind, owner, (void *)heap, (unsigned)hr);
      heap->keylog_destroy_reason = PAN_WDDM_KEYLOG_HEAP_DESTROY_ROLLBACK;
      d3d12_heap_destroy(hDevice, hHeap);
      return hr;
   }

   map_bytes = d3d12_heap_byte_size(heap);
   if (map_ptr == NULL || map_bytes > (UINT64)SIZE_MAX) {
      d3d12_log_once(entry, "embedded map size",
                     "%s: %s %p embedded heap %p mapped %llu bytes (pointer "
                     "%p), which does not fit in SIZE_T, the embedded heap is "
                     "released, return E_OUTOFMEMORY (0x8007000e)",
                     entry, owner_kind, owner, (void *)heap,
                     (unsigned long long)map_bytes, map_ptr);
      d3d12_heap_unmap(hDevice, hHeap);
      heap->keylog_destroy_reason = PAN_WDDM_KEYLOG_HEAP_DESTROY_ROLLBACK;
      d3d12_heap_destroy(hDevice, hHeap);
      return E_OUTOFMEMORY;
   }

   /* 清零：描述符为全 0 时是空描述符。 */
   memset(map_ptr, 0, (size_t)map_bytes);
   *out_map = map_ptr;
   return S_OK;
}

HRESULT
d3d12_heap_create_embedded(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                           UINT64 bytes, const char *entry,
                           const char *owner_kind, const void *owner,
                           bool runtime_residency, void **out_map)
{
   return d3d12_heap_create_embedded_with_extras(
      hDevice, hHeap, bytes, NULL, entry, owner_kind, owner,
      runtime_residency, out_map);
}

void
d3d12_heap_destroy_embedded(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap)
{
   d3d12_heap_unmap(hDevice, hHeap);
   d3d12_heap_destroy(hDevice, hHeap);
}

bool
d3d12_heap_is_created(const struct d3d12_heap *heap)
{
   return heap != NULL && heap->h_allocation != 0;
}

void
d3d12_heap_set_shared(struct d3d12_heap *heap,
                      const struct d3d12_shared_plan *plan)
{
   if (heap == NULL)
      return;
   d3d12_shared_plan_to_heap_shared(plan, &heap->shared);
}

const struct d3d12_heap_shared *
d3d12_heap_shared(const struct d3d12_heap *heap)
{
   if (heap == NULL || !heap->shared.has_resource)
      return NULL;
   return &heap->shared;
}

const D3D12DDIARG_CREATEHEAP_0001 *
d3d12_heap_desc(const struct d3d12_heap *heap)
{
   /* 分配还没建的 PRIMARY 堆也回答：资源入口要按它算可显示计划。 */
   return heap != NULL && (heap->h_allocation != 0 || heap->allocation_pending)
             ? &heap->desc
             : NULL;
}

unsigned
d3d12_heap_alloc_priv_flags(const struct d3d12_heap *heap)
{
   return heap != NULL ? (unsigned)heap->alloc_priv_flags : 0u;
}

bool
d3d12_heap_allocation_pending(const struct d3d12_heap *heap)
{
   return heap != NULL && heap->allocation_pending;
}

UINT64
d3d12_heap_byte_size(const struct d3d12_heap *heap)
{
   return heap != NULL ? heap->size : 0;
}

D3DKMT_HANDLE
d3d12_heap_allocation(const struct d3d12_heap *heap)
{
   return heap != NULL ? heap->h_allocation : 0;
}

void *
d3d12_heap_memory(const struct d3d12_heap *heap)
{
   return heap != NULL && heap->h_allocation != 0 ? heap->memory : NULL;
}

UINT64
d3d12_heap_address(const struct d3d12_heap *heap)
{
   return heap != NULL ? heap->gpu_address : 0;
}

void *
d3d12_heap_backend_buffer(const struct d3d12_heap *heap)
{
   return heap != NULL && heap->h_allocation != 0 ? heap->buffer : NULL;
}

/* 供录制入口按字节区间写堆内存的整块 VkBuffer，例如增强屏障把 AFBC 头部写零。
 * 放缓冲的堆交回建堆时的对象；其余堆按需建一个，不登记地址查找表：应用不按
 * 地址访问这一块，放置缓冲仍要堆含 BUFFERS。几个线程可同时调用，检查与建立在
 * 同一把锁里；建立失败不缓存，下一次调用再试。 */
void *
d3d12_heap_whole_buffer(struct d3d12_device *dev, struct d3d12_heap *heap)
{
   void *buffer = NULL;
   uint64_t address = 0;
   HRESULT hr;

   if (dev == NULL || heap == NULL || heap->h_allocation == 0) {
      D3D12_LOG_ONCE("whole buffer no allocation",
                     "d3d12_heap_whole_buffer: heap %p is not created or its "
                     "allocation is pending, no VkBuffer is returned",
                     (void *)heap);
      return NULL;
   }
   if (heap->buffer != NULL)
      return heap->buffer;

   AcquireSRWLockExclusive(&heap->fill_lock);
   if (heap->fill_buffer != NULL) {
      buffer = heap->fill_buffer;
      goto out;
   }
   if (!d3d12_heap_buffer_size_fits(heap->size)) {
      D3D12_LOG_ONCE("whole buffer too large",
                     "d3d12_heap_whole_buffer: heap %p allocates %llu bytes, "
                     "more than the VkBuffer limit of %llu bytes, no VkBuffer "
                     "is created",
                     (void *)heap, (unsigned long long)heap->size,
                     (unsigned long long)D3D12_HEAP_MAX_BUFFER_SIZE);
      goto out;
   }
   if (dev->backend == NULL || dev->backend->buffer_create == NULL) {
      D3D12_LOG_ONCE("whole buffer no create backend",
                     "d3d12_heap_whole_buffer: this build has no buffer create "
                     "backend, heap %p gets no VkBuffer",
                     (void *)heap);
      goto out;
   }

   hr = dev->backend->buffer_create(dev, heap->memory, 0, heap->size, &buffer,
                                    &address);
   if (FAILED(hr) || buffer == NULL) {
      hr = FAILED(hr) ? hr : E_FAIL;
      D3D12_LOG_ONCE("whole buffer create failed",
                     "d3d12_heap_whole_buffer: creating the VkBuffer over heap "
                     "%p size=%llu failed (HRESULT 0x%08x)",
                     (void *)heap, (unsigned long long)heap->size,
                     (unsigned)hr);
      buffer = NULL;
      goto out;
   }

   heap->fill_buffer = buffer;
   d3d12_log("d3d12_heap_whole_buffer: heap %p VkBuffer %p created over the "
             "whole heap for byte writes, not registered for address lookup: "
             "size=%llu, GPU address=0x%016llx",
             (void *)heap, buffer, (unsigned long long)heap->size,
             (unsigned long long)address);

out:
   ReleaseSRWLockExclusive(&heap->fill_lock);
   return buffer;
}

HRESULT
d3d12_heap_video_va32(struct d3d12_device *dev, struct d3d12_heap *heap,
                      uint64_t *out_va)
{
   uint64_t va = 0;
   HRESULT hr;

   if (out_va != NULL)
      *out_va = 0;
   if (dev == NULL || heap == NULL || out_va == NULL ||
       heap->h_allocation == 0) {
      D3D12_LOG_ONCE("video va32 no heap",
                     "d3d12_heap_video_va32: invalid argument: dev=%p "
                     "heap=%p out=%p hAllocation=0x%08x, return E_INVALIDARG "
                     "(0x80070057)",
                     (void *)dev, (void *)heap, (void *)out_va,
                     heap != NULL ? (unsigned)heap->h_allocation : 0u);
      return E_INVALIDARG;
   }

   AcquireSRWLockExclusive(&heap->va32_lock);
   if (heap->va32_mapped) {
      *out_va = heap->va32;
      ReleaseSRWLockExclusive(&heap->va32_lock);
      return S_OK;
   }
   if (dev->backend == NULL || dev->backend->video == NULL ||
       dev->backend->video->map32 == NULL) {
      ReleaseSRWLockExclusive(&heap->va32_lock);
      D3D12_LOG_ONCE("video va32 no backend",
                     "d3d12_heap_video_va32: this build has no video map "
                     "backend, heap %p hAllocation=0x%08x gets no 32-bit video "
                     "address",
                     (void *)heap, (unsigned)heap->h_allocation);
      return E_FAIL;
   }

   /* 失败不缓存：三个字段保持原样，下一次调用重试。映射的字节数取分配大小：
    * 内核按整块分配映射，堆里的资源都落在这块里。 */
   hr = dev->backend->video->map32(dev, heap->h_allocation, heap->size, &va);
   if (FAILED(hr) || va == 0) {
      hr = FAILED(hr) ? hr : E_FAIL;
      ReleaseSRWLockExclusive(&heap->va32_lock);
      D3D12_LOG_ONCE("video va32 map failed",
                     "d3d12_heap_video_va32: mapping heap %p "
                     "hAllocation=0x%08x bytes=%llu to a 32-bit video address "
                     "failed (HRESULT 0x%08x)",
                     (void *)heap, (unsigned)heap->h_allocation,
                     (unsigned long long)heap->size, (unsigned)hr);
      return hr;
   }

   heap->va32 = va;
   heap->va32_bytes = heap->size;
   heap->va32_mapped = true;
   ReleaseSRWLockExclusive(&heap->va32_lock);

   d3d12_log("d3d12_heap_video_va32: heap %p hAllocation=0x%08x mapped %llu "
             "bytes at 32-bit video address 0x%llx",
             (void *)heap, (unsigned)heap->h_allocation,
             (unsigned long long)heap->size, (unsigned long long)va);
   *out_va = va;
   return S_OK;
}

struct list_head *
d3d12_heap_resource_list(struct d3d12_heap *heap)
{
   return heap != NULL && heap->h_allocation != 0 ? &heap->resources : NULL;
}

bool
d3d12_heap_allocation_owned(const struct d3d12_heap *heap)
{
   return heap != NULL && heap->allocation_owned;
}

UINT32
d3d12_heap_map_count(const struct d3d12_heap *heap)
{
   UINT32 count;

   if (heap == NULL)
      return 0;

   AcquireSRWLockExclusive((SRWLOCK *)&heap->map_lock);
   count = heap->map_count;
   ReleaseSRWLockExclusive((SRWLOCK *)&heap->map_lock);
   return count;
}

void *
d3d12_heap_lock_mapping(const struct d3d12_heap *heap)
{
   if (heap == NULL)
      return NULL;

   AcquireSRWLockExclusive((SRWLOCK *)&heap->map_lock);
   return heap->map_count != 0 ? heap->map_ptr : NULL;
}

void
d3d12_heap_unlock_mapping(const struct d3d12_heap *heap)
{
   if (heap != NULL)
      ReleaseSRWLockExclusive((SRWLOCK *)&heap->map_lock);
}

bool
d3d12_heap_is_offered(const struct d3d12_heap *heap)
{
   bool offered;

   if (heap == NULL)
      return false;

   AcquireSRWLockExclusive((SRWLOCK *)&heap->map_lock);
   offered = heap->offered;
   ReleaseSRWLockExclusive((SRWLOCK *)&heap->map_lock);
   return offered;
}

void
d3d12_heap_set_offered(struct d3d12_heap *heap, bool offered)
{
   if (heap == NULL)
      return;

   AcquireSRWLockExclusive(&heap->map_lock);
   heap->offered = offered;
   ReleaseSRWLockExclusive(&heap->map_lock);
}

/* ---- 块映射的反向记录 ------------------------------------------------------ */

struct d3d12_heap_tile_ref *
d3d12_heap_tile_ref_alloc(void)
{
   return calloc(1, sizeof(struct d3d12_heap_tile_ref));
}

bool
d3d12_heap_tiles_add(struct d3d12_heap *heap, struct d3d12_resource *resource,
                     uint32_t tiles, struct d3d12_heap_tile_ref **spare)
{
   struct d3d12_heap_tile_ref *ref;
   bool ok = true;

   if (heap == NULL || tiles == 0u)
      return true;

   AcquireSRWLockExclusive(&heap->tile_lock);
   for (ref = heap->tile_refs; ref != NULL; ref = ref->next) {
      if (ref->resource == resource)
         break;
   }
   if (ref == NULL && spare != NULL && *spare != NULL) {
      ref = *spare;
      *spare = ref->next;
      ref->resource = resource;
      ref->tiles = 0u;
      ref->next = heap->tile_refs;
      heap->tile_refs = ref;
   }
   if (ref != NULL) {
      ref->tiles += tiles;
      InterlockedExchangeAdd64(&heap->mapped_tiles, (LONG64)tiles);
   } else {
      ok = false;
   }
   ReleaseSRWLockExclusive(&heap->tile_lock);

   if (!ok)
      d3d12_log_once("d3d12_heap_tiles_add", "no spare",
                     "d3d12_heap_tiles_add: heap %p: no spare record for "
                     "reserved resource %p (%u tile(s)): the caller prepared "
                     "fewer records than heaps, the reverse count of this heap "
                     "misses these tiles", (void *)heap, (void *)resource,
                     tiles);
   return ok;
}

void
d3d12_heap_tiles_remove(struct d3d12_heap *heap,
                        struct d3d12_resource *resource, uint32_t tiles)
{
   struct d3d12_heap_tile_ref **link;
   struct d3d12_heap_tile_ref *ref = NULL;
   uint32_t had = 0u;
   uint32_t taken = 0u;

   if (heap == NULL || tiles == 0u)
      return;

   AcquireSRWLockExclusive(&heap->tile_lock);
   for (link = &heap->tile_refs; *link != NULL; link = &(*link)->next) {
      if ((*link)->resource == resource) {
         ref = *link;
         break;
      }
   }
   if (ref != NULL) {
      had = ref->tiles;
      taken = tiles < had ? tiles : had;
      ref->tiles -= taken;
      InterlockedExchangeAdd64(&heap->mapped_tiles, -(LONG64)taken);
      if (ref->tiles == 0u) {
         *link = ref->next;
         free(ref);
      }
   }
   ReleaseSRWLockExclusive(&heap->tile_lock);

   /* 两种不一致各写第一次：表里没有这个资源，与表里的块数不够减。 */
   if (ref == NULL)
      d3d12_log_once("d3d12_heap_tiles_remove", "count mismatch: no record",
                     "d3d12_heap_tiles_remove: heap %p: reserved resource %p "
                     "unmaps %u tile(s) but the heap has no record for it; "
                     "nothing removed, the reverse count was out of step with "
                     "the mapping table", (void *)heap, (void *)resource,
                     tiles);
   else if (taken != tiles)
      d3d12_log_once("d3d12_heap_tiles_remove", "count mismatch: too few",
                     "d3d12_heap_tiles_remove: heap %p: reserved resource %p "
                     "unmaps %u tile(s) but the heap records %u for it; %u "
                     "removed, the reverse count was out of step with the "
                     "mapping table", (void *)heap, (void *)resource, tiles,
                     had, taken);
}

uint64_t
d3d12_heap_mapped_tiles(const struct d3d12_heap *heap)
{
   if (heap == NULL)
      return 0u;
   return (uint64_t)InterlockedCompareExchange64(
      (volatile LONG64 *)&heap->mapped_tiles, 0, 0);
}

struct d3d12_heap_tile_ref *
d3d12_heap_tile_refs_take(struct d3d12_heap *heap, uint64_t *out_tiles)
{
   struct d3d12_heap_tile_ref *refs;

   if (out_tiles != NULL)
      *out_tiles = 0u;
   if (heap == NULL)
      return NULL;

   AcquireSRWLockExclusive(&heap->tile_lock);
   refs = heap->tile_refs;
   heap->tile_refs = NULL;
   if (out_tiles != NULL)
      *out_tiles = (uint64_t)InterlockedExchange64(&heap->mapped_tiles, 0);
   else
      InterlockedExchange64(&heap->mapped_tiles, 0);
   ReleaseSRWLockExclusive(&heap->tile_lock);
   return refs;
}
