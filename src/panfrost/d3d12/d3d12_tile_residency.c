/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 保留资源驻留表的实现（模块文档 rk3588gpu-win/docs/d3d12/tiled/tier2/；表的格式与分工
 * 见 d3d12_tile_residency.h）。
 *
 * 表的 GPU 内存是一块驱动内嵌堆（与零页同一种：L0、写合并、只放缓冲），CPU 只在
 * 建立时写一次表头；之后的写入都经命令缓冲里的 cmd_update_buffer 交给 GPU。
 * vkCmdUpdateBuffer 的约束是偏移与长度按 4 字节对齐、一次至多 65536 字节，所以
 * 两份 CPU 副本都按 4 字节向上取整分配（多出的字节恒为 0，对应不存在的块），
 * 变化的那一段向两端扩到 4 字节对齐、超过 65536 字节时分几次录。
 *
 * 文档：D12-TILE-TIER2
 */

#include "d3d12_tile_residency.h"

#include <stdlib.h>
#include <string.h>

#include "d3d12_cmd_backend.h"
#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"
#include "d3d12_reserved.h"
#include "d3d12_tile_rules.h"

/* cmd_update_buffer 一次调用的上限（vkCmdUpdateBuffer 的 dataSize 上限）。 */
#define D3D12_TILE_RESIDENCY_UPDATE_MAX 65536u

struct d3d12_tile_residency {
   struct d3d12_device *dev;
   const void *owner;      /* 资源对象，日志用 */
   void *heap_storage;     /* 内嵌堆的对象存储（16 字节对齐） */
   struct d3d12_heap *heap;
   uint64_t address;
   uint32_t data_bytes;    /* 块字节数（不含表头） */
   uint32_t padded_bytes;  /* 按 4 字节取整 */
   uint8_t *shadow;        /* 已交出（或已在表里）的块字节 */
   uint8_t *desired;       /* 最近一次 prepare 算出的块字节 */
   uint32_t dirty_lo;      /* prepare 找出的不同段 [lo, hi)，已按 4 字节对齐 */
   uint32_t dirty_hi;
};

_Static_assert(D3D12_TILE_RESIDENCY_MAX_MIPS == D3D12_TILE_MAX_MIPS,
               "the residency header holds every mip of the tile space");
_Static_assert(D3D12_TILE_RESIDENCY_BUFFER_TILE_BYTES == D3D12_TILE_SIZE_BYTES,
               "the buffer view auxiliary value counts standard 64 KiB tiles");

/* ---- 纯函数 ---------------------------------------------------------------- */

static uint32_t
residency_slice_bytes(const struct d3d12_tile_space *space)
{
   return space->standard_tiles_per_slice + (space->num_packed_mips != 0u ? 1u : 0u);
}

bool
d3d12_tile_residency_header_fill(const struct d3d12_tile_space *space,
                                 struct d3d12_tile_residency_header *out)
{
   uint32_t m;

   if (space == NULL || out == NULL ||
       space->num_standard_mips > D3D12_TILE_RESIDENCY_MAX_MIPS)
      return false;
   memset(out, 0, sizeof(*out));
   out->version = D3D12_TILE_RESIDENCY_VERSION;
   out->header_bytes = D3D12_TILE_RESIDENCY_HEADER_BYTES;
   out->tile_width = space->shape.width;
   out->tile_height = space->shape.height;
   out->standard_mips = space->num_standard_mips;
   out->packed_mips = space->num_packed_mips;
   out->array_size = space->array_size;
   out->slice_bytes = residency_slice_bytes(space);
   for (m = 0; m < space->num_standard_mips; m++) {
      out->mips[m].start_tile_in_slice = space->mips[m].start_tile_in_slice;
      out->mips[m].width_in_tiles = space->mips[m].width_in_tiles;
      out->mips[m].height_in_tiles = space->mips[m].height_in_tiles;
   }
   return true;
}

uint32_t
d3d12_tile_residency_data_bytes(const struct d3d12_tile_space *space)
{
   if (space == NULL)
      return 0u;
   return space->array_size * residency_slice_bytes(space);
}

uint32_t
d3d12_tile_residency_byte_of_tile(const struct d3d12_tile_space *space,
                                  uint32_t tile)
{
   uint32_t slice, in_slice;

   if (space == NULL || space->tiles_per_slice == 0u ||
       tile >= space->total_tiles)
      return UINT32_MAX;
   slice = tile / space->tiles_per_slice;
   in_slice = tile % space->tiles_per_slice;
   /* 块号空间里每切片先是标准块、后是打包块；表里标准块逐块一字节，打包段只占
    * 一个字节，紧跟在标准块之后。 */
   if (in_slice >= space->standard_tiles_per_slice)
      in_slice = space->standard_tiles_per_slice;
   return slice * residency_slice_bytes(space) + in_slice;
}

void
d3d12_tile_residency_compute(const struct d3d12_tile_space *space,
                             const struct d3d12_reserved_mapping *map,
                             uint8_t *out)
{
   uint32_t slice, t;

   if (space == NULL || map == NULL || out == NULL)
      return;
   for (slice = 0; slice < space->array_size; slice++) {
      uint32_t first = slice * space->tiles_per_slice;
      uint8_t *row = out + slice * residency_slice_bytes(space);

      for (t = 0; t < space->standard_tiles_per_slice; t++)
         row[t] = map[first + t].heap != NULL ? 1u : 0u;
      if (space->num_packed_mips != 0u) {
         uint8_t all = space->packed_tiles_per_slice != 0u ? 1u : 0u;

         for (t = 0; t < space->packed_tiles_per_slice; t++) {
            if (map[first + space->standard_tiles_per_slice + t].heap == NULL)
               all = 0u;
         }
         row[space->standard_tiles_per_slice] = all;
      }
   }
}

/* ---- 表对象 ---------------------------------------------------------------- */

static D3D12DDI_HHEAP
residency_hheap(const struct d3d12_tile_residency *res)
{
   D3D12DDI_HHEAP hHeap;

   memset(&hHeap, 0, sizeof(hHeap));
   hHeap.pDrvPrivate = res->heap_storage;
   return hHeap;
}

static D3D12DDI_HDEVICE
residency_hdevice(struct d3d12_device *dev)
{
   D3D12DDI_HDEVICE hDevice;

   memset(&hDevice, 0, sizeof(hDevice));
   hDevice.pDrvPrivate = dev;
   return hDevice;
}

HRESULT
d3d12_tile_residency_create(struct d3d12_device *dev,
                            const struct d3d12_tile_space *space,
                            const char *entry, const void *owner,
                            struct d3d12_tile_residency **out)
{
   struct d3d12_tile_residency_header header;
   struct d3d12_tile_residency *res;
   SIZE_T heap_bytes = d3d12_heap_private_size();
   void *map = NULL;
   uint32_t data_bytes, padded;
   HRESULT hr;

   *out = NULL;
   if (entry == NULL)
      entry = "residency table";
   if (dev == NULL || !d3d12_tile_residency_header_fill(space, &header)) {
      /* 三种原因各用一个去重键：先出现的一种不挡住后出现的另一种。 */
      const char *key = dev == NULL     ? "residency table space: device is NULL"
                        : space == NULL ? "residency table space: tile space is NULL"
                                        : "residency table space: too many standard "
                                          "mips for the header";

      d3d12_log_once(entry, key,
                     "%s: reserved resource %p: the residency table is not "
                     "created: device is %s, tile space is %s, standard mips %u "
                     "(the header holds %u), return E_INVALIDARG (0x80070057)",
                     entry, owner, dev == NULL ? "NULL" : "valid",
                     space == NULL ? "NULL" : "valid",
                     space == NULL ? 0u : space->num_standard_mips,
                     D3D12_TILE_RESIDENCY_MAX_MIPS);
      return E_INVALIDARG;
   }
   data_bytes = d3d12_tile_residency_data_bytes(space);
   padded = (data_bytes + 3u) & ~3u;

   res = calloc(1, sizeof(*res) + 15u + heap_bytes + 2u * (size_t)padded);
   if (res == NULL) {
      d3d12_log_error("%s: reserved resource %p: no host memory for the "
                      "residency table of %u tile byte(s)", entry, owner,
                      data_bytes);
      return E_OUTOFMEMORY;
   }
   res->dev = dev;
   res->owner = owner;
   res->heap_storage =
      (void *)(((uintptr_t)(res + 1) + 15u) & ~(uintptr_t)15u);
   res->shadow = (uint8_t *)res->heap_storage + heap_bytes;
   res->desired = res->shadow + padded;
   res->data_bytes = data_bytes;
   res->padded_bytes = padded;

   /* 内嵌堆建成时已映射并整块清成 0；块字节因此已是全 NULL，只写表头。驻留归
    * kmod（第一次映射时驻留），与零页相同。 */
   hr = d3d12_heap_create_embedded(residency_hdevice(dev), residency_hheap(res),
                                   (UINT64)D3D12_TILE_RESIDENCY_HEADER_BYTES +
                                      padded,
                                   entry, "reserved resource residency table",
                                   owner, false, &map);
   if (FAILED(hr)) {
      d3d12_log_error("%s: reserved resource %p: the residency table (%u header "
                      "byte(s) and %u tile byte(s)) was not created (HRESULT "
                      "0x%08lx)", entry, owner, D3D12_TILE_RESIDENCY_HEADER_BYTES,
                      data_bytes, (unsigned long)hr);
      free(res);
      return hr;
   }
   res->heap = (struct d3d12_heap *)res->heap_storage;
   res->address = d3d12_heap_address(res->heap);
   /* 纹理视图的辅助取值把起始 mip 与切片放在表地址的低 16 位里
    * （d3d12_tile_residency_texture_aux），地址不按 64 KiB 对齐时放不下。 */
   if ((res->address & ~D3D12_TILE_RESIDENCY_AUX_ADDRESS_MASK) != 0u) {
      d3d12_log_once(entry, "residency table alignment",
                     "%s: reserved resource %p: the residency table GPU address "
                     "0x%016llx is not aligned to %u bytes, the texture view "
                     "auxiliary value cannot carry the first mip and slice, "
                     "return E_FAIL (0x80004005)", entry, owner,
                     (unsigned long long)res->address,
                     D3D12_TILE_RESIDENCY_TABLE_ALIGN);
      d3d12_heap_destroy_embedded(residency_hdevice(dev), residency_hheap(res));
      free(res);
      return E_FAIL;
   }
   /* 缓冲视图的辅助取值把表地址右移 16 位后放在第 40～63 位（24 位），表地址因此须
    * 小于 2^40（d3d12_tile_residency_buffer_aux）。Mali 的 GPU 虚拟地址窗口在 2^40
    * 以内，正常不会触发。 */
   if (res->address >= D3D12_TILE_RESIDENCY_ADDRESS_LIMIT) {
      d3d12_log_once(entry, "residency table address limit",
                     "%s: reserved resource %p: the residency table GPU address "
                     "0x%016llx is not below 0x%016llx, the buffer view "
                     "auxiliary value cannot carry it in 24 bits, return E_FAIL "
                     "(0x80004005)", entry, owner,
                     (unsigned long long)res->address,
                     (unsigned long long)D3D12_TILE_RESIDENCY_ADDRESS_LIMIT);
      d3d12_heap_destroy_embedded(residency_hdevice(dev), residency_hheap(res));
      free(res);
      return E_FAIL;
   }
   memcpy(map, &header, sizeof(header));
   *out = res;
   return S_OK;
}

void
d3d12_tile_residency_destroy(struct d3d12_tile_residency *res)
{
   if (res == NULL)
      return;
   if (res->heap != NULL)
      d3d12_heap_destroy_embedded(residency_hdevice(res->dev),
                                  residency_hheap(res));
   free(res);
}

uint64_t
d3d12_tile_residency_address(const struct d3d12_tile_residency *res)
{
   return res != NULL ? res->address : 0u;
}

bool
d3d12_tile_residency_prepare(struct d3d12_tile_residency *res,
                             const struct d3d12_tile_space *space,
                             const struct d3d12_reserved_mapping *map)
{
   uint32_t lo, hi;

   if (res == NULL || space == NULL || map == NULL)
      return false;
   d3d12_tile_residency_compute(space, map, res->desired);
   for (lo = 0; lo < res->data_bytes && res->desired[lo] == res->shadow[lo]; lo++)
      ;
   if (lo == res->data_bytes) {
      res->dirty_lo = res->dirty_hi = 0u;
      return false;
   }
   for (hi = res->data_bytes; hi > lo && res->desired[hi - 1u] == res->shadow[hi - 1u];
        hi--)
      ;
   res->dirty_lo = lo & ~3u;
   res->dirty_hi = (hi + 3u) & ~3u;
   return true;
}

HRESULT
d3d12_tile_residency_record(struct d3d12_tile_residency *res, void *cmdbuf,
                            const char *entry)
{
   struct d3d12_device *dev;
   void *buffer;
   uint32_t at;

   if (res == NULL || cmdbuf == NULL)
      return E_INVALIDARG;
   if (res->dirty_hi <= res->dirty_lo)
      return S_OK;
   dev = res->dev;
   buffer = d3d12_heap_whole_buffer(dev, res->heap);
   if (buffer == NULL || dev->backend == NULL ||
       dev->backend->cmd->cmd_update_buffer == NULL) {
      const bool no_entry =
         dev->backend == NULL || dev->backend->cmd->cmd_update_buffer == NULL;
      /* 缓冲为空、后端缺入口与两者都有各用一个去重键。 */
      const char *key =
         buffer == NULL && no_entry
            ? "residency table record backend: no table buffer and no "
              "cmd_update_buffer"
         : buffer == NULL ? "residency table record backend: no table buffer"
                          : "residency table record backend: no cmd_update_buffer";

      d3d12_log_once(entry, key,
                     "%s: reserved resource %p: the residency table update is "
                     "not recorded: table buffer is %s, cmd_update_buffer is %s, "
                     "return E_FAIL (0x80004005)", entry, res->owner,
                     buffer == NULL ? "NULL" : "valid",
                     no_entry ? "NULL" : "valid");
      return E_FAIL;
   }
   for (at = res->dirty_lo; at < res->dirty_hi;) {
      uint32_t size = res->dirty_hi - at;
      HRESULT hr;

      if (size > D3D12_TILE_RESIDENCY_UPDATE_MAX)
         size = D3D12_TILE_RESIDENCY_UPDATE_MAX;
      hr = dev->backend->cmd->cmd_update_buffer(
         dev, cmdbuf, buffer, (uint64_t)D3D12_TILE_RESIDENCY_HEADER_BYTES + at,
         size, res->desired + at);
      if (FAILED(hr)) {
         d3d12_log_once(entry, "residency table record failed",
                        "%s: reserved resource %p: recording the residency "
                        "table update at table offset %u, %u byte(s) failed "
                        "(HRESULT 0x%08lx)", entry, res->owner,
                        D3D12_TILE_RESIDENCY_HEADER_BYTES + at, size,
                        (unsigned long)hr);
         return hr;
      }
      at += size;
   }
   return S_OK;
}

void
d3d12_tile_residency_commit(struct d3d12_tile_residency *res)
{
   if (res == NULL || res->dirty_hi <= res->dirty_lo)
      return;
   memcpy(res->shadow + res->dirty_lo, res->desired + res->dirty_lo,
          res->dirty_hi - res->dirty_lo);
   res->dirty_lo = res->dirty_hi = 0u;
}

bool
d3d12_tile_residency_has_null(const struct d3d12_tile_residency *res)
{
   uint32_t i;

   if (res == NULL)
      return false;
   for (i = 0; i < res->data_bytes; i++) {
      if (res->shadow[i] == 0u)
         return true;
   }
   return false;
}

const uint8_t *
d3d12_tile_residency_bytes(const struct d3d12_tile_residency *res,
                           uint32_t *out_bytes)
{
   if (out_bytes != NULL)
      *out_bytes = res != NULL ? res->data_bytes : 0u;
   return res != NULL ? res->shadow : NULL;
}
