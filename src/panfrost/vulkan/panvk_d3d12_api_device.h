/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * panvk_d3d12.h 的"设备"与"着色器能力"两节，原样搬出、次序不变，只经伞头包含：
 * 本头不含任何头，用到的类型、宏与前面各节的声明都由伞头在包含本头之前给出。
 * 这几节的调用规则、只读约定与所有权写在下面各节的开头；全局规则与分节总表在
 * panvk_d3d12.h。
 *
 * 文档：D12-PVK-API、D12-PVK-DEV、D12-SM6
 */

#ifndef PANVK_D3D12_H
#error "include panvk_d3d12.h instead of panvk_d3d12_api_device.h"
#endif

#ifndef PANVK_D3D12_API_DEVICE_H
#define PANVK_D3D12_API_DEVICE_H

/* ==========================================================================
 * 设备（D12-PVK-DEV，文档 rk3588gpu-win/docs/d3d12/backend/device-mode/）
 *
 * 调用规则：
 *
 * - 建的对象都不经 Vulkan 加载器，也不经适配器枚举：内部实例直接调 ICD 入口
 *   panvk_CreateInstance，内部物理设备与内部逻辑设备同理。适配器枚举钩子在实例上
 *   仅挂着，这一节的调用方从不调它，也不要把内部的物理设备登记进实例的物理设备
 *   链表。
 * - 建拆按固定次序：实例、物理设备、逻辑设备；拆除按相反次序。物理设备不登记进
 *   实例，实例的销毁不会一并销毁它，因此次序错了会留下对象。设备模块按这个次序调用，
 *   见文档 rk3588gpu-win/docs/d3d12/loading/device/。
 * - 只读：调用方不改实例、物理设备与逻辑设备的字段。本头仅把这些结构按标记前置声明，
 *   前端又按约定不引 PanVK 的内部头，因此无法读取这些字段。需要取值时经本节提供的入口
 *   取，例如写日志与选表用的 GPU 号取自 panvk_d3d12_internal_gpu_info 的 gpu_id。
 * - 物理设备报告的扩展、特性与能力由 PanVK 自己的按架构文件回答，这一节不提供改动
 *   它们的手段。
 * ========================================================================== */

/* 建内部实例。
 *
 * 用途：为内部物理设备提供一个实例，不经 Vulkan 加载器。
 * 调用条件：任何线程；同一次建设备仅调一次。
 * 返回：成功时 VK_SUCCESS 并经 out_instance 交出实例；out_instance 为空时
 *       VK_ERROR_INITIALIZATION_FAILED，PanVK 一侧建失败时返回它的 VkResult。
 * 所有权：成功之后实例归调用方，用 panvk_d3d12_internal_instance_destroy 销毁。 */
VkResult
panvk_d3d12_internal_instance_create(struct panvk_instance **out_instance);

/* 销毁内部实例。
 *
 * 用途：拆掉内部实例。
 * 调用条件：实例上的物理设备与逻辑设备都已经先拆掉；instance 可以为 NULL，此时
 *       什么也不做。 */
void
panvk_d3d12_internal_instance_destroy(struct panvk_instance *instance);

/* 建内部物理设备，kmod 设备的所有权不问。
 *
 * 用途：由调用方已经建好的 kmod 设备建物理设备（D3D12 前端经运行时回调建的那一个）。
 * 调用条件：实例已建好。preset_kmod_dev 可以为 NULL，此时按适配器 LUID 自建一个，
 *       与 Vulkan 驱动那一档相同；D3D12 前端不经过这条路径：它的每一次内核调用都
 *       经运行时的回调。
 * 返回：成功时 VK_SUCCESS 并经 out_device 交出物理设备；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED；PanVK 一侧建失败时返回它的 VkResult。
 * 所有权：成功之后物理设备归调用方，用
 *       panvk_d3d12_internal_physical_device_destroy 销毁。预设的 kmod 设备一旦交进
 *       物理设备就归物理设备，由那条销毁路径删除；本入口不回答这件事，需要知道的
 *       调用方用下面带 out_adopted 的入口。 */
VkResult
panvk_d3d12_internal_physical_device_create(
   struct panvk_instance *instance, struct pan_kmod_dev *preset_kmod_dev,
   struct panvk_physical_device **out_device);

/* 建内部物理设备，另回答预设的 kmod 设备是否已经交出去。
 *
 * 用途：同上面一个入口，另回答预设的 kmod 设备是否已经交出去，供调用方决定
 *       销毁次序时判断删不删它。
 * 调用条件：同上面一个入口。
 * 返回：同上面一个入口。
 * 所有权：*out_adopted 为真时，预设的 kmod 设备已经交进物理设备，此后由物理设备的
 *       销毁路径删除，与物理设备建没建成无关；为假时它没有交进去，管理权仍在调用方。
 *       结构分配失败（内存不足）时它为假：那时物理设备还没有建出来。 */
VkResult
panvk_d3d12_internal_physical_device_create_owned(
   struct panvk_instance *instance, struct pan_kmod_dev *preset_kmod_dev,
   struct panvk_physical_device **out_device, bool *out_adopted);

/* 销毁内部物理设备。
 *
 * 用途：拆掉物理设备，连同它持有的 kmod 设备。
 * 调用条件：它上面的逻辑设备已经先拆掉；device 可以为 NULL，此时什么也不做。 */
void
panvk_d3d12_internal_physical_device_destroy(
   struct panvk_physical_device *device);

/* 内部逻辑设备的启用特性表：建设备时经特性链启用的那一份，编译与绘制读
 * device->vk.enabled_features 里的同一份取值。
 *
 * core 是 Vulkan 基本特性（VkPhysicalDeviceFeatures）里启用的项；其余是扩展特性：
 * null_descriptor 是 VK_KHR_robustness2 的 nullDescriptor，depth_clip_enable 是
 * VK_EXT_depth_clip_enable 的 depthClipEnable，rectangular_lines 与
 * bresenham_lines 是 VK_KHR_line_rasterization 的两项，两个 divisor 是
 * VK_KHR_vertex_attribute_divisor 的两项，maintenance8 是 VK_KHR_maintenance8 的
 * 同名项，host_query_reset 是 VkPhysicalDeviceVulkan12Features 的 hostQueryReset。
 * 建设备时各走各的特性结构，因此分开交。
 *
 * 第 21～38 项是着色器特性的那一组（次序固定）：shader_int64 与 shader_int16 在
 * VkPhysicalDeviceFeatures 里，storage_buffer_16bit_access 与
 * uniform_and_storage_buffer_16bit_access 随 VkPhysicalDeviceVulkan11Features，
 * shader_float16、shader_int8、两项 8 位存储、缓冲与共享的两项 64 位原子、
 * scalar_block_layout、uniform_buffer_standard_layout 与
 * shader_subgroup_extended_types 随 VkPhysicalDeviceVulkan12Features，
 * shader_image_int64_atomics 随 VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT
 * （扩展 VK_EXT_shader_image_atomic_int64），
 * subgroup_size_control、compute_full_subgroups、shader_integer_dot_product 与
 * shader_demote_to_helper_invocation 随 VkPhysicalDeviceVulkan13Features。
 *
 * 名单第 42～46 项是几何与多视口的那一组：geometryShader、
 * shaderTessellationAndGeometryPointSize 与 multiViewport 在
 * VkPhysicalDeviceFeatures 里（core），shader_output_viewport_index 与
 * shader_output_layer 随 VkPhysicalDeviceVulkan12Features（特性链里已有的那个
 * 结构，不再挂 VK_EXT_shader_viewport_index_layer 的扩展结构）。
 *
 * 第 47～65 项是描述符、地址与内存模型特性。shaderImageGatherExtended、
 * imageCubeArray 与四项数组动态索引在 VkPhysicalDeviceFeatures 里；
 * shaderDrawParameters 随 VkPhysicalDeviceVulkan11Features；
 * runtimeDescriptorArray、两项 texel 缓冲数组动态索引、六项数组非一致索引、
 * bufferDeviceAddress、vulkanMemoryModel 与 vulkanMemoryModelDeviceScope 随
 * VkPhysicalDeviceVulkan12Features。它们放行翻译库会声明的 SPIR-V 能力；
 * vulkanMemoryModelDeviceScope 同时允许 Vulkan 内存模型下的 Device 作用域。
 *
 * 第 66～74 项是描述符布局特性：六项 descriptorBinding*UpdateAfterBind、
 * descriptorBindingPartiallyBound 与 descriptorBindingVariableDescriptorCount
 * 随 VkPhysicalDeviceVulkan12Features，mutableDescriptorType 随
 * VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT。它们分别对应布局的
 * UPDATE_AFTER_BIND、PARTIALLY_BOUND、VARIABLE_DESCRIPTOR_COUNT 与可变类型。
 *
 * 第 75～78 项是间接绘制与条件渲染：multiDrawIndirect 与
 * drawIndirectFirstInstance 在 VkPhysicalDeviceFeatures（core），drawIndirectCount
 * 随已有的 VkPhysicalDeviceVulkan12Features，conditionalRendering 随
 * VkPhysicalDeviceConditionalRenderingFeaturesEXT（扩展
 * VK_EXT_conditional_rendering）。前三项放行 ExecuteIndirect 的绘制一支经 PanVK
 * 的四个间接绘制入口；conditionalRendering 放行 D3D12 的谓词在命令流里跳过作业。
 *
 * 第 79～80 项是细分：tessellationShader 在 VkPhysicalDeviceFeatures（core），
 * extendedDynamicState2PatchControlPoints 随 VkPhysicalDeviceExtendedDynamicState2
 * FeaturesEXT（扩展 VK_EXT_extended_dynamic_state2，物理设备报告时才启用）。前一项
 * 放行外壳与域两段的编译，后一项放行补丁控制点数的动态状态（设图形状态的第十项，
 * 绘制路径每次绘制另设）。
 *
 * 第 81～82 项是变换反馈：transformFeedback 与 geometryStreams 随
 * VkPhysicalDeviceTransformFeedbackFeaturesEXT（扩展 VK_EXT_transform_feedback）。
 * 前一项放行流输出缓冲的绑定与变换反馈的开始与结束，后一项放行第 1～3 条流的
 * 声明。两项都由 PanVK 按 RK_VK_GS 报告（只有 v10 报）。
 *
 * 第 83～85 项是动态深度偏移、视图实例化与动态渲染：depthBiasClamp 在
 * VkPhysicalDeviceFeatures（vkCmdSetDepthBias 的钳位非 0 时要求它已启用，
 * VUID-vkCmdSetDepthBias-depthBiasClamp-00790），multiview 随
 * VkPhysicalDeviceVulkan11Features（视图实例化的多视图渲染通道与按视图的编译），
 * dynamicRendering 随 VkPhysicalDeviceVulkan13Features（本驱动一直经
 * vkCmdBeginRendering 开通道，VUID-vkCmdBeginRendering-dynamicRendering-06446
 * 要求它已启用）。
 *
 * 第 86～88 项是绘制路径的 maintenance5、extendedDynamicState 与
 * extendedDynamicState2，各随自己扩展的特性结构（VK_KHR_maintenance5、
 * VK_EXT_extended_dynamic_state、VK_EXT_extended_dynamic_state2，物理设备报告时
 * 才启用）。maintenance5 让点图元在顶点段不写 PointSize 时按 1.0 画
 * （VUID-vkCmdDraw-primitiveTopology-10748 在它未启用时要求顶点段写 PointSize，
 * D3D12 的着色器不写），并定义 vkCmdBindIndexBuffer2 的索引范围。后两项是绘制
 * 路径设的动态状态（拓扑、带个数的视口与裁剪框、顶点步长、深度写入；条带切断、
 * 深度偏移开关）所属的特性；实例与设备的版本都不低于 1.3 时规范不再要求启用它们
 * （VUID-vkCmdSetPrimitiveTopology-None-08971 一类），启用后不再依赖版本。
 *
 * 第 89～93 项是计算导数、四元组控制、最大重汇合与多重采样存储图像：
 * computeDerivativeGroupLinear 与 computeDerivativeGroupQuads 随
 * VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR（扩展
 * VK_KHR_compute_shader_derivatives），shaderQuadControl 随
 * VkPhysicalDeviceShaderQuadControlFeaturesKHR（扩展
 * VK_KHR_shader_quad_control），shaderMaximalReconvergence 随
 * VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR（扩展
 * VK_KHR_shader_maximal_reconvergence），三项各随自己扩展的特性结构，物理设备
 * 报告该扩展时才启用；shaderStorageImageMultisample 在 VkPhysicalDeviceFeatures
 * （core）。计算导数放行计算着色器的四元组求导与 QuadReadAcross*（6.6 一级的
 * 必需项）；shaderQuadControl 与 shaderMaximalReconvergence 放行 6.7 一级的
 * QuadAny、QuadAll 与 [WaveOpsIncludeHelperLanes]；shaderStorageImageMultisample
 * 放行可写多重采样纹理（6.7 一级的可选能力）。quadControl 另要求
 * shaderMaximalReconvergence 已启用（VK_KHR_shader_quad_control 依赖
 * VK_KHR_shader_maximal_reconvergence），后者未启用时前者一并收成假。
 *
 * 第 94 项是 maintenance9（VK_KHR_maintenance9 的 maintenance9）：6.9 一级的 16 位
 * 与 64 位位运算的向量形式要它，随 VkPhysicalDeviceMaintenance9FeaturesKHR 交，
 * 物理设备报告该扩展时才启用。
 *
 * 第 95 项是 longVector（VK_EXT_shader_long_vector 的 longVector）：6.9 一级的
 * 长向量（5～1024 个分量的 HLSL 向量，翻译库交出的 SPIR-V 声明 LongVectorEXT）要它，
 * 随 VkPhysicalDeviceShaderLongVectorFeaturesEXT 交，物理设备报告该扩展时才启用。
 *
 * 第 96 项是 fragment_shader_barycentric：重心坐标（6.1 一级的
 * SV_Barycentrics 与按顶点取属性），随 VkPhysicalDeviceFragmentShaderBarycentric
 * FeaturesKHR 交（扩展 VK_KHR_fragment_shader_barycentric），只在 PanVK 报这个
 * 扩展与特性时启用；扩展没报时这一项收成假并写一行原因。
 *
 * 第 97～99 项是光线追踪（见结构里的说明）。
 *
 * 第 100～103 项是网格着色：meshShader、taskShader、meshShaderQueries 与
 * multiviewMeshShader，随 VkPhysicalDeviceMeshShaderFeaturesEXT 交（扩展
 * VK_EXT_mesh_shader），只在物理设备报告该扩展时启用。前两项放行网格段与任务段
 * （D3D12 的网格与放大着色器）的编译与 vkCmdDrawMeshTasks* 的绘制，第三项放行
 * 任务、网格调用数的管线统计与网格图元生成查询。multiviewMeshShader 放行带视图
 * 掩码的网格绘制，只在视图实例化可用（multiview、shaderOutputViewportIndex 与
 * multiViewport 三项都启用，与 D3D12 前端核对 ViewInstancingTier 的三项相同）且
 * meshShader 已启用时启用（Vulkan 要求它与 multiview 一起启用，见
 * VkPhysicalDeviceMeshShaderFeaturesEXT 的有效用法规则），其余情况收成假并写一行
 * 原因。PanVK 按开关 RK_VK_MESH 在架构 10 且几何着色器开关打开时报这四项
 * （panvk_mesh_caps.h）。
 *
 * 交集名单共一百零六项；名字与取值次序由实现文件（panvk_d3d12_device.c）的
 * panvk_d3d12_enabled_feature_values 列出，建成行按它逐项写出。这是启用名单唯一
 * 写出的地方，D3D12 前端经 panvk_d3d12_internal_gfx_caps 与
 * panvk_d3d12_internal_shader_caps 读启用的结果。
 */
#define PANVK_D3D12_ENABLED_FEATURE_COUNT 106u

struct panvk_d3d12_enabled_features {
   VkPhysicalDeviceFeatures core;
   bool null_descriptor;
   bool depth_clip_enable;
   bool rectangular_lines;
   bool bresenham_lines;
   bool vertex_attribute_instance_rate_divisor;
   bool vertex_attribute_instance_rate_zero_divisor;
   bool maintenance8;
   bool shader_float16;
   bool shader_int8;
   bool storage_buffer_16bit_access;
   bool uniform_and_storage_buffer_16bit_access;
   bool storage_buffer_8bit_access;
   bool uniform_and_storage_buffer_8bit_access;
   bool shader_buffer_int64_atomics;
   bool shader_shared_int64_atomics;
   /* 图像的 64 位原子排在缓冲与共享的两项之后，只随
    * VK_EXT_shader_image_atomic_int64 的特性结构交给内部逻辑设备，放行 SPIR-V
    * 的 Int64ImageEXT；着色器能力的查询把它列在后面一项。 */
   bool shader_image_int64_atomics;
   bool scalar_block_layout;
   bool uniform_buffer_standard_layout;
   bool shader_subgroup_extended_types;
   bool subgroup_size_control;
   bool compute_full_subgroups;
   bool shader_integer_dot_product;
   bool shader_demote_to_helper_invocation;
   bool host_query_reset;
   bool shader_output_viewport_index;
   bool shader_output_layer;
   bool shader_draw_parameters;
   bool runtime_descriptor_array;
   bool shader_uniform_texel_buffer_array_dynamic_indexing;
   bool shader_storage_texel_buffer_array_dynamic_indexing;
   bool shader_uniform_buffer_array_non_uniform_indexing;
   bool shader_sampled_image_array_non_uniform_indexing;
   bool shader_storage_buffer_array_non_uniform_indexing;
   bool shader_storage_image_array_non_uniform_indexing;
   bool shader_uniform_texel_buffer_array_non_uniform_indexing;
   bool shader_storage_texel_buffer_array_non_uniform_indexing;
   bool buffer_device_address;
   bool vulkan_memory_model;
   bool vulkan_memory_model_device_scope;
   bool descriptor_binding_uniform_buffer_update_after_bind;
   bool descriptor_binding_sampled_image_update_after_bind;
   bool descriptor_binding_storage_image_update_after_bind;
   bool descriptor_binding_storage_buffer_update_after_bind;
   bool descriptor_binding_uniform_texel_buffer_update_after_bind;
   bool descriptor_binding_storage_texel_buffer_update_after_bind;
   bool descriptor_binding_partially_bound;
   bool descriptor_binding_variable_descriptor_count;
   bool mutable_descriptor_type;

   /* 间接绘制与条件渲染。 */
   bool multi_draw_indirect;
   bool draw_indirect_first_instance;
   bool draw_indirect_count;
   bool conditional_rendering;

   /* 细分：tessellationShader 在 core，extendedDynamicState2PatchControlPoints
    * 随 VkPhysicalDeviceExtendedDynamicState2FeaturesEXT。 */
   bool tessellation_shader;
   bool extended_dynamic_state2_patch_control_points;

   /* 变换反馈：两项随 VkPhysicalDeviceTransformFeedbackFeaturesEXT。 */
   bool transform_feedback;
   bool geometry_streams;

   /* 视图实例化与动态渲染。深度偏移的钳位在 core（VkPhysicalDeviceFeatures 的
    * depthBiasClamp），不单列字段。 */
   bool multiview;
   bool dynamic_rendering;

   /* 绘制路径：三项各随自己扩展的特性结构。 */
   bool maintenance5;
   bool extended_dynamic_state;
   bool extended_dynamic_state2;

   /* 计算导数、四元组控制与最大重汇合：各随自己扩展的特性结构。
    * shaderStorageImageMultisample 在 core，不单列字段。maintenance9 随
    * VkPhysicalDeviceMaintenance9FeaturesKHR（扩展 VK_KHR_maintenance9），排在
    * longVector 之前。 */
   bool compute_derivative_group_linear;
   bool compute_derivative_group_quads;
   bool shader_quad_control;
   bool shader_maximal_reconvergence;
   bool maintenance9;
   /* 长向量：随 VkPhysicalDeviceShaderLongVectorFeaturesEXT（扩展
    * VK_EXT_shader_long_vector），排在 maintenance9 之后。 */
   bool long_vector;
   /* 重心坐标：随 VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR 与
    * VK_KHR_fragment_shader_barycentric 交，只在 PanVK 报它时启用；D3D12 前端按
    * 这一项放行 SV_Barycentrics 并给翻译库打开 DXIL_SPV_OPTION_BARYCENTRIC_KHR。
    * 排在 long_vector 之后。 */
   bool fragment_shader_barycentric;

   /* 光线追踪：三项随 VkPhysicalDeviceAccelerationStructureFeaturesKHR 与
    * VkPhysicalDeviceRayQueryFeaturesKHR（扩展 VK_KHR_acceleration_structure 与
    * VK_KHR_ray_query），只在 PanVK 报它们时启用（panvk_vX_physical_device.c 在
    * 架构 10 及以上随开关 RK_VK_RT 报）。accelerationStructure 放行加速结构的
    * 构建与拷贝（后端表"光线追踪"一节调 PanVK 的四个入口），rayQuery 放行着色器
    * 里的光线查询（编译接入的判定按它打开），第三项放行加速结构描述符的更新后
    * 绑定。三项排在 fragment_shader_barycentric 之后。 */
   bool acceleration_structure;
   bool ray_query;
   bool descriptor_binding_acceleration_structure_update_after_bind;
   /* 光追管线：随 VkPhysicalDeviceRayTracingPipelineFeaturesKHR（扩展
    * VK_KHR_ray_tracing_pipeline），只在 PanVK 报它时为真（panvk_vX_physical_device.c
    * 在架构 10 及以上随开关 RK_VK_RT 报）。放行建光追管线与管线库（后端表
    * 光追管线一节经 PanVK 的设备分发表调 CreateRayTracingPipelinesKHR）。
    * 排在光线追踪三项之后、网格着色四项之前。 */
   bool ray_tracing_pipeline;
   /* 间接光追派发：VkPhysicalDeviceRayTracingMaintenance1FeaturesKHR 的
    * rayTracingPipelineTraceRaysIndirect2（扩展 VK_KHR_ray_tracing_maintenance1），
    * 只在物理设备报告该扩展与这一项时为真（建设备的入口判）。放行
    * vkCmdTraceRaysIndirect2KHR——pfnExecuteIndirect 的光线追踪派发一支经后端表的
    * cmd_trace_rays_indirect2 落到它上面。排在 ray_tracing_pipeline 之后、
    * ray_traversal_primitive_culling 之前。 */
   bool ray_tracing_pipeline_trace_rays_indirect2;
   /* 遍历时的图元剔除：同一个特性结构的 rayTraversalPrimitiveCulling，只在
    * PanVK 报它时为真。D3D12 的光线标志里有按图元筛选的两项
    * （RAY_FLAG_SKIP_TRIANGLES 与 RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES），前端
    * 恒要求翻译库发出这一能力（d3d12_shader_dxil.c 把
    * DXIL_SPV_OPTION_SHADER_RAY_TRACING_PRIMITIVE_CULLING 始终设为真），不启用
    * 时声明 RayTraversalPrimitiveCullingKHR 能力的码流被能力核对拒绝。排在
    * ray_tracing_pipeline 之后、网格着色四项之前。 */
   bool ray_traversal_primitive_culling;

   /* 网格着色：四项随 VkPhysicalDeviceMeshShaderFeaturesEXT（扩展
    * VK_EXT_mesh_shader），只在 PanVK 报它们时启用。排在光线追踪四项之后，是
    * 名单的末项。 */
   bool mesh_shader;
   bool task_shader;
   bool mesh_shader_queries;
   bool multiview_mesh_shader;
};

/* 取内部逻辑设备的启用特性表：D3D12 的编译、绘制、间接执行与光线追踪要用的
 * 一百零六项特性逐一与物理设备的特性报告取交集，报告为真才启用：
 *
 *   nullDescriptor、vertexPipelineStoresAndAtomics、fragmentStoresAndAtomics、
 *   shaderClipDistance、shaderCullDistance、sampleRateShading、
 *   shaderStorageImageReadWithoutFormat、shaderStorageImageWriteWithoutFormat、
 *   dualSrcBlend（双源混合因子）；
 *   图形管线状态的翻译要的 fillModeNonSolid（线框填充）、depthClamp（深度总是
 *   钳制）、independentBlend（独立混合与双源时附件 1 起不写）、logicOp、
 *   wideLines（四边形宽线 1.4 像素）、depthClipEnable、rectangularLines、
 *   bresenhamLines、vertexAttributeInstanceRateDivisor 与
 *   vertexAttributeInstanceRateZeroDivisor（按实例步进率）；
 *   纹理拷贝要的 maintenance8（深度或模板平面与单分量颜色格式之间的图像拷贝，
 *   相容的格式对见 Vulkan 规范 formats.adoc 的 formats-compatible-zs-color）；
 *   着色器要的 shaderInt64、shaderInt16、shaderFloat16、shaderInt8、
 *   storageBuffer16BitAccess、uniformAndStorageBuffer16BitAccess、
 *   storageBuffer8BitAccess、uniformAndStorageBuffer8BitAccess、
 *   shaderBufferInt64Atomics、shaderSharedInt64Atomics、shaderImageInt64Atomics、
 *   scalarBlockLayout、
 *   uniformBufferStandardLayout、shaderSubgroupExtendedTypes、
 *   subgroupSizeControl、computeFullSubgroups、shaderIntegerDotProduct 与
 *   shaderDemoteToHelperInvocation。这一组由着色器模型的判定与翻译选项取用（见
 *   panvk_d3d12_internal_shader_caps）。
 *   shaderImageInt64Atomics（图像的 64 位原子）随
 *   VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT（扩展
 *   VK_EXT_shader_image_atomic_int64），只在物理设备报告该扩展时启用，放行
 *   SPIR-V 的 Int64ImageEXT。
 *   查询要的 occlusionQueryPrecise（遮挡查询带 VK_QUERY_CONTROL_PRECISE_BIT
 *   时的样本计数）、pipelineStatisticsQuery（管线统计查询；打开之后 PanVK 在所有
 *   片元着色器里编进片元调用计数）与 hostQueryReset（主机一侧的
 *   vkResetQueryPool）。
 *   几何与多视口要的 geometryShader、shaderTessellationAndGeometryPointSize、
 *   multiViewport（图形管线状态的翻译按它判几何段与多视口，见
 *   panvk_d3d12_internal_gfx_caps），以及
 *   shaderOutputViewportIndex、shaderOutputLayer（SPIR-V 的 ShaderViewportIndex
 *   与 ShaderLayer 能力，几何段用 SV_ViewportArrayIndex 与
 *   SV_RenderTargetArrayIndex 输出时要求）。
 *   间接绘制与条件渲染要的 multiDrawIndirect、drawIndirectFirstInstance、
 *   drawIndirectCount（ExecuteIndirect 的绘制一支经 PanVK 的四个间接绘制入口在
 *   GPU 上循环，条数大于 1 时第一条要求 multiDrawIndirect，带计数缓冲时第三条
 *   要求 drawIndirectCount）与 conditionalRendering（谓词在命令流里跳过作业）。
 *   conditionalRendering 只在 VK_EXT_conditional_rendering 被物理设备报告时启用。
 *   细分要的 tessellationShader（外壳与域两段的编译要求）与
 *   extendedDynamicState2PatchControlPoints（补丁控制点数是设图形状态的第十项
 *   动态状态）。
 *   变换反馈要的 transformFeedback（流输出缓冲的绑定、变换反馈的开始与结束）与
 *   geometryStreams（第 1～3 条流的声明）。两项随
 *   VkPhysicalDeviceTransformFeedbackFeaturesEXT，只在 VK_EXT_transform_feedback
 *   被物理设备报告时启用（建设备的入口判）。
 *   动态深度偏移、视图实例化与动态渲染要的 depthBiasClamp（core）、multiview
 *   （VkPhysicalDeviceVulkan11Features）与 dynamicRendering
 *   （VkPhysicalDeviceVulkan13Features）：第一项放行 vkCmdSetDepthBias 的钳位，
 *   第二项放行动态渲染通道的多视图掩码与编译时的按视图降低，第三项放行
 *   vkCmdBeginRendering。三项都不挂扩展，设备按核心版本启用。
 *   绘制路径要的 maintenance5（点图元不写 PointSize 时按 1.0 画，
 *   vkCmdBindIndexBuffer2 的索引范围）、extendedDynamicState 与
 *   extendedDynamicState2（绘制路径设的动态状态所属的特性），各随
 *   VK_KHR_maintenance5、VK_EXT_extended_dynamic_state、
 *   VK_EXT_extended_dynamic_state2 的特性结构，只在物理设备报告该扩展时启用。
 *   计算导数、四元组控制与多重采样存储图像要的 computeDerivativeGroupLinear、
 *   computeDerivativeGroupQuads（6.6 一级的计算着色器四元组求导）、
 *   shaderQuadControl、shaderMaximalReconvergence（6.7 一级的 QuadAny、QuadAll
 *   与 [WaveOpsIncludeHelperLanes]）与 shaderStorageImageMultisample（可写多重
 *   采样纹理）；前四项各随自己扩展的特性结构，只在物理设备报告该扩展时启用，
 *   末一项在 core。shaderQuadControl 另要 shaderMaximalReconvergence 已启用。
 *   maintenance9（16 位与 64 位位运算的向量形式，6.9 一级要它）随
 *   VkPhysicalDeviceMaintenance9FeaturesKHR（扩展 VK_KHR_maintenance9），只在物理
 *   设备报告该扩展时启用；未启用时着色器模型的判定停在 6.9 的 maintenance9 一条。
 *   longVector（5～1024 个分量的长向量，6.9 一级要它）随
 *   VkPhysicalDeviceShaderLongVectorFeaturesEXT（扩展 VK_EXT_shader_long_vector），
 *   只在物理设备报告该扩展时启用；未启用时着色器模型的判定停在 6.9 的 longVector
 *   一条，编译入口拒绝声明 LongVectorEXT 的 SPIR-V。
 *   fragmentShaderBarycentric（重心坐标，6.1 一级的 SV_Barycentrics 与按顶点取
 *   属性）随 VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR（扩展
 *   VK_KHR_fragment_shader_barycentric），只在物理设备报告该扩展时启用；D3D12
 *   前端按它放行 SV_Barycentrics、给翻译库打开 DXIL_SPV_OPTION_BARYCENTRIC_KHR，
 *   1006 的 BarycentricsSupported 也按同一条件回答（见
 *   d3d12_caps_rules.h 与 panvk_d3d12_internal_gfx_caps）。
 *   rayTracingPipelineTraceRaysIndirect2（间接光追派发）随
 *   VkPhysicalDeviceRayTracingMaintenance1FeaturesKHR（扩展
 *   VK_KHR_ray_tracing_maintenance1），只在物理设备报告该扩展与这一项时启用；
 *   pfnExecuteIndirect 的光线追踪派发一支经后端表的 cmd_trace_rays_indirect2 落到
 *   vkCmdTraceRaysIndirect2KHR 上，未启用时 PanVK 一侧写原因拒绝。
 *   光线追踪要的 accelerationStructure（加速结构的构建与拷贝，后端表"光线追踪"
 *   一节经 PanVK 的四个入口落到公共运行时）、rayQuery（各阶段着色器里的内联
 *   光线查询，编译接入按它放行）、
 *   descriptorBindingAccelerationStructureUpdateAfterBind（加速结构描述符的
 *   更新后绑定）与 rayTracingPipeline（光追管线与管线库的建立，后端表"光追管线"
 *   一节经 PanVK 的设备分发表调 CreateRayTracingPipelinesKHR）：前两项随
 *   VkPhysicalDeviceAccelerationStructureFeaturesKHR 与
 *   VkPhysicalDeviceRayQueryFeaturesKHR，第三项随前一个结构，第四项随
 *   VkPhysicalDeviceRayTracingPipelineFeaturesKHR，只在物理设备报告
 *   VK_KHR_acceleration_structure、VK_KHR_ray_query 与 VK_KHR_ray_tracing_pipeline
 *   时启用（建设备的入口判）。
 *   同一结构还交 rayTraversalPrimitiveCulling（遍历时的图元剔除）：D3D12 的光线
 *   标志里有按图元筛选的两项，前端恒要求翻译库发出这一能力，不启用时声明
 *   RayTraversalPrimitiveCullingKHR 能力的码流被能力核对拒绝。
 *   网格着色要的 meshShader、taskShader（网格段与任务段的编译与网格绘制）、
 *   meshShaderQueries（任务、网格调用数的管线统计与网格图元生成查询）与
 *   multiviewMeshShader（带视图掩码的网格绘制），随
 *   VkPhysicalDeviceMeshShaderFeaturesEXT，只在物理设备报告 VK_EXT_mesh_shader
 *   时启用；multiviewMeshShader 另要视图实例化的三项与 meshShader 已启用（建设备
 *   的入口判）。
 *
 * fillModeNonSolid 只在 v10 且几何着色器开关打开时由 PanVK 报告（线框靠多边形
 * 模式的几何着色器实现）；启用之后 PanVK 对所有绘制把朝向槽排进固定 varying 槽
 * （csf/panvk_vX_cmd_draw.c 的 get_fixed_varying_mask），编译与绘制读同一份启用表，
 * 两边一致。geometryShader 打开时顶点段多编一份软件变体（邻接拓扑与几何链的第一步
 * 由它执行，panvk_tess.h 的 panvk_vs_sw_variant_needed），multiViewport 打开时
 * 编译把视口号槽排进固定 varying 槽。两项都只改变编出的变体与槽号，不改变硬件变体
 * 本身的行为。smoothLines 不在名单：PanVK 不报，D3D12 的 ALPHA_ANTIALIASED 线
 * 由图形管线状态的翻译退回缺省线，不交 RECTANGULAR_SMOOTH。
 *
 * supported 是物理设备的特性报告（vk_physical_device 的 supported_features，由
 * PanVK 的按架构文件回答）；本头只按指针使用它，不解引用，报告里的其它特性
 * （例如 taskShader、meshShader）不参与交集。纯函数：只读 supported，不写
 * 日志，不改对象。报告里没有的一项由调用方写一行（特性名与报告值）、不启用，
 * 设备照建。扩展特性只在物理设备报告对应扩展时启用，由建设备的入口判。
 *
 * 用途：建内部逻辑设备之前取一次，交给建设备的特性链。
 * 调用条件：supported 与 out 非空。
 * 返回：交集经 out 交出，返回 VK_SUCCESS；supported 或 out 为空时写一行原因，
 *       返回 VK_ERROR_INITIALIZATION_FAILED，out 不改。 */
VkResult
panvk_d3d12_internal_enabled_features(const struct vk_features *supported,
                                      struct panvk_d3d12_enabled_features *out);

/* 建内部逻辑设备。
 *
 * 用途：为 D3D12 前端提供一个可用的 VkDevice，不开窗口系统接口。
 * 调用条件：物理设备已建好。不启用实例扩展，设备扩展只启用 VK_KHR_robustness2、
 *       VK_EXT_depth_clip_enable、VK_KHR_line_rasterization、
 *       VK_KHR_vertex_attribute_divisor、VK_KHR_maintenance8、
 *       VK_EXT_mutable_descriptor_type、VK_EXT_conditional_rendering、
 *       VK_EXT_shader_viewport_index_layer、VK_EXT_extended_dynamic_state2、
 *       VK_EXT_transform_feedback、VK_KHR_maintenance5、
 *       VK_EXT_extended_dynamic_state、VK_KHR_compute_shader_derivatives、
 *       VK_KHR_shader_maximal_reconvergence、VK_KHR_shader_quad_control、
 *       VK_EXT_shader_image_atomic_int64、VK_KHR_maintenance9、
 *       VK_EXT_shader_long_vector、VK_KHR_fragment_shader_barycentric、
 *       VK_KHR_acceleration_structure、VK_KHR_ray_query、
 *       VK_KHR_deferred_host_operations、VK_KHR_ray_tracing_maintenance1、
 *       VK_EXT_mesh_shader、VK_KHR_ray_tracing_pipeline 与 VK_KHR_pipeline_library
 *       二十六个（物理设备报告时才启用；视口层一项还要 shaderOutputViewportIndex
 *       与 shaderOutputLayer 都启用，四元组控制一项还要最大重汇合已启用，加速
 *       结构、光线查询与光追管线三项还要各自的特性报告为真，两个主机操作扩展
 *       还要它们依赖的扩展已启用，管线库一项还要光追管线已启用），因此没有窗口
 *       系统接口。
 *       特性按 panvk_d3d12_internal_enabled_features 的交集启用（带特性结构的
 *       二十二项随各自的结构挂在 VkPhysicalDeviceFeatures2 链上，一个结构只在它
 *       的扩展被启用时挂进链；Vulkan 1.1、1.2、1.3 的核心版本特性随
 *       VkPhysicalDeviceVulkan11Features、Vulkan12Features 与 Vulkan13Features），
 *       扩展没有报告时它的特性不启用；建成行逐项写出启用的特性。
 *       按 0 个队列建（vk_device_init 不要求队列，PanVK 的 create_device 按
 *       queueCreateInfoCount 逐项建）；D3D12 的命令队列由队列一节的入口另建。
 * 返回：成功时 VK_SUCCESS 并经 out_device 交出逻辑设备；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED；PanVK 一侧建失败时返回它的 VkResult。
 * 所有权：成功之后逻辑设备归调用方，用
 *       panvk_d3d12_internal_logical_device_destroy 销毁。 */
VkResult
panvk_d3d12_internal_logical_device_create(
   struct panvk_physical_device *physical_device,
   struct panvk_device **out_device);

/* 销毁内部逻辑设备。
 *
 * 用途：拆掉逻辑设备。逻辑设备建时没有 VkQueue；队列一节建的 GPU 队列不在
 *       逻辑设备的队列表里，必须在这之前由队列一节的入口拆掉。
 * 调用条件：这块设备上建出来的缓冲、上下文与同步对象都已经释放；device 可以为
 *       NULL，此时什么也不做。 */
void
panvk_d3d12_internal_logical_device_destroy(struct panvk_device *device);

/* 设备级全零顶点缓冲的字节数。未绑定槽与零绑定按偏移 0、步长 0 读取一个 4 分量
 * 32 位元素（16 字节），取 PanVK 非稀疏缓冲对齐值 64 字节。 */
#define PANVK_D3D12_ZERO_VERTEX_BUFFER_SIZE 64u

/* 建一块内容全零的内部顶点缓冲。
 *
 * 用途：Mali 硬件对空缓冲描述符固定返回 (0, 0, 0, 1)，不看属性描述符的格式；
 *       D3D12 的未绑定顶点缓冲槽与零绑定要求四个分量全读 0，因此在建设备时准备
 *       一块有非零 GPU 地址、内容全零的缓冲，绘制时按偏移 0、步长 0 绑定。
 * 调用条件：逻辑设备已建好；out_buffer 非空。
 * 返回：成功时 VK_SUCCESS 并经 out_buffer 交出 VkBuffer（大小为
 *       PANVK_D3D12_ZERO_VERTEX_BUFFER_SIZE，带非零设备地址）；参数为空时写原因
 *       并返回 VK_ERROR_INITIALIZATION_FAILED；缓冲对象或底层 BO 分配失败时写原因
 *       并返回对应的 VkResult。
 * 所有权：成功之后缓冲归调用方，在拆逻辑设备之前用
 *       panvk_d3d12_internal_zero_vertex_buffer_destroy 销毁。 */
VkResult
panvk_d3d12_internal_zero_vertex_buffer_create(struct panvk_device *device,
                                               VkBuffer *out_buffer);

/* 销毁设备级全零顶点缓冲。
 *
 * 用途：释放 panvk_d3d12_internal_zero_vertex_buffer_create 分配的缓冲对象与底层
 *       私有 BO。
 * 调用条件：引用该缓冲的提交已结束，且逻辑设备尚未销毁；device 为 NULL 或 buffer
 *       为 VK_NULL_HANDLE 时什么也不做。 */
void
panvk_d3d12_internal_zero_vertex_buffer_destroy(struct panvk_device *device,
                                                VkBuffer buffer);

/* 逻辑设备的 kmod 设备是否已被标成移除。
 *
 * 用途：D3D12 前端在提交入口与拆队列之前先读一次，决定要不要按设备已移除处理
 *       （模块文档 rk3588gpu-win/docs/d3d12/integration/device-removed/）。
 * 调用条件：逻辑设备已建好，拆逻辑设备之前调用。只读 kmod 设备上的标志，不进内核、
 *       不发 Escape，可以在任意线程调用。
 * 返回：kmod 设备的某次内核调用回过 STATUS_DEVICE_REMOVED 或
 *       STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE 之后回真，之后不再变回假；
 *       device 为空，或逻辑设备没有 kmod 设备时回假。不调 vk_device_set_lost，也不
 *       改设备状态：那条路径遍历设备队列链表，不经 D3D12 的建拆锁。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_device_lost(struct panvk_device *device);

/* 读逻辑设备的 kmod 设备与进程 VM。
 *
 * 用途：D3D12 前端的视频队列（d3d12_video_queue_panvk.c）在写表提交之前取进程 VM
 *       尚未完成的分页点，并核对视频上下文组记下的 kmod 设备与逻辑设备的是同一个
 *       （kmod 提交入口按设备查表）。前端不解引用 struct panvk_device，一律经这里读。
 * 调用条件：任意线程；逻辑设备建好之后、拆逻辑设备之前。两项在逻辑设备建成之后
 *       不变，读取不加锁，不进内核。out_dev 与 out_vm 各自可以为 NULL，为 NULL 的
 *       那一项不写。
 * 返回：无返回值。device 为 NULL 时两项都写 NULL；否则分别写逻辑设备的 kmod.dev 与
 *       kmod.vm（逻辑设备沿用物理设备预设的 kmod 设备时，kmod.dev 就是那一个）。
 * 所有权：不改所有权。两个对象都归逻辑设备（或它沿用的物理设备），调用方只读、
 *       不销毁，拆逻辑设备之后不再使用。 */
void
panvk_d3d12_internal_device_kmod(struct panvk_device *device,
                                 struct pan_kmod_dev **out_dev,
                                 struct pan_kmod_vm **out_vm);

/* 逻辑设备是否启用了 vertexPipelineStoresAndAtomics。
 *
 * 用途：D3D12 前端从缓存读回图形着色器时填编译摘要的 vertex_stores_and_atomics
 *       一项（d3d12_shader_panvk.c），与图形编译入口填 struct
 *       panvk_d3d12_gfx_shader_info 的同名项同一取值。
 * 调用条件：任意线程；逻辑设备建好之后、拆逻辑设备之前。启用特性表在逻辑设备建成
 *       之后不变，读取不加锁。
 * 返回：逻辑设备的启用特性表（device->vk.enabled_features）里这一项的取值；device
 *       为 NULL 时回假。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_vertex_stores_and_atomics(struct panvk_device *device);

/* 在逻辑设备上建一块 PanVK 内部 BO（struct panvk_priv_bo）。
 *
 * 用途：D3D12 前端视频延后段的暂存块（d3d12_video_queue_panvk.c 的
 *       d3d12_panvk_video_scratch_create）：一块同时有 CPU 映射与 GPU 地址的内部
 *       缓冲，与 PanVK 内部着色器、查询池的内部分配同一做法。前端不包含
 *       panvk_priv_bo.h，经这里转给 panvk_priv_bo_create_labeled。
 * 调用条件：逻辑设备建好之后、拆逻辑设备之前；device 与 out_bo 非空，size 非 0。
 *       size、scope 与 label 原样交给 panvk_priv_bo_create_labeled；flags 是
 *       PAN_KMOD_BO_FLAG_* 的组合，先经 panvk_device_adjust_bo_flags 按设备调整
 *       （PANVK_DEBUG 要转储或跟踪 GPU 缓冲时去掉写回映射一位），再交下去。
 * 返回：成功时 VK_SUCCESS，经 out_bo 交出 BO 句柄；out_host 非空时写 BO 的 CPU 映射
 *       （BO 没有 CPU 映射时写 NULL，调用方据此判失败），out_gpu_va 非空时写 GPU
 *       地址。参数不合法时 VK_ERROR_INITIALIZATION_FAILED；分配失败时返回
 *       panvk_priv_bo_create_labeled 的 VkResult。失败时三项输出都写成 NULL 与 0，
 *       没有交出任何对象。
 * 所有权：成功之后 BO 归调用方（持一份引用），用 panvk_d3d12_internal_priv_bo_unref
 *       放掉，放掉要在拆逻辑设备之前。 */
VkResult
panvk_d3d12_internal_priv_bo_create(struct panvk_device *device, uint64_t size,
                                    uint32_t flags,
                                    VkSystemAllocationScope scope,
                                    const char *label, void **out_bo,
                                    void **out_host, uint64_t *out_gpu_va);

/* 放掉 panvk_d3d12_internal_priv_bo_create 交出的一份 BO 引用。
 *
 * 用途：D3D12 前端拆暂存块，或暂存块建出来却不能用时收回。
 * 调用条件：引用这块 BO 的提交都已完成，逻辑设备尚未拆掉；bo 为 NULL 时什么也不做。
 * 返回：无返回值。转给 panvk_priv_bo_unref：最后一份引用放掉时解映射并释放内存。
 * 所有权：放掉之后调用方不再使用这个句柄与它的 CPU 映射、GPU 地址。 */
void
panvk_d3d12_internal_priv_bo_unref(void *bo);

/* 在逻辑设备的 GPU 地址分配器里预留一段地址范围。
 *
 * 用途：运行时经 pfnCreateDevice 的 pReserveRanges 要求驱动避开的地址范围，落到
 *       内部逻辑设备的地址分配器上。
 * 调用条件：内部逻辑设备已建好，零顶点缓冲与四套内部绑定布局都还没建——建设备的步表
 *       把它排在紧接逻辑设备的那一步（逻辑设备 → 预留 → 零顶点缓冲 → 绑定布局），此后
 *       任何内部分配都从这台分配器取地址，预留只有排在它们前面才拦得住（运行时对
 *       pReserveRanges 要求驱动立即占住）。一次建设备的每条范围在这一步调一次，合并
 *       与对齐由调用方先做完；设备建成之后不再补调。address 非 0、size 非 0，且
 *       address + size 不回绕。
 * 返回：预留成功返回真；设备为空、取值不合法或该范围在分配器的空闲区里不空时返回
 *       假。返回假即建设备失败：前端按"这段地址给不了"返回 E_INVALIDARG（与建堆取不到
 *       地址同一取法），失败路径按相反次序拆掉已建成的步。
 * 分段：请求先按 4 GiB 窗切段，逐段处理——
 *       - 与首窗地址堆相交的一段：裁到地址堆里，从首窗挪进预留池；首窗底部 32 MiB
 *         （窗起点到地址堆起点）那一截丢弃并写一行原因；
 *       - 落在别的 4 GiB 窗里的一段：按地址开一个数据窗（kmod 的
 *         pan_kmod_vm_add_va_window_at，见 panvk_device.h 的
 *         panvk_as_add_data_window_at），再从数据堆挪进预留池；
 *       - 开不了窗（窗被占、窗口表满、退路单窗或没有预留入口、地址越界）的一段写
 *         一行原因后丢弃，不让建设备失败。
 * 返回：每段要么占住、要么按上面丢弃，就返回真（整条请求全被丢弃时也回真）；只有
 *       设备为空、某一段在它的堆里不空闲（占不住）、或预留范围表扩不出主机内存时
 *       返回假。返回假即建设备失败：前端按"这段地址给不了"返回 E_INVALIDARG（与建堆
 *       取不到地址同一取法），失败路径按相反次序拆掉已建成的步。
 * 限制：丢弃的段分配器仍可分配，运行时要求的留空在这一段上不生效；已分出去的地址
 *       （逻辑设备那一步里的分配）也照样留着。 */
bool
panvk_d3d12_internal_address_reserve(struct panvk_device *device,
                                     uint64_t address, uint64_t size);

/* 读逻辑设备的 GPU 地址堆区间。
 *
 * 用途：D3D12 前端建堆之前判定这一块堆放不放得进地址堆（模块文档
 *       rk3588gpu-win/docs/d3d12/memory/gpu-va/）。放不下的堆取不到 GPU 地址，前端据此回
 *       E_OUTOFMEMORY，不建运行时分配。
 * 调用条件：逻辑设备已建好；out_start 与 out_size 非空。区间在逻辑设备建成之后
 *       不变，读取不加锁。
 * 返回：取到区间返回真；device 或输出为空、地址堆长度为 0 时返回假并写一行原因。
 * 所有权：不改所有权。区间只读，输出是起点与长度（字节），终点不含。 */
bool
panvk_d3d12_internal_address_range(struct panvk_device *device,
                                   uint64_t *out_start, uint64_t *out_size);

/* 逻辑设备两个 GPU 地址堆此刻的统计（字节数）。
 * - 首窗 as.heap（驱动内部对象与驱动自建的堆）：as_start、as_size 是地址堆区间，
 *   as_used 是已用量（含挪进预留池的预留范围），as_peak 是已用量峰值，
 *   as_largest_free 是最大空洞。
 * - 数据堆 as.data_heap（应用数据：Vulkan 的 vkAllocateMemory 与 D3D12 的应用堆）：
 *   data_windows 是已申请的数据窗数，data_window_max 是单设备上限
 *   （PANVK_AS_DATA_WINDOW_MAX），data_size 是灌进数据堆的总字节数，data_used 是
 *   已用量（含按地址开窗后挪进预留池的段），data_peak 是峰值，data_largest_free 是
 *   最大空洞。
 * - data_window_size：还能扩数据窗时是一个数据窗的长度（4 GiB），即 kmod 报能扩窗
 *   （pan_kmod_dev_can_add_va_windows）、VM 不是 AUTO_VA、数据堆没有记下
 *   unsupported；否则为 0（退路单窗、没有预留入口，应用堆只能在首窗里取）。
 * 两个最大空洞要遍历空洞链表，只在调用方要求时算，否则为 0。 */
struct panvk_d3d12_address_stats {
   uint64_t as_start;
   uint64_t as_size;
   uint64_t as_used;
   uint64_t as_peak;
   uint64_t as_largest_free;
   uint32_t data_windows;
   uint32_t data_window_max;
   uint64_t data_size;
   uint64_t data_used;
   uint64_t data_peak;
   uint64_t data_largest_free;
   uint64_t data_window_size;
};

/* 读逻辑设备两个 GPU 地址堆此刻的统计。
 *
 * 用途：D3D12 前端建堆前按数据窗判定应用堆放不放得下、按数据窗口径处理预留范围
 *       与按给定地址建堆，导入失败行与跨档行写两个堆的水位（模块文档
 *       rk3588gpu-win/docs/d3d12/memory/gpu-va/）。
 * 调用条件：逻辑设备已建好；out 非空。with_largest_free 为真时另算两个最大空洞
 *       （遍历空洞链表），为假时两项写 0。
 * 返回：取到返回真；device 或 out 为空、首窗长度为 0 时返回假（与
 *       panvk_d3d12_internal_address_range 同一判法），out 不动。前端把假当成
 *       "没有这一项"，按首窗口径处理。
 * 所有权：不改所有权。统计在 as.lock 下一次取齐。 */
bool
panvk_d3d12_internal_address_stats(struct panvk_device *device,
                                   bool with_largest_free,
                                   struct panvk_d3d12_address_stats *out);

/* 内部设备的 GPU 参数：建成之后写一行日志用。
 *
 * 五项都由内核经 DEV_QUERY 报告（GPU 号与变体号各一项），PanVK 一侧仅把它们读进本
 * 结构，不做换算之外的加工：
 * - gpu_id：kmod 设备的 props.gpu_id，32 位原值，含 rev 位。型号表用的是掩掉 rev
 *   之后的 16 位产品号，两者不是同一个量，日志按这里的原值写。
 * - variant：props.gpu_variant。
 * - core_mask：物理设备的 compute_core_mask，即 PanVK 从 shader_present 筛出的
 *   计算核心。
 * - l2_slices：props.mem_features 的 L2 切片数。
 * - address_bits：props.mmu_features 的 GPU 地址位数，PanVK 的地址空间大小由它决定。
 */
struct panvk_d3d12_gpu_info {
   uint32_t gpu_id;
   uint32_t variant;
   uint64_t core_mask;
   uint32_t l2_slices;
   uint32_t address_bits;
};

/* 取内部设备的 GPU 参数。
 *
 * 用途：为 D3D12 前端的建成行提供取值。
 * 调用条件：物理设备已建好。
 * 返回：五项都取到时返回真；物理设备为空、out_info 为空或物理设备没有 kmod 设备
 *       时返回假并写一行原因。返回假仅影响那一行日志，设备照旧可用。 */
bool
panvk_d3d12_internal_gpu_info(struct panvk_physical_device *device,
                              struct panvk_d3d12_gpu_info *out_info);

/* 内部逻辑设备的图形能力：D3D12 前端翻译图形管线状态时据此判哪些写法可用。
 *
 * 前十三项中除 smooth_lines 之外的十二项是逻辑设备启用特性表
 * （device->vk.enabled_features）里的取值，即 panvk_d3d12_internal_enabled_features
 * 的交集再按扩展是否启用收过的结果；smooth_lines 恒为假（不在启用名单，PanVK
 * 不报）。maintenance8 不属于图形管线状态，由纹理拷贝读（深度或模板平面与颜色
 * 之间的拷贝只在它启用时可录）。fragment_shader_barycentric 取启用表的同名项，
 * 图形管线的系统值检查按它为假时拒绝 SV_Barycentrics，与 1006 的
 * BarycentricsSupported 同一条件。顶点输入的四项取物理设备的
 * 属性：maxVertexInputBindings、maxVertexInputAttributes、
 * maxVertexInputBindingStride 与 maxVertexAttribDivisor。
 *
 * 末五项是几何与多视口：geometry_shader 与 multi_viewport 取启用表的同名项，
 * max_viewports 在 multiViewport 启用时取物理设备的 maxViewports、否则为 1，
 * shader_output_viewport_index 与 shader_output_layer 取启用表的同名项
 * （VkPhysicalDeviceVulkan12Features 的两项）。
 *
 * 多视图四项：multiview 取启用表的同名项；max_multiview_view_count 在它启用时取
 * 物理设备的 maxMultiviewViewCount、否则为 0（未启用时多视图通道不得使用，前端按
 * 0 判不可用）；multiview_geometry_shader 与 multiview_tessellation_shader 是物理
 * 设备的报告值（只读，不启用：PanVK 在 v10 上两项都报假，编译入口按它们拒绝带
 * 视图掩码的几何段与细分段）。
 *
 * 最后三项是细分：tessellation_shader 取启用表的同名项（编译外壳与域两段的
 * 前提），max_tess_patch_size 与 max_tess_generation_level 在启用时取物理设备的
 * maxTessellationPatchSize 与 maxTessellationGenerationLevel、未启用时为 0。
 *
 * 末十一项是变换反馈：transform_feedback 与 geometry_streams 取启用表的同名项，
 * 其余九项是 VkPhysicalDeviceTransformFeedbackPropertiesEXT 的属性：xfb_queries
 * 是 transformFeedbackQueries（流输出查询可用）、
 * xfb_rasterization_stream_select 是 transformFeedbackRasterizationStreamSelect
 * （RasterizedStream 可以为 1～3）、xfb_streams_lines_triangles 是
 * transformFeedbackStreamsLinesTriangles，后面六项是流数、缓冲数、缓冲大小与三项
 * 数据大小上限。transform_feedback 没有启用时这十一项全为 0：属性只在扩展被报告
 * 时有意义，前端据全 0 判流输出不可用。 */
struct panvk_d3d12_gfx_caps {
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
   bool vertex_attribute_divisor;
   bool vertex_attribute_zero_divisor;
   bool maintenance8;
   /* 重心坐标（6.1 一级的 SV_Barycentrics 与按顶点取属性）：取启用表里的
    * fragment_shader_barycentric。系统值检查按它为假时拒绝 SV_Barycentrics，
    * 1006 的 BarycentricsSupported 在适配器上按同一条件回答。 */
   bool fragment_shader_barycentric;
   uint32_t max_vertex_input_bindings;
   uint32_t max_vertex_input_attributes;
   uint32_t max_vertex_input_binding_stride;
   uint32_t max_vertex_attrib_divisor;
   bool multi_viewport;
   bool geometry_shader;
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
};

/* 取内部逻辑设备的图形能力。
 *
 * 用途：D3D12 前端建图形管线状态时取一次（后端表的 gfx_caps 一项）。
 * 调用条件：逻辑设备已建好。只读设备的启用特性表与物理设备的属性，不加锁。
 * 返回：取到时返回真；device 或 out 为空时返回假并写一行原因，out 不改。 */
bool
panvk_d3d12_internal_gfx_caps(struct panvk_device *device,
                              struct panvk_d3d12_gfx_caps *out);

/* ==========================================================================
 * 着色器能力（D12-SM6）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；入口在建设备之后、拆逻辑设备之前调用，取一次即可（判定着色器
 *   模型的那一侧把结果存在设备对象上）。只读，不加锁。
 * - 特性位取逻辑设备的启用特性表（device->vk.enabled_features），即建内部逻辑设备
 *   时按物理设备的报告取的交集：启用了才是真。不在启用名单的特性一律为假——编译器
 *   不认识它们，按真报出会让前端选到设备实际不能编的写法。
 * - 子组与反正规化的属性取物理设备的属性表（device->vk.physical->properties），
 *   与 Vulkan 那一档报告的是同一份值。
 * - 阶段与子组操作的位用本头自己的常量，不直接用 Vulkan 的枚举：判定着色器模型的
 *   纯函数头不引 Vulkan 头，两侧按同一组常量比较。取值与 VkShaderStageFlagBits、
 *   VkSubgroupFeatureFlagBits 相等，由 panvk_d3d12_device.c 的 static_assert 在
 *   编译期核对。
 * ========================================================================== */

/* 子组阶段（VkShaderStageFlagBits 里与子组有关的那几位）。 */
#define PANVK_D3D12_SHADER_STAGE_VERTEX_BIT (1u << 0)
#define PANVK_D3D12_SHADER_STAGE_TESSELLATION_CONTROL_BIT (1u << 1)
#define PANVK_D3D12_SHADER_STAGE_TESSELLATION_EVALUATION_BIT (1u << 2)
#define PANVK_D3D12_SHADER_STAGE_GEOMETRY_BIT (1u << 3)
#define PANVK_D3D12_SHADER_STAGE_FRAGMENT_BIT (1u << 4)
#define PANVK_D3D12_SHADER_STAGE_COMPUTE_BIT (1u << 5)
/* 任务与网格两段（VK_SHADER_STAGE_TASK_BIT_EXT、VK_SHADER_STAGE_MESH_BIT_EXT）：
 * D3D12 的放大与网格着色器。PanVK 在报 meshShader 时把这两位加进
 * subgroupSupportedStages。 */
#define PANVK_D3D12_SHADER_STAGE_TASK_BIT (1u << 6)
#define PANVK_D3D12_SHADER_STAGE_MESH_BIT (1u << 7)

/* 子组操作（VkSubgroupFeatureFlagBits）。分区操作不在内：本实现不用它。 */
#define PANVK_D3D12_SUBGROUP_FEATURE_BASIC_BIT (1u << 0)
#define PANVK_D3D12_SUBGROUP_FEATURE_VOTE_BIT (1u << 1)
#define PANVK_D3D12_SUBGROUP_FEATURE_ARITHMETIC_BIT (1u << 2)
#define PANVK_D3D12_SUBGROUP_FEATURE_BALLOT_BIT (1u << 3)
#define PANVK_D3D12_SUBGROUP_FEATURE_SHUFFLE_BIT (1u << 4)
#define PANVK_D3D12_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT (1u << 5)
#define PANVK_D3D12_SUBGROUP_FEATURE_CLUSTERED_BIT (1u << 6)
#define PANVK_D3D12_SUBGROUP_FEATURE_QUAD_BIT (1u << 7)
#define PANVK_D3D12_SUBGROUP_FEATURE_ROTATE_BIT (1u << 9)
#define PANVK_D3D12_SUBGROUP_FEATURE_ROTATE_CLUSTERED_BIT (1u << 10)

/* 内部逻辑设备的着色器能力与相关属性。判定着色器模型的输入（D12-SM6 的
 * d3d12_sm_inputs）由这些字段填成。
 *
 * 前十七项与启用特性表末尾一组中的十七项同名（图像的 64 位原子在名单里排在
 * 缓冲与共享的原子之后，本结构把它列在计算导数之后）；取的就是那些特性的启用值；
 * 其后的 compute_derivative_group_linear、compute_derivative_group_quads、
 * shader_image_int64_atomics、shader_maximal_reconvergence、shader_quad_control、
 * shader_storage_image_multisample、shader_draw_parameters、maintenance8、
 * maintenance9 与 fragment_shader_barycentric 同样取启用值（前述各项也在启用
 * 名单里）。shader_image_int64_atomics
 * 在 Mali 第 9 代起为真：内部逻辑设备随 VK_EXT_shader_image_atomic_int64 启用
 * shaderImageInt64Atomics，物理设备不报该扩展时收成假。fragment_shader_barycentric
 * 随 VK_KHR_fragment_shader_barycentric 启用，翻译入口按它打开
 * DXIL_SPV_OPTION_BARYCENTRIC_KHR（不放行时翻译库改发 AMD 的显式顶点参数扩展）。
 *
 * long_vector 取启用表的 longVector（内部逻辑设备随 VK_EXT_shader_long_vector
 * 启用，物理设备不报该扩展时收成假）；max_vector_components 在 long_vector 为真时
 * 取物理设备的 maxVectorComponents（PanVK 报 1024），为假时取 4（不启用长向量时
 * SPIR-V 的向量最多 4 个分量）。
 *
 * 两项采样数掩码取物理设备的属性，保留 VkSampleCountFlags 的数值原值：可写的
 * 多重采样存储图像只在存储图像与彩色图像的采样数覆盖相同时成立。
 *
 * denorm_behavior_independence 取 VkShaderFloatControlsIndependence 的数值原值，
 * 前端按数值比较：0 只 32 位、1 全部、2 互不影响。
 * required_subgroup_size_in_compute 回答 requiredSubgroupSizeStages 是否含计算
 * 阶段，PanVK 只报计算阶段。
 */
struct panvk_d3d12_shader_caps {
   bool shader_int64;
   bool shader_int16;
   bool shader_float16;
   bool shader_int8;
   bool storage_buffer_16bit_access;
   bool uniform_and_storage_buffer_16bit_access;
   bool storage_buffer_8bit_access;
   bool uniform_and_storage_buffer_8bit_access;
   bool shader_buffer_int64_atomics;
   bool shader_shared_int64_atomics;
   bool scalar_block_layout;
   bool uniform_buffer_standard_layout;
   bool shader_subgroup_extended_types;
   bool subgroup_size_control;
   bool compute_full_subgroups;
   bool shader_integer_dot_product;
   bool shader_demote_to_helper_invocation;
   bool compute_derivative_group_linear;
   bool compute_derivative_group_quads;
   bool shader_image_int64_atomics;
   bool shader_maximal_reconvergence;
   bool shader_quad_control;
   bool shader_storage_image_multisample;
   bool shader_draw_parameters;
   bool maintenance8;
   bool maintenance9;
   bool fragment_shader_barycentric;
   bool long_vector;
   uint32_t max_vector_components;
   uint32_t storage_image_sample_counts;
   uint32_t sampled_image_color_sample_counts;
   uint32_t min_subgroup_size;
   uint32_t max_subgroup_size;
   bool required_subgroup_size_in_compute;
   uint32_t subgroup_supported_stages;
   uint32_t subgroup_supported_operations;
   uint32_t denorm_behavior_independence;
   bool shader_denorm_preserve_float32;
   bool shader_denorm_flush_to_zero_float32;
};

/* 取内部逻辑设备的着色器能力。
 *
 * 用途：D3D12 前端判定着色器模型与挑选翻译选项时取一次（后端表的 shader_caps
 *       一项）。
 * 调用条件：逻辑设备已建好。只读设备的启用特性表与物理设备的属性，不加锁。
 * 返回：取到时返回真；device 或 out 为空时返回假并写一行原因（只写第一次），
 *       out 不改。 */
bool
panvk_d3d12_internal_shader_caps(struct panvk_device *device,
                                 struct panvk_d3d12_shader_caps *out);

#endif /* PANVK_D3D12_API_DEVICE_H */
