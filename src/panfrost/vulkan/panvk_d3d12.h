/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PVK-API
 *
 * D3D12 前端可以调用的 PanVK 函数。D3D12 前端与 PanVK 在同一份 DLL 里（模块
 * 文档 rk3588gpu-win/docs/d3d12/backend/static-link/），两侧之间仅用本头文件通信：前端不引用
 * PanVK 的内部头，PanVK 一侧的实现在 src/panfrost/vulkan/panvk_d3d12_*.c。
 *
 * 分节：一节对应一个模块文档，节内先写这一节的调用规则与约束，再写这一节声明的
 * 函数。各模块在自己的节里加函数，不加到别人的节里。当前有：
 *
 *   节                         文档号        实现文件
 *   设备                        D12-PVK-DEV   panvk_d3d12_device.c
 *   着色器能力                  D12-SM6       panvk_d3d12_device.c
 *   内存                        D12-MEM-INTOP panvk_d3d12_memory.c
 *   着色器                      D12-DXIL-HOOK panvk_d3d12_shader.c
 *                               D12-DXIL-LOWER
 *   着色器缓存                  D12-CACH      panvk_d3d12_shader_cache.c
 *   图形着色器                  D12-GSH-COMP  panvk_d3d12_gfx_shader.c
 *   管线                        D12-INTG-TOOL panvk_d3d12_shader.c
 *   绑定                        D12-BIND-HTAB panvk_d3d12_bind.c
 *                               D12-PVK-API
 *   队列                        D12-QUE-QUEUE panvk_d3d12_queue.c
 *                               D12-QUE-SUB
 *                               D12-QUE-TS
 *                               D12-PRES-FLIP
 *   命令                        D12-CMD-HOOK  panvk_d3d12_cmd.c
 *                                             panvk_d3d12_cmd_shader.c
 *   绘制                        D12-RT-PASS   panvk_d3d12_draw.c
 *                                             panvk_d3d12_draw_shader.c
 *                               D12-DRAW-DRAW
 *                               D12-DRAW-DYN
 *                               D12-RT-RSLV
 *                               D12-DRAW-TCOPY
 *                               D12-DRAW-TUCLR
 *                               D12-PVK-API
 *   纹理                        D12-TEX-INTOP panvk_d3d12_image.c
 *                               D12-TEX-TVIEW panvk_d3d12_view.c
 *                               D12-PVK-API
 *   呈现                        D12-PRES-DXGI panvk_d3d12_present.c
 *                               D12-PRES-FLIP panvk_d3d12_present_kit.c
 *   稀疏                        D12-TILE-RSVD panvk_d3d12_sparse.c
 *                               D12-TILE-MAP
 *   光线追踪                    D12-ADV-RT    panvk_d3d12_rt.c
 *   光追管线                    D12-ADV-RT    panvk_d3d12_rt_pipeline.c
 *
 * 全局规则（每一节都适用）：
 *
 * - 本头仅声明已经实现的函数。计划中的函数不加进来：声明了却没有实现，调用方在
 *   链接期才发现，而链接期的失败点离出错的地方很远。
 * - 调用方可以读 PanVK 对象的字段，以只读的方式使用对象。D3D12 前端写这些字段
 *   或改 PanVK 现有函数的行为，会使 Vulkan 驱动那一档随之改变，而 Vulkan 驱动
 *   的行为不变是这条链路的验收要求。需要改对象时，由 PanVK 一侧在这一节里加一个
 *   函数完成改动，前端不直接写字段。
 * - 函数名以 panvk_d3d12_internal_ 开头；参数与返回值一律用 PanVK 自己的类型，
 *   前端不再另立一套。
 * - VkResult 原样返回。折算成 HRESULT 是 D3D12 前端的事：内存不足折算成
 *   E_OUTOFMEMORY，其余折算成 E_FAIL，规则见文档 rk3588gpu-win/docs/d3d12/backend/device-mode/。
 *   队列的提交与拆除两项例外：设备丢失与超时分别折算成 DXGI_ERROR_DEVICE_REMOVED
 *   与 DXGI_ERROR_WAIT_TIMEOUT，见队列一节。
 * - 失败时 PanVK 一侧已经写出原因（对象、字段与取值）。调用方不重复写原因，仅写
 *   步名与返回码。
 * - 所有权：create 与 destroy 成对，谁建谁拆。把对象交出去之后由接收方拆，交出方
 *   此后不得再拆。
 * - 函数按调用方的线程调用，本头不引入加锁约定；需要加锁的函数在自己的注释里写。
 * - 实现在 Windows 档（PAN_WDDM）编出。本头不为此加条件编译：其它平台没有调用方。
 */

#ifndef PANVK_D3D12_H
#define PANVK_D3D12_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Vulkan 的句柄与枚举（VkResult、VkDeviceMemory、VkDescriptorSetLayout、
 * VkShaderStageFlagBits 等）。仅取类型，不引 PanVK 的内部头：本头要能单独
 * 包含，C 与 C++ 都能编译。 */
#include "vulkan/vulkan_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* PanVK 的对象与 panfrost 的内核设备。本头仅把它们装进指针与形参表里，不解引用，
 * 因此前置声明即可。 */
struct pan_kmod_dev;
struct nir_shader;
struct panvk_d3d12_queue;
struct panvk_device;
struct panvk_instance;
struct panvk_physical_device;
struct panvk_shader;
/* 一次提交的标记数据（lib/kmod/pan_wddm_markers.h）。仅按指针使用，本头不引
 * kmod 的内部头。 */
struct pan_wddm_submit_markers;
/* D3D12 前端着色器注释的段表与 sink（d3d12/d3d12_shader_comment.h）。仅按指针
 * 使用，定义在那一侧；本头不引它。 */
struct d3d12_shader_comment_pipeline;
struct d3d12_shader_comment_sink;
/* Vulkan 运行时的队列（PanVK GPU 队列的第一个成员）。仅按指针使用。 */
struct vk_queue;
/* Vulkan 运行时的特性表（vk_physical_device 的 supported_features、vk_device 的
 * enabled_features 都是这一类型）。仅按指针使用，不解引用。 */
struct vk_features;
/* Vulkan 运行时的序列化缓冲（util/blob.h，blob.c）。仅按指针使用，不解引用。 */
struct blob;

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
 * 限制：预留在逻辑设备的地址堆之外的部分裁掉不做，分配器仍可分配它们，运行时要求的
 *       留空在这一段上不生效；已分出去的地址（逻辑设备那一步里的分配）也照样留着。 */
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

/* ==========================================================================
 * 内存（D12-MEM-INTOP，文档 rk3588gpu-win/docs/d3d12/memory/memory-interop/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；本节的入口都在建设备之后、拆逻辑设备之前调用。运行时的堆
 *   分配由 pfnAllocateCb 建好，hAllocation 是它回的 D3DKMT 分配句柄，hResource
 *   是同一次分配的运行时堆资源句柄。打开入口收的是别的进程、另一种 API 建的
 *   分配：它按借来的分配导入，hResource 为空。
 * - size 取堆描述的规则（D12-MEM-HEAP）按 64 KiB 向上取整后的大小；va_alignment
 *   取堆描述的规则算出的 GPU 地址对齐（64 KiB 或 4 MiB）；vk_memory_properties
 *   取堆描述的规则算出的属性位，数值同 VkMemoryPropertyFlagBits：DEVICE_LOCAL
 *   0x1、HOST_VISIBLE 0x2、HOST_COHERENT 0x4。PanVK 取第一个包含这些位的内存类型。
 * - 缓冲建在内存对象的偏移上：offset 加 size 不超过内存对象的大小，对齐由调用方
 *   按缓冲描述的规则（D12-MEM-BUF）保证。缓冲的 GPU 地址等于内存对象的地址加
 *   offset。一个缓冲只绑一次，销毁之前不重绑。
 * - 映射与解除映射成对调用，一次映射整块。重复映射、映射计数与未映射的判定
 *   归 D3D12 前端，本节的入口不在内部记账。
 * - 只读：调用方不读内存对象与缓冲的字段，需要 GPU 地址时取导入入口与建缓冲
 *   入口回的 out_address。
 * - 失败时 PanVK 一侧按相反次序收回已经建好的部分。out_allocation_owned 回答
 *   运行时分配是否已经归 kmod：为真时 kmod 已经按资源句柄接管它，失败的收尾也
 *   由 PanVK 与 kmod 完成，调用方不得再调 pfnDeallocateCb；为假时分配仍在调用方
 *   手里，由调用方的 pfnDeallocateCb 收回。这个标志在入口处先置假，BO 导入成功
 *   之后置真，失败时保持实际状态。
 * ========================================================================== */

/* 由运行时的堆分配建 PanVK 内存对象。
 *
 * 用途：把一块运行时分配包成 D3D12 前端可用的 VkDeviceMemory。
 * 调用条件：逻辑设备已建好；h_allocation 与 size 非 0，va_alignment 是 2 的幂；
 *       out_memory 与 out_address 非空。h_rt_resource 是该分配的运行时堆资源
 *       句柄，owned 导入时传给 kmod。runtime_residency 为真时这块分配的驻留归
 *       D3D12 运行时（运行时建的堆、着色器可见描述符堆的内嵌堆）：BO 带
 *       PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY 导入，kmod 第一次映射时不驻留；为假时
 *       （驱动内部的堆）kmod 在第一次映射时驻留。out_allocation_owned 可以为
 *       NULL，非空时回答分配的管理权在哪里。
 * 返回：成功时 VK_SUCCESS，经 out_memory 交出内存对象、经 out_address 交出 GPU
 *       地址；参数不合法或找不到含有所要属性位的内存类型时
 *       VK_ERROR_INITIALIZATION_FAILED；内存对象建不成时
 *       VK_ERROR_OUT_OF_HOST_MEMORY，地址堆取不到范围、BO 导入失败或映射失败时
 *       VK_ERROR_OUT_OF_DEVICE_MEMORY。失败时 PanVK 一侧按相反次序收回已建好的
 *       部分。
 * 所有权：成功之后内存对象归调用方，用 panvk_d3d12_internal_memory_free 销毁；
 *       BO 归内存对象，最后一次放 BO 时 kmod 按 h_rt_resource 拆分配。
 *       *out_allocation_owned 为真时运行时分配已经归 kmod，失败之后也不得再由
 *       调用方 pfnDeallocateCb 收回；为假时分配仍归调用方。
 */
VkResult
panvk_d3d12_internal_memory_import(
   struct panvk_device *device, uint32_t h_allocation, void *h_rt_resource,
   uint64_t size, uint64_t va_alignment, uint32_t vk_memory_properties,
   bool runtime_residency, VkDeviceMemory *out_memory, uint64_t *out_address,
   bool *out_allocation_owned);

/* 按给定 GPU 地址导入：与上面一条只差地址由调用方给出。
 *
 * 用途：D3D12 运行时按 GPU 地址回放抓帧的堆与缓冲时，资源描述里的
 *       CreateAtVirtualAddress 非 0：对象要建在这个地址上。本入口把那一个地址交给
 *       PanVK 的地址分配器，地址落在建设备时预留的范围里就从预留池取，否则从主地址
 *       堆取（判定与两本账见 panvk_va_replay.h）。
 * 调用条件：与 panvk_d3d12_internal_memory_import 相同，另要求 address 非 0；
 *       size 是对象要占的字节数，地址与大小都要在逻辑设备的地址堆里。
 * 返回：与 panvk_d3d12_internal_memory_import 相同，另有两种失败：address 为 0 时
 *       （参数错误）返回 VK_ERROR_INITIALIZATION_FAILED，并写一行原因；address 非 0
 *       但 address 起 size 字节取不到（该设备的 VM 自行选择 GPU 地址、预留池里已占用、
 *       主地址堆里不空闲、跨过预留范围的边界）时返回
 *       VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS，并写一行原因（给定地址、大小与取不到
 *       的原因，同一原因只写第一次）。前端把后一种折成 E_INVALIDARG，由应用看到的是
 *       "这一个对象建不到给定地址"。
 * 所有权：与 panvk_d3d12_internal_memory_import 相同。 */
VkResult
panvk_d3d12_internal_memory_import_at(
   struct panvk_device *device, uint32_t h_allocation, void *h_rt_resource,
   uint64_t size, uint64_t address, uint64_t va_alignment,
   uint32_t vk_memory_properties, bool runtime_residency,
   VkDeviceMemory *out_memory, uint64_t *out_address,
   bool *out_allocation_owned);

/* 拆掉导入入口建的内存对象。
 *
 * 用途：解除映射、退回地址堆的范围、放 BO，最后销毁内存对象。
 * 调用条件：这块内存已经解除映射；device 或 memory 为空时什么也不做。
 * 所有权：销毁之后内存对象不再可用。 */
void
panvk_d3d12_internal_memory_free(struct panvk_device *device,
                                 VkDeviceMemory memory);

/* 映射整块内存。
 *
 * 用途：给 D3D12 前端的 pfnMapHeap 提供 CPU 指针。
 * 调用条件：device 与 memory 有效，out_ptr 非空；这块内存没有映射过。
 * 返回：成功时 VK_SUCCESS 并经 out_ptr 交出整块的 CPU 指针；参数为空时返回
 *       VK_ERROR_INITIALIZATION_FAILED；已经映射或映射调用失败时返回
 *       VK_ERROR_MEMORY_MAP_FAILED。
 * 所有权：不改所有权；指针在解除映射前有效。 */
VkResult
panvk_d3d12_internal_memory_map(struct panvk_device *device,
                                VkDeviceMemory memory, void **out_ptr);

/* 解除映射。
 *
 * 用途：回收映射整块内存时拿到的 CPU 指针。
 * 调用条件：device 与 memory 有效；这块内存已映射。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_memory_unmap(struct panvk_device *device,
                                  VkDeviceMemory memory);

/* 把内存对象背后的 BO 记为已让出。
 *
 * 用途：D3D12 前端直调运行时的 `pfnOfferAllocationsCb` 之后，kmod 这一侧同步 BO 的
 *       状态（丢整块 BO 的 CPU 映射、置已让出位、作废驻留记账）。VidMm 那一侧已经
 *       由核心层处理过，本入口不再经传输调一次内核。
 * 调用条件：逻辑设备与内存对象已建好；这块内存的映射计数为 0（前端在建堆对象
 *       这一侧已经判过）。
 * 返回：成功时 VK_SUCCESS，经 out_newly_offered 回答这次是不是刚刚从"没让出"变成
 *       "已让出"（本来就让出的回假，前端据此在核心层回调失败时回滚）；参数为空或
 *       BO 状态更新失败时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。已让出的 BO 在收回之前不能进提交，也不能再映射。 */
VkResult
panvk_d3d12_internal_memory_offer(struct panvk_device *device,
                                  VkDeviceMemory memory,
                                  bool *out_newly_offered);

/* 把内存对象背后的 BO 记为未让出。
 *
 * 用途：收回已经在运行时的核心层受理之后清 BO 的已让出位；不记 kmod 的 VM 分页
 *       点，D3D12 的收回栅栏属于运行时分页队列。
 * 调用条件：逻辑设备与内存对象已建好。
 * 返回：成功时 VK_SUCCESS（没让出就收回也算成功）；参数为空或 BO 状态更新失败时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。收回之后这块内存可以重新映射、进提交。 */
VkResult
panvk_d3d12_internal_memory_reclaim(struct panvk_device *device,
                                    VkDeviceMemory memory);

/* 把别的进程或另一种 API 建的分配按借来的分配导入。
 *
 * 用途：为 D3D12 的打开方（pfnOpenHeapAndResource）把运行时已经打开的分配包成
 *       PanVK 的内存对象。与导入入口的区别在所有权：分配归运行时或创建方，本进程
 *       只借用它的存储，不拆它。
 * 调用条件：逻辑设备已建好；h_allocation 与 size 非 0，va_alignment 是 2 的幂；
 *       out_memory 与 out_address 非空。no_mmap 为真时不给这块分配建立 CPU 映射
 *       （分配不是 CPU 可访问的，映射没有意义且要一次内核调用）。打开的堆由
 *       运行时驻留，BO 一律带 PAN_KMOD_BO_FLAG_RUNTIME_RESIDENCY 导入，kmod 第一次
 *       映射时不驻留。
 * 返回：成功时 VK_SUCCESS，经 out_memory 交出内存对象、经 out_address 交出 GPU
 *       地址；参数不合法或找不到含有所要属性位的内存类型时
 *       VK_ERROR_INITIALIZATION_FAILED；内存对象建不成时
 *       VK_ERROR_OUT_OF_HOST_MEMORY，地址堆取不到范围、BO 导入失败或映射失败时
 *       VK_ERROR_OUT_OF_DEVICE_MEMORY。失败时按相反次序收回已建好的部分。
 * 所有权：成功之后内存对象归调用方，用 panvk_d3d12_internal_memory_free 销毁；
 *       BO 借用（kmod 侧的 owned 为假），最后一次放 BO 只解除内核的锁，不调
 *       pfnDeallocateCb，也不释放分配的 GPU 地址区间——分配的收尾归创建方。
 *       分配始终不归本进程，因此本入口不回答分配管理权。 */
VkResult
panvk_d3d12_internal_memory_open(
   struct panvk_device *device, uint32_t h_allocation, uint64_t size,
   uint64_t va_alignment, uint32_t vk_memory_properties, bool no_mmap,
   VkDeviceMemory *out_memory, uint64_t *out_address);

/* 设内存对象背后 BO 在分配日志里的属主。
 *
 * 用途：D3D12 前端在运行时对象（堆、提交资源、描述符堆、查询堆、打开的资源）建成
 *       与销毁时，把这块分配记成属于那个对象（或清回 0）：分配日志的属主一栏于是
 *       显示资源，不在是 0。
 * 调用条件：逻辑设备与内存对象已建好；owner 为 0（不再属于哪个资源）或运行时
 *       私有内存里那个对象的地址。要在对象销毁之前、放掉内存对象之前调用。
 * 返回：无。参数为空或内存对象没有 BO 时写一行原因后什么都不做；属主没有变化时
 *       kmod 不出事件。
 * 所有权：不改所有权，也不改 Usage、Offset 与 Size。
 */
void
panvk_d3d12_internal_memory_set_log_owner(struct panvk_device *device,
                                          VkDeviceMemory memory,
                                          uint64_t owner);

/* 在内存对象的偏移上建一个缓冲。
 *
 * 用途：为 D3D12 前端的提交缓冲与放置缓冲提供 PanVK 的 VkBuffer。
 * 调用条件：逻辑设备与内存对象已建好；offset 与 size 满足缓冲描述的规则
 *       （D12-MEM-BUF）：size 按 64 KiB 向上取整、非 0，offset 按 64 KiB 对齐，
 *       offset 加 size 不超过内存对象的大小；out_buffer 与 out_address 非空。
 * 返回：成功时 VK_SUCCESS，经 out_buffer 交出缓冲、经 out_address 交出缓冲的
 *       GPU 地址（内存对象的地址加 offset）；参数为空或 offset 加 size 超过内存
 *       对象时 VK_ERROR_INITIALIZATION_FAILED；size 超过 PANVK_MAX_BUFFER_SIZE
 *       （UINT32_MAX）时 VK_ERROR_OUT_OF_DEVICE_MEMORY；建缓冲失败时返回它的
 *       VkResult。绑定失败时 PanVK 一侧先销毁已经建好的缓冲。
 * 所有权：成功之后缓冲归调用方，用 panvk_d3d12_internal_buffer_destroy 销毁；
 *       缓冲引用内存对象的存储，销毁缓冲不改变内存对象。
 */
VkResult
panvk_d3d12_internal_buffer_create(struct panvk_device *device,
                                   VkDeviceMemory memory, uint64_t offset,
                                   uint64_t size, VkBuffer *out_buffer,
                                   uint64_t *out_address);

/* 拆掉建缓冲入口建出来的缓冲。
 *
 * 用途：销毁缓冲对象，不改变它绑定的内存对象。
 * 调用条件：device 或 buffer 为空时什么也不做。
 * 所有权：销毁之后缓冲不再可用。 */
void
panvk_d3d12_internal_buffer_destroy(struct panvk_device *device,
                                    VkBuffer buffer);

/* ==========================================================================
 * 着色器（D12-DXIL-HOOK，文档 rk3588gpu-win/docs/d3d12/shaders/compile-hook/；
 *       D12-DXIL-LOWER，文档 rk3588gpu-win/docs/d3d12/shaders/resource-lowering/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；本节的入口（建布局、拆布局、编译、销毁着色器）都在建设备
 *   之后、拆逻辑设备之前调用。布局与着色器对象都要先于逻辑设备收回。
 * - 输入是 SPIR-V：spirv 指向 spirv_size 字节的码流，长度是 4 的倍数，首字是
 *   SPIR-V 的魔数。D3D12 前端的 DXIL 先经翻译库译成 SPIR-V 再进这里。
 * - entry_point 是 SPIR-V 模块里的入口名。翻译库发出的码流一律写成 main
 *   （dxil_converter.cpp 的 emit_entry_point），与 DXIL 的入口名无关：后者经
 *   翻译入口报"编译后的入口名"，用在日志与管线状态里。
 * - 当前只支持计算阶段（VK_SHADER_STAGE_COMPUTE_BIT）。其余阶段返回
 *   VK_ERROR_INITIALIZATION_FAILED 并写一行原因。
 * - 越界行为固定：存储缓冲与统一缓冲按 robustBufferAccess、图像按
 *   robustImageAccess 编译（D3D12 的越界读写不产生设备丢失），调用方不选择。
 * - binding_layouts 是本节的四套描述符集布局，在同一逻辑设备上建出：第 0 套
 *   0 号绑定是 CBV/SRV/UAV 堆（可变类型），第 1 套 0 号绑定是采样器堆，第 2 套
 *   0 号绑定是与堆同下标的辅助数组（一个 SSBO），第 3 套是当前根签名的静态采样
 *   器集合（2032 个绑定，绑定 i 是 1 个采样器，着色器把第 i 个静态采样器映射到
 *   绑定 i）。前两套带 UPDATE_AFTER_BIND、PARTIALLY_BOUND 与
 *   VARIABLE_DESCRIPTOR_COUNT；辅助数组与静态采样器那两套不带标志。
 * - 四套布局由建绑定布局入口建出、由拆绑定布局入口收回；编译入口只读它们。
 *   布局要在拆逻辑设备之前收回。
 * - 推送常量按一条范围交给编译器：阶段即 stage、偏移 0、长度
 *   push_constant_size 字节；为 0 表示没有推送常量。
 * - 只读：调用方不读着色器对象的字段，二进制长度、工作组大小与共享内存
 *   字节数取 out_info。
 * ========================================================================== */

/* 四套描述符集布局的句柄。编译入口按这个次序用：第 0 套是 CBV/SRV/UAV 堆，
 * 第 1 套是采样器堆，第 2 套是与堆同下标的辅助数组（一个 SSBO），第 3 套是当前
 * 根签名的静态采样器集合（2032 个绑定，绑定 i 是根签名里第 i 个静态采样器）。
 * 四套在同一逻辑设备上建出。 */
#define PANVK_D3D12_BINDING_LAYOUT_COUNT 4

/* 第 3 套（静态采样器集合）的绑定个数。它必须等于根签名的静态采样器上限
 * （src/panfrost/d3d12/d3d12_root_signature.h 的 D3D12_RSIG_MAX_STATIC_SAMPLERS）：
 * 绑定号就是静态采样器在根签名里的序号。两者相等由 d3d12_shader_panvk.c 的
 * static_assert 在编译期核对；本头不包含前端的头。 */
#define PANVK_D3D12_STATIC_SAMPLER_BINDINGS 2032u

struct panvk_d3d12_binding_layouts {
   VkDescriptorSetLayout set_layouts[PANVK_D3D12_BINDING_LAYOUT_COUNT];
};

/* 四个句柄是否都已建出。binding_layouts 为空时回假。计算与图形两个编译入口都
 * 先用它核对：编译时按四套布局算描述符集的信息，缺一套就会读到空指针。 */
bool
panvk_d3d12_binding_layouts_ready(
   const struct panvk_d3d12_binding_layouts *binding_layouts);

/* 建四套描述符集布局。
 *
 * 用途：为 D3D12 的着色器准备资源绑定的四套布局（第 0 套是 CBV/SRV/UAV 堆，
 *       可变类型、个数 1,000,000；第 1 套是采样器堆、个数 4080；第 2 套是与堆
 *       同下标的辅助数组，一个 SSBO；第 3 套是静态采样器集合，2032 个绑定、
 *       每个绑定 1 个采样器）。建之前经设备的
 *       GetDescriptorSetLayoutSupport 核对每一套。
 * 调用条件：逻辑设备已建好；out_layouts 非空。
 * 返回：成功时 VK_SUCCESS 并填好四个句柄；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED；PanVK 不支持其中一套时
 *       VK_ERROR_INITIALIZATION_FAILED，并写一行原因（套号、类型与个数）；
 *       建布局失败时返回它的 VkResult。失败时不留下句柄：已建出的套在这里
 *       按相反次序收回。
 * 所有权：成功之后四套归调用方，用 panvk_d3d12_internal_binding_layouts_destroy
 *       销毁；销毁要在拆逻辑设备之前。 */
VkResult
panvk_d3d12_internal_binding_layouts_create(
   struct panvk_device *device, struct panvk_d3d12_binding_layouts *out_layouts);

/* 销毁四套描述符集布局。
 *
 * 用途：收回建绑定布局入口建出的四个布局。
 * 调用条件：这四套布局不再被任何管线状态或描述符集引用；device 或 layouts
 *       为空时什么也不做。
 * 所有权：销毁之后四个句柄不再可用；本入口把结构里的句柄清成
 *       VK_NULL_HANDLE，重复销毁不会有第二次效果。 */
void
panvk_d3d12_internal_binding_layouts_destroy(
   struct panvk_device *device, struct panvk_d3d12_binding_layouts *layouts);

/* 编译产物里调用方要用的量。二进制字节数码流本身在着色器对象里，这里只给出
 * 长度；workgroup_x/y/z 是 SPIR-V 声明的工作组大小（计算阶段）；shared_size
 * 是共享内存（workgroup 变量）的字节数。空程序（一条指令也没有）的
 * binary_size 是 0：mesa 的 Valhall 打包器让空程序保持零字节，PanVK 这时不上传
 * 代码块。 */
struct panvk_d3d12_shader_info {
   uint32_t binary_size;
   uint32_t workgroup_x;
   uint32_t workgroup_y;
   uint32_t workgroup_z;
   uint32_t shared_size;
};

/* 把 SPIR-V 编译成 PanVK 着色器对象（Mali 二进制已上传到 GPU 内存）。
 *
 * 用途：为 D3D12 前端的计算着色器提供编译入口。
 * 调用条件：逻辑设备已建好；device、spirv、entry_point、binding_layouts、
 *       out_shader 与 out_info 非空，binding_layouts 里的四个句柄都已建出；
 *       stage 为 VK_SHADER_STAGE_COMPUTE_BIT；spirv_size 是不小于 20 的 4 的
 *       倍数且首字为 SPIR-V 魔数。
 * 返回：成功时 VK_SUCCESS，经 out_shader 交出着色器对象、经 out_info 交出
 *       上面五个量；参数或码流头不合法时 VK_ERROR_INITIALIZATION_FAILED；码流
 *       声明了内部逻辑设备未启用的能力时 VK_ERROR_FEATURE_NOT_PRESENT；SPIR-V 译成
 *       NIR 失败时 VK_ERROR_UNKNOWN；编译失败时返回编译器的 VkResult。
 *       失败时 PanVK 一侧已写一行原因（对象、字段与取值），对象没有交出去。
 * 所有权：成功之后着色器对象归调用方，用 panvk_d3d12_internal_shader_destroy
 *       销毁；spirv 码流与四套布局只读，返回之后调用方即可释放码流。 */
VkResult
panvk_d3d12_internal_shader_compile(
   struct panvk_device *device, VkShaderStageFlagBits stage,
   const void *spirv, size_t spirv_size, const char *entry_point,
   const struct panvk_d3d12_binding_layouts *binding_layouts,
   uint32_t push_constant_size, struct panvk_shader **out_shader,
   struct panvk_d3d12_shader_info *out_info);

/* 销毁编译入口建出来的着色器对象。
 *
 * 用途：释放着色器对象连同它占的 GPU 内存。
 * 调用条件：device 或 shader 为空时什么也不做；着色器不再被任何提交引用。
 * 所有权：销毁之后着色器对象不再可用。 */
void
panvk_d3d12_internal_shader_destroy(struct panvk_device *device,
                                    struct panvk_shader *shader);

/* 两个编译入口（计算与图形）共用的越界口径：存储缓冲与统一缓冲按
 * robustBufferAccess、图像按 robustImageAccess，顶点属性按关闭，空描述符按
 * well-defined。返回静态对象的指针，调用方只读。 */
struct vk_pipeline_robustness_state;
const struct vk_pipeline_robustness_state *
panvk_d3d12_shader_robustness(void);

/* 两个编译入口共用的前半段：把一段 SPIR-V 译成预处理过的 NIR。
 *
 * 用途：调 panvk_d3d12_shader_spirv_to_nir_raw（码流头检查（长度不小于 20、是 4
 *       的倍数、首字是 SPIR-V 魔数）、码流声明的 OpCapability 逐条与内部逻辑设备
 *       启用的 SPIR-V 能力核对（特性与扩展取 device->vk 的 enabled 两表，属性与
 *       核心版本仍取物理设备；生成函数与 vk_spirv_to_nir 用的相同）、按 stage 取
 *       设备的 NIR 与 SPIR-V 选项（越界口径取 panvk_d3d12_shader_robustness）、
 *       vk_spirv_to_nir（关掉调试版的中断）与降级回调），再对它交出的 NIR 调一次
 *       设备的 preprocess_nir。设备登记了降级回调（下面的
 *       panvk_d3d12_shader_nir_lowering_register）时，能力核对另放行
 *       SparseResidency 与 MinLod，回调在 vk_spirv_to_nir 与 preprocess_nir 之间
 *       调用；没有登记时与没有这一项时逐条相同。
 * 调用条件：device 非空且逻辑设备已建好；spirv 与 entry_point 非空；stage 是
 *       单个阶段位；out_nir 非空。spec_info 是交给 vk_spirv_to_nir 的特化信息，
 *       可以为空（空与没有这个参数时逐条相同；码流里没有对应常量的表项被忽略）。
 * 返回：成功时 VK_SUCCESS，经 out_nir 交出 NIR；码流头不合法时
 *       VK_ERROR_INITIALIZATION_FAILED；码流声明了内部逻辑设备未启用的能力时
 *       VK_ERROR_FEATURE_NOT_PRESENT；译成 NIR 失败（含入口名不在码流里）时
 *       VK_ERROR_UNKNOWN；能力视图分配失败时 VK_ERROR_OUT_OF_HOST_MEMORY。失败时已写一行原因（阶段、长度、首字、能力名或
 *       入口名），*out_nir 为空。
 * 所有权：交出的 NIR 归调用方，交给编译回调（它无论成败都消耗 NIR）或用
 *       ralloc_free 释放。 */
VkResult
panvk_d3d12_shader_spirv_to_nir(struct panvk_device *device,
                                VkShaderStageFlagBits stage,
                                const void *spirv, size_t spirv_size,
                                const char *entry_point,
                                const VkSpecializationInfo *spec_info,
                                struct nir_shader **out_nir);

/* 同一个前半段，到降级回调为止，不做预处理。
 *
 * 用途：给取到 NIR 之后自己预处理的调用方用：光追管线一节
 *       （panvk_d3d12_rt_pipeline.c）把每个光追阶段的 SPIR-V 译成 NIR 之后经
 *       VkPipelineShaderStageNirCreateInfoMESA 交给 PanVK 建光追管线，PanVK 的
 *       光追管线在取到阶段 NIR 之后自己调 preprocess_nir（panvk_vX_shader.c 的
 *       panvk_per_arch(rt_stage_to_nir)）。这里再预处理的会让同一段 NIR 处理两次，
 *       因此这一段只做到降级回调：码流头检查、能力核对、vk_spirv_to_nir 与降级
 *       回调与上面的入口逐条相同（回调在 vk_spirv_to_nir 之后调用，平铺资源层级 2
 *       的降级因此同样生效），之后的 preprocess_nir 不调。
 * 调用条件与返回：与 panvk_d3d12_shader_spirv_to_nir 相同（失败时同样写一行
 *       原因、*out_nir 为空）；stage 可以是六个光追阶段中的任一个。
 * 所有权：交出的 NIR 归调用方，交给预处理的调用方用 ralloc_free 释放。 */
VkResult
panvk_d3d12_shader_spirv_to_nir_raw(struct panvk_device *device,
                                    VkShaderStageFlagBits stage,
                                    const void *spirv, size_t spirv_size,
                                    const char *entry_point,
                                    const VkSpecializationInfo *spec_info,
                                    struct nir_shader **out_nir);

/* 平铺资源层级 2 的着色器降级回调（文档 rk3588gpu-win/docs/d3d12/tiled/tier2/）。
 *
 * 参数：nir 是 vk_spirv_to_nir 刚交出、还没有经过 preprocess_nir 的 NIR，回调就地
 *       改写；ssbo_addr_format 是这次 spirv_to_nir 用的 SSBO 地址格式
 *       （nir_address_format 的取值），回调按它建辅助数组 SSBO 的描述符下标与加载。
 * 返回：改动了 NIR 时回真。回调不得失败：无法确定的访问由它自己按保守的结果改写。
 * 前端的实现是 d3d12_nir_lower_tiled（../d3d12/d3d12_nir_lower_tiled.h）。 */
typedef bool (*panvk_d3d12_nir_lower_fn)(struct nir_shader *nir,
                                         uint32_t ssbo_addr_format);

/* 为一台内部逻辑设备登记降级回调。
 *
 * 用途：前端声明它会把带状态返回的读（SPIR-V 的 SparseResidency）与逐采样钳制
 *       （MinLod）降级掉。登记之后，这台设备上的 panvk_d3d12_shader_spirv_to_nir
 *       （计算与图形两个编译入口共用）在能力核对时放行 SparseResidency（41）与
 *       MinLod（42），并在 vk_spirv_to_nir 之后、preprocess_nir 之前调用回调；没有
 *       登记的设备照旧按内部逻辑设备启用的能力拒绝这两项。Vulkan 驱动那一档不经过
 *       这里，Vulkan 应用的能力集不变。
 * 调用条件：device 与 fn 非空，逻辑设备已建好。同一台设备再登记一次时换成新的回调。
 * 返回：成功 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED，分配登记项失败时
 *       VK_ERROR_OUT_OF_HOST_MEMORY，都已写一行原因（设备、字段与取值）。
 * 生命周期：登记表按设备指针记，用一把进程内的锁保护；拆逻辑设备之前必须调
 *       panvk_d3d12_shader_nir_lowering_unregister，表里不留指向已拆设备的项（之后
 *       在同一地址建出的设备不会继承登记）。 */
VkResult
panvk_d3d12_shader_nir_lowering_register(struct panvk_device *device,
                                         panvk_d3d12_nir_lower_fn fn);

/* 撤销一台设备的降级回调登记。device 为空或没有登记时什么也不做。撤销之后这台设备
 * 的编译照旧拒绝 SparseResidency 与 MinLod。与编译并发时，已在编译中的那一次仍用
 * 它开头取到的回调（回调是前端的函数，不随设备拆除失效）。 */
void
panvk_d3d12_shader_nir_lowering_unregister(struct panvk_device *device);

/* ==========================================================================
 * 图形着色器（D12-GSH-COMP，文档 rk3588gpu-win/docs/d3d12/gfx-shaders/stage-compile/；
 *            D12-GTS-TESS，外壳与域两段的编译；
 *            D12-DXIL-HOOK，文档 rk3588gpu-win/docs/d3d12/shaders/compile-hook/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；本节两个入口（编译与销毁）都在建设备之后、拆逻辑设备
 *   之前调用。五段着色器对象都要先于逻辑设备收回。
 * - 输入是 SPIR-V：每份码流的长度规则与"着色器"一节相同（4 的倍数、首字是
 *   SPIR-V 的魔数、不小于 20 字节）。顶点段必须有；外壳段与域段由各自的
 *   entry_point 是否为空选择（两段成对：都给或都不给），几何段由
 *   geometry_entry_point 是否为空选择，片元段由 fragment_entry_point 是否为空
 *   选择。为空的一段表示这条管线没有该阶段，此时它的 spirv 必须为空、
 *   spirv_size 必须为 0。外壳与域两段可以为空（细分只在 D3D12 的外壳与域同时
 *   存在时启用），几何段可以为空（Vulkan 允许没有几何着色器的图形管线），片元
 *   段也可以为空（Vulkan 允许只有顶点段的图形管线）；片元段为空而 state 打开了
 *   深度范围测试时（state->depth_bounds 为真），本入口补一份只有序言的空片元
 *   着色器，摘要的 has_fragment 为真。
 * - 只给外壳段或只给域段（另一半为空）时本入口写一行原因（阶段与入口名）回
 *   VK_ERROR_INITIALIZATION_FAILED，不调 PanVK：D3D12 只在外壳与域同时存在时
 *   启用细分，只出现一段的管线不交进来。
 * - 外壳与域两段非空时设备必须启用了 tessellationShader；几何段非空时必须启用
 *   geometryShader（device->vk.enabled_features 的同名项）；没有启用时本入口
 *   写一行原因（阶段、入口名、字段与取值）回 VK_ERROR_FEATURE_NOT_PRESENT，
 *   不调 PanVK。
 * - entry_point 与"着色器"一节相同：SPIR-V 模块里的入口名，翻译库发出的码流
 *   一律是 main。
 * - 给出的各段在同一个编译调用里链接：按 Vulkan 的阶段次序顶点、外壳、域、
 *   几何、片元排列，给出的各段都带 VK_SHADER_CREATE_LINK_STAGE_BIT_EXT。链接
 *   由 PanVK 的编译回调在同一次调用里完成（外壳与域的执行模式在同一次编译里
 *   取并集，片元段的插值方式回填给顶点段），本入口不另做一遍。只有顶点段时
 *   不着链接位，与一段着色器的编译相同。
 * - 外壳与域两段给出时编译状态的拓扑必须是 VK_PRIMITIVE_TOPOLOGY_PATCH_LIST
 *   （D3D12 的补丁拓扑），两段都为空时只在未细分的补丁用法下可以是它；拓扑的接受范围见
 *   panvk_d3d12_gfx_state 的说明。外壳段译成 NIR 之后 tcs_vertices_out 为 0 时
 *   本入口改为 1 并写一行详细档日志（Vulkan 的 OutputVertices 大于 0；外壳输出
 *   0 个控制点时按 1 个编，控制点阶段不写输出）。
 * - 编译所需的状态子集是下面的 struct panvk_d3d12_gfx_state 加调用参数
 *   view_mask。PanVK 编译图形各段时只读渲染通道状态的视图掩码与颜色附件个数、
 *   多重采样状态的 sample_shading_enable 与 rasterization_samples 两项；视图
 *   掩码取参数（0 表示单视图，逐条不变），sample_shading_enable 恒为假
 *   （D3D12 没有 Vulkan 的 sampleShadingEnable 开关），颜色附件个数与
 *   rasterization_samples 由本入口按渲染目标格式与强制采样数填（用途见下面
 *   forced_sample_count 一项）。零值不表示片元段不按采样编：像素着色器读
 *   SV_SampleIndex 或按采样插值时，
 *   spirv_to_nir 自己置 uses_sample_shading，零值状态只是少了 PanVK 的那一次
 *   额外置位。因此本入口按视图掩码、颜色附件个数与强制采样数构造这份状态，
 *   一并交给编译器；结构里的拓扑、渲染目标格式、采样数与 alpha 转覆盖只做
 *   合法性检查，不改变编出的二进制（查询结论见模块文档），唯一的例外是
 *   forced_sample_count 一项的加宽；wireframe 只决定
 *   顶点段多不多编一份软件变体，不改变硬件变体。
 * - 启用特性传设备的启用特性表（&device->vk.enabled_features）：这是建内部
 *   逻辑设备时按物理设备报告取的交集（一百零六项，见
 *   panvk_d3d12_internal_enabled_features），绘制读的 dev->vk.enabled_features
 *   也是这一份，编译与绘制按同一口径；PanVK 按特性编进的降低（片元段的裁剪与
 *   剔除距离检查等）因此生效。几何段非空而设备没有启用 geometryShader、外壳与
 *   域两段非空而设备没有启用 tessellationShader 时按上面的规则拒绝。
 * - 越界行为固定：存储缓冲与统一缓冲按 robustBufferAccess、图像按
 *   robustImageAccess 编译；顶点属性越界不在着色器编译里处理，归输入布局
 *   （D12-GSH-INPUT）。
 * - binding_layouts 与"着色器"一节相同：四套描述符集布局，在同一逻辑设备上
 *   建出，本入口只读。推送常量按一段范围交给各段：偏移 0、长度
 *   push_constant_size，阶段各自不同；为 0 表示没有推送常量。
 * - 流输出表（参数 xfb）由前端按寄存器与源阶段的输出签名换算好交来，本入口只把它
 *   交给 panvk_d3d12_xfb_apply 换成 NIR 的流输出信息，不读表里的各项。表非空而项
 *   全部引用源阶段未写的输出时效果等于没有流输出：摘要的 stream_output_items 为 0。
 *   没有流输出表时本入口的行为与没有这个参数时逐条相同。
 * - 只读：调用方不读五段着色器对象的字段。二进制长度、共享内存字节数、顶点段
 *   是否写点大小、两个阶段是否写内存、顶点段是否多编了软件变体、编译所用的启用
 *   特性里写内存的一项、流输出表项数，以及片元段的五项摘要都取 out_info。外壳、
 *   域与几何段不另给摘要。
 * ========================================================================== */

/* 一次图形编译最多接受的渲染目标个数，与 D3D12 的渲染目标上限相同。 */
#define PANVK_D3D12_GFX_RENDER_TARGET_COUNT 8

/* 图形两段的编译状态子集。字段取 D3D12 图形管线状态里翻译成 Vulkan 后与编译
 * 有关的部分：
 *
 * - topology 是具体的 Vulkan 拓扑。点列表、线列表、线带、三角形列表、三角形带
 *   与三角形扇被接受（没有外壳与域两段的编译），补片列表 VK_PRIMITIVE_TOPOLOGY_
 *   PATCH_LIST 在外壳与域两段都给出时接受；没有这两段时只在两种未细分的补丁用法
 *   下接受（D3D11.3 功能规范 11.8.1.1～11.8.1.2）：几何段以补丁为输入
 *   （geometry_input_patch_vertices 非 0），或没有几何段而带流输出表。带邻接的
 *   拓扑不接受。
 * - geometry_input_patch_vertices 是几何段输入补丁的控制点数（1～32），几何段的
 *   输入不是补丁时为 0。SPIR-V 的几何段没有补丁输入的执行模式：翻译库对补丁输入
 *   的几何段不写输入图元的执行模式，spirv_to_nir 之后 info.gs.vertices_in 为 0；
 *   本入口据这一项把它改成 MESA_PRIM_PATCHES 与控制点数，PanVK 的几何模拟按它
 *   每个图元取这么多个顶点。非 0 而没有几何段、几何段带输入图元的执行模式，或为
 *   0 而几何段没有输入图元时按参数不合法拒绝。
 * - render_target_formats 的 0 到 render_target_count-1 项是本次管线绑定的渲染
 *   目标格式；VK_FORMAT_UNDEFINED 表示空附件（D3D12 的 RTVFormats 为 UNKNOWN、
 *   格式不能作颜色附件，或管线没有像素着色器），Vulkan 允许这样的附件
 *   （VkPipelineRenderingCreateInfo），未用到的项不读。
 * - rasterization_samples 只接受 1、2、4、8、16；alpha_to_coverage_enable 取
 *   D3D12 混合描述的 AlphaToCoverageEnable。
 * - wireframe 是光栅化描述的填充模式为线框（FillMode 为 WIREFRAME）。D3D12 的
 *   填充模式在管线状态里是静态的，每个管线状态各编一份顶点段，因此只有线框时
 *   顶点段才为多边形模式多编软件变体（绘制时线框经多边形模式几何着色器画出，
 *   派发链第一步是软件顶点段）；实心时不编，设备打开 fillModeNonSolid 也一样。
 * - layer 是 D3D12 视图实例化逐视图展开的一份要写的渲染目标数组层号：非 0 时最后
 *   一个光栅化前的阶段（有几何段时是几何段，否则有域段时是域段，否则顶点段）把
 *   Layer 输出写成它，见 panvk_d3d12_fixed_layer_apply；0 表示不改，编译与没有这一
 *   项时逐条相同。
 * - forced_sample_count 是 D3D12 图形管线状态的强制采样数（0、1、4、8、16，
 *   前端按 D3D12 的规则校验过）。大于 1 且 render_target_formats 里有一个以上
 *   非空格式时，片元段编译成"写渲染目标用的覆盖掩码非零则全 1"的变体：帧缓冲
 *   描述符这时 sample_count 为 1、sample_pattern 为 N 采样图样，单采样目标只在
 *   覆盖掩码的第 0 号采样位被置上时写入。本入口把这一项与颜色附件个数交给
 *   PanVK 的编译路径（见 panvk_d3d12_gfx_shader.c），由它在片元段的
 *   pan_compile_inputs::widen_fs_coverage 上生效；交出去的状态里附件信息标成
 *   无效（MESA_VK_RP_ATTACHMENT_INFO_INVALID）作为判别位，原生 Vulkan 的管线
 *   不会带上它，多重采样管线因此不加宽。取值 0 与 1 时不加宽，编出的
 *   程序与没有这一项时逐条相同。
 *
 * 光栅化描述只有填充模式一项参与图形两段的编译。深度模板描述参与编译的只有深度
 * 范围测试三项：是否打开且带深度附件、深度写是否打开、DSV 的格式号（序言与提前
 * 深度测试的取舍见下面的字段说明与 panvk_d3d12_depth_bounds_apply）；其余字段不读。 */
struct panvk_d3d12_gfx_state {
   VkPrimitiveTopology topology;
   uint32_t render_target_count;
   VkFormat render_target_formats[PANVK_D3D12_GFX_RENDER_TARGET_COUNT];
   VkSampleCountFlagBits rasterization_samples;
   bool alpha_to_coverage_enable;
   bool wireframe;
   uint32_t layer;
   uint32_t geometry_input_patch_vertices;
   uint32_t forced_sample_count;
   /* rk3588gpu-win：深度范围测试。depth_bounds 为真表示图形管线状态打开了
    * DepthBoundsTestEnable 且有深度附件（depth_format 不是 UNKNOWN）。为真时编译
    * 入口给片元段加序言：经不带 InputAttachmentIndex 的深度输入附件读当前深度，
    * 不在 [min, max] 内的样本丢弃；这条管线没有像素着色器时补一份只有序言的空
    * 片元着色器。depth_write_enable 是管线状态的深度写入（DepthEnable 与
    * DepthWriteMask 的 ALL 位都为真）：为真且片元段声明了提前深度测试时，序言要
    * 读本片元写之前的已存深度，变体因此去掉提前深度测试。depth_format 是 DSV 的
    * D3D12 格式号（DXGI_FORMAT 的原值），只用于核对有没有深度附件。
    * 三个字段为假与 0 时编译路径与没有它们时逐条相同。 */
   bool depth_bounds;
   bool depth_write_enable;
   uint32_t depth_format;
};

/* 让最后一个光栅化前的阶段写定值的层号（D3D12 视图实例化的逐视图展开）。
 *
 * 用途：单视图编译的一份着色器画进视图实例化位置给定的数组层。
 * 调用条件：nir 是 spirv_to_nir 与预处理之后的顶点、域（细分求值）或几何段；
 *       layer 为 0 时什么也不做。
 * 做法：新建一个 Layer 输出变量（位置 VARYING_SLOT_LAYER）；顶点与域段在程序末尾、
 *       几何段在每条 emit_vertex 之前把它写成 layer。着色器自己已写 Layer 时（视图
 *       实例化层级 1 不允许 [参考: ext-src/DirectX-Specs/d3d/ViewInstancing.md:487]）
 *       不改程序，写一行原因。
 * 返回：阶段是顶点、域或几何段（或 layer 为 0）时为真；阶段不对时写一行原因、回假，
 *       程序不改。 */
bool panvk_d3d12_fixed_layer_apply(struct nir_shader *nir, uint32_t layer);

/* 流输出表的一项的目标。取值与 D3D12 前端规则头的 enum d3d12_so_target 逐项相同：
 * 前端按自己的规则头换算好目标与槽再填表，本头只按这些取值换 NIR 的槽。两侧不共用
 * 头文件：前端不引 PanVK 的内部头（本头开头的全局规则）。 */
enum panvk_d3d12_xfb_target {
   PANVK_D3D12_XFB_TARGET_GENERIC = 0,
   PANVK_D3D12_XFB_TARGET_POSITION,
   PANVK_D3D12_XFB_TARGET_CLIP_DISTANCE,
   PANVK_D3D12_XFB_TARGET_CULL_DISTANCE,
   PANVK_D3D12_XFB_TARGET_LAYER,
   PANVK_D3D12_XFB_TARGET_VIEWPORT,
   PANVK_D3D12_XFB_TARGET_PRIMITIVE_ID,
};

/* 流输出表的流号与缓冲槽个数。nir_xfb_info.h 的 NIR_MAX_XFB_STREAMS 与
 * NIR_MAX_XFB_BUFFERS 都是 4，编译时由实现文件核对。 */
#define PANVK_D3D12_XFB_MAX_STREAMS 4
#define PANVK_D3D12_XFB_MAX_BUFFERS 4

/* 流输出表的最大项数：四条流各 128 个分量，一项至少占一个分量，同一分量在一条流
 * 内不能写两次（D3D12 的 D3D12_SO_STREAM_COUNT 与 D3D12_SO_OUTPUT_COMPONENT_COUNT）。 */
#define PANVK_D3D12_XFB_MAX_ITEMS 512

/* 流输出表的一项，由前端按寄存器与源阶段的输出签名换算好交来：
 *
 * - offset 是写到该缓冲的字节偏移，从缓冲起点算，含间隔条目占的宽度；
 * - index 是普通输出的位置号（几何段的第 1～3 条流已加该流的行偏移），或裁剪与
 *   剔除距离在合并数组里的下标（剔除排在裁剪之后，即裁剪个数加第几个剔除），其余
 *   目标记 0；
 * - buffer 与 stream 是缓冲槽与流号，取值 0～3；
 * - target 是目标，取值见 enum panvk_d3d12_xfb_target；
 * - first_component 与 count 是槽内第一个分量与分量个数（1～4）。位置、层号、
 *   视口号与图元号的项按固定槽，层号等三个标量系统值的分量个数为 1。
 *
 * 字段与前端规则头的 struct d3d12_so_plan_item 逐字段对应，转接在前端做。 */
struct panvk_d3d12_xfb_item {
   uint32_t offset;
   uint16_t index;
   uint8_t buffer;
   uint8_t stream;
   enum panvk_d3d12_xfb_target target;
   uint8_t first_component;
   uint8_t count;
};

/* 流输出表。count 是项数，strides 是四个缓冲的步长（按字节，未用到的槽为 0），
 * clip_count 与 cull_count 是源阶段声明的裁剪与剔除距离个数，供本头核对 NIR 的两个
 * 数组大小。表由调用方提供，本头不分配。 */
struct panvk_d3d12_xfb_plan {
   unsigned count;
   struct panvk_d3d12_xfb_item items[PANVK_D3D12_XFB_MAX_ITEMS];
   uint32_t strides[PANVK_D3D12_XFB_MAX_BUFFERS];
   unsigned clip_count;
   unsigned cull_count;
};

/* 按流输出表在 NIR 上建 nir_xfb_info，挂在 nir->xfb_info 上（ralloc 挂在 nir 上，
 * 与 nir_shader_gather_xfb_info 相同的所有权），并置 info.has_transform_feedback_varyings。
 *
 * 用途：图形编译入口在译成 NIR 之后、编译之前为最后一个光栅化前的阶段建流输出信息。
 * 调用条件：nir 是顶点、几何或域阶段的 NIR；plan 为空或项数为 0 表示没有流输出，
 *       此时什么也不做、回成功；nir->xfb_info 必须为空（翻译库不写流输出装饰）。
 * 判定次序：plan 为空回成功；nir->xfb_info 已非空、裁剪与剔除个数不符、普通输出
 *       的位置号不小于 32、标量系统值的分量个数不是 1、表项的字段超出范围时写原因
 *       回失败；项引用的槽（裁剪与剔除按合并数组的槽）不在 nir->info.outputs_written
 *       里时丢掉这一项（表项与 NIR 不是同一个源阶段时会出现这一种）。
 * 排序与填写：按（缓冲，字节偏移）排序后填每项的 component_mask、
 *       component_offset、buffers_written、buffers[].stride（字节）、varying_count、
 *       buffer_to_stream 与 streams_written。一项跨合并数组的槽边界时拆成两项。
 * 返回：成功时 true，经 out_item_count 交出实际挂上的项数（跨槽拆开的一项算两项；
 *       所有项都引用未写的输出时为 0，此时不挂表）；失败时 false，已写一行原因，
 *       NIR 不变。同一种原因只写第一次，此后仅计数。
 * 线程：只改给出的 NIR，不碰设备，不加锁。 */
bool
panvk_d3d12_xfb_apply(struct nir_shader *nir,
                      const struct panvk_d3d12_xfb_plan *plan,
                      unsigned *out_item_count);

/* 图形两段的编译摘要。顶点段有硬件与软件两个变体，这里取实际绘制的硬件变体
 * （variants[0]）的二进制长度。没有片元段时片元的两项为 0、has_fragment 为假，
 * 片元段的五项摘要与片元段写内存一位也为假。
 * vertex_writes_point_size 是 PanVK 绘制点图元时判"顶点段有没有写点大小"的那一
 * 位（编译结果 info.vs.writes_point_size）：为假时绘制路径按 1.0 补缺省点大小，
 * 编译不为它补指令。
 *
 * 片元段的五项都取编译结果的 pan_shader_info.fs：
 * - fragment_writes_depth 是写深度输出（SV_Depth、SV_DepthGreaterEqual、
 *   SV_DepthLessEqual 三种写法都在内，不区分保守方向：编译结果只有这一位）。
 *   为真时绘制一侧把提前深度更新与提前剔除都推迟到着色器之后。设备打开
 *   multiViewport 时按视口号判深度那一道给程序没写深度的片元着色器补一条深度写
 *   （docs/vulkan/raster/viewports/design.md），此位因此也为真；显式要求提前深度
 *   测试的着色器例外。
 * - fragment_writes_stencil 是写模板参考值（SV_StencilRef），绘制一侧按它设
 *   stencil_from_shader。
 * - fragment_writes_coverage 是写覆盖掩码（SV_Coverage 输出）。
 * - fragment_sample_shading 是按采样执行：像素着色器读 SV_SampleIndex 或按
 *   采样插值时为真。它与编译时的 sample_shading_enable 状态无关（见本节开头）。
 * - fragment_early_fragment_tests 是着色器显式要求提前深度测试
 *   （[earlydepthstencil]），取自 info.fs.early_fragment_tests，不是"不妨碍
 *   提前深度"的那一位；写深度、写内存时绘制一侧的取舍见模块文档
 *   rk3588gpu-win/docs/d3d12/gfx-shaders/ps-sysvals/。深度范围测试的变体去掉这一位时
 *   fragment_early_fragment_tests_dropped 为真。
 * - fragment_early_fragment_tests_dropped 是深度范围测试的序言按深度写打开的
 *   管线状态去掉了片元段的提前深度测试：序言要读本片元写之前的已存深度，提前
 *   测试会让深度写先发生。为假表示没有去掉（没打开深度范围测试、深度写关闭、
 *   或着色器本来没声明提前深度测试）。
 *
 * 深度范围测试而没有像素着色器时，编译入口补一份只有序言的空片元着色器：此时
 * has_fragment 为真、片元的两项字节数与五项摘要仍为假（这份程序不写颜色、深度
 * 与模板，只有丢弃）。
 *
 * 写内存的三项与顶点段的软件变体都取编译结果，与启用特性无关：
 * - vertex_writes_memory 是顶点段写内存（存储缓冲写、原子、图像写），取自
 *   pan_shader_info.writes_global。这一位是绘制选路的依据：启用
 *   vertexPipelineStoresAndAtomics 时，写内存的顶点阶段由软件变体执行，因此
 *   特性没启用时也照实给出。
 * - vertex_software_variant 是顶点段多编了一份软件变体（变体 1 的二进制非空）。
 *   写内存、下一阶段是几何或外壳着色器、带流输出、填充模式是线框（编译状态的
 *   wireframe）时编；写内存一项还要设备启用了 vertexPipelineStoresAndAtomics，
 *   线框一项还要设备启用了 fillModeNonSolid。
 * - fragment_writes_memory 是片元段写内存，同样取自 pan_shader_info.writes_global。
 *
 * vertex_stores_and_atomics 是本次编译所用设备的启用特性里
 * vertexPipelineStoresAndAtomics 的取值，与绘制读的 dev->vk.enabled_features 是
 * 同一份。它不由编译产生，随摘要交回是为了让组装管线状态的一方拿到编译结果之后
 * 判定：顶点段写内存而这一位为假时，绘制不能改走计算路径，副作用会多执行
 * 一次。
 *
 * stream_output_items 是本次编译实际挂上的流输出表项数（流输出表项跨槽拆开时
 * 算两项）：没有流输出表、或表里的项都引用源阶段未写的输出时为 0。前端按它写
 * 管线状态的建成行，并判源阶段有没有流输出。 */
struct panvk_d3d12_gfx_shader_info {
   uint32_t vertex_binary_size;
   uint32_t fragment_binary_size;
   uint32_t vertex_shared_size;
   uint32_t fragment_shared_size;
   uint32_t stream_output_items;
   /* 描述符集与推送常量的阶段掩码：顶点管线是 VK_SHADER_STAGE_ALL_GRAPHICS
    * （0x1f），网格管线另含任务与网格两位（0xdf）。前端把它交给绑定入口
    * （panvk_d3d12_internal_cmd_bind_heap_sets 与 _cmd_push_root）。 */
   uint32_t stage_mask;
   bool has_fragment;
   bool vertex_writes_point_size;
   bool vertex_writes_memory;
   bool vertex_software_variant;
   bool vertex_stores_and_atomics;
   bool fragment_writes_depth;
   bool fragment_writes_stencil;
   bool fragment_writes_coverage;
   bool fragment_sample_shading;
   bool fragment_early_fragment_tests;
   bool fragment_early_fragment_tests_dropped;
   bool fragment_writes_memory;
};

/* 给片元着色器的 NIR 加深度范围测试的序言。
 *
 * 用途：图形编译入口在片元段的 NIR 译出之后、交给编译器之前调用，让像素着色器
 * 按当前深度丢弃界限外的样本（Vulkan 的 depthBoundsTestEnable 不开，D3D12 的
 * 深度范围测试这样模拟）。
 * 做法：序言加在入口块的第一条指令之前。
 *   1. 两个界限取自图形 sysval 的 depth_bounds（nir_load_push_constant，
 *      base 为 SYSVALS_PUSH_CONST_BASE），由绘制准备填。
 *   2. 当前深度经一个不带 InputAttachmentIndex 的深度输入附件变量读：单采样用
 *      SUBPASS，多重采样用 SUBPASS_MS 并按样本号 0～sample_count-1 各读一次。
 *      PanVK 的输入附件降低把没有下标的输入附件映射到深度附件（下标 0、
 *      FRAG_RESULT_DEPTH 的 LD_TILE）。
 *   3. 单采样：!(d < min || d > max) 为假时 demote。
 *   4. 多重采样：通过的样本位合成一个掩码；着色器本来就写覆盖掩码（SV_Coverage，
 *      FRAG_RESULT_SAMPLE_MASK）时与它相与，否则在程序末尾新写一份；掩码为 0 时
 *      demote。不通过的样本因此不写颜色、深度与模板，也不计入遮挡查询。
 *   5. 深度写打开而片元段声明了提前深度测试（[earlydepthstencil]）时，去掉
 *      nir->info.fs.early_fragment_tests：序言读的是本片元写之前的已存深度，提前
 *      测试会让深度写先发生。经 out_early_fragment_tests_dropped 交回是否去掉。
 * 返回：成功时 true，NIR 已改；要把覆盖掩码写成输出变量时无法创建变量、或覆盖掩码
 *       的写入不是一个字（超出本驱动报的 16 采样）时写一行原因、回 false：这时已经
 *       加的序言语句留在 NIR 里，由编译入口连同各段 NIR 一起释放，不交给编译器。
 *       调用条件：nir 是 MESA_SHADER_FRAGMENT 阶段、已过驱动的预处理
 *       （输出已搬到临时变量）；sample_count 是 1、2、4、8 或 16。
 * 线程：只改给出的 NIR。
 * 无参考：vkd3d-proton 与 DXVK 直接用 Vulkan 的 depthBounds，没有可照的模拟。 */
bool
panvk_d3d12_depth_bounds_apply(struct nir_shader *nir, unsigned sample_count,
                               bool depth_write_enable,
                               bool *out_early_fragment_tests_dropped);

/* 网格管线的像素段按图元取值的输入：位置号与掩码。前端从阶段链接的像素键里取出
 * 标成每图元的项交来（d3d12_shader_link 的结果），本入口在像素段的 NIR 上把这些
 * 输入标成 per_primitive（网格段把每图元输出写成平直的 varying，PanVK 的片元段
 * 按同一位置读普通输入，取值因此与规范的每图元输入相同）。 */
struct panvk_d3d12_gfx_primitive_input {
   uint32_t location;
   uint32_t mask;
};

/* 一次图形编译最多接受的每图元像素输入条数，与一个阶段的输入寄存器上限相同。 */
#define PANVK_D3D12_GFX_PRIMITIVE_INPUT_COUNT 32

/* 把顶点段与可选的任务段、网格段、外壳段、域段、几何段、片元段一起编译成 PanVK
 * 的着色器对象（Mali 二进制已上传到 GPU 内存），给出的各段在同一调用里链接。
 *
 * 用途：为 D3D12 前端的图形管线状态提供编译入口。
 * 两种管线：顶点管线给出顶点段，网格管线给出网格段，二者互斥。网格管线另有可选
 *       的任务段（放大段）与可选的片元段，不得有顶点、外壳、域、几何段，也不得带
 *       流输出（MeshShader.md 的管线状态一节）。任务段只在网格段给出时才接受。
 * 调用条件：逻辑设备已建好；device、binding_layouts、state、out_vertex_shader、
 *       out_hull_shader、out_domain_shader、out_geometry_shader、
 *       out_fragment_shader 与 out_info 非空（out_task_shader 与 out_mesh_shader
 *       可以为空：调用方不在乎这两段的对象时传空，本入口仍然编译），顶点管线另要
 *       vertex_spirv 与 vertex_entry_point 非空，网格管线另要 mesh_spirv 与
 *       mesh_entry_point 非空；binding_layouts 里的四个句柄都已建出；给出的每份
 *       码流都满足长度与魔数规则；state 的字段合法；外壳与域两段同时给出或同时
 *       为空，任务段、网格段、几何段与片元段各自的两项同时给出或同时为空；几何段
 *       给出时设备启用了 geometryShader，外壳与域两段给出时设备启用了
 *       tessellationShader，任务段给出时设备启用了 taskShader，网格段给出时设备
 *       启用了 meshShader；外壳与域两段给出时 state 的拓扑是
 *       VK_PRIMITIVE_TOPOLOGY_PATCH_LIST，两段都为空时不是它；网格管线的拓扑由
 *       网格段的输出决定，state 的拓扑不参与核对。
 * primitive_inputs 与 primitive_input_count 是网格管线的像素段按图元取值的输入
 *       （最多 32 项）：像素段的 NIR 里位置号与掩码都相符的输入标成 per_primitive。
 *       为空或项数为 0 时什么也不做（顶点管线的调用一律传空）。
 * xfb 是流输出表，可以为空：为空的表与项数为 0 的表都表示这条管线没有流输出，
 *       此时本入口的行为与没有这个参数时逐条相同。表非空时本入口在译成 NIR 之后、
 *       编译之前对最后一个光栅化前的阶段（有几何段时是几何段，有域段而没有几何段
 *       时是域段，否则是顶点段）调 panvk_d3d12_xfb_apply；失败时按参数不合法回
 *       VK_ERROR_INITIALIZATION_FAILED 并释放各段 NIR。域段直接带流输出也由本入口
 *       处理：调用方交表，本入口把表加在没有几何段的管线的域段上。
 * view_mask 是编译用的渲染通道视图掩码，0 表示单视图（调用逐条不变）：
 *       非 0 时写进编译状态的渲染通道状态，PanVK 按它做顶点段的按视图循环与视图号
 *       降低（panvk_vX_shader.c）；各段译成 NIR 时交同一份 spec_info（视图号表与
 *       视口表的特化常量由调用方按号填好）。
 * spec_info 是各段共用的特化信息，可以为空（空与没有这个参数时逐条相同）。
 * view_mask 非 0 而内部逻辑设备没有启用 multiview、带几何段而物理设备不报
 *       multiviewGeometryShader、带外壳与域段而不报 multiviewTessellationShader、
 *       或顶点段写内存而设备没有启用 vertexPipelineStoresAndAtomics（PanVK 的
 *       多视图降低对这种着色器没有不断言的路径）时按能力拒绝，回
 *       VK_ERROR_FEATURE_NOT_PRESENT 并写原因（阶段名、字段与取值）。
 * 返回：成功时 VK_SUCCESS，经 out_vertex_shader 交出顶点段的着色器对象（网格管线
 *       为空）、有任务段时经 out_task_shader 交出的、有网格段时经 out_mesh_shader
 *       交出的、有外壳与域两段时经 out_hull_shader 与 out_domain_shader 交出的、
 *       有几何段时经 out_geometry_shader 交出的、有片元段时经
 *       out_fragment_shader 交出的、经 out_info 交出上面的摘要；缺席的
 *       阶段对应的输出交出空指针。任务段给出而设备没有启用 taskShader、网格段
 *       给出而设备没有启用 meshShader 时 VK_ERROR_FEATURE_NOT_PRESENT。只给外壳
 *       或只给域一段，或参数、状态不合法、
 *       流输出表与 NIR 对不上时 VK_ERROR_INITIALIZATION_FAILED；外壳与域两段
 *       给出而设备没有启用
 *       tessellationShader、几何段给出而设备没有启用 geometryShader、任一份码流
 *       声明了内部逻辑设备未启用的能力时 VK_ERROR_FEATURE_NOT_PRESENT；任一份
 *       SPIR-V 译成 NIR 失败时 VK_ERROR_UNKNOWN；编译或链接失败时返回编译器的
 *       VkResult。失败时 PanVK 一侧已写一行原因（对象、字段与取值），五个对象
 *       都没有交出去。
 * 所有权：成功之后给出的各段归调用方，用
 *       panvk_d3d12_internal_gfx_shader_destroy 一起销毁；码流、四套布局与流输出表
 *       只读，返回之后调用方即可释放码流。 */
VkResult
panvk_d3d12_internal_gfx_shader_compile(
   struct panvk_device *device,
   const void *vertex_spirv, size_t vertex_spirv_size,
   const char *vertex_entry_point,
   const void *task_spirv, size_t task_spirv_size,
   const char *task_entry_point,
   const void *mesh_spirv, size_t mesh_spirv_size,
   const char *mesh_entry_point,
   const void *hull_spirv, size_t hull_spirv_size,
   const char *hull_entry_point,
   const void *domain_spirv, size_t domain_spirv_size,
   const char *domain_entry_point,
   const void *geometry_spirv, size_t geometry_spirv_size,
   const char *geometry_entry_point,
   const void *fragment_spirv, size_t fragment_spirv_size,
   const char *fragment_entry_point,
   const struct panvk_d3d12_binding_layouts *binding_layouts,
   uint32_t push_constant_size, const struct panvk_d3d12_gfx_state *state,
   const struct panvk_d3d12_xfb_plan *xfb, uint32_t view_mask,
   const struct panvk_d3d12_gfx_primitive_input *primitive_inputs,
   uint32_t primitive_input_count,
   const VkSpecializationInfo *spec_info,
   struct panvk_shader **out_vertex_shader,
   struct panvk_shader **out_task_shader,
   struct panvk_shader **out_mesh_shader,
   struct panvk_shader **out_hull_shader,
   struct panvk_shader **out_domain_shader,
   struct panvk_shader **out_geometry_shader,
   struct panvk_shader **out_fragment_shader,
   struct panvk_d3d12_gfx_shader_info *out_info);

/* 销毁图形编译入口建出来的各段着色器对象。
 *
 * 用途：释放各段着色器对象连同它们占的 GPU 内存。
 * 调用条件：device 为空时什么也不做；各段着色器不再被任何提交引用。任务、网格、
 *       外壳、域、几何与片元段可以为空（没有该阶段时传空指针），顶点与网格两段
 *       同时为空时也仍然处理。各段必须在拆逻辑设备之前收回。
 * 所有权：销毁之后各段着色器对象不再可用；本入口按片元、几何、域、外壳、网格、
 *       任务、顶点的次序收回。各段互不引用，次序不影响结果。 */
void
panvk_d3d12_internal_gfx_shader_destroy(struct panvk_device *device,
                                        struct panvk_shader *vertex_shader,
                                        struct panvk_shader *task_shader,
                                        struct panvk_shader *mesh_shader,
                                        struct panvk_shader *hull_shader,
                                        struct panvk_shader *domain_shader,
                                        struct panvk_shader *geometry_shader,
                                        struct panvk_shader *fragment_shader);

/* ==========================================================================
 * 管线一节（管线状态的着色器注释；文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）
 * ========================================================================== */

/* 取一条管线状态各段的统计与反汇编，交给前端的着色器注释。
 *
 * 用途：pfnRetrieveShaderComment 的文本里每段的统计与反汇编由这里回答。
 * 调用条件：逻辑设备已建好；device、pipeline 与 sink 非空，pipeline 指向前端在
 *       栈上建的结构（段名、各段散列与 PanVK 着色器对象，定义在 d3d12 前端的
 *       d3d12_shader_comment.h），段数不小于 1，sink 的三个回调非空。各段的
 *       shader 是 panvk_d3d12_internal_shader_compile 或
 *       panvk_d3d12_internal_gfx_shader_compile 交出的对象。
 * 做法：逐段经着色器对象的 vk_shader_ops 取可执行文件统计（第 0 个可执行文件）
 *       与内部表示里的 "Assembly" 一项，按 sink 的接口交回；反汇编只在建管线
 *       状态时带了 VK_SHADER_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_MESA
 *       时才有（那时 panvk_vX_shader.c 生成 asm_str），没有时 assembly 传 NULL。
 *       统计值按 VkPipelineExecutableStatisticKHR 的格式换成文本（布尔写 0/1，
 *       整数原值，浮点按 %g）。
 * 返回：全部段都取到 VK_SUCCESS；参数为空、某一段的着色器对象为空、取可执行文件
 *       统计或内部表示失败 VK_ERROR_INITIALIZATION_FAILED 并写一行原因（对象、
 *       段名与取值）；分配数组失败 VK_ERROR_OUT_OF_HOST_MEMORY。
 * 所有权：pipeline 与它指向的段表、sink 只在本次调用期间读取；本入口不分配前端
 *       的内存，只临时分配统计与内部表示的数组，返回前释放。
 * 实现：panvk_d3d12_shader.c。 */
VkResult
panvk_d3d12_internal_pipeline_describe(
   struct panvk_device *device,
   const struct d3d12_shader_comment_pipeline *pipeline,
   struct d3d12_shader_comment_sink *sink);

/* ==========================================================================
 * 绑定（D12-BIND-HTAB，文档 rk3588gpu-win/docs/d3d12/binding/heap-tables/；
 *       D12-PVK-API，文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好。建、拆、绑定与推常量都在建设备之后、拆逻辑设备之前调用。
 * - 外部描述符集不从描述符池分配。pool 为空。layout 是同一逻辑设备上的一套
 *   内部绑定布局。descs.dev 是 GPU 地址，descs.host 是 CPU 映射，desc_count
 *   是描述符个数。dirty_min 为 SIZE_MAX、dirty_max 为 0：描述符内存在调用方
 *   手里，没有待刷回设备的范围。
 * - GPU 地址与 CPU 映射都非 0，并且按 32 字节对齐。个数从 1 到该布局的
 *   desc_count。布局的 dyn_buf_count 必须是 0：命令缓冲在着色器使用动态缓冲时
 *   读集合的 dyn_bufs，外部集合不填这个数组。
 * - 绑定经内部逻辑设备分发表的 CmdBindDescriptorSets2KHR。firstSet 为 0，一次
 *   交四套，layout 为 VK_NULL_HANDLE，不传动态偏移。阶段只收
 *   VK_SHADER_STAGE_COMPUTE_BIT，或图形各阶段与任务、网格三位（0xdf；顶点管线
 *   的调用方交 ALL_GRAPHICS，网格管线另含任务与网格两位）。四套里可以有
 *   VK_NULL_HANDLE，表示该套没有设置；第 3 套是根签名的静态采样器集合，接线
 *   之前调用方恒传 VK_NULL_HANDLE。
 * - 推常量经 CmdPushConstants2KHR，偏移 0。字节数不超过 256，并且是 4 的倍数。
 *   字节数为 0 时不调用分发表。计算与图形共用命令缓冲里的同一块推常量区，
 *   PanVK 按阶段位置脏标记。
 * - 只读：调用方不读集合的字段。单测经 panvk_d3d12_internal_heap_set_query 读取
 *   地址、个数、布局、pool 是否为空与脏范围。
 * - 所有权：建成的集合归调用方，用 panvk_d3d12_internal_heap_set_destroy 销毁。
 *   销毁不释放 GPU 地址与映射，这两块归调用方。拆集合要早于拆布局、早于解除
 *   映射、早于拆逻辑设备。
 * - 参数不合法时写原因并返回 VK_ERROR_INITIALIZATION_FAILED。同一原因只写第一次。
 * - 本节入口不加锁。同一个集合的建、用、拆由调用方串行化。
 * - 读回命令缓冲的入口只供单测。运行中的架构不是 v10 时返回假：本文件按 v10 的
 *   命令缓冲布局编译。
 * ========================================================================== */

/* 单测读回的集合字段。地址与个数用来和资源表纯计算对照。 */
struct panvk_d3d12_heap_set_info {
   uint64_t gpu_address;
   void *host_address;
   uint32_t desc_count;
   VkDescriptorSetLayout layout;
   bool pool_is_null;
   size_t dirty_min;
   size_t dirty_max;
};

/* 建一个不经描述符池的描述符集。
 *
 * 用途：让一块着色器可见堆的 GPU 内存成为命令缓冲资源表里的一套。
 * 调用条件：逻辑设备已建好；layout、out 非空；gpu_address 与 host_address 非 0
 *       且按 32 字节对齐；desc_count 从 1 到布局的 desc_count；布局的
 *       dyn_buf_count 为 0。
 * 返回：成功时 VK_SUCCESS，经 out 交出集合；参数不合法时
 *       VK_ERROR_INITIALIZATION_FAILED，不写 out；主机内存不足时
 *       VK_ERROR_OUT_OF_HOST_MEMORY，不写 out。
 * 所有权：成功之后集合归调用方。GPU 地址与映射仍归调用方。 */
VkResult
panvk_d3d12_internal_heap_set_create(struct panvk_device *device,
                                     VkDescriptorSetLayout layout,
                                     uint64_t gpu_address, void *host_address,
                                     uint32_t desc_count, VkDescriptorSet *out);

/* 拆掉建集合入口建出来的集合。
 *
 * 用途：释放集合对象，并放下它对布局的引用。
 * 调用条件：device 或 set 为空时什么也不做。set 必须是本入口建出来的，pool
 *       为空；pool 非空时写原因并且不释放。
 * 所有权：销毁之后集合不再可用。不释放 GPU 地址与映射。 */
void
panvk_d3d12_internal_heap_set_destroy(struct panvk_device *device,
                                      VkDescriptorSet set);

/* 读回集合的地址、个数、布局、pool 与脏范围。只供单测。
 *
 * 用途：单测核对外部集合的字段，不在前端读 PanVK 的内部结构。
 * 调用条件：set 与 out 非空。
 * 返回：读到时为真。set 或 out 为空时为假，并写一行原因。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_heap_set_query(VkDescriptorSet set,
                                    struct panvk_d3d12_heap_set_info *out);

/* 把四套外部集合绑进命令缓冲的计算阶段、全部图形阶段或光追阶段。
 *
 * 用途：一次绑定第 0、1、2、3 套。没有设置的那一套传 VK_NULL_HANDLE；第 3 套
 *       是根签名的静态采样器集合，接线之前调用方恒传 VK_NULL_HANDLE。
 * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲；sets
 *       非空；stages 为 VK_SHADER_STAGE_COMPUTE_BIT、图形各阶段与任务、网格
 *       三位（0xdf），或六个光追阶段之或（0x3f00，光追根签名用计算根参数，
 *       集合落在光追绑定点）。非空集合的布局 dyn_buf_count 为 0。
 * 返回：调用了分发表时 VK_SUCCESS。参数不合法、阶段不是这三者之一、集合带
 *       动态缓冲，或分发表里的 CmdBindDescriptorSets2KHR 为空时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。命令缓冲按阶段把集合指针存进计算、图形或光追描述符状态。 */
VkResult
panvk_d3d12_internal_cmd_bind_heap_sets(struct panvk_device *device,
                                        VkCommandBuffer cmdbuf,
                                        VkShaderStageFlags stages,
                                        const VkDescriptorSet sets[4]);

/* 把根参数写进命令缓冲的推常量区，从偏移 0 开始。
 *
 * 用途：计算、图形或光追根参数上传时写入推常量。推常量区三组共用一块，光追根参数
 *       写进去之后由光追派发读。
 * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲；stages
 *       为 VK_SHADER_STAGE_COMPUTE_BIT、图形各阶段与任务、网格三位（0xdf），或
 *       六个光追阶段之或（0x3f00）；size 不超过 256 且是 4 的倍数；size 非 0 时
 *       data 非空。
 * 返回：size 为 0 或已经调用分发表时 VK_SUCCESS。参数不合法、阶段不是这三者
 *       之一、size 不合规，或分发表里的 CmdPushConstants2KHR 为空时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。data 只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_push_root(struct panvk_device *device,
                                   VkCommandBuffer cmdbuf,
                                   VkShaderStageFlags stages, const void *data,
                                   uint32_t size);

/* 读回计算描述符状态里的四套集合与推常量区的前 push_bytes 字节。只供单测。
 *
 * 用途：核对绑定与推常量写进了命令缓冲，前端不读命令缓冲的字段。
 * 调用条件：逻辑设备已建好；cmdbuf 非空；out_sets 非空；push_bytes 不超过
 *       256，非 0 时 out_push 非空。
 * 返回：架构是 v10 并且参数齐全时为真，写出四套句柄（空槽是 VK_NULL_HANDLE）
 *       并复制推常量。架构不是 v10 或参数不合法时为假，并写一行原因。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_cmd_compute_bindings_for_test(
   struct panvk_device *device, VkCommandBuffer cmdbuf,
   VkDescriptorSet out_sets[4], void *out_push, uint32_t push_bytes);

/* 读回图形描述符状态里的四套集合与推常量区的前 push_bytes 字节。只供单测。
 *
 * 用途：核对按图形阶段的绑定与推常量写进了命令缓冲，前端不读命令缓冲的字段。
 *       推常量区与计算读回入口读到的是同一块。
 * 调用条件：与计算读回入口相同。
 * 返回：与计算读回入口相同。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_cmd_gfx_bindings_for_test(
   struct panvk_device *device, VkCommandBuffer cmdbuf,
   VkDescriptorSet out_sets[4], void *out_push, uint32_t push_bytes);

/* 读回光追描述符状态里的四套集合与推常量区的前 push_bytes 字节。只供单测。
 *
 * 用途：核对按六个光追阶段之或的绑定落到了光追一组，前端不读命令缓冲的字段。
 *       推常量区与计算、图形两个读回入口读到的是同一块。
 * 调用条件：与计算读回入口相同。
 * 返回：与计算读回入口相同。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_cmd_rt_bindings_for_test(
   struct panvk_device *device, VkCommandBuffer cmdbuf,
   VkDescriptorSet out_sets[4], void *out_push, uint32_t push_bytes);

/* ==========================================================================
 * 队列（D12-QUE-QUEUE、D12-QUE-SUB、D12-QUE-TS 与 D12-PRES-FLIP，文档
 * rk3588gpu-win/docs/d3d12/queues/command-queues/、rk3588gpu-win/docs/d3d12/queues/submission/、
 * rk3588gpu-win/docs/d3d12/queues/timestamps/ 与 rk3588gpu-win/docs/d3d12/present/flip-present/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；本节的入口都在建设备之后、拆逻辑设备之前调用。一条 D3D12
 *   命令队列对应内部逻辑设备上的一条 PanVK GPU 队列（一个固件组、一个内核
 *   上下文），另有一条完成时间线。队列由本节的入口建、由本节的入口拆，逻辑
 *   设备的销毁路径看不到它们，因此拆队列必须早于拆逻辑设备。
 * - 优先级取 VkQueueGlobalPriorityKHR 的取值，原样交给 PanVK 的建队列路径。
 *   D3D12 的队列类型不参与这里的建法：三类队列都建在 GPU 族上，类型由前端
 *   的命令列表与队列对象区分。
 * - 只读：调用方把队列当不透明指针，不读也不写它的字段。需要等待时用
 *   panvk_d3d12_internal_queue_wait，不直接读完成时间线的值。取呈现要的两个
 *   句柄用 panvk_d3d12_internal_queue_present_handles，那一项只读。
 * - 所有权：建成的队列归调用方，用 panvk_d3d12_internal_queue_destroy 销毁。
 *   拆队列时按调用方的 skip_wait 与 kmod 设备的移除标志决定要不要 CPU 等到最后
 *   一个提交点，再拆 PanVK 队列与完成时间线；等待的结果交回调用方。
 * - 线程：建队列与拆队列经 panvk_d3d12_queue.c 的一把静态锁串行：建拆经
 *   vk_queue_init 与 vk_queue_finish 增删内部逻辑设备的队列链表
 *   （device->queues），这张链表不加锁，不同的队列之间因此也不能并行建拆。
 *   提交与等待不经这把锁；同一条队列的建、拆、等待与提交由调用方串行化。
 * ========================================================================== */

/* 建一条 PanVK GPU 队列与它的完成时间线。
 *
 * 用途：为一条 D3D12 命令队列建出内部逻辑设备上的一条 PanVK GPU 队列（一个
 *       固件组、一个内核上下文）和一条时间线 VkSemaphore。
 * 调用条件：逻辑设备已建好；priority 是 VkQueueGlobalPriorityKHR 的取值；
 *       out_queue 非空。
 * 返回：成功时 VK_SUCCESS 并经 out_queue 交出队列；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED；结构分配失败时
 *       VK_ERROR_OUT_OF_HOST_MEMORY；PanVK 一侧建队列或建完成时间线失败时返回
 *       它的 VkResult。失败时按相反次序收回已经建好的部分，不留下对象。
 * 所有权：成功之后队列归调用方，用 panvk_d3d12_internal_queue_destroy 销毁。
 */
VkResult
panvk_d3d12_internal_queue_create(struct panvk_device *device,
                                  VkQueueGlobalPriorityKHR priority,
                                  struct panvk_d3d12_queue **out_queue);

/* 把一批命令缓冲交给队列，并在完成时间线上信号下一个点。
 *
 * 用途：D3D12 的 ExecuteCommandLists 把一张或多张命令列表对应的 PanVK 命令缓冲
 *       一次交给这条队列。提交是同步的：返回时命令已经交到队列的内核上下文，
 *       运行时随后在同一上下文上发的 GPU 信号排在这批命令之后。
 *
 *       init_query_pools 非空时（init_query_pool_count 个，都是
 *       panvk_d3d12_internal_query_pool_create 交出的池），本入口先录一条队列
 *       自有的命令缓冲：对每个池调 panvk_d3d12_internal_cmd_init_query_pool
 *       （整池复位后按池的类型逐下标写一次：时间戳写时间戳，遮挡与统计空开空关），
 *       放在 cmdbufs 之前，与它们在同一个
 *       VkSubmitInfo2 里交出。做法照 vkd3d-proton 的
 *       d3d12_command_queue_transition_pool_build：队列自有一个命令池与 16 条
 *       轮流使用的命令缓冲，一条命令缓冲重录之前先 CPU 等到它上一次所在提交的
 *       点（vkd3d-proton 另建一条时间线，本入口用队列的完成时间线：初始化命令
 *       缓冲与 cmdbufs 在同一次提交里，完成时间线到达这次的点即表示它已执行
 *       完）。命令池在第一次初始化时建，拆队列时随队列拆。
 * 调用条件：队列已建好；count 为 0 时 cmdbufs 可以为 NULL，否则非空，每个都是
 *       这块内部逻辑设备上录好的 VkCommandBuffer；init_query_pool_count 为 0 时
 *       init_query_pools 可以为 NULL，否则非空、每项非空；out_point 非空。同一
 *       条队列的提交由调用方串行化：本入口不加锁。
 * 返回：成功时 VK_SUCCESS，经 out_point 交出这次提交的信号点（从 1 起每次加 1）；
 *       参数为空时 VK_ERROR_INITIALIZATION_FAILED；命令缓冲数组分配失败时
 *       VK_ERROR_OUT_OF_HOST_MEMORY；建初始化命令池、取用或录制初始化命令缓冲、
 *       等它上一次的提交点失败时返回那一步的 VkResult（等待超时为 VK_TIMEOUT），
 *       写一行步名，整批不交；提交失败时返回它的 VkResult。失败时点不前进，
 *       out_point 不写。
 * 所有权：不改所有权。命令缓冲在这次提交完成之前（完成时间线到达 out_point
 *       交出的点之前）不得复位或释放（Vulkan 的
 *       VUID-vkResetCommandBuffer-commandBuffer-00045 与
 *       VUID-vkFreeCommandBuffers-pCommandBuffers-00047）。查询池在这次提交
 *       完成之前不得销毁。
 */
VkResult
panvk_d3d12_internal_queue_submit(struct panvk_d3d12_queue *queue,
                                  void *const *init_query_pools,
                                  uint32_t init_query_pool_count,
                                  const VkCommandBuffer *cmdbufs,
                                  uint32_t count, uint64_t *out_point);

/* 与 panvk_d3d12_internal_queue_submit 相同，另带这次提交的标记数据 markers。
 *
 * 用途：D3D12 前端把一张或多张带 ENABLE_MARKERS 的命令列表的 API 序号数组与
 *       历史缓冲句柄随提交交给运行时（D3DDDICB_SUBMITCOMMAND 的标记尾部，数据
 *       结构见 lib/kmod/pan_wddm_markers.h）。标记数据挂在这次提交的最后一个提交
 *       包上，PanVK 一侧的分包与"最后一个包"的判定在 panvk_vX_gpu_queue.c 的
 *       gpu_queue_submit。markers 为空时与原入口逐字节相同。
 *
 *       队列的提交模式不是 VK_QUEUE_SUBMIT_MODE_IMMEDIATE 时丢弃标记、仍然提交，
 *       写一行原因（只写第一次）。标记只在本次提交期间有效：前端在队列的提交锁
 *       内建好数组与结构，本入口返回之前一直有效，本入口与 PanVK 都不保存它们。
 * 调用条件：与原入口相同（队列已建好、out_point 非空、同一条队列的提交由调用方
 *       串行化）。
 * 返回：与原入口相同；标记不影响返回码，丢弃标记不使提交失败。
 * 所有权：不改所有权；markers 及其数组归调用方，本入口返回之后不再读。
 */
VkResult
panvk_d3d12_internal_queue_submit_markers(
   struct panvk_d3d12_queue *queue, void *const *init_query_pools,
   uint32_t init_query_pool_count, const VkCommandBuffer *cmdbufs,
   uint32_t count, const struct pan_wddm_submit_markers *markers,
   uint64_t *out_point);

/* 在完成时间线上等一个提交点。
 *
 * 用途：CPU 等待这条队列的完成时间线到达 point，拆队列与调试时用。
 * 调用条件：队列已建好；point 是之前提交得到的点；timeout_ns 是相对超时，
 *       UINT64_MAX 表示一直等。
 * 返回：点已到时 VK_SUCCESS；超时 VK_TIMEOUT；队列为空或完成时间线为空时
 *       VK_ERROR_INITIALIZATION_FAILED；设备丢失时 VK_ERROR_DEVICE_LOST。
 * 所有权：不改所有权。
 */
VkResult
panvk_d3d12_internal_queue_wait(struct panvk_d3d12_queue *queue,
                                uint64_t point, uint64_t timeout_ns);

/* 读内部设备的时间戳频率与当前计数。
 *
 * 用途：为 D3D12 前端的队列建成行提供时间基。频率取 kmod 设备的
 *       props.timestamp_frequency，当前计数取 pan_kmod_query_timestamp；两者与
 *       内核给运行时的时钟校准同源（见文档 rk3588gpu-win/docs/d3d12/queues/timestamps/）。
 * 调用条件：逻辑设备已建好；out_frequency 与 out_counter 非空。
 * 返回：两项都取到时返回真，经两个输出交出频率（Hz）与计数（ticks）；逻辑设备
 *       或 kmod 设备为空、输出为空、kmod 报的频率为 0 时返回假并写一行原因。
 *       返回假只影响建成行的两项，队列仍然可用。
 * 所有权：不改所有权。
 */
bool
panvk_d3d12_internal_timestamp_info(struct panvk_device *device,
                                    uint64_t *out_frequency,
                                    uint64_t *out_counter);

/* 拆一条队列。
 *
 * 用途：先按 skip_wait 与设备状态决定要不要 CPU 等到最后一个提交点，再拆查询池
 *       初始化用的命令池（建过时）、PanVK GPU 队列与完成时间线。
 * 调用条件：这块队列上不再有提交；队列必须在逻辑设备之前拆。queue 可以为
 *       NULL，此时什么也不做。skip_wait 为真表示调用方已经决定不等（设备已移除、
 *       前端正在收尾），此时不等并回 VK_SUCCESS；kmod 设备已标成移除时也不等，
 *       回 VK_ERROR_DEVICE_LOST；其余情形照旧等到最后一个提交点，上限 10 秒，结果
 *       取等待的返回值。跳过等待、超时与失败都仍然拆，各写一行说明。
 * 返回：拆除仍然完成时回等待那一步的结果：VK_SUCCESS、VK_TIMEOUT（点名没在时限
 *       内到）或等待本身的失败码（设备丢失是 VK_ERROR_DEVICE_LOST）。VK_TIMEOUT 与
 *       VK_ERROR_DEVICE_LOST 都表示最后一次提交不再保证完成，前端据此按设备已
 *       移除处理。
 * 所有权：销毁之后队列不再可用。
 */
VkResult
panvk_d3d12_internal_queue_destroy(struct panvk_d3d12_queue *queue,
                                   bool skip_wait);

/* 取呈现要的两项句柄：队列内核上下文的运行时 HANDLE 与组的硬件队列。
 *
 * 用途：D3D12 的翻页呈现（pfnPresent）要把它填进呈现回调的两个出参——运行时的
 *       上下文 HANDLE（pfnPresentCb 的 hContext）与硬件队列（系统打开硬件调度时
 *       才有）。两项都取自队列的内核上下文：组句柄是建队列时 PanVK 建的固件组，
 *       运行时上下文由 kmod 的组句柄查询按组号查表取得。
 * 调用条件：队列已建好；三个输出非空。只读查询，可以在任意时点调用，不加锁：
 *       kmod 的组句柄表与硬件队列记录各自带锁，本入口不持别的锁，也不改队列、
 *       组与硬件队列的状态。
 * 返回：查询运行完时为真，经三个输出交出两个句柄。交回的上下文句柄可以是空的：
 *       设备不是经 D3D 运行时回调建的（例如单测的假 kmod 设备）时没有运行时
 *       上下文这一层。out_has_hw_queue 为假时 out_hw_queue 写 0（系统没有打开
 *       硬件调度，或组没有硬件队列记录）。队列为空、队列没有内核上下文或组号
 *       不合法时返回假，三个输出清零并写一行原因。
 * 所有权：不改所有权；两个句柄归 kmod 设备，本入口只交出取值。
 */
bool
panvk_d3d12_internal_queue_present_handles(struct panvk_d3d12_queue *queue,
                                           void **out_rt_context,
                                           uint64_t *out_hw_queue,
                                           bool *out_has_hw_queue);

/* 读一条 PanVK GPU 队列的内核组号。
 *
 * 用途：呈现按组号向 kmod 查运行时上下文与硬件队列。组号是 CSF 的
 *       struct panvk_gpu_queue 的 group_handle，按 container_of 从 vk 成员取，
 *       实现在带 -DPAN_ARCH=10 的那份库里（panvk_d3d12_queue_group.c）。
 * 调用条件：vk_queue 是 CSF 架构（v10 及以后）的 PanVK GPU 队列的 vk 成员；
 *       调用方先核对队列的架构。
 * 返回：组号；vk_queue 为空时回 0。0 不是有效组号（kmod 的组号从 1 起）。
 * 所有权：不改所有权。 */
uint32_t
panvk_d3d12_internal_queue_group(const struct vk_queue *vk_queue);

/* 取队列的内核上下文（组的身份），供 GPU 等/信号与组查询。架构不小于 10 时按
 * panvk_d3d12_internal_queue_group 读队列的 CSF 组号；架构小于 10 或 queue 为空
 * 时回 0（内核组号从 1 起，0 不是合法句柄）。
 * 所有权：不改所有权，只交出组号的取值。 */
uint32_t
panvk_d3d12_internal_queue_group_handle(struct panvk_d3d12_queue *queue);

/* 单测入口：与 panvk_d3d12_internal_queue_group_handle 同一取值，只供单测核对
 * 读到的组号就是建组时 kmod 交出的那一个；驱动代码不调用。 */
static inline uint32_t
panvk_d3d12_internal_queue_group_for_test(struct panvk_d3d12_queue *queue)
{
   return panvk_d3d12_internal_queue_group_handle(queue);
}

/* 单测入口：这条队列上"这次提交一个包也没有、标记数据交不出去"的次数。原因
 * 日志只在第一次写出，之后只计数；单测用它核对丢弃确实发生且只计一次。队列为空
 * 时回 0。驱动代码不调用。 */
uint32_t
panvk_d3d12_internal_queue_markers_dropped_for_test(
   struct panvk_d3d12_queue *queue);

/* ==========================================================================
 * 命令（D12-CMD-HOOK，文档 rk3588gpu-win/docs/d3d12/commands/cmdbuf-hook/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；本节的入口（后端表的命令一节转接其中的大部分，另有只由
 *   队列一节调用的 cmd_init_query_pool）都在建设备之后、拆逻辑设备之前调用。一个
 *   D3D12 命令分配器对应本节的一个 PanVK 命令池，命令缓冲从池里取。命令缓冲
 *   属于池：拆池连带收回池里的全部命令缓冲，拆池前不须逐个交还。
 * - 录制的开始与结束成对：cmdbuf_acquire 已经开始录制，录完调 cmdbuf_end；
 *   两步之间调 cmd_barrier、cmd_copy_buffer、cmd_update_buffer、cmd_fill_buffer、
 *   cmd_write_timestamp、cmd_begin_query、cmd_end_query、cmd_copy_query_results、
 *   cmd_bind_compute_shader、cmd_dispatch、cmd_dispatch_indirect、
 *   cmd_dispatch_indirect_state、cmd_set_predicate 与
 *   cmd_set_forced_sample_count 往里录命令。
 *   开始标志为 0：不设
 *   ONE_TIME_SUBMIT（已关闭的列表可以多次执行），不设 SIMULTANEOUS_USE
 *   （D3D12 不允许同一张列表并发执行）。
 * - 复用句柄（cmdbuf_acquire 的 reuse）须是本池交出的、已经结束录制或者池已
 *   复位（cmd_pool_reset）的句柄；这一记账归调用方。池、命令缓冲、查询池、
 *   缓冲与着色器的句柄按不透明指针传，调用方不读也不写它们的字段。
 * - 查询池是 VK_QUERY_TYPE_TIMESTAMP、VK_QUERY_TYPE_OCCLUSION 或
 *   VK_QUERY_TYPE_PIPELINE_STATISTICS 的池，三种对应 D3D12 的查询堆类型。建池时
 *   不复位；第一次被提交引用时由队列一节在那一批最前面调 cmd_init_query_pool：
 *   时间戳池整池复位后逐下标写一次时间戳，遮挡与统计池整池复位后逐下标空开空关
 *   一次（照 vkd3d-proton 的 d3d12_command_queue_init_query_heap），之后每个下标
 *   都可用。写时间戳的入口先复位这一个查询再写，阶段固定 ALL_COMMANDS（之前的
 *   命令全部完成之后盖时间戳，照 vkd3d-proton 对 D3D12 EndQuery 的做法）；开始与
 *   结束查询的入口对应 vkCmdBeginQuery 与 vkCmdEndQuery，开始查询的 reset 参数
 *   为真时先复位这一个查询再开始；复制结果按调用方给的步长、64 位、等待（WAIT）交。
 * - 绑定计算着色器经设备的 shader_ops（PanVK 的 cmd_bind_shaders）把着色器记
 *   进命令缓冲的计算状态；随后的 cmd_dispatch、cmd_dispatch_indirect 用它执行。
 *   着色器对象来自着色器一节的编译入口，销毁归着色器一节。
 * - 提交归队列一节：本节不提交命令缓冲，也不建队列。
 * - 所有权：池、命令缓冲与查询池由本节建、由本节收回；池的销毁是命令缓冲唯一
 *   的回收点，查询池的销毁入口收回它自己的对象。
 * - 线程：本节的入口不加锁。同一个池的取用、结束与复位由调用方串行化（D3D12
 *   的分配器与录制中的列表由应用外部同步）；不同的池之间没有共享状态。
 * - 阶段与访问掩码是 64 位值，取值等于 VkPipelineStageFlagBits2 与
 *   VkAccessFlagBits2 的对应位（D3D12 前端的常量在 d3d12_cmd_rules.h，两处
 *   的相等由编译期断言核对），按原样交给 Vulkan 的屏障入口。
 * ========================================================================== */

/* 建一个 PanVK 命令池。
 *
 * 用途：为一个 D3D12 命令分配器建出内部逻辑设备上的一个 VkCommandPool。
 * 调用条件：逻辑设备已建好；out_pool 非空。
 * 返回：成功时 VK_SUCCESS 并经 out_pool 交出池；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED；PanVK 一侧建失败时返回它的 VkResult。
 * 所有权：成功之后池归调用方，用 panvk_d3d12_internal_cmd_pool_destroy 销毁。 */
VkResult
panvk_d3d12_internal_cmd_pool_create(struct panvk_device *device,
                                     void **out_pool);

/* 复位一个 PanVK 命令池。
 *
 * 用途：D3D12 的分配器复位时把整池退回初始状态，池里的全部命令缓冲回到可以
 *       再次取用的状态，CS 流块由池自带的内存池复用。
 * 调用条件：逻辑设备与池已建好。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED；复位
 *       失败时返回它的 VkResult。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_pool_reset(struct panvk_device *device, void *pool);

/* 销毁一个 PanVK 命令池。
 *
 * 用途：销毁 VkCommandPool 与池对象，连带收回池里的全部命令缓冲。
 * 调用条件：池上交出的命令缓冲不再被提交引用；pool 可以为 NULL，此时什么也
 *       不做。
 * 所有权：销毁之后池与它的命令缓冲不再可用。 */
void
panvk_d3d12_internal_cmd_pool_destroy(struct panvk_device *device, void *pool);

/* 从池里取一个命令缓冲并开始录制。
 *
 * 用途：D3D12 的列表复位（或第一次复位）时取用它录制用的命令缓冲。
 * 调用条件：逻辑设备与池已建好；out_cmdbuf 非空。reuse 为 NULL 时分配新的
 *       命令缓冲；非 NULL 时复用该句柄（先复位再开始录制），句柄须是本池交出
 *       的、已经结束录制或者池已复位的。
 * 返回：成功时 VK_SUCCESS 并经 out_cmdbuf 交出已开始录制的命令缓冲；参数为空
 *       时 VK_ERROR_INITIALIZATION_FAILED；复位、分配或开始失败时返回它的
 *       VkResult，失败后命令缓冲不交出。
 * 所有权：命令缓冲属于池，归调用方使用；用本节的 cmdbuf_end 结束录制，由池
 *       的销毁收回。 */
VkResult
panvk_d3d12_internal_cmdbuf_acquire(struct panvk_device *device, void *pool,
                                    void *reuse, void **out_cmdbuf);

/* 结束一张命令缓冲的录制。
 *
 * 用途：D3D12 的列表关闭时结束命令缓冲，之后它可以交给队列（队列一节）。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲已经由 cmdbuf_acquire 开始
 *       录制。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED；结束
 *       失败（含录制中记下的错误）时返回它的 VkResult。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmdbuf_end(struct panvk_device *device, void *cmdbuf);

/* 往命令缓冲里录一条全局内存屏障。
 *
 * 用途：D3D12 的资源屏障与列表关闭时的全屏障都落到这里。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制。四个掩码的取值等于
 *       VkPipelineStageFlagBits2 与 VkAccessFlagBits2 的对应位。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_barrier(struct panvk_device *device, void *cmdbuf,
                                 uint64_t src_stages, uint64_t src_access,
                                 uint64_t dst_stages, uint64_t dst_access);

/* 往命令缓冲里录一次缓冲拷贝。
 *
 * 用途：D3D12 的 CopyBufferRegion 与 ResourceCopy 的整段拷贝落到这里。
 * 调用条件：device 与 cmdbuf 非空，两个缓冲都已建成（内存一节的建缓冲入口），
 *       size 非 0；偏移与大小不越界由调用方按 64 位核算。
 * 返回：成功时 VK_SUCCESS；参数为空或 size 为 0 时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_copy_buffer(struct panvk_device *device, void *cmdbuf,
                                     VkBuffer dst_buffer, uint64_t dst_offset,
                                     VkBuffer src_buffer, uint64_t src_offset,
                                     uint64_t size);

/* 往命令缓冲里录一次缓冲更新（CPU 数据写进缓冲的一段）。
 *
 * 用途：D3D12 的立即写入（WriteBufferImmediate）落到这里。
 * 调用条件：device 与 cmdbuf 非空，缓冲已建成，data 非空；size 非 0、不大于
 *       65536，offset 与 size 都按 4 字节对齐（Vulkan 更新命令的前置条件）。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：data 只读，返回之后调用方即可释放。 */
VkResult
panvk_d3d12_internal_cmd_update_buffer(struct panvk_device *device,
                                       void *cmdbuf, VkBuffer buffer,
                                       uint64_t offset, uint64_t size,
                                       const void *data);

/* 往命令缓冲里录一次缓冲填充。
 *
 * 用途：D3D12 的 UAV 清除中能按 4 字节重复的图案落到这里。
 * 调用条件：device 与 cmdbuf 非空，缓冲已建成；size 非 0 且按 4 字节对齐，
 *       offset 按 4 字节对齐（Vulkan 填充命令的前置条件）。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_fill_buffer(struct panvk_device *device, void *cmdbuf,
                                     VkBuffer buffer, uint64_t offset,
                                     uint64_t size, uint32_t value);

/* 建一个查询池。
 *
 * 用途：为一个 D3D12 查询堆建出内部逻辑设备上的一个 Vulkan 查询池。时间戳堆
 *       （TIMESTAMP 与 COPY_QUEUE_TIMESTAMP）用 VK_QUERY_TYPE_TIMESTAMP；遮挡堆
 *       （OCCLUSION，同时给 OCCLUSION 与 BINARY_OCCLUSION 两种查询用）用
 *       VK_QUERY_TYPE_OCCLUSION；两类管线统计堆用 VK_QUERY_TYPE_PIPELINE_STATISTICS；
 *       流输出统计堆用 VK_QUERY_TYPE_TRANSFORM_FEEDBACK_STREAM_EXT；管线统计 1 的
 *       堆另建的网格图元池用 VK_QUERY_TYPE_MESH_PRIMITIVES_GENERATED_EXT（网格图元
 *       在 Vulkan 里不是管线统计的一位，一项结果 8 字节）。
 *       流输出统计池每项的结果是两个 64 位值（写进缓冲的图元数与需要的图元数），
 *       池背后是缓冲，不经首次提交初始化：它在主机上复位，结果由复制入口解析。
 * 调用条件：逻辑设备已建好；query_type 是上面五种之一；count 非 0；statistics 在
 *       query_type 为 VK_QUERY_TYPE_PIPELINE_STATISTICS 时非 0（Vulkan 的统计位，
 *       本池要计的分项），其余类型必须为 0。统计池还要求逻辑设备启用了
 *       pipelineStatisticsQuery（PanVK 没有这个特性时不建统计池），请求任务或网格
 *       调用数的两位时还要求 meshShaderQueries；网格图元生成池同样要求
 *       meshShaderQueries；流输出统计池要求逻辑设备启用了 transformFeedback 且
 *       物理设备报告了 transformFeedbackQueries。
 * 返回：成功时 VK_SUCCESS 并经 out_pool 交出池；参数为空、count 为 0、类型不在上面
 *       五种里、统计位与类型不配时写一行原因并回 VK_ERROR_INITIALIZATION_FAILED；
 *       统计查询、网格图元查询或流输出查询的能力没有启用时同样写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED；建池失败时返回它的 VkResult。
 * 所有权：成功之后池归调用方，用 panvk_d3d12_internal_query_pool_destroy
 *       销毁。 */
VkResult
panvk_d3d12_internal_query_pool_create(struct panvk_device *device,
                                       VkQueryType query_type, uint32_t count,
                                       VkQueryPipelineStatisticFlags statistics,
                                       void **out_pool);

/* 销毁一个查询池。
 *
 * 用途：收回建查询池入口交出的查询池与它的报告内存。
 * 调用条件：池上没有等待解析的查询；pool 可以为 NULL，此时什么也不做。
 * 所有权：销毁之后查询池不再可用。 */
void
panvk_d3d12_internal_query_pool_destroy(struct panvk_device *device,
                                        void *pool);

/* 在主机上复位一个查询池的一段下标。
 *
 * 用途：D3D12 的查询堆在主机上一次复位若干项（照 vkd3d-proton 的
 *       d3d12_device_ResetQueryHeap）。只有启用了 hostQueryReset 的内部逻辑设备
 *       才能调用（Vulkan 的 vkResetQueryPool 要求这个特性）。
 * 调用条件：device 与 pool 非空；first 加 count 不越过池的下标范围（越界由调用方
 *       核对）；这一批里这些下标没有还在执行或等待解析的查询。
 * 返回：成功时 VK_SUCCESS；参数为空时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_query_pool_reset(struct panvk_device *device, void *pool,
                                      uint32_t first, uint32_t count);

/* 往命令缓冲里录一个查询池的初始化：整池复位，再按池的类型逐下标写一次。
 *
 * 用途：队列一节在一批提交的最前面初始化第一次被引用的查询池（做法照
 *       vkd3d-proton 的 d3d12_command_queue_init_query_heap）。之后带等待的结果
 *       复制对从未写过的下标读到的也是可用的结果，满足
 *       VUID-vkCmdCopyQueryPoolResults-None-09402。时间戳池逐下标写一次时间戳，
 *       阶段取 TOP_OF_PIPE：vkd3d-proton 用 VK_PIPELINE_STAGE_2_NONE，PanVK 的
 *       时间戳入口要求阶段恰好一位（NONE 为 0），TOP_OF_PIPE 同样不等之前的命令。
 *       遮挡、统计与网格图元生成池逐下标空开空关一次，控制位为 0。
 *       流输出统计池不经本入口初始化（写一行原因并回失败）：它的两个报告由绘制
 *       路径按流号累加，开始时清零，没有可空开空关的计数器；池由主机复位。
 * 调用条件：device、cmdbuf 与 pool 非空；这张命令缓冲正在录制，不在渲染通道
 *       里；池不是流输出统计池。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_init_query_pool(struct panvk_device *device,
                                         void *cmdbuf, void *pool);

/* 往命令缓冲里录"复位一个查询再写一个时间戳"。
 *
 * 用途：D3D12 的 EndQuery（TIMESTAMP）落到这里。
 * 调用条件：device、cmdbuf 与 pool 非空；池是时间戳池；这张命令缓冲正在录制；
 *       index 是池内的查询下标（越界由调用方核对）。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_write_timestamp(struct panvk_device *device,
                                         void *cmdbuf, void *pool,
                                         uint32_t index);

/* 往命令缓冲里录一次查询的开始。
 *
 * 用途：D3D12 的 BeginQuery（遮挡、二值遮挡、管线统计、流输出统计，管线统计 1
 *       另对网格图元生成池再录一次）落到这里。
 *       流输出统计按流号开始：流的报告按流分开累加，一次只开一条流。
 * 调用条件：device、cmdbuf 与 pool 非空；池是遮挡池、统计池、网格图元生成池或
 *       流输出统计池；这张命令缓冲正在录制；index 是池内的查询下标（越界由调用
 *       方核对）。stream 是流号：流输出统计池取 0～3（Vulkan 的
 *       maxTransformFeedbackStreams），其余池
 *       必须为 0。precise 为真时置
 *       VK_QUERY_CONTROL_PRECISE_BIT（PanVK 只在启用了 occlusionQueryPrecise 的
 *       设备上接受它）。reset 为真时先录一次 vkCmdResetQueryPool 复位这一个槽再
 *       开始：统计查询在渲染通道外开始，复位可以录在通道外；遮挡查询的一段可能
 *       在渲染通道内开始，那时命令缓冲里的复位不合法，因此遮挡传假，靠命令池在
 *       主机上复位自己的查询池。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED；池不是流输出
 *       统计池而 stream 不是 0、或流输出统计池的 stream 不小于 4 时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_begin_query(struct panvk_device *device, void *cmdbuf,
                                     void *pool, uint32_t index, bool precise,
                                     bool reset, uint32_t stream);

/* 往命令缓冲里录一次查询的结束。
 *
 * 用途：D3D12 的 EndQuery（遮挡、二值遮挡、管线统计、流输出统计，管线统计 1 另对
 *       网格图元生成池再录一次）落到这里。
 * 调用条件：device、cmdbuf 与 pool 非空；池是遮挡池、统计池、网格图元生成池或
 *       流输出统计池；这张命令缓冲正在录制；index 在同一张命令缓冲里刚刚开始过
 *       （Vulkan 要求开始与结束在同一张命令缓冲、同一段渲染通道里）。stream 与
 *       开始入口的同一参数相同：流输出统计池取开始时的流号，其余池必须为 0。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED；流号不合
 *       上面条件时写一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_end_query(struct panvk_device *device, void *cmdbuf,
                                   void *pool, uint32_t index, uint32_t stream);

/* 往命令缓冲里录一次查询结果的复制。
 *
 * 用途：D3D12 的 ResolveQueryData（五种查询）落到这里。管线统计 1 的网格图元池
 *       用同一个入口复制，步长按一条结果 8 字节核对。
 * 调用条件：device、cmdbuf、pool 与 buffer 非空；count 非 0；offset 与 stride 都
 *       按 8 字节对齐；stride 不小于该池一项结果的字节数（时间戳、遮挡与网格图元
 *       生成一项 8 字节，流输出统计一项 16 字节，管线统计一项是启用的统计位个数
 *       乘以 8）；
 *       first 加 count 不越过池的
 *       下标范围、offset 加 stride * count 不越过缓冲（越界由调用方按 64 位核算）。
 *       每条结果 64 位、等待。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_copy_query_results(struct panvk_device *device,
                                            void *cmdbuf, void *pool,
                                            uint32_t first, uint32_t count,
                                            VkBuffer buffer, uint64_t offset,
                                            uint64_t stride);

/* 往命令缓冲里绑一个计算着色器。
 *
 * 用途：D3D12 的派发之前把管线状态编出的着色器记进命令缓冲的计算状态。
 * 调用条件：device、cmdbuf 与 shader 非空；shader 是着色器一节的编译入口在
 *       本设备上编出的着色器；这张命令缓冲正在录制。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：着色器归编译入口的调用方，本入口只记下指针，不增减引用。 */
VkResult
panvk_d3d12_internal_cmd_bind_compute_shader(struct panvk_device *device,
                                             void *cmdbuf,
                                             struct panvk_shader *shader);

/* 往命令缓冲里录一次直接派发。
 *
 * 用途：D3D12 的 Dispatch 落到这里。
 * 调用条件：device 与 cmdbuf 非空；x、y、z 都非 0（D3D12 一侧对 0 维按规则
 *       跳过，不调用本节）；之前已用 cmd_bind_compute_shader 绑好计算着色器。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_dispatch(struct panvk_device *device, void *cmdbuf,
                                  uint32_t x, uint32_t y, uint32_t z);

/* 往命令缓冲里录一次间接派发。
 *
 * 用途：D3D12 的 ExecuteIndirect（只派发的命令签名）落到这里。
 * 调用条件：device、cmdbuf 与 buffer 非空；offset 按 4 字节对齐（Vulkan 间接
 *       派发的前置条件）；参数缓冲的越界由调用方按 64 位核算。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_dispatch_indirect(struct panvk_device *device,
                                           void *cmdbuf, VkBuffer buffer,
                                           uint64_t offset);

/* 一次间接执行要改的状态参数：前端按命令签名解出每一项，逐条命令交给下面的
 * draw_indirect_state 或 dispatch_indirect_state。
 *
 * kind 取下面四个宏之一：
 * - PUSH32：一条根常量，写到推常量的双字号 dst；
 * - INCR：递增常量，写命令序号 i 到推常量的双字号 dst（src_offset 不用）；
 * - VB：一个顶点缓冲视图，落到槽号 dst；
 * - IB：一个索引缓冲视图，dst 不用（一个签名最多一个）。
 * src_offset 是这一项的参数在一条命令里的字节偏移（参数缓冲的紧凑排布）。reserved
 * 写 0。布局由 D3D12 前端（d3d12_device.h）另写一份，两份相同由编译期断言核对。 */
#define PANVK_D3D12_ISTAT_PUSH32 1u
#define PANVK_D3D12_ISTAT_INCR 2u
#define PANVK_D3D12_ISTAT_VB 3u
#define PANVK_D3D12_ISTAT_IB 4u

struct panvk_d3d12_istat_op {
   uint32_t kind;
   uint32_t src_offset;
   uint32_t dst;
   uint32_t reserved;
};

/* 一次间接执行的补丁表与空视图的参数。ops 按一条命令里的参数次序排列，由前端在
 * 录制期间持有（本头只按指针读它）。后几项给顶点缓冲与索引缓冲的补丁用：
 * restart16 与 restart32 是这个签名改索引缓冲时两遍的图元重启开关；zero_vb 与
 * zero_vb_size 是设备级全零顶点缓冲（空视图）；zero_formats 按属性位置号给出
 * 未绑定槽换用的取零格式（VkFormat 的原值）。 */
#define PANVK_D3D12_ISTAT_MAX_OPS 128u

/* zero_formats 的项数：与顶点属性位置号的个数相同（D3D12 与 Vulkan 的顶点输入
 * 都是 32 项）。本头在此处还不能用下面图形一节的
 * PANVK_D3D12_GFX_VERTEX_ATTRIBUTE_COUNT，按同一个数写出。 */
#define PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT 32u

struct panvk_d3d12_istat_desc {
   uint32_t op_count;
   const struct panvk_d3d12_istat_op *ops;
   bool restart16;
   bool restart32;
   VkBuffer zero_vb;
   uint64_t zero_vb_size;
   uint32_t zero_formats[PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT];
};

/* 录一次改状态的命令签名里的间接派发。
 *
 * 用途：D3D12 的 ExecuteIndirect（计算命令签名，且签名改根参数）落到这里：驱动在
 *       CPU 上对 MaxCommandCount 条命令逐条录一次只含一条命令的间接派发，状态值
 *       由 PanVK 的打包处按 cmdbuf 的间接执行状态从本条命令的参数里补上。
 * 调用条件：device、cmdbuf、args_buffer、buffer 与 desc 非空；这张命令缓冲正在
 *       录制；四个偏移与两个步长按 4 字节对齐；desc 的补丁项不超过
 *       PANVK_D3D12_ISTAT_MAX_OPS 个，每项的 src_offset 对齐、加该项的字节数不超过
 *       stride；推常量与递增常量的 dst 小于 64，顶点槽小于 MAX_VBS，索引缓冲项不
 *       超过一个；本入口不接受顶点缓冲与索引缓冲项。max_count 为 0 时什么也不录。
 *       派发参数从 args_buffer 的 args_offset 加 i × args_stride 读（前端带计数
 *       缓冲时是改写过的临时缓冲），状态值从 buffer 的 offset 加 i × stride 读。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；缓冲句柄只在录制期间存进命令流。 */
VkResult
panvk_d3d12_internal_cmd_dispatch_indirect_state(
   struct panvk_device *device, void *cmdbuf, VkBuffer args_buffer,
   uint64_t args_offset, uint32_t args_stride, VkBuffer buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count,
   const struct panvk_d3d12_istat_desc *desc);

/* 设置或清除命令缓冲的谓词。
 *
 * 用途：D3D12 的 SetPredication 落到这里。谓词由 PanVK 的条件渲染状态表示：值非零
 *       时之后的绘制、派发与 meta 作业执行，为零时跳过。不调 Vulkan 的
 *       CmdBeginConditionalRenderingEXT 与 CmdEndConditionalRenderingEXT：D3D12 的
 *       谓词区间可以跨渲染通道的开与关，而 Vulkan 要求区间完整地在同一个子通道里
 *       或者完整地在通道外。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；buffer 非空时内部逻辑
 *       设备已启用 conditionalRendering，offset 按 4 字节对齐（GPU 读的是 32 位
 *       值）。buffer 为空表示清掉谓词，此时 offset 与 cover_meta 不参与判定。
 *       cover_meta 为真时 meta 的作业同样按谓词跳过，图形 meta 开通道时把
 *       DONT_CARE 提为 LOAD（整视图清除、拷贝与解析因此受谓词控制）。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；buffer 只在调用期间读取，GPU 执行到这里的命令时才读它的值。
 *       D3D12 要求的快照由调用方取得：先用一个计算着色器把 64 位谓词解析成这块
 *       缓冲里的 32 位值，再调本入口，此后本入口不再读源缓冲。 */
VkResult
panvk_d3d12_internal_cmd_set_predicate(struct panvk_device *device, void *cmdbuf,
                                       VkBuffer buffer, uint64_t offset,
                                       bool cover_meta);

/* 读回命令缓冲的谓词状态。
 *
 * 用途：单测核对上面入口设下的三项（是否开着、谓词缓冲的 GPU 地址、是否覆盖
 *       meta），不参与录制。
 * 调用条件：cmdbuf 非空且由内部逻辑设备取出；三个输出非空。
 * 返回：取到时返回真；参数为空、命令缓冲为空或运行中的架构不是 v10（本入口按
 *       v10 的命令缓冲布局读）时写一行原因并返回假，输出不改。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_cmd_predicate_for_test(VkCommandBuffer cmdbuf,
                                            bool *out_enabled,
                                            uint64_t *out_addr,
                                            bool *out_cover_meta);

/* 往命令缓冲里记强制采样数（D3D12 图形管线状态的 ForcedSampleCount）。
 *
 * 用途：D3D12 的图形管线状态建立之后、绘制之前把 ForcedSampleCount 记进命令
 *       缓冲。这一段的帧缓冲信息按它写 force_samples，帧缓冲描述符的
 *       sample_count 与 sample_pattern（pan_desc.c 的三档）、采样位置表、绘制
 *       描述符的 multisample_enable 与 sample_mask 都按它取。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制。count 只收 0、1、4、
 *       8、16（功能规范 3.5.6.1 节的合法值），其余取值按 0 记并写一行原因。
 *       一个渲染通道只有一个强制采样数：通道开始之后收到与通道里已用的取值
 *       不同的值时写一行原因（对象、旧值、新值）并保留通道里的取值，改变取值
 *       要结束通道并以新的取值重开（由前端负责）。同一个值可以重复设。
 * 返回：成功时 VK_SUCCESS；device 或 cmdbuf 为空、或运行中的架构不是 v10（本
 *       入口按 v10 的命令缓冲布局写）时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_set_forced_sample_count(struct panvk_device *device,
                                                 void *cmdbuf, uint32_t count);

/* 强制采样数填进三处描述符的取法。三者是纯函数，定义在本头里以便两份内部接口
 * 单测（只包含本头）逐值核对；名字不带 internal_ 前缀，它们不是入口。
 *
 * 三档的语义见 src/panfrost/lib/pan_desc.c 的 force_samples 一段，与 gallium 一侧
 * 的 pan_job.c、pan_cmdstream.c 相同（那一侧已上板）。取值为 0 时三者都按
 * 默认的取法，描述符与命令流因此与没有强制采样数时逐字节相同。 */

/* 入口收下的值：0、1、4、8、16 原样，其余按 0（不强制）。功能规范 3.5.6.1 节的
 * 合法值只有这五个；2 一类取值若按 4 光栅化，覆盖位数与应用设的值不同，因此不按
 * 最接近的值收。 */
static inline uint32_t
panvk_d3d12_forced_samples_record(uint32_t forced_sample_count)
{
   switch (forced_sample_count) {
   case 0:
   case 1:
   case 4:
   case 8:
   case 16:
      return forced_sample_count;
   default:
      return 0;
   }
}

/* 写进 pan_fb_info::force_samples 的值：0 按目标采样数，1 按单采样图样光栅化，
 * 大于 1 只存一个采样、按 N 采样图样光栅化。取值 1 配单采样目标时只有一个采样，
 * 与不强制等价，归 0（与 pan_job.c 的归一相同，dwm 一类调用方的命令流不变）。 */
static inline unsigned
panvk_d3d12_forced_samples_descriptor(uint32_t forced_sample_count,
                                      uint32_t nr_samples)
{
   if (forced_sample_count == 1 && nr_samples <= 1)
      return 0;
   return forced_sample_count;
}

/* 采样位置表的图样要用几个采样。表必须与帧缓冲描述符的 sample_pattern 是同一种
 * 图样：描述符取强制采样数时表仍按目标采样数取，光栅化就按另一张表上的点测
 * 覆盖。描述符取值大于 1 用强制采样数，等于 1 用单采样，0 用目标采样数
 * [参考: src/gallium/drivers/panfrost/pan_cmdstream.c 的
 * panfrost_fb_position_samples]。 */
static inline unsigned
panvk_d3d12_forced_samples_positions(unsigned descriptor_force_samples,
                                     uint32_t nr_samples)
{
   if (descriptor_force_samples > 1)
      return descriptor_force_samples;
   if (descriptor_force_samples == 1)
      return 1;
   return nr_samples > 1 ? nr_samples : 1;
}

/* 绘制描述符（DCD_FLAGS_0）的 multisample_enable：目标多采样或者带强制采样数时
 * 为 1。带强制采样数而目标是单采样时覆盖仍要按图样逐点算，关掉这一位硬件不按
 * 图样算覆盖。 */
static inline bool
panvk_d3d12_forced_samples_multisample_enable(bool multisample,
                                              unsigned descriptor_force_samples)
{
   return multisample || descriptor_force_samples > 0;
}

/* 绘制描述符（DCD_FLAGS_1）的 sample_mask，即应用的 SampleMask 进命令流的取法，
 * 规则与 gallium 的 pan_fs_dcd_sample_mask 相同 [参考:
 * src/gallium/drivers/panfrost/pan_fs_coverage.h]：
 * - 不带强制采样数：多重采样取 SampleMask，否则全 1（默认写法）；
 * - 带强制采样数且没有颜色渲染目标：SampleMask 不影响光栅化，取全 1；
 * - 取值 1：渲染目标可以是任意采样数，光栅化用单采样图样，SampleMask 逐位作用
 *   在输出采样上；
 * - 取值大于 1：渲染目标只能是单采样，唯一的输出采样是 0 号，0 号位在
 *   SampleMask 里时整个光栅化图样都参与。
 * multisample_enable 是上面那个函数的返回值：D3D11 一侧这两个取法用的是同一个
 * 值。 */
static inline uint16_t
panvk_d3d12_forced_samples_sample_mask(bool multisample_enable,
                                       unsigned descriptor_force_samples,
                                       bool color_attachment_bound,
                                       uint16_t sample_mask)
{
   if (descriptor_force_samples == 0)
      return multisample_enable ? sample_mask : 0xFFFF;

   if (!color_attachment_bound)
      return 0xFFFF;

   if (descriptor_force_samples == 1)
      return sample_mask;

   return (sample_mask & 1) ? 0xFFFF : 0;
}

/* ==========================================================================
 * 绘制（D12-RT-PASS，文档 rk3588gpu-win/docs/d3d12/render-targets/pass-inference/；
 *       D12-DRAW-DRAW，文档 rk3588gpu-win/docs/d3d12/draw/draws/；
 *       D12-DRAW-DYN，文档 rk3588gpu-win/docs/d3d12/draw/dynamic-state/；
 *       D12-RT-RSLV，文档 rk3588gpu-win/docs/d3d12/render-targets/resolve/；
 *       D12-DRAW-TCOPY，文档 rk3588gpu-win/docs/d3d12/draw/texture-copy/；
 *       D12-DRAW-TUCLR，文档 rk3588gpu-win/docs/d3d12/draw/texture-uav-clear/；
 *       D12-PVK-API，文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）
 *
 * 调用规则：
 *
 * - 命令缓冲来自命令一节：本节入口只往正在录制的命令缓冲里录命令，不取用、
 *   不结束、不提交命令缓冲，也不建池、查询池与缓冲。
 * - 附件图像与视图是纹理一节建出的对象：本节把它们当只读句柄，不读字段。
 * - 图形两段着色器是图形着色器一节的编译入口建出的对象：本节把它们当只读
 *   句柄，不读字段（绑定只把 vk 成员的地址交给命令缓冲）。
 * - 顶点与索引缓冲是内存一节的建缓冲入口建出的对象：本节把它们当只读句柄，
 *   不读字段；顶点与索引缓冲可为 VK_NULL_HANDLE（D3D12 的解除槽位与解除
 *   索引缓冲传空），PanVK 按地址 0、大小 0 处理。
 * - 变换反馈的缓冲与计数缓冲也是内存一节的建缓冲入口建出的对象：本节当只读句柄，
 *   不读字段。绑定时没给的槽由绑定入口换成内部设备的空缓冲（大小 0，Vulkan 要求
 *   每个句柄有效）；计数缓冲没给时按 Vulkan 的约定从 0 开始，结束不写回。
 * - 拷贝的图像与缓冲是纹理一节与内存一节建出的对象：本节把它们当只读句柄，
 *   不读字段。
 * - 解析的两张图像也是纹理一节建出的对象：解析一项读源图像与目的图像的
 *   samples、源图像的 format（struct vk_image 的字段），只用于核对，不改
 *   字段，其余同样当只读句柄。
 * - 渲染通道的起止、加载与存储由调用方推断：D3D12 没有渲染通道，分块渲染走
 *   动态渲染，推断的规则在 rk3588gpu-win/docs/d3d12/render-targets/pass-inference/。开通道
 *   的核对：颜色附件不超过 8 个，个数非 0 时颜色附件数组非空（个数非 0 配空
 *   数组 Vulkan 判无效；个数 0 配空数组与深度、模板的 NULL 都是合法的无
 *   附件），渲染区域非空，层数不小于 1，contents 一类 renderPass 语义的标志
 *   为 0；视图掩码非 0 时多视图特性须已启用，最高位小于物理设备的
 *   maxMultiviewViewCount（视图实例化的多视图通道）。
 * - 图像布局一律 VK_IMAGE_LAYOUT_GENERAL，只读深度模板用对应的只读布局
 *   （PanVK 不按布局做转换）。
 * - 设视口、设裁剪框与绑索引缓冲三个入口：取值的换算与合法化在前端（按
 *   vkd3d-proton 的 RSSetViewports、RSSetScissorRects 与 IASetIndexBuffer），
 *   入口只核对容量与空指针，不再核对取值。
 * - 参数不合法时写原因并返回 VK_ERROR_INITIALIZATION_FAILED；同一原因只写
 *   第一次。本节入口不加锁，同一命令缓冲的调用由调用方串行化（D3D12 录制中
 *   的列表由应用外部同步）。
 * ========================================================================== */

/* 开一次动态渲染的通道。
 *
 * 用途：D3D12 前端推断出这一次绘制开在哪些附件上之后，把通道的开落到
 *       PanVK 命令缓冲上；加载、存储与清除值按调用方换算的取值原样交。
 * 调用条件：device、cmdbuf 与 info 非空；这张命令缓冲正在录制；info 的
 *       颜色附件不超过 8 个，个数非 0 时颜色附件数组非空，渲染区域宽与高都
 *       非 0，层数不小于 1，contents 一类 renderPass 语义的标志为 0；viewMask
 *       非 0 时内部逻辑设备启用了 multiview 且最高位小于物理设备的
 *       maxMultiviewViewCount。附件视图是纹理一节的建视图入口建出的。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；info 与它指到的附件结构只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_begin_rendering(struct panvk_device *device,
                                         void *cmdbuf,
                                         const VkRenderingInfo *info);

/* 结束一次动态渲染的通道。
 *
 * 用途：D3D12 前端结束推断出的渲染通道。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；这张命令缓冲上
 *       已经开过通道，开与关的配平由调用方记账。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_end_rendering(struct panvk_device *device,
                                       void *cmdbuf);

/* 通道内按矩形清附件。
 *
 * 用途：D3D12 清除中带矩形的部分与并入通道的清除落到这里；整视图无矩形的
 *       清除由调用方按 LOAD_OP_CLEAR 的通道处理，不经本入口。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制且通道已开；
 *       count 非 0 且 attachments 非空，rect_count 非 0 且 rects 非空。
 * 返回：成功时 VK_SUCCESS；参数为空或个数为 0 时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；两个数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_clear_attachments(struct panvk_device *device,
                                           void *cmdbuf, uint32_t count,
                                           const VkClearAttachment *attachments,
                                           uint32_t rect_count,
                                           const VkClearRect *rects);

/* 把图像的区域拷进缓冲。
 *
 * 用途：D3D12 纹理到缓冲的拷贝（CopyTextureRegion 的源为纹理、目的为缓冲）
 *       落到这里。区域由调用方按 D3D12 的足迹换算好（缓冲偏移、行距、图像
 *       高度、子资源、图像偏移与尺寸），本入口不改写、不合并，按原样交给
 *       CmdCopyImageToBuffer2。
 * 调用条件：device、cmdbuf 与 info 非空；这张命令缓冲正在录制；
 *       info->srcImage 与 info->dstBuffer 非空；regionCount 非 0 且 pRegions
 *       非空；srcImageLayout 是 VK_IMAGE_LAYOUT_GENERAL（本节图像布局只有
 *       这一种）；每个区域的 imageSubresource 的 aspectMask 只有一位（多平面
 *       格式一次拷一个平面）、layerCount 非 0。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；info 与它指到的区域数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_copy_image_to_buffer(
   struct panvk_device *device, void *cmdbuf,
   const VkCopyImageToBufferInfo2 *info);

/* 把缓冲的区域拷进图像。
 *
 * 用途：D3D12 缓冲到纹理的拷贝落到这里；区域与核对同上一项，目的图像布局
 *       是 VK_IMAGE_LAYOUT_GENERAL。
 * 调用条件：device、cmdbuf 与 info 非空；这张命令缓冲正在录制；
 *       info->srcBuffer 与 info->dstImage 非空；regionCount 非 0 且 pRegions
 *       非空；dstImageLayout 是 VK_IMAGE_LAYOUT_GENERAL；每个区域的
 *       imageSubresource 的 aspectMask 只有一位、layerCount 非 0。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；info 与它指到的区域数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_copy_buffer_to_image(
   struct panvk_device *device, void *cmdbuf,
   const VkCopyBufferToImageInfo2 *info);

/* 图像之间的拷贝与 Blt 两类入口共用的子资源核对：aspectMask 只有一位、
 * layerCount 非 0。只看区域本身，不看图像；两个入口各自写拒绝原因。 */
static inline bool
panvk_d3d12_subresource_layers_ok(const VkImageSubresourceLayers *sub)
{
   return sub->layerCount != 0 && sub->aspectMask != 0 &&
          (sub->aspectMask & (sub->aspectMask - 1)) == 0;
}

/* 把一张图像的区域拷进另一张图像。
 *
 * 用途：D3D12 纹理之间的拷贝落到这里；两端的子资源、偏移与尺寸由调用方换算
 *       好，本入口按原样交给 CmdCopyImage2。
 * 调用条件：device、cmdbuf 与 info 非空；这张命令缓冲正在录制；
 *       info->srcImage 与 info->dstImage 非空；regionCount 非 0 且 pRegions
 *       非空；srcImageLayout 与 dstImageLayout 都是 VK_IMAGE_LAYOUT_GENERAL；
 *       每个区域两端的 aspectMask 各只有一位、layerCount 非 0。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；info 与它指到的区域数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_copy_image(struct panvk_device *device, void *cmdbuf,
                                    const VkCopyImageInfo2 *info);

/* 把一张多采样图像的区域解析进一张单采样图像。
 *
 * 用途：D3D12 的 ResolveSubresource、ResolveSubresourceRegion 与 Blt 的解析一路
 *       落到这里；区域、方式与两个转换位由调用方换算好，本入口按原样交给
 *       CmdResolveImage2（PanVK 经 vk_meta 的片元着色器逐像素合成样本）。
 * 调用条件：device、cmdbuf 与 info 非空；这张命令缓冲正在录制且不在渲染通道
 *       里；srcImage 与 dstImage 非空，两端布局都是 VK_IMAGE_LAYOUT_GENERAL；
 *       regionCount 非 0 且 pRegions 非空；每个区域两端的 aspectMask 相同、
 *       只有一位，layerCount 非 0；源图像采样数大于 1，目的图像采样数为 1；
 *       pNext 上可挂 VkResolveImageModeInfoKHR：resolveMode 取 SAMPLE_ZERO、
 *       AVERAGE、MIN、MAX 之一，stencilResolveMode 取 NONE、SAMPLE_ZERO、MIN、
 *       MAX 之一，flags 只可带 SKIP_TRANSFER_FUNCTION；源是整数格式时
 *       resolveMode 不得是 AVERAGE。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED，并写一行原因。
 * 所有权：不改所有权；info 与它指到的区域数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_resolve_image(struct panvk_device *device,
                                       void *cmdbuf,
                                       const VkResolveImageInfo2 *info);

/* 顶点属性位置号的个数上限：读回结构 vi_formats 的项数。与 Vulkan 运行时的
 * MESA_VK_MAX_VERTEX_ATTRIBUTES 相等（运行时的顶点输入状态数组也是 32 项），
 * 本头不引运行时的头，按同一个数在这里写死。 */
#define PANVK_D3D12_GFX_VERTEX_ATTRIBUTE_COUNT 32u

/* 一次图形状态读回交出的量（只供单测）。字段取设状态之后命令缓冲里的动态
 * 图形状态：剔除、填充与正面来自光栅化，深度测试与写入来自深度模板，颜色
 * 混合使能取附件 0，采样数取多重采样的光栅化采样数；视口个数与视口 0 的值
 * 来自视口状态，拓扑与图元重启来自输入装配，模板写掩码取正反两面（深度写
 * 入与模板写掩码是绘制路径在绘制前另设的量）。取值是 Vulkan 枚举的原值。
 * 深度写入、视口、拓扑、图元重启、模板写掩码与深度偏移都是设状态入口要求的
 * 十二项动态状态之一或其中一部分，设状态不写它们，读回交出的是命令缓冲的当前值
 * （绘制路径在绘制前按管线状态与只读 DSV 设）。patch_control_points 是第十项
 * （补丁控制点数）的当前值，绘制路径经设补丁控制点数的入口另设。
 * depth_bias_enable、depth_bias_constant_factor、depth_bias_clamp 与
 * depth_bias_slope_factor 是深度偏移的开关与三个值（绘制路径经设深度偏移的
 * 入口另设，动态状态清单把它们列为动态状态）；stencil_reference_front 与
 * stencil_reference_back 是正反两面的模板参考值（经设模板参考值的入口另设）。
 * vi_attributes_valid、vi_formats、vi_offsets 与 vi_binding_strides 取命令缓
 * 冲的动态顶点输入：第一项是属性的有效掩码（每一位一个位置号），第二、三项按位
 * 置号下标交出全部 32 个属性槽的格式与字节偏移（有效掩码之外的槽交出的是槽里残
 * 留的值，不读），第四项按绑定号下标交出全部 32 个顶点输入绑定的步长。单测据此
 * 核对设状态入口带下来的顶点输入、改写属性格式与偏移入口改过的值，以及绑定顶点
 * 缓冲设下的步长。 */
struct panvk_d3d12_gfx_state_info {
   VkCullModeFlags cull_mode;
   VkPolygonMode fill_mode;
   VkFrontFace front_face;
   bool depth_test_enable;
   bool depth_write_enable;
   bool color_blend_enable_0;
   VkSampleCountFlagBits rasterization_samples;
   uint32_t viewport_count;
   VkViewport viewport_0;
   VkPrimitiveTopology topology;
   VkBool32 primitive_restart_enable;
   uint32_t stencil_write_mask_front;
   uint32_t stencil_write_mask_back;
   uint32_t stencil_reference_front;
   uint32_t stencil_reference_back;
   bool depth_bias_enable;
   float depth_bias_constant_factor;
   float depth_bias_clamp;
   float depth_bias_slope_factor;
   uint32_t patch_control_points;
   uint32_t vi_attributes_valid;
   VkFormat vi_formats[PANVK_D3D12_GFX_VERTEX_ATTRIBUTE_COUNT];
   uint32_t vi_offsets[PANVK_D3D12_GFX_VERTEX_ATTRIBUTE_COUNT];
   uint32_t vi_binding_strides[PANVK_D3D12_GFX_VERTEX_ATTRIBUTE_COUNT];
};

/* 绑定图形各段着色器。
 *
 * 用途：D3D12 的图形管线状态在绘制前把图形着色器一节编出的各段交给命令
 *       缓冲；不建 VkPipeline，走 PanVK 自己的着色器对象路径。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；vertex 与 mesh 至少
 *       给一个（两者都给、网格段与顶点/外壳/域/几何段同给、只给任务段而没有
 *       网格段都写一行原因拒绝）；顶点管线的 vertex 非空，task 与 mesh 为空，
 *       hull、domain、geometry 与 fragment 可为空（没有细分、几何或片元着色器
 *       的图形管线）；网格管线的 vertex、hull、domain 与 geometry 为空，mesh
 *       非空，task 可空（没有放大段），fragment 可空（没有像素着色器）；
 *       hull 与 domain 同时给出或同时为空（只给一段写一行原因拒绝）；各段都是
 *       图形着色器一节的编译入口在本设备上编出的。
 * 返回：成功时 VK_SUCCESS；参数为空、段的组合不合上面条件或外壳与域只给一段
 *       时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；各段着色器归编译入口的调用方，本入口只把指针记进
 *       命令缓冲，不增减引用。 */
VkResult
panvk_d3d12_internal_cmd_bind_gfx_shaders(struct panvk_device *device,
                                          void *cmdbuf,
                                          struct panvk_shader *vertex,
                                          struct panvk_shader *task,
                                          struct panvk_shader *mesh,
                                          struct panvk_shader *hull,
                                          struct panvk_shader *domain,
                                          struct panvk_shader *geometry,
                                          struct panvk_shader *fragment);

/* 设状态入口要求的十二项动态状态。D3D12 的视口、裁剪框、混合系数、模板参考值、
 * 拓扑、图元重启、顶点步长与只读 DSV 下的深度模板写入都由绘制路径在绘制前按
 * 命令缓冲的当前值另设，这九项落进静态状态就会盖住这些动态值；补丁控制点数是
 * 第十项，绘制的补丁拓扑由它按"拓扑 − 32"另设（细分管线的所有绘制都经过）。
 * 深度偏移的开关与三个值是第十一、十二项：绘制路径在换管线状态后按管线状态的
 * 光栅化描述补设一次，RSSetDepthBias 另由入口设（与 vkd3d-proton 相同，D3D12
 * 驱动的表现就是"总是动态"，VulkanOn12.md）。
 * 清单只写在这里：前端（d3d12_draw_panvk.c）按它拼 VkPipelineDynamicStateCreate
 * Info，设状态入口（panvk_d3d12_draw.c）按它逐项核对，两侧用同一份。用法：
 * static const VkDynamicState x[] = { PANVK_D3D12_GFX_DYNAMIC_STATES }; */
#define PANVK_D3D12_GFX_DYNAMIC_STATES                                         \
   VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,  \
      VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_REFERENCE,    \
      VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,                                     \
      VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,                               \
      VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE,                            \
      VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, \
      VK_DYNAMIC_STATE_PATCH_CONTROL_POINTS_EXT,                               \
      VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE

/* 把一份 VkGraphicsPipelineCreateInfo 里的图形状态交给命令缓冲（不建
 * VkPipeline）。
 *
 * 用途：D3D12 的图形管线状态在第一次绘制或换状态时，把翻好的 Vulkan 状态
 *       交给 PanVK 的命令缓冲；绘制路径的动态状态（视口、拓扑等）在这份
 *       状态之上另设。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；info 非空，且：
 *       renderPass 为空；pNext 带 VkPipelineRenderingCreateInfo（渲染目标
 *       格式与采样数经它进入渲染通道状态，个数可以为 0）；
 *       pDynamicState 列出 PANVK_D3D12_GFX_DYNAMIC_STATES 的十二项且数组非空；
 *       打开 D3D12 深度范围时另列且只另列 VK_DYNAMIC_STATE_DEPTH_BOUNDS（共十三项）。
 *       缺一项或另列别的项都会让静态状态盖住绘制路径每次设的动态值；
 *       pStages 非空且至少一项顶点段；
 *       pRasterizationState 非空。pStages 里可以有外壳与域两段（成对；细分
 *       管线），出现时 pTessellationState 必须非空（pTessellationState 的
 *       patchControlPoints 在补丁控制点数是动态状态时不被读取），外壳与域只给
 *       一段或缺 pTessellationState 都写原因拒绝。info 只在调用期间读取。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合上面条件时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；不建 VkPipeline，也不保留指向 info 的指针。 */
VkResult
panvk_d3d12_internal_cmd_set_gfx_state(struct panvk_device *device, void *cmdbuf,
                                       const VkGraphicsPipelineCreateInfo *info);

/* 读回命令缓冲当前的图形状态（只供单测）。
 *
 * 用途：单测核对设状态入口交出的各字段落到了命令缓冲的动态状态上。
 * 调用条件：device 与 cmdbuf 非空；out 非空。
 * 返回：读到时为真并填好 out；参数为空时为假，out 不写。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_cmd_gfx_state_for_test(struct panvk_device *device,
                                            void *cmdbuf,
                                            struct panvk_d3d12_gfx_state_info *out);

/* 绑定顶点缓冲。
 *
 * 用途：D3D12 的 IASetVertexBuffers 换算出的绑定落到这里；带大小与步长，步长
 *       写进命令缓冲的动态状态（顶点步长是设状态入口要求的十二项动态状态之
 *       一）。个数上限的完整规则在前端（D3D12 的槽位上限、只刷管线状态引用
 *       到的绑定、查不到的地址解除槽位），本入口只守住内存一节的容量与运行
 *       时动态状态数组的容量。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；count 非 0 且四个
 *       数组非空；first 加 count 不超过设备的顶点输入绑定上限（PanVK 是
 *       16）；缓冲项可以是 VK_NULL_HANDLE（解除该槽位，PanVK 按地址 0、大小
 *       0 处理）；非空缓冲的 offset 与 size 由调用方按缓冲区间换算好，size
 *       可以是 VK_WHOLE_SIZE（按整条缓冲处理）。
 * 返回：成功时 VK_SUCCESS；参数为空、个数为 0 或区间超出上限时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；四个数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_bind_vertex_buffers(struct panvk_device *device,
                                             void *cmdbuf, uint32_t first,
                                             uint32_t count,
                                             const VkBuffer *buffers,
                                             const VkDeviceSize *offsets,
                                             const VkDeviceSize *sizes,
                                             const VkDeviceSize *strides);

/* 改写当前命令缓冲动态顶点输入里若干属性的格式与字节偏移。
 *
 * 用途：D3D12 的未绑定顶点缓冲槽取数全为 0、缺失的分量不按属性格式补缺省，且
 *       元素的 AlignedByteOffset 可以任意大；前端在未绑定槽上改绑固定大小的设备
 *       级全零缓冲，同时把使用该槽的属性格式换成取零格式（纯无符号整数取
 *       R32G32B32A32_UINT、纯有符号整数取 _SINT、其余取 _SFLOAT）、属性偏移改成
 *       0，使取数始终落在全零缓冲前 16 字节内；槽重新绑定后恢复管线状态的原格式
 *       与原偏移。绑定号与绑定步长不动。仅供 D3D12 前端在设过图形状态（设状态入
 *       口带下顶点输入）之后调用。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；formats 与 offsets 按
 *       位置号下标各给出 32 项（项数固定，没有个数参数）；location_mask 的每一
 *       位是一个要改写的属性位置号（位 0 是位置号 0），每个位置号都必须在当前
 *       顶点输入的属性有效掩码里（设状态入口带下来的），对应格式不能是
 *       VK_FORMAT_UNDEFINED。
 * 返回：成功时逐个改写 vi->attributes[位置号].format 与 offset，并置顶点输入的
 *       脏位（下一次绘制前 PanVK 按改后的格式与偏移重建顶点着色器的驱动集），
 *       返回 VK_SUCCESS；参数为空或 location_mask 为 0 时
 *       VK_ERROR_INITIALIZATION_FAILED；位置号不在有效掩码里或格式是
 *       VK_FORMAT_UNDEFINED 时写一行原因（位置号、格式与有效掩码）返回同一
 *       错误，不改任何字段。
 * 所有权：不改所有权；formats 与 offsets 只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_set_vertex_attribute_formats(
   struct panvk_device *device, void *cmdbuf, uint32_t location_mask,
   const VkFormat *formats, const uint32_t *offsets);

/* 绑定索引缓冲。
 *
 * 用途：D3D12 的 IASetIndexBuffer 换算出的绑定落到这里；带大小（维护 5 的
 *       CmdBindIndexBuffer2），大小写进命令缓冲的绘制状态。
 * 调用条件：取值的换算与合法化在前端，入口只核对空指针。device 与 cmdbuf
 *       非空；这张命令缓冲正在录制；index_type 是前端换好的
 *       VK_INDEX_TYPE_UINT16 或 VK_INDEX_TYPE_UINT32（D3D12 只有这两种索引
 *       大小，表外的索引格式由前端按 16 位处理）；buffer 可以是
 *       VK_NULL_HANDLE（解除索引缓冲，PanVK 按地址与大小 0 处理，0 大小的
 *       索引缓冲视图由前端换成解除）；offset 与 size 由调用方按缓冲区间换算
 *       好，size 可以是 VK_WHOLE_SIZE（按整条缓冲处理）。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_bind_index_buffer(struct panvk_device *device,
                                           void *cmdbuf, VkBuffer buffer,
                                           VkDeviceSize offset,
                                           VkDeviceSize size,
                                           VkIndexType index_type);

/* 设拓扑与图元重启。
 *
 * 用途：D3D12 的 IaSetTopology 换算出的拓扑与条带切断判定出的图元重启落到
 *       这里（两项都是设状态入口要求的十二项动态状态的一部分，绘制前由本入口
 *       另设）；带邻接的拓扑的拒绝在前端（归几何与流输出接线），本入口收一切
 *       合法的 Vulkan 拓扑枚举（补丁列表 VK_PRIMITIVE_TOPOLOGY_PATCH_LIST 由
 *       细分管线的绘制交来）。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；topology 是合法的
 *       Vulkan 拓扑枚举（PATCH_LIST 及以下）；restart_enable 非 0 为开。
 * 返回：成功时 VK_SUCCESS；参数为空或拓扑表外时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_set_topology(struct panvk_device *device, void *cmdbuf,
                                      VkPrimitiveTopology topology,
                                      VkBool32 restart_enable);

/* 设补丁控制点数。
 *
 * 用途：D3D12 的补丁拓扑（每补丁 1～32 个控制点）换算出的补丁控制点数落到
 *       这里（设状态入口要求的第十项动态状态，绘制的细分管线在绘制前由本
 *       入口另设；细分器按它取输入装配的补丁大小）。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；count 在 1 到物理
 *       设备报告的 maxTessellationPatchSize（PanVK 报 32）之间。
 * 返回：成功时 VK_SUCCESS；参数为空或 count 在范围之外时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_set_patch_control_points(struct panvk_device *device,
                                                  void *cmdbuf, uint32_t count);

/* 设视口（按个数）。
 *
 * 用途：D3D12 的 RSSetViewports 按 Y 翻转换算出的视口（高度取负，y 取
 *       TopLeftY 加 Height）落到这里；视口个数上限的规则在前端（D3D12 允许
 *       16 个）。
 * 调用条件：取值的换算与合法化在前端（Y 翻转与取值处理按 vkd3d-proton 的
 *       RSSetViewports），入口只核对容量与空指针。device 与 cmdbuf 非空；这张
 *       命令缓冲正在录制；count 非 0 且 viewports 非空，count 不超过运行时
 *       动态状态数组的容量（16）。
 * 返回：成功时 VK_SUCCESS；参数为空、个数为 0 或超出容量时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_set_viewports(struct panvk_device *device,
                                       void *cmdbuf, uint32_t count,
                                       const VkViewport *viewports);

/* 设裁剪框（按个数）。
 *
 * 用途：D3D12 的 RSSetScissorRects 换算出的裁剪框（RECT 换成偏移与宽高，右
 *       小于左或下小于上时宽高为 0）落到这里；裁剪框个数上限的规则与视口
 *       相同，在前端。
 * 调用条件：取值的换算与合法化在前端（负的左上角钳到 0 并缩短宽高、倒置
 *       RECT 折成宽高 0，按 vkd3d-proton 的 RSSetScissorRects），入口只核对
 *       容量与空指针。device 与
 *       cmdbuf 非空；这张命令缓冲正在录制；count 非 0 且 scissors 非空，
 *       count 不超过运行时动态状态数组的容量（16）。
 * 返回：成功时 VK_SUCCESS；参数为空、个数为 0 或超出容量时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_set_scissors(struct panvk_device *device,
                                      void *cmdbuf, uint32_t count,
                                      const VkRect2D *scissors);

/* 设混合系数。
 *
 * 用途：D3D12 的 OMSetBlendFactor 落到这里（混合系数是设状态入口要求的十二项
 *       动态状态之一，绘制前由本入口另设）；复位取缺省值 1、1、1、1 在
 *       前端。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；blend_constants
 *       非空（四个浮点）。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_set_blend_constants(struct panvk_device *device,
                                             void *cmdbuf,
                                             const float blend_constants[4]);

/* 设深度范围测试的两个动态界限。
 *
 * 用途：D3D12 的 OMSetDepthBounds 落到这里。只在 PSO 打开深度范围且列表界限有脏
 *       时由绘制路径调用；没有 DSV 时前端交 −FLT_MAX 与 +FLT_MAX。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制。两个浮点原样交，不钳位、
 *       不换 NaN，Min > Max 也照交。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_set_depth_bounds(struct panvk_device *device,
                                          void *cmdbuf,
                                          float min_depth_bounds,
                                          float max_depth_bounds);

/* 设模板参考值。
 *
 * 用途：D3D12 的 OMSetStencilRef 与 OMSetFrontAndBackStencilRef 落到这里。模板
 *       参考值是设状态入口要求的十二项动态状态之一，绘制前由本入口另设。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。
 * 写入方式：两面相等时录一条 FRONT_AND_BACK（与只有一个参考值时逐条相同），
 *       不等时 FRONT、BACK 各一条。 */
VkResult
panvk_d3d12_internal_cmd_set_stencil_reference(struct panvk_device *device,
                                               void *cmdbuf,
                                               uint32_t front,
                                               uint32_t back);

/* 设深度偏移的开关与三个值。
 *
 * 用途：D3D12 的 RSSetDepthBias 与绘制路径在换管线状态后按管线状态补设一次，都
 *       落到这里。深度偏移与开关是动态状态清单里的两项：管线状态的静态深度偏移
 *       因此不必随管线对象交，换状态后由绘制路径取管线状态的值重设。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制。四个值不做合法化：
 *       浮点按原值交（NaN 照交，与 vkd3d-proton 相同）。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 钳位：clamp 非 0 而内部逻辑设备没有启用 depthBiasClamp 时写一次原因，钳位按 0
 *       设、其余两项照设，返回 VK_SUCCESS——管线状态的 DepthBiasClamp 本可以非 0，
 *       整个拒绝会丢掉这次绘制的深度偏移。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_set_depth_bias(struct panvk_device *device,
                                        void *cmdbuf, VkBool32 enable,
                                        float constant, float clamp, float slope);

/* 设深度写入与模板写掩码。
 *
 * 用途：D3D12 绘制路径按管线状态的深度模板描述与只读 DSV 算出的写入落到
 *       这里（深度只读时深度写关、模板只读时写掩码为 0，否则取管线状态的
 *       值）；深度写入与模板写掩码都是设状态入口要求的十二项动态状态之一，
 *       静态状态不写它们。模板写掩码正反两面取同一个值（D3D12 只有一个写
 *       掩码）。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制；depth_write_enable
 *       非 0 为开。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_set_depth_stencil_write(struct panvk_device *device,
                                                 void *cmdbuf,
                                                 VkBool32 depth_write_enable,
                                                 uint32_t stencil_write_mask);

/* 录一次非索引绘制。
 *
 * 用途：D3D12 的 DrawInstanced 落到这里；个数为 0 的绘制由前端什么也不做，
 *       不经本入口。绘制拒绝（没设管线状态、根签名不符、拓扑不符、没有索
 *       引缓冲这类）也都在前端。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制且通道已开。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_draw(struct panvk_device *device, void *cmdbuf,
                              uint32_t vertex_count, uint32_t instance_count,
                              uint32_t first_vertex, uint32_t first_instance);

/* 录一次带索引绘制。
 *
 * 用途：D3D12 的 DrawIndexedInstanced 落到这里；个数为 0 的绘制由前端什么
 *       也不做，不经本入口。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制且通道已开。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_draw_indexed(struct panvk_device *device,
                                      void *cmdbuf, uint32_t index_count,
                                      uint32_t instance_count,
                                      uint32_t first_index,
                                      int32_t vertex_offset,
                                      uint32_t first_instance);

/* 录一次网格绘制。
 *
 * 用途：D3D12 的 DispatchMesh 落到这里，交给内部设备的
 *       vkCmdDrawMeshTasksEXT。三个组数的核对（任一维为 0 不发、任一维超过
 *       65535 或三维之积超过 2^22 拒绝）与谓词、视图实例化都在 D3D12 前端
 *       （d3d12_cmd_draw.c 的 d3d12_cmd_list_dispatch_mesh），本入口只核对象。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制且通道已开；当前绑定
 *       的图形管线含网格段（前端在建立管线状态与绘制前已经拒绝其余组合）。
 * 返回：成功时 VK_SUCCESS；参数为空时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_draw_mesh(struct panvk_device *device, void *cmdbuf,
                                   uint32_t group_count_x,
                                   uint32_t group_count_y,
                                   uint32_t group_count_z);

/* 录一次间接网格绘制（不带计数缓冲）。
 *
 * 用途：D3D12 的 ExecuteIndirect（DISPATCH_MESH 命令签名）落到这里，交给内部
 *       设备的 vkCmdDrawMeshTasksIndirectEXT；条数与三个组数由 GPU 执行时从参数
 *       缓冲读出，一条命令是 VkDrawMeshTasksIndirectCommandEXT（12 字节）。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制且通道已开；buffer 非空；
 *       offset 按 4 字节对齐；max_count 大于 1 时内部逻辑设备已启用
 *       multiDrawIndirect，且 stride 按 4 字节对齐、不小于一条命令的结构（条数
 *       为 1 时 Vulkan 忽略步长，不核对它）。参数缓冲的区间由调用方核对。
 * 返回：成功时 VK_SUCCESS（max_count 为 0 时什么也不录，同样回 VK_SUCCESS）；
 *       参数不合上面条件时写一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；缓冲句柄只在录制期间存进命令流，GPU 执行时读参数。 */
VkResult
panvk_d3d12_internal_cmd_draw_mesh_indirect(struct panvk_device *device,
                                            void *cmdbuf, VkBuffer buffer,
                                            uint64_t offset, uint32_t max_count,
                                            uint32_t stride);

/* 录一次带计数缓冲的间接网格绘制。
 *
 * 用途：与 panvk_d3d12_internal_cmd_draw_mesh_indirect 相同，条数改由 GPU 从
 *       计数缓冲读出（取计数与 max_count 的较小值），交给内部设备的
 *       vkCmdDrawMeshTasksIndirectCountEXT。
 * 调用条件：在上一条的基础上，count_buffer 非空、count_offset 按 4 字节对齐、
 *       内部逻辑设备已启用 drawIndirectCount；stride 无论条数都按 4 字节对齐且
 *       不小于一条命令的结构（Vulkan 对这个入口没有"条数为 1 时忽略步长"的
 *       例外）。计数缓冲的区间由调用方核对。
 * 返回：成功时 VK_SUCCESS（max_count 为 0 时什么也不录，同样回 VK_SUCCESS）；
 *       参数不合上面条件时写一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；两个缓冲的句柄只在录制期间存进命令流。 */
VkResult
panvk_d3d12_internal_cmd_draw_mesh_indirect_count(
   struct panvk_device *device, void *cmdbuf, VkBuffer buffer, uint64_t offset,
   VkBuffer count_buffer, uint64_t count_offset, uint32_t max_count,
   uint32_t stride);

/* 录一次间接绘制。
 *
 * 用途：D3D12 的 ExecuteIndirect（绘制与带索引绘制两类命令签名）落到这里：一次
 *       调用录进一条 Vulkan 的间接绘制命令，条数与参数由 GPU 执行时从参数缓冲
 *       读出，驱动不逐条展开、不改写参数。indexed 为真用带索引的两个入口，
 *       count_buffer 非空用带计数的两个入口。
 * 调用条件：device 与 cmdbuf 非空；这张命令缓冲正在录制且通道已开；buffer 与
 *       （带计数时）count_buffer 非空；offset 与 count_offset 按 4 字节对齐；
 *       stride 按 4 字节对齐且不小于一条命令的结构（条数为 1 时 Vulkan 忽略
 *       步长，不核对它）；max_count 大于 1 时内部逻辑设备已启用
 *       multiDrawIndirect，带计数时已启用 drawIndirectCount。参数缓冲的区间与
 *       带索引绘制要绑定的索引缓冲由调用方核对。
 * 返回：成功时 VK_SUCCESS（max_count 为 0 时什么也不录，同样回 VK_SUCCESS）；
 *       参数不合上面条件时写一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；缓冲句柄只在录制期间存进命令流，GPU 执行时读参数。 */
VkResult
panvk_d3d12_internal_cmd_draw_indirect(
   struct panvk_device *device, void *cmdbuf, bool indexed, VkBuffer buffer,
   uint64_t offset, VkBuffer count_buffer, uint64_t count_offset,
   uint32_t max_count, uint32_t stride);

/* 录一次改状态的命令签名里的间接绘制。
 *
 * 用途：D3D12 的 ExecuteIndirect（图形命令签名，且签名改根参数、顶点缓冲或索引
 *       缓冲）落到这里：驱动在 CPU 上对 MaxCommandCount 条命令逐条录一次只含一条
 *       命令的间接绘制（CmdDrawIndirect 或 CmdDrawIndexedIndirect，条数 1），状态值
 *       由 PanVK 的打包处按 cmdbuf 的间接执行状态从本条命令的参数里补上。
 * 调用条件：device、cmdbuf、buffer 与 desc 非空；这张命令缓冲正在录制且通道已开；
 *       offset、stride、action_offset 按 4 字节对齐；desc 的补丁项不超过
 *       PANVK_D3D12_ISTAT_MAX_OPS 个；action_offset 加一条动作参数的字节数（不带
 *       索引 16、带索引 20）不超过 stride；每项的 src_offset 按 4 字节对齐、加该项
 *       的字节数（根常量 4、顶点与索引缓冲 16）不超过 stride；推常量与递增常量的
 *       dst 小于 64，顶点槽小于 MAX_VBS，索引缓冲项不超过一个；indexed 为假时不
 *       接受索引缓冲项。count_buffer 非空时 count_offset 按 4 字节对齐，第 i 条
 *       命令执行当且仅当计数大于 i。buffer 与索引缓冲的区间由调用方核对；
 *       max_count 为 0 时什么也不录。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；缓冲句柄只在录制期间存进命令流。 */
VkResult
panvk_d3d12_internal_cmd_draw_indirect_state(
   struct panvk_device *device, void *cmdbuf, bool indexed, VkBuffer buffer,
   uint64_t offset, uint32_t stride, uint32_t action_offset, uint32_t max_count,
   VkBuffer count_buffer, uint64_t count_offset,
   const struct panvk_d3d12_istat_desc *desc);

/* 录一次改状态的命令签名里的间接网格绘制。
 *
 * 用途：D3D12 的 ExecuteIndirect（动作参数是 DISPATCH_MESH 的图形命令签名）落到
 *       这里：驱动在 CPU 上对 MaxCommandCount 条命令逐条录一次只含一条命令的间接
 *       网格绘制（CmdDrawMeshTasksIndirectEXT，条数 1），推常量与根视图的状态值由
 *       PanVK 的打包处按 cmdbuf 的间接执行状态从本条命令的参数里补上。三个组数由
 *       GPU 从参数缓冲读，CPU 不读。网格管线没有输入装配，因此不接受顶点与索引
 *       缓冲项，也没有索引格式与图元重启的两遍录制。
 * 调用条件：device、cmdbuf、buffer 与 desc 非空；这张命令缓冲正在录制且通道已开；
 *       offset、stride、action_offset 按 4 字节对齐；desc 的补丁项不超过
 *       PANVK_D3D12_ISTAT_MAX_OPS 个、只含根常量、递增常量与三种根视图（顶点与
 *       索引缓冲项写原因拒绝）；action_offset 加一条动作参数（12 字节，三个组数）
 *       不超过 stride；每项的 src_offset 按 4 字节对齐、加该项的字节数（根常量与
 *       根视图 4）不超过 stride；推常量与递增常量的 dst 小于 64。count_buffer 非空
 *       时 count_offset 按 4 字节对齐，第 i 条命令执行当且仅当计数大于 i。buffer
 *       的区间由调用方核对；max_count 为 0 时什么也不录。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；缓冲句柄只在录制期间存进命令流，GPU 执行时读参数。 */
VkResult
panvk_d3d12_internal_cmd_draw_mesh_indirect_state(
   struct panvk_device *device, void *cmdbuf, VkBuffer buffer, uint64_t offset,
   uint32_t stride, uint32_t action_offset, uint32_t max_count,
   VkBuffer count_buffer, uint64_t count_offset,
   const struct panvk_d3d12_istat_desc *desc);

/* 整张清除一张颜色图像。
 *
 * 用途：D3D12 纹理 UAV 清除里不带矩形的那一支落到这里：清除值由前端按视图
 *       格式换成 VkClearColorValue（整数格式放整数分量，浮点与规格化格式放
 *       浮点分量），本入口原样交给 CmdClearColorImage。带矩形的清除走通道内
 *       清附件，不经本入口。
 * 调用条件：device、cmdbuf、image 与 color 非空；这张命令缓冲正在录制；
 *       range_count 非 0 且 ranges 非空；layout 是 VK_IMAGE_LAYOUT_GENERAL
 *       （本节图像布局只有这一种）；每个范围的 aspectMask 只有颜色一位（多
 *       平面格式一次清一个平面）。
 * 返回：成功时 VK_SUCCESS；参数为空、取值为 0、layout 不是 GENERAL 或某个
 *       范围的 aspectMask 不是颜色一位时 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；color 与 ranges 只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_clear_color_image(
   struct panvk_device *device, void *cmdbuf, VkImage image,
   VkImageLayout layout, const VkClearColorValue *color, uint32_t range_count,
   const VkImageSubresourceRange *ranges);

/* 绑四个变换反馈缓冲。
 *
 * 用途：D3D12 的 SOSetTargets 落到这里：四个槽一次绑。没有绑定的槽传
 *       VK_NULL_HANDLE，本入口换成内部设备的一块 16 字节缓冲、偏移 0、大小 0：
 *       Vulkan 要求每个句柄有效，大小 0 让 PanVK 把这一路当"不捕获"。
 * 调用条件：device、cmdbuf、buffers、offsets 与 sizes 非空；这张命令缓冲正在
 *       录制；内部逻辑设备启用了 transformFeedback；变换反馈在这张命令缓冲上
 *       没有活动（Vulkan 的规定，由调用方记账，本入口不核对）。
 * 返回：成功时 VK_SUCCESS；参数为空或能力没有启用时写一行原因并回
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；三个数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_bind_xfb_buffers(struct panvk_device *device,
                                          void *cmdbuf,
                                          const VkBuffer buffers[4],
                                          const uint64_t offsets[4],
                                          const uint64_t sizes[4]);

/* 开始一次变换反馈。
 *
 * 用途：绘制准备在绑好流输出缓冲之后调到这里。四个计数缓冲一次给全，没给的槽传
 *       VK_NULL_HANDLE：这一路从 0 字节开始计数（Vulkan 的约定，计数由 GPU 在
 *       偏移槽上推进）。
 * 调用条件：device、cmdbuf 与 counters 非空；这张命令缓冲正在录制；内部逻辑设备
 *       启用了 transformFeedback；counter_offsets 非空时每项是 4 的倍数，为空时
 *       每项按 0 算。
 * 返回：成功时 VK_SUCCESS；参数为空、能力没有启用或某个非空偏移不是 4 的倍数时
 *       写一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；两个数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_begin_xfb(struct panvk_device *device, void *cmdbuf,
                                   const VkBuffer counters[4],
                                   const uint64_t counter_offsets[4]);

/* 结束一次变换反馈。
 *
 * 用途：换管线状态之前、`SOSetTargets` 时与渲染通道将关时调到这里，把四个流的
 *       偏移槽写回给了的计数缓冲（没给的槽不写回）。
 * 调用条件：与开始入口相同。
 * 返回：成功时 VK_SUCCESS；参数为空、能力没有启用或某个非空偏移不是 4 的倍数时
 *       写一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；两个数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_end_xfb(struct panvk_device *device, void *cmdbuf,
                                 const VkBuffer counters[4],
                                 const uint64_t counter_offsets[4]);

/* 取内部设备的 16 字节空缓冲：变换反馈的绑定入口把没有绑定的槽换成它。
 *
 * 用途：vkCmdBindTransformFeedbackBuffersEXT 要求每个句柄有效，而 D3D12 的空槽
 *       没有缓冲。这块缓冲随内部逻辑设备建拆（建设备时建、拆设备时拆）；绑定
 *       入口按偏移 0、大小 0 绑它，PanVK 一侧按"不捕获"处理。
 * 调用条件：逻辑设备已建好。
 * 返回：建好的那块缓冲；设备为空或建设备时没有建出这块缓冲时为 VK_NULL_HANDLE。
 * 所有权：不改所有权；句柄随设备销毁失效。 */
VkBuffer
panvk_d3d12_internal_xfb_null_buffer(struct panvk_device *device);

/* ==========================================================================
 * 纹理（D12-TEX-INTOP，文档 rk3588gpu-win/docs/d3d12/textures/image-interop/；
 *       D12-TEX-TVIEW，文档 rk3588gpu-win/docs/d3d12/textures/texture-views/；
 *       D12-PVK-API，文档 rk3588gpu-win/docs/d3d12/backend/internal-api/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；本节的入口都在建设备之后、拆逻辑设备之前调用。图像建在
 *   内存一节（D12-MEM-INTOP）导入的内存对象上，绑定的偏移与大小由调用方按
 *   D3D12 的放置规则保证；一个图像只绑一次，销毁之前不重绑。视图建在图像上，
 *   拆视图先于拆图像。
 * - 布局只有一份：修饰符（线性、u-interleaved、AFBC）、平面、大小与子资源
 *   布局都由 PanVK 的 panvk_image_init 决定，调用方不自己算布局。布局类别
 *   掩码挑选修饰符的路线：三类全允许时按 PanVK 的缺省修饰符路线选（可以选
 *   中 AFBC）；仅线性时按线性 tiling 建；掩码不允许 AFBC 时按修饰符列表
 *   {u-interleaved, 线性} 建；两个可显示掩码由本侧指定修饰符，供显示控制器
 *   扫描（见下面两个掩码的说明）；视频平面格式按唯一的一条视频线性路线建（见
 *   下面该掩码的说明）；显式修饰符路线按修饰符参数指定的一个修饰符建（见下面该
 *   掩码的说明）。掩码只收下面七个标准取值，其余取值按参数不合法拒绝。
 * - create_info 是调用方换算好的 VkImageCreateInfo（D3D12 的纹理描述到建图
 *   像参数的换算在前端，模块文档 rk3588gpu-win/docs/d3d12/textures/layouts/）；本节不改
 *   它的内容，也不在调用返回之后保留指向它的指针。布局类别常量的取值与
 *   前端 d3d12_layout_rules.h 的 D3D12_IMAGE_LAYOUT_* 相等，前端适配文件用
 *   static_assert 核对。
 * - 查询与建立走同一套判定：先经 panvk_GetPhysicalDeviceImageFormatProperties2
 *   判可建（不可建时写原因返回 VK_ERROR_FORMAT_NOT_SUPPORTED），再由
 *   panvk_image_init 建布局（检查它的返回值，不走 PanVK 只有 assert 的路径）。
 *   查询按 panvk_GetDeviceImageSubresourceLayoutKHR 的写法建临时图像，不建
 *   Vulkan 对象。
 * - 只读：调用方把 VkImage 当不透明句柄。子资源的偏移、大小、行距、片距、
 *   层距与 AFBC 头部区间经 image_subresource 取；图像的 GPU 地址取
 *   image_create 回的 out_address（内存对象的地址加偏移）。
 * - 所有权：建成的图像归调用方，用 image_destroy 销毁；图像引用内存对象的
 *   存储，销毁图像不改变内存对象。建立失败不留对象：绑定失败先销毁图像，
 *   偏移加大小超过内存对象时不绑定直接销毁。
 * - 参数不合法时写原因并返回 VK_ERROR_INITIALIZATION_FAILED；同一原因只写
 *   第一次。本节入口不加锁，同一图像的建、查、拆由调用方串行化；同一图像的
 *   视图建、拆也由调用方串行化。
 * - 视图的两项（D12-TEX-TVIEW）经设备分发表 CreateImageView 与
 *   DestroyImageView 建拆，与 PanVK 自己建视图走同一条路；交出的两份 32 字节
 *   硬件描述从视图自己的 descs 复制（SRV 用纹理描述，UAV 用存储描述，前端按
 *   视图类别挑），字节就是 PanVK 为这个视图写下的（描述里的数据地址指向
 *   视图自己的描述表，同一图像上的两个视图只在这一字段上不同）。视图参数
 *   只在调用期间读取。深度模板图像建时没有挂格式列表（D3D12 深度族的视图格式
 *   不能构成合法的 VkImageFormatListCreateInfo），视图格式由调用方按同族
 *   换算，单个平面的视图由 PanVK 的建视图路径改写成单平面格式。
 * ========================================================================== */

/* 布局类别：PanVK 选出的修饰符按这三类交回。取值与前端
 * d3d12_layout_rules.h 的 D3D12_IMAGE_LAYOUT_* 相等（前端适配文件有编译期
 * 核对），本头不引前端的头。 */
#define PANVK_D3D12_IMAGE_LAYOUT_LINEAR (1u << 0)
#define PANVK_D3D12_IMAGE_LAYOUT_U_INTERLEAVED (1u << 1)
#define PANVK_D3D12_IMAGE_LAYOUT_AFBC (1u << 2)

/* 布局类别掩码的七个标准取值。提交纹理与带 RT、DS 的放置纹理全允许；不带
 * RT、DS 的放置纹理不用 AFBC；CPU 可见堆上的纹理与行主序描述只允许线性。
 * 后四个是整值比较的路线，不是类别集合：两个可显示资源的路线由本侧指定修饰符，
 * 显示控制器才能扫描（D12-PRES-DISP，模块文档 rk3588gpu-win/docs/d3d12/textures/layouts/ 的
 * "可显示路线"）；视频平面格式的路线同样由本侧指定修饰符（两个平面各一项）；
 * 显式修饰符路线按修饰符参数指定的那一个修饰符建。 */
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_ALL                                    \
   (PANVK_D3D12_IMAGE_LAYOUT_LINEAR |                                        \
    PANVK_D3D12_IMAGE_LAYOUT_U_INTERLEAVED |                                 \
    PANVK_D3D12_IMAGE_LAYOUT_AFBC)
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_NO_AFBC                                \
   (PANVK_D3D12_IMAGE_LAYOUT_LINEAR |                                        \
    PANVK_D3D12_IMAGE_LAYOUT_U_INTERLEAVED)
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_LINEAR_ONLY                            \
   (PANVK_D3D12_IMAGE_LAYOUT_LINEAR)
/* 可显示 AFBC：修饰符列表只含 AFBC 16×16、SPARSE、YTR
 * （DRM_FORMAT_MOD_ARM_AFBC 的 0x0800000000000051），PanVK 只按这一种修饰符
 * 建；格式与描述不能按它建时写原因返回失败，不进只有 assert 的修饰符选择路。 */
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_AFBC (1u << 3)
/* 可显示线性：按显式修饰符（线性）建，行距取 create_info 的 pNext 链上
 * VkImageDrmFormatModifierExplicitCreateInfoEXT 的 pPlaneLayouts[0].rowPitch
 * （前端 d3d12_texture_panvk.c 从建图像参数的 row_pitch 转交）。 */
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_DISPLAYABLE_LINEAR (1u << 4)
/* 视频平面格式（NV12、P010）：按显式修饰符（线性）建一个两平面的图像，两个平面的
 * 偏移、行距与层距取 pNext 链上显式修饰符的 pPlaneLayouts（前端从建图像参数的布局
 * 转交）。视频单元按"每层亮度后接色度"取参考帧，PanVK 的自然布局不满足，因此这一
 * 路线的平面偏移与层距都由前端指定；多层时每个平面都必须给层距（arrayPitch），
 * 与 pan_layout.c 的 wsi_array_stride_B 同一口径。 */
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_VIDEO_LINEAR (1u << 5)
/* 显式修饰符：按调用方指定的一个修饰符建。跨 API 共享的纹理按描述块记下的修饰符
 * 重建，修饰符是 PanVK 自己在查询时选出的那一个；前端从建图像参数的 modifier 与
 * row_pitch 转交（d3d12_texture_panvk.c）：
 *   - 线性且带行距时按显式修饰符建（pNext 链上的
 *     VkImageDrmFormatModifierExplicitCreateInfoEXT，单 mip 单层）；
 *   - 其余按只含这一个修饰符的列表建（VkImageDrmFormatModifierListCreateInfoEXT）。
 * 只收线性、AFBC 与 16x16 交错三种：描述块（rk3588gpu-win/docs/d3d12/sharing/shared-resources/）
 * 只携带这三种，前端也只交这三种；其余写原因拒绝。 */
#define PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER (1u << 6)

/* 一次图像查询交回的量。size 是各平面合起来的总字节数（与
 * panvk_GetImageMemoryRequirements2 的非稀疏大小同口径）；alignment 是内存
 * 要求的对齐（PanVK 对非稀疏图像一律 4096）；layout 是 PanVK 选出的修饰符
 * 归类后的单个类别位；plane_count 是平面数（带模板的深度格式自 v9 起拆成
 * 两个平面）。
 *
 * modifier 是 PanVK 为这个描述选出的修饰符原值（64 位 DRM 修饰符）。共享的纹理
 * 按它重建（PANVK_D3D12_IMAGE_LAYOUT_MASK_EXPLICIT_MODIFIER），创建方也把它记进
 * 描述块。
 *
 * shared_layout_match 回答"这个图像的布局与两个前端共用的布局函数
 * （pan_wddm_shared_layout）按同一组属性算出的布局是否逐级逐平面相同"：偏移、
 * 行距、层距与总大小全相同为真。为假时 shared_layout_diff 是第一处不同的字段名
 * （英文，静态字符串，如 "data size"、"level 2 offset"），为真时为空。逐字节相同
 * 才能让另一侧的 API 按同一个布局打开这块分配，因此这个回答只说布局，不涉及
 * 修饰符本身（修饰符在 modifier 里各自核对）。 */
struct panvk_d3d12_image_info {
   uint64_t size;
   uint64_t alignment;
   uint32_t layout;
   uint32_t plane_count;
   uint64_t modifier;
   bool shared_layout_match;
   const char *shared_layout_diff;
};

/* 一个子资源的布局。offset、size、row_pitch、depth_pitch 与 array_pitch 的
 * 口径与 panvk_GetImageSubresourceLayout2 相同：offset 是子资源数据在图像里
 * 的偏移（相对图像的起点，不含图像绑在内存对象里的偏移）；AFBC 的 row_pitch
 * 按超级块计。afbc_header_offset 与 afbc_header_size 只在 PanVK 选出 AFBC
 * 时非 0：头部区间从子资源的起点开始（头部先于载荷），字节数到载荷起点为
 * 止（含头部之后为满足载荷对齐的垫）；三维图像的子资源不区分 Z 片，这里给
 * 第一个 Z 片的头部区间，其余 Z 片的头部按 depth_pitch 推进。 */
struct panvk_d3d12_subresource_info {
   uint64_t offset;
   uint64_t size;
   uint64_t row_pitch;
   uint64_t depth_pitch;
   uint64_t array_pitch;
   uint64_t afbc_header_offset;
   uint64_t afbc_header_size;
};

/* 不建图像，回答这一描述在给定布局类别掩码下的大小、对齐、布局类别与平面数。
 *
 * 用途：为 D3D12 前端的分配信息入口提供 PanVK 的回答（分配信息在建资源之前
 *       取，覆盖之后任何放置方式下建立的结果）。
 * 调用条件：逻辑设备已建好；create_info 与 out_info 非空；layout_mask 是
 *       上面七个标准掩码之一。create_info 只在调用期间读取；可显示线性掩码
 *       还要求 pNext 链上有显式线性修饰符（行距非 0），可显示 AFBC 掩码要求
 *       描述能按 AFBC 16×16 扫描，显式修饰符掩码要求 pNext 链上有一个线性显式
 *       修饰符（带行距）或一个只含一个修饰符的列表。
 * 返回：成功时 VK_SUCCESS 并填好 out_info；参数为空或掩码不是标准取值时
 *       VK_ERROR_INITIALIZATION_FAILED；可显示掩码的修饰符不能用于这一描述
 *       （格式、形状或显式修饰符不合要求）时 VK_ERROR_FORMAT_NOT_SUPPORTED
 *       或 VK_ERROR_INITIALIZATION_FAILED，并写一行原因；PanVK 判这一描述
 *       不可建（格式不支持、尺寸、mip、层数或采样数超过 PanVK 的上限）时
 *       VK_ERROR_FORMAT_NOT_SUPPORTED；建布局失败时返回
 *       panvk_image_init 的 VkResult。失败时 out_info 不写。
 * 所有权：不改所有权，不建 Vulkan 对象。 */
VkResult
panvk_d3d12_internal_image_query(struct panvk_device *device,
                                 const VkImageCreateInfo *create_info,
                                 unsigned layout_mask,
                                 struct panvk_d3d12_image_info *out_info);

/* 不建图像，回答这一描述能不能按显式修饰符掩码建（后端表"能否用显式修饰符"
 * 一项的实现）。
 *
 * 用途：D3D12 前端在建共享描述之前问这一形状能不能按显式修饰符建；回答"不能"
 *       时前端按普通布局建、描述块不带资源，因此这一问本身不能写拒绝行。
 * 调用条件：逻辑设备已建好；create_info 与 out_reason 非空；create_info 的 pNext
 *       链上有一个线性显式修饰符（带行距）或一个只含一个修饰符的列表，修饰符是
 *       线性、AFBC 或 16x16 交错之一（与显式修饰符掩码的查询、建立同一要求）。
 *       create_info 只在调用期间读取。
 * 返回：成功时 VK_SUCCESS，*out_reason 为空；形状不能用时
 *       VK_ERROR_FORMAT_NOT_SUPPORTED，*out_reason 指向一句英文原因（静态串，
 *       与查询、建立入口的拒绝原因同一组），不写日志；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED，*out_reason 为空。判定条件与
 *       panvk_d3d12_internal_image_query、_create 的显式修饰符掩码一路相同。
 * 所有权：不建 Vulkan 对象，不改所有权。 */
VkResult
panvk_d3d12_internal_image_explicit_usable(
   struct panvk_device *device, const VkImageCreateInfo *create_info,
   const char **out_reason);

/* 查询与建立判可建时两类拒绝（格式查询失败、超出上限）的出现次数。只供单测。
 *
 * 用途：核对仅线性掩码下的失败与其它掩码下的拒绝分开计数。每类第一次出现时
 *       写一行原因，之后只计数；某类计数为 1，说明那一次写出了原因行。
 * 调用条件：out 非空。
 * 所有权：不改所有权。 */
struct panvk_d3d12_image_buildable_log_counts {
   uint32_t format;        /* 全部类别或去 AFBC 掩码下格式查询失败 */
   uint32_t limits;        /* 全部类别或去 AFBC 掩码下超出上限 */
   uint32_t linear_format; /* 仅线性掩码下格式查询失败 */
   uint32_t linear_limits; /* 仅线性掩码下超出上限 */
};

void
panvk_d3d12_image_buildable_log_counts_for_test(
   struct panvk_d3d12_image_buildable_log_counts *out);

/* 图像入口的各类日志计数清零，下一次失败重新写原因行。只供单测，调用时没有
 * 其它线程在调用图像入口。 */
void
panvk_d3d12_image_reset_log_for_test(void);

/* 图像入口的拒绝按原因串登记，回答查询（create 为假）或建立（create 为真）
 * 入口自上次清零以来登记了几种原因：每种原因各写第一次，种数即写出的原因行
 * 数。只供单测。 */
unsigned
panvk_d3d12_image_reason_kinds_for_test(bool create);

/* 在内存对象的偏移上建一个图像并绑定。
 *
 * 用途：为 D3D12 前端的提交与放置纹理提供 PanVK 的 VkImage。
 * 调用条件：逻辑设备与内存对象已建好；create_info、out_image 与 out_address
 *       非空；layout_mask 是上面七个标准掩码之一；offset 加本入口要建出的
 *       大小不超过内存对象的大小。create_info 只在调用期间读取；可显示线性
 *       掩码还要求 pNext 链上有显式线性修饰符（行距非 0），可显示 AFBC 掩码
 *       要求描述能按 AFBC 16×16 扫描，显式修饰符掩码要求 pNext 链上有一个线性
 *       显式修饰符（带行距）或一个只含一个修饰符的列表。建出之后按
 *       pan_wddm_shared_layout 核一次布局（查询入口用的同一组比较），不相同的
 *       第一处字段写一行原因；建立本身不因布局不同而失败（共享的描述块由调用方
 *       按查询入口的回答填）。
 * 返回：成功时 VK_SUCCESS，经 out_image 交出图像、经 out_address 交出图像
 *       的 GPU 地址（内存对象的地址加 offset）；参数为空或掩码不是标准取值
 *       时 VK_ERROR_INITIALIZATION_FAILED；可显示掩码的修饰符不能用于这一
 *       描述时 VK_ERROR_FORMAT_NOT_SUPPORTED 或
 *       VK_ERROR_INITIALIZATION_FAILED，并写一行原因；PanVK 判不可建时
 *       VK_ERROR_FORMAT_NOT_SUPPORTED；偏移加大小超过内存对象时
 *       VK_ERROR_INITIALIZATION_FAILED；建图像或绑定失败时返回它的 VkResult。
 *       绑定失败时 PanVK 一侧先销毁已经建好的图像。
 * 所有权：成功之后图像归调用方，用 panvk_d3d12_internal_image_destroy 销毁；
 *       图像引用内存对象的存储，销毁图像不改变内存对象。 */
VkResult
panvk_d3d12_internal_image_create(struct panvk_device *device,
                                  const VkImageCreateInfo *create_info,
                                  unsigned layout_mask, VkDeviceMemory memory,
                                  uint64_t offset, VkImage *out_image,
                                  uint64_t *out_address);

/* 拆掉建图像入口建出来的图像。
 *
 * 用途：销毁图像对象，不改变它绑定的内存对象。
 * 调用条件：device 或 image 为空时什么也不做。
 * 所有权：销毁之后图像不再可用。 */
void
panvk_d3d12_internal_image_destroy(struct panvk_device *device, VkImage image);

/* 读图像的一个子资源的布局。
 *
 * 用途：为 D3D12 前端的子资源信息入口与拷贝路线提供 PanVK 的布局。
 * 调用条件：image 是本节建图像入口建出来的；out_info 非空；plane、mip_level
 *       与 array_layer 各在图像的平面数、mip 级数与层数之内。平面的编号：
 *       0 是颜色或深度平面，带模板的深度格式的模板平面在末位（平面 1）。
 *       三维图像只有一层，array_layer 传 0。
 * 返回：成功时 VK_SUCCESS 并填好 out_info；参数为空或下标越界时
 *       VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_image_subresource(struct panvk_device *device,
                                       VkImage image, unsigned plane,
                                       unsigned mip_level, unsigned array_layer,
                                       struct panvk_d3d12_subresource_info *out_info);

/* 一个格式的能力。三组特性位与采样数掩码都由 PanVK 的物理设备查询回答：最优与
 * 线性 tiling 两组取值同 VkFormatFeatureFlags2（PanVK 对两种 tiling 写同一份
 * 回答，两组总相等），buffer 同样是 VkFormatFeatureFlags2；sample_counts 是二维
 * 最优图像的采样数掩码，取值同 VkSampleCountFlags（1、2、4、8、16 的位组合）。
 * 本结构用整数装这两类位，前端另有一份同口径的结构。 */
struct panvk_d3d12_format_features {
   uint64_t optimal_tiling;
   uint64_t linear_tiling;
   uint64_t buffer;
   uint32_t sample_counts;
};

/* 回答一个 Vulkan 格式的能力。
 *
 * 用途：为 D3D12 前端的格式能力入口与多重采样质量入口提供 PanVK 的回答，前端
 *       不自己算特性位与采样档。
 * 调用条件：逻辑设备已建好；out 非空。format 是 Vulkan 格式；没有对应格式时传
 *       VK_FORMAT_UNDEFINED，四组量都为 0。
 * 返回：成功时 VK_SUCCESS 并填好 out；device 或 out 为空时
 *       VK_ERROR_INITIALIZATION_FAILED 并写一行原因（同一原因只写第一次）。
 *       格式在本机不受支持不是失败：三组特性位为 0，二维最优图像也建不了时
 *       采样数掩码为 0。
 * 所有权：不改所有权，不建 Vulkan 对象，不加锁。 */
VkResult
panvk_d3d12_internal_format_features(struct panvk_device *device,
                                     VkFormat format,
                                     struct panvk_d3d12_format_features *out);

/* 一份硬件纹理描述的字节数。取值是 Valhall 的纹理描述（genxml 的 Texture
 * 结构，8 个 32 位字）；v10、v12、v13 的布局逐字段一致，本头按同一取值交出。 */
#define PANVK_D3D12_IMAGE_VIEW_DESC_BYTES 32

/* 一次视图建立的参数。aspects 是 subresourceRange 的 aspectMask（深度与模板
 * 平面的切片按它分开）；level_count 与 layer_count 是明确的个数，不支持"取
 * 剩余"的写法。format 必须带 aspects 覆盖的 aspect（深度平面的视图可以传图像
 * 自己的深度模板格式，单平面格式由 PanVK 的建视图路径改写）；与图像格式同族的
 * 核对归前端（D3D12 的规则），本节不重做。components 原样交给 Vulkan 的分量
 * 映射，IDENTITY 由 Vulkan 运行时展开。
 *
 * usage 是视图用途（VkImageViewUsageCreateInfo），按视图类别只给一位：SRV 为
 * SAMPLED，UAV 为 STORAGE，RTV 为 COLOR_ATTACHMENT，DSV 为
 * DEPTH_STENCIL_ATTACHMENT；须落在图像在所看 aspect 上的用途之内。0 表示不挂
 * 用途结构，视图取图像在所看 aspect 上的全部用途（PanVK 一侧的单测用）。PanVK
 * 只在带 STORAGE 的视图上写存储描述。
 *
 * z_slice_offset 与 z_slice_count 只用于三维视图的存储描述（D3D12 三维 UAV 的
 * FirstWSlice 与 WSize）：count 非 0 时挂 VkImageViewSlicedCreateInfoEXT，
 * 存储描述的 z=0 落在第 z_slice_offset 片、深度为 z_slice_count；count 为 0
 * 时取这一级的全部 z 片。PanVK 不对应用报 VK_EXT_image_sliced_view_of_3d，这一
 * 结构只经本入口使用。
 *
 * min_lod 是采样视图的最小 LOD（D3D12 SRV 的 ResourceMinLODClamp），按图像的
 * mip 号计（不减视图的第一级）。大于 0 时挂 VkImageViewMinLodCreateInfoEXT，
 * 须不超过视图的最后一级；PanVK 的建视图路径把它换成视图空间写进纹理描述的
 * Minimum LOD（pan_min_lod_view_space）。0 表示不钳制。PanVK 不对应用报
 * VK_EXT_image_view_min_lod，这一结构同样只经本入口使用。 */
struct panvk_d3d12_image_view_params {
   VkImage image;
   VkFormat format;
   VkImageViewType type;
   VkImageAspectFlags aspects;
   uint32_t base_mip_level;
   uint32_t level_count;
   uint32_t base_array_layer;
   uint32_t layer_count;
   VkComponentMapping components;
   VkImageUsageFlags usage;
   uint32_t z_slice_offset;
   uint32_t z_slice_count;
   float min_lod;
};

/* 一次视图建立交出的两份硬件描述。texture 是采样视图（SRV）用的纹理描述，
 * storage 是存储视图（UAV）用的存储描述；字节布局是 Valhall 的纹理描述，
 * 本头不引 genxml 的头，用字节装。视图用途不带 STORAGE 时 PanVK 不写存储
 * 描述，storage 交全 0。 */
struct panvk_d3d12_image_view_descs {
   uint8_t texture[PANVK_D3D12_IMAGE_VIEW_DESC_BYTES];
   uint8_t storage[PANVK_D3D12_IMAGE_VIEW_DESC_BYTES];
};

/* 为一个纹理视图建 PanVK 的 VkImageView，交出视图句柄与两份 32 字节描述。
 *
 * 用途：为 D3D12 前端的 SRV 与 UAV 记录载荷提供 PanVK 的视图与硬件描述，
 *       描述就是 PanVK 为这个视图写下的字节（不重算、不改写）。
 * 调用条件：逻辑设备与图像已建好；params、out_view 与 out_descs 非空；
 *       image 非空；type 与图像的类型相容（一维看一维，二维看二维，三维看
 *       三维，二维看三维图像要有 2D_ARRAY_COMPATIBLE 位，立方要有
 *       CUBE_COMPATIBLE 位）；aspects 非 0 且都落在图像的 aspect 里；format
 *       非 VK_FORMAT_UNDEFINED 且带 aspects 覆盖的 aspect；level_count 与
 *       layer_count 非 0，mip 与层的范围不超出图像；三维视图的层范围是 0 与
 *       1，z 片范围不超出这一级的深度；二维视图看三维图像时只有一级 mip，层按
 *       这一级的 z 片数核对；usage 落在图像在所看 aspect 上的用途之内；
 *       min_lod 不是 NaN、不小于 0、不超过视图的最后一级。
 *       纹理描述总能写出（PanVK 对采样、附件与存储用途的视图都写纹理描述，
 *       附件视图的那一份供预载逻辑用）；存储描述只在 usage 带 STORAGE 时写。
 *       params 只在调用期间读取。
 * 返回：成功时 VK_SUCCESS，经 out_view 交出视图、经 out_descs 交出两份描述；
 *       参数不合法 VK_ERROR_INITIALIZATION_FAILED；建视图失败返回它的
 *       VkResult。
 * 所有权：成功之后视图归调用方，用 panvk_d3d12_internal_image_view_destroy
 *       销毁；视图引用图像的存储，销毁视图不改变图像。 */
VkResult
panvk_d3d12_internal_image_view_create(
   struct panvk_device *device,
   const struct panvk_d3d12_image_view_params *params, VkImageView *out_view,
   struct panvk_d3d12_image_view_descs *out_descs);

/* 拆掉建视图入口建出来的视图。
 *
 * 用途：销毁视图对象。
 * 调用条件：device 或 view 为空时什么也不做；拆视图先于拆它引用的图像。
 * 所有权：销毁之后视图不再可用。 */
void
panvk_d3d12_internal_image_view_destroy(struct panvk_device *device,
                                        VkImageView view);

/* ==========================================================================
 * 呈现（D12-PRES-DXGI，文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/ 与
 * rk3588gpu-win/docs/d3d12/draw/texture-copy/）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；命令缓冲来自命令一节且正在录制，两个图像是纹理一节建出的
 *   对象。入口在建设备之后、拆逻辑设备之前调用。
 * - 只读：两个图像按不透明句柄传，区域数组只在调用期间读取，不建对象、不插
 *   屏障。两端布局一律 VK_IMAGE_LAYOUT_GENERAL，与纹理拷贝三项同一条约定
 *   （D3D12 的 Blt 不带布局，资源状态由屏障表达）。
 * - 区域由前端换算好：两端的子资源层、源与目的矩形的两个角点，加一个过滤
 *   方式。本侧不合并、不拆分区域；按图像核子资源的 mip 级与层数、核矩形落在
 *   mip 级的尺寸之内，作为最后一道防线。同一图像时区域不重叠、整数与深度格式
 *   只用点采样、两端格式的 BLIT 特性与旋转由前端核对。
 * - 所有权：不改所有权。
 * - 线程：入口不加锁，同一命令缓冲的调用由调用方串行化（D3D12 录制中的列表
 *   由应用外部同步）。
 * ========================================================================== */

/* 把一张图像的矩形画进另一张图像的矩形。
 *
 * 用途：D3D12 的 Blt 里尺寸或格式不同的那一路落到 PanVK 的 CmdBlitImage2。
 *       一次调用可以带多个区域，区域原样交给分发表。
 * 调用条件：逻辑设备已建好；命令缓冲正在录制；srcImage 与 dstImage 非空；
 *       两端布局都是 VK_IMAGE_LAYOUT_GENERAL；regionCount 非 0 且 pRegions
 *       非空；每个区域两端的子资源 aspect 只有一位、层数非 0，mip 级与数组层
 *       落在图像之内；两端的矩形终点的 x 与 y 大于起点、两个角点落在该 mip
 *       级的尺寸之内、z 取 0 与 1；filter 是 VK_FILTER_NEAREST 或
 *       VK_FILTER_LINEAR。
 * 返回：成功时 VK_SUCCESS；参数为空或取值不合约束时
 *       VK_ERROR_INITIALIZATION_FAILED，并写一行原因（区域下标与取值）。
 * 所有权：不改所有权；区域数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_cmd_blit_image(struct panvk_device *device, void *cmdbuf,
                                    const VkBlitImageInfo2 *info);

/* ==========================================================================
 * Blt 类呈现的拷贝程序（D12-PRES-FLIP，文档 rk3588gpu-win/docs/d3d12/present/flip-present/）
 *
 * 调用规则：
 *
 * - 内核只在登记过拷贝模板（Escape 0xC41）的普通上下文上执行 Blt 类呈现。拷贝
 *   程序（三个计算着色器变体、描述符与三段模板流）由两个前端共用的
 *   src/panfrost/lib/kmod/pan_present_kit.c 编好，放在本设备的一块可执行内部
 *   BO 里；本节建它、拆它、把它登记给一条队列的内核上下文（组）。
 * - 建与拆在逻辑设备之内：建在建逻辑设备之后，拆在拆逻辑设备之前、所有队列都已
 *   拆掉之后（内核不会再 CALL 进这段地址）。
 * - 线程：建好的对象只读，登记入口可以在任意线程调用；建与拆由调用方串行化。
 * ========================================================================== */

struct panvk_d3d12_present_kit;

/* 建一套拷贝程序。
 *
 * 用途：D3D12 的 Blt 类呈现第一次到达时由前端按设备懒建。
 * 调用条件：device 已建好。
 * 返回：成功时 VK_SUCCESS 并经 out_kit 交出对象；GPU 不是 v10、CSIF 取值不可用、
 *       编译或排版失败时 VK_ERROR_INITIALIZATION_FAILED（输入每次相同，调用方不必
 *       重建），结构或 BO 申请失败时回申请的失败码（可以下次再建），原因（对象、
 *       字段与取值）写进日志，out_kit 写空。编译在申请 BO 之前，编译失败时不申请。
 * 所有权：对象归调用方，用 panvk_d3d12_internal_present_kit_destroy 拆。 */
VkResult
panvk_d3d12_internal_present_kit_create(
   struct panvk_device *device, struct panvk_d3d12_present_kit **out_kit);

/* 拆拷贝程序：释放 BO。kit 为空时什么也不做。内核随上下文销毁释放登记副本，本
 * 入口不发清除登记的 Escape。 */
void
panvk_d3d12_internal_present_kit_destroy(struct panvk_d3d12_present_kit *kit);

/* 把拷贝程序登记给组 group 的内核上下文。
 *
 * 用途：Blt 类呈现交给运行时之前，保证这一帧所在的上下文已登记。
 * 调用条件：kit 已建好；group 是队列的内核组号（panvk_d3d12_internal_queue_group_handle）。
 *       每次调用都发一次 Escape：是否已登记由调用方按队列记（组号会被拆掉之后
 *       新建的队列复用），内核对同一上下文的再次登记覆盖旧副本。
 * 返回：登记成功时 VK_SUCCESS。载荷本地核对不过时 VK_ERROR_INITIALIZATION_FAILED
 *       并写一行原因；内核拒绝或通道失败时回 VK_ERROR_DEVICE_LOST（设备已移除）、
 *       VK_ERROR_OUT_OF_HOST_MEMORY 或 VK_ERROR_INITIALIZATION_FAILED，*out_nt 是
 *       NTSTATUS，原因行由调用方写。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_present_kit_register(struct panvk_d3d12_present_kit *kit,
                                          uint32_t group, uint32_t *out_nt);

/* ==========================================================================
 * 着色器缓存（D12-CACH，文档 rk3588gpu-win/docs/d3d12/cache/shader-cache/ 与
 * rk3588gpu-win/docs/d3d12/cache/README.md）
 *
 * 调用规则：
 *
 * - 逻辑设备已建好；着色器来自着色器一节的两条编译入口（本驱动刚编出的对象），
 *   或本节的读回入口（从缓存值或管线库条目读出的对象）。两个入口在建设备之后、
 *   拆逻辑设备之前调用。
 * - 字节格式由 Vulkan 运行时的着色器序列化定义（vk_shader.c 的
 *   vk_shader_serialize 与 vk_shader_deserialize）：运行时的头（魔数
 *   MesaVkShaderBin、driverID、shaderBinaryUUID、版本、长度、SHA1）在前，PanVK
 *   的阶段号、编译环境与各变体在后。本侧不另立格式，也不改这些字节：同一份字节
 *   既是运行时着色器缓存的值，也是管线库的条目，外面再包一层 D12-CACH 的键与头
 *   （d3d12_cache_rules.h）。
 * - 读回时由运行时逐项核对头与 SHA1：魔数、driverID、UUID、版本、长度或 SHA1
 *   不符，以及码流里的编译环境与这台设备不同，都返回失败
 *   （VK_ERROR_INCOMPATIBLE_SHADER_BINARY_EXT）。调用方一律按未命中处理，不把
 *   失败报给应用。
 * - 失败不打印：原因由调用方按自己的对象与字段写（缓存查一次、库载入一次）。
 * - 所有权：写出不改着色器；读回建出一个新的着色器对象，交出去之后由接收方用
 *   着色器一节的 panvk_d3d12_internal_shader_destroy 拆。
 * - 线程：两个入口按调用方的线程调用，不加锁；同一设备上的着色器对象由调用方
 *   串行化（D3D12 建着色器、建管线与查缓存都在设备的调用线程上）。
 * ========================================================================== */

/* 把一个已编好的着色器序列化成字节，追加到调用方 blob 的末尾。
 *
 * 用途：着色器缓存的值与管线库的条目都取这一份字节（D12-CACH）。走运行时的
 *       vk_shader_serialize（与应用的 vkGetShaderBinaryDataEXT 同一条路径），
 *       运行时的头与 SHA1 一并写出。
 * 调用条件：device 已建好；shader 是本驱动编出或本节读回入口交出的对象；out 是
 *       已初始化的 blob（blob_init 或 blob_init_fixed），入口把字节追加到它当前
 *       的末尾，进去时已有的内容不动。
 * 返回：成功时 VK_SUCCESS，out 的长度增加序列化字节数；参数为空或运行时的序列化
 *       结果为 0 字节时 VK_ERROR_INITIALIZATION_FAILED；blob 放不下（定长且剩余
 *       空间不足，或数据指针为空只量长度）时 VK_ERROR_OUT_OF_HOST_MEMORY；运行时
 *       的序列化失败时把它的失败码原样返回。失败时 out 的长度与进来时相同。
 * 所有权：不改所有权；out 的缓冲归调用方，由调用方 blob_finish。 */
VkResult
panvk_d3d12_shader_serialize(struct panvk_device *device,
                             struct panvk_shader *shader, struct blob *out);

/* 从一份序列化的字节建出一个着色器对象。
 *
 * 用途：缓存命中与库条目命中时把读回的字节变回 PanVK 的着色器对象。走运行时的
 *       vk_shader_deserialize（与应用的 vkCreateShadersEXT 二进制码流同一条路径），
 *       阶段号、编译环境与各变体从码流里读回，二进制重新上传到 GPU 内存。
 * 调用条件：device 已建好；data 非空、size 非 0，且是同一运行时（同一驱动、同一
 *       shaderBinaryUUID、版本不高于本设备）序列化出的字节。长度与 SHA1 由运行时
 *       核对，截断的或改过的字节在往下读之前就失败。
 * 返回：成功时 VK_SUCCESS 并经 out_shader 交出新的着色器对象；参数为空、size 为
 *       0、运行时的头或 SHA1 不符、编译环境与这台设备不同或上传失败时返回失败码，
 *       不交出对象（out_shader 写空）。
 * 所有权：成功之后对象归调用方，用着色器一节的
 *       panvk_d3d12_internal_shader_destroy 拆。 */
VkResult
panvk_d3d12_shader_deserialize(struct panvk_device *device, const void *data,
                               size_t size, struct panvk_shader **out_shader);

/* ==========================================================================
 * 稀疏（D12-TILE-RSVD 与 D12-TILE-MAP，文档 rk3588gpu-win/docs/d3d12/tiled/reserved/ 与
 * rk3588gpu-win/docs/d3d12/tiled/tile-mappings/）
 *
 * 调用规则：
 *
 * - 这一节供 D3D12 的保留资源与块映射使用。保留资源在 PanVK 一侧是带
 *   VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT
 *   的缓冲，或带 VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
 *   VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT 的二维最优 tiling 图像；块映射是它们
 *   的稀疏绑定，绑定的内存是 D3D12 堆的 PanVK 内存对象与 64 KiB 偏移。PanVK 的
 *   稀疏对象各占一段自己的 VidMm 预留（panvk_sparse.h），地址由本节入口交回。
 * - 块的大小按 D3D12 的 64 KiB 约定（PANVK_D3D12_SPARSE_TILE_BYTES）：缓冲的段
 *   大小取"字节数按 64 KiB 向上取整"，图像的一个块是 panvk_sparse.h 的块形状。
 *   缓冲入口按 64 KiB 取整后建对象，因此最后一块不满时也能整块绑定。
 * - 绑定入口一次只收一个对象（缓冲或图像之一）的一批操作，这与
 *   panvk_sparse_bind_after 的约束相同（页表更新一次只落在一个预留段里）。操作
 *   个数不设上限；分块由 panvk_sparse.h 的传输按 128 项做。
 * - 绑定排在给定的 D3D12 队列的给定完成点之后：queue 非空时一律取队列的完成
 *   时间线的监视栅栏与点作为同步点，after_value 为 0 时同样如此。队列尚未提交过
 *   时完成时间线停在 0，页表更新排在"到达 0"之后，即立即执行。
 * - 给了队列的绑定只排队、不在 CPU 上等完成点（panvk_sparse.h 的
 *   PANVK_SPARSE_BIND_QUEUED）：页表更新排出之后，在队列的内核上下文上 GPU 等
 *   完成时间线到达完成点，此后交到这个上下文的工作都排在页表更新之后。队列上
 *   排着应用的 GPU 等待时入口因此不阻塞。随后把队列的下一个信号点推进到完成点
 *   （panvk_d3d12_internal_queue_note_sparse_done），下一次提交的信号值从完成点
 *   加一。
 * - 当 D3D12 传输上的 kmod 设备没有设备稀疏上下文时，不带同步点的页表更新会落到
 *   设备稀疏上下文，被 panvk_sparse_update 拒绝。因此，queue 非空时点为 0 也给
 *   同步点。
 * - queue 为空且 after_value 为 0 时用设备稀疏上下文（仅在有它的设备上可用）；
 *   queue 为空而 after_value 非 0 时写原因并拒绝。queue 为空时，绑定完成点只在
 *   调用期间有意义。
 * - 只读：调用方把缓冲、图像、内存对象与队列当不透明指针，不读也不写它们的
 *   字段。需要偏移、块数或布局时用本节与图像一节的入口取。
 * - 失败时 PanVK 一侧写原因（对象、操作下标、字段与取值）；调用方不重复写原因。
 * - 所有权：建与拆成对，谁建谁拆。稀疏对象的销毁之前，调用方必须已经等到它的
 *   最后一次绑定的完成点（panvk_sparse_bind_after 的说明）。
 * - 逻辑设备已建好；除两个销毁入口外都在建设备之后、拆逻辑设备之前调用。稀疏
 *   图像的销毁早于绑定它的内存对象；销毁逻辑设备之前先拆全部稀疏对象。
 * ========================================================================== */

/* D3D12 的块大小（字节）。缓冲的一个块与图像的一个标准块都按它算：缓冲的段长
 * 与块数是字节数按它向上取整；图像的逐块绑定目标由 D3D12 前端按标准的块形状换算
 * 到像素区域后交下来。 */
#define PANVK_D3D12_SPARSE_TILE_BYTES 65536ull

/* 稀疏缓冲的建立结果。tile_count 是字节数按 64 KiB 向上取整后的块数（最后一块
 * 可以只含部分有效字节）；address 是段起点（64 KiB 对齐）。 */
struct panvk_d3d12_sparse_buffer_info {
   uint64_t address;
   uint64_t tile_count;
};

/* 一张稀疏驻留二维图像的布局。granularity 是图像格式报告的块形状（像素），
 * standard 回答块形状是否标准（带 NONSTANDARD_BLOCK_SIZE_BIT 时为假）；mip 尾的
 * 四项与 VkSparseImageMemoryRequirements 同口径（offset 与 size 相对图像的段起点，
 * stride 是切片之间的层距）；single_miptail 回答所有切片共用一份 mip 尾。打包
 * 部分每切片一份，块数就是 size 按 64 KiB 向上取整。 */
struct panvk_d3d12_sparse_image_layout {
   uint32_t granularity_width;
   uint32_t granularity_height;
   uint32_t granularity_depth;
   bool standard;
   bool single_miptail;
   uint32_t mip_tail_first_lod;
   uint64_t mip_tail_size;
   uint64_t mip_tail_offset;
   uint64_t mip_tail_stride;
   uint64_t packed_tiles_per_slice;
};

/* 一张二维图像能不能按稀疏驻留建：supported 为假时其余字段为 0。granularity 是
 * 块形状（像素），standard 回答块形状是否标准。采样数不为 1、格式没有 Vulkan
 * 对应项或格式与用途不被 PanVK 的稀疏查询接受时为假。采样数不为 1 时一律为假：
 * panvk_GetPhysicalDeviceSparseImageFormatProperties2（panvk_physical_device.c）
 * 不为多重采样的稀疏驻留图像回答属性。因此 D3D12 前端的 TILED 位只按单采样查本
 * 结构；平铺资源的 4 采样质量档另看 panvk_d3d12_sparse_features 的
 * sparse_residency_4_samples。 */
struct panvk_d3d12_sparse_format_props {
   bool supported;
   bool standard;
   uint32_t granularity_width;
   uint32_t granularity_height;
   uint32_t granularity_depth;
};

/* 物理设备的稀疏特性报告（建保留资源与判层级用）。六项取 VkPhysicalDeviceFeatures
 * 的同名稀疏项与 VkPhysicalDeviceVulkan12Properties / VkPhysicalDeviceSparseProperties
 * 的两项；都是物理设备报告的原值，不是启用表里的值。 */
struct panvk_d3d12_sparse_features {
   bool sparse_binding;
   bool sparse_residency_buffer;
   bool sparse_residency_image_2d;
   bool residency_standard_2d_block_shape;
   bool sparse_residency_4_samples;
   bool filter_minmax_single_component_formats;
};

/* 一项不透明区间的绑定目标：对象段内的字节偏移与长度，加绑定到的内存对象与偏移。
 * 缓冲的块、图像的 mip 尾（含全部切片的一份）都用这一种。memory 为空时映到设备的
 * 黑洞（PanVK 为未驻留部分准备的分配），不是每资源零页：零页由 D3D12 前端按设计
 * 第 5 条建一块普通内存并绑到整份资源上。 */
struct panvk_d3d12_sparse_opaque_bind {
   uint64_t resource_offset;
   uint64_t size;
   VkDeviceMemory memory;
   uint64_t memory_offset;
};

/* 一项图像区域的绑定目标：子资源、像素偏移与范围（单切片）、内存对象与偏移。
 * 区域按块形状切块，右下缘由 PanVK 按 mip 尺寸裁。 */
struct panvk_d3d12_sparse_image_bind {
   VkDeviceMemory memory;
   uint64_t memory_offset;
   uint32_t mip_level;
   uint32_t array_layer;
   uint32_t offset_x;
   uint32_t offset_y;
   uint32_t offset_z;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
};

/* 一个对象的一批绑定。buffer 与 image 恰好一个非空。 */
struct panvk_d3d12_sparse_bind {
   VkBuffer buffer;
   VkImage image;
   const struct panvk_d3d12_sparse_opaque_bind *opaque;
   uint32_t opaque_count;
   const struct panvk_d3d12_sparse_image_bind *image_binds;
   uint32_t image_bind_count;
};

/* 建一个稀疏驻留缓冲。
 *
 * 用途：为 D3D12 的保留缓冲提供 PanVK 的 VkBuffer，并交出段起点与块数。
 * 调用条件：逻辑设备已建好；size 非 0；out_buffer 与 out_info 非空。usage 取
 *       VkBufferUsageFlags 的位（前端按 D3D12 的缓冲标志换算）。对象大小取 size
 *       按 64 KiB 向上取整，段的大小由 PanVK 的预留再按 64 KiB 取整。size 超过
 *       PanVK 的缓冲上限时无法创建。
 * 返回：成功时 VK_SUCCESS，经 out_buffer 交出缓冲、经 out_info 交出段起点与块数
 *       （字节数按 64 KiB 向上取整，最后一块可以不满）；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED 并写一行原因；建缓冲失败时返回它的
 *       VkResult。
 * 所有权：成功之后缓冲归调用方，用 panvk_d3d12_internal_sparse_buffer_destroy
 *       销毁；销毁之前须等到最后一次绑定的完成点。 */
VkResult
panvk_d3d12_internal_sparse_buffer_create(
   struct panvk_device *device, uint32_t usage, uint64_t size,
   VkBuffer *out_buffer, struct panvk_d3d12_sparse_buffer_info *out_info);

/* 拆掉稀疏缓冲入口建出来的缓冲。
 *
 * 调用条件：最后一次绑定的完成点已到。段里仍有的映射无需先绑回黑洞或零页：
 *       Windows 上销毁先放身份 BO，再按预留起点整段释放预留，段里的映射随之放掉
 *       （panvk_buffer.c 的 panvk_DestroyBuffer）。 */
void
panvk_d3d12_internal_sparse_buffer_destroy(struct panvk_device *device,
                                           VkBuffer buffer);

/* 建一张稀疏驻留二维图像。
 *
 * 用途：为 D3D12 的保留纹理提供 PanVK 的 VkImage，并交出段起点。
 * 调用条件：逻辑设备已建好；create_info 与两个输出非空；imageType 是二维、
 *       samples 是 1、tiling 是 VK_IMAGE_TILING_OPTIMAL、pNext 为空（不用 AFBC、
 *       修饰符列表与显式修饰符）、mipLevels 非 0、extent 非 0；格式只有一个
 *       aspect（单平面），格式与用途被 PanVK 的稀疏图像查询接受。这里不检查
 *       D3D12 的建立标志：调用方交来的 create_info 由本入口再加两个稀疏位。
 * 返回：成功时 VK_SUCCESS，经 out_image 交出图像、经 out_address 交出段起点；
 *       参数为空或取值不合上面条件时 VK_ERROR_INITIALIZATION_FAILED 并写一行
 *       原因；建图像失败时返回它的 VkResult（格式不支持时是
 *       VK_ERROR_FORMAT_NOT_SUPPORTED）。
 * 所有权：成功之后图像归调用方，用 panvk_d3d12_internal_sparse_image_destroy
 *       销毁；销毁之前须等到最后一次绑定的完成点。 */
VkResult
panvk_d3d12_internal_sparse_image_create(
   struct panvk_device *device, const VkImageCreateInfo *create_info,
   VkImage *out_image, uint64_t *out_address);

/* 拆掉稀疏图像入口建出来的图像。
 *
 * 调用条件：最后一次绑定的完成点已到。段里仍有的映射无需先绑回黑洞或零页：
 *       Windows 上销毁先放身份 BO，再按预留起点整段释放预留，段里的映射随之放掉
 *       （panvk_image.c 的 panvk_DestroyImage）。 */
void
panvk_d3d12_internal_sparse_image_destroy(struct panvk_device *device,
                                          VkImage image);

/* 取一张稀疏驻留二维图像的布局（块形状、标准与否、mip 尾的四项与 SINGLE_MIPTAIL
 * 位）。
 *
 * 用途：D3D12 前端按它算打包部分的级数与块数，并与自己按标准块形状算出的标准级
 *       块号空间核对。
 * 调用条件：image 是 sparse_image_create 建出来的、带驻留位；out 非空。
 * 返回：成功时 VK_SUCCESS 并填好 out；参数为空或图像不带驻留位时
 *       VK_ERROR_INITIALIZATION_FAILED 并写一行原因；PanVK 的
 *       GetImageSparseMemoryRequirements2 不回任何一项时同样拒绝并写原因。
 * 所有权：不改所有权，不建对象。 */
VkResult
panvk_d3d12_internal_sparse_image_layout(
   struct panvk_device *device, VkImage image,
   struct panvk_d3d12_sparse_image_layout *out);

/* 回答一个格式与采样数能不能按稀疏驻留二维图像建（格式、采样数 → 支持与否与块
 * 形状），供 D3D12 的 TILED 格式位与平铺多重采样质量档。
 *
 * 用途：前端在回答格式支持与质量档时取 PanVK 的稀疏查询，不自己写条件表。
 * 调用条件：逻辑设备已建好；out 非空；samples 取 VkSampleCountFlagBits 的原值；
 *       usage 取 VkImageUsageFlags 的位。查询按二维、最优 tiling、带驻留位的
 *       图像做（与 sparse_image_create 同一组条件）。
 * 返回：查询运行完时 VK_SUCCESS，out->supported 回答支持与否，支持时填好块形状；
 *       格式没有 Vulkan 对应项、采样数不为 1、用途不被接受或块形状不合法时
 *       supported 为假，其余字段为 0，不算失败；参数为空时
 *       VK_ERROR_INITIALIZATION_FAILED 并写一行原因。
 * 所有权：不改所有权，不建对象。 */
VkResult
panvk_d3d12_internal_sparse_format_props(
   struct panvk_device *device, VkFormat format, uint32_t samples,
   uint32_t usage, struct panvk_d3d12_sparse_format_props *out);

/* 取物理设备的稀疏特性报告（六项）。
 *
 * 用途：供前端判保留资源与块映射的层级（d3d12_reserved.c 的
 *       d3d12_reserved_tiled_tier），前端因此不读 PanVK 的特性表。六项都是物理设备报告的原值（supported_features 与 properties），
 *       不是内部逻辑设备的启用表。
 * 调用条件：物理设备已建好；out 非空。只读，不加锁。
 * 返回：取到时为真；device、out 或物理设备为空时返回假并写一行原因。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_sparse_features(
   struct panvk_device *device, struct panvk_d3d12_sparse_features *out);

/* 把一个稀疏对象的一批绑定排到页表更新上，排在给定队列的给定完成点之后。
 *
 * 用途：D3D12 的 UpdateTileMappings 与 CopyTileMappings 的页表更新落到这里。一次
 *       调用一个对象的一批操作：缓冲只用 opaque，图像的不透明区间（mip 尾）用
 *       opaque、图像区域用 image_binds。
 * 调用条件：逻辑设备已建好；batch 非空，buffer 与 image 恰好一个非空；
 *       after_value 非 0 时 queue 是这条 D3D12 队列（它的完成时间线已信号到
 *       after_value）；out_done 非空。opaque 的偏移与长度落在对象段内、内存加
 *       偏移落在内存对象内；图像区域的子资源与范围落在图像内。
 * 返回：成功时 VK_SUCCESS，经 out_done 交出完成点（没有操作时等于调用方给的
 *       点）；queue 非空时入口不在 CPU 上等完成点，完成点由队列上下文里的 GPU
 *       等待接住，队列的下一个信号点推进到 out_done。queue 为空（设备稀疏上下文）
 *       时返回前 CPU 已看到完成点。参数不合、队列的完成时间线取不到监视栅栏或
 *       页表更新失败时，PanVK 一侧写原因（对象、操作下标、字段与取值），返回
 *       VK_ERROR_UNKNOWN、VK_ERROR_DEVICE_LOST 或 VK_ERROR_OUT_OF_DEVICE_MEMORY；
 *       同一次调用里已完成的块不回滚，调用方按失败处理整个对象。queue 非空时，
 *       失败而 out_done 不为 0 表示至少一块页表更新已排出（全部排出而 GPU 等待
 *       发不出去，或中途一块回错而前面的块已排出并已对其完成点发过 GPU 等待）：
 *       out_done 是已排出部分的完成点，队列的下一个信号点照样推进到它，调用方的
 *       同步点也要从它算起；out_done 为 0 时一块都没排出，队列的点不动。
 * 所有权：不改所有权；两个数组只在调用期间读取。 */
VkResult
panvk_d3d12_internal_sparse_bind(struct panvk_device *device,
                                 struct panvk_d3d12_queue *queue,
                                 uint64_t after_value,
                                 const struct panvk_d3d12_sparse_bind *batch,
                                 uint64_t *out_done);

/* 把一个对象的整段重复映射到一块内存的 [memory_offset, memory_offset + range)：
 * range 是 64 KiB 的整数倍且整除段长。D3D12 前端用它在建立保留资源时把整份资源
 * 绑到零页，之后每次把块映回零页也用它（一次一块）。
 *
 * 调用条件与返回同 panvk_d3d12_internal_sparse_bind；buffer 与 image 恰好一个
 * 非空，memory 是 PanVK 内存对象（不能为空）。 */
VkResult
panvk_d3d12_internal_sparse_bind_repeat(
   struct panvk_device *device, struct panvk_d3d12_queue *queue,
   uint64_t after_value, VkBuffer buffer, VkImage image, VkDeviceMemory memory,
   uint64_t memory_offset, uint64_t range, uint64_t *out_done);

/* 一条 D3D12 队列的完成时间线的句柄；queue 为空时回 VK_NULL_HANDLE。绑定的
 * 排序点由稀疏一节从它取（队列一节建的监视栅栏时间线）。 */
VkSemaphore
panvk_d3d12_internal_queue_completion(struct panvk_d3d12_queue *queue);

/* 把队列的下一个提交信号点推进到 done（只增不减）。稀疏绑定排出之后由稀疏一节
 * 调用：页表更新完成时分页上下文把完成时间线信号到完成点；CPU 没有等到完成点，
 * 次序由稀疏一节在队列上下文里发的 GPU 等待保证。下一次提交必须信号完成点加一，
 * 否则前后两次提交的信号值会重复或倒序。queue 为空时什么也不做。 */
void
panvk_d3d12_internal_queue_note_sparse_done(struct panvk_d3d12_queue *queue,
                                            uint64_t done);

/* ==========================================================================
 * 光线追踪（D12-ADV-RT，模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/ 的"D3D12 一侧
 * 与 PanVK 一侧的分工"；后端表的一节见 d3d12_device.h）
 *
 * 这一节收五个入口：取一次构建的三项大小、录构建（含内联构建后信息）、录拷贝、
 * 录构建后信息、取驱动匹配标识。它们是 D3D12 前端与 PanVK 一侧的分工里 PanVK 的
 * 一侧：前端把 DDI 的结构核对并换成中立结构（d3d12_rt_rules.h），把目标、源与
 * 草稿的 GPU 地址经地址查找表（d3d12_va_map.h）换成"堆的 VkBuffer + 偏移"，经
 * 后端表交给本节；本节换成 Vulkan 的结构，调公共运行时的构建与三个拷贝入口，以及
 * 工具可视化的解码入口 accel_struct_decode（panvk_vX_acceleration_structure.c，见
 * panvk_acceleration_structure.h）。
 *
 * 调用规则：
 *
 * - 内部逻辑设备必须启用 VK_KHR_acceleration_structure：五个入口都经设备分发
 *   表调 PanVK 的对应入口，分发表按启用名单装（vk_device_dispatch_table_load
 *   经 vkGetDeviceProcAddr 查），扩展没有启用时那些成员是空。建设备的入口按
 *   物理设备的报告启用四个光线追踪扩展；物理设备没有报告（开关 RK_VK_RT 关、
 *   或架构低于 10）时本节的入口写原因拒绝，前端不调用（D3D12 一侧的层级回答
 *   为 0 时不经后端表）。
 * - 目标、源、草稿与构建后信息的目的地都按不透明指针传 VkBuffer（D3D12 的堆
 *   后端缓冲），随调用给出缓冲总大小与缓冲内的偏移；顶点、索引、AABB、实例与
 *   变换数组的地址仍是 GPU 地址原值（公共构建代码按地址读输入数据，不经
 *   VkBuffer）。序列化与反序列化的内存一侧交 GPU 地址原值。
 * - 加速结构对象按地址临时搭出：本节在栈上搭 struct vk_acceleration_structure
 *   （buffer、offset、size = 缓冲余下字节；vk_object_base_init 与
 *   vk_object_base_finish 成对），只在这一次录制里使用。前提是公共构建代码与
 *   PanVK 在录制期间只读对象的 buffer 与 offset、不保存对象指针
 *   （vk_cmd_build_acceleration_structures 的 bvh_states 在函数内分配与释放，
 *   三个拷贝入口都在回调内解引用）。
 * - 构建后信息按头部字段用 GPU 拷贝写（不为它分配查询）：构建与拷贝改命令
 *   缓冲里的计算状态，构建后信息的目的侧是拷贝，两步之间补一条"加速结构写 →
 *   拷贝读"的屏障。TOOLS_VISUALIZATION 拷头部偏移 104 的 8 字节，即构建时算好
 *   的解码大小（工具据此为解码结果分配缓冲），结构本体由拷贝模式的
 *   VISUALIZATION_DECODE_FOR_TOOLS（中立编号 4）解码。
 * - 只读：调用方不改本节结构的字段，结构与结构指向的几何数组只在调用期间读取。
 * - 失败时本节写原因（对象、字段与取值），同一原因只写第一次、之后只计数。
 *   VkResult 折算成 HRESULT 是 D3D12 前端的事。
 * - 所有权：不改所有权，不建对象。命令缓冲来自命令一节且正在录制。
 * - 线程：入口不加锁，同一命令缓冲的调用由调用方串行化（与命令一节同一条）。
 * ========================================================================== */

/* OMM 链接的索引类型（D12-ADV-RT 的 T89）。取值与 bvh/pan_bvh.h 的
 * PAN_OMM_INDEX_* 相同（NONE 0、U8 1、U16 2、U32 3）：NONE 表示这份几何没有
 * 索引缓冲，三角形的序号就是 OMM 数组的项号。两侧各写一份是因为本头不引
 * bvh/pan_bvh.h（前端与内部接口头都不引 PanVK 的 BVH 头），相等由
 * panvk_d3d12_rt.c 的编译期断言对上，前端的 d3d12_rt_rules.h 一侧由
 * d3d12_device_panvk.c 断言对上。 */
#define PANVK_D3D12_RT_OMM_INDEX_NONE 0u
#define PANVK_D3D12_RT_OMM_INDEX_U8 1u
#define PANVK_D3D12_RT_OMM_INDEX_U16 2u
#define PANVK_D3D12_RT_OMM_INDEX_U32 3u

/* 一份几何的中立描述。编号取值与 Vulkan 的枚举相同：type 是 VkGeometryTypeKHR
 * 的取值（三角形 0、AABB 1），flags 是 VK_GEOMETRY_OPAQUE_BIT_KHR（0x1）与
 * VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR（0x2）两位，vertex_format
 * 是 VkFormat 的取值（AABB 为 VK_FORMAT_UNDEFINED，即 0），index_type 是
 * VkIndexType 的取值（无索引 1000165000、16 位 0、32 位 1）。地址是 GPU 地址
 * 原值。primitive_count 是三角形或 AABB 的个数，max_vertex 是
 * max(1, VertexCount) - 1（AABB 为 0）。与前端 d3d12_rt_rules.h 的
 * struct d3d12_rt_geometry 同形，字段由后端表的转接逐个换算。
 *
 * OMM 链接（D12-ADV-RT 的 T89）：D3D12 的 OMM_TRIANGLES_0110 几何在这里仍是
 * type 0（三角形），多出的六个 omm_* 字段是那份链接。D3D12 一侧按地址交 OMM
 * 数组，不建 VkMicromapEXT 对象（设计第 8 条）：omm_array_address 是 OMM 数组的
 * GPU 地址原值，PanVK 内部不为它建 Vulkan 对象，调用时按地址交给构建（构建只
 * 引用它、不拷内容，遍历时才读）。omm_index_type 取值见下面的
 * PANVK_D3D12_RT_OMM_INDEX_*，omm_index_address 与 omm_index_stride 是索引缓冲的
 * 地址与步长，omm_base_location 是原值；omm_linked 为真才有效。 */
struct panvk_d3d12_rt_geometry {
   unsigned type;
   unsigned flags;
   unsigned vertex_format;
   uint64_t vertex_stride;
   uint32_t vertex_count;
   uint64_t vertex_address;
   unsigned index_type;
   uint64_t index_address;
   uint64_t transform_address;
   uint64_t aabb_stride;
   uint64_t aabb_address;
   uint32_t primitive_count;
   uint32_t max_vertex;
   bool omm_linked;
   uint64_t omm_array_address;
   uint64_t omm_index_address;
   uint64_t omm_index_stride;
   unsigned omm_index_type;
   uint32_t omm_base_location;
};

/* 一次构建的中立描述。type 是 VkAccelerationStructureTypeKHR 的取值（顶层 0、
 * 底层 1）；flags 是已知八位构建标志（前五位与 Vulkan 的同名位相同，0110 档的
 * ALLOW_OMM_UPDATE 0x40 与 ALLOW_DISABLE_OMMS 0x80 也与 Vulkan 的第 6、7 位同值；
 * ALLOW_DATA_ACCESS 0x100 被前端拒绝、不会出现在这里；PERFORM_UPDATE 不含在里面，
 * 单列 update）；顶层的 geometry_count 为 0、
 * geometries 为空，实例个数与实例描述数组的地址取 instance_count 与
 * instance_address（指针数组时 instance_array_of_pointers 为真）；底层的
 * geometry_count 是几何个数，geometries 指向调用方提供的数组。与前端
 * d3d12_rt_rules.h 的 struct d3d12_rt_build_desc 同形。 */
struct panvk_d3d12_rt_build_desc {
   unsigned type;
   unsigned flags;
   bool update;
   uint32_t geometry_count;
   const struct panvk_d3d12_rt_geometry *geometries;
   uint32_t instance_count;
   uint64_t instance_address;
   bool instance_array_of_pointers;
};

/* 一个加速结构在缓冲里的位置：堆的 VkBuffer（不透明指针）、缓冲内的偏移与
 * 缓冲总大小。栈上对象的大小取 size - offset（缓冲余下的字节）。 */
struct panvk_d3d12_rt_as_location {
   VkBuffer buffer;
   uint64_t offset;
   uint64_t size;
};

/* 取构建大小的三项结果：结构本体的大小、构建草稿与更新草稿的大小。 */
struct panvk_d3d12_rt_build_sizes {
   uint64_t result_size;
   uint64_t build_scratch_size;
   uint64_t update_scratch_size;
};

/* 一项构建后信息：类型与目的缓冲里的偏移。info_type 是
 * D3D12DDI_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_TYPE 的取值，也是
 * D3D12 前端中立编号的取值（压缩后大小 0、工具可视化 1、序列化 2、当前大小 3）；
 * 目标字节数随类型是 8、8、16、8。 */
struct panvk_d3d12_rt_postbuild_info {
   unsigned info_type;
   VkBuffer dest_buffer;
   uint64_t dest_offset;
};

/* 一次构建的参数。dest 与 scratch 是目标与草稿在堆缓冲里的位置；src 只在
 * update 为真时给（PERFORM_UPDATE 的源，原地更新时与 dest 相同，非更新时
 * buffer 为空）。postbuilds 是随这次构建一起发的内联构建后信息（个数与数组；
 * 都可以为空），在构建之后补屏障再录。desc 指向调用方提供的描述，只在调用
 * 期间读取。 */
struct panvk_d3d12_rt_build_args {
   const struct panvk_d3d12_rt_build_desc *desc;
   struct panvk_d3d12_rt_as_location dest;
   struct panvk_d3d12_rt_as_location scratch;
   struct panvk_d3d12_rt_as_location src;
   uint32_t postbuild_count;
   const struct panvk_d3d12_rt_postbuild_info *postbuilds;
};

/* 一次拷贝的参数。mode 是中立编号：克隆 0、压缩 1、序列化 2、反序列化 3 与
 * VkCopyAccelerationStructureModeKHR 同值；工具可视化 4 是本驱动自己的编号
 * （D3D12 的 VISUALIZATION_DECODE_FOR_TOOLS，与 D3D12 前端 d3d12_rt_rules.h 的
 * D3D12_RT_COPY_MODE_VISUALIZE 同值，不是 Vulkan 的取值）。
 * 源与目的的哪一侧是加速结构、哪一侧是内存地址由模式决定：克隆与压缩两侧都是
 * 加速结构（src_as 与 dst_as）；序列化的源是加速结构、目的是内存地址
 * （dst_address）；反序列化的源是内存地址（src_address）、目的是加速结构；工具
 * 可视化的源是加速结构，目的是内存一侧的地址（dst_address），dst_as 另给出目的
 * 缓冲、偏移与缓冲从偏移起的余下字节数（此时 dst_as.size 就是这个余下字节数，
 * 不是缓冲的总大小——解码大小只有加速结构头部知道，写不写得下要按它判）。另一侧的
 * 字段不读，调用方写 0。 */
#define PANVK_D3D12_RT_COPY_MODE_VISUALIZE 4u

struct panvk_d3d12_rt_copy_args {
   unsigned mode;
   struct panvk_d3d12_rt_as_location src_as;
   struct panvk_d3d12_rt_as_location dst_as;
   uint64_t src_address;
   uint64_t dst_address;
};

/* 一次构建后信息的参数：一份类型与目的地、多个源（DDI 的一次调用一个类型、
 * NumSourceAccelerationStructures 个源）。sources 指向调用方提供的数组，只在
 * 调用期间读取。 */
struct panvk_d3d12_rt_postbuild_args {
   unsigned info_type;
   VkBuffer dest_buffer;
   uint64_t dest_offset;
   uint32_t source_count;
   const struct panvk_d3d12_rt_as_location *sources;
};

/* 一份 OMM 数组构建的中立描述（D12-ADV-RT 的 T88）。counts 是 26 个"细分级 ×
 * 格式"组的项数，组号与 bvh/pan_omm.h 的 pan_omm_group_index 相同；triangle_count
 * 是总和。input_buffer 与 desc_address 是应用的原始数据与逐项描述数组的 GPU
 * 地址，desc_stride 是逐项描述的步长。 */
#define PANVK_D3D12_RT_OMM_GROUP_COUNT 26u

struct panvk_d3d12_rt_omm_build_desc {
   uint32_t triangle_count;
   uint32_t counts[PANVK_D3D12_RT_OMM_GROUP_COUNT];
   uint64_t input_buffer;
   uint64_t desc_address;
   uint64_t desc_stride;
};

/* 一次 OMM 数组构建的参数：中立描述、目标与草稿在堆缓冲里的位置、内联构建后
 * 信息（OMM 数组不更新，没有源）。 */
struct panvk_d3d12_rt_omm_build_args {
   const struct panvk_d3d12_rt_omm_build_desc *desc;
   struct panvk_d3d12_rt_as_location dest;
   struct panvk_d3d12_rt_as_location scratch;
   uint32_t postbuild_count;
   const struct panvk_d3d12_rt_postbuild_info *postbuilds;
};

/* 取一次构建的三项大小。
 *
 * 用途：pfnGetRaytracingAccelerationStructurePrebuildInfo 的大小一半由本入口
 *       回答（另一半是草稿三项的换算）。
 * 调用条件：device 与 desc、out_sizes 非空；desc 是按中立换算写好的构建描述。
 *       底层按每份几何的 primitive_count、顶层按 instance_count 当作构建大小
 *       查询的图元数上限。
 * 返回：取到时为真并填好 out_sizes 的三项；参数为空、内部逻辑设备没有启用
 *       VK_KHR_acceleration_structure、类型不是顶层与底层、基数排序无法创建或
 *       公共查询失败时为假，out_sizes 写三个 0，原因已由本节写出。
 * 所有权：不改所有权，desc 与几何数组只在调用期间读取。 */
bool
panvk_d3d12_internal_rt_build_sizes(
   struct panvk_device *device, const struct panvk_d3d12_rt_build_desc *desc,
   struct panvk_d3d12_rt_build_sizes *out_sizes);

/* 录一次构建（一批一至多个构建，含各自的内联构建后信息）。
 *
 * 用途：pfnBuildRaytracingAccelerationStructure 的录制。
 * 调用条件：device 与 cmdbuf 非空，info_count 非 0，infos 非空；每个构建的
 *       desc 非空、目标与草稿的 buffer 非空且偏移落在缓冲之内；desc->update
 *       为真时 src 的 buffer 非空，为假时为空。内联构建后信息的目的地按类型
 *       是 8 或 16 字节、偏移按 4 字节对齐。
 * 返回：全部录完 VK_SUCCESS；参数不合法 VK_ERROR_INITIALIZATION_FAILED；
 *       公共构建的录制失败时它的 VkResult（记在命令缓冲上）。前两种失败本节
 *       写出原因，不录命令。
 * 所有权：不改所有权；栈上对象在返回前已拆除。
 * 线程：同一命令缓冲的调用由调用方串行化。 */
VkResult
panvk_d3d12_internal_cmd_rt_build(struct panvk_device *device, void *cmdbuf,
                                  uint32_t info_count,
                                  const struct panvk_d3d12_rt_build_args *infos);

/* 录一次拷贝（克隆、压缩、序列化、反序列化或工具可视化）。
 *
 * 用途：pfnCopyRaytracingAccelerationStructure 的录制。
 * 调用条件：device 与 cmdbuf、info 非空；mode 是五种之一；按模式应给的加速
 *       结构一侧 buffer 非空且偏移落在缓冲之内，内存一侧的地址非 0（另一侧
 *       不读）；工具可视化还要求 dst_as 的 buffer 非空、余下字节数非 0。
 * 返回：录完 VK_SUCCESS；参数不合法 VK_ERROR_INITIALIZATION_FAILED；公共拷贝
 *       的录制失败时它的 VkResult（记在命令缓冲上）。
 * 所有权：不改所有权；栈上对象在返回前已拆除。 */
VkResult
panvk_d3d12_internal_cmd_rt_copy(struct panvk_device *device, void *cmdbuf,
                                 const struct panvk_d3d12_rt_copy_args *info);

/* 录一次构建后信息（一份类型与目的地、多个源）。
 *
 * 用途：pfnEmitRaytracingAccelerationStructurePostbuildInfo 的录制；构建的
 *       内联构建后信息由 cmd_rt_build 用同一组换算录，不经本入口。
 * 调用条件：device 与 cmdbuf、info 非空；info_type 是四种之内、source_count
 *       非 0、sources 非空且每一项的 buffer 非空；dest_buffer 非空，目的地按
 *       类型是 8 或 16 字节、偏移按 4 字节对齐。
 * 返回：录完 VK_SUCCESS；参数不合法 VK_ERROR_INITIALIZATION_FAILED（本节写出
 *       原因，不录命令）。
 * 所有权：不改所有权。 */
VkResult
panvk_d3d12_internal_cmd_rt_postbuild_info(
   struct panvk_device *device, void *cmdbuf,
   const struct panvk_d3d12_rt_postbuild_args *info);

/* 取驱动匹配标识的 32 字节。
 *
 * 用途：序列化头前 32 字节（DDI 的 DriverOpaqueGUID 加 DriverOpaqueVersioningData）
 *       与本驱动的标识比较之前的取值：前 16 字节是本物理设备的 driverUUID，
 *       后 16 字节是本 BVH 格式的兼容 UUID（bvh/pan_bvh.h 的 pan_bvh_compat_uuid，
 *       与 GetDeviceAccelerationStructureCompatibilityKHR 同一取值）。
 * 调用条件：device 与 out 非空，out 至少 32 字节。
 * 返回：取到时为真并写满 32 字节；参数为空或内部逻辑设备没有启用
 *       VK_KHR_acceleration_structure 时为假并写一行原因，out 不改。
 * 所有权：不改所有权。 */
bool
panvk_d3d12_internal_rt_driver_identifier(struct panvk_device *device,
                                          unsigned char out[32]);

/* 取一次 OMM 数组构建的三项大小（按直方图算）。
 *
 * 用途：pfnGetRaytracingAccelerationStructurePrebuildInfo 对结构类型 2 的大小
 *       回答。
 * 调用条件：device 与 desc、out_sizes 非空；desc 的 triangle_count 等于 counts
 *       的总和。
 * 返回：取到时为真并填好三项（结果大小是 OMM 数组的压缩后大小，构建草稿是 26 个
 *       组计数器，更新草稿为 0）；参数为空或内部逻辑设备没有启用
 *       VK_KHR_acceleration_structure 时为假并写一行原因，out_sizes 写三个 0。
 * 所有权：不改所有权，desc 只在调用期间读取。 */
bool
panvk_d3d12_internal_rt_omm_build_sizes(
   struct panvk_device *device, const struct panvk_d3d12_rt_omm_build_desc *desc,
   struct panvk_d3d12_rt_build_sizes *out_sizes);

/* 录一次 OMM 数组构建（含内联构建后信息）。
 *
 * 用途：pfnBuildRaytracingAccelerationStructure 对结构类型 2 的录制。
 * 调用条件：device 与 cmdbuf、info 非空；info->desc 非空、目标与草稿的 buffer
 *       非空且偏移落在缓冲之内；内联构建后信息的目的地按类型是 8 或 16 字节、
 *       偏移按 4 字节对齐。
 * 返回：录完 VK_SUCCESS；参数不合法 VK_ERROR_INITIALIZATION_FAILED；构建的录制
 *       失败时它的 VkResult（记在命令缓冲上）。前一种失败本节写出原因。
 * 所有权：不改所有权；栈上对象与管线在返回前已拆除。
 * 线程：同一命令缓冲的调用由调用方串行化。 */
VkResult
panvk_d3d12_internal_cmd_rt_omm_build(
   struct panvk_device *device, void *cmdbuf,
   const struct panvk_d3d12_rt_omm_build_args *info);

/* 取 OMM 格式的驱动匹配标识 32 字节：前 16 字节是 driverUUID，后 16 字节是 OMM
 * 格式的兼容 UUID（bvh/pan_omm.h 的 pan_omm_compat_uuid，与 Vulkan 的
 * vkGetDeviceMicromapCompatibilityEXT 同一取值）。加速结构的兼容 UUID 与它不同
 * （格式版本与标识字都不一样），D3D12 的序列化数据类型只有 0（加速结构），两种
 * 序列化数据靠这 16 字节区分（d3d12_query_area.c 的注释）。
 * 返回：取到时为真并写满 32 字节；参数为空或内部逻辑设备没有启用
 *       VK_KHR_acceleration_structure 时为假并写一行原因，out 不改。 */
bool
panvk_d3d12_internal_rt_omm_driver_identifier(struct panvk_device *device,
                                              unsigned char out[32]);

/* ==========================================================================
 * 光追管线（D12-ADV-RT，模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/ 的"D3D12 一侧
 *           与 PanVK 一侧的分工"；后端表的一节见 d3d12_device.h）
 *
 * 这一节收建管线（或管线库）与配套的三项（取组句柄、取组栈大小、销毁），以及光追
 * 命令的三项（绑光追管线、设栈大小、录一次 TraceRays）。它们是 D3D12 前端与 PanVK
 * 一侧的分工里 PanVK 的一侧：前端把状态对象的子对象整理成中立结构
 * （d3d12_rtso_rules.h 的 d3d12_rtso_desc）、把每个导出经翻译库单独译成 SPIR-V，再
 * 把阶段、组与库经后端表交给本节；本节换成 Vulkan 的结构，经设备分发表调 PanVK 的
 * 光追管线入口（panvk_vX_rt_pipeline.c，见 panvk_rt_pipeline.h）。标识（组句柄）与
 * 栈大小同样经分发表取：D3D12 的着色器标识就是 PanVK 的组句柄，两者都是 32 字节。
 *
 * 光追命令走 Vulkan 的光追绑定点（VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR）：四套集合
 * 与推常量经"绑定"一节的两个入口交下来，阶段位是六个光追阶段之或，PanVK 的分发表
 * 按这些位把集合写进命令缓冲的光追一组（csf/panvk_cmd_buffer.h 的
 * PANVK_RT_SHADER_STAGE_BITS）；绑管线、设栈大小与 TraceRays 是本节的三项。推常量
 * 区计算、图形与光追三组共用一块，光追根参数写进去之后由 TraceRays 录出的调度着色
 * 器读。
 *
 * 调用规则：
 *
 * - 内部逻辑设备必须启用 VK_KHR_ray_tracing_pipeline 与 VK_KHR_pipeline_library：
 *   建立与查询的四项、命令的三项都经设备分发表调 PanVK 的对应入口，分发表按启用
 *   名单装（vk_device_dispatch_table_load 经 vkGetDeviceProcAddr 查），扩展没有启用
 *   时那些成员是空。建设备的入口按物理设备的报告启用这两个扩展；物理设备没有报告
 *   （开关 RK_VK_RT 关、或架构低于 10）时本节的入口写原因拒绝，前端不调用（D3D12
 *   一侧的层级回答为 0 时不经后端表）。
 * - 阶段按 SPIR-V 交下来：每段经"着色器"一节的
 *   panvk_d3d12_shader_spirv_to_nir_raw 转成 NIR（码流头核对、能力核对、
 *   vk_spirv_to_nir 与平铺资源层级 2 的降级回调都在那一段里），再经
 *   VkPipelineShaderStageNirCreateInfoMESA 交给 PanVK 建管线。预处理由 PanVK 的光追
 *   管线在取到 NIR 之后自己做（panvk_vX_shader.c 的
 *   panvk_per_arch(rt_stage_to_nir)），本节不重复。入口名是码流里的那个（翻译库
 *   发出的码流一律是 main），阶段交下去的 NIR 与它的入口名要对得上。
 * - 越界口径经 VkPipelineRobustnessCreateInfoEXT 按 panvk_d3d12_shader_robustness
 *   的同一口径给出，调用方不选择。
 * - 管线布局由本节建：四套描述符集布局加一条推常量范围（阶段为六个光追阶段之或、
 *   偏移 0、长度是给的推常量字节数；为 0 时没有这条范围），建完管线即收回——PanVK
 *   的管线对象在建立时自己持一份布局引用，销毁管线时放回。第 3 套是当前状态对象的
 *   静态采样器集合，前端按状态对象算出后交下来，第 0、1、2 套是三套堆。
 * - 只读：阶段与组的数组、库句柄数组与四套布局句柄只在调用期间读取。
 * - 命令的三项只在已开始记录的命令缓冲上调用：绑光追管线一项把管线交给命令缓冲的
 *   光追绑定点（PanVK 一侧在绑定时记下编出的调度着色器并置脏位），设栈大小一项记入
 *   动态栈大小（管线一律带 VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR，
 *   栈大小因此在派发之前设一次），TraceRays 一项把四块着色器表与三维线程数交给命令
 *   缓冲。三项都不做 D3D12 的规范核对：表起点的 64 字节对齐、步长是 32 的倍数且不
 *   超过 4096、三维之积的上限与"没有设光追管线时不录"由 D3D12 前端在调本节之前
 *   判，本节只核参数非空与扩展已启用。
 * - 失败时本节写原因（阶段号、组号、字段与取值、VkResult），同一原因只写第一次、
 *   之后只计数。VkResult 折算成 HRESULT 是 D3D12 前端的事。
 * - 所有权：建成的管线归调用方，用本节的销毁入口销毁。库管线与引用它的最终管线是两
 *   个对象，先拆最终管线再拆库。命令的三项不改所有权：命令缓冲只写命令行，交下来的
 *   管线与结构只读。
 * - 线程：入口不加锁，同一状态对象的建拆由调用方串行化（D3D12 的对象由应用外部同
 *   步）。
 * ========================================================================== */

/* 一个组句柄（D3D12 的着色器标识）的字节数。与 D3D12 的
 * D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES、Vulkan 的 shaderGroupHandleSize 都是 32，
 * 后两者与本常量的相等在建立入口里核对。 */
#define PANVK_D3D12_RT_GROUP_HANDLE_BYTES 32u

/* 六个光追阶段的阶段位之或：布局的推常量范围与描述符集可见阶段都用它。 */
#define PANVK_D3D12_RT_STAGE_FLAGS                                             \
   (VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR |         \
    VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR |       \
    VK_SHADER_STAGE_INTERSECTION_BIT_KHR | VK_SHADER_STAGE_CALLABLE_BIT_KHR)

/* 阶段数组里没有该阶段的下标（Vulkan 的 VK_SHADER_UNUSED_KHR 同值）。 */
#define PANVK_D3D12_RT_SHADER_UNUSED 0xFFFFFFFFu

/* 建管线与管线库时本函数要或进 VkRayTracingPipelineCreateInfoKHR::flags 的位
 * （D3D12 管线配置的三个标志换成的中立编号）。两个跳过图元的标志与前端同值：跳过
 * 三角形或程序化图元时 PanVK 不给对应的遍历回调，叶结点因此被忽略。不透明度微图
 * 一项不同值（D3D12 是 …_ALLOW_OPACITY_MICROMAPS_0110 0x400，Vulkan 是 bit 24），
 * 由前端按名字换成 Vulkan 的位再交来；本函数只透传：软件遍历常开微贴图分类，不按
 * 这一位编出两份。
 */
#define PANVK_D3D12_RT_PIPELINE_CREATE_SKIP_TRIANGLES                          \
   ((uint32_t)VK_PIPELINE_CREATE_RAY_TRACING_SKIP_TRIANGLES_BIT_KHR)
#define PANVK_D3D12_RT_PIPELINE_CREATE_SKIP_AABBS                              \
   ((uint32_t)VK_PIPELINE_CREATE_RAY_TRACING_SKIP_AABBS_BIT_KHR)
#define PANVK_D3D12_RT_PIPELINE_CREATE_OPACITY_MICROMAP                        \
   ((uint32_t)VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT)

/* create_flags 里本函数收的位：上面三位。 */
#define PANVK_D3D12_RT_PIPELINE_CREATE_BITS                                    \
   (PANVK_D3D12_RT_PIPELINE_CREATE_SKIP_TRIANGLES |                            \
    PANVK_D3D12_RT_PIPELINE_CREATE_SKIP_AABBS |                                \
    PANVK_D3D12_RT_PIPELINE_CREATE_OPACITY_MICROMAP)

/* 一个光追阶段的中立描述。stage 是 VkShaderStageFlagBits 的取值，取六个光追阶段之一
 * （光线生成 0x100、任意命中 0x200、最近命中 0x400、未命中 0x800、相交 0x1000、可
 * 调用 0x2000）；spirv 与 spirv_size 是一段 SPIR-V 码流，长度规则与"着色器"一节
 * 相同（不小于 20 字节、4 的倍数、首字是魔数）；entry_point 是码流里的入口名。 */
struct panvk_d3d12_rt_stage {
   unsigned stage;
   const void *spirv;
   size_t spirv_size;
   const char *entry_point;
};

/* 一个着色器组的中立描述。type 是 VkRayTracingShaderGroupTypeKHR 的取值（通用 0、
 * 三角形命中组 1、程序化命中组 2）；四个下标是阶段数组的下标，组里没有该阶段时写
 * PANVK_D3D12_RT_SHADER_UNUSED。 */
struct panvk_d3d12_rt_group {
   unsigned type;
   uint32_t general;
   uint32_t closest_hit;
   uint32_t any_hit;
   uint32_t intersection;
};

/* 一条光追管线或一条管线库的中立描述。
 *
 * stages 与 groups 的个数按 stage_count、group_count 给出，只在调用期间读取。
 * is_library 为真时建成管线库（VK_PIPELINE_CREATE_LIBRARY_BIT_KHR）。阶段数可以为 0：
 * 库里可以只有组，最终管线也可以只链接库。libraries 是链接进来的库句柄，个数按
 * library_count（为 0 时可以不链接任何库；非库管线在 group_count 也为 0 时必须有库，
 * 两者都为 0 是空管线）。set_layouts 是四套描述符集布局，次序与
 * PANVK_D3D12_BINDING_LAYOUT_COUNT 相同。push_constant_size 是推常量范围的字节数
 * （0 表示没有推常量）。max_payload_size 与 max_hit_attribute_size 是
 * VkRayTracingPipelineInterfaceCreateInfoKHR 的两个上限；都为 0 时不带库接口，两个
 * 上限不核。create_flags 是 VkRayTracingPipelineCreateInfoKHR::flags 里本函数要或进
 * 去的位：D3D12 管线配置的两个跳过图元标志换成
 * VK_PIPELINE_CREATE_RAY_TRACING_SKIP_TRIANGLES_BIT_KHR（0x1000）与
 * VK_PIPELINE_CREATE_RAY_TRACING_SKIP_AABBS_BIT_KHR（0x2000），不透明度微图一项
 * （D3D12 的 0x400）换成 VK_PIPELINE_CREATE_RAY_TRACING_OPACITY_MICROMAP_BIT_EXT
 * （bit 24；两个取值不同，由前端按名字换），本函数另加
 * VK_PIPELINE_CREATE_LIBRARY_BIT_KHR（is_library 为真时）；其它位拒绝。 */
struct panvk_d3d12_rt_pipeline_desc {
   uint32_t stage_count;
   const struct panvk_d3d12_rt_stage *stages;
   uint32_t group_count;
   const struct panvk_d3d12_rt_group *groups;
   uint32_t max_recursion_depth;
   bool is_library;
   uint32_t library_count;
   const VkPipeline *libraries;
   VkDescriptorSetLayout set_layouts[PANVK_D3D12_BINDING_LAYOUT_COUNT];
   uint32_t push_constant_size;
   uint32_t max_payload_size;
   uint32_t max_hit_attribute_size;
   uint32_t create_flags;
};

/* 建一条光追管线或一条管线库。
 *
 * 用途：pfnCreateStateObject 对光追管线（类型 3）与集合（类型 0）的建立。每个导出由
 *       前端经翻译库单独译成 SPIR-V，全部阶段与命中组在这里建成一条 PanVK 的光追
 *       管线；集合按 desc->is_library 建为管线库，由引用它的光追管线经
 *       desc->libraries 链接（库与最终管线的递归深度必须相同，由 PanVK 一侧核对）。
 * 调用条件：device、desc 与 out_pipeline 非空；阶段数可以为 0（库里只有组、或最终管线
 *       只链接库）；非库管线要么自己带组（group_count 大于 0），要么链接了库
 *       （library_count 大于 0），两者都为 0 是空管线，拒绝；每个阶段的取值与码流合上面
 *       struct 的规则；每个组的三个下标指向阶段数组之内或为
 *       PANVK_D3D12_RT_SHADER_UNUSED；库句柄数组的每一项与四套布局的每一项非空（都在
 *       调用期间读取）；create_flags 只带两位跳过图元标志与不透明度微图那一位置，
 *       其它位拒绝。
 * 返回：成功时 VK_SUCCESS 并经 out_pipeline 交出管线；内部逻辑设备没有启用两个扩展、
 *       参数或取值不合法时 VK_ERROR_INITIALIZATION_FAILED；阶段数组、组数组与布局的
 *       分配失败时 VK_ERROR_OUT_OF_HOST_MEMORY；某一段 SPIR-V 转不出 NIR 时"着色器"
 *       一节那个入口的 VkResult；建管线失败时 PanVK 一侧的 VkResult。失败时本节已写
 *       一行原因，*out_pipeline 为空。
 * 所有权：成功之后管线归调用方，用 panvk_d3d12_internal_rt_pipeline_destroy 销毁；
 *       desc 与它指向的数组只读。管线布局由本节建、建完即收回，调用方看不到它。
 */
VkResult
panvk_d3d12_internal_rt_pipeline_create(
   struct panvk_device *device,
   const struct panvk_d3d12_rt_pipeline_desc *desc, VkPipeline *out_pipeline);

/* 取一组着色器组的组句柄。
 *
 * 用途：pfnGetShaderIdentifier 的取值。一个组 32 字节（PANVK_D3D12_RT_GROUP_HANDLE_BYTES
 *       与物理设备报告的 shaderGroupHandleSize 相等，不等时本节拒绝并写原因），就是
 *       PanVK 给这个组的句柄；D3D12 把它原样写进着色器表，着色器在 GPU 上按它找
 *       组。库管线也可以取（库的组在建立时就分配了句柄）。
 * 调用条件：device 非空、pipeline 是本节建出的管线；group_count 不为 0 时 data 非空、
 *       data_size 不小于 group_count × 32；first_group 加 group_count 不超过管线的
 *       组数。
 * 返回：取到 VK_SUCCESS 并把 group_count × 32 字节写进 data；扩展没启用、参数为空、
 *       data_size 不够或组号越界时 VK_ERROR_INITIALIZATION_FAILED；PanVK 的查询失败
 *       时它的 VkResult。失败时本节已写一行原因，data 的内容不确定。
 * 所有权：不改所有权，管线只读；data 是调用方的内存。
 */
VkResult
panvk_d3d12_internal_rt_pipeline_group_handles(
   struct panvk_device *device, VkPipeline pipeline, uint32_t first_group,
   uint32_t group_count, size_t data_size, void *data);

/* 取组里一个着色器要的栈大小。
 *
 * 用途：pfnGetShaderStackSize 与 pfnGetPipelineStackSize 的取值。group_shader 是
 *       VkShaderGroupShaderKHR 的取值（通用 0、最近命中 1、任意命中 2、相交 3），
 *       决定量组里的哪一个着色器：通用组量 generalShader，命中组按这一项量最近命中、
 *       任意命中或相交。组里没有这一类的着色器、或组号越界时不回答（回 0），因此
 *       前端只对组里确实有的着色器问。
 * 调用条件：device 非空、pipeline 是本节建出的管线；group 小于管线的组数。
 * 返回：字节数；扩展没启用或 pipeline 为空时 0，本节写一行原因；组号越界与组里没有
 *       这一类着色器时也回 0（组号越界的原因由 PanVK 一侧写）。查询本身没有失败码。
 * 所有权：不改所有权，管线只读。
 */
VkDeviceSize
panvk_d3d12_internal_rt_pipeline_group_stack_size(
   struct panvk_device *device, VkPipeline pipeline, uint32_t group,
   VkShaderGroupShaderKHR group_shader);

/* 销毁建管线入口建出的管线。
 *
 * 用途：pfnDestroyStateObject 的销毁。
 * 调用条件：引用这条管线的最终管线已经先拆掉（Vulkan 要求库比引用它的管线活得久）；
 *       device 或 pipeline 为空时什么也不做。
 * 所有权：销毁之后句柄不再可用。库管线被最终管线链接过时，它存下的阶段 NIR 由两条
 *       管线共用，先拆最终管线时库的阶段表还在。
 */
void
panvk_d3d12_internal_rt_pipeline_destroy(struct panvk_device *device,
                                         VkPipeline pipeline);

/* 一块着色器表（VkStridedDeviceAddressRegionKHR 的三项）。address 是首条记录在 GPU
 * 地址空间里的地址，size 是这块表的字节数，stride 是记录之间的步长（0 表示只有一条
 * 记录，规范允许）。三项都是 D3D12 的 D3D12_GPU_VIRTUAL_ADDRESS_RANGE（光线生成区，
 * 只有起点与大小）与 D3D12_GPU_VIRTUAL_ADDRESS_RANGE_AND_STRIDE（其余三块）原样交
 * 下来的值。 */
struct panvk_d3d12_rt_region {
   uint64_t address;
   uint64_t size;
   uint64_t stride;
};

/* 一次 TraceRays 的中立描述：四块着色器表与三维线程数。光线生成区不给步长——一块表
 * 里只有一条光线生成记录，录制时取它的大小作步长（与 vkd3d-proton 的 command.c 中
 * DispatchRays 一项相同）。命中组区的步长由前端按子对象的命中组表算出，本节的录制
 * 原样交下去。 */
struct panvk_d3d12_rt_trace_rays {
   struct panvk_d3d12_rt_region raygen;
   struct panvk_d3d12_rt_region miss;
   struct panvk_d3d12_rt_region hit;
   struct panvk_d3d12_rt_region callable;
   uint32_t width;
   uint32_t height;
   uint32_t depth;
};

/* 把一条光追管线绑进命令缓冲的光追绑定点。
 *
 * 用途：pfnSetPipelineState1 与 pfnSetPipelineState（两者共用"当前管线状态"）录下的
 *       那一步。管线是建立入口建出的最终管线；库管线不能直接绑（规范规定库只供链接），
 *       绑库管线时 PanVK 一侧记下空着色器，随后 TraceRays 一项写原因并不录派发。
 * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲；pipeline 是本节
 *       建出的最终管线（非 VK_NULL_HANDLE）。
 * 返回：已经调用分发表时 VK_SUCCESS；device、cmdbuf 或 pipeline 为空、扩展没有启用
 *       时 VK_ERROR_INITIALIZATION_FAILED，本节写一行原因。
 * 所有权：不改所有权。管线只读，绑定之后仍归调用方。
 */
VkResult
panvk_d3d12_internal_cmd_bind_rt_pipeline(struct panvk_device *device,
                                          VkCommandBuffer cmdbuf,
                                          VkPipeline pipeline);

/* 把栈大小记进命令缓冲的动态栈大小。
 *
 * 用途：pfnSetPipelineStackSize（状态对象上的当前值）与 TraceRays 之前那一次下发。
 *       D3D12 的栈大小是状态对象的一项，不是命令缓冲的状态；Vulkan 的光追管线一律
 *       带 VK_DYNAMIC_STATE_RAY_TRACING_PIPELINE_STACK_SIZE_KHR，因此每次派发之前
 *       按状态对象里的当前值设一次（缺省值由前端按各组的栈大小算出）。
 * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲。
 * 返回：已经调用分发表时 VK_SUCCESS；参数为空、扩展没有启用，或分发表里的
 *       CmdSetRayTracingPipelineStackSizeKHR 为空时 VK_ERROR_INITIALIZATION_FAILED，
 *       本节写一行原因。字节数原样交下去：本节不做取值范围核对，D3D12 一侧的取值
 *       规则由前端判（运行时已丢弃大于等于 0xffffffff 的设定值，驱动收不到）。
 * 所有权：不改所有权。
 */
VkResult
panvk_d3d12_internal_cmd_set_rt_stack_size(struct panvk_device *device,
                                           VkCommandBuffer cmdbuf,
                                           uint32_t stack_size);

/* 录一次光追派发（vkCmdTraceRaysKHR）。
 *
 * 用途：pfnDispatchRays 录下的那一步。四块表原样交给 Vulkan，光线生成区的步长取它的
 *       大小（见上面 struct 的说明），三维线程数同样原样交下去。绑定点、管线与栈大小
 *       是前面三项的事，本节不核对"当前设了哪条管线"：那是 D3D12 前端在调本节之前
 *       判的（没有设光追管线时写原因、不录）。
 * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲；desc 非空；已经
 *       绑过一条最终管线并设过栈大小。
 * 返回：已经调用分发表时 VK_SUCCESS；device、cmdbuf 或 desc 为空、扩展没有启用，或
 *       分发表里的 CmdTraceRaysKHR 为空时 VK_ERROR_INITIALIZATION_FAILED，本节写一行
 *       原因（写出字段与取值）。
 * 所有权：不改所有权，desc 只在调用期间读取。
 */
VkResult
panvk_d3d12_internal_cmd_trace_rays(
   struct panvk_device *device, VkCommandBuffer cmdbuf,
   const struct panvk_d3d12_rt_trace_rays *desc);

/* 录一次间接光追派发（vkCmdTraceRaysIndirect2KHR）。
 *
 * 用途：pfnExecuteIndirect 的光线追踪派发一支录下的那一步。buffer 与 offset 指出应用
 *       的内存里一份 VkTraceRaysIndirectCommand2KHR（四块着色器表的地址、大小、步长与
 *       三个维度，与 D3D12 的 D3D12_DISPATCH_RAYS_DESC 逐字段同位，104 字节），这一份
 *       只在 GPU 上读：本节取缓冲的设备地址加偏移交给 Vulkan，驱动既不另写一份也不回写。
 * 调用条件：逻辑设备已建好；cmdbuf 是这块设备上已开始记录的命令缓冲；buffer 是这块
 *       设备上建出的缓冲，offset 按 4 字节对齐（规范只要求 4 字节，见
 *       chapters/commonvalidity/trace_rays_indirect_common.adoc 的 VUID-...-03634），
 *       已经绑过一条最终管线并设过栈大小。
 * 返回：已经调用分发表时 VK_SUCCESS；device、cmdbuf 或 buffer 为空，物理设备没有报告
 *       VK_KHR_ray_tracing_maintenance1 或它没有启用、它的
 *       rayTracingPipelineTraceRaysIndirect2 特性没有启用，offset 不是 4 的倍数，缓冲
 *       的设备地址取不到，或分发表里的 CmdTraceRaysIndirect2KHR 为空时
 *       VK_ERROR_INITIALIZATION_FAILED，本节写一行原因（写出字段与取值）。
 * 所有权：不改所有权。
 */
VkResult
panvk_d3d12_internal_cmd_trace_rays_indirect2(struct panvk_device *device,
                                             VkCommandBuffer cmdbuf,
                                             VkBuffer buffer, uint64_t offset);

/* 录一次改状态命令签名里的间接光追派发。
 *
 * 用途：D3D12 的 ExecuteIndirect（动作参数是 DISPATCH_RAYS、且签名改根参数或递增常量）
 *       落到这里：驱动在 CPU 上对 MaxCommandCount 条命令逐条录一次只含一条命令的间接
 *       光追派发。每条命令先按 cmdbuf 的间接执行状态把本条命令的状态值补进这一条命令
 *       刚打包的推常量块（光追绑定点与计算绑定点共用同一份推常量，补丁落在光追管线
 *       自己的着色器上），再调 vkCmdTraceRaysIndirect2KHR。补丁只落到光追管线的着色器
 *       上：这一条命令里换算三个维度的内部计算着色器也读推常量，它那几块不补。
 * 调用条件：device、cmdbuf、args_buffer、buffer 与 desc 非空；这张命令缓冲正在录制；
 *       已经绑过一条最终管线并设过栈大小（前端的光追准备）；四个偏移与两个步长按
 *       4 字节对齐；desc 的补丁项不超过 PANVK_D3D12_ISTAT_MAX_OPS 个，每项的
 *       src_offset 对齐、加该项的字节数不超过 stride；推常量与递增常量的 dst 小于
 *       64；本入口不接受顶点缓冲与索引缓冲项（光线追踪派发的签名没有它们）。
 *       max_count 为 0 时什么也不录。动作参数从 args_buffer 的 args_offset 加
 *       i × args_stride 读（一份 VkTraceRaysIndirectCommand2KHR，104 字节；前端带
 *       计数缓冲时是改写过的临时缓冲），状态值从 buffer 的 offset 加 i × stride 读。
 * 返回：成功时 VK_SUCCESS；参数不合上面条件、物理设备没有报告或没有启用
 *       VK_KHR_ray_tracing_maintenance1 与它的 rayTracingPipelineTraceRaysIndirect2
 *       特性、分发表里的 CmdTraceRaysIndirect2KHR 为空、或缓冲的设备地址取不到时写
 *       一行原因并回 VK_ERROR_INITIALIZATION_FAILED。
 * 所有权：不改所有权；缓冲句柄只在录制期间存进命令流。
 */
VkResult
panvk_d3d12_internal_cmd_trace_rays_indirect_state(
   struct panvk_device *device, VkCommandBuffer cmdbuf, VkBuffer args_buffer,
   uint64_t args_offset, uint32_t args_stride, VkBuffer buffer, uint64_t offset,
   uint32_t stride, uint32_t max_count,
   const struct panvk_d3d12_istat_desc *desc);

#ifdef __cplusplus
}
#endif

#endif /* PANVK_D3D12_H */
