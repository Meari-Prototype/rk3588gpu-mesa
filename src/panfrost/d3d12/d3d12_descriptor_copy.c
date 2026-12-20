/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 描述符拷贝（模块文档 rk3588gpu-win/docs/d3d12/binding/descriptor-copy/）。
 *
 * 区间按描述符的先后配对，不按区间下标一一对应。每一轮取目的当前区间的剩余
 * 个数与源当前区间的剩余个数中较小的一段，作为一对。这一对的起点句柄找不到
 * 所属堆、类型与 DescriptorHeapsType 不符，或这一段越过所属堆的末尾时，写入
 * 原因并跳过这一对，两边都前进这一段的个数，再继续下一对。
 *
 * 区间大小指针为空时，每个区间是 1 个。目的与源的合计个数不等时，仅复制较小
 * 的合计，同一原因写一次。详细开关打开时，每次调用写一行，带复制个数与两侧
 * 0～55 字节的 CRC32。CRC 按 CPU 侧记录计算，不读 GPU 内存。
 *
 * 复制本身不加锁。日志模块自己的锁不在这条路径上持有超过一次写出。
 *
 * 每条描述符另有 16 字节的视图参数，放在记录区之后。复制一条描述符时一并把
 * 源参数写到目的；读不到源参数时把目的写成空视图。
 *
 * 文档：D12-BIND-DCOPY
 */

#include "d3d12_descriptor_copy.h"

#include "d3d12_descriptor_heap.h"
#include "d3d12_descriptor_heap_rules.h"
#include "d3d12_log.h"

#include "util/crc32.h"

#include <stdlib.h>
#include <string.h>

_Static_assert(D3D12_DESCRIPTOR_WRITE_BYTES == 56,
               "copied payload is 56 bytes");

enum d3d12_copy_kind {
   D3D12_COPY_OK = 0,
   D3D12_COPY_NOT_HEAP,
   D3D12_COPY_TYPE
};

/* 详细开关打开时才累积。分配失败时 failed 为 1，调用方把 CRC 写成 0。 */
struct d3d12_copy_crc {
   uint8_t *data;
   size_t used;
   size_t cap;
   int failed;
};

static void
crc_add(struct d3d12_copy_crc *crc, const void *bytes, size_t n)
{
   size_t need;
   size_t cap;
   uint8_t *grown;

   if (crc == NULL || crc->failed || n == 0)
      return;
   if (crc->used > SIZE_MAX - n) {
      crc->failed = 1;
      return;
   }
   need = crc->used + n;
   if (need > crc->cap) {
      cap = crc->cap == 0 ? 256u : crc->cap;
      while (cap < need) {
         if (cap > SIZE_MAX / 2u) {
            crc->failed = 1;
            return;
         }
         cap *= 2u;
      }
      grown = (uint8_t *)realloc(crc->data, cap);
      if (grown == NULL) {
         crc->failed = 1;
         return;
      }
      crc->data = grown;
      crc->cap = cap;
   }
   memcpy(crc->data + crc->used, bytes, n);
   crc->used = need;
}

static void
crc_clear(struct d3d12_copy_crc *crc)
{
   if (crc == NULL)
      return;
   free(crc->data);
   crc->data = NULL;
   crc->used = 0;
   crc->cap = 0;
   crc->failed = 0;
}

static uint32_t
crc_value(const struct d3d12_copy_crc *crc)
{
   if (crc == NULL || crc->used == 0)
      return util_hash_crc32(NULL, 0);
   return util_hash_crc32(crc->data, crc->used);
}

static UINT
range_len(const UINT *sizes, UINT index)
{
   if (sizes == NULL)
      return 1;
   return sizes[index];
}

static int
sum_ranges(UINT count, const UINT *sizes, uint64_t *out)
{
   uint64_t sum = 0;
   UINT i;

   for (i = 0; i < count; i++) {
      uint64_t n = sizes == NULL ? 1ull : (uint64_t)sizes[i];

      if (sum > UINT64_MAX - n)
         return 0;
      sum += n;
   }
   *out = sum;
   return 1;
}

static UINT
smaller_u(UINT a, UINT b)
{
   return a < b ? a : b;
}

static uint64_t
smaller_u64(uint64_t a, uint64_t b)
{
   return a < b ? a : b;
}

/* offset 个描述符之后的句柄。加法放不进 SIZE_T 时返回 0，调用方跳过这一对。 */
static int
advance_handle(D3D12DDI_CPU_DESCRIPTOR_HANDLE start, UINT offset,
               D3D12DDI_CPU_DESCRIPTOR_HANDLE *out)
{
   uint64_t base;
   uint64_t add;

   if (out == NULL)
      return 0;
   if (offset == 0) {
      *out = start;
      return 1;
   }
   base = (uint64_t)start.ptr;
   add = (uint64_t)offset * (uint64_t)D3D12_DESCRIPTOR_INCREMENT_BYTES;
   if (add / (uint64_t)D3D12_DESCRIPTOR_INCREMENT_BYTES != (uint64_t)offset)
      return 0;
   if (base > UINT64_MAX - add || base + add > (uint64_t)SIZE_MAX)
      return 0;
   out->ptr = (SIZE_T)(base + add);
   return 1;
}

static struct d3d12_descriptor_heap *
resolve_handle(D3D12DDI_CPU_DESCRIPTOR_HANDLE handle,
               D3D12DDI_DESCRIPTOR_HEAP_TYPE expect, uint32_t *index,
               int *kind)
{
   struct d3d12_descriptor_heap *heap;
   unsigned t;

   heap = d3d12_descriptor_heap_from_cpu_handle(handle, expect, index);
   if (heap != NULL) {
      *kind = D3D12_COPY_OK;
      return heap;
   }
   for (t = 0; t < (unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_NUM_TYPES; t++) {
      if (t == (unsigned)expect)
         continue;
      heap = d3d12_descriptor_heap_from_cpu_handle(
         handle, (D3D12DDI_DESCRIPTOR_HEAP_TYPE)t, index);
      if (heap != NULL) {
         *kind = D3D12_COPY_TYPE;
         return heap;
      }
   }
   *kind = D3D12_COPY_NOT_HEAP;
   return NULL;
}

static void
emit_copied(const char *entry, uint64_t copied, unsigned type,
            UINT dest_ranges, UINT src_ranges, const struct d3d12_copy_crc *src,
            const struct d3d12_copy_crc *dest)
{
   uint32_t src_crc;
   uint32_t dest_crc;
   int failed;

   if (!d3d12_log_verbose_enabled())
      return;
   failed = (src != NULL && src->failed) || (dest != NULL && dest->failed);
   if (failed) {
      d3d12_log_once(entry, "crc",
                     "%s: crc buffer allocation failed, copied %llu, "
                     "source crc 0x00000000, dest crc 0x00000000",
                     entry, (unsigned long long)copied);
      src_crc = 0;
      dest_crc = 0;
   } else {
      src_crc = crc_value(src);
      dest_crc = crc_value(dest);
   }
   d3d12_log_verbose("%s: copied %llu descriptors, type %s, ranges %u/%u, "
                     "source crc 0x%08x, dest crc 0x%08x",
                     entry, (unsigned long long)copied,
                     d3d12_descriptor_heap_type_name(type), dest_ranges,
                     src_ranges, src_crc, dest_crc);
}

static void
log_not_heap(const char *entry, const char *key, const char *side,
             UINT range, D3D12DDI_CPU_DESCRIPTOR_HANDLE handle,
             D3D12DDI_DESCRIPTOR_HEAP_TYPE type, UINT size)
{
   d3d12_log_once(entry, key,
                  "%s: descriptor handle 0x%llx does not belong to a heap, "
                  "%s range %u, DescriptorHeapsType=%s, size %u, "
                  "the rest of this range pair is skipped",
                  entry, (unsigned long long)handle.ptr, side, range,
                  d3d12_descriptor_heap_type_name((unsigned)type), size);
}

static void
log_type(const char *entry, const char *key, const char *side, UINT range,
         struct d3d12_descriptor_heap *heap,
         D3D12DDI_CPU_DESCRIPTOR_HANDLE handle,
         D3D12DDI_DESCRIPTOR_HEAP_TYPE expect)
{
   d3d12_log_once(entry, key,
                  "%s: descriptor heap %p type %s does not match "
                  "DescriptorHeapsType %s, %s range %u handle 0x%llx, "
                  "the rest of this range pair is skipped",
                  entry, (void *)heap,
                  d3d12_descriptor_heap_type_name(
                     (unsigned)d3d12_descriptor_heap_type(heap)),
                  d3d12_descriptor_heap_type_name((unsigned)expect), side,
                  range, (unsigned long long)handle.ptr);
}

static void
log_past_end(const char *entry, const char *key, const char *side, UINT range,
             struct d3d12_descriptor_heap *heap, uint32_t index, UINT size)
{
   d3d12_log_once(entry, key,
                  "%s: descriptor heap %p index %u size %u extends past "
                  "count %u, %s range %u, the rest of this range pair is "
                  "skipped",
                  entry, (void *)heap, index, size,
                  d3d12_descriptor_heap_count(heap), side, range);
}

static int
copy_one(struct d3d12_descriptor_heap *dest, uint32_t dest_index,
         D3D12DDI_CPU_DESCRIPTOR_HANDLE dest_handle,
         struct d3d12_descriptor_heap *src_heap, uint32_t src_index,
         D3D12DDI_CPU_DESCRIPTOR_HANDLE src_handle, int verbose,
         struct d3d12_copy_crc *src_crc, struct d3d12_copy_crc *dest_crc)
{
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];
   const uint8_t *src_bytes;
   const uint8_t *wrote;
   struct d3d12_descriptor_view view;

   src_bytes = (const uint8_t *)(uintptr_t)src_handle.ptr;
   memcpy(payload, src_bytes, sizeof(payload));
   if (!d3d12_descriptor_write(dest, dest_index, payload))
      return 0;
   /* 视图参数与记录分开存放，随描述符一并复制。读不到源参数时把目的写成空
    * 视图，避免留在一条与描述符不符的参数上。 */
   if (d3d12_descriptor_view_read(src_heap, src_index, &view))
      (void)d3d12_descriptor_view_write(dest, dest_index, &view);
   else
      (void)d3d12_descriptor_view_write(dest, dest_index, NULL);
   if (!verbose)
      return 1;
   wrote = (const uint8_t *)(uintptr_t)dest_handle.ptr;
   crc_add(src_crc, payload, sizeof(payload));
   crc_add(dest_crc, wrote, D3D12_DESCRIPTOR_WRITE_BYTES);
   return 1;
}

/* 复制当前这一对里放得进两边堆的描述符。校验失败时一个都不写，返回 0。
 * 调用方仍按整段个数前进，因此这一对的其余部分不会改配到后面的区间。 */
static uint32_t
copy_chunk(const char *entry, D3D12DDI_DESCRIPTOR_HEAP_TYPE type,
           D3D12DDI_CPU_DESCRIPTOR_HANDLE dest_start,
           D3D12DDI_CPU_DESCRIPTOR_HANDLE src_start, UINT chunk, UINT dest_range,
           UINT src_range, int verbose, struct d3d12_copy_crc *src_crc,
           struct d3d12_copy_crc *dest_crc)
{
   struct d3d12_descriptor_heap *dest_heap;
   struct d3d12_descriptor_heap *src_heap;
   uint32_t dest_index = 0;
   uint32_t src_index = 0;
   int dest_kind = D3D12_COPY_NOT_HEAP;
   int src_kind = D3D12_COPY_NOT_HEAP;
   uint32_t n = 0;
   UINT i;

   dest_heap = resolve_handle(dest_start, type, &dest_index, &dest_kind);
   if (dest_kind == D3D12_COPY_NOT_HEAP) {
      log_not_heap(entry, "dest heap", "dest", dest_range, dest_start, type,
                   chunk);
      return 0;
   }
   if (dest_kind == D3D12_COPY_TYPE) {
      log_type(entry, "dest type", "dest", dest_range, dest_heap, dest_start,
               type);
      return 0;
   }
   if ((uint64_t)dest_index + (uint64_t)chunk >
       (uint64_t)d3d12_descriptor_heap_count(dest_heap)) {
      log_past_end(entry, "dest end", "dest", dest_range, dest_heap, dest_index,
                   chunk);
      return 0;
   }

   src_heap = resolve_handle(src_start, type, &src_index, &src_kind);
   if (src_kind == D3D12_COPY_NOT_HEAP) {
      log_not_heap(entry, "src heap", "src", src_range, src_start, type, chunk);
      return 0;
   }
   if (src_kind == D3D12_COPY_TYPE) {
      log_type(entry, "src type", "src", src_range, src_heap, src_start, type);
      return 0;
   }
   if ((uint64_t)src_index + (uint64_t)chunk >
       (uint64_t)d3d12_descriptor_heap_count(src_heap)) {
      log_past_end(entry, "src end", "src", src_range, src_heap, src_index,
                   chunk);
      return 0;
   }

   for (i = 0; i < chunk; i++) {
      D3D12DDI_CPU_DESCRIPTOR_HANDLE dest_handle;
      D3D12DDI_CPU_DESCRIPTOR_HANDLE src_handle;

      if (!advance_handle(dest_start, i, &dest_handle) ||
          !advance_handle(src_start, i, &src_handle)) {
         d3d12_log_once(entry, "advance",
                        "%s: descriptor handle advance overflow, dest range "
                        "%u src range %u offset %u, the rest of this range "
                        "pair is skipped",
                        entry, dest_range, src_range, i);
         break;
      }
      if (!copy_one(dest_heap, dest_index + i, dest_handle, src_heap,
                    src_index + i, src_handle, verbose, src_crc, dest_crc))
         break;
      n++;
   }
   return n;
}

static void
copy_ranges(const char *entry, D3D12DDI_HDEVICE hDevice, UINT dest_count,
            const D3D12DDI_CPU_DESCRIPTOR_HANDLE *dest_starts,
            const UINT *dest_sizes, UINT src_count,
            const D3D12DDI_CPU_DESCRIPTOR_HANDLE *src_starts,
            const UINT *src_sizes, D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
   struct d3d12_copy_crc src_crc;
   struct d3d12_copy_crc dest_crc;
   uint64_t dest_total = 0;
   uint64_t src_total = 0;
   uint64_t copied = 0;
   UINT dest_i = 0;
   UINT src_i = 0;
   UINT dest_off = 0;
   UINT src_off = 0;
   int verbose;
   unsigned type_u = (unsigned)type;

   (void)hDevice;
   memset(&src_crc, 0, sizeof(src_crc));
   memset(&dest_crc, 0, sizeof(dest_crc));

   if (dest_count > 0 && dest_starts == NULL) {
      d3d12_log_once(entry, "null dest",
                     "%s: pDestDescriptorRangeStarts is NULL, "
                     "NumDestDescriptorRanges=%u, copy 0",
                     entry, dest_count);
      emit_copied(entry, 0, type_u, dest_count, src_count, NULL, NULL);
      return;
   }
   if (src_count > 0 && src_starts == NULL) {
      d3d12_log_once(entry, "null src",
                     "%s: pSrcDescriptorRangeStarts is NULL, "
                     "NumSrcDescriptorRanges=%u, copy 0",
                     entry, src_count);
      emit_copied(entry, 0, type_u, dest_count, src_count, NULL, NULL);
      return;
   }
   if (type_u >= (unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_NUM_TYPES) {
      d3d12_log_once(entry, "type",
                     "%s: DescriptorHeapsType %u is not 0, 1, 2 or 3, copy 0",
                     entry, type_u);
      emit_copied(entry, 0, type_u, dest_count, src_count, NULL, NULL);
      return;
   }
   if (!sum_ranges(dest_count, dest_sizes, &dest_total) ||
       !sum_ranges(src_count, src_sizes, &src_total)) {
      d3d12_log_once(entry, "total",
                     "%s: descriptor range total overflows, "
                     "NumDestDescriptorRanges=%u, NumSrcDescriptorRanges=%u, "
                     "copy 0",
                     entry, dest_count, src_count);
      emit_copied(entry, 0, type_u, dest_count, src_count, NULL, NULL);
      return;
   }
   if (dest_total != src_total) {
      d3d12_log_once(entry, "count",
                     "%s: dest descriptor count %llu does not equal source "
                     "descriptor count %llu, copy %llu",
                     entry, (unsigned long long)dest_total,
                     (unsigned long long)src_total,
                     (unsigned long long)smaller_u64(dest_total, src_total));
   }

   verbose = d3d12_log_verbose_enabled();
   while (dest_i < dest_count && src_i < src_count) {
      UINT dest_size = range_len(dest_sizes, dest_i);
      UINT src_size = range_len(src_sizes, src_i);
      UINT chunk;
      D3D12DDI_CPU_DESCRIPTOR_HANDLE dest_handle;
      D3D12DDI_CPU_DESCRIPTOR_HANDLE src_handle;

      if (dest_off >= dest_size) {
         dest_i++;
         dest_off = 0;
         continue;
      }
      if (src_off >= src_size) {
         src_i++;
         src_off = 0;
         continue;
      }
      chunk = smaller_u(dest_size - dest_off, src_size - src_off);
      if (chunk == 0) {
         dest_off = dest_size;
         src_off = src_size;
      } else if (!advance_handle(dest_starts[dest_i], dest_off, &dest_handle) ||
                 !advance_handle(src_starts[src_i], src_off, &src_handle)) {
         d3d12_log_once(entry, "advance",
                        "%s: descriptor handle advance overflow, dest range "
                        "%u offset %u, src range %u offset %u, the rest of "
                        "this range pair is skipped",
                        entry, dest_i, dest_off, src_i, src_off);
      } else {
         copied += copy_chunk(entry, type, dest_handle, src_handle, chunk,
                              dest_i, src_i, verbose, &src_crc, &dest_crc);
      }
      dest_off = (UINT)(dest_off + chunk);
      src_off = (UINT)(src_off + chunk);
      if (dest_off >= dest_size) {
         dest_i++;
         dest_off = 0;
      }
      if (src_off >= src_size) {
         src_i++;
         src_off = 0;
      }
   }

   emit_copied(entry, copied, type_u, dest_count, src_count,
               verbose ? &src_crc : NULL, verbose ? &dest_crc : NULL);
   crc_clear(&src_crc);
   crc_clear(&dest_crc);
}

void APIENTRY
d3d12_descriptor_copy(
   D3D12DDI_HDEVICE hDevice, UINT NumDestDescriptorRanges,
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pDestDescriptorRangeStarts,
   const UINT *pDestDescriptorRangeSizes, UINT NumSrcDescriptorRanges,
   const D3D12DDI_CPU_DESCRIPTOR_HANDLE *pSrcDescriptorRangeStarts,
   const UINT *pSrcDescriptorRangeSizes,
   D3D12DDI_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType)
{
   copy_ranges("pfnCopyDescriptors", hDevice, NumDestDescriptorRanges,
               pDestDescriptorRangeStarts, pDestDescriptorRangeSizes,
               NumSrcDescriptorRanges, pSrcDescriptorRangeStarts,
               pSrcDescriptorRangeSizes, DescriptorHeapsType);
}

void APIENTRY
d3d12_descriptor_copy_simple(
   D3D12DDI_HDEVICE hDevice, UINT NumDescriptors,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE DestDescriptorRangeStart,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE SrcDescriptorRangeStart,
   D3D12DDI_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType)
{
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dests[1];
   D3D12DDI_CPU_DESCRIPTOR_HANDLE srcs[1];
   UINT size = NumDescriptors;

   dests[0] = DestDescriptorRangeStart;
   srcs[0] = SrcDescriptorRangeStart;
   copy_ranges("pfnCopyDescriptorsSimple", hDevice, 1, dests, &size, 1, srcs,
               &size, DescriptorHeapsType);
}
