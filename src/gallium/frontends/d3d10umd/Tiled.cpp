/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Tiled.cpp --
 *    平铺资源 Tier 1 的前端部分。
 *
 *    一、职责
 *    平铺池与平铺资源的参数判定在 UmdPolicy.h（TiledResourceVerdictFor、
 *    TilePoolVerdictFor、TilePoolResizeVerdictFor），块形状与打包 mip 的布局在
 *    TileLayout.h 的纯函数，
 *    本文件把两者接起来：算出整份资源的块数与最少字节数，再调 panfrost 的
 *    私有入口把布局落进预留的 GPU 地址段。建资源入口的拒绝与日志在
 *    Resource.cpp（它拿得到 DDI 的结构与 SetError）。
 *
 *    本文件还接下面这些 DDI 入口：
 *    - pfnUpdateTileMappings（TiledUpdateTileMappings）与 pfnCopyTileMappings
 *      （TiledCopyTileMappings）：两个入口只做参数解析与改表，之后同一个
 *      TiledApplyMappingChange 按调用前后两张表的逐块差生成页表更新、调整
 *      池分配的引用计数；失败时表恢复原状。
 *    - pfnResizeTilePool（TiledResizeTilePool）：增长时复用旧段或新建分配，
 *      缩小时只降可用大小并放掉没有引用的段。
 *    - pfnTiledResourceBarrier（TiledResourceBarrier）：提交待执行批次并加
 *      内存屏障。
 *    - pfnOfferResources / pfnReclaimResources 的平铺池分支
 *      （TiledPoolAllocationCount、TiledPoolOffer、TiledPoolReclaim）：池按
 *      全部分配让出与收回，平铺资源本身不让出。
 *    - pfnCopyTiles、pfnUpdateTiles（TiledCopyTiles、TiledUpdateTiles）：经
 *      CPU 按 64 KiB 块拷贝或更新。
 *
 *    二、GPU 地址
 *    平铺纹理没有普通 BO：panfrost 的 panfrost_resource_create_gpu_va 建一块
 *    只有 GPU 地址的身份分配，按前端给的两项约束（行对齐 4096、层距按
 *    64 KiB 对齐）排出 panfrost 自己的 U 形交错布局，预留段长取布局字节数
 *    向上取整到 64 KiB（panfrost_wddm_tile_reservation_size 回给前端）；排不了
 *    时入口返回 NULL 并写原因。建立之后取 panfrost 实际的逐级起点、行距、采样
 *    平面步长与层距（TiledQueryImageLayout：gallium 的 resource_get_param 加
 *    panfrost_resource_gpu_va_sample_stride），由它算出打包块数、与块号空间
 *    逐级核对，块到地址段也按这份实际布局分段，前端不复写 panfrost 的布局
 *    公式。块的页表映射由映射更新路径做。
 *
 *    三、打包 mip 的块数
 *    建立之后按实际布局取第一个打包 mip 的起点到最后一级末尾的字节数
 *    （TileLayout.h 的 PackedBytesFromImageLayout），再向上取整到 64 KiB，记在
 *    资源上（tiled_packed_tiles）。pfnGetMipPacking 只在资源建好之后调用
 *    [SDK: um/d3d10umddi.h 的 pfnGetMipPacking]，建立之前不需要块数。
 *
 *    四、平铺缓冲
 *    Tier 1 也允许平铺缓冲。平铺缓冲按线性布局建立：一个 64 KiB 块是一段
 *    连续地址，没有 U 形交错与数组步长。panfrost 的私有入口按 PIPE_BUFFER
 *    走线性布局，预留段长是块数 × 64 KiB。缓冲的块直接映到平铺池的块，
 *    读写经池块的 CPU 映射；纹理的块经暂存副本与 blit。
 *
 *    五、拷贝与更新
 *    CopyTiles、UpdateTiles 经 CPU：线性缓冲一侧用 buffer_map，纹理一侧用
 *    panfrost 的暂存拷贝路径。映射表判定 NULL：读 NULL 块得 0，写 NULL 块
 *    丢弃。NO_OVERWRITE 只用于目的侧：目的地址没有被尚未完成的 GPU 工作引用
 *    时映射不等。源侧仍要等：TILED→LINEAR 的源数据在平铺池的块里，池块不在
 *    批次 BO 表里，panfrost_ptr_map 的等待等不到写平铺缓冲的批次，因此这个
 *    方向一律先等 GPU 空闲。
 *
 *    六、池的生存期
 *    池的存储（段表与各次分配，TiledPoolState）与池对象分开：池对象与每个
 *    映射表里还有映射块的平铺资源各算一个持有者，运行时在仍有映射时销毁池
 *    对象，存储保留到最后一个映射消失 [规格 5.9.2.7]。池与分配的身份取进程内
 *    单调递增的计数，不取地址。引用计数失衡时写一行并钉住该段。
 *
 *    七、开关与软件屏
 *    panfrost 的私有入口只在 D3D10UMD_HAVE_PANFROST_OFFER 档编（meson.build
 *    的条件与 PresentKit 相同）。软件屏没有这个入口，也不报 Tier 1，建平铺
 *    资源时不会走到这里。
 * 文档：D11-OPT-TILE
 */

#include "Resource.h"

#include "State.h"
#include "TileLayout.h"
#include "TileMapping.h"
#include "UmdPolicy.h"

#include "Debug.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>

#include <algorithm>
#include <atomic>

#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
/* panfrost 的头是 C 头，没有 extern "C"，本文件是 C++；像 DxgiFns.cpp 那样
 * 自己声明入口，类型只当不透明指针与定长结构用。结构与 pan_resource.h 的
 * panfrost_gpu_va_layout 同序同宽（两个 32 位字段）。 */
struct panfrost_gpu_va_layout_abi {
   uint32_t row_align_B;
   uint32_t array_align_B;
};

extern "C" struct pipe_resource *panfrost_resource_create_gpu_va(
   struct pipe_screen *screen, const struct pipe_resource *templat,
   const struct panfrost_gpu_va_layout_abi *layout, uint64_t *out_va);
extern "C" bool panfrost_resource_gpu_va_sample_stride(
   struct pipe_resource *prsc, unsigned level, uint64_t *out_stride_B);

/* 平铺池的让出与收回按全部走资源级入口，类型只当不透明指针。 */
struct panfrost_resource;
extern "C" bool panfrost_resource_offer(struct pipe_context *pctx,
                                        struct panfrost_resource *rsrc,
                                        unsigned priority);
extern "C" bool panfrost_resource_reclaim(struct panfrost_resource *rsrc);
#endif

/* 前端与 pan_context.c 共用的页表更新形状。字段与 pan_context.h 的
 * panfrost_tile_va_op 同序同宽（四个 64 位字段加一个 32 位标志）。 */
struct TileVaOpAbi {
   uint64_t va;
   uint64_t size;
   uint64_t alloc_size;
   uint64_t alloc_offset;
   uint32_t mapped;
};

#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
extern "C" int panfrost_wddm_tile_update_va(
   struct pipe_context *pctx, struct pipe_resource *tiled_res,
   struct pipe_resource *pool_res, const TileVaOpAbi *ops,
   uint32_t op_count, bool no_overwrite, uint64_t *out_done);
extern "C" int panfrost_wddm_tile_wait_idle(struct pipe_context *pctx);
extern "C" uint64_t
panfrost_wddm_tile_reservation_size(struct pipe_resource *tiled_res);
#else
/* 不带 panfrost 的档（softpipe）没有 pan_context.c 的平铺入口。平铺资源在
 * 建立时就被 TiledCreateTextureResource 的非 panfrost 分支拒绝，这里的桩
 * 只为链接：与 TiledCreateTextureResource 的非 panfrost 回退同一口径。 */
extern "C" int
panfrost_wddm_tile_update_va(struct pipe_context *pctx,
                             struct pipe_resource *tiled_res,
                             struct pipe_resource *pool_res,
                             const TileVaOpAbi *ops, uint32_t op_count,
                             bool no_overwrite, uint64_t *out_done)
{
   (void)pctx;
   (void)tiled_res;
   (void)pool_res;
   (void)ops;
   (void)op_count;
   (void)no_overwrite;
   if (out_done != nullptr)
      *out_done = 0;
   return -ENOSYS;
}

extern "C" int
panfrost_wddm_tile_wait_idle(struct pipe_context *pctx)
{
   (void)pctx;
   return -ENOSYS;
}

extern "C" uint64_t
panfrost_wddm_tile_reservation_size(struct pipe_resource *tiled_res)
{
   (void)tiled_res;
   return 0;
}

static bool
panfrost_resource_gpu_va_sample_stride(struct pipe_resource *prsc,
                                       unsigned level, uint64_t *out_stride_B)
{
   (void)prsc;
   (void)level;
   (void)out_stride_B;
   return false;
}
#endif

namespace {

/* U 形交错的行对齐与数组步长，固定值 [规格 5.9.2.8；panfrost 的平铺资源入口
 * 按这两个值认布局]。 */
static const uint32_t TILED_ROW_ALIGN_B = 4096;
static const uint32_t TILED_ARRAY_ALIGN_B = 64u * 1024u;

/* 平铺池与池分配的身份：整个进程内单调递增，跳过 0。不用池对象的地址：运行时
 * 释放池对象后常在同一地址建新池，地址相同会让新池被当成旧池（换池时不清表、
 * 继续使用已放掉的池状态）。池与分配共用一个计数，所以不同池的分配身份也不会
 * 相同，映射表只凭分配身份就能判断一条映射属于哪个池。32 位计数要建约 42 亿
 * 个池或分配才回绕。 */
uint32_t
TiledNextIdentity()
{
   static std::atomic<uint32_t> next{0};
   uint32_t id;

   do {
      id = next.fetch_add(1, std::memory_order_relaxed) + 1;
   } while (id == 0);
   return id;
}

/* 平铺池的存储：段表与每段的一次分配。池在增长时新建分配，缩小时只把可用大小
 * 降下来，整段都在新大小之外、且没有映射引用的分配才放掉。
 *
 * `segments` 与 `resources` 同下标：`segments` 直接交给 TileMapping.h 的解析
 * 与引用计数，`resources[i]` 是第 i 段的分配，池状态对每段各持一个引用（建池
 * 时的那块分配也另持一个，不依赖 Resource::resource）。
 *
 * 存储的生存期见 TileMapping.h 的 TilePoolLifetime：池对象与每个还有映射块的
 * 平铺资源各算一个持有者。池对象销毁时 `owner` 清空、`life.object_alive` 置
 * 假，存储在最后一个持有者放手后才放 [规格 5.9.2.7]。 */
struct TiledPoolState {
   Resource *owner;
   d3d10umd_tmap::TilePoolSegment *segments;
   struct pipe_resource **resources;
   uint32_t count;
   uint32_t capacity;
   uint64_t total_tiles;
   uint32_t pool_id;
   d3d10umd_tmap::TilePoolLifetime life;
};

/* 每个平铺资源一份映射表。Resource 的字段只放一个指针（State.h），表本身在
 * 这里分配；资源建立后第一次用到映射表时建，销毁时放。`pool` 是表里映射块
 * 所在的池：表里有映射块时不为 NULL，并持有该池存储的一个持有者名额；映射
 * 全部变为 NULL 时放手并置 NULL。表的 `pool_id` 记最后一次指定的池，即使
 * `pool` 已为 NULL 也保留，用来判断下一次调用是否换池。`image` 是平铺纹理
 * 在 panfrost 里的实际布局（TiledQueryImageLayout），块到地址段按它分段；
 * 平铺缓冲不用。 */
struct TiledResourceState {
   d3d10umd_tmap::TileMappingTable table;
   TiledPoolState *pool;
   d3d10umd_tile::TiledImageLayout image;
};

/* 平铺纹理在 panfrost 里的实际布局：经 gallium 的 resource_get_param 逐级取
 * 第 0 层的 PIPE_RESOURCE_PARAM_OFFSET 与 PIPE_RESOURCE_PARAM_STRIDE，再取一次
 * PIPE_RESOURCE_PARAM_LAYER_STRIDE；采样平面步长 gallium 没有，逐级取 panfrost
 * 的 panfrost_resource_gpu_va_sample_stride。第 n 层的起点按 n × 层距算，不逐层
 * 查询。取不到时返回 false 并在 `why` 写出级号与参数。 */
bool
TiledQueryImageLayout(const Resource *resource,
                      d3d10umd_tile::TiledImageLayout *image, char *why,
                      size_t why_len)
{
   struct pipe_resource *res = resource->resource;
   struct pipe_screen *screen = res != nullptr ? res->screen : nullptr;
   const d3d10umd_tile::FormatDesc desc =
      d3d10umd_tile::TileFormatForDxgi((unsigned)resource->Format);

   memset(image, 0, sizeof(*image));
   if (screen == nullptr || screen->resource_get_param == nullptr) {
      snprintf(why, why_len, "the screen has no resource_get_param");
      return false;
   }
   if (resource->MipLevels == 0 ||
       resource->MipLevels > d3d10umd_tile::TILE_MAX_MIP_LEVELS) {
      snprintf(why, why_len, "mip levels %u are outside 1..%u",
               (unsigned)resource->MipLevels,
               d3d10umd_tile::TILE_MAX_MIP_LEVELS);
      return false;
   }

   image->mip_levels = resource->MipLevels;
   image->array_size = res->array_size;
   image->sample_count = res->nr_samples != 0 ? res->nr_samples : 1;

   uint64_t layer_stride = 0;
   if (!screen->resource_get_param(screen, nullptr, res, 0, 0, 0,
                                   PIPE_RESOURCE_PARAM_LAYER_STRIDE, 0,
                                   &layer_stride)) {
      snprintf(why, why_len, "resource_get_param(LAYER_STRIDE) failed");
      return false;
   }
   image->layer_stride_B = layer_stride;

   for (uint32_t level = 0; level < image->mip_levels; ++level) {
      uint64_t offset = 0;
      uint64_t stride = 0;
      uint64_t sample_stride = 0;

      if (!screen->resource_get_param(screen, nullptr, res, 0, 0, level,
                                      PIPE_RESOURCE_PARAM_OFFSET, 0,
                                      &offset) ||
          !screen->resource_get_param(screen, nullptr, res, 0, 0, level,
                                      PIPE_RESOURCE_PARAM_STRIDE, 0,
                                      &stride)) {
         snprintf(why, why_len, "resource_get_param(OFFSET/STRIDE) failed at "
                  "mip %u", level);
         return false;
      }
      if (!panfrost_resource_gpu_va_sample_stride(res, level, &sample_stride)) {
         snprintf(why, why_len, "panfrost_resource_gpu_va_sample_stride failed "
                  "at mip %u", level);
         return false;
      }
      if (!d3d10umd_tile::TiledMipLayoutFromParams(
             desc.format, offset, stride, sample_stride, &image->mips[level])) {
         snprintf(why, why_len, "mip %u: offset=%llu stride=%llu "
                  "sample_stride=%llu do not form a U-interleaved layout",
                  level, (unsigned long long)offset,
                  (unsigned long long)stride,
                  (unsigned long long)sample_stride);
         return false;
      }
   }
   return true;
}

/* 按分配身份取该段的分配。找不到返回 NULL。 */
struct pipe_resource *
TiledPoolResourceFor(const TiledPoolState *state, uint32_t allocation)
{
   if (state == nullptr)
      return nullptr;
   for (uint32_t i = 0; i < state->count; ++i) {
      if (state->segments[i].allocation == allocation)
         return state->resources[i];
   }
   return nullptr;
}

/* 段表末尾加一段。`resource` 的一个引用转交给池状态。 */
bool
TiledPoolAddAllocation(TiledPoolState *state, struct pipe_resource *resource,
                       uint64_t first_tile, uint64_t tile_count,
                       uint32_t allocation)
{
   if (state == nullptr)
      return false;

   if (state->count == state->capacity) {
      const uint32_t capacity = state->capacity != 0 ? state->capacity * 2 : 4;
      d3d10umd_tmap::TilePoolSegment *segments =
         (d3d10umd_tmap::TilePoolSegment *)realloc(
            state->segments, (size_t)capacity * sizeof(*segments));
      if (segments == nullptr)
         return false;
      state->segments = segments;
      struct pipe_resource **resources = (struct pipe_resource **)realloc(
         state->resources, (size_t)capacity * sizeof(*resources));
      if (resources == nullptr)
         return false;
      state->resources = resources;
      state->capacity = capacity;
   }

   d3d10umd_tmap::TilePoolSegment &segment = state->segments[state->count];
   segment.first_tile = (uint32_t)first_tile;
   segment.tile_count = (uint32_t)tile_count;
   segment.allocation = allocation;
   segment.refs = 0;
   state->resources[state->count] = resource;
   ++state->count;
   return true;
}

/* 放掉池的全部存储。只在存储的生存期结束时调用（池对象已销毁、没有平铺资源
 * 再映射到这个池），这时所有段都不再被任何映射表引用。 */
void
TiledPoolStorageFree(TiledPoolState *state)
{
   for (uint32_t i = 0; i < state->count; ++i)
      pipe_resource_reference(&state->resources[i], nullptr);
   free(state->segments);
   free(state->resources);
   free(state);
}

/* 建池状态：第一次用到池时分配。建池时的那块分配由池状态另持一个引用，池
 * 对象销毁、Resource::resource 被放掉之后仍然有效。 */
TiledPoolState *
TiledPoolStateFor(Resource *pool)
{
   TiledPoolState *state = (TiledPoolState *)pool->tiled_state;

   if (state != nullptr)
      return state;

   state = (TiledPoolState *)calloc(1, sizeof(*state));
   if (state == nullptr)
      return nullptr;

   state->owner = pool;
   state->pool_id = TiledNextIdentity();
   state->life.object_alive = true;
   state->life.mapping_holders = 0;
   state->total_tiles =
      (uint64_t)pool->tile_pool_bytes / d3d10umd_tile::TILE_BYTES;

   if (state->total_tiles != 0) {
      struct pipe_resource *initial = nullptr;

      pipe_resource_reference(&initial, pool->resource);
      if (initial == nullptr ||
          !TiledPoolAddAllocation(state, initial, 0, state->total_tiles,
                                  TiledNextIdentity())) {
         pipe_resource_reference(&initial, nullptr);
         TiledPoolStorageFree(state);
         return nullptr;
      }
   }
   pool->tiled_state = state;
   return state;
}

/* 放掉一段并从表里摘掉。池对象还在、且这段是建池时的那块分配时，连
 * Resource::resource 的引用一起放，内存才真正还回去；DestroyResource 随后对
 * NULL 做 unref 是空操作。 */
void
TiledPoolFreeSegment(TiledPoolState *state, uint32_t index)
{
   struct pipe_resource *resource = state->resources[index];

   if (resource != nullptr && state->owner != nullptr &&
       state->owner->resource == resource)
      pipe_resource_reference(&state->owner->resource, nullptr);
   pipe_resource_reference(&resource, nullptr);

   for (uint32_t i = index + 1; i < state->count; ++i) {
      state->segments[i - 1] = state->segments[i];
      state->resources[i - 1] = state->resources[i];
   }
   --state->count;
}

/* 放掉池分配之前等 GPU 空闲。池分配只经平铺资源的别名地址被访问，不在批次
 * 的 BO 表里，BO 缓存按访问记录判它空闲；放掉的分配可能还被未完成的批次经旧
 * 页表访问，不等就会被别的资源复用 [规格 5.9.2.7："GPU accesses completed"]。
 * `gpu_idle` 为真时调用方已经等过。等待失败时写一行原因，仍然放掉：等待只在
 * 设备丢失时失败，这时已没有可等的 GPU 工作。 */
void
TiledPoolWaitBeforeFree(struct pipe_context *pipe, const TiledPoolState *state,
                        bool gpu_idle, const char *entry, const char *what)
{
   if (gpu_idle)
      return;

   const int ret = panfrost_wddm_tile_wait_idle(pipe);
   if (ret != 0) {
      static unsigned log_cnt = 0;
      if (d3d10umd_log_slot(&log_cnt))
         DebugPrintf("%s #%u: idle wait before freeing %s failed (object=pool "
                     "pool=%u field=ret value=%d); it is freed anyway\n", entry,
                     log_cnt, what, state->pool_id, ret);
   }
}

/* 整段都在可用大小之外、且没有映射引用的分配放掉（钉住的段不放）。缩小时、
 * 每次映射变化之后与资源销毁时都调一次；有要放的段时先按
 * TiledPoolWaitBeforeFree 等 GPU 空闲，与池存储整体结束（TiledPoolRelease）
 * 同一条等待。 */
uint32_t
TiledPoolReleaseUnused(struct pipe_context *pipe, TiledPoolState *state,
                       bool gpu_idle, const char *entry)
{
   uint32_t freed = 0;
   bool any = false;

   if (state == nullptr)
      return 0;
   for (uint32_t i = 0; i < state->count && !any; ++i)
      any = d3d10umd_tmap::TilePoolSegmentReleasable(state->segments[i],
                                                     state->total_tiles);
   if (!any)
      return 0;

   TiledPoolWaitBeforeFree(pipe, state, gpu_idle, entry, "tile pool segments");
   for (uint32_t i = 0; i < state->count;) {
      if (d3d10umd_tmap::TilePoolSegmentReleasable(state->segments[i],
                                                   state->total_tiles)) {
         TiledPoolFreeSegment(state, i);
         ++freed;
      } else {
         ++i;
      }
   }
   return freed;
}

/* 一次引用计数调整（TileMapping.h 的 ApplyTileMappingRefs）里有失衡时写一行
 * 原因：资源、第一次失衡的池、分配、原计数与操作，以及本次失衡的次数；失衡
 * 的段已被钉住。同一原因此后只计数。 */
void
TiledLogRefImbalance(const d3d10umd_tmap::TilePoolRefImbalance &imbalance,
                     const TiledPoolState *old_pool,
                     const TiledPoolState *new_pool, const char *entry,
                     const void *resource)
{
   static unsigned log_cnt = 0;

   if (imbalance.count == 0)
      return;
   const TiledPoolState *pool = imbalance.add ? new_pool : old_pool;
   if (d3d10umd_log_slot(&log_cnt))
      DebugPrintf("%s #%u: tile pool reference imbalance (object=pool pool=%u "
                  "resource=%p field=refs allocation=%u value=%u op=%s "
                  "count=%u): %s; the segment is kept until the pool storage "
                  "ends\n", entry, log_cnt, pool != nullptr ? pool->pool_id : 0u,
                  resource, imbalance.allocation, imbalance.refs_before,
                  imbalance.add ? "add" : "sub", imbalance.count,
                  d3d10umd_tmap::TilePoolRefVerdictText(imbalance.verdict));
}

/* 按调用前后两张表的差调整引用计数。池为 NULL 时按没有段处理（失衡）。 */
d3d10umd_tmap::TilePoolRefImbalance
TiledApplyRefs(const d3d10umd_tmap::TileMapping *before,
               const d3d10umd_tmap::TileMapping *after, uint64_t tile_count,
               TiledPoolState *old_pool, TiledPoolState *new_pool)
{
   return d3d10umd_tmap::ApplyTileMappingRefs(
      before, after, tile_count,
      old_pool != nullptr ? old_pool->segments : nullptr,
      old_pool != nullptr ? old_pool->count : 0,
      new_pool != nullptr ? new_pool->segments : nullptr,
      new_pool != nullptr ? new_pool->count : 0);
}

/* 平铺资源开始映射到这个池：多一个持有者。 */
void
TiledPoolHold(TiledPoolState *state)
{
   d3d10umd_tmap::TilePoolLifetimeHold(&state->life);
}

/* 平铺资源不再映射到这个池：少一个持有者；池对象已销毁且没有持有者时放掉
 * 存储，放之前按 TiledPoolWaitBeforeFree 等 GPU 空闲。 */
void
TiledPoolRelease(struct pipe_context *pipe, TiledPoolState *state,
                 bool gpu_idle, const char *entry)
{
   const d3d10umd_tmap::TilePoolReleaseVerdict verdict =
      d3d10umd_tmap::TilePoolLifetimeRelease(&state->life);

   if (verdict == d3d10umd_tmap::TPOOL_RELEASE_IMBALANCE) {
      static unsigned log_cnt = 0;
      if (d3d10umd_log_slot(&log_cnt))
         DebugPrintf("%s #%u: tile pool holder imbalance (object=pool pool=%u "
                     "field=mapping_holders value=0): the pool storage is "
                     "kept\n", entry, log_cnt, state->pool_id);
      return;
   }
   if (verdict != d3d10umd_tmap::TPOOL_RELEASE_ENDED)
      return;

   TiledPoolWaitBeforeFree(pipe, state, gpu_idle, entry, "the tile pool storage");
   TiledPoolStorageFree(state);
}

/* 增长时新建一块分配。模板与建池时相同：无绑定的 PIPE_BUFFER。 */
struct pipe_resource *
TiledPoolCreateAllocation(struct pipe_context *pipe, uint64_t bytes)
{
   struct pipe_screen *screen = pipe->screen;
   struct pipe_resource templat;

   memset(&templat, 0, sizeof templat);
   templat.target = PIPE_BUFFER;
   templat.format = PIPE_FORMAT_R8_UINT;
   templat.width0 = (unsigned)bytes;
   templat.height0 = 1;
   templat.depth0 = 1;
   templat.array_size = 1;
   templat.last_level = 0;
   templat.nr_samples = 1;
   templat.nr_storage_samples = 1;
   templat.bind = 0;
   templat.usage = PIPE_USAGE_DEFAULT;
   return screen->resource_create(screen, &templat);
}

TiledResourceState *
TiledStateFor(Resource *resource, const d3d10umd_tile::TextureTiling &tiling)
{
   TiledResourceState *state = (TiledResourceState *)resource->tiled_state;

   if (state != nullptr)
      return state;

   state = (TiledResourceState *)calloc(1, sizeof(*state));
   if (state == nullptr)
      return nullptr;

   /* 平铺纹理的地址段按 panfrost 的实际布局分段，建表时取一次。建立时
    * TiledResourceFinishCreate 已取过并核对过，这里取不到属于驱动内部
    * 不一致，写一行原因。 */
   if (!resource->tiled_buffer) {
      char why[160];
      if (!TiledQueryImageLayout(resource, &state->image, why, sizeof why)) {
         static unsigned log_cnt = 0;
         if (d3d10umd_log_slot(&log_cnt))
            DebugPrintf("TiledState #%u: REJECT resource=%p field=layout: %s\n",
                        log_cnt, (const void *)resource, why);
         free(state);
         return nullptr;
      }
   }

   d3d10umd_tmap::TileMapping *entries = nullptr;
   if (tiling.total_tiles != 0) {
      entries = (d3d10umd_tmap::TileMapping *)calloc(
         (size_t)tiling.total_tiles, sizeof(*entries));
      if (entries == nullptr) {
         free(state);
         return nullptr;
      }
   }
   d3d10umd_tmap::InitTileMappingTable(&state->table, entries,
                                       tiling.total_tiles,
                                       tiling.total_tiles);
   state->pool = nullptr;
   resource->tiled_state = state;
   return state;
}

/* 销毁时放掉前端状态。平铺池：池对象这一个持有者放手，存储在还有平铺资源
 * 映射到它时保留。平铺资源：映射表随资源放掉（池的引用由
 * TiledResourceDestroy 先减掉）。调用前 GPU 已空闲。 */
void
TiledStateFree(Resource *resource)
{
   if (resource->tile_pool) {
      TiledPoolState *state = (TiledPoolState *)resource->tiled_state;

      resource->tiled_state = nullptr;
      if (state == nullptr)
         return;
      state->owner = nullptr;
      if (d3d10umd_tmap::TilePoolLifetimeObjectDestroyed(&state->life))
         TiledPoolStorageFree(state);
      return;
   }

   TiledResourceState *state = (TiledResourceState *)resource->tiled_state;

   if (state == nullptr)
      return;
   free(state->table.entries);
   free(state);
   resource->tiled_state = nullptr;
}

/* 一次页表操作与它指向的分配身份。0 表示 NULL 映射（映到占位分配）。 */
struct TiledVaOp {
   TileVaOpAbi op;
   uint32_t allocation;
};

/* 按分配分组提交页表操作。一次调用只能带一个池分配的资源句柄，所以同一
 * 次更新里指向不同分配的块分几次提交；每块只出现一次，分组不改变结果。
 *
 * `submitted` 不为 NULL 时按下标标出交给过 panfrost_wddm_tile_update_va 的
 * 操作（含失败的那一组：一次调用失败时其中的操作可能已部分生效）。返回非 0
 * 时，调用方据此只把这些操作撤回到调用前的映射。 */
int
TiledSubmitVaOps(struct pipe_context *pipe, struct pipe_resource *tiled_res,
                 TiledPoolState *pool_state, const TiledVaOp *ops,
                 uint32_t op_count, bool no_overwrite, uint64_t *out_done,
                 bool *submitted)
{
   uint64_t done = 0;
   int ret = 0;

   if (out_done != nullptr)
      *out_done = 0;
   if (submitted != nullptr && op_count != 0)
      memset(submitted, 0, (size_t)op_count * sizeof(*submitted));
   if (op_count == 0) {
      return panfrost_wddm_tile_update_va(pipe, tiled_res, nullptr, nullptr, 0,
                                          no_overwrite, out_done);
   }

   uint32_t *order = (uint32_t *)malloc((size_t)op_count * sizeof(*order));
   TileVaOpAbi *group = (TileVaOpAbi *)malloc((size_t)op_count * sizeof(*group));
   if (order == nullptr || group == nullptr) {
      free(order);
      free(group);
      return -ENOMEM;
   }

   for (uint32_t i = 0; i < op_count; ++i)
      order[i] = i;
   std::sort(order, order + op_count, [ops](uint32_t a, uint32_t b) {
      return ops[a].allocation < ops[b].allocation;
   });

   for (uint32_t i = 0; i < op_count;) {
      const uint32_t allocation = ops[order[i]].allocation;
      struct pipe_resource *pool_res = nullptr;
      uint32_t group_count = 0;

      if (allocation != 0) {
         pool_res = TiledPoolResourceFor(pool_state, allocation);
         if (pool_res == nullptr) {
            ret = -EINVAL;
            break;
         }
      }

      while (i < op_count && ops[order[i]].allocation == allocation) {
         if (submitted != nullptr)
            submitted[order[i]] = true;
         group[group_count++] = ops[order[i]].op;
         ++i;
      }

      ret = panfrost_wddm_tile_update_va(pipe, tiled_res, pool_res, group,
                                         group_count, no_overwrite, &done);
      if (ret != 0)
         break;
   }

   free(order);
   free(group);
   if (ret == 0 && out_done != nullptr)
      *out_done = done;
   return ret;
}

/* 页表更新失败且撤回也失败之后调用。交出过的操作所指的新池分配可能仍映在
 * 平铺资源的地址上，而映射表已恢复成调用前的样子、没有为它们加引用。逐个
 * 钉住这些分配（缩池时不放），并让新池的存储多计一个持有者、此后不再放手
 * （销毁池对象时存储不结束），存储因此保留到进程结束，不会被放返回 BO 缓存
 * 再给别的资源复用 [规格 5.9.2.7]。 */
void
TiledPinUnrevertedAllocations(TiledPoolState *new_pool, const TiledVaOp *ops,
                              const bool *submitted, uint32_t op_count)
{
   bool pinned = false;

   if (new_pool == nullptr)
      return;
   for (uint32_t i = 0; i < op_count; ++i) {
      if (!submitted[i] || ops[i].allocation == 0)
         continue;
      if (d3d10umd_tmap::PinTilePoolSegment(new_pool->segments, new_pool->count,
                                            ops[i].allocation))
         pinned = true;
   }
   if (pinned)
      TiledPoolHold(new_pool);
}

} /* namespace */

d3d10umd_tile::TileShapeVerdict
TiledTextureLayoutFor(unsigned dxgi_format, unsigned sample_count,
                      unsigned width, unsigned height, unsigned mip_levels,
                      unsigned array_size, uint64_t packed_bytes,
                      struct TiledLayoutResult *result)
{
   using namespace d3d10umd_tile;

   if (result == nullptr)
      return TILE_SHAPE_REJECT_DIMENSION;

   const TileShapeVerdict verdict = DescribeTexture2DTiling(
      TileFormatForDxgi(dxgi_format), sample_count, width, height, mip_levels,
      array_size, packed_bytes, &result->tiling);
   if (verdict != TILE_SHAPE_OK)
      return verdict;

   result->packed_mips = result->tiling.packed_mips;
   result->packed_tiles = (uint32_t)result->tiling.packed_tiles;
   result->total_tiles = result->tiling.total_tiles;
   return TILE_SHAPE_OK;
}

void
TiledBufferLayoutFor(uint64_t size_bytes, struct TiledLayoutResult *result)
{
   if (result == nullptr)
      return;

   const uint64_t tiles = d3d10umd_tile::BufferTileCount(size_bytes);

   /* 缓冲的块号空间是一维的：一个块是 64 KiB 的连续字节。用 TextureTiling
    * 表示时把块宽当作 64 KiB、高当作 1，PlanRegion 的线性与盒区域都退化成
    * 从 X 起的连续块。打包 mip 与数组不适用。 */
   memset(&result->tiling, 0, sizeof(result->tiling));
   result->tiling.shape.width = d3d10umd_tile::TILE_BYTES;
   result->tiling.shape.height = 1;
   result->tiling.base_width = (uint32_t)size_bytes;
   result->tiling.base_height = 1;
   result->tiling.mip_levels = 1;
   result->tiling.array_size = 1;
   result->tiling.standard_mips = 1;
   result->tiling.standard_tiles = tiles;
   result->tiling.tiles_per_slice = tiles;
   result->tiling.total_tiles = tiles;
   result->tiling.packed_start_tile = tiles;

   result->total_tiles = tiles;
   result->packed_mips = 0;
   result->packed_tiles = 0;
}

struct pipe_resource *
TiledCreateTextureResource(struct pipe_screen *screen,
                           const struct pipe_resource *templat,
                           uint64_t *out_va)
{
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   const struct panfrost_gpu_va_layout_abi layout = {
      TILED_ROW_ALIGN_B,
      TILED_ARRAY_ALIGN_B,
   };

   return panfrost_resource_create_gpu_va(screen, templat, &layout, out_va);
#else
   (void)screen;
   (void)templat;
   if (out_va != nullptr)
      *out_va = 0;
   return nullptr;
#endif
}

struct pipe_resource *
TiledCreateBufferResource(struct pipe_screen *screen,
                          const struct pipe_resource *templat,
                          uint64_t *out_va)
{
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   /* 缓冲按线性布局，row_align_B 与 array_align_B 不适用，传 0。 */
   const struct panfrost_gpu_va_layout_abi layout = {
      0,
      0,
   };

   return panfrost_resource_create_gpu_va(screen, templat, &layout, out_va);
#else
   (void)screen;
   (void)templat;
   if (out_va != nullptr)
      *out_va = 0;
   return nullptr;
#endif
}

/* 按资源类型算布局：平铺缓冲走一维块号空间，纹理走二维布局。纹理的打包块数
 * 取建立时按实际布局定下、记在资源上的 tiled_packed_tiles（块数 × 64 KiB 经
 * PackedTileCount 取整仍是同一块数）。 */
static d3d10umd_tile::TileShapeVerdict
TiledResourceLayoutFor(const Resource *resource, struct TiledLayoutResult *layout)
{
   if (resource->tiled_buffer) {
      TiledBufferLayoutFor(resource->resource->width0, layout);
      return d3d10umd_tile::TILE_SHAPE_OK;
   }

   return TiledTextureLayoutFor(
      (unsigned)resource->Format, resource->resource->nr_samples,
      resource->resource->width0, resource->resource->height0,
      resource->MipLevels, resource->resource->array_size,
      (uint64_t)resource->tiled_packed_tiles * d3d10umd_tile::TILE_BYTES,
      layout);
}

/* 把 TileLayout.h 的段表拷成 TileMapping.h 的形状：段内偏移按段长累加，
 * 与 PanVK 的稀疏绑定同一口径。 */
static void
TiledFillResourceSegments(const d3d10umd_tile::TileAddressSegments &raw,
                          d3d10umd_tmap::ResourceTileSegments *out)
{
   uint64_t alloc_offset = 0;

   for (uint32_t i = 0; i < raw.count; ++i) {
      out->segments[i].offset_B = raw.segments[i].offset_B;
      out->segments[i].size_B = raw.segments[i].size_B;
      out->segments[i].alloc_offset_B = alloc_offset;
      alloc_offset += raw.segments[i].size_B;
   }
   out->count = raw.count;
}

/* 资源块号 → GPU 地址段。缓冲是一段 64 KiB 线性地址；纹理按 panfrost 的
 * 实际布局（state->image）逐行分段，打包块是一段连续地址。 */
static d3d10umd_tile::TileAddressVerdict
TiledResourceTileSegments(const Resource *resource,
                          const struct TiledLayoutResult &layout,
                          const TiledResourceState *state, uint64_t tile,
                          d3d10umd_tmap::ResourceTileSegments *out)
{
   if (resource->tiled_buffer) {
      d3d10umd_tile::TileAddressSegments raw;
      const d3d10umd_tile::TileAddressVerdict verdict =
         d3d10umd_tile::TileAddressSegmentsForBuffer(
            resource->resource->width0, tile, &raw);

      if (verdict != d3d10umd_tile::TILE_ADDRESS_OK)
         return verdict;
      TiledFillResourceSegments(raw, out);
      return d3d10umd_tile::TILE_ADDRESS_OK;
   }

   const d3d10umd_tile::FormatDesc desc =
      d3d10umd_tile::TileFormatForDxgi((unsigned)resource->Format);

   const unsigned samples =
      resource->resource->nr_samples != 0 ? resource->resource->nr_samples : 1;

   return d3d10umd_tmap::ResourceTileAddressSegments(
      layout.tiling, desc, samples, resource->resource->width0,
      resource->resource->height0, resource->MipLevels,
      resource->resource->array_size, state->image, tile, out);
}

void
TiledGetMipPacking(const struct Resource *resource, unsigned *pNumPackedMips,
                   unsigned *pNumTilesForPackedMips)
{
   if (pNumPackedMips != nullptr)
      *pNumPackedMips = 0;
   if (pNumTilesForPackedMips != nullptr)
      *pNumTilesForPackedMips = 0;

   if (resource == nullptr)
      return;

   if (!resource->tiled || resource->tiled_packed_mips == 0) {
      /* 没有打包 mip（含整份资源都是标准块与平铺缓冲）时两个出参都是 0，
       * 与规格一致 [规格 5.9.3.2]。不是平铺资源的调用属于运行时违约，写一行
       * 原因，仍返回 0。 */
      if (!resource->tiled) {
         static unsigned log_cnt = 0;
         if (d3d10umd_log_slot(&log_cnt)) {
            DebugPrintf("GetMipPacking #%u: resource=%p is not a tiled resource "
                        "-> 0 packed mips, 0 tiles\n", log_cnt,
                        (const void *)resource);
         }
      }
      return;
   }

   if (pNumPackedMips != nullptr)
      *pNumPackedMips = resource->tiled_packed_mips;
   if (pNumTilesForPackedMips != nullptr)
      *pNumTilesForPackedMips = resource->tiled_packed_tiles;
}

/* 映射表改动之后的公共一步：UpdateTileMappings 与 CopyTileMappings 解析完、
 * 改好表之后都调这里。按"调用前的表"（`before`）与"调用后的表"
 * （state->table）逐块比较（TileMapping.h 的 PlanTileMappingChange）：
 *   1. 前后不同的块各下发一次页表操作，新映射为 NULL 的块映到占位分配。
 *      换池时整张表已清空，区域外调用前已映射的块同样在差里，页表不会留下指向
 *      旧池的页 [规格 5.9.3.1]。
 *   2. 页表更新成功后，同样只对这些块调整引用计数：旧映射减旧池，新映射加
 *      新池。失衡时写一行并钉住该段，不放段（TileMapping.h 的
 *      AdjustTilePoolRef）。
 *   3. 表里还有映射块时资源持有 `new_pool` 的存储，映射全部变为 NULL 时
 *      放手；池对象已销毁且没有别的持有者时存储随之放掉 [规格 5.9.2.7]。
 *
 * `new_pool` 是调用后表里映射块所在的池：指定了池时是它，没有指定时沿用
 * 调用前的池。
 *
 * 页表操作按分配分组、分几次提交（TiledSubmitVaOps）。某一组失败时，已经
 * 交出的操作按 `before` 逐个撤回：每个操作同时备好一份指向调用前映射的撤回
 * 操作，旧映射指向的分配仍由调用前的池状态持有引用，撤回时都有效。撤回成功
 * 时页表与引用计数都与调用前相同，返回 TILED_APPLY_REJECTED，调用方把表恢复
 * 成 `before` 并回错 [规格 5.9.5.4：失败时保持调用前的映射]。撤回也失败时
 * 页表里可能留下指向新池中没有加引用的分配的页：这些分配按
 * TiledPinUnrevertedAllocations 钉住，新池的存储多计一个不再放手的持有者，
 * 运行时随后缩池或销毁池都不会把它们放返回 BO 缓存；返回
 * TILED_APPLY_DEVICE_LOST，调用方按设备移除上报。 */
enum TiledApplyResult {
   TILED_APPLY_OK,
   TILED_APPLY_REJECTED,
   TILED_APPLY_DEVICE_LOST,
};

static TiledApplyResult
TiledApplyMappingChange(struct pipe_context *pipe, Resource *resource,
                        const void *handle,
                        const struct TiledLayoutResult &layout,
                        TiledResourceState *state,
                        const d3d10umd_tmap::TileMapping *before,
                        TiledPoolState *new_pool, uint32_t flags,
                        const char *entry)
{
   enum RejectKind {
      REJECT_CHANGED,
      REJECT_POOL,
      REJECT_OPS,
      REJECT_ADDRESS,
      REJECT_ALLOCATION,
      REJECT_PAGETABLE,
      REJECT_UNDO,
      REJECT_COUNT,
   };
   static unsigned reject_log[REJECT_COUNT] = {};
   TiledPoolState *old_pool = state->pool;
   const d3d10umd_tmap::TileMapping *after = state->table.entries;
   const uint64_t tile_count = state->table.tile_count;
   uint64_t *changed = nullptr;
   TiledVaOp *ops = nullptr;
   TiledVaOp *undo = nullptr;
   bool *submitted = nullptr;
   uint32_t op_count = 0;
   TiledApplyResult result = TILED_APPLY_REJECTED;

   if (tile_count != 0) {
      changed = (uint64_t *)malloc((size_t)tile_count * sizeof(*changed));
      if (changed == nullptr) {
         if (d3d10umd_log_slot(&reject_log[REJECT_CHANGED]))
            DebugPrintf("%s #%u: REJECT resource=%p field=changed value=%llu: "
                        "the changed-tile list could not be allocated\n",
                        entry, reject_log[REJECT_CHANGED], handle,
                        (unsigned long long)tile_count);
         return TILED_APPLY_REJECTED;
      }
   }

   const d3d10umd_tmap::TileMappingChange change =
      d3d10umd_tmap::PlanTileMappingChange(before, after, tile_count, changed,
                                           tile_count);

   /* 表的池身份与池状态要一致：调用后有映射块就要有池；换了池对象时，调用
    * 前的映射块必须都已变化（解析在换池时整张表清空）。 */
   if (change.mapped_after != 0 && new_pool == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_POOL]))
         DebugPrintf("%s #%u: REJECT resource=%p field=pool value=NULL: %llu "
                     "tiles stay mapped but no tile pool holds them\n", entry,
                     reject_log[REJECT_POOL], handle,
                     (unsigned long long)change.mapped_after);
      goto out;
   }
   if (old_pool != nullptr && new_pool != old_pool) {
      for (uint64_t i = 0; i < tile_count; ++i) {
         if (after[i].mapped &&
             !d3d10umd_tmap::TileMappingDiffers(before[i], after[i])) {
            if (d3d10umd_log_slot(&reject_log[REJECT_POOL]))
               DebugPrintf("%s #%u: REJECT resource=%p field=pool value=%u: "
                           "tile %llu still maps into pool %u after the pool "
                           "changed\n", entry, reject_log[REJECT_POOL], handle,
                           new_pool != nullptr ? new_pool->pool_id : 0u,
                           (unsigned long long)i, old_pool->pool_id);
            goto out;
         }
      }
   }

   if (change.changed_tiles != 0) {
      const uint64_t op_capacity =
         change.changed_tiles * d3d10umd_tile::TILE_MAX_ADDRESS_SEGMENTS;
      ops = (TiledVaOp *)calloc((size_t)op_capacity, sizeof(*ops));
      undo = (TiledVaOp *)calloc((size_t)op_capacity, sizeof(*undo));
      submitted = (bool *)calloc((size_t)op_capacity, sizeof(*submitted));
      if (ops == nullptr || undo == nullptr || submitted == nullptr) {
         if (d3d10umd_log_slot(&reject_log[REJECT_OPS]))
            DebugPrintf("%s #%u: REJECT resource=%p field=ops value=%llu: the "
                        "page table operation buffer could not be allocated\n",
                        entry, reject_log[REJECT_OPS], handle,
                        (unsigned long long)op_capacity);
         goto out;
      }
   }

   for (uint64_t c = 0; c < change.changed_tiles; ++c) {
      const uint64_t tile = changed[c];
      const d3d10umd_tmap::TileMapping &mapping = after[tile];
      d3d10umd_tmap::ResourceTileSegments segs;
      const d3d10umd_tile::TileAddressVerdict address_verdict =
         TiledResourceTileSegments(resource, layout, state, tile, &segs);

      if (address_verdict != d3d10umd_tile::TILE_ADDRESS_OK) {
         char why[192];
         d3d10umd_tile::TileAddressVerdictText(why, sizeof why,
                                               address_verdict);
         if (d3d10umd_log_slot(&reject_log[REJECT_ADDRESS]))
            DebugPrintf("%s #%u: REJECT resource=%p field=resource_tile "
                        "value=%llu: %s\n", entry, reject_log[REJECT_ADDRESS],
                        handle, (unsigned long long)tile, why);
         goto out;
      }

      uint64_t pool_base = 0;
      if (mapping.mapped) {
         if (TiledPoolResourceFor(new_pool, mapping.allocation) == nullptr) {
            if (d3d10umd_log_slot(&reject_log[REJECT_ALLOCATION]))
               DebugPrintf("%s #%u: REJECT resource=%p field=allocation "
                           "value=%u: the mapping points to an allocation that "
                           "is not in tile pool %u\n", entry,
                           reject_log[REJECT_ALLOCATION], handle,
                           mapping.allocation,
                           new_pool != nullptr ? new_pool->pool_id : 0u);
            goto out;
         }
         pool_base = (uint64_t)mapping.tile_index * d3d10umd_tile::TILE_BYTES;
      }

      /* 撤回操作覆盖同一段地址，指向调用前的映射（NULL 时映到占位分配）。 */
      const d3d10umd_tmap::TileMapping &old_mapping = before[tile];
      const uint64_t old_base =
         (uint64_t)old_mapping.tile_index * d3d10umd_tile::TILE_BYTES;

      for (uint32_t s = 0; s < segs.count; ++s) {
         TiledVaOp &op = ops[op_count];
         TiledVaOp &back = undo[op_count];

         op.op.va = resource->tiled_gpu_va + segs.segments[s].offset_B;
         op.op.size = segs.segments[s].size_B;
         op.op.alloc_size = 0;
         op.op.alloc_offset =
            mapping.mapped ? pool_base + segs.segments[s].alloc_offset_B
                           : segs.segments[s].alloc_offset_B;
         op.op.mapped = mapping.mapped ? 1u : 0u;
         op.allocation = mapping.mapped ? mapping.allocation : 0;

         back.op = op.op;
         back.op.alloc_offset =
            old_mapping.mapped ? old_base + segs.segments[s].alloc_offset_B
                               : segs.segments[s].alloc_offset_B;
         back.op.mapped = old_mapping.mapped ? 1u : 0u;
         back.allocation = old_mapping.mapped ? old_mapping.allocation : 0;
         ++op_count;
      }
   }

   {
      const d3d10umd_tmap::TileGpuVaPlan plan =
         d3d10umd_tmap::PlanTileGpuVa(flags);
      uint64_t done = 0;
      const int ret = TiledSubmitVaOps(pipe, resource->resource, new_pool, ops,
                                       op_count, !plan.submit_pending, &done,
                                       submitted);
      if (ret != 0) {
         /* 只撤回交出过的操作，按调用前的池解析分配。 */
         uint32_t undo_count = 0;
         for (uint32_t i = 0; i < op_count; ++i) {
            if (submitted[i])
               undo[undo_count++] = undo[i];
         }
         const int undo_ret =
            TiledSubmitVaOps(pipe, resource->resource, old_pool, undo,
                             undo_count, false, &done, nullptr);

         if (undo_ret == 0) {
            if (d3d10umd_log_slot(&reject_log[REJECT_PAGETABLE]))
               DebugPrintf("%s #%u: page table update failed (object=resource "
                           "resource=%p field=va value=0x%llx ops=%u ret=%d); "
                           "%u submitted operations were reverted and the "
                           "mapping table is restored\n", entry,
                           reject_log[REJECT_PAGETABLE], handle,
                           (unsigned long long)resource->tiled_gpu_va, op_count,
                           ret, undo_count);
         } else {
            if (d3d10umd_log_slot(&reject_log[REJECT_UNDO]))
               DebugPrintf("%s #%u: page table update failed and could not be "
                           "reverted (object=resource resource=%p field=va "
                           "value=0x%llx ops=%u ret=%d undo_ops=%u undo_ret=%d); "
                           "the page table no longer matches the mapping table, "
                           "reporting device removed\n", entry,
                           reject_log[REJECT_UNDO], handle,
                           (unsigned long long)resource->tiled_gpu_va, op_count,
                           ret, undo_count, undo_ret);
            TiledPinUnrevertedAllocations(new_pool, ops, submitted, op_count);
            result = TILED_APPLY_DEVICE_LOST;
         }
         goto out;
      }
   }

   TiledLogRefImbalance(
      TiledApplyRefs(before, after, tile_count, old_pool, new_pool), old_pool,
      new_pool, entry, handle);
   TiledPoolReleaseUnused(pipe, old_pool, false, entry);

   {
      const d3d10umd_tmap::TilePoolHolderChange<TiledPoolState> holder =
         d3d10umd_tmap::PlanTilePoolHolder(old_pool, new_pool,
                                           change.mapped_after);
      if (holder.hold)
         TiledPoolHold(holder.holder);
      state->pool = holder.holder;
      if (holder.release != nullptr)
         TiledPoolRelease(pipe, holder.release, false, entry);
   }
   result = TILED_APPLY_OK;

out:
   free(submitted);
   free(undo);
   free(ops);
   free(changed);
   return result;
}

/* TiledApplyMappingChange 失败后的收尾：表恢复成调用前的样子并回错。页表撤回
 * 失败时按设备移除上报（与 State.h 的 CheckDeviceLost 同一口径：置粘滞位、
 * 只报一次 D3DDDIERR_DEVICEREMOVED），否则返回 E_OUTOFMEMORY。 */
static void
TiledFinishFailedApply(D3D10DDI_HDEVICE hDevice, TiledApplyResult result,
                       d3d10umd_tmap::TileMappingTable *table,
                       const d3d10umd_tmap::TileMappingRollback &rollback,
                       const char *entry)
{
   d3d10umd_tmap::RestoreTileMappingTable(table, rollback);
   if (result != TILED_APPLY_DEVICE_LOST) {
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   Device *device = CastDevice(hDevice);
   if (device->DeviceLost)
      return;
   device->DeviceLost = TRUE;
   DebugPrintf("d3d10umd: device lost at %s (the tiled resource page table "
               "could not be restored), reporting D3DDDIERR_DEVICEREMOVED\n",
               entry);
   device->UMCallbacks.pfnSetErrorCb(device->hRTCoreLayer,
                                     D3DDDIERR_DEVICEREMOVED);
}

/* pfnUpdateTileMappings：区域与范围的解析在 TileMapping.h，块到地址段在
 * TileLayout.h，页表更新与次序在 pan_context.c。本函数只做参数解析：把 DDI
 * 结构逐字段拷进中性结构、调解析改表，再交 TiledApplyMappingChange；失败时
 * 把映射表恢复原状。 */
void
TiledUpdateTileMappings(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hTiledResource,
   UINT NumTiledResourceRegions,
   __in_opt const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE
      *pTiledResourceRegionStartCoords,
   __in_opt const D3DWDDM1_3DDI_TILE_REGION_SIZE *pTiledResourceRegionSizes,
   D3D10DDI_HRESOURCE hTilePool, UINT NumRanges,
   __in_opt const UINT *pRangeFlags,
   __in_opt const UINT *pTilePoolStartOffsets,
   __in_opt const UINT *pRangeTileCounts, UINT Flags)
{
   /* 每个拒绝原因一个计数器：同一原因第一次写全文，之后按 d3d10umd_log_slot
    * 计数（照 Resource.cpp 的 RejectKind 做法）。 */
   enum RejectKind {
      REJECT_RESOURCE,
      REJECT_LAYOUT,
      REJECT_TABLE,
      REJECT_POOL,
      REJECT_POOL_TILES,
      REJECT_REGIONS,
      REJECT_BACKUP,
      REJECT_UPDATES,
      REJECT_MAPPING,
      REJECT_COUNT,
   };
   static unsigned reject_log[REJECT_COUNT] = {};
   Resource *resource = CastResource(hTiledResource);
   struct pipe_context *pipe = CastPipeContext(hDevice);
   d3d10umd_tmap::RegionCoordinate *starts = nullptr;
   d3d10umd_tmap::RegionSize *sizes = nullptr;
   d3d10umd_tmap::TileMapping *backup = nullptr;
   d3d10umd_tmap::TileMappingUpdate *updates = nullptr;
   d3d10umd_tmap::TilePool pool = {};
   TiledPoolState *pool_state = nullptr;
   uint32_t pool_id = 0;
   bool ok = true;
   /* 这些声明放在第一个 goto 之前：跳过带初始化的自动变量是 C++ 的
    * 非法跳转。 */
   d3d10umd_tmap::UpdateTileMappingsArgs args;
   uint64_t tile_count;
   uint64_t update_count;
   d3d10umd_tmap::TileMappingFailure failure;
   d3d10umd_tmap::TileMappingVerdict verdict;
   d3d10umd_tmap::TileMappingRollback rollback = {};

   if (resource == nullptr || !resource->tiled || resource->resource == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_RESOURCE]))
         DebugPrintf("UpdateTileMappings #%u: REJECT resource=%p field=tiled "
                     "value=%d: the resource is not a tiled resource\n",
                     reject_log[REJECT_RESOURCE], hTiledResource.pDrvPrivate,
                     resource ? (resource->tiled ? 1 : 0) : -1);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   /* 布局按资源上记的格式与尺寸重算：映射表与地址段要用同一份块号空间。 */
   struct TiledLayoutResult layout;
   const d3d10umd_tile::TileShapeVerdict layout_verdict =
      TiledResourceLayoutFor(resource, &layout);
   if (layout_verdict != d3d10umd_tile::TILE_SHAPE_OK) {
      char why[192];
      d3d10umd_tile::TileShapeVerdictText(why, sizeof why, layout_verdict);
      if (d3d10umd_log_slot(&reject_log[REJECT_LAYOUT]))
         DebugPrintf("UpdateTileMappings #%u: REJECT resource=%p field=layout "
                     "value=%u: %s\n", reject_log[REJECT_LAYOUT],
                     hTiledResource.pDrvPrivate, (unsigned)layout_verdict, why);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   TiledResourceState *state = TiledStateFor(resource, layout.tiling);
   if (state == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_TABLE]))
         DebugPrintf("UpdateTileMappings #%u: REJECT resource=%p field=table "
                     "value=NULL: the mapping table could not be allocated "
                     "for %llu tiles\n", reject_log[REJECT_TABLE],
                     hTiledResource.pDrvPrivate,
                     (unsigned long long)layout.tiling.total_tiles);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   /* 平铺池：段表在池状态里，可以有多段（增长时新加、缩小时留下仍有映射
    * 引用的段）。池块号换成（分配、分配内块号）由 TileMapping.h 的
    * PoolTileForOffset 做。 */
   if (hTilePool.pDrvPrivate != nullptr) {
      Resource *pool_res = CastResource(hTilePool);
      if (pool_res == nullptr || !pool_res->tile_pool) {
         if (d3d10umd_log_slot(&reject_log[REJECT_POOL]))
            DebugPrintf("UpdateTileMappings #%u: REJECT pool=%p field=tile_pool "
                        "value=%d: hTilePool is not a tile pool\n",
                        reject_log[REJECT_POOL], hTilePool.pDrvPrivate,
                        pool_res ? (pool_res->tile_pool ? 1 : 0) : -1);
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
      pool_state = TiledPoolStateFor(pool_res);
      if (pool_state == nullptr) {
         if (d3d10umd_log_slot(&reject_log[REJECT_POOL_TILES]))
            DebugPrintf("UpdateTileMappings #%u: REJECT pool=%p "
                        "field=tile_pool_bytes value=%llu: the pool allocation "
                        "table could not be allocated\n",
                        reject_log[REJECT_POOL_TILES], hTilePool.pDrvPrivate,
                        (unsigned long long)pool_res->tile_pool_bytes);
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
      pool_id = pool_state->pool_id;
      pool.segments = pool_state->segments;
      pool.segment_count = pool_state->count;
      pool.total_tiles = pool_state->total_tiles;
   }

   if (NumTiledResourceRegions != 0) {
      if (pTiledResourceRegionStartCoords != nullptr) {
         starts = (d3d10umd_tmap::RegionCoordinate *)calloc(
            NumTiledResourceRegions, sizeof(*starts));
      }
      if (pTiledResourceRegionSizes != nullptr) {
         sizes = (d3d10umd_tmap::RegionSize *)calloc(
            NumTiledResourceRegions, sizeof(*sizes));
      }
      if ((pTiledResourceRegionStartCoords != nullptr && starts == nullptr) ||
          (pTiledResourceRegionSizes != nullptr && sizes == nullptr)) {
         ok = false;
      } else {
         for (UINT i = 0; i < NumTiledResourceRegions; ++i) {
            if (starts != nullptr) {
               starts[i].x = pTiledResourceRegionStartCoords[i].X;
               starts[i].y = pTiledResourceRegionStartCoords[i].Y;
               starts[i].z = pTiledResourceRegionStartCoords[i].Z;
               starts[i].subresource =
                  pTiledResourceRegionStartCoords[i].Subresource;
            }
            if (sizes != nullptr) {
               sizes[i].num_tiles = pTiledResourceRegionSizes[i].NumTiles;
               sizes[i].use_box = pTiledResourceRegionSizes[i].bUseBox != FALSE;
               sizes[i].width = pTiledResourceRegionSizes[i].Width;
               sizes[i].height = pTiledResourceRegionSizes[i].Height;
               sizes[i].depth = pTiledResourceRegionSizes[i].Depth;
            }
         }
      }
   }
   if (!ok) {
      if (d3d10umd_log_slot(&reject_log[REJECT_REGIONS]))
         DebugPrintf("UpdateTileMappings #%u: REJECT resource=%p "
                     "field=regions value=%u: the region arrays could not be "
                     "copied\n", reject_log[REJECT_REGIONS],
                     hTiledResource.pDrvPrivate, NumTiledResourceRegions);
      SetError(hDevice, E_OUTOFMEMORY);
      goto out;
   }

   args = {};
   args.region_count = NumTiledResourceRegions;
   args.region_starts = starts;
   args.region_sizes = sizes;
   args.pool = hTilePool.pDrvPrivate != nullptr ? &pool : nullptr;
   args.pool_id = pool_id;
   args.range_count = NumRanges;
   args.range_flags = pRangeFlags;
   args.pool_start_offsets = pTilePoolStartOffsets;
   args.range_tile_counts = pRangeTileCounts;
   args.mapping_flags = Flags;

   /* 调用前的表：TiledApplyMappingChange 拿它与改后的表比较，失败时用它把表
    * 恢复原状（规格 5.9.5.4）。 */
   tile_count = state->table.tile_count;
   if (tile_count != 0) {
      backup = (d3d10umd_tmap::TileMapping *)malloc(
         (size_t)tile_count * sizeof(*backup));
      if (backup == nullptr) {
         if (d3d10umd_log_slot(&reject_log[REJECT_BACKUP]))
            DebugPrintf("UpdateTileMappings #%u: REJECT resource=%p "
                        "field=table value=%llu: the mapping table backup "
                        "could not be allocated\n", reject_log[REJECT_BACKUP],
                        hTiledResource.pDrvPrivate,
                        (unsigned long long)tile_count);
         SetError(hDevice, E_OUTOFMEMORY);
         goto out;
      }
   }
   rollback = d3d10umd_tmap::CaptureTileMappingRollback(state->table, backup);

   if (layout.tiling.total_tiles != 0) {
      updates = (d3d10umd_tmap::TileMappingUpdate *)calloc(
         (size_t)layout.tiling.total_tiles, sizeof(*updates));
      if (updates == nullptr) {
         if (d3d10umd_log_slot(&reject_log[REJECT_UPDATES]))
            DebugPrintf("UpdateTileMappings #%u: REJECT resource=%p "
                        "field=updates value=%llu: the block result buffer "
                        "could not be allocated\n", reject_log[REJECT_UPDATES],
                        hTiledResource.pDrvPrivate,
                        (unsigned long long)layout.tiling.total_tiles);
         SetError(hDevice, E_OUTOFMEMORY);
         goto out;
      }
   }

   update_count = 0;
   failure = {};
   verdict = d3d10umd_tmap::UpdateTileMappings(
      layout.tiling, &state->table, args, updates,
      layout.tiling.total_tiles, &update_count, &failure);
   if (verdict != d3d10umd_tmap::TMAP_OK) {
      char why[256];
      d3d10umd_tmap::TileMappingFailureText(why, sizeof why, failure);
      if (d3d10umd_log_slot(&reject_log[REJECT_MAPPING]))
         DebugPrintf("UpdateTileMappings #%u: REJECT resource=%p pool=%p "
                     "regions=%u ranges=%u flags=0x%x: %s\n",
                     reject_log[REJECT_MAPPING], hTiledResource.pDrvPrivate,
                     hTilePool.pDrvPrivate, NumTiledResourceRegions, NumRanges,
                     Flags, why);
      SetError(hDevice, E_OUTOFMEMORY);
      goto out;
   }

   /* 没有指定池（只写 NULL 或 SKIP）时，表里留下的映射仍在调用前的池。 */
   {
      const TiledApplyResult applied = TiledApplyMappingChange(
         pipe, resource, hTiledResource.pDrvPrivate, layout, state, backup,
         pool_state != nullptr ? pool_state : state->pool, Flags,
         "UpdateTileMappings");
      if (applied != TILED_APPLY_OK)
         TiledFinishFailedApply(hDevice, applied, &state->table, rollback,
                                "UpdateTileMappings");
   }

out:
   free(updates);
   free(backup);
   free(starts);
   free(sizes);
}

/* 资源建立后的收尾（声明注见 Resource.h）。 */
int
TiledResourceFinishCreate(struct pipe_context *pipe, struct Resource *resource)
{
   /* 预留段长由 panfrost 按自己的布局定（panfrost_resource_create_gpu_va）。 */
   const uint64_t actual_bytes =
      panfrost_wddm_tile_reservation_size(resource->resource);
   if (actual_bytes == 0) {
      static unsigned log_cnt = 0;
      if (d3d10umd_log_slot(&log_cnt))
         DebugPrintf("CreateTiledResource #%u: REJECT resource=%p "
                     "field=reservation value=0: the tiled resource has no GPU "
                     "address reservation\n", log_cnt, (const void *)resource);
      return -EINVAL;
   }

   if (resource->tiled_buffer) {
      struct TiledLayoutResult layout;

      TiledBufferLayoutFor(resource->resource->width0, &layout);
      resource->tiled_total_tiles = layout.total_tiles;
      resource->tiled_packed_mips = 0;
      resource->tiled_packed_tiles = 0;
   } else {
      /* 平铺纹理：取 panfrost 的实际布局，由它定打包块数，再算块号空间并与
       * 布局逐级核对。不一致时资源不能交出去：映射会落到错误的地址或与相邻块
       * 重叠。 */
      struct TiledLayoutResult layout;
      d3d10umd_tile::TiledImageLayout image;
      d3d10umd_tile::TiledLayoutFailure failure = {};
      const d3d10umd_tile::FormatDesc desc =
         d3d10umd_tile::TileFormatForDxgi((unsigned)resource->Format);
      const unsigned samples =
         resource->resource->nr_samples != 0 ? resource->resource->nr_samples : 1;
      char why[256];

      bool ok = TiledQueryImageLayout(resource, &image, why, sizeof why);
      if (ok) {
         d3d10umd_tile::TileShape shape;
         d3d10umd_tile::TileShapeVerdict verdict =
            d3d10umd_tile::CheckTexture2DTilingShape(
               desc, samples, resource->resource->width0,
               resource->resource->height0, resource->MipLevels,
               resource->resource->array_size, &shape);
         const uint32_t first_packed = d3d10umd_tile::FirstPackedMip(
            resource->resource->width0, resource->resource->height0,
            resource->MipLevels, shape);

         if (verdict == d3d10umd_tile::TILE_SHAPE_OK)
            verdict = TiledTextureLayoutFor(
               (unsigned)resource->Format, samples, resource->resource->width0,
               resource->resource->height0, resource->MipLevels,
               resource->resource->array_size,
               d3d10umd_tile::PackedBytesFromImageLayout(image, first_packed),
               &layout);
         if (verdict != d3d10umd_tile::TILE_SHAPE_OK) {
            d3d10umd_tile::TileShapeVerdictText(why, sizeof why, verdict);
            ok = false;
         }
      }
      if (!ok) {
         static unsigned log_cnt = 0;
         if (d3d10umd_log_slot(&log_cnt))
            DebugPrintf("CreateTiledResource #%u: REJECT resource=%p "
                        "field=layout: %s\n", log_cnt, (const void *)resource,
                        why);
         return -EINVAL;
      }
      if (d3d10umd_tile::CheckTiledImageLayout(
             layout.tiling, desc, resource->resource->width0,
             resource->resource->height0, image, actual_bytes, &failure) !=
          d3d10umd_tile::TILED_LAYOUT_OK) {
         d3d10umd_tile::TiledLayoutFailureText(why, sizeof why, failure);
         static unsigned log_cnt = 0;
         if (d3d10umd_log_slot(&log_cnt))
            DebugPrintf("CreateTiledResource #%u: REJECT resource=%p "
                        "field=layout value=%u: %s\n", log_cnt,
                        (const void *)resource, (unsigned)failure.verdict, why);
         return -EINVAL;
      }
      resource->tiled_total_tiles = layout.total_tiles;
      resource->tiled_packed_mips = layout.packed_mips;
      resource->tiled_packed_tiles = layout.packed_tiles;
   }

   const d3d10umd_tmap::TilePlaceholderCover cover =
      d3d10umd_tmap::PlaceholderCoverFor(actual_bytes);
   TileVaOpAbi op = {
      resource->tiled_gpu_va,
      cover.size_B,
      cover.alloc_size_B,
      cover.alloc_offset_B,
      0,
   };
   uint64_t done = 0;
   const int ret = panfrost_wddm_tile_update_va(pipe, resource->resource,
                                                nullptr, &op, 1, true, &done);

   if (ret != 0) {
      static unsigned log_cnt = 0;
      if (d3d10umd_log_slot(&log_cnt))
         DebugPrintf("CreateTiledResource #%u: placeholder mapping failed "
                     "(object=resource resource=%p field=va value=0x%llx "
                     "size=%llu ret=%d)\n", log_cnt, (const void *)resource,
                     (unsigned long long)resource->tiled_gpu_va,
                     (unsigned long long)actual_bytes, ret);
   }
   return ret;
}

void
TiledResourceDestroy(struct pipe_context *pipe, struct Resource *resource)
{
   /* 按 resource->tiled / tile_pool 判断，不按 tiled_state：从未调用过
    * UpdateTileMappings 的平铺资源没有映射表，但预留段与占位覆盖已经建立，
    * 同样要等四步空闲后再放（见 tile-gpuva/design.md 的"销毁时等空闲"）；
    * 平铺池的分配也可能被未完成的绘制引用。 */
   if (!resource->tiled && !resource->tile_pool)
      return;

   const int ret = panfrost_wddm_tile_wait_idle(pipe);
   if (ret != 0) {
      static unsigned log_cnt = 0;
      if (d3d10umd_log_slot(&log_cnt))
         DebugPrintf("DestroyResource #%u: tiled resource idle wait failed "
                     "(object=resource resource=%p field=ret value=%d); the "
                     "reservation is released anyway\n", log_cnt,
                     (const void *)resource, ret);
   }

   /* 平铺资源：按"调用后全部 NULL"调整引用计数与持有者，与映射变化同一对
    * 函数。池对象已销毁且这是最后一个持有者时，池的存储在这里放掉（GPU 已
    * 空闲）。 */
   if (!resource->tile_pool) {
      TiledResourceState *state = (TiledResourceState *)resource->tiled_state;
      if (state != nullptr && state->pool != nullptr) {
         TiledPoolState *pool = state->pool;
         const d3d10umd_tmap::TilePoolHolderChange<TiledPoolState> holder =
            d3d10umd_tmap::PlanTilePoolHolder(pool, (TiledPoolState *)nullptr,
                                              0);

         TiledLogRefImbalance(TiledApplyRefs(state->table.entries, nullptr,
                                             state->table.tile_count, pool,
                                             nullptr),
                              pool, nullptr, "DestroyResource",
                              (const void *)resource);
         TiledPoolReleaseUnused(pipe, pool, true, "DestroyResource");
         state->pool = holder.holder;
         if (holder.release != nullptr)
            TiledPoolRelease(pipe, holder.release, true, "DestroyResource");
      }
   }
   TiledStateFree(resource);
}

/* pfnCopyTileMappings：解析在 TileMapping.h 的 CopyTileMappings，页表更新与
 * 引用计数与 UpdateTileMappings 同一个 TiledApplyMappingChange。本函数只做
 * 参数解析。源与目的可以重叠；目的表在失败时恢复原状。 */
void
TiledCopyTileMappings(
   D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDestTiledResource,
   __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *pDestRegionStartCoord,
   D3D10DDI_HRESOURCE hSourceTiledResource,
   __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *pSourceRegionStartCoord,
   __in const D3DWDDM1_3DDI_TILE_REGION_SIZE *pTileRegionSize, UINT Flags)
{
   enum RejectKind {
      REJECT_DEST_NULL,
      REJECT_DEST_TILED,
      REJECT_DEST_RESOURCE,
      REJECT_SOURCE_NULL,
      REJECT_SOURCE_TILED,
      REJECT_SOURCE_RESOURCE,
      REJECT_DEST_COORD,
      REJECT_SOURCE_COORD,
      REJECT_SIZE,
      REJECT_LAYOUT,
      REJECT_TABLE,
      REJECT_BACKUP,
      REJECT_UPDATES,
      REJECT_MAPPING,
      REJECT_COUNT,
   };
   static unsigned reject_log[REJECT_COUNT] = {};
   Resource *dest = CastResource(hDestTiledResource);
   Resource *source = CastResource(hSourceTiledResource);
   struct pipe_context *pipe = CastPipeContext(hDevice);
   d3d10umd_tmap::TileMapping *backup = nullptr;
   d3d10umd_tmap::TileMappingUpdate *updates = nullptr;
   uint64_t dest_tiles;
   uint64_t update_count;
   d3d10umd_tmap::TileMappingFailure failure;
   d3d10umd_tmap::TileMappingVerdict verdict;
   d3d10umd_tmap::TileMappingRollback rollback = {};
   d3d10umd_tmap::CopyTileMappingsArgs args = {};

   /* 逐项判定：对象、字段与取值分开写，避免把四种违约合成一行。 */
   if (dest == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_DEST_NULL]))
         DebugPrintf("CopyTileMappings #%u: REJECT dest=NULL field=resource "
                     "value=NULL: hDestTiledResource is NULL\n",
                     reject_log[REJECT_DEST_NULL]);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   if (!dest->tiled) {
      if (d3d10umd_log_slot(&reject_log[REJECT_DEST_TILED]))
         DebugPrintf("CopyTileMappings #%u: REJECT dest=%p field=tiled value=0: "
                     "hDestTiledResource is not a tiled resource\n",
                     reject_log[REJECT_DEST_TILED],
                     hDestTiledResource.pDrvPrivate);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   if (dest->resource == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_DEST_RESOURCE]))
         DebugPrintf("CopyTileMappings #%u: REJECT dest=%p field=resource "
                     "value=NULL: the destination tiled resource has no pipe "
                     "resource\n", reject_log[REJECT_DEST_RESOURCE],
                     hDestTiledResource.pDrvPrivate);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   if (source == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_SOURCE_NULL]))
         DebugPrintf("CopyTileMappings #%u: REJECT source=NULL field=resource "
                     "value=NULL: hSourceTiledResource is NULL\n",
                     reject_log[REJECT_SOURCE_NULL]);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   if (!source->tiled) {
      if (d3d10umd_log_slot(&reject_log[REJECT_SOURCE_TILED]))
         DebugPrintf("CopyTileMappings #%u: REJECT source=%p field=tiled "
                     "value=0: hSourceTiledResource is not a tiled resource\n",
                     reject_log[REJECT_SOURCE_TILED],
                     hSourceTiledResource.pDrvPrivate);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   if (source->resource == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_SOURCE_RESOURCE]))
         DebugPrintf("CopyTileMappings #%u: REJECT source=%p field=resource "
                     "value=NULL: the source tiled resource has no pipe "
                     "resource\n", reject_log[REJECT_SOURCE_RESOURCE],
                     hSourceTiledResource.pDrvPrivate);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   if (pDestRegionStartCoord == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_DEST_COORD]))
         DebugPrintf("CopyTileMappings #%u: REJECT dest=%p "
                     "field=pDestRegionStartCoord value=NULL: the destination "
                     "region start coordinate is missing\n",
                     reject_log[REJECT_DEST_COORD],
                     hDestTiledResource.pDrvPrivate);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   if (pSourceRegionStartCoord == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_SOURCE_COORD]))
         DebugPrintf("CopyTileMappings #%u: REJECT source=%p "
                     "field=pSourceRegionStartCoord value=NULL: the source "
                     "region start coordinate is missing\n",
                     reject_log[REJECT_SOURCE_COORD],
                     hSourceTiledResource.pDrvPrivate);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   if (pTileRegionSize == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_SIZE]))
         DebugPrintf("CopyTileMappings #%u: REJECT dest=%p source=%p "
                     "field=pTileRegionSize value=NULL: the tile region size "
                     "is missing\n", reject_log[REJECT_SIZE],
                     hDestTiledResource.pDrvPrivate,
                     hSourceTiledResource.pDrvPrivate);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   struct TiledLayoutResult dest_layout;
   struct TiledLayoutResult source_layout;
   const d3d10umd_tile::TileShapeVerdict dest_verdict =
      TiledResourceLayoutFor(dest, &dest_layout);
   const d3d10umd_tile::TileShapeVerdict source_verdict =
      TiledResourceLayoutFor(source, &source_layout);
   if (dest_verdict != d3d10umd_tile::TILE_SHAPE_OK ||
       source_verdict != d3d10umd_tile::TILE_SHAPE_OK) {
      char why[192];
      const d3d10umd_tile::TileShapeVerdict bad =
         dest_verdict != d3d10umd_tile::TILE_SHAPE_OK ? dest_verdict
                                                      : source_verdict;
      d3d10umd_tile::TileShapeVerdictText(why, sizeof why, bad);
      if (d3d10umd_log_slot(&reject_log[REJECT_LAYOUT]))
         DebugPrintf("CopyTileMappings #%u: REJECT dest=%p source=%p "
                     "field=layout value=%u: %s\n", reject_log[REJECT_LAYOUT],
                     hDestTiledResource.pDrvPrivate,
                     hSourceTiledResource.pDrvPrivate, (unsigned)bad, why);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   TiledResourceState *dest_state =
      TiledStateFor(dest, dest_layout.tiling);
   TiledResourceState *source_state =
      TiledStateFor(source, source_layout.tiling);
   if (dest_state == nullptr || source_state == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_TABLE]))
         DebugPrintf("CopyTileMappings #%u: REJECT dest=%p source=%p "
                     "field=table value=NULL: the mapping table could not be "
                     "allocated\n", reject_log[REJECT_TABLE],
                     hDestTiledResource.pDrvPrivate,
                     hSourceTiledResource.pDrvPrivate);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   /* 换池（TileMapping.h 的 CopyTileMappingsChangesPool，解析用同一判定）时
    * 目的表整张清空，调用后的映射块都来自源的池；同一个池时目的表原有的映射
    * 块也在这个池里，源没有映射块（不持池）时沿用目的调用前的池。 */
   const bool clearing = d3d10umd_tmap::CopyTileMappingsChangesPool(
      dest_state->table, source_state->table);
   TiledPoolState *const new_pool =
      clearing || source_state->pool != nullptr ? source_state->pool
                                                : dest_state->pool;

   dest_tiles = dest_state->table.tile_count;
   if (dest_tiles != 0) {
      backup = (d3d10umd_tmap::TileMapping *)malloc(
         (size_t)dest_tiles * sizeof(*backup));
      if (backup == nullptr) {
         if (d3d10umd_log_slot(&reject_log[REJECT_BACKUP]))
            DebugPrintf("CopyTileMappings #%u: REJECT dest=%p field=table "
                        "value=%llu: the mapping table backup could not be "
                        "allocated\n", reject_log[REJECT_BACKUP],
                        hDestTiledResource.pDrvPrivate,
                        (unsigned long long)dest_tiles);
         SetError(hDevice, E_OUTOFMEMORY);
         goto out;
      }
   }
   rollback = d3d10umd_tmap::CaptureTileMappingRollback(dest_state->table,
                                                        backup);

   if (dest_tiles != 0) {
      updates = (d3d10umd_tmap::TileMappingUpdate *)calloc(
         (size_t)dest_tiles, sizeof(*updates));
      if (updates == nullptr) {
         if (d3d10umd_log_slot(&reject_log[REJECT_UPDATES]))
            DebugPrintf("CopyTileMappings #%u: REJECT dest=%p field=updates "
                        "value=%llu: the block result buffer could not be "
                        "allocated\n", reject_log[REJECT_UPDATES],
                        hDestTiledResource.pDrvPrivate,
                        (unsigned long long)dest_tiles);
         SetError(hDevice, E_OUTOFMEMORY);
         goto out;
      }
   }

   args.dest_tiling = &dest_layout.tiling;
   args.source_tiling = &source_layout.tiling;
   args.dest_table = &dest_state->table;
   args.source_table = &source_state->table;
   args.dest_coord = { pDestRegionStartCoord->X, pDestRegionStartCoord->Y,
                       pDestRegionStartCoord->Z,
                       pDestRegionStartCoord->Subresource };
   args.source_coord = { pSourceRegionStartCoord->X,
                         pSourceRegionStartCoord->Y,
                         pSourceRegionStartCoord->Z,
                         pSourceRegionStartCoord->Subresource };
   args.size = { pTileRegionSize->NumTiles,
                 pTileRegionSize->bUseBox != FALSE,
                 pTileRegionSize->Width, pTileRegionSize->Height,
                 pTileRegionSize->Depth };
   args.mapping_flags = Flags;

   update_count = 0;
   failure = {};
   verdict = d3d10umd_tmap::CopyTileMappings(args, updates, dest_tiles,
                                             &update_count, &failure);
   if (verdict != d3d10umd_tmap::TMAP_OK) {
      char why[256];
      d3d10umd_tmap::TileMappingFailureText(why, sizeof why, failure);
      if (d3d10umd_log_slot(&reject_log[REJECT_MAPPING]))
         DebugPrintf("CopyTileMappings #%u: REJECT dest=%p source=%p "
                     "flags=0x%x: %s\n", reject_log[REJECT_MAPPING],
                     hDestTiledResource.pDrvPrivate,
                     hSourceTiledResource.pDrvPrivate, Flags, why);
      SetError(hDevice, E_OUTOFMEMORY);
      goto out;
   }

   {
      const TiledApplyResult applied = TiledApplyMappingChange(
         pipe, dest, hDestTiledResource.pDrvPrivate, dest_layout, dest_state,
         backup, new_pool, Flags, "CopyTileMappings");
      if (applied != TILED_APPLY_OK)
         TiledFinishFailedApply(hDevice, applied, &dest_state->table, rollback,
                                "CopyTileMappings");
   }

out:
   free(updates);
   free(backup);
}

/* pfnResizeTilePool：增长时先复用缩小时留下、仍有映射引用的段，不够的部分
 * 新建一块分配；缩小时只把可用大小降下来，整段都在新大小之外、且没有映射
 * 引用的分配才放掉 [规格 5.9.2.2.2、5.9.3.4]。 */
void
TiledResizeTilePool(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hTilePool,
                    UINT64 NewSizeInBytes)
{
   enum RejectKind {
      REJECT_POOL,
      REJECT_SIZE,
      REJECT_STATE,
      REJECT_ALLOC,
      REJECT_COUNT,
   };
   static unsigned reject_log[REJECT_COUNT] = {};
   Resource *pool = CastResource(hTilePool);
   struct pipe_context *pipe = CastPipeContext(hDevice);

   if (pool == nullptr || !pool->tile_pool) {
      if (d3d10umd_log_slot(&reject_log[REJECT_POOL]))
         DebugPrintf("ResizeTilePool #%u: REJECT pool=%p field=tile_pool "
                     "value=%d: hTilePool is not a tile pool\n",
                     reject_log[REJECT_POOL], hTilePool.pDrvPrivate,
                     pool ? (pool->tile_pool ? 1 : 0) : -1);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   const d3d10umd_policy::TilePoolResizeVerdict size_verdict =
      d3d10umd_policy::TilePoolResizeVerdictFor(NewSizeInBytes);
   if (size_verdict != d3d10umd_policy::TILE_POOL_RESIZE_OK) {
      char why[192];
      const uint64_t limit =
         size_verdict == d3d10umd_policy::TILE_POOL_RESIZE_REJECT_RANGE
            ? 0xffffffffu
            : (uint64_t)d3d10umd_tile::TILE_BYTES;

      d3d10umd_policy::TilePoolResizeVerdictText(why, sizeof why, size_verdict);
      if (d3d10umd_log_slot(&reject_log[REJECT_SIZE]))
         DebugPrintf("ResizeTilePool #%u: REJECT pool=%p field=NewSizeInBytes "
                     "value=%llu limit=%llu: %s\n", reject_log[REJECT_SIZE],
                     hTilePool.pDrvPrivate,
                     (unsigned long long)NewSizeInBytes,
                     (unsigned long long)limit, why);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   const uint64_t new_tiles =
      NewSizeInBytes / d3d10umd_tile::TILE_BYTES;

   TiledPoolState *state = TiledPoolStateFor(pool);
   if (state == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_STATE]))
         DebugPrintf("ResizeTilePool #%u: REJECT pool=%p field=state "
                     "value=NULL: the pool allocation table could not be "
                     "allocated\n", reject_log[REJECT_STATE],
                     hTilePool.pDrvPrivate);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (new_tiles > state->total_tiles) {
      /* 分配身份由 TiledNextIdentity 另取，计划里的身份不用。 */
      const d3d10umd_tmap::TilePoolResizePlan plan =
         d3d10umd_tmap::PlanTilePoolResize(state->segments, state->count,
                                            state->total_tiles, new_tiles, 0);
      if (plan.new_allocation_tiles != 0) {
         struct pipe_resource *allocation = TiledPoolCreateAllocation(
            pipe, plan.new_allocation_tiles * d3d10umd_tile::TILE_BYTES);
         if (allocation == nullptr ||
             !TiledPoolAddAllocation(state, allocation, plan.append_tile,
                                     plan.new_allocation_tiles,
                                     TiledNextIdentity())) {
            if (allocation != nullptr)
               pipe_resource_reference(&allocation, nullptr);
            if (d3d10umd_log_slot(&reject_log[REJECT_ALLOC]))
               DebugPrintf("ResizeTilePool #%u: REJECT pool=%p "
                           "field=allocation value=%llu: the new pool "
                           "allocation could not be created\n",
                           reject_log[REJECT_ALLOC], hTilePool.pDrvPrivate,
                           (unsigned long long)plan.new_allocation_tiles);
            SetError(hDevice, E_OUTOFMEMORY);
            return;
         }
      }
      state->total_tiles = new_tiles;
      pool->tile_pool_bytes = (UINT)NewSizeInBytes;
   } else if (new_tiles < state->total_tiles) {
      state->total_tiles = new_tiles;
      pool->tile_pool_bytes = (UINT)NewSizeInBytes;
      TiledPoolReleaseUnused(pipe, state, false, "ResizeTilePool");
   }

   static unsigned resize_log = 0;
   if (d3d10umd_log_slot(&resize_log))
      DebugPrintf("ResizeTilePool #%u: pool=%p newSize=%llu tiles=%llu "
                  "allocations=%u\n", resize_log, hTilePool.pDrvPrivate,
                  (unsigned long long)NewSizeInBytes,
                  (unsigned long long)state->total_tiles, state->count);
}

/* pfnTiledResourceBarrier：提交待执行批次并加内存屏障，不做逐块跟踪。 */
void
TiledResourceBarrier(struct pipe_context *pipe)
{
   if (pipe == nullptr)
      return;

   const d3d10umd_tmap::TileBarrierPlan plan =
      d3d10umd_tmap::PlanTileBarrier();
   if (plan.submit_pending)
      pipe->flush(pipe, nullptr, 0);
   if (plan.memory_barrier && pipe->memory_barrier != nullptr)
      pipe->memory_barrier(pipe, PIPE_BARRIER_ALL);
}

namespace {

/* 一个资源块在拷贝里的位置：纹理给出子资源与裁到 mip 边缘的像素矩形，
 * 缓冲给出块内的字节范围。 */
struct TiledCopyTileGeometry {
   uint32_t subresource;
   uint32_t mip;
   uint32_t slice;
   uint32_t tile_x;
   uint32_t tile_y;
   d3d10umd_tile::PixelRect rect;
   uint64_t buffer_offset;
   uint64_t buffer_bytes;
};

/* 资源块号 → 拷贝用的位置。打包 mip 不能经 CopyTiles/UpdateTiles 访问
 * [规格 5.9.3.3]，遇到时拒绝并写原因。 */
bool
TiledCopyTileGeometryFor(const Resource *resource,
                         const struct TiledLayoutResult &layout, uint64_t tile,
                         struct TiledCopyTileGeometry *geometry, char *why,
                         size_t why_len)
{
   memset(geometry, 0, sizeof(*geometry));

   if (resource->tiled_buffer) {
      const uint64_t size = resource->resource->width0;

      if (tile >= layout.tiling.total_tiles) {
         snprintf(why, why_len, "the block index %llu is past the buffer's %llu "
                  "blocks", (unsigned long long)tile,
                  (unsigned long long)layout.tiling.total_tiles);
         return false;
      }
      geometry->buffer_offset = tile * d3d10umd_tile::TILE_BYTES;
      geometry->buffer_bytes = size - geometry->buffer_offset;
      if (geometry->buffer_bytes > d3d10umd_tile::TILE_BYTES)
         geometry->buffer_bytes = d3d10umd_tile::TILE_BYTES;
      return true;
   }

   const d3d10umd_tile::TextureTiling &tiling = layout.tiling;
   if (tiling.tiles_per_slice == 0 || tile >= tiling.total_tiles) {
      snprintf(why, why_len, "the block index %llu is past the resource's %llu "
               "blocks", (unsigned long long)tile,
               (unsigned long long)tiling.total_tiles);
      return false;
   }

   const uint32_t slice = (uint32_t)(tile / tiling.tiles_per_slice);
   const uint64_t in_slice = tile % tiling.tiles_per_slice;
   if (in_slice >= tiling.standard_tiles) {
      snprintf(why, why_len, "the block is in a packed mip; CopyTiles and "
               "UpdateTiles cannot access packed mips");
      return false;
   }

   uint32_t mip = 0;
   while (mip + 1 < tiling.standard_mips &&
          in_slice >= d3d10umd_tmap::MipStartTile(tiling, mip + 1))
      ++mip;
   const uint64_t local = in_slice - d3d10umd_tmap::MipStartTile(tiling, mip);
   const d3d10umd_tmap::MipTileExtent extent =
      d3d10umd_tmap::MipTileExtentFor(tiling, mip);
   if (extent.width == 0) {
      snprintf(why, why_len, "the mip %u has no tile extent", mip);
      return false;
   }

   geometry->mip = mip;
   geometry->slice = slice;
   geometry->tile_x = (uint32_t)(local % extent.width);
   geometry->tile_y = (uint32_t)(local / extent.width);
   geometry->subresource = mip + slice * tiling.mip_levels;

   const uint32_t mip_width =
      d3d10umd_tile::MipDimension(tiling.base_width, mip);
   const uint32_t mip_height =
      d3d10umd_tile::MipDimension(tiling.base_height, mip);
   if (!d3d10umd_tile::PixelRectForTile(geometry->tile_x, geometry->tile_y,
                                        mip_width, mip_height, tiling.shape,
                                        &geometry->rect)) {
      snprintf(why, why_len, "the block coordinate is past the mip %u size "
               "%ux%u", mip, mip_width, mip_height);
      return false;
   }
   return true;
}

/* 校验区域并算出块号范围。区域大小为空的含义与 UpdateTileMappings 相同。 */
bool
TiledCopyPlanRegion(const struct TiledLayoutResult &layout,
                    const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE *coord,
                    const D3DWDDM1_3DDI_TILE_REGION_SIZE *size,
                    d3d10umd_tmap::RegionPlan *plan, char *why, size_t why_len)
{
   const d3d10umd_tmap::RegionCoordinate c = {
      coord->X, coord->Y, coord->Z, coord->Subresource };
   const d3d10umd_tmap::RegionSize s = {
      size->NumTiles, size->bUseBox != FALSE, size->Width, size->Height,
      size->Depth };
   d3d10umd_tmap::TileMappingFailure failure = {};

   failure.region = 0;
   const d3d10umd_tmap::TileMappingVerdict verdict =
      d3d10umd_tmap::PlanRegion(layout.tiling, c, s, plan, &failure);
   if (verdict != d3d10umd_tmap::TMAP_OK) {
      d3d10umd_tmap::TileMappingFailureText(why, why_len, failure);
      return false;
   }
   return true;
}

/* 区域里第 index 个块的资源块号。盒区域按 x 先、y 后、z 后展开；线性区域
 * 从起点连续取。 */
uint64_t
TiledCopyTileAt(const struct TiledLayoutResult &layout,
                const d3d10umd_tmap::RegionPlan &plan, uint64_t index)
{
   if (!plan.use_box)
      return plan.start_tile + index;

   const uint64_t x = index % plan.width;
   const uint64_t y = (index / plan.width) % plan.height;
   const uint64_t z = index / ((uint64_t)plan.width * plan.height);

   return plan.start_tile + z * layout.tiling.tiles_per_slice +
          y * plan.row_tiles + x;
}

/* 纹理的暂存副本布局是线性的：非多重采样按行连续，多重采样按采样平面分开。
 * 规范的 CPU 线性布局按采样号交错；这里逐行（多重采样时逐像素）换算。 */
void
TiledCopyCanonicalToStaging(const uint8_t *tile, void *map,
                            const struct pipe_transfer *transfer,
                            const struct TiledCopyTileGeometry &geometry,
                            const struct TiledLayoutResult &layout,
                            const d3d10umd_tile::FormatDesc &desc,
                            uint32_t samples)
{
   d3d10umd_tile::TileBlockLayout block;

   if (!d3d10umd_tile::TileBlockLayoutFor(desc.format, &block))
      return;

   const uint32_t units_w = geometry.rect.width / block.width;
   const uint32_t rows = geometry.rect.height / block.height;
   const uint64_t full_units_w = layout.tiling.shape.width / block.width;
   const uint64_t canonical_pitch =
      d3d10umd_tile::LinearRowPitch(layout.tiling.shape, desc, samples);
   uint8_t *dst = (uint8_t *)map;

   if (samples <= 1) {
      const uint64_t row_bytes = (uint64_t)units_w * block.bytes;

      for (uint32_t r = 0; r < rows; ++r)
         memcpy(dst + (uint64_t)r * transfer->stride,
                tile + (uint64_t)r * canonical_pitch, row_bytes);
      return;
   }

   const uint64_t sample_stride = (uint64_t)transfer->stride * rows;
   for (uint32_t s = 0; s < samples; ++s) {
      for (uint32_t r = 0; r < rows; ++r) {
         for (uint32_t x = 0; x < units_w; ++x) {
            const uint64_t src = ((uint64_t)r * full_units_w + x) * samples *
                                 block.bytes + (uint64_t)s * block.bytes;
            const uint64_t dst_off = (uint64_t)s * sample_stride +
                                     (uint64_t)r * transfer->stride +
                                     (uint64_t)x * block.bytes;

            memcpy(dst + dst_off, tile + src, block.bytes);
         }
      }
   }
}

void
TiledCopyStagingToCanonical(uint8_t *tile, const void *map,
                            const struct pipe_transfer *transfer,
                            const struct TiledCopyTileGeometry &geometry,
                            const struct TiledLayoutResult &layout,
                            const d3d10umd_tile::FormatDesc &desc,
                            uint32_t samples)
{
   d3d10umd_tile::TileBlockLayout block;

   if (!d3d10umd_tile::TileBlockLayoutFor(desc.format, &block))
      return;

   const uint32_t units_w = geometry.rect.width / block.width;
   const uint32_t rows = geometry.rect.height / block.height;
   const uint64_t full_units_w = layout.tiling.shape.width / block.width;
   const uint64_t canonical_pitch =
      d3d10umd_tile::LinearRowPitch(layout.tiling.shape, desc, samples);
   const uint8_t *src = (const uint8_t *)map;

   if (samples <= 1) {
      const uint64_t row_bytes = (uint64_t)units_w * block.bytes;

      for (uint32_t r = 0; r < rows; ++r)
         memcpy(tile + (uint64_t)r * canonical_pitch,
                src + (uint64_t)r * transfer->stride, row_bytes);
      return;
   }

   const uint64_t sample_stride = (uint64_t)transfer->stride * rows;
   for (uint32_t s = 0; s < samples; ++s) {
      for (uint32_t r = 0; r < rows; ++r) {
         for (uint32_t x = 0; x < units_w; ++x) {
            const uint64_t dst = ((uint64_t)r * full_units_w + x) * samples *
                                 block.bytes + (uint64_t)s * block.bytes;
            const uint64_t src_off = (uint64_t)s * sample_stride +
                                     (uint64_t)r * transfer->stride +
                                     (uint64_t)x * block.bytes;

            memcpy(tile + dst, src + src_off, block.bytes);
         }
      }
   }
}

/* 一个纹理块与规范线性块之间的拷贝。to_staging 为真时写纹理（暂存 → 纹理
 * 在 unmap 时 blit），为假时读纹理（map 时 blit 到暂存）。 */
bool
TiledCopyTextureTile(struct pipe_context *pipe, const Resource *resource,
                     const struct TiledLayoutResult &layout,
                     const struct TiledCopyTileGeometry &geometry,
                     const uint8_t *src_tile, uint8_t *dst_tile,
                     bool to_staging, bool no_overwrite, char *why,
                     size_t why_len)
{
   struct pipe_box box;
   box.x = (int)geometry.rect.x;
   box.y = (int)geometry.rect.y;
   box.z = (int)geometry.slice;
   box.width = (int)geometry.rect.width;
   box.height = (int)geometry.rect.height;
   box.depth = 1;

   unsigned usage = to_staging ? PIPE_MAP_WRITE : PIPE_MAP_READ;
   if (to_staging && no_overwrite)
      usage |= PIPE_MAP_UNSYNCHRONIZED;

   struct pipe_transfer *transfer = nullptr;
   void *map = pipe->texture_map(pipe, resource->resource, geometry.mip, usage,
                                 &box, &transfer);
   if (map == nullptr) {
      snprintf(why, why_len, "the staging map of mip %u box %d,%d %dx%d "
               "failed", geometry.mip, box.x, box.y, box.width, box.height);
      return false;
   }

   const d3d10umd_tile::FormatDesc desc =
      d3d10umd_tile::TileFormatForDxgi((unsigned)resource->Format);
   const uint32_t samples = resource->resource->nr_samples;

   if (to_staging)
      TiledCopyCanonicalToStaging(src_tile, map, transfer, geometry, layout,
                                  desc, samples);
   else
      TiledCopyStagingToCanonical(dst_tile, map, transfer, geometry, layout,
                                  desc, samples);
   pipe->texture_unmap(pipe, transfer);
   return true;
}

/* 一个平铺缓冲块与规范线性块之间的拷贝。池块是线性布局，直接映射池块。 */
bool
TiledCopyBufferTile(struct pipe_context *pipe, struct pipe_resource *pool_res,
                    uint64_t pool_offset, const uint8_t *src_tile,
                    uint8_t *dst_tile, uint64_t valid_bytes, bool to_pool,
                    bool no_overwrite, char *why, size_t why_len)
{
   struct pipe_box box;
   box.x = (int)pool_offset;
   box.y = 0;
   box.z = 0;
   box.width = (int)d3d10umd_tile::TILE_BYTES;
   box.height = 1;
   box.depth = 1;

   /* 映射 64 KiB 块，终点也要落在 int 里：pan_resource.c 的 box.x + box.width
    * 按 int 计算。 */
   if (pool_offset > (uint64_t)INT_MAX - d3d10umd_tile::TILE_BYTES) {
      snprintf(why, why_len, "the pool block at offset %llu does not fit the "
               "32-bit map offset", (unsigned long long)pool_offset);
      return false;
   }

   unsigned usage = to_pool ? PIPE_MAP_WRITE : PIPE_MAP_READ;
   if (to_pool && no_overwrite)
      usage |= PIPE_MAP_UNSYNCHRONIZED;

   struct pipe_transfer *transfer = nullptr;
   void *map = pipe->buffer_map(pipe, pool_res, 0, usage, &box, &transfer);
   if (map == nullptr) {
      snprintf(why, why_len, "the pool block map at offset %llu failed",
               (unsigned long long)pool_offset);
      return false;
   }

   if (to_pool)
      memcpy(map, src_tile, (size_t)valid_bytes);
   else
      memcpy(dst_tile, map, (size_t)valid_bytes);
   pipe->buffer_unmap(pipe, transfer);
   return true;
}

/* 写一个已映射的资源块。平铺缓冲写池块；纹理经暂存副本写。 */
bool
TiledCopyWriteTiledTile(struct pipe_context *pipe, Resource *resource,
                        const struct TiledLayoutResult &layout,
                        TiledResourceState *state,
                        const struct TiledCopyTileGeometry &geometry,
                        const d3d10umd_tmap::TileMapping &mapping,
                        const uint8_t *tile, bool no_overwrite, char *why,
                        size_t why_len)
{
   if (resource->tiled_buffer) {
      struct pipe_resource *pool_res =
         TiledPoolResourceFor(state->pool, mapping.allocation);

      if (pool_res == nullptr) {
         snprintf(why, why_len, "the mapping points to allocation %u, which is "
                  "not in the pool", mapping.allocation);
         return false;
      }
      return TiledCopyBufferTile(
         pipe, pool_res,
         (uint64_t)mapping.tile_index * d3d10umd_tile::TILE_BYTES, tile,
         nullptr, geometry.buffer_bytes, true, no_overwrite, why, why_len);
   }

   return TiledCopyTextureTile(pipe, resource, layout, geometry, tile, nullptr,
                               true, no_overwrite, why, why_len);
}

/* 读一个已映射的资源块。平铺缓冲读池块；纹理经暂存副本读。 */
bool
TiledCopyReadTiledTile(struct pipe_context *pipe, Resource *resource,
                       const struct TiledLayoutResult &layout,
                       TiledResourceState *state,
                       const struct TiledCopyTileGeometry &geometry,
                       const d3d10umd_tmap::TileMapping &mapping, uint8_t *tile,
                       char *why, size_t why_len)
{
   if (resource->tiled_buffer) {
      struct pipe_resource *pool_res =
         TiledPoolResourceFor(state->pool, mapping.allocation);

      if (pool_res == nullptr) {
         snprintf(why, why_len, "the mapping points to allocation %u, which is "
                  "not in the pool", mapping.allocation);
         return false;
      }
      return TiledCopyBufferTile(
         pipe, pool_res,
         (uint64_t)mapping.tile_index * d3d10umd_tile::TILE_BYTES, nullptr,
         tile, geometry.buffer_bytes, false, false, why, why_len);
   }

   return TiledCopyTextureTile(pipe, resource, layout, geometry, nullptr, tile,
                               false, false, why, why_len);
}

} /* namespace */

/* pfnCopyTiles：平铺资源与线性缓冲之间的 64 KiB 块拷贝，经 CPU 做。方向由
 * Flags 的 LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE 或
 * SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER 给出。NULL 块读为 0、写丢弃。 */
void
TiledCopyTiles(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hTiledResource,
               __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE
                  *pTileRegionStartCoord,
               __in const D3DWDDM1_3DDI_TILE_REGION_SIZE *pTileRegionSize,
               D3D10DDI_HRESOURCE hBuffer, UINT64 BufferStartOffsetInBytes,
               UINT Flags)
{
   enum RejectKind {
      REJECT_RESOURCE,
      REJECT_FLAGS,
      REJECT_OFFSET,
      REJECT_LAYOUT,
      REJECT_REGION,
      REJECT_TABLE,
      REJECT_IDLE,
      REJECT_ALLOC,
      REJECT_COPY,
      REJECT_COUNT,
   };
   static unsigned reject_log[REJECT_COUNT] = {};
   Resource *resource = CastResource(hTiledResource);
   Resource *buffer = CastResource(hBuffer);
   struct pipe_context *pipe = CastPipeContext(hDevice);
   const UINT direction = Flags & (D3DWDDM1_3DDI_TILE_COPY_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE |
                                   D3DWDDM1_3DDI_TILE_COPY_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER);
   const bool no_overwrite =
      (Flags & D3DWDDM1_3DDI_TILE_COPY_NO_OVERWRITE) != 0;
   struct TiledLayoutResult layout;
   d3d10umd_tmap::RegionPlan plan;
   char why[256];
   uint8_t *tile = nullptr;
   bool ok = true;

   if (resource == nullptr || !resource->tiled || resource->resource == nullptr ||
       buffer == nullptr || buffer->resource == nullptr || buffer->tiled ||
       buffer->tile_pool || pTileRegionStartCoord == nullptr ||
       pTileRegionSize == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_RESOURCE]))
         DebugPrintf("CopyTiles #%u: REJECT resource=%p field=tiled value=%d "
                     "buffer=%p: the tiled resource and a plain linear buffer "
                     "are required\n", reject_log[REJECT_RESOURCE],
                     hTiledResource.pDrvPrivate,
                     resource ? (resource->tiled ? 1 : 0) : -1,
                     hBuffer.pDrvPrivate);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if ((Flags & ~(D3DWDDM1_3DDI_TILE_COPY_NO_OVERWRITE |
                  D3DWDDM1_3DDI_TILE_COPY_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE |
                  D3DWDDM1_3DDI_TILE_COPY_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER)) != 0 ||
       (direction != D3DWDDM1_3DDI_TILE_COPY_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE &&
        direction != D3DWDDM1_3DDI_TILE_COPY_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER)) {
      if (d3d10umd_log_slot(&reject_log[REJECT_FLAGS]))
         DebugPrintf("CopyTiles #%u: REJECT resource=%p field=Flags value=0x%x "
                     "limit=0x7: exactly one copy direction and the optional "
                     "NO_OVERWRITE are allowed\n", reject_log[REJECT_FLAGS],
                     hTiledResource.pDrvPrivate, Flags);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if ((BufferStartOffsetInBytes % d3d10umd_tile::TILE_BYTES) != 0) {
      if (d3d10umd_log_slot(&reject_log[REJECT_OFFSET]))
         DebugPrintf("CopyTiles #%u: REJECT resource=%p field="
                     "BufferStartOffsetInBytes value=%llu limit=%u: the offset "
                     "must be a multiple of the tile size\n",
                     reject_log[REJECT_OFFSET], hTiledResource.pDrvPrivate,
                     (unsigned long long)BufferStartOffsetInBytes,
                     (unsigned)d3d10umd_tile::TILE_BYTES);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   const d3d10umd_tile::TileShapeVerdict layout_verdict =
      TiledResourceLayoutFor(resource, &layout);
   if (layout_verdict != d3d10umd_tile::TILE_SHAPE_OK) {
      d3d10umd_tile::TileShapeVerdictText(why, sizeof why, layout_verdict);
      if (d3d10umd_log_slot(&reject_log[REJECT_LAYOUT]))
         DebugPrintf("CopyTiles #%u: REJECT resource=%p field=layout value=%u: "
                     "%s\n", reject_log[REJECT_LAYOUT],
                     hTiledResource.pDrvPrivate, (unsigned)layout_verdict, why);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (!TiledCopyPlanRegion(layout, pTileRegionStartCoord, pTileRegionSize,
                            &plan, why, sizeof why)) {
      if (d3d10umd_log_slot(&reject_log[REJECT_REGION]))
         DebugPrintf("CopyTiles #%u: REJECT resource=%p coord=%u,%u,%u,%u "
                     "tiles=%u box=%d: %s\n", reject_log[REJECT_REGION],
                     hTiledResource.pDrvPrivate, pTileRegionStartCoord->X,
                     pTileRegionStartCoord->Y, pTileRegionStartCoord->Z,
                     pTileRegionStartCoord->Subresource,
                     pTileRegionSize->NumTiles,
                     pTileRegionSize->bUseBox != FALSE, why);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (plan.tile_count == 0)
      return;

   /* 先逐块核一遍，区域里有打包块时在拷贝之前拒绝，避免只拷了一半。 */
   for (uint64_t i = 0; i < plan.tile_count; ++i) {
      struct TiledCopyTileGeometry geometry;
      const uint64_t tile_index = TiledCopyTileAt(layout, plan, i);

      if (!TiledCopyTileGeometryFor(resource, layout, tile_index, &geometry,
                                    why, sizeof why)) {
         if (d3d10umd_log_slot(&reject_log[REJECT_REGION]))
            DebugPrintf("CopyTiles #%u: REJECT resource=%p field=region "
                        "value=%llu: %s\n", reject_log[REJECT_REGION],
                        hTiledResource.pDrvPrivate,
                        (unsigned long long)tile_index, why);
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
   }

   if (BufferStartOffsetInBytes > buffer->resource->width0 ||
       plan.tile_count > (buffer->resource->width0 - BufferStartOffsetInBytes) /
                            d3d10umd_tile::TILE_BYTES) {
      if (d3d10umd_log_slot(&reject_log[REJECT_OFFSET]))
         DebugPrintf("CopyTiles #%u: REJECT resource=%p field=buffer value=%llu "
                     "limit=%u: the %llu blocks do not fit the buffer\n",
                     reject_log[REJECT_OFFSET], hTiledResource.pDrvPrivate,
                     (unsigned long long)BufferStartOffsetInBytes,
                     buffer->resource->width0,
                     (unsigned long long)plan.tile_count);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (BufferStartOffsetInBytes > (uint64_t)INT_MAX ||
       plan.tile_count >
          ((uint64_t)INT_MAX - BufferStartOffsetInBytes) /
             d3d10umd_tile::TILE_BYTES) {
      if (d3d10umd_log_slot(&reject_log[REJECT_OFFSET]))
         DebugPrintf("CopyTiles #%u: REJECT resource=%p field="
                     "BufferStartOffsetInBytes value=%llu limit=%d: the copy "
                     "end does not fit the 32-bit map offset\n",
                     reject_log[REJECT_OFFSET], hTiledResource.pDrvPrivate,
                     (unsigned long long)BufferStartOffsetInBytes, INT_MAX);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   TiledResourceState *state = TiledStateFor(resource, layout.tiling);
   if (state == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_TABLE]))
         DebugPrintf("CopyTiles #%u: REJECT resource=%p field=table value=NULL: "
                     "the mapping table could not be allocated for %llu "
                     "blocks\n", reject_log[REJECT_TABLE],
                     hTiledResource.pDrvPrivate,
                     (unsigned long long)layout.tiling.total_tiles);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   const bool to_tiled =
      direction ==
      D3DWDDM1_3DDI_TILE_COPY_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE;

   /* NO_OVERWRITE 只承诺目的地址没有被尚未完成的 GPU 工作引用 [规格 5.9.3.3]，
    * 目的侧按它决定等不等。源侧仍要同步：TILED→LINEAR 的源是平铺资源，平铺
    * 缓冲的数据在池块里，池块不在批次 BO 表里，panfrost_ptr_map 的等待等不到
    * 写平铺缓冲的那个批次，所以这个方向一律先等 GPU 空闲。 */
   if (!no_overwrite || !to_tiled) {
      const int ret = panfrost_wddm_tile_wait_idle(pipe);

      if (ret != 0) {
         if (d3d10umd_log_slot(&reject_log[REJECT_IDLE]))
            DebugPrintf("CopyTiles #%u: REJECT resource=%p field=idle value=%d: "
                        "the GPU did not reach an idle point\n",
                        reject_log[REJECT_IDLE], hTiledResource.pDrvPrivate,
                        ret);
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
   }

   tile = (uint8_t *)malloc(d3d10umd_tile::TILE_BYTES);
   if (tile == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_ALLOC]))
         DebugPrintf("CopyTiles #%u: REJECT resource=%p field=tile value=%u: "
                     "the CPU tile buffer could not be allocated\n",
                     reject_log[REJECT_ALLOC], hTiledResource.pDrvPrivate,
                     (unsigned)d3d10umd_tile::TILE_BYTES);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   for (uint64_t i = 0; i < plan.tile_count && ok; ++i) {
      const uint64_t tile_index = TiledCopyTileAt(layout, plan, i);
      struct TiledCopyTileGeometry geometry;

      if (!TiledCopyTileGeometryFor(resource, layout, tile_index, &geometry,
                                    why, sizeof why)) {
         ok = false;
         break;
      }

      const d3d10umd_tmap::TileMapping &mapping =
         state->table.entries[tile_index];

      struct pipe_box box;
      box.x = (int)(BufferStartOffsetInBytes +
                    i * d3d10umd_tile::TILE_BYTES);
      box.y = 0;
      box.z = 0;
      box.width = (int)d3d10umd_tile::TILE_BYTES;
      box.height = 1;
      box.depth = 1;

      unsigned usage = to_tiled ? PIPE_MAP_READ : PIPE_MAP_WRITE;
      if (!to_tiled && no_overwrite)
         usage |= PIPE_MAP_UNSYNCHRONIZED;

      struct pipe_transfer *transfer = nullptr;
      void *map = pipe->buffer_map(pipe, buffer->resource, 0, usage, &box,
                                   &transfer);
      if (map == nullptr) {
         snprintf(why, sizeof why, "the linear buffer map at offset %llu "
                  "failed", (unsigned long long)box.x);
         ok = false;
         break;
      }

      if (to_tiled) {
         if (!mapping.mapped) {
            pipe->buffer_unmap(pipe, transfer);
            continue;
         }
         memcpy(tile, map, d3d10umd_tile::TILE_BYTES);
         pipe->buffer_unmap(pipe, transfer);
         ok = TiledCopyWriteTiledTile(pipe, resource, layout, state, geometry,
                                      mapping, tile, no_overwrite, why,
                                      sizeof why);
      } else {
         memset(tile, 0, d3d10umd_tile::TILE_BYTES);
         if (mapping.mapped)
            ok = TiledCopyReadTiledTile(pipe, resource, layout, state, geometry,
                                        mapping, tile, why, sizeof why);
         if (ok)
            memcpy(map, tile, d3d10umd_tile::TILE_BYTES);
         pipe->buffer_unmap(pipe, transfer);
      }
   }

   free(tile);
   if (!ok) {
      if (d3d10umd_log_slot(&reject_log[REJECT_COPY]))
         DebugPrintf("CopyTiles #%u: REJECT resource=%p field=copy value=0x%x: "
                     "%s\n", reject_log[REJECT_COPY],
                     hTiledResource.pDrvPrivate, Flags, why);
      SetError(hDevice, E_OUTOFMEMORY);
   }
}

/* pfnUpdateTiles：应用内存到平铺资源的 64 KiB 块拷贝，经 CPU 做。源数据按
 * 规范的线性块布局紧密排列；NULL 块写丢弃。 */
void
TiledUpdateTiles(D3D10DDI_HDEVICE hDevice,
                 D3D10DDI_HRESOURCE hDestTiledResource,
                 __in const D3DWDDM1_3DDI_TILED_RESOURCE_COORDINATE
                    *pDestTileRegionStartCoord,
                 __in const D3DWDDM1_3DDI_TILE_REGION_SIZE *pDestTileRegionSize,
                 __in const void *pSourceTileData, UINT Flags)
{
   enum RejectKind {
      REJECT_RESOURCE,
      REJECT_FLAGS,
      REJECT_LAYOUT,
      REJECT_REGION,
      REJECT_TABLE,
      REJECT_IDLE,
      REJECT_ALLOC,
      REJECT_COPY,
      REJECT_COUNT,
   };
   static unsigned reject_log[REJECT_COUNT] = {};
   Resource *resource = CastResource(hDestTiledResource);
   struct pipe_context *pipe = CastPipeContext(hDevice);
   const bool no_overwrite =
      (Flags & D3DWDDM1_3DDI_TILE_COPY_NO_OVERWRITE) != 0;
   struct TiledLayoutResult layout;
   d3d10umd_tmap::RegionPlan plan;
   char why[256];
   uint8_t *tile = nullptr;
   bool ok = true;

   if (resource == nullptr || !resource->tiled || resource->resource == nullptr ||
       pDestTileRegionStartCoord == nullptr || pDestTileRegionSize == nullptr ||
       (pSourceTileData == nullptr && pDestTileRegionSize->NumTiles != 0)) {
      if (d3d10umd_log_slot(&reject_log[REJECT_RESOURCE]))
         DebugPrintf("UpdateTiles #%u: REJECT resource=%p field=tiled value=%d "
                     "source=%p tiles=%u: a tiled resource and source data are "
                     "required\n", reject_log[REJECT_RESOURCE],
                     hDestTiledResource.pDrvPrivate,
                     resource ? (resource->tiled ? 1 : 0) : -1,
                     pSourceTileData,
                     pDestTileRegionSize ? pDestTileRegionSize->NumTiles : 0);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if ((Flags & ~(D3DWDDM1_3DDI_TILE_COPY_NO_OVERWRITE |
                  D3DWDDM1_3DDI_TILE_COPY_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE)) != 0) {
      if (d3d10umd_log_slot(&reject_log[REJECT_FLAGS]))
         DebugPrintf("UpdateTiles #%u: REJECT resource=%p field=Flags value=0x%x "
                     "limit=0x3: only NO_OVERWRITE and the linear-to-tiled "
                     "direction bit are accepted\n", reject_log[REJECT_FLAGS],
                     hDestTiledResource.pDrvPrivate, Flags);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   const d3d10umd_tile::TileShapeVerdict layout_verdict =
      TiledResourceLayoutFor(resource, &layout);
   if (layout_verdict != d3d10umd_tile::TILE_SHAPE_OK) {
      d3d10umd_tile::TileShapeVerdictText(why, sizeof why, layout_verdict);
      if (d3d10umd_log_slot(&reject_log[REJECT_LAYOUT]))
         DebugPrintf("UpdateTiles #%u: REJECT resource=%p field=layout value=%u: "
                     "%s\n", reject_log[REJECT_LAYOUT],
                     hDestTiledResource.pDrvPrivate, (unsigned)layout_verdict,
                     why);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (!TiledCopyPlanRegion(layout, pDestTileRegionStartCoord,
                            pDestTileRegionSize, &plan, why, sizeof why)) {
      if (d3d10umd_log_slot(&reject_log[REJECT_REGION]))
         DebugPrintf("UpdateTiles #%u: REJECT resource=%p coord=%u,%u,%u,%u "
                     "tiles=%u box=%d: %s\n", reject_log[REJECT_REGION],
                     hDestTiledResource.pDrvPrivate,
                     pDestTileRegionStartCoord->X,
                     pDestTileRegionStartCoord->Y,
                     pDestTileRegionStartCoord->Z,
                     pDestTileRegionStartCoord->Subresource,
                     pDestTileRegionSize->NumTiles,
                     pDestTileRegionSize->bUseBox != FALSE, why);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (plan.tile_count == 0)
      return;

   /* 先逐块核一遍，区域里有打包块时在拷贝之前拒绝，避免只写了一半。 */
   for (uint64_t i = 0; i < plan.tile_count; ++i) {
      struct TiledCopyTileGeometry geometry;
      const uint64_t tile_index = TiledCopyTileAt(layout, plan, i);

      if (!TiledCopyTileGeometryFor(resource, layout, tile_index, &geometry,
                                    why, sizeof why)) {
         if (d3d10umd_log_slot(&reject_log[REJECT_REGION]))
            DebugPrintf("UpdateTiles #%u: REJECT resource=%p field=region "
                        "value=%llu: %s\n", reject_log[REJECT_REGION],
                        hDestTiledResource.pDrvPrivate,
                        (unsigned long long)tile_index, why);
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
   }

   TiledResourceState *state = TiledStateFor(resource, layout.tiling);
   if (state == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_TABLE]))
         DebugPrintf("UpdateTiles #%u: REJECT resource=%p field=table value=NULL: "
                     "the mapping table could not be allocated for %llu "
                     "blocks\n", reject_log[REJECT_TABLE],
                     hDestTiledResource.pDrvPrivate,
                     (unsigned long long)layout.tiling.total_tiles);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (!no_overwrite) {
      const int ret = panfrost_wddm_tile_wait_idle(pipe);

      if (ret != 0) {
         if (d3d10umd_log_slot(&reject_log[REJECT_IDLE]))
            DebugPrintf("UpdateTiles #%u: REJECT resource=%p field=idle "
                        "value=%d: the GPU did not reach an idle point\n",
                        reject_log[REJECT_IDLE],
                        hDestTiledResource.pDrvPrivate, ret);
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
   }

   tile = (uint8_t *)malloc(d3d10umd_tile::TILE_BYTES);
   if (tile == nullptr) {
      if (d3d10umd_log_slot(&reject_log[REJECT_ALLOC]))
         DebugPrintf("UpdateTiles #%u: REJECT resource=%p field=tile value=%u: "
                     "the CPU tile buffer could not be allocated\n",
                     reject_log[REJECT_ALLOC],
                     hDestTiledResource.pDrvPrivate,
                     (unsigned)d3d10umd_tile::TILE_BYTES);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   for (uint64_t i = 0; i < plan.tile_count && ok; ++i) {
      const uint64_t tile_index = TiledCopyTileAt(layout, plan, i);
      struct TiledCopyTileGeometry geometry;

      if (!TiledCopyTileGeometryFor(resource, layout, tile_index, &geometry,
                                    why, sizeof why)) {
         ok = false;
         break;
      }

      const d3d10umd_tmap::TileMapping &mapping =
         state->table.entries[tile_index];
      if (!mapping.mapped)
         continue;

      const uint8_t *source =
         (const uint8_t *)pSourceTileData + i * d3d10umd_tile::TILE_BYTES;
      memcpy(tile, source, d3d10umd_tile::TILE_BYTES);
      ok = TiledCopyWriteTiledTile(pipe, resource, layout, state, geometry,
                                   mapping, tile, no_overwrite, why,
                                   sizeof why);
   }

   free(tile);
   if (!ok) {
      if (d3d10umd_log_slot(&reject_log[REJECT_COPY]))
         DebugPrintf("UpdateTiles #%u: REJECT resource=%p field=copy value=0x%x: "
                     "%s\n", reject_log[REJECT_COPY],
                     hDestTiledResource.pDrvPrivate, Flags, why);
      SetError(hDevice, E_OUTOFMEMORY);
   }
}

/* 平铺池的让出与收回：池的分配表里每块分配都走资源级入口。平铺资源本身
 * 不让出（它的身份分配只承载地址），由 DxgiFns.cpp 跳过。 */
unsigned
TiledPoolAllocationCount(const struct Resource *pool)
{
   if (pool == nullptr || !pool->tile_pool)
      return 0;
   const TiledPoolState *state = (const TiledPoolState *)pool->tiled_state;
   if (state != nullptr)
      return state->count;
   /* 建好但从未映射、也从未调整过的池没有池状态；建池时的那块分配仍在
    * Resource::resource 上，按一块分配计。 */
   return pool->resource != nullptr ? 1 : 0;
}

unsigned
TiledPoolOffer(struct pipe_context *pipe, struct Resource *pool,
               unsigned priority)
{
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   if (pool == nullptr || !pool->tile_pool)
      return 0;
   TiledPoolState *state = (TiledPoolState *)pool->tiled_state;
   if (state == nullptr) {
      /* 没有池状态时只有建池时的那块分配（Resource::resource）。 */
      if (pool->resource != nullptr &&
          panfrost_resource_offer(
             pipe, (struct panfrost_resource *)pool->resource, priority))
         return 1;
      return 0;
   }

   unsigned offered = 0;
   for (uint32_t i = 0; i < state->count; ++i) {
      struct pipe_resource *resource = state->resources[i];
      if (resource != nullptr &&
          panfrost_resource_offer(
             pipe, (struct panfrost_resource *)resource, priority))
         ++offered;
   }
   return offered;
#else
   (void)pipe;
   (void)pool;
   (void)priority;
   return 0;
#endif
}

unsigned
TiledPoolReclaim(struct Resource *pool)
{
#if defined(D3D10UMD_HAVE_PANFROST_OFFER)
   if (pool == nullptr || !pool->tile_pool)
      return 0;
   TiledPoolState *state = (TiledPoolState *)pool->tiled_state;
   if (state == nullptr) {
      /* 没有池状态时只有建池时的那块分配（Resource::resource）。 */
      if (pool->resource != nullptr &&
          panfrost_resource_reclaim((struct panfrost_resource *)pool->resource))
         return 1;
      return 0;
   }

   unsigned discarded = 0;
   for (uint32_t i = 0; i < state->count; ++i) {
      struct pipe_resource *resource = state->resources[i];
      if (resource != nullptr &&
          panfrost_resource_reclaim((struct panfrost_resource *)resource))
         ++discarded;
   }
   return discarded;
#else
   (void)pool;
   return 0;
#endif
}
