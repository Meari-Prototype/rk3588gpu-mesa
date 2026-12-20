/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 输入布局对象的实现（模块文档 rk3588gpu-win/docs/d3d12/gfx-shaders/input-layout/）。
 * 设备核心表项、对象布局、合法性规则与建成行见 d3d12_element_layout.h。
 *
 * 对象在运行时给的私有内存里就地构造：对象头（建成标记、元素数、设备对象指针）
 * 之后紧跟元素表的副本。私有内存的字节数按元素数算。
 *
 * 建立入口只复制元素表，不判元素的取值：合法性规则 d3d12_element_layout_validate
 * 只由顶点输入翻译在建图形管线状态时调用一次。原因：开发板实测运行时对经
 * pfnSetErrorCb 报告的错误移除设备，建输入布局时的拒绝会移除设备。入口只拒绝
 * 没法复制的调用：设备、私有内存或参数为空，元素数越过上限（私有内存按上限内的
 * 元素数给出），元素表为空而元素数非 0。
 *
 * 文档：D12-GSH-INPUT
 */

#include "d3d12_element_layout.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_device.h"
#include "d3d12_format.h"
#include "d3d12_log.h"
#include "d3d12_state_objects.h"

/* 建成标记。销毁时据此判断对象是否建成过，取值同 d3d12_state_objects.c 的
 * 三种状态对象：四个可打印字符按小端读成的 32 位值。 */
#define D3D12_ELEMENT_LAYOUT_MAGIC 0x59414C45u /* 'ELAY' 按小端读成的值 */

/* 输入布局对象。元素表是长度由 count 决定的柔性数组。库引用原样保存，由图形
 * 管线状态判它空不空。 */
struct d3d12_element_layout {
   unsigned magic;
   unsigned count;
   struct d3d12_device *device; /* 存活计数的归属 */
   D3D12DDI_LIBRARY_REFERENCE_0010 library;
   D3D12DDIARG_INPUT_ELEMENT_DESC elements[];
};

/* 掩码里最低的置位，即 Vulkan 的分量号。掩码为 0 时返回 0。 */
static unsigned
element_first_bit(unsigned mask)
{
   unsigned bit = 0;

   mask &= 0xfu;
   while (mask != 0 && (mask & 1u) == 0) {
      mask >>= 1;
      bit++;
   }
   return bit;
}

/* D3D12_APPEND_ALIGNED_ELEMENT 的偏移：同一槽位前一元素之后的起点按元素尺寸
 * 与 4 中较小者向上取整。元素尺寸都是 1、2、4 的倍数，取整数与元素的旧口径
 * 相同（参考 vkd3d-proton 的 compute_input_layout_offsets）。返回 0 表示
 * 32 位偏移已经回绕。 */
static int
element_layout_append_offset(uint32_t base, uint32_t bytes, uint32_t *out)
{
   uint32_t align = bytes < 4 ? bytes : 4;
   uint32_t rem = base % align;
   uint32_t offset = rem != 0 ? base + (align - rem) : base;

   if (offset < base)
      return 0;
   if (bytes != 0 && offset > 0xffffffffu - bytes)
      return 0;
   *out = offset;
   return 1;
}

const char *
d3d12_element_layout_validate(const D3D12DDIARG_INPUT_ELEMENT_DESC *elements,
                              unsigned count, char *reason,
                              size_t reason_size)
{
   uint32_t slot_end[D3D12_ELEMENT_LAYOUT_MAX_SLOTS];
   unsigned slot_first[D3D12_ELEMENT_LAYOUT_MAX_SLOTS];
   bool slot_seen[D3D12_ELEMENT_LAYOUT_MAX_SLOTS];
   unsigned i;

   memset(slot_end, 0, sizeof(slot_end));
   memset(slot_first, 0, sizeof(slot_first));
   memset(slot_seen, 0, sizeof(slot_seen));

   if (count > D3D12_ELEMENT_LAYOUT_MAX_ELEMENTS) {
      snprintf(reason, reason_size,
               "NumElements=%u exceeds %u (D3D12_VS_INPUT_REGISTER_COUNT)", count,
               D3D12_ELEMENT_LAYOUT_MAX_ELEMENTS);
      return "element count";
   }
   if (elements == NULL) {
      if (count != 0) {
         snprintf(reason, reason_size,
                  "NumElements=%u but pVertexElements is NULL", count);
         return "null element table";
      }
      return NULL;
   }

   for (i = 0; i < count; i++) {
      const D3D12DDIARG_INPUT_ELEMENT_DESC *element = &elements[i];
      uint32_t slot = element->InputSlot;
      uint32_t bytes = d3d12_format_element_bytes(element->Format);
      uint32_t offset = element->AlignedByteOffset;
      unsigned earlier;

      if (slot >= D3D12_ELEMENT_LAYOUT_MAX_SLOTS) {
         snprintf(reason, reason_size,
                  "elements[%u].InputSlot=%u is not below %u "
                  "(D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT)",
                  i, slot, D3D12_ELEMENT_LAYOUT_MAX_SLOTS);
         return "input slot";
      }
      if ((unsigned)element->InputSlotClass !=
             (unsigned)D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA &&
          (unsigned)element->InputSlotClass !=
             (unsigned)D3D12DDI_INPUT_CLASSIFICIATION_PER_INSTANCE_DATA) {
         snprintf(reason, reason_size,
                  "elements[%u].InputSlotClass=%u is not PER_VERTEX_DATA (0) or "
                  "PER_INSTANCE_DATA (1)",
                  i, (unsigned)element->InputSlotClass);
         return "input slot class";
      }
      if (element->InputSlotClass ==
             D3D12DDI_INPUT_CLASSIFICIATION_PER_VERTEX_DATA &&
          element->InstanceDataStepRate != 0) {
         snprintf(reason, reason_size,
                  "elements[%u].InstanceDataStepRate=%u must be 0 for "
                  "PER_VERTEX_DATA",
                  i, (unsigned)element->InstanceDataStepRate);
         return "per-vertex step rate";
      }
      /* 一个槽位的分类与步进率是槽位的属性：同一槽位的各元素必须一致。 */
      if (slot_seen[slot]) {
         earlier = slot_first[slot];
         if (elements[earlier].InputSlotClass != element->InputSlotClass ||
             elements[earlier].InstanceDataStepRate !=
                element->InstanceDataStepRate) {
            snprintf(reason, reason_size,
                     "elements[%u] has InputSlotClass=%u "
                     "InstanceDataStepRate=%u but elements[%u] on input slot %u "
                     "has InputSlotClass=%u InstanceDataStepRate=%u",
                     i, (unsigned)element->InputSlotClass,
                     (unsigned)element->InstanceDataStepRate, earlier, slot,
                     (unsigned)elements[earlier].InputSlotClass,
                     (unsigned)elements[earlier].InstanceDataStepRate);
            return "input slot rate";
         }
      } else {
         slot_seen[slot] = true;
         slot_first[slot] = i;
      }
      /* 偏移与格式的组合：显式偏移加上元素尺寸、或前一元素之后的起点加上元素
       * 尺寸越过 32 位时拒绝。格式没有元素尺寸（表外或块压缩）时不在这里判，
       * 由顶点输入翻译写出格式的原因。 */
      if (offset == D3D12_ELEMENT_LAYOUT_APPEND) {
         if (bytes != 0 && !element_layout_append_offset(slot_end[slot], bytes,
                                                         &offset)) {
            snprintf(reason, reason_size,
                     "elements[%u].AlignedByteOffset=APPEND after offset %u "
                     "plus %u bytes of the format wraps the 32-bit offset",
                     i, slot_end[slot], bytes);
            return "element offset";
         }
      } else if (bytes != 0 && offset > 0xffffffffu - bytes) {
         snprintf(reason, reason_size,
                  "elements[%u].AlignedByteOffset=%u plus %u bytes of the "
                  "format wraps the 32-bit offset",
                  i, offset, bytes);
         return "element offset";
      }
      if (bytes != 0)
         slot_end[slot] = offset + bytes;
   }
   return NULL;
}

SIZE_T
d3d12_element_layout_private_size(
   const D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *pArgs)
{
   if (pArgs == NULL ||
       pArgs->NumElements > D3D12_ELEMENT_LAYOUT_MAX_ELEMENTS)
      return 0;
   return sizeof(struct d3d12_element_layout) +
          (SIZE_T)pArgs->NumElements *
             sizeof(D3D12DDIARG_INPUT_ELEMENT_DESC);
}

/* 没法复制的参数：为空、元素数越过上限、元素表为空而元素数非 0。接受时返回
 * NULL；拒绝时把原因写进 reason 并返回原因键。元素的取值不在这里判。 */
static const char *
element_layout_check_args(const D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *pArgs,
                          char *reason, size_t reason_size)
{
   if (pArgs == NULL) {
      snprintf(reason, reason_size, "pArgs is NULL");
      return "null arguments";
   }
   if (pArgs->NumElements > D3D12_ELEMENT_LAYOUT_MAX_ELEMENTS) {
      snprintf(reason, reason_size,
               "NumElements=%u exceeds %u (D3D12_VS_INPUT_REGISTER_COUNT), the "
               "private memory holds at most that many elements",
               (unsigned)pArgs->NumElements, D3D12_ELEMENT_LAYOUT_MAX_ELEMENTS);
      return "element count";
   }
   if (pArgs->pVertexElements == NULL && pArgs->NumElements != 0) {
      snprintf(reason, reason_size,
               "NumElements=%u but pVertexElements is NULL",
               (unsigned)pArgs->NumElements);
      return "null element table";
   }
   return NULL;
}

SIZE_T APIENTRY
d3d12_element_layout_calc_private_size(
   D3D12DDI_HDEVICE hDevice,
   const D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *pArgs)
{
   (void)hDevice; /* 大小只取决于元素数 */
   return d3d12_element_layout_private_size(pArgs);
}

/* 元素的逐行建成行。 */
static void
element_layout_print(const char *member, const struct d3d12_element_layout *layout)
{
   uint32_t slots = 0;
   unsigned i;

   /* 槽位号不在建立时判，越过 31 的不进掩码（逐元素行照写原值）。 */
   for (i = 0; i < layout->count; i++) {
      if (layout->elements[i].InputSlot < 32u)
         slots |= 1u << layout->elements[i].InputSlot;
   }
   d3d12_log("%s: element layout %p created: elements=%u, slots=0x%08x",
             member, (void *)layout, layout->count, slots);
   for (i = 0; i < layout->count; i++) {
      const D3D12DDIARG_INPUT_ELEMENT_DESC *element = &layout->elements[i];

      d3d12_log("%s: element layout %p: element[%u]: InputSlot=%u, "
                "AlignedByteOffset=%u, Format=%u, InputSlotClass=%u, "
                "InstanceDataStepRate=%u, InputRegister=%u",
                member, (void *)layout, i, (unsigned)element->InputSlot,
                (unsigned)element->AlignedByteOffset,
                (unsigned)element->Format, (unsigned)element->InputSlotClass,
                (unsigned)element->InstanceDataStepRate,
                (unsigned)element->InputRegister);
   }
}

VOID APIENTRY
d3d12_element_layout_create(D3D12DDI_HDEVICE hDevice,
                            const D3D12DDIARG_CREATEELEMENTLAYOUT_0010 *pArgs,
                            D3D12DDI_HELEMENTLAYOUT hLayout)
{
   static const char *const member = "pfnCreateElementLayout";
   struct d3d12_device *dev = hDevice.pDrvPrivate;
   struct d3d12_element_layout *layout = hLayout.pDrvPrivate;
   char reason[D3D12_ELEMENT_LAYOUT_REASON_MAX];
   const char *key;
   SIZE_T size;

   if (dev == NULL) {
      d3d12_log_once(member, "null device",
                     "%s: invalid argument: hDevice is NULL, the element layout "
                     "%p is not created and no error is reported to the runtime",
                     member, (void *)layout);
      return;
   }
   if (layout == NULL) {
      d3d12_log_once(member, "null private memory",
                     "%s: invalid argument: pDrvPrivate is NULL, E_INVALIDARG "
                     "(0x80070057) reported to the runtime",
                     member);
      d3d12_state_object_report_error(dev, member, E_INVALIDARG);
      return;
   }
   key = element_layout_check_args(pArgs, reason, sizeof(reason));
   if (key != NULL) {
      d3d12_log_once(member, key,
                     "%s: element layout %p rejected: %s, E_INVALIDARG "
                     "(0x80070057) reported to the runtime",
                     member, (void *)layout, reason);
      d3d12_state_object_report_error(dev, member, E_INVALIDARG);
      return;
   }
   size = d3d12_element_layout_private_size(pArgs);
   memset(layout, 0, size);
   layout->magic = D3D12_ELEMENT_LAYOUT_MAGIC;
   layout->count = (unsigned)pArgs->NumElements;
   layout->device = dev;
   layout->library = pArgs->LibraryReference;
   if (layout->count != 0) {
      memcpy(layout->elements, pArgs->pVertexElements,
             (size_t)layout->count * sizeof(D3D12DDIARG_INPUT_ELEMENT_DESC));
   }
   d3d12_device_live_add(dev, D3D12_DEVICE_LIVE_ELEMENT_LAYOUT, 1);
   element_layout_print(member, layout);
}

VOID APIENTRY
d3d12_element_layout_destroy(D3D12DDI_HDEVICE hDevice,
                             D3D12DDI_HELEMENTLAYOUT hLayout)
{
   static const char *const member = "pfnDestroyElementLayout";
   struct d3d12_element_layout *layout = hLayout.pDrvPrivate;

   (void)hDevice; /* 设备对象指针在对象头里 */
   if (layout == NULL) {
      d3d12_log_once(member, "null handle",
                     "%s: invalid argument: the element layout handle is NULL, "
                     "nothing is released",
                     member);
      return;
   }
   if (layout->magic != D3D12_ELEMENT_LAYOUT_MAGIC) {
      d3d12_log_once(member, "not created",
                     "%s: element layout %p has no created marker "
                     "(magic=0x%08x, expected 0x%08x), the creation did not "
                     "succeed and nothing is released",
                     member, (void *)layout, layout->magic,
                     D3D12_ELEMENT_LAYOUT_MAGIC);
      return;
   }
   d3d12_device_live_remove(layout->device, D3D12_DEVICE_LIVE_ELEMENT_LAYOUT,
                            1);
   layout->magic = 0;
}

bool
d3d12_element_layout_get_info(const struct d3d12_element_layout *layout,
                              struct d3d12_element_layout_info *out)
{
   if (layout == NULL || out == NULL ||
       layout->magic != D3D12_ELEMENT_LAYOUT_MAGIC)
      return false;
   out->count = layout->count;
   out->elements = layout->count != 0 ? layout->elements : NULL;
   out->library = layout->library;
   return true;
}

unsigned
d3d12_element_layout_vertex_key_inputs(
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *signature, unsigned count,
   struct d3d12_gfx_shader_io *table, unsigned table_size)
{
   unsigned n;
   unsigned i;

   if (signature == NULL || table == NULL || table_size == 0)
      return 0;
   n = count < table_size ? count : table_size;
   for (i = 0; i < n; i++) {
      const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry = &signature[i];
      struct d3d12_gfx_shader_io *io = &table[i];
      unsigned mask = (unsigned)entry->Mask & 0xfu;

      memset(io, 0, sizeof(*io));
      io->system_value = (unsigned)entry->SystemValue;
      io->reg = (unsigned)entry->Register;
      io->mask = mask;
      io->register_component_type = (unsigned)entry->RegisterComponentType;
      io->min_precision = (unsigned)entry->MinPrecision;
      if (io->system_value == 0) {
         io->location = (unsigned)entry->Register;
         io->component = element_first_bit(mask);
      }
   }
   return n;
}
