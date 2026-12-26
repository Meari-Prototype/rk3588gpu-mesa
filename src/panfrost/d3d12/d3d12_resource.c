/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲对象的实现（模块文档 rk3588gpu-win/docs/d3d12/memory/buffers/）。
 *
 * 一个缓冲是所在堆的 VkBuffer 里的一段：放缓冲的堆在整块内存上建一个 VkBuffer
 * （d3d12_heap_create_runtime），堆里的缓冲资源只记下这个 VkBuffer 与自己在堆里的
 * 偏移，不另建 VkBuffer、不登记地址查找表（vkd3d-proton 的放置缓冲同样从堆的分配
 * 里切出一段 [参考: ext-src/vkd3d-proton/libs/vkd3d/resource.c:4774-4786]）。对象
 * 本身就地构造在运行时给的私有内存里；显存与 VkBuffer 归堆，缓冲不持有分配。
 * 纹理与缓冲共用同一个对象结构（见 d3d12_resource.h），纹理的字段与建立、销毁
 * 在 d3d12_texture.c；本文件只在两个建立入口与拆除入口按资源类型分派。
 *
 * 建立次序：校验描述空指针 → 判保留（平铺）资源（堆描述、hHeap 与基资源都为空，
 * 分派到 d3d12_reserved_create）→ 取堆与放置偏移
 * （d3d12_resource_resolve_placement，缓冲与纹理同一套）→ 按类型分派（缓冲继续
 * 按下面的步骤，纹理交给 d3d12_texture_create_at）→ 校验缓冲描述（纯函数头
 * d3d12_resource_rules.h）→ 校验放置（偏移对齐、偏移加大小不超过堆、堆的 Flags
 * 放缓冲）→ 取堆的 VkBuffer → 记下地址 → 挂到堆的资源链上。缓冲的 GPU 地址等于
 * 堆的地址加偏移。资源的私有内存由入口（d3d12_memory_area.c）在建堆之前清零，
 * 受保护会话也由入口拒绝。保留资源建成之后把稀疏对象放进资源对象的缓冲或图像
 * 字段（偏移 0），其后的录制路径按普通资源读这两个字段。
 *
 * 堆与偏移从哪里来：与堆由同一次调用一起建出的资源在那个堆的偏移 0 上，不看
 * 描述里的放置字段。放置资源的堆有两种指法：hHeap 非空时就是它；hHeap 为空时
 * 取 ReuseBufferGPUVA.BaseAddress.UMD.hResource 所在的堆，这个基资源必须是与
 * 堆一起建出的缓冲（运行时建 ID3D12Heap 时连带建的那一块，覆盖整个堆、偏移
 * 0）。两种指法的偏移都取 ReuseBufferGPUVA.BaseAddress.UMD.Offset。清除值对
 * 缓冲没有意义，本模块不读它，由入口把它丢掉。
 *
 * 按给定 GPU 地址重建时（资源描述的 CreateAtVirtualAddress 非 0），解析出堆与
 * 偏移之后核对"堆的 GPU 地址加偏移等于给定地址"：与堆一起建出的缓冲在偏移 0
 * 上，地址自然等于堆的地址；放置缓冲的地址必须与堆加上 HeapOffset 对上，不等时
 * 写原因拒绝，不改已有的堆。地址的对齐与地址堆范围由建堆入口判（重建时堆总是
 * 按给定地址建的）。
 *
 * 生命周期：显存归堆。资源对象存着堆的指针，并挂在堆的资源链上；拆资源时从链
 * 上摘下。堆先于它上面的资源被拆时，堆的拆除入口经
 * d3d12_resource_destroy_all_in_heap 把链上的资源逐个拆掉并置成零值，运行时
 * 之后再拆这些资源时不动作：堆的指针不会悬空，后端对象不会放两次。放置资源
 * 不引用基资源，基资源先拆不影响它。挂链、摘链与整个拆除过程都在本文件的
 * 一把锁里。
 *
 * 失败时资源对象保持为零值：运行时的拆除路径仍然会调
 * pfnDestroyHeapAndResource，零值让它什么也不做。与堆一起建的资源失败时由调用
 * 方拆掉刚建的堆；放置资源失败不改变已有的堆。
 *
 * 五个资源查询只读对象，不建、不改，按资源类型分派：缓冲的回答在下面各节；
 * 纹理交给纹理模块——pfnCheckResourceAllocationInfo 与
 * pfnCheckExistingResourceAllocationInfo 的分配信息、pfnCheckSubresourceInfo 的
 * 子资源信息在 d3d12_texture.c，pfnCheckResourceVirtualAddress 对纹理回 0（D3D12
 * 的纹理没有可用的 GPU 虚拟地址），pfnCheckResourceAllocationHandle 回答纹理所在
 * 堆的核心层分配句柄（与缓冲同一路径）。缓冲的地址只经
 * pfnCheckResourceVirtualAddress 交给运行时，建立入口没有写回地址的字段；运行时
 * 对哪些缓冲调这个入口由它自己按设备等级与能力 1081 决定（模块文档 design.md
 * 的"地址怎样交给运行时"）。
 *
 * 日志：每个拒绝写出对象、字段与取值，按"只写一次再计数"登记；建成行与销毁行
 * 写出缓冲、堆、偏移、大小、GPU 地址与堆的分配句柄，供开发板上核对
 * （模块文档 reference.md 的"日志行"）。分配日志的属主与放置资源的 Packed 记录见
 * 文件头的 d3d12_resource_log_created 注释。
 *
 * 文档：D12-MEM-BUF
 */

#include "d3d12_resource.h"

#include <string.h>

#include "d3d12_device.h"
#include "d3d12_displayable.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_resource_rules.h"
#include "d3d12_reserved.h"
#include "d3d12_shared_rules.h"
#include "d3d12_texture.h"
#include "d3d12_texture_rules.h"

/* 紧密对齐的提交缓冲的数据对齐。规范把提交缓冲的对齐定在 4 KiB，放置缓冲是
 * 8 B～256 B；运行时给提交缓冲的 AlignmentRestriction 因此是 4096
 * [参考: ext-src/DirectX-Specs/d3d/D3D12TightPlacedResourceAlignment.md:71-85]。
 * 建立入口没有 AlignmentRestriction 入参，按"与堆一起建出"区分提交缓冲与放置
 * 缓冲，记下建立时的对齐供已建资源的分配信息入口回答。 */
#define D3D12_RESOURCE_COMMITTED_TIGHT_ALIGNMENT (4 * 1024)

SIZE_T
d3d12_resource_private_size(void)
{
   return sizeof(struct d3d12_resource);
}

/* 保护"资源挂在哪个堆上"的关系：堆的资源链、资源对象的 heap_link，以及资源的
 * 整个拆除过程。锁不放在堆对象里：堆对象的内存归运行时，堆被拆之后它里面的锁
 * 不能再用，而拆资源的线程正要靠这把锁得知自己已被堆的拆除入口拆掉。建拆不是
 * 热路径，全进程一把。取锁期间会调纹理的后端销毁入口与视图表（视图表有自己的
 * 锁，次序固定为先本锁后它的锁；视图表的锁持有期间不取本锁）。 */
static SRWLOCK d3d12_resource_heap_lock = SRWLOCK_INIT;

/* 建成的资源挂到堆的资源链上，并记下它是不是与堆一起建出的。缓冲与纹理建成后
 * 都经这里。 */
static void
d3d12_resource_link(struct d3d12_resource *resource, struct d3d12_heap *heap,
                    bool with_heap)
{
   resource->with_heap = with_heap;
   AcquireSRWLockExclusive(&d3d12_resource_heap_lock);
   list_addtail(&resource->heap_link, d3d12_heap_resource_list(heap));
   ReleaseSRWLockExclusive(&d3d12_resource_heap_lock);
}

/* 建出之后的分配日志记账。
 *
 * 与堆一起建出的资源（with_heap 为真）把所在堆那条分配的属主改成本资源：同一个
 * 分配先前由建堆入口设成堆的句柄，这里改为资源的驱动句柄，log 里因此不再出现一块
 * 独立的堆记录。放置资源（with_heap 为假）不碰分配的属主：它在资源对象里挂一条
 * 自己的 Packed 记录，属主是本对象，分配句柄与偏移取所在堆，Size 是资源在堆里的
 * 分配大小（通常与 pfnCheckResourceAllocationInfo 对同一描述的回答相同；页大小的
 * 堆上按 d3d12_resource_placement_fit_size 截到堆的剩余部分）。
 *
 * 调用点在每个建出路径的 d3d12_resource_link 之后；失败的路径不调。后端没有属主
 * 一项（只编前端库的构建）时只挂放置资源的记录。 */
static void
d3d12_resource_log_created(struct d3d12_device *dev,
                           struct d3d12_resource *resource, bool with_heap)
{
   struct d3d12_heap *heap = resource->heap;

   if (heap == NULL)
      return;

   if (with_heap) {
      if (dev->backend != NULL && dev->backend->memory_set_log_owner != NULL)
         dev->backend->memory_set_log_owner(
            dev, d3d12_heap_memory(heap), (uint64_t)(uintptr_t)resource);
      return;
   }

   pan_wddm_umdetw_rec_init(&resource->log_rec);
   pan_wddm_umdetw_map(&resource->log_rec, (uint64_t)(uintptr_t)resource,
                       (uint64_t)d3d12_heap_allocation(heap), resource->offset,
                       resource->size, PAN_UMDETW_USAGE_PACKED,
                       PAN_UMDETW_SEMANTIC_NONE);
}

/* 取资源所在的堆与偏移（缓冲与纹理同一套）。成功回 NULL 并写 *out_heap 与
 * *out_offset；失败回原因短语，不写日志。
 *
 * with_heap 为真：堆刚由同一次调用建出，就是 hHeap，偏移 0，不看放置字段。
 * 否则是放置：hHeap 非空时用它；为空时取基资源
 * （ReuseBufferGPUVA.BaseAddress.UMD.hResource）所在的堆。基资源必须是与堆一起
 * 建出的缓冲：它在堆的偏移 0 上，描述里的 Offset 相对它算，也就是堆里的偏移。
 * 放置在堆里的缓冲与纹理不能当基资源。
 *
 * "与堆一起建出"有两种：应用建 ID3D12Heap 时运行时连带建的、覆盖整个堆的缓冲，
 * 与提交资源（堆是运行时替应用建的隐含堆）。DDI 0115 起运行时给后者的堆描述带
 * D3D12DDI_HEAP_FLAG_0115_IMPLICIT，据此区分：带这一位的基资源是提交资源，
 * 它的堆不归应用，不能用来指明放置位置，按原因拒绝（D3D12 只允许在应用建的堆
 * 上放置）。不带这一位时照旧按 with_heap 判——0115 之前的运行时上两种调用长得
 * 一样，驱动按这条判法收下。 */
static const char *
d3d12_resource_resolve_placement(
   D3D12DDI_HHEAP hHeap, const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   bool with_heap, struct d3d12_heap **out_heap, uint64_t *out_offset)
{
   struct d3d12_heap *heap = (struct d3d12_heap *)hHeap.pDrvPrivate;
   const struct d3d12_resource *base =
      (const struct d3d12_resource *)
         desc->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate;

   if (heap != NULL) {
      if (!d3d12_heap_is_created(heap))
         return "hHeap is not a created heap";
      *out_heap = heap;
      *out_offset =
         with_heap ? 0 : desc->ReuseBufferGPUVA.BaseAddress.UMD.Offset;
      return NULL;
   }
   if (with_heap || base == NULL)
      return "hHeap is NULL and the base resource is NULL, no heap is named";
   if (!d3d12_resource_is_created(base))
      return "the base resource is not a created resource";
   if (base->type != D3D12DDI_RT_BUFFER || !base->with_heap)
      return "the base resource is not a buffer created together with its heap";
   if (d3d12_heap_desc_implicit(d3d12_heap_desc(base->heap)))
      return "the base resource is a committed resource (its heap has "
             "D3D12DDI_HEAP_FLAG_0115_IMPLICIT), the base resource must be the "
             "buffer created with an explicit heap";

   *out_heap = base->heap;
   *out_offset = desc->ReuseBufferGPUVA.BaseAddress.UMD.Offset;
   return NULL;
}

HRESULT
d3d12_resource_create(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                      const D3D12DDIARG_CREATERESOURCE_0109 *desc,
                      bool with_heap, D3D12DDI_HRESOURCE hResource)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_resource *resource;
   struct d3d12_heap *heap = NULL;
   struct d3d12_resource_rules_error err;
   const D3D12DDIARG_CREATEHEAP_0001 *heap_desc;
   const char *reason;
   uint64_t offset = 0;
   UINT64 size;
   UINT64 address;
   unsigned alignment;
   bool tight;
   void *buffer;
   HRESULT hr;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateHeapAndResource: invalid argument: hDevice is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hResource.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null resource private memory",
                     "pfnCreateHeapAndResource: invalid argument: "
                     "hResource.pDrvPrivate is NULL, return E_INVALIDARG "
                     "(0x80070057)");
      return E_INVALIDARG;
   }
   /* 私有内存已由入口清零：失败路径上运行时可能仍会调
    * pfnDestroyHeapAndResource，零值让它什么也不做。成功时再填字段。 */
   resource = (struct d3d12_resource *)hResource.pDrvPrivate;

   if (desc == NULL) {
      D3D12_LOG_ONCE("null resource desc",
                     "pfnCreateHeapAndResource: invalid argument: pResourceDesc "
                     "is NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   /* 堆描述带 PRIMARY 时堆是这一步之前记下描述、分配还没建的交换链缓冲的堆：
    * 分配要带资源一级的表面描述与私有标志，两者来自可显示计划，计划要这份资源
    * 描述。整段（判定、查询、建分配、建图像、核对）在 d3d12_displayable.c，本处
    * 只在两种描述都在手里时分派。缓冲与不合形状的纹理也在那里按拒绝的不同原因
    * 写出来（PRIMARY 堆上的缓冲）。建成之后与其余纹理一样挂到堆的资源链上：
    * 堆先拆时由堆的拆除入口拆掉这张图像。 */
   if (with_heap && hHeap.pDrvPrivate != NULL &&
       d3d12_heap_allocation_pending(
          (const struct d3d12_heap *)hHeap.pDrvPrivate)) {
      struct d3d12_heap *displayable_heap =
         (struct d3d12_heap *)hHeap.pDrvPrivate;

      hr = d3d12_displayable_create_committed(dev, hDevice, displayable_heap,
                                              desc, resource);
      if (SUCCEEDED(hr)) {
         d3d12_resource_link(resource, displayable_heap, with_heap);
         d3d12_resource_log_created(dev, resource, with_heap);
      }
      return hr;
   }

   /* 堆描述、hHeap 与基资源都为空的调用是保留（平铺）资源：运行时交下保留资源
    * 时三种入参都留空（开发板实测），资源没有分配，块由应用映到普通堆上。
    * 偏移为 0 才是保留资源；带偏移的同一种空入参按放置资源的拒绝路径处理。 */
   if (!with_heap && hHeap.pDrvPrivate == NULL &&
       desc->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate == NULL &&
       desc->ReuseBufferGPUVA.BaseAddress.UMD.Offset == 0u) {
      hr = d3d12_reserved_create(dev, desc, resource);
      if (SUCCEEDED(hr)) {
         bool is_buffer = false;
         void *object = d3d12_reserved_object(resource, &is_buffer);

         /* 保留资源与普通资源走同一条录制路径：把稀疏对象放进资源对象的缓冲或
          * 图像字段（块的换绑发生在稀疏对象自己的页表里，偏移与地址不变），之后
          * 的视图、拷贝、清除、解析与丢弃都按普通资源读这两个字段。二维纹理的
          * 视图表在建立成功之后按稀疏图像初始化。 */
         if (is_buffer) {
            resource->buffer = object;
         } else {
            resource->texture.image = object;
            /* 子资源个数供丢弃、解析与子资源查询核对范围；块映射不改它。 */
            resource->texture.subresource_count =
               d3d12_texture_rules_subresource_count(&resource->desc);
            d3d12_texture_view_table_init(&resource->texture.views, resource,
                                          object);
         }
      }
      return hr;
   }

   reason = d3d12_resource_resolve_placement(hHeap, desc, with_heap, &heap,
                                             &offset);
   if (reason != NULL) {
      const struct d3d12_resource *base =
         (const struct d3d12_resource *)
            desc->ReuseBufferGPUVA.BaseAddress.UMD.hResource.pDrvPrivate;

      /* 两种指法的取值与基资源的状态一并写出：运行时用哪个对象指明放置的
       * 位置、基资源是什么，要看这些取值才判断得出。当堆描述、堆句柄与基资源
       * 都为空时（包括请求建立保留资源的情况），写出完整资源描述各字段。 */
      if (!with_heap && hHeap.pDrvPrivate == NULL && base == NULL) {
         d3d12_log_first(
            __func__, reason,
            "pfnCreateHeapAndResource: resource placement rejected: %s; "
            "ResourceType=%u Width=%llu, hHeap=%p, "
            "ReuseBufferGPUVA.BaseAddress.UMD.hResource=%p Offset=%llu, "
            "base resource ResourceType=0 created together with its heap=no, "
            "heap desc NULL, hHeap NULL, Height=%u DepthOrArraySize=%u "
            "MipLevels=%u Format=%u SampleDesc.Count=%u SampleDesc.Quality=%u "
            "Layout=%u Flags=0x%x InitialBarrierLayout=%u pRowMajorLayout=%p "
            "SamplerFeedbackMipRegion=(%u,%u,%u) NumCastableFormats=%u "
            "CreateAtVirtualAddress=0x%llx, return E_INVALIDARG (0x80070057)",
            reason, (unsigned)desc->ResourceType,
            (unsigned long long)desc->Width, hHeap.pDrvPrivate,
            (const void *)base,
            (unsigned long long)desc->ReuseBufferGPUVA.BaseAddress.UMD.Offset,
            (unsigned)desc->Height, (unsigned)desc->DepthOrArraySize,
            (unsigned)desc->MipLevels, (unsigned)desc->Format,
            (unsigned)desc->SampleDesc.Count,
            (unsigned)desc->SampleDesc.Quality, (unsigned)desc->Layout,
            (unsigned)desc->Flags, (unsigned)desc->InitialBarrierLayout,
            (const void *)desc->pRowMajorLayout,
            (unsigned)desc->SamplerFeedbackMipRegion.Width,
            (unsigned)desc->SamplerFeedbackMipRegion.Height,
            (unsigned)desc->SamplerFeedbackMipRegion.Depth,
            (unsigned)desc->NumCastableFormats,
            (unsigned long long)desc->CreateAtVirtualAddress);
      } else {
         bool base_created = d3d12_resource_is_created(base);

         D3D12_LOG_ONCE(reason,
                        "pfnCreateHeapAndResource: resource placement "
                        "rejected: %s; ResourceType=%u Width=%llu, hHeap=%p, "
                        "ReuseBufferGPUVA.BaseAddress.UMD.hResource=%p "
                        "Offset=%llu, base resource ResourceType=%u created "
                        "together with its heap=%s, return E_INVALIDARG "
                        "(0x80070057)",
                        reason, (unsigned)desc->ResourceType,
                        (unsigned long long)desc->Width, hHeap.pDrvPrivate,
                        (const void *)base,
                        (unsigned long long)
                           desc->ReuseBufferGPUVA.BaseAddress.UMD.Offset,
                        base_created ? (unsigned)base->type : 0u,
                        base_created && base->with_heap ? "yes" : "no");
      }
      return E_INVALIDARG;
   }

   /* 按给定地址重建的放置缓冲：入口已按资源类型判过（非缓冲的已在建堆之前
    * 拒绝），这里核对堆与偏移解析之后的地址。规范要求放置资源的 GPU 地址就是
    * CreateAtVirtualAddress，堆的地址加 HeapOffset 与它不等时拒绝，不改已有的堆
    * [参考: ext-src/DirectX-Specs/d3d/RecreateAtGpuva-public.md:46]。与堆一起建出
    * 的缓冲在偏移 0 上，地址就是堆的地址。 */
   if (desc->CreateAtVirtualAddress != 0) {
      uint64_t heap_address = d3d12_heap_address(heap);

      if (desc->CreateAtVirtualAddress < heap_address ||
          desc->CreateAtVirtualAddress - heap_address != offset) {
         D3D12_LOG_ONCE(
            "create at heap address mismatch",
            "pfnCreateHeapAndResource: create at GPU VA rejected: "
            "CreateAtVirtualAddress=0x%016llx does not match the heap address "
            "0x%016llx + HeapOffset %llu (ResourceType=%u Width=%llu, heap=%p, "
            "hHeap=%p), the resource is not created, return E_INVALIDARG "
            "(0x80070057)",
            (unsigned long long)desc->CreateAtVirtualAddress,
            (unsigned long long)heap_address, (unsigned long long)offset,
            (unsigned)desc->ResourceType, (unsigned long long)desc->Width,
            (void *)heap, hHeap.pDrvPrivate);
         return E_INVALIDARG;
      }
   }

   /* 纹理归纹理模块：校验、放置与后端建立都在 d3d12_texture_create_at。不能在
    * 堆上放的纹理与不能显示资源的堆按放置方式挑布局（displayable 为 NULL）。 */
   if (desc->ResourceType != D3D12DDI_RT_BUFFER) {
      hr = d3d12_texture_create_at(dev, heap, desc, with_heap, offset,
                                   resource, NULL);
      if (SUCCEEDED(hr)) {
         d3d12_resource_link(resource, heap, with_heap);
         d3d12_resource_log_created(dev, resource, with_heap);
      }
      return hr;
   }

   if (!d3d12_resource_buffer_desc_valid(desc, &err)) {
      D3D12_LOG_ONCE(err.field,
                     "pfnCreateHeapAndResource: buffer desc rejected: %s=%llu "
                     "(%s), return E_INVALIDARG (0x80070057)",
                     err.field, err.value, err.reason);
      return E_INVALIDARG;
   }

   heap_desc = d3d12_heap_desc(heap);
   /* 加速结构标志的一支：带这一位时堆要 CPU 不可访问（默认堆；UMA 上默认堆在 L0，
    * 不按 MemoryPool 判，见 d3d12_resource_rtas_buffer_valid；
    * 缺 UAV 不在这里拒，避免 D3D12Core 在 CreateCommittedResource3 上把驱动返回的
    * E_INVALIDARG 转为移除设备）。InitialBarrierLayout 不核对：DDI 的资源描述没有
    * 初始资源状态字段，加速结构缓冲到达驱动时是 UNDEFINED（开发板实测，事实第 2 条）。
    * 不满足时写原因与标志、堆池，返回码与其余缓冲拒绝相同。 */
   if (!d3d12_resource_rtas_buffer_valid(
          desc, (unsigned)heap_desc->CPUPageProperty, &err)) {
      D3D12_LOG_ONCE(err.field,
                     "pfnCreateHeapAndResource: raytracing acceleration "
                     "structure buffer rejected: %s=%llu (%s), Flags=0x%08x "
                     "MemoryPool=%u CPUPageProperty=%u, return E_INVALIDARG "
                     "(0x80070057)",
                     err.field, err.value, err.reason, (unsigned)desc->Flags,
                     (unsigned)heap_desc->MemoryPool,
                     (unsigned)heap_desc->CPUPageProperty);
      return E_INVALIDARG;
   }
   /* 收紧时分配大小是 align(Width, 256)、偏移按 256 字节核对；不收紧时与起点
    * 相同：分配大小 align(Width, 64 KiB)、偏移按 64 KiB（d3d12_resource_rules.h
    * 的 d3d12_resource_placement_size 与 d3d12_resource_placement_alignment）。 */
   tight = d3d12_resource_rules_tight(desc);
   size = d3d12_resource_placement_size(desc);
   alignment = d3d12_resource_placement_alignment(desc);
   /* 页大小的堆（OpenExistingHeapFromAddress、跨适配器堆）上 Width 放得下、取整后
    * 放不下时，分配大小截到堆的剩余部分；拷贝与解析按 resource->size 核对范围，
    * 截短后不越过堆的 VkBuffer。 */
   size = d3d12_resource_placement_fit_size(offset, size, desc->Width,
                                            d3d12_heap_byte_size(heap));

   if (!d3d12_resource_placement_valid(
          offset, size, alignment,
          d3d12_resource_placement_category(desc),
          heap_desc->Flags, d3d12_heap_byte_size(heap), &err)) {
      /* 对齐与堆的 Flags 不合格是入参错，回 E_INVALIDARG。偏移与对齐都合格、只是
       * 放不下时回 E_OUTOFMEMORY，与打开路径同码：运行时交下放置之前已按它对堆
       * 的看法核对过大小，走到这里只能是两边对堆大小的看法不同（例如打开的堆
       * 驱动这边按页取整、运行时那边按 64 KiB），而 CResource 的
       * ProcessDriverErrors(1) 只放过 S_OK 与 E_OUTOFMEMORY，E_INVALIDARG 会被
       * 运行时转成移除设备（DXGI_ERROR_DRIVER_INTERNAL_ERROR，见
       * d3d12_resource_rules.h 对加速结构缓冲的说明）。 */
      const bool no_room =
         (offset & (alignment - 1)) == 0 &&
         !d3d12_resource_placement_fits(offset, size,
                                        d3d12_heap_byte_size(heap));
      const HRESULT hr = no_room ? E_OUTOFMEMORY : E_INVALIDARG;

      D3D12_LOG_ONCE(err.field,
                     "pfnCreateHeapAndResource: buffer placement rejected: "
                     "%s=%llu (%s), Width=%llu, heap=%p size=%llu, hHeap=%p, "
                     "ReuseBufferGPUVA.BaseAddress.UMD.hResource=%p, return %s",
                     err.field, err.value, err.reason,
                     (unsigned long long)desc->Width, (void *)heap,
                     (unsigned long long)d3d12_heap_byte_size(heap),
                     hHeap.pDrvPrivate,
                     desc->ReuseBufferGPUVA.BaseAddress.UMD.hResource
                        .pDrvPrivate,
                     no_room ? "E_OUTOFMEMORY (0x8007000e)"
                             : "E_INVALIDARG (0x80070057)");
      return hr;
   }

   /* 放缓冲的堆在整块内存上建好了 VkBuffer。放置校验已确认堆的 Flags 含
    * BUFFERS；仍取不到时堆是不经 pfnCreateHeapAndResource 建的，或是分配留给
    * 可显示资源的 PRIMARY 堆。 */
   buffer = d3d12_heap_backend_buffer(heap);
   if (buffer == NULL) {
      D3D12_LOG_ONCE("heap has no VkBuffer",
                     "pfnCreateHeapAndResource: buffer placement rejected: heap "
                     "%p Flags=0x%08x size=%llu has no VkBuffer over its memory "
                     "(it is not a buffer heap created by "
                     "pfnCreateHeapAndResource), Width=%llu offset=%llu, return "
                     "E_INVALIDARG (0x80070057)",
                     (void *)heap, (unsigned)heap_desc->Flags,
                     (unsigned long long)d3d12_heap_byte_size(heap),
                     (unsigned long long)desc->Width,
                     (unsigned long long)offset);
      return E_INVALIDARG;
   }

   address = d3d12_resource_gpu_va(d3d12_heap_address(heap), offset);
   resource->type = D3D12DDI_RT_BUFFER;
   resource->desc = *desc;
   resource->size = size;
   resource->offset = offset;
   resource->address = address;
   resource->buffer = buffer;
   resource->heap = heap;
   resource->allocation_alignment =
      tight ? (with_heap ? D3D12_RESOURCE_COMMITTED_TIGHT_ALIGNMENT
                         : D3D12_RESOURCE_TIGHT_PLACEMENT_ALIGNMENT)
            : D3D12_RESOURCE_PLACEMENT_ALIGNMENT;
   d3d12_resource_link(resource, heap, with_heap);
   d3d12_resource_log_created(dev, resource, with_heap);

   d3d12_log("pfnCreateHeapAndResource: buffer %p created in heap %p: "
             "offset=%llu, size=%llu, Width=%llu, Flags=0x%08x, tight=%u, "
             "GPU address=0x%016llx, hAllocation=0x%08x, "
             "InitialBarrierLayout=%u",
             (void *)resource, (void *)heap, (unsigned long long)offset,
             (unsigned long long)size, (unsigned long long)desc->Width,
             (unsigned)desc->Flags, tight ? 1u : 0u,
             (unsigned long long)address,
             (unsigned)d3d12_heap_allocation(heap),
             (unsigned)d3d12_resource_initial_barrier_layout(desc));
   return S_OK;
}

HRESULT
d3d12_resource_open(D3D12DDI_HDEVICE hDevice, D3D12DDI_HHEAP hHeap,
                    const struct d3d12_shared_open_plan *plan,
                    D3DKMT_HANDLE h_km_resource,
                    D3D12DDI_HRESOURCE hResource)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_resource *resource;
   struct d3d12_heap *heap;
   struct d3d12_resource_rules_error err;
   D3D12DDIARG_CREATERESOURCE_0109 desc;
   const D3D12DDIARG_CREATEHEAP_0001 *heap_desc;
   UINT64 size;
   UINT64 address;
   void *buffer;

   if (dev == NULL) {
      D3D12_LOG_ONCE("open null device",
                     "pfnOpenHeapAndResource: invalid argument: hDevice is "
                     "NULL, the opened buffer is not built, return E_INVALIDARG "
                     "(0x80070057)");
      return E_INVALIDARG;
   }
   if (hHeap.pDrvPrivate == NULL || hResource.pDrvPrivate == NULL ||
       plan == NULL) {
      D3D12_LOG_ONCE("open null buffer argument",
                     "pfnOpenHeapAndResource: invalid argument: hHeap=%p "
                     "hResource=%p plan=%p, the opened buffer is not built, "
                     "return E_INVALIDARG (0x80070057)",
                     hHeap.pDrvPrivate, hResource.pDrvPrivate, (const void *)plan);
      return E_INVALIDARG;
   }
   heap = (struct d3d12_heap *)hHeap.pDrvPrivate;
   resource = (struct d3d12_resource *)hResource.pDrvPrivate;
   if (!d3d12_heap_is_created(heap)) {
      D3D12_LOG_ONCE("open buffer on a heap not created",
                     "pfnOpenHeapAndResource: invalid argument: heap %p "
                     "hAllocation=0 has not been built, the opened buffer is "
                     "not built, return E_INVALIDARG (0x80070057)",
                     (void *)heap);
      return E_INVALIDARG;
   }
   /* 本入口只建缓冲：来源是描述块，或是跨适配器堆（覆盖整个堆的缓冲）；纹理与
    * 只有头部的来源在打开入口就分去了纹理一侧。 */
   if ((!plan->from_desc && !plan->xa_heap) || !plan->has_resource ||
       plan->resource.type != D3D12DDI_RT_BUFFER) {
      D3D12_LOG_ONCE("open resource is not a buffer",
                     "pfnOpenHeapAndResource: opened heap rejected: "
                     "hAllocation=0x%08x hKMResource=0x%08x: source=%s "
                     "ResourceType=%u, only buffers from a description block or "
                     "a cross-adapter heap are opened, return E_OUTOFMEMORY "
                     "(0x8007000e)",
                     (unsigned)d3d12_heap_allocation(heap),
                     (unsigned)h_km_resource,
                     d3d12_shared_open_source_name(plan), plan->resource.type);
      return E_OUTOFMEMORY;
   }

   /* 描述块还原出的缓冲描述：宽度是字节数，其余字段是建缓冲时的固定值。 */
   memset(&desc, 0, sizeof(desc));
   desc.ResourceType = D3D12DDI_RT_BUFFER;
   desc.Width = plan->resource.width;
   desc.Height = 1;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = 1;
   desc.Format = DXGI_FORMAT_UNKNOWN;
   desc.SampleDesc.Count = 1;
   desc.Layout = (D3D12DDI_TEXTURE_LAYOUT)plan->resource.layout;
   desc.Flags = (D3D12DDI_RESOURCE_FLAGS_0003)plan->resource.flags;
   if (!d3d12_resource_buffer_desc_valid(&desc, &err)) {
      D3D12_LOG_ONCE(err.reason,
                     "pfnOpenHeapAndResource: opened heap rejected: "
                     "hAllocation=0x%08x hKMResource=0x%08x: the buffer "
                     "description restored from the description block is not "
                     "usable: %s=%llu (%s), return E_OUTOFMEMORY (0x8007000e)",
                     (unsigned)d3d12_heap_allocation(heap),
                     (unsigned)h_km_resource, err.field, err.value, err.reason);
      return E_OUTOFMEMORY;
   }

   heap_desc = d3d12_heap_desc(heap);
   /* 跨适配器堆的覆盖缓冲恰好是整个堆：堆的大小是内核驱动按页取整的字节数，
    * 不一定是 64 KiB 的整数倍（例如 4096），按缓冲的 64 KiB 取整会大于堆而被
    * 放置判定拒绝。描述块来的缓冲是应用在建立方按 64 KiB 取整放置的，仍然取整。
    *
    * 打开的缓冲不会带紧密对齐标志：标志取自描述块，而描述块的资源标志位集合与
    * D3D12_RESOURCE_FLAGS_KNOWN 相同，不含
    * D3D12DDI_RESOURCE_FLAG_0111_USE_TIGHT_ALIGNMENT；解析描述块时未知位已被
    * 拒绝（pan_wddm_shared_desc.h）。这里照 64 KiB 取整与对齐。 */
   size = plan->xa_heap ? desc.Width : d3d12_resource_size_rounded(desc.Width);
   if (!d3d12_resource_placement_valid(
          0, size, D3D12_RESOURCE_PLACEMENT_ALIGNMENT,
          d3d12_resource_placement_category(&desc), heap_desc->Flags,
          d3d12_heap_byte_size(heap), &err)) {
      D3D12_LOG_ONCE(err.reason,
                     "pfnOpenHeapAndResource: opened heap rejected: "
                     "hAllocation=0x%08x hKMResource=0x%08x: the restored buffer "
                     "Width=%llu size=%llu does not fit heap %p Flags=0x%08x "
                     "size=%llu: %s=%llu (%s), return E_OUTOFMEMORY (0x8007000e)",
                     (unsigned)d3d12_heap_allocation(heap),
                     (unsigned)h_km_resource,
                     (unsigned long long)desc.Width, (unsigned long long)size,
                     (void *)heap, (unsigned)heap_desc->Flags,
                     (unsigned long long)d3d12_heap_byte_size(heap), err.field,
                     err.value, err.reason);
      return E_OUTOFMEMORY;
   }

   buffer = d3d12_heap_backend_buffer(heap);
   if (buffer == NULL) {
      D3D12_LOG_ONCE("open buffer heap has no VkBuffer",
                     "pfnOpenHeapAndResource: opened heap rejected: "
                     "hAllocation=0x%08x hKMResource=0x%08x: heap %p "
                     "Flags=0x%08x size=%llu has no VkBuffer over its memory (the "
                     "description block says the heap carries buffers), return "
                     "E_OUTOFMEMORY (0x8007000e)",
                     (unsigned)d3d12_heap_allocation(heap),
                     (unsigned)h_km_resource, (void *)heap,
                     (unsigned)heap_desc->Flags,
                     (unsigned long long)d3d12_heap_byte_size(heap));
      return E_OUTOFMEMORY;
   }

   address = d3d12_resource_gpu_va(d3d12_heap_address(heap), 0);
   resource->type = D3D12DDI_RT_BUFFER;
   resource->desc = desc;
   resource->size = size;
   resource->offset = 0;
   resource->address = address;
   resource->buffer = buffer;
   resource->heap = heap;
   resource->allocation_alignment = D3D12_RESOURCE_PLACEMENT_ALIGNMENT;
   d3d12_resource_link(resource, heap, true);
   d3d12_resource_log_created(dev, resource, true);

   d3d12_log("pfnOpenHeapAndResource: buffer %p opened in heap %p: offset=0, "
             "size=%llu, Width=%llu, Flags=0x%08x, GPU address=0x%016llx, "
             "hAllocation=0x%08x",
             (void *)resource, (void *)heap, (unsigned long long)size,
             (unsigned long long)desc.Width, (unsigned)desc.Flags,
             (unsigned long long)address, (unsigned)d3d12_heap_allocation(heap));
   return S_OK;
}

/* 拆一个已建出的资源。调用方持 d3d12_resource_heap_lock。先从堆的资源链上
 * 摘下，再按类型拆：纹理放后端图像；缓冲没有自己的后端对象（VkBuffer 归堆），
 * 只写销毁行。缓冲拆完是零值。保留资源不在堆的资源链上，也不经这里（它收尾时
 * 拆零页的堆，那把堆取同一把锁），见 d3d12_resource_destroy 的分派。 */
static void
d3d12_resource_destroy_locked(struct d3d12_device *dev,
                              struct d3d12_resource *resource)
{
   /* 放置资源的记录先解除：解除映射要传与建立时相同的参数（值还在记录里），随后
    * 对象被清成零值。与堆一起建出的资源这条记录没有挂上，解除映射不动作。 */
   pan_wddm_umdetw_unmap(&resource->log_rec);

   /* 摘过的链结是空指针：纹理的后端没有销毁入口时对象没有被清成零值，运行时
    * 再拆一次时不重复摘。 */
   if (resource->heap_link.next != NULL)
      list_del(&resource->heap_link);

   /* 纹理的销毁在纹理模块。 */
   if (resource->type != D3D12DDI_RT_BUFFER) {
      d3d12_texture_destroy(dev, resource);
      return;
   }
   d3d12_log("pfnDestroyHeapAndResource: buffer %p destroyed: heap %p, "
             "offset=%llu, size=%llu, GPU address=0x%016llx",
             (void *)resource, (void *)resource->heap,
             (unsigned long long)resource->offset,
             (unsigned long long)resource->size,
             (unsigned long long)resource->address);
   memset(resource, 0, sizeof(*resource));
}

void
d3d12_resource_destroy(D3D12DDI_HDEVICE hDevice, D3D12DDI_HRESOURCE hResource)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_resource *resource;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyHeapAndResource: invalid argument: hDevice is "
                     "NULL, the buffer is not released");
      return;
   }
   if (hResource.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null resource private memory",
                     "pfnDestroyHeapAndResource: invalid argument: "
                     "hResource.pDrvPrivate is NULL, the buffer is not released");
      return;
   }
   resource = (struct d3d12_resource *)hResource.pDrvPrivate;

   /* 保留资源不在堆的资源链上，销毁不需要资源链的锁。它收尾时要拆零页的内嵌堆，
    * 而拆堆会取同一把锁（d3d12_resource_destroy_all_in_heap），持锁进去会死锁，
    * 因此保留资源在取锁之前分派。二维纹理的视图描述指向稀疏图像，要在拆稀疏对象
    * 之前先拆表里的视图。 */
   if (resource->reserved != NULL) {
      if (resource->type != D3D12DDI_RT_BUFFER)
         d3d12_texture_view_table_destroy(dev, &resource->texture.views);
      d3d12_reserved_destroy(dev, resource);
      return;
   }

   /* 是否已建出要在锁里看：没有建出的资源（失败路径上运行时会调本入口），以及
    * 已被堆的拆除入口拆掉、置成零值的资源，这里都不动作。 */
   AcquireSRWLockExclusive(&d3d12_resource_heap_lock);
   if (d3d12_resource_is_created(resource))
      d3d12_resource_destroy_locked(dev, resource);
   ReleaseSRWLockExclusive(&d3d12_resource_heap_lock);
}

void
d3d12_resource_destroy_all_in_heap(D3D12DDI_HDEVICE hDevice,
                                   struct d3d12_heap *heap)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct list_head *list = d3d12_heap_resource_list(heap);

   if (dev == NULL || list == NULL)
      return;

   AcquireSRWLockExclusive(&d3d12_resource_heap_lock);
   list_for_each_entry_safe(struct d3d12_resource, resource, list, heap_link) {
      D3D12_LOG_ONCE("heap destroyed before its resource",
                     "pfnDestroyHeapAndResource: heap %p is destroyed while "
                     "resource %p (ResourceType=%u offset=%llu size=%llu) is "
                     "still in it; the resource is released first, a later "
                     "destroy call for it does nothing",
                     (void *)heap, (void *)resource, (unsigned)resource->type,
                     (unsigned long long)resource->offset,
                     (unsigned long long)resource->size);
      d3d12_resource_destroy_locked(dev, resource);
      /* 纹理的后端没有销毁入口时上一步没有把对象清成零值；堆马上不在了，对象里
       * 的堆指针不能留着。 */
      memset(resource, 0, sizeof(*resource));
   }
   ReleaseSRWLockExclusive(&d3d12_resource_heap_lock);
}

bool
d3d12_resource_is_created(const struct d3d12_resource *resource)
{
   if (resource == NULL)
      return false;

   /* 保留资源没有后端缓冲也没有图像，建出与否看状态指针。 */
   if (resource->reserved != NULL)
      return true;

   switch (resource->type) {
   case D3D12DDI_RT_BUFFER:
      return resource->buffer != NULL;
   case D3D12DDI_RT_TEXTURE1D:
   case D3D12DDI_RT_TEXTURE2D:
   case D3D12DDI_RT_TEXTURE3D:
      return d3d12_texture_is_created(&resource->texture);
   default:
      return false;
   }
}

const D3D12DDIARG_CREATERESOURCE_0109 *
d3d12_resource_desc(const struct d3d12_resource *resource)
{
   return d3d12_resource_is_created(resource) ? &resource->desc : NULL;
}

UINT64
d3d12_resource_size(const struct d3d12_resource *resource)
{
   return resource != NULL ? resource->size : 0;
}

UINT64
d3d12_resource_offset(const struct d3d12_resource *resource)
{
   return resource != NULL ? resource->offset : 0;
}

D3D12DDI_GPU_VIRTUAL_ADDRESS
d3d12_resource_address(const struct d3d12_resource *resource)
{
   return resource != NULL ? resource->address : 0;
}

D3DKMT_HANDLE
d3d12_resource_allocation(const struct d3d12_resource *resource)
{
   return d3d12_resource_is_created(resource)
             ? d3d12_heap_allocation(resource->heap)
             : 0;
}

struct d3d12_heap *
d3d12_resource_heap(const struct d3d12_resource *resource)
{
   return d3d12_resource_is_created(resource) ? resource->heap : NULL;
}

void *
d3d12_resource_backend_buffer(const struct d3d12_resource *resource,
                              uint64_t *out_offset)
{
   void *buffer =
      d3d12_resource_is_created(resource) ? resource->buffer : NULL;

   if (out_offset != NULL)
      *out_offset = buffer != NULL ? resource->offset : 0;
   return buffer;
}

/* ---- 五个资源查询 --------------------------------------------------------- */

/* 描述是不是保留（平铺）资源的二维纹理：保留资源的描述用
 * D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE（运行时在建资源入口改写为未指定，
 * 开发板实测；分配信息入口仍交 64 KiB 平铺）。本驱动的纹理规则拒收正常纹理的
 * 两种 64 KiB 平铺布局，所以分配信息入口收到带这种布局的非缓冲描述时，它只能
 * 来自保留资源。保留缓冲的描述是行主序，与普通缓冲分不开，按普通缓冲回答。
 * 两类保留资源都没有分配，分配信息按 0 字节、64 KiB 对齐、布局照描述回答。 */
static bool
d3d12_resource_desc_reserved_texture(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc)
{
   return desc != NULL && desc->ResourceType != D3D12DDI_RT_BUFFER &&
          desc->Layout == D3D12DDI_TL_64KB_TILE_UNDEFINED_SWIZZLE;
}

/* 保留资源没有分配时的答复：0 字节、64 KiB 对齐、布局照描述。保留资源只有虚拟
 * 地址、没有后备存储 [参考: ext-src/ms-sdk-api-d3d12/sdk-api-src/content/d3d12/
 * nf-d3d12-id3d12device-createreservedresource.md:106]；打包 mip 的口径由驱动的
 * pfnGetMipPacking 与运行时的 GetResourceTiling 回答，GetResourceAllocationInfo
 * 不用来问它 [参考: ext-src/ms-sdk-api-d3d12/sdk-api-src/content/d3d12/
 * nf-d3d12-id3d12device-getresourceallocationinfo(uint_uint_constd3d12_resource_desc).md:84-86]。 */
static void
d3d12_resource_allocation_info_reserved(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   d3d12_resource_allocation_info_init(info);
   info->ResourceDataSize = 0;
   info->ResourceDataAlignment = D3D12_RESOURCE_PLACEMENT_ALIGNMENT;
   info->Layout = desc->Layout;
}

/* 缓冲分配信息的答复行：进程里第一次写成关键行，之后只在详细开关打开时写。
 * 行里是描述的 Width、写给运行时的各个字段，以及运行时照这份回答会合成出的
 * 大小（d3d12_resource_allocation_info_api_size，对齐下限取 0）。开发板上据它
 * 核对驱动的回答与应用经 GetResourceAllocationInfo 看到的大小、建堆时交下的
 * ByteSize 是否相同（模块文档 reference.md 的"日志行"）。 */
static void
d3d12_resource_log_allocation_info(
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   const D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   static const char fmt[] =
      "pfnCheckResourceAllocationInfo: buffer Width=%llu -> "
      "ResourceDataSize=%llu ResourceDataAlignment=%u "
      "AdditionalDataHeaderAlignment=%u AdditionalDataAlignment=%u Layout=%u, "
      "runtime SizeInBytes=%llu";
   unsigned long long runtime_size =
      d3d12_resource_allocation_info_api_size(info, 0, NULL);

   d3d12_log_first("pfnCheckResourceAllocationInfo", "buffer answer", fmt,
                   (unsigned long long)desc->Width,
                   (unsigned long long)info->ResourceDataSize,
                   (unsigned)info->ResourceDataAlignment,
                   (unsigned)info->AdditionalDataHeaderAlignment,
                   (unsigned)info->AdditionalDataAlignment,
                   (unsigned)info->Layout, runtime_size);
}

/* 缓冲地址的答复行：进程里第一次写成关键行，之后只在详细开关打开时写。应用经
 * GetGPUVirtualAddress 读到的地址只来自本入口的返回值，运行时在建资源时调用
 * 一次并存下；它判定某块缓冲不能被 GPU 按地址访问时不调本入口，把地址记成 0
 * （模块文档 memory/buffers/design.md 的"地址怎样交给运行时"）。开发板上据这
 * 一行分辨"运行时没有问"与"驱动答了 0"。 */
static void
d3d12_resource_log_virtual_address(const struct d3d12_resource *resource)
{
   static const char fmt[] =
      "pfnCheckResourceVirtualAddress: buffer %p in heap %p offset=%llu -> "
      "GPU address=0x%016llx";

   d3d12_log_first("pfnCheckResourceVirtualAddress", "buffer answer", fmt,
                   (const void *)resource, (void *)resource->heap,
                   (unsigned long long)resource->offset,
                   (unsigned long long)resource->address);
}

D3D12DDI_GPU_VIRTUAL_ADDRESS APIENTRY
d3d12_resource_check_virtual_address(D3D12DDI_HDEVICE hDevice,
                                     D3D12DDI_HRESOURCE hResource)
{
   struct d3d12_resource *resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;

   (void)hDevice;

   if (hResource.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null resource private memory",
                     "pfnCheckResourceVirtualAddress: invalid argument: "
                     "hResource.pDrvPrivate is NULL, return 0");
      return 0;
   }
   resource = (struct d3d12_resource *)hResource.pDrvPrivate;
   desc = d3d12_resource_desc(resource);
   if (desc == NULL) {
      D3D12_LOG_ONCE("resource not created",
                     "pfnCheckResourceVirtualAddress: resource %p is not a "
                     "created resource, return 0",
                     (void *)resource);
      return 0;
   }
   if (desc->ResourceType != D3D12DDI_RT_BUFFER) {
      /* 纹理在 D3D12 里没有可用的 GPU 虚拟地址，回 0 不算拒绝，不写原因。 */
      return 0;
   }
   d3d12_resource_log_virtual_address(resource);
   return d3d12_resource_address(resource);
}

void APIENTRY
d3d12_resource_check_allocation_info(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATERESOURCE_0109 *desc,
   D3D12DDI_RESOURCE_OPTIMIZATION_FLAGS flags,
   UINT32 alignment_restriction, UINT visible_node_mask,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_resource_rules_error err;

   (void)visible_node_mask;

   if (info == NULL) {
      D3D12_LOG_ONCE("null allocation info",
                     "pfnCheckResourceAllocationInfo: invalid argument: pInfo "
                     "is NULL, no allocation info is written");
      return;
   }
   /* 每个分支都从同一份初值出发：无法给出的分支只改 ResourceDataSize，两个
    * 附加数据对齐仍是 1。 */
   d3d12_resource_allocation_info_unsupported(info);

   if (desc == NULL) {
      D3D12_LOG_ONCE("null resource desc",
                     "pfnCheckResourceAllocationInfo: invalid argument: "
                     "pResourceDesc is NULL, ResourceDataSize is written as "
                     "UINT64_MAX (0xffffffffffffffff)");
      return;
   }
   /* 交换链缓冲的分配信息按可显示计划回答（优化标志带 PRIMARY 且描述可显示
    * 时）；其余情况（含带这一位而描述不可显示）按下面的规则回答，与加入可显示
    * 资源之前逐字节相同。 */
   if (d3d12_displayable_check_allocation_info(dev, desc, flags,
                                               alignment_restriction, info))
      return;
   if (desc->ResourceType != D3D12DDI_RT_BUFFER) {
      /* 保留（平铺）纹理没有分配：分配信息按 0 字节、64 KiB 对齐回答，并写一行
       * 原因说明这块回答的来历。其余纹理的分配信息按布局模块的规则合成。 */
      if (d3d12_resource_desc_reserved_texture(desc)) {
         d3d12_resource_allocation_info_reserved(desc, info);
         d3d12_log_once("pfnCheckResourceAllocationInfo",
                        "reserved resource has no allocation",
                        "pfnCheckResourceAllocationInfo: reserved (tiled) "
                        "texture desc: ResourceType=%u Width=%llu Height=%u "
                        "MipLevels=%u Format=%u Layout=%u has no allocation, "
                        "ResourceDataSize=0 and ResourceDataAlignment=%u are "
                        "written (packed mip properties come from "
                        "pfnGetMipPacking and GetResourceTiling)",
                        (unsigned)desc->ResourceType,
                        (unsigned long long)desc->Width, desc->Height,
                        (unsigned)desc->MipLevels, (unsigned)desc->Format,
                        (unsigned)desc->Layout,
                        (unsigned)info->ResourceDataAlignment);
         return;
      }
      /* 纹理的分配信息按布局模块的规则合成（每种放置方式各查询一次后端）。 */
      d3d12_texture_check_allocation_info(dev, desc, alignment_restriction,
                                          info);
      return;
   }
   if (!d3d12_resource_buffer_desc_valid(desc, &err)) {
      D3D12_LOG_ONCE(err.field,
                     "pfnCheckResourceAllocationInfo: buffer desc rejected: "
                     "%s=%llu (%s), ResourceDataSize is written as UINT64_MAX "
                     "(0xffffffffffffffff)",
                     err.field, err.value, err.reason);
      return;
   }

   d3d12_resource_allocation_info(desc, alignment_restriction, info);
   /* 收紧的缓冲只有 AlignmentRestriction 不是 2 的幂时才答不出：运行时按对齐
    * 取整合成大小，0 与非 2 的幂算不出可用的堆。写出对象（Width、Flags）与限制
    * 的取值，同一原因只写第一次；答复行不再写（它的 runtime SizeInBytes 是
    * UINT64_MAX，没有用处）。 */
   if (info->ResourceDataSize == D3D12_RESOURCE_ALLOCATION_INFO_UNSUPPORTED &&
       d3d12_resource_rules_tight(desc)) {
      D3D12_LOG_ONCE("tight buffer alignment restriction",
                     "pfnCheckResourceAllocationInfo: buffer allocation info "
                     "rejected: AlignmentRestriction=%u is not a power of two "
                     "(0 fails this check too), Width=%llu Flags=0x%08x, "
                     "the runtime cannot synthesize a heap for this alignment, "
                     "ResourceDataSize is written as UINT64_MAX "
                     "(0xffffffffffffffff)",
                     (unsigned)alignment_restriction,
                     (unsigned long long)desc->Width, (unsigned)desc->Flags);
      return;
   }
   d3d12_resource_log_allocation_info(desc, info);
}

void APIENTRY
d3d12_resource_check_existing_allocation_info(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_HRESOURCE hResource,
   D3D12DDI_RESOURCE_ALLOCATION_INFO_0022 *info)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_resource *resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;

   if (info == NULL) {
      D3D12_LOG_ONCE("null allocation info",
                     "pfnCheckExistingResourceAllocationInfo: invalid argument: "
                     "pInfo is NULL, no allocation info is written");
      return;
   }
   /* 与描述版同一份初值：无法给出的分支只改 ResourceDataSize。 */
   d3d12_resource_allocation_info_unsupported(info);

   if (hResource.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null resource private memory",
                     "pfnCheckExistingResourceAllocationInfo: invalid "
                     "argument: hResource.pDrvPrivate is NULL, "
                     "ResourceDataSize is written as UINT64_MAX "
                     "(0xffffffffffffffff)");
      return;
   }
   resource = (struct d3d12_resource *)hResource.pDrvPrivate;
   desc = d3d12_resource_desc(resource);
   if (desc == NULL) {
      D3D12_LOG_ONCE("resource not created",
                     "pfnCheckExistingResourceAllocationInfo: resource %p is "
                     "not a created resource, ResourceDataSize is written as "
                     "UINT64_MAX (0xffffffffffffffff)",
                     (void *)resource);
      return;
   }
   if (d3d12_reserved_is(resource)) {
      /* 保留资源没有分配（缓冲与纹理都一样）：回复 0 字节、64 KiB 对齐。 */
      d3d12_resource_allocation_info_reserved(desc, info);
      d3d12_log_once("pfnCheckExistingResourceAllocationInfo",
                     "reserved resource has no allocation",
                     "pfnCheckExistingResourceAllocationInfo: reserved (tiled) "
                     "resource %p: ResourceType=%u Width=%llu Format=%u Layout=%u "
                     "has no allocation, ResourceDataSize=0 and "
                     "ResourceDataAlignment=%u are written",
                     (void *)resource, (unsigned)desc->ResourceType,
                     (unsigned long long)desc->Width, (unsigned)desc->Format,
                     (unsigned)desc->Layout,
                     (unsigned)info->ResourceDataAlignment);
      return;
   }
   if (desc->ResourceType != D3D12DDI_RT_BUFFER) {
      /* 纹理的分配信息按建立时记下的布局、大小与对齐回答。 */
      d3d12_texture_check_existing_allocation_info(dev, resource, info);
      return;
   }

   d3d12_resource_allocation_info(desc, resource->allocation_alignment, info);
}

void APIENTRY
d3d12_resource_check_subresource_info(D3D12DDI_HDEVICE hDevice,
                                      D3D12DDI_HRESOURCE hResource,
                                      UINT subresource,
                                      D3D12DDI_SUBRESOURCE_INFO *info)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_resource *resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;

   if (info == NULL) {
      D3D12_LOG_ONCE("null subresource info",
                     "pfnCheckSubresourceInfo: invalid argument: pInfo is "
                     "NULL, no subresource info is written");
      return;
   }
   memset(info, 0, sizeof(*info));

   if (hResource.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null resource private memory",
                     "pfnCheckSubresourceInfo: invalid argument: "
                     "hResource.pDrvPrivate is NULL, Subresource=%u, "
                     "subresource info is written as 0",
                     (unsigned)subresource);
      return;
   }
   resource = (struct d3d12_resource *)hResource.pDrvPrivate;
   desc = d3d12_resource_desc(resource);
   if (desc == NULL) {
      D3D12_LOG_ONCE("resource not created",
                     "pfnCheckSubresourceInfo: resource %p is not a created "
                     "resource, Subresource=%u, subresource info is written as "
                     "0",
                     (void *)resource, (unsigned)subresource);
      return;
   }
   if (desc->ResourceType != D3D12DDI_RT_BUFFER) {
      /* 纹理的子资源信息按布局类别回答（下标拆成平面、mip 与层）。 */
      d3d12_texture_check_subresource_info(dev, resource, subresource, info);
      return;
   }
   if (subresource != 0) {
      D3D12_LOG_ONCE("subresource out of range",
                     "pfnCheckSubresourceInfo: resource %p: Subresource=%u "
                     "(a buffer has only subresource 0), subresource info is "
                     "written as 0",
                     (void *)resource, (unsigned)subresource);
      return;
   }
}

D3DKMT_HANDLE APIENTRY
d3d12_resource_check_allocation_handle(D3D12DDI_HDEVICE hDevice,
                                       D3D12DDI_HRESOURCE hResource)
{
   struct d3d12_resource *resource;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;

   (void)hDevice;

   if (hResource.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null resource private memory",
                     "pfnCheckResourceAllocationHandle: invalid argument: "
                     "hResource.pDrvPrivate is NULL, return 0");
      return 0;
   }
   resource = (struct d3d12_resource *)hResource.pDrvPrivate;
   desc = d3d12_resource_desc(resource);
   if (desc == NULL) {
      D3D12_LOG_ONCE("resource not created",
                     "pfnCheckResourceAllocationHandle: resource %p is not a "
                     "created resource, return 0",
                     (void *)resource);
      return 0;
   }

   /* 缓冲与纹理的分配句柄都取所在堆的（显存归堆，资源不持有分配）。 */
   return d3d12_resource_allocation(resource);
}
