/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 内部设备的图形能力（模块文档 rk3588gpu-win/docs/d3d12/backend/device-mode/ 与
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/）：图形管线状态的翻译据此判哪些写法在内部逻辑设备上
 * 可用；纹理拷贝（rk3588gpu-win/docs/d3d12/draw/texture-copy/）读其中的 maintenance8 一项。
 *
 * 取值由后端表的 gfx_caps 一项交出（d3d12_device.h）：PanVK 一侧读内部逻辑设备的
 * 启用特性表与物理设备的属性（panvk_d3d12.h 的 panvk_d3d12_internal_gfx_caps），
 * 启用的名单只写在 src/panfrost/vulkan/panvk_d3d12_device.c 一处。单测的假后端
 * 给出缺省值（tests/d3d12_fake_backend.c）。
 *
 * 本头不引 Vulkan 头，也不引设备头：混合、光栅化与顶点输入三个翻译模块是纯函数，
 * 只收这份结构。
 *
 * 文档：D12-PVK-DEV
 */

#ifndef D3D12_GFX_CAPS_H
#define D3D12_GFX_CAPS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 实现报出的顶点输入能力。max_bindings、max_attributes、max_binding_stride 取物理
 * 设备的 maxVertexInputBindings、maxVertexInputAttributes、
 * maxVertexInputBindingStride；max_divisor 取 maxVertexAttribDivisor，启用特性里
 * 没有 vertexAttributeInstanceRateDivisor 时为 0，表示按实例的步进率只能是 1；
 * zero_divisor 表示 divisor 0 可用（vertexAttributeInstanceRateZeroDivisor）。 */
struct d3d12_vertex_input_caps {
   uint32_t max_bindings;
   uint32_t max_attributes;
   uint32_t max_binding_stride;
   uint32_t max_divisor;
   bool zero_divisor;
};

/* 内部逻辑设备启用的、图形管线状态翻译用到的特性，名字同 Vulkan 的特性：
 *   - fill_mode_non_solid：fillModeNonSolid（线框填充）；
 *   - depth_clamp：depthClamp（D3D 的深度总是钳制）；
 *   - depth_clip_enable：VK_EXT_depth_clip_enable 的 depthClipEnable；
 *   - logic_op、independent_blend、dual_src_blend：同名特性；
 *   - rectangular_lines、bresenham_lines、smooth_lines：VK_KHR_line_rasterization
 *     的三项，前两项任一为真表示这一扩展已启用；
 *   - wide_lines：wideLines（四边形宽线取 1.4 像素）；
 *   - maintenance8：VK_KHR_maintenance8 的 maintenance8（深度或模板平面与单分量
 *     颜色格式之间的图像拷贝，纹理拷贝用）；
 *   - fragment_shader_barycentric：VK_KHR_fragment_shader_barycentric 的
 *     fragmentShaderBarycentric（重心坐标与按顶点取属性）。图形着色器声明
 *     SV_Barycentrics 时按它判：为假时前端拒绝，为真时翻译库发 BaryCoordKHR 等
 *     三个内建（不按这一项时翻译库改发 AMD 的显式顶点参数扩展）；
 *   - geometry_shader、multi_viewport、max_viewports：启用特性里 geometryShader 与
 *     multiViewport 的取值，max_viewports 是视口个数上限（multiViewport 未启用时
 *     为 1，即 Vulkan 的规范下限）；
 *   - shader_output_viewport_index、shader_output_layer：VkPhysicalDeviceVulkan12Features
 *     的同名两项，几何段写 SV_ViewportArrayIndex 与 SV_RenderTargetArrayIndex 时
 *     要求；
 *   - 多视图四项：multiview 是内部逻辑设备启用的 multiview（视图实例化的多视图
 *     通道与按视图的编译要求）；max_multiview_view_count 在它启用时取物理设备的
 *     maxMultiviewViewCount、否则为 0（0 表示多视图不可用）；multiview_geometry_shader
 *     与 multiview_tessellation_shader 是物理设备的报告值（只读，不启用），建带
 *     视图实例化的几何段或外壳与域段时按它们判能不能编；
 *   - tessellation_shader：tessellationShader（外壳与域两段的编译与细分管线状态
 *     要求）；max_tess_patch_size、max_tess_generation_level：细分启用时取物理
 *     设备的 maxTessellationPatchSize 与 maxTessellationGenerationLevel，未启用
 *     时为 0；
 *   - 变换反馈十一项：transform_feedback 与 geometry_streams 取启用表的同名项
 *     （VK_EXT_transform_feedback 的两项），其余九项取
 *     VkPhysicalDeviceTransformFeedbackPropertiesEXT 的属性：xfb_queries 是
 *     transformFeedbackQueries、xfb_rasterization_stream_select 是
 *     transformFeedbackRasterizationStreamSelect（RasterizedStream 可以为 1～3）、
 *     xfb_streams_lines_triangles 是 transformFeedbackStreamsLinesTriangles，后面
 *     六项是流数、缓冲数、缓冲大小与三项数据大小上限。transform_feedback 没有启用
 *     时这十一项全为 0，建管线状态据此判流输出不可用；
 *   - vertex_input：顶点输入能力。 */
struct d3d12_gfx_caps {
   bool fill_mode_non_solid;
   bool depth_clamp;
   bool depth_clip_enable;
   bool logic_op;
   bool independent_blend;
   bool dual_src_blend;
   bool rectangular_lines;
   bool bresenham_lines;
   bool smooth_lines;
   bool wide_lines;
   bool maintenance8;
   bool fragment_shader_barycentric;
   bool geometry_shader;
   bool multi_viewport;
   uint32_t max_viewports;
   bool shader_output_viewport_index;
   bool shader_output_layer;
   bool multiview;
   uint32_t max_multiview_view_count;
   bool multiview_geometry_shader;
   bool multiview_tessellation_shader;
   bool tessellation_shader;
   uint32_t max_tess_patch_size;
   uint32_t max_tess_generation_level;
   bool transform_feedback;
   bool geometry_streams;
   bool xfb_queries;
   bool xfb_rasterization_stream_select;
   bool xfb_streams_lines_triangles;
   uint32_t max_xfb_streams;
   uint32_t max_xfb_buffers;
   uint64_t max_xfb_buffer_size;
   uint32_t max_xfb_stream_data_size;
   uint32_t max_xfb_buffer_data_size;
   uint32_t max_xfb_buffer_data_stride;
   struct d3d12_vertex_input_caps vertex_input;
};

#ifdef __cplusplus
}
#endif

#endif /* D3D12_GFX_CAPS_H */
