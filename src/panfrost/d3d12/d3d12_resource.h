/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲与纹理共用的资源对象接口（模块文档 rk3588gpu-win/docs/d3d12/memory/buffers/ 与
 * rk3588gpu-win/docs/d3d12/textures/texture-resources/）。
 *
 * 一个 D3D12 缓冲是所在堆的 VkBuffer 里从某个偏移起的一段（放缓冲的堆在整块
 * 内存上建一个 VkBuffer，d3d12_heap.h），一个纹理对应一个 PanVK 图像，绑在堆的
 * 内存对象上的一段偏移。两种资源共用 struct d3d12_resource：缓冲的字段
 * 由本模块填，纹理特有的字段收在 d3d12_texture.h 的 struct d3d12_texture_state
 * 里、由纹理模块填。pfnCalcPrivateHeapAndResourceSizes 的资源部分由
 * d3d12_resource_private_size 回答，pfnCreateHeapAndResource 的资源部分由
 * d3d12_resource_create 完成（与堆一起建和放置在已有的堆上是同一个入口），它
 * 按资源类型分派：缓冲在本文件建立，纹理交给 d3d12_texture_create_at；
 * pfnDestroyHeapAndResource 的资源分支由 d3d12_resource_destroy 按类型分派。
 *
 * 资源对象就地构造在运行时给的私有内存（D3D12DDI_HRESOURCE 的 pDrvPrivate）里：
 * 本模块自己不另行分配对象。缓冲对象的字段在本文件与 d3d12_resource.c，纹理
 * 对象的字段在 d3d12_texture.c；查询函数只读。
 *
 * 所有权：资源不持有分配，显存与缓冲的 VkBuffer 归它所在的堆。销毁纹理放 PanVK
 * 图像，销毁缓冲不放后端对象；堆的分配与 VkBuffer 由堆对象按自己的路径释放。建资源失败时没有留下对象，调用方按相反次序收尾
 * （与堆一起建的资源还要拆掉刚建的堆）。资源对象存着堆的指针并挂在堆的资源链
 * 上；堆先被拆时，堆的拆除入口先把链上的资源拆掉并置成零值
 * （d3d12_resource_destroy_all_in_heap），之后对这些资源的拆除调用不动作。
 *
 * 打开的缓冲（d3d12_resource_open）由 pfnOpenHeapAndResource 建在另一进程或另一种
 * API 建的堆上，只在偏移 0 上建、宽度取描述块，消息与失败收尾同建缓冲：不持有
 * 分配，堆的引用与链上的位置一样。
 *
 * 分配日志（模块文档 rk3588gpu-win/docs/d3d12/integration/etw-markers/）：与堆一起建出的
 * 资源把所在堆那条分配的属主改成本对象（堆的分配先前由建堆入口设成堆的句柄）；
 * 放置资源在对象里挂一条自己的 Packed 记录，属主是本对象、分配句柄与偏移取所在
 * 堆，销毁的第一步解除这条记录，再拆资源。属主与记录都由 kmod 与运行时的核心层
 * 处理，本模块只交值。
 *
 * 文档：D12-MEM-BUF
 */

#ifndef D3D12_RESOURCE_H
#define D3D12_RESOURCE_H

#include "d3d12_adapter.h"
#include "d3d12_texture.h"

/* 分配日志的记录结构（纯 C 头，不含 Vulkan 与 kmod 的私有结构）：放置资源在
 * 登记表里挂一条自己的记录，字段与事件 1/3 的负载相同。 */
#include "../lib/kmod/pan_wddm_umdetw.h"

#include "util/list.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_heap;
struct d3d12_reserved;
struct d3d12_shared_open_plan;

/* 缓冲与纹理共用的资源对象：资源类型、描述副本、分配大小、放置偏移、GPU 地址、
 * 所在堆的 VkBuffer（只有缓冲用，缓冲在其中从 offset 起）、所在的堆、是不是与堆
 * 由同一次调用一起建出（with_heap；只有这样的缓冲能当放置资源的基资源）、缓冲
 * 建立时的分配信息对齐、保留资源的状态、分配日志的记录、堆的资源链上的链结与纹理
 * 字段。结构本身与缓冲的查询函数在本文件与 d3d12_resource.c；纹理模块填 image 等
 * 纹理字段，并读这两类资源共用的字段。两类对象都由运行时给的私有内存装下，大小由
 * d3d12_resource_private_size 回答。字段对模块外不透明：类型的取值决定读哪一组
 * 字段，resource 的 type 为 0（全零的私有内存）时两类都没有建出。
 *
 * 字段次序按对齐排，1 字节字段放进原来就有的填充里。各单测的资源私有内存缓冲按
 * d3d12_resource_private_size 取长度，新增字段时一并核对这些缓冲。保留资源只填
 * 描述、大小、地址、类型、reserved、缓冲或图像字段（建立时把稀疏对象放进这两个
 * 字段的一个，偏移 0，供录制路径按普通资源读取）与二维纹理的视图表；heap 与
 * heap_link 都不填。 */
struct d3d12_resource {
   D3D12DDI_RESOURCE_TYPE type;
   bool with_heap;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   UINT64 size;
   UINT64 offset;
   D3D12DDI_GPU_VIRTUAL_ADDRESS address;
   void *buffer;
   struct d3d12_heap *heap;
   struct d3d12_reserved *reserved;
   /* 缓冲建立时分配信息里的数据对齐：不收紧时 65536；收紧的放置缓冲 256；
    * 收紧的提交缓冲 4096。已建资源的分配信息入口没有 AlignmentRestriction
    * 入参，按这个记下的值回答建立时的同一份分配信息（d3d12_resource.c）。
    * 纹理的对齐在 d3d12_texture_state.allocation_alignment。 */
   unsigned allocation_alignment;
   struct list_head heap_link;
   /* 放置资源在分配日志里的记录：属主是本对象，分配句柄与偏移取所在堆，Usage
    * 置 Packed、Size 是资源在堆里的分配大小。建好之后挂上，销毁的第一步解除。
    * 与堆一起建出的资源与打开的缓冲不需要这条记录（同一分配的属主由堆或经后端
    * 表设成资源句柄），字段保持零值，销毁时解除映射不动作。 */
   struct pan_wddm_umdetw_rec log_rec;
   struct d3d12_texture_state texture;
};

/* 资源对象（缓冲与纹理共用）的私有内存字节数。pfnCalcPrivateHeapAndResourceSizes
 * 的资源部分返回它：对象的大小只取决于结构，与描述无关，因此同一个值对所有资源
 * 都适用。运行时按这个值分配私有内存，两个建立入口在其中就地构造。 */
SIZE_T
d3d12_resource_private_size(void);

/* pfnCreateHeapAndResource 的资源部分，缓冲与纹理、与堆一起建和放置都经它。
 *
 * with_heap 为真：堆描述非空，堆刚由 d3d12_heap_create 在 hHeap 里建出，资源建
 * 在它的偏移 0 上，不看描述里的放置字段。with_heap 为假是放置在已有的堆上，
 * 堆有两种指法：hHeap 非空时就是它；hHeap 为空时取
 * desc 的 ReuseBufferGPUVA.BaseAddress.UMD.hResource 所在的堆，这个基资源必须是
 * 与堆一起建出的缓冲（运行时建堆时连带建的、覆盖整个堆的那一块）。两种指法的
 * 偏移都取 ReuseBufferGPUVA.BaseAddress.UMD.Offset。两种指法都没有、hHeap 没有
 * 建出、基资源没有建出或不是与堆一起建出的缓冲时返回 E_INVALIDARG，拒绝行写出
 * 两个句柄、偏移、宽度与基资源的类型。
 *
 * 缓冲的描述按纯函数头的规则逐个字段校验；偏移按纯函数头校验：放置对齐（不收紧
 * 时 64 KiB，带紧密对齐标志时 256 字节）、偏移加分配大小不超过堆、堆的 Flags
 * 放缓冲（含 BUFFERS）；缓冲引用堆在整块内存上建的 VkBuffer，堆没有这个
 * VkBuffer 时返回 E_INVALIDARG。纹理分派到 d3d12_texture_create_at。
 *
 * 堆描述、hHeap 与基资源三者都为空的调用是保留（平铺）资源（开发板实测的入参）：
 * 分派到 d3d12_reserved_create，资源没有分配、块由应用映到普通堆上
 * （模块文档 tiled/reserved/）。
 *
 * hResource.pDrvPrivate 由调用方先清零（失败路径上运行时的拆除调用读到零值），
 * 受保护资源会话由调用方在建堆之前拒绝。
 *
 * 交换链缓冲（堆描述带 D3D12DDI_HEAP_FLAG_PRIMARY）另走一段：这样的堆在建堆入口
 * 只记下了描述、分配还没建（d3d12_heap_allocation_pending 回真），本入口把两份
 * 描述交给 d3d12_displayable.c，由它算可显示计划、建带资源级私有数据的分配、按
 * 可显示掩码建图像并核对建成后的布局（模块文档 present/displayable/）。PRIMARY
 * 堆上的缓冲与不合形状的纹理在那里按各自的原因拒绝。
 *
 * 成功后把资源对象就地构造在 hResource.pDrvPrivate
 * 里，挂到堆的资源链上，并写一行（对象、堆、偏移、大小、GPU 地址与分配句柄）。
 * 失败时对象保持为零值（运行时的拆除路径不会重复动作）：校验失败回
 * E_INVALIDARG，纹理失败回它为纹理写出的 HRESULT。 */
HRESULT
d3d12_resource_create(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                      const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                      bool with_heap, D3D12DDI_HRESOURCE hResource);

/* pfnOpenHeapAndResource 的资源部分：打开的缓冲。plan 是打开方按描述块还原出的
 * 计划（来源必须是描述块；只有头部的来源是 D3D 用户态驱动建的纹理，不走本入口），
 * 资源可为缓冲或纹理（缓冲走本入口，纹理走 d3d12_texture_open，打开方按资源类型
 * 分派）。缓冲放在打开堆的偏移 0 上，
 * 宽度取描述块记的值，按放置规则核对（64 KiB 对齐、放得进堆、堆的 Flags 放缓冲），
 * 引用堆在整块内存上建的 VkBuffer，GPU 地址等于堆地址。
 *
 * 成功后把资源对象就地构造在 hResource.pDrvPrivate 里（调用方已清零），挂到堆的
 * 资源链上（与堆一起建的那一类，可当放置资源的基资源），并写一行。失败时对象保持
 * 零值并写原因（对象、字段与取值），返回 E_INVALIDARG；调用方拆掉刚打开的堆。 */
HRESULT
d3d12_resource_open(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                    const struct d3d12_shared_open_plan *plan,
                    D3DKMT_HANDLE h_km_resource,
                    D3D12DDI_HRESOURCE hResource);

/* pfnDestroyHeapAndResource 的资源分支。按资源类型分派：缓冲没有自己的后端
 * 对象（VkBuffer 归堆），纹理交给 d3d12_texture_destroy；保留资源交给
 * d3d12_reserved_destroy（等最后一个完成点、解除全部绑定、放零页、拆稀疏对象），
 * 保留资源不在堆的资源链上，分派在取资源链的锁之前。三者各写一行关键行，并从
 * 堆的资源链上摘下（保留资源不在链上）。对象没有建出、或已被
 * d3d12_resource_destroy_all_in_heap 拆掉时不动作。显存归堆，不在本入口释放。 */
void
d3d12_resource_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HRESOURCE hResource);

/* 堆的拆除入口在放内存对象之前调用：把仍挂在 heap 上的资源逐个拆掉（写一行
 * 原因与各自的销毁行）并置成零值。正常次序下运行时先拆资源，链是空的，本函数
 * 不动作。heap 为空或没有建出时不动作。 */
void
d3d12_resource_destroy_all_in_heap(D3D12DDI_HDEVICE hDevice,
                                   struct d3d12_heap *heap);

/* 资源对象是否已经建出（成功返回过 S_OK）：缓冲看所在堆的 VkBuffer 句柄，纹理
 * 看图像句柄，保留资源看 reserved 指针（它的稀疏对象另放在缓冲或图像字段）。
 * 空指针与资源类型为 0 的对象返回 false。 */
bool
d3d12_resource_is_created(const struct d3d12_resource *resource);

/* 建资源时收下的描述副本；resource 为空或没有建出时返回 NULL。 */
const D3D12DDIARG_CREATERESOURCE_0109 *
d3d12_resource_desc(const struct d3d12_resource *resource);

/* 分配大小（缓冲的 Width 或纹理的分配大小，按放置对齐向上取整）、放置偏移与
 * GPU 地址。resource 为空或没有建出时返回 0。分配大小可能小于取整值：页大小的
 * 堆上截到堆的剩余部分，跨适配器堆的覆盖缓冲取 Width；但总不小于 Width，且
 * offset + size 不超过堆的大小，调用方只把它当范围上下限用。 */
UINT64
d3d12_resource_size(const struct d3d12_resource *resource);

UINT64
d3d12_resource_offset(const struct d3d12_resource *resource);

D3D12DDI_GPU_VIRTUAL_ADDRESS
d3d12_resource_address(const struct d3d12_resource *resource);

/* 资源所在堆的核心层分配句柄。resource 为空或没有建出时返回 0。 */
D3DKMT_HANDLE
d3d12_resource_allocation(const struct d3d12_resource *resource);

/* 缓冲在后端的位置：返回所在堆的 VkBuffer（PanVK 的句柄，按不透明指针传递，
 * 前端只存与传）。保留缓冲返回它自己的稀疏缓冲，*out_offset 写 0；这时的句柄由
 * 保留资源模块交出，不随堆的生存期。其余缓冲的 *out_offset 写出缓冲在这个
 * VkBuffer 里的起始偏移（即缓冲在堆里的放置偏移）。录制入口交给设备后端表的缓冲
 * 偏移一律是"缓冲内的偏移加 *out_offset"；VkBuffer 的生存期跟随堆。resource 为空、
 * 没有建出或不是缓冲时返回 NULL，*out_offset 写 0。out_offset 可以为空（只要
 * 句柄时）。 */
void *
d3d12_resource_backend_buffer(const struct d3d12_resource *resource,
                              uint64_t *out_offset);

/* 资源所在的堆。resource 为空或没有建出时返回 NULL。让出与收回按它更新堆的
 * 已让出标记并检查映射计数（模块文档 rk3588gpu-win/docs/d3d12/memory/offer-reclaim/）。 */
struct d3d12_heap *
d3d12_resource_heap(const struct d3d12_resource *resource);

/* 五个资源查询的实现在 d3d12_resource.c，由 d3d12_memory_area.c 装进设备核心表。
 * 各项按资源类型分派：缓冲的回答在本文件；纹理的分配信息与子资源信息交给
 * d3d12_texture.c，纹理的虚拟地址回答 0（D3D12 的纹理没有可用的 GPU 虚拟地址），
 * 分配句柄与缓冲一样取所在堆的。对象没建出时各返回 0 或 UINT64_MAX 并写一行原因。 */

/* pfnCheckResourceVirtualAddress：缓冲的 GPU 地址，纹理返回 0（纹理没有可用的 GPU
 * 虚拟地址，不写原因）。hResource 为空或资源没有建出时返回 0，并写一行原因（对象）。 */
D3D12DDI_GPU_VIRTUAL_ADDRESS APIENTRY
d3d12_resource_check_virtual_address(D3D12DDI_HDEVICE hDevice,
                                     D3D12DDI_HRESOURCE hResource);

/* pfnCheckResourceAllocationInfo（0109 版）：缓冲按描述回答分配信息（纯函数头
 * d3d12_resource_allocation_info）；纹理交给纹理模块，按布局规则合成（每种放置
 * 方式各查询一次后端，取最大者，对齐按 AlignmentRestriction 回答）。描述为空、
 * 描述不合格或答不出时把 ResourceDataSize 写成 UINT64_MAX 并写一行原因，让运行时
 * 知道这个资源无法创建。可见节点掩码不改数据对齐：本驱动只有一个节点。 */
void APIENTRY
d3d12_resource_check_allocation_info(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS flags,
   UINT32 alignment_restriction, UINT visible_node_mask,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info);

/* pfnCheckExistingResourceAllocationInfo：缓冲从描述副本与建立时记下的对齐回答
 * 分配信息，取值与建立时相同（不收紧时 64 KiB；紧密的放置缓冲 256、提交缓冲
 * 4096），纹理按建立时记下的布局、分配大小与对齐回答。没建出时
 * ResourceDataSize 写 UINT64_MAX 并写一行原因。 */
void APIENTRY
d3d12_resource_check_existing_allocation_info(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_HRESOURCE hResource,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info);

/* pfnCheckSubresourceInfo：缓冲只有子资源 0，它的偏移、行步长与深度步长都是 0；
 * 纹理把下标拆成平面、mip 与层，线性布局写偏移、行距与片距，u-interleaved 与
 * AFBC 只写偏移。子资源编号越界、资源没建出或不是可查询的资源时输出全 0，并写
 * 一行原因（对象、编号与个数）。 */
void APIENTRY
d3d12_resource_check_subresource_info(D3D12DDI_HDEVICE hDevice,
                                      D3D12DDI_HRESOURCE hResource,
                                      UINT subresource,
                                      D3D12DDI_SUBRESOURCE_INFO *info);

/* pfnCheckResourceAllocationHandle：资源所在堆的核心层分配句柄（缓冲与纹理同一
 * 路径）。资源没建出时返回 0 并写一行原因。 */
D3DKMT_HANDLE APIENTRY
d3d12_resource_check_allocation_handle(D3D12DDI_HDEVICE hDevice,
                                       D3D12DDI_HRESOURCE hResource);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_RESOURCE_H */
