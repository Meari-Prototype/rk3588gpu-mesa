/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 输入布局翻成 Vulkan 的顶点输入（模块文档
 * rk3588gpu-win/docs/d3d12/gfx-shaders/input-layout/）。
 *
 * 输入是元素表的副本（输入布局对象交出）、顶点着色器的输入签名副本
 * （d3d12_shader_info 交出的两组之一）、阶段链接算出的顶点变体键（取其中
 * 的顶点输入表），以及实现报出的顶点输入能力（d3d12_gfx_caps.h 的
 * struct d3d12_vertex_input_caps，取自内部设备的物理设备属性，经后端表的
 * gfx_caps 一项交出；PanVK 在 v9 起报 32 个绑定与 32 个属性）；输出是
 * VkVertexInputBindingDescription、VkVertexInputAttributeDescription 与
 * VkVertexInputBindingDivisorDescription 的普通数组，不是 VkPipeline 对象，也不
 * 引用后端对象。缺元素的用户输入挂到零绑定上（zero_binding），每个属性另记
 * 取零格式（attribute_zero_formats）。
 *
 * 每个元素按 InputRegister 对上签名里的用户条目（SystemValue 为 0 的项）；
 * InputRegister 不小于 32、签名里没有用户条目或该寄存器只有系统值条目的元素
 * 未被读取：算偏移、参加合法性规则，不产生属性，也不让它的槽位产生绑定，每种
 * 原因写一行。被读取的元素按 InputRegister 取属性位置号（顶点变体键输入表里
 * 同一寄存器的位置号，该表由 d3d12_element_layout_vertex_key_inputs 按寄存器号
 * 填，因此与阶段链接给顶点的输出位置号同一规则；表里没有这一寄存器时取寄存器
 * 号，与翻译库的缺省位置号一致）。被读取元素的顶点缓冲格式能力不经本函数查询：
 * 调用方逐元素问 d3d12_format_vertex_buffer_supported，把第 i 位为元素 i 回答的
 * vertex_buffer_ok 掩码传入；位为 0 时写原因拒绝。VkFormat 取
 * d3d12_format_vertex_pipe（d3d12_format.h）换出的取数 pipe 格式，再经后端唯一的
 * pipe 到 VkFormat 换算 d3d12_panvk_vk_format（d3d12_panvk_backend.h）；没有对应
 * 项时写原因拒绝。
 *
 * 步进字节数按槽内元素算出：该槽全部元素的偏移加元素尺寸的最大值；追加偏移的
 * 基准是同一槽位前一元素的终点，显式偏移回退时两者不同。D3D12 的真实步进来自
 * 绘制时的顶点缓冲视图（StrideInBytes），不来自输入布局；绘制段以视图的值为准，
 * 本模块给出的值只用于描述布局本身。
 *
 * 按实例的槽位按 InstanceDataStepRate 给出 divisor：步进率 1 是 Vulkan 的缺省，
 * 不写条目；0 与大于 1 的步进率各写一条，0 需要实现报出零 divisor 的能力。
 *
 * 翻译入口是纯函数：不写日志以外的副作用、不分配内存、不依赖设备。成功时返回
 * NULL；失败时把原因（元素序号、字段与原值）写进 out->reason 并返回它的指针。
 * unsupported 为真表示拒绝出自实现的能力（属性与绑定数、步进字节数、divisor、
 * 被读取元素的格式能力位为 0、格式没有 Vulkan 对应项），图形管线状态据此回
 * E_NOTIMPL；为假表示元素表与签名的组合不合法或格式没有元素字节数，回
 * E_INVALIDARG。
 *
 * 文档：D12-GSH-INPUT
 */

#ifndef D3D12_VERTEX_INPUT_VK_H
#define D3D12_VERTEX_INPUT_VK_H

#include "d3d12_adapter.h"
#include "d3d12_gfx_caps.h"
#include "d3d12_gfx_shader_key.h"

#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan_core.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 数组的上限：D3D12 的输入槽与顶点着色器输入寄存器各 32 个。 */
#define D3D12_VERTEX_INPUT_MAX_SLOTS 32u
#define D3D12_VERTEX_INPUT_MAX_ATTRIBUTES 32u

/* 零绑定的"没有"取值：没有缺元素的用户输入，或找不到空槽与可用位置号时不挂。 */
#define D3D12_VERTEX_INPUT_NO_ZERO_BINDING 0xffffffffu

/* 原因串的上限。最长的一项写出元素序号、格式与两个格式编号。 */
#define D3D12_VERTEX_INPUT_REASON_MAX 384

/* 一份元素表翻出的 Vulkan 顶点输入。失败时内容只算到出错的那一项，调用方不得
 * 使用；成功时 reason 为空串，unsupported 为假。 */
struct d3d12_vk_vertex_input {
   uint32_t binding_count;
   VkVertexInputBindingDescription
      bindings[D3D12_VERTEX_INPUT_MAX_SLOTS];
   uint32_t attribute_count;
   VkVertexInputAttributeDescription
      attributes[D3D12_VERTEX_INPUT_MAX_ATTRIBUTES];
   /* 每个属性的取零格式，与 attributes 同下标：被读取元素的取数 pipe 格式纯
    * 无符号整数取 R32G32B32A32_UINT、纯有符号整数取 _SINT、其余取 _SFLOAT；
    * 零绑定上的属性取它自己的格式。 */
   VkFormat attribute_zero_formats[D3D12_VERTEX_INPUT_MAX_ATTRIBUTES];
   uint32_t divisor_count;
   VkVertexInputBindingDivisorDescription
      divisors[D3D12_VERTEX_INPUT_MAX_SLOTS];
   /* 缺元素的用户输入挂接的零绑定槽号；没有缺元素的输入，或找不到空槽与可用
    * 位置号时为 D3D12_VERTEX_INPUT_NO_ZERO_BINDING。绘制段对这一绑定一律绑
    * 空缓冲，缺元素的输入按属性格式读 0。 */
   uint32_t zero_binding;
   /* 签名里有而元素表里没有的用户语义输入条数。挂上零绑定时每个这样的输入有
    * 一条属性（见 zero_binding），绘制段对零绑定绑空缓冲；没有零绑定时按 D3D
    * 规则读 0，不产生属性。 */
   uint32_t zero_filled_inputs;
   bool unsupported;
   char reason[D3D12_VERTEX_INPUT_REASON_MAX];
};

/* 把元素表翻成 Vulkan 的顶点输入。
 *
 * elements 与 element_count 是元素表的副本；elements 为空而 element_count 为 0
 * 表示管线没有输入布局（运行时内部图形管线的 hElementLayout 为空），这时输出
 * 为空表、签名里的用户语义输入全部读 0。signature 与 signature_count 是顶点
 * 着色器的输入签名副本，可以不带条目。vertex_key 是阶段链接算出的顶点变体键，
 * 只读其中的输入表，可以为空（为空时位置号取寄存器号）。vertex_buffer_ok 是
 * 调用方算出的顶点缓冲格式能力掩码，第 i 位为元素 i 的
 * d3d12_format_vertex_buffer_supported 回答；只对被读取的元素起作用，位为 0 的
 * 被读取元素按实现不支持拒绝，未被读取的元素不看掩码（格式仅要求有元素字节
 * 数）。caps 是实现报出的能力，不可为空。
 *
 * out 不可为空。成功返回 NULL；失败返回 out->reason，并写一行原因（第一次写
 * 全文，之后只计数）。 */
const char *
d3d12_vertex_input_translate(
   const D3D12DDIARG_INPUT_ELEMENT_DESC *elements, unsigned element_count,
   const D3D12DDIARG_SIGNATURE_ENTRY_0012 *signature, unsigned signature_count,
   const struct d3d12_gfx_shader_key *vertex_key, uint32_t vertex_buffer_ok,
   const struct d3d12_vertex_input_caps *caps,
   struct d3d12_vk_vertex_input *out);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_VERTEX_INPUT_VK_H */
