/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-TILE-COPY
 */

/*
 * CopyTiles 的前端入口（模块文档 rk3588gpu-win/docs/d3d12/tiled/copy-tiles/）。接口与
 * 判定次序见 d3d12_cmd_tile_copy.h。
 *
 * 保留资源的稀疏对象在建立时已放进资源对象的缓冲或图像字段（偏移 0），块映射
 * 只改稀疏对象自己的页表，因此本入口按普通资源取两端的后端对象：保留纹理读
 * texture.image，两个缓冲经 d3d12_resource_backend_buffer。映到 NULL 的块绑在
 * 资源自己的零页上，拷贝仍然进行（层级 1 对 NULL 块的读写未定义，不使设备
 * 移除即可）。
 *
 * 谓词区间：CopyTiles 在 D3D12 受 SetPredication 控制的名单里
 * [参考: ext-src/ms-win32-direct3d12/desktop-src/direct3d12/predication.md:54]，
 * 区间只包住拷贝，两次传输屏障在区间之外。
 */

#include "d3d12_cmd_tile_copy.h"

#include "d3d12_cmd_backend.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_rules.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_reserved.h"
#include "d3d12_resource.h"

#include <stdio.h>
#include <stdlib.h>

/* 两次传输屏障：拷贝阶段的传输写到拷贝阶段的传输读写（与 COPY_DEST、
 * COPY_SOURCE 两种状态在 d3d12_barrier_rules.h 里的换算相同）。 */
#define TILE_COPY_BARRIER_SRC_STAGES D3D12_CMD_STAGE_COPY
#define TILE_COPY_BARRIER_SRC_ACCESS D3D12_CMD_ACCESS_TRANSFER_WRITE
#define TILE_COPY_BARRIER_DST_STAGES D3D12_CMD_STAGE_COPY
#define TILE_COPY_BARRIER_DST_ACCESS                                         \
   (D3D12_CMD_ACCESS_TRANSFER_READ | D3D12_CMD_ACCESS_TRANSFER_WRITE)

int
d3d12_cmd_tile_copy_prepare(const D3D12DDIARG_CREATERESOURCE_0109 *tiled_desc,
                            const struct d3d12_tile_space *space,
                            const D3D12DDI_TILED_RESOURCE_COORDINATE *coord,
                            const D3D12DDI_TILE_REGION_SIZE *size,
                            uint64_t buffer_offset, uint64_t buffer_size,
                            D3D12DDI_TILE_COPY_FLAGS flags,
                            struct d3d12_tile_copy_item *items, uint32_t cap,
                            struct d3d12_cmd_tile_copy_plan *out,
                            struct d3d12_texture_rules_error *err)
{
   const unsigned raw = (unsigned)flags;
   uint32_t count = 0u;
   uint32_t i;

   if (tiled_desc == NULL || space == NULL || out == NULL) {
      d3d12_texture_rules_reject(err, "space", 0,
                                 "tile copy arguments contain NULL pointer",
                                 E_INVALIDARG);
      return 0;
   }
   if (!d3d12_tile_copy_flags_valid(flags, err))
      return 0;
   if (tiled_desc->SampleDesc.Count > 1u || space->shape.samples > 1u) {
      d3d12_texture_rules_reject(
         err, "SampleDesc.Count", tiled_desc->SampleDesc.Count,
         "CopyTiles does not support multisampled tiled resources (the "
         "linear tile layout interleaves samples, the backend copies have no "
         "such layout)",
         E_INVALIDARG);
      return 0;
   }
   if (!d3d12_tile_copy_plan(space, coord, size, buffer_offset, items, cap,
                             &count, err))
      return 0;

   for (i = 0u; i < count; i++) {
      const struct d3d12_tile_copy_item *item = &items[i];

      /* 计划已核过 buffer_offset 不回绕；这里核加上有效字节数之后的末端。 */
      if (item->buffer_offset > buffer_size ||
          item->valid_bytes > buffer_size - item->buffer_offset) {
         d3d12_texture_rules_reject(
            err, "BufferStartOffsetInBytes", buffer_offset,
            "a tile of the copy ends beyond the linear buffer Width",
            E_INVALIDARG);
         return 0;
      }
   }

   out->to_resource =
      (raw & (unsigned)
                D3D12DDI_TILE_COPY_FLAG_LINEAR_BUFFER_TO_SWIZZLED_TILED_RESOURCE) !=
      0u;
   out->no_hazard = (raw & (unsigned)D3D12DDI_TILE_COPY_FLAG_NO_HAZARD) != 0u;
   out->is_buffer = space->shape.is_buffer;
   out->aspect = ((unsigned)tiled_desc->Flags &
                  (unsigned)D3D12DDI_RESOURCE_FLAG_0003_DEPTH_STENCIL) != 0u
                    ? D3D12_IMAGE_ASPECT_DEPTH
                    : D3D12_IMAGE_ASPECT_COLOR;
   out->row_length = space->shape.is_buffer ? 0u : space->shape.width;
   out->image_height = space->shape.is_buffer ? 0u : space->shape.height;
   out->count = count;
   out->items = items;
   return 1;
}

/* 一次传输屏障。后端缺失或失败时进入出错态并回假。 */
static bool
tile_copy_barrier(D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_device *dev,
                  void *cmdbuf, const char *when)
{
   HRESULT hr;

   if (dev->backend == NULL || dev->backend->cmd->cmd_barrier == NULL) {
      D3D12_LOG_ONCE("no command barrier backend",
                     "pfnCopyTiles: command list %p: this build has no "
                     "command barrier backend, the transfer barrier %s the "
                     "copy is not recorded",
                     hCommandList.pDrvPrivate, when);
      d3d12_cmd_list_backend_failed(hCommandList, E_FAIL);
      return false;
   }
   hr = dev->backend->cmd->cmd_barrier(dev, cmdbuf, TILE_COPY_BARRIER_SRC_STAGES,
                                  TILE_COPY_BARRIER_SRC_ACCESS,
                                  TILE_COPY_BARRIER_DST_STAGES,
                                  TILE_COPY_BARRIER_DST_ACCESS);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE("backend barrier failed",
                     "pfnCopyTiles: command list %p: backend cmd_barrier "
                     "returned HRESULT 0x%08lx for the transfer barrier %s the "
                     "copy",
                     hCommandList.pDrvPrivate, (unsigned long)hr, when);
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return false;
   }
   return true;
}

/* 保留纹理一侧：全部块的区域在一次后端调用里交下。返回 S_OK 或后端的返回码；
 * 分配失败返回 E_OUTOFMEMORY。原因行由本函数写出。 */
static HRESULT
tile_copy_texture(D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_device *dev,
                  void *cmdbuf, const struct d3d12_tile_space *space,
                  const struct d3d12_cmd_tile_copy_plan *plan, void *image,
                  void *buffer, uint64_t buffer_base)
{
   struct d3d12_draw_image_copy_region *regions;
   uint32_t i;
   HRESULT hr;

   if (dev->backend == NULL ||
       (plan->to_resource ? dev->backend->cmd->cmd_copy_buffer_to_image == NULL
                          : dev->backend->cmd->cmd_copy_image_to_buffer == NULL)) {
      D3D12_LOG_ONCE(plan->to_resource ? "no command copy buffer backend"
                                       : "no command copy image backend",
                     "pfnCopyTiles: command list %p: this build has no "
                     "command copy %s backend, the copy is not recorded",
                     hCommandList.pDrvPrivate,
                     plan->to_resource ? "buffer to image" : "image to buffer");
      return E_FAIL;
   }

   regions = malloc((size_t)plan->count * sizeof(*regions));
   if (regions == NULL) {
      D3D12_LOG_ONCE("region alloc",
                     "pfnCopyTiles: command list %p: cannot allocate %u copy "
                     "region(s), the copy is not recorded",
                     hCommandList.pDrvPrivate, (unsigned)plan->count);
      return E_OUTOFMEMORY;
   }
   for (i = 0u; i < plan->count; i++) {
      const struct d3d12_tile_copy_item *item = &plan->items[i];

      regions[i].buffer_offset = buffer_base + item->buffer_offset;
      regions[i].buffer_row_length = plan->row_length;
      regions[i].buffer_image_height = plan->image_height;
      regions[i].aspects = plan->aspect;
      regions[i].mip_level = item->subresource % space->mip_levels;
      regions[i].base_array_layer = item->subresource / space->mip_levels;
      regions[i].layer_count = 1u;
      regions[i].image_offset[0] = (int32_t)item->x;
      regions[i].image_offset[1] = (int32_t)item->y;
      regions[i].image_offset[2] = (int32_t)item->z;
      regions[i].image_extent[0] = item->width;
      regions[i].image_extent[1] = item->height;
      regions[i].image_extent[2] = item->depth;
   }

   hr = plan->to_resource
           ? dev->backend->cmd->cmd_copy_buffer_to_image(dev, cmdbuf, buffer, image,
                                                    plan->count, regions)
           : dev->backend->cmd->cmd_copy_image_to_buffer(dev, cmdbuf, image, buffer,
                                                    plan->count, regions);
   free(regions);
   if (FAILED(hr)) {
      D3D12_LOG_ONCE(plan->to_resource ? "backend copy buffer to image failed"
                                       : "backend copy image to buffer failed",
                     "pfnCopyTiles: command list %p: backend cmd_copy_%s "
                     "returned HRESULT 0x%08lx (image %p, buffer %p, "
                     "regions=%u), the copy is not recorded",
                     hCommandList.pDrvPrivate,
                     plan->to_resource ? "buffer_to_image" : "image_to_buffer",
                     (unsigned long)hr, image, buffer, (unsigned)plan->count);
   }
   return hr;
}

/* 保留缓冲一侧：每块一次缓冲拷贝，长度是该块的有效字节数。返回 S_OK 或第一个
 * 失败的后端返回码（其后的块不再录）。 */
static HRESULT
tile_copy_buffer(D3D12DDI_HCOMMANDLIST hCommandList, struct d3d12_device *dev,
                 void *cmdbuf, const struct d3d12_cmd_tile_copy_plan *plan,
                 void *tiled, uint64_t tiled_base, void *buffer,
                 uint64_t buffer_base)
{
   uint32_t i;

   if (dev->backend == NULL || dev->backend->cmd->cmd_copy_buffer == NULL) {
      D3D12_LOG_ONCE("no command copy backend",
                     "pfnCopyTiles: command list %p: this build has no "
                     "command copy backend, the copy is not recorded",
                     hCommandList.pDrvPrivate);
      return E_FAIL;
   }
   for (i = 0u; i < plan->count; i++) {
      const struct d3d12_tile_copy_item *item = &plan->items[i];
      const uint64_t tiled_offset = tiled_base + item->resource_byte_offset;
      const uint64_t linear_offset = buffer_base + item->buffer_offset;
      HRESULT hr;

      hr = plan->to_resource
              ? dev->backend->cmd->cmd_copy_buffer(dev, cmdbuf, tiled, tiled_offset,
                                              buffer, linear_offset,
                                              item->valid_bytes)
              : dev->backend->cmd->cmd_copy_buffer(dev, cmdbuf, buffer,
                                              linear_offset, tiled,
                                              tiled_offset, item->valid_bytes);
      if (FAILED(hr)) {
         D3D12_LOG_ONCE("backend copy buffer failed",
                        "pfnCopyTiles: command list %p: backend "
                        "cmd_copy_buffer returned HRESULT 0x%08lx (tile %u of "
                        "%u: resource tile %u offset=%llu, linear buffer "
                        "offset=%llu, size=%u), the rest of the copy is not "
                        "recorded",
                        hCommandList.pDrvPrivate, (unsigned long)hr,
                        (unsigned)i, (unsigned)plan->count,
                        (unsigned)item->resource_tile,
                        (unsigned long long)tiled_offset,
                        (unsigned long long)linear_offset,
                        (unsigned)item->valid_bytes);
         return hr;
      }
   }
   return S_OK;
}

/* 句柄的文本：空句柄写 "NULL"，其余写指针值。 */
static void
tile_copy_ptr_text(const void *ptr, char *buf, size_t size)
{
   if (ptr == NULL)
      snprintf(buf, size, "NULL");
   else
      snprintf(buf, size, "%p", ptr);
}

/* 计划被拒那一行的去重键："plan <字段> <原因>"。规则头的同一字段对应多种原因
 * （例如 Flags 的未知位与两个方向位都带），键只取字段名时后出现的原因永远不写，
 * 所以键带上原因。原因长于缓冲时截断，末尾 9 个字符换成空格加字段与原因全文的
 * FNV-1a 散列（8 位十六进制），截断后同字段的两种原因仍是不同的键。 */
static void
tile_copy_reject_key(char *key, size_t size, const char *field,
                     const char *reason)
{
   const char *parts[2];
   uint32_t hash = 2166136261u;
   int n;

   n = snprintf(key, size, "plan %s %s", field, reason);
   if (n >= 0 && (size_t)n < size)
      return;
   parts[0] = field;
   parts[1] = reason;
   for (int i = 0; i < 2; i++) {
      for (const unsigned char *p = (const unsigned char *)parts[i];
           *p != '\0'; p++) {
         hash ^= *p;
         hash *= 16777619u;
      }
      hash ^= (unsigned char)' ';
      hash *= 16777619u;
   }
   snprintf(key + size - 10u, 10u, " %08x", (unsigned)hash);
}

/* 入参行：第一次写关键行，之后在详细开关打开时写详细行。开发板上据此核对运行时
 * 在 DDI 上交下的区域起点、区域大小、偏移与标志。 */
static void
tile_copy_args_line(D3D12DDI_HCOMMANDLIST hCommandList,
                    D3D12DDI_HRESOURCE hResource,
                    const D3D12DDI_TILED_RESOURCE_COORDINATE *coord,
                    const D3D12DDI_TILE_REGION_SIZE *size,
                    D3D12DDI_HRESOURCE hBuffer, UINT64 offset,
                    D3D12DDI_TILE_COPY_FLAGS flags)
{
   static const char fmt[] =
      "pfnCopyTiles: args: cmdlist=%s resource=%s coord=%s size=%s "
      "buffer=%s buffer_offset=%llu flags=0x%x";
   char cmdlist_str[32], res_str[32], buf_str[32];
   char coord_str[64], size_str[64];
   int key_line;

   if (!d3d12_log_first_wanted("pfnCopyTiles", "args", &key_line))
      return;

   tile_copy_ptr_text(hCommandList.pDrvPrivate, cmdlist_str,
                      sizeof(cmdlist_str));
   tile_copy_ptr_text(hResource.pDrvPrivate, res_str, sizeof(res_str));
   tile_copy_ptr_text(hBuffer.pDrvPrivate, buf_str, sizeof(buf_str));

   if (coord == NULL)
      snprintf(coord_str, sizeof(coord_str), "NULL");
   else
      snprintf(coord_str, sizeof(coord_str), "(%u,%u,%u,sub=%u)",
               (unsigned)coord->X, (unsigned)coord->Y, (unsigned)coord->Z,
               (unsigned)coord->Subresource);
   if (size == NULL)
      snprintf(size_str, sizeof(size_str), "NULL");
   else
      snprintf(size_str, sizeof(size_str), "(tiles=%u,box=%u,%ux%ux%u)",
               (unsigned)size->NumTiles, (unsigned)(size->UseBox ? 1u : 0u),
               (unsigned)size->Width, (unsigned)size->Height,
               (unsigned)size->Depth);

   if (key_line)
      d3d12_log(fmt, cmdlist_str, res_str, coord_str, size_str, buf_str,
                (unsigned long long)offset, (unsigned)flags);
   else
      d3d12_log_verbose(fmt, cmdlist_str, res_str, coord_str, size_str,
                        buf_str, (unsigned long long)offset, (unsigned)flags);
}

/* 保留资源一侧：建出的保留资源、有块号空间与稀疏对象。不合格时写原因回假。 */
static bool
tile_copy_tiled_side(D3D12DDI_HCOMMANDLIST hCommandList,
                     const struct d3d12_resource *resource,
                     const D3D12DDIARG_CREATERESOURCE_0109 **out_desc,
                     const struct d3d12_tile_space **out_space,
                     void **out_object, uint64_t *out_base)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   const struct d3d12_tile_space *space;
   void *object;
   uint64_t base = 0u;

   if (resource == NULL || !d3d12_resource_is_created(resource) ||
       (desc = d3d12_resource_desc(resource)) == NULL) {
      D3D12_LOG_ONCE("tiled resource not created",
                     "pfnCopyTiles: command list %p: hResource %p is not a "
                     "created resource, the copy is skipped",
                     hCommandList.pDrvPrivate, (const void *)resource);
      return false;
   }
   space = d3d12_reserved_space(resource);
   if (!d3d12_reserved_is(resource) || space == NULL) {
      D3D12_LOG_ONCE("tiled resource not reserved",
                     "pfnCopyTiles: command list %p: hResource %p "
                     "ResourceType=%u Layout=%u is not a reserved (tiled) "
                     "resource, the copy is skipped",
                     hCommandList.pDrvPrivate, (const void *)resource,
                     (unsigned)desc->ResourceType, (unsigned)desc->Layout);
      return false;
   }
   if (space->shape.is_buffer)
      object = d3d12_resource_backend_buffer(resource, &base);
   else
      object = resource->texture.image;
   if (object == NULL) {
      D3D12_LOG_ONCE("tiled resource no backend object",
                     "pfnCopyTiles: command list %p: reserved resource %p "
                     "ResourceType=%u has no backend %s, the copy is skipped",
                     hCommandList.pDrvPrivate, (const void *)resource,
                     (unsigned)desc->ResourceType,
                     space->shape.is_buffer ? "buffer" : "image");
      return false;
   }
   *out_desc = desc;
   *out_space = space;
   *out_object = object;
   *out_base = base;
   return true;
}

/* 线性缓冲一侧：建出的缓冲、有后端缓冲。不合格时写原因回假。 */
static bool
tile_copy_linear_side(D3D12DDI_HCOMMANDLIST hCommandList,
                      const struct d3d12_resource *resource,
                      uint64_t *out_width, void **out_buffer,
                      uint64_t *out_base)
{
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;

   if (resource == NULL || !d3d12_resource_is_created(resource) ||
       (desc = d3d12_resource_desc(resource)) == NULL) {
      D3D12_LOG_ONCE("linear buffer not created",
                     "pfnCopyTiles: command list %p: hBuffer %p is not a "
                     "created resource, the copy is skipped",
                     hCommandList.pDrvPrivate, (const void *)resource);
      return false;
   }
   if (desc->ResourceType != D3D12DDI_RT_BUFFER) {
      D3D12_LOG_ONCE("linear buffer not a buffer",
                     "pfnCopyTiles: command list %p: hBuffer %p "
                     "ResourceType=%u is not a buffer, the copy is skipped",
                     hCommandList.pDrvPrivate, (const void *)resource,
                     (unsigned)desc->ResourceType);
      return false;
   }
   *out_buffer = d3d12_resource_backend_buffer(resource, out_base);
   if (*out_buffer == NULL) {
      D3D12_LOG_ONCE("linear buffer no backend buffer",
                     "pfnCopyTiles: command list %p: hBuffer %p has no backend "
                     "buffer, the copy is skipped",
                     hCommandList.pDrvPrivate, (const void *)resource);
      return false;
   }
   *out_width = desc->Width;
   return true;
}

VOID APIENTRY
d3d12_cmd_list_copy_tiles(D3D12DDI_HCOMMANDLIST hCommandList,
                          D3D12DDI_HRESOURCE hResource,
                          const D3D12DDI_TILED_RESOURCE_COORDINATE *pRegionStartCoord,
                          const D3D12DDI_TILE_REGION_SIZE *pRegionSize,
                          D3D12DDI_HRESOURCE hBuffer,
                          UINT64 BufferStartOffsetInBytes,
                          D3D12DDI_TILE_COPY_FLAGS Flags)
{
   const struct d3d12_resource *tiled =
      (const struct d3d12_resource *)hResource.pDrvPrivate;
   const struct d3d12_resource *linear =
      (const struct d3d12_resource *)hBuffer.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *tiled_desc = NULL;
   const struct d3d12_tile_space *space = NULL;
   struct d3d12_texture_rules_error err = { 0 };
   struct d3d12_cmd_tile_copy_plan plan;
   struct d3d12_tile_copy_item *items;
   struct d3d12_cmd_list *list;
   struct d3d12_device *dev;
   void *cmdbuf;
   void *tiled_object = NULL;
   void *linear_buffer = NULL;
   uint64_t tiled_base = 0u, linear_base = 0u, linear_width = 0u;
   bool begun;
   HRESULT hr;

   tile_copy_args_line(hCommandList, hResource, pRegionStartCoord, pRegionSize,
                       hBuffer, BufferStartOffsetInBytes, Flags);

   list = d3d12_cmd_list_dispatch_target(hCommandList, "pfnCopyTiles", &dev,
                                         &cmdbuf);
   if (list == NULL)
      return;
   if (!tile_copy_tiled_side(hCommandList, tiled, &tiled_desc, &space,
                             &tiled_object, &tiled_base) ||
       !tile_copy_linear_side(hCommandList, linear, &linear_width,
                              &linear_buffer, &linear_base))
      return;

   if (pRegionStartCoord == NULL || pRegionSize == NULL) {
      D3D12_LOG_ONCE("null region",
                     "pfnCopyTiles: command list %p: reserved resource %p: "
                     "pRegionStartCoord=%p pRegionSize=%p, a region pointer is "
                     "NULL, the copy is skipped",
                     hCommandList.pDrvPrivate, (const void *)tiled,
                     (const void *)pRegionStartCoord,
                     (const void *)pRegionSize);
      return;
   }
   /* 区域合法时 NumTiles 不超过资源的总块数（d3d12_tile_copy_plan 同样拒绝）；
    * 先在这里拒掉，区域数组按 NumTiles 分配不会过大。 */
   if (pRegionSize->NumTiles > space->total_tiles) {
      D3D12_LOG_ONCE("region too large",
                     "pfnCopyTiles: command list %p: reserved resource %p: "
                     "NumTiles=%u exceeds the resource tile count %u, the copy "
                     "is skipped",
                     hCommandList.pDrvPrivate, (const void *)tiled,
                     (unsigned)pRegionSize->NumTiles,
                     (unsigned)space->total_tiles);
      return;
   }

   items = NULL;
   if (pRegionSize->NumTiles != 0u) {
      items = malloc((size_t)pRegionSize->NumTiles * sizeof(*items));
      if (items == NULL) {
         D3D12_LOG_ONCE("item alloc",
                        "pfnCopyTiles: command list %p: cannot allocate the "
                        "plan of %u tile(s), the copy is not recorded",
                        hCommandList.pDrvPrivate,
                        (unsigned)pRegionSize->NumTiles);
         d3d12_cmd_list_backend_failed(hCommandList, E_OUTOFMEMORY);
         return;
      }
   }
   if (!d3d12_cmd_tile_copy_prepare(tiled_desc, space, pRegionStartCoord,
                                    pRegionSize, BufferStartOffsetInBytes,
                                    linear_width, Flags, items,
                                    pRegionSize->NumTiles, &plan, &err)) {
      char key[128];

      /* 每个字段的每种原因各写第一次。 */
      tile_copy_reject_key(key, sizeof(key),
                           err.field != NULL ? err.field : "",
                           err.reason != NULL ? err.reason : "");
      D3D12_LOG_ONCE(key,
                     "pfnCopyTiles: command list %p: reserved resource %p "
                     "(ResourceType=%u Format=%u SampleDesc.Count=%u), linear "
                     "buffer %p Width=%llu: coord=(%u,%u,%u,sub=%u) "
                     "size=(tiles=%u,box=%u,%ux%ux%u) "
                     "BufferStartOffsetInBytes=%llu Flags=0x%x: %s=%llu %s, "
                     "the copy is skipped",
                     hCommandList.pDrvPrivate, (const void *)tiled,
                     (unsigned)tiled_desc->ResourceType,
                     (unsigned)tiled_desc->Format,
                     (unsigned)tiled_desc->SampleDesc.Count,
                     (const void *)linear, (unsigned long long)linear_width,
                     (unsigned)pRegionStartCoord->X,
                     (unsigned)pRegionStartCoord->Y,
                     (unsigned)pRegionStartCoord->Z,
                     (unsigned)pRegionStartCoord->Subresource,
                     (unsigned)pRegionSize->NumTiles,
                     (unsigned)(pRegionSize->UseBox ? 1u : 0u),
                     (unsigned)pRegionSize->Width,
                     (unsigned)pRegionSize->Height,
                     (unsigned)pRegionSize->Depth,
                     (unsigned long long)BufferStartOffsetInBytes,
                     (unsigned)Flags, err.field != NULL ? err.field : "?",
                     err.value, err.reason != NULL ? err.reason : "rejected");
      free(items);
      return;
   }
   if (plan.count == 0u) {
      d3d12_log_verbose("pfnCopyTiles: command list %p: NumTiles=0, nothing "
                        "recorded",
                        hCommandList.pDrvPrivate);
      free(items);
      return;
   }
   /* 写入的一方不要求可写标志：缓冲到资源方向写保留资源，资源到缓冲方向写线性
    * 缓冲（它也可以是保留缓冲）。写入方是保留资源时记下，交出之后清它的零页。 */
   if (!d3d12_cmd_list_track_reserved_write(hCommandList, "pfnCopyTiles",
                                            plan.to_resource ? tiled
                                                             : linear)) {
      free(items);
      return;
   }

   /* 纹理一侧经 PanVK 的缓冲与图像拷贝（vk_meta 的拷贝着色器），缓冲偏移按纹素
    * 字节数的最低置位对齐（与 d3d12_cmd_tcopy.c 同一约定）。计划里的偏移都是
    * 65536 的整数倍，剩下线性缓冲在堆的 VkBuffer 里的起点要核。 */
   if (!plan.is_buffer) {
      const uint32_t align =
         space->shape.texel_bytes & (0u - space->shape.texel_bytes);

      if (align != 0u && linear_base % align != 0u) {
         D3D12_LOG_ONCE("linear buffer alignment",
                        "pfnCopyTiles: command list %p: linear buffer %p starts "
                        "at offset=%llu in the heap buffer, not a multiple of "
                        "the copy alignment=%u, the copy is skipped",
                        hCommandList.pDrvPrivate, (const void *)linear,
                        (unsigned long long)linear_base, (unsigned)align);
         free(items);
         return;
      }
   }

   if (!plan.no_hazard &&
       !tile_copy_barrier(hCommandList, dev, cmdbuf, "before")) {
      free(items);
      return;
   }
   begun = d3d12_cmd_predicate_begin(list, hCommandList, dev, cmdbuf, true);
   if (plan.is_buffer)
      hr = tile_copy_buffer(hCommandList, dev, cmdbuf, &plan, tiled_object,
                            tiled_base, linear_buffer, linear_base);
   else
      hr = tile_copy_texture(hCommandList, dev, cmdbuf, space, &plan,
                             tiled_object, linear_buffer, linear_base);
   d3d12_cmd_predicate_end(hCommandList, dev, cmdbuf, begun);
   free(items);
   if (FAILED(hr)) {
      d3d12_cmd_list_backend_failed(hCommandList, hr);
      return;
   }
   if (!tile_copy_barrier(hCommandList, dev, cmdbuf, "after"))
      return;

   d3d12_log_verbose("pfnCopyTiles: command list %p: copied %u tile(s) %s: "
                     "reserved resource %p, linear buffer %p offset=%llu, "
                     "no_hazard=%d",
                     hCommandList.pDrvPrivate, (unsigned)plan.count,
                     plan.to_resource ? "buffer to resource"
                                      : "resource to buffer",
                     (const void *)tiled, (const void *)linear,
                     (unsigned long long)BufferStartOffsetInBytes,
                     plan.no_hazard ? 1 : 0);
}
