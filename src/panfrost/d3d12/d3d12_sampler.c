/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 采样器的入口与静态采样器编码（模块文档
 * rk3588gpu-win/docs/d3d12/textures/samplers/）。
 *
 * pfnCreateSampler 的次序固定：设备句柄、描述、目的句柄、所属堆、采样器描述的
 * 换算、编码。换算在 d3d12_sampler_rules.h，编码在设备的按架构函数表
 * （pack_sampler），本文件只把两步接起来并把结果写进记录。记录的 0～31
 * 字节是硬件描述，32～55 字节是保留区，写 0；56～63 字节是所属堆的地址，由
 * 建堆写入。写入经 d3d12_descriptor_write：着色器可见的采样器堆随后把硬件描述
 * 复制进 GPU 一侧的第 index 个 32 字节，保留区不动。
 *
 * 采样器描述只换算不拒绝（规则头的文件头注释与 vkd3d-proton 的写法）：表外的
 * 过滤、寻址、比较函数、标志与静态边框色换成缺省值，每个字段写一行原因（对
 * 象、字段、原值与所用的缺省值），同一字段只写第一次，描述仍然编码写入。描述
 * 指针为空或设备没有按架构函数表时，记录写成 56 字节全零的空描述；目的句柄
 * 不在采样器堆里时不写记录（那是别的堆的记录，不能覆盖）。写空描述之后，记录
 * 与 GPU 一侧都不留下半份参数。
 *
 * d3d12_static_sampler_encode 编一个静态采样器的 32 字节硬件描述，根签名建静
 * 态采样器集合时逐个调用，把结果写进第 3 套集合的内嵌 GPU 内存。
 *
 * 文档：D12-TEX-SAMP
 */

#include "d3d12_sampler.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_arch.h"
#include "d3d12_bind_layout.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_sampler_rules.h"

/* 采样器记录写成空描述：56 字节全零，不改所属堆的地址。 */
static void
d3d12_sampler_write_null(const char *entry,
                         struct d3d12_descriptor_heap *heap, uint32_t index)
{
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];

   memset(payload, 0, sizeof(payload));
   if (!d3d12_descriptor_write(heap, index, payload))
      return;
   d3d12_log_verbose("%s: descriptor heap %p index %u: sampler record written "
                     "empty",
                     entry, (void *)heap, index);
}

/* 换算换成缺省值的字段各写一行：object 是行里写出的对象（堆与下标，或静态
 * 采样器的寄存器与空间），raw 按 D3D12_SAMPLER_FIXUP_* 的位序给出各字段的原
 * 值。计数键是入口名加字段名：同一字段只写第一次，不同字段各写一次。 */
static void
d3d12_sampler_log_fixups(const char *entry, const char *object,
                         unsigned fixups, const unsigned raw[7])
{
   unsigned bit;

   for (bit = 0; bit < 7; bit++) {
      const char *field;
      const char *reason;

      if ((fixups & (1u << bit)) == 0 ||
          !d3d12_sampler_fixup_field(1u << bit, &field, &reason))
         continue;
      d3d12_log_once(entry, field, "%s: %s: %s=%u (0x%x) %s", entry, object,
                     field, raw[bit], raw[bit], reason);
   }
}

/* 采样器参数的边框色写成详细行的文本：整数边框色按无符号写，浮点按 %.9g。
 * 联合体按 uint_border_color 取用，两种表示不混读。 */
static void
d3d12_sampler_border_text(const struct d3d12_sampler_params *params,
                          char *out, size_t out_size)
{
   if (params->uint_border_color)
      snprintf(out, out_size, "uint %u/%u/%u/%u",
               params->border_color.int_color[0],
               params->border_color.int_color[1],
               params->border_color.int_color[2],
               params->border_color.int_color[3]);
   else
      snprintf(out, out_size, "float %.9g/%.9g/%.9g/%.9g",
               (double)params->border_color.float_color[0],
               (double)params->border_color.float_color[1],
               (double)params->border_color.float_color[2],
               (double)params->border_color.float_color[3]);
}

void APIENTRY
d3d12_sampler_create(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATE_SAMPLER_0096 *desc,
   D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
   const char *entry = "pfnCreateSampler";
   struct d3d12_device *dev;
   struct d3d12_descriptor_heap *heap;
   struct d3d12_sampler_params params;
   struct d3d12_texture_rules_error err;
   uint8_t payload[D3D12_DESCRIPTOR_WRITE_BYTES];
   char border[96];
   uint32_t index = 0;

   if (hDevice.pDrvPrivate == NULL) {
      d3d12_log_once(entry, "null device",
                     "%s: hDevice is NULL, the sampler record is not written",
                     entry);
      return;
   }
   dev = hDevice.pDrvPrivate;
   if (desc == NULL) {
      d3d12_log_once(entry, "null desc",
                     "%s: desc is NULL, DestDescriptor.ptr=%p, the sampler "
                     "record is not written",
                     entry, (void *)(uintptr_t)dest.ptr);
      return;
   }
   if (dest.ptr == 0) {
      d3d12_log_once(entry, "null dest",
                     "%s: DestDescriptor.ptr=0, the sampler record is not "
                     "written",
                     entry);
      return;
   }
   heap = d3d12_descriptor_heap_from_cpu_handle(
      dest, D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER, &index);
   if (heap == NULL) {
      d3d12_log_once(entry, "dest heap",
                     "%s: DestDescriptor.ptr=%p is not in a %s heap, the "
                     "sampler record is not written",
                     entry, (void *)(uintptr_t)dest.ptr,
                     d3d12_descriptor_heap_type_name(
                        D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER));
      return;
   }

   memset(&err, 0, sizeof(err));
   if (!d3d12_sampler_params_from_desc(desc->pSamplerDesc, &params, &err)) {
      d3d12_log_once(entry, "null sampler desc",
                     "%s: descriptor heap %p index %u: pSamplerDesc %s, the "
                     "sampler record is written empty",
                     entry, (void *)heap, index, err.reason);
      d3d12_sampler_write_null(entry, heap, index);
      return;
   }
   if (params.fixups != 0) {
      const D3D12DDI_SAMPLER_DESC_0096 *sd = desc->pSamplerDesc;
      const unsigned raw[7] = {
         (unsigned)sd->Filter, (unsigned)sd->AddressU, (unsigned)sd->AddressV,
         (unsigned)sd->AddressW, (unsigned)sd->ComparisonFunc,
         (unsigned)sd->Flags, 0u,
      };
      char object[96];

      snprintf(object, sizeof(object), "descriptor heap %p index %u",
               (void *)heap, index);
      d3d12_sampler_log_fixups(entry, object, params.fixups, raw);
   }

   if (dev->arch_funcs == NULL || dev->arch_funcs->pack_sampler == NULL) {
      d3d12_log_once(entry, "no arch table",
                     "%s: descriptor heap %p index %u: the device has no "
                     "per-arch function table with pack_sampler, the sampler "
                     "record is written empty",
                     entry, (void *)heap, index);
      d3d12_sampler_write_null(entry, heap, index);
      return;
   }

   memset(payload, 0, sizeof(payload));
   dev->arch_funcs->pack_sampler(&params, payload);
   if (!d3d12_descriptor_write(heap, index, payload))
      return;

   d3d12_sampler_border_text(&params, border, sizeof(border));
   d3d12_log_verbose("%s: descriptor heap %p index %u: sampler record "
                     "written: filter 0x%x (min %u, mag %u, mip %u), "
                     "reduction %u, compare %u (func %u), address U/V/W "
                     "%u/%u/%u, max anisotropy %u (MaxAnisotropy %u), LOD "
                     "bias %.3f, LOD %.3f..%.3f, flags 0x%x, border color %s",
                     entry, (void *)heap, index,
                     (unsigned)desc->pSamplerDesc->Filter, params.filter_min,
                     params.filter_mag, params.filter_mip, params.reduction,
                     params.compare_enable, params.compare_func, params.address_u,
                     params.address_v, params.address_w, params.max_anisotropy,
                     (unsigned)desc->pSamplerDesc->MaxAnisotropy,
                     (double)params.lod_bias, (double)params.min_lod,
                     (double)params.max_lod, (unsigned)desc->pSamplerDesc->Flags,
                     border);
}

bool
d3d12_static_sampler_encode(const struct d3d12_device *dev,
                            const D3D12DDI_STATIC_SAMPLER_0100 *desc,
                            void *out)
{
   const char *entry = "d3d12_static_sampler_encode";
   struct d3d12_sampler_params params;
   struct d3d12_texture_rules_error err;
   char object[64];

   if (out == NULL) {
      d3d12_log_once(entry, "null out",
                     "%s: out is NULL, the static sampler descriptor is not "
                     "written",
                     entry);
      return false;
   }
   memset(out, 0, D3D12_BIND_HW_DESCRIPTOR_BYTES);

   memset(&err, 0, sizeof(err));
   if (!d3d12_sampler_params_from_static(desc, &params, &err)) {
      d3d12_log_once(entry, "null desc",
                     "%s: static sampler %s %s, the descriptor is written "
                     "empty",
                     entry, err.field, err.reason);
      return false;
   }

   if (dev == NULL || dev->arch_funcs == NULL ||
       dev->arch_funcs->pack_sampler == NULL) {
      d3d12_log_once(entry, "no arch table",
                     "%s: static sampler register %u space %u: device %p has "
                     "no per-arch function table with pack_sampler, the "
                     "descriptor is written empty",
                     entry, (unsigned)desc->ShaderRegister,
                     (unsigned)desc->RegisterSpace, (const void *)dev);
      return false;
   }

   if (params.fixups != 0) {
      const unsigned raw[7] = {
         (unsigned)desc->Filter, (unsigned)desc->AddressU,
         (unsigned)desc->AddressV, (unsigned)desc->AddressW,
         (unsigned)desc->ComparisonFunc, (unsigned)desc->Flags,
         (unsigned)desc->BorderColor,
      };

      snprintf(object, sizeof(object), "static sampler register %u space %u",
               (unsigned)desc->ShaderRegister, (unsigned)desc->RegisterSpace);
      d3d12_sampler_log_fixups(entry, object, params.fixups, raw);
   }

   dev->arch_funcs->pack_sampler(&params, out);
   d3d12_log_verbose("%s: static sampler register %u space %u: 32-byte "
                     "descriptor written: filter 0x%x, address U/V/W "
                     "%u/%u/%u, max anisotropy %u (MaxAnisotropy %u)",
                     entry, (unsigned)desc->ShaderRegister,
                     (unsigned)desc->RegisterSpace, (unsigned)desc->Filter,
                     params.address_u, params.address_v, params.address_w,
                     params.max_anisotropy, (unsigned)desc->MaxAnisotropy);
   return true;
}
