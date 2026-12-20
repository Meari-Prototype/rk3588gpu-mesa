/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 应用级驻留、逐出、让出与收回的实现（模块文档 rk3588gpu-win/docs/d3d12/memory/residency/
 * 与 rk3588gpu-win/docs/d3d12/memory/offer-reclaim/）。
 *
 * 运行时经 pfnMakeResident、pfnEvict、pfnOfferResources 与 pfnReclaimResources
 * 交下来的是 D3D12 对象的句柄，核心层只认分配句柄。四个入口按同一个次序做：
 * 核对参数 → 把对象换算成分配（d3d12_residency_resolve，一遍查表）→ 换算出的
 * 分配数为 0 时按"没有对象"返回 → 核对核心层回调与后端 → 调核心层回调。这与
 * 微软示例驱动的做法相同：一遍 switch 换算，makeResidentCount 为 0 时把栅栏值与
 * 等待位写 0、不调回调
 * [参考: ext-src/graphics-driver-samples/compute-only-sample/cosumd12/CosUmd12DeviceDDI.cpp:813-885]。
 * "只有没有分配的对象时不依赖回调与后端是否存在"由"分配数为 0 先返回"自然得到。
 *
 * 每种对象类型怎样换算写在 d3d12_residency_types 一张表里，两列分别用于驻留与
 * 逐出、让出与收回：
 *   - 堆取自身的分配；缓冲与纹理资源取所在堆的分配（资源不持有分配）。保留
 *     （平铺）资源没有分配，它的块的驻留由映到的堆决定：四个入口跳过并写一行
 *     原因、返回成功，不交给核心层。
 *   - 着色器可见的描述符堆在驻留与逐出时取内嵌堆的分配，CPU 侧堆、RTV 与 DSV
 *     没有内嵌堆，跳过。让出与收回不交出任何描述符堆：着色器可见堆一直映射着
 *     供描述符写入，按有映射的堆拒绝会让整批失败，而不让出是合法结果；每台设备
 *     第一次跳过时写一行，其后只计数。
 *   - 栅栏没有分配。查询堆、命令分配器（0040 版起的命令池）、管线状态与命令签名
 *     背后要么没有分配，要么是 kmod 的内部分配（第一次映射时经设备回调表驻留，
 *     模块文档 rk3588gpu-win/docs/d3d12/backend/transport/），本模块拿不到可交给核心层的分配
 *     句柄，四个入口都跳过，收回时丢弃结果写 FALSE。vkd3d-proton 的驻留同样只处理
 *     堆与资源、其余对象不报错 [参考: ext-src/vkd3d-proton/libs/vkd3d/device.c:7041-7066]。
 *   - 视频对象也是 ID3D12Pageable，运行时建出之后对它调一次驻留（D3D12 的
 *     ID3D12Device::MakeResident 收视频解码器、解码器堆、编码器、编码器堆、视频
 *     处理器、运动估计器与其堆）。解码器与编码器只存配置，名下没有分配；解码器堆
 *     与编码器堆拥有若干内部块（解码器堆的紧凑参考面、编码器堆的输入副本面与两块
 *     暂存），驻留与逐出把其中可枚举的块的分配交给核心层，还没有建块的对象按 0 个
 *     分配成功；解码器堆作业槽的码流块由公共层持有、枚举不到，与没有对象实现的
 *     视频处理器、运动估计器、运动矢量堆一样按栅栏的口径跳过。让出与收回不收视频
 *     对象：内部块的 CPU 映射常驻，按有映射的堆拒绝会让整批失败，而不让出是合法
 *     结果（与描述符堆同一后果）。
 *   - 表外的类型（命令队列、命令列表与尚未实现的对象）、空句柄、没建出的对象写
 *     对象序号、类型与句柄，返回 E_INVALIDARG。
 * 同一个分配可能经不同对象出现多次（同一个堆重复列出，或资源与它的堆一起列出），
 * 换算时按分配句柄去重，只交一次。
 *
 * 四个入口都直调运行时的核心层回调，不经 kmod 传输：应用级驻留与逐出属于运行时
 * 的分页队列。pfnMakeResidentCb 与 pfnReclaimAllocations2Cb 的第二参是
 * pRTPagingQueue[0]，D3DDDI_MAKERESIDENT.hPagingQueue 填 0；分页栅栏值按 WaitMask
 * 交还运行时，驱动不另等。0109 版设备核心表没有驻留优先级项，运行时也不给每个
 * 对象的优先级，因此 PriorityList 填 NULL，与参考实现一致。kmod 自己的首次映射
 * 驻留走设备回调表，是另一套分页队列（模块文档 memory-interop/）。
 *
 * 让出与收回另改 kmod 一侧的 BO 状态：让出先把 BO 记为已让出再调核心层（核心层
 * 调用期间引用这些分配的提交必须被 kmod 拒绝），核心层失败时把这次刚让出的 BO
 * 恢复；收回在核心层受理之后逐个清已让出位，某个堆清不掉时其余的仍然清，最后回
 * E_FAIL 并写出失败的个数与第一个失败的堆。
 *
 * 日志：同一原因只写第一次，之后计数；四个入口的原因按入口名分开登记。
 *
 * 文档：D12-MEM-RES
 */

#include "d3d12_residency.h"

#include <stdint.h>
#include <string.h>

#include "d3d12_descriptor_heap.h"
#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_reserved.h"
#include "d3d12_resource.h"
#include "d3d12_video_dec.h"
#include "d3d12_video_enc.h"

/* ---- 对象类型表 ------------------------------------------------------------ */

/* 一种对象类型在一个入口里怎样换算。 */
enum d3d12_residency_rule {
   /* 表外的类型：写原因并返回 E_INVALIDARG。表里不写这一项，查不到即是它。 */
   D3D12_RESIDENCY_REJECT = 0,
   /* 堆：取自身的分配。 */
   D3D12_RESIDENCY_HEAP,
   /* 缓冲或纹理资源：取所在堆的分配。 */
   D3D12_RESIDENCY_RESOURCE,
   /* 描述符堆：取内嵌堆的分配，没有内嵌堆时跳过。 */
   D3D12_RESIDENCY_DESCRIPTOR_HEAP,
   /* 描述符堆不让出：跳过，每台设备第一次写一行。 */
   D3D12_RESIDENCY_NOT_OFFERED,
   /* 背后没有可交给核心层的分配：跳过，不解引用句柄。 */
   D3D12_RESIDENCY_SKIP,
   /* 视频对象：核建出标记后取名下可枚举的内部块的分配，可能为 0 个（解码器与
    * 编码器名下没有块）。 */
   D3D12_RESIDENCY_VIDEO,
};

struct d3d12_residency_type {
   D3D12DDI_HANDLETYPE type;
   /* 只用于日志。 */
   const char *name;
   /* 驻留与逐出。 */
   enum d3d12_residency_rule resident;
   /* 让出与收回。 */
   enum d3d12_residency_rule offer;
};

static const struct d3d12_residency_type d3d12_residency_types[] = {
   { D3D12DDI_HT_HEAP, "heap", D3D12_RESIDENCY_HEAP, D3D12_RESIDENCY_HEAP },
   { D3D12DDI_HT_0012_RESOURCE, "resource", D3D12_RESIDENCY_RESOURCE,
     D3D12_RESIDENCY_RESOURCE },
   { D3D12DDI_HT_DESCRIPTOR_HEAP, "descriptor heap",
     D3D12_RESIDENCY_DESCRIPTOR_HEAP, D3D12_RESIDENCY_NOT_OFFERED },
   { D3D12DDI_HT_FENCE, "fence", D3D12_RESIDENCY_SKIP, D3D12_RESIDENCY_SKIP },
   { D3D12DDI_HT_QUERY_HEAP, "query heap", D3D12_RESIDENCY_SKIP,
     D3D12_RESIDENCY_SKIP },
   { D3D12DDI_HT_COMMAND_ALLOCATOR, "command allocator", D3D12_RESIDENCY_SKIP,
     D3D12_RESIDENCY_SKIP },
   { D3D12DDI_HT_0040_COMMAND_POOL, "command pool", D3D12_RESIDENCY_SKIP,
     D3D12_RESIDENCY_SKIP },
   { D3D12DDI_HT_PIPELINE_STATE, "pipeline state", D3D12_RESIDENCY_SKIP,
     D3D12_RESIDENCY_SKIP },
   { D3D12DDI_HT_COMMAND_SIGNATURE, "command signature", D3D12_RESIDENCY_SKIP,
     D3D12_RESIDENCY_SKIP },
   /* 视频对象：运行时建出之后对它调一次驻留。解码器堆与编码器堆在驻留与逐出
    * 交出名下可枚举的内部块，让出与收回跳过（块的 CPU 映射常驻）；解码器与
    * 编码器名下没有块；本驱动还没有对象实现的三个种类按 SKIP 跳过、不解引用
    * 句柄（对象无法创建来就不会被传进来）。视频扩展命令是命令、不是可分页对象，
    * 不在表里，照表外拒绝。 */
   { D3D12DDI_HT_0020_VIDEO_DECODER, "video decoder", D3D12_RESIDENCY_VIDEO,
     D3D12_RESIDENCY_SKIP },
   { D3D12DDI_HT_0020_VIDEO_PROCESSOR, "video processor", D3D12_RESIDENCY_SKIP,
     D3D12_RESIDENCY_SKIP },
   { D3D12DDI_HT_0032_VIDEO_DECODER_HEAP, "video decoder heap",
     D3D12_RESIDENCY_VIDEO, D3D12_RESIDENCY_SKIP },
   { D3D12DDI_HT_0053_VIDEO_MOTION_ESTIMATOR, "video motion estimator",
     D3D12_RESIDENCY_SKIP, D3D12_RESIDENCY_SKIP },
   { D3D12DDI_HT_0053_VIDEO_MOTION_VECTOR_HEAP, "video motion vector heap",
     D3D12_RESIDENCY_SKIP, D3D12_RESIDENCY_SKIP },
   { D3D12DDI_HT_0080_VIDEO_ENCODER, "video encoder", D3D12_RESIDENCY_VIDEO,
     D3D12_RESIDENCY_SKIP },
   { D3D12DDI_HT_0080_VIDEO_ENCODER_HEAP, "video encoder heap",
     D3D12_RESIDENCY_VIDEO, D3D12_RESIDENCY_SKIP },
};

/* 查表；表外的类型返回 NULL。 */
static const struct d3d12_residency_type *
d3d12_residency_type_find(D3D12DDI_HANDLETYPE type)
{
   size_t i;

   for (i = 0; i < sizeof(d3d12_residency_types) /
                      sizeof(d3d12_residency_types[0]);
        i++) {
      if (d3d12_residency_types[i].type == type)
         return &d3d12_residency_types[i];
   }
   return NULL;
}

/* 对象没有落在去重后的任何一项（跳过的对象）时，槽位写这个值。 */
#define D3D12_RESIDENCY_NO_SLOT ((UINT)-1)

/* ---- 描述符堆"不让出"的每设备第一次 -------------------------------------- */

/* 每台设备的"描述符堆不让出"只写第一次：标志是设备对象的
 * log_dheap_not_offered，由 0 改 1 成功的那次写。设备为空时照写。 */
static int
d3d12_residency_claim_offer_log(struct d3d12_device *dev)
{
   if (dev == NULL)
      return 1;
   return InterlockedCompareExchange(&dev->log_dheap_not_offered, 1, 0) == 0;
}

/* 让出与收回跳过描述符堆时调用。每台设备第一次写出整行，其后只计数。 */
static void
d3d12_residency_note_not_offered(struct d3d12_device *dev, const char *entry,
                                 void *heap)
{
   (void)d3d12_log_count(entry, "descriptor heap not offered");
   if (!d3d12_residency_claim_offer_log(dev))
      return;
   d3d12_log("descriptor heap %p is not offered (it stays mapped for "
             "descriptor writes)",
             heap);
}

/* ---- 一批对象的换算 -------------------------------------------------------- */

/* 一批对象换算的结果：去重后的分配句柄与每个分配背后的堆（让出与收回改堆的
 * 已让出标记与查映射计数；驻留与逐出不用，描述符堆一项为空）、每个对象落在去重
 * 后的第几项、核心层收回回调逐分配写出的丢弃结果，以及让出时"这次刚让出"的
 * 标志。一块分配、一次释放；释放时只认 base，其余指针都在块内。 */
struct d3d12_residency_batch {
   void *base;
   D3DKMT_HANDLE *allocations;
   struct d3d12_heap **heaps;
   UINT *slots;
   BOOL *discarded;
   bool *newly_offered;
   UINT count;
   /* 数组的项数：对象数加视频堆对象名下数出来的内部块数。 */
   UINT capacity;
};

static void
d3d12_residency_batch_free(struct d3d12_residency_batch *batch)
{
   if (batch->base != NULL)
      HeapFree(GetProcessHeap(), 0, batch->base);
   memset(batch, 0, sizeof(*batch));
}

/* 把一个分配按去重收进 batch，回它的槽位。数组已满（视频堆对象名下的块在数与收
 * 两遍之间新建出来的多出项）时返回 D3D12_RESIDENCY_NO_SLOT：那一块不进这次请求，
 * 它建出时已经驻留，跳过不改变驻留状态。 */
static UINT
d3d12_residency_batch_push(struct d3d12_residency_batch *batch,
                           D3DKMT_HANDLE allocation, struct d3d12_heap *heap)
{
   UINT j;

   for (j = 0; j < batch->count; j++) {
      if (batch->allocations[j] == allocation)
         return j;
   }
   if (j >= batch->capacity)
      return D3D12_RESIDENCY_NO_SLOT;
   batch->allocations[j] = allocation;
   batch->heaps[j] = heap;
   batch->newly_offered[j] = false;
   batch->count++;
   return j;
}

/* 按 NumObjects 加视频堆对象名下的块数分配上面的数组。两者都为 0 时什么也不
 * 分配、返回 S_OK；字节数溢出或内存不足时写出入口名与对象数，返回 E_OUTOFMEMORY。 */
static HRESULT
d3d12_residency_batch_alloc(const char *entry, UINT num_objects, UINT extra,
                            struct d3d12_residency_batch *batch)
{
   const size_t per_object = sizeof(D3DKMT_HANDLE) +
                             sizeof(struct d3d12_heap *) + sizeof(UINT) +
                             sizeof(BOOL) + sizeof(bool);
   UINT64 n = (UINT64)num_objects + extra;
   char *base;

   memset(batch, 0, sizeof(*batch));
   if (n == 0)
      return S_OK;

   if (n > SIZE_MAX / per_object) {
      d3d12_log_once(entry, "object count overflows",
                     "%s: invalid argument: NumObjects=%u does not fit the "
                     "object arrays, return E_OUTOFMEMORY (0x8007000e)",
                     entry, num_objects);
      return E_OUTOFMEMORY;
   }
   batch->capacity = (UINT)n;
   base = (char *)HeapAlloc(GetProcessHeap(), 0, (size_t)n * per_object);
   if (base == NULL) {
      d3d12_log_once(entry, "object arrays",
                     "%s: out of memory: HeapAlloc failed for NumObjects=%u "
                     "(%zu bytes), return E_OUTOFMEMORY (0x8007000e)",
                     entry, num_objects, (size_t)n * per_object);
      return E_OUTOFMEMORY;
   }

   /* 按对齐要求从大到小排：指针、句柄与 UINT、BOOL、bool。 */
   batch->base = base;
   batch->heaps = (struct d3d12_heap **)base;
   batch->allocations =
      (D3DKMT_HANDLE *)(base + (size_t)n * sizeof(struct d3d12_heap *));
   batch->slots = (UINT *)((char *)batch->allocations +
                           (size_t)n * sizeof(D3DKMT_HANDLE));
   batch->discarded = (BOOL *)((char *)batch->slots + (size_t)n * sizeof(UINT));
   batch->newly_offered =
      (bool *)((char *)batch->discarded + (size_t)n * sizeof(BOOL));
   return S_OK;
}

/* 写一行对象被拒的原因并返回 E_INVALIDARG。 */
static HRESULT
d3d12_residency_reject(const char *entry, const char *key, UINT index,
                       const D3D12DDI_HANDLE_AND_TYPE *object,
                       const char *type_name, const char *reason)
{
   d3d12_log_once(entry, key,
                  "%s: invalid argument: object %u Type=%u (%s) handle=%p %s, "
                  "return E_INVALIDARG (0x80070057)",
                  entry, index, (unsigned)object->Type, type_name,
                  object->Handle, reason);
   return E_INVALIDARG;
}

/* ---- 视频对象名下的内部块 -------------------------------------------------- */

/* 一块内部块的分配句柄：块还没有建出或分配不在时返回 0。 */
static D3DKMT_HANDLE
d3d12_residency_video_block_allocation(const struct d3d12_heap *heap)
{
   return heap != NULL ? d3d12_heap_allocation(heap) : 0;
}

/* 视频堆对象名下已建出、可枚举的内部块个数：解码器堆的紧凑参考面表（一项一块，
 * 还没有用作 CurrPic 的项为空）、编码器堆的三块内部块（HEVC 的 POC 类型 2 暂存
 * 是空块）。其余视频对象名下没有块；对象为空或没有建出时返回 0。 */
static UINT
d3d12_residency_video_block_count(const D3D12DDI_HANDLE_AND_TYPE *object)
{
   UINT count = 0;

   if (object->Handle == NULL)
      return 0;
   if (object->Type == D3D12DDI_HT_0032_VIDEO_DECODER_HEAP) {
      const struct d3d12_video_decoder_heap *heap =
         (const struct d3d12_video_decoder_heap *)object->Handle;
      const struct d3d12_video_dec_block *table;
      uint32_t i;

      if (heap->magic != D3D12_VIDEO_DECODER_HEAP_MAGIC)
         return 0;
      table = d3d12_video_dec_heap_surfaces(
         (struct d3d12_video_decoder_heap *)heap);
      if (table == NULL)
         return 0;
      for (i = 0; i < (uint32_t)D3D12_VIDEO_DEC_SURFACE_COUNT; i++) {
         if (d3d12_residency_video_block_allocation(table[i].heap) != 0)
            count++;
      }
   } else if (object->Type == D3D12DDI_HT_0080_VIDEO_ENCODER_HEAP) {
      const struct d3d12_video_enc_heap *heap =
         (const struct d3d12_video_enc_heap *)object->Handle;
      const struct d3d12_video_enc_block *blocks[3];
      unsigned i;

      if (!d3d12_video_enc_heap_is_created(heap))
         return 0;
      blocks[0] = d3d12_video_enc_heap_input_block(heap);
      blocks[1] = d3d12_video_enc_heap_poc2_block(heap);
      blocks[2] = d3d12_video_enc_heap_meta_block(heap);
      for (i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
         if (blocks[i] != NULL &&
             d3d12_residency_video_block_allocation(
                (const struct d3d12_heap *)blocks[i]->h_heap.pDrvPrivate) != 0)
            count++;
      }
   }
   return count;
}

/* 把视频堆对象名下内部块的分配逐个收进 batch。堆一项留空（驻留与逐出不改块的
 * 标记，视频对象在让出与收回按 SKIP 跳过）。 */
static void
d3d12_residency_video_blocks_push(const D3D12DDI_HANDLE_AND_TYPE *object,
                                  struct d3d12_residency_batch *batch)
{
   if (object->Type == D3D12DDI_HT_0032_VIDEO_DECODER_HEAP) {
      struct d3d12_video_dec_block *table =
         d3d12_video_dec_heap_surfaces(
            (struct d3d12_video_decoder_heap *)object->Handle);
      uint32_t i;

      if (table == NULL)
         return;
      for (i = 0; i < (uint32_t)D3D12_VIDEO_DEC_SURFACE_COUNT; i++) {
         D3DKMT_HANDLE allocation =
            d3d12_residency_video_block_allocation(table[i].heap);

         if (allocation != 0)
            d3d12_residency_batch_push(batch, allocation, NULL);
      }
   } else if (object->Type == D3D12DDI_HT_0080_VIDEO_ENCODER_HEAP) {
      const struct d3d12_video_enc_heap *heap =
         (const struct d3d12_video_enc_heap *)object->Handle;
      const struct d3d12_video_enc_block *blocks[3];
      unsigned i;

      blocks[0] = d3d12_video_enc_heap_input_block(heap);
      blocks[1] = d3d12_video_enc_heap_poc2_block(heap);
      blocks[2] = d3d12_video_enc_heap_meta_block(heap);
      for (i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
         D3DKMT_HANDLE allocation;

         if (blocks[i] == NULL)
            continue;
         allocation = d3d12_residency_video_block_allocation(
            (const struct d3d12_heap *)blocks[i]->h_heap.pDrvPrivate);
         if (allocation != 0)
            d3d12_residency_batch_push(batch, allocation, NULL);
      }
   }
}

/* 视频对象的换算：先核建出标记（魔数，与堆、资源同一口径），再把名下可枚举的
 * 内部块收进 batch。解码器与编码器名下没有块，按 0 个分配成功。还没有建块的
 * 对象（解码器堆在第一次执行前）与枚举不到的块（解码器堆作业槽的码流块由公共
 * 层持有）同样按 0 个分配成功：这些块是建出即驻留的 kmod 分配（模块文档
 * rk3588gpu-win/docs/d3d12/backend/transport/），运行时只要求入口成功且之后使用时内存在。
 * *out_slot 写 NO_SLOT：视频堆对象落在多个分配上，槽位只对"一个对象一个分配"
 * 的换算有意义（让出与收回按对象查槽位，视频对象在这两个入口按 SKIP 跳过）。 */
static HRESULT
d3d12_residency_video_object(const char *entry, UINT index,
                             const D3D12DDI_HANDLE_AND_TYPE *object,
                             const char *type_name,
                             struct d3d12_residency_batch *batch,
                             UINT *out_slot)
{
   *out_slot = D3D12_RESIDENCY_NO_SLOT;

   switch (object->Type) {
   case D3D12DDI_HT_0020_VIDEO_DECODER:
      if (((const struct d3d12_video_decoder *)object->Handle)->magic !=
          D3D12_VIDEO_DECODER_MAGIC)
         return d3d12_residency_reject(entry, "video decoder not created",
                                       index, object, type_name,
                                       "has not been created");
      break;
   case D3D12DDI_HT_0032_VIDEO_DECODER_HEAP:
      if (((const struct d3d12_video_decoder_heap *)object->Handle)->magic !=
          D3D12_VIDEO_DECODER_HEAP_MAGIC)
         return d3d12_residency_reject(entry, "video decoder heap not created",
                                       index, object, type_name,
                                       "has not been created");
      break;
   case D3D12DDI_HT_0080_VIDEO_ENCODER:
      if (!d3d12_video_enc_is_created(
             (const struct d3d12_video_enc *)object->Handle))
         return d3d12_residency_reject(entry, "video encoder not created",
                                       index, object, type_name,
                                       "has not been created");
      break;
   case D3D12DDI_HT_0080_VIDEO_ENCODER_HEAP:
      if (!d3d12_video_enc_heap_is_created(
             (const struct d3d12_video_enc_heap *)object->Handle))
         return d3d12_residency_reject(entry, "video encoder heap not created",
                                       index, object, type_name,
                                       "has not been created");
      break;
   default:
      /* 视频处理器、运动估计器与运动矢量堆没有对象实现，其余类型不会被换到
       * 本入口：没有建出标记可核。 */
      break;
   }

   d3d12_residency_video_blocks_push(object, batch);
   return S_OK;
}

/* 换算一个对象：按表取它背后的分配与堆，把分配按去重收进 batch（多数对象一个；
 * 视频堆对象可能多个）。*out_slot 写这个对象落在去重后数组里的槽位（多个分配或
 * 没有分配的对象为 D3D12_RESIDENCY_NO_SLOT）。跳过的对象返回 S_OK；拒绝时写原因
 * 返回 E_INVALIDARG。 */
static HRESULT
d3d12_residency_object(struct d3d12_device *dev, const char *entry, bool offer,
                       UINT index, const D3D12DDI_HANDLE_AND_TYPE *object,
                       struct d3d12_residency_batch *batch, UINT *out_slot)
{
   const struct d3d12_residency_type *row =
      d3d12_residency_type_find(object->Type);
   const char *type_name = row != NULL ? row->name : "unhandled type";
   enum d3d12_residency_rule rule =
      row == NULL ? D3D12_RESIDENCY_REJECT : offer ? row->offer : row->resident;
   D3DKMT_HANDLE allocation = 0;
   struct d3d12_heap *heap = NULL;

   *out_slot = D3D12_RESIDENCY_NO_SLOT;

   if (object->Handle == NULL)
      return d3d12_residency_reject(entry, "null object handle", index, object,
                                    type_name, "is a NULL handle");

   switch (rule) {
   case D3D12_RESIDENCY_REJECT:
      return d3d12_residency_reject(
         entry, "unsupported object type", index, object, type_name,
         "is not a heap, a resource, a descriptor heap, a fence, a query heap, "
         "a command allocator, a pipeline state or a command signature");
   case D3D12_RESIDENCY_SKIP:
      return S_OK;
   case D3D12_RESIDENCY_VIDEO:
      return d3d12_residency_video_object(entry, index, object, type_name,
                                          batch, out_slot);
   case D3D12_RESIDENCY_HEAP:
      heap = (struct d3d12_heap *)object->Handle;
      if (!d3d12_heap_is_created(heap))
         return d3d12_residency_reject(entry, "heap not created", index, object,
                                       type_name,
                                       "has not been created (hAllocation=0)");
      allocation = d3d12_heap_allocation(heap);
      break;
   case D3D12_RESIDENCY_RESOURCE: {
      const struct d3d12_resource *resource =
         (const struct d3d12_resource *)object->Handle;

      if (!d3d12_resource_is_created(resource))
         return d3d12_residency_reject(entry, "resource not created", index,
                                       object, type_name,
                                       "has not been created");
      /* 保留（平铺）资源不持有分配：块的驻留由它映到的堆决定，应用管理那些堆的
       * 驻留。四个入口都跳过这一类对象、返回成功，每次入口第一次写一行原因。 */
      if (d3d12_reserved_is(resource)) {
         d3d12_log_once(entry, "reserved resource has no allocation",
                        "%s: object %u Type=%u resource %p is a reserved "
                        "(tiled) resource: it holds no allocation, the "
                        "residency of its tiles follows the heaps they are "
                        "mapped to, the object is skipped",
                        entry, index, (unsigned)object->Type,
                        (const void *)resource);
         return S_OK;
      }
      heap = d3d12_resource_heap(resource);
      allocation = d3d12_resource_allocation(resource);
      break;
   }
   case D3D12_RESIDENCY_DESCRIPTOR_HEAP:
   case D3D12_RESIDENCY_NOT_OFFERED: {
      const struct d3d12_descriptor_heap *dheap =
         (const struct d3d12_descriptor_heap *)object->Handle;
      const struct d3d12_heap *embedded;

      if (!d3d12_descriptor_heap_is_created(dheap))
         return d3d12_residency_reject(entry, "descriptor heap not created",
                                       index, object, type_name,
                                       "has not been created");
      if (rule == D3D12_RESIDENCY_NOT_OFFERED) {
         d3d12_residency_note_not_offered(dev, entry, object->Handle);
         return S_OK;
      }
      embedded = d3d12_descriptor_heap_embedded(dheap);
      if (embedded == NULL)
         return S_OK;
      /* 驻留与逐出不改堆的标记，堆一项留空。分配句柄与内嵌堆相同，和把那块堆
       * 本身列进来是同一次去重。 */
      allocation = d3d12_heap_allocation(embedded);
      break;
   }
   }

   if (allocation == 0)
      return d3d12_residency_reject(entry, "object without allocation", index,
                                    object, type_name, "has no allocation");
   *out_slot = d3d12_residency_batch_push(batch, allocation, heap);
   return S_OK;
}

/* 一批对象一遍换算成去重的分配数组、对应的堆数组与逐对象槽位。offer 为真时按
 * 让出与收回一列查表。视频堆对象名下的内部块先数一遍（占数组项），换算时可能
 * 又建出新的块，放不下的项由 push 跳过。成功返回 S_OK（分配数可能为 0）；失败时
 * batch 已释放，返回 E_INVALIDARG（某个对象被拒，原因已写）或 E_OUTOFMEMORY。 */
static HRESULT
d3d12_residency_resolve(struct d3d12_device *dev, const char *entry, bool offer,
                        UINT num_objects,
                        const D3D12DDI_HANDLE_AND_TYPE *objects,
                        struct d3d12_residency_batch *batch)
{
   HRESULT hr;
   UINT extra = 0;
   UINT i;

   /* 只在驻留与逐出一列数视频堆对象名下的块：让出与收回按让出一列查表，视频
    * 堆对象是 SKIP，不解引用句柄。 */
   if (!offer) {
      for (i = 0; i < num_objects; i++)
         extra += d3d12_residency_video_block_count(&objects[i]);
   }

   hr = d3d12_residency_batch_alloc(entry, num_objects, extra, batch);
   if (FAILED(hr))
      return hr;

   for (i = 0; i < num_objects; i++) {
      hr = d3d12_residency_object(dev, entry, offer, i, &objects[i], batch,
                                  &batch->slots[i]);
      if (FAILED(hr)) {
         d3d12_residency_batch_free(batch);
         return hr;
      }
   }
   return S_OK;
}

/* 换算出 0 个分配（没有对象，或只有跳过的对象）时写的一行。outputs 是入口在
 * 这种情况下写出的输出，写进同一行。 */
static void
d3d12_residency_log_nothing(const char *entry, UINT num_objects,
                            const char *outputs)
{
   d3d12_log_once(entry, "nothing to do",
                  "%s: NumObjects=%u map to 0 allocations (fences and query "
                  "heaps have no allocation for the core layer; descriptor "
                  "heaps without an allocation, command allocators, pipeline "
                  "states and command signatures are skipped), nothing is "
                  "passed to the core layer%s",
                  entry, num_objects, outputs);
}

/* ---- 入口共用的参数核对 ---------------------------------------------------- */

/* 设备与对象数组两项。没有描述结构的入口（DXGI 表的同步收回）只核这两项。 */
static HRESULT
d3d12_residency_check_objects(const char *entry, const struct d3d12_device *dev,
                              UINT num_objects,
                              const D3D12DDI_HANDLE_AND_TYPE *objects)
{
   if (dev == NULL) {
      d3d12_log_once(entry, "null device",
                     "%s: invalid argument: hDevice is NULL, return "
                     "E_INVALIDARG (0x80070057)",
                     entry);
      return E_INVALIDARG;
   }
   if (num_objects != 0 && objects == NULL) {
      d3d12_log_once(entry, "null object list",
                     "%s: invalid argument: NumObjects=%u but pObjects is NULL, "
                     "return E_INVALIDARG (0x80070057)",
                     entry, num_objects);
      return E_INVALIDARG;
   }
   return S_OK;
}

/* 设备、描述与对象数组。desc 为空时调用方交来的 num_objects 是 0，对象数组一项
 * 不会先于描述一项拒绝。 */
static HRESULT
d3d12_residency_check_args(const char *entry, const struct d3d12_device *dev,
                           const void *desc, UINT num_objects,
                           const D3D12DDI_HANDLE_AND_TYPE *objects)
{
   HRESULT hr = d3d12_residency_check_objects(entry, dev, num_objects, objects);

   if (FAILED(hr))
      return hr;
   if (desc == NULL) {
      d3d12_log_once(entry, "null desc",
                     "%s: invalid argument: pDesc is NULL, return E_INVALIDARG "
                     "(0x80070057)",
                     entry);
      return E_INVALIDARG;
   }
   return S_OK;
}

/* 带分页队列的两个入口（驻留与收回）另核的三项。 */
static HRESULT
d3d12_residency_check_paging(const char *entry, UINT num_adapters,
                             const D3D12DDI_HRTPAGINGQUEUE *queue,
                             const UINT64 *fence_value)
{
   if (num_adapters != 1) {
      d3d12_log_once(entry, "adapter count",
                     "%s: invalid argument: NumAdapters=%u, this driver has one "
                     "node and accepts only 1, return E_INVALIDARG (0x80070057)",
                     entry, num_adapters);
      return E_INVALIDARG;
   }
   if (queue == NULL) {
      d3d12_log_once(entry, "null paging queue",
                     "%s: invalid argument: pRTPagingQueue is NULL for "
                     "NumAdapters=1, return E_INVALIDARG (0x80070057)",
                     entry);
      return E_INVALIDARG;
   }
   if (fence_value == NULL) {
      d3d12_log_once(entry, "null paging fence value",
                     "%s: invalid argument: pPagingFenceValue is NULL for "
                     "NumAdapters=1, return E_INVALIDARG (0x80070057)",
                     entry);
      return E_INVALIDARG;
   }
   return S_OK;
}

/* 核心层回调表缺项时写的一行。 */
static HRESULT
d3d12_residency_no_callback(const char *entry, const char *callback,
                            UINT num_objects)
{
   d3d12_log_once(entry, callback,
                  "%s: the core layer callbacks have no %s, NumObjects=%u is "
                  "not processed, return E_FAIL (0x80004005)",
                  entry, callback, num_objects);
   return E_FAIL;
}

/* ---- 驻留与逐出 ------------------------------------------------------------ */

HRESULT APIENTRY
d3d12_residency_make_resident(D3D12DDI_HDEVICE hDevice,
                              D3D12DDIARG_MAKERESIDENT_0001 *pDesc)
{
   static const char entry[] = "pfnMakeResident";
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_residency_batch batch;
   D3DDDI_MAKERESIDENT make_resident;
   HRESULT hr;

   hr = d3d12_residency_check_args(entry, dev, pDesc,
                                   pDesc != NULL ? pDesc->NumObjects : 0,
                                   pDesc != NULL ? pDesc->pObjects : NULL);
   if (FAILED(hr))
      return hr;
   hr = d3d12_residency_check_paging(entry, pDesc->NumAdapters,
                                     pDesc->pRTPagingQueue,
                                     pDesc->pPagingFenceValue);
   if (FAILED(hr))
      return hr;

   hr = d3d12_residency_resolve(dev, entry, false, pDesc->NumObjects,
                                pDesc->pObjects, &batch);
   if (FAILED(hr))
      return hr;

   /* 没有要驻留的分配：不调核心层，栅栏值与等待位都写 0，运行时据此不等分页。 */
   if (batch.count == 0) {
      *pDesc->pPagingFenceValue = 0;
      pDesc->WaitMask = 0;
      d3d12_residency_log_nothing(entry, pDesc->NumObjects,
                                  ", *pPagingFenceValue=0 and WaitMask=0");
      d3d12_residency_batch_free(&batch);
      return S_OK;
   }
   if (dev->um_callbacks.pfnMakeResidentCb == NULL) {
      d3d12_residency_batch_free(&batch);
      return d3d12_residency_no_callback(entry, "pfnMakeResidentCb",
                                         pDesc->NumObjects);
   }

   memset(&make_resident, 0, sizeof(make_resident));
   make_resident.hPagingQueue = 0;
   make_resident.NumAllocations = batch.count;
   make_resident.AllocationList = batch.allocations;
   make_resident.PriorityList = NULL;
   make_resident.Flags = pDesc->Flags;

   d3d12_log_once(entry, "make resident through the runtime paging queue",
                  "%s: %u objects map to %u allocations, the request goes "
                  "through the runtime paging queue pRTPagingQueue[0]=%p, "
                  "hPagingQueue in D3DDDI_MAKERESIDENT is 0, Flags=0x%x",
                  entry, pDesc->NumObjects, batch.count,
                  pDesc->pRTPagingQueue[0].handle,
                  (unsigned)pDesc->Flags.Value);

   hr = dev->um_callbacks.pfnMakeResidentCb(dev->hRTDevice,
                                            pDesc->pRTPagingQueue[0],
                                            &make_resident);
   if (hr == E_PENDING || SUCCEEDED(hr)) {
      *pDesc->pPagingFenceValue = make_resident.PagingFenceValue;
      pDesc->WaitMask = (hr == E_PENDING) ? 1 : 0;
   } else {
      /* 失败时不改两个输出，与参考实现一致；E_OUTOFMEMORY 时把运行时要 trim 的
       * 字节数写进原因行，方便上板判读。 */
      d3d12_log_once(entry, "make resident failed",
                     "%s: pfnMakeResidentCb failed for %u allocations (HRESULT "
                     "0x%08x, NumBytesToTrim=%llu), return 0x%08x",
                     entry, batch.count, (unsigned)hr,
                     (unsigned long long)make_resident.NumBytesToTrim,
                     (unsigned)hr);
      d3d12_device_note_callback_hr(dev, "pfnMakeResidentCb", hr);
   }

   d3d12_residency_batch_free(&batch);
   return hr;
}

HRESULT APIENTRY
d3d12_residency_evict(D3D12DDI_HDEVICE hDevice,
                      const D3D12DDIARG_EVICT *pDesc)
{
   static const char entry[] = "pfnEvict";
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_residency_batch batch;
   D3DDDICB_EVICT evict;
   HRESULT hr;

   hr = d3d12_residency_check_args(entry, dev, pDesc,
                                   pDesc != NULL ? pDesc->NumObjects : 0,
                                   pDesc != NULL ? pDesc->pObjects : NULL);
   if (FAILED(hr))
      return hr;

   hr = d3d12_residency_resolve(dev, entry, false, pDesc->NumObjects,
                                pDesc->pObjects, &batch);
   if (FAILED(hr))
      return hr;

   if (batch.count == 0) {
      d3d12_residency_log_nothing(entry, pDesc->NumObjects, "");
      d3d12_residency_batch_free(&batch);
      return S_OK;
   }
   if (dev->um_callbacks.pfnEvictCb == NULL) {
      d3d12_residency_batch_free(&batch);
      return d3d12_residency_no_callback(entry, "pfnEvictCb",
                                         pDesc->NumObjects);
   }

   memset(&evict, 0, sizeof(evict));
   evict.NumAllocations = batch.count;
   evict.AllocationList = batch.allocations;
   evict.Flags = pDesc->Flags;

   /* 逐出只走运行时，kmod 的 BO 状态不在这里改：那属于让出与收回。 */
   d3d12_log_once(entry, "evict through the runtime",
                  "%s: %u objects map to %u allocations, evicted through the "
                  "runtime core layer, Flags=0x%x, kmod is not called",
                  entry, pDesc->NumObjects, batch.count,
                  (unsigned)pDesc->Flags.Value);

   hr = dev->um_callbacks.pfnEvictCb(dev->hRTDevice, &evict);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "evict failed",
                     "%s: pfnEvictCb failed for %u allocations (HRESULT "
                     "0x%08x, NumBytesToTrim=%llu), return 0x%08x",
                     entry, batch.count, (unsigned)hr,
                     (unsigned long long)evict.NumBytesToTrim, (unsigned)hr);
      d3d12_device_note_callback_hr(dev, "pfnEvictCb", hr);
   }

   d3d12_residency_batch_free(&batch);
   return hr;
}

/* ---- 让出与收回 ------------------------------------------------------------ */

/* 让出失败时把这次刚让出的 BO 恢复为未让出。本来就让出的不动：那样会让先前的
 * 一次成功让出失效。失败只写一行原因，不改返回值（调用方已经在返回失败）。 */
static void
d3d12_residency_unmark_offered(struct d3d12_device *dev, const char *entry,
                               const struct d3d12_residency_batch *batch,
                               UINT marked)
{
   UINT i;

   if (dev->backend == NULL || dev->backend->memory_reclaim == NULL)
      return;

   for (i = 0; i < marked; i++) {
      if (batch->newly_offered[i] &&
          FAILED(dev->backend->memory_reclaim(
             dev, d3d12_heap_memory(batch->heaps[i])))) {
         d3d12_log_once(entry, "offer rollback failed",
                        "%s: rolling back hAllocation=0x%08x heap=%p failed, "
                        "the heap keeps the offered state",
                        entry, (unsigned)batch->allocations[i],
                        (void *)batch->heaps[i]);
      }
   }
}

HRESULT APIENTRY
d3d12_residency_offer(D3D12DDI_HDEVICE hDevice,
                      const D3D12DDIARG_OFFERRESOURCES *pDesc)
{
   return d3d12_residency_offer_as("pfnOfferResources", hDevice, pDesc);
}

/* 让出的实现：对象换算与去重同 pfnMakeResident，描述符堆不交出。先查每个分配
 * 背后的堆的映射计数，再把 BO 记为已让出，最后直调核心层的
 * pfnOfferAllocationsCb。核心层回调失败时把这次刚让出的 BO 恢复为未让出。 */
HRESULT
d3d12_residency_offer_as(const char *entry, D3D12DDI_HDEVICE hDevice,
                         const D3D12DDIARG_OFFERRESOURCES *pDesc)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_residency_batch batch;
   D3D12DDICB_OFFERALLOCATIONS offer;
   HRESULT hr;
   UINT i;

   hr = d3d12_residency_check_args(entry, dev, pDesc,
                                   pDesc != NULL ? pDesc->NumObjects : 0,
                                   pDesc != NULL ? pDesc->pObjects : NULL);
   if (FAILED(hr))
      return hr;
   /* 优先级只收 1～4：NONE（0）表示不让出，越界值同样没有意义。 */
   if ((UINT)pDesc->Priority < D3DDDI_OFFER_PRIORITY_LOW ||
       (UINT)pDesc->Priority > D3DDDI_OFFER_PRIORITY_AUTO) {
      d3d12_log_once(entry, "offer priority",
                     "%s: invalid argument: Priority=%u, the accepted range is "
                     "D3DDDI_OFFER_PRIORITY_LOW (1) to D3DDDI_OFFER_PRIORITY_AUTO "
                     "(4); NONE (0) means do not offer, return E_INVALIDARG "
                     "(0x80070057)",
                     entry, (unsigned)pDesc->Priority);
      return E_INVALIDARG;
   }

   hr = d3d12_residency_resolve(dev, entry, true, pDesc->NumObjects,
                                pDesc->pObjects, &batch);
   if (FAILED(hr))
      return hr;

   if (batch.count == 0) {
      d3d12_residency_log_nothing(entry, pDesc->NumObjects, "");
      d3d12_residency_batch_free(&batch);
      return S_OK;
   }
   if (dev->um_callbacks.pfnOfferAllocationsCb == NULL) {
      d3d12_residency_batch_free(&batch);
      return d3d12_residency_no_callback(entry, "pfnOfferAllocationsCb",
                                         pDesc->NumObjects);
   }
   if (dev->backend == NULL || dev->backend->memory_offer == NULL) {
      d3d12_log_once(entry, "no memory offer",
                     "%s: this build has no memory offer backend, NumObjects=%u "
                     "is not processed, return E_FAIL (0x80004005)",
                     entry, pDesc->NumObjects);
      d3d12_residency_batch_free(&batch);
      return E_FAIL;
   }

   /* 还有 CPU 映射的堆不让出：kmod 让出时丢掉整块 BO 的映射，应用手里的指针会
    * 失效。按对象查，原因行写出是第几个对象。 */
   for (i = 0; i < pDesc->NumObjects; i++) {
      UINT slot = batch.slots[i];
      UINT32 map_count;

      if (slot == D3D12_RESIDENCY_NO_SLOT)
         continue;
      map_count = d3d12_heap_map_count(batch.heaps[slot]);
      if (map_count != 0) {
         d3d12_log_once(entry, "heap is mapped",
                        "%s: invalid argument: object %u Type=%u heap=%p "
                        "hAllocation=0x%08x map count=%u is not 0: an offered "
                        "heap drops its CPU mapping, return E_INVALIDARG "
                        "(0x80070057)",
                        entry, i, (unsigned)pDesc->pObjects[i].Type,
                        (void *)batch.heaps[slot],
                        (unsigned)batch.allocations[slot], (unsigned)map_count);
         d3d12_residency_batch_free(&batch);
         return E_INVALIDARG;
      }
   }

   /* 让出之前先记 BO 的状态，再交给运行时的核心层：核心层调用期间引用这些分配
    * 的提交必须被 kmod 拒绝。新记的按 newly_offered 记下来，失败时回滚。 */
   for (i = 0; i < batch.count; i++) {
      bool newly = false;

      hr = dev->backend->memory_offer(dev, d3d12_heap_memory(batch.heaps[i]),
                                      &newly);
      if (FAILED(hr)) {
         d3d12_log_once(entry, "memory offer failed",
                        "%s: marking hAllocation=0x%08x heap=%p offered failed "
                        "(HRESULT 0x%08x), %u allocations are not offered, "
                        "return 0x%08x",
                        entry, (unsigned)batch.allocations[i],
                        (void *)batch.heaps[i], (unsigned)hr, batch.count,
                        (unsigned)hr);
         d3d12_residency_unmark_offered(dev, entry, &batch, i);
         d3d12_residency_batch_free(&batch);
         return hr;
      }
      batch.newly_offered[i] = newly;
   }

   memset(&offer, 0, sizeof(offer));
   offer.NumAllocations = batch.count;
   offer.HandleList = batch.allocations;
   offer.Priority = pDesc->Priority;

   d3d12_log_once(entry, "offer through the runtime core layer",
                  "%s: %u objects map to %u allocations, offered through the "
                  "runtime core layer with Priority=%u, the BO state is marked "
                  "in kmod without a kernel call",
                  entry, pDesc->NumObjects, batch.count,
                  (unsigned)pDesc->Priority);

   hr = dev->um_callbacks.pfnOfferAllocationsCb(dev->hRTDevice, &offer);
   if (FAILED(hr)) {
      d3d12_log_once(entry, "offer failed",
                     "%s: pfnOfferAllocationsCb failed for %u allocations "
                     "(HRESULT 0x%08x), the marked BOs are rolled back, return "
                     "0x%08x",
                     entry, batch.count, (unsigned)hr, (unsigned)hr);
      d3d12_device_note_callback_hr(dev, "pfnOfferAllocationsCb", hr);
      d3d12_residency_unmark_offered(dev, entry, &batch, batch.count);
      d3d12_residency_batch_free(&batch);
      return hr;
   }

   /* 核心层已受理：这些堆的 BO 算已让出，pfnMapHeap 要到收回之后才允许。 */
   for (i = 0; i < batch.count; i++)
      d3d12_heap_set_offered(batch.heaps[i], true);

   d3d12_residency_batch_free(&batch);
   return hr;
}

/* 收回已受理之后清每个堆的已让出位。某个堆清不掉时其余的仍然清：VidMm 一侧已经
 * 收回，留在已让出状态的堆之后不能映射、提交被 kmod 拒绝，因此清得掉的都要清。
 * 全部清掉返回 S_OK；有清不掉的写出个数与第一个，返回 E_FAIL。 */
static HRESULT
d3d12_residency_clear_offered(struct d3d12_device *dev, const char *entry,
                              const struct d3d12_residency_batch *batch)
{
   UINT failed = 0;
   UINT first = 0;
   UINT i;

   for (i = 0; i < batch->count; i++) {
      if (FAILED(dev->backend->memory_reclaim(
             dev, d3d12_heap_memory(batch->heaps[i])))) {
         if (failed == 0)
            first = i;
         failed++;
         continue;
      }
      d3d12_heap_set_offered(batch->heaps[i], false);
   }
   if (failed == 0)
      return S_OK;

   d3d12_log_once(entry, "memory reclaim failed",
                  "%s: clearing the offered state failed for %u of %u "
                  "allocations (first hAllocation=0x%08x heap=%p), those heaps "
                  "stay offered, the others are cleared, return E_FAIL "
                  "(0x80004005)",
                  entry, failed, batch->count,
                  (unsigned)batch->allocations[first],
                  (void *)batch->heaps[first]);
   return E_FAIL;
}

/* 收回的共同实现：对象换算与去重同 pfnOfferResources，结果按槽位逐对象回填
 * out_discarded。queue 非空时经核心层的 pfnReclaimAllocations2Cb 在运行时的分页
 * 队列上收回，S_OK 与 E_PENDING 都算受理，分页栅栏值与等待位写进 out_fence 与
 * out_wait_mask；queue 为空时经内核回调表的 pfnReclaimAllocationsCb 同步收回
 * （D3DDDICB_RECLAIMALLOCATIONS 没有分页队列与栅栏值，回调返回时内容已经换入），
 * 只有成功码算受理，E_PENDING 与其余失败一样处理：同步回调没有栅栏值，调用方
 * 无从等待（kmod 的 rt_reclaim_allocations 对旧回调的 E_PENDING 同样按失败处理）。
 * 受理之后清 BO 与堆的已让出位；失败时不改任何输出、不清已让出位。 */
static HRESULT
d3d12_residency_reclaim_impl(const char *entry, struct d3d12_device *dev,
                             UINT num_objects,
                             const D3D12DDI_HANDLE_AND_TYPE *objects,
                             BOOL *out_discarded,
                             const D3D12DDI_HRTPAGINGQUEUE *queue,
                             UINT64 *out_fence, UINT *out_wait_mask)
{
   const char *callback =
      queue != NULL ? "pfnReclaimAllocations2Cb" : "pfnReclaimAllocationsCb";
   struct d3d12_residency_batch batch;
   UINT64 fence_value = 0;
   HRESULT hr, clear_hr;
   bool accepted;
   UINT i;

   if (num_objects != 0 && out_discarded == NULL) {
      d3d12_log_once(entry, "null discarded",
                     "%s: invalid argument: NumObjects=%u but pDiscarded is "
                     "NULL, return E_INVALIDARG (0x80070057)",
                     entry, num_objects);
      return E_INVALIDARG;
   }

   hr = d3d12_residency_resolve(dev, entry, true, num_objects, objects, &batch);
   if (FAILED(hr))
      return hr;

   /* 没有可收回的分配：不调回调，栅栏值与等待位写 0，丢弃结果写 FALSE（跳过的
    * 对象的内容由运行时或 kmod 管，核心层没有它们的结果）。 */
   if (batch.count == 0) {
      if (out_fence != NULL)
         *out_fence = 0;
      if (out_wait_mask != NULL)
         *out_wait_mask = 0;
      for (i = 0; i < num_objects; i++)
         out_discarded[i] = FALSE;
      d3d12_residency_log_nothing(entry, num_objects,
                                  queue != NULL
                                     ? ", *pPagingFenceValue=0 and WaitMask=0"
                                     : "");
      d3d12_residency_batch_free(&batch);
      return S_OK;
   }
   if (queue != NULL && dev->um_callbacks.pfnReclaimAllocations2Cb == NULL) {
      d3d12_residency_batch_free(&batch);
      return d3d12_residency_no_callback(entry, callback, num_objects);
   }
   if (queue == NULL && dev->kt_callbacks.pfnReclaimAllocationsCb == NULL) {
      d3d12_log_once(entry, callback,
                     "%s: the runtime device callbacks (pKTCallbacks) have no "
                     "%s, NumObjects=%u is not processed, return E_FAIL "
                     "(0x80004005)",
                     entry, callback, num_objects);
      d3d12_residency_batch_free(&batch);
      return E_FAIL;
   }
   if (dev->backend == NULL || dev->backend->memory_reclaim == NULL) {
      d3d12_log_once(entry, "no memory reclaim",
                     "%s: this build has no memory reclaim backend, "
                     "NumObjects=%u is not processed, return E_FAIL "
                     "(0x80004005)",
                     entry, num_objects);
      d3d12_residency_batch_free(&batch);
      return E_FAIL;
   }

   if (queue != NULL) {
      D3D12DDICB_RECLAIMALLOCATIONS2 reclaim;

      memset(&reclaim, 0, sizeof(reclaim));
      reclaim.NumAllocations = batch.count;
      reclaim.HandleList = batch.allocations;
      reclaim.pDiscarded = batch.discarded;
      reclaim.PagingFenceValue = 0;

      d3d12_log_once(entry, "reclaim through the runtime paging queue",
                     "%s: %u objects map to %u allocations, reclaimed through "
                     "the runtime paging queue pRTPagingQueue[0]=%p, the BO "
                     "state is cleared in kmod without a kernel call and the "
                     "paging fence is returned to the runtime",
                     entry, num_objects, batch.count, queue->handle);

      hr = dev->um_callbacks.pfnReclaimAllocations2Cb(dev->hRTDevice, *queue,
                                                      &reclaim);
      accepted = hr == E_PENDING || SUCCEEDED(hr);
      fence_value = reclaim.PagingFenceValue;
   } else {
      D3DDDICB_RECLAIMALLOCATIONS reclaim;

      memset(&reclaim, 0, sizeof(reclaim));
      reclaim.pResources = NULL;
      reclaim.HandleList = batch.allocations;
      reclaim.pDiscarded = batch.discarded;
      reclaim.NumAllocations = batch.count;

      d3d12_log_once(entry, "reclaim synchronously",
                     "%s: %u objects map to %u allocations, reclaimed "
                     "synchronously through pfnReclaimAllocationsCb (no paging "
                     "queue, no paging fence), the BO state is cleared in kmod "
                     "without a kernel call",
                     entry, num_objects, batch.count);

      hr = dev->kt_callbacks.pfnReclaimAllocationsCb(dev->hRTDevice.handle,
                                                     &reclaim);
      accepted = SUCCEEDED(hr);
   }
   if (!accepted) {
      /* 失败时不改栅栏值、等待位与丢弃结果，也不清已让出位：内容是否已换入
       * 不确定，调用方按"仍已让出"处理最安全。 */
      d3d12_log_once(entry, "reclaim failed",
                     "%s: %s failed for %u allocations (HRESULT 0x%08x), the "
                     "BOs stay offered, return 0x%08x",
                     entry, callback, batch.count, (unsigned)hr, (unsigned)hr);
      d3d12_device_note_callback_hr(dev, callback, hr);
      d3d12_residency_batch_free(&batch);
      return hr;
   }

   if (out_fence != NULL)
      *out_fence = fence_value;
   if (out_wait_mask != NULL)
      *out_wait_mask = (hr == E_PENDING) ? 1 : 0;
   for (i = 0; i < num_objects; i++) {
      out_discarded[i] = batch.slots[i] == D3D12_RESIDENCY_NO_SLOT
                            ? FALSE
                            : batch.discarded[batch.slots[i]];
   }

   /* kmod 只改状态，分页栅栏值属于运行时的分页队列，不记进 kmod 的分页点。 */
   clear_hr = d3d12_residency_clear_offered(dev, entry, &batch);
   d3d12_residency_batch_free(&batch);
   return FAILED(clear_hr) ? clear_hr : hr;
}

/* pfnReclaimResources：核对描述与分页队列，在运行时交来的分页队列
 * pRTPagingQueue[0] 上收回，分页栅栏值按 WaitMask 交还运行时。 */
HRESULT APIENTRY
d3d12_residency_reclaim(D3D12DDI_HDEVICE hDevice,
                        D3D12DDIARG_RECLAIMRESOURCES_0001 *pDesc)
{
   static const char entry[] = "pfnReclaimResources";
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   HRESULT hr;

   hr = d3d12_residency_check_args(entry, dev, pDesc,
                                   pDesc != NULL ? pDesc->NumObjects : 0,
                                   pDesc != NULL ? pDesc->pObjects : NULL);
   if (FAILED(hr))
      return hr;
   hr = d3d12_residency_check_paging(entry, pDesc->NumAdapters,
                                     pDesc->pRTPagingQueue,
                                     pDesc->pPagingFenceValue);
   if (FAILED(hr))
      return hr;

   return d3d12_residency_reclaim_impl(entry, dev, pDesc->NumObjects,
                                       pDesc->pObjects, pDesc->pDiscarded,
                                       &pDesc->pRTPagingQueue[0],
                                       pDesc->pPagingFenceValue,
                                       &pDesc->WaitMask);
}

HRESULT
d3d12_residency_reclaim_sync(const char *entry, D3D12DDI_HDEVICE hDevice,
                             UINT num_objects,
                             const D3D12DDI_HANDLE_AND_TYPE *objects,
                             BOOL *discarded)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   HRESULT hr;

   hr = d3d12_residency_check_objects(entry, dev, num_objects, objects);
   if (FAILED(hr))
      return hr;
   return d3d12_residency_reclaim_impl(entry, dev, num_objects, objects,
                                       discarded, NULL, NULL, NULL);
}
