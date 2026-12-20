/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 描述符堆的纯函数（模块文档 rk3588gpu-win/docs/d3d12/binding/descriptor-heaps/）。
 *
 * 建堆参数的校验、记录与视图参数的布局、私有内存字节数、着色器可见堆的分配
 * 布局、CPU 句柄与 GPU 句柄到下标的换算，都不做系统调用、不读模块状态、不写
 * 日志。全部是 static inline。调用方拿 HRESULT 与原因串去建堆或写日志；单测
 * 直接 include 本文件，逐个输入边界取值。
 *
 * 原因串是英文，对象固定为 descriptor heap，并写出字段与取值。参数不合法时
 * HRESULT 为 E_INVALIDARG；私有内存按 64 位相加后放不进 SIZE_T 时为
 * E_OUTOFMEMORY。err 可以为空：只要判定、不取原因的调用方传空。成功时不改 err。
 *
 * 文档：D12-BIND-DHEAP
 */

#ifndef D3D12_DESCRIPTOR_HEAP_RULES_H
#define D3D12_DESCRIPTOR_HEAP_RULES_H

#include "d3d12_bind_layout.h"
#include "d3d12_adapter.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 一条 CPU 侧记录 64 字节。0～31 是硬件描述符，32～55 是辅助数组 32 字节里的
 * 前 24 字节，56～63 是所属堆对象的地址（64 位）。四类堆的增量都是 64。 */
#define D3D12_DESCRIPTOR_RECORD_BYTES 64u
#define D3D12_DESCRIPTOR_INCREMENT_BYTES D3D12_DESCRIPTOR_RECORD_BYTES
#define D3D12_DESCRIPTOR_HW_OFFSET 0u
#define D3D12_DESCRIPTOR_HW_BYTES D3D12_BIND_HW_DESCRIPTOR_BYTES
#define D3D12_DESCRIPTOR_AUX_OFFSET D3D12_DESCRIPTOR_HW_BYTES
#define D3D12_DESCRIPTOR_AUX_BYTES 24u
#define D3D12_DESCRIPTOR_OWNER_OFFSET 56u
#define D3D12_DESCRIPTOR_OWNER_BYTES 8u

/* 每条描述符另有 16 字节的视图参数，放在全部记录之后。视图参数只在 CPU 侧
 * 使用，不写进 GPU 内存，也不改变记录的大小与增量。 */
#define D3D12_DESCRIPTOR_VIEW_BYTES 16u

/* 视图类别。NONE 表示这一条没有写过视图，或者写的是空视图。原始、结构化与
 * 类型化各自再分 SRV 与 UAV 两种；SRV_TEXTURE 与 UAV_TEXTURE 是纹理维度的
 * 采样与无序访问视图，字段含义见下面的 struct d3d12_descriptor_view。 */
enum d3d12_descriptor_view_kind {
   D3D12_DESCRIPTOR_VIEW_NONE = 0,
   D3D12_DESCRIPTOR_VIEW_CBV = 1,
   D3D12_DESCRIPTOR_VIEW_SRV_RAW = 2,
   D3D12_DESCRIPTOR_VIEW_SRV_STRUCTURED = 3,
   D3D12_DESCRIPTOR_VIEW_SRV_TYPED = 4,
   D3D12_DESCRIPTOR_VIEW_UAV_RAW = 5,
   D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED = 6,
   D3D12_DESCRIPTOR_VIEW_UAV_TYPED = 7,
   D3D12_DESCRIPTOR_VIEW_SRV_TEXTURE = 8,
   D3D12_DESCRIPTOR_VIEW_UAV_TEXTURE = 9,
};

/* 纹理视图的 mip 范围放在 element_bytes：低 8 位是最细一级（base mip），高 8
 * 位是级数。D3D12 的 mip 链最多 15 级（D3D12_REQ_MIP_LEVELS），两位都放得
 * 下；纹理的层范围放在 first_element 与 element_count（起点与个数）。 */
#define D3D12_DESCRIPTOR_VIEW_MIP_BASE_MASK 0x00FFu
#define D3D12_DESCRIPTOR_VIEW_MIP_COUNT_MASK 0xFF00u
#define D3D12_DESCRIPTOR_VIEW_MIP_COUNT_SHIFT 8u

/* 16 字节的视图参数。字段按 kind 有两种读法：
 *
 *   缓冲（CBV、原始、结构化、类型化）：format 是 DXGI 格式，CBV、原始缓冲与
 *   结构化缓冲为 DXGI_FORMAT_UNKNOWN（0）；flags 是视图标志，目前只有 RAW
 *   （1）；element_bytes 是元素字节数，CBV 按 1 字节一个元素。字节区间是
 *   [first_element × element_bytes,
 *    (first_element + element_count) × element_bytes)，换算按 64 位做。
 *
 *   纹理（SRV_TEXTURE、UAV_TEXTURE）：format 是视图的 DXGI 格式；flags 为
 *   0；element_bytes 是高 8 位 mip 级数与低 8 位 mip 起点；first_element 是
 *   层范围的起点（一维与二维的数组层、立方的面、三维的 z 片）；element_count
 *   是层数。mip 与层的范围与纹理视图的缓存键一致。
 *
 * 空视图的六项全为 0。 */
struct d3d12_descriptor_view {
   uint32_t format;
   uint8_t kind;
   uint8_t flags;
   uint16_t element_bytes;
   uint32_t first_element;
   uint32_t element_count;
};

/* Flags 只收这两位。0 表示两位都没置，仍然是 CPU 侧堆。 */
#define D3D12_DESCRIPTOR_HEAP_FLAG_ACCEPTED                                 \
   ((unsigned)D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE |                   \
    (unsigned)D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)

_Static_assert(D3D12_DESCRIPTOR_RECORD_BYTES == 64, "record is 64 bytes");
_Static_assert(D3D12_DESCRIPTOR_HW_OFFSET == 0, "hw descriptor at offset 0");
_Static_assert(D3D12_DESCRIPTOR_HW_BYTES == 32, "hw descriptor is 32 bytes");
_Static_assert(D3D12_DESCRIPTOR_AUX_OFFSET == 32, "aux prefix at offset 32");
_Static_assert(D3D12_DESCRIPTOR_AUX_OFFSET + D3D12_DESCRIPTOR_AUX_BYTES ==
                  D3D12_DESCRIPTOR_OWNER_OFFSET,
               "owner follows the aux prefix");
_Static_assert(D3D12_DESCRIPTOR_OWNER_OFFSET + D3D12_DESCRIPTOR_OWNER_BYTES ==
                  D3D12_DESCRIPTOR_RECORD_BYTES,
               "owner fills the record");
_Static_assert(D3D12_BIND_SET_CBV_SRV_UAV == 0, "view set is 0");
_Static_assert(D3D12_BIND_SET_SAMPLER == 1, "sampler set is 1");
_Static_assert(D3D12_BIND_SET_AUX == D3D12_DXIL_BINDING_AUX_SET,
               "aux set is one number");
_Static_assert(D3D12_BIND_HW_DESCRIPTOR_BYTES ==
                  D3D12_DXIL_BINDING_AUX_SLOT_BYTES,
               "hw descriptor and aux slot are both 32");
_Static_assert((unsigned)D3D12DDI_DESCRIPTOR_HEAP_FLAG_NONE == 0,
               "NONE is 0");
_Static_assert((unsigned)D3D12DDI_DESCRIPTOR_HEAP_FLAG_CPU_VISIBLE == 0x1,
               "CPU_VISIBLE is 0x1");
_Static_assert((unsigned)D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE == 0x2,
               "SHADER_VISIBLE is 0x2");
_Static_assert((unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV == 0,
               "CBV_SRV_UAV is 0");
_Static_assert((unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER == 1,
               "SAMPLER is 1");
_Static_assert((unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV == 2, "RTV is 2");
_Static_assert((unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV == 3, "DSV is 3");
_Static_assert((unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_NUM_TYPES == 4,
               "NUM_TYPES is 4");
_Static_assert(D3D12_DESCRIPTOR_VIEW_BYTES == 16, "view params are 16 bytes");
_Static_assert(sizeof(struct d3d12_descriptor_view) ==
                  D3D12_DESCRIPTOR_VIEW_BYTES,
               "view params fill the 16 bytes");
_Static_assert((unsigned)DXGI_FORMAT_UNKNOWN == 0, "UNKNOWN is 0");
_Static_assert(D3D12_DESCRIPTOR_VIEW_UAV_TYPED == 7,
               "the typed view kinds end at 7");
_Static_assert(D3D12_DESCRIPTOR_VIEW_SRV_TEXTURE == 8,
               "the first texture view kind is 8");
_Static_assert(D3D12_DESCRIPTOR_VIEW_UAV_TEXTURE == 9,
               "the last texture view kind is 9");
_Static_assert(D3D12_DESCRIPTOR_VIEW_MIP_BASE_MASK == 0xFF,
               "the base mip takes the low byte");
_Static_assert(D3D12_DESCRIPTOR_VIEW_MIP_COUNT_MASK == 0xFF00,
               "the mip count takes the high byte");

/* 原因串上限。调用方读取 err->reason，不另行分配。 */
#define D3D12_DESCRIPTOR_HEAP_REASON_MAX 320

/* 校验失败的结果：返回码、"只写第一次"的原因键（字符串常量，按原因类别取，
 * 不含取值：同一类原因的不同取值只写第一次）与带取值的原因串。 */
struct d3d12_descriptor_heap_rules_error {
   HRESULT hr;
   const char *key;
   char reason[D3D12_DESCRIPTOR_HEAP_REASON_MAX];
};

/* 着色器可见堆的 GPU 分配。bytes 为 0 表示这块堆没有 GPU 内存。
 * second_* 在视图堆是辅助数组，在采样器堆是保留区。tail_* 只在视图堆
 * 有值，是辅助数组那个 SSBO 描述符；采样器堆的 tail_bytes 为 0。 */
struct d3d12_descriptor_gpu_layout {
   uint64_t bytes;
   uint64_t hw_offset;
   uint64_t hw_bytes;
   uint64_t second_offset;
   uint64_t second_bytes;
   uint64_t tail_offset;
   uint64_t tail_bytes;
};

static inline HRESULT
d3d12_descriptor_heap_fail(struct d3d12_descriptor_heap_rules_error *err,
                           HRESULT hr, const char *key, const char *fmt, ...)
{
   va_list ap;

   if (err != NULL) {
      err->hr = hr;
      err->key = key;
      va_start(ap, fmt);
      vsnprintf(err->reason, sizeof(err->reason), fmt, ap);
      va_end(ap);
      err->reason[sizeof(err->reason) - 1] = '\0';
   }
   return hr;
}

/* 类型名，与 D3D12DDI_DESCRIPTOR_HEAP_TYPE 的枚举名相同。 */
static inline const char *
d3d12_descriptor_heap_type_name(unsigned type)
{
   switch (type) {
   case D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV:
      return "CBV_SRV_UAV";
   case D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER:
      return "SAMPLER";
   case D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV:
      return "RTV";
   case D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV:
      return "DSV";
   default:
      return "UNKNOWN";
   }
}

/* 四类返回 64。类型不是 0～3 时返回 0。 */
static inline uint32_t
d3d12_descriptor_increment(unsigned type)
{
   if (type >= (unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_NUM_TYPES)
      return 0;
   return D3D12_DESCRIPTOR_INCREMENT_BYTES;
}

static inline int
d3d12_descriptor_heap_is_shader_visible(unsigned flags)
{
   return (flags & (unsigned)D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) !=
          0;
}

/* count * stride，结果放得进 uint64 时写入 *out 并返回 1。stride 为 0 时
 * 积是 0。out 为空时返回 0。 */
static inline int
d3d12_descriptor_heap_mul(uint64_t count, uint64_t stride, uint64_t *out)
{
   if (out == NULL)
      return 0;
   if (stride != 0 && count > UINT64_MAX / stride)
      return 0;
   *out = count * stride;
   return 1;
}

/* a + b。和放得进 uint64 时写入 *out 并返回 1。out 为空时返回 0。 */
static inline int
d3d12_descriptor_heap_add(uint64_t a, uint64_t b, uint64_t *out)
{
   if (out == NULL || b > UINT64_MAX - a)
      return 0;
   *out = a + b;
   return 1;
}

/* header + bytes 放得进 SIZE_T 时写入 *out 并返回 1。先按 64 位相加，再与
 * SIZE_MAX 比较。out 为空时返回 0。 */
static inline int
d3d12_descriptor_heap_fits_size_t(uint64_t header, uint64_t bytes, size_t *out)
{
   uint64_t sum;

   if (!d3d12_descriptor_heap_add(header, bytes, &sum))
      return 0;
   if (out == NULL || sum > (uint64_t)SIZE_MAX)
      return 0;
   *out = (size_t)sum;
   return 1;
}

/* 记录区字节数 = count * 64，不含对象头。溢出或 out 为空时返回 0。 */
static inline int
d3d12_descriptor_heap_record_bytes(uint64_t count, uint64_t *out)
{
   return d3d12_descriptor_heap_mul(count, D3D12_DESCRIPTOR_RECORD_BYTES, out);
}

/* 视图参数区字节数 = count * 16。溢出或 out 为空时返回 0。 */
static inline int
d3d12_descriptor_heap_view_bytes(uint64_t count, uint64_t *out)
{
   return d3d12_descriptor_heap_mul(count, D3D12_DESCRIPTOR_VIEW_BYTES, out);
}

/* 写成空视图：六项全为 0。view 为空时什么也不做。 */
static inline void
d3d12_descriptor_view_empty(struct d3d12_descriptor_view *view)
{
   if (view != NULL)
      memset(view, 0, sizeof(*view));
}

/* 建堆参数的校验。成功返回 S_OK，不改 err。失败返回 E_INVALIDARG 或
 * E_OUTOFMEMORY，并（err 非空时）写原因。
 *
 * 次序固定：空指针、Type、Flags、着色器可见的 RTV/DSV、NumDescriptors 为 0、
 * 着色器可见视图堆的上限、着色器可见采样器堆的上限、NodeMask、私有内存是否
 * 放得进 SIZE_T。一处失败就不再看后面的字段。
 *
 * header_bytes 是调用方另加的对象头，调用方已把视图参数区的字节数计入其中。
 * 私有内存 = header_bytes + count * 64。 */
static inline HRESULT
d3d12_descriptor_heap_check(const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc,
                            uint64_t header_bytes,
                            struct d3d12_descriptor_heap_rules_error *err)
{
   unsigned type;
   unsigned flags;
   unsigned count;
   uint64_t record_bytes;
   size_t private_bytes;

   if (desc == NULL) {
      return d3d12_descriptor_heap_fail(err, E_INVALIDARG,
                                        "desc",
                                        "descriptor heap: desc=NULL");
   }

   type = (unsigned)desc->Type;
   flags = (unsigned)desc->Flags;
   count = desc->NumDescriptors;

   if (type >= (unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_NUM_TYPES) {
      return d3d12_descriptor_heap_fail(
         err, E_INVALIDARG,
         "type",
         "descriptor heap: Type=%u is not 0, 1, 2 or 3", type);
   }

   if ((flags & ~D3D12_DESCRIPTOR_HEAP_FLAG_ACCEPTED) != 0) {
      return d3d12_descriptor_heap_fail(
         err, E_INVALIDARG,
         "flags",
         "descriptor heap: Flags=0x%x has bits other than CPU_VISIBLE (0x1) "
         "and SHADER_VISIBLE (0x2)",
         flags);
   }

   if (d3d12_descriptor_heap_is_shader_visible(flags) &&
       (type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV ||
        type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV)) {
      return d3d12_descriptor_heap_fail(
         err, E_INVALIDARG,
         "shader visible",
         "descriptor heap: Type=%s (%u), Flags=0x%x; an RTV or DSV heap "
         "cannot be shader visible",
         d3d12_descriptor_heap_type_name(type), type, flags);
   }

   if (count == 0) {
      return d3d12_descriptor_heap_fail(err, E_INVALIDARG,
                                        "count",
                                        "descriptor heap: NumDescriptors=0");
   }

   if (d3d12_descriptor_heap_is_shader_visible(flags) &&
       type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV &&
       count > D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS) {
      return d3d12_descriptor_heap_fail(
         err, E_INVALIDARG,
         "view limit",
         "descriptor heap: Type=CBV_SRV_UAV, NumDescriptors=%u exceeds %u",
         count, D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS);
   }

   if (d3d12_descriptor_heap_is_shader_visible(flags) &&
       type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER &&
       count > D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS) {
      return d3d12_descriptor_heap_fail(
         err, E_INVALIDARG,
         "sampler limit",
         "descriptor heap: Type=SAMPLER, NumDescriptors=%u exceeds %u", count,
         D3D12_BIND_MAX_SHADER_VISIBLE_SAMPLERS);
   }

   if (desc->NodeMask != 0 && desc->NodeMask != 1) {
      return d3d12_descriptor_heap_fail(
         err, E_INVALIDARG, "node mask",
                            "descriptor heap: NodeMask=%u is not 0 or 1",
         desc->NodeMask);
   }

   if (!d3d12_descriptor_heap_record_bytes(count, &record_bytes) ||
       !d3d12_descriptor_heap_fits_size_t(header_bytes, record_bytes,
                                          &private_bytes)) {
      return d3d12_descriptor_heap_fail(
         err, E_OUTOFMEMORY,
         "private size",
         "descriptor heap: header_bytes=%llu plus record_bytes=%llu does not "
         "fit in SIZE_T",
         (unsigned long long)header_bytes,
         (unsigned long long)((uint64_t)count * D3D12_DESCRIPTOR_RECORD_BYTES));
   }

   (void)private_bytes;
   return S_OK;
}

/* 私有内存字节数（对象头 + 记录区）。参数不合法或放不进 SIZE_T 时返回 0，
 * 原因与 d3d12_descriptor_heap_check 相同。成功时的结果不为 0。 */
static inline size_t
d3d12_descriptor_heap_private_bytes(
   const D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 *desc, uint64_t header_bytes,
   struct d3d12_descriptor_heap_rules_error *err)
{
   uint64_t record_bytes;
   size_t total;

   record_bytes = 0;
   total = 0;
   if (d3d12_descriptor_heap_check(desc, header_bytes, err) != S_OK)
      return 0;
   if (!d3d12_descriptor_heap_record_bytes(desc->NumDescriptors,
                                           &record_bytes) ||
       !d3d12_descriptor_heap_fits_size_t(header_bytes, record_bytes, &total))
      return 0;
   return total;
}

/* 着色器可见堆的分配布局。成功返回 S_OK 并写 *out。CPU 侧堆的 *out 全 0。
 * 类型、标志或个数不合法时返回 E_INVALIDARG；字节数按 64 位相乘放不下时返回
 * E_OUTOFMEMORY。失败时不写 *out。 */
static inline HRESULT
d3d12_descriptor_heap_gpu_layout(unsigned type, unsigned flags, uint64_t count,
                                 struct d3d12_descriptor_gpu_layout *out,
                                 struct d3d12_descriptor_heap_rules_error *err)
{
   struct d3d12_descriptor_gpu_layout local;
   uint64_t hw_bytes;
   uint64_t span;
   int shader_visible;

   memset(&local, 0, sizeof(local));
   if (out == NULL) {
      return d3d12_descriptor_heap_fail(err, E_INVALIDARG,
                                        "layout",
                                        "descriptor heap: layout=NULL");
   }

   if (type >= (unsigned)D3D12DDI_DESCRIPTOR_HEAP_TYPE_NUM_TYPES) {
      return d3d12_descriptor_heap_fail(
         err, E_INVALIDARG, "type",
                            "descriptor heap: Type=%u is not 0, 1, 2 or 3",
         type);
   }
   if ((flags & ~D3D12_DESCRIPTOR_HEAP_FLAG_ACCEPTED) != 0) {
      return d3d12_descriptor_heap_fail(
         err, E_INVALIDARG,
         "flags",
         "descriptor heap: Flags=0x%x has bits other than CPU_VISIBLE (0x1) "
         "and SHADER_VISIBLE (0x2)",
         flags);
   }

   shader_visible = d3d12_descriptor_heap_is_shader_visible(flags);
   if (shader_visible && (type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_RTV ||
                          type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_DSV)) {
      return d3d12_descriptor_heap_fail(
         err, E_INVALIDARG,
         "shader visible",
         "descriptor heap: Type=%s (%u), Flags=0x%x; an RTV or DSV heap "
         "cannot be shader visible",
         d3d12_descriptor_heap_type_name(type), type, flags);
   }
   if (count == 0) {
      return d3d12_descriptor_heap_fail(err, E_INVALIDARG,
                                        "count",
                                        "descriptor heap: NumDescriptors=0");
   }
   if (!shader_visible) {
      *out = local;
      return S_OK;
   }

   if (!d3d12_descriptor_heap_mul(count, D3D12_BIND_HW_DESCRIPTOR_BYTES,
                                  &hw_bytes) ||
       !d3d12_descriptor_heap_add(hw_bytes, hw_bytes, &span)) {
      return d3d12_descriptor_heap_fail(
         err, E_OUTOFMEMORY,
         "gpu size",
         "descriptor heap: count=%llu times %u overflows uint64",
         (unsigned long long)count, D3D12_DESCRIPTOR_RECORD_BYTES);
   }

   local.hw_offset = 0;
   local.hw_bytes = hw_bytes;
   local.second_offset = hw_bytes;
   local.second_bytes = hw_bytes;
   if (type == D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
      if (!d3d12_descriptor_heap_add(span, D3D12_BIND_HW_DESCRIPTOR_BYTES,
                                     &local.bytes)) {
         return d3d12_descriptor_heap_fail(
            err, E_OUTOFMEMORY,
            "gpu size",
            "descriptor heap: count=%llu times %u overflows uint64",
            (unsigned long long)count, D3D12_DESCRIPTOR_RECORD_BYTES);
      }
      local.tail_offset = span;
      local.tail_bytes = D3D12_BIND_HW_DESCRIPTOR_BYTES;
   } else {
      local.bytes = span;
   }

   *out = local;
   return S_OK;
}

/* GPU 描述符句柄的编码：高 32 位是堆序号，低 32 位是下标乘 64。句柄不是堆内存
 * 的地址，两个堆的句柄区间因此不会重叠；着色器读局部根签名表里的句柄时按"低
 * 32 位右移 6 位"换算堆下标（参考：vkd3d-proton libs/vkd3d/device.c 3523～3548
 * 行，即 dxil-spirv 的 opcodes/dxil/dxil_resources.cpp 653～703 行所期望的写法）。
 * 序号从 1 起，0 表示 CPU 侧堆，没有 GPU 句柄。
 *
 * 下标乘 64 只写在低 32 位：着色器可见堆的个数上限是 1000000
 * （D3D12_BIND_MAX_SHADER_VISIBLE_VIEWS），乘 64 之后仍小于 2^32，不进高 32 位。
 * 序号是 32 位，全部取值都能放进高 32 位。 */
#define D3D12_DESCRIPTOR_GPU_SERIAL_SHIFT 32
#define D3D12_DESCRIPTOR_GPU_LOW_MASK 0xFFFFFFFFull

static inline uint64_t
d3d12_descriptor_gpu_handle_encode(uint32_t serial, uint32_t index)
{
   return ((uint64_t)serial << D3D12_DESCRIPTOR_GPU_SERIAL_SHIFT) |
          (uint64_t)index * (uint64_t)D3D12_DESCRIPTOR_INCREMENT_BYTES;
}

/* 序号放在高 32 位，句柄的 ptr 因此要有 64 位。头文件把它定义为 UINT64，32 位
 * 与 64 位构建一样宽 [SDK: um/d3d12umddi.h]；CPU 句柄的 ptr 是 SIZE_T，
 * 在 32 位构建里只有 32 位，两者不能混用。 */
_Static_assert(sizeof(((D3D12DDI_GPU_DESCRIPTOR_HANDLE *)0)->ptr) * 8u >=
                  D3D12_DESCRIPTOR_GPU_SERIAL_SHIFT + 32u,
               "D3D12DDI_GPU_DESCRIPTOR_HANDLE.ptr must hold the heap serial "
               "in its upper 32 bits");

/* 按 DDI 的句柄类型给出编码值。驱动交给运行时的 GPU 句柄都经这里得到，编码值
 * 直接写进 64 位的 ptr，不经 SIZE_T、uintptr_t 一类随指针宽度变化的类型：在
 * 32 位构建里经它们转换会截掉放序号的高 32 位，堆起点成了 0，运行时与应用据此
 * 算出的句柄都换不回本堆。 */
static inline D3D12DDI_GPU_DESCRIPTOR_HANDLE
d3d12_descriptor_gpu_handle(uint32_t serial, uint32_t index)
{
   D3D12DDI_GPU_DESCRIPTOR_HANDLE handle;

   handle.ptr = d3d12_descriptor_gpu_handle_encode(serial, index);
   return handle;
}

/* GPU 句柄换成下标：高 32 位须等于 serial，低 32 位须是 64 的整数倍，换算出的
 * 下标须小于 count。三处任一不成立（或 serial 为 0、index 为空）时返回 0，不写
 * index。句柄属于别的堆时高 32 位不同，因此这里同时判定归属。 */
static inline int
d3d12_descriptor_gpu_index(uint64_t handle, uint32_t serial, uint32_t count,
                           uint32_t *index)
{
   uint64_t low;
   uint64_t at;

   if (index == NULL || serial == 0 || count == 0)
      return 0;
   if ((uint32_t)(handle >> D3D12_DESCRIPTOR_GPU_SERIAL_SHIFT) != serial)
      return 0;
   low = handle & D3D12_DESCRIPTOR_GPU_LOW_MASK;
   if ((low % D3D12_DESCRIPTOR_INCREMENT_BYTES) != 0)
      return 0;
   at = low / D3D12_DESCRIPTOR_INCREMENT_BYTES;
   if (at >= (uint64_t)count)
      return 0;
   *index = (uint32_t)at;
   return 1;
}

/* CPU 句柄到下标。start 为 0 时没有句柄区间（记录区地址为 0），返回 0。句柄在
 * 区间内且与 start 相差 64 的整数倍时写出下标并返回 1。 */
static inline int
d3d12_descriptor_handle_index(uint64_t start, uint64_t handle, uint32_t count,
                              uint32_t *index)
{
   uint64_t delta;
   uint64_t at;

   if (index == NULL || start == 0 || count == 0 || handle < start)
      return 0;
   delta = handle - start;
   if ((delta % D3D12_DESCRIPTOR_INCREMENT_BYTES) != 0)
      return 0;
   at = delta / D3D12_DESCRIPTOR_INCREMENT_BYTES;
   if (at >= (uint64_t)count)
      return 0;
   *index = (uint32_t)at;
   return 1;
}

static inline int
d3d12_descriptor_cpu_index(uint64_t records_base, uint64_t handle,
                           uint32_t count, uint32_t *index)
{
   return d3d12_descriptor_handle_index(records_base, handle, count, index);
}

/* 记录 56～63 字节的所属堆地址。record 为空时读出 0、写入被忽略。按本机
 * 字节序存放 64 位整数；本机是小端。 */
static inline void
d3d12_descriptor_record_set_owner(void *record, uint64_t heap_address)
{
   if (record == NULL)
      return;
   memcpy((unsigned char *)record + D3D12_DESCRIPTOR_OWNER_OFFSET,
          &heap_address, sizeof(heap_address));
}

static inline uint64_t
d3d12_descriptor_record_owner(const void *record)
{
   uint64_t heap_address;

   if (record == NULL)
      return 0;
   memcpy(&heap_address,
          (const unsigned char *)record + D3D12_DESCRIPTOR_OWNER_OFFSET,
          sizeof(heap_address));
   return heap_address;
}

#endif /* D3D12_DESCRIPTOR_HEAP_RULES_H */
