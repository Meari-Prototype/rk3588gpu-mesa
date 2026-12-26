/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 堆对象的对外接口（模块文档 rk3588gpu-win/docs/d3d12/memory/heaps/）。
 *
 * 一个 D3D12 堆对应一块运行时分配和一块 PanVK 内存对象。本文件声明建立、销毁
 * 与映射三类动作：pfnCalcPrivateHeapAndResourceSizes 的堆部分由
 * d3d12_heap_private_size 回答，pfnCreateHeapAndResource 的只建堆分支由
 * d3d12_heap_create 完成，pfnDestroyHeapAndResource 的堆分支由
 * d3d12_heap_destroy 完成，pfnMapHeap 与 pfnUnmapHeap 由 d3d12_heap_map 与
 * d3d12_heap_unmap 完成。资源描述非空的一支由资源模块
 * （d3d12_resource.c）的提交与放置两个入口完成。
 *
 * 两步建堆：带 D3D12DDI_HEAP_FLAG_PRIMARY 的堆是交换链缓冲的堆，分配要带资源
 * 一级的表面描述、分配私有标志与不小于计划的分配大小，这些来自可显示计划
 * （d3d12_present_rules.h），而计划要等同一次调用交下的资源描述。
 * d3d12_heap_create 因此只校验描述并记下它，分配由资源入口算好计划之后经
 * d3d12_heap_create_displayable 建出；分配没建出期间 d3d12_heap_is_created 回
 * 假、d3d12_heap_allocation_pending 回真。其余堆一步建完，两级私有数据、标志与
 * 大小与加入可显示资源之前逐字节相同。
 *
 * 堆对象就地构造在运行时给的私有内存（D3D12DDI_HHEAP 的 pDrvPrivate）里：本模块
 * 自己不另行分配对象，私有内存之外只有运行时分配、PanVK 内存对象与它持有的 BO。
 * 对象对外不透明：字段在 d3d12_heap.c，查询函数只读，供映射、地址与销毁等后续
 * 入口使用。
 *
 * 分配与所有权：建堆先在核心层 pfnAllocateCb 建一个分配（hResource 是运行时堆
 * 资源句柄，分配私有数据是 RKG_ALLOC_PRIV2），再交给后端导入为 PanVK 内存对象。
 * 导入成功之后 BO 以 owned 方式归 kmod，最后一次放 BO 时 kmod 按运行时堆资源
 * 句柄拆分配；导入在 BO 接管之前失败时，由本模块调核心层 pfnDeallocateCb 收尾。
 * 后端用 out_allocation_owned 回答属于哪一种（模块文档 memory-interop/）。
 * 导入时另交驻留归属：有运行时堆句柄的堆由运行时驻留，kmod 第一次映射时不驻留；
 * 驱动自己建的堆由 kmod 驻留（模块文档 residency/ 的"驻留归属"）。
 *
 * 放缓冲的堆：运行时经 pfnCreateHeapAndResource 建的、Flags 含
 * D3D12DDI_HEAP_FLAG_BUFFERS 的堆（d3d12_heap_create_runtime）在整块内存上建一个
 * VkBuffer，并把堆的地址区间登记进设备的地址查找表（d3d12_va_map.h）。堆里的
 * 缓冲资源都引用这一个 VkBuffer 加自己在堆里的偏移（d3d12_heap_backend_buffer）。
 * 驱动自己建的内部堆经 d3d12_heap_create，不建这个 VkBuffer。
 * 不放缓冲的堆在驱动第一次要按字节写它的内存时，按需建一个不登记地址的整块
 * VkBuffer，供增强屏障等内部写路径使用。
 *
 * 堆上的资源：缓冲与纹理不持有分配，只绑在堆的内存对象上。堆对象带一条链，
 * 建在它上面的资源都挂在链上（挂与摘由资源模块在自己的锁里做）；堆被拆时链上
 * 还有资源，就先把它们拆掉，再放内存对象（d3d12_heap_destroy）。
 *
 * 块映射的反向记录：保留资源的块经 UpdateTileMappings、CopyTileMappings 映到堆的
 * 64 KiB 偏移上，堆对象记"被多少块映射"（mapped_tiles）与"映射到我的保留资源"
 * 一张小表（每个资源一项：资源与它映到本堆的块数），不记逐块的表。两者由块映射
 * 模块（d3d12_tile_map.c）在映射表改写的同一段里加减，堆被拆时据此找到仍指向它
 * 的块（d3d12_tile_map_heap_destroy）。锁次序：设备的 reserved_lock → 堆的
 * tile_lock，tile_lock 内不取别的锁。
 *
 * 文档：D12-MEM-HEAP
 */

#ifndef D3D12_HEAP_H
#define D3D12_HEAP_H

#include "d3d12_adapter.h"

#include "util/list.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 堆对象：字段在 d3d12_heap.c，本文件只声明它的标记名。 */
struct d3d12_device;
struct d3d12_heap;
/* 共享描述：一次建堆算出的计划（d3d12_shared.h）与堆对象记下的那份值。本文件
 * 只用到指向它们的指针。 */
struct d3d12_shared_plan;
struct d3d12_heap_shared;

/* 分配附加项：可显示资源的建堆要带的一项（分配私有标志、资源级私有数据、
 * 分配的 PRIMARY 位、显示源号与分配大小下限），取值由可显示计划算出。结构
 * 定义在 d3d12_heap_rules.h，本文件只用到指向它的指针。 */
struct d3d12_heap_alloc_extras;

/* 堆对象的私有内存字节数。pfnCalcPrivateHeapAndResourceSizes 的堆部分返回它：
 * 堆对象的大小只取决于本模块的结构，与堆描述无关，因此同一个值对所有堆都适用。
 * 运行时按这个值分配私有内存，d3d12_heap_create 在其中就地构造。 */
SIZE_T
d3d12_heap_private_size(void);

/* pfnCreateHeapAndResource 的只建堆分支。hHeap.pDrvPrivate 是运行时给的私有
 * 内存，hRTHeap.handle 是运行时堆资源句柄（驱动自己建的堆取空）。desc 先按
 * 纯函数头的规则逐字段校验；通过后建一个核心层分配并导入为内存对象。
 *
 * 成功时把堆对象就地构造在私有内存里、三类对象里的分配计数加一，并写一行
 * （取整后的大小、内存池、CPU 页属性、标志、hAllocation 与 GPU 地址）。
 * 任一步失败时写一行对象、字段与取值并返回失败：校验失败返回 E_INVALIDARG；
 * 核心层分配失败回它自己的 HRESULT，没有分配可收；导入失败且 BO 未被 kmod
 * 接管时调核心层 pfnDeallocateCb 收尾，随后回导入的 HRESULT。 */
HRESULT
d3d12_heap_create(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                  D3D12DDI_HRTRESOURCE hRTHeap,
                  const D3D12DDIARG_CREATEHEAP_0001 *desc);

/* pfnCreateHeapAndResource 建的堆（只建堆，或与资源一起建）。先按
 * d3d12_heap_create 建堆；Flags 含 D3D12DDI_HEAP_FLAG_BUFFERS 且分配已建出（不是
 * 等资源入口的 PRIMARY 堆）时，再在整块内存上建一个 VkBuffer、把
 * [堆地址, 堆地址 + 分配大小) 登记进设备的地址查找表，写一行。
 *
 * extras 是这一块堆与它的提交资源要带的分配附加项（d3d12_shared.h 的共享计划里
 * 那一份，或可显示计划那一份）。为空时两级私有数据、私有标志、分配大小与不共享
 * 的堆逐字节相同。共享计划的附加项只填资源级私有数据，不改变分配级私有数据与
 * 分配大小。
 *
 * 分配大小超过单个 VkBuffer 的上限（D3D12_HEAP_MAX_BUFFER_SIZE）时写出堆、
 * ByteSize、分配大小、Flags 与上限，返回 E_OUTOFMEMORY；后端建缓冲失败回它的
 * HRESULT，后端没有建缓冲入口返回 E_FAIL。这几种失败都先拆掉刚建的堆。登记失败
 * （条目内存不足）只写一行，堆仍然建成。其余失败同 d3d12_heap_create。 */
HRESULT
d3d12_heap_create_runtime(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                          D3D12DDI_HRTRESOURCE hRTHeap,
                          const D3D12DDIARG_CREATEHEAP_0001 *desc,
                          const struct d3d12_heap_alloc_extras *extras);

/* 与上一项相同，另把堆建在 create_at（非 0）这个 GPU 地址上：重建（抓帧回放）时
 * 运行时经资源描述的 CreateAtVirtualAddress 交下抓帧进程里的地址。次序：堆描述
 * 校验 → d3d12_heap_create_at_check（对齐、在地址堆里）→ 核心层分配 →
 * 后端按给定地址导入（memory_import_at）。两条判定都在建分配之前，拒绝时不调
 * pfnAllocateCb；后端的导入在分配建出之后，失败时按导入失败的收尾拆掉分配。
 * create_at 为 0 时与上一项逐字节相同（本函数转调上一项）。
 *
 * create_at 作为单独参数而不是加进 struct d3d12_heap_alloc_extras：附加项结构在
 * d3d12_heap_rules.h，是纯函数头，堆的地址不是分配附加项（不改分配私有数据、
 * 分配大小与 PRIMARY 位）；另给上一项加参数会涉及 d3d12_present_staging.c、d3d12_video_res.c
 * 两个不指定地址的调用方。 */
HRESULT
d3d12_heap_create_runtime_at(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                             D3D12DDI_HRTRESOURCE hRTHeap,
                             const D3D12DDIARG_CREATEHEAP_0001 *desc,
                             const struct d3d12_heap_alloc_extras *extras,
                             uint64_t create_at);

/* 建 PRIMARY 堆的分配（第二步）。堆描述带 D3D12DDI_HEAP_FLAG_PRIMARY 时
 * d3d12_heap_create 只校验并记下描述，分配留给同一次 pfnCreateHeapAndResource
 * 的资源入口：可显示计划由资源描述算，算好之后调用本入口。
 *
 * extras 是可显示资源的分配附加项（资源级私有数据、私有标志、分配的 PRIMARY
 * 位、显示源号与分配大小下限）。建出的分配与导入的次序、失败收尾与
 * d3d12_heap_create 的一步建法相同，建成行也相同；分配大小取 64 KiB 取整后的
 * ByteSize 与 extras->min_size 的大者，按 4 KiB 向上取整。
 *
 * 堆不是 PRIMARY 堆、没有待建的分配、extras 为空、设备或私有内存为空时写原因
 * 返回 E_INVALIDARG；核心层分配失败返回它的 HRESULT，导入失败按一步建法的收尾。 */
HRESULT
d3d12_heap_create_displayable(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                              const struct d3d12_heap_alloc_extras *extras);

/* pfnOpenHeapAndResource 的建堆：内存对象来自一块借来的分配（别的进程或另一种
 * API 建的，运行时已经在本进程打开）。desc 是描述块还原出的堆描述，h_allocation
 * 是本进程的分配句柄，h_km_resource 是运行时交下的内核资源句柄（只用于日志，不
 * 记进堆对象），alloc_size 是 RKG_ALLOC_PRIV2.Size（分配的真实字节数），
 * alloc_priv_flags 是同一份分配私有数据的 Base.Flags。
 *
 * 后端经 memory_open 把它包成内存对象（kmod 侧 owned=false，只 Unlock2，不按资源
 * 句柄接管分配），no_mmap 为真时不给它建 CPU 映射。Flags 含 BUFFERS 时照建堆入口
 * 在整块内存上建 VkBuffer 并登记地址查找表。堆对象记"打开的堆"，不计入
 * d3d12_device 的分配计数；运行时堆资源句柄这里先不记，由打开入口在整个打开成功
 * 之后经 d3d12_heap_adopt_open 记下。
 *
 * 失败时堆对象清成零值（运行时的解除调用不动作），已打开的内存对象先放掉。任何
 * 拒绝都写原因并返回 E_OUTOFMEMORY：打开入口按 DDI 只能报内存不足或设备移除，别的
 * 错误码运行时按驱动的严重错误处理并移除设备（windows-driver-docs 的
 * display/handling-errors.md "AllowOutOfMemory" 一类与 D3D10 OpenResource 的
 * 说明）。 */
HRESULT
d3d12_heap_open(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                const D3D12DDIARG_CREATEHEAP_0001 *desc,
                D3DKMT_HANDLE h_allocation, D3DKMT_HANDLE h_km_resource,
                uint64_t alloc_size, unsigned alloc_priv_flags, bool no_mmap);

/* 打开成功之后把这次打开交给堆对象：h_rt_heap 是运行时为本进程这次打开给的堆资源
 * 句柄（pfnOpenHeapAndResource 的 hRTHeap）。堆销毁时放掉内存对象，再按它调核心层
 * pfnDeallocateCb 关掉本进程的这次打开；创建方的分配不受影响。只在整个打开（堆与
 * 资源）成功之后调：失败路径上堆已拆成零值，这次打开仍归运行时。heap 为空或不是
 * 打开的堆时不动作；h_rt_heap 为空时写一行原因，不记。 */
void
d3d12_heap_adopt_open(struct d3d12_heap *heap, HANDLE h_rt_heap);

/* 这一块堆是不是 pfnOpenHeapAndResource 打开的（借来的分配）。真时分配归创建方，
 * 销毁时放掉内存对象并关本进程的这次打开（见 d3d12_heap_adopt_open）；映射与驻留
 * 仍按记下的 CPUPageProperty 与分配句柄走现有路径。heap 为空时返回 false。 */
bool
d3d12_heap_is_opened(const struct d3d12_heap *heap);

/* 驱动内嵌的一块 GPU 内存（描述符堆的 GPU 一侧、根签名的静态采样器集合）：
 * 堆对象就地构造在调用方私有内存里的 hHeap.pDrvPrivate（d3d12_heap_private_size
 * 个字节，按 16 字节对齐），描述固定为 L0 内存池、写合并、只放缓冲、节点 1、
 * 对齐 0，大小是 bytes（按 64 KiB 取整）。建成后映射一次并把映射到的整块内存
 * 写成 0，*out_map 交出映射指针，映射保持到 d3d12_heap_destroy_embedded。
 *
 * 失败时按相反次序收尾并返回，*out_map 写空：建堆失败回 d3d12_heap_create 的
 * HRESULT（它已自己收尾）；映射失败回 d3d12_heap_map 的 HRESULT，先销毁堆；
 * 映射指针为空或映射大小超过 SIZE_T 时返回 E_OUTOFMEMORY，先解除映射并销毁堆。
 * 每种失败写一行原因：entry 是调用方的 DDI 入口名（行首与计数键），
 * owner_kind 与 owner 是持有这块内存的对象（例如 "descriptor heap" 与它的地
 * 址）。调用方需要别的返回码时自行折算。
 *
 * runtime_residency 是这块内存的驻留归属：着色器可见描述符堆的内嵌堆随描述符堆
 * 由运行时驻留（运行时建描述符堆后调 pfnMakeResident，驻留入口把描述符堆换成
 * 这块分配），传真；根签名、视频编码堆等驱动内部的内存由 kmod 在第一次映射时
 * 驻留，传假。 */
HRESULT
d3d12_heap_create_embedded(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                           UINT64 bytes, const char *entry,
                           const char *owner_kind, const void *owner,
                           bool runtime_residency, void **out_map);

/* 与上一项相同，另带分配附加项（d3d12_heap_rules.h 的
 * struct d3d12_heap_alloc_extras）：历史缓冲的内嵌堆按 extras->priv_flags 带
 * RKG_ALLOC_PRIV_F_HISTORY_BUFFER，其余调用方传 NULL，传 NULL 时与上一项逐字节
 * 相同。附加项叠进 RKG_ALLOC_PRIV2 的私有标志与分配大小，资源一级的私有数据为空
 * （核对内核建分配的规则与 d3d12_heap_create_with_extras 相同）。 */
HRESULT
d3d12_heap_create_embedded_with_extras(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap, UINT64 bytes,
   const struct d3d12_heap_alloc_extras *extras, const char *entry,
   const char *owner_kind, const void *owner, bool runtime_residency,
   void **out_map);

/* 拆掉 d3d12_heap_create_embedded 建成的内嵌 GPU 内存：解除映射，再销毁堆。
 * 只对建成过的内嵌内存调用，每块只调一次。 */
void
d3d12_heap_destroy_embedded(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap);

/* pfnDestroyHeapAndResource 的堆分支。链上还有资源时先由资源模块把它们拆掉并
 * 置成零值（d3d12_resource_destroy_all_in_heap；运行时之后再拆这些资源时不
 * 动作）；保留资源的块仍映到本堆时，先经 d3d12_tile_map_heap_destroy 让映射表与
 * 页表都不再指向本堆（借不到队列时那些块改为在下一个队列入口重绑，内存仍在本
 * 入口放掉，理由见该函数）；放缓冲的堆随后注销地址查找表的条目、销毁
 * VkBuffer；然后释放内存对象：BO 归 kmod 时由它按运行时
 * 堆资源句柄拆分配，没归 kmod 时由本模块调核心层 pfnDeallocateCb；随后三类对象
 * 里的分配计数减一，写一行关键行。hHeap 为空或堆对象没有建出时不改变计数；
 * PRIMARY 堆的分配还没建出时只写一行原因（同一次调用里没有资源描述，堆不建的
 * 分配也就没有可拆的东西）。 */
void
d3d12_heap_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap);

/* rk3588gpu-win（UMC-KMOD.T564）：给下一次 d3d12_heap_destroy 标上关键级日志的
 * 释放原因（取值是 pan_wddm_keylog.h 的 enum pan_wddm_keylog_heap_destroy_reason：
 * 0 自动按 app/device-teardown 判，2 create-rollback，3 address-mismatch）。建堆
 * 失败回滚的调用点用它；正常拆堆不用调。hHeap 为空或尚未建成时什么都不做。 */
void
d3d12_heap_set_destroy_reason(D3D12DDI_HHEAP hHeap, unsigned reason);

/* pfnMapHeap。映射整个堆并交回 CPU 指针。同一个堆可以重复映射：第二次起不再
 * 调后端，只把计数加一并交回第一次的指针；运行时可能从多个线程映射同一个堆，
 * 计数与指针在堆对象的锁里一起改。
 *
 * CPUPageProperty 为 NOT_AVAILABLE 的堆不对 CPU 映射，写原因并返回 E_INVALIDARG；
 * WRITE_BACK 的堆照写合并映射（本驱动只有写合并映射），第一次映射时写一行说明。
 * 堆没有建出、设备或私有内存为空、输出指针为空时写原因并返回 E_INVALIDARG；后端
 * 映射失败时返回它的 HRESULT，后端没有映射入口时返回 E_FAIL。 */
HRESULT APIENTRY
d3d12_heap_map(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
               void **ppData);

/* pfnUnmapHeap。把映射计数减一；计数归 0 时才调后端解除映射并清掉指针。堆没有
 * 建出、设备或私有内存为空、计数已经是 0 时只写一行原因，不动作。 */
void APIENTRY
d3d12_heap_unmap(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap);

/* 堆对象是否已经建出（成功返回过 S_OK）。空指针返回 false。 */
bool
d3d12_heap_is_created(const struct d3d12_heap *heap);

/* 记下一次建堆算出的共享描述（d3d12_shared.h）。建堆入口在分配建出之后调一次；
 * plan 为假或为空时堆对象里的共享值保持零值。内嵌堆、放置资源与可显示资源的堆
 * 不调用本入口。 */
void
d3d12_heap_set_shared(struct d3d12_heap *heap,
                      const struct d3d12_shared_plan *plan);

/* 这一块堆与它的提交资源记下的共享值；没有（内嵌堆、放置资源、可显示资源的堆）
 * 时返回 NULL。建纹理按它挑修饰符，建成后按它核对。 */
const struct d3d12_heap_shared *
d3d12_heap_shared(const struct d3d12_heap *heap);

/* 建堆时收下的描述副本；heap 为空或没有建出时返回 NULL。分配还没建的 PRIMARY
 * 堆也回答（资源入口按它算可显示计划）。 */
const D3D12DDIARG_CREATEHEAP_0001 *
d3d12_heap_desc(const struct d3d12_heap *heap);

/* 建分配时实际交给内核的 RKG_ALLOC_PRIV2.Base.Flags：按 CPU 页属性写的
 * NO_CPU_VISIBLE 与分配附加项的私有标志叠加之后的值，与内核日志的 priv flags
 * 同一个数。分配没有建出或 heap 为空时返回 0。 */
unsigned
d3d12_heap_alloc_priv_flags(const struct d3d12_heap *heap);

/* 分配还没建：PRIMARY 堆在建堆入口只记下了描述，分配要等资源入口按可显示计划
 * 建出。heap 为空时返回 false。 */
bool
d3d12_heap_allocation_pending(const struct d3d12_heap *heap);

/* 分配大小（ByteSize 按 64 KiB 取整）、核心层分配句柄与 GPU 地址。heap 为空或
 * 没有建出时分别返回 0。 */
UINT64
d3d12_heap_byte_size(const struct d3d12_heap *heap);

D3DKMT_HANDLE
d3d12_heap_allocation(const struct d3d12_heap *heap);

/* 堆的内存对象（不透明句柄），建缓冲时交给后端。heap 为空或没有建出时返回
 * NULL。 */
void *
d3d12_heap_memory(const struct d3d12_heap *heap);

UINT64
d3d12_heap_address(const struct d3d12_heap *heap);

/* 放缓冲的堆在整块内存上建的 VkBuffer（不透明句柄），堆里的缓冲资源引用它加
 * 自己在堆里的偏移。内部堆、不放缓冲的堆、PRIMARY 堆、heap 为空或没有建出时
 * 返回 NULL。生存期跟随堆。 */
void *
d3d12_heap_backend_buffer(const struct d3d12_heap *heap);

/* 供驱动按字节区间写堆内存的整块 VkBuffer，例如增强屏障把 AFBC 头部写零。
 * 放缓冲的堆返回建堆时建好的 heap->buffer；其余已建出分配的堆在第一次调用时
 * 建一个偏移 0、大小为分配大小的 VkBuffer，之后返回同一个，随堆销毁。几个线程
 * 可以同时调用，检查与建立由堆内的一把锁串行化，建立失败不缓存。
 *
 * 按需建的对象不登记地址查找表：应用不按 GPU 地址访问它，放置缓冲仍要堆含
 * BUFFERS 并经 d3d12_heap_backend_buffer 取得建堆时的对象。dev 或 heap 为空、
 * 分配没有建出、大小超过 VkBuffer 上限、后端缺席或建立失败时写原因并返回 NULL。 */
void *
d3d12_heap_whole_buffer(struct d3d12_device *dev, struct d3d12_heap *heap);

/* 堆的分配映射到的 32 位视频地址（后端表视频子表的 map32 一项）：第一次被要时
 * 映射一次并记进堆对象，此后重复要交回同一个地址；拆堆时在释放内存对象之前解
 * 映射（d3d12_heap_destroy）。视频单元只认 4 GiB 以下的地址，堆里的资源取本地址
 * 加自己在堆里的偏移（d3d12_video_res_va32）。
 *
 * 几个线程可以同时要同一个堆的地址，检查与映射在堆内的一把锁里串行化；映射
 * 失败不缓存（下一次调用重试），第一次失败写一行原因（堆、分配句柄、字节数与
 * 返回码），此后同一原因只计数。映射的大小是堆的分配大小（ByteSize 取整后的
 * 值）：内核按整块分配映射，堆里的资源都落在这块里。
 *
 * dev 或 heap 为空、输出指针为空、堆没有建出（PRIMARY 堆的分配还没建）时写
 * 原因并返回 E_INVALIDARG；后端表没有视频子表或子表没有 map32 时返回 E_FAIL；映射
 * 失败返回后端交回的 HRESULT。成功返回 S_OK 并把地址写 *out_va。 */
HRESULT
d3d12_heap_video_va32(struct d3d12_device *dev, struct d3d12_heap *heap,
                      uint64_t *out_va);

/* 建在这个堆上的资源的链头（struct d3d12_resource 的 heap_link 成员挂在上面）。
 * 链只由资源模块读写，并且只在它的锁里；heap 为空或没有建出时返回 NULL。 */
struct list_head *
d3d12_heap_resource_list(struct d3d12_heap *heap);

/* 分配是否已经交给 kmod 的 owned 导入。真时销毁由 kmod 按运行时堆资源句柄拆
 * 分配；假时由本模块调核心层 pfnDeallocateCb。 */
bool
d3d12_heap_allocation_owned(const struct d3d12_heap *heap);

/* 当前的映射计数。运行时可能从多个线程映射同一个堆，读取时取锁；堆为空时返回 0。
 * 让出之前用它判定：还有映射的堆不让出（kmod 让出时丢掉整块 BO 的 CPU 映射，
 * 应用手里的指针会失效）。 */
UINT32
d3d12_heap_map_count(const struct d3d12_heap *heap);

/* 取映射锁并交出当前交给运行时的 CPU 指针：映射计数不为 0 时回 pfnMapHeap 交
 * 出的指针，否则返回 NULL；堆为空时不取锁、返回 NULL。堆不为空时无论回什么，调用
 * 方读完都要调 d3d12_heap_unlock_mapping。持锁期间别的线程不能映射或解除映射
 * 这个堆，指针一直有效。只供诊断读取，不改映射计数；持锁期间不得再调本模块
 * 的映射入口（锁不可重入）。 */
void *
d3d12_heap_lock_mapping(const struct d3d12_heap *heap);

/* 放开 d3d12_heap_lock_mapping 取的锁。堆为空时不动作。 */
void
d3d12_heap_unlock_mapping(const struct d3d12_heap *heap);

/* ---- 块映射的反向记录 ------------------------------------------------------ */

struct d3d12_resource;

/* "映射到本堆的保留资源"表的一项：resource 有 tiles 块映到本堆。项由块映射模块
 * 预先分配（d3d12_heap_tile_ref_alloc），交给 d3d12_heap_tiles_add 挂上；计数减到
 * 0 时由 d3d12_heap_tiles_remove 摘下并释放。 */
struct d3d12_heap_tile_ref {
   struct d3d12_heap_tile_ref *next;
   struct d3d12_resource *resource;
   uint32_t tiles;
};

/* 分配一项（字段为 0）；内存不足返回 NULL。释放用 free。 */
struct d3d12_heap_tile_ref *
d3d12_heap_tile_ref_alloc(void);

/* resource 的 tiles 块改映到本堆：计数加 tiles，表里已有 resource 的项时加到它上，
 * 否则从 *spare 链取一项挂上（调用方按"这一批涉及的不同堆数"预先备够，所以不会
 * 取空；万一取空时回假、不改计数并写原因）。调用方持设备的 reserved_lock 独占，
 * 本函数再取堆的 tile_lock。heap 为空或 tiles 为 0 时回真、不动作。 */
bool
d3d12_heap_tiles_add(struct d3d12_heap *heap, struct d3d12_resource *resource,
                     uint32_t tiles, struct d3d12_heap_tile_ref **spare);

/* resource 的 tiles 块不再映到本堆：计数与 resource 的项各减 tiles，项减到 0 时
 * 摘下并释放。表里没有 resource 时不减；块数不够减时按实际减；两种各写一行原因
 * （说明前后记账不一致，两种原因分开去重）。锁的要求同 d3d12_heap_tiles_add。 */
void
d3d12_heap_tiles_remove(struct d3d12_heap *heap,
                        struct d3d12_resource *resource, uint32_t tiles);

/* 当前被映射的块数（原子读，不取锁）。heap 为空时返回 0。 */
uint64_t
d3d12_heap_mapped_tiles(const struct d3d12_heap *heap);

/* 拆堆时调用：整张表从堆上摘下交给调用方（调用方逐项 free），计数清 0，
 * *out_tiles 写摘下之前的计数。锁的要求同 d3d12_heap_tiles_add。 */
struct d3d12_heap_tile_ref *
d3d12_heap_tile_refs_take(struct d3d12_heap *heap, uint64_t *out_tiles);

/* 堆背后的 BO 是否已让出给 VidMm。成功让出之后置上，收回成功之后清掉；置上期间
 * pfnMapHeap 返回 E_INVALIDARG。 */
bool
d3d12_heap_is_offered(const struct d3d12_heap *heap);

/* 让出与收回成功后更新上面的标记。只改标记，不调后端；空堆不动作。 */
void
d3d12_heap_set_offered(struct d3d12_heap *heap, bool offered);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_HEAP_H */
