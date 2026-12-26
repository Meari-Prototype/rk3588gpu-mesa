/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-X12-EBAR
 */

/*
 * 增强屏障的实现（模块文档
 * rk3588gpu-win/docs/d3d12/cmd-12x/enhanced-barriers/）。
 *
 * pfnBarrier（命令列表表下标 68，_0094 版原型）把一次调用的全部屏障项合成一条
 * 全局屏障交后端表的 cmd_barrier：逐项判定，合法项的四个掩码按位或进同一个合成，
 * 最后只录一次（后端一条 VkMemoryBarrier2 覆盖全部项）。同步换阶段、访问换访问、
 * 布局的归类与队列相容、拆分判定、子资源区间的核对都在纯函数头
 * d3d12_ebar_rules.h（逐位照 vkd3d-proton 的两张换算函数与规格的三张状态表）。
 *
 * 判定次序（每项）：
 * 1. Type 在 D3D12DDI_BARRIER_TYPE 的 0～3 之外写原因、跳过。
 * 2. 纹理与缓冲两类屏障的资源须是建出的对象、类别相符，否则写原因、跳过；区间
 *    屏障的资源可以为空。
 * 3. 拆分：两侧都是 SPLIT 写原因、跳过；全局屏障的任一侧为 SPLIT 写原因、跳过；
 *    SyncAfter 为 SPLIT 的项不录（详细行记 "split begin, deferred"），SyncBefore
 *    为 SPLIT 的项源阶段按全部阶段、源访问仍然换算。
 * 4. 同步换成阶段、访问换成访问；表外的位按最宽处理、视频位换成 0，两者各写一次
 *    原因；光线追踪位换成 0 且不写原因。
 * 5. Sync NONE 与 Access NO_ACCESS 的配对不符写一次原因，仍然换算。
 * 6. 纹理的两个布局各查一次（不认识的值、与列表的队列类型不符），子资源区间核越
 *    界；不符只写原因、仍然并入。
 * 7. 区间屏障固定按全部阶段的内存写到读写；Flags 表外的位写原因、仍然并入。
 *
 * 本驱动不跟踪布局：LayoutBefore 不与"当前布局"比对，也不发按图像的屏障。丢弃
 * （TEXTURE_BARRIER_FLAG_DISCARD）在合成条数非 0 与否都要处理：逐项判定时记下
 * 满足条件的纹理项与区间，交完合成屏障之后按项的次序处理。直接列表上逐个子资源
 * 调 d3d12_cmd_rt.c 的 d3d12_cmd_rt_discard_subresource（与 pfnDiscardResource 的
 * 逐子资源循环同一个助手）记为待清零。计算与复制列表上，对有 AFBC 头部的子资源
 * 经 d3d12_heap_whole_buffer 用 cmd_fill_buffer 把头部写零，三维纹理逐 Z 片写；
 * 第一次写零之前与全部写零之后各录一条全阶段屏障，前者保证别名资源先前的写完成
 * （写后写），后者让应用之后的读写看到写零，对应规格的 "Barrier Ordering"。做法
 * 参考 RADV 的 radv_init_color_image_metadata、radv_fill_image 与上游 panfrost 的
 * panfrost_resource_init_afbc_headers。LayoutBefore 不是 UNDEFINED 的 DISCARD 写
 * 一次原因、忽略这一位；区间越界的项只写了越界原因、不交给丢弃；不带 RT、DS 标志
 * 的纹理只写详细行。
 *
 * 公共次序与拷贝、立即写入相同（d3d12_cmd_copy.c）：经
 * d3d12_cmd_list_dispatch_target 按转换表核对录制态并取列表、设备与当前命令缓冲
 * （要列表的 QueueFlags，会结束开着的渲染通道）→ 逐项判定 → 合成条数非 0 时经
 * 后端表录制 → 按项的次序处理记下的丢弃。参数不合法写一行原因、跳过该项（或整次
 * 调用），不进入出错态；后端缺失与后端失败按录制中的失败处理（进入出错态并经
 * pfnSetCommandListErrorCb 报一次），丢弃不再处理。
 */

#include "d3d12_cmd_ebar.h"

#include "d3d12_barrier_rules.h"
#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_ebar_rules.h"
#include "d3d12_format.h"
#include "d3d12_heap.h"
#include "d3d12_layout_rules.h"
#include "d3d12_log.h"
#include "d3d12_queue_rules.h"
#include "d3d12_resource.h"
#include "d3d12_texture.h"
#include "d3d12_texture_rules.h"

#include <stdlib.h>

/* 一项的原因行：前缀固定，键里带原因种类（不带下标），同一原因只写第一次。
 * 只在入口的循环里使用（用到 hCommandList 与 i 两个局部名）。 */
#define EBAR_REASON(kind, fmt, ...)                                           \
   D3D12_LOG_ONCE("enhanced barrier " kind,                                   \
                  "pfnBarrier: command list %p: pBarriers[%u] " fmt,          \
                  hCommandList.pDrvPrivate, (unsigned)i, __VA_ARGS__)

/* 队列类型的小写日志名：布局不符的原因行照它写"哪一个队列"（规格的队列表用
 * direct、compute、copy 三个名字）。 */
static const char *
ebar_queue_name(D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   switch ((unsigned)d3d12_queue_flags_type(queue_flags)) {
   case D3D12DDI_COMMAND_QUEUE_FLAG_3D:
      return "direct";
   case D3D12DDI_COMMAND_QUEUE_FLAG_COMPUTE:
      return "compute";
   case D3D12DDI_COMMAND_QUEUE_FLAG_COPY:
      return "copy";
   default:
      return "unknown";
   }
}

/* 一侧同步换成阶段。表外的位与视频位各写一次原因（表外的位整项按全部阶段，
 * 视频位不加阶段）；两者可以同时出现。 */
static void
ebar_sync_convert(D3D12DDI_HCOMMANDLIST hCommandList, UINT32 index,
                  const char *field, uint32_t sync,
                  D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags,
                  uint64_t *out_stages)
{
   uint32_t unknown = 0;
   uint32_t video = 0;
   uint64_t stages = d3d12_ebar_sync_stages(sync, queue_flags, &unknown, &video);

   if (unknown != 0) {
      D3D12_LOG_ONCE("enhanced barrier unknown sync bits",
                     "pfnBarrier: command list %p: pBarriers[%u] %s=0x%x has "
                     "unknown sync bits, all stages are used",
                     hCommandList.pDrvPrivate, (unsigned)index, field,
                     (unsigned)sync);
   }
   if (video != 0) {
      D3D12_LOG_ONCE("enhanced barrier video sync bits",
                     "pfnBarrier: command list %p: pBarriers[%u] %s=0x%x has "
                     "video sync bits, no stage is added for them",
                     hCommandList.pDrvPrivate, (unsigned)index, field,
                     (unsigned)sync);
   }

   *out_stages = stages;
}

/* 一侧访问换成访问。表外的位（按内存读写）与视频位（换成 0）各写一次原因；
 * NO_ACCESS 与别的位同置时也写一次，按别的位换算。 */
static void
ebar_access_convert(D3D12DDI_HCOMMANDLIST hCommandList, UINT32 index,
                    const char *field, uint32_t access, uint64_t *out_access)
{
   uint32_t unknown = 0;
   uint32_t video = 0;
   bool no_access_mixed = false;
   uint64_t flags = d3d12_ebar_access_flags(access, &unknown, &video,
                                            &no_access_mixed);

   if (unknown != 0) {
      D3D12_LOG_ONCE("enhanced barrier unknown access bits",
                     "pfnBarrier: command list %p: pBarriers[%u] %s=0x%x has "
                     "unknown access bits, memory read and write are used",
                     hCommandList.pDrvPrivate, (unsigned)index, field,
                     (unsigned)access);
   }
   if (video != 0) {
      D3D12_LOG_ONCE("enhanced barrier video access bits",
                     "pfnBarrier: command list %p: pBarriers[%u] %s=0x%x has "
                     "video access bits, no access flag is added for them",
                     hCommandList.pDrvPrivate, (unsigned)index, field,
                     (unsigned)access);
   }
   if (no_access_mixed) {
      D3D12_LOG_ONCE("enhanced barrier NO_ACCESS mixed",
                     "pfnBarrier: command list %p: pBarriers[%u] %s=0x%x "
                     "mixes NO_ACCESS with other access bits, the other bits "
                     "are converted",
                     hCommandList.pDrvPrivate, (unsigned)index, field,
                     (unsigned)access);
   }

   *out_access = flags;
}

/* 同步 NONE 与访问 NO_ACCESS 的配对（规格"D3D12_BARRIER_SYNC_NONE"一节）：
 * 同步为 NONE 而访问不是 NO_ACCESS 时写一次原因，仍然换算。 */
static void
ebar_pair_check(D3D12DDI_HCOMMANDLIST hCommandList, UINT32 index,
                const char *sync_field, uint32_t sync,
                const char *access_field, uint32_t access)
{
   if (sync == D3D12DDI_BARRIER_SYNC_NONE &&
       access != (uint32_t)D3D12DDI_BARRIER_ACCESS_NO_ACCESS) {
      D3D12_LOG_ONCE("enhanced barrier sync and access pair",
                     "pfnBarrier: command list %p: pBarriers[%u] %s=NONE but "
                     "%s=0x%x is not NO_ACCESS, both are converted",
                     hCommandList.pDrvPrivate, (unsigned)index, sync_field,
                     access_field, (unsigned)access);
   }
}

/* 纹理屏障的一个布局：不认识的值、与列表的队列类型不符各写一次原因，都只写
 * 原因、由调用方仍然并入。LEGACY_* 五个任何队列类型都收下，不写原因。 */
static void
ebar_layout_check(D3D12DDI_HCOMMANDLIST hCommandList, UINT32 index,
                  const char *field, uint32_t layout,
                  D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags)
{
   struct d3d12_ebar_layout_info info;

   d3d12_ebar_layout_info(layout, &info);
   if (!info.known) {
      D3D12_LOG_ONCE("enhanced barrier unknown layout",
                     "pfnBarrier: command list %p: pBarriers[%u] %s=0x%x is "
                     "not a D3D12DDI_BARRIER_LAYOUT value, the barrier is "
                     "combined without a layout check",
                     hCommandList.pDrvPrivate, (unsigned)index, field,
                     (unsigned)layout);
      return;
   }
   if (!d3d12_ebar_layout_queue_ok(layout, queue_flags)) {
      D3D12_LOG_ONCE("enhanced barrier layout queue mismatch",
                     "pfnBarrier: command list %p: pBarriers[%u] %s=0x%x is "
                     "not allowed on the %s queue of this command list "
                     "(QueueFlags=0x%x), the barrier is combined",
                     hCommandList.pDrvPrivate, (unsigned)index, field,
                     (unsigned)layout, ebar_queue_name(queue_flags),
                     (unsigned)queue_flags);
   }
}

/* ---- 丢弃（TEXTURE_BARRIER_FLAG_DISCARD） ----------------------------------- */

/* 一次调用里记下的一个丢弃项：资源、已核过的子资源区间（mip、层、平面三段展
 * 开），以及该纹理的 mip 数、层数与平面数（下标换算用）。index 是屏障项在
 * pBarriers 数组里的下标，写进原因行。 */
struct ebar_discard_item {
   struct d3d12_resource *resource;
   struct d3d12_ebar_range range;
   unsigned mips;
   unsigned layers;
   unsigned planes;
   UINT32 index;
};

/* 一次 pfnBarrier 里的写零状态：命令缓冲、是否已录前屏障与是否已进入出错态。
 * 状态由入口建在栈上，经丢弃项传到每个子资源，保证前后屏障至多各一条。 */
struct ebar_discard_fill {
   void *cmdbuf;
   bool before_recorded;
   bool failed;
};

/* 写零前后的全阶段屏障。失败时写一次原因、进入出错态，调用方停止本次丢弃。 */
static bool
ebar_discard_fill_barrier(D3D12DDI_HCOMMANDLIST hCommandList,
                          struct d3d12_device *dev,
                          struct ebar_discard_fill *fill)
{
   HRESULT hr = dev->backend->cmd->cmd_barrier(
      dev, fill->cmdbuf, D3D12_BARRIER_ALL_SRC_STAGES,
      D3D12_BARRIER_ALL_SRC_ACCESS, D3D12_BARRIER_ALL_DST_STAGES,
      D3D12_BARRIER_ALL_DST_ACCESS);

   if (FAILED(hr)) {
      D3D12_LOG_ONCE("enhanced barrier discard fill barrier",
                     "pfnBarrier: command list %p: backend cmd_barrier returned "
                     "HRESULT 0x%08lx around the AFBC header fills, the discard "
                     "is not completed",
                     hCommandList.pDrvPrivate, (unsigned long)hr);
      fill->failed = true;
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   return true;
}

/* 处理一个子资源下标。直接列表：经 d3d12_cmd_rt_discard_subresource 记为待清零
 * （与 pfnDiscardResource 走同一个助手），回假表示这一项剩下的子资源不再处理。
 * 计算与复制列表：有 AFBC 头部时经堆的整块 VkBuffer 逐段写零。区间、段数、堆或
 * 对齐不可用时只写原因并跳过当前子资源；后端缺失或失败时进入出错态并回假，整次
 * 调用不再处理其余丢弃。 */
static bool
ebar_discard_one(D3D12DDI_HCOMMANDLIST hCommandList,
                 struct d3d12_device *dev,
                 const struct ebar_discard_item *item, uint64_t index,
                 bool direct, const char *queue_name,
                 struct ebar_discard_fill *fill)
{
   struct d3d12_heap *heap;
   uint64_t offset;
   uint64_t size;
   uint64_t stride;
   uint64_t base;
   void *buffer;
   unsigned count;
   unsigned slice;

   if (direct)
      return d3d12_cmd_rt_discard_subresource(hCommandList, item->resource,
                                              (unsigned)index, "pfnBarrier");

   if (!d3d12_texture_afbc_header_range(dev, item->resource, (unsigned)index,
                                        &offset, &size))
      return true;
   if (!d3d12_texture_afbc_header_slices(dev, item->resource, (unsigned)index,
                                         &count, &stride)) {
      D3D12_LOG_ONCE("enhanced barrier discard slices",
                     "pfnBarrier: command list %p: pBarriers[%u] discard of "
                     "AFBC texture %p subresource %u: the header slices are not "
                     "available, the AFBC header is not zeroed",
                     hCommandList.pDrvPrivate, (unsigned)item->index,
                     (const void *)item->resource, (unsigned)index);
      return true;
   }

   heap = d3d12_resource_heap(item->resource);
   buffer = d3d12_heap_whole_buffer(dev, heap);
   if (buffer == NULL) {
      D3D12_LOG_ONCE("enhanced barrier discard no whole buffer",
                     "pfnBarrier: command list %p: pBarriers[%u] discard of "
                     "AFBC texture %p subresource %u on a %s command list: heap "
                     "%p has no whole-heap VkBuffer, the AFBC header is not "
                     "zeroed",
                     hCommandList.pDrvPrivate, (unsigned)item->index,
                     (const void *)item->resource, (unsigned)index, queue_name,
                     (void *)heap);
      return true;
   }

   base = d3d12_resource_offset(item->resource) + offset;
   if (((base | size | stride) & 3) != 0) {
      D3D12_LOG_ONCE("enhanced barrier discard alignment",
                     "pfnBarrier: command list %p: pBarriers[%u] discard of "
                     "AFBC texture %p subresource %u: header offset=%llu "
                     "size=%llu stride=%llu is not 4-byte aligned, the AFBC "
                     "header is not zeroed",
                     hCommandList.pDrvPrivate, (unsigned)item->index,
                     (const void *)item->resource, (unsigned)index,
                     (unsigned long long)base, (unsigned long long)size,
                     (unsigned long long)stride);
      return true;
   }

   if (dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL ||
       dev->backend->cmd->cmd_fill_buffer == NULL) {
      D3D12_LOG_ONCE("enhanced barrier discard fill backends",
                     "pfnBarrier: command list %p: this build has no command "
                     "barrier or fill backend, the AFBC headers are not zeroed",
                     hCommandList.pDrvPrivate);
      fill->failed = true;
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   if (!fill->before_recorded) {
      if (!ebar_discard_fill_barrier(hCommandList, dev, fill))
         return false;
      fill->before_recorded = true;
   }

   for (slice = 0; slice < count; slice++) {
      uint64_t slice_offset = base + (uint64_t)slice * stride;
      HRESULT hr = dev->backend->cmd->cmd_fill_buffer(dev, fill->cmdbuf, buffer,
                                                 slice_offset, size, 0);

      if (FAILED(hr)) {
         D3D12_LOG_ONCE("enhanced barrier discard fill failed",
                        "pfnBarrier: command list %p: backend cmd_fill_buffer "
                        "returned HRESULT 0x%08lx (texture %p subresource %u, "
                        "buffer %p, offset=%llu, size=%llu), the discard is not "
                        "completed",
                        hCommandList.pDrvPrivate, (unsigned long)hr,
                        (const void *)item->resource, (unsigned)index, buffer,
                        (unsigned long long)slice_offset,
                        (unsigned long long)size);
         fill->failed = true;
         d3d12_cmd_list_backend_failed(hCommandList, hr);
         return false;
      }
      d3d12_log_verbose("pfnBarrier: command list %p: pBarriers[%u] discard of "
                        "AFBC texture %p subresource %u: header slice %u "
                        "offset=%llu size=%llu zeroed through VkBuffer %p",
                        hCommandList.pDrvPrivate, (unsigned)item->index,
                        (const void *)item->resource, (unsigned)index, slice,
                        (unsigned long long)slice_offset,
                        (unsigned long long)size, buffer);
   }
   return true;
}

/* 处理一个丢弃项。
 *
 * 单子资源区间（NumMipLevels 为 0 的单个下标）：区间已经给出唯一子资源的下标，
 * 直接用 range.index；不再由 first_mip、first_layer、first_plane 与三个计数重算。
 *
 * 全部与三段区间：按下标公式（d3d12_layout_rules_subresource_index）逐个展开，
 * mip、层、平面的次序即下标从小到大。直接列表上导出函数回假时这一项剩下的子资
 * 源不再处理，下一项仍然；计算与复制列表上跳过当前子资源不影响后续项，后端失败
 * 则由共享状态停止整次调用的丢弃。 */
static void
ebar_discard_item_run(D3D12DDI_HCOMMANDLIST hCommandList,
                      struct d3d12_device *dev,
                      const struct ebar_discard_item *item, bool direct,
                      const char *queue_name, struct ebar_discard_fill *fill)
{
   unsigned mip;
   unsigned layer;
   unsigned plane;

   if (fill->failed)
      return;
   if (item->range.single) {
      ebar_discard_one(hCommandList, dev, item, item->range.index, direct,
                       queue_name, fill);
      return;
   }

   for (plane = 0; plane < item->range.plane_count; plane++) {
      for (layer = 0; layer < item->range.layer_count; layer++) {
         for (mip = 0; mip < item->range.mip_count; mip++) {
            const uint64_t index = d3d12_layout_rules_subresource_index(
               item->mips, item->layers, item->range.first_mip + mip,
               item->range.first_layer + layer,
               item->range.first_plane + plane);

            if (!ebar_discard_one(hCommandList, dev, item, index, direct,
                                  queue_name, fill))
               return; /* 直接列表停止本项；写零失败停止整次调用。 */
         }
      }
   }
}

void APIENTRY
d3d12_cmd_list_barrier(D3D12DDI_HCOMMANDLIST hCommandList, UINT32 NumBarriers,
                       const D3D12DDIARG_BARRIER_0094 *pBarriers)
{
   struct d3d12_device *dev;
   void *cmdbuf;
   const struct d3d12_cmd_list *list;
   D3D12DDI_COMMAND_QUEUE_FLAGS queue_flags;
   struct d3d12_barrier_combine combine;
   struct ebar_discard_item *discards = NULL;
   struct ebar_discard_fill fill;
   unsigned discard_count = 0;
   bool discard_alloc_failed = false;
   bool direct;
   UINT32 i;
   unsigned j;

   /* 与 d3d12_cmd_list_recording_target 同一份解析（结束开着的渲染通道），
    * 另交出列表对象：换算与布局核对要列表的 QueueFlags。 */
   list = d3d12_cmd_list_dispatch_target(hCommandList, "pfnBarrier", &dev,
                                         &cmdbuf);
   if (list == NULL)
      return;
   queue_flags = d3d12_cmd_list_queue_flags(list);

   if (NumBarriers == 0) {
      d3d12_log_verbose("pfnBarrier: command list %p: count 0, nothing "
                        "recorded",
                        hCommandList.pDrvPrivate);
      return;
   }
   if (pBarriers == NULL) {
      D3D12_LOG_ONCE("enhanced barrier null array",
                     "pfnBarrier: command list %p: invalid argument: "
                     "pBarriers is NULL but NumBarriers=%u, the call is "
                     "skipped",
                     hCommandList.pDrvPrivate, (unsigned)NumBarriers);
      return;
   }

   d3d12_barrier_combine_init(&combine);

   for (i = 0; i < NumBarriers; i++) {
      const D3D12DDIARG_BARRIER_0094 *barrier = &pBarriers[i];
      uint32_t sync_before = 0;
      uint32_t sync_after = 0;
      uint32_t access_before = 0;
      uint32_t access_after = 0;
      uint32_t layout_before = 0;
      uint32_t layout_after = 0;
      uint32_t sub[6] = { 0, 0, 0, 0, 0, 0 };
      uint64_t bytes_begin = 0;
      uint64_t bytes_end = 0;
      uint64_t src_stages = D3D12_CMD_STAGE_NONE;
      uint64_t src_access = D3D12_CMD_ACCESS_NONE;
      uint64_t dst_stages = D3D12_CMD_STAGE_NONE;
      uint64_t dst_access = D3D12_CMD_ACCESS_NONE;
      enum d3d12_ebar_split split = D3D12_EBAR_SPLIT_NONE;
      bool deferred = false;
      bool range_ok = true;
      const char *range_field = NULL;
      unsigned range_mips = 0;
      unsigned range_layers = 0;
      unsigned range_planes = 0;
      /* 纹理项给丢弃判定的数据：纹理屏障、资源描述与已核过的区间。丢弃的判定
       * 放在拆分判定之后，纹理分支只把它们记下来。 */
      const D3D12DDI_TEXTURE_BARRIER_0088 *discard_texture = NULL;
      const D3D12DDIARG_CREATERESOURCE_0109 *discard_desc = NULL;
      struct d3d12_resource *discard_resource = NULL;
      struct d3d12_ebar_range discard_range = { 0 };

      switch ((unsigned)barrier->Type) {
      case D3D12DDI_BARRIER_TYPE_GLOBAL: {
         const D3D12DDI_GLOBAL_BARRIER_0088 *global =
            &barrier->GlobalBarrier;

         sync_before = (uint32_t)global->SyncBefore;
         sync_after = (uint32_t)global->SyncAfter;
         access_before = (uint32_t)global->AccessBefore;
         access_after = (uint32_t)global->AccessAfter;
         break;
      }
      case D3D12DDI_BARRIER_TYPE_TEXTURE: {
         const D3D12DDI_TEXTURE_BARRIER_0088 *texture =
            &barrier->TextureBarrier;
         const struct d3d12_resource *resource =
            (const struct d3d12_resource *)texture->hResource.pDrvPrivate;
         const D3D12DDIARG_CREATERESOURCE_0109 *desc;
         struct d3d12_ebar_range range;

         if (resource == NULL || !d3d12_resource_is_created(resource)) {
            EBAR_REASON("texture resource",
                        "TextureBarrier.hResource=%p is not a created texture, "
                        "the barrier is skipped",
                        (const void *)resource);
            continue;
         }
         desc = d3d12_resource_desc(resource);
         if (desc == NULL || desc->ResourceType == D3D12DDI_RT_BUFFER) {
            EBAR_REASON("texture resource",
                        "TextureBarrier.hResource=%p is not a texture, the "
                        "barrier is skipped",
                        (const void *)resource);
            continue;
         }

         sync_before = (uint32_t)texture->SyncBefore;
         sync_after = (uint32_t)texture->SyncAfter;
         access_before = (uint32_t)texture->AccessBefore;
         access_after = (uint32_t)texture->AccessAfter;
         layout_before = (uint32_t)texture->LayoutBefore;
         layout_after = (uint32_t)texture->LayoutAfter;
         /* 子资源区间按建立时收下的描述展开（mip × 层 × 平面），与纹理模块
          * 建对象时用的是同一组纯函数。越界只写原因、仍然并入，不交给丢弃。 */
         range_mips = d3d12_texture_rules_mip_levels(desc);
         range_layers = d3d12_texture_rules_layer_count(desc);
         range_planes = d3d12_format_plane_count(desc->Format);
         sub[0] = texture->Subresources.IndexOrFirstMipLevel;
         sub[1] = texture->Subresources.NumMipLevels;
         sub[2] = texture->Subresources.FirstArraySlice;
         sub[3] = texture->Subresources.NumArraySlices;
         sub[4] = texture->Subresources.FirstPlane;
         sub[5] = texture->Subresources.NumPlanes;
         range_ok = d3d12_ebar_subresource_range(&texture->Subresources,
                                                 range_mips, range_layers,
                                                 range_planes, &range,
                                                 &range_field) != 0;
         if (range_field == NULL)
            range_field = "Subresources";

         /* 丢弃的判定在拆分判定之后（见下面的注释）：纹理分支只把数据记下来。 */
         discard_texture = texture;
         discard_desc = desc;
         discard_resource = (struct d3d12_resource *)texture->hResource.pDrvPrivate;
         discard_range = range;
         break;
      }
      case D3D12DDI_BARRIER_TYPE_BUFFER: {
         const D3D12DDI_BUFFER_BARRIER_0088 *buffer =
            &barrier->BufferBarrier;
         const struct d3d12_resource *resource =
            (const struct d3d12_resource *)buffer->hResource.pDrvPrivate;
         const D3D12DDIARG_CREATERESOURCE_0109 *desc;

         if (resource == NULL || !d3d12_resource_is_created(resource)) {
            EBAR_REASON("buffer resource",
                        "BufferBarrier.hResource=%p is not a created buffer, "
                        "the barrier is skipped",
                        (const void *)resource);
            continue;
         }
         desc = d3d12_resource_desc(resource);
         if (desc == NULL || desc->ResourceType != D3D12DDI_RT_BUFFER) {
            EBAR_REASON("buffer resource",
                        "BufferBarrier.hResource=%p is not a buffer, the "
                        "barrier is skipped",
                        (const void *)resource);
            continue;
         }

         sync_before = (uint32_t)buffer->SyncBefore;
         sync_after = (uint32_t)buffer->SyncAfter;
         access_before = (uint32_t)buffer->AccessBefore;
         access_after = (uint32_t)buffer->AccessAfter;
         break;
      }
      case D3D12DDI_BARRIER_TYPE_RANGED:
         /* 区间屏障在 DDI 里没有同步与访问字段（只有 Flags、资源、子资源与
          * 字节区间），固定按全部阶段的内存写到读写。 */
         bytes_begin = barrier->RangedBarrier.Range.Begin;
         bytes_end = barrier->RangedBarrier.Range.End;
         break;
      default:
         EBAR_REASON("type",
                     "Type=%u is not one of D3D12DDI_BARRIER_TYPE (0..3), "
                     "the barrier is skipped",
                     (unsigned)barrier->Type);
         continue;
      }

      /* 拆分：两侧都是 SPLIT 的项互相矛盾；全局屏障没有可延后的状态，任一侧
       * 为 SPLIT 都拒。 */
      split = d3d12_ebar_split_plan(sync_before, sync_after);
      if (split == D3D12_EBAR_SPLIT_INVALID) {
         EBAR_REASON("split both sides",
                     "SyncBefore=0x%x and SyncAfter=0x%x both use SPLIT, the "
                     "barrier is skipped",
                     (unsigned)sync_before, (unsigned)sync_after);
         continue;
      }
      if (barrier->Type == D3D12DDI_BARRIER_TYPE_GLOBAL &&
          split != D3D12_EBAR_SPLIT_NONE) {
         EBAR_REASON("global split",
                     "GlobalBarrier.SyncBefore=0x%x SyncAfter=0x%x uses SPLIT, "
                     "the barrier is skipped",
                     (unsigned)sync_before, (unsigned)sync_after);
         continue;
      }
      /* 丢弃放在拆分判定之后：两侧都是 SPLIT 的项按判定条件整
       * 项跳过（上面已经 continue），不记丢弃也不写丢弃的原因；SyncAfter 为 SPLIT
       * 的项延后不录、SyncBefore 为 SPLIT 的项源阶段按全部阶段，两者的屏障都仍然
       * 并入，丢弃落在屏障开头，仍然记下。其余判定条件相同：纹理屏障、
       * Flags 带 DISCARD、LayoutBefore 为 UNDEFINED、区间合法、资源带 RT 或 DS
       * 标志。LayoutBefore 不是 UNDEFINED 写一次原因、忽略这一位；其余纹理没有
       * 可清附件的压缩元数据，只写详细行。区间越界的原因由下面逐项判定的那一段
       * 写（延后的项不进那一段，不写这条原因），越界项不交给丢弃。 */
      if (discard_texture != NULL &&
          ((uint32_t)discard_texture->Flags &
           (uint32_t)D3D12DDI_TEXTURE_BARRIER_FLAG_DISCARD) != 0) {
         if (layout_before != (uint32_t)D3D12DDI_BARRIER_LAYOUT_UNDEFINED) {
            EBAR_REASON("discard layout",
                        "TextureBarrier.Flags=0x%x has DISCARD but "
                        "LayoutBefore=0x%x is not UNDEFINED, the discard is "
                        "not done",
                        (unsigned)discard_texture->Flags,
                        (unsigned)layout_before);
         } else if (!range_ok) {
            /* 越界项不交给丢弃（原因由下面逐项判定的那一段写；延后的项不进那
             * 一段，因此没有这条原因）。 */
         } else if (((unsigned)discard_desc->Flags &
                     (unsigned)(D3D12DDI_RESOURCE_FLAG_0003_RENDER_TARGET |
                                D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL)) ==
                    0) {
            d3d12_log_verbose("pfnBarrier: command list %p: pBarriers[%u] "
                              "TextureBarrier.hResource=%p (Flags=0x%x) is not "
                              "a render target or depth stencil texture, the "
                              "discard has no effect",
                              hCommandList.pDrvPrivate, (unsigned)i,
                              (const void *)discard_resource,
                              (unsigned)discard_desc->Flags);
         } else {
            if (discards == NULL && !discard_alloc_failed) {
               /* 一项屏障最多记一个丢弃项，按 NumBarriers 一次分配即够用。 */
               if ((size_t)NumBarriers > SIZE_MAX / sizeof(*discards)) {
                  EBAR_REASON("discard alloc",
                              "the %u discard item(s) of this call are too "
                              "large for one array, the discards are not done",
                              (unsigned)NumBarriers);
                  discard_alloc_failed = true;
               } else {
                  discards = (struct ebar_discard_item *)malloc(
                     (size_t)NumBarriers * sizeof(*discards));
                  if (discards == NULL) {
                     EBAR_REASON("discard alloc",
                                 "cannot allocate the %u discard item(s) of "
                                 "this call, the discards are not done",
                                 (unsigned)NumBarriers);
                     discard_alloc_failed = true;
                  }
               }
            }
            if (discards != NULL) {
               struct ebar_discard_item *item = &discards[discard_count++];

               item->resource = discard_resource;
               item->range = discard_range;
               item->mips = range_mips;
               item->layers = range_layers;
               item->planes = range_planes;
               item->index = i;
            }
         }
      }
      if (split == D3D12_EBAR_SPLIT_BEGIN) {
         /* 拆分前半：只记详细行，等配对的后半（SyncBefore 为 SPLIT）那一项
          * 才录。 */
         deferred = true;
      } else if (barrier->Type == D3D12DDI_BARRIER_TYPE_RANGED) {
         /* 区间屏障没有同步与访问字段：固定按全部阶段的内存写到读写，只核
          * Flags 的已知位。 */
         const uint32_t flags = (uint32_t)barrier->RangedBarrier.Flags;
         const uint32_t known =
            (uint32_t)(D3D12DDI_RANGED_BARRIER_FLAG_ATOMIC_COPY_0094 |
                       D3D12DDI_RANGED_BARRIER_FLAG_ACQUIRE_0094 |
                       D3D12DDI_RANGED_BARRIER_FLAG_RELEASE_0094);

         src_stages = D3D12_BARRIER_ALL_SRC_STAGES;
         src_access = D3D12_BARRIER_ALL_SRC_ACCESS;
         dst_stages = D3D12_BARRIER_ALL_DST_STAGES;
         dst_access = D3D12_BARRIER_ALL_DST_ACCESS;
         if ((flags & ~known) != 0) {
            EBAR_REASON("ranged flags",
                        "RangedBarrier.Flags=0x%x has unknown bits, the "
                        "barrier is combined anyway",
                        (unsigned)flags);
         }
      } else {
         ebar_sync_convert(hCommandList, i, "SyncBefore", sync_before,
                           queue_flags, &src_stages);
         ebar_access_convert(hCommandList, i, "AccessBefore", access_before,
                             &src_access);
         ebar_sync_convert(hCommandList, i, "SyncAfter", sync_after,
                           queue_flags, &dst_stages);
         ebar_access_convert(hCommandList, i, "AccessAfter", access_after,
                             &dst_access);
         ebar_pair_check(hCommandList, i, "SyncBefore", sync_before,
                         "AccessBefore", access_before);
         ebar_pair_check(hCommandList, i, "SyncAfter", sync_after,
                         "AccessAfter", access_after);
         /* 拆分后半要等前半之前、即全部结束的工作：源阶段按全部阶段，源访问
          * 仍然换算（与 vkd3d-proton 的同一处一致）。 */
         if (split == D3D12_EBAR_SPLIT_END)
            src_stages = D3D12_CMD_STAGE_ALL_COMMANDS;

         if (barrier->Type == D3D12DDI_BARRIER_TYPE_TEXTURE) {
            ebar_layout_check(hCommandList, i, "LayoutBefore", layout_before,
                              queue_flags);
            ebar_layout_check(hCommandList, i, "LayoutAfter", layout_after,
                              queue_flags);
            /* 子资源区间越界：写一行原因、仍然并入，不交给丢弃。 */
            if (!range_ok) {
               EBAR_REASON("texture range",
                           "Subresources.%s is out of range (mips %u, layers "
                           "%u, planes %u), the barrier is combined anyway",
                           range_field, range_mips, range_layers,
                           range_planes);
            }
         }
      }

      d3d12_log_verbose("pfnBarrier: command list %p: pBarriers[%u] Type=%u "
                        "sync 0x%x->0x%x access 0x%x->0x%x layouts "
                        "0x%x->0x%x subresources mip %u+%u layer %u+%u plane "
                        "%u+%u bytes 0x%llx..0x%llx combines to stages "
                        "0x%llx->0x%llx access 0x%llx->0x%llx%s",
                        hCommandList.pDrvPrivate, (unsigned)i,
                        (unsigned)barrier->Type, (unsigned)sync_before,
                        (unsigned)sync_after, (unsigned)access_before,
                        (unsigned)access_after, (unsigned)layout_before,
                        (unsigned)layout_after, (unsigned)sub[0],
                        (unsigned)sub[1], (unsigned)sub[2], (unsigned)sub[3],
                        (unsigned)sub[4], (unsigned)sub[5],
                        (unsigned long long)bytes_begin,
                        (unsigned long long)bytes_end,
                        (unsigned long long)d3d12_barrier_stages_for_access(
                              src_stages, src_access),
                        (unsigned long long)d3d12_barrier_stages_for_access(
                              dst_stages, dst_access),
                        (unsigned long long)src_access,
                        (unsigned long long)dst_access,
                        deferred ? " (split begin, deferred)" : "");

      if (!deferred) {
         d3d12_barrier_combine_add(&combine, src_stages, src_access, dst_stages,
                                   dst_access);
      }
   }

   if (combine.full_count == 0) {
      d3d12_log_verbose("pfnBarrier: command list %p: no barrier recorded from "
                        "%u item(s)",
                        hCommandList.pDrvPrivate, (unsigned)NumBarriers);
   } else {
      if (dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL) {
         D3D12_LOG_ONCE("no command barrier backend",
                        "pfnBarrier: command list %p: this build has no command "
                        "barrier backend, the global barrier is not recorded",
                        hCommandList.pDrvPrivate);
         d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
         goto done;
      }
      {
         HRESULT hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf, combine.src_stages,
                                                combine.src_access,
                                                combine.dst_stages,
                                                combine.dst_access);

         if (FAILED(hr)) {
            D3D12_LOG_ONCE("backend barrier failed",
                           "pfnBarrier: command list %p: backend cmd_barrier "
                           "returned HRESULT 0x%08lx (%u item(s) combined, "
                           "stages 0x%llx->0x%llx, access 0x%llx->0x%llx), the "
                           "global barrier is not recorded",
                           hCommandList.pDrvPrivate, (unsigned long)hr,
                           combine.full_count,
                           (unsigned long long)combine.src_stages,
                           (unsigned long long)combine.dst_stages,
                           (unsigned long long)combine.src_access,
                           (unsigned long long)combine.dst_access);
            d3d12_cmd_list_backend_failed(hCommandList, hr);
            goto done;
         }
      }
      d3d12_log_verbose("pfnBarrier: command list %p: %u item(s), %u combined "
                        "into one global barrier: stages 0x%llx->0x%llx, "
                        "access 0x%llx->0x%llx",
                        hCommandList.pDrvPrivate, (unsigned)NumBarriers,
                        combine.full_count,
                        (unsigned long long)combine.src_stages,
                        (unsigned long long)combine.dst_stages,
                        (unsigned long long)combine.src_access,
                        (unsigned long long)combine.dst_access);
   }

   /* 丢弃按项的次序处理，合成条数为 0 时照做。计算与复制列表共享一份写零状态：
    * 第一次确有填充时先录一条全阶段屏障，全部填充成功后再录一条；出错时不再录
    * 任何命令。直接列表的待清零路径不读这份状态的填充字段。 */
   direct = (unsigned)d3d12_queue_flags_type(queue_flags) ==
            (unsigned)D3D12DDI_COMMAND_QUEUE_FLAG_3D;
   fill.cmdbuf = cmdbuf;
   fill.before_recorded = false;
   fill.failed = false;
   for (j = 0; j < discard_count; j++) {
      ebar_discard_item_run(hCommandList, dev, &discards[j], direct,
                            ebar_queue_name(queue_flags), &fill);
      if (fill.failed)
         break;
   }
   if (!direct && fill.before_recorded && !fill.failed)
      ebar_discard_fill_barrier(hCommandList, dev, &fill);

done:
   free(discards);
}
