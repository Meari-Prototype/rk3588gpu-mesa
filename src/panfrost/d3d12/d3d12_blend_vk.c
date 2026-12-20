/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 混合描述翻成 Vulkan 颜色混合状态的实现（模块文档
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/blend/）。
 *
 * 输入与输出的口径见 d3d12_blend_vk.h。本文件只做逐项映射：不写日志、不分配
 * 内存、不依赖设备。
 *
 * 写法按 vkd3d-proton libs/vkd3d/state.c 的 blend_attachment_from_d3d12、
 * blend_desc_from_d3d12、PSO 的渲染目标循环与双源处理：只翻被使用的附件与被
 * 使用的字段（关混合的附件不读因子，关逻辑运算时不读 LogicOp），被使用的字段越出
 * 枚举时取 vkd3d-proton 的缺省值并在 out->note 记一条，不拒绝。原因：开发板实测
 * 运行时对建管线状态的任何拒绝都以 0x887A0020 移除设备。只保留 vkd3d-proton 也
 * 拒绝的两条组合。
 *
 * 文档：D12-PSO-BLEND
 */

#include "d3d12_blend_vk.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* 把原因写进 out->reason 并返回它的指针。unsupported 置真：内部设备没有启用要用
 * 的特性，图形管线状态据此返回 E_NOTIMPL。 */
static const char *
blend_vk_reject_unsupported(struct d3d12_vk_color_blend_state *out,
                            const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(out->reason, sizeof(out->reason), fmt, ap);
   va_end(ap);
   out->reason[sizeof(out->reason) - 1] = '\0';
   out->unsupported = true;
   return out->reason;
}

/* 把原因写进 out->reason 并返回它的指针。unsupported 保持为假：组合不合法。 */
static const char *
blend_vk_fail(struct d3d12_vk_color_blend_state *out, const char *fmt, ...)
{
   va_list ap;

   va_start(ap, fmt);
   vsnprintf(out->reason, sizeof(out->reason), fmt, ap);
   va_end(ap);
   out->reason[sizeof(out->reason) - 1] = '\0';
   out->unsupported = false;
   return out->reason;
}

/* D3D12_BLEND 到 VkBlendFactor 的逐项映射。表外的取值返回假，由调用方写原因。 */
static bool
blend_factor_from_d3d12(unsigned value, enum d3d12_vk_blend_factor *out)
{
   switch (value) {
   case D3D12DDI_BLEND_ZERO:
      *out = D3D12_VK_BLEND_FACTOR_ZERO;
      return true;
   case D3D12DDI_BLEND_ONE:
      *out = D3D12_VK_BLEND_FACTOR_ONE;
      return true;
   case D3D12DDI_BLEND_SRC_COLOR:
      *out = D3D12_VK_BLEND_FACTOR_SRC_COLOR;
      return true;
   case D3D12DDI_BLEND_INV_SRC_COLOR:
      *out = D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
      return true;
   case D3D12DDI_BLEND_SRC_ALPHA:
      *out = D3D12_VK_BLEND_FACTOR_SRC_ALPHA;
      return true;
   case D3D12DDI_BLEND_INV_SRC_ALPHA:
      *out = D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      return true;
   case D3D12DDI_BLEND_DEST_ALPHA:
      *out = D3D12_VK_BLEND_FACTOR_DST_ALPHA;
      return true;
   case D3D12DDI_BLEND_INV_DEST_ALPHA:
      *out = D3D12_VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
      return true;
   case D3D12DDI_BLEND_DEST_COLOR:
      *out = D3D12_VK_BLEND_FACTOR_DST_COLOR;
      return true;
   case D3D12DDI_BLEND_INV_DEST_COLOR:
      *out = D3D12_VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
      return true;
   case D3D12DDI_BLEND_SRC_ALPHASAT:
      *out = D3D12_VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
      return true;
   case D3D12DDI_BLEND_BLEND_FACTOR:
      *out = D3D12_VK_BLEND_FACTOR_CONSTANT_COLOR;
      return true;
   case D3D12DDI_BLEND_INVBLEND_FACTOR:
      *out = D3D12_VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
      return true;
   case D3D12DDI_BLEND_SRC1_COLOR:
      *out = D3D12_VK_BLEND_FACTOR_SRC1_COLOR;
      return true;
   case D3D12DDI_BLEND_INV_SRC1_COLOR:
      *out = D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
      return true;
   case D3D12DDI_BLEND_SRC1_ALPHA:
      *out = D3D12_VK_BLEND_FACTOR_SRC1_ALPHA;
      return true;
   case D3D12DDI_BLEND_INV_SRC1_ALPHA:
      *out = D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
      return true;
   case D3D12DDI_BLEND_ALPHA_FACTOR:
      *out = D3D12_VK_BLEND_FACTOR_CONSTANT_ALPHA;
      return true;
   case D3D12DDI_BLEND_INV_ALPHA_FACTOR:
      *out = D3D12_VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
      return true;
   default:
      return false;
   }
}

/* D3D12_BLEND_OP 到 VkBlendOp 的逐项映射。 */
static bool
blend_op_from_d3d12(unsigned value, enum d3d12_vk_blend_op *out)
{
   switch (value) {
   case D3D12DDI_BLEND_OP_ADD:
      *out = D3D12_VK_BLEND_OP_ADD;
      return true;
   case D3D12DDI_BLEND_OP_SUBTRACT:
      *out = D3D12_VK_BLEND_OP_SUBTRACT;
      return true;
   case D3D12DDI_BLEND_OP_REV_SUBTRACT:
      *out = D3D12_VK_BLEND_OP_REVERSE_SUBTRACT;
      return true;
   case D3D12DDI_BLEND_OP_MIN:
      *out = D3D12_VK_BLEND_OP_MIN;
      return true;
   case D3D12DDI_BLEND_OP_MAX:
      *out = D3D12_VK_BLEND_OP_MAX;
      return true;
   default:
      return false;
   }
}

/* D3D12_LOGIC_OP 到 VkLogicOp 的逐项映射。两个枚举的次序不同，逐项写出。 */
static bool
logic_op_from_d3d12(unsigned value, enum d3d12_vk_logic_op *out)
{
   switch (value) {
   case D3D12DDI_LOGIC_OP_CLEAR:
      *out = D3D12_VK_LOGIC_OP_CLEAR;
      return true;
   case D3D12DDI_LOGIC_OP_SET:
      *out = D3D12_VK_LOGIC_OP_SET;
      return true;
   case D3D12DDI_LOGIC_OP_COPY:
      *out = D3D12_VK_LOGIC_OP_COPY;
      return true;
   case D3D12DDI_LOGIC_OP_COPY_INVERTED:
      *out = D3D12_VK_LOGIC_OP_COPY_INVERTED;
      return true;
   case D3D12DDI_LOGIC_OP_NOOP:
      *out = D3D12_VK_LOGIC_OP_NO_OP;
      return true;
   case D3D12DDI_LOGIC_OP_INVERT:
      *out = D3D12_VK_LOGIC_OP_INVERT;
      return true;
   case D3D12DDI_LOGIC_OP_AND:
      *out = D3D12_VK_LOGIC_OP_AND;
      return true;
   case D3D12DDI_LOGIC_OP_NAND:
      *out = D3D12_VK_LOGIC_OP_NAND;
      return true;
   case D3D12DDI_LOGIC_OP_OR:
      *out = D3D12_VK_LOGIC_OP_OR;
      return true;
   case D3D12DDI_LOGIC_OP_NOR:
      *out = D3D12_VK_LOGIC_OP_NOR;
      return true;
   case D3D12DDI_LOGIC_OP_XOR:
      *out = D3D12_VK_LOGIC_OP_XOR;
      return true;
   case D3D12DDI_LOGIC_OP_EQUIV:
      *out = D3D12_VK_LOGIC_OP_EQUIVALENT;
      return true;
   case D3D12DDI_LOGIC_OP_AND_REVERSE:
      *out = D3D12_VK_LOGIC_OP_AND_REVERSE;
      return true;
   case D3D12DDI_LOGIC_OP_AND_INVERTED:
      *out = D3D12_VK_LOGIC_OP_AND_INVERTED;
      return true;
   case D3D12DDI_LOGIC_OP_OR_REVERSE:
      *out = D3D12_VK_LOGIC_OP_OR_REVERSE;
      return true;
   case D3D12DDI_LOGIC_OP_OR_INVERTED:
      *out = D3D12_VK_LOGIC_OP_OR_INVERTED;
      return true;
   default:
      return false;
   }
}

/* 写掩码的映射。D3D12 与 Vulkan 的四位取位相同，仍逐位换算，不依赖数值巧合。 */
static uint32_t
color_write_mask_from_d3d12(unsigned mask)
{
   uint32_t out = 0;

   if (mask & D3D12DDI_COLOR_WRITE_ENABLE_RED)
      out |= D3D12_VK_COLOR_COMPONENT_R_BIT;
   if (mask & D3D12DDI_COLOR_WRITE_ENABLE_GREEN)
      out |= D3D12_VK_COLOR_COMPONENT_G_BIT;
   if (mask & D3D12DDI_COLOR_WRITE_ENABLE_BLUE)
      out |= D3D12_VK_COLOR_COMPONENT_B_BIT;
   if (mask & D3D12DDI_COLOR_WRITE_ENABLE_ALPHA)
      out |= D3D12_VK_COLOR_COMPONENT_A_BIT;
   return out;
}

/* 双源因子：SRC1_COLOR、INV_SRC1_COLOR、SRC1_ALPHA、INV_SRC1_ALPHA。 */
static bool
blend_factor_is_src1(unsigned value)
{
   return value == D3D12DDI_BLEND_SRC1_COLOR ||
          value == D3D12DDI_BLEND_INV_SRC1_COLOR ||
          value == D3D12DDI_BLEND_SRC1_ALPHA ||
          value == D3D12DDI_BLEND_INV_SRC1_ALPHA;
}

/* 动态混合因子：BLEND_FACTOR、INVBLEND_FACTOR、ALPHA_FACTOR 与
 * INV_ALPHA_FACTOR。它们映射到 Vulkan 的 CONSTANT 因子，靠动态状态给取值。 */
static bool
blend_factor_is_dynamic(unsigned value)
{
   return value == D3D12DDI_BLEND_BLEND_FACTOR ||
          value == D3D12DDI_BLEND_INVBLEND_FACTOR ||
          value == D3D12DDI_BLEND_ALPHA_FACTOR ||
          value == D3D12DDI_BLEND_INV_ALPHA_FACTOR;
}

/* 记下第一个越出枚举、按缺省值翻译的字段（对象由调用方写进日志）。只记第一个：
 * 一份描述里的表外值通常出自同一个错误，第一项足以定位。 */
static void
blend_vk_note(struct d3d12_vk_color_blend_state *out, const char *fmt, ...)
{
   va_list ap;

   if (out->note[0] != '\0')
      return;
   va_start(ap, fmt);
   vsnprintf(out->note, sizeof(out->note), fmt, ap);
   va_end(ap);
   out->note[sizeof(out->note) - 1] = '\0';
}

/* 一个混合因子：表外值按 vkd3d-proton 的 vk_blend_factor_from_d3d12 取 ZERO 并记
 * 一条说明。field 与 i 只进说明。 */
static enum d3d12_vk_blend_factor
blend_vk_factor(unsigned value, const char *field, unsigned i,
                struct d3d12_vk_color_blend_state *out)
{
   enum d3d12_vk_blend_factor factor;

   if (blend_factor_from_d3d12(value, &factor))
      return factor;
   blend_vk_note(out,
                 "RenderTarget[%u].%s=%u is not a D3D12DDI_BLEND value (valid: "
                 "1-11 and 14-21), translated as ZERO",
                 i, field, value);
   return D3D12_VK_BLEND_FACTOR_ZERO;
}

/* 一个混合运算：表外值按 vkd3d-proton 的 vk_blend_op_from_d3d12 取 ADD。 */
static enum d3d12_vk_blend_op
blend_vk_op(unsigned value, const char *field, unsigned i,
            struct d3d12_vk_color_blend_state *out)
{
   enum d3d12_vk_blend_op op;

   if (blend_op_from_d3d12(value, &op))
      return op;
   blend_vk_note(out,
                 "RenderTarget[%u].%s=%u is not a D3D12DDI_BLEND_OP value "
                 "(valid: 1-5), translated as ADD",
                 i, field, value);
   return D3D12_VK_BLEND_OP_ADD;
}

/* 一个附件，按 vkd3d-proton 的 blend_attachment_from_d3d12（state.c）：
 * BlendEnable 与写掩码都非 0 时映射四个因子与两个运算，否则整个附件不混合。
 * 不混合的附件交出固定的 ONE/ZERO/ADD，不交 D3D12 填的因子：Vulkan 的
 * VUID-VkPipelineColorBlendAttachmentState-srcColorBlendFactor-00608～00611 不看
 * blendEnable，设备没开 dualSrcBlend 特性时任何附件都不能出现 SRC1 系列因子；
 * 不混合时因子不被读取，换成固定值不改变结果。写掩码只取低 4 位。 */
static void
blend_vk_attachment(const D3D12DDI_RENDER_TARGET_BLEND_DESC *rt, unsigned i,
                    struct d3d12_vk_blend_attachment *att,
                    struct d3d12_vk_color_blend_state *out)
{
   unsigned mask = (unsigned)rt->RenderTargetWriteMask &
                   (unsigned)D3D12DDI_COLOR_WRITE_ENABLE_ALL;

   att->color_write_mask = color_write_mask_from_d3d12(mask);
   att->blend_enable = rt->BlendEnable != 0 && mask != 0;
   if (!att->blend_enable) {
      att->src_color_blend_factor = D3D12_VK_BLEND_FACTOR_ONE;
      att->dst_color_blend_factor = D3D12_VK_BLEND_FACTOR_ZERO;
      att->color_blend_op = D3D12_VK_BLEND_OP_ADD;
      att->src_alpha_blend_factor = D3D12_VK_BLEND_FACTOR_ONE;
      att->dst_alpha_blend_factor = D3D12_VK_BLEND_FACTOR_ZERO;
      att->alpha_blend_op = D3D12_VK_BLEND_OP_ADD;
      return;
   }
   att->src_color_blend_factor =
      blend_vk_factor((unsigned)rt->SrcBlend, "SrcBlend", i, out);
   att->dst_color_blend_factor =
      blend_vk_factor((unsigned)rt->DestBlend, "DestBlend", i, out);
   att->color_blend_op = blend_vk_op((unsigned)rt->BlendOp, "BlendOp", i, out);
   att->src_alpha_blend_factor =
      blend_vk_factor((unsigned)rt->SrcBlendAlpha, "SrcBlendAlpha", i, out);
   att->dst_alpha_blend_factor =
      blend_vk_factor((unsigned)rt->DestBlendAlpha, "DestBlendAlpha", i, out);
   att->alpha_blend_op =
      blend_vk_op((unsigned)rt->BlendOpAlpha, "BlendOpAlpha", i, out);
   /* 动态混合因子只在附件真的混合时才需要动态状态。 */
   if (blend_factor_is_dynamic((unsigned)rt->SrcBlend) ||
       blend_factor_is_dynamic((unsigned)rt->DestBlend) ||
       blend_factor_is_dynamic((unsigned)rt->SrcBlendAlpha) ||
       blend_factor_is_dynamic((unsigned)rt->DestBlendAlpha))
      out->uses_blend_factor = true;
}

/* 附件置为不混合、不写：空附件与双源时附件 1 起用。因子与运算取不混合时的固定值
 * （理由见 blend_vk_attachment）。 */
static void
blend_vk_attachment_off(struct d3d12_vk_blend_attachment *att)
{
   att->blend_enable = false;
   att->src_color_blend_factor = D3D12_VK_BLEND_FACTOR_ONE;
   att->dst_color_blend_factor = D3D12_VK_BLEND_FACTOR_ZERO;
   att->color_blend_op = D3D12_VK_BLEND_OP_ADD;
   att->src_alpha_blend_factor = D3D12_VK_BLEND_FACTOR_ONE;
   att->dst_alpha_blend_factor = D3D12_VK_BLEND_FACTOR_ZERO;
   att->alpha_blend_op = D3D12_VK_BLEND_OP_ADD;
   att->color_write_mask = 0;
}

static bool
blend_vk_attachment_uses_src1(const struct d3d12_vk_blend_attachment *att)
{
   return att->blend_enable &&
          (att->src_color_blend_factor >= D3D12_VK_BLEND_FACTOR_SRC1_COLOR ||
           att->dst_color_blend_factor >= D3D12_VK_BLEND_FACTOR_SRC1_COLOR ||
           att->src_alpha_blend_factor >= D3D12_VK_BLEND_FACTOR_SRC1_COLOR ||
           att->dst_alpha_blend_factor >= D3D12_VK_BLEND_FACTOR_SRC1_COLOR);
}

const char *
d3d12_blend_vk_translate(const D3D12DDI_BLEND_DESC_0010 *desc,
                         unsigned render_target_count,
                         unsigned null_attachment_mask,
                         const struct d3d12_gfx_caps *caps,
                         struct d3d12_vk_color_blend_state *out)
{
   const D3D12DDI_RENDER_TARGET_BLEND_DESC *rt0;
   unsigned i;

   if (out == NULL)
      return "blend: the output structure is NULL";
   memset(out, 0, sizeof(*out));
   out->unsupported = false;
   if (desc == NULL)
      return blend_vk_fail(out, "blend: the description is NULL");
   if (caps == NULL)
      return blend_vk_fail(out, "blend: the graphics capabilities are NULL");
   if (render_target_count > D3D12_BLEND_VK_ATTACHMENT_COUNT)
      return blend_vk_fail(out,
                           "blend: render target count %u exceeds the %u render "
                           "target slots",
                           render_target_count,
                           (unsigned)D3D12_BLEND_VK_ATTACHMENT_COUNT);

   out->attachment_count = render_target_count;
   out->independent_blend_enable = desc->IndependentBlendEnable != 0;
   out->alpha_to_coverage_enable = desc->AlphaToCoverageEnable != 0;

   /* 只翻被使用的 render_target_count 个附件：IndependentBlendEnable 为假时都取
    * RenderTarget[0]（vkd3d-proton state.c 的渲染目标循环）。拒绝只有两条，与
    * vkd3d-proton 相同：同一附件同开混合与逻辑运算；独立混合下开逻辑运算（Vulkan
    * 的逻辑运算对全部附件生效，没有逐附件的开关）。 */
   for (i = 0; i < render_target_count; i++) {
      const D3D12DDI_RENDER_TARGET_BLEND_DESC *rt =
         &desc->RenderTarget[out->independent_blend_enable ? i : 0];

      if (out->independent_blend_enable && rt->LogicOpEnable)
         return blend_vk_fail(
            out,
            "blend: RenderTarget[%u].LogicOpEnable=%u with "
            "IndependentBlendEnable=1; D3D12 requires IndependentBlendEnable="
            "FALSE when logic operations are enabled",
            i, (unsigned)rt->LogicOpEnable);
      if (rt->BlendEnable && rt->LogicOpEnable)
         return blend_vk_fail(
            out,
            "blend: RenderTarget[%u].BlendEnable=%u and LogicOpEnable=%u cannot "
            "both be true",
            out->independent_blend_enable ? i : 0u, (unsigned)rt->BlendEnable,
            (unsigned)rt->LogicOpEnable);
      blend_vk_attachment(rt, out->independent_blend_enable ? i : 0u,
                          &out->attachments[i], out);
      /* 空附件的混合整个清零（vkd3d-proton 的同一循环）：该附件不写。 */
      if (null_attachment_mask & (1u << i))
         blend_vk_attachment_off(&out->attachments[i]);
   }

   /* 逻辑运算取 RenderTarget[0]（vkd3d-proton 的 blend_desc_from_d3d12），只在开着
    * 时读 LogicOp；表外值按 vkd3d-proton 取 NO_OP。 */
   rt0 = &desc->RenderTarget[0];
   out->logic_op_enable = rt0->LogicOpEnable != 0;
   out->logic_op = D3D12_VK_LOGIC_OP_NO_OP;
   if (out->logic_op_enable &&
       !logic_op_from_d3d12((unsigned)rt0->LogicOp, &out->logic_op)) {
      blend_vk_note(out,
                    "RenderTarget[0].LogicOp=%u is not a D3D12DDI_LOGIC_OP value "
                    "(valid: 0-15), translated as NO_OP",
                    (unsigned)rt0->LogicOp);
      out->logic_op = D3D12_VK_LOGIC_OP_NO_OP;
   }

   /* 双源混合按 RenderTarget[0] 识别，条件同 vkd3d-proton 的
    * is_dual_source_blending（开混合、写掩码非 0、用了 SRC1 系列因子）。双源时
    * 只有附件 0 能写：附件 1～7 置为不混合、写掩码 0（vkd3d-proton 把它们清零），
    * 不拒绝。D3D11 功能规范把双源时写其它输出定为结果未定义，不是参数错误。 */
   out->dual_source =
      rt0->BlendEnable != 0 &&
      ((unsigned)rt0->RenderTargetWriteMask &
       (unsigned)D3D12DDI_COLOR_WRITE_ENABLE_ALL) != 0 &&
      (blend_factor_is_src1((unsigned)rt0->SrcBlend) ||
       blend_factor_is_src1((unsigned)rt0->DestBlend) ||
       blend_factor_is_src1((unsigned)rt0->SrcBlendAlpha) ||
       blend_factor_is_src1((unsigned)rt0->DestBlendAlpha));
   if (out->dual_source) {
      for (i = 1; i < render_target_count; i++)
         blend_vk_attachment_off(&out->attachments[i]);
   }

   /* 内部设备没有启用的特性：用到时写原因拒绝（E_NOTIMPL），不翻成 Vulkan 的无效
    * 用法。逻辑运算要 logicOp（vkd3d-proton 在设备不支持时同样拒绝）；SRC1 系列
    * 因子要 dualSrcBlend（VUID-VkPipelineColorBlendAttachmentState-
    * srcColorBlendFactor-00608 至 -00611）；附件之间不相同要 independentBlend
    * （VUID-VkPipelineColorBlendStateCreateInfo-pAttachments-00605）。 */
   if (out->logic_op_enable && !caps->logic_op)
      return blend_vk_reject_unsupported(
         out,
         "blend: RenderTarget[0].LogicOpEnable=1 needs the logicOp feature; "
         "the internal device does not enable it");
   for (i = 0; i < render_target_count; i++) {
      if (blend_vk_attachment_uses_src1(&out->attachments[i]) &&
          !caps->dual_src_blend)
         return blend_vk_reject_unsupported(
            out,
            "blend: attachment %u uses a dual-source (SRC1) factor, which "
            "needs the dualSrcBlend feature; the internal device does not "
            "enable it",
            i);
   }
   if (!caps->independent_blend) {
      for (i = 1; i < render_target_count; i++) {
         if (memcmp(&out->attachments[i], &out->attachments[0],
                    sizeof(out->attachments[0])) != 0)
            return blend_vk_reject_unsupported(
               out,
               "blend: attachment %u differs from attachment 0 "
               "(IndependentBlendEnable=%u, null attachment mask 0x%x, "
               "dual_source=%u), which needs the independentBlend feature; the "
               "internal device does not enable it",
               i, (unsigned)desc->IndependentBlendEnable, null_attachment_mask,
               (unsigned)out->dual_source);
      }
   }
   return NULL;
}
