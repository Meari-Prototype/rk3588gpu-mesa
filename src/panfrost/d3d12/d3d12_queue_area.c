/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 队列区的实现（模块文档 rk3588gpu-win/docs/d3d12/queues/ 与
 * rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * 本文件实现 queues 一区的设备核心表项：命令队列的
 * pfnCalcPrivateCommandQueueSize、pfnCreateCommandQueue 与
 * pfnDestroyCommandQueue，栅栏的 pfnCalcPrivateFenceSize、pfnCreateFence 与
 * pfnDestroyFence，以及命令队列表的 pfnExecuteCommandLists、
 * pfnUpdateTileMappings、pfnCopyTileMappings、pfnSignalFence 与 pfnWaitForFence。
 * 队列对象、建拆与提交在 d3d12_queue.c，栅栏对象与信号、等待在 d3d12_fence.c；
 * pfnUpdateTileMappings 与 pfnCopyTileMappings 记录入参行后交给块映射的实现
 * （d3d12_tile_map.c）。
 *
 * 时间戳不填 DDI 项（运行时经内核取频率与校准）；命令队列表的两个 void* 占位保持
 * 桩（空指针）。
 *
 * 运行时每次调用 pfnFillDDITable 只给一张表：填设备核心表时命令队列表的指针为空，
 * 填命令队列表时设备核心表的指针为空。两张表因此各判各的，任何一张都不以另一张
 * 非空为前提。
 *
 * 文档：D12-QUE
 */

#include "d3d12_ddi_areas.h"

#include <stdio.h>

#include "d3d12_fence.h"
#include "d3d12_log.h"
#include "d3d12_queue.h"
#include "d3d12_tile_map.h"

/* 指针或句柄字段文本：空指针写 "NULL"，非空写十六进制地址。 */
static const char *
d3d12_queue_ptr_text(const void *ptr, char *buf, size_t size)
{
   if (ptr == NULL)
      snprintf(buf, size, "NULL");
   else
      snprintf(buf, size, "%p", ptr);
   return buf;
}

/* 区域起点坐标文本；指针为空时写 "NULL"。 */
static const char *
d3d12_queue_coord_text(const D3D12DDI_TILED_RESOURCE_COORDINATE *coord,
                       char *buf, size_t size)
{
   if (coord == NULL)
      snprintf(buf, size, "NULL");
   else
      snprintf(buf, size, "(%u,%u,%u,sub=%u)", (unsigned)coord->X,
               (unsigned)coord->Y, (unsigned)coord->Z,
               (unsigned)coord->Subresource);
   return buf;
}

/* 区域尺寸文本；指针为空时写 "NULL"。 */
static const char *
d3d12_queue_region_size_text(const D3D12DDI_TILE_REGION_SIZE *region,
                             char *buf, size_t size)
{
   if (region == NULL)
      snprintf(buf, size, "NULL");
   else
      snprintf(buf, size, "(tiles=%u,box=%u,%ux%ux%u)",
               (unsigned)region->NumTiles, (unsigned)(region->UseBox ? 1u : 0u),
               (unsigned)region->Width, (unsigned)region->Height,
               (unsigned)region->Depth);
   return buf;
}

VOID APIENTRY
d3d12_queue_update_tile_mappings(
   D3D12DDI_HCOMMANDQUEUE hCommandQueue,
   D3D12DDI_HRESOURCE hResource,
   UINT NumTiledResourceRegions,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pResourceRegionStartCoords,
   const D3D12DDI_TILE_REGION_SIZE *pResourceRegionSizes,
   D3D12DDI_HHEAP hHeap,
   UINT NumRanges,
   const D3D12DDI_TILE_RANGE_FLAGS *pRangeFlags,
   const UINT *pHeapStartOffsets,
   const UINT *pRangeTileCounts,
   D3D12DDI_TILE_MAPPING_FLAGS Flags);

VOID APIENTRY
d3d12_queue_copy_tile_mappings(
   D3D12DDI_HCOMMANDQUEUE hCommandQueue,
   D3D12DDI_HRESOURCE hDstResource,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pDstRegionStartCoord,
   D3D12DDI_HRESOURCE hSrcResource,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pSrcRegionStartCoord,
   const D3D12DDI_TILE_REGION_SIZE *pRegionSize,
   D3D12DDI_TILE_MAPPING_FLAGS Flags);

/* pfnUpdateTileMappings 的入参行：首次写关键行，之后在详细开关打开时写详细行。
 * 先判再组织文本，避免无效格式化。四个数组是空指针还是运行时填好的值、Flags 是否
 * 原样带 NO_HAZARD、在哪个队列句柄上调用，都由这一行在开发板上核对。 */
static void
d3d12_queue_log_update_tile_mappings(
   D3D12DDI_HCOMMANDQUEUE hCommandQueue,
   D3D12DDI_HRESOURCE hResource,
   UINT NumTiledResourceRegions,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pResourceRegionStartCoords,
   const D3D12DDI_TILE_REGION_SIZE *pResourceRegionSizes,
   D3D12DDI_HHEAP hHeap,
   UINT NumRanges,
   const D3D12DDI_TILE_RANGE_FLAGS *pRangeFlags,
   const UINT *pHeapStartOffsets,
   const UINT *pRangeTileCounts,
   D3D12DDI_TILE_MAPPING_FLAGS Flags)
{
   static const char fmt[] =
      "pfnUpdateTileMappings: args: queue=%s resource=%s regions=%u "
      "coords=%s sizes=%s heap=%s ranges=%u flags_arr=%s offsets=%s counts=%s "
      "flags=0x%x";
   char queue_str[32], res_str[32], coords_str[32], sizes_str[32];
   char heap_str[32], flags_arr_str[32], offsets_str[32], counts_str[32];
   int key_line;
   UINT region_limit;
   UINT range_limit;
   UINT i;

   if (!d3d12_log_first_wanted("pfnUpdateTileMappings", "args", &key_line))
      return;

   d3d12_queue_ptr_text(hCommandQueue.pDrvPrivate, queue_str, sizeof(queue_str));
   d3d12_queue_ptr_text(hResource.pDrvPrivate, res_str, sizeof(res_str));
   d3d12_queue_ptr_text(pResourceRegionStartCoords, coords_str,
                        sizeof(coords_str));
   d3d12_queue_ptr_text(pResourceRegionSizes, sizes_str, sizeof(sizes_str));
   d3d12_queue_ptr_text(hHeap.pDrvPrivate, heap_str, sizeof(heap_str));
   d3d12_queue_ptr_text(pRangeFlags, flags_arr_str, sizeof(flags_arr_str));
   d3d12_queue_ptr_text(pHeapStartOffsets, offsets_str, sizeof(offsets_str));
   d3d12_queue_ptr_text(pRangeTileCounts, counts_str, sizeof(counts_str));

   if (key_line) {
      d3d12_log(fmt, queue_str, res_str, (unsigned)NumTiledResourceRegions,
                coords_str, sizes_str, heap_str, (unsigned)NumRanges,
                flags_arr_str, offsets_str, counts_str, (unsigned)Flags);
   } else {
      d3d12_log_verbose(fmt, queue_str, res_str,
                        (unsigned)NumTiledResourceRegions, coords_str,
                        sizes_str, heap_str, (unsigned)NumRanges, flags_arr_str,
                        offsets_str, counts_str, (unsigned)Flags);
   }

   /* 逐项写前 8 个区域与前 8 个范围，避免单行过长触发日志截断。 */
   region_limit = NumTiledResourceRegions < 8u ? NumTiledResourceRegions : 8u;
   for (i = 0; i < region_limit; i++) {
      char coord_buf[64];
      char size_buf[64];

      d3d12_queue_coord_text(
         pResourceRegionStartCoords != NULL ? &pResourceRegionStartCoords[i]
                                            : NULL,
         coord_buf, sizeof(coord_buf));
      d3d12_queue_region_size_text(
         pResourceRegionSizes != NULL ? &pResourceRegionSizes[i] : NULL,
         size_buf, sizeof(size_buf));
      if (key_line) {
         d3d12_log("pfnUpdateTileMappings: args: region[%u]: coord=%s size=%s",
                   (unsigned)i, coord_buf, size_buf);
      } else {
         d3d12_log_verbose(
            "pfnUpdateTileMappings: args: region[%u]: coord=%s size=%s",
            (unsigned)i, coord_buf, size_buf);
      }
   }

   range_limit = NumRanges < 8u ? NumRanges : 8u;
   for (i = 0; i < range_limit; i++) {
      char flag_buf[24];
      char offset_buf[24];
      char count_buf[24];

      if (pRangeFlags != NULL)
         snprintf(flag_buf, sizeof(flag_buf), "0x%x", (unsigned)pRangeFlags[i]);
      else
         snprintf(flag_buf, sizeof(flag_buf), "NULL");
      if (pHeapStartOffsets != NULL) {
         snprintf(offset_buf, sizeof(offset_buf), "%u",
                  (unsigned)pHeapStartOffsets[i]);
      } else {
         snprintf(offset_buf, sizeof(offset_buf), "NULL");
      }
      if (pRangeTileCounts != NULL) {
         snprintf(count_buf, sizeof(count_buf), "%u",
                  (unsigned)pRangeTileCounts[i]);
      } else {
         snprintf(count_buf, sizeof(count_buf), "NULL");
      }

      if (key_line) {
         d3d12_log("pfnUpdateTileMappings: args: range[%u]: flag=%s "
                   "offset=%s count=%s",
                   (unsigned)i, flag_buf, offset_buf, count_buf);
      } else {
         d3d12_log_verbose(
            "pfnUpdateTileMappings: args: range[%u]: flag=%s offset=%s "
            "count=%s",
            (unsigned)i, flag_buf, offset_buf, count_buf);
      }
   }
}

/* pfnUpdateTileMappings 入口（命令队列表下标 3）：写入参行，再交给块映射的实现
 * （d3d12_tile_map.c）。 */
VOID APIENTRY
d3d12_queue_update_tile_mappings(
   D3D12DDI_HCOMMANDQUEUE hCommandQueue,
   D3D12DDI_HRESOURCE hResource,
   UINT NumTiledResourceRegions,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pResourceRegionStartCoords,
   const D3D12DDI_TILE_REGION_SIZE *pResourceRegionSizes,
   D3D12DDI_HHEAP hHeap,
   UINT NumRanges,
   const D3D12DDI_TILE_RANGE_FLAGS *pRangeFlags,
   const UINT *pHeapStartOffsets,
   const UINT *pRangeTileCounts,
   D3D12DDI_TILE_MAPPING_FLAGS Flags)
{
   d3d12_queue_log_update_tile_mappings(
      hCommandQueue, hResource, NumTiledResourceRegions,
      pResourceRegionStartCoords, pResourceRegionSizes, hHeap, NumRanges,
      pRangeFlags, pHeapStartOffsets, pRangeTileCounts, Flags);
   d3d12_tile_map_update(hCommandQueue, hResource, NumTiledResourceRegions,
                         pResourceRegionStartCoords, pResourceRegionSizes,
                         hHeap, NumRanges, pRangeFlags, pHeapStartOffsets,
                         pRangeTileCounts, Flags);
}

/* pfnCopyTileMappings 的入参行：首次写关键行，之后在详细开关打开时写详细行。三个
 * 指针是空指针还是运行时填好的值、Flags 是否原样带 NO_HAZARD、在哪个队列句柄上
 * 调用，都由这一行在开发板上核对。 */
static void
d3d12_queue_log_copy_tile_mappings(
   D3D12DDI_HCOMMANDQUEUE hCommandQueue,
   D3D12DDI_HRESOURCE hDstResource,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pDstRegionStartCoord,
   D3D12DDI_HRESOURCE hSrcResource,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pSrcRegionStartCoord,
   const D3D12DDI_TILE_REGION_SIZE *pRegionSize,
   D3D12DDI_TILE_MAPPING_FLAGS Flags)
{
   static const char fmt[] =
      "pfnCopyTileMappings: args: queue=%s dst=%s dst_coord=%s src=%s "
      "src_coord=%s size=%s flags=0x%x";
   char queue_str[32], dst_str[32], src_str[32];
   char dst_coord_str[64], src_coord_str[64], size_str[64];
   int key_line;

   if (!d3d12_log_first_wanted("pfnCopyTileMappings", "args", &key_line))
      return;

   d3d12_queue_ptr_text(hCommandQueue.pDrvPrivate, queue_str, sizeof(queue_str));
   d3d12_queue_ptr_text(hDstResource.pDrvPrivate, dst_str, sizeof(dst_str));
   d3d12_queue_coord_text(pDstRegionStartCoord, dst_coord_str,
                          sizeof(dst_coord_str));
   d3d12_queue_ptr_text(hSrcResource.pDrvPrivate, src_str, sizeof(src_str));
   d3d12_queue_coord_text(pSrcRegionStartCoord, src_coord_str,
                          sizeof(src_coord_str));
   d3d12_queue_region_size_text(pRegionSize, size_str, sizeof(size_str));

   if (key_line) {
      d3d12_log(fmt, queue_str, dst_str, dst_coord_str, src_str, src_coord_str,
                size_str, (unsigned)Flags);
   } else {
      d3d12_log_verbose(fmt, queue_str, dst_str, dst_coord_str, src_str,
                        src_coord_str, size_str, (unsigned)Flags);
   }
}

/* pfnCopyTileMappings 入口（命令队列表下标 4）：写入参行，再交给块映射的实现
 * （d3d12_tile_map.c）。 */
VOID APIENTRY
d3d12_queue_copy_tile_mappings(
   D3D12DDI_HCOMMANDQUEUE hCommandQueue,
   D3D12DDI_HRESOURCE hDstResource,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pDstRegionStartCoord,
   D3D12DDI_HRESOURCE hSrcResource,
   const D3D12DDI_TILED_RESOURCE_COORDINATE *pSrcRegionStartCoord,
   const D3D12DDI_TILE_REGION_SIZE *pRegionSize,
   D3D12DDI_TILE_MAPPING_FLAGS Flags)
{
   d3d12_queue_log_copy_tile_mappings(hCommandQueue, hDstResource,
                                      pDstRegionStartCoord, hSrcResource,
                                      pSrcRegionStartCoord, pRegionSize, Flags);
   d3d12_tile_map_copy(hCommandQueue, hDstResource, pDstRegionStartCoord,
                       hSrcResource, pSrcRegionStartCoord, pRegionSize, Flags);
}

void
d3d12_ddi_area_queues(const struct d3d12_ddi_tables *tables)
{
   if (tables->device_core != NULL) {
      tables->device_core->pfnCalcPrivateCommandQueueSize =
         d3d12_queue_calc_private_size;
      tables->device_core->pfnCreateCommandQueue = d3d12_queue_create;
      tables->device_core->pfnDestroyCommandQueue = d3d12_queue_destroy;
      tables->device_core->pfnCalcPrivateFenceSize =
         d3d12_fence_calc_private_size;
      tables->device_core->pfnCreateFence = d3d12_fence_create;
      tables->device_core->pfnDestroyFence = d3d12_fence_destroy;
   }
   if (tables->command_queue != NULL) {
      tables->command_queue->pfnExecuteCommandLists =
         d3d12_queue_execute_command_lists;
      tables->command_queue->pfnUpdateTileMappings =
         d3d12_queue_update_tile_mappings;
      tables->command_queue->pfnCopyTileMappings =
         d3d12_queue_copy_tile_mappings;
      tables->command_queue->pfnSignalFence = d3d12_fence_signal;
      tables->command_queue->pfnWaitForFence = d3d12_fence_wait;
   }
}
