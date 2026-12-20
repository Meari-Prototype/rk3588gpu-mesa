/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 深度模板描述翻成 Vulkan 深度模板状态的实现（模块文档
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/depth-stencil/）。
 *
 * 输入与输出的口径见 d3d12_depth_stencil_vk.h。本文件只做逐项映射：不写日志、
 * 不分配内存、不依赖设备。
 *
 * 写法按 vkd3d-proton libs/vkd3d/state.c 的 ds_desc_from_d3d12 与各枚举映射：
 * 深度测试关着时不读写掩码与比较，模板测试关着时不读两面；被使用的字段越出枚举时
 * 取 vkd3d-proton 的缺省值（比较 NEVER、模板运算 KEEP）并在 out->note 记一条，
 * 不拒绝。原因：开发板实测运行时对建管线状态的任何拒绝都以 0x887A0020 移除设备。
 *
 * Vulkan 的 depthBounds 特性为假（panvk_vX_physical_device.c 的
 * get_physical_device_features 报 .depthBounds = false），因此图形状态转交时
 * Vulkan 固定功能的 depthBoundsTestEnable 仍为假。D3D12 的 DepthBoundsTestEnable
 * 在这里按非 0 为真收下，两个界限由 OMSetDepthBounds 动态给出。
 *
 * 文档：D12-PSO-DS
 */

#include "d3d12_depth_stencil_vk.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 把原因写进 out->reason 并返回它的指针。unsupported 置假：描述不合法。 */
static const char *
depth_stencil_vk_fail(struct d3d12_vk_depth_stencil_state *out,
                      const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(out->reason, sizeof(out->reason), fmt, ap);
   va_end(ap);
   out->reason[sizeof(out->reason) - 1] = '\0';
   out->unsupported = false;
   return out->reason;
}

/* D3D12_COMPARISON_FUNC 到 VkCompareOp 的逐项映射。表外的取值返回假，由调用方
 * 取缺省值。深度比较与模板比较共用这一张表。 */
static bool
compare_op_from_d3d12(unsigned value, enum d3d12_vk_compare_op *out)
{
   switch (value) {
   case D3D12DDI_COMPARISON_FUNC_NEVER:
      *out = D3D12_VK_COMPARE_OP_NEVER;
      return true;
   case D3D12DDI_COMPARISON_FUNC_LESS:
      *out = D3D12_VK_COMPARE_OP_LESS;
      return true;
   case D3D12DDI_COMPARISON_FUNC_EQUAL:
      *out = D3D12_VK_COMPARE_OP_EQUAL;
      return true;
   case D3D12DDI_COMPARISON_FUNC_LESS_EQUAL:
      *out = D3D12_VK_COMPARE_OP_LESS_OR_EQUAL;
      return true;
   case D3D12DDI_COMPARISON_FUNC_GREATER:
      *out = D3D12_VK_COMPARE_OP_GREATER;
      return true;
   case D3D12DDI_COMPARISON_FUNC_NOT_EQUAL:
      *out = D3D12_VK_COMPARE_OP_NOT_EQUAL;
      return true;
   case D3D12DDI_COMPARISON_FUNC_GREATER_EQUAL:
      *out = D3D12_VK_COMPARE_OP_GREATER_OR_EQUAL;
      return true;
   case D3D12DDI_COMPARISON_FUNC_ALWAYS:
      *out = D3D12_VK_COMPARE_OP_ALWAYS;
      return true;
   default:
      return false;
   }
}

/* D3D12_STENCIL_OP 到 VkStencilOp 的逐项映射。两个枚举的次序不同，逐项写出。 */
static bool
stencil_op_from_d3d12(unsigned value, enum d3d12_vk_stencil_op *out)
{
   switch (value) {
   case D3D12DDI_STENCIL_OP_KEEP:
      *out = D3D12_VK_STENCIL_OP_KEEP;
      return true;
   case D3D12DDI_STENCIL_OP_ZERO:
      *out = D3D12_VK_STENCIL_OP_ZERO;
      return true;
   case D3D12DDI_STENCIL_OP_REPLACE:
      *out = D3D12_VK_STENCIL_OP_REPLACE;
      return true;
   case D3D12DDI_STENCIL_OP_INCR_SAT:
      *out = D3D12_VK_STENCIL_OP_INCREMENT_AND_CLAMP;
      return true;
   case D3D12DDI_STENCIL_OP_DECR_SAT:
      *out = D3D12_VK_STENCIL_OP_DECREMENT_AND_CLAMP;
      return true;
   case D3D12DDI_STENCIL_OP_INVERT:
      *out = D3D12_VK_STENCIL_OP_INVERT;
      return true;
   case D3D12DDI_STENCIL_OP_INCR:
      *out = D3D12_VK_STENCIL_OP_INCREMENT_AND_WRAP;
      return true;
   case D3D12DDI_STENCIL_OP_DECR:
      *out = D3D12_VK_STENCIL_OP_DECREMENT_AND_WRAP;
      return true;
   default:
      return false;
   }
}

/* 记下第一个越出枚举、按缺省值翻译的字段，由调用方写进日志。 */
static void
depth_stencil_vk_note(struct d3d12_vk_depth_stencil_state *out,
                      const char *fmt, ...)
{
   va_list ap;

   if (out->note[0] != '\0')
      return;
   va_start(ap, fmt);
   vsnprintf(out->note, sizeof(out->note), fmt, ap);
   va_end(ap);
   out->note[sizeof(out->note) - 1] = '\0';
}

/* 比较函数：表外值按 vkd3d-proton 的 vk_compare_op_from_d3d12 取 NEVER。DDI 的
 * 枚举从 1 起，SDK 的 D3D12_COMPARISON_FUNC_NONE 是 0，0 同样按表外值处理。 */
static enum d3d12_vk_compare_op
depth_stencil_vk_compare(unsigned value, const char *field,
                         struct d3d12_vk_depth_stencil_state *out)
{
   enum d3d12_vk_compare_op op;

   if (compare_op_from_d3d12(value, &op))
      return op;
   depth_stencil_vk_note(out,
                         "%s=%u is not a D3D12DDI_COMPARISON_FUNC value (valid: "
                         "1 to 8), translated as NEVER",
                         field, value);
   return D3D12_VK_COMPARE_OP_NEVER;
}

/* 模板运算：表外值按 vkd3d-proton 的 vk_stencil_op_from_d3d12 取 KEEP。 */
static enum d3d12_vk_stencil_op
depth_stencil_vk_stencil_op(unsigned value, const char *face, const char *field,
                            struct d3d12_vk_depth_stencil_state *out)
{
   enum d3d12_vk_stencil_op op;

   if (stencil_op_from_d3d12(value, &op))
      return op;
   depth_stencil_vk_note(out,
                         "%s.%s=%u is not a D3D12DDI_STENCIL_OP value (valid: "
                         "1 to 8), translated as KEEP",
                         face, field, value);
   return D3D12_VK_STENCIL_OP_KEEP;
}

/* 一面的模板状态：三项运算、一项比较、两个掩码与参考值，按 vkd3d-proton 的
 * vk_stencil_op_state_from_d3d12。只在 StencilEnable 为真时调用。name 是说明里的
 * 字段前缀（FrontFace 或 BackFace）。
 *
 * face_enable 为假时该面不写模板：三项运算改成 KEEP、比较改成 ALWAYS，掩码保留。
 * FrontEnable 与 BackEnable 的语义没有参考（DDI 头与公开文档都没有说明），这一
 * 处理保留到开发板取到开着模板时的实收值为止；调用方在 StencilEnable 为真而任一面
 * 开关为 0 时写一行原值，见 face_flag_off。 */
static void
stencil_face_translate(const D3D12DDI_DEPTH_STENCILOP_DESC *face,
                       bool face_enable, unsigned read_mask,
                       unsigned write_mask, const char *name,
                       struct d3d12_vk_stencil_face *out,
                       struct d3d12_vk_depth_stencil_state *state)
{
   char field[32];

   out->fail_op = depth_stencil_vk_stencil_op((unsigned)face->StencilFailOp,
                                              name, "StencilFailOp", state);
   out->depth_fail_op = depth_stencil_vk_stencil_op(
      (unsigned)face->StencilDepthFailOp, name, "StencilDepthFailOp", state);
   out->pass_op = depth_stencil_vk_stencil_op((unsigned)face->StencilPassOp,
                                              name, "StencilPassOp", state);
   snprintf(field, sizeof(field), "%s.StencilFunc", name);
   out->compare_op =
      depth_stencil_vk_compare((unsigned)face->StencilFunc, field, state);
   out->compare_mask = read_mask;
   out->write_mask = write_mask;
   out->reference = 0;

   /* Vulkan 没有按面的开关，用"比较恒真、三个运算都是 KEEP"表达：比较恒真不丢弃
    * 片元，运算为 KEEP 不改模板。 */
   if (!face_enable) {
      out->fail_op = D3D12_VK_STENCIL_OP_KEEP;
      out->depth_fail_op = D3D12_VK_STENCIL_OP_KEEP;
      out->pass_op = D3D12_VK_STENCIL_OP_KEEP;
      out->compare_op = D3D12_VK_COMPARE_OP_ALWAYS;
   }
}

const char *
d3d12_depth_stencil_vk_translate(
   const D3D12DDI_DEPTH_STENCIL_DESC_0095 *desc,
   struct d3d12_vk_depth_stencil_state *out)
{
   if (out == NULL)
      return "depth-stencil: the output structure is NULL";
   memset(out, 0, sizeof(*out));
   out->depth_compare_op = D3D12_VK_COMPARE_OP_NEVER;
   out->min_depth_bounds = 0.0f;
   out->max_depth_bounds = 1.0f;
   out->unsupported = false;
   if (desc == NULL)
      return depth_stencil_vk_fail(out,
                                   "depth-stencil: the description is NULL");

   /* 深度：按 vkd3d-proton 的 ds_desc_from_d3d12，DepthEnable 为假时不读
    * DepthWriteMask 与 DepthFunc，输出不写、NEVER。运行时在 11_0 等级建设备时建
    * 的内部图形管线就带 DepthEnable=0、DepthWriteMask=ALL。为真时写入取
    * DepthWriteMask 的 ALL 位（表外值同 vkd3d-proton 只看这一位，另记一条说明）。 */
   out->depth_test_enable = desc->DepthEnable != 0;
   if (out->depth_test_enable) {
      if ((unsigned)desc->DepthWriteMask > D3D12DDI_DEPTH_WRITE_MASK_ALL)
         depth_stencil_vk_note(out,
                               "DepthWriteMask=%u is not ZERO (0) or ALL (1), "
                               "only the ALL bit is used",
                               (unsigned)desc->DepthWriteMask);
      out->depth_write_enable =
         ((unsigned)desc->DepthWriteMask & D3D12DDI_DEPTH_WRITE_MASK_ALL) != 0;
      out->depth_compare_op =
         depth_stencil_vk_compare((unsigned)desc->DepthFunc, "DepthFunc", out);
   }

   /* D3D12 的开关按非 0 为真收下。真正的 Vulkan depthBoundsTestEnable 仍固定为假；
    * 两个界限由 OMSetDepthBounds 动态给出，这里保留缺省区间 [0, 1]。 */
   out->depth_bounds_test_enable = desc->DepthBoundsTestEnable != 0;

   /* 模板：StencilEnable 为假时不读两面，正反面结构留成全零（vkd3d-proton 相同）。
    * 为真时两面各按自己的开关与掩码填出；参考值由 OMSetStencilRef 动态给，置
    * dynamic 标志让调用方设动态状态。 */
   if (desc->StencilEnable) {
      out->stencil_test_enable = true;
      stencil_face_translate(&desc->FrontFace, desc->FrontEnable != 0,
                             desc->FrontFaceStencilReadMask,
                             desc->FrontFaceStencilWriteMask, "FrontFace",
                             &out->front, out);
      stencil_face_translate(&desc->BackFace, desc->BackEnable != 0,
                             desc->BackFaceStencilReadMask,
                             desc->BackFaceStencilWriteMask, "BackFace",
                             &out->back, out);
      out->stencil_reference_dynamic = true;
      out->face_flag_off = desc->FrontEnable == 0 || desc->BackEnable == 0;
   }
   return NULL;
}
