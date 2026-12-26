/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-MEM-INTOP
 *
 * 把运行时的一个堆分配包装成 PanVK 的内存对象，并在这块内存的偏移上建缓冲。
 * D3D12 前端经这一节的十一个入口使用本文件；声明、每个入口的返回值含义与两侧共用
 * 的约定在 panvk_d3d12.h（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/），内存对象
 * 与缓冲的所有权、失败收尾在 rk3588gpu-win/docs/d3d12/memory/memory-interop/。
 *
 * 一块分配有三方记账：
 * - 运行时：pfnAllocateCb 建分配，hResource 是运行时堆资源句柄。BO 导入成功之后
 *   由 kmod 的 owned 导入接管，最后一次放 BO 时按这个句柄拆分配；BO 导入之前的
 *   失败不碰分配，由调用方的 pfnDeallocateCb 收回。导入入口经 out_allocation_owned
 *   回答属于哪一种。打开入口导入的分配不归本进程（借来的 BO），放 BO 只解除
 *   内核的锁；本进程这次打开的句柄由 D3D12 前端在放掉内存对象之后关。
 * - kmod：pan_kmod_bo_import_wddm 按 hAllocation 去重并加引用，BO 的归属为 owned
 *   或借来。
 * - PanVK：VkDeviceMemory 持有 BO，地址从逻辑设备的地址分配器取。
 *
 * 本文件只被 D3D12 驱动调用，编进 d3d12/meson.build 的 d3d12_panvk_dev，不进
 * libpanvk（Vulkan 驱动那一档的编译单元一个也不多）；两个内部接口单测经
 * d3d12_panvk_dev_link 链接它。直接调用的六个 ICD 入口（panvk_FreeMemory、
 * panvk_CreateBuffer 等）的原型取自生成的 panvk_entrypoints.h。
 */

#include <limits.h>

#include "genxml/decode.h"

#include "util/macros.h"
#include "util/u_atomic.h"

#include "vk_device_memory.h"
#include "vk_log.h"

#include "panvk_d3d12.h"

#include "panvk_buffer.h"
#include "panvk_device.h"
#include "panvk_device_memory.h"
#include "panvk_entrypoints.h"
#include "panvk_instance.h"
#include "panvk_physical_device.h"

#ifdef PAN_WDDM

#include "lib/kmod/pan_kmod.h"
#include "lib/kmod/pan_wddm_kmod.h"

/* 失败的日志各写第一次，之后只计数：同一原因重复出现时日志不被同样的行占满。
 * 计数走原子加：运行时可能从多个线程建堆与建缓冲。 */
enum panvk_d3d12_memory_log_reason {
   PANVK_D3D12_MEMORY_LOG_IMPORT_PARAMS = 0,
   PANVK_D3D12_MEMORY_LOG_OPEN_PARAMS,
   PANVK_D3D12_MEMORY_LOG_IMPORT_AT_PARAMS,
   PANVK_D3D12_MEMORY_LOG_IMPORT_AT_ADDRESS,
   PANVK_D3D12_MEMORY_LOG_MEMORY_TYPE,
   PANVK_D3D12_MEMORY_LOG_OBJECT,
   PANVK_D3D12_MEMORY_LOG_BO,
   /* BO 导入命中去重、BO 大小与取址长度不等，按 BO 大小重取地址失败。自选地址取
    * 不到不在这里计：那一种计入设备的 alloc_diag（panvk_report_alloc_failure） */
   PANVK_D3D12_MEMORY_LOG_BO_SIZE,
   /* 按给定地址取址失败：VM 自行选地址的设备写一种原因，其余按判定分四种原因
    * 各写一次（不与预留范围相交的一支按地址在不在首窗里分两种） */
   PANVK_D3D12_MEMORY_LOG_VA_HEAP_AT_AUTO_VA,
   PANVK_D3D12_MEMORY_LOG_VA_HEAP_AT_MAIN,
   PANVK_D3D12_MEMORY_LOG_VA_HEAP_AT_OUTSIDE,
   PANVK_D3D12_MEMORY_LOG_VA_HEAP_AT_POOL,
   PANVK_D3D12_MEMORY_LOG_VA_HEAP_AT_SPLIT,
   PANVK_D3D12_MEMORY_LOG_VM_BIND,
   PANVK_D3D12_MEMORY_LOG_MAP_PARAMS,
   PANVK_D3D12_MEMORY_LOG_UNMAP_PARAMS,
   PANVK_D3D12_MEMORY_LOG_OFFER_PARAMS,
   PANVK_D3D12_MEMORY_LOG_OFFER,
   PANVK_D3D12_MEMORY_LOG_RECLAIM_PARAMS,
   PANVK_D3D12_MEMORY_LOG_RECLAIM,
   PANVK_D3D12_MEMORY_LOG_OWNER_PARAMS,
   PANVK_D3D12_MEMORY_LOG_OWNER,
   PANVK_D3D12_MEMORY_LOG_BUFFER_PARAMS,
   PANVK_D3D12_MEMORY_LOG_BUFFER_SIZE,
   PANVK_D3D12_MEMORY_LOG_BUFFER_RANGE,
   PANVK_D3D12_MEMORY_LOG_BUFFER_CREATE,
   PANVK_D3D12_MEMORY_LOG_BUFFER_BIND,
   PANVK_D3D12_MEMORY_LOG_DECODE_MAP,
   PANVK_D3D12_MEMORY_LOG_DECODE_SIZE,
   PANVK_D3D12_MEMORY_LOG_COUNT,
};

static uint32_t panvk_d3d12_memory_log_counts[PANVK_D3D12_MEMORY_LOG_COUNT];

static uint32_t
panvk_d3d12_memory_log_once(enum panvk_d3d12_memory_log_reason reason)
{
   return p_atomic_inc_return(&panvk_d3d12_memory_log_counts[reason]) == 1;
}

/* 追踪与转储模式（PANVK_DEBUG=trace、dump、sync 建了解码上下文时）下，解码器
 * 按 GPU 地址找命令流、描述符与着色器所在的内存，找不到就断言退出。PanVK 自己
 * 建的内存对象由 panvk_AllocateMemory 登记、panvk_FreeMemory 解除；本文件建的
 * 内存对象不经 panvk_AllocateMemory，在这里按同一写法登记，释放仍走
 * panvk_FreeMemory，它按 mem->addr.dev 与 pan_kmod_bo_size 解除，并在
 * host_mapping 不为空时拆 CPU 映射。
 *
 * 登记的大小必须与解除时相同（pandecode_inject_free 断言两者相等），而登记接口的
 * 大小参数是 unsigned：4 GiB 及以上的分配截断后登记与解除对不上，这类分配不登记，
 * 写一行原因。不登记时解除一侧按地址查不到记录，不做任何事。 */
static bool
panvk_d3d12_memory_decode_size_ok(const struct panvk_device_memory *mem)
{
   const uint64_t size = pan_kmod_bo_size(mem->bo);

   if (size <= UINT_MAX)
      return true;

   if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_DECODE_SIZE))
      mesa_logw("panvk_d3d12: memory hAllocation %u va 0x%016" PRIx64
                " size %" PRIu64 " is not registered with the trace decoder: "
                "the decoder takes a 32-bit size (max %u)",
                mem->bo->handle, mem->addr.dev, size, UINT_MAX);
   return false;
}

/* 取整块 BO 的 CPU 映射存进 host_mapping，供解码器读内容。只在 dump 或 trace
 * 时取（sync 只要地址）。不能建 CPU 映射的分配（NO_MMAP）不取，按无内容登记，
 * 与 gallium 的 pan_bo.c 对不可见 BO 的做法相同；转储时解码器跳过无内容的记录。 */
static void
panvk_d3d12_memory_decode_map(struct panvk_device_memory *mem)
{
   if (!(PANVK_DEBUG(DUMP) || PANVK_DEBUG(TRACE)))
      return;

   if (mem->bo->flags & PAN_KMOD_BO_FLAG_NO_MMAP)
      return;

   void *cpu = pan_kmod_bo_mmap(mem->bo, 0, pan_kmod_bo_size(mem->bo),
                                PROT_READ | PROT_WRITE, MAP_SHARED, NULL);
   if (cpu != MAP_FAILED) {
      mem->debug.host_mapping = cpu;
      return;
   }

   if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_DECODE_MAP))
      mesa_logw("panvk_d3d12: memory hAllocation %u va 0x%016" PRIx64
                " size %" PRIu64 ": the CPU mapping for dump or trace failed; "
                "the memory is registered with the decoder without contents",
                mem->bo->handle, mem->addr.dev, pan_kmod_bo_size(mem->bo));
}

static void
panvk_d3d12_memory_decode_register(struct panvk_device *device,
                                   struct panvk_device_memory *mem)
{
   if (device->debug.decode_ctx == NULL)
      return;

   if (!panvk_d3d12_memory_decode_size_ok(mem))
      return;

   panvk_d3d12_memory_decode_map(mem);
   pandecode_inject_mmap(device->debug.decode_ctx, mem->addr.dev,
                         mem->debug.host_mapping,
                         (unsigned)pan_kmod_bo_size(mem->bo), NULL);
}

/* 选内存类型：取第一个属性位包含调用方要求的全部位的类型。堆描述的规则
 * （D12-MEM-HEAP）算出的属性位是 DEVICE_LOCAL，或 DEVICE_LOCAL | HOST_VISIBLE |
 * HOST_COHERENT。两组都取第一个满足的类型：第一组落在只有 DEVICE_LOCAL 的一项，
 * 第二组落在写合并的一致类型上（不一致的可缓存类型没有 HOST_COHERENT，选不中；
 * 内核报出 RKGPU_CAP_BO_WB_MMAP 之后那一种缓存且一致的类型排在它后面，取不到）。
 * IO 一致的设备上后一组由同时 HOST_CACHED 的类型先满足，取哪一个都不影响正确性。 */
static bool
panvk_d3d12_memory_type_index(const struct panvk_device *device,
                              uint32_t vk_memory_properties, uint32_t *out_index)
{
   const struct panvk_physical_device *physical_device =
      to_panvk_physical_device(device->vk.physical);

   for (uint32_t i = 0; i < physical_device->memory.type_count; i++) {
      if ((physical_device->memory.types[i].propertyFlags &
           vk_memory_properties) == vk_memory_properties) {
         *out_index = i;
         return true;
      }
   }

   return false;
}

/* 建缓冲时一次申请 D3D12 缓冲用得到的全部用途位：存储、统一、索引、顶点、间接、
 * 两向传输与设备地址。D3D12 的缓冲在建的时候不声明用途，视图和应用才能决定；
 * 这些用途位在 PanVK 里只有能不能用之分，不改变缓冲的存储。 */
static const VkBufferUsageFlags panvk_d3d12_buffer_usage =
   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
   VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
   VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
   VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
   VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
   VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
   VK_BUFFER_USAGE_TRANSFER_DST_BIT |
   VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

/* 按给定地址取址失败的原因行：写出分配句柄、大小、给定地址与取不到的原因。
 * vm_picks_address 为真时（VM 带 AUTO_VA，地址由 kmod 自选）写一种原因，其余按
 * 判定写另外四种之一：预留池里已占用、跨预留范围的边界、首窗里不空闲、既不在首窗
 * 里也不在任何预留范围里（数据窗里的地址只有按地址预留过才能按地址取，见
 * panvk_d3d12_internal_address_reserve）；五种原因各写第一次，之后只计数。表在建
 * 设备之后只读，取址之后再判一次结果稳定。 */
static void
panvk_d3d12_memory_log_at_rejected(struct panvk_device *device,
                                   uint32_t h_allocation, uint64_t size,
                                   uint64_t address, bool vm_picks_address)
{
   enum panvk_va_replay_class ledger;

   /* 该设备的 VM 自行选择 GPU 地址，给定地址无法预留：与两本账无关，单写一行。 */
   if (vm_picks_address) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_VA_HEAP_AT_AUTO_VA))
         mesa_loge("panvk_d3d12: memory allocation at a given GPU VA rejected: "
                   "hAllocation %u size %" PRIu64 " address 0x%016" PRIx64
                   ": the device's VM picks GPU addresses itself, so the given "
                   "address cannot be reserved",
                   h_allocation, size, address);
      return;
   }

   /* 地址 0、大小 0 与终点回绕取不到任何一段地址：按主地址堆那一行写。跨界的说法
    * 留给"与某条预留范围相交"，那才是调用方给错了起点或大小的情形。 */
   if (address == 0 || size == 0 || address + size < address)
      ledger = PANVK_VA_REPLAY_CLASS_MAIN;
   else
      ledger = panvk_va_replay_classify(&device->as.replay, address, size);

   switch (ledger) {
   case PANVK_VA_REPLAY_CLASS_POOL:
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_VA_HEAP_AT_POOL))
         mesa_loge("panvk_d3d12: memory allocation at a given GPU VA rejected: "
                   "hAllocation %u size %" PRIu64 " address 0x%016" PRIx64
                   ": the range is not free in the reserve pool",
                   h_allocation, size, address);
      break;
   case PANVK_VA_REPLAY_CLASS_SPLIT:
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_VA_HEAP_AT_SPLIT))
         mesa_loge("panvk_d3d12: memory allocation at a given GPU VA rejected: "
                   "hAllocation %u size %" PRIu64 " address 0x%016" PRIx64
                   ": the range crosses the edge of a reserved range",
                   h_allocation, size, address);
      break;
   case PANVK_VA_REPLAY_CLASS_MAIN:
   default:
      /* 不与任何预留范围相交：在首窗里就是首窗里不空闲；不在首窗里的地址（例如
       * 数据窗里没有预留过的一段）两本账都取不到 */
      if (address >= device->as.start && size <= device->as.size &&
          address - device->as.start <= device->as.size - size) {
         if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_VA_HEAP_AT_MAIN))
            mesa_loge("panvk_d3d12: memory allocation at a given GPU VA "
                      "rejected: hAllocation %u size %" PRIu64
                      " address 0x%016" PRIx64
                      ": the range is not free in the first-window GPU address "
                      "heap 0x%016" PRIx64 " + 0x%016" PRIx64,
                      h_allocation, size, address, device->as.start,
                      device->as.size);
      } else if (panvk_d3d12_memory_log_once(
                    PANVK_D3D12_MEMORY_LOG_VA_HEAP_AT_OUTSIDE)) {
         mesa_loge("panvk_d3d12: memory allocation at a given GPU VA rejected: "
                   "hAllocation %u size %" PRIu64 " address 0x%016" PRIx64
                   ": the range is neither inside the first-window GPU address "
                   "heap 0x%016" PRIx64 " + 0x%016" PRIx64 " nor inside any "
                   "reserved range (%u reserved range(s)); an address in a data "
                   "window can only be taken at a given address after the "
                   "runtime reserved it when the device was created",
                   h_allocation, size, address, device->as.start,
                   device->as.size, device->as.replay.count);
      }
      break;
   }
}

/* 导入结果说明的取址来源：PanVK 地址堆的来源换成接口的取值。 */
static uint32_t
panvk_d3d12_memory_va_heap(enum panvk_va_heap_source source)
{
   switch (source) {
   case PANVK_VA_SOURCE_FIRST:
      return PANVK_D3D12_VA_HEAP_FIRST;
   case PANVK_VA_SOURCE_DATA:
      return PANVK_D3D12_VA_HEAP_DATA;
   case PANVK_VA_SOURCE_POOL:
      return PANVK_D3D12_VA_HEAP_POOL;
   default:
      return PANVK_D3D12_VA_HEAP_NONE;
   }
}

/* 失败时写结果说明：原因、本该取址的那本账，以及此刻两个地址堆的统计（含最大
 * 空洞，失败行要写）。info 为 NULL 时什么也不做。 */
static void
panvk_d3d12_memory_info_fail(struct panvk_device *device,
                             struct panvk_d3d12_import_info *info,
                             enum panvk_d3d12_import_fail fail, uint32_t heap)
{
   if (info == NULL)
      return;

   info->fail = fail;
   info->heap = heap;
   memset(&info->stats, 0, sizeof(info->stats));
   (void)panvk_d3d12_internal_address_stats(device, true, &info->stats);
}

/* 按导入的取址规则取一段地址：给定地址（fixed_va 非 0）按地址从预留池或首窗取；
 * 自选时 APP_DATA 先数据堆后首窗（panvk_as_alloc_data），INTERNAL 只从首窗
 * （panvk_as_alloc）。成功返回起点并经 *out_source 交回来源，失败返回 0。BO 大小与
 * 取址长度不等时按 BO 大小重取走的也是这一个函数，所以重取与首次取址同一条路。
 * 只在 VM 不带 AUTO_VA 时调用。 */
static uint64_t
panvk_d3d12_memory_va_acquire(struct panvk_device *device, uint64_t fixed_va,
                              uint64_t size, uint64_t va_alignment,
                              enum panvk_d3d12_va_kind kind,
                              enum panvk_va_heap_source *out_source)
{
   uint64_t start;

   *out_source = PANVK_VA_SOURCE_NONE;
   if (fixed_va != 0) {
      start = panvk_as_alloc_at(device, fixed_va, size);
      if (start != 0)
         *out_source =
            panvk_va_replay_classify(&device->as.replay, fixed_va, size) ==
                  PANVK_VA_REPLAY_CLASS_POOL
               ? PANVK_VA_SOURCE_POOL
               : PANVK_VA_SOURCE_FIRST;
      return start;
   }

   if (kind == PANVK_D3D12_VA_APP_DATA)
      return panvk_as_alloc_data(device, size, va_alignment, out_source);

   /* 只在 kind == INTERNAL 且 fixed_va == 0 时到这里：驱动自建的堆与打开的堆
    * 留在首窗，与着色器、内部对象同窗 */
   start = panvk_as_alloc(device, size, va_alignment);
   if (start != 0)
      *out_source = PANVK_VA_SOURCE_FIRST;
   return start;
}

/* 建内存对象、导入 BO 并把 BO 映射到 GPU 地址的公共部分。导入入口（自有分配）与
 * 打开入口（借来的分配）只差 BO 的归属、资源句柄与 CPU 映射：
 *   - owned 为真时按 h_rt_resource 接管分配（最后一次放 BO 时 kmod 拆分配）；
 *   - owned 为假时借用分配，h_rt_resource 必须为空，放 BO 只解除内核的锁；
 *   - bo_flags 里的 PAN_KMOD_BO_FLAG_NO_MMAP 不给这块分配建 CPU 映射。
 * fixed_va 为 0 时地址自选：kind 为 APP_DATA（运行时交下的应用堆）时先从数据堆取，
 * 取不到再退回首窗；INTERNAL（驱动自建的堆与打开的堆）只从首窗取。fixed_va 非 0
 * 时按这个地址取址（D3D12 按 GPU 地址回放的要求），不看 kind，取不到就整个失败，
 * 不另找地址。
 * 参数由调用方先核过（非空、非 0、对齐是 2 的幂）。out_bo_imported 回答 BO 是否
 * 已经导入成功：导入之后分配（自有时）就归 kmod 管，调用方据此决定失败时由谁
 * 收回分配。out_info（可为 NULL）写结果说明：成功时地址来自哪本账，失败时原因与
 * 两个地址堆的统计。
 *
 * 失败计入设备的 alloc_diag（panvk_report_alloc_failure，what 为
 * "D3D12 heap import"，每类第一次写全文、带两个地址堆的统计）：自选地址取不到
 * （VA_HEAP）、BO 导入失败（BO_ALLOC）、vm_bind 失败（VM_BIND）。给定地址取不到是
 * 参数问题，不计入，原因行照旧。 */
static VkResult
panvk_d3d12_memory_object_create(
   struct panvk_device *device, uint32_t h_allocation, void *h_rt_resource,
   uint64_t size, uint64_t fixed_va, uint64_t va_alignment,
   uint32_t vk_memory_properties, bool owned, uint32_t bo_flags,
   enum panvk_d3d12_va_kind kind, VkDeviceMemory *out_memory,
   uint64_t *out_address, bool *out_bo_imported,
   struct panvk_d3d12_import_info *out_info)
{
   struct panvk_device_memory *mem;
   struct pan_kmod_bo *bo;
   uint32_t memory_type_index;
   VkResult result;
   struct pan_kmod_vm_op op;
   enum panvk_va_heap_source source = PANVK_VA_SOURCE_NONE;
   const bool auto_va = (device->kmod.vm->flags & PAN_KMOD_VM_FLAG_AUTO_VA) != 0;
   /* 失败时"本该取址的那本账"：给定地址整段落在预留范围里是预留池，否则是首窗
    * （与 panvk_d3d12_memory_va_acquire 成功时的判法相同；预留范围表只在建设备
    * 时增长，这里不加锁读）；APP_DATA 两本都试过（写 DATA，前端写成
    * data+first），INTERNAL 是首窗 */
   const uint32_t want_heap =
      fixed_va != 0
         ? (size != 0 && fixed_va + size > fixed_va &&
                  panvk_va_replay_classify(&device->as.replay, fixed_va,
                                           size) == PANVK_VA_REPLAY_CLASS_POOL
               ? PANVK_D3D12_VA_HEAP_POOL
               : PANVK_D3D12_VA_HEAP_FIRST)
      : kind == PANVK_D3D12_VA_APP_DATA ? PANVK_D3D12_VA_HEAP_DATA
                                        : PANVK_D3D12_VA_HEAP_FIRST;

   if (out_bo_imported != NULL)
      *out_bo_imported = false;
   if (out_info != NULL) {
      memset(out_info, 0, sizeof(*out_info));
      out_info->va_size = size;
   }

   if (!panvk_d3d12_memory_type_index(device, vk_memory_properties,
                                      &memory_type_index)) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_MEMORY_TYPE))
         mesa_loge("panvk_d3d12: memory allocation rejected: hAllocation %u size "
                   "%" PRIu64 ": no memory type has property bits 0x%x",
                   h_allocation, size, vk_memory_properties);
      panvk_d3d12_memory_info_fail(device, out_info,
                                   PANVK_D3D12_IMPORT_FAIL_MEMORY_TYPE,
                                   PANVK_D3D12_VA_HEAP_NONE);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const VkMemoryAllocateInfo alloc_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = size,
      .memoryTypeIndex = memory_type_index,
   };

   mem = vk_device_memory_create(&device->vk, &alloc_info, NULL, sizeof(*mem));
   if (mem == NULL) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_OBJECT))
         mesa_loge("panvk_d3d12: memory allocation rejected: hAllocation %u size "
                   "%" PRIu64 " memory type %u: creating the memory object "
                   "failed",
                   h_allocation, size, memory_type_index);
      panvk_d3d12_memory_info_fail(device, out_info,
                                   PANVK_D3D12_IMPORT_FAIL_HOST_MEMORY,
                                   PANVK_D3D12_VA_HEAP_NONE);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   op = (struct pan_kmod_vm_op){
      .type = PAN_KMOD_VM_OP_TYPE_MAP,
      .va =
         {
            .start = PAN_KMOD_VM_MAP_AUTO_VA,
            .size = size,
         },
      .map =
         {
            .bo = NULL,
            .bo_offset = 0,
         },
   };

   /* 先取地址再导入 BO：地址堆取不到范围时 BO 还没有建出来，运行时分配仍在
    * 调用方手里，由前端 pfnDeallocateCb 收回。CSF（PAN_ARCH >= 9）建的 VM 不带
    * AUTO_VA，地址从逻辑设备的地址堆取，对齐由调用方给；带 AUTO_VA 的 VM 由
    * kmod 选地址并在映射后回填 op.va.start。
    *
    * fixed_va 非 0 时按这个地址取址：地址落在预留范围里就从预留池取，否则从主
    * 地址堆取，跨过预留范围的边界时失败。取不到就整个失败，不另找地址——运行时
    * 要求建在这个地址上，换个地址同样不满足要求。 */
   if (fixed_va != 0 && auto_va) {
      /* 这个 VM 的 GPU 地址由 kmod 自选，给定地址无法预留：按这一支写原因。 */
      panvk_d3d12_memory_log_at_rejected(device, h_allocation, size, fixed_va,
                                         true);
      panvk_d3d12_memory_info_fail(device, out_info,
                                   PANVK_D3D12_IMPORT_FAIL_VA_AT, want_heap);
      result = VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS;
      goto err;
   }

   if (!auto_va) {
      op.va.start = panvk_d3d12_memory_va_acquire(device, fixed_va, op.va.size,
                                                  va_alignment, kind, &source);
      if (op.va.start == 0) {
         if (fixed_va != 0) {
            panvk_d3d12_memory_log_at_rejected(device, h_allocation,
                                               op.va.size, fixed_va, false);
            panvk_d3d12_memory_info_fail(device, out_info,
                                         PANVK_D3D12_IMPORT_FAIL_VA_AT,
                                         want_heap);
            result = VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS;
         } else {
            /* 两个地址堆的已用量与最大空洞由 alloc_diag 的原因行写出（每类
             * 第一次），前端的失败行另从 out_info 写每一次的水位 */
            panvk_report_alloc_failure(device, PANVK_ALLOC_FAIL_VA_HEAP,
                                       "D3D12 heap import", op.va.size,
                                       va_alignment, 0);
            panvk_d3d12_memory_info_fail(device, out_info,
                                         PANVK_D3D12_IMPORT_FAIL_VA_HEAP,
                                         want_heap);
            result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
         }
         goto err;
      }
   }

   /* owned 导入：BO 归内存对象，最后一次 pan_kmod_bo_put 时 kmod 按
    * h_rt_resource 拆分配；借来的导入只解除内核的锁。导入成功之后运行时分配
    * （自有时）转由 kmod 管，因此从这里起 out_bo_imported 为真，后续失败也由
    * PanVK 按 BO 的归属拆掉。 */
   bo = pan_kmod_bo_import_wddm(device->kmod.dev, h_allocation, size, owned,
                                h_rt_resource, bo_flags);
   if (bo == NULL) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_BO))
         mesa_loge("panvk_d3d12: memory allocation rejected: hAllocation %u "
                   "size %" PRIu64 " hResource %p owned %u flags 0x%x: the kmod "
                   "BO import failed",
                   h_allocation, size, h_rt_resource, (unsigned)owned,
                   bo_flags);
      panvk_report_alloc_failure(device, PANVK_ALLOC_FAIL_BO_ALLOC,
                                 "D3D12 heap import", size, va_alignment, 0);
      panvk_d3d12_memory_info_fail(device, out_info,
                                   PANVK_D3D12_IMPORT_FAIL_BO_IMPORT,
                                   panvk_d3d12_memory_va_heap(source));
      result = panvk_kmod_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
      goto err;
   }

   mem->bo = bo;
   if (out_bo_imported != NULL)
      *out_bo_imported = true;

   /* 取址、映射、归还三处必须同一长度，否则数据堆会被按错误长度归还。kmod 对同一
    * 个 hAllocation 去重、交回已有的 BO 时（同进程打开自己建的分配），BO 大小可以
    * 与本次 size 不同；新建的 BO 大小就是 size。不等时先按原长度把刚取的地址还回
    * 原来那本账，再按 BO 大小从同一条路重取：自选按原 kind，给定地址按原地址。
    * 重取失败才按失败处理；这时 BO 已经加了引用、分配归已有的 BO 管，收尾只放掉
    * 这次加的引用（out_bo_imported 保持为真，前端不调 pfnDeallocateCb）。 */
   const uint64_t bo_size = pan_kmod_bo_size(bo);

   if (!auto_va && bo_size != op.va.size) {
      const uint64_t first_size = op.va.size;

      panvk_as_free(device, op.va.start, op.va.size);
      op.va.start = 0;
      op.va.size = bo_size;
      op.va.start = panvk_d3d12_memory_va_acquire(device, fixed_va, bo_size,
                                                  va_alignment, kind, &source);
      if (op.va.start == 0) {
         if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_BO_SIZE))
            mesa_loge("panvk_d3d12: memory allocation rejected: hAllocation %u "
                      "hResource %p: the kmod BO import returned an existing BO "
                      "of 0x%" PRIx64 " bytes for a 0x%" PRIx64 "-byte request, "
                      "and the GPU address range taken for the request could not "
                      "be taken again at the BO size (%s, address 0x%016" PRIx64
                      ")",
                      h_allocation, h_rt_resource, bo_size, first_size,
                      fixed_va != 0 ? "given address"
                      : kind == PANVK_D3D12_VA_APP_DATA
                         ? "application data heap, then the first window"
                         : "first window",
                      fixed_va);
         panvk_d3d12_memory_info_fail(device, out_info,
                                      PANVK_D3D12_IMPORT_FAIL_BO_SIZE,
                                      want_heap);
         if (out_info != NULL) {
            out_info->bo_size = bo_size;
            out_info->va_size = first_size;
         }
         result = fixed_va != 0 ? VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS
                                : VK_ERROR_OUT_OF_DEVICE_MEMORY;
         goto err;
      }
   }

   op.va.size = bo_size;
   op.map.bo = bo;

   const int ret = pan_kmod_vm_bind(device->kmod.vm, PAN_KMOD_VM_OP_MODE_IMMEDIATE,
                                    &op, 1);
   if (ret) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_VM_BIND))
         mesa_loge("panvk_d3d12: memory allocation rejected: hAllocation %u size "
                   "%" PRIu64 " va 0x%016" PRIx64
                   ": pan_kmod_vm_bind failed (ret %d)",
                   h_allocation, op.va.size, op.va.start, ret);
      panvk_report_alloc_failure(device, PANVK_ALLOC_FAIL_VM_BIND,
                                 "D3D12 heap import", op.va.size, va_alignment,
                                 ret);
      panvk_d3d12_memory_info_fail(device, out_info,
                                   PANVK_D3D12_IMPORT_FAIL_VM_BIND,
                                   panvk_d3d12_memory_va_heap(source));
      result = panvk_kmod_error(device, VK_ERROR_OUT_OF_DEVICE_MEMORY);
      goto err;
   }

   mem->addr.dev = op.va.start;

   /* 从这里起不再失败：登记之后对象只经 panvk_FreeMemory 释放，解除登记在那里。 */
   panvk_d3d12_memory_decode_register(device, mem);

   if (out_info != NULL) {
      out_info->fail = PANVK_D3D12_IMPORT_FAIL_OK;
      /* AUTO_VA 的 VM 由 kmod 选址，不在 PanVK 的任何一本账里 */
      out_info->heap = auto_va ? PANVK_D3D12_VA_HEAP_NONE
                               : panvk_d3d12_memory_va_heap(source);
      out_info->bo_size = bo_size;
      out_info->va_size = op.va.size;
   }
   *out_memory = panvk_device_memory_to_handle(mem);
   *out_address = op.va.start;
   return VK_SUCCESS;

err:
   if (!auto_va && op.va.start != 0)
      panvk_as_free(device, op.va.start, op.va.size);

   pan_kmod_bo_put(mem->bo);
   vk_device_memory_destroy(&device->vk, NULL, &mem->vk);
   return result;
}

/* 导入入口的参数检查，两种导入共用（打开入口的检查只差日志名）。 */
static VkResult
panvk_d3d12_memory_check_params(struct panvk_device *device,
                                uint32_t h_allocation, uint64_t size,
                                uint64_t va_alignment, void *out_memory,
                                void *out_address,
                                enum panvk_d3d12_memory_log_reason reason,
                                const char *entry)
{
   if (device != NULL && out_memory != NULL && out_address != NULL &&
       h_allocation != 0 && size != 0 && va_alignment != 0 &&
       (va_alignment & (va_alignment - 1)) == 0)
      return VK_SUCCESS;

   if (panvk_d3d12_memory_log_once(reason))
      mesa_loge("panvk_d3d12: memory %s rejected: device is %s, out_memory is "
                "%s, out_address is %s, hAllocation %u, size %" PRIu64
                ", alignment %" PRIu64
                ", the call needs a non-zero allocation handle and size and a "
                "power-of-two alignment",
                entry, device == NULL ? "NULL" : "valid",
                out_memory == NULL ? "NULL" : "valid",
                out_address == NULL ? "NULL" : "valid", h_allocation, size,
                va_alignment);
   return VK_ERROR_INITIALIZATION_FAILED;
}

/* 导入的公共入口：自选地址（address 为 0）与给定地址两种导入都经它。参数检查、
 * 给定地址为 0 的拒绝与分配管理权的回答在这里，取址与导入在
 * panvk_d3d12_memory_object_create。原来的导入与按给定地址导入两个入口是它的
 * 薄包装（INTERNAL，out_info 为空），行为与改前逐条相同。 */
VkResult
panvk_d3d12_internal_memory_import_ex(
   struct panvk_device *device, uint32_t h_allocation, void *h_rt_resource,
   uint64_t size, uint64_t address, uint64_t va_alignment,
   uint32_t vk_memory_properties, bool runtime_residency,
   enum panvk_d3d12_va_kind kind, VkDeviceMemory *out_memory,
   uint64_t *out_address, bool *out_allocation_owned,
   struct panvk_d3d12_import_info *out_info)
{
   bool bo_imported = false;
   VkResult result;

   if (out_allocation_owned != NULL)
      *out_allocation_owned = false;
   if (out_info != NULL) {
      memset(out_info, 0, sizeof(*out_info));
      out_info->va_size = size;
   }

   if (address == 0)
      result = panvk_d3d12_memory_check_params(
         device, h_allocation, size, va_alignment, out_memory, out_address,
         PANVK_D3D12_MEMORY_LOG_IMPORT_PARAMS, "import");
   else
      result = panvk_d3d12_memory_check_params(
         device, h_allocation, size, va_alignment, out_memory, out_address,
         PANVK_D3D12_MEMORY_LOG_IMPORT_AT_PARAMS, "import at a given GPU VA");
   if (result != VK_SUCCESS) {
      if (out_info != NULL)
         out_info->fail = PANVK_D3D12_IMPORT_FAIL_PARAMS;
      return result;
   }

   /* 驻留归运行时的分配（运行时建的堆、着色器可见描述符堆的内嵌堆）带
    * PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY：kmod 第一次映射时不驻留，避免与运行时
    * 那一份叠在同一个驻留计数上、使应用的逐出失效。 */
   result = panvk_d3d12_memory_object_create(
      device, h_allocation, h_rt_resource, size, address, va_alignment,
      vk_memory_properties, true,
      runtime_residency ? PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY : 0, kind,
      out_memory, out_address, &bo_imported, out_info);

   /* BO 导入成功之后运行时分配就归 kmod 管：从这里起即便后续步骤失败，分配也由
    * BO 的销毁路径收回，调用方不得再调 pfnDeallocateCb。 */
   if (out_allocation_owned != NULL && bo_imported)
      *out_allocation_owned = true;

   return result;
}

VkResult
panvk_d3d12_internal_memory_import(
   struct panvk_device *device, uint32_t h_allocation, void *h_rt_resource,
   uint64_t size, uint64_t va_alignment, uint32_t vk_memory_properties,
   bool runtime_residency, VkDeviceMemory *out_memory, uint64_t *out_address,
   bool *out_allocation_owned)
{
   return panvk_d3d12_internal_memory_import_ex(
      device, h_allocation, h_rt_resource, size, 0, va_alignment,
      vk_memory_properties, runtime_residency, PANVK_D3D12_VA_INTERNAL,
      out_memory, out_address, out_allocation_owned, NULL);
}

/* 按给定地址导入：与上面的导入入口只差地址由调用方给出（D3D12 运行时按 GPU 地址
 * 回放，经资源描述的 CreateAtVirtualAddress 交下）。地址非 0；取不到时写一行原因
 * 并回 VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS，由前端折成 E_INVALIDARG。
 *
 * 收尾与导入入口相同：地址取不到时 BO 还没有建出来，运行时分配仍在调用方手里。 */
VkResult
panvk_d3d12_internal_memory_import_at(
   struct panvk_device *device, uint32_t h_allocation, void *h_rt_resource,
   uint64_t size, uint64_t address, uint64_t va_alignment,
   uint32_t vk_memory_properties, bool runtime_residency,
   VkDeviceMemory *out_memory, uint64_t *out_address,
   bool *out_allocation_owned)
{
   if (address == 0) {
      if (out_allocation_owned != NULL)
         *out_allocation_owned = false;
      if (panvk_d3d12_memory_check_params(
             device, h_allocation, size, va_alignment, out_memory, out_address,
             PANVK_D3D12_MEMORY_LOG_IMPORT_AT_PARAMS,
             "import at a given GPU VA") != VK_SUCCESS)
         return VK_ERROR_INITIALIZATION_FAILED;
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_IMPORT_AT_ADDRESS))
         mesa_loge("panvk_d3d12: memory import at a given GPU VA rejected: "
                   "hAllocation %u size %" PRIu64
                   " address 0x%016" PRIx64
                   ": the call needs a non-zero GPU virtual address",
                   h_allocation, size, address);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   return panvk_d3d12_internal_memory_import_ex(
      device, h_allocation, h_rt_resource, size, address, va_alignment,
      vk_memory_properties, runtime_residency, PANVK_D3D12_VA_INTERNAL,
      out_memory, out_address, out_allocation_owned, NULL);
}

VkResult
panvk_d3d12_internal_memory_open(
   struct panvk_device *device, uint32_t h_allocation, uint64_t size,
   uint64_t va_alignment, uint32_t vk_memory_properties, bool no_mmap,
   VkDeviceMemory *out_memory, uint64_t *out_address)
{
   VkResult result;

   result = panvk_d3d12_memory_check_params(
      device, h_allocation, size, va_alignment, out_memory, out_address,
      PANVK_D3D12_MEMORY_LOG_OPEN_PARAMS, "open");
   if (result != VK_SUCCESS)
      return result;

   /* 打开的分配归创建方：按借来的 BO 导入（owned 为假），kmod 不拆分配；本进程
    * 这次打开的句柄由 D3D12 前端在放掉内存对象之后关。不是 CPU 可访问的分配不给
    * 它建 CPU 映射。打开的堆由运行时
    * 在打开时驻留（运行时交下了它的堆句柄），kmod 不再取驻留引用。地址留在首窗
    * （INTERNAL）：打开的是别的进程或别的 API 建的共享表面，数量少，打开时还没有
    * 运行时堆句柄，分不出应用堆与驱动自建的堆。 */
   return panvk_d3d12_memory_object_create(
      device, h_allocation, NULL, size, 0, va_alignment, vk_memory_properties,
      false,
      PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY |
         (no_mmap ? PAN_KMOD_BO_FLAG_NO_MMAP : 0),
      PANVK_D3D12_VA_INTERNAL, out_memory, out_address, NULL, NULL);
}

void
panvk_d3d12_internal_memory_free(struct panvk_device *device,
                                 VkDeviceMemory memory)
{
   if (device == NULL || memory == VK_NULL_HANDLE)
      return;

   panvk_FreeMemory(panvk_device_to_handle(device), memory, NULL);
}

VkResult
panvk_d3d12_internal_memory_map(struct panvk_device *device,
                                VkDeviceMemory memory, void **out_ptr)
{
   if (device == NULL || memory == VK_NULL_HANDLE || out_ptr == NULL) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_MAP_PARAMS))
         mesa_loge("panvk_d3d12: memory map rejected: device is %s, memory is "
                   "0x%" PRIx64 ", out_ptr is %s",
                   device == NULL ? "NULL" : "valid", (uint64_t)memory,
                   out_ptr == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const VkMemoryMapInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR,
      .memory = memory,
      .offset = 0,
      .size = VK_WHOLE_SIZE,
   };

   return panvk_MapMemory2KHR(panvk_device_to_handle(device), &info, out_ptr);
}

VkResult
panvk_d3d12_internal_memory_unmap(struct panvk_device *device,
                                  VkDeviceMemory memory)
{
   if (device == NULL || memory == VK_NULL_HANDLE) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_UNMAP_PARAMS))
         mesa_loge("panvk_d3d12: memory unmap rejected: device is %s, memory is "
                   "0x%" PRIx64,
                   device == NULL ? "NULL" : "valid", (uint64_t)memory);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const VkMemoryUnmapInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR,
      .memory = memory,
   };

   return panvk_UnmapMemory2KHR(panvk_device_to_handle(device), &info);
}

/* 让出与收回只改 BO 的状态：运行时的核心层回调已经由 D3D12 前端直调过，VidMm
 * 那一侧处理完了；kmod 这一侧丢掉整块 BO 的 CPU 映射、置或清已让出位，不再经
 * 传输调一次内核（模块文档 rk3588gpu-win/docs/d3d12/memory/offer-reclaim/）。 */
VkResult
panvk_d3d12_internal_memory_offer(struct panvk_device *device,
                                  VkDeviceMemory memory,
                                  bool *out_newly_offered)
{
   enum pan_wddm_kmod_offer_mark_result mark;

   if (out_newly_offered != NULL)
      *out_newly_offered = false;

   if (device == NULL || memory == VK_NULL_HANDLE) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_OFFER_PARAMS))
         mesa_loge("panvk_d3d12: memory offer rejected: device is %s, memory is "
                   "0x%" PRIx64,
                   device == NULL ? "NULL" : "valid", (uint64_t)memory);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   VK_FROM_HANDLE(panvk_device_memory, mem, memory);

   if (mem->bo == NULL) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_OFFER))
         mesa_loge("panvk_d3d12: memory offer rejected: memory is 0x%" PRIx64
                   " has no BO", (uint64_t)memory);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 先改登记、后丢映射：pan_wddm_kmod_bo_mark_offered 在里面立即解除整块 BO
    * 的 CPU 映射，之后 host_mapping 即失效。D3D12 设备可从多个线程调用，dump 时
    * 提交线程持解码器锁遍历全部有内容的记录并读出内容，因此要在解除之前把记录
    * 改为无内容（同一地址与大小，pandecode_inject_mmap 持同一把锁按地址更新原
    * 记录，返回后转储不再用旧指针）。mark 失败只出现在参数不合法、kmod 尚未丢
    * 映射时，记录留作无内容无害，收回时再映射、补回内容。 */
   if (device->debug.decode_ctx != NULL && mem->debug.host_mapping != NULL) {
      mem->debug.host_mapping = NULL;
      pandecode_inject_mmap(device->debug.decode_ctx, mem->addr.dev, NULL,
                            (unsigned)pan_kmod_bo_size(mem->bo), NULL);
   }

   mark = pan_wddm_kmod_bo_mark_offered(device->kmod.dev, mem->bo);
   if (mark == PAN_WDDM_KMOD_OFFER_MARK_FAILED) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_OFFER))
         mesa_loge("panvk_d3d12: memory offer rejected: memory is 0x%" PRIx64
                   " bo=%p: the kmod BO state update failed",
                   (uint64_t)memory, (void *)mem->bo);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (out_newly_offered != NULL)
      *out_newly_offered = mark == PAN_WDDM_KMOD_OFFER_MARK_NEW;
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_memory_reclaim(struct panvk_device *device,
                                    VkDeviceMemory memory)
{
   if (device == NULL || memory == VK_NULL_HANDLE) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_RECLAIM_PARAMS))
         mesa_loge("panvk_d3d12: memory reclaim rejected: device is %s, memory "
                   "is 0x%" PRIx64,
                   device == NULL ? "NULL" : "valid", (uint64_t)memory);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   VK_FROM_HANDLE(panvk_device_memory, mem, memory);

   if (mem->bo == NULL) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_RECLAIM))
         mesa_loge("panvk_d3d12: memory reclaim rejected: memory is 0x%" PRIx64
                   " has no BO", (uint64_t)memory);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   if (!pan_wddm_kmod_bo_mark_reclaimed(device->kmod.dev, mem->bo)) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_RECLAIM))
         mesa_loge("panvk_d3d12: memory reclaim rejected: memory is 0x%" PRIx64
                   " bo=%p: the kmod BO state update failed",
                   (uint64_t)memory, (void *)mem->bo);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 让出时改成了无内容的登记，这里补回内容。没让出过（host_mapping 仍在）或
    * 本来就没登记（4 GiB 及以上）的不动。 */
   if (device->debug.decode_ctx != NULL && mem->debug.host_mapping == NULL &&
       pan_kmod_bo_size(mem->bo) <= UINT_MAX) {
      panvk_d3d12_memory_decode_map(mem);
      if (mem->debug.host_mapping != NULL)
         pandecode_inject_mmap(device->debug.decode_ctx, mem->addr.dev,
                               mem->debug.host_mapping,
                               (unsigned)pan_kmod_bo_size(mem->bo), NULL);
   }

   return VK_SUCCESS;
}

void
panvk_d3d12_internal_memory_set_log_owner(struct panvk_device *device,
                                          VkDeviceMemory memory,
                                          uint64_t owner)
{
   if (device == NULL || memory == VK_NULL_HANDLE) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_OWNER_PARAMS))
         mesa_loge("panvk_d3d12: setting the allocation log owner rejected: "
                   "device is %s, memory is 0x%" PRIx64 ", owner 0x%" PRIx64,
                   device == NULL ? "NULL" : "valid", (uint64_t)memory, owner);
      return;
   }

   VK_FROM_HANDLE(panvk_device_memory, mem, memory);

   if (mem->bo == NULL) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_OWNER))
         mesa_loge("panvk_d3d12: setting the allocation log owner rejected: "
                   "memory is 0x%" PRIx64 " owner 0x%" PRIx64
                   ": the memory object has no BO",
                   (uint64_t)memory, owner);
      return;
   }

   /* 属主的取值与"有变化才出事件"的规则在 kmod 一侧：非 0 时 Semantic 恒 0，
    * 0 时按 BO 的标签；这里只交值。renamed 一律为假：D3D12 没有换 BO 的路径。 */
   pan_wddm_kmod_bo_set_owner(device->kmod.dev, mem->bo, owner, false);
}

VkResult
panvk_d3d12_internal_buffer_create(struct panvk_device *device,
                                   VkDeviceMemory memory, uint64_t offset,
                                   uint64_t size, VkBuffer *out_buffer,
                                   uint64_t *out_address)
{
   VkResult result;

   if (device == NULL || memory == VK_NULL_HANDLE || out_buffer == NULL ||
       out_address == NULL || size == 0) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_BUFFER_PARAMS))
         mesa_loge("panvk_d3d12: buffer create rejected: device is %s, memory "
                   "is 0x%" PRIx64 ", out_buffer is %s, out_address is %s, "
                   "size %" PRIu64 ", offset %" PRIu64
                   ", the call needs a valid device, a memory object, both "
                   "output pointers and a non-zero size",
                   device == NULL ? "NULL" : "valid", (uint64_t)memory,
                   out_buffer == NULL ? "NULL" : "valid",
                   out_address == NULL ? "NULL" : "valid", size, offset);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 上限与 panvk_CreateBuffer 的判定同值。先在这里写原因：panvk_CreateBuffer
    * 只回 VkResult，调用方看不出是哪一段超限。 */
   if (size > PANVK_MAX_BUFFER_SIZE) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_BUFFER_SIZE))
         mesa_loge("panvk_d3d12: buffer create rejected: memory is 0x%" PRIx64
                   ", size %" PRIu64 ", offset %" PRIu64
                   ": size exceeds PANVK_MAX_BUFFER_SIZE (%u)",
                   (uint64_t)memory, size, offset, PANVK_MAX_BUFFER_SIZE);
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }

   VK_FROM_HANDLE(panvk_device_memory, mem, memory);

   if (offset > mem->vk.size || size > mem->vk.size - offset) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_BUFFER_RANGE))
         mesa_loge("panvk_d3d12: buffer create rejected: memory is 0x%" PRIx64
                   ", size %" PRIu64 ", offset %" PRIu64
                   ", the memory object is %" PRIu64
                   " bytes: the offset plus the size exceeds the memory object",
                   (uint64_t)memory, size, offset, mem->vk.size);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   const VkBufferCreateInfo buffer_info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = size,
      .usage = panvk_d3d12_buffer_usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };

   VkBuffer vk_buffer = VK_NULL_HANDLE;
   result =
      panvk_CreateBuffer(panvk_device_to_handle(device), &buffer_info, NULL,
                         &vk_buffer);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_BUFFER_CREATE))
         mesa_loge("panvk_d3d12: buffer create rejected: memory is 0x%" PRIx64
                   ", size %" PRIu64 ", offset %" PRIu64
                   ": panvk_CreateBuffer failed (VkResult %d)",
                   (uint64_t)memory, size, offset, result);
      return result;
   }

   const VkBindBufferMemoryInfo bind_info = {
      .sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO,
      .buffer = vk_buffer,
      .memory = memory,
      .memoryOffset = offset,
   };

   result = panvk_BindBufferMemory2(panvk_device_to_handle(device), 1,
                                    &bind_info);
   if (result != VK_SUCCESS) {
      if (panvk_d3d12_memory_log_once(PANVK_D3D12_MEMORY_LOG_BUFFER_BIND))
         mesa_loge("panvk_d3d12: buffer create rejected: memory is 0x%" PRIx64
                   ", size %" PRIu64 ", offset %" PRIu64
                   ": panvk_BindBufferMemory2 failed (VkResult %d)",
                   (uint64_t)memory, size, offset, result);
      panvk_DestroyBuffer(panvk_device_to_handle(device), vk_buffer, NULL);
      return result;
   }

   /* 缓冲的 GPU 地址由绑定时算出，等于内存对象的地址加偏移。 */
   VK_FROM_HANDLE(panvk_buffer, buffer, vk_buffer);

   *out_buffer = vk_buffer;
   *out_address = buffer->vk.device_address;
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_buffer_destroy(struct panvk_device *device,
                                    VkBuffer buffer)
{
   if (device == NULL || buffer == VK_NULL_HANDLE)
      return;

   panvk_DestroyBuffer(panvk_device_to_handle(device), buffer, NULL);
}

#endif /* PAN_WDDM */
