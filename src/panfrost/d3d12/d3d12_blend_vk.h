/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 混合描述翻成 Vulkan 的颜色混合状态（模块文档
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/blend/）。
 *
 * 输入是混合状态对象里存的 D3D12DDI_BLEND_DESC_0010 副本
 * （d3d12_blend_state_get_desc 交出），输出是逐字段对应
 * VkPipelineColorBlendStateCreateInfo 与 VkPipelineColorBlendAttachmentState 的
 * 普通结构，不是 VkPipeline 对象，也不引用后端对象。
 *
 * 本头不包含 vulkan.h：下面的 D3D12_VK_* 常量镜像 Vulkan 的枚举与位标志取值，
 * 数值与 Vulkan 相同，仅作描述。图形管线状态按这些值填 Vulkan 结构。
 *
 * 翻译入口是纯函数：不写日志、不分配内存、不依赖设备。只翻被使用的字段（规则
 * 按 vkd3d-proton，见 d3d12_blend_vk.c 的文件头）：被使用的字段越出枚举时取缺省
 * 值，第一条写进 out->note，由调用方写日志，翻译仍然成功。成功时返回 NULL；只在
 * vkd3d-proton 同样拒绝的两种组合（同一附件同开混合与逻辑运算、独立混合下开逻辑
 * 运算）与参数为空时把原因写进 out->reason 并返回它的指针。
 *
 * 输出各字段的含义：
 *   - logic_op_enable、logic_op：VkPipelineColorBlendStateCreateInfo 的同名字段，
 *     取自 RenderTarget[0]；不开逻辑运算时 logic_op 为 NO_OP；
 *   - attachment_count 与附件：attachment_count 是调用方给的渲染目标个数，只有前
 *     attachment_count 个附件被填写，其余为零；
 *   - alpha_to_coverage_enable：单独交出，进多重采样状态，不出现在颜色混合状态；
 *   - independent_blend_enable：IndependentBlendEnable 的布尔值。为假时各附件都取
 *     RenderTarget[0] 的翻译结果，RenderTarget[1..7] 的取值不读；
 *   - dual_source：RenderTarget[0] 开着混合、写掩码非 0 且用了 SRC1 系列因子。为真
 *     时附件 1 起都不混合、写掩码为 0；
 *   - uses_blend_factor：被使用的附件开着混合且用了动态混合因子
 *     （BLEND_FACTOR、ALPHA_FACTOR 及其取反），图形管线状态与绘制段要设动态的
 *     blend constants；
 *   - note：第一个越出枚举而按缺省值翻译的字段（渲染目标序号、字段名、原值与
 *     缺省值），没有时为空串；
 *   - unsupported：本次拒绝是内部设备缺少能力（1，逻辑运算、双源因子、独立混合
 *     三项特性没有启用）还是组合不合法（0）。图形管线状态按它决定返回 E_NOTIMPL
 *     还是 E_INVALIDARG。
 *
 * 文档：D12-PSO-BLEND
 */

#ifndef D3D12_BLEND_VK_H
#define D3D12_BLEND_VK_H

#include "d3d12_adapter.h"
#include "d3d12_gfx_caps.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* D3D12 的八个渲染目标槽，也是 VkPipelineColorBlendStateCreateInfo 的附件上限。 */
#define D3D12_BLEND_VK_ATTACHMENT_COUNT 8

/* 原因串的上限。最长的一项写出渲染目标序号、两个字段与原值。 */
#define D3D12_BLEND_VK_REASON_MAX 256

/* VkBlendFactor 的取值镜像。数值与 Vulkan 相同，仅作描述。 */
enum d3d12_vk_blend_factor {
   D3D12_VK_BLEND_FACTOR_ZERO = 0,
   D3D12_VK_BLEND_FACTOR_ONE = 1,
   D3D12_VK_BLEND_FACTOR_SRC_COLOR = 2,
   D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR = 3,
   D3D12_VK_BLEND_FACTOR_DST_COLOR = 4,
   D3D12_VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR = 5,
   D3D12_VK_BLEND_FACTOR_SRC_ALPHA = 6,
   D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA = 7,
   D3D12_VK_BLEND_FACTOR_DST_ALPHA = 8,
   D3D12_VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA = 9,
   D3D12_VK_BLEND_FACTOR_CONSTANT_COLOR = 10,
   D3D12_VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR = 11,
   D3D12_VK_BLEND_FACTOR_CONSTANT_ALPHA = 12,
   D3D12_VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA = 13,
   D3D12_VK_BLEND_FACTOR_SRC_ALPHA_SATURATE = 14,
   D3D12_VK_BLEND_FACTOR_SRC1_COLOR = 15,
   D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR = 16,
   D3D12_VK_BLEND_FACTOR_SRC1_ALPHA = 17,
   D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA = 18,
};

/* VkBlendOp 的取值镜像。数值与 Vulkan 相同，仅作描述。 */
enum d3d12_vk_blend_op {
   D3D12_VK_BLEND_OP_ADD = 0,
   D3D12_VK_BLEND_OP_SUBTRACT = 1,
   D3D12_VK_BLEND_OP_REVERSE_SUBTRACT = 2,
   D3D12_VK_BLEND_OP_MIN = 3,
   D3D12_VK_BLEND_OP_MAX = 4,
};

/* VkLogicOp 的取值镜像。数值与 Vulkan 相同，仅作描述。 */
enum d3d12_vk_logic_op {
   D3D12_VK_LOGIC_OP_CLEAR = 0,
   D3D12_VK_LOGIC_OP_AND = 1,
   D3D12_VK_LOGIC_OP_AND_REVERSE = 2,
   D3D12_VK_LOGIC_OP_COPY = 3,
   D3D12_VK_LOGIC_OP_AND_INVERTED = 4,
   D3D12_VK_LOGIC_OP_NO_OP = 5,
   D3D12_VK_LOGIC_OP_XOR = 6,
   D3D12_VK_LOGIC_OP_OR = 7,
   D3D12_VK_LOGIC_OP_NOR = 8,
   D3D12_VK_LOGIC_OP_EQUIVALENT = 9,
   D3D12_VK_LOGIC_OP_INVERT = 10,
   D3D12_VK_LOGIC_OP_OR_REVERSE = 11,
   D3D12_VK_LOGIC_OP_COPY_INVERTED = 12,
   D3D12_VK_LOGIC_OP_OR_INVERTED = 13,
   D3D12_VK_LOGIC_OP_NAND = 14,
   D3D12_VK_LOGIC_OP_SET = 15,
};

/* VkColorComponentFlagBits 的取值镜像。数值与 Vulkan 相同，仅作描述。 */
#define D3D12_VK_COLOR_COMPONENT_R_BIT 0x00000001u
#define D3D12_VK_COLOR_COMPONENT_G_BIT 0x00000002u
#define D3D12_VK_COLOR_COMPONENT_B_BIT 0x00000004u
#define D3D12_VK_COLOR_COMPONENT_A_BIT 0x00000008u
#define D3D12_VK_COLOR_COMPONENT_ALL_BITS 0x0000000fu

/* 一个渲染目标的 Vulkan 颜色混合状态，字段与
 * VkPipelineColorBlendAttachmentState 一一对应。blend_enable 为假时四个因子与两个
 * 运算固定为 ONE/ZERO/ADD。 */
struct d3d12_vk_blend_attachment {
   bool blend_enable;
   enum d3d12_vk_blend_factor src_color_blend_factor;
   enum d3d12_vk_blend_factor dst_color_blend_factor;
   enum d3d12_vk_blend_op color_blend_op;
   enum d3d12_vk_blend_factor src_alpha_blend_factor;
   enum d3d12_vk_blend_factor dst_alpha_blend_factor;
   enum d3d12_vk_blend_op alpha_blend_op;
   uint32_t color_write_mask;
};

/* 一份混合描述翻出的 Vulkan 颜色混合状态。失败时内容只算到出错的那一项，调用方
 * 不得使用；成功时 reason 为空串，unsupported 为假。 */
struct d3d12_vk_color_blend_state {
   bool logic_op_enable;
   enum d3d12_vk_logic_op logic_op;
   uint32_t attachment_count;
   struct d3d12_vk_blend_attachment
      attachments[D3D12_BLEND_VK_ATTACHMENT_COUNT];
   bool alpha_to_coverage_enable;
   bool independent_blend_enable;
   bool dual_source;
   bool uses_blend_factor;
   bool unsupported;
   char note[D3D12_BLEND_VK_REASON_MAX];
   char reason[D3D12_BLEND_VK_REASON_MAX];
};

/* 把混合描述翻成 Vulkan 颜色混合状态。render_target_count 是被使用的附件个数
 * （管线状态的 NumRenderTargets，不得大于 8）；null_attachment_mask 的第 i 位为 1
 * 表示附件 i 是空附件（渲染目标格式为 UNKNOWN 或不能作颜色附件，或没有像素
 * 着色器），这一附件按 vkd3d-proton 清零：不混合、写掩码 0。caps 是内部设备的
 * 图形能力：开逻辑运算要 logic_op，用 SRC1 系列因子要 dual_src_blend，附件之间
 * 不相同要 independent_blend，缺一项时写原因拒绝并置 unsupported。
 *
 * 成功返回 NULL；失败写 out->reason 并返回 out->reason，同时置 unsupported
 * （缺能力置 1，组合不合法置 0）。out 为空时返回一句固定原因，desc 或 caps 为空、
 * 个数越过 8 时写原因拒绝。 */
const char *
d3d12_blend_vk_translate(const D3D12DDI_BLEND_DESC_0010 *desc,
                         unsigned render_target_count,
                         unsigned null_attachment_mask,
                         const struct d3d12_gfx_caps *caps,
                         struct d3d12_vk_color_blend_state *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_BLEND_VK_H */
