/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 文档：D12-PVK-DEV
 * D12-DRAW-TUCLR（后端表与转接）、D12-X12-ISTAT（后端表与转接）
 *
 * 后端表"绘制"一节的各项与解析一项（d3d12_cmd_backend.h 的
 * struct d3d12_cmd_backend）：
 * 把前端结构换成 PanVK 一侧收的 Vulkan 结构，随后调 panvk_d3d12.h"绘制"一节
 * 的入口，并把 VkResult 折算成 HRESULT。渲染参数换 VkRenderingInfo（颜色附件
 * 按槽位、深度与模板两面各以自己的挂载标志为条件各一个附件，存储一律 STORE，
 * 只读的 DSV 面按两面的只读标志换对应的只读布局），清除的附件与矩形换
 * VkClearAttachment 与 VkClearRect，整张清除的四个 32 位值与子资源范围换
 * VkClearColorValue 的 uint32 分量与 VkImageSubresourceRange（不做格式转换），
 * 视口与裁剪框换 VkViewport 与 VkRect2D；顶点与索引缓冲、拓扑、混合系数、深度
 * 范围、模板参考值、深度模板写入、两类绘制、间接绘制与改写属性格式是换算后的直接
 * 转交。加载方式与索引大小的常量取值相等由编译期断言核对。
 *
 * 间接执行改状态的绘制一项（模块文档 rk3588gpu-win/docs/d3d12/cmd-12x/indirect-state/）把前端的
 * 补丁描述（struct d3d12_istat_desc）经 d3d12_panvk_istat_desc
 * （d3d12_panvk_backend.h）逐字段换成 PanVK 一侧的一份，两份不要求布局相同：其中的
 * 补丁项数组两边同布局，指针直接转型；空视图经 D3D12_PANVK_TO_VK 换成 VkBuffer。
 *
 * 纹理拷贝三项把前端的拷贝区域换成 VkBufferImageCopy2 与 VkImageCopy2：字段
 * 逐个对应，图像布局统一写 VK_IMAGE_LAYOUT_GENERAL，区域个数与次序原样交
 * （前端把一行拆成的多段不在这里合并）。区域数组放堆上，分配失败回
 * E_OUTOFMEMORY。
 *
 * 前端按 void * 存与传的缓冲、图像与视图句柄，交给 PanVK 之前经
 * D3D12_PANVK_TO_VK 显式换成 VkBuffer、VkImage 与 VkImageView（32 位目标上这些
 * 句柄是 uint64_t，见 d3d12_panvk_backend.h）；顶点缓冲的句柄数组逐个换算到
 * 局部数组。
 *
 * 设图形状态一项把图形管线状态对象的内容摘要（struct d3d12_pipeline_gfx_info，
 * D12-PSO 组装时翻好的镜像结构与渲染目标、深度、采样的原值）拼成
 * VkGraphicsPipelineCreateInfo：各段着色器的阶段描述（细分管线在顶点与片元之间
 * 交外壳与域两段并挂 pTessellationState；模块为空，着色器走绑图形各段一项）、
 * 镜像结构里的顶点输入（绑定步长写 0，步长是动态状态）、输入
 * 装配的拓扑写三角形列表占位（真拓扑是动态状态）、个数 0 的视口状态、镜像的
 * 光栅化（按前端定下的两个标志挂深度裁剪与线光栅化两个结构）、镜像的多重
 * 采样（采样数、掩码与混合描述里的 alpha 转覆盖）、镜像的
 * 深度模板、镜像的颜色混合（附件数取渲染目标个数），动态状态表列基础十二项
 * （含补丁控制点数），D3D12 打开深度范围时另列第十三项 DEPTH_BOUNDS；Vulkan
 * 固定功能的 depthBoundsTestEnable 始终关闭。
 * pNext 挂 VkPipelineRenderingCreateInfo（渲染目标格式与图形着色器编译入口
 * 同一个函数 d3d12_panvk_rtv_vk_format；深度模板格式经 d3d12_format_dsv 换成附件
 * 格式与深度、模板两个面，与前端建管线状态时的核对同一个函数）。镜像枚举与
 * Vulkan 的取值相等逐个枚举由编译期断言核对；格式换不出 Vulkan 格式时按格式
 * 取值各写一次原因、返回 E_INVALIDARG。
 *
 * 槽位与个数的上限、拓扑的换算与拒绝、视口的 Y 翻转与钳位、裁剪框的换算与
 * 只读 DSV 下的写入压住都在前端（模块文档 rk3588gpu-win/docs/d3d12/draw/draws/ 与
 * rk3588gpu-win/docs/d3d12/draw/dynamic-state/）；本文件守设备与内部逻辑设备在、参数为空、
 * 常量表外与换算缓冲的分配这几条，其余照交。失败原因由 PanVK 一侧与这里写出，
 * 调用方只回答返回码。
 *
 * 本文件与 d3d12_device_panvk.c 编在同一份静态库
 * （src/panfrost/d3d12/meson.build 的 libd3d12_panvk_dev），只给 D3D12 驱动用：
 * Vulkan 驱动那一档没有调用方，行为不因本文件改变。
 */

/* 后端各项的原型、返回码折算、设备检查、句柄与格式换算，以及 PanVK 一侧的接口头
 * panvk_d3d12.h（模块文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）。定义与原型的签名
 * 不一致时编译失败。 */
#include "d3d12_panvk_backend.h"

#include "d3d12_draw_rules.h"
#include "d3d12_format.h"
#include "d3d12_pipeline_gfx.h"

#include "util/macros.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 加载方式与索引大小：取值与 Vulkan 的枚举相等，换算是原样交；不等时前端
 * 交下的常量到 PanVK 一侧就是另一个取值，编译期先拦下。 */
static_assert(D3D12_DRAW_LOAD_OP_LOAD == VK_ATTACHMENT_LOAD_OP_LOAD,
              "load op load differs");
static_assert(D3D12_DRAW_LOAD_OP_CLEAR == VK_ATTACHMENT_LOAD_OP_CLEAR,
              "load op clear differs");
static_assert(D3D12_DRAW_LOAD_OP_DONT_CARE == VK_ATTACHMENT_LOAD_OP_DONT_CARE,
              "load op dont care differs");
static_assert(D3D12_DRAW_LOAD_OP_NONE == VK_ATTACHMENT_LOAD_OP_NONE,
              "load op none differs");
static_assert(D3D12_DRAW_INDEX_TYPE_UINT16 == VK_INDEX_TYPE_UINT16,
              "16-bit index type differs");
static_assert(D3D12_DRAW_INDEX_TYPE_UINT32 == VK_INDEX_TYPE_UINT32,
              "32-bit index type differs");
/* 整张清除的图像布局：本节只有 GENERAL 一种，换算是原样交。 */
static_assert(D3D12_DRAW_IMAGE_LAYOUT_GENERAL == VK_IMAGE_LAYOUT_GENERAL,
              "the whole-image clear layout GENERAL differs");
/* 拓扑换算交出的十一个原值与 VkPrimitiveTopology 相等（d3d12_draw_rules.h 的
 * D3D12_DRAW_TOPOLOGY_VK_*）：规则头不引 Vulkan 头，按规范数值写死，换算是原样
 * 交；不等时同一取值到 PanVK 一侧就是另一个拓扑。 */
static_assert(D3D12_DRAW_TOPOLOGY_VK_POINT_LIST == VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
              "point list topology differs");
static_assert(D3D12_DRAW_TOPOLOGY_VK_LINE_LIST == VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
              "line list topology differs");
static_assert(D3D12_DRAW_TOPOLOGY_VK_LINE_STRIP == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
              "line strip topology differs");
static_assert(D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_LIST ==
                 VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
              "triangle list topology differs");
static_assert(D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_STRIP ==
                 VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
              "triangle strip topology differs");
static_assert(D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_FAN ==
                 VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN,
              "triangle fan topology differs");
static_assert(D3D12_DRAW_TOPOLOGY_VK_LINE_LIST_WITH_ADJACENCY ==
                 VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY,
              "line list with adjacency topology differs");
static_assert(D3D12_DRAW_TOPOLOGY_VK_LINE_STRIP_WITH_ADJACENCY ==
                 VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY,
              "line strip with adjacency topology differs");
static_assert(D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_LIST_WITH_ADJACENCY ==
                 VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY,
              "triangle list with adjacency topology differs");
static_assert(D3D12_DRAW_TOPOLOGY_VK_TRIANGLE_STRIP_WITH_ADJACENCY ==
                 VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY,
              "triangle strip with adjacency topology differs");
static_assert(D3D12_DRAW_TOPOLOGY_VK_PATCH_LIST ==
                 VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
              "patch list topology differs");
/* 清除附件的 aspect 位沿用纹理一节的常量，与 VkImageAspectFlags 相等。 */
static_assert(D3D12_IMAGE_ASPECT_COLOR == VK_IMAGE_ASPECT_COLOR_BIT,
              "color aspect differs");
static_assert(D3D12_IMAGE_ASPECT_DEPTH == VK_IMAGE_ASPECT_DEPTH_BIT,
              "depth aspect differs");
static_assert(D3D12_IMAGE_ASPECT_STENCIL == VK_IMAGE_ASPECT_STENCIL_BIT,
              "stencil aspect differs");
/* 解析方式与转换位（d3d12_device.h 的 D3D12_DRAW_RESOLVE_MODE_* 与
 * D3D12_DRAW_RESOLVE_SKIP_TRANSFER_FUNCTION）：后端表"绘制"一节的解析一项用，
 * 换算是原样交；不等时前端交下的方式到 PanVK 一侧就是另一种解析。 */
static_assert(D3D12_DRAW_RESOLVE_MODE_NONE == VK_RESOLVE_MODE_NONE,
              "the resolve mode NONE matches VK_RESOLVE_MODE_NONE");
static_assert(D3D12_DRAW_RESOLVE_MODE_SAMPLE_ZERO ==
                 VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,
              "the resolve mode SAMPLE_ZERO matches VK_RESOLVE_MODE_SAMPLE_ZERO_BIT");
static_assert(D3D12_DRAW_RESOLVE_MODE_AVERAGE == VK_RESOLVE_MODE_AVERAGE_BIT,
              "the resolve mode AVERAGE matches VK_RESOLVE_MODE_AVERAGE_BIT");
static_assert(D3D12_DRAW_RESOLVE_MODE_MIN == VK_RESOLVE_MODE_MIN_BIT,
              "the resolve mode MIN matches VK_RESOLVE_MODE_MIN_BIT");
static_assert(D3D12_DRAW_RESOLVE_MODE_MAX == VK_RESOLVE_MODE_MAX_BIT,
              "the resolve mode MAX matches VK_RESOLVE_MODE_MAX_BIT");
static_assert(D3D12_DRAW_RESOLVE_SKIP_TRANSFER_FUNCTION ==
                 VK_RESOLVE_IMAGE_SKIP_TRANSFER_FUNCTION_BIT_KHR,
              "the resolve skip-transfer-function flag matches "
              "VK_RESOLVE_IMAGE_SKIP_TRANSFER_FUNCTION_BIT_KHR");

/* 图形管线状态摘要里的镜像枚举与 Vulkan 的取值相等：相等时逐字段复制就是
 * 换算，不等时同一取值到 PanVK 一侧是另一个含义，编译期先拦下。逐个枚举
 * 核对（d3d12_blend_vk.h、d3d12_rasterizer_vk.h、d3d12_depth_stencil_vk.h 的
 * 镜像；顶点输入的描述结构直接用 Vulkan 的类型，没有镜像）。 */

/* VkBlendFactor 的取值镜像。 */
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_ZERO == VK_BLEND_FACTOR_ZERO,
              "blend factor zero differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_ONE == VK_BLEND_FACTOR_ONE,
              "blend factor one differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_SRC_COLOR == VK_BLEND_FACTOR_SRC_COLOR,
              "blend factor src color differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR ==
                 VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
              "blend factor one minus src color differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_DST_COLOR == VK_BLEND_FACTOR_DST_COLOR,
              "blend factor dst color differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR ==
                 VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
              "blend factor one minus dst color differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_SRC_ALPHA == VK_BLEND_FACTOR_SRC_ALPHA,
              "blend factor src alpha differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA ==
                 VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
              "blend factor one minus src alpha differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_DST_ALPHA == VK_BLEND_FACTOR_DST_ALPHA,
              "blend factor dst alpha differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA ==
                 VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
              "blend factor one minus dst alpha differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_CONSTANT_COLOR ==
                 VK_BLEND_FACTOR_CONSTANT_COLOR,
              "blend factor constant color differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR ==
                 VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
              "blend factor one minus constant color differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_CONSTANT_ALPHA ==
                 VK_BLEND_FACTOR_CONSTANT_ALPHA,
              "blend factor constant alpha differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA ==
                 VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
              "blend factor one minus constant alpha differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_SRC_ALPHA_SATURATE ==
                 VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
              "blend factor src alpha saturate differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_SRC1_COLOR == VK_BLEND_FACTOR_SRC1_COLOR,
              "blend factor src1 color differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR ==
                 VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,
              "blend factor one minus src1 color differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_SRC1_ALPHA == VK_BLEND_FACTOR_SRC1_ALPHA,
              "blend factor src1 alpha differs");
static_assert((unsigned)D3D12_VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA ==
                 VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA,
              "blend factor one minus src1 alpha differs");

/* VkBlendOp 的取值镜像。 */
static_assert((unsigned)D3D12_VK_BLEND_OP_ADD == VK_BLEND_OP_ADD, "blend op add differs");
static_assert((unsigned)D3D12_VK_BLEND_OP_SUBTRACT == VK_BLEND_OP_SUBTRACT,
              "blend op subtract differs");
static_assert((unsigned)D3D12_VK_BLEND_OP_REVERSE_SUBTRACT == VK_BLEND_OP_REVERSE_SUBTRACT,
              "blend op reverse subtract differs");
static_assert((unsigned)D3D12_VK_BLEND_OP_MIN == VK_BLEND_OP_MIN, "blend op min differs");
static_assert((unsigned)D3D12_VK_BLEND_OP_MAX == VK_BLEND_OP_MAX, "blend op max differs");

/* VkLogicOp 的取值镜像。 */
static_assert((unsigned)D3D12_VK_LOGIC_OP_CLEAR == VK_LOGIC_OP_CLEAR,
              "logic op clear differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_AND == VK_LOGIC_OP_AND, "logic op and differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_AND_REVERSE == VK_LOGIC_OP_AND_REVERSE,
              "logic op and reverse differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_COPY == VK_LOGIC_OP_COPY,
              "logic op copy differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_AND_INVERTED == VK_LOGIC_OP_AND_INVERTED,
              "logic op and inverted differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_NO_OP == VK_LOGIC_OP_NO_OP,
              "logic op no op differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_XOR == VK_LOGIC_OP_XOR, "logic op xor differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_OR == VK_LOGIC_OP_OR, "logic op or differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_NOR == VK_LOGIC_OP_NOR, "logic op nor differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_EQUIVALENT == VK_LOGIC_OP_EQUIVALENT,
              "logic op equivalent differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_INVERT == VK_LOGIC_OP_INVERT,
              "logic op invert differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_OR_REVERSE == VK_LOGIC_OP_OR_REVERSE,
              "logic op or reverse differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_COPY_INVERTED == VK_LOGIC_OP_COPY_INVERTED,
              "logic op copy inverted differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_OR_INVERTED == VK_LOGIC_OP_OR_INVERTED,
              "logic op or inverted differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_NAND == VK_LOGIC_OP_NAND,
              "logic op nand differs");
static_assert((unsigned)D3D12_VK_LOGIC_OP_SET == VK_LOGIC_OP_SET, "logic op set differs");

/* VkColorComponentFlagBits 的取值镜像。 */
static_assert((unsigned)D3D12_VK_COLOR_COMPONENT_R_BIT == VK_COLOR_COMPONENT_R_BIT,
              "color component r differs");
static_assert((unsigned)D3D12_VK_COLOR_COMPONENT_G_BIT == VK_COLOR_COMPONENT_G_BIT,
              "color component g differs");
static_assert((unsigned)D3D12_VK_COLOR_COMPONENT_B_BIT == VK_COLOR_COMPONENT_B_BIT,
              "color component b differs");
static_assert((unsigned)D3D12_VK_COLOR_COMPONENT_A_BIT == VK_COLOR_COMPONENT_A_BIT,
              "color component a differs");

/* VkPolygonMode 的取值镜像（D3D12 没有点填充，镜像只有两项）。 */
static_assert((unsigned)D3D12_VK_POLYGON_MODE_FILL == VK_POLYGON_MODE_FILL,
              "polygon mode fill differs");
static_assert((unsigned)D3D12_VK_POLYGON_MODE_LINE == VK_POLYGON_MODE_LINE,
              "polygon mode line differs");

/* VkCullModeFlagBits 的取值镜像。 */
static_assert((unsigned)D3D12_VK_CULL_MODE_NONE == VK_CULL_MODE_NONE,
              "cull mode none differs");
static_assert((unsigned)D3D12_VK_CULL_MODE_FRONT_BIT == VK_CULL_MODE_FRONT_BIT,
              "cull mode front differs");
static_assert((unsigned)D3D12_VK_CULL_MODE_BACK_BIT == VK_CULL_MODE_BACK_BIT,
              "cull mode back differs");

/* VkFrontFace 的取值镜像。 */
static_assert((unsigned)D3D12_VK_FRONT_FACE_COUNTER_CLOCKWISE ==
                 VK_FRONT_FACE_COUNTER_CLOCKWISE,
              "front face counter clockwise differs");
static_assert((unsigned)D3D12_VK_FRONT_FACE_CLOCKWISE == VK_FRONT_FACE_CLOCKWISE,
              "front face clockwise differs");

/* VkLineRasterizationMode 的取值镜像。 */
static_assert((unsigned)D3D12_VK_LINE_RASTERIZATION_MODE_DEFAULT ==
                 VK_LINE_RASTERIZATION_MODE_DEFAULT,
              "line mode default differs");
static_assert((unsigned)D3D12_VK_LINE_RASTERIZATION_MODE_RECTANGULAR ==
                 VK_LINE_RASTERIZATION_MODE_RECTANGULAR,
              "line mode rectangular differs");
static_assert((unsigned)D3D12_VK_LINE_RASTERIZATION_MODE_BRESENHAM ==
                 VK_LINE_RASTERIZATION_MODE_BRESENHAM,
              "line mode bresenham differs");
static_assert((unsigned)D3D12_VK_LINE_RASTERIZATION_MODE_RECTANGULAR_SMOOTH ==
                 VK_LINE_RASTERIZATION_MODE_RECTANGULAR_SMOOTH,
              "line mode rectangular smooth differs");

/* VkConservativeRasterizationMode 的取值镜像（NONE 的 -1 是"不挂结构"的
 * 哨兵，与 Vulkan 的 DISABLED 不是同一个值，不核）。 */
static_assert((unsigned)D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED ==
                 VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT,
              "conservative mode disabled differs");
static_assert((unsigned)D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE ==
                 VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE_EXT,
              "conservative mode overestimate differs");
static_assert((unsigned)D3D12_VK_CONSERVATIVE_RASTERIZATION_MODE_UNDERESTIMATE ==
                 VK_CONSERVATIVE_RASTERIZATION_MODE_UNDERESTIMATE_EXT,
              "conservative mode underestimate differs");

/* VkCompareOp 的取值镜像。 */
static_assert((unsigned)D3D12_VK_COMPARE_OP_NEVER == VK_COMPARE_OP_NEVER,
              "compare op never differs");
static_assert((unsigned)D3D12_VK_COMPARE_OP_LESS == VK_COMPARE_OP_LESS,
              "compare op less differs");
static_assert((unsigned)D3D12_VK_COMPARE_OP_EQUAL == VK_COMPARE_OP_EQUAL,
              "compare op equal differs");
static_assert((unsigned)D3D12_VK_COMPARE_OP_LESS_OR_EQUAL == VK_COMPARE_OP_LESS_OR_EQUAL,
              "compare op less or equal differs");
static_assert((unsigned)D3D12_VK_COMPARE_OP_GREATER == VK_COMPARE_OP_GREATER,
              "compare op greater differs");
static_assert((unsigned)D3D12_VK_COMPARE_OP_NOT_EQUAL == VK_COMPARE_OP_NOT_EQUAL,
              "compare op not equal differs");
static_assert((unsigned)D3D12_VK_COMPARE_OP_GREATER_OR_EQUAL ==
                 VK_COMPARE_OP_GREATER_OR_EQUAL,
              "compare op greater or equal differs");
static_assert((unsigned)D3D12_VK_COMPARE_OP_ALWAYS == VK_COMPARE_OP_ALWAYS,
              "compare op always differs");

/* VkStencilOp 的取值镜像。 */
static_assert((unsigned)D3D12_VK_STENCIL_OP_KEEP == VK_STENCIL_OP_KEEP,
              "stencil op keep differs");
static_assert((unsigned)D3D12_VK_STENCIL_OP_ZERO == VK_STENCIL_OP_ZERO,
              "stencil op zero differs");
static_assert((unsigned)D3D12_VK_STENCIL_OP_REPLACE == VK_STENCIL_OP_REPLACE,
              "stencil op replace differs");
static_assert((unsigned)D3D12_VK_STENCIL_OP_INCREMENT_AND_CLAMP ==
                 VK_STENCIL_OP_INCREMENT_AND_CLAMP,
              "stencil op increment and clamp differs");
static_assert((unsigned)D3D12_VK_STENCIL_OP_DECREMENT_AND_CLAMP ==
                 VK_STENCIL_OP_DECREMENT_AND_CLAMP,
              "stencil op decrement and clamp differs");
static_assert((unsigned)D3D12_VK_STENCIL_OP_INVERT == VK_STENCIL_OP_INVERT,
              "stencil op invert differs");
static_assert((unsigned)D3D12_VK_STENCIL_OP_INCREMENT_AND_WRAP ==
                 VK_STENCIL_OP_INCREMENT_AND_WRAP,
              "stencil op increment and wrap differs");
static_assert((unsigned)D3D12_VK_STENCIL_OP_DECREMENT_AND_WRAP ==
                 VK_STENCIL_OP_DECREMENT_AND_WRAP,
              "stencil op decrement and wrap differs");

/* ---- 渲染通道三项（D12-RT-PASS）------------------------------------------- */

/* 只读的 DSV 面按两面的只读标志换布局：不读的面一律 GENERAL；只读的面在另
 * 一面也挂着且也只读时用深度模板只读布局（一面可写就不取双面只读的取值），
 * 深度一面单独只读用深度只读布局，模板一面单独只读没有对应的取值，仍用
 * GENERAL（PanVK 不按布局做转换，布局只供运行时的有效性核对）[推断：单面
 * 只读布局的取法]。 */
static VkImageLayout
d3d12_panvk_draw_ds_layout(bool is_depth, bool read_only, bool other_attached,
                           bool other_read_only)
{
   if (!read_only)
      return VK_IMAGE_LAYOUT_GENERAL;
   if (other_attached && other_read_only)
      return VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
   return is_depth ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL
                   : VK_IMAGE_LAYOUT_GENERAL;
}

/* 渲染参数换 VkRenderingAttachmentInfo。视图按不透明指针原样交（空视图是
 * 合法的无附件），布局按上面两条换，存储一律 STORE，清除值按加载方式交
 * （Vulkan 的联合体按面读，非 CLEAR 的加载方式不清除值，交什么都一样，
 * 这里按字段原样填）。 */
static void
d3d12_panvk_draw_fill_color_att(VkRenderingAttachmentInfo *att,
                                const struct d3d12_draw_color_attachment *in)
{
   *att = (VkRenderingAttachmentInfo){
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = D3D12_PANVK_TO_VK(VkImageView, in->view),
      .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .loadOp = (VkAttachmentLoadOp)in->load_op,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
   };
   memcpy(att->clearValue.color.float32, in->clear_value,
          sizeof(att->clearValue.color.float32));
}

/* 开一次通道：渲染参数换 VkRenderingInfo。颜色附件数组、深度与模板两个附件
 * 信息都只在本次调用期间使用（PanVK 一侧经分发表在调用内复制），放栈上；
 * 深度模板视图为空时不挂两面，视图非空时两面也各以自己的挂载标志为条件
 * （前端按深度模板格式的平面交，格式没有的面不挂，挂上就是无效的渲染
 * 信息）。视图掩码原样进 VkRenderingInfo.viewMask：非 0 时通道是多视图的，
 * 视图号就是层号、层数由掩码定（Vulkan 的 VUID-VkRenderingInfo-viewMask-06128
 * 与 VUID-VkRenderingInfo-multiview-06127，后者的核对在 PanVK 一侧）。 */
HRESULT
d3d12_panvk_cmd_begin_rendering(struct d3d12_device *dev, void *cmdbuf,
                                const struct d3d12_draw_render_params *params)
{
   VkRenderingAttachmentInfo color[8];
   VkRenderingAttachmentInfo depth_att;
   VkRenderingAttachmentInfo stencil_att;
   VkRenderingInfo info;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (params == NULL) {
      D3D12_LOG_ONCE("null params",
                     "%s: render params is NULL, return E_FAIL (0x80004005)",
                     __func__);
      return E_FAIL;
   }
   /* 个数超过槽位数的渲染参数不是前端会交下的描述：前端推断按 OMSetRenderTargets
    * 的上限收，这里拦下并写取值，不交给 PanVK 一侧再判一遍。 */
   if (params->color_count > ARRAY_SIZE(params->color)) {
      D3D12_LOG_ONCE("color attachment count",
                     "%s: color attachment count %u exceeds the %u render "
                     "target slots, return E_FAIL (0x80004005)",
                     __func__, params->color_count,
                     (unsigned)ARRAY_SIZE(params->color));
      return E_FAIL;
   }

   for (uint32_t i = 0; i < params->color_count; i++)
      d3d12_panvk_draw_fill_color_att(&color[i], &params->color[i]);

   info = (VkRenderingInfo){
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .renderArea = {.offset = {.x = params->area_x, .y = params->area_y},
                     .extent = {.width = params->area_width,
                                .height = params->area_height}},
      .layerCount = params->layer_count,
      .viewMask = params->view_mask,
      .colorAttachmentCount = params->color_count,
      .pColorAttachments = color,
   };

   if (params->depth_stencil_view != NULL) {
      if (params->depth.attach) {
         depth_att = (VkRenderingAttachmentInfo){
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = D3D12_PANVK_TO_VK(VkImageView,
                                           params->depth_stencil_view),
            .imageLayout = d3d12_panvk_draw_ds_layout(
               true, params->depth.read_only, params->stencil.attach,
               params->stencil.read_only),
            .loadOp = (VkAttachmentLoadOp)params->depth.load_op,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue.depthStencil.depth = params->depth.clear_depth,
         };
         info.pDepthAttachment = &depth_att;
      }

      if (params->stencil.attach) {
         stencil_att = (VkRenderingAttachmentInfo){
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = D3D12_PANVK_TO_VK(VkImageView,
                                           params->depth_stencil_view),
            .imageLayout = d3d12_panvk_draw_ds_layout(
               false, params->stencil.read_only, params->depth.attach,
               params->depth.read_only),
            .loadOp = (VkAttachmentLoadOp)params->stencil.load_op,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue.depthStencil.stencil = params->stencil.clear_stencil,
         };
         info.pStencilAttachment = &stencil_att;
      }
   }

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_begin_rendering(
      dev->logical_device, cmdbuf, &info));
}

HRESULT
d3d12_panvk_cmd_end_rendering(struct d3d12_device *dev, void *cmdbuf)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(
      panvk_d3d12_internal_cmd_end_rendering(dev->logical_device, cmdbuf));
}

/* 通道内按矩形清附件：附件与矩形两个数组的条数由调用方给出，换算的数组在
 * 堆上分配（清除的附件数与矩形数没有上限，不在换算处设一个截断的界限）。
 * 分配失败返回 E_OUTOFMEMORY；count 为 0 或 rect_count 为 0 时不分配，空数组
 * 交下去由 PanVK 一侧写原因拒绝。 */
HRESULT
d3d12_panvk_cmd_clear_attachments(
   struct d3d12_device *dev, void *cmdbuf, uint32_t count,
   const struct d3d12_draw_clear_attachment *attachments, uint32_t rect_count,
   const struct d3d12_draw_clear_rect *rects)
{
   VkClearAttachment *vulkan_attachments = NULL;
   VkClearRect *vulkan_rects = NULL;
   HRESULT hr;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (count > 0 && attachments != NULL) {
      vulkan_attachments = malloc(count * sizeof(*vulkan_attachments));
      if (vulkan_attachments == NULL) {
         D3D12_LOG_ONCE("out of host memory",
                        "%s: cannot allocate %u clear attachment(s), return "
                        "E_OUTOFMEMORY (0x8007000e)",
                        __func__, count);
         return E_OUTOFMEMORY;
      }
      for (uint32_t i = 0; i < count; i++) {
         vulkan_attachments[i] = (VkClearAttachment){
            .aspectMask = attachments[i].aspects,
            .colorAttachment = attachments[i].color_attachment,
         };
         if (attachments[i].aspects & D3D12_IMAGE_ASPECT_COLOR) {
            memcpy(vulkan_attachments[i].clearValue.color.float32,
                   attachments[i].color,
                   sizeof(vulkan_attachments[i].clearValue.color.float32));
         }
         if (attachments[i].aspects &
             (D3D12_IMAGE_ASPECT_DEPTH | D3D12_IMAGE_ASPECT_STENCIL)) {
            vulkan_attachments[i].clearValue.depthStencil.depth =
               attachments[i].depth;
            vulkan_attachments[i].clearValue.depthStencil.stencil =
               attachments[i].stencil;
         }
      }
   }

   if (rect_count > 0 && rects != NULL) {
      vulkan_rects = malloc(rect_count * sizeof(*vulkan_rects));
      if (vulkan_rects == NULL) {
         free(vulkan_attachments);
         D3D12_LOG_ONCE("out of host memory",
                        "%s: cannot allocate %u clear rect(s), return "
                        "E_OUTOFMEMORY (0x8007000e)",
                        __func__, rect_count);
         return E_OUTOFMEMORY;
      }
      for (uint32_t i = 0; i < rect_count; i++) {
         vulkan_rects[i] = (VkClearRect){
            .rect = {.offset = {.x = rects[i].x, .y = rects[i].y},
                     .extent = {.width = rects[i].width,
                                .height = rects[i].height}},
            .baseArrayLayer = rects[i].base_layer,
            .layerCount = rects[i].layer_count,
         };
      }
   }

   hr = d3d12_panvk_hr(panvk_d3d12_internal_cmd_clear_attachments(
      dev->logical_device, cmdbuf, count, vulkan_attachments, rect_count,
      vulkan_rects));

   free(vulkan_attachments);
   free(vulkan_rects);
   return hr;
}

/* 整张清一张颜色图像：清除值的四个 32 位字按位复制进 VkClearColorValue 的
 * uint32 分量（整数的位串由前端按视图格式截断、浮点与规格化格式由前端从这四个
 * 字解码，本文件不做格式转换），子资源范围一个、在栈上。图像、清除值或范围为空
 * 时写一行原因并返回 E_INVALIDARG（取值核对在 PanVK 一侧）。 */
HRESULT
d3d12_panvk_cmd_clear_color_image(struct d3d12_device *dev, void *cmdbuf,
                                  void *image, uint32_t layout,
                                  const uint32_t clear_value[4],
                                  const struct d3d12_draw_image_range *range)
{
   VkImageSubresourceRange vk_range;
   VkClearColorValue color;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (image == NULL || clear_value == NULL || range == NULL) {
      D3D12_LOG_ONCE("null clear color image argument",
                     "%s: invalid argument: image is %s, clear value is %s, "
                     "range is %s, return E_INVALIDARG (0x80070057)",
                     __func__, image == NULL ? "NULL" : "valid",
                     clear_value == NULL ? "NULL" : "valid",
                     range == NULL ? "NULL" : "valid");
      return E_INVALIDARG;
   }

   memcpy(color.uint32, clear_value, sizeof(color.uint32));
   vk_range = (VkImageSubresourceRange){
      .aspectMask = range->aspects,
      .baseMipLevel = range->mip_level,
      .levelCount = range->level_count,
      .baseArrayLayer = range->base_array_layer,
      .layerCount = range->layer_count,
   };

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_clear_color_image(
      dev->logical_device, cmdbuf, D3D12_PANVK_TO_VK(VkImage, image),
      (VkImageLayout)layout, &color, 1, &vk_range));
}

/* ---- 纹理拷贝三项（D12-DRAW-TCOPY）---------------------------------------- */

/* 缓冲与图像之间的区域换 VkBufferImageCopy2：字段逐个对应，sType 补上，pNext
 * 为空，图像布局由调用方统一写 GENERAL。区域数组放堆上：前端可能把一行拆成
 * 多段，个数不设上限（换算处不设截断的界限）。 */
static VkBufferImageCopy2 *
d3d12_panvk_draw_copy_regions(uint32_t count,
                              const struct d3d12_draw_image_copy_region *in)
{
   VkBufferImageCopy2 *out = malloc(count * sizeof(*out));

   if (out == NULL)
      return NULL;

   for (uint32_t i = 0; i < count; i++) {
      out[i] = (VkBufferImageCopy2){
         .sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2,
         .bufferOffset = in[i].buffer_offset,
         .bufferRowLength = in[i].buffer_row_length,
         .bufferImageHeight = in[i].buffer_image_height,
         .imageSubresource = {.aspectMask = in[i].aspects,
                              .mipLevel = in[i].mip_level,
                              .baseArrayLayer = in[i].base_array_layer,
                              .layerCount = in[i].layer_count},
         .imageOffset = {.x = in[i].image_offset[0],
                         .y = in[i].image_offset[1],
                         .z = in[i].image_offset[2]},
         .imageExtent = {.width = in[i].image_extent[0],
                         .height = in[i].image_extent[1],
                         .depth = in[i].image_extent[2]},
      };
   }
   return out;
}

/* 图像之间的区域换 VkImageCopy2：两端的子资源与偏移、共用的尺寸。 */
static VkImageCopy2 *
d3d12_panvk_draw_image_copy_regions(uint32_t count,
                                    const struct d3d12_draw_image_copy *in)
{
   VkImageCopy2 *out = malloc(count * sizeof(*out));

   if (out == NULL)
      return NULL;

   for (uint32_t i = 0; i < count; i++) {
      out[i] = (VkImageCopy2){
         .sType = VK_STRUCTURE_TYPE_IMAGE_COPY_2,
         .srcSubresource = {.aspectMask = in[i].src_aspects,
                            .mipLevel = in[i].src_mip_level,
                            .baseArrayLayer = in[i].src_base_array_layer,
                            .layerCount = in[i].src_layer_count},
         .srcOffset = {.x = in[i].src_offset[0],
                       .y = in[i].src_offset[1],
                       .z = in[i].src_offset[2]},
         .dstSubresource = {.aspectMask = in[i].dst_aspects,
                            .mipLevel = in[i].dst_mip_level,
                            .baseArrayLayer = in[i].dst_base_array_layer,
                            .layerCount = in[i].dst_layer_count},
         .dstOffset = {.x = in[i].dst_offset[0],
                       .y = in[i].dst_offset[1],
                       .z = in[i].dst_offset[2]},
         .extent = {.width = in[i].extent[0],
                    .height = in[i].extent[1],
                    .depth = in[i].extent[2]},
      };
   }
   return out;
}

/* 图像到缓冲：区域个数为 0 或数组为空时不分配，空数组交下去由 PanVK 一侧写
 * 原因拒绝；分配失败返回 E_OUTOFMEMORY。 */
HRESULT
d3d12_panvk_cmd_copy_image_to_buffer(
   struct d3d12_device *dev, void *cmdbuf, void *image, void *buffer,
   uint32_t region_count, const struct d3d12_draw_image_copy_region *regions)
{
   VkBufferImageCopy2 *vulkan_regions = NULL;
   VkCopyImageToBufferInfo2 info;
   HRESULT hr;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (region_count > 0 && regions != NULL) {
      vulkan_regions = d3d12_panvk_draw_copy_regions(region_count, regions);
      if (vulkan_regions == NULL) {
         D3D12_LOG_ONCE("out of host memory",
                        "%s: cannot allocate %u copy region(s), return "
                        "E_OUTOFMEMORY (0x8007000e)",
                        __func__, region_count);
         return E_OUTOFMEMORY;
      }
   }

   info = (VkCopyImageToBufferInfo2){
      .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2,
      .srcImage = D3D12_PANVK_TO_VK(VkImage, image),
      .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .dstBuffer = D3D12_PANVK_TO_VK(VkBuffer, buffer),
      .regionCount = region_count,
      .pRegions = vulkan_regions,
   };

   hr = d3d12_panvk_hr(panvk_d3d12_internal_cmd_copy_image_to_buffer(
      dev->logical_device, cmdbuf, &info));
   free(vulkan_regions);
   return hr;
}

/* 缓冲到图像：同上一项，方向相反。 */
HRESULT
d3d12_panvk_cmd_copy_buffer_to_image(
   struct d3d12_device *dev, void *cmdbuf, void *buffer, void *image,
   uint32_t region_count, const struct d3d12_draw_image_copy_region *regions)
{
   VkBufferImageCopy2 *vulkan_regions = NULL;
   VkCopyBufferToImageInfo2 info;
   HRESULT hr;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (region_count > 0 && regions != NULL) {
      vulkan_regions = d3d12_panvk_draw_copy_regions(region_count, regions);
      if (vulkan_regions == NULL) {
         D3D12_LOG_ONCE("out of host memory",
                        "%s: cannot allocate %u copy region(s), return "
                        "E_OUTOFMEMORY (0x8007000e)",
                        __func__, region_count);
         return E_OUTOFMEMORY;
      }
   }

   info = (VkCopyBufferToImageInfo2){
      .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2,
      .srcBuffer = D3D12_PANVK_TO_VK(VkBuffer, buffer),
      .dstImage = D3D12_PANVK_TO_VK(VkImage, image),
      .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .regionCount = region_count,
      .pRegions = vulkan_regions,
   };

   hr = d3d12_panvk_hr(panvk_d3d12_internal_cmd_copy_buffer_to_image(
      dev->logical_device, cmdbuf, &info));
   free(vulkan_regions);
   return hr;
}

/* 图像之间：两端布局都是 GENERAL。 */
HRESULT
d3d12_panvk_cmd_copy_image(struct d3d12_device *dev, void *cmdbuf,
                           void *src_image, void *dst_image,
                           uint32_t region_count,
                           const struct d3d12_draw_image_copy *regions)
{
   VkImageCopy2 *vulkan_regions = NULL;
   VkCopyImageInfo2 info;
   HRESULT hr;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (region_count > 0 && regions != NULL) {
      vulkan_regions =
         d3d12_panvk_draw_image_copy_regions(region_count, regions);
      if (vulkan_regions == NULL) {
         D3D12_LOG_ONCE("out of host memory",
                        "%s: cannot allocate %u copy region(s), return "
                        "E_OUTOFMEMORY (0x8007000e)",
                        __func__, region_count);
         return E_OUTOFMEMORY;
      }
   }

   info = (VkCopyImageInfo2){
      .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2,
      .srcImage = D3D12_PANVK_TO_VK(VkImage, src_image),
      .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .dstImage = D3D12_PANVK_TO_VK(VkImage, dst_image),
      .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .regionCount = region_count,
      .pRegions = vulkan_regions,
   };

   hr = d3d12_panvk_hr(
      panvk_d3d12_internal_cmd_copy_image(dev->logical_device, cmdbuf, &info));
   free(vulkan_regions);
   return hr;
}

/* 解析一项：一个区域，两端布局 GENERAL，方式与转换位挂在 pNext 上。region 为空
 * 时写一行原因并返回 E_INVALIDARG（一次只有一个区域，区域结构在栈上，没有分配）。 */
HRESULT
d3d12_panvk_cmd_resolve_image(struct d3d12_device *dev, void *cmdbuf,
                              void *src_image, void *dst_image,
                              const struct d3d12_draw_image_resolve *region)
{
   VkResolveImageModeInfoKHR mode;
   VkImageResolve2 vk_region;
   VkResolveImageInfo2 info;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (region == NULL) {
      D3D12_LOG_ONCE("null resolve region",
                     "%s: invalid argument: region is NULL, return "
                     "E_INVALIDARG (0x80070057)",
                     __func__);
      return E_INVALIDARG;
   }

   mode = (VkResolveImageModeInfoKHR){
      .sType = VK_STRUCTURE_TYPE_RESOLVE_IMAGE_MODE_INFO_KHR,
      .flags = region->flags,
      .resolveMode = (VkResolveModeFlagBits)region->mode,
      .stencilResolveMode = (VkResolveModeFlagBits)region->stencil_mode,
   };
   vk_region = (VkImageResolve2){
      .sType = VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2,
      .srcSubresource = {.aspectMask = region->src_aspects,
                         .mipLevel = region->src_mip_level,
                         .baseArrayLayer = region->src_base_array_layer,
                         .layerCount = region->src_layer_count},
      .srcOffset = {.x = region->src_offset[0],
                    .y = region->src_offset[1],
                    .z = region->src_offset[2]},
      .dstSubresource = {.aspectMask = region->dst_aspects,
                         .mipLevel = region->dst_mip_level,
                         .baseArrayLayer = region->dst_base_array_layer,
                         .layerCount = region->dst_layer_count},
      .dstOffset = {.x = region->dst_offset[0],
                    .y = region->dst_offset[1],
                    .z = region->dst_offset[2]},
      .extent = {.width = region->extent[0],
                 .height = region->extent[1],
                 .depth = region->extent[2]},
   };
   info = (VkResolveImageInfo2){
      .sType = VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2,
      .pNext = &mode,
      .srcImage = D3D12_PANVK_TO_VK(VkImage, src_image),
      .srcImageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .dstImage = D3D12_PANVK_TO_VK(VkImage, dst_image),
      .dstImageLayout = VK_IMAGE_LAYOUT_GENERAL,
      .regionCount = 1,
      .pRegions = &vk_region,
   };

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_resolve_image(
      dev->logical_device, cmdbuf, &info));
}

/* ---- 输入装配、动态状态与绘制（D12-DRAW-DRAW、D12-DRAW-DYN）---------------- */

/* 顶点与索引缓冲、拓扑、混合系数、模板参考值、深度模板写入与两类绘制不带
 * 要换算的字段（槽位与个数按原样交，缓冲句柄换成 VkBuffer，偏移与大小原样
 * 交），直接转交。
 * 拓扑是前端换好的 Vulkan 枚举原值；索引大小只收两个常量，表外的取值写原因
 * 拒绝（前端按管线状态的索引格式换算，正常路径上到不了这里）。 */

/* 绑顶点缓冲换算句柄用的局部数组的长度：D3D12 的顶点缓冲槽数
 * D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT [SDK: um/d3d12.h]。 */
#define D3D12_PANVK_DRAW_MAX_VERTEX_BUFFERS 32u

HRESULT
d3d12_panvk_cmd_bind_vertex_buffers(struct d3d12_device *dev, void *cmdbuf,
                                    uint32_t first, uint32_t count,
                                    void *const *buffers,
                                    const uint64_t *offsets,
                                    const uint64_t *sizes,
                                    const uint64_t *strides)
{
   VkBuffer vulkan_buffers[D3D12_PANVK_DRAW_MAX_VERTEX_BUFFERS];

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* 前端的句柄数组是 void *，PanVK 收 VkBuffer 数组：32 位目标上前者每项 4
    * 字节、后者每项 8 字节，整块强转会让 PanVK 读到相邻的栈内容，因此逐个换算
    * 到局部数组。个数超过 D3D12 的顶点缓冲槽数时没有可装的位置，写原因拒绝；
    * 设备的绑定上限（不大于这个数）由 PanVK 一侧核对。为空时同样交给 PanVK
    * 一侧写原因。 */
   if (count > D3D12_PANVK_DRAW_MAX_VERTEX_BUFFERS) {
      D3D12_LOG_ONCE("vertex buffer count",
                     "%s: first %u, count %u exceeds the %u D3D12 vertex "
                     "buffer slots, return E_FAIL (0x80004005)",
                     __func__, first, count,
                     (unsigned)D3D12_PANVK_DRAW_MAX_VERTEX_BUFFERS);
      return E_FAIL;
   }
   if (buffers != NULL) {
      for (uint32_t i = 0; i < count; i++)
         vulkan_buffers[i] = D3D12_PANVK_TO_VK(VkBuffer, buffers[i]);
   }

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_bind_vertex_buffers(
      dev->logical_device, cmdbuf, first, count,
      buffers != NULL ? vulkan_buffers : NULL, offsets, sizes, strides));
}

HRESULT
d3d12_panvk_cmd_bind_index_buffer(struct d3d12_device *dev, void *cmdbuf,
                                  void *buffer, uint64_t offset, uint64_t size,
                                  uint32_t index_type)
{
   VkIndexType vulkan_type;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   switch (index_type) {
   case D3D12_DRAW_INDEX_TYPE_UINT16:
      vulkan_type = VK_INDEX_TYPE_UINT16;
      break;
   case D3D12_DRAW_INDEX_TYPE_UINT32:
      vulkan_type = VK_INDEX_TYPE_UINT32;
      break;
   default:
      D3D12_LOG_ONCE("index type",
                     "%s: index type %u is not one of the two D3D12 index "
                     "sizes, return E_FAIL (0x80004005)",
                     __func__, index_type);
      return E_FAIL;
   }

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_bind_index_buffer(
      dev->logical_device, cmdbuf, D3D12_PANVK_TO_VK(VkBuffer, buffer), offset,
      size, vulkan_type));
}

HRESULT
d3d12_panvk_cmd_set_topology(struct d3d12_device *dev, void *cmdbuf,
                             uint32_t topology, bool restart_enable)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_topology(
      dev->logical_device, cmdbuf, (VkPrimitiveTopology)topology,
      restart_enable ? VK_TRUE : VK_FALSE));
}

/* 设补丁控制点数：个数由 PanVK 一侧核对（1 到 maxTessellationPatchSize），经
 * CmdSetPatchControlPointsEXT 落进命令缓冲的动态状态。 */
HRESULT
d3d12_panvk_cmd_set_patch_control_points(struct d3d12_device *dev,
                                         void *cmdbuf, uint32_t count)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_patch_control_points(
      dev->logical_device, cmdbuf, count));
}

/* 视口与裁剪框：逐个换算的数组在堆上分配（个数没有换算处的上限，运行时动态
 * 状态数组的容量由 PanVK 一侧守），分配失败返回 E_OUTOFMEMORY。 */
HRESULT
d3d12_panvk_cmd_set_viewports(struct d3d12_device *dev, void *cmdbuf,
                              uint32_t count,
                              const struct d3d12_draw_viewport *viewports)
{
   VkViewport *vulkan_viewports = NULL;
   HRESULT hr;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (count > 0 && viewports != NULL) {
      vulkan_viewports = malloc(count * sizeof(*vulkan_viewports));
      if (vulkan_viewports == NULL) {
         D3D12_LOG_ONCE("out of host memory",
                        "%s: cannot allocate %u viewport(s), return "
                        "E_OUTOFMEMORY (0x8007000e)",
                        __func__, count);
         return E_OUTOFMEMORY;
      }
      for (uint32_t i = 0; i < count; i++) {
         vulkan_viewports[i] = (VkViewport){
            .x = viewports[i].x,
            .y = viewports[i].y,
            .width = viewports[i].width,
            .height = viewports[i].height,
            .minDepth = viewports[i].min_depth,
            .maxDepth = viewports[i].max_depth,
         };
      }
   }

   hr = d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_viewports(
      dev->logical_device, cmdbuf, count, vulkan_viewports));
   free(vulkan_viewports);
   return hr;
}

HRESULT
d3d12_panvk_cmd_set_scissors(struct d3d12_device *dev, void *cmdbuf,
                             uint32_t count,
                             const struct d3d12_draw_scissor *scissors)
{
   VkRect2D *vulkan_scissors = NULL;
   HRESULT hr;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (count > 0 && scissors != NULL) {
      vulkan_scissors = malloc(count * sizeof(*vulkan_scissors));
      if (vulkan_scissors == NULL) {
         D3D12_LOG_ONCE("out of host memory",
                        "%s: cannot allocate %u scissor(s), return "
                        "E_OUTOFMEMORY (0x8007000e)",
                        __func__, count);
         return E_OUTOFMEMORY;
      }
      for (uint32_t i = 0; i < count; i++) {
         vulkan_scissors[i] = (VkRect2D){
            .offset = {.x = scissors[i].x, .y = scissors[i].y},
            .extent = {.width = scissors[i].width, .height = scissors[i].height},
         };
      }
   }

   hr = d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_scissors(
      dev->logical_device, cmdbuf, count, vulkan_scissors));
   free(vulkan_scissors);
   return hr;
}

HRESULT
d3d12_panvk_cmd_set_blend_constants(struct d3d12_device *dev, void *cmdbuf,
                                    const float blend_constants[4])
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_blend_constants(
      dev->logical_device, cmdbuf, blend_constants));
}

HRESULT
d3d12_panvk_cmd_set_depth_bounds(struct d3d12_device *dev, void *cmdbuf,
                                 float min_depth_bounds,
                                 float max_depth_bounds)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_depth_bounds(
      dev->logical_device, cmdbuf, min_depth_bounds, max_depth_bounds));
}

HRESULT
d3d12_panvk_cmd_set_stencil_reference(struct d3d12_device *dev, void *cmdbuf,
                                      uint32_t front, uint32_t back)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* 正反两面各交各的值：相等时后端录一条 FRONT_AND_BACK（与只有一个参考值时
    * 逐条相同），不等时两面各录一条。D3D12 的 OMSetStencilRef 在前端把同一个
    * 值传给两面。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_stencil_reference(
      dev->logical_device, cmdbuf, front, back));
}

HRESULT
d3d12_panvk_cmd_set_depth_bias(struct d3d12_device *dev, void *cmdbuf,
                               bool depth_bias_enable,
                               float depth_bias_constant,
                               float depth_bias_clamp,
                               float depth_bias_slope)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* 四个值原样交：浮点不钳位（NaN 照交），开关换 VkBool32。钳位未启用时由
    * PanVK 一侧按 0 设并写一行原因。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_depth_bias(
      dev->logical_device, cmdbuf, depth_bias_enable ? VK_TRUE : VK_FALSE,
      depth_bias_constant, depth_bias_clamp, depth_bias_slope));
}

HRESULT
d3d12_panvk_cmd_set_depth_stencil_write(struct d3d12_device *dev, void *cmdbuf,
                                        bool depth_write_enable,
                                        uint32_t stencil_write_mask)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_depth_stencil_write(
      dev->logical_device, cmdbuf, depth_write_enable ? VK_TRUE : VK_FALSE,
      stencil_write_mask));
}

HRESULT
d3d12_panvk_cmd_draw(struct d3d12_device *dev, void *cmdbuf,
                     uint32_t vertex_count, uint32_t instance_count,
                     uint32_t first_vertex, uint32_t first_instance)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_draw(
      dev->logical_device, cmdbuf, vertex_count, instance_count, first_vertex,
      first_instance));
}

HRESULT
d3d12_panvk_cmd_draw_indexed(struct d3d12_device *dev, void *cmdbuf,
                             uint32_t index_count, uint32_t instance_count,
                             uint32_t first_index, int32_t vertex_offset,
                             uint32_t first_instance)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_draw_indexed(
      dev->logical_device, cmdbuf, index_count, instance_count, first_index,
      vertex_offset, first_instance));
}

HRESULT
d3d12_panvk_cmd_draw_mesh(struct d3d12_device *dev, void *cmdbuf,
                          uint32_t group_count_x, uint32_t group_count_y,
                          uint32_t group_count_z)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_draw_mesh(
      dev->logical_device, cmdbuf, group_count_x, group_count_y,
      group_count_z));
}

HRESULT
d3d12_panvk_cmd_draw_mesh_indirect(struct d3d12_device *dev, void *cmdbuf,
                                   void *buffer, uint64_t offset,
                                   uint32_t max_count, uint32_t stride)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_draw_mesh_indirect(
      dev->logical_device, cmdbuf, D3D12_PANVK_TO_VK(VkBuffer, buffer), offset,
      max_count, stride));
}

HRESULT
d3d12_panvk_cmd_draw_mesh_indirect_count(
   struct d3d12_device *dev, void *cmdbuf, void *buffer, uint64_t offset,
   void *count_buffer, uint64_t count_offset, uint32_t max_count,
   uint32_t stride)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_draw_mesh_indirect_count(
      dev->logical_device, cmdbuf, D3D12_PANVK_TO_VK(VkBuffer, buffer), offset,
      D3D12_PANVK_TO_VK(VkBuffer, count_buffer), count_offset, max_count,
      stride));
}

/* ---- 图形管线状态（D12-DRAW-DRAW：管线状态的转接）-------------------------- */

/* 格式拒绝行的原因键：按（附件类别, DXGI 取值）各一个键，不同格式的拒绝
 * 各写第一次，同一格式此后只计数。键写进调用方栈上的缓冲（key 至少
 * D3D12_PANVK_DRAW_FORMAT_KEY_LEN 字节），日志模块登记时复制内容。 */
#define D3D12_PANVK_DRAW_FORMAT_KEY_LEN 40

static const char *
d3d12_panvk_draw_format_key(char key[D3D12_PANVK_DRAW_FORMAT_KEY_LEN],
                            const char *what, uint32_t dxgi_format)
{
   snprintf(key, D3D12_PANVK_DRAW_FORMAT_KEY_LEN, "%s format %u", what,
            dxgi_format);
   return key;
}

/* 深度模板格式换成渲染信息的深度与模板两个附件格式（原型在
 * d3d12_panvk_backend.h，单测同样经那里调用）。
 *
 * 换算与前端建管线状态时核对深度格式（d3d12_pipeline_gfx.c）用同一个函数
 * d3d12_format_dsv：附件的 pipe 格式与这一格式能作的面（深度、模板），再经
 * d3d12_panvk_vk_format 换成 VkFormat。两平面格式的母格式两个字段都填同一个
 * VkFormat；只开深度或只开模板的视图格式与单平面的深度格式只填对应的一面。
 *
 * UNKNOWN 表示没有深度模板附件，两个字段都留 UNDEFINED，返回 S_OK。前端只交
 * UNKNOWN 或能作深度模板目标的格式：其余取值（表外的、不能作深度模板目标的、
 * 换不出 VkFormat 的）写原因、返回 E_INVALIDARG，两个字段都留 UNDEFINED。原因行按
 * 格式取值各写第一次。 */
HRESULT
d3d12_panvk_draw_dsv_formats(uint32_t dxgi_format, VkFormat *depth,
                             VkFormat *stencil)
{
   struct d3d12_format_dsv_info dsv;
   char key[D3D12_PANVK_DRAW_FORMAT_KEY_LEN];
   VkFormat format;

   *depth = VK_FORMAT_UNDEFINED;
   *stencil = VK_FORMAT_UNDEFINED;
   if (dxgi_format == DXGI_FORMAT_UNKNOWN)
      return S_OK;

   d3d12_format_dsv((DXGI_FORMAT)dxgi_format, &dsv);
   format = d3d12_panvk_vk_format(dsv.pipe);
   if (dsv.pipe == PIPE_FORMAT_NONE || format == VK_FORMAT_UNDEFINED ||
       (vk_format_aspects(format) & VK_IMAGE_ASPECT_DEPTH_BIT) == 0) {
      D3D12_LOG_ONCE(d3d12_panvk_draw_format_key(key, "depth stencil",
                                                 dxgi_format),
                     "%s: DSV format %u has no Vulkan counterpart (depth "
                     "stencil pipe format %u, VkFormat %d, a depth stencil "
                     "attachment needs a VkFormat with a depth aspect), "
                     "return E_INVALIDARG (0x80070057)",
                     __func__, dxgi_format, (unsigned)dsv.pipe, (int)format);
      return E_INVALIDARG;
   }

   if (dsv.depth)
      *depth = format;
   if (dsv.stencil)
      *stencil = format;
   return S_OK;
}

/* 基础十二项动态状态在 panvk_d3d12.h 的 PANVK_D3D12_GFX_DYNAMIC_STATES。
 * D3D12 PSO 打开深度范围时再列第十三项；Vulkan 固定功能测试本身仍保持关闭。 */
static const VkDynamicState d3d12_panvk_draw_dynamic_states[] = {
   PANVK_D3D12_GFX_DYNAMIC_STATES,
   VK_DYNAMIC_STATE_DEPTH_BOUNDS
};

/* 绑图形各段：着色器对象按不透明指针原样转交，外壳、域、几何与片元段可为空
 * （没有该阶段的图形管线状态，外壳与域成对）；网格管线的顶点、外壳、域与几何
 * 段为空、网格段非空、放大段与片元段可为空。段的组合由 PanVK 一侧写原因拒绝。 */
HRESULT
d3d12_panvk_cmd_bind_gfx_shaders(struct d3d12_device *dev, void *cmdbuf,
                                 void *vertex_shader, void *task_shader,
                                 void *mesh_shader, void *hull_shader,
                                 void *domain_shader, void *geometry_shader,
                                 void *fragment_shader)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_bind_gfx_shaders(
      dev->logical_device, cmdbuf, (struct panvk_shader *)vertex_shader,
      (struct panvk_shader *)task_shader, (struct panvk_shader *)mesh_shader,
      (struct panvk_shader *)hull_shader, (struct panvk_shader *)domain_shader,
      (struct panvk_shader *)geometry_shader,
      (struct panvk_shader *)fragment_shader));
}

/* 设图形状态：图形管线状态摘要拼成 VkGraphicsPipelineCreateInfo 后转交。全部
 * 换算件放栈上（约 1.6 KB：八个混合附件、三十二个绑定描述、八个格式、四个
 * 阶段描述与二十个 CreateInfo；PanVK 一侧只在本次调用内读它们）。绑定步长写 0
 * （顶点步长是动态状态），输入装配的拓扑写三角形列表占位（真拓扑是动态状态）。
 * 视图实例化的层掩码进 VkPipelineRenderingCreateInfo.viewMask：编译、通道与图形
 * 状态三处的掩码必须相同（PanVK 按它降低多视图）。DXGI 格式换不出 Vulkan
 * 格式时写原因、返回 E_INVALIDARG；渲染目标个数超过槽位数的摘要是前端不会交下
 * 的描述，照开通道一项的写法返回 E_FAIL。 */
HRESULT
d3d12_panvk_cmd_set_gfx_state(struct d3d12_device *dev, void *cmdbuf,
                              const struct d3d12_pipeline_gfx_info *info,
                              uint32_t view_mask)
{
   /* pNext 的挂法：管线的 pNext 挂渲染信息；光栅化的 pNext 总是挂深度裁剪结构，
    * 按需要再挂线光栅化结构与流输出的光栅化流号结构；顶点输入的 pNext 按需要挂
    * 步进率结构。为空一段时不占链。 */
   VkPipelineRenderingCreateInfo rendering;
   VkPipelineRasterizationDepthClipStateCreateInfoEXT depth_clip;
   VkPipelineRasterizationLineStateCreateInfoEXT line_state;
   VkPipelineRasterizationStateStreamCreateInfoEXT stream_state;
   VkPipelineVertexInputDivisorStateCreateInfoEXT divisors;
   VkPipelineTessellationStateCreateInfo tessellation;
   VkPipelineShaderStageCreateInfo stages[4];
   VkVertexInputBindingDescription bindings[D3D12_VERTEX_INPUT_MAX_SLOTS];
   VkPipelineColorBlendAttachmentState attachments[D3D12_BLEND_VK_ATTACHMENT_COUNT];
   VkFormat color_formats[D3D12_PIPELINE_GFX_RENDER_TARGETS];
   uint32_t sample_mask;
   VkPipelineVertexInputStateCreateInfo vertex_input;
   VkPipelineInputAssemblyStateCreateInfo input_assembly;
   VkPipelineViewportStateCreateInfo viewport;
   VkPipelineRasterizationStateCreateInfo raster;
   VkPipelineMultisampleStateCreateInfo multisample;
   VkPipelineDepthStencilStateCreateInfo depth_stencil;
   VkPipelineColorBlendStateCreateInfo color_blend;
   VkPipelineDynamicStateCreateInfo dynamic;
   VkGraphicsPipelineCreateInfo create_info;
   uint32_t i;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (info == NULL) {
      D3D12_LOG_ONCE("null params",
                     "%s: pipeline state info is NULL, return E_FAIL "
                     "(0x80004005)",
                     __func__);
      return E_FAIL;
   }
   if (info->render_target_count > ARRAY_SIZE(color_formats)) {
      D3D12_LOG_ONCE("graphics render targets",
                     "%s: render target count %u exceeds the %u render target "
                     "slots, return E_FAIL (0x80004005)",
                     __func__, info->render_target_count,
                     (unsigned)ARRAY_SIZE(color_formats));
      return E_FAIL;
   }

   /* 渲染信息：渲染目标格式经图形着色器编译入口的同一个函数换算。UNKNOWN 是
    * 前端定下的空附件，交 VK_FORMAT_UNDEFINED（Vulkan 允许，该附件不写）。其余
    * 换不出 Vulkan 格式的取值说明不了渲染通道里是什么，写原因拒绝：前端把这类
    * 格式记成空附件，走到这里是摘要被改坏或不在本表中的新取值。原因行按格式
    * 取值各写第一次。 */
   for (i = 0; i < info->render_target_count; i++) {
      color_formats[i] = d3d12_panvk_rtv_vk_format(info->render_target_formats[i]);
      if (color_formats[i] == VK_FORMAT_UNDEFINED &&
          info->render_target_formats[i] != DXGI_FORMAT_UNKNOWN) {
         char key[D3D12_PANVK_DRAW_FORMAT_KEY_LEN];

         D3D12_LOG_ONCE(d3d12_panvk_draw_format_key(
                           key, "render target",
                           info->render_target_formats[i]),
                        "%s: render target %u: DXGI format %u has no Vulkan "
                        "counterpart, return E_INVALIDARG (0x80070057)",
                        __func__, i, info->render_target_formats[i]);
         return E_INVALIDARG;
      }
   }

   rendering = (VkPipelineRenderingCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
      .viewMask = view_mask,
      .colorAttachmentCount = info->render_target_count,
      .pColorAttachmentFormats = color_formats,
   };

   /* 深度模板格式的换算与按平面拆见 d3d12_panvk_draw_dsv_formats。没有深度
    * 附件（UNKNOWN）的管线两个字段都留空——运行时对没有深度附件格式的管线
    * 把静态深度测试按关处理，这是它的语义，不是这里的核对。 */
   {
      HRESULT hr = d3d12_panvk_draw_dsv_formats(
         (uint32_t)info->dsv_format, &rendering.depthAttachmentFormat,
         &rendering.stencilAttachmentFormat);

      if (FAILED(hr))
         return hr;
   }

   /* 各段着色器的阶段描述：模块为空（填状态只读 stage 一位），入口名照编译
    * 入口统一写 main。带外壳与域两段的细分管线按顶点、外壳、域、片元的次序交
    * （pTessellationState 随两段一起交，patchControlPoints 在补丁控制点数是
    * 动态状态时不被读取，取摘要里外壳段的输入控制点数补齐必填字段）。没有
    * 像素着色器的管线不交片元段。 */
   stages[0] = (VkPipelineShaderStageCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
      .stage = VK_SHADER_STAGE_VERTEX_BIT,
      .pName = "main",
   };
   uint32_t stage_count = 1u;
   if (info->has_tessellation) {
      tessellation = (VkPipelineTessellationStateCreateInfo){
         .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO,
         .patchControlPoints = info->hull_input_control_points,
      };
      stages[stage_count++] =
         (VkPipelineShaderStageCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
            .pName = "main",
         };
      stages[stage_count++] =
         (VkPipelineShaderStageCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
            .pName = "main",
         };
   }
   if (info->has_pixel) {
      stages[stage_count++] =
         (VkPipelineShaderStageCreateInfo){
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .pName = "main",
         };
   }

   /* 顶点输入取镜像：绑定描述的步长写 0（顶点步长是十项动态状态之一，绘制
    * 路径每次按视图另设），属性与步进率照原值交。 */
   for (i = 0; i < info->vertex_input.binding_count; i++) {
      bindings[i] = info->vertex_input.bindings[i];
      bindings[i].stride = 0;
   }

   vertex_input = (VkPipelineVertexInputStateCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
      .vertexBindingDescriptionCount = info->vertex_input.binding_count,
      .pVertexBindingDescriptions = bindings,
      .vertexAttributeDescriptionCount = info->vertex_input.attribute_count,
      .pVertexAttributeDescriptions = info->vertex_input.attributes,
   };

   if (info->vertex_input.divisor_count > 0) {
      divisors = (VkPipelineVertexInputDivisorStateCreateInfoEXT){
         .sType =
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO,
         .vertexBindingDivisorCount = info->vertex_input.divisor_count,
         .pVertexBindingDivisors = info->vertex_input.divisors,
      };
      vertex_input.pNext = &divisors;
   }

   /* 输入装配的拓扑写三角形列表占位：真拓扑与图元重启都是动态状态，绘制
    * 路径在绘制前另设；这里只补齐结构的必填字段。 */
   input_assembly = (VkPipelineInputAssemblyStateCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
   };

   /* 视口与裁剪框都是动态状态（按个数），静态个数写 0。 */
   viewport = (VkPipelineViewportStateCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
   };

   /* 光栅化取镜像。深度钳制按镜像（内部设备启用 depthClamp 时恒开），深度裁剪
    * 结构在镜像的 depth_clip_state 为真时挂上（启用了 VK_EXT_depth_clip_enable）：
    * 只开钳制而不挂它时 Vulkan 把裁剪关掉
    * [参考: ext-src/vulkan-docs/chapters/vertexpostproc.adoc:950-958]。线光栅化
    * 结构在镜像的 line_rasterization_state 为真时挂（前端按拓扑与填充模式定），
    * 线宽随镜像。深度偏移的取值原样交，表示用 Vulkan 的缺省。
    * rasterizerDiscardEnable 由前端按流输出的 RasterizedStream 置位（那一刻管线
    * 不带片元段），送光栅化的流号不为 0 时挂流号结构。 */
   raster = (VkPipelineRasterizationStateCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .depthClampEnable = info->raster.depth_clamp_enable ? VK_TRUE : VK_FALSE,
      .rasterizerDiscardEnable =
         info->raster.rasterizer_discard_enable ? VK_TRUE : VK_FALSE,
      .polygonMode = (VkPolygonMode)info->raster.polygon_mode,
      .cullMode = (VkCullModeFlags)info->raster.cull_mode,
      .frontFace = (VkFrontFace)info->raster.front_face,
      .depthBiasEnable = info->raster.depth_bias_enable ? VK_TRUE : VK_FALSE,
      .depthBiasConstantFactor = info->raster.depth_bias_constant_factor,
      .depthBiasClamp = info->raster.depth_bias_clamp,
      .depthBiasSlopeFactor = info->raster.depth_bias_slope_factor,
      .lineWidth = info->raster.line_width,
   };

   if (info->raster.depth_clip_state) {
      depth_clip = (VkPipelineRasterizationDepthClipStateCreateInfoEXT){
         .sType =
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT,
         .depthClipEnable = info->raster.depth_clip_enable ? VK_TRUE : VK_FALSE,
      };
      raster.pNext = &depth_clip;
   }

   if (info->raster.line_rasterization_state) {
      line_state = (VkPipelineRasterizationLineStateCreateInfoEXT){
         .sType =
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_LINE_STATE_CREATE_INFO,
         .pNext = raster.pNext,
         .lineRasterizationMode =
            (VkLineRasterizationMode)info->raster.line_rasterization_mode,
      };
      raster.pNext = &line_state;
   }

   /* 送光栅化的流号：0 表示流 0 或不带流输出，两种都不挂这个结构。 */
   if (info->raster.rasterization_stream != 0) {
      stream_state = (VkPipelineRasterizationStateStreamCreateInfoEXT){
         .sType =
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_STREAM_CREATE_INFO_EXT,
         .pNext = raster.pNext,
         .rasterizationStream = info->raster.rasterization_stream,
      };
      raster.pNext = &stream_state;
   }

   /* 多重采样：采样数、掩码与 alpha 转覆盖（在混合镜像里）。采样数取管线的光栅化
    * 采样数（建立入口交给编译的同一个取值）：没有附件的管线按 ForcedSampleCount
    * 光栅化，不取 SampleDesc.Count。 */
   sample_mask = info->sample_mask;
   multisample = (VkPipelineMultisampleStateCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples =
         d3d12_panvk_sample_count(info->rasterization_samples),
      .pSampleMask = &sample_mask,
      .alphaToCoverageEnable =
         info->blend.alpha_to_coverage_enable ? VK_TRUE : VK_FALSE,
   };

   /* 深度模板取镜像：逐字段复制（镜像枚举相等由上面的编译期断言核对）。
    * D3D12 的深度范围开关只决定动态列表是否含 DEPTH_BOUNDS；Vulkan 固定功能
    * 测试保持关闭，静态界限按镜像的 0 与 1 交。 */
   depth_stencil = (VkPipelineDepthStencilStateCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
      .depthTestEnable = info->depth_stencil.depth_test_enable,
      .depthWriteEnable = info->depth_stencil.depth_write_enable,
      .depthCompareOp = (VkCompareOp)info->depth_stencil.depth_compare_op,
      .depthBoundsTestEnable = VK_FALSE,
      .minDepthBounds = info->depth_stencil.min_depth_bounds,
      .maxDepthBounds = info->depth_stencil.max_depth_bounds,
      .stencilTestEnable = info->depth_stencil.stencil_test_enable,
      .front = {.failOp = (VkStencilOp)info->depth_stencil.front.fail_op,
                .passOp = (VkStencilOp)info->depth_stencil.front.pass_op,
                .depthFailOp =
                   (VkStencilOp)info->depth_stencil.front.depth_fail_op,
                .compareOp = (VkCompareOp)info->depth_stencil.front.compare_op,
                .compareMask = info->depth_stencil.front.compare_mask,
                .writeMask = info->depth_stencil.front.write_mask,
                .reference = info->depth_stencil.front.reference},
      .back = {.failOp = (VkStencilOp)info->depth_stencil.back.fail_op,
               .passOp = (VkStencilOp)info->depth_stencil.back.pass_op,
               .depthFailOp =
                  (VkStencilOp)info->depth_stencil.back.depth_fail_op,
               .compareOp = (VkCompareOp)info->depth_stencil.back.compare_op,
               .compareMask = info->depth_stencil.back.compare_mask,
               .writeMask = info->depth_stencil.back.write_mask,
               .reference = info->depth_stencil.back.reference},
   };

   /* 颜色混合取镜像：逻辑运算与附件数（取渲染目标个数，D3D12 每个附件的
    * 混合描述镜像了八个槽，这里只交渲染目标个数个）。混合系数是动态状态，
    * 静态取值不被读，写 0。 */
   for (i = 0; i < info->render_target_count; i++) {
      attachments[i] = (VkPipelineColorBlendAttachmentState){
         .blendEnable = info->blend.attachments[i].blend_enable,
         .srcColorBlendFactor =
            (VkBlendFactor)info->blend.attachments[i].src_color_blend_factor,
         .dstColorBlendFactor =
            (VkBlendFactor)info->blend.attachments[i].dst_color_blend_factor,
         .colorBlendOp = (VkBlendOp)info->blend.attachments[i].color_blend_op,
         .srcAlphaBlendFactor =
            (VkBlendFactor)info->blend.attachments[i].src_alpha_blend_factor,
         .dstAlphaBlendFactor =
            (VkBlendFactor)info->blend.attachments[i].dst_alpha_blend_factor,
         .alphaBlendOp = (VkBlendOp)info->blend.attachments[i].alpha_blend_op,
         .colorWriteMask = (VkColorComponentFlags)
            info->blend.attachments[i].color_write_mask,
      };
   }

   color_blend = (VkPipelineColorBlendStateCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .logicOpEnable = info->blend.logic_op_enable,
      .logicOp = (VkLogicOp)info->blend.logic_op,
      .attachmentCount = info->render_target_count,
      .pAttachments = attachments,
      .blendConstants = {0.0f, 0.0f, 0.0f, 0.0f},
   };

   dynamic = (VkPipelineDynamicStateCreateInfo){
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount =
         info->depth_stencil.depth_bounds_test_enable
            ? ARRAY_SIZE(d3d12_panvk_draw_dynamic_states)
            : ARRAY_SIZE(d3d12_panvk_draw_dynamic_states) - 1,
      .pDynamicStates = d3d12_panvk_draw_dynamic_states,
   };

   create_info = (VkGraphicsPipelineCreateInfo){
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .pNext = &rendering,
      .stageCount = stage_count,
      .pStages = stages,
      .pTessellationState = info->has_tessellation ? &tessellation : NULL,
      .pVertexInputState = &vertex_input,
      .pInputAssemblyState = &input_assembly,
      .pViewportState = &viewport,
      .pRasterizationState = &raster,
      .pMultisampleState = &multisample,
      .pDepthStencilState = &depth_stencil,
      .pColorBlendState = &color_blend,
      .pDynamicState = &dynamic,
      .layout = VK_NULL_HANDLE,
      .renderPass = VK_NULL_HANDLE,
   };

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_gfx_state(
      dev->logical_device, cmdbuf, &create_info));
}

HRESULT
d3d12_panvk_cmd_draw_indirect(struct d3d12_device *dev, void *cmdbuf,
                              bool indexed, void *buffer, uint64_t offset,
                              void *count_buffer, uint64_t count_offset,
                              uint32_t max_count, uint32_t stride)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   /* 参数缓冲、计数缓冲与四个取值原样交：对齐、步长与条数的核对、以及在 GPU 上
    * 循环条数，都在 PanVK 一侧（它按 Vulkan 的合法使用判定并写原因）。 */
   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_draw_indirect(
      dev->logical_device, cmdbuf, indexed, D3D12_PANVK_TO_VK(VkBuffer, buffer),
      offset, D3D12_PANVK_TO_VK(VkBuffer, count_buffer), count_offset,
      max_count, stride));
}

/* 间接执行改状态的绘制：补丁描述经 d3d12_panvk_istat_desc 换成 PanVK 一侧的一份，
 * 与 d3d12_cmd_panvk.c 的派发一项同一个函数（两份描述不要求布局相同；其中的补丁项
 * 数组两边同布局，由编译期断言核对）。desc 与它指向的表只在本次调用期间读取。desc
 * 为空时按空指针交下去，由 PanVK 一侧写原因拒绝（那里核对 desc 是否为空）。 */
HRESULT
d3d12_panvk_cmd_draw_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, bool indexed, void *buffer,
   uint64_t offset, uint32_t stride, uint32_t action_offset, uint32_t max_count,
   void *count_buffer, uint64_t count_offset,
   const struct d3d12_istat_desc *desc)
{
   struct panvk_d3d12_istat_desc vk_desc;
   const struct panvk_d3d12_istat_desc *vk_desc_ptr = NULL;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (desc != NULL) {
      vk_desc = d3d12_panvk_istat_desc(desc);
      vk_desc_ptr = &vk_desc;
   }

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_draw_indirect_state(
      dev->logical_device, cmdbuf, indexed, D3D12_PANVK_TO_VK(VkBuffer, buffer),
      offset, stride, action_offset, max_count,
      D3D12_PANVK_TO_VK(VkBuffer, count_buffer), count_offset, vk_desc_ptr));
}

/* 间接执行改状态的网格派发：与上一项同一份补丁描述换算，动作参数换成网格的三个
 * 组数（12 字节），PanVK 一侧按条录 vkCmdDrawMeshTasksIndirectEXT。desc 与它指向的
 * 表只在本次调用期间读取；desc 为空时按空指针交下去，由 PanVK 一侧写原因拒绝。 */
HRESULT
d3d12_panvk_cmd_draw_mesh_indirect_state(
   struct d3d12_device *dev, void *cmdbuf, void *buffer, uint64_t offset,
   uint32_t stride, uint32_t action_offset, uint32_t max_count,
   void *count_buffer, uint64_t count_offset,
   const struct d3d12_istat_desc *desc)
{
   struct panvk_d3d12_istat_desc vk_desc;
   const struct panvk_d3d12_istat_desc *vk_desc_ptr = NULL;

   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   if (desc != NULL) {
      vk_desc = d3d12_panvk_istat_desc(desc);
      vk_desc_ptr = &vk_desc;
   }

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_draw_mesh_indirect_state(
      dev->logical_device, cmdbuf, D3D12_PANVK_TO_VK(VkBuffer, buffer), offset,
      stride, action_offset, max_count,
      D3D12_PANVK_TO_VK(VkBuffer, count_buffer), count_offset, vk_desc_ptr));
}

/* 改写顶点属性的格式与字节偏移：formats 与 offsets 是按位置号下标的 32 项数组，
 * 其中 formats 由后端表按与 VkFormat 同宽的 32 位无符号整数交下来（本头不引
 * Vulkan 头），换回 VkFormat 后与 offsets 一并原样转交；数组为空与掩码为 0 由
 * PanVK 一侧写原因拒绝。 */
static_assert(sizeof(VkFormat) == sizeof(uint32_t),
              "VkFormat differs in width from the backend table's uint32_t");

HRESULT
d3d12_panvk_cmd_set_vertex_attribute_formats(struct d3d12_device *dev,
                                             void *cmdbuf,
                                             uint32_t location_mask,
                                             const uint32_t *formats,
                                             const uint32_t *offsets)
{
   if (!D3D12_PANVK_HAS_DEVICE(dev))
      return E_FAIL;

   return d3d12_panvk_hr(panvk_d3d12_internal_cmd_set_vertex_attribute_formats(
      dev->logical_device, cmdbuf, location_mask, (const VkFormat *)formats,
      offsets));
}
