/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 描述符堆对象（模块文档 rk3588gpu-win/docs/d3d12/binding/descriptor-heaps/）。
 *
 * 私有内存的前段是对象头，后段是 N 条 64 字节的记录。着色器可见的
 * CBV/SRV/UAV 堆与采样器堆在两者之间内嵌一块 GPU 内存：经堆模块的
 * d3d12_heap_create_embedded 建立并映射一次（运行时堆资源句柄为空，映射到的
 * 内存全部写成 0，清零即空描述符），直到销毁才经 d3d12_heap_destroy_embedded
 * 解除映射并销毁。
 *
 * 失败时按相反次序释放。内嵌内存建立或映射失败时，堆模块已经收尾，本函数返回
 * 它的 HRESULT。外部描述符集建立失败时，先拆已经建成的集合，再拆内嵌内存，
 * 返回这一步的 HRESULT。
 *
 * 着色器可见的 CBV/SRV/UAV 堆在映射之后写尾部的存储缓冲描述符，再建第 0 套
 * 与第 2 套。第 2 套的 GPU 地址是这条描述符的地址，不是辅助数组的起点，也
 * 不是堆的 GPU 起点。辅助数组的起点写在这条描述符里面。采样器堆建第 1 套。
 * 拆堆时先拆集合，再解除映射。
 *
 * 写入把 56 字节放进 CPU 侧记录，再把硬件描述符与辅助数组写成 GPU 上整段的
 * 32 字节。不读 GPU 一侧的写合并内存。同一条描述符的并发写由应用避免，不同
 * 描述符的写互不影响，因此不加锁。
 *
 * 日志：着色器可见堆的建立与销毁每次都写。CPU 侧堆每台设备的第一块写一行，
 * 其后仅在详细开关打开时写。拒绝写出对象、字段与取值，同一原因仅写第一次。
 *
 * 文档：D12-BIND-DHEAP
 */

#include "d3d12_descriptor_heap.h"

#include "d3d12_descriptor_heap_rules.h"
#include "d3d12_device.h"
#include "d3d12_heap.h"
#include "d3d12_log.h"

#include <string.h>

/* 建出的对象带这个标记。查找时先读记录里的堆地址，再核标记，避免把任意指针
 * 当成描述符堆。 */
#define D3D12_DESCRIPTOR_HEAP_MAGIC 0x44334850u

/* 对象头。记录与内嵌堆放在同一块私有内存的后面，不在这个结构里。 */
struct d3d12_descriptor_heap {
   uint32_t magic;
   struct d3d12_device *dev;
   unsigned type;
   unsigned flags;
   uint32_t count;
   uint32_t node_mask;
   int shader_visible;
   int embedded_live;
   uint32_t descriptor_sets;
   /* 建成的外部描述符集，按下标 0、1、2 存放。没有的套是空指针。 */
   void *sets[3];
   uint8_t *records;
   uint64_t records_address;
   /* 视图参数区，在记录区之后，每条 16 字节。 */
   uint8_t *views;
   /* 内嵌堆的真实 GPU 地址，只供本模块内部用：描述符集的地址、辅助数组 SSBO
    * 描述符里的地址都取自它。GPU 句柄不是这个地址，见 gpu_serial。 */
   uint64_t gpu_start;
   /* GPU 句柄的高 32 位：设备分配的堆序号，从 1 起。GPU 句柄是
    * (gpu_serial << 32) | (下标 × 64)，由 d3d12_descriptor_gpu_handle_encode 算出。
    * CPU 侧堆没有内嵌内存，序号为 0，GPU 句柄为 0。 */
   uint32_t gpu_serial;
   void *gpu_map;
   struct d3d12_descriptor_gpu_layout gpu;
};

_Static_assert(D3D12_DESCRIPTOR_WRITE_BYTES ==
                  D3D12_DESCRIPTOR_HW_BYTES + D3D12_DESCRIPTOR_AUX_BYTES,
               "payload is the hw descriptor plus the aux prefix");

static size_t
d3d12_dheap_align(size_t value, size_t align)
{
   return (value + (align - 1u)) & ~(align - 1u);
}

/* 内嵌堆相对对象起点的字节数。对象头按 16 字节对齐，SRWLOCK 放得下。 */
static size_t
d3d12_dheap_embedded_offset(void)
{
   return d3d12_dheap_align(sizeof(struct d3d12_descriptor_heap), 16);
}

/* 记录区相对对象起点的字节数。着色器可见堆先放内嵌堆，再放记录。 */
static size_t
d3d12_dheap_records_offset(int shader_visible)
{
   size_t offset;

   if (!shader_visible)
      return d3d12_dheap_align(sizeof(struct d3d12_descriptor_heap), 8);
   offset = d3d12_dheap_embedded_offset();
   offset += d3d12_heap_private_size();
   return d3d12_dheap_align(offset, 8);
}

static unsigned char *
d3d12_dheap_embedded_storage(struct d3d12_descriptor_heap *heap)
{
   return (unsigned char *)heap + d3d12_dheap_embedded_offset();
}

/* 交给纯函数校验与求大小的对象头：记录区起点加视图参数区。视图参数区在记录
 * 之后，因此三个区都由同一处相加与 SIZE_T 检查覆盖。个数是 32 位，乘积放得进
 * 64 位；相加放不下时返回 UINT64_MAX，随后的检查按 E_OUTOFMEMORY 拒绝。desc
 * 为空时视图参数区按 0，参数由检查本身拒绝。 */
static uint64_t
d3d12_dheap_private_header(const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc,
                           size_t records_offset)
{
   uint64_t views_bytes = 0;

   if (desc != NULL && !d3d12_descriptor_heap_view_bytes(desc->NumDescriptors,
                                                          &views_bytes))
      return UINT64_MAX;
   if (views_bytes > UINT64_MAX - (uint64_t)records_offset)
      return UINT64_MAX;
   return (uint64_t)records_offset + views_bytes;
}

/* 建堆参数的拒绝：原因键取校验结果里的类别键（规则头按原因类别给出的字符串
 * 常量），同一类原因只写第一次。没有原因的结果（校验通过但私有内存仍算不出）
 * 按 "invalid" 一类。 */
static void
d3d12_dheap_log_rejected(const char *func,
                         const struct d3d12_descriptor_heap_rules_error *err)
{
   d3d12_log_once(func, err->key != NULL ? err->key : "invalid",
                  "%s: %s, return 0x%08x", func,
                  err->reason[0] != 0 ? err->reason
                                      : "descriptor heap: (no reason)",
                  (unsigned)err->hr);
}

/* 返回 1 表示这次要写普通日志：这台设备的第一块 CPU 侧堆的建成或销毁。标志在
 * 设备对象里（struct d3d12_device 的 log_cpu_dheap_created 与
 * log_cpu_dheap_destroyed），由 0 改 1 成功的那次写。设备为空时照写。着色器
 * 可见堆不经过这里。 */
static int
d3d12_dheap_cpu_log_claim(struct d3d12_device *dev, int destroy)
{
   volatile LONG *flag;

   if (dev == NULL)
      return 1;
   flag = destroy ? &dev->log_cpu_dheap_destroyed
                  : &dev->log_cpu_dheap_created;
   return InterlockedCompareExchange(flag, 1, 0) == 0;
}

static void
d3d12_dheap_log_life(struct d3d12_device *dev, int shader_visible, int destroy,
                     const char *line)
{
   if (shader_visible || d3d12_dheap_cpu_log_claim(dev, destroy))
      d3d12_log("%s", line);
   else
      d3d12_log_verbose("%s", line);
}

static void
d3d12_dheap_stamp_owners(struct d3d12_descriptor_heap *heap)
{
   uint32_t i;
   uint64_t owner = (uint64_t)(uintptr_t)heap;

   for (i = 0; i < heap->count; i++) {
      d3d12_descriptor_record_set_owner(
         heap->records + (size_t)i * D3D12_DESCRIPTOR_RECORD_BYTES, owner);
   }
}

static int
d3d12_dheap_live(const struct d3d12_descriptor_heap *heap)
{
   return heap != NULL && heap->magic == D3D12_DESCRIPTOR_HEAP_MAGIC;
}

static void *
d3d12_dheap_gpu_ptr(const struct d3d12_descriptor_heap *heap, uint64_t offset,
                    uint64_t bytes)
{
   if (!d3d12_dheap_live(heap) || !heap->shader_visible ||
       heap->gpu_map == NULL || bytes == 0)
      return NULL;
   return (unsigned char *)heap->gpu_map + (size_t)offset;
}

static uint64_t
d3d12_dheap_gpu_addr(const struct d3d12_descriptor_heap *heap, uint64_t offset,
                     uint64_t bytes)
{
   if (!d3d12_dheap_live(heap) || !heap->shader_visible || bytes == 0 ||
       heap->gpu_start == 0)
      return 0;
   return heap->gpu_start + offset;
}

/* 按建集合的相反次序拆掉已经记下的集合。空槽跳过。 */
static void
d3d12_dheap_release_sets(struct d3d12_device *dev,
                         struct d3d12_descriptor_heap *heap, const char *func)
{
   static const uint32_t order[3] = {
      D3D12_BIND_SET_AUX,
      D3D12_BIND_SET_CBV_SRV_UAV,
      D3D12_BIND_SET_SAMPLER,
   };
   const struct d3d12_device_backend *backend =
      dev != NULL ? dev->backend : NULL;
   uint32_t i;

   for (i = 0; i < 3; i++) {
      uint32_t slot = order[i];
      void *set = heap->sets[slot];

      if (set == NULL)
         continue;
      if (backend == NULL || backend->heap_set_destroy == NULL) {
         D3D12_LOG_ONCE(
            "no heap set destroy",
            "%s: descriptor heap %p set %u (%p) has no heap_set_destroy "
            "on device %p, the set is not released",
            func, (void *)heap, slot, set, (void *)dev);
         continue;
      }
      backend->heap_set_destroy(dev, set);
      heap->sets[slot] = NULL;
   }
   heap->descriptor_sets = 0;
}

/* 尾部那一条描述符：缓冲地址是辅助数组的 GPU 起点，字节数是个数乘 32。 */
static HRESULT
d3d12_dheap_write_aux_ssbo(struct d3d12_device *dev,
                           struct d3d12_descriptor_heap *heap)
{
   const struct d3d12_arch_funcs *arch = dev != NULL ? dev->arch_funcs : NULL;
   uint64_t aux_bytes;
   uint64_t aux_gpu;
   void *tail;

   if (arch == NULL || arch->pack_buffer == NULL) {
      D3D12_LOG_ONCE("no pack_buffer",
                     "pfnCreateDescriptorHeap: descriptor heap %p has no "
                     "pack_buffer (arch table %p), the auxiliary SSBO "
                     "descriptor is not written, count %u, return E_FAIL "
                     "(0x80004005)",
                     (void *)heap, (const void *)arch, heap->count);
      return E_FAIL;
   }

   aux_bytes = (uint64_t)heap->count * D3D12_BIND_HW_DESCRIPTOR_BYTES;
   if (aux_bytes > UINT32_MAX ||
       heap->gpu.tail_bytes != D3D12_BIND_HW_DESCRIPTOR_BYTES) {
      D3D12_LOG_ONCE("aux ssbo size",
                     "pfnCreateDescriptorHeap: descriptor heap %p tail is "
                     "%llu bytes, count %u, auxiliary bytes %llu, the SSBO "
                     "descriptor is not written, return E_FAIL (0x80004005)",
                     (void *)heap, (unsigned long long)heap->gpu.tail_bytes,
                     heap->count, (unsigned long long)aux_bytes);
      return E_FAIL;
   }

   aux_gpu = heap->gpu_start + heap->gpu.second_offset;
   tail = (unsigned char *)heap->gpu_map + (size_t)heap->gpu.tail_offset;
   arch->pack_buffer(aux_gpu, (uint32_t)aux_bytes, tail);
   return S_OK;
}

static HRESULT
d3d12_dheap_create_one(struct d3d12_device *dev,
                       struct d3d12_descriptor_heap *heap, uint32_t set_index,
                       uint64_t gpu_address, void *cpu_address,
                       uint32_t desc_count)
{
   const struct d3d12_device_backend *backend =
      dev != NULL ? dev->backend : NULL;
   void *set = NULL;
   HRESULT hr;

   if (set_index >= 3) {
      D3D12_LOG_ONCE("set index",
                     "pfnCreateDescriptorHeap: descriptor heap %p set %u "
                     "is not 0, 1 or 2, return E_FAIL (0x80004005)",
                     (void *)heap, set_index);
      return E_FAIL;
   }
   if (backend == NULL || backend->heap_set_create == NULL) {
      D3D12_LOG_ONCE("no heap set create",
                     "pfnCreateDescriptorHeap: descriptor heap %p has no "
                     "heap_set_create on device %p, set %u, gpu 0x%llx, "
                     "cpu %p, count %u, return E_FAIL (0x80004005)",
                     (void *)heap, (void *)dev, set_index,
                     (unsigned long long)gpu_address, cpu_address, desc_count);
      return E_FAIL;
   }
   if (gpu_address == 0 || cpu_address == NULL || desc_count == 0) {
      D3D12_LOG_ONCE("heap set address",
                     "pfnCreateDescriptorHeap: descriptor heap %p set %u "
                     "gpu 0x%llx cpu %p count %u is not a mapped descriptor "
                     "array, return E_FAIL (0x80004005)",
                     (void *)heap, set_index, (unsigned long long)gpu_address,
                     cpu_address, desc_count);
      return E_FAIL;
   }

   hr = backend->heap_set_create(dev, set_index, gpu_address, cpu_address,
                                 desc_count, &set);
   if (FAILED(hr) || set == NULL) {
      d3d12_log_once("pfnCreateDescriptorHeap", "heap set create",
                     "pfnCreateDescriptorHeap: descriptor heap %p set %u "
                     "create failed (HRESULT 0x%08x), gpu 0x%llx, cpu %p, "
                     "count %u",
                     (void *)heap, set_index, (unsigned)hr,
                     (unsigned long long)gpu_address, cpu_address, desc_count);
      if (set != NULL && backend->heap_set_destroy != NULL)
         backend->heap_set_destroy(dev, set);
      return hr != S_OK ? hr : E_FAIL;
   }
   heap->sets[set_index] = set;
   return S_OK;
}

/* 映射完成之后建集合。第 2 套指向尾部描述符，不指向辅助数组的起点。 */
static HRESULT
d3d12_dheap_create_sets(struct d3d12_device *dev,
                        struct d3d12_descriptor_heap *heap)
{
   uint64_t hw_gpu = heap->gpu_start + heap->gpu.hw_offset;
   void *hw_cpu = (unsigned char *)heap->gpu_map +
                  (size_t)heap->gpu.hw_offset;
   HRESULT hr;

   if (heap->type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
      uint64_t tail_gpu = heap->gpu_start + heap->gpu.tail_offset;
      void *tail_cpu = (unsigned char *)heap->gpu_map +
                       (size_t)heap->gpu.tail_offset;

      hr = d3d12_dheap_write_aux_ssbo(dev, heap);
      if (FAILED(hr))
         return hr;
      hr = d3d12_dheap_create_one(dev, heap, D3D12_BIND_SET_CBV_SRV_UAV, hw_gpu,
                                  hw_cpu, heap->count);
      if (FAILED(hr))
         return hr;
      hr = d3d12_dheap_create_one(dev, heap, D3D12_BIND_SET_AUX, tail_gpu,
                                  tail_cpu, 1);
      if (FAILED(hr))
         return hr;
      heap->descriptor_sets = 2;
      return S_OK;
   }

   if (heap->type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
      hr = d3d12_dheap_create_one(dev, heap, D3D12_BIND_SET_SAMPLER, hw_gpu,
                                  hw_cpu, heap->count);
      if (FAILED(hr))
         return hr;
      heap->descriptor_sets = 1;
      return S_OK;
   }

   D3D12_LOG_ONCE("shader visible type",
                  "pfnCreateDescriptorHeap: descriptor heap %p type %u is "
                  "shader visible but has no descriptor set, return E_FAIL "
                  "(0x80004005)",
                  (void *)heap, heap->type);
   return E_FAIL;
}

SIZE_T APIENTRY
d3d12_descriptor_heap_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc)
{
   struct d3d12_descriptor_heap_rules_error err;
   int shader_visible;
   size_t header;
   uint64_t private_header;
   size_t total;

   (void)hDevice;
   memset(&err, 0, sizeof(err));
   shader_visible =
      desc != NULL && d3d12_descriptor_heap_is_shader_visible(desc->Flags);
   header = d3d12_dheap_records_offset(shader_visible);
   private_header = d3d12_dheap_private_header(desc, header);
   total = d3d12_descriptor_heap_private_bytes(desc, private_header, &err);
   if (total == 0) {
      d3d12_dheap_log_rejected("pfnCalcPrivateDescriptorHeapSize", &err);
      d3d12_log_once("pfnCalcPrivateDescriptorHeapSize", "size reply",
                     "pfnCalcPrivateDescriptorHeapSize: invalid arguments, "
                     "return 0 as the private size; pfnCreateDescriptorHeap "
                     "rejects the same arguments");
   }
   return total;
}

HRESULT APIENTRY
d3d12_descriptor_heap_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc,
   D3D12DDI_HDESCRIPTORHEAP hDescHeap)
{
   struct d3d12_device *dev =
      (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_descriptor_heap *heap;
   struct d3d12_descriptor_heap_rules_error err;
   struct d3d12_descriptor_gpu_layout layout;
   int shader_visible;
   size_t header;
   uint64_t private_header;
   size_t total;
   uint64_t record_bytes = 0;
   uint64_t view_bytes = 0;
   unsigned type;
   unsigned flags;
   uint32_t count;
   uint32_t serial;
   HRESULT hr;

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnCreateDescriptorHeap: invalid argument: hDevice is "
                     "NULL, return E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }
   if (hDescHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null private memory",
                     "pfnCreateDescriptorHeap: invalid argument: "
                     "hDescriptorHeap.pDrvPrivate is NULL, return "
                     "E_INVALIDARG (0x80070057)");
      return E_INVALIDARG;
   }

   heap = (struct d3d12_descriptor_heap *)hDescHeap.pDrvPrivate;
   /* 先清对象头：失败时标记为 0，随后的销毁什么也不做。 */
   memset(heap, 0, sizeof(*heap));

   shader_visible =
      desc != NULL && d3d12_descriptor_heap_is_shader_visible(desc->Flags);
   header = d3d12_dheap_records_offset(shader_visible);
   private_header = d3d12_dheap_private_header(desc, header);
   memset(&err, 0, sizeof(err));
   hr = d3d12_descriptor_heap_check(desc, private_header, &err);
   if (hr != S_OK) {
      d3d12_dheap_log_rejected("pfnCreateDescriptorHeap", &err);
      return err.hr;
   }

   type = (unsigned)desc->Type;
   flags = (unsigned)desc->Flags;
   count = desc->NumDescriptors;
   if (!d3d12_descriptor_heap_record_bytes(count, &record_bytes) ||
       !d3d12_descriptor_heap_view_bytes(count, &view_bytes) ||
       !d3d12_descriptor_heap_fits_size_t(private_header, record_bytes,
                                          &total)) {
      D3D12_LOG_ONCE("private size",
                     "pfnCreateDescriptorHeap: descriptor heap: "
                     "NumDescriptors=%u does not fit in the private memory, "
                     "return E_OUTOFMEMORY (0x8007000e)",
                     count);
      return E_OUTOFMEMORY;
   }
   (void)total;

   hr = d3d12_descriptor_heap_gpu_layout(type, flags, count, &layout, &err);
   if (hr != S_OK) {
      d3d12_dheap_log_rejected("pfnCreateDescriptorHeap", &err);
      return err.hr;
   }

   heap->records = (uint8_t *)heap + header;
   heap->views = heap->records + record_bytes;
   heap->count = count;
   memset(heap->records, 0, (size_t)record_bytes);
   memset(heap->views, 0, (size_t)view_bytes);
   d3d12_dheap_stamp_owners(heap);

   if (shader_visible) {
      D3D12DDI_HHEAP h_embedded;
      struct d3d12_heap *embedded;
      void *map_ptr = NULL;

      if (layout.bytes == 0) {
         D3D12_LOG_ONCE("empty gpu layout",
                        "pfnCreateDescriptorHeap: descriptor heap %p type %s "
                        "(%u) flags 0x%x is shader visible but the GPU "
                        "allocation is 0 bytes, return E_FAIL (0x80004005)",
                        (void *)heap, d3d12_descriptor_heap_type_name(type),
                        type, flags);
         return E_FAIL;
      }

      memset(&h_embedded, 0, sizeof(h_embedded));
      h_embedded.pDrvPrivate = d3d12_dheap_embedded_storage(heap);
      embedded = (struct d3d12_heap *)h_embedded.pDrvPrivate;

      /* 失败原因（建立、映射或映射大小，带原始 HRESULT）由堆模块写出；这里补
       * 一行堆类型与个数，返返回它的 HRESULT。 */
      /* 着色器可见描述符堆由运行时驻留：运行时建成后调 pfnMakeResident，驻留
       * 入口把它换成这块内嵌堆的分配（开发板实测：建成之后一次 1 个对象、
       * 1 个分配），应用经运行时逐出。kmod 因此不再取驻留引用。 */
      hr = d3d12_heap_create_embedded(hDevice, h_embedded, layout.bytes,
                                      "pfnCreateDescriptorHeap",
                                      "descriptor heap", heap, true, &map_ptr);
      if (FAILED(hr)) {
         d3d12_log_once("pfnCreateDescriptorHeap", "embedded failed",
                        "pfnCreateDescriptorHeap: descriptor heap %p type %s "
                        "NumDescriptors=%u: the embedded GPU memory is not "
                        "created, return 0x%08x",
                        (void *)heap, d3d12_descriptor_heap_type_name(type),
                        count, (unsigned)hr);
         return hr;
      }

      heap->embedded_live = 1;
      heap->gpu_map = map_ptr;
      heap->gpu_start = d3d12_heap_address(embedded);
      heap->type = type;
      heap->gpu = layout;
      /* GPU 句柄的高 32 位取设备发的堆序号：句柄因此不是堆内存的地址，两个堆的
       * 句柄区间不重叠。序号取不到时按内存不足拒绝，先拆刚建成的内嵌内存。 */
      if (!d3d12_device_descriptor_serial_alloc(dev, &serial)) {
         d3d12_log_once("pfnCreateDescriptorHeap", "no serial",
                        "pfnCreateDescriptorHeap: descriptor heap %p type %s "
                        "NumDescriptors=%u: the device %p cannot issue a GPU "
                        "handle serial, return E_OUTOFMEMORY (0x8007000e)",
                        (void *)heap, d3d12_descriptor_heap_type_name(type),
                        count, (void *)dev);
         d3d12_heap_destroy_embedded(hDevice, h_embedded);
         heap->embedded_live = 0;
         heap->gpu_map = NULL;
         heap->gpu_start = 0;
         return E_OUTOFMEMORY;
      }
      heap->gpu_serial = serial;
      hr = d3d12_dheap_create_sets(dev, heap);
      if (FAILED(hr)) {
         d3d12_dheap_release_sets(dev, heap, "pfnCreateDescriptorHeap");
         d3d12_heap_destroy_embedded(hDevice, h_embedded);
         heap->embedded_live = 0;
         heap->gpu_map = NULL;
         heap->gpu_start = 0;
         d3d12_device_descriptor_serial_free(dev, serial);
         heap->gpu_serial = 0;
         return hr;
      }
   }

   heap->dev = dev;
   heap->type = type;
   heap->flags = flags;
   heap->node_mask = desc->NodeMask;
   heap->shader_visible = shader_visible;
   heap->records_address = (uint64_t)(uintptr_t)heap->records;
   heap->gpu = layout;
   heap->magic = D3D12_DESCRIPTOR_HEAP_MAGIC;

   {
      char line[640];
      const struct d3d12_heap *embedded = NULL;

      if (heap->embedded_live)
         embedded =
            (const struct d3d12_heap *)d3d12_dheap_embedded_storage(heap);
      snprintf(line, sizeof(line),
               "pfnCreateDescriptorHeap: descriptor heap %p created: type %s, "
               "%u descriptors, flags 0x%x, node mask 0x%x, increment 64, "
               "cpu start 0x%llx, gpu start 0x%llx, gpu handle 0x%llx "
               "(serial %u), descriptor sets %u, embedded heap %p",
               (void *)heap, d3d12_descriptor_heap_type_name(type), count,
               flags, desc->NodeMask,
               (unsigned long long)heap->records_address,
               (unsigned long long)heap->gpu_start,
               (unsigned long long)d3d12_descriptor_gpu_handle_encode(
                  heap->gpu_serial, 0),
               heap->gpu_serial, heap->descriptor_sets,
               (const void *)embedded);
      d3d12_dheap_log_life(dev, shader_visible, 0, line);
   }
   return S_OK;
}

void APIENTRY
d3d12_descriptor_heap_destroy(D3D12DDI_HDEVICE hDevice,
                              D3D12DDI_HDESCRIPTORHEAP hDescHeap)
{
   struct d3d12_device *dev =
      (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_descriptor_heap *heap;
   int shader_visible;
   char line[192];

   if (dev == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnDestroyDescriptorHeap: invalid argument: hDevice is "
                     "NULL, the descriptor heap is not released");
      return;
   }
   if (hDescHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null private memory",
                     "pfnDestroyDescriptorHeap: invalid argument: "
                     "hDescriptorHeap.pDrvPrivate is NULL, the descriptor "
                     "heap is not released");
      return;
   }
   heap = (struct d3d12_descriptor_heap *)hDescHeap.pDrvPrivate;
   if (heap->magic != D3D12_DESCRIPTOR_HEAP_MAGIC) {
      D3D12_LOG_ONCE("not created",
                     "pfnDestroyDescriptorHeap: descriptor heap %p has not "
                     "been created, nothing is released",
                     (void *)heap);
      return;
   }

   shader_visible = heap->shader_visible;
   d3d12_dheap_release_sets(heap->dev != NULL ? heap->dev : dev, heap,
                            "pfnDestroyDescriptorHeap");
   if (heap->embedded_live) {
      D3D12DDI_HHEAP h_embedded;

      memset(&h_embedded, 0, sizeof(h_embedded));
      h_embedded.pDrvPrivate = d3d12_dheap_embedded_storage(heap);
      d3d12_heap_destroy_embedded(hDevice, h_embedded);
      heap->embedded_live = 0;
      heap->gpu_map = NULL;
   }
   /* 序号随堆对象：堆拆掉之后句柄不再指向任何东西，可以发给下一块堆。 */
   if (heap->gpu_serial != 0) {
      d3d12_device_descriptor_serial_free(heap->dev != NULL ? heap->dev : dev,
                                          heap->gpu_serial);
      heap->gpu_serial = 0;
   }

   snprintf(line, sizeof(line),
            "pfnDestroyDescriptorHeap: descriptor heap %p destroyed",
            (void *)heap);
   d3d12_dheap_log_life(dev, shader_visible, 1, line);
   heap->magic = 0;
}

UINT APIENTRY
d3d12_descriptor_heap_size_in_bytes(D3D12DDI_HDEVICE hDevice,
                                    D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
   uint32_t bytes;

   (void)hDevice;
   bytes = d3d12_descriptor_increment((unsigned)type);
   if (bytes == 0) {
      D3D12_LOG_ONCE("type",
                     "pfnGetDescriptorSizeInBytes: descriptor heap type %u "
                     "is not 0, 1, 2 or 3, return 0",
                     (unsigned)type);
   }
   return bytes;
}

D3D12DDI_CPU_DESCRIPTOR_HANDLE APIENTRY
d3d12_descriptor_heap_cpu_start(D3D12DDI_HDEVICE hDevice,
                                D3D12DDI_HDESCRIPTORHEAP hDescHeap)
{
   struct d3d12_descriptor_heap *heap;
   D3D12DDI_CPU_DESCRIPTOR_HANDLE handle;

   memset(&handle, 0, sizeof(handle));
   if (hDevice.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnGetCPUDescriptorHandleForHeapStart: invalid "
                     "argument: hDevice is NULL, return 0");
      return handle;
   }
   if (hDescHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null private memory",
                     "pfnGetCPUDescriptorHandleForHeapStart: invalid "
                     "argument: hDescriptorHeap.pDrvPrivate is NULL, "
                     "return 0");
      return handle;
   }
   heap = (struct d3d12_descriptor_heap *)hDescHeap.pDrvPrivate;
   if (!d3d12_dheap_live(heap)) {
      D3D12_LOG_ONCE("not created",
                     "pfnGetCPUDescriptorHandleForHeapStart: descriptor heap "
                     "%p has not been created, return 0",
                     (void *)heap);
      return handle;
   }
   handle.ptr = (SIZE_T)heap->records_address;
   return handle;
}

D3D12DDI_GPU_DESCRIPTOR_HANDLE APIENTRY
d3d12_descriptor_heap_gpu_start(D3D12DDI_HDEVICE hDevice,
                                D3D12DDI_HDESCRIPTORHEAP hDescHeap)
{
   struct d3d12_descriptor_heap *heap;
   D3D12DDI_GPU_DESCRIPTOR_HANDLE handle;

   memset(&handle, 0, sizeof(handle));
   if (hDevice.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null device",
                     "pfnGetGPUDescriptorHandleForHeapStart: invalid "
                     "argument: hDevice is NULL, return 0");
      return handle;
   }
   if (hDescHeap.pDrvPrivate == NULL) {
      D3D12_LOG_ONCE("null private memory",
                     "pfnGetGPUDescriptorHandleForHeapStart: invalid "
                     "argument: hDescriptorHeap.pDrvPrivate is NULL, "
                     "return 0");
      return handle;
   }
   heap = (struct d3d12_descriptor_heap *)hDescHeap.pDrvPrivate;
   if (!d3d12_dheap_live(heap)) {
      D3D12_LOG_ONCE("not created",
                     "pfnGetGPUDescriptorHandleForHeapStart: descriptor heap "
                     "%p has not been created, return 0",
                     (void *)heap);
      return handle;
   }
   /* CPU 侧堆没有 GPU 内存，序号为 0，返回 0 是正常结果，不写拒绝行。着色器
    * 可见堆返回编码值的起点（序号 << 32，下标 0），不是内嵌堆的 GPU 地址。 */
   return d3d12_descriptor_gpu_handle(heap->gpu_serial, 0u);
}

bool
d3d12_descriptor_heap_is_created(const struct d3d12_descriptor_heap *heap)
{
   return d3d12_dheap_live(heap);
}

D3D12DDI_DESCRIPTOR_HEAP_TYPE
d3d12_descriptor_heap_type(const struct d3d12_descriptor_heap *heap)
{
   if (!d3d12_dheap_live(heap))
      return D3D12DDI_DESCRIPTOR_HEAP_TYPE_NUM_TYPES;
   return (D3D12DDI_DESCRIPTOR_HEAP_TYPE)heap->type;
}

uint32_t
d3d12_descriptor_heap_count(const struct d3d12_descriptor_heap *heap)
{
   if (!d3d12_dheap_live(heap))
      return 0;
   return heap->count;
}

bool
d3d12_descriptor_heap_shader_visible(const struct d3d12_descriptor_heap *heap)
{
   return d3d12_dheap_live(heap) && heap->shader_visible;
}

const struct d3d12_heap *
d3d12_descriptor_heap_embedded(const struct d3d12_descriptor_heap *heap)
{
   if (!d3d12_dheap_live(heap) || !heap->embedded_live)
      return NULL;
   return (const struct d3d12_heap *)d3d12_dheap_embedded_storage(
      (struct d3d12_descriptor_heap *)heap);
}

struct d3d12_descriptor_heap *
d3d12_descriptor_heap_from_cpu_handle(D3D12DDI_CPU_DESCRIPTOR_HANDLE handle,
                                      D3D12DDI_DESCRIPTOR_HEAP_TYPE expect_type,
                                      uint32_t *index)
{
   const uint8_t *record;
   uint64_t owner;
   struct d3d12_descriptor_heap *heap;
   uint32_t at;

   if (index == NULL || handle.ptr == 0)
      return NULL;
   if ((unsigned)expect_type >=
       (unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_NUM_TYPES)
      return NULL;
   record = (const uint8_t *)(uintptr_t)handle.ptr;
   owner = d3d12_descriptor_record_owner(record);
   if (owner == 0)
      return NULL;
   heap = (struct d3d12_descriptor_heap *)(uintptr_t)owner;
   if (heap->magic != D3D12_DESCRIPTOR_HEAP_MAGIC)
      return NULL;
   if (heap->type != (unsigned)expect_type)
      return NULL;
   if (!d3d12_descriptor_cpu_index(heap->records_address,
                                   (uint64_t)handle.ptr, heap->count, &at))
      return NULL;
   *index = at;
   return heap;
}

bool
d3d12_descriptor_heap_gpu_index(const struct d3d12_descriptor_heap *heap,
                                D3D12DDI_GPU_DESCRIPTOR_HANDLE handle,
                                uint32_t *index)
{
   uint32_t at;

   if (!d3d12_dheap_live(heap) || index == NULL)
      return false;
   if (!d3d12_descriptor_gpu_index(handle.ptr, heap->gpu_serial, heap->count,
                                   &at))
      return false;
   *index = at;
   return true;
}

bool
d3d12_descriptor_write(struct d3d12_descriptor_heap *heap, uint32_t index,
                       const void *payload)
{
   uint8_t *record;
   const uint8_t *src;

   if (!d3d12_dheap_live(heap)) {
      D3D12_LOG_ONCE("heap",
                     "d3d12_descriptor_write: descriptor heap %p has not "
                     "been created, the record is not written",
                     (void *)heap);
      return false;
   }
   if (payload == NULL) {
      D3D12_LOG_ONCE("payload",
                     "d3d12_descriptor_write: descriptor heap %p index=%u "
                     "payload=NULL, the record is not written",
                     (void *)heap, index);
      return false;
   }
   if (index >= heap->count) {
      D3D12_LOG_ONCE("index",
                     "d3d12_descriptor_write: descriptor heap %p index=%u "
                     "is outside count=%u, the record is not written",
                     (void *)heap, index, heap->count);
      return false;
   }

   src = (const uint8_t *)payload;
   record = heap->records + (size_t)index * D3D12_DESCRIPTOR_RECORD_BYTES;
   memcpy(record, src, D3D12_DESCRIPTOR_WRITE_BYTES);

   if (heap->shader_visible && heap->gpu_map != NULL) {
      unsigned char *gpu = (unsigned char *)heap->gpu_map;

      memcpy(gpu + heap->gpu.hw_offset +
                (size_t)index * D3D12_BIND_HW_DESCRIPTOR_BYTES,
             src, D3D12_BIND_HW_DESCRIPTOR_BYTES);
      if (heap->type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
         uint8_t aux[D3D12_BIND_HW_DESCRIPTOR_BYTES];

         memset(aux, 0, sizeof(aux));
         memcpy(aux, src + D3D12_DESCRIPTOR_AUX_OFFSET,
                D3D12_DESCRIPTOR_AUX_BYTES);
         memcpy(gpu + heap->gpu.second_offset +
                   (size_t)index * D3D12_BIND_HW_DESCRIPTOR_BYTES,
                aux, sizeof(aux));
      }
   }
   return true;
}

/* 视图参数与记录分开两处写。写成空视图时六项全为 0，不改记录的 0～55 字节。
 * 失败时写原因并返回假：调用方已经把描述符写进记录，这里只在堆或下标不合法
 * 时失败。 */
bool
d3d12_descriptor_view_write(struct d3d12_descriptor_heap *heap, uint32_t index,
                            const struct d3d12_descriptor_view *view)
{
   uint8_t *slot;

   if (!d3d12_dheap_live(heap)) {
      D3D12_LOG_ONCE("view heap",
                     "d3d12_descriptor_view_write: descriptor heap %p has not "
                     "been created, index=%u, the view parameters are not "
                     "written",
                     (void *)heap, index);
      return false;
   }
   if (index >= heap->count) {
      D3D12_LOG_ONCE("view index",
                     "d3d12_descriptor_view_write: descriptor heap %p index=%u "
                     "is outside count=%u, the view parameters are not written",
                     (void *)heap, index, heap->count);
      return false;
   }

   slot = heap->views + (size_t)index * D3D12_DESCRIPTOR_VIEW_BYTES;
   if (view == NULL)
      memset(slot, 0, D3D12_DESCRIPTOR_VIEW_BYTES);
   else
      memcpy(slot, view, sizeof(*view));
   return true;
}

/* 读出这一条的视图参数。堆没建出、下标越界或 out 为空时返回假，out 写成空
 * 视图。查找本身不写日志：调用方写原因。 */
bool
d3d12_descriptor_view_read(const struct d3d12_descriptor_heap *heap,
                           uint32_t index, struct d3d12_descriptor_view *out)
{
   if (out == NULL)
      return false;
   d3d12_descriptor_view_empty(out);
   if (!d3d12_dheap_live(heap) || index >= heap->count)
      return false;
   memcpy(out, heap->views + (size_t)index * D3D12_DESCRIPTOR_VIEW_BYTES,
          sizeof(*out));
   return true;
}

/* 由 CPU 句柄找堆、下标与视图参数。任一步不成立时返回空，index 与 view 都不
 * 写。调用方写原因。 */
struct d3d12_descriptor_heap *
d3d12_descriptor_view_from_cpu_handle(D3D12DDI_CPU_DESCRIPTOR_HANDLE handle,
                                      D3D12DDI_DESCRIPTOR_HEAP_TYPE expect_type,
                                      uint32_t *index,
                                      struct d3d12_descriptor_view *view)
{
   struct d3d12_descriptor_heap *heap;
   uint32_t at;

   heap = d3d12_descriptor_heap_from_cpu_handle(handle, expect_type, &at);
   if (heap == NULL)
      return NULL;
   if (view != NULL && !d3d12_descriptor_view_read(heap, at, view))
      return NULL;
   if (index != NULL)
      *index = at;
   return heap;
}

void *
d3d12_descriptor_heap_hw_cpu(const struct d3d12_descriptor_heap *heap)
{
   if (!d3d12_dheap_live(heap))
      return NULL;
   return d3d12_dheap_gpu_ptr(heap, heap->gpu.hw_offset, heap->gpu.hw_bytes);
}

uint64_t
d3d12_descriptor_heap_hw_gpu(const struct d3d12_descriptor_heap *heap)
{
   if (!d3d12_dheap_live(heap))
      return 0;
   return d3d12_dheap_gpu_addr(heap, heap->gpu.hw_offset, heap->gpu.hw_bytes);
}

void *
d3d12_descriptor_heap_second_cpu(const struct d3d12_descriptor_heap *heap)
{
   if (!d3d12_dheap_live(heap))
      return NULL;
   return d3d12_dheap_gpu_ptr(heap, heap->gpu.second_offset,
                              heap->gpu.second_bytes);
}

uint64_t
d3d12_descriptor_heap_second_gpu(const struct d3d12_descriptor_heap *heap)
{
   if (!d3d12_dheap_live(heap))
      return 0;
   return d3d12_dheap_gpu_addr(heap, heap->gpu.second_offset,
                               heap->gpu.second_bytes);
}

void *
d3d12_descriptor_heap_tail_cpu(const struct d3d12_descriptor_heap *heap)
{
   if (!d3d12_dheap_live(heap))
      return NULL;
   return d3d12_dheap_gpu_ptr(heap, heap->gpu.tail_offset, heap->gpu.tail_bytes);
}

uint64_t
d3d12_descriptor_heap_tail_gpu(const struct d3d12_descriptor_heap *heap)
{
   if (!d3d12_dheap_live(heap))
      return 0;
   return d3d12_dheap_gpu_addr(heap, heap->gpu.tail_offset,
                               heap->gpu.tail_bytes);
}

void
d3d12_descriptor_heap_sets(const struct d3d12_descriptor_heap *heap,
                           void *out[3])
{
   if (out == NULL) {
      D3D12_LOG_ONCE("null out",
                     "d3d12_descriptor_heap_sets: out is NULL, descriptor "
                     "heap %p, the three set pointers are not written",
                     (const void *)heap);
      return;
   }
   out[0] = NULL;
   out[1] = NULL;
   out[2] = NULL;
   if (!d3d12_dheap_live(heap)) {
      D3D12_LOG_ONCE("not created",
                     "d3d12_descriptor_heap_sets: descriptor heap %p has not "
                     "been created, the three set pointers are NULL",
                     (const void *)heap);
      return;
   }
   out[0] = heap->sets[0];
   out[1] = heap->sets[1];
   out[2] = heap->sets[2];
}
