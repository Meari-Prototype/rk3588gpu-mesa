/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 输入布局翻成 Vulkan 顶点输入的实现（模块文档
 * rk3588gpu-win/docs/d3d12/gfx-shaders/input-layout/）。输入、输出与规则见
 * d3d12_vertex_input_vk.h。
 *
 * 一次调用分两遍：第一遍逐元素对上签名的用户条目、算格式与偏移、给位置号，同时
 * 把每个槽位的分类、步进率与槽内范围记下来；未被读取的元素（InputRegister 在
 * 签名里没有用户条目）只算偏移与槽内范围，不产生属性，也不让它的槽位产生绑定；
 * 第二遍按槽位号从小到大写绑定描述与 divisor 条目，再把签名里没有元素提供的
 * 用户输入挂到零绑定上（[0, min(32, max_bindings)) 里最小的空槽；每个输入一条
 * 属性与一条步长 0 的绑定，找不到空槽或位置号不可用时不挂，写一次原因），每个
 * 属性另记取零格式。两遍都只读入参。
 *
 * 被读取元素的格式能力不经本函数查询：调用方逐元素问
 * d3d12_format_vertex_buffer_supported，把第 i 位为元素 i 回答的 vertex_buffer_ok
 * 掩码传入；位为 0 的被读取元素按实现不支持拒绝。VkFormat 取
 * d3d12_format_vertex_pipe 换出的取数 pipe 格式经 d3d12_panvk_vk_format 的换算。
 *
 * 拒绝的原因写出元素序号、字段与原值：格式没有元素字节数写出元素序号与 DXGI
 * 格式（原因键 element format size），被读取元素的格式能力位为 0 写出元素序号、
 * DXGI 格式与取数 pipe 格式（原因键 element format），能力不够写出实测值与上限。
 * 未被读取的元素不算拒绝，每种原因写一行（原因键 element not consumed，串里有
 * 元素序号、InputRegister、签名条目数与 is ignored）。同一原因只在第一次写出
 * 全文，之后只计数。
 *
 * 文档：D12-GSH-INPUT
 */

#include "d3d12_vertex_input_vk.h"

#include "d3d12_element_layout.h"
#include "d3d12_format.h"
#include "d3d12_log.h"

#include "d3d12_panvk_backend.h"

#include "util/format/u_format.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* 写拒绝原因：记进 out->reason，按原因键只写第一次。 */
static const char *
vertex_input_reject(struct d3d12_vk_vertex_input *out, bool unsupported,
                    const char *key, const char *fmt, ...)
{
   va_list ap;

   out->unsupported = unsupported;
   va_start(ap, fmt);
   vsnprintf(out->reason, sizeof(out->reason), fmt, ap);
   va_end(ap);
   out->reason[sizeof(out->reason) - 1] = '\0';
   d3d12_log_once("d3d12_vertex_input_translate", key,
                  "d3d12_vertex_input_translate: the vertex input is rejected: "
                  "%s",
                  out->reason);
   return out->reason;
}

/* 按输入寄存器号找签名里的用户条目（SystemValue 为 0 的项）：系统值由管线
 * 提供，不来自顶点缓冲，元素对上系统值条目同样算没有条目。同一寄存器有多项时
 * 取第一项（DDI 的签名一项对应一个寄存器，多项只出现在同一寄存器的不同分量
 * 上）。寄存器号不小于 32 直接算找不到：D3D12 的顶点着色器只有 32 个输入
 * 寄存器。 */
static const D3D12DDIARG_SIGNATURE_ENTRY_0012 *
find_signature_entry(const D3D12DDIARG_SIGNATURE_ENTRY_0012 *signature,
                     unsigned count, unsigned reg)
{
   unsigned i;

   if (reg >= D3D12_VERTEX_INPUT_MAX_SLOTS)
      return NULL;
   for (i = 0; i < count; i++) {
      if ((unsigned)signature[i].SystemValue == 0 &&
          (unsigned)signature[i].Register == reg)
         return &signature[i];
   }
   return NULL;
}

/* 按输入寄存器号找顶点变体键输入表里的表项。只认用户语义的项：系统值由管线
 * 提供，不来自顶点缓冲。 */
static const struct d3d12_gfx_shader_io *
find_key_input(const struct d3d12_gfx_shader_key *key, unsigned reg)
{
   unsigned i;

   if (key == NULL)
      return NULL;
   for (i = 0; i < key->input_count && i < D3D12_GFX_SHADER_KEY_MAX_IO; i++) {
      if (key->input[i].reg == reg && key->input[i].system_value == 0)
         return &key->input[i];
   }
   return NULL;
}

/* D3D12_APPEND_ALIGNED_ELEMENT 的偏移，口径与 d3d12_element_layout_validate
 * 相同：同一槽位前一元素之后的起点按元素尺寸与 4 中较小者向上取整。 */
static uint32_t
vertex_input_append_offset(uint32_t base, uint32_t bytes)
{
   uint32_t align = bytes < 4 ? bytes : 4;
   uint32_t rem = base % align;

   return rem != 0 ? base + (align - rem) : base;
}

/* 寄存器号是否在被读取元素的寄存器集合里，用于统计读 0 的输入。集合是 32 位
 * 掩码，第 i 位对应寄存器 i（被读取元素的寄存器号都小于 32）；越出 32 位的
 * 寄存器号不在集合里。 */
static int
element_uses_register(uint32_t consumed_registers, unsigned reg)
{
   return reg < D3D12_VERTEX_INPUT_MAX_SLOTS &&
          (consumed_registers & (1u << reg)) != 0;
}

/* 属性的取零格式：被读取元素的取数 pipe 格式纯无符号整数取 R32G32B32A32_UINT，
 * 纯有符号整数取 _SINT，其余取 _SFLOAT。属性落到没有缓冲的槽（零绑定）时，
 * 绘制段按这一格式取数读出 0。 */
static VkFormat
vertex_input_zero_format(enum pipe_format pipe)
{
   if (util_format_is_pure_uint(pipe))
      return VK_FORMAT_R32G32B32A32_UINT;
   if (util_format_is_pure_sint(pipe))
      return VK_FORMAT_R32G32B32A32_SINT;
   return VK_FORMAT_R32G32B32A32_SFLOAT;
}

/* 零绑定上属性的格式：按签名条目的分量类型取 4 分量的 32 位格式
 * （D3D10_SB_REGISTER_COMPONENT_TYPE：UINT32 取 _UINT，SINT32 取 _SINT，
 * UNKNOWN 与 FLOAT32 等其余取 _SFLOAT）；取零格式就是它自己。 */
static VkFormat
vertex_input_zero_binding_format(unsigned component_type)
{
   if (component_type == (unsigned)D3D10_SB_REGISTER_COMPONENT_UINT32)
      return VK_FORMAT_R32G32B32A32_UINT;
   if (component_type == (unsigned)D3D10_SB_REGISTER_COMPONENT_SINT32)
      return VK_FORMAT_R32G32B32A32_SINT;
   return VK_FORMAT_R32G32B32A32_SFLOAT;
}

const char *
d3d12_vertex_input_translate(
   const D3D12DDIARG_INPUT_ELEMENT_DESC *elements, unsigned element_count,
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *signature, unsigned signature_count,
   const struct d3d12_gfx_shader_key *vertex_key, uint32_t vertex_buffer_ok,
   const struct d3d12_vertex_input_caps *caps,
   struct d3d12_vk_vertex_input *out)
{
   uint32_t slot_end[D3D12_VERTEX_INPUT_MAX_SLOTS];
   uint32_t slot_span[D3D12_VERTEX_INPUT_MAX_SLOTS];
   bool slot_used[D3D12_VERTEX_INPUT_MAX_SLOTS];
   bool slot_instance[D3D12_VERTEX_INPUT_MAX_SLOTS];
   uint32_t slot_rate[D3D12_VERTEX_INPUT_MAX_SLOTS];
   uint32_t consumed_registers;
   uint64_t used_locations;
   char reason[D3D12_ELEMENT_LAYOUT_REASON_MAX];
   const char *key;
   unsigned consumed_count;
   unsigned i;

   if (out == NULL)
      return "output=NULL";
   memset(out, 0, sizeof(*out));
   if (caps == NULL)
      return vertex_input_reject(out, false, "null caps",
                                 "vertex input: caps=NULL, the implementation "
                                 "capabilities are not given");
   if (elements == NULL && element_count != 0) {
      return vertex_input_reject(out, false, "null element table",
                                 "vertex input: the element table is NULL with "
                                 "%u elements",
                                 element_count);
   }
   if (signature == NULL && signature_count != 0) {
      return vertex_input_reject(out, false, "null signature",
                                 "vertex input: the input signature is NULL "
                                 "with %u entries",
                                 signature_count);
   }
   if (signature_count > D3D12_GFX_SHADER_KEY_MAX_IO) {
      return vertex_input_reject(out, false, "signature count",
                                 "vertex input: the input signature has %u "
                                 "entries, which exceeds %u",
                                 signature_count,
                                 D3D12_GFX_SHADER_KEY_MAX_IO);
   }
   key = d3d12_element_layout_validate(elements, element_count, reason,
                                       sizeof(reason));
   if (key != NULL) {
      return vertex_input_reject(out, false, key,
                                 "vertex input: the element table is rejected "
                                 "(%s)",
                                 reason);
   }

   /* 属性个数的上限按被读取元素的个数判：未被读取的元素不产生属性，不占上限。 */
   consumed_count = 0;
   for (i = 0; i < element_count; i++) {
      if (find_signature_entry(signature, signature_count,
                               (unsigned)elements[i].InputRegister) != NULL)
         consumed_count++;
   }
   if (consumed_count > caps->max_attributes) {
      return vertex_input_reject(out, true, "attribute count",
                                 "vertex input: the element table has %u "
                                 "elements, the implementation accepts %u "
                                 "vertex attributes",
                                 consumed_count, caps->max_attributes);
   }

   memset(slot_end, 0, sizeof(slot_end));
   memset(slot_span, 0, sizeof(slot_span));
   memset(slot_used, 0, sizeof(slot_used));
   memset(slot_instance, 0, sizeof(slot_instance));
   memset(slot_rate, 0, sizeof(slot_rate));
   consumed_registers = 0;
   used_locations = 0;

   for (i = 0; i < element_count; i++) {
      const D3D12DDIARG_INPUT_ELEMENT_DESC *element = &elements[i];
      const struct d3d12_gfx_shader_io *key_input;
      enum pipe_format pipe;
      VkFormat format;
      uint32_t bytes;
      uint32_t offset;
      uint32_t slot = element->InputSlot;
      unsigned reg = (unsigned)element->InputRegister;
      unsigned location;
      bool consumed;
      bool instance =
         element->InputSlotClass ==
         D3D12DDI_INPUT_CLASSIFICIATION_PER_INSTANCE_DATA;

      consumed = find_signature_entry(signature, signature_count, reg) != NULL;
      bytes = d3d12_format_element_bytes(element->Format);
      if (bytes == 0) {
         return vertex_input_reject(out, false, "element format size",
                                    "vertex input: elements[%u].Format=%u has "
                                    "no element byte count (0 bytes), the "
                                    "format cannot read a vertex buffer "
                                    "element",
                                    i, (unsigned)element->Format);
      }
      /* 偏移与槽内终点对未被读取的元素同样算：同一槽位后面的元素以它的终点为
       * 追加基准，步进字节数取槽内全部元素的最大终点
       * （vkd3d-proton 对全部元素算偏移）。 */
      if (element->AlignedByteOffset == D3D12_ELEMENT_LAYOUT_APPEND) {
         offset = vertex_input_append_offset(slot_end[slot], bytes);
      } else {
         offset = element->AlignedByteOffset;
      }
      if (offset + bytes > slot_span[slot])
         slot_span[slot] = offset + bytes;
      slot_end[slot] = offset + bytes;

      /* 被读取元素的格式能力位为 0 时拒绝：位是调用方经
       * d3d12_format_vertex_buffer_supported 算出的，取数格式不在允许表里时
       * 该位本来就是 0。 */
      if (consumed && (vertex_buffer_ok & (1u << i)) == 0) {
         return vertex_input_reject(
            out, true, "element format",
            "vertex input: elements[%u].Format=%u (vertex pipe format %u) is "
            "not reported with D3D12DDI_FORMAT_SUPPORT_VERTEX_BUFFER",
            i, (unsigned)element->Format,
            (unsigned)d3d12_format_vertex_pipe(element->Format));
      }

      if (!consumed) {
         d3d12_log_once("d3d12_vertex_input_translate",
                        "element not consumed",
                        "d3d12_vertex_input_translate: elements[%u]."
                        "InputRegister=%u has no user entry (SystemValue 0) "
                        "in the vertex shader input signature (%u entries); "
                        "the element is ignored",
                        i, reg, signature_count);
         continue;
      }
      consumed_registers |= 1u << reg;

      pipe = d3d12_format_vertex_pipe(element->Format);
      format = d3d12_panvk_vk_format(pipe);
      if (pipe == PIPE_FORMAT_NONE || format == VK_FORMAT_UNDEFINED) {
         return vertex_input_reject(
            out, true, "element format",
            "vertex input: elements[%u].Format=%u has no Vulkan format "
            "(pipe format=%u, bytes=%u)",
            i, (unsigned)element->Format, (unsigned)pipe, bytes);
      }
      key_input = find_key_input(vertex_key, reg);
      location = key_input != NULL ? key_input->location : reg;
      if (location >= caps->max_attributes || location >= 64) {
         return vertex_input_reject(out, true, "attribute location",
                                    "vertex input: elements[%u] would use "
                                    "location %u, the implementation accepts "
                                    "locations below %u",
                                    i, location, caps->max_attributes);
      }
      if ((used_locations & (1ull << location)) != 0) {
         return vertex_input_reject(out, false, "duplicate location",
                                    "vertex input: elements[%u].InputRegister="
                                    "%u maps to location %u, which another "
                                    "element already uses",
                                    i, reg, location);
      }
      used_locations |= 1ull << location;

      out->attributes[out->attribute_count].location = location;
      out->attributes[out->attribute_count].binding = slot;
      out->attributes[out->attribute_count].format = format;
      out->attributes[out->attribute_count].offset = offset;
      out->attribute_zero_formats[out->attribute_count] =
         vertex_input_zero_format(pipe);
      out->attribute_count++;

      /* 槽位的分类、步进率与上限检查只由被读取的元素触发：未被读取的元素不让
       * 它的槽位产生绑定。 */
      if (!slot_used[slot]) {
         slot_used[slot] = true;
         slot_instance[slot] = instance;
         slot_rate[slot] = (uint32_t)element->InstanceDataStepRate;
         if (instance && slot_rate[slot] == 0 && !caps->zero_divisor) {
            return vertex_input_reject(
               out, true, "instance step rate zero",
               "vertex input: elements[%u].InstanceDataStepRate=0 on input "
               "slot %u needs the zero divisor feature, which the "
               "implementation does not report",
               i, slot);
         }
         if (instance && slot_rate[slot] > 1 &&
             (caps->max_divisor == 0 ||
              slot_rate[slot] > caps->max_divisor)) {
            return vertex_input_reject(
               out, true, "instance step rate",
               "vertex input: elements[%u].InstanceDataStepRate=%u exceeds "
               "the implementation's maxVertexAttribDivisor=%u",
               i, slot_rate[slot], caps->max_divisor);
         }
      }
   }

   /* 绑定描述与 divisor 条目按槽位号从小到大写。步进字节数是槽内元素范围的最大
    * 终点（显式偏移可以回退，因此与追加偏移的基准分开记）；绘制时以顶点缓冲视图
    * 的 StrideInBytes 为准。 */
   for (i = 0; i < D3D12_VERTEX_INPUT_MAX_SLOTS; i++) {
      if (!slot_used[i])
         continue;
      /* Vulkan 的绑定号就是槽位号，须落在 maxVertexInputBindings 之内。 */
      if (i >= caps->max_bindings) {
         return vertex_input_reject(out, true, "binding index",
                                    "vertex input: input slot %u is not below "
                                    "the implementation's "
                                    "maxVertexInputBindings=%u",
                                    i, caps->max_bindings);
      }
      if (out->binding_count >= D3D12_VERTEX_INPUT_MAX_SLOTS) {
         return vertex_input_reject(out, true, "binding count",
                                    "vertex input: input slot %u is the %u-th "
                                    "binding, the input table holds %u",
                                    i, out->binding_count + 1,
                                    D3D12_VERTEX_INPUT_MAX_SLOTS);
      }
      if (slot_span[i] > caps->max_binding_stride) {
         return vertex_input_reject(out, true, "binding stride",
                                    "vertex input: input slot %u spans %u "
                                    "bytes, the implementation accepts strides "
                                    "up to %u",
                                    i, slot_span[i], caps->max_binding_stride);
      }
      out->bindings[out->binding_count].binding = i;
      out->bindings[out->binding_count].stride = slot_span[i];
      out->bindings[out->binding_count].inputRate =
         slot_instance[i] ? VK_VERTEX_INPUT_RATE_INSTANCE
                          : VK_VERTEX_INPUT_RATE_VERTEX;
      out->binding_count++;
      if (slot_instance[i] && slot_rate[i] != 1) {
         out->divisors[out->divisor_count].binding = i;
         out->divisors[out->divisor_count].divisor = slot_rate[i];
         out->divisor_count++;
      }
   }

   /* 签名里有而元素表里没有的用户语义输入：D3D 规则读 0。缺元素的输入挂到零
    * 绑定上：零绑定取 [0, min(32, max_bindings)) 里没有被读取元素占用的最小
    * 槽号，每个这样的输入加一条属性（位置号取顶点键输入表或寄存器号，格式按
    * 签名条目的分量类型取 4 分量的 32 位格式，偏移 0），零绑定本身加一条步长
    * 0、按顶点步进的绑定；绘制段对这一绑定一律绑空缓冲。位置号越过能力、与
    * 已有位置号重复、属性表装不下或找不到空槽时不加，写一次原因（原因键
    * zero binding）。统计与挂接只看被读取元素的寄存器集合，未被读取的元素不
    * 挡这一步。 */
   out->zero_binding = D3D12_VERTEX_INPUT_NO_ZERO_BINDING;
   {
      uint32_t slot_limit = caps->max_bindings < D3D12_VERTEX_INPUT_MAX_SLOTS
                               ? caps->max_bindings
                               : D3D12_VERTEX_INPUT_MAX_SLOTS;
      uint32_t zero_slot = D3D12_VERTEX_INPUT_NO_ZERO_BINDING;
      unsigned slot;

      for (slot = 0; slot < slot_limit; slot++) {
         if (!slot_used[slot]) {
            zero_slot = slot;
            break;
         }
      }

      for (i = 0; i < signature_count; i++) {
         const D3D12DDIARG_SIGNATURE_ENTRY_0012 *entry = &signature[i];
         unsigned reg = (unsigned)entry->Register;
         const struct d3d12_gfx_shader_io *key_input;
         unsigned location;
         VkFormat format;

         if ((unsigned)entry->SystemValue != 0)
            continue;
         if (element_uses_register(consumed_registers, reg))
            continue;
         out->zero_filled_inputs++;

         key_input = find_key_input(vertex_key, reg);
         location = key_input != NULL ? key_input->location : reg;
         format = vertex_input_zero_binding_format(
            (unsigned)entry->RegisterComponentType);

         if (zero_slot == D3D12_VERTEX_INPUT_NO_ZERO_BINDING) {
            d3d12_log_once(
               "d3d12_vertex_input_translate", "zero binding",
               "d3d12_vertex_input_translate: vertex shader input register %u "
               "(location %u) has no element in the input layout and no input "
               "slot below maxVertexInputBindings=%u is free for a zero "
               "binding (%u elements, %u signature entries); the input reads "
               "0 without an attribute",
               reg, location, caps->max_bindings, element_count,
               signature_count);
         } else if (location >= caps->max_attributes || location >= 64) {
            d3d12_log_once(
               "d3d12_vertex_input_translate", "zero binding",
               "d3d12_vertex_input_translate: vertex shader input register %u "
               "would use location %u on the zero binding, the implementation "
               "accepts locations below %u (%u elements, %u signature "
               "entries); the input reads 0 without an attribute",
               reg, location, caps->max_attributes, element_count,
               signature_count);
         } else if ((used_locations & (1ull << location)) != 0) {
            d3d12_log_once(
               "d3d12_vertex_input_translate", "zero binding",
               "d3d12_vertex_input_translate: vertex shader input register %u "
               "maps to location %u on the zero binding, which another input "
               "already uses (%u elements, %u signature entries); the input "
               "reads 0 without an attribute",
               reg, location, element_count, signature_count);
         } else if (out->attribute_count >=
                    D3D12_VERTEX_INPUT_MAX_ATTRIBUTES) {
            d3d12_log_once(
               "d3d12_vertex_input_translate", "zero binding",
               "d3d12_vertex_input_translate: the attribute table holds %u "
               "entries, vertex shader input register %u (location %u) has no "
               "room on the zero binding (%u elements, %u signature entries); "
               "the input reads 0 without an attribute",
               (unsigned)out->attribute_count, reg, location, element_count,
               signature_count);
         } else {
            used_locations |= 1ull << location;
            out->attributes[out->attribute_count].location = location;
            out->attributes[out->attribute_count].binding = zero_slot;
            out->attributes[out->attribute_count].format = format;
            out->attributes[out->attribute_count].offset = 0;
            out->attribute_zero_formats[out->attribute_count] = format;
            out->attribute_count++;
            /* 零绑定的绑定条目只写一次：步长 0、按顶点步进（每个顶点重复同一
             * 份零值，属性按自己的格式取数）。被读取元素占用的槽至多 31 个，
             * 绑定表装得下这一条。 */
            if (out->zero_binding == D3D12_VERTEX_INPUT_NO_ZERO_BINDING) {
               out->zero_binding = zero_slot;
               out->bindings[out->binding_count].binding = zero_slot;
               out->bindings[out->binding_count].stride = 0;
               out->bindings[out->binding_count].inputRate =
                  VK_VERTEX_INPUT_RATE_VERTEX;
               out->binding_count++;
            }
         }

         /* 读 0 的原因行照写，句末带出零绑定的槽号；没有零绑定时保持原句。 */
         if (out->zero_binding != D3D12_VERTEX_INPUT_NO_ZERO_BINDING) {
            d3d12_log_once("d3d12_vertex_input_translate",
                           "input without element",
                           "d3d12_vertex_input_translate: vertex shader input "
                           "register %u (mask 0x%x, no semantic name in the DDI "
                           "signature) has no element in the input layout (%u "
                           "elements, %u signature entries); it reads 0 by the "
                           "D3D rule on the zero binding slot %u",
                           reg, (unsigned)entry->Mask & 0xfu, element_count,
                           signature_count, out->zero_binding);
         } else {
            d3d12_log_once("d3d12_vertex_input_translate",
                           "input without element",
                           "d3d12_vertex_input_translate: vertex shader input "
                           "register %u (mask 0x%x, no semantic name in the DDI "
                           "signature) has no element in the input layout (%u "
                           "elements, %u signature entries); it reads 0 by the "
                           "D3D rule",
                           reg, (unsigned)entry->Mask & 0xfu, element_count,
                           signature_count);
         }
      }
   }

   return NULL;
}
