/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_d3d12.h 的"内存"一节，原样搬出、次序不变，只经伞头包含：本头不含任何头，
 * 用到的类型、宏与前面各节的声明都由伞头在包含本头之前给出。这一节的调用规则、
 * 只读约定与所有权写在下面这一节的开头；全局规则与分节总表在 panvk_d3d12.h。
 *
 * 文档：D12-PVK-API、D12-MEM-INTOP
 */

#ifndef PANVK_D3D12_H
#error "include panvk_d3d12.h instead of panvk_d3d12_api_memory.h"
#endif

#ifndef PANVK_D3D12_API_MEMORY_H
#define PANVK_D3D12_API_MEMORY_H

/* ==========================================================================
 * 内存（D12-MEM-INTOP，文档 rk3588gpu-win/docs/d3d12/memory/memory-interop/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；本节的入口都在建设备之后、拆逻辑设备之前调用。运行时的堆
 *   分配由 pfnAllocateCb 建好，hAllocation 是它回的 D3DKMT 分配句柄，hResource
 *   是同一次分配的运行时堆资源句柄。打开入口收的是别的进程、另一种 API 建的
 *   分配：它按借来的分配导入，hResource 为空。
 * - size 取堆描述的规则（D12-MEM-HEAP）按 64 KiB 向上取整后的大小；va_alignment
 *   取堆描述的规则算出的 GPU 地址对齐（64 KiB 或 4 MiB）；vk_memory_properties
 *   取堆描述的规则算出的属性位，数值同 VkMemoryPropertyFlagBits：DEVICE_LOCAL
 *   0x1、HOST_VISIBLE 0x2、HOST_COHERENT 0x4。PanVK 取第一个包含这些位的内存类型。
 * - 缓冲建在内存对象的偏移上：offset 加 size 不超过内存对象的大小，对齐由调用方
 *   按缓冲描述的规则（D12-MEM-BUF）保证。缓冲的 GPU 地址等于内存对象的地址加
 *   offset。一个缓冲只绑一次，销毁之前不重绑。
 * - 映射与解除映射成对调用，一次映射整块。重复映射、映射计数与未映射的判定
 *   归 D3D12 前端，本节的入口不在内部记账。
 * - 只读：调用方不读内存对象与缓冲的字段，需要 GPU 地址时取导入入口与建缓冲
 *   入口回的 out_address。
 * - 失败时 PanVK 一侧按相反次序收回已经建好的部分。out_allocation_owned 回答
 *   运行时分配是否已经归 kmod：为真时 kmod 已经按资源句柄接管它，失败的收尾也
 *   由 PanVK 与 kmod 完成，调用方不得再调 pfnDeallocateCb；为假时分配仍在调用方
 *   手里，由调用方的 pfnDeallocateCb 收回。这个标志在入口处先置假，BO 导入成功
 *   之后置真，失败时保持实际状态。
 * ========================================================================== */

/* 由运行时的堆分配建 PanVK 内存对象。
 *
 * 用途：把一块运行时分配包成 D3D12 前端可用的 VkDeviceMemory。
 * 调用条件：逻辑设备已建好；h_allocation 与 size 非 0，va_alignment 是 2 的幂；
 *       out_memory 与 out_address 非空。h_rt_resource 是该分配的运行时堆资源
 *       句柄，owned 导入时传给 kmod。runtime_residency 为真时这块分配的驻留归
 *       D3D12 运行时（运行时建的堆、着色器可见描述符堆的内嵌堆）：BO 带
 *       PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY 导入，kmod 第一次映射时不驻留；为假时
 *       （驱动内部的堆）kmod 在第一次映射时驻留。out_allocation_owned 可以为
 *       NULL，非空时回答分配的管理权在哪里。
 * 返回：成功时 VK_SUCCESS，经 out_memory 交出内存对象、经 out_address 交出 GPU
 *       地址；参数不合法或找不到含有所要属性位的内存类型时
 *       VK_ERROR_INITIALIZATION_FAILED；内存对象建不成时
 *       VK_ERROR_OUT_OF_HOST_MEMORY，地址堆取不到范围、BO 导入失败或映射失败时
 *       VK_ERROR_OUT_OF_DEVICE_MEMORY。失败时 PanVK 一侧按相反次序收回已建好的
 *       部分。
 * 所有权：成功之后内存对象归调用方，用 panvk_d3d12_internal_memory_free 销毁；
 *       BO 归内存对象，最后一次放 BO 时 kmod 按 h_rt_resource 拆分配。
 *       *out_allocation_owned 为真时运行时分配已经归 kmod，失败之后也不得再由
 *       调用方 pfnDeallocateCb 收回；为假时分配仍归调用方。
 */
VkResult
panvk_d3d12_internal_memory_import(
   struct panvk_device *device, uint32_t h_allocation, void *h_rt_resource,
   uint64_t size, uint64_t va_alignment, uint32_t vk_memory_properties,
   bool runtime_residency, VkDeviceMemory *out_memory, uint64_t *out_address,
   bool *out_allocation_owned);

/* 按给定 GPU 地址导入：与上面一条只差地址由调用方给出。
 *
 * 用途：D3D12 运行时按 GPU 地址回放抓帧的堆与缓冲时，资源描述里的
 *       CreateAtVirtualAddress 非 0：对象要建在这个地址上。本入口把那一个地址交给
 *       PanVK 的地址分配器，地址落在建设备时预留的范围里就从预留池取，否则从主地址
 *       堆取（判定与两本账见 panvk_va_replay.h）。
 * 调用条件：与 panvk_d3d12_internal_memory_import 相同，另要求 address 非 0；
 *       size 是对象要占的字节数，地址与大小都要在逻辑设备的地址堆里。
 * 返回：与 panvk_d3d12_internal_memory_import 相同，另有两种失败：address 为 0 时
 *       （参数错误）返回 VK_ERROR_INITIALIZATION_FAILED，并写一行原因；address 非 0
 *       但 address 起 size 字节取不到（该设备的 VM 自行选择 GPU 地址、预留池里已占用、
 *       主地址堆里不空闲、跨过预留范围的边界）时返回
 *       VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS，并写一行原因（给定地址、大小与取不到
 *       的原因，同一原因只写第一次）。前端把后一种折成 E_INVALIDARG，由应用看到的是
 *       "这一个对象建不到给定地址"。
 * 所有权：与 panvk_d3d12_internal_memory_import 相同。 */
VkResult
panvk_d3d12_internal_memory_import_at(
   struct panvk_device *device, uint32_t h_allocation, void *h_rt_resource,
   uint64_t size, uint64_t address, uint64_t va_alignment,
   uint32_t vk_memory_properties, bool runtime_residency,
   VkDeviceMemory *out_memory, uint64_t *out_address,
   bool *out_allocation_owned);

/* 导入时地址从哪里取。 */
enum panvk_d3d12_va_kind {
   /* 驱动自建的堆（内嵌堆、命令池、查询堆、视频与呈现暂存）：只从首窗 as.heap 取，
    * 与着色器、内部对象同窗 */
   PANVK_D3D12_VA_INTERNAL = 0,
   /* 运行时交下的应用堆（CreateHeap、提交资源的隐含堆、放置资源所在的堆、交换链
    * 的可显示堆）：先从数据堆取（按需扩窗），数据堆不可用或用尽时退回首窗 */
   PANVK_D3D12_VA_APP_DATA = 1,
};

/* 导入失败的原因（panvk_d3d12_import_info.fail）。 */
enum panvk_d3d12_import_fail {
   PANVK_D3D12_IMPORT_FAIL_OK = 0,
   /* 参数不合法（句柄、大小为 0，对齐不是 2 的幂，输出为空，给定地址为 0） */
   PANVK_D3D12_IMPORT_FAIL_PARAMS,
   /* 没有含所要属性位的内存类型 */
   PANVK_D3D12_IMPORT_FAIL_MEMORY_TYPE,
   /* 内存对象从主机分配器分不出来 */
   PANVK_D3D12_IMPORT_FAIL_HOST_MEMORY,
   /* 自选地址时两个地址堆都没有够大的空洞 */
   PANVK_D3D12_IMPORT_FAIL_VA_HEAP,
   /* 给定地址取不到（已占用、跨预留范围、不在任何一本账里、VM 自选地址） */
   PANVK_D3D12_IMPORT_FAIL_VA_AT,
   /* kmod 的 BO 导入失败 */
   PANVK_D3D12_IMPORT_FAIL_BO_IMPORT,
   /* BO 导入命中去重、BO 大小与取址长度不等，按 BO 大小重取地址失败 */
   PANVK_D3D12_IMPORT_FAIL_BO_SIZE,
   /* pan_kmod_vm_bind 失败 */
   PANVK_D3D12_IMPORT_FAIL_VM_BIND,
};

/* 地址取自哪本账（panvk_d3d12_import_info.heap）。 */
enum panvk_d3d12_va_heap {
   PANVK_D3D12_VA_HEAP_NONE = 0,
   /* 首窗 as.heap（INTERNAL，或 APP_DATA 退回首窗） */
   PANVK_D3D12_VA_HEAP_FIRST,
   /* 数据堆 as.data_heap */
   PANVK_D3D12_VA_HEAP_DATA,
   /* 预留池（给定地址落在一条预留范围里） */
   PANVK_D3D12_VA_HEAP_POOL,
};

/* 一次导入的结果说明。fail 是 enum panvk_d3d12_import_fail，heap 是
 * enum panvk_d3d12_va_heap：成功时 fail 为 OK、heap 是地址的来源；失败时 heap 是
 * 本该取址的那本账（APP_DATA 自选地址失败时写 DATA，表示数据堆与首窗都试过），
 * bo_size 与 va_size 在 BO_SIZE 失败时是 BO 的大小与取址长度，stats 是失败时刻两个
 * 地址堆的统计（含最大空洞）。成功时 bo_size、va_size 是映射的长度，stats 全 0。 */
struct panvk_d3d12_import_info {
   uint32_t fail;
   uint32_t heap;
   uint64_t bo_size;
   uint64_t va_size;
   struct panvk_d3d12_address_stats stats;
};

/* 导入（自选地址或给定地址），并说明地址从哪里取、失败的原因与水位。
 *
 * 用途：D3D12 前端建堆的导入一律走它：运行时交下的应用堆按 APP_DATA 从数据堆取
 *       地址，驱动自建的堆按 INTERNAL 留在首窗；给定地址（address 非 0）按
 *       panvk_d3d12_internal_memory_import_at 的规则取址，不看 kind。
 * 调用条件：与 panvk_d3d12_internal_memory_import 相同；address 为 0 表示自选。
 *       out_info 可以为 NULL。
 * 返回：与 panvk_d3d12_internal_memory_import 相同；给定地址取不到时返回
 *       VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS（与 _import_at 相同）。out_info 非空
 *       时写结果说明（见 struct panvk_d3d12_import_info）。
 *       BO 导入命中 kmod 的去重（同进程打开自己建的分配）、BO 大小与取址长度不等时，
 *       先把刚取的地址还回原来那本账，再按 BO 大小从同一条路重取（自选按原 kind，
 *       给定地址按原地址），取址、映射、归还三处都按 BO 大小；重取失败按
 *       BO_SIZE 失败，*out_allocation_owned 为真（分配归已有的 BO 管）。
 * 所有权：与 panvk_d3d12_internal_memory_import 相同。原来的导入与按给定地址导入
 *       两个入口是本入口的薄包装（INTERNAL，out_info 为空）。 */
VkResult
panvk_d3d12_internal_memory_import_ex(
   struct panvk_device *device, uint32_t h_allocation, void *h_rt_resource,
   uint64_t size, uint64_t address, uint64_t va_alignment,
   uint32_t vk_memory_properties, bool runtime_residency,
   enum panvk_d3d12_va_kind kind,
   VkDeviceMemory *out_memory, uint64_t *out_address,
   bool *out_allocation_owned, struct panvk_d3d12_import_info *out_info);

/* 拆掉导入入口建的内存对象。
 *
 * 用途：解除映射、退回地址堆的范围、放 BO，最后销毁内存对象。
 * 调用条件：这块内存已经解除映射；device 或 memory 为空时什么也不做。
 * 所有权：销毁之后内存对象不再可用。 */
void
panvk_d3d12_internal_memory_free(struct panvk_device *device,
                                 VkDeviceMemory memory);

/* 映射整块内存。
 *
 * 用途：给 D3D12 前端的 pfnMapHeap 提供 CPU 指针。
 * 调用条件：device 与 memory 有效，out_ptr 非空；这块内存没有映射过。
 * 返回：成功时 VK_SUCCESS 并经 out_ptr 交出整块的 CPU 指针；参数为空时返回
 *       VK_ERROR_INITIALIZATION_FAILED；已经映射或映射调用失败时返回
 *       VK_ERROR_MEMORY_MAP_FAILED。
 * 所有权：不改所有权；指针在解除映射前有效。 */
VkResult
panvk_d3d12_internal_memory_map(struct panvk_device *device,
                                VkDeviceMemory memory, void **out_ptr);

/* 解除映射。
 *
 * 用途：回收映射整块内存时拿到的 CPU 指针。
 * 调用条件：device 与 memory 有效；这块内存已映射。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_memory_unmap(struct panvk_device *device,
                                  VkDeviceMemory memory);

/* 把内存对象背后的 BO 记为已让出。
 *
 * 用途：D3D12 前端直调运行时的 `pfnOfferAllocationsCb` 之后，kmod 这一侧同步 BO 的
 *       状态（丢整块 BO 的 CPU 映射、置已让出位、作废驻留记账）。VidMm 那一侧已经
 *       由核心层处理过，本入口不再经传输调一次内核。
 * 调用条件：逻辑设备与内存对象已建好；这块内存的映射计数为 0（前端在建堆对象
 *       这一侧已经判过）。
 * 返回：成功时 VK_SUCCESS，经 out_newly_offered 回答这次是不是刚刚从"没让出"变成
 *       "已让出"（本来就让出的回假，前端据此在核心层回调失败时回滚）；参数为空或
 *       BO 状态更新失败时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。已让出的 BO 在收回之前不能进提交，也不能再映射。 */
VkResult
panvk_d3d12_internal_memory_offer(struct panvk_device *device,
                                  VkDeviceMemory memory,
                                  bool *out_newly_offered);

/* 把内存对象背后的 BO 记为未让出。
 *
 * 用途：收回已经在运行时的核心层受理之后清 BO 的已让出位；不记 kmod 的 VM 分页
 *       点，D3D12 的收回栅栏属于运行时分页队列。
 * 调用条件：逻辑设备与内存对象已建好。
 * 返回：成功时 VK_SUCCESS（没让出就收回也算成功）；参数为空或 BO 状态更新失败时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。收回之后这块内存可以重新映射、进提交。 */
VkResult
panvk_d3d12_internal_memory_reclaim(struct panvk_device *device,
                                    VkDeviceMemory memory);

/* 把别的进程或另一种 API 建的分配按借来的分配导入。
 *
 * 用途：为 D3D12 的打开方（pfnOpenHeapAndResource）把运行时已经打开的分配包成
 *       PanVK 的内存对象。与导入入口的区别在所有权：分配归运行时或创建方，本进程
 *       只借用它的存储，不拆它。
 * 调用条件：逻辑设备已建好；h_allocation 与 size 非 0，va_alignment 是 2 的幂；
 *       out_memory 与 out_address 非空。no_mmap 为真时不给这块分配建立 CPU 映射
 *       （分配不是 CPU 可访问的，映射没有意义且要一次内核调用）。打开的堆由
 *       运行时驻留，BO 一律带 PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY 导入，kmod 第一次
 *       映射时不驻留。
 * 返回：成功时 VK_SUCCESS，经 out_memory 交出内存对象、经 out_address 交出 GPU
 *       地址；参数不合法或找不到含有所要属性位的内存类型时
 *       VK_ERROR_INITIALIZATION_FAILED；内存对象建不成时
 *       VK_ERROR_OUT_OF_HOST_MEMORY，地址堆取不到范围、BO 导入失败或映射失败时
 *       VK_ERROR_OUT_OF_DEVICE_MEMORY。失败时按相反次序收回已建好的部分。
 * 所有权：成功之后内存对象归调用方，用 panvk_d3d12_internal_memory_free 销毁；
 *       BO 借用（kmod 侧的 owned 为假），最后一次放 BO 只解除内核的锁，不调
 *       pfnDeallocateCb，也不释放分配的 GPU 地址区间——分配的收尾归创建方。
 *       分配始终不归本进程，因此本入口不回答分配管理权。 */
VkResult
panvk_d3d12_internal_memory_open(
   struct panvk_device *device, uint32_t h_allocation, uint64_t size,
   uint64_t va_alignment, uint32_t vk_memory_properties, bool no_mmap,
   VkDeviceMemory *out_memory, uint64_t *out_address);

/* 设内存对象背后 BO 在分配日志里的属主。
 *
 * 用途：D3D12 前端在运行时对象（堆、提交资源、描述符堆、查询堆、打开的资源）建成
 *       与销毁时，把这块分配记成属于那个对象（或清回 0）：分配日志的属主一栏于是
 *       显示资源，不在是 0。
 * 调用条件：逻辑设备与内存对象已建好；owner 为 0（不再属于哪个资源）或运行时
 *       私有内存里那个对象的地址。要在对象销毁之前、放掉内存对象之前调用。
 * 返回：无。参数为空或内存对象没有 BO 时写一行原因后什么都不做；属主没有变化时
 *       kmod 不出事件。
 * 所有权：不改所有权，也不改 Usage、Offset 与 Size。
 */
void
panvk_d3d12_internal_memory_set_log_owner(struct panvk_device *device,
                                          VkDeviceMemory memory,
                                          uint64_t owner);

/* 在内存对象的偏移上建一个缓冲。
 *
 * 用途：为 D3D12 前端的提交缓冲与放置缓冲提供 PanVK 的 VkBuffer。
 * 调用条件：逻辑设备与内存对象已建好；offset 与 size 满足缓冲描述的规则
 *       （D12-MEM-BUF）：size 按 64 KiB 向上取整、非 0，offset 按 64 KiB 对齐，
 *       offset 加 size 不超过内存对象的大小；out_buffer 与 out_address 非空。
 * 返回：成功时 VK_SUCCESS，经 out_buffer 交出缓冲、经 out_address 交出缓冲的
 *       GPU 地址（内存对象的地址加 offset）；参数为空或 offset 加 size 超过内存
 *       对象时 VK_ERROR_INITIALIZATION_FAILED；size 超过 PANVK_MAX_BUFFER_SIZE
 *       （UINT32_MAX）时 VK_ERROR_OUT_OF_DEVICE_MEMORY；建缓冲失败时返回它的
 *       VkResult。绑定失败时 PanVK 一侧先销毁已经建好的缓冲。
 * 所有权：成功之后缓冲归调用方，用 panvk_d3d12_internal_buffer_destroy 销毁；
 *       缓冲引用内存对象的存储，销毁缓冲不改变内存对象。
 */
VkResult
panvk_d3d12_internal_buffer_create(struct panvk_device *device,
                                   VkDeviceMemory memory, uint64_t offset,
                                   uint64_t size, VkBuffer *out_buffer,
                                   uint64_t *out_address);

/* 拆掉建缓冲入口建出来的缓冲。
 *
 * 用途：销毁缓冲对象，不改变它绑定的内存对象。
 * 调用条件：device 或 buffer 为空时什么也不做。
 * 所有权：销毁之后缓冲不再可用。 */
void
panvk_d3d12_internal_buffer_destroy(struct panvk_device *device,
                                    VkBuffer buffer);

#endif /* PANVK_D3D12_API_MEMORY_H */
