/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 缓冲 UAV 清除的纯函数（模块文档 rk3588gpu-win/docs/d3d12/commands/uav-clear/）。
 *
 * 两个清除入口的判定收在这里：由视图参数核对视图、由四个值算出一个元素的
 * 图案、由矩形与视图参数算出一段字节区间，并决定这一段走 vkCmdFillBuffer
 * 还是内部计算着色器。全部是 static inline，不做系统调用、不读模块状态、不
 * 写日志。调用方拿错误结构与原因串去写日志，拿计划结构去录命令。
 *
 * 矩形以视图为原点：视图参数里的首元素是视图第一个元素的序号，元素个数是
 * 视图的元素数。矩形按元素序号给出，换算是
 * 字节偏移 = 元素序号 × 元素字节数，按 64 位做（d3d12_uav_clear_rect_bytes）。
 *
 * R9G9B9E5_SHAREDEXP 的整数清除按 vkd3d-proton 单独打包：前三个值各取低 9 位
 * 放在第 0、9、18 位，第四个值取低 5 位放在第 27 位
 * [参考: ext-src/vkd3d-proton/libs/vkd3d/command.c:16312-16317]。pipe 格式的
 * 通道表把 5 位指数记成 VOID 通道、第四个分量是常量 1，按通道表逐分量截断时
 * 第四个值写不进去。
 *
 * 图案按 4 字节字给出：元素 1、2 字节时先拼满一个字，元素 4、8、12、16 字节
 * 按字节序拆成 1～4 个字，所有字相同时收到一个字——此时图案按 4 字节重复，
 * 区间又按 4 字节对齐时可用 vkCmdFillBuffer 填；否则交给内部计算着色器的
 * clear_buffer（模块文档 rk3588gpu-win/docs/d3d12/commands/dispatch/design.md 的微模块
 * D12-CMD-DISP-ISH）。原始与结构化视图没有格式：整数清除按 R32_UINT 取第一个
 * 值，浮点清除写原因拒绝（与 vkd3d-proton 相同）。
 *
 * 拒绝时交出类别（enum d3d12_uav_clear_reason，调用方按它取日志键）与一段英
 * 文原因串，对象固定为 UAV clear，并写出视图类别、字段与取值。参数不合法时
 * 为 E_INVALIDARG。err 可以为空：只要判定、不写日志的调用方传空。成功时不改
 * err。
 *
 * 计划函数（d3d12_uav_clear_view_plan、d3d12_uav_clear_rect_plan）收视图起点
 * 在资源里的字节偏移，计划按资源里的绝对位置算：视图起点不按 4 字节对齐时
 * 区间也不对齐，计划走内部计算着色器而不是填充。命令一侧只调这两个函数。
 *
 * 文档：D12-CMD-UCLR
 */

#ifndef D3D12_UAV_CLEAR_RULES_H
#define D3D12_UAV_CLEAR_RULES_H

#include "d3d12_adapter.h"
#include "d3d12_descriptor_heap_rules.h"
#include "d3d12_format.h"

#include "util/format/u_format.h"
#include "util/half_float.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* 一条原因串的上限。调用方读取 err->reason，不另行分配。 */
#define D3D12_UAV_CLEAR_REASON_MAX 320

/* 元素最多 16 字节：类型化缓冲的格式最大是 R32G32B32A32（16 字节）。原始与
 * 结构化视图的元素大小另算（结构化是步长，只影响矩形的换算，图案仍是一个
 * 字）。 */
#define D3D12_UAV_CLEAR_ELEMENT_MAX 16u

/* 拒绝的类别：每一类拒绝一个取值，调用方按它查日志键（同一类只写第一次、
 * 之后计数），不按原因串的措辞判断类别。NONE 表示没有拒绝。 */
enum d3d12_uav_clear_reason {
   D3D12_UAV_CLEAR_REASON_NONE = 0,
   D3D12_UAV_CLEAR_REASON_VIEW_NULL,
   D3D12_UAV_CLEAR_REASON_NOT_UAV_VIEW,
   D3D12_UAV_CLEAR_REASON_RAW_ELEMENT_BYTES,
   D3D12_UAV_CLEAR_REASON_STRUCTURED_FORMAT,
   D3D12_UAV_CLEAR_REASON_STRUCTURED_STRIDE,
   D3D12_UAV_CLEAR_REASON_TYPED_FORMAT,
   D3D12_UAV_CLEAR_REASON_TYPED_ELEMENT_BYTES,
   D3D12_UAV_CLEAR_REASON_ELEMENT_SIZE,
   D3D12_UAV_CLEAR_REASON_TYPED_LAYOUT,
   D3D12_UAV_CLEAR_REASON_COMPONENT_SIZE,
   D3D12_UAV_CLEAR_REASON_COMPONENT_SHIFT,
   D3D12_UAV_CLEAR_REASON_COMPONENT_CROSS,
   D3D12_UAV_CLEAR_REASON_ELEMENT_NULL,
   D3D12_UAV_CLEAR_REASON_VALUES_NULL,
   D3D12_UAV_CLEAR_REASON_FLOAT_WITHOUT_FORMAT,
   D3D12_UAV_CLEAR_REASON_FLOAT_INTEGER_FORMAT,
   D3D12_UAV_CLEAR_REASON_FLOAT_PACKING,
   D3D12_UAV_CLEAR_REASON_RECT_ARRAY,
   D3D12_UAV_CLEAR_REASON_RECT_NULL,
   D3D12_UAV_CLEAR_REASON_RECT_NEGATIVE,
   D3D12_UAV_CLEAR_REASON_RANGE_NULL,
   D3D12_UAV_CLEAR_REASON_PLAN_NULL,
   D3D12_UAV_CLEAR_REASON_PLAN_ELEMENT,
   D3D12_UAV_CLEAR_REASON_PLAN_OVERFLOW,
   D3D12_UAV_CLEAR_REASON_PLAN_WORDS,
   D3D12_UAV_CLEAR_REASON_COUNT,
};

/* 一次拒绝：类别、调用方要返回的 HRESULT 与写进日志的英文原因串。 */
struct d3d12_uav_clear_rules_error {
   HRESULT hr;
   enum d3d12_uav_clear_reason code;
   char reason[D3D12_UAV_CLEAR_REASON_MAX];
};

/* 一段区间怎么录。EMPTY 表示区间的起点不小于终点，什么也不做。 */
enum d3d12_uav_clear_path {
   D3D12_UAV_CLEAR_PATH_EMPTY = 0,
   D3D12_UAV_CLEAR_PATH_FILL = 1,
   D3D12_UAV_CLEAR_PATH_SHADER = 2,
};

/* 一个元素的图案。words 是元素按 32 位字给出的图案，word_count 是图案的字数
 * （1～4；所有字相同时收到 1）：元素 1、2 字节时先拼满一个字，元素 4～16
 * 字节按字节序拆字。element_bytes 是矩形的换算单位：原始视图是 4，类型化
 * 视图是格式的元素字节数，结构化视图是步长。 */
struct d3d12_uav_clear_element {
   uint32_t words[4];
   uint32_t word_count;
   uint32_t element_bytes;
};

/* 一段区间怎么录。offset 与 size 相对资源起点（计划函数收视图起点的字节
 * 偏移）；first_word 是首字的字序号（相对资源起点，含 head_bytes 的那个字）；
 * word_count 是触碰的字数。路径为
 * FILL 时用 pattern[0] 填 size 字节，其余三项不用；路径为 SHADER 时把
 * pattern 的前 pattern_words 个字交给 clear_buffer，phase0 是首字的图案相位，
 * head_bytes 与 tail_bytes 是首字开头与末字结尾保留的字节数。 */
struct d3d12_uav_clear_plan {
   enum d3d12_uav_clear_path path;
   uint64_t offset;
   uint64_t size;
   uint64_t first_word;
   uint32_t word_count;
   uint32_t head_bytes;
   uint32_t tail_bytes;
   uint32_t phase0;
   uint32_t pattern[4];
   uint32_t pattern_words;
};

/* 记一次拒绝：写类别、原因与调用方要返回的 HRESULT，本身返回 0，调用方直接
 * `return d3d12_uav_clear_fail(...)`。err 可以为空。 */
static inline int
d3d12_uav_clear_fail(struct d3d12_uav_clear_rules_error *err, HRESULT hr,
                     enum d3d12_uav_clear_reason code, const char *fmt, ...)
{
   va_list ap;

   if (err != NULL) {
      err->hr = hr;
      err->code = code;
      va_start(ap, fmt);
      vsnprintf(err->reason, sizeof(err->reason), fmt, ap);
      va_end(ap);
      err->reason[sizeof(err->reason) - 1] = '\0';
   }
   return 0;
}

/* 视图类别名，与 enum d3d12_descriptor_view_kind 的枚举名相同。 */
static inline const char *
d3d12_uav_clear_kind_name(unsigned kind)
{
   switch (kind) {
   case D3D12_DESCRIPTOR_VIEW_NONE:
      return "NONE";
   case D3D12_DESCRIPTOR_VIEW_CBV:
      return "CBV";
   case D3D12_DESCRIPTOR_VIEW_SRV_RAW:
      return "SRV_RAW";
   case D3D12_DESCRIPTOR_VIEW_SRV_STRUCTURED:
      return "SRV_STRUCTURED";
   case D3D12_DESCRIPTOR_VIEW_SRV_TYPED:
      return "SRV_TYPED";
   case D3D12_DESCRIPTOR_VIEW_UAV_RAW:
      return "UAV_RAW";
   case D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED:
      return "UAV_STRUCTURED";
   case D3D12_DESCRIPTOR_VIEW_UAV_TYPED:
      return "UAV_TYPED";
   default:
      return "UNKNOWN";
   }
}

static inline int
d3d12_uav_clear_is_uav(unsigned kind)
{
   return kind == D3D12_DESCRIPTOR_VIEW_UAV_RAW ||
          kind == D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED ||
          kind == D3D12_DESCRIPTOR_VIEW_UAV_TYPED;
}

/* 类型化视图的视图参数与它所写的格式是否一致。一致时写出 pipe 格式与它的
 * 描述，返回 1；否则写原因、返回 0。 */
static inline int
d3d12_uav_clear_typed_format(const struct d3d12_descriptor_view *view,
                             enum pipe_format *pipe_out,
                             const struct util_format_description **desc_out,
                             struct d3d12_uav_clear_rules_error *err)
{
   enum pipe_format pipe;
   const struct util_format_description *desc;
   unsigned bytes;

   pipe = d3d12_format_to_pipe((DXGI_FORMAT)view->format);
   bytes = d3d12_format_element_bytes((DXGI_FORMAT)view->format);
   if (pipe == PIPE_FORMAT_NONE || bytes == 0) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_TYPED_FORMAT,
         "UAV clear: view kind UAV_TYPED, format=%u is not a typed buffer "
         "format",
         view->format);
   }
   if (bytes != view->element_bytes) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_TYPED_ELEMENT_BYTES,
         "UAV clear: view kind UAV_TYPED, format=%u has element bytes=%u but "
         "the view parameters give element bytes=%u",
         view->format, bytes, view->element_bytes);
   }
   if (bytes > D3D12_UAV_CLEAR_ELEMENT_MAX || (bytes > 4 && (bytes % 4) != 0)) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_ELEMENT_SIZE,
         "UAV clear: view kind UAV_TYPED, format=%u element bytes=%u is not 1, "
         "2, 4, 8, 12 or 16",
         view->format, bytes);
   }
   desc = util_format_description(pipe);
   if (desc == NULL || desc->colorspace != UTIL_FORMAT_COLORSPACE_RGB ||
       desc->block.width != 1 || desc->block.height != 1 ||
       desc->nr_channels == 0) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_TYPED_LAYOUT,
         "UAV clear: view kind UAV_TYPED, format=%u pipe=%u is not an "
         "uncompressed RGBA format",
         view->format, (unsigned)pipe);
   }
   *pipe_out = pipe;
   *desc_out = desc;
   return 1;
}

/* 视图参数是否可用于清除：类别是三种 UAV 之一，元素字节数与类别、格式一致。
 * 收下返回 1；拒绝返回 0，并（err 非空时）写出原因。元素个数为 0 的视图不拒绝：
 * 它的区间长度为 0，什么也不清。 */
static inline int
d3d12_uav_clear_view_check(const struct d3d12_descriptor_view *view,
                           struct d3d12_uav_clear_rules_error *err)
{
   enum pipe_format pipe;
   const struct util_format_description *desc;

   if (view == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_VIEW_NULL,
                                       "UAV clear: view=NULL");
   }

   switch (view->kind) {
   case D3D12_DESCRIPTOR_VIEW_UAV_RAW:
      if (view->element_bytes != 4) {
         return (int)d3d12_uav_clear_fail(
            err, E_INVALIDARG,
            D3D12_UAV_CLEAR_REASON_RAW_ELEMENT_BYTES,
            "UAV clear: view kind UAV_RAW, element bytes=%u is not 4",
            view->element_bytes);
      }
      return 1;
   case D3D12_DESCRIPTOR_VIEW_UAV_STRUCTURED:
      if (view->format != (uint32_t)DXGI_FORMAT_UNKNOWN) {
         return (int)d3d12_uav_clear_fail(
            err, E_INVALIDARG,
            D3D12_UAV_CLEAR_REASON_STRUCTURED_FORMAT,
            "UAV clear: view kind UAV_STRUCTURED, format=%u is not "
            "DXGI_FORMAT_UNKNOWN (0)",
            view->format);
      }
      if (view->element_bytes == 0) {
         return (int)d3d12_uav_clear_fail(
            err, E_INVALIDARG,
            D3D12_UAV_CLEAR_REASON_STRUCTURED_STRIDE,
            "UAV clear: view kind UAV_STRUCTURED, element bytes=0");
      }
      return 1;
   case D3D12_DESCRIPTOR_VIEW_UAV_TYPED:
      return d3d12_uav_clear_typed_format(view, &pipe, &desc, err);
   default:
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_NOT_UAV_VIEW,
         "UAV clear: view kind=%u (%s) is not a UAV view",
         view->kind, d3d12_uav_clear_kind_name(view->kind));
   }
}

/* 元素 1、2 字节时把元素值填满一个字。多字节的图案按元素值重复：元素 1 字节
 * 时字节 × 0x01010101，2 字节时 16 位值 × 0x00010001。 */
static inline uint32_t
d3d12_uav_clear_splat(uint32_t value, unsigned element_bytes)
{
   switch (element_bytes) {
   case 1:
      return (value & 0xffu) * 0x01010101u;
   case 2:
      return (value & 0xffffu) * 0x00010001u;
   default:
      return value;
   }
}

/* 字数组里所有元素相同（或只有一个）时，把字数收到 1：图案按 4 字节重复。 */
static inline void
d3d12_uav_clear_collapse(struct d3d12_uav_clear_element *element)
{
   uint32_t i;

   if (element->word_count <= 1)
      return;
   for (i = 1; i < element->word_count; i++) {
      if (element->words[i] != element->words[0])
         return;
   }
   element->word_count = 1;
}

/* 由视图参数与四个整数求一个元素的图案（ClearUnorderedAccessViewUint）。
 * 原始与结构化视图按 R32_UINT 取第一个值，其余三个值不用；结构化视图的整个
 * 步长都填这个字。类型化的视图按格式逐分量截断：按 pipe 格式的通道布局把
 * 第 i 个值放进从低位起第 i 个逻辑分量，超出通道位宽的高位截掉；
 * R9G9B9E5_SHAREDEXP 按 9/9/9/5 位单独打包（文件头注释）。收下返回 1；拒绝返回 0，
 * 并（err 非空时）写出原因。 */
static inline int
d3d12_uav_clear_element_uint(const struct d3d12_descriptor_view *view,
                             const uint32_t values[4],
                             struct d3d12_uav_clear_element *out,
                             struct d3d12_uav_clear_rules_error *err)
{
   enum pipe_format pipe;
   const struct util_format_description *desc;
   uint32_t packed[4] = { 0, 0, 0, 0 };
   uint32_t i;

   if (out == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_ELEMENT_NULL,
                                       "UAV clear: element=NULL");
   }
   memset(out, 0, sizeof(*out));
   if (!d3d12_uav_clear_view_check(view, err))
      return 0;
   if (values == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_VALUES_NULL,
                                       "UAV clear: values=NULL");
   }

   if (view->kind != D3D12_DESCRIPTOR_VIEW_UAV_TYPED) {
      out->words[0] = values[0];
      out->word_count = 1;
      out->element_bytes = view->element_bytes;
      return 1;
   }

   if (!d3d12_uav_clear_typed_format(view, &pipe, &desc, err))
      return 0;

   /* 共享指数格式：四个值按 9/9/9/5 位打包（文件头注释）。 */
   if (pipe == PIPE_FORMAT_R9G9B9E5_FLOAT) {
      out->words[0] = (values[0] & 0x1ffu) | ((values[1] & 0x1ffu) << 9) |
                      ((values[2] & 0x1ffu) << 18) |
                      ((values[3] & 0x1fu) << 27);
      out->word_count = 1;
      out->element_bytes = view->element_bytes;
      return 1;
   }

   for (i = 0; i < 4; i++) {
      const struct util_format_channel_description *channel;
      unsigned swizzle = desc->swizzle[i];
      unsigned shift;
      unsigned word;
      unsigned offset;
      uint32_t mask;
      uint32_t bits;

      /* 0 与 1 是常量，没有对应的通道。 */
      if (swizzle > PIPE_SWIZZLE_W)
         continue;
      channel = &desc->channel[swizzle];
      if (channel->type == UTIL_FORMAT_TYPE_VOID || channel->size == 0)
         continue;
      if (channel->size > 32 ||
          (uint64_t)channel->shift + channel->size >
             (uint64_t)view->element_bytes * 8u) {
         return (int)d3d12_uav_clear_fail(
            err, E_INVALIDARG,
            D3D12_UAV_CLEAR_REASON_COMPONENT_SIZE,
            "UAV clear: view kind UAV_TYPED, format=%u component %u size=%u "
            "shift=%u does not fit in element bytes=%u",
            view->format, i, channel->size, channel->shift,
            view->element_bytes);
      }

      mask = channel->size >= 32 ? 0xffffffffu
                                 : ((1u << channel->size) - 1u);
      bits = values[i] & mask;
      shift = channel->shift;
      word = shift / 32u;
      offset = shift % 32u;
      if (word >= D3D12_UAV_CLEAR_ELEMENT_MAX / 4u) {
         return (int)d3d12_uav_clear_fail(
            err, E_INVALIDARG,
            D3D12_UAV_CLEAR_REASON_COMPONENT_SHIFT,
            "UAV clear: view kind UAV_TYPED, format=%u component %u shift=%u "
            "is beyond element bytes=%u",
            view->format, i, shift, view->element_bytes);
      }
      if (offset + channel->size > 32u &&
          word + 1 >= D3D12_UAV_CLEAR_ELEMENT_MAX / 4u) {
         return (int)d3d12_uav_clear_fail(
            err, E_INVALIDARG,
            D3D12_UAV_CLEAR_REASON_COMPONENT_CROSS,
            "UAV clear: view kind UAV_TYPED, format=%u component %u shift=%u "
            "crosses the end of element bytes=%u",
            view->format, i, shift, view->element_bytes);
      }
      packed[word] |= bits << offset;
      if (offset + channel->size > 32u)
         packed[word + 1] |= bits >> (32u - offset);
   }

   out->element_bytes = view->element_bytes;
   switch (view->element_bytes) {
   case 1:
   case 2:
      out->words[0] = d3d12_uav_clear_splat(packed[0], view->element_bytes);
      out->word_count = 1;
      break;
   case 4:
      out->words[0] = packed[0];
      out->word_count = 1;
      break;
   case 8:
   case 12:
   case 16:
      out->word_count = view->element_bytes / 4u;
      for (i = 0; i < out->word_count; i++)
         out->words[i] = packed[i];
      d3d12_uav_clear_collapse(out);
      break;
   default:
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_ELEMENT_SIZE,
         "UAV clear: view kind UAV_TYPED, element bytes=%u is not 1, 2, 4, 8, "
         "12 or 16",
         view->element_bytes);
   }
   return 1;
}

/* 由视图参数与四个浮点值求一个元素的图案（ClearUnorderedAccessViewFloat）。
 * 只收类型化视图：格式化视图按 pipe 格式的打包函数换算并钳到格式的范围
 * （UNORM、SNORM 与半精度等格式都按格式写）；纯整数格式写原因拒绝。原始与
 * 结构化视图没有格式，浮点清除写原因拒绝（vkd3d-proton 同样拒绝）。收下回
 * 1；拒绝返回 0，并（err 非空时）写出原因。 */
static inline int
d3d12_uav_clear_element_float(const struct d3d12_descriptor_view *view,
                              const float values[4],
                              struct d3d12_uav_clear_element *out,
                              struct d3d12_uav_clear_rules_error *err)
{
   enum pipe_format pipe;
   const struct util_format_description *desc;
   const struct util_format_pack_description *pack;
   uint8_t bytes[D3D12_UAV_CLEAR_ELEMENT_MAX];
   uint32_t i;

   if (out == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_ELEMENT_NULL,
                                       "UAV clear: element=NULL");
   }
   memset(out, 0, sizeof(*out));
   if (!d3d12_uav_clear_view_check(view, err))
      return 0;
   if (values == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_VALUES_NULL,
                                       "UAV clear: values=NULL");
   }

   if (view->kind != D3D12_DESCRIPTOR_VIEW_UAV_TYPED) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_FLOAT_WITHOUT_FORMAT,
         "UAV clear: view kind=%u (%s) has no format, a float clear needs a "
         "typed buffer view",
         view->kind, d3d12_uav_clear_kind_name(view->kind));
   }

   if (!d3d12_uav_clear_typed_format(view, &pipe, &desc, err))
      return 0;
   if (util_format_is_pure_uint(pipe) || util_format_is_pure_sint(pipe)) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_FLOAT_INTEGER_FORMAT,
         "UAV clear: view kind UAV_TYPED, format=%u is an integer format, a "
         "float clear needs a float, unorm or snorm format",
         view->format);
   }
   pack = util_format_pack_description(pipe);
   if (pack == NULL || pack->pack_rgba_float == NULL) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_FLOAT_PACKING,
         "UAV clear: view kind UAV_TYPED, format=%u has no float packing "
         "function",
         view->format);
   }

   memset(bytes, 0, sizeof(bytes));
   util_format_pack_rgba(pipe, bytes, values, 1);

   out->element_bytes = view->element_bytes;
   switch (view->element_bytes) {
   case 1:
   case 2:
      memcpy(&out->words[0], bytes, view->element_bytes);
      out->words[0] = d3d12_uav_clear_splat(out->words[0], view->element_bytes);
      out->word_count = 1;
      break;
   case 4:
      memcpy(&out->words[0], bytes, 4);
      out->word_count = 1;
      break;
   case 8:
   case 12:
   case 16:
      out->word_count = view->element_bytes / 4u;
      for (i = 0; i < out->word_count; i++)
         memcpy(&out->words[i], bytes + i * 4u, 4);
      d3d12_uav_clear_collapse(out);
      break;
   default:
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_ELEMENT_SIZE,
         "UAV clear: view kind UAV_TYPED, element bytes=%u is not 1, 2, 4, 8, "
         "12 or 16",
         view->element_bytes);
   }
   return 1;
}

/* 矩形到字节区间，相对视图起点。Left 与 Right 是元素序号，Right 不含在内：
 * Top 与 Bottom 对缓冲没有意义，不看。Left 不小于元素个数、或 Right 不大于
 * Left 时区间为空（偏移与长度都写 0）；Right 越过元素个数时按元素个数截断。
 * Left 或 Right 为负时写原因、返回 0。 */
static inline int
d3d12_uav_clear_rect_bytes(const struct d3d12_descriptor_view *view,
                           const RECT *rect, uint64_t *offset, uint64_t *size,
                           struct d3d12_uav_clear_rules_error *err)
{
   uint64_t element_bytes;
   uint64_t count;
   uint64_t left;
   uint64_t right;

   if (view == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_VIEW_NULL,
                                       "UAV clear: view=NULL");
   }
   if (rect == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_RECT_NULL,
                                       "UAV clear: rect=NULL");
   }
   if (offset == NULL || size == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_RANGE_NULL,
                                       "UAV clear: range=NULL");
   }
   *offset = 0;
   *size = 0;

   if (rect->left < 0 || rect->right < 0) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_RECT_NEGATIVE,
         "UAV clear: rect=(%ld,%ld,%ld,%ld) has a negative Left or Right",
         (long)rect->left, (long)rect->top, (long)rect->right,
         (long)rect->bottom);
   }

   element_bytes = view->element_bytes;
   count = view->element_count;
   left = (uint64_t)rect->left;
   right = (uint64_t)rect->right;
   if (left >= count || right <= left)
      return 1;
   if (right > count)
      right = count;

   *offset = left * element_bytes;
   *size = (right - left) * element_bytes;
   return 1;
}

/* 由元素图案与字节区间给出录制计划。区间为空时路径为 EMPTY。图案只有一个
 * 字、区间按 4 字节对齐且长度放得进 32 位时走填充（PanVK 的填充经 vk_meta，
 * 推常量里的长度是 32 位）；否则走内部计算着色器，字数超出 32 位时写原因
 * 拒绝。 */
static inline int
d3d12_uav_clear_range_plan(const struct d3d12_uav_clear_element *element,
                           uint64_t offset, uint64_t size,
                           struct d3d12_uav_clear_plan *out,
                           struct d3d12_uav_clear_rules_error *err)
{
   uint64_t end;
   uint64_t words;
   uint32_t head;
   uint32_t tail;
   uint32_t i;

   if (out == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_PLAN_NULL,
                                       "UAV clear: plan=NULL");
   }
   memset(out, 0, sizeof(*out));
   if (element == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_ELEMENT_NULL,
                                       "UAV clear: element=NULL");
   }
   if (element->word_count == 0 || element->word_count > 4 ||
       element->element_bytes == 0) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_PLAN_ELEMENT,
         "UAV clear: element word count=%u element bytes=%u is not valid",
         element->word_count, element->element_bytes);
   }

   out->offset = offset;
   out->size = size;
   for (i = 0; i < element->word_count; i++)
      out->pattern[i] = element->words[i];
   out->pattern_words = element->word_count;

   if (size == 0) {
      out->path = D3D12_UAV_CLEAR_PATH_EMPTY;
      return 1;
   }

   if (offset > UINT64_MAX - size || size > UINT64_MAX - 8u) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_PLAN_OVERFLOW,
                                       "UAV clear: offset=%llu size=%llu "
                                       "overflows",
                                       (unsigned long long)offset,
                                       (unsigned long long)size);
   }
   head = (uint32_t)(offset % 4u);
   end = offset + size;
   tail = (uint32_t)((4u - (end % 4u)) % 4u);
   out->first_word = offset / 4u;
   out->head_bytes = head;
   out->tail_bytes = tail;
   out->phase0 = element->word_count > 1
                    ? (uint32_t)(out->first_word % element->word_count)
                    : 0;

   if (element->word_count == 1 && head == 0 && tail == 0 &&
       size <= UINT32_MAX) {
      out->path = D3D12_UAV_CLEAR_PATH_FILL;
      return 1;
   }

   words = (size + head + tail) / 4u;
   if (words == 0 || words > UINT32_MAX) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_PLAN_WORDS,
         "UAV clear: offset=%llu size=%llu needs %llu words, which does not fit "
         "in 32 bits",
         (unsigned long long)offset, (unsigned long long)size,
         (unsigned long long)words);
   }
   out->word_count = (uint32_t)words;
   out->path = D3D12_UAV_CLEAR_PATH_SHADER;
   return 1;
}

/* 由视图参数、元素图案与一个矩形给出录制计划。view_start 是视图起点在资源里
 * 的字节偏移（首元素 × 元素字节数）；矩形先换成相对视图起点的区间，再加上
 * view_start，计划按资源里的绝对位置算。矩形到字节区间的拒绝先于计划本身。
 * 收下返回 1；拒绝返回 0。 */
static inline int
d3d12_uav_clear_rect_plan(const struct d3d12_descriptor_view *view,
                          const struct d3d12_uav_clear_element *element,
                          const RECT *rect, uint64_t view_start,
                          struct d3d12_uav_clear_plan *out,
                          struct d3d12_uav_clear_rules_error *err)
{
   uint64_t offset;
   uint64_t size;

   if (!d3d12_uav_clear_rect_bytes(view, rect, &offset, &size, err))
      return 0;
   if (offset > UINT64_MAX - view_start) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_PLAN_OVERFLOW,
                                       "UAV clear: view start=%llu plus rect "
                                       "offset=%llu overflows",
                                       (unsigned long long)view_start,
                                       (unsigned long long)offset);
   }
   return d3d12_uav_clear_range_plan(element, view_start + offset, size, out,
                                     err);
}

/* 整个视图的计划（NumRects 为 0 时用它）：区间从 view_start 起、长度是元素个数
 * × 元素字节数。收下返回 1；拒绝返回 0。 */
static inline int
d3d12_uav_clear_view_plan(const struct d3d12_descriptor_view *view,
                          const struct d3d12_uav_clear_element *element,
                          uint64_t view_start,
                          struct d3d12_uav_clear_plan *out,
                          struct d3d12_uav_clear_rules_error *err)
{
   uint64_t size;

   if (view == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_VIEW_NULL,
                                       "UAV clear: view=NULL");
   }
   size = (uint64_t)view->element_count * (uint64_t)view->element_bytes;
   return d3d12_uav_clear_range_plan(element, view_start, size, out, err);
}

/* 矩形数组的参数核对：个数非 0 时指针不能为空。收下返回 1；拒绝返回 0，并
 * （err 非空时）写出个数与指针。 */
static inline int
d3d12_uav_clear_rects_check(uint32_t num_rects, const RECT *rects,
                            struct d3d12_uav_clear_rules_error *err)
{
   if (num_rects != 0 && rects == NULL) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG,
         D3D12_UAV_CLEAR_REASON_RECT_ARRAY,
         "UAV clear: NumRects=%u but pRects=NULL; the whole view is not "
         "cleared",
         num_rects);
   }
   return 1;
}

/* ---- 纹理视图的清除值 ------------------------------------------------------ */

/* 清除值的类别：四个分量按无符号整数、有符号整数或浮点解释。后端表的清除值
 * 接口只收四个 32 位字（整张清除与通道内清附件都按位复制进
 * VkClearColorValue），类别决定这四个字的读法。 */
enum d3d12_uav_clear_value_class {
   D3D12_UAV_CLEAR_VALUE_UINT = 0,
   D3D12_UAV_CLEAR_VALUE_SINT = 1,
   D3D12_UAV_CLEAR_VALUE_FLOAT = 2,
};

/* 一张纹理视图的清除值：bits[0..3] 按 R、G、B、A 排，按 cls 读成 uint32、int32
 * 或 float32 的位。 */
struct d3d12_uav_clear_value {
   enum d3d12_uav_clear_value_class cls;
   uint32_t bits[4];
};

/* 一个浮点值的位。清除值按 32 位字交给后端，浮点分量在这里换成位。 */
static inline uint32_t
d3d12_uav_clear_float_bits(float value)
{
   uint32_t bits;

   memcpy(&bits, &value, sizeof(bits));
   return bits;
}

/* 由视图参数与四个值求一张纹理视图的清除值（两个清除入口的纹理一支）。
 *
 * 整数清除（is_float 为假）按 D3D11.3 功能规格的规则逐分量截断成位串：第 i 个
 * 值放进第 i 个逻辑分量，超出该分量位宽的高位截掉；随后按格式的通道类别解码，
 * UINT 格式的原值放进 uint32，SINT 格式的符号扩展后放进 int32，UNORM、SNORM、
 * 半精度与单精度浮点解码成 float32（R8G8B8A8_UNORM 的 0x40 换成 64/255）。
 *
 * 浮点清除（is_float 为真）只收 FLOAT、UNORM、SNORM 格式，四个值按浮点原样
 * 交出——SNORM 与 UNORM 的钳位交给硬件的清除；纯整数格式的操作在 D3D12 里无效
 * （运行时不会交下来），写原因拒绝。
 *
 * 收下返回 1 并写 *out；拒绝返回 0，并（err 非空时）写出原因。视图类别不是
 * UAV_TEXTURE、格式换不出 pipe 格式、通道的类别或位宽换算不出清除值（例如 11 位
 * 浮点、共享指数格式）时拒绝。 */
static inline int
d3d12_uav_clear_texture_value(const struct d3d12_descriptor_view *view,
                              const uint32_t values[4], int is_float,
                              struct d3d12_uav_clear_value *out,
                              struct d3d12_uav_clear_rules_error *err)
{
   enum pipe_format pipe;
   const struct util_format_description *desc;
   /* 见过的通道类别：1 无符号整数、2 有符号整数、4 浮点。 */
   unsigned seen = 0;
   unsigned i;

   if (out == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_ELEMENT_NULL,
                                       "UAV clear: value=NULL");
   }
   memset(out, 0, sizeof(*out));
   if (view == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_VIEW_NULL,
                                       "UAV clear: view=NULL");
   }
   if (values == NULL) {
      return (int)d3d12_uav_clear_fail(err, E_INVALIDARG,
                                       D3D12_UAV_CLEAR_REASON_VALUES_NULL,
                                       "UAV clear: values=NULL");
   }
   if (view->kind != D3D12_DESCRIPTOR_VIEW_UAV_TEXTURE) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG, D3D12_UAV_CLEAR_REASON_NOT_UAV_VIEW,
         "UAV clear: view kind=%u is not a texture UAV view", view->kind);
   }

   pipe = d3d12_format_to_pipe((DXGI_FORMAT)view->format);
   if (pipe == PIPE_FORMAT_NONE) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG, D3D12_UAV_CLEAR_REASON_TYPED_FORMAT,
         "UAV clear: view kind UAV_TEXTURE, format=%u is not a view format",
         view->format);
   }
   desc = util_format_description(pipe);
   if (desc == NULL || desc->colorspace != UTIL_FORMAT_COLORSPACE_RGB ||
       desc->block.width != 1 || desc->block.height != 1 ||
       desc->nr_channels == 0) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG, D3D12_UAV_CLEAR_REASON_TYPED_LAYOUT,
         "UAV clear: view kind UAV_TEXTURE, format=%u pipe=%u is not an "
         "uncompressed RGBA format",
         view->format, (unsigned)pipe);
   }

   if (is_float) {
      if (util_format_is_pure_uint(pipe) || util_format_is_pure_sint(pipe)) {
         return (int)d3d12_uav_clear_fail(
            err, E_INVALIDARG,
            D3D12_UAV_CLEAR_REASON_FLOAT_INTEGER_FORMAT,
            "UAV clear: view kind UAV_TEXTURE, format=%u is an integer format, "
            "a float clear needs a float, unorm or snorm format",
            view->format);
      }
      out->cls = D3D12_UAV_CLEAR_VALUE_FLOAT;
      memcpy(out->bits, values, sizeof(out->bits));
      return 1;
   }

   for (i = 0; i < 4; i++) {
      unsigned swizzle = desc->swizzle[i];
      const struct util_format_channel_description *channel;
      uint32_t mask, bits;
      unsigned size;

      /* 0 与 1 是常量分量，格式里没有对应的通道；清除值只读格式有的分量，
       * 这一项留 0。 */
      if (swizzle > PIPE_SWIZZLE_W)
         continue;
      channel = &desc->channel[swizzle];
      size = channel->size;
      if (channel->type == UTIL_FORMAT_TYPE_VOID || size == 0)
         continue;
      if (size > 32) {
         return (int)d3d12_uav_clear_fail(
            err, E_INVALIDARG, D3D12_UAV_CLEAR_REASON_COMPONENT_SIZE,
            "UAV clear: view kind UAV_TEXTURE, format=%u component %u size=%u "
            "does not fit in a clear value",
            view->format, i, size);
      }

      mask = size >= 32 ? 0xffffffffu : ((1u << size) - 1u);
      bits = values[i] & mask;
      switch (channel->type) {
      case UTIL_FORMAT_TYPE_UNSIGNED:
         if (channel->normalized)
            out->bits[i] = d3d12_uav_clear_float_bits((float)bits / (float)mask);
         else {
            out->bits[i] = bits;
            seen |= 1u;
         }
         break;
      case UTIL_FORMAT_TYPE_SIGNED: {
         int32_t signed_value =
            (int32_t)((bits & (1u << (size - 1))) != 0 ? bits | ~mask : bits);

         if (channel->normalized) {
            float scaled = (float)signed_value / (float)(mask >> 1);

            out->bits[i] = d3d12_uav_clear_float_bits(scaled < -1.0f ? -1.0f
                                                                   : scaled);
         } else {
            out->bits[i] = (uint32_t)signed_value;
            seen |= 2u;
         }
         break;
      }
      case UTIL_FORMAT_TYPE_FLOAT:
         if (size == 32)
            out->bits[i] = bits;
         else if (size == 16)
            out->bits[i] =
               d3d12_uav_clear_float_bits(_mesa_half_to_float((uint16_t)bits));
         else {
            return (int)d3d12_uav_clear_fail(
               err, E_INVALIDARG, D3D12_UAV_CLEAR_REASON_COMPONENT_SIZE,
               "UAV clear: view kind UAV_TEXTURE, format=%u component %u is a "
               "%u-bit float, which does not decode into a clear value",
               view->format, i, size);
         }
         seen |= 4u;
         break;
      default:
         return (int)d3d12_uav_clear_fail(
            err, E_INVALIDARG, D3D12_UAV_CLEAR_REASON_COMPONENT_SIZE,
            "UAV clear: view kind UAV_TEXTURE, format=%u component %u type=%u "
            "does not decode into a clear value",
            view->format, i, (unsigned)channel->type);
      }
   }

   /* 同一个清除值的四个分量只有一种类别：格式里混着整数与浮点分量时
    * （R11G11B10 一类的打包格式）换算不出统一读法的四个字。 */
   if ((seen & (seen - 1u)) != 0) {
      return (int)d3d12_uav_clear_fail(
         err, E_INVALIDARG, D3D12_UAV_CLEAR_REASON_COMPONENT_SIZE,
         "UAV clear: view kind UAV_TEXTURE, format=%u has channels of more than "
         "one value class",
         view->format);
   }
   out->cls = seen == 2u ? D3D12_UAV_CLEAR_VALUE_SINT
               : seen == 1u ? D3D12_UAV_CLEAR_VALUE_UINT
                            : D3D12_UAV_CLEAR_VALUE_FLOAT;
   return 1;
}

_Static_assert((unsigned)DXGI_FORMAT_UNKNOWN == 0, "UNKNOWN is 0");
_Static_assert(D3D12_DESCRIPTOR_VIEW_UAV_TYPED == 7,
               "the view kinds end at UAV_TYPED");
_Static_assert(D3D12_UAV_CLEAR_ELEMENT_MAX == 16, "elements are at most 16");
_Static_assert(PIPE_SWIZZLE_W == 3, "the four channel swizzles are 0..3");
_Static_assert(D3D12_UAV_CLEAR_REASON_COUNT == 26, "one key per reason");

#endif /* D3D12_UAV_CLEAR_RULES_H */
