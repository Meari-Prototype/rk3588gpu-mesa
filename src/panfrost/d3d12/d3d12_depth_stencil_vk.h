/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 深度模板描述翻成 Vulkan 的深度模板状态（模块文档
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/depth-stencil/）。
 *
 * 输入是深度模板状态对象里存的 D3D12DDI_DEPTH_STENCIL_DESC_0095 副本
 * （d3d12_depth_stencil_state_get_desc 交出），输出是逐字段对应
 * VkPipelineDepthStencilStateCreateInfo 的普通结构，不是 VkPipeline 对象，也不
 * 引用后端对象。
 *
 * 本头不包含 vulkan.h：下面的 D3D12_VK_* 常量镜像 Vulkan 的枚举取值，数值与
 * Vulkan 相同，仅作描述。图形管线状态按这些值填 Vulkan 结构。
 *
 * 翻译入口是纯函数：不写日志、不分配内存、不依赖设备。只读被使用的字段（规则按
 * vkd3d-proton，见 d3d12_depth_stencil_vk.c 的文件头），越出枚举的取缺省值并把
 * 第一条写进 out->note，由调用方写日志。成功时返回 NULL；只在参数为空时把原因
 * 写进 out->reason 并返回它的指针。DepthBoundsTestEnable 按非 0 为真收下，界限由
 * OMSetDepthBounds 动态给出；Vulkan 固定功能的 depthBoundsTestEnable 仍保持假。
 *
 * 输出各字段的含义：
 *   - depth_test_enable、depth_write_enable：VkPipelineDepthStencilStateCreateInfo
 *     的同名字段。DepthEnable 为假时两者都为假，DepthWriteMask 不读；DepthEnable
 *     为真时写入取 DepthWriteMask 的 ALL 位；
 *   - depth_compare_op：同结构的 depthCompareOp。DepthEnable 为假时输出 NEVER、
 *     DepthFunc 不读，与 vkd3d-proton 相同；表外值（含 0）取 NEVER；
 *   - depth_bounds_test_enable、min_depth_bounds、max_depth_bounds：前端是否打开
 *     D3D12 深度范围测试及两个缺省界限。DepthBoundsTestEnable 非 0 按真收下，两个
 *     界限固定为 0 与 1；图形状态转交时 Vulkan 固定功能测试仍保持关闭；
 *   - stencil_test_enable：同结构的 stencilTestEnable。StencilEnable 为假时两面
 *     不读，正反面结构全为零，Vulkan 忽略它们；
 *   - front、back：同结构的 front、back（VkStencilOpState）。四个运算与比较逐项
 *     映射（运算表外取 KEEP、比较表外取 NEVER），compare_mask 与 write_mask 取
 *     该面的读、写掩码，reference 固定为 0；FrontEnable 或 BackEnable 为假的那一面
 *     用 KEEP 运算与 ALWAYS 比较表达"该面不写模板"，掩码仍然保留；
 *   - stencil_reference_dynamic：模板测试开着时为真，调用方要把模板参考值设成
 *     动态状态，取值由 OMSetStencilRef 在命令上给出；
 *   - face_flag_off：StencilEnable 为真而 FrontEnable 或 BackEnable 为 0。两个
 *     开关的语义没有参考，调用方据此写一行原值，供开发板判定；
 *   - note：第一个越出枚举而按缺省值翻译的字段，没有时为空串；
 *   - unsupported：本次拒绝是描述不合法（0）。翻译入口只在 out 或 desc 为空时
 *     失败并写原因，本模块没有因缺少能力置 1 的路径；图形管线状态按它选返回码，
 *     这里的拒绝因此都返回 E_INVALIDARG。
 *
 * 文档：D12-PSO-DS
 */

#ifndef D3D12_DEPTH_STENCIL_VK_H
#define D3D12_DEPTH_STENCIL_VK_H

#include "d3d12_adapter.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 原因串的上限。最长的一项写出字段名与原值。 */
#define D3D12_DEPTH_STENCIL_VK_REASON_MAX 256

/* VkCompareOp 的取值镜像。数值与 Vulkan 相同，仅作描述。 */
enum d3d12_vk_compare_op {
   D3D12_VK_COMPARE_OP_NEVER = 0,
   D3D12_VK_COMPARE_OP_LESS = 1,
   D3D12_VK_COMPARE_OP_EQUAL = 2,
   D3D12_VK_COMPARE_OP_LESS_OR_EQUAL = 3,
   D3D12_VK_COMPARE_OP_GREATER = 4,
   D3D12_VK_COMPARE_OP_NOT_EQUAL = 5,
   D3D12_VK_COMPARE_OP_GREATER_OR_EQUAL = 6,
   D3D12_VK_COMPARE_OP_ALWAYS = 7,
};

/* VkStencilOp 的取值镜像。数值与 Vulkan 相同，仅作描述。 */
enum d3d12_vk_stencil_op {
   D3D12_VK_STENCIL_OP_KEEP = 0,
   D3D12_VK_STENCIL_OP_ZERO = 1,
   D3D12_VK_STENCIL_OP_REPLACE = 2,
   D3D12_VK_STENCIL_OP_INCREMENT_AND_CLAMP = 3,
   D3D12_VK_STENCIL_OP_DECREMENT_AND_CLAMP = 4,
   D3D12_VK_STENCIL_OP_INVERT = 5,
   D3D12_VK_STENCIL_OP_INCREMENT_AND_WRAP = 6,
   D3D12_VK_STENCIL_OP_DECREMENT_AND_WRAP = 7,
};

/* 一面的 Vulkan 模板状态，字段与 VkStencilOpState 一一对应。reference 由
 * OMSetStencilRef 动态给，这里恒为 0。 */
struct d3d12_vk_stencil_face {
   enum d3d12_vk_stencil_op fail_op;
   enum d3d12_vk_stencil_op pass_op;
   enum d3d12_vk_stencil_op depth_fail_op;
   enum d3d12_vk_compare_op compare_op;
   uint32_t compare_mask;
   uint32_t write_mask;
   uint32_t reference;
};

/* 一份深度模板描述翻出的 Vulkan 深度模板状态。失败时内容只算到出错的那一项，
 * 调用方不得使用；成功时 reason 为空串，unsupported 为假。 */
struct d3d12_vk_depth_stencil_state {
   bool depth_test_enable;
   bool depth_write_enable;
   enum d3d12_vk_compare_op depth_compare_op;
   bool depth_bounds_test_enable;
   float min_depth_bounds;
   float max_depth_bounds;
   bool stencil_test_enable;
   struct d3d12_vk_stencil_face front;
   struct d3d12_vk_stencil_face back;
   bool stencil_reference_dynamic;
   bool face_flag_off;
   bool unsupported;
   char note[D3D12_DEPTH_STENCIL_VK_REASON_MAX];
   char reason[D3D12_DEPTH_STENCIL_VK_REASON_MAX];
};

/* 把深度模板描述翻成 Vulkan 深度模板状态。成功返回 NULL；失败写 out->reason
 * 并返回 out->reason，同时置 unsupported（失败按描述不合法置 0，本模块没有置 1
 * 的路径）。out 为空时返回一句固定原因；desc 为空时写原因拒绝。 */
const char *
d3d12_depth_stencil_vk_translate(
   const D3D12DDI_DEPTH_STENCIL_DESC_0095 *desc,
   struct d3d12_vk_depth_stencil_state *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DEPTH_STENCIL_VK_H */
