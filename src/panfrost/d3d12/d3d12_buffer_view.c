/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲视图（模块文档 rk3588gpu-win/docs/d3d12/binding/buffer-views/）。
 *
 * CBV 的地址或字节数不合法时写入空描述符。地址为 0 是空的常量缓冲，不写原因。
 * 原始缓冲与结构化缓冲把资源地址加上元素偏移交给 pack_buffer，辅助数组的
 * 0～7 字节写两个 32 位字：偏移 0 与字节数。硬件地址已经含元素偏移，辅助里的
 * 偏移因此是 0。
 *
 * 资源句柄为空且维度是缓冲时写成空视图，不写原因，也不读计数器。纹理维度
 * 交给 d3d12_texture_view.c 的视图缓存：换算成视图参数与建视图参数，取视图，
 * 把它的 32 字节描述写进记录，辅助字节除驻留表地址外写 0（最小 LOD 写在纹理
 * 描述里，翻译库不读纹理视图的辅助字节）。加速结构维度只拿一份裸地址：硬件
 * 描述符写空描述符，RaytracingAccelerationStructure.Location 写进辅助 16～23
 * 字节（翻译库按 UAV 计数器地址同一对选项读它；地址 0 是空 SRV，由着色器入口
 * 判空）；Location 非 0 且不是 256 字节对齐时写空描述符并写出原因。表外维度
 * 写入空描述符并写出原因。
 *
 * 保留资源的驻留表地址（d3d12_reserved_residency_address，不是保留资源时为 0）：
 * 纹理视图写在辅助 0～7 字节，原始与结构化缓冲视图写在 8～15 字节，类型化缓冲
 * 视图写在 0～7 字节；三处都是翻译库在该类视图上不读的那 8 字节（位置与理由见
 * d3d12_bind_layout.h 的 D3D12_DXIL_BINDING_AUX_*_RESIDENCY）。纹理视图的取值在
 * 表地址的低 16 位里另带视图的起始 mip 与起始切片（位段见 d3d12_tile_residency.h
 * 的 D3D12_TILE_RESIDENCY_AUX_*）；缓冲视图的取值是视图起点对 65536 的余数、起点
 * 所在块号与表地址右移 16 位三段（D3D12_TILE_RESIDENCY_BUFFER_AUX_*），视图起点 =
 * FirstElement × 元素字节数，起点块号不小于 2^24 时写空描述符并写出原因。CBV 不
 * 写。复制描述符时这 8 字节随记录的 32～55 字节一起带过去。
 *
 * 纹理维度的描述符另写 16 字节的视图参数：格式、纹理类别、mip 与层的范围。
 * 纹理的无序访问视图没有计数器（DDI 的计数器字段与纹理维度的 mip 与层起点
 * 共用一段内存，带计数器的纹理 UAV 由运行时拒绝）。
 *
 * 类型化缓冲、UAV 计数器与视图参数的写法见 d3d12_buffer_view.h 的说明。
 *
 * 文档：D12-BIND-BVIEW
 */

#include "d3d12_buffer_view.h"

#include "d3d12_bind_layout.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_descriptor_heap_rules.h"
#include "d3d12_device.h"
#include "d3d12_format.h"
#include "d3d12_log.h"
#include "d3d12_reserved.h"
#include "d3d12_resource.h"
#include "d3d12_texture_view.h"
#include "d3d12_texture_view_rules.h"
#include "d3d12_tile_residency.h"

#include <string.h>

/* CBV 按 256 字节对齐，字节上限是 4096 个 16 字节元素。原始视图的元素是 4 字节。
 * 加速结构地址按 256 字节对齐（SDK d3d12.h 的
 * D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT，前端不引 SDK 头，
 * 取值写死在断言里）。 */
#define D3D12_BVIEW_CBV_ALIGN 256u
#define D3D12_BVIEW_CBV_MAX_BYTES 65536u
#define D3D12_BVIEW_RAW_ELEMENT_BYTES 4u
#define D3D12_BVIEW_TEXEL_ALIGN 64u
#define D3D12_BVIEW_COUNTER_ALIGN 4096u
#define D3D12_BVIEW_COUNTER_BYTES 4u
#define D3D12_BVIEW_RTAS_ALIGN 256u
#define D3D12_BVIEW_MAP_SLOTS 8

_Static_assert(D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING == 0x1688,
               "default component mapping is 0x1688");
_Static_assert((unsigned)D3D12DDI_BUFFER_SRV_FLAG_RAW == 1u, "SRV RAW is 1");
_Static_assert((unsigned)D3D12DDI_BUFFER_UAV_FLAG_RAW == 1u, "UAV RAW is 1");
_Static_assert((unsigned)D3D12DDI_RD_BUFFER == 1u, "BUFFER is 1");
_Static_assert((unsigned)D3D12DDI_RD_RAYTRACING_ACCELERATION_STRUCTURE_0042 ==
                  6u,
               "acceleration structure is 6");
_Static_assert(D3D12_BVIEW_CBV_MAX_BYTES == 4096u * 16u, "CBV max is 65536");
_Static_assert(D3D12_DXIL_BINDING_AUX_RAW_OFFSET == 0, "raw aux starts at 0");
_Static_assert(D3D12_DXIL_BINDING_AUX_TYPED_OFFSET == 8, "typed aux starts at 8");
_Static_assert(D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS == 16,
               "counter aux starts at 16");
/* 加速结构地址与计数器地址是同一格：加速结构 SRV 没有计数器，与驻留表的三处
 * （0～7、8～15）也不重叠。 */
_Static_assert(D3D12_DXIL_BINDING_AUX_RTAS_ADDRESS ==
                  D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS,
               "the acceleration structure address shares the counter slot");
_Static_assert(D3D12_DXIL_BINDING_AUX_RTAS_ADDRESS >=
                  D3D12_DXIL_BINDING_AUX_RAW_RESIDENCY + 8 &&
               D3D12_DXIL_BINDING_AUX_RTAS_ADDRESS >=
                  D3D12_DXIL_BINDING_AUX_TEXTURE_RESIDENCY + 8,
               "the acceleration structure address is past the residency pair");
_Static_assert(D3D12_BVIEW_RTAS_ALIGN == 256u,
               "the acceleration structure alignment is 256");
_Static_assert(D3D12_DXIL_BINDING_AUX_TYPED_OFFSET + 8 <=
                  D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS,
               "typed pair ends at the counter");
_Static_assert(D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS + 8 <=
                  D3D12_DESCRIPTOR_AUX_BYTES,
               "counter address fits in the aux prefix");
_Static_assert(D3D12_DESCRIPTOR_AUX_BYTES == 24, "record aux prefix is 24");
_Static_assert(D3D12_DXIL_BINDING_AUX_RAW_RESIDENCY ==
                  D3D12_DXIL_BINDING_AUX_TYPED_OFFSET,
               "raw views keep the residency address in the unread typed pair");
_Static_assert(D3D12_DXIL_BINDING_AUX_TYPED_RESIDENCY ==
                  D3D12_DXIL_BINDING_AUX_RAW_OFFSET,
               "typed views keep the residency address in the unread raw pair");
_Static_assert(D3D12_DXIL_BINDING_AUX_TEXTURE_RESIDENCY + 8 <=
                  D3D12_DESCRIPTOR_AUX_BYTES,
               "the texture residency address fits in the aux prefix");
_Static_assert((unsigned)DXGI_FORMAT_UNKNOWN == 0, "UNKNOWN is 0");
_Static_assert(D3D12_BVIEW_COUNTER_ALIGN == 4096u, "counter alignment is 4096");
_Static_assert(D3D12_BVIEW_COUNTER_BYTES == 4u, "counter is 4 bytes");

struct d3d12_bview_map_slot {
   struct d3d12_device *dev;
   LONG logged;
};

static struct d3d12_bview_map_slot d3d12_bview_map_slots[D3D12_BVIEW_MAP_SLOTS];
static SRWLOCK d3d12_bview_map_lock = SRWLOCK_INIT;

static const struct d3d12_arch_funcs *
d3d12_bview_arch(struct d3d12_device *dev)
{
   if (dev == NULL)
      return NULL;
   return dev->arch_funcs;
}

static void
d3d12_bview_commit(struct d3d12_descriptor_heap *heap, uint32_t index,
                   const void *hw, const void *aux,
                   const struct d3d12_descriptor_view *view)
{
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];

   memset(payload, 0, sizeof(payload));
   if (hw != NULL)
      memcpy(payload, hw, D3D12_DESCRIPTOR_HW_BYTES);
   if (aux != NULL)
      memcpy(payload + D3D12_DESCRIPTOR_AUX_OFFSET, aux,
             D3D12_DESCRIPTOR_AUX_BYTES);
   if (d3d12_descriptor_write(heap, index, payload))
      (void)d3d12_descriptor_view_write(heap, index, view);
}

/* 填 16 字节的视图参数。元素字节数按 16 位存放，首元素按 32 位存放；结构化
 * 缓冲的步长上限是 2048 [SDK: um/d3d12.h]，常规视图的两个取值都放得下。
 * 放不下时视图参数写成空并写原因：硬件描述符仍按原值写入。 */
static void
d3d12_bview_view_params(const char *entry, struct d3d12_descriptor_heap *heap,
                        uint32_t index, const struct d3d12_resource *resource,
                        struct d3d12_descriptor_view *view, unsigned format,
                        uint8_t kind, unsigned flags, unsigned element_bytes,
                        uint64_t first, unsigned count)
{
   d3d12_descriptor_view_empty(view);
   if (element_bytes > UINT16_MAX || first > UINT32_MAX) {
      d3d12_log_once(entry, "view params range",
                     "%s: descriptor heap %p index %u resource %p element "
                     "bytes=%u FirstElement=%llu does not fit in the 16-bit "
                     "element length and the 32-bit first element of the view "
                     "parameters, the view parameters are left empty",
                     entry, (void *)heap, index, (const void *)resource,
                     element_bytes, (unsigned long long)first);
      return;
   }
   view->format = format;
   view->kind = kind;
   view->flags = (uint8_t)flags;
   view->element_bytes = (uint16_t)element_bytes;
   view->first_element = (uint32_t)first;
   view->element_count = count;
}

static void
d3d12_bview_write_null(const struct d3d12_arch_funcs *arch,
                       struct d3d12_descriptor_heap *heap, uint32_t index)
{
   uint8_t hw[D3D12_DESCRIPTOR_HW_BYTES];

   memset(hw, 0, sizeof(hw));
   if (arch != NULL && arch->pack_null != NULL)
      arch->pack_null(hw);
   d3d12_bview_commit(heap, index, hw, NULL, NULL);
}

/* 加速结构 SRV：硬件描述符一律写空描述符，Location 写进辅助 16～23 字节
 * （与 UAV 计数器地址同一格；加速结构 SRV 没有计数器）。地址 0 是空 SRV，
 * 照写 0，着色器入口判空。不指向资源，视图参数写成空。 */
static void
d3d12_bview_write_rtas(const struct d3d12_arch_funcs *arch,
                       struct d3d12_descriptor_heap *heap, uint32_t index,
                       uint64_t location)
{
   uint8_t hw[D3D12_DESCRIPTOR_HW_BYTES];
   uint8_t aux[D3D12_DESCRIPTOR_AUX_BYTES];

   memset(hw, 0, sizeof(hw));
   memset(aux, 0, sizeof(aux));
   if (arch != NULL && arch->pack_null != NULL)
      arch->pack_null(hw);
   memcpy(aux + D3D12_DXIL_BINDING_AUX_RTAS_ADDRESS, &location,
          sizeof(location));
   d3d12_bview_commit(heap, index, hw, aux, NULL);
}

/* with_aux 为真时，辅助 0～7 字节是 {0, size}，8～15 字节是 residency
 * （d3d12_bview_buffer_residency 组好的驻留表取值，不是保留资源时为 0）。size 已经不超过 32 位。with_counter 为真
 * 时，辅助 16～23 字节是计数器的 64 位地址。view 是这一条的视图参数，为 NULL
 * 时写成空。 */
static void
d3d12_bview_write_buffer(const struct d3d12_arch_funcs *arch,
                         struct d3d12_descriptor_heap *heap, uint32_t index,
                         uint64_t address, uint32_t size, int with_aux,
                         uint64_t residency, int with_counter,
                         uint64_t counter_address,
                         const struct d3d12_descriptor_view *view)
{
   uint8_t hw[D3D12_DESCRIPTOR_HW_BYTES];
   uint8_t aux[D3D12_DESCRIPTOR_AUX_BYTES];
   uint32_t pair[2];

   memset(hw, 0, sizeof(hw));
   memset(aux, 0, sizeof(aux));
   if (arch != NULL && arch->pack_buffer != NULL)
      arch->pack_buffer(address, size, hw);
   if (with_aux) {
      pair[0] = 0;
      pair[1] = size;
      memcpy(aux + D3D12_DXIL_BINDING_AUX_RAW_OFFSET, pair, sizeof(pair));
      memcpy(aux + D3D12_DXIL_BINDING_AUX_RAW_RESIDENCY, &residency,
             sizeof(residency));
   }
   if (with_counter) {
      memcpy(aux + D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS, &counter_address,
             sizeof(counter_address));
   }
   d3d12_bview_commit(heap, index, hw, aux, view);
}

static struct d3d12_descriptor_heap *
d3d12_bview_dest(const char *entry, D3D12DDI_CPU_DESCRIPTOR_HANDLE dest,
                 uint32_t *index)
{
   struct d3d12_descriptor_heap *heap;

   if (dest.ptr == 0) {
      d3d12_log_once(entry, "null dest",
                     "%s: DestDescriptor.ptr=0, the descriptor is not written",
                     entry);
      return NULL;
   }
   heap = d3d12_descriptor_heap_from_cpu_handle(
      dest, D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, index);
   if (heap == NULL) {
      d3d12_log_once(entry, "dest heap",
                     "%s: DestDescriptor.ptr=%p is not in a CBV_SRV_UAV heap, "
                     "the descriptor is not written",
                     entry, (void *)(uintptr_t)dest.ptr);
      return NULL;
   }
   return heap;
}

static int
d3d12_bview_device(const char *entry, D3D12DDI_HDEVICE hDevice,
                   struct d3d12_device **out)
{
   if (hDevice.pDrvPrivate == NULL) {
      d3d12_log_once(entry, "null device",
                     "%s: hDevice is NULL, the descriptor is not written",
                     entry);
      return 0;
   }
   *out = (struct d3d12_device *)hDevice.pDrvPrivate;
   return 1;
}

/* 缺省映射不写。其余取值每台设备写一行，调用方继续按其余字段建视图。槽位按
 * 设备对象地址区分。表满时改由日志模块按进程记一次，避免同一行重复重复行占满。 */
static void
d3d12_bview_note_mapping(struct d3d12_device *dev, unsigned mapping)
{
   int i;
   int free_slot = -1;

   if (mapping == D3D12DDI_DEFAULT_SHADER_4_COMPONENT_MAPPING)
      return;

   AcquireSRWLockExclusive(&d3d12_bview_map_lock);
   for (i = 0; i < D3D12_BVIEW_MAP_SLOTS; i++) {
      if (d3d12_bview_map_slots[i].dev == dev) {
         if (d3d12_bview_map_slots[i].logged) {
            ReleaseSRWLockExclusive(&d3d12_bview_map_lock);
            return;
         }
         d3d12_bview_map_slots[i].logged = 1;
         ReleaseSRWLockExclusive(&d3d12_bview_map_lock);
         d3d12_log("pfnCreateShaderResourceView: device %p "
                   "Shader4ComponentMapping=0x%x is not 0x1688, ignored",
                   (void *)dev, mapping);
         return;
      }
      if (free_slot < 0 && d3d12_bview_map_slots[i].dev == NULL)
         free_slot = i;
   }
   if (free_slot >= 0) {
      d3d12_bview_map_slots[free_slot].dev = dev;
      d3d12_bview_map_slots[free_slot].logged = 1;
      ReleaseSRWLockExclusive(&d3d12_bview_map_lock);
      d3d12_log("pfnCreateShaderResourceView: device %p "
                "Shader4ComponentMapping=0x%x is not 0x1688, ignored",
                (void *)dev, mapping);
      return;
   }
   ReleaseSRWLockExclusive(&d3d12_bview_map_lock);
   d3d12_log_once("pfnCreateShaderResourceView", "mapping table",
                  "pfnCreateShaderResourceView: device %p "
                  "Shader4ComponentMapping=0x%x is not 0x1688, ignored",
                  (void *)dev, mapping);
}

static const char *
d3d12_bview_dimension_key(unsigned dimension)
{
   switch (dimension) {
   case 0:
      return "dimension 0";
   case D3D12DDI_RD_TEXTURE1D:
      return "dimension texture1d";
   case D3D12DDI_RD_TEXTURE2D:
      return "dimension texture2d";
   case D3D12DDI_RD_TEXTURE3D:
      return "dimension texture3d";
   case D3D12DDI_RD_TEXTURECUBE:
      return "dimension texturecube";
   case D3D12DDI_RD_RAYTRACING_ACCELERATION_STRUCTURE_0042:
      return "dimension acceleration";
   default:
      return "dimension other";
   }
}

static const char *
d3d12_bview_dimension_phrase(unsigned dimension)
{
   if (dimension >= (unsigned)D3D12DDI_RD_TEXTURE1D &&
       dimension <= (unsigned)D3D12DDI_RD_TEXTURECUBE)
      return "is a texture";
   if (dimension ==
       (unsigned)D3D12DDI_RD_RAYTRACING_ACCELERATION_STRUCTURE_0042)
      return "is an acceleration structure";
   return "is not BUFFER (1)";
}

static void
d3d12_bview_reject_dimension(const char *entry,
                             const struct d3d12_arch_funcs *arch,
                             struct d3d12_descriptor_heap *heap,
                             uint32_t index, unsigned dimension)
{
   d3d12_log_once(entry, d3d12_bview_dimension_key(dimension),
                  "%s: descriptor heap %p index %u ResourceDimension=%u %s, "
                  "the descriptor is null",
                  entry, (void *)heap, index, dimension,
                  d3d12_bview_dimension_phrase(dimension));
   d3d12_bview_write_null(arch, heap, index);
}

static int
d3d12_bview_mul(uint64_t a, uint64_t b, uint64_t *out)
{
   if (b != 0 && a > UINT64_MAX / b)
      return 0;
   *out = a * b;
   return 1;
}

/* 缓冲视图在驻留表那 8 字节里的取值：视图起点 view_start（字节，FirstElement × 元素
 * 字节数）对 65536 的余数、所在块号与表地址（d3d12_tile_residency_buffer_aux；不是
 * 保留资源时为 0）。起点块号不小于 2^24（起点不小于 1 TiB）或表地址放不进 24 位时
 * 写出原因、回假，调用方写空描述符；表地址的两项建表时已核对过，这里只是作为最后的处理。 */
static bool
d3d12_bview_buffer_residency(const char *entry,
                             struct d3d12_descriptor_heap *heap, uint32_t index,
                             const struct d3d12_resource *resource,
                             uint64_t view_start, uint64_t *out)
{
   uint64_t address = d3d12_reserved_residency_address(resource);

   if (d3d12_tile_residency_buffer_aux(address, view_start, out))
      return true;
   d3d12_log_once(entry, "buffer residency aux",
                  "%s: descriptor heap %p index %u resource %p: the reserved "
                  "buffer view cannot carry its residency table: table address "
                  "0x%016llx (low 16 bits must be 0, must be below 0x%016llx), "
                  "view start %llu bytes is in tile %llu (must be below %u), "
                  "the descriptor is null",
                  entry, (void *)heap, index, (const void *)resource,
                  (unsigned long long)address,
                  (unsigned long long)D3D12_TILE_RESIDENCY_ADDRESS_LIMIT,
                  (unsigned long long)view_start,
                  (unsigned long long)(view_start /
                                       D3D12_TILE_RESIDENCY_BUFFER_TILE_BYTES),
                  D3D12_TILE_RESIDENCY_BUFFER_AUX_TILE_MASK + 1u);
   return false;
}

/* 资源须已建成且是缓冲。宽度用描述里的 Width，不含分配按 64 KiB 补上的尾部。 */
static const struct d3d12_resource *
d3d12_bview_buffer(const char *entry, struct d3d12_descriptor_heap *heap,
                   uint32_t index, D3D12DDI_HRESOURCE handle, uint64_t *width,
                   uint64_t *address)
{
   const struct d3d12_resource *resource = handle.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;

   if (!d3d12_resource_is_created(resource)) {
      d3d12_log_once(entry, "resource",
                     "%s: descriptor heap %p index %u resource %p is not a "
                     "created buffer, the descriptor is null",
                     entry, (void *)heap, index, (void *)resource);
      return NULL;
   }
   desc = d3d12_resource_desc(resource);
   if (desc == NULL || desc->ResourceType != D3D12DDI_RT_BUFFER) {
      d3d12_log_once(entry, "resource type",
                     "%s: descriptor heap %p index %u resource %p "
                     "ResourceType=%u is not BUFFER, the descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     desc == NULL ? 0u : (unsigned)desc->ResourceType);
      return NULL;
   }
   *width = desc->Width;
   *address = d3d12_resource_address(resource);
   return resource;
}

static void
d3d12_bview_write_elements(const char *entry,
                           const struct d3d12_arch_funcs *arch,
                           struct d3d12_descriptor_heap *heap, uint32_t index,
                           const struct d3d12_resource *resource,
                           uint64_t base, uint64_t width, uint64_t first,
                           unsigned elements, unsigned element_bytes,
                           unsigned format, uint8_t kind, unsigned flags,
                           int with_counter, uint64_t counter_address)
{
   struct d3d12_descriptor_view view;
   uint64_t offset;
   uint64_t bytes;
   uint64_t address;
   uint64_t residency;

   if (arch == NULL || arch->pack_buffer == NULL) {
      d3d12_log_once(entry, "arch",
                     "%s: descriptor heap %p index %u has no buffer "
                     "descriptor encoder, the descriptor is null",
                     entry, (void *)heap, index);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if (!d3d12_bview_mul(first, element_bytes, &offset) ||
       !d3d12_bview_mul(elements, element_bytes, &bytes) ||
       offset > UINT64_MAX - base) {
      d3d12_log_once(entry, "overflow",
                     "%s: descriptor heap %p index %u resource %p "
                     "FirstElement=%llu NumElements=%u element=%u overflows, "
                     "the descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned long long)first, elements, element_bytes);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if (offset > width || bytes > width - offset) {
      d3d12_log_once(entry, "bounds",
                     "%s: descriptor heap %p index %u resource %p width %llu "
                     "FirstElement=%llu NumElements=%u element=%u offset=%llu "
                     "bytes=%llu exceeds the resource, the descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned long long)width, (unsigned long long)first,
                     elements, element_bytes, (unsigned long long)offset,
                     (unsigned long long)bytes);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if (bytes > UINT32_MAX) {
      d3d12_log_once(entry, "size32",
                     "%s: descriptor heap %p index %u resource %p bytes=%llu "
                     "does not fit in a 32-bit buffer descriptor, the "
                     "descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned long long)bytes);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   /* 视图起点是 offset（FirstElement × 元素字节数）。 */
   if (!d3d12_bview_buffer_residency(entry, heap, index, resource, offset,
                                     &residency)) {
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   address = base + offset;
   d3d12_bview_view_params(entry, heap, index, resource, &view, format, kind,
                           flags, element_bytes, first, elements);
   d3d12_bview_write_buffer(arch, heap, index, address, (uint32_t)bytes, 1,
                            residency, with_counter, counter_address, &view);
}

static unsigned
d3d12_bview_gcd(unsigned a, unsigned b)
{
   while (b != 0) {
      unsigned t = a % b;

      a = b;
      b = t;
   }
   return a;
}

/* 类型化缓冲的基址按 64 字节对齐。硬件描述符从对齐后的地址起，元素个数是
 * e + NumElements。辅助 8～15 字节另记 e 与 NumElements，着色器用 e 跳过
 * 为了对齐而多包含的元素；0～7 字节是 residency（d3d12_bview_buffer_residency
 * 组好的驻留表取值，不是保留资源时为 0）。 */
static void
d3d12_bview_emit_texel(const struct d3d12_arch_funcs *arch,
                       struct d3d12_descriptor_heap *heap, uint32_t index,
                       unsigned pipe_format, uint64_t address,
                       uint32_t packed_elements, uint32_t element_offset,
                       uint32_t num_elements, uint64_t residency,
                       int with_counter, uint64_t counter_address,
                       const struct d3d12_descriptor_view *view)
{
   uint8_t hw[D3D12_DESCRIPTOR_HW_BYTES];
   uint8_t aux[D3D12_DESCRIPTOR_AUX_BYTES];
   uint32_t pair[2];

   memset(hw, 0, sizeof(hw));
   memset(aux, 0, sizeof(aux));
   arch->pack_texel_buffer(pipe_format, address, packed_elements, hw);
   pair[0] = element_offset;
   pair[1] = num_elements;
   memcpy(aux + D3D12_DXIL_BINDING_AUX_TYPED_OFFSET, pair, sizeof(pair));
   memcpy(aux + D3D12_DXIL_BINDING_AUX_TYPED_RESIDENCY, &residency,
          sizeof(residency));
   if (with_counter) {
      memcpy(aux + D3D12_DXIL_BINDING_AUX_COUNTER_ADDRESS, &counter_address,
             sizeof(counter_address));
   }
   d3d12_bview_commit(heap, index, hw, aux, view);
}

static void
d3d12_bview_write_typed(const char *entry, const struct d3d12_arch_funcs *arch,
                        struct d3d12_descriptor_heap *heap, uint32_t index,
                        const struct d3d12_resource *resource, uint64_t base,
                        uint64_t width, unsigned format, uint64_t first,
                        unsigned elements, unsigned stride, unsigned flags,
                        int with_counter, uint64_t counter_address, int uav)
{
   struct d3d12_descriptor_view view;
   enum pipe_format pipe = d3d12_format_to_pipe((DXGI_FORMAT)format);
   unsigned element_bytes = d3d12_format_element_bytes((DXGI_FORMAT)format);
   unsigned div;
   uint32_t k;
   uint32_t element_offset;
   uint64_t offset;
   uint64_t bytes;
   uint64_t aligned_elems;
   uint64_t aligned_bytes;
   uint64_t packed_elems;
   uint64_t packed_bytes;
   uint64_t residency;

   if (arch == NULL || arch->pack_texel_buffer == NULL ||
       arch->texel_buffer_format_supported == NULL) {
      d3d12_log_once(entry, "texel arch",
                     "%s: descriptor heap %p index %u resource %p format %u "
                     "has no texel buffer descriptor encoder, the descriptor "
                     "is null",
                     entry, (void *)heap, index, (void *)resource, format);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if (element_bytes == 0 || pipe == PIPE_FORMAT_NONE ||
       !arch->texel_buffer_format_supported((unsigned)pipe)) {
      d3d12_log_once(entry, "typed format",
                     "%s: descriptor heap %p index %u resource %p format %u "
                     "stride %u flags 0x%x pipe %u element %u is not a "
                     "supported typed buffer format, the descriptor is null",
                     entry, (void *)heap, index, (void *)resource, format,
                     stride, flags, (unsigned)pipe, element_bytes);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   div = d3d12_bview_gcd(element_bytes, D3D12_BVIEW_TEXEL_ALIGN);
   k = D3D12_BVIEW_TEXEL_ALIGN / div;
   element_offset = (uint32_t)(first % k);
   if (!d3d12_bview_mul(first, element_bytes, &offset) ||
       !d3d12_bview_mul(elements, element_bytes, &bytes) ||
       offset > UINT64_MAX - base) {
      d3d12_log_once(entry, "overflow",
                     "%s: descriptor heap %p index %u resource %p "
                     "FirstElement=%llu NumElements=%u element=%u overflows, "
                     "the descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned long long)first, elements, element_bytes);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if (offset > width || bytes > width - offset) {
      d3d12_log_once(entry, "bounds",
                     "%s: descriptor heap %p index %u resource %p width %llu "
                     "FirstElement=%llu NumElements=%u element=%u offset=%llu "
                     "bytes=%llu exceeds the resource, the descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned long long)width, (unsigned long long)first,
                     elements, element_bytes, (unsigned long long)offset,
                     (unsigned long long)bytes);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   packed_elems = (uint64_t)element_offset + elements;
   packed_bytes = 0;
   if (packed_elems > UINT32_MAX ||
       !d3d12_bview_mul(packed_elems, element_bytes, &packed_bytes)) {
      d3d12_log_once(entry, "overflow",
                     "%s: descriptor heap %p index %u resource %p "
                     "FirstElement=%llu NumElements=%u element=%u overflows, "
                     "the descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned long long)first, elements, element_bytes);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if (packed_bytes > UINT32_MAX) {
      d3d12_log_once(entry, "size32",
                     "%s: descriptor heap %p index %u resource %p bytes=%llu "
                     "does not fit in a 32-bit buffer descriptor, the "
                     "descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned long long)packed_bytes);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   aligned_elems = first - element_offset;
   if (!d3d12_bview_mul(aligned_elems, element_bytes, &aligned_bytes) ||
       aligned_bytes > UINT64_MAX - base) {
      d3d12_log_once(entry, "overflow",
                     "%s: descriptor heap %p index %u resource %p "
                     "FirstElement=%llu NumElements=%u element=%u overflows, "
                     "the descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned long long)first, elements, element_bytes);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   /* 视图起点是 offset（FirstElement × 格式字节数），不是退到 64 字节边界的基址。 */
   if (!d3d12_bview_buffer_residency(entry, heap, index, resource, offset,
                                     &residency)) {
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   d3d12_bview_view_params(entry, heap, index, resource, &view, format,
                           uav ? D3D12_DESCRIPTOR_VIEW_UAV_TYPED
                               : D3D12_DESCRIPTOR_VIEW_SRV_TYPED,
                           flags, element_bytes, first, elements);
   d3d12_bview_emit_texel(arch, heap, index, (unsigned)pipe,
                          base + aligned_bytes, (uint32_t)packed_elems,
                          element_offset, elements, residency, with_counter,
                          counter_address, &view);
}

/* 先看未知标志位，再区分原始、结构化与类型化。 */
static void
d3d12_bview_classify(const char *entry, const struct d3d12_arch_funcs *arch,
                     struct d3d12_descriptor_heap *heap, uint32_t index,
                     D3D12DDI_HRESOURCE resource_handle, unsigned format,
                     uint64_t first, unsigned elements, unsigned stride,
                     unsigned flags, int with_counter,
                     uint64_t counter_address, int uav)
{
   const struct d3d12_resource *resource;
   uint64_t width;
   uint64_t base;
   unsigned element_bytes;
   uint8_t kind;
   unsigned view_flags = 0;

   resource = d3d12_bview_buffer(entry, heap, index, resource_handle, &width,
                                 &base);
   if (resource == NULL) {
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if ((flags & ~1u) != 0) {
      d3d12_log_once(entry, "flags",
                     "%s: descriptor heap %p index %u resource %p format %u "
                     "stride %u flags 0x%x has bits other than RAW (1), the "
                     "descriptor is null",
                     entry, (void *)heap, index, (void *)resource, format,
                     stride, flags);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if ((flags & 1u) != 0) {
      if (format != (unsigned)DXGI_FORMAT_R32_TYPELESS || stride != 0) {
         d3d12_log_once(entry, "raw format",
                        "%s: descriptor heap %p index %u resource %p format %u "
                        "stride %u flags 0x%x is not a raw buffer view "
                        "(format must be R32_TYPELESS and stride 0), the "
                        "descriptor is null",
                        entry, (void *)heap, index, (void *)resource, format,
                        stride, flags);
         d3d12_bview_write_null(arch, heap, index);
         return;
      }
      element_bytes = D3D12_BVIEW_RAW_ELEMENT_BYTES;
      kind = uav ? D3D12_DESCRIPTOR_VIEW_UAV_RAW
                 : D3D12_DESCRIPTOR_VIEW_SRV_RAW;
      view_flags = flags & 1u;
   } else if (stride != 0) {
      if (format != (unsigned)DXGI_FORMAT_UNKNOWN) {
         d3d12_log_once(entry, "structured format",
                        "%s: descriptor heap %p index %u resource %p format %u "
                        "stride %u is not a structured buffer view (format "
                        "must be UNKNOWN), the descriptor is null",
                        entry, (void *)heap, index, (void *)resource, format,
                        stride);
         d3d12_bview_write_null(arch, heap, index);
         return;
      }
      element_bytes = stride;
      kind = uav ? D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED
                 : D3D12_DESCRIPTOR_VIEW_SRV_STRUCTURED;
   } else if (format != (unsigned)DXGI_FORMAT_UNKNOWN) {
      d3d12_bview_write_typed(entry, arch, heap, index, resource, base, width,
                              format, first, elements, stride, flags,
                              with_counter, counter_address, uav);
      return;
   } else {
      d3d12_log_once(entry, "combination",
                     "%s: descriptor heap %p index %u resource %p format %u "
                     "stride %u flags 0x%x is not a raw or structured buffer "
                     "view, the descriptor is null",
                     entry, (void *)heap, index, (void *)resource, format,
                     stride, flags);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   d3d12_bview_write_elements(entry, arch, heap, index, resource, base, width,
                              first, elements, element_bytes, format, kind,
                              view_flags, with_counter, counter_address);
}

void APIENTRY
d3d12_constant_buffer_view_create(
   D3D12DDI_HDEVICE hDevice, const D3D12DDI_CONSTANT_BUFFER_VIEW_DESC *desc,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
   const char *entry = "pfnCreateConstantBufferView";
   struct d3d12_device *dev;
   struct d3d12_descriptor_heap *heap;
   const struct d3d12_arch_funcs *arch;
   uint32_t index = 0;

   if (!d3d12_bview_device(entry, hDevice, &dev))
      return;
   if (desc == NULL) {
      d3d12_log_once(entry, "null desc",
                     "%s: desc is NULL, DestDescriptor.ptr=%p, the descriptor "
                     "is not written",
                     entry, (void *)(uintptr_t)dest.ptr);
      return;
   }
   heap = d3d12_bview_dest(entry, dest, &index);
   if (heap == NULL)
      return;
   arch = d3d12_bview_arch(dev);

   /* 地址 0 是空常量缓冲，字节数不再检查。 */
   if (desc->BufferLocation == 0) {
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if ((desc->BufferLocation % D3D12_BVIEW_CBV_ALIGN) != 0) {
      d3d12_log_once(entry, "location",
                     "%s: descriptor heap %p index %u BufferLocation=0x%llx "
                     "is not a multiple of 256, the descriptor is null",
                     entry, (void *)heap, index,
                     (unsigned long long)desc->BufferLocation);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if (desc->SizeInBytes == 0) {
      d3d12_log_once(entry, "size zero",
                     "%s: descriptor heap %p index %u BufferLocation=0x%llx "
                     "SizeInBytes=0, the descriptor is null",
                     entry, (void *)heap, index,
                     (unsigned long long)desc->BufferLocation);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if ((desc->SizeInBytes % D3D12_BVIEW_CBV_ALIGN) != 0) {
      d3d12_log_once(entry, "size align",
                     "%s: descriptor heap %p index %u BufferLocation=0x%llx "
                     "SizeInBytes=%u is not a multiple of 256, the descriptor "
                     "is null",
                     entry, (void *)heap, index,
                     (unsigned long long)desc->BufferLocation,
                     desc->SizeInBytes);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if (desc->SizeInBytes > D3D12_BVIEW_CBV_MAX_BYTES) {
      d3d12_log_once(entry, "size max",
                     "%s: descriptor heap %p index %u BufferLocation=0x%llx "
                     "SizeInBytes=%u exceeds 65536, the descriptor is null",
                     entry, (void *)heap, index,
                     (unsigned long long)desc->BufferLocation,
                     desc->SizeInBytes);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if (arch == NULL || arch->pack_buffer == NULL) {
      d3d12_log_once(entry, "arch",
                     "%s: descriptor heap %p index %u has no buffer "
                     "descriptor encoder, the descriptor is null",
                     entry, (void *)heap, index);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   {
      /* CBV 按 1 字节一个元素记，元素个数就是 SizeInBytes。 */
      struct d3d12_descriptor_view view;

      d3d12_bview_view_params(entry, heap, index, NULL, &view,
                              (unsigned)DXGI_FORMAT_UNKNOWN,
                              D3D12_DESCRIPTOR_VIEW_CBV, 0, 1, 0,
                              desc->SizeInBytes);
      d3d12_bview_write_buffer(arch, heap, index, desc->BufferLocation,
                               desc->SizeInBytes, 0, 0u, 0, 0, &view);
   }
}

/* 计数器是 4 字节。偏移须是 4096 的倍数，并且这 4 字节落在计数器资源的
 * Width 内。不满足时返回 0，调用方把整条描述符写成空。 */
static int
d3d12_bview_counter_address(const char *entry,
                            struct d3d12_descriptor_heap *heap, uint32_t index,
                            D3D12DDI_HRESOURCE counter, uint64_t offset,
                            uint64_t *address_out)
{
   const struct d3d12_resource *resource = counter.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;
   uint64_t width;
   uint64_t base;

   if (!d3d12_resource_is_created(resource)) {
      d3d12_log_once(entry, "counter resource",
                     "%s: descriptor heap %p index %u counter %p is not a "
                     "created buffer, the descriptor is null",
                     entry, (void *)heap, index, (void *)resource);
      return 0;
   }
   desc = d3d12_resource_desc(resource);
   if (desc == NULL || desc->ResourceType != D3D12DDI_RT_BUFFER) {
      d3d12_log_once(entry, "counter type",
                     "%s: descriptor heap %p index %u counter %p "
                     "ResourceType=%u is not BUFFER, the descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     desc == NULL ? 0u : (unsigned)desc->ResourceType);
      return 0;
   }
   if ((offset % D3D12_BVIEW_COUNTER_ALIGN) != 0) {
      d3d12_log_once(entry, "counter align",
                     "%s: descriptor heap %p index %u counter %p "
                     "CounterOffsetInBytes=%llu is not a multiple of 4096, "
                     "the descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned long long)offset);
      return 0;
   }
   width = desc->Width;
   if (width < D3D12_BVIEW_COUNTER_BYTES ||
       offset > width - D3D12_BVIEW_COUNTER_BYTES) {
      d3d12_log_once(entry, "counter bounds",
                     "%s: descriptor heap %p index %u counter %p width %llu "
                     "CounterOffsetInBytes=%llu offset+4 exceeds the counter "
                     "resource, the descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned long long)width, (unsigned long long)offset);
      return 0;
   }
   base = d3d12_resource_address(resource);
   if (offset > UINT64_MAX - base) {
      d3d12_log_once(entry, "counter overflow",
                     "%s: descriptor heap %p index %u counter %p "
                     "CounterOffsetInBytes=%llu overflows the counter "
                     "address, the descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     (unsigned long long)offset);
      return 0;
   }
   *address_out = base + offset;
   return 1;
}

/* 纹理维度的资源须已经建出且类型是三种纹理之一。缓冲与表外取值拒绝。 */
static struct d3d12_resource *
d3d12_bview_texture_resource(const char *entry,
                             struct d3d12_descriptor_heap *heap, uint32_t index,
                             D3D12DDI_HRESOURCE handle, unsigned dimension,
                             const char *class_name)
{
   struct d3d12_resource *resource = handle.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc;

   if (!d3d12_resource_is_created(resource)) {
      d3d12_log_once(entry, "texture resource",
                     "%s: descriptor heap %p index %u resource %p is not a "
                     "created texture, ResourceDimension=%u (%s view), the "
                     "descriptor is null",
                     entry, (void *)heap, index, (void *)resource, dimension,
                     class_name);
      return NULL;
   }
   desc = d3d12_resource_desc(resource);
   if (desc == NULL ||
       (desc->ResourceType != D3D12DDI_RT_TEXTURE1D &&
        desc->ResourceType != D3D12DDI_RT_TEXTURE2D &&
        desc->ResourceType != D3D12DDI_RT_TEXTURE3D)) {
      d3d12_log_once(entry, "texture resource type",
                     "%s: descriptor heap %p index %u resource %p "
                     "ResourceType=%u is not a texture, ResourceDimension=%u "
                     "(%s view), the descriptor is null",
                     entry, (void *)heap, index, (void *)resource,
                     desc == NULL ? 0u : (unsigned)desc->ResourceType,
                     dimension, class_name);
      return NULL;
   }
   return resource;
}

/* 纹理视图的规则拒绝：写出第一个不合格的字段、原值与原因短语。 */
static void
d3d12_bview_texture_reject(const char *entry,
                           struct d3d12_descriptor_heap *heap, uint32_t index,
                           const void *resource, const char *class_name,
                           const struct d3d12_texture_rules_error *err)
{
   d3d12_log_once(entry, err->reason,
                  "%s: descriptor heap %p index %u resource %p: %s view "
                  "rejected: %s=%llu %s, the descriptor is null",
                  entry, (void *)heap, index, resource, class_name, err->field,
                  err->value, err->reason);
}

/* 纹理视图辅助 0～7 字节的取值：资源的驻留表地址 | 视图起始 mip | 视图起始切片
 * << 4（d3d12_tile_residency_texture_aux；不是保留资源时为 0）。视图参数已按资源
 * 校验过（起始 mip 小于资源级数，至多 14；起始切片小于数组大小，至多 2047），放不
 * 下只可能是参数错误或表地址没有按 64 KiB 对齐：与其它视图参数错误同一处理，写出
 * 原因、回假，调用方写空描述符。 */
static bool
d3d12_bview_texture_aux(const char *entry, struct d3d12_descriptor_heap *heap,
                        uint32_t index, const struct d3d12_resource *resource,
                        const struct d3d12_texture_view_params *key,
                        const char *class_name, uint64_t *out)
{
   uint64_t address = d3d12_reserved_residency_address(resource);

   if (d3d12_tile_residency_texture_aux(address, key->base_mip, key->base_layer,
                                        out))
      return true;
   d3d12_log_once(entry, "texture residency aux",
                  "%s: descriptor heap %p index %u resource %p: the reserved "
                  "texture %s cannot carry its residency table: table address "
                  "0x%016llx (low 16 bits must be 0), first mip %u (at most %u), "
                  "first array slice %u (at most %u), the descriptor is null",
                  entry, (void *)heap, index, (const void *)resource, class_name,
                  (unsigned long long)address, key->base_mip,
                  D3D12_TILE_RESIDENCY_AUX_MIP_MASK, key->base_layer,
                  D3D12_TILE_RESIDENCY_AUX_SLICE_MASK);
   return false;
}

/* 纹理视图的记录：硬件描述符取视类别对应的那一份 32 字节描述，辅助 0～7 字节
 * 是 residency（d3d12_bview_texture_aux 组好的驻留表取值，不是保留资源时为 0），
 * 其余辅助字节为 0（载荷先整体清零），随后单独写 16 字节的视图参数。视图参数里
 * mip 范围放在 element_bytes（低 8 位起点、高 8 位级数），层范围放在
 * first_element 与 element_count。 */
static void
d3d12_bview_write_texture(const char *entry,
                          struct d3d12_descriptor_heap *heap, uint32_t index,
                          uint64_t residency,
                          const struct d3d12_texture_view *texture_view,
                          const struct d3d12_texture_view_params *key, int uav)
{
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];
   struct d3d12_descriptor_view params;

   memset(payload, 0, sizeof(payload));
   memcpy(payload,
          uav ? texture_view->descs.storage : texture_view->descs.texture,
          D3D12_IMAGE_VIEW_DESC_BYTES);
   memcpy(payload + D3D12_DESCRIPTOR_AUX_OFFSET +
             D3D12_DXIL_BINDING_AUX_TEXTURE_RESIDENCY,
          &residency, sizeof(residency));
   if (!d3d12_descriptor_write(heap, index, payload))
      return;

   d3d12_descriptor_view_empty(&params);
   params.format = key->format;
   params.kind = uav ? D3D12_DESCRIPTOR_VIEW_UAV_TEXTURE
                     : D3D12_DESCRIPTOR_VIEW_SRV_TEXTURE;
   params.flags = 0;
   params.element_bytes =
      (uint16_t)((key->base_mip & D3D12_DESCRIPTOR_VIEW_MIP_BASE_MASK) |
                 ((key->mip_count << D3D12_DESCRIPTOR_VIEW_MIP_COUNT_SHIFT) &
                  D3D12_DESCRIPTOR_VIEW_MIP_COUNT_MASK));
   params.first_element = key->base_layer;
   params.element_count = key->layer_count;
   (void)d3d12_descriptor_view_write(heap, index, &params);

   d3d12_log_verbose("%s: descriptor heap %p index %u: texture %s view "
                     "written: format %u, dimension %u, mips %u+%u, layers "
                     "%u+%u, plane %u, view %p",
                     entry, (void *)heap, index, uav ? "uav" : "srv",
                     key->format, key->dimension, key->base_mip, key->mip_count,
                     key->base_layer, key->layer_count, key->plane,
                     texture_view->view);
}

/* SRV 的纹理维度：换算视图参数、取视图（没有时建出）、写记录。空资源的
 * 视图写空描述符，不写原因。 */
static void
d3d12_bview_texture_srv(const char *entry, struct d3d12_device *dev,
                        struct d3d12_descriptor_heap *heap, uint32_t index,
                        const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *desc)
{
   struct d3d12_resource *resource;
   struct d3d12_texture_view_params key;
   struct d3d12_texture_rules_error err;
   struct d3d12_image_view_params image_params;
   struct d3d12_texture_view view;
   uint64_t residency = 0u;

   if (desc->hDrvResource.pDrvPrivate == NULL) {
      d3d12_bview_write_null(d3d12_bview_arch(dev), heap, index);
      return;
   }
   resource = d3d12_bview_texture_resource(entry, heap, index,
                                           desc->hDrvResource,
                                           (unsigned)desc->ResourceDimension,
                                           "SRV");
   if (resource == NULL) {
      d3d12_bview_write_null(d3d12_bview_arch(dev), heap, index);
      return;
   }
   memset(&err, 0, sizeof(err));
   if (!d3d12_texture_view_srv_params(desc, d3d12_resource_desc(resource), &key,
                                      &err)) {
      d3d12_bview_texture_reject(entry, heap, index, resource, "SRV", &err);
      d3d12_bview_write_null(d3d12_bview_arch(dev), heap, index);
      return;
   }
   if (!d3d12_texture_view_image_params(&key, resource, &image_params)) {
      d3d12_bview_write_null(d3d12_bview_arch(dev), heap, index);
      return;
   }
   if (!d3d12_bview_texture_aux(entry, heap, index, resource, &key, "SRV",
                                &residency)) {
      d3d12_bview_write_null(d3d12_bview_arch(dev), heap, index);
      return;
   }
   if (!d3d12_texture_view_get(dev, &resource->texture.views, &key,
                               &image_params, &view)) {
      d3d12_bview_write_null(d3d12_bview_arch(dev), heap, index);
      return;
   }
   d3d12_bview_write_texture(entry, heap, index, residency, &view, &key, 0);
}

/* UAV 的纹理维度。纹理 UAV 不读计数器：DDI 的计数器字段与纹理维度的 mip 与
 * 层起点共用一段内存，带计数器的纹理 UAV 由运行时拒绝。 */
static void
d3d12_bview_texture_uav(const char *entry, struct d3d12_device *dev,
                        struct d3d12_descriptor_heap *heap, uint32_t index,
                        const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *desc)
{
   struct d3d12_resource *resource;
   struct d3d12_texture_view_params key;
   struct d3d12_texture_rules_error err;
   struct d3d12_image_view_params image_params;
   struct d3d12_texture_view view;
   uint64_t residency = 0u;

   if (desc->hDrvResource.pDrvPrivate == NULL) {
      d3d12_bview_write_null(d3d12_bview_arch(dev), heap, index);
      return;
   }
   resource = d3d12_bview_texture_resource(entry, heap, index,
                                           desc->hDrvResource,
                                           (unsigned)desc->ResourceDimension,
                                           "UAV");
   if (resource == NULL) {
      d3d12_bview_write_null(d3d12_bview_arch(dev), heap, index);
      return;
   }
   memset(&err, 0, sizeof(err));
   if (!d3d12_texture_view_uav_params(desc, d3d12_resource_desc(resource), &key,
                                      &err)) {
      d3d12_bview_texture_reject(entry, heap, index, resource, "UAV", &err);
      d3d12_bview_write_null(d3d12_bview_arch(dev), heap, index);
      return;
   }
   if (!d3d12_texture_view_image_params(&key, resource, &image_params)) {
      d3d12_bview_write_null(d3d12_bview_arch(dev), heap, index);
      return;
   }
   if (!d3d12_bview_texture_aux(entry, heap, index, resource, &key, "UAV",
                                &residency)) {
      d3d12_bview_write_null(d3d12_bview_arch(dev), heap, index);
      return;
   }
   if (!d3d12_texture_view_get(dev, &resource->texture.views, &key,
                               &image_params, &view)) {
      d3d12_bview_write_null(d3d12_bview_arch(dev), heap, index);
      return;
   }
   d3d12_bview_write_texture(entry, heap, index, residency, &view, &key, 1);
}

/* SRV 的加速结构维度：联合体不是缓冲，只读 Location。地址 0 写 0（空 SRV），
 * 非 0 不是 256 字节对齐时写空描述符并写出原因。不读资源句柄：加速结构 SRV
 * 不带资源，只有一份裸地址（vkd3d-proton 同样只取 Location，写进辅助缓冲里
 * 的裸地址 [参考: ext-src\vkd3d-proton\libs\vkd3d\resource.c:6690-6720]）。 */
static void
d3d12_bview_rtas_srv(const char *entry, struct d3d12_device *dev,
                     struct d3d12_descriptor_heap *heap, uint32_t index,
                     const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *desc)
{
   const struct d3d12_arch_funcs *arch = d3d12_bview_arch(dev);
   uint64_t location = desc->RaytracingAccelerationStructure.Location;

   if (location != 0 && (location % D3D12_BVIEW_RTAS_ALIGN) != 0) {
      d3d12_log_once(entry, "rtas align",
                     "%s: descriptor heap %p index %u "
                     "RaytracingAccelerationStructure.Location=0x%016llx is "
                     "not 256-byte aligned, the descriptor is null",
                     entry, (void *)heap, index, (unsigned long long)location);
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   d3d12_bview_write_rtas(arch, heap, index, location);
}

/* 调用方已经确认维度是 BUFFER，这里才读缓冲那一支联合体。 */
static void
d3d12_bview_srv_uav(const char *entry, struct d3d12_device *dev,
                    struct d3d12_descriptor_heap *heap, uint32_t index,
                    D3D12DDI_HRESOURCE resource, D3D12DDI_HRESOURCE counter,
                    unsigned format, uint64_t first, unsigned elements,
                    unsigned stride, unsigned flags, uint64_t counter_offset,
                    int uav)
{
   const struct d3d12_arch_funcs *arch = d3d12_bview_arch(dev);
   int with_counter = 0;
   uint64_t counter_address = 0;

   /* 空视图不写原因。计数器留在资源非空时再看，避免空视图带出拒绝行。 */
   if (resource.pDrvPrivate == NULL) {
      d3d12_bview_write_null(arch, heap, index);
      return;
   }
   if (counter.pDrvPrivate != NULL) {
      if (!d3d12_bview_counter_address(entry, heap, index, counter,
                                       counter_offset, &counter_address)) {
         d3d12_bview_write_null(arch, heap, index);
         return;
      }
      with_counter = 1;
   }
   d3d12_bview_classify(entry, arch, heap, index, resource, format, first,
                        elements, stride, flags, with_counter,
                        counter_address, uav);
}

void APIENTRY
d3d12_shader_resource_view_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *desc,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
   const char *entry = "pfnCreateShaderResourceView";
   struct d3d12_device *dev;
   struct d3d12_descriptor_heap *heap;
   D3D12DDI_HRESOURCE counter;
   uint32_t index = 0;

   if (!d3d12_bview_device(entry, hDevice, &dev))
      return;
   if (desc == NULL) {
      d3d12_log_once(entry, "null desc",
                     "%s: desc is NULL, DestDescriptor.ptr=%p, the descriptor "
                     "is not written",
                     entry, (void *)(uintptr_t)dest.ptr);
      return;
   }
   heap = d3d12_bview_dest(entry, dest, &index);
   if (heap == NULL)
      return;
   /* 纹理与加速结构的联合体不是缓冲。纹理维度交给视图缓存，加速结构维度只读
    * Location，其余先按维度拒绝，再读 Buffer。 */
   if ((unsigned)desc->ResourceDimension >=
          (unsigned)D3D12DDI_RD_TEXTURE1D &&
       (unsigned)desc->ResourceDimension <=
          (unsigned)D3D12DDI_RD_TEXTURECUBE) {
      d3d12_bview_texture_srv(entry, dev, heap, index, desc);
      return;
   }
   if ((unsigned)desc->ResourceDimension ==
       (unsigned)D3D12DDI_RD_RAYTRACING_ACCELERATION_STRUCTURE_0042) {
      d3d12_bview_rtas_srv(entry, dev, heap, index, desc);
      return;
   }
   if ((unsigned)desc->ResourceDimension != (unsigned)D3D12DDI_RD_BUFFER) {
      d3d12_bview_reject_dimension(entry, d3d12_bview_arch(dev), heap, index,
                                   (unsigned)desc->ResourceDimension);
      return;
   }
   d3d12_bview_note_mapping(dev, desc->Shader4ComponentMapping);
   memset(&counter, 0, sizeof(counter));
   d3d12_bview_srv_uav(entry, dev, heap, index, desc->hDrvResource, counter,
                       (unsigned)desc->Format, desc->Buffer.FirstElement,
                       desc->Buffer.NumElements, desc->Buffer.StructureByteStride,
                       (unsigned)desc->Buffer.Flags, 0, 0);
}

void APIENTRY
d3d12_unordered_access_view_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_UNORDERED_ACCESS_VIEW_0002 *desc,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
   const char *entry = "pfnCreateUnorderedAccessView";
   struct d3d12_device *dev;
   struct d3d12_descriptor_heap *heap;
   uint32_t index = 0;

   if (!d3d12_bview_device(entry, hDevice, &dev))
      return;
   if (desc == NULL) {
      d3d12_log_once(entry, "null desc",
                     "%s: desc is NULL, DestDescriptor.ptr=%p, the descriptor "
                     "is not written",
                     entry, (void *)(uintptr_t)dest.ptr);
      return;
   }
   heap = d3d12_bview_dest(entry, dest, &index);
   if (heap == NULL)
      return;
   if ((unsigned)desc->ResourceDimension >=
          (unsigned)D3D12DDI_RD_TEXTURE1D &&
       (unsigned)desc->ResourceDimension <=
          (unsigned)D3D12DDI_RD_TEXTURECUBE) {
      d3d12_bview_texture_uav(entry, dev, heap, index, desc);
      return;
   }
   if ((unsigned)desc->ResourceDimension != (unsigned)D3D12DDI_RD_BUFFER) {
      d3d12_bview_reject_dimension(entry, d3d12_bview_arch(dev), heap, index,
                                   (unsigned)desc->ResourceDimension);
      return;
   }
   d3d12_bview_srv_uav(entry, dev, heap, index, desc->hDrvResource,
                       desc->Buffer.hDrvCounterResource, (unsigned)desc->Format,
                       desc->Buffer.FirstElement, desc->Buffer.NumElements,
                       desc->Buffer.StructureByteStride,
                       (unsigned)desc->Buffer.Flags,
                       desc->Buffer.CounterOffsetInBytes, 1);
}
