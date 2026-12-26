/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PVK-DEV
 *
 * D3D12 前端用的 PanVK 内部实例、物理设备与逻辑设备。三者都不经 Vulkan 加载器、
 * 也不经适配器枚举：
 *
 * - 实例：直接调 ICD 入口 panvk_CreateInstance。加载器那侧的实例创建、层、扩展
 *   协商一律不参与；PanVK 的枚举钩子在实例上只是挂上，本模块从不调它。
 * - 物理设备：由调用方已经建好的 kmod 设备建（D3D12 前端经运行时回调建的那个，
 *   pan_wddm_kmod_dev_create_from_d3d12）。kmod 设备经 device->kmod.dev 预设给
 *   panvk_physical_device.c 的 create_kmod_dev，它见到非 NULL 就直接采用，不按
 *   LUID 另开一个。没有预设时按 LUID 自建，与 Vulkan 驱动那一档相同。
 * - 逻辑设备：直接调 ICD 入口 panvk_CreateDevice。沿用物理设备的 kmod 设备（见
 *   panvk_physical_device.h 的 preset 记号），不按 LUID 另开；VM 仍由逻辑设备在
 *   这个设备上建，拆除逻辑设备时不动这个设备。不启用实例扩展；设备扩展按物理
 *   设备的报告启用，至多二十九个：二十六个带特性结构，
 *   VK_KHR_deferred_host_operations、VK_KHR_pipeline_library 与
 *   VK_EXT_shader_viewport_index_layer 没有自己的特性结构，最后一项由两项输出
 *   特性决定。名单写在
 *   panvk_d3d12_internal_logical_device_create，里面没有窗口系统接口，所以这台
 *   设备没有可用的窗口系统入口。按 0 个队列建：
 *   D3D12 的命令队列由队列一节的入口在建成之后另建（panvk_d3d12_queue.c）。
 *
 * 本文件只被 D3D12 驱动编译（src/panfrost/d3d12/meson.build 的一份静态库），
 * Vulkan 驱动那一档的编译单元与产物不因本文件改变。
 *
 * 函数声明、每个入口的返回值含义与两侧共用的结构在 panvk_d3d12.h（模块文档
 * rk3588gpu-win/docs/d3d12/backend/internal-api/），本文件给出下面这些约定的实现。
 *
 * 所有权：
 * - 预设的 kmod 设备在交给物理设备之后归物理设备，由 panvk_physical_device_finish
 *   经 create_kmod_dev 的销毁路径销毁。调用方此后不得再单独销毁它。
 * - 结构分配失败（vk_zalloc 返回 NULL）时，预设的 kmod 设备没有交进物理设备，管理权
 *   仍在调用方。因此物理设备的建立有两个入口：panvk_d3d12_internal_physical_device_create
 *   只返回结果，panvk_d3d12_internal_physical_device_create_owned 另经 out_adopted 回答
 *   该 kmod 设备是否已经交出去，D3D12 前端用后者决定收尾时删不删它。
 * - 物理设备归调用方，销毁用 panvk_d3d12_internal_physical_device_destroy。
 * - 逻辑设备归调用方，销毁用 panvk_d3d12_internal_logical_device_destroy。逻辑设备
 *   沿用物理设备的 kmod 设备（物理设备上的预设记号），不按 LUID 另开；拆除它时
 *   不销毁该设备，VM 仍由逻辑设备在这个设备上建。
 * - 物理设备不登记进实例的物理设备链表：那张表由适配器枚举填充、由
 *   vkDestroyInstance 按表销毁，内部的物理设备由 D3D12 设备对象自己收尾。因此销毁
 *   次序是逻辑设备先、物理设备后、实例最后。
 * - 运行时要求预留的 GPU 地址（D3D12DDIARG_CREATEDEVICE_0109 的 pReserveRanges）
 *   经 panvk_d3d12_internal_address_reserve 在逻辑设备的地址分配器里预留：这一段从
 *   主地址堆挪进预留池，之后的按给定地址取址从这里取。建设备把它当作紧跟内部逻辑设备
 *   的一步（逻辑设备 → 预留 → 零顶点缓冲 → 绑定布局），有一条占不住即建设备失败、
 *   返回 E_INVALIDARG，调用方据此写日志并按相反次序拆掉已建成的步。
 * - 建成之后，panvk_d3d12_internal_gpu_info 把内核报的 GPU 参数（GPU 号、核心掩码、
 *   L2 切片数、地址位数）交给 D3D12 前端写进日志。
 */

#include "util/macros.h"
#include "util/simple_mtx.h"
#include "util/u_atomic.h"

#include "vk_alloc.h"
#include "vk_log.h"

#include "panvk_d3d12.h"

#include "panvk_buffer.h"
#include "panvk_device.h"
#include "panvk_entrypoints.h"
#include "panvk_instance.h"
#include "panvk_physical_device.h"
#include "panvk_priv_bo.h"

/* 运行时预留范围的裁剪（D12-MEM-GVA）：纯函数头在 panfrost/lib，只引 <stdint.h>。
 * D3D12 前端合并预留范围时经 d3d12_resource_rules.h 的薄包装调同一份，两侧对
 * "落在地址堆内的部分"的判定逐条相同；本文件不包含 D3D12 前端的头。 */
#include "panfrost/lib/pan_va_range.h"

#ifdef PAN_WDDM

#include "lib/kmod/pan_wddm_kmod.h"
#include "pan_props.h"

/* 内部实例报告的 Vulkan 版本取 1.4、补丁号 0。
 * panvk_EnumerateInstanceVersion 对所有平台都报告 1.4，与平台无关。
 * 内部实例不面向应用，取该值即可：低于它不会多出能力，高于它
 * vk_instance_init 会把应用版本截到实例版本。 */
#define PANVK_D3D12_INTERNAL_API_VERSION VK_MAKE_API_VERSION(0, 1, 4, 0)

VkResult
panvk_d3d12_internal_instance_create(struct panvk_instance **out_instance)
{
   const VkApplicationInfo app_info = {
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "rk3588gpu_umd12",
      .applicationVersion = 1,
      .pEngineName = "rk3588gpu_umd12",
      .engineVersion = 1,
      .apiVersion = PANVK_D3D12_INTERNAL_API_VERSION,
   };
   const VkInstanceCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app_info,
   };
   VkInstance handle = VK_NULL_HANDLE;
   VkResult result;

   if (out_instance == NULL) {
      mesa_loge("panvk_d3d12: internal instance create: out_instance is NULL");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   result = panvk_CreateInstance(&create_info, NULL, &handle);
   if (result != VK_SUCCESS) {
      mesa_loge("panvk_d3d12: internal instance create failed (VkResult %d)",
                (int)result);
      return result;
   }

   *out_instance = panvk_instance_from_handle(handle);
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_instance_destroy(struct panvk_instance *instance)
{
   if (instance == NULL)
      return;

   panvk_DestroyInstance(panvk_instance_to_handle(instance), NULL);
}

/* 物理设备的建立本体。out_adopted 可以为 NULL：非 NULL 时回答预设的 kmod 设备是否
 * 已经交出去——交出去之后由物理设备的销毁路径删除，为假时它仍在调用方手里。 */
static VkResult
physical_device_create(struct panvk_instance *instance,
                       struct pan_kmod_dev *preset_kmod_dev,
                       struct panvk_physical_device **out_device,
                       bool *out_adopted)
{
   struct panvk_physical_device *device;
   VkResult result;

   if (out_adopted != NULL)
      *out_adopted = false;

   if (instance == NULL || out_device == NULL) {
      mesa_loge("panvk_d3d12: internal physical device create: instance is %s, "
                "out_device is %s",
                instance == NULL ? "NULL" : "valid",
                out_device == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 结构分配失败时物理设备没有建出来，预设的 kmod 设备也没有交进去，
    * 管理权仍在调用方。 */
   device = vk_zalloc(&instance->vk.alloc, sizeof(*device), 8,
                      VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
   if (device == NULL)
      return panvk_error(instance, VK_ERROR_OUT_OF_HOST_MEMORY);

   /* 预设的 kmod 设备由 create_kmod_dev 直接采用（同一个适配器上不再另开一个）；
    * 没有预设时留空，由它按 LUID 自建。LUID 只在预设时从这里填，按 LUID 自建的那条
    * 路由调用方在 device 里先行填好。 */
   device->kmod.dev = preset_kmod_dev;
   if (preset_kmod_dev != NULL)
      device->wddm_adapter_luid = pan_wddm_kmod_dev_get_luid64(preset_kmod_dev);

   /* 从这一行起，init 的失败路径会调 destroy_kmod_dev，预设的 kmod 设备由它删除；
    * 因此管理权已经交出去了，与 init 的结果无关。 */
   if (out_adopted != NULL)
      *out_adopted = true;

   /* D3D12 的着色器缓存走运行时的回调（d3d12_shader_cache.c）：内部物理设备不打开
    * mesa 的盘上缓存，置这个记号之后 init_shader_caches 照算 UUID 但不建缓存。 */
   device->skip_disk_cache = true;

   result = panvk_physical_device_init(device, instance, NULL);
   if (result != VK_SUCCESS) {
      /* 失败的物理设备由 init 的失败路径拆干净（含预设的 kmod 设备），这里只回收
       * 结构本身，与适配器枚举的失败处理相同。 */
      mesa_loge("panvk_d3d12: internal physical device init failed (VkResult %d, "
                "kmod device %s)",
                (int)result, preset_kmod_dev ? "preset" : "by LUID");
      vk_free(&instance->vk.alloc, device);
      return result;
   }

   mesa_logi("panvk_d3d12: internal physical device ready: %s, %u cores, "
             "kmod device %s",
             device->name,
             (unsigned)util_bitcount64(device->compute_core_mask),
             preset_kmod_dev ? "preset" : "created by LUID");

   *out_device = device;
   return VK_SUCCESS;
}

VkResult
panvk_d3d12_internal_physical_device_create(
   struct panvk_instance *instance, struct pan_kmod_dev *preset_kmod_dev,
   struct panvk_physical_device **out_device)
{
   return physical_device_create(instance, preset_kmod_dev, out_device, NULL);
}

VkResult
panvk_d3d12_internal_physical_device_create_owned(
   struct panvk_instance *instance, struct pan_kmod_dev *preset_kmod_dev,
   struct panvk_physical_device **out_device, bool *out_adopted)
{
   return physical_device_create(instance, preset_kmod_dev, out_device,
                                 out_adopted);
}

void
panvk_d3d12_internal_physical_device_destroy(
   struct panvk_physical_device *device)
{
   if (device == NULL)
      return;

   panvk_physical_device_finish(device);
   vk_free(&device->vk.instance->alloc, device);
}

/* D3D12 的编译、绘制、间接执行、图形管线状态的翻译、纹理拷贝、着色器、查询、
 * 几何、多视口、细分、变换反馈、动态深度偏移、视图实例化、动态渲染、绘制路径的
 * 动态状态、计算导数、maintenance9、长向量、重心坐标、光线追踪与网格着色要启用的
 * 一百零六项特性，名字按 panvk_d3d12_internal_enabled_features 的交集逐项列出。
 * 报告里没有的（交集为假）写一行原因；建成行逐项写出启用与否。 */
static const char *const panvk_d3d12_feature_names[
   PANVK_D3D12_ENABLED_FEATURE_COUNT] = {
   "nullDescriptor",
   "vertexPipelineStoresAndAtomics",
   "fragmentStoresAndAtomics",
   "shaderClipDistance",
   "shaderCullDistance",
   "sampleRateShading",
   "shaderStorageImageReadWithoutFormat",
   "shaderStorageImageWriteWithoutFormat",
   "dualSrcBlend",
   "fillModeNonSolid",
   "depthClamp",
   "independentBlend",
   "logicOp",
   "wideLines",
   "depthClipEnable",
   "rectangularLines",
   "bresenhamLines",
   "vertexAttributeInstanceRateDivisor",
   "vertexAttributeInstanceRateZeroDivisor",
   "maintenance8",
   "shaderInt64",
   "shaderInt16",
   "shaderFloat16",
   "shaderInt8",
   "storageBuffer16BitAccess",
   "uniformAndStorageBuffer16BitAccess",
   "storageBuffer8BitAccess",
   "uniformAndStorageBuffer8BitAccess",
   "shaderBufferInt64Atomics",
   "shaderSharedInt64Atomics",
   "shaderImageInt64Atomics",
   "scalarBlockLayout",
   "uniformBufferStandardLayout",
   "shaderSubgroupExtendedTypes",
   "subgroupSizeControl",
   "computeFullSubgroups",
   "shaderIntegerDotProduct",
   "shaderDemoteToHelperInvocation",
   "occlusionQueryPrecise",
   "pipelineStatisticsQuery",
   "hostQueryReset",
   "geometryShader",
   "shaderTessellationAndGeometryPointSize",
   "multiViewport",
   "shaderOutputViewportIndex",
   "shaderOutputLayer",
   "shaderImageGatherExtended",
   "imageCubeArray",
   "shaderUniformBufferArrayDynamicIndexing",
   "shaderSampledImageArrayDynamicIndexing",
   "shaderStorageBufferArrayDynamicIndexing",
   "shaderStorageImageArrayDynamicIndexing",
   "shaderDrawParameters",
   "runtimeDescriptorArray",
   "shaderUniformTexelBufferArrayDynamicIndexing",
   "shaderStorageTexelBufferArrayDynamicIndexing",
   "shaderUniformBufferArrayNonUniformIndexing",
   "shaderSampledImageArrayNonUniformIndexing",
   "shaderStorageBufferArrayNonUniformIndexing",
   "shaderStorageImageArrayNonUniformIndexing",
   "shaderUniformTexelBufferArrayNonUniformIndexing",
   "shaderStorageTexelBufferArrayNonUniformIndexing",
   "bufferDeviceAddress",
   "vulkanMemoryModel",
   "vulkanMemoryModelDeviceScope",
   "descriptorBindingUniformBufferUpdateAfterBind",
   "descriptorBindingSampledImageUpdateAfterBind",
   "descriptorBindingStorageImageUpdateAfterBind",
   "descriptorBindingStorageBufferUpdateAfterBind",
   "descriptorBindingUniformTexelBufferUpdateAfterBind",
   "descriptorBindingStorageTexelBufferUpdateAfterBind",
   "descriptorBindingPartiallyBound",
   "descriptorBindingVariableDescriptorCount",
   "mutableDescriptorType",
   "multiDrawIndirect",
   "drawIndirectFirstInstance",
   "drawIndirectCount",
   "conditionalRendering",
   "tessellationShader",
   "extendedDynamicState2PatchControlPoints",
   "transformFeedback",
   "geometryStreams",
   "depthBiasClamp",
   "multiview",
   "dynamicRendering",
   "maintenance5",
   "extendedDynamicState",
   "extendedDynamicState2",
   "computeDerivativeGroupLinear",
   "computeDerivativeGroupQuads",
   "shaderQuadControl",
   "shaderMaximalReconvergence",
   "shaderStorageImageMultisample",
   "maintenance9",
   "longVector",
   "fragmentShaderBarycentric",
   "accelerationStructure",
   "rayQuery",
   "descriptorBindingAccelerationStructureUpdateAfterBind",
   "rayTracingPipeline",
   "rayTracingPipelineTraceRaysIndirect2",
   "rayTraversalPrimitiveCulling",
   "meshShader",
   "taskShader",
   "meshShaderQueries",
   "multiviewMeshShader",
};

/* 交集按同一份次序取值：第 i 个名字对应第 i 个取值。core 与各扩展特性分在几个
 * 结构里，这里合成一张表，写原因行与建成行用。 */
static void
panvk_d3d12_enabled_feature_values(const struct panvk_d3d12_enabled_features *f,
                                   bool values[PANVK_D3D12_ENABLED_FEATURE_COUNT])
{
   values[0] = f->null_descriptor;
   values[1] = f->core.vertexPipelineStoresAndAtomics;
   values[2] = f->core.fragmentStoresAndAtomics;
   values[3] = f->core.shaderClipDistance;
   values[4] = f->core.shaderCullDistance;
   values[5] = f->core.sampleRateShading;
   values[6] = f->core.shaderStorageImageReadWithoutFormat;
   values[7] = f->core.shaderStorageImageWriteWithoutFormat;
   values[8] = f->core.dualSrcBlend;
   values[9] = f->core.fillModeNonSolid;
   values[10] = f->core.depthClamp;
   values[11] = f->core.independentBlend;
   values[12] = f->core.logicOp;
   values[13] = f->core.wideLines;
   values[14] = f->depth_clip_enable;
   values[15] = f->rectangular_lines;
   values[16] = f->bresenham_lines;
   values[17] = f->vertex_attribute_instance_rate_divisor;
   values[18] = f->vertex_attribute_instance_rate_zero_divisor;
   values[19] = f->maintenance8;
   values[20] = f->core.shaderInt64;
   values[21] = f->core.shaderInt16;
   values[22] = f->shader_float16;
   values[23] = f->shader_int8;
   values[24] = f->storage_buffer_16bit_access;
   values[25] = f->uniform_and_storage_buffer_16bit_access;
   values[26] = f->storage_buffer_8bit_access;
   values[27] = f->uniform_and_storage_buffer_8bit_access;
   values[28] = f->shader_buffer_int64_atomics;
   values[29] = f->shader_shared_int64_atomics;
   values[30] = f->shader_image_int64_atomics;
   values[31] = f->scalar_block_layout;
   values[32] = f->uniform_buffer_standard_layout;
   values[33] = f->shader_subgroup_extended_types;
   values[34] = f->subgroup_size_control;
   values[35] = f->compute_full_subgroups;
   values[36] = f->shader_integer_dot_product;
   values[37] = f->shader_demote_to_helper_invocation;
   values[38] = f->core.occlusionQueryPrecise;
   values[39] = f->core.pipelineStatisticsQuery;
   values[40] = f->host_query_reset;
   values[41] = f->core.geometryShader;
   values[42] = f->core.shaderTessellationAndGeometryPointSize;
   values[43] = f->core.multiViewport;
   values[44] = f->shader_output_viewport_index;
   values[45] = f->shader_output_layer;
   values[46] = f->core.shaderImageGatherExtended;
   values[47] = f->core.imageCubeArray;
   values[48] = f->core.shaderUniformBufferArrayDynamicIndexing;
   values[49] = f->core.shaderSampledImageArrayDynamicIndexing;
   values[50] = f->core.shaderStorageBufferArrayDynamicIndexing;
   values[51] = f->core.shaderStorageImageArrayDynamicIndexing;
   values[52] = f->shader_draw_parameters;
   values[53] = f->runtime_descriptor_array;
   values[54] = f->shader_uniform_texel_buffer_array_dynamic_indexing;
   values[55] = f->shader_storage_texel_buffer_array_dynamic_indexing;
   values[56] = f->shader_uniform_buffer_array_non_uniform_indexing;
   values[57] = f->shader_sampled_image_array_non_uniform_indexing;
   values[58] = f->shader_storage_buffer_array_non_uniform_indexing;
   values[59] = f->shader_storage_image_array_non_uniform_indexing;
   values[60] = f->shader_uniform_texel_buffer_array_non_uniform_indexing;
   values[61] = f->shader_storage_texel_buffer_array_non_uniform_indexing;
   values[62] = f->buffer_device_address;
   values[63] = f->vulkan_memory_model;
   values[64] = f->vulkan_memory_model_device_scope;
   values[65] = f->descriptor_binding_uniform_buffer_update_after_bind;
   values[66] = f->descriptor_binding_sampled_image_update_after_bind;
   values[67] = f->descriptor_binding_storage_image_update_after_bind;
   values[68] = f->descriptor_binding_storage_buffer_update_after_bind;
   values[69] = f->descriptor_binding_uniform_texel_buffer_update_after_bind;
   values[70] = f->descriptor_binding_storage_texel_buffer_update_after_bind;
   values[71] = f->descriptor_binding_partially_bound;
   values[72] = f->descriptor_binding_variable_descriptor_count;
   values[73] = f->mutable_descriptor_type;
   values[74] = f->multi_draw_indirect;
   values[75] = f->draw_indirect_first_instance;
   values[76] = f->draw_indirect_count;
   values[77] = f->conditional_rendering;
   values[78] = f->core.tessellationShader;
   values[79] = f->extended_dynamic_state2_patch_control_points;
   values[80] = f->transform_feedback;
   values[81] = f->geometry_streams;
   values[82] = f->core.depthBiasClamp;
   values[83] = f->multiview;
   values[84] = f->dynamic_rendering;
   values[85] = f->maintenance5;
   values[86] = f->extended_dynamic_state;
   values[87] = f->extended_dynamic_state2;
   values[88] = f->compute_derivative_group_linear;
   values[89] = f->compute_derivative_group_quads;
   values[90] = f->shader_quad_control;
   values[91] = f->shader_maximal_reconvergence;
   values[92] = f->core.shaderStorageImageMultisample;
   values[93] = f->maintenance9;
   values[94] = f->long_vector;
   values[95] = f->fragment_shader_barycentric;
   values[96] = f->acceleration_structure;
   values[97] = f->ray_query;
   values[98] = f->descriptor_binding_acceleration_structure_update_after_bind;
   values[99] = f->ray_tracing_pipeline;
   values[100] = f->ray_tracing_pipeline_trace_rays_indirect2;
   values[101] = f->ray_traversal_primitive_culling;
   values[102] = f->mesh_shader;
   values[103] = f->task_shader;
   values[104] = f->mesh_shader_queries;
   values[105] = f->multiview_mesh_shader;
}

/* 建成行放不下全部项时接在已写部分之后的标记，读日志时据此知道后面的项没有列出。 */
static const char panvk_d3d12_features_line_truncated[] = "...(truncated)";

/* 建成行截断的原因只写第一次，之后只计数（写法同下面地址预留的原因行）。 */
static uint32_t d3d12_features_line_logs;

/* 建成行的启用特性一段："nullDescriptor=1, vertexPipelineStoresAndAtomics=1,
 * ..."，一百零六项逐项列出（=1 启用、=0 报告里没有而没有启用）。
 *
 * 缓冲末尾始终留出截断标记的位置：某一项放不下时，从这一项起都不写，在已写部分
 * 之后接上标记，并写一行原因（第几项、项名、缓冲大小），不让后半段悄悄丢掉。
 * size 不大于标记长度时只写空串。 */
static void
panvk_d3d12_enabled_features_line(const struct panvk_d3d12_enabled_features *f,
                                  char *buf, size_t size)
{
   const size_t marker = sizeof(panvk_d3d12_features_line_truncated);
   bool values[PANVK_D3D12_ENABLED_FEATURE_COUNT];
   size_t budget;
   size_t used = 0;

   if (size == 0)
      return;
   buf[0] = '\0';
   if (size <= marker)
      return;
   budget = size - marker;

   panvk_d3d12_enabled_feature_values(f, values);

   for (uint32_t i = 0; i < PANVK_D3D12_ENABLED_FEATURE_COUNT; i++) {
      int written = snprintf(buf + used, budget - used, "%s%s=%d",
                             i > 0 ? ", " : "", panvk_d3d12_feature_names[i],
                             values[i] ? 1 : 0);
      if (written < 0 || (size_t)written >= budget - used) {
         /* used 不超过 budget，标记连同结尾的 NUL 恰好放得下。 */
         memcpy(buf + used, panvk_d3d12_features_line_truncated, marker);
         if (p_atomic_inc_return(&d3d12_features_line_logs) == 1)
            mesa_loge("panvk_d3d12: internal logical device: the enabled "
                      "features line is truncated at item %u of %u (%s): the "
                      "line buffer is %zu bytes, items %u to %u are not listed",
                      i + 1, (unsigned)PANVK_D3D12_ENABLED_FEATURE_COUNT,
                      panvk_d3d12_feature_names[i], size, i + 1,
                      (unsigned)PANVK_D3D12_ENABLED_FEATURE_COUNT);
         return;
      }
      used += (size_t)written;
   }
}

VkResult
panvk_d3d12_internal_enabled_features(const struct vk_features *supported,
                                      struct panvk_d3d12_enabled_features *out)
{
   if (supported == NULL || out == NULL) {
      mesa_loge("panvk_d3d12: enabled features: supported is %s, out is %s",
                supported == NULL ? "NULL" : "valid",
                out == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* D3D12 要的一百零六项，逐项与物理设备的报告取交集：报告为真才启用。报告里的
    * 其它特性（smoothLines、primitiveFragmentShadingRateMeshShader 等）不在名单
    * 里，一律不启用。
    * dualSrcBlend 是混合因子用 SRC1 系列（D3D12 的双源混合）时 Vulkan 要求启用
    * 的特性（VUID-VkPipelineColorBlendAttachmentState-srcColorBlendFactor-00608
    * 至 -00611）。图形管线状态翻译出的线框、深度钳制与裁剪、逻辑运算、独立混合、
    * 宽线、矩形与 Bresenham 线、按实例步进率各要启用对应的特性，否则那些取值在
    * Vulkan 里是无效用法；未启用时前端在用到时拒绝该管线状态（线框、逻辑运算、
    * 独立混合、双源混合），或退回能表达的写法（深度钳制与裁剪、矩形线、宽线），
    * 两种都写原因。maintenance8 放宽 vkCmdCopyImage2 的 aspect 规则：深度或模板
    * 平面与单分量颜色格式之间可以按位拷贝（VUID-vkCmdCopyImage2-srcImage-01551
    * 与 formats-compatible-zs-color），D3D12 的 CopyTextureRegion 在深度纹理与
    * R32、R16、R8 族之间拷贝要用它；未启用时纹理拷贝写原因跳过这类拷贝。
    * 第 21～38 项是着色器要的：64 位与 16 位整数、16 位浮点、8 位整数、16 位与 8 位
    * 存储缓冲访问、三项 64 位原子、两种内存布局、子组扩展类型与子组大小控制、
    * 整数点积、舍弃到辅助调用。着色器模型的判定与翻译选项按它们挑写法，未启用时
    * 前端按低一档的着色器模型处理（D12-SM6 的判定），不在编译时拒绝。
    * 第 39～41 项是查询要的：occlusionQueryPrecise 与 pipelineStatisticsQuery 是
    * VkPhysicalDeviceFeatures 的两项（遮挡查询带精确位、管线统计查询），
    * hostQueryReset 是 VkPhysicalDeviceVulkan12Features 的一项（主机复位查询池）。
    * 未启用时前端按查询堆的类型写原因并拒绝（遮挡堆照样收，精确位只在启用后
    * 接受；统计堆与主机复位被拒）。
    * 第 42～46 项是几何与多视口：geometryShader 决定几何段能不能编（编译入口
    * 在它未启用时拒绝几何段，图形管线状态翻译按它判几何段的输入图元），
    * shaderTessellationAndGeometryPointSize 与它同时报告，multiViewport 让编译按
    * 视口号槽排出固定 varying 槽、图形能力按它取 maxViewports；
    * shaderOutputViewportIndex 与 shaderOutputLayer 是 SPIR-V 的 ShaderViewportIndex
    * 与 ShaderLayer 能力，几何段用 SV_ViewportArrayIndex 与
    * SV_RenderTargetArrayIndex 输出时要求。这五项只在 v10 且几何着色器开关打开时
    * 由 PanVK 报告，未启用时与名单里其它项一样照实为假。
    * 第 47～65 项依次是 shaderImageGatherExtended、imageCubeArray、四项基本
    * 数组动态索引（uniform buffer、sampled image、storage buffer、storage
    * image）、shaderDrawParameters、runtimeDescriptorArray、两项 texel 缓冲
    * 数组动态索引（uniform、storage）、六项数组非一致索引（uniform buffer、
    * sampled image、storage buffer、storage image、uniform texel buffer、
    * storage texel buffer）、bufferDeviceAddress、vulkanMemoryModel 与
    * vulkanMemoryModelDeviceScope。它们对应翻译库声明的描述符索引、地址与
    * 内存模型能力；两项内存模型一起启用，Device 作用域才可使用。
    * 第 66～78 项依次是六种描述符类型的 UpdateAfterBind（uniform buffer、
    * sampled image、storage image、storage buffer、uniform texel buffer、
    * storage texel buffer）、PartiallyBound、VariableDescriptorCount、
    * mutableDescriptorType，以及间接绘制与条件渲染的四项：multiDrawIndirect、
    * drawIndirectFirstInstance、drawIndirectCount 与 conditionalRendering。
    * 前八项允许布局使用更新后绑定、部分绑定与可变描述符个数，第 74 项允许
    * CBV/SRV/UAV 堆使用可变描述符类型。末四项里前三个放行 ExecuteIndirect 的绘制
    * 一支经 PanVK 的间接绘制入口在 GPU 上循环（条数大于 1、带计数缓冲时 Vulkan
    * 要求启用后两项），conditionalRendering 放行 D3D12 的谓词在命令流里跳过作业，
    * 它只在 VK_EXT_conditional_rendering 被物理设备报告时启用（建设备的入口判）。
    * 第 79～80 项是细分：tessellationShader 放行外壳与域两段的编译（编译入口
    * 在它未启用时拒绝这两段），extendedDynamicState2PatchControlPoints 放行
    * 补丁控制点数的动态状态（设图形状态的第十项，绘制路径每次绘制另设）；它
    * 只在 VK_EXT_extended_dynamic_state2 被物理设备报告时启用（建设备的入口
    * 判），tessellationShader 与几何着色器同一个开关（panvk_vX_physical_device.c
    * 只在 v10 且开关打开时报）。
    * 第 81～82 项是变换反馈：transformFeedback 放行流输出缓冲的绑定与变换反馈的
    * 开始与结束，geometryStreams 放行第 1～3 条流的声明；两项都随
    * VkPhysicalDeviceTransformFeedbackFeaturesEXT，只在 VK_EXT_transform_feedback
    * 被物理设备报告时启用（建设备的入口判），与几何着色器同一个开关。
    * 第 83～85 项是动态深度偏移、视图实例化与动态渲染：depthBiasClamp 在 core，
    * vkCmdSetDepthBias 的钳位非 0 时要求它已启用
    * （VUID-vkCmdSetDepthBias-depthBiasClamp-00790）；multiview 随
    * VkPhysicalDeviceVulkan11Features，放行动态渲染通道的多视图掩码与编译时按
    * 视图的降低；dynamicRendering 随 VkPhysicalDeviceVulkan13Features，本驱动一直
    * 经 vkCmdBeginRendering 开通道（VUID-vkCmdBeginRendering-dynamicRendering-
    * 06446 要求它已启用）。三项都不挂扩展，按核心版本启用。
    * 第 86～88 项是绘制路径的 maintenance5、extendedDynamicState 与
    * extendedDynamicState2。maintenance5 未启用时，点图元在没有细分与几何段时
    * 要求顶点段写 PointSize（VUID-vkCmdDraw-primitiveTopology-10748），D3D12 的
    * 着色器不写它，绘制按 1.0 画点正是 maintenance5 定义的行为；绑索引缓冲走
    * vkCmdBindIndexBuffer2，索引范围同样由它定义。后两项是绘制路径设的动态状态
    * 所属的特性：拓扑、带个数的视口与裁剪框、顶点步长与深度写入属于前一项，
    * 条带切断与深度偏移开关属于后一项。实例与设备的版本都不低于 1.3 时规范不要求
    * 启用它们（VUID-vkCmdSetPrimitiveTopology-None-08971、
    * VUID-vkCmdSetPrimitiveRestartEnable-None-08970 与建管线的
    * VUID-VkGraphicsPipelineCreateInfo-pDynamicStates-03378、-04868），启用之后
    * 这些用法不再依赖版本。三项各随自己扩展的特性结构，只在扩展被物理设备报告时
    * 启用（建设备的入口判）。
    * 第 89～93 项是计算导数、四元组控制、最大重汇合与多重采样存储图像。
    * computeDerivativeGroupLinear 与 computeDerivativeGroupQuads 是 6.6 一级的计算
    * 着色器四元组求导，放行 1D 与 2D 的四元组导数与 QuadReadAcross*；
    * shaderQuadControl 与 shaderMaximalReconvergence 放行 6.7 一级的 QuadAny、
    * QuadAll 与 [WaveOpsIncludeHelperLanes]；shaderStorageImageMultisample 放行
    * 可写多重采样纹理（6.7 一级的可选能力）。前四项各随自己的特性结构，只在扩展
    * 被物理设备报告时启用；shaderQuadControl 另要 shaderMaximalReconvergence
    * 已启用，后者未启用时它一并收成假（建设备的入口判）。
    * 第 94 项是 maintenance9：6.9 一级的 16 位与 64 位位运算的向量形式要它，随
    * VkPhysicalDeviceMaintenance9FeaturesKHR 交，只在 VK_KHR_maintenance9 被物理
    * 设备报告时启用。未启用时着色器模型的判定停在 6.9 的 maintenance9 一条。
    * 第 95 项是 longVector：6.9 一级的长向量（5～1024 个分量）要它，随
    * VkPhysicalDeviceShaderLongVectorFeaturesEXT 交，只在 VK_EXT_shader_long_vector
    * 被物理设备报告时启用。未启用时着色器模型的判定停在 6.9 的 longVector 一条，
    * 编译入口拒绝声明 LongVectorEXT 的 SPIR-V。
    * 第 96 项是 fragmentShaderBarycentric：6.1 一级的重心坐标（SV_Barycentrics 与
    * 按顶点取属性），随 VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR 交，
    * 只在 VK_KHR_fragment_shader_barycentric 被物理设备报告时启用。放行 SPIR-V 的
    * FragmentBarycentricKHR 能力与 BaryCoordKHR、BaryCoordNoPerspKHR、PerVertexKHR
    * 三个内建；未启用时前端按系统值拒绝 SV_Barycentrics，翻译库改发 AMD 的显式
    * 顶点参数扩展，内部设备不启用它。
    * 第 97～101 项是光线追踪：accelerationStructure 放行加速结构的构建与拷贝
    * （后端表"光线追踪"一节经 PanVK 的四个入口落到公共运行时），rayQuery 放行
    * 各阶段着色器里的内联光线查询（编译接入按它放行），第三项放行加速结构
    * 描述符的更新后绑定，第四项 rayTracingPipeline 放行光追管线与管线库的建立，
    * 第五项 rayTraversalPrimitiveCulling 放行遍历时的图元剔除（D3D12 的光线标志
    * 含按图元筛选的两项，前端恒要求翻译库发出这一能力）。前三项随
    * VkPhysicalDeviceAccelerationStructureFeaturesKHR 与
    * VkPhysicalDeviceRayQueryFeaturesKHR 交，后两项随
    * VkPhysicalDeviceRayTracingPipelineFeaturesKHR，只在
    * VK_KHR_acceleration_structure、VK_KHR_ray_query 与
    * VK_KHR_ray_tracing_pipeline 被物理设备报告时启用（建设备的入口判）；PanVK 在
    * 架构 10 及以上随开关 RK_VK_RT 报它们（panvk_vX_physical_device.c）。
    * 第 102～105 项是网格着色：meshShader 与 taskShader 放行 D3D12 的网格与放大
    * 着色器（网格段与任务段）的编译与 vkCmdDrawMeshTasks* 的绘制，meshShaderQueries
    * 放行任务、网格调用数的管线统计与网格图元生成查询（PIPELINE_STATISTICS1 的
    * 三项），multiviewMeshShader 放行带视图掩码的网格绘制（视图实例化）。四项随
    * VkPhysicalDeviceMeshShaderFeaturesEXT 交，只在 VK_EXT_mesh_shader 被物理设备
    * 报告时启用；multiviewMeshShader 另要视图实例化可用，在建设备的入口判。PanVK
    * 在架构 10 且几何着色器开关打开时随开关 RK_VK_MESH 报它们
    * （panvk_mesh_caps.h）。 */
   *out = (struct panvk_d3d12_enabled_features){
      .core = {
         .vertexPipelineStoresAndAtomics =
            supported->vertexPipelineStoresAndAtomics,
         .fragmentStoresAndAtomics = supported->fragmentStoresAndAtomics,
         .sampleRateShading = supported->sampleRateShading,
         .shaderStorageImageReadWithoutFormat =
            supported->shaderStorageImageReadWithoutFormat,
         .shaderStorageImageWriteWithoutFormat =
            supported->shaderStorageImageWriteWithoutFormat,
         .shaderClipDistance = supported->shaderClipDistance,
         .shaderCullDistance = supported->shaderCullDistance,
         .dualSrcBlend = supported->dualSrcBlend,
         .fillModeNonSolid = supported->fillModeNonSolid,
         .depthClamp = supported->depthClamp,
         .independentBlend = supported->independentBlend,
         .logicOp = supported->logicOp,
         .wideLines = supported->wideLines,
         .multiDrawIndirect = supported->multiDrawIndirect,
         .drawIndirectFirstInstance = supported->drawIndirectFirstInstance,
         .depthBiasClamp = supported->depthBiasClamp,
         .shaderInt64 = supported->shaderInt64,
         .shaderInt16 = supported->shaderInt16,
         .occlusionQueryPrecise = supported->occlusionQueryPrecise,
         .pipelineStatisticsQuery = supported->pipelineStatisticsQuery,
         .geometryShader = supported->geometryShader,
         .shaderTessellationAndGeometryPointSize =
            supported->shaderTessellationAndGeometryPointSize,
         .multiViewport = supported->multiViewport,
         .tessellationShader = supported->tessellationShader,
         .shaderImageGatherExtended = supported->shaderImageGatherExtended,
         .imageCubeArray = supported->imageCubeArray,
         .shaderUniformBufferArrayDynamicIndexing =
            supported->shaderUniformBufferArrayDynamicIndexing,
         .shaderSampledImageArrayDynamicIndexing =
            supported->shaderSampledImageArrayDynamicIndexing,
         .shaderStorageBufferArrayDynamicIndexing =
            supported->shaderStorageBufferArrayDynamicIndexing,
         .shaderStorageImageArrayDynamicIndexing =
            supported->shaderStorageImageArrayDynamicIndexing,
         .shaderStorageImageMultisample =
            supported->shaderStorageImageMultisample,
      },
      .null_descriptor = supported->nullDescriptor,
      .depth_clip_enable = supported->depthClipEnable,
      .rectangular_lines = supported->rectangularLines,
      .bresenham_lines = supported->bresenhamLines,
      .vertex_attribute_instance_rate_divisor =
         supported->vertexAttributeInstanceRateDivisor,
      .vertex_attribute_instance_rate_zero_divisor =
         supported->vertexAttributeInstanceRateZeroDivisor,
      .maintenance8 = supported->maintenance8,
      .shader_float16 = supported->shaderFloat16,
      .shader_int8 = supported->shaderInt8,
      .storage_buffer_16bit_access = supported->storageBuffer16BitAccess,
      .uniform_and_storage_buffer_16bit_access =
         supported->uniformAndStorageBuffer16BitAccess,
      .storage_buffer_8bit_access = supported->storageBuffer8BitAccess,
      .uniform_and_storage_buffer_8bit_access =
         supported->uniformAndStorageBuffer8BitAccess,
      .shader_buffer_int64_atomics = supported->shaderBufferInt64Atomics,
      .shader_shared_int64_atomics = supported->shaderSharedInt64Atomics,
      .shader_image_int64_atomics = supported->shaderImageInt64Atomics,
      .scalar_block_layout = supported->scalarBlockLayout,
      .uniform_buffer_standard_layout = supported->uniformBufferStandardLayout,
      .shader_subgroup_extended_types = supported->shaderSubgroupExtendedTypes,
      .subgroup_size_control = supported->subgroupSizeControl,
      .compute_full_subgroups = supported->computeFullSubgroups,
      .shader_integer_dot_product = supported->shaderIntegerDotProduct,
      .shader_demote_to_helper_invocation =
         supported->shaderDemoteToHelperInvocation,
      .host_query_reset = supported->hostQueryReset,
      .shader_output_viewport_index = supported->shaderOutputViewportIndex,
      .shader_output_layer = supported->shaderOutputLayer,
      .shader_draw_parameters = supported->shaderDrawParameters,
      .runtime_descriptor_array = supported->runtimeDescriptorArray,
      .shader_uniform_texel_buffer_array_dynamic_indexing =
         supported->shaderUniformTexelBufferArrayDynamicIndexing,
      .shader_storage_texel_buffer_array_dynamic_indexing =
         supported->shaderStorageTexelBufferArrayDynamicIndexing,
      .shader_uniform_buffer_array_non_uniform_indexing =
         supported->shaderUniformBufferArrayNonUniformIndexing,
      .shader_sampled_image_array_non_uniform_indexing =
         supported->shaderSampledImageArrayNonUniformIndexing,
      .shader_storage_buffer_array_non_uniform_indexing =
         supported->shaderStorageBufferArrayNonUniformIndexing,
      .shader_storage_image_array_non_uniform_indexing =
         supported->shaderStorageImageArrayNonUniformIndexing,
      .shader_uniform_texel_buffer_array_non_uniform_indexing =
         supported->shaderUniformTexelBufferArrayNonUniformIndexing,
      .shader_storage_texel_buffer_array_non_uniform_indexing =
         supported->shaderStorageTexelBufferArrayNonUniformIndexing,
      .buffer_device_address = supported->bufferDeviceAddress,
      .vulkan_memory_model = supported->vulkanMemoryModel,
      .vulkan_memory_model_device_scope =
         supported->vulkanMemoryModelDeviceScope,
      .descriptor_binding_uniform_buffer_update_after_bind =
         supported->descriptorBindingUniformBufferUpdateAfterBind,
      .descriptor_binding_sampled_image_update_after_bind =
         supported->descriptorBindingSampledImageUpdateAfterBind,
      .descriptor_binding_storage_image_update_after_bind =
         supported->descriptorBindingStorageImageUpdateAfterBind,
      .descriptor_binding_storage_buffer_update_after_bind =
         supported->descriptorBindingStorageBufferUpdateAfterBind,
      .descriptor_binding_uniform_texel_buffer_update_after_bind =
         supported->descriptorBindingUniformTexelBufferUpdateAfterBind,
      .descriptor_binding_storage_texel_buffer_update_after_bind =
         supported->descriptorBindingStorageTexelBufferUpdateAfterBind,
      .descriptor_binding_partially_bound =
         supported->descriptorBindingPartiallyBound,
      .descriptor_binding_variable_descriptor_count =
         supported->descriptorBindingVariableDescriptorCount,
      .mutable_descriptor_type = supported->mutableDescriptorType,
      .multi_draw_indirect = supported->multiDrawIndirect,
      .draw_indirect_first_instance = supported->drawIndirectFirstInstance,
      .draw_indirect_count = supported->drawIndirectCount,
      .conditional_rendering = supported->conditionalRendering,
      .extended_dynamic_state2_patch_control_points =
         supported->extendedDynamicState2PatchControlPoints,
      .transform_feedback = supported->transformFeedback,
      .geometry_streams = supported->geometryStreams,
      .multiview = supported->multiview,
      .dynamic_rendering = supported->dynamicRendering,
      .maintenance5 = supported->maintenance5,
      .extended_dynamic_state = supported->extendedDynamicState,
      .extended_dynamic_state2 = supported->extendedDynamicState2,
      .compute_derivative_group_linear =
         supported->computeDerivativeGroupLinear,
      .compute_derivative_group_quads = supported->computeDerivativeGroupQuads,
      .shader_quad_control = supported->shaderQuadControl,
      .shader_maximal_reconvergence = supported->shaderMaximalReconvergence,
      .maintenance9 = supported->maintenance9,
      .long_vector = supported->longVector,
      .fragment_shader_barycentric = supported->fragmentShaderBarycentric,
      .acceleration_structure = supported->accelerationStructure,
      .ray_query = supported->rayQuery,
      .descriptor_binding_acceleration_structure_update_after_bind =
         supported->descriptorBindingAccelerationStructureUpdateAfterBind,
      .ray_tracing_pipeline = supported->rayTracingPipeline,
      .ray_tracing_pipeline_trace_rays_indirect2 =
         supported->rayTracingPipelineTraceRaysIndirect2,
      .ray_traversal_primitive_culling =
         supported->rayTraversalPrimitiveCulling,
      .mesh_shader = supported->meshShader,
      .task_shader = supported->taskShader,
      .mesh_shader_queries = supported->meshShaderQueries,
      .multiview_mesh_shader = supported->multiviewMeshShader,
   };
   return VK_SUCCESS;
}

/* 建内部逻辑设备时可能启用的设备扩展个数：robustness2、其余二十五个带特性结构
 * 的扩展（光线追踪的九个里，VK_KHR_acceleration_structure、VK_KHR_ray_query、
 * VK_KHR_ray_tracing_pipeline、VK_KHR_ray_tracing_maintenance1、
 * VK_EXT_pipeline_library_group_handles 与层级 1.2 的
 * VK_EXT_ray_tracing_invocation_reorder、VK_EXT_opacity_micromap 带特性结构；
 * VK_EXT_mesh_shader 带特性结构）与没有特性结构的三个
 * （VK_KHR_deferred_host_operations、VK_KHR_pipeline_library 与视口层一项）。
 * 扩展名单按它分配，下面每启用一项填一格；增删扩展时改这一个数。 */
#define PANVK_D3D12_INTERNAL_DEVICE_EXTENSION_COUNT 29

/* 空槽绑定用的缓冲的字节数。Vulkan 的 vkCmdBindTransformFeedbackBuffersEXT 要求
 * 每个句柄有效，D3D12 里没有绑定的流输出槽在 PanVK 一侧按偏移 0、大小 0 绑：大小
 * 0 表示这一路不捕获，缓冲本身只要够一次偏移 0 的绑定即可，16 字节（一个 vec4）
 * 足够。 */
#define PANVK_D3D12_XFB_NULL_BUFFER_SIZE 16u

/* 每个内部逻辑设备一块空槽缓冲。句柄记在一张按设备指针查找的表里：逻辑设备是
 * PanVK 的结构，本模块不能往里加字段。表项在建设备时插入、拆设备时摘掉，变换
 * 反馈的绑定入口按设备取句柄。表用一把静态锁串行：运行时可能从多个线程建拆
 * 设备，绑定入口也会从录制命令列表的线程读它；建拆不频繁，各设备之间串行没有
 * 代价。 */
struct panvk_d3d12_xfb_null_buffer {
   struct panvk_device *device;
   VkBuffer buffer;
   VkDeviceMemory memory;
   struct panvk_d3d12_xfb_null_buffer *next;
};

static simple_mtx_t panvk_d3d12_xfb_null_buffer_lock = SIMPLE_MTX_INITIALIZER;
static struct panvk_d3d12_xfb_null_buffer *panvk_d3d12_xfb_null_buffers;

/* 建空槽缓冲并登记。只在内部逻辑设备启用了 transformFeedback 时调用：用途位
 * 里的变换反馈那一位要求该特性已启用。建缓冲、分配内存与绑定三步都走设备分发表，
 * 失败时写一行原因、收回已建的部分并返回那一步的 VkResult。 */
static VkResult
panvk_d3d12_xfb_null_buffer_create(struct panvk_device *device)
{
   const VkBufferCreateInfo buffer_info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = PANVK_D3D12_XFB_NULL_BUFFER_SIZE,
      .usage = VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   const VkDevice handle = panvk_device_to_handle(device);
   struct panvk_d3d12_xfb_null_buffer *entry;
   VkMemoryRequirements reqs;
   VkBuffer buffer = VK_NULL_HANDLE;
   VkDeviceMemory memory = VK_NULL_HANDLE;
   VkResult result;

   result = device->vk.dispatch_table.CreateBuffer(handle, &buffer_info, NULL,
                                                   &buffer);
   if (result != VK_SUCCESS) {
      mesa_loge("panvk_d3d12: internal logical device %p: creating the %u-byte "
                "transform feedback null buffer failed (VkResult %d); the "
                "device is not built",
                (void *)device, (unsigned)PANVK_D3D12_XFB_NULL_BUFFER_SIZE,
                (int)result);
      return result;
   }

   device->vk.dispatch_table.GetBufferMemoryRequirements(handle, buffer, &reqs);

   /* PanVK 报告的缓冲内存属性位是全部内存类型（panvk_buffer.c 的
    * panvk_GetDeviceBufferMemoryRequirements），第 0 号是 DEVICE_LOCAL、不可由
    * 主机映射的那一类。这块缓冲只用来占住一个有效的句柄，内容不读不写。 */
   if ((reqs.memoryTypeBits & 1u) == 0) {
      mesa_loge("panvk_d3d12: internal logical device %p: the transform feedback "
                "null buffer takes no memory type 0 (memory type bits 0x%x); the "
                "device is not built",
                (void *)device, reqs.memoryTypeBits);
      result = VK_ERROR_INITIALIZATION_FAILED;
      goto err_destroy_buffer;
   }

   const VkMemoryAllocateInfo alloc_info = {
      .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
      .allocationSize = reqs.size,
      .memoryTypeIndex = 0,
   };

   result = device->vk.dispatch_table.AllocateMemory(handle, &alloc_info, NULL,
                                                     &memory);
   if (result != VK_SUCCESS) {
      mesa_loge("panvk_d3d12: internal logical device %p: allocating %" PRIu64
                " bytes of memory type 0 for the transform feedback null buffer "
                "failed (VkResult %d); the device is not built",
                (void *)device, reqs.size, (int)result);
      goto err_destroy_buffer;
   }

   result = device->vk.dispatch_table.BindBufferMemory(handle, buffer, memory,
                                                     0);
   if (result != VK_SUCCESS) {
      mesa_loge("panvk_d3d12: internal logical device %p: binding the transform "
                "feedback null buffer (buffer %p, memory %p) failed (VkResult "
                "%d); the device is not built",
                (void *)device, (void *)buffer, (void *)memory, (int)result);
      goto err_free_memory;
   }

   entry = vk_zalloc(&device->vk.alloc, sizeof(*entry), 8,
                     VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (entry == NULL) {
      mesa_loge("panvk_d3d12: internal logical device %p: no host memory for the "
                "transform feedback null buffer table entry; the device is not "
                "built",
                (void *)device);
      result = panvk_error(device, VK_ERROR_OUT_OF_HOST_MEMORY);
      goto err_free_memory;
   }

   entry->device = device;
   entry->buffer = buffer;
   entry->memory = memory;

   simple_mtx_lock(&panvk_d3d12_xfb_null_buffer_lock);
   entry->next = panvk_d3d12_xfb_null_buffers;
   panvk_d3d12_xfb_null_buffers = entry;
   simple_mtx_unlock(&panvk_d3d12_xfb_null_buffer_lock);
   return VK_SUCCESS;

err_free_memory:
   device->vk.dispatch_table.FreeMemory(handle, memory, NULL);
err_destroy_buffer:
   device->vk.dispatch_table.DestroyBuffer(handle, buffer, NULL);
   return result;
}

/* 摘下并拆掉设备的空槽缓冲。设备没有登记（建设备时没有建它，或已经拆过）时
 * 什么也不做。 */
static void
panvk_d3d12_xfb_null_buffer_destroy(struct panvk_device *device)
{
   const VkDevice handle = panvk_device_to_handle(device);
   struct panvk_d3d12_xfb_null_buffer *entry = NULL;
   struct panvk_d3d12_xfb_null_buffer **link;

   simple_mtx_lock(&panvk_d3d12_xfb_null_buffer_lock);
   for (link = &panvk_d3d12_xfb_null_buffers; *link != NULL;
        link = &(*link)->next) {
      if ((*link)->device == device) {
         entry = *link;
         *link = entry->next;
         break;
      }
   }
   simple_mtx_unlock(&panvk_d3d12_xfb_null_buffer_lock);

   if (entry == NULL)
      return;

   device->vk.dispatch_table.DestroyBuffer(handle, entry->buffer, NULL);
   device->vk.dispatch_table.FreeMemory(handle, entry->memory, NULL);
   vk_free(&device->vk.alloc, entry);
}

/* 按设备取空槽缓冲的句柄：变换反馈的绑定入口把没有绑定的槽换成它。读表加锁，
 * 取到的句柄在设备销毁之前一直有效。 */
VkBuffer
panvk_d3d12_internal_xfb_null_buffer(struct panvk_device *device)
{
   const struct panvk_d3d12_xfb_null_buffer *entry;
   VkBuffer buffer = VK_NULL_HANDLE;

   if (device == NULL)
      return VK_NULL_HANDLE;

   simple_mtx_lock(&panvk_d3d12_xfb_null_buffer_lock);
   for (entry = panvk_d3d12_xfb_null_buffers; entry != NULL;
        entry = entry->next) {
      if (entry->device == device) {
         buffer = entry->buffer;
         break;
      }
   }
   simple_mtx_unlock(&panvk_d3d12_xfb_null_buffer_lock);
   return buffer;
}

VkResult
panvk_d3d12_internal_logical_device_create(
   struct panvk_physical_device *physical_device,
   struct panvk_device **out_device)
{
   VkDeviceCreateInfo create_info = {
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
   };
   VkDevice handle = VK_NULL_HANDLE;
   const char *extensions[PANVK_D3D12_INTERNAL_DEVICE_EXTENSION_COUNT];
   uint32_t extension_count = 0;
   VkResult result;

   if (physical_device == NULL || out_device == NULL) {
      mesa_loge("panvk_d3d12: internal logical device create: physical device "
                "is %s, out_device is %s",
                physical_device == NULL ? "NULL" : "valid",
                out_device == NULL ? "NULL" : "valid");
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   /* 启用特性：名单一百零六项与物理设备的报告取交集，报告为真才启用。 */
   const struct vk_features *supported = &physical_device->vk.supported_features;
   const struct vk_device_extension_table *supported_ext =
      &physical_device->vk.supported_extensions;
   struct panvk_d3d12_enabled_features enabled;
   result = panvk_d3d12_internal_enabled_features(supported, &enabled);
   if (result != VK_SUCCESS)
      return result;

   /* 扩展特性要连同扩展一起启用：物理设备不报扩展时它的特性不启用，也不挂它的
    * 特性结构（vk_device_init 拒绝没有报告的扩展）。链上的每个特性结构都要求
    * 它的扩展已启用，robustness2 也不例外：VkPhysicalDeviceRobustness2FeaturesKHR
    * 只在 VK_KHR_robustness2 被物理设备报告时挂进链并启用这个扩展。 */
   const bool robustness2_ext = supported_ext->KHR_robustness2;
   const bool depth_clip_ext = supported_ext->EXT_depth_clip_enable;
   const bool line_ext = supported_ext->KHR_line_rasterization;
   const bool divisor_ext = supported_ext->KHR_vertex_attribute_divisor;
   const bool maintenance8_ext = supported_ext->KHR_maintenance8;
   const bool maintenance9_ext = supported_ext->KHR_maintenance9;
   const bool barycentric_ext = supported_ext->KHR_fragment_shader_barycentric;
   const bool mutable_descriptor_ext =
      supported_ext->EXT_mutable_descriptor_type;
   const bool conditional_rendering_ext =
      supported_ext->EXT_conditional_rendering;
   const bool extended_dynamic_state2_ext =
      supported_ext->EXT_extended_dynamic_state2;
   const bool transform_feedback_ext = supported_ext->EXT_transform_feedback;
   const bool maintenance5_ext = supported_ext->KHR_maintenance5;
   const bool extended_dynamic_state_ext =
      supported_ext->EXT_extended_dynamic_state;
   const bool compute_derivatives_ext =
      supported_ext->KHR_compute_shader_derivatives;
   const bool maximal_reconvergence_ext =
      supported_ext->KHR_shader_maximal_reconvergence;
   /* VK_KHR_shader_quad_control 依赖 VK_KHR_shader_maximal_reconvergence
    * （vk.xml）：物理设备不报告后者时前者也不能启用。 */
   const bool quad_control_ext = supported_ext->KHR_shader_quad_control &&
                                 supported_ext->KHR_shader_maximal_reconvergence;
   /* 图像的 64 位原子随 VK_EXT_shader_image_atomic_int64 的特性结构：
    * shaderImageInt64Atomics 只在物理设备报告该扩展时启用。 */
   const bool image_int64_atomics_ext =
      supported_ext->EXT_shader_image_atomic_int64;
   const bool viewport_layer_ext =
      supported_ext->EXT_shader_viewport_index_layer &&
      enabled.shader_output_viewport_index && enabled.shader_output_layer;
   /* 长向量随 VK_EXT_shader_long_vector 的特性结构：longVector 只在物理设备报告
    * 该扩展时启用。 */
   const bool long_vector_ext = supported_ext->EXT_shader_long_vector;
   /* 网格着色随 VK_EXT_mesh_shader 的特性结构：四项只在物理设备报告该扩展时
    * 启用。 */
   const bool mesh_ext = supported_ext->EXT_mesh_shader;
   /* 光线追踪的四个扩展：PanVK 在架构 10 及以上随开关
    * RK_VK_RT 报告（panvk_vX_physical_device.c）。VK_KHR_acceleration_structure
    * 与 VK_KHR_ray_query 各带特性结构；VK_KHR_deferred_host_operations 是前者的
    * 依赖（vk.xml），没有特性；VK_KHR_ray_tracing_maintenance1 的依赖是后者。
    * 两项特性报告为真才启用各自的扩展，两个扩展都启用才启用维护一项。 */
   const bool accel_struct_ext =
      supported_ext->KHR_acceleration_structure &&
      supported->accelerationStructure;
   const bool ray_query_ext = supported_ext->KHR_ray_query &&
                              supported->rayQuery && accel_struct_ext;
   const bool deferred_host_ops_ext =
      supported_ext->KHR_deferred_host_operations && accel_struct_ext;
   const bool rt_maintenance1_ext =
      supported_ext->KHR_ray_tracing_maintenance1 && ray_query_ext;
   /* 光追管线：VK_KHR_ray_tracing_pipeline 依赖 VK_KHR_acceleration_structure 与
    * VK_KHR_ray_query（vk.xml 的依赖另有 VK_KHR_spirv_1_4，本设备按物理设备的
    * API 版本建，VK_VERSION_1_2 即满足），rayTracingPipeline 特性报告为真才启用。
    * VK_KHR_pipeline_library 没有特性结构，只比扩展的报告，另随光追管线一起启用：
    * 管线库只用来建光追管线，光追管线没有启用时它没有用途。 */
   const bool rt_pipeline_ext = supported_ext->KHR_ray_tracing_pipeline &&
                                supported->rayTracingPipeline &&
                                ray_query_ext;
   const bool pipeline_library_ext =
      supported_ext->KHR_pipeline_library && rt_pipeline_ext;
   /* 从库取组句柄：D3D12 前端取着色器标识时，集合（建成管线库）与带追加的光追管线
    * （先建的那条库）都是对库调 vkGetRayTracingShaderGroupHandlesKHR
    * （d3d12_rt_state_object.c 的 handle_source）。规范要求这一调用启用 pipelineLibraryGroupHandles
    * （VUID-vkGetRayTracingShaderGroupHandlesKHR-pipeline-07828），因此随管线库
    * 一起启用 VK_EXT_pipeline_library_group_handles（vk.xml 依赖光追管线与管线库），
    * 物理设备报告扩展且特性为真才启用、才挂它的特性结构。 */
   const bool library_group_handles_ext =
      supported_ext->EXT_pipeline_library_group_handles &&
      supported->pipelineLibraryGroupHandles && pipeline_library_ext;
   /* 层级 1.2 的两项随 PanVK 的光追总开关：物理设备随 RK_VK_RT 与架构号报告对应的
    * 扩展与特性（层级 1.2 的两项都常开），这里照报告启用，开关因此不必在本模块再读
    * 一遍。VK_EXT_ray_tracing_invocation_reorder 依赖光追管线（vk.xml），
    * VK_EXT_opacity_micromap 依赖加速结构；两者的特性都为真才启用扩展。 */
   const bool rt_invocation_reorder_ext =
      supported_ext->EXT_ray_tracing_invocation_reorder &&
      supported->rayTracingInvocationReorder && rt_pipeline_ext;
   const bool opacity_micromap_ext =
      supported_ext->EXT_opacity_micromap && supported->micromap &&
      accel_struct_ext;
   if (!accel_struct_ext) {
      enabled.acceleration_structure = false;
      enabled.descriptor_binding_acceleration_structure_update_after_bind =
         false;
   }
   if (!ray_query_ext)
      enabled.ray_query = false;
   if (!rt_pipeline_ext) {
      enabled.ray_tracing_pipeline = false;
      enabled.ray_traversal_primitive_culling = false;
   }
   /* 间接光追派发一项要 VK_KHR_ray_tracing_maintenance1 报告且已启用：特性随该扩展
    * 的结构交，扩展没有启用时它的分发表成员也是空。 */
   if (!rt_maintenance1_ext) {
      enabled.ray_tracing_pipeline_trace_rays_indirect2 = false;
   }
   /* 图元剔除一项单独写原因：光追管线可用而它没报告时，光追着色器里按图元筛选的
    * 光线标志翻译出的 RayTraversalPrimitiveCullingKHR 能力会被能力核对拒绝。 */
   if (rt_pipeline_ext && !enabled.ray_traversal_primitive_culling)
      mesa_logi("panvk_d3d12: device feature rayTraversalPrimitiveCulling is "
                "%u in the physical device report; the internal logical "
                "device leaves it disabled, and ray tracing shaders that "
                "declare the SPIR-V capability RayTraversalPrimitiveCulling"
                "KHR are rejected by the capability check with a reason",
                (unsigned)supported->rayTraversalPrimitiveCulling);
   if (!supported_ext->KHR_acceleration_structure ||
       !supported_ext->KHR_ray_query ||
       !supported_ext->KHR_deferred_host_operations ||
       !supported_ext->KHR_ray_tracing_maintenance1)
      mesa_logi("panvk_d3d12: the raytracing device extensions are not all "
                "reported by the physical device (VK_KHR_acceleration_"
                "structure %u, VK_KHR_ray_query %u, VK_KHR_deferred_host_"
                "operations %u, VK_KHR_ray_tracing_maintenance1 %u); the "
                "internal logical device is built without the ones it does "
                "not report, and the raytracing entries of the backend table "
                "reject with a reason when called",
                (unsigned)supported_ext->KHR_acceleration_structure,
                (unsigned)supported_ext->KHR_ray_query,
                (unsigned)supported_ext->KHR_deferred_host_operations,
                (unsigned)supported_ext->KHR_ray_tracing_maintenance1);
   if (!rt_pipeline_ext || !pipeline_library_ext)
      mesa_logi("panvk_d3d12: the raytracing pipeline device extensions are not "
                "enabled (VK_KHR_ray_tracing_pipeline %u, rayTracingPipeline "
                "feature %u, VK_KHR_pipeline_library %u, VK_KHR_ray_query %u); "
                "the internal logical device is built without them, and "
                "building a raytracing pipeline state object rejects with a "
                "reason when called",
                (unsigned)supported_ext->KHR_ray_tracing_pipeline,
                (unsigned)supported->rayTracingPipeline,
                (unsigned)supported_ext->KHR_pipeline_library,
                (unsigned)ray_query_ext);
   if (pipeline_library_ext && !library_group_handles_ext)
      mesa_logi("panvk_d3d12: device extension "
                "VK_EXT_pipeline_library_group_handles is not enabled "
                "(physical extension %u, pipelineLibraryGroupHandles feature "
                "%u); reading the shader identifiers of a collection or of an "
                "addable ray tracing pipeline queries group handles on a "
                "pipeline library, which Vulkan only allows with that feature",
                (unsigned)supported_ext->EXT_pipeline_library_group_handles,
                (unsigned)supported->pipelineLibraryGroupHandles);
   if (!robustness2_ext)
      enabled.null_descriptor = false;
   if (!depth_clip_ext)
      enabled.depth_clip_enable = false;
   if (!line_ext) {
      enabled.rectangular_lines = false;
      enabled.bresenham_lines = false;
   }
   if (!divisor_ext) {
      enabled.vertex_attribute_instance_rate_divisor = false;
      enabled.vertex_attribute_instance_rate_zero_divisor = false;
   }
   if (!maintenance8_ext)
      enabled.maintenance8 = false;
   if (!maintenance9_ext)
      enabled.maintenance9 = false;
   if (!barycentric_ext) {
      enabled.fragment_shader_barycentric = false;
      mesa_logi("panvk_d3d12: device extension "
                "VK_KHR_fragment_shader_barycentric is not enabled: the physical "
                "device does not report it (physical extension %u, physical "
                "feature %u); the internal logical device is built without "
                "fragment shader barycentrics and the D3D12 front end rejects "
                "SV_Barycentrics",
                (unsigned)barycentric_ext,
                (unsigned)supported->fragmentShaderBarycentric);
   }
   if (!mutable_descriptor_ext)
      enabled.mutable_descriptor_type = false;
   if (!conditional_rendering_ext)
      enabled.conditional_rendering = false;
   if (!extended_dynamic_state2_ext) {
      enabled.extended_dynamic_state2 = false;
      enabled.extended_dynamic_state2_patch_control_points = false;
   }
   if (!transform_feedback_ext) {
      enabled.transform_feedback = false;
      enabled.geometry_streams = false;
   }
   if (!maintenance5_ext)
      enabled.maintenance5 = false;
   if (!extended_dynamic_state_ext)
      enabled.extended_dynamic_state = false;
   if (!compute_derivatives_ext) {
      enabled.compute_derivative_group_linear = false;
      enabled.compute_derivative_group_quads = false;
   }
   if (!maximal_reconvergence_ext)
      enabled.shader_maximal_reconvergence = false;
   if (!quad_control_ext)
      enabled.shader_quad_control = false;
   if (!image_int64_atomics_ext)
      enabled.shader_image_int64_atomics = false;
   if (!long_vector_ext)
      enabled.long_vector = false;
   if (!mesh_ext) {
      enabled.mesh_shader = false;
      enabled.task_shader = false;
      enabled.mesh_shader_queries = false;
      enabled.multiview_mesh_shader = false;
   }
   /* 带视图掩码的网格绘制只给视图实例化用：视图实例化要 multiview、
    * shaderOutputViewportIndex 与 multiViewport 三项（D3D12 前端核对
    * ViewInstancingTier 的同三项），Vulkan 另要求 multiviewMeshShader 与
    * multiview 一起启用（VkPhysicalDeviceMeshShaderFeaturesEXT 的有效用法规则），
    * 且它只对网格段有意义。任一项未启用时收成假并写一行原因。 */
   if (enabled.multiview_mesh_shader &&
       !(enabled.mesh_shader && enabled.multiview &&
         enabled.shader_output_viewport_index && enabled.core.multiViewport)) {
      mesa_logi("panvk_d3d12: feature multiviewMeshShader is not enabled: it is "
                "only used for view instancing of mesh draws, which needs "
                "meshShader %u, multiview %u, shaderOutputViewportIndex %u and "
                "multiViewport %u all enabled; the internal logical device is "
                "built without multiview mesh draws",
                (unsigned)enabled.mesh_shader, (unsigned)enabled.multiview,
                (unsigned)enabled.shader_output_viewport_index,
                (unsigned)enabled.core.multiViewport);
      enabled.multiview_mesh_shader = false;
   }
   /* 四元组控制的扩展报告了、最大重汇合的扩展没有报告时，前者的扩展不能启用
    * （依赖不满足），写一行原因。 */
   if (supported_ext->KHR_shader_quad_control &&
       !maximal_reconvergence_ext)
      mesa_logi("panvk_d3d12: device extension VK_KHR_shader_quad_control is not "
                "enabled: it depends on VK_KHR_shader_maximal_reconvergence, "
                "which the physical device does not report");
   /* 四元组控制依赖最大重汇合：VK_KHR_shader_quad_control 的依赖里写着
    * VK_KHR_shader_maximal_reconvergence（vk.xml）。扩展都报告而最大重汇合没有
    * 启用（它的特性报告为假）时，四元组控制也收成假并写一行原因。 */
   if (enabled.shader_quad_control && !enabled.shader_maximal_reconvergence) {
      mesa_logi("panvk_d3d12: feature shaderQuadControl is not enabled: "
                "VK_KHR_shader_quad_control depends on "
                "VK_KHR_shader_maximal_reconvergence, and "
                "shaderMaximalReconvergence is not enabled (physical feature "
                "%u); the internal logical device is built without quad "
                "control",
                (unsigned)supported->shaderMaximalReconvergence);
      enabled.shader_quad_control = false;
   }

   /* 报告里没有的一项写一行（特性名与报告值）、不启用，设备照建：启用了
    * 没有报告的特性会被 vk_physical_device_check_device_features 以
    * VK_ERROR_FEATURE_NOT_PRESENT 拒绝，建设备因此失败。 */
   {
      bool values[PANVK_D3D12_ENABLED_FEATURE_COUNT];

      panvk_d3d12_enabled_feature_values(&enabled, values);
      for (uint32_t i = 0; i < PANVK_D3D12_ENABLED_FEATURE_COUNT; i++) {
         if (!values[i])
            mesa_logi("panvk_d3d12: feature %s is not reported by the "
                      "physical device (false, or its extension is not "
                      "reported), not enabled; the internal logical device is "
                      "built without it",
                      panvk_d3d12_feature_names[i]);
      }
   }
   if (!viewport_layer_ext)
      mesa_logi("panvk_d3d12: device extension "
                "VK_EXT_shader_viewport_index_layer is not enabled: physical "
                "extension %u, shaderOutputViewportIndex %u, shaderOutputLayer "
                "%u; all three are required",
                (unsigned)supported_ext->EXT_shader_viewport_index_layer,
                (unsigned)enabled.shader_output_viewport_index,
                (unsigned)enabled.shader_output_layer);

   /* 特性链：基本特性随 VkPhysicalDeviceFeatures2 交，nullDescriptor 随
    * VK_KHR_robustness2 的结构交，另外二十个带特性结构的扩展（含
    * mutableDescriptorType、conditionalRendering、extendedDynamicState2 的两项、
    * transformFeedback 的两项、maintenance5、extendedDynamicState、计算导数的两项、
    * shaderMaximalReconvergence、shaderQuadControl、shaderImageInt64Atomics、
    * maintenance9、longVector、fragmentShaderBarycentric、accelerationStructure、
    * rayQuery 与网格着色的四项）的特性随各自的
    * 结构交：物理设备报告某个扩展时才挂它的结构、才启用它。maintenance5 已并入
    * Vulkan 1.4，本链不挂 VkPhysicalDeviceVulkan14Features，因此仍随
    * VK_KHR_maintenance5 的结构交（两者同挂违反 VUID-VkDeviceCreateInfo-pNext-10360
    * 一类规则）；maintenance9 与 longVector 没有并入任何核心版本，只随
    * VK_KHR_maintenance9 与 VK_EXT_shader_long_vector 各自的结构交，链上每种结构
    * 只挂一次。extendedDynamicState 与
    * extendedDynamicState2 不在任何核心版本
    * 结构里，只能随扩展结构交。
    * Vulkan 1.1、1.2、1.3 的核心版本特性随各自的核心版本结构交（这三个结构总是挂：
    * 交集不请求没有报告的特性，挂上不会因此拒绝建设备）。
    * pEnabledFeatures 保持空：链里已有 VkPhysicalDeviceFeatures2 时两者只能给一个。
    * 链上由扩展定义的结构要求它的那个扩展在设备的启用名单里：VkDeviceCreateInfo
    * 是设备一级的调用，规范只认核心版本已支持或扩展已启用的结构。robustness2 没有
    * 并入任何核心版本，所以只在物理设备报告 VK_KHR_robustness2 时挂它的结构并启用
    * 这个扩展；不报告时 nullDescriptor 已在上面收成假，链里没有这一项。
    * VK_EXT_robustness2 已提升为 VK_KHR_robustness2，两者的特性名单相同，本设备不经
    * 加载器与层，取提升后的那个名字。结构不做 const：Vulkan 的 pNext 链按非 const
    * 指针传递。
    *
    * 并入核心版本结构的项不能再挂它原有的扩展结构：链里同时出现
    * VkPhysicalDeviceVulkan12Features 与 8 位存储、64 位原子、标量布局、主机复位查询
    * 池等各自的扩展结构违反 VUID-VkDeviceCreateInfo-pNext-02830（1.1 与 1.3 的对应
    * 规则是 -02829、-06532）。本链没有这些单独的结构；hostQueryReset 已经并入
    * Vulkan 1.2，因此只在 vulkan12 里置位。图像的 64 位原子不在 Vulkan 1.2 的核心
    * 结构里（那里只有缓冲与共享的 64 位原子），shaderImageInt64Atomics 随
    * VK_EXT_shader_image_atomic_int64 的结构交不违反这两条规则。 */
   VkPhysicalDeviceVertexAttributeDivisorFeatures divisor = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES,
      .vertexAttributeInstanceRateDivisor =
         enabled.vertex_attribute_instance_rate_divisor ? VK_TRUE : VK_FALSE,
      .vertexAttributeInstanceRateZeroDivisor =
         enabled.vertex_attribute_instance_rate_zero_divisor ? VK_TRUE : VK_FALSE,
   };
   VkPhysicalDeviceLineRasterizationFeatures lines = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_LINE_RASTERIZATION_FEATURES,
      .rectangularLines = enabled.rectangular_lines ? VK_TRUE : VK_FALSE,
      .bresenhamLines = enabled.bresenham_lines ? VK_TRUE : VK_FALSE,
   };
   VkPhysicalDeviceDepthClipEnableFeaturesEXT depth_clip = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT,
      .depthClipEnable = enabled.depth_clip_enable ? VK_TRUE : VK_FALSE,
   };
   VkPhysicalDeviceMaintenance8FeaturesKHR maintenance8 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_8_FEATURES_KHR,
      .maintenance8 = enabled.maintenance8 ? VK_TRUE : VK_FALSE,
   };
   VkPhysicalDeviceMaintenance9FeaturesKHR maintenance9 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_9_FEATURES_KHR,
      .maintenance9 = enabled.maintenance9 ? VK_TRUE : VK_FALSE,
   };
   VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT mutable_descriptor = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT,
      .mutableDescriptorType = enabled.mutable_descriptor_type,
   };
   VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional_rendering = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT,
      .conditionalRendering = enabled.conditional_rendering ? VK_TRUE : VK_FALSE,
      /* 继承的条件渲染只给 Vulkan 的次级命令缓冲用（在通道里开始的区间）。D3D12
       * 的谓词只设在主命令缓冲上，Bundle 里的命令随调用方列表的谓词（前端实现），
       * 因此不启用这一项。 */
      .inheritedConditionalRendering = VK_FALSE,
   };
   VkPhysicalDeviceExtendedDynamicState2FeaturesEXT extended_dynamic_state2 = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT,
      .extendedDynamicState2 =
         enabled.extended_dynamic_state2 ? VK_TRUE : VK_FALSE,
      /* 逻辑运算由管线状态的混合描述静态给出，不设成动态状态，不启用。 */
      .extendedDynamicState2LogicOp = VK_FALSE,
      .extendedDynamicState2PatchControlPoints =
         enabled.extended_dynamic_state2_patch_control_points,
   };
   VkPhysicalDeviceExtendedDynamicStateFeaturesEXT extended_dynamic_state = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT,
      .extendedDynamicState =
         enabled.extended_dynamic_state ? VK_TRUE : VK_FALSE,
   };
   VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR,
      .maintenance5 = enabled.maintenance5 ? VK_TRUE : VK_FALSE,
   };
   /* 计算导数、最大重汇合与四元组控制：三个扩展各自的特性结构，只在物理设备报告
    * 该扩展时挂进链。四元组控制的两项都是 VkBool32，按启用表写。 */
   VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR compute_derivatives = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR,
      .computeDerivativeGroupQuads =
         enabled.compute_derivative_group_quads ? VK_TRUE : VK_FALSE,
      .computeDerivativeGroupLinear =
         enabled.compute_derivative_group_linear ? VK_TRUE : VK_FALSE,
   };
   VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR
      maximal_reconvergence = {
         .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR,
         .shaderMaximalReconvergence =
            enabled.shader_maximal_reconvergence ? VK_TRUE : VK_FALSE,
      };
   VkPhysicalDeviceShaderQuadControlFeaturesKHR quad_control = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_QUAD_CONTROL_FEATURES_KHR,
      .shaderQuadControl =
         enabled.shader_quad_control ? VK_TRUE : VK_FALSE,
   };
   /* 图像的 64 位原子：只启用 shaderImageInt64Atomics，稀疏图像的 64 位原子
    * PanVK 不报，恒为假。 */
   VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT image_int64_atomics = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT,
      .shaderImageInt64Atomics =
         enabled.shader_image_int64_atomics ? VK_TRUE : VK_FALSE,
      .sparseImageInt64Atomics = VK_FALSE,
   };
   /* 长向量：只有 longVector 一项。分量数的上限 maxVectorComponents 是属性，不在
    * 特性结构里，着色器能力的查询从物理设备的属性表读。 */
   VkPhysicalDeviceShaderLongVectorFeaturesEXT long_vector = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_LONG_VECTOR_FEATURES_EXT,
      .longVector = enabled.long_vector ? VK_TRUE : VK_FALSE,
   };
   /* 重心坐标：随 VK_KHR_fragment_shader_barycentric 的特性结构交，只在物理设备
    * 报告该扩展时挂进链。 */
   VkPhysicalDeviceFragmentShaderBarycentricFeaturesKHR barycentric = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADER_BARYCENTRIC_FEATURES_KHR,
      .fragmentShaderBarycentric =
         enabled.fragment_shader_barycentric ? VK_TRUE : VK_FALSE,
   };
   /* 光线追踪：加速结构一项随
    * VK_KHR_acceleration_structure 的特性结构（三项：accelerationStructure、
    * descriptorBindingAccelerationStructureUpdateAfterBind，以及本驱动不用的
    * CaptureReplay、IndirectBuild 与 HostCommands 三项恒假），光线查询一项随
    * VK_KHR_ray_query 的特性结构；两个结构只在各自的扩展启用时挂进链。 */
   /* 网格着色：随 VK_EXT_mesh_shader 的特性结构交，只在物理设备报告该扩展时挂进
    * 链。每图元着色速率一项本驱动不用（D3D12 一侧不报可变速率着色），恒为假。 */
   VkPhysicalDeviceMeshShaderFeaturesEXT mesh_shader = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,
      .taskShader = enabled.task_shader ? VK_TRUE : VK_FALSE,
      .meshShader = enabled.mesh_shader ? VK_TRUE : VK_FALSE,
      .multiviewMeshShader = enabled.multiview_mesh_shader ? VK_TRUE : VK_FALSE,
      .primitiveFragmentShadingRateMeshShader = VK_FALSE,
      .meshShaderQueries = enabled.mesh_shader_queries ? VK_TRUE : VK_FALSE,
   };
   VkPhysicalDeviceAccelerationStructureFeaturesKHR accel_struct = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
      .accelerationStructure = enabled.acceleration_structure,
      .accelerationStructureCaptureReplay = VK_FALSE,
      .accelerationStructureIndirectBuild = VK_FALSE,
      .accelerationStructureHostCommands = VK_FALSE,
      .descriptorBindingAccelerationStructureUpdateAfterBind =
         enabled.descriptor_binding_acceleration_structure_update_after_bind,
   };
   VkPhysicalDeviceRayQueryFeaturesKHR ray_query = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
      .rayQuery = enabled.ray_query,
   };
   /* 光追管线：随 VK_KHR_ray_tracing_pipeline 的特性结构交，只在物理设备报告该
    * 扩展时挂进链。启用 rayTracingPipeline 与 rayTraversalPrimitiveCulling 两项：
    * 后者是 D3D12 光线标志里按图元筛选的两项要的能力，前端恒要求翻译库发出它。
    * 四组句柄的捕获重放两项本驱动不做，间接派发一项不启用（DispatchRays 的四个
    * 区由前端解析后按主机侧的值录 vkCmdTraceRaysKHR，不用
    * vkCmdTraceRaysIndirectKHR）。 */
   VkPhysicalDeviceRayTracingPipelineFeaturesKHR rt_pipeline = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR,
      .rayTracingPipeline =
         enabled.ray_tracing_pipeline ? VK_TRUE : VK_FALSE,
      .rayTracingPipelineShaderGroupHandleCaptureReplay = VK_FALSE,
      .rayTracingPipelineShaderGroupHandleCaptureReplayMixed = VK_FALSE,
      .rayTracingPipelineTraceRaysIndirect = VK_FALSE,
      .rayTraversalPrimitiveCulling =
         enabled.ray_traversal_primitive_culling ? VK_TRUE : VK_FALSE,
   };
   /* 变换反馈：两项与 PanVK 的几何着色器开关同一个来源。绑定流输出缓冲要求前
    * 一项启用，第 1～3 条流的声明要求后一项启用；两项不启用时流输出一律不可用
    * （绑定与建管线状态两侧都按它们拒绝）。 */
   VkPhysicalDeviceTransformFeedbackFeaturesEXT transform_feedback = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT,
      .transformFeedback =
         enabled.transform_feedback ? VK_TRUE : VK_FALSE,
      .geometryStreams = enabled.geometry_streams ? VK_TRUE : VK_FALSE,
   };
   /* 间接光追派发：随 VkPhysicalDeviceRayTracingMaintenance1FeaturesKHR（扩展
    * VK_KHR_ray_tracing_maintenance1）交，只在物理设备报告该扩展时挂进链。启用
    * rayTracingPipelineTraceRaysIndirect2：pfnExecuteIndirect 的光线追踪派发一支经
    * vkCmdTraceRaysIndirect2KHR 派发。
    *
    * 同一个结构里的 rayTracingMaintenance1 是另一项独立的特性（本章 features 一节
    * 各自单列），第二项在交集名单里、第一项不在，因此它一律照物理设备的报告取值：
    * 报告为假时置 VK_FALSE，否则启用一项没报告的特性会被
    * vk_physical_device_check_device_features 以 VK_ERROR_FEATURE_NOT_PRESENT 拒绝、
    * vkCreateDevice 失败。这个结构只有这两项特性（features 一节的 4466、4476
    * 两行），链上因此都写到了；maintenance1 那一项的几样能力（CullMaskKHR 内建、
    * 加速结构的序列化指针与大小两项查询、SHADER_BINDING_TABLE_READ 访问位、
    * 加速结构拷贝阶段位）本驱动不依赖，照报告启用即可。 */
   VkPhysicalDeviceRayTracingMaintenance1FeaturesKHR rt_maintenance1 = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_MAINTENANCE_1_FEATURES_KHR,
      .rayTracingPipelineTraceRaysIndirect2 =
         enabled.ray_tracing_pipeline_trace_rays_indirect2 ? VK_TRUE : VK_FALSE,
      .rayTracingMaintenance1 =
         supported->rayTracingMaintenance1 ? VK_TRUE : VK_FALSE,
   };
   /* 从库取组句柄：随 VkPhysicalDevicePipelineLibraryGroupHandlesFeaturesEXT 交，只在
    * 扩展启用时挂进链（启用条件见上面的 library_group_handles_ext）。结构只有这
    * 一项。 */
   VkPhysicalDevicePipelineLibraryGroupHandlesFeaturesEXT library_group_handles = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_LIBRARY_GROUP_HANDLES_FEATURES_EXT,
      .pipelineLibraryGroupHandles =
         supported->pipelineLibraryGroupHandles ? VK_TRUE : VK_FALSE,
   };
   /* 层级 1.2 的两项：各自的扩展特性结构，只在物理设备报告该扩展时挂进链。命中
    * 对象一侧只要求 rayTracingInvocationReorder（重排提示本驱动丢弃，不要求设备
    * 真能重排）；微贴图一侧只要求 micromap，捕获重放与主机端命令本驱动不做。 */
   VkPhysicalDeviceRayTracingInvocationReorderFeaturesEXT rt_invocation_reorder = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_EXT,
      .rayTracingInvocationReorder =
         supported->rayTracingInvocationReorder ? VK_TRUE : VK_FALSE,
   };
   VkPhysicalDeviceOpacityMicromapFeaturesEXT opacity_micromap = {
      .sType =
         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT,
      .micromap = supported->micromap ? VK_TRUE : VK_FALSE,
      .micromapCaptureReplay = VK_FALSE,
      .micromapHostCommands = VK_FALSE,
   };
   VkPhysicalDeviceVulkan11Features vulkan11 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
      .storageBuffer16BitAccess = enabled.storage_buffer_16bit_access,
      .uniformAndStorageBuffer16BitAccess =
         enabled.uniform_and_storage_buffer_16bit_access,
      .shaderDrawParameters = enabled.shader_draw_parameters,
      .multiview = enabled.multiview,
   };
   VkPhysicalDeviceVulkan12Features vulkan12 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
      .shaderFloat16 = enabled.shader_float16,
      .shaderInt8 = enabled.shader_int8,
      .storageBuffer8BitAccess = enabled.storage_buffer_8bit_access,
      .uniformAndStorageBuffer8BitAccess =
         enabled.uniform_and_storage_buffer_8bit_access,
      .shaderBufferInt64Atomics = enabled.shader_buffer_int64_atomics,
      .shaderSharedInt64Atomics = enabled.shader_shared_int64_atomics,
      .scalarBlockLayout = enabled.scalar_block_layout,
      .uniformBufferStandardLayout = enabled.uniform_buffer_standard_layout,
      .shaderSubgroupExtendedTypes = enabled.shader_subgroup_extended_types,
      .hostQueryReset = enabled.host_query_reset,
      .drawIndirectCount = enabled.draw_indirect_count,
      .shaderOutputViewportIndex = enabled.shader_output_viewport_index,
      .shaderOutputLayer = enabled.shader_output_layer,
      .runtimeDescriptorArray = enabled.runtime_descriptor_array,
      .shaderUniformTexelBufferArrayDynamicIndexing =
         enabled.shader_uniform_texel_buffer_array_dynamic_indexing,
      .shaderStorageTexelBufferArrayDynamicIndexing =
         enabled.shader_storage_texel_buffer_array_dynamic_indexing,
      .shaderUniformBufferArrayNonUniformIndexing =
         enabled.shader_uniform_buffer_array_non_uniform_indexing,
      .shaderSampledImageArrayNonUniformIndexing =
         enabled.shader_sampled_image_array_non_uniform_indexing,
      .shaderStorageBufferArrayNonUniformIndexing =
         enabled.shader_storage_buffer_array_non_uniform_indexing,
      .shaderStorageImageArrayNonUniformIndexing =
         enabled.shader_storage_image_array_non_uniform_indexing,
      .shaderUniformTexelBufferArrayNonUniformIndexing =
         enabled.shader_uniform_texel_buffer_array_non_uniform_indexing,
      .shaderStorageTexelBufferArrayNonUniformIndexing =
         enabled.shader_storage_texel_buffer_array_non_uniform_indexing,
      .bufferDeviceAddress = enabled.buffer_device_address,
      .vulkanMemoryModel = enabled.vulkan_memory_model,
      .vulkanMemoryModelDeviceScope =
         enabled.vulkan_memory_model_device_scope,
      .descriptorBindingUniformBufferUpdateAfterBind =
         enabled.descriptor_binding_uniform_buffer_update_after_bind,
      .descriptorBindingSampledImageUpdateAfterBind =
         enabled.descriptor_binding_sampled_image_update_after_bind,
      .descriptorBindingStorageImageUpdateAfterBind =
         enabled.descriptor_binding_storage_image_update_after_bind,
      .descriptorBindingStorageBufferUpdateAfterBind =
         enabled.descriptor_binding_storage_buffer_update_after_bind,
      .descriptorBindingUniformTexelBufferUpdateAfterBind =
         enabled.descriptor_binding_uniform_texel_buffer_update_after_bind,
      .descriptorBindingStorageTexelBufferUpdateAfterBind =
         enabled.descriptor_binding_storage_texel_buffer_update_after_bind,
      .descriptorBindingPartiallyBound =
         enabled.descriptor_binding_partially_bound,
      .descriptorBindingVariableDescriptorCount =
         enabled.descriptor_binding_variable_descriptor_count,
   };
   VkPhysicalDeviceVulkan13Features vulkan13 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .shaderDemoteToHelperInvocation =
         enabled.shader_demote_to_helper_invocation,
      .subgroupSizeControl = enabled.subgroup_size_control,
      .computeFullSubgroups = enabled.compute_full_subgroups,
      .shaderIntegerDotProduct = enabled.shader_integer_dot_product,
      .dynamicRendering = enabled.dynamic_rendering,
   };
   VkPhysicalDeviceRobustness2FeaturesKHR robustness2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_KHR,
      .nullDescriptor = enabled.null_descriptor ? VK_TRUE : VK_FALSE,
   };
   VkPhysicalDeviceFeatures2 features2 = {
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
      .features = enabled.core,
   };
   /* 扩展名单与特性链都以 robustness2 开头：nullDescriptor 是启用名单的第 1 项。 */
   void **tail = &features2.pNext;
   if (robustness2_ext) {
      extensions[extension_count++] = VK_KHR_ROBUSTNESS_2_EXTENSION_NAME;
      *tail = &robustness2;
      tail = &robustness2.pNext;
   }
   if (depth_clip_ext) {
      extensions[extension_count++] = VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME;
      *tail = &depth_clip;
      tail = &depth_clip.pNext;
   }
   if (line_ext) {
      extensions[extension_count++] = VK_KHR_LINE_RASTERIZATION_EXTENSION_NAME;
      *tail = &lines;
      tail = &lines.pNext;
   }
   if (divisor_ext) {
      extensions[extension_count++] =
         VK_KHR_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME;
      *tail = &divisor;
      tail = &divisor.pNext;
   }
   if (maintenance8_ext) {
      extensions[extension_count++] = VK_KHR_MAINTENANCE_8_EXTENSION_NAME;
      *tail = &maintenance8;
      tail = &maintenance8.pNext;
   }
   if (maintenance9_ext) {
      extensions[extension_count++] = VK_KHR_MAINTENANCE_9_EXTENSION_NAME;
      *tail = &maintenance9;
      tail = &maintenance9.pNext;
   }
   if (mutable_descriptor_ext) {
      extensions[extension_count++] =
         VK_EXT_MUTABLE_DESCRIPTOR_TYPE_EXTENSION_NAME;
      *tail = &mutable_descriptor;
      tail = &mutable_descriptor.pNext;
   }
   if (conditional_rendering_ext) {
      extensions[extension_count++] =
         VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME;
      *tail = &conditional_rendering;
      tail = &conditional_rendering.pNext;
   }
   if (extended_dynamic_state2_ext) {
      extensions[extension_count++] =
         VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME;
      *tail = &extended_dynamic_state2;
      tail = &extended_dynamic_state2.pNext;
   }
   if (transform_feedback_ext) {
      extensions[extension_count++] = VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME;
      *tail = &transform_feedback;
      tail = &transform_feedback.pNext;
   }
   if (maintenance5_ext) {
      extensions[extension_count++] = VK_KHR_MAINTENANCE_5_EXTENSION_NAME;
      *tail = &maintenance5;
      tail = &maintenance5.pNext;
   }
   if (extended_dynamic_state_ext) {
      extensions[extension_count++] =
         VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME;
      *tail = &extended_dynamic_state;
      tail = &extended_dynamic_state.pNext;
   }
   /* 三项按依赖次序：最大重汇合在四元组控制之前（后者依赖前者）。 */
   if (compute_derivatives_ext) {
      extensions[extension_count++] =
         VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME;
      *tail = &compute_derivatives;
      tail = &compute_derivatives.pNext;
   }
   if (maximal_reconvergence_ext) {
      extensions[extension_count++] =
         VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME;
      *tail = &maximal_reconvergence;
      tail = &maximal_reconvergence.pNext;
   }
   if (quad_control_ext) {
      extensions[extension_count++] =
         VK_KHR_SHADER_QUAD_CONTROL_EXTENSION_NAME;
      *tail = &quad_control;
      tail = &quad_control.pNext;
   }
   if (image_int64_atomics_ext) {
      extensions[extension_count++] =
         VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME;
      *tail = &image_int64_atomics;
      tail = &image_int64_atomics.pNext;
   }
   if (long_vector_ext) {
      extensions[extension_count++] = VK_EXT_SHADER_LONG_VECTOR_EXTENSION_NAME;
      *tail = &long_vector;
      tail = &long_vector.pNext;
   }
   if (barycentric_ext) {
      extensions[extension_count++] =
         VK_KHR_FRAGMENT_SHADER_BARYCENTRIC_EXTENSION_NAME;
      *tail = &barycentric;
      tail = &barycentric.pNext;
   }
   if (mesh_ext) {
      extensions[extension_count++] = VK_EXT_MESH_SHADER_EXTENSION_NAME;
      *tail = &mesh_shader;
      tail = &mesh_shader.pNext;
   }
   /* 光线追踪的四个扩展按依赖次序：加速结构、随属的主机操作扩展、光线查询、
    * 维护一项。 */
   if (accel_struct_ext) {
      extensions[extension_count++] =
         VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME;
      *tail = &accel_struct;
      tail = &accel_struct.pNext;
   }
   if (deferred_host_ops_ext) {
      extensions[extension_count++] =
         VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME;
   }
   if (ray_query_ext) {
      extensions[extension_count++] = VK_KHR_RAY_QUERY_EXTENSION_NAME;
      *tail = &ray_query;
      tail = &ray_query.pNext;
   }
   if (rt_pipeline_ext) {
      extensions[extension_count++] =
         VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME;
      *tail = &rt_pipeline;
      tail = &rt_pipeline.pNext;
   }
   if (pipeline_library_ext)
      extensions[extension_count++] = VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME;
   /* 接在管线库之后：它的两个依赖（光追管线与管线库）都已启用。 */
   if (library_group_handles_ext) {
      extensions[extension_count++] =
         VK_EXT_PIPELINE_LIBRARY_GROUP_HANDLES_EXTENSION_NAME;
      *tail = &library_group_handles;
      tail = &library_group_handles.pNext;
   }
   if (rt_maintenance1_ext) {
      extensions[extension_count++] =
         VK_KHR_RAY_TRACING_MAINTENANCE_1_EXTENSION_NAME;
      *tail = &rt_maintenance1;
      tail = &rt_maintenance1.pNext;
   }
   /* 层级 1.2 的两项接在光追一组之后：两者的依赖（光追管线与加速结构）都已启用。 */
   if (rt_invocation_reorder_ext) {
      extensions[extension_count++] =
         VK_EXT_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME;
      *tail = &rt_invocation_reorder;
      tail = &rt_invocation_reorder.pNext;
   }
   if (opacity_micromap_ext) {
      extensions[extension_count++] = VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME;
      *tail = &opacity_micromap;
      tail = &opacity_micromap.pNext;
   }
   if (viewport_layer_ext)
      extensions[extension_count++] =
         VK_EXT_SHADER_VIEWPORT_INDEX_LAYER_EXTENSION_NAME;
   *tail = &vulkan11;
   vulkan11.pNext = &vulkan12;
   vulkan12.pNext = &vulkan13;
   create_info.pNext = &features2;
   create_info.enabledExtensionCount = extension_count;
   create_info.ppEnabledExtensionNames = extension_count > 0 ? extensions : NULL;

   /* 建成行逐项写出启用的特性（=1 启用、=0 没有启用）。一百零四项全为 1 时约 3000
    * 字符，缓冲取 4096 给行首与设备扩展清单留出余量；仍放不下时行尾带截断标记并写原因。 */
   char enabled_features_line[4096];
   panvk_d3d12_enabled_features_line(&enabled, enabled_features_line,
                                     sizeof(enabled_features_line));

   /* 按 0 个队列建：D3D12 前端不在逻辑设备上建 VkQueue，D3D12 的命令队列由队列
    * 一节的入口另建（panvk_d3d12_queue.c）。0 个合法：vk_device_init 不读
    * pQueueCreateInfos，PanVK 的 create_device（panvk_vX_device.c）按
    * queueCreateInfoCount 逐项建队列，个数为 0 时一个也不建；拆设备时
    * queue_families[] 的 queue_count 为 0，不拆队列。设备扩展至多二十九个（二十六个
    * 带特性结构，另加 deferred_host_operations、pipeline_library 与
    * shader_viewport_index_layer），窗口系统接口不在其中。失败的原因
    * （特性不符、内存不足、地址堆或 kmod 设备）由 PanVK 的建设备路径写出，这里写
    * 返回值，调用方另写步名。 */
   create_info.queueCreateInfoCount = 0;
   create_info.pQueueCreateInfos = NULL;
   result = panvk_CreateDevice(panvk_physical_device_to_handle(physical_device),
                               &create_info, NULL, &handle);
   if (result != VK_SUCCESS) {
      mesa_loge("panvk_d3d12: internal logical device (no queue, %u device "
                "extensions) failed: VkResult %d, enabled features: %s",
                extension_count, (int)result, enabled_features_line);
      return result;
   }

   /* 多视图渲染里的视口变换按视图取视口参数（panvk_device.h 的
    * per_view_viewport_index，约束见 panvk_viewport_array.h）：D3D12 的视图实例化
    * 让每个视图带自己的视口号。Vulkan 驱动建的设备不打开，本入口是唯一打开它的
    * 地方。 */
   panvk_device_from_handle(handle)->per_view_viewport_index = true;

   mesa_logi("panvk_d3d12: internal logical device ready: no queue, device "
             "extensions:%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s%s"
             "%s%s%s (no window system interface), "
             "enabled features: %s",
             extension_count == 0 ? " none" : "",
             robustness2_ext ? " VK_KHR_robustness2" : "",
             depth_clip_ext ? " VK_EXT_depth_clip_enable" : "",
             line_ext ? " VK_KHR_line_rasterization" : "",
             divisor_ext ? " VK_KHR_vertex_attribute_divisor" : "",
             maintenance8_ext ? " VK_KHR_maintenance8" : "",
             maintenance9_ext ? " VK_KHR_maintenance9" : "",
             mutable_descriptor_ext ? " VK_EXT_mutable_descriptor_type" : "",
             conditional_rendering_ext ? " VK_EXT_conditional_rendering" : "",
             extended_dynamic_state2_ext ? " VK_EXT_extended_dynamic_state2" : "",
             transform_feedback_ext ? " VK_EXT_transform_feedback" : "",
             maintenance5_ext ? " VK_KHR_maintenance5" : "",
             extended_dynamic_state_ext ? " VK_EXT_extended_dynamic_state" : "",
             compute_derivatives_ext ? " VK_KHR_compute_shader_derivatives" : "",
             maximal_reconvergence_ext
                ? " VK_KHR_shader_maximal_reconvergence"
                : "",
             quad_control_ext ? " VK_KHR_shader_quad_control" : "",
             image_int64_atomics_ext ? " VK_EXT_shader_image_atomic_int64" : "",
             long_vector_ext ? " VK_EXT_shader_long_vector" : "",
             barycentric_ext ? " VK_KHR_fragment_shader_barycentric" : "",
             mesh_ext ? " VK_EXT_mesh_shader" : "",
             accel_struct_ext ? " VK_KHR_acceleration_structure" : "",
             deferred_host_ops_ext ? " VK_KHR_deferred_host_operations" : "",
             ray_query_ext ? " VK_KHR_ray_query" : "",
             rt_maintenance1_ext ? " VK_KHR_ray_tracing_maintenance1" : "",
             rt_pipeline_ext ? " VK_KHR_ray_tracing_pipeline" : "",
             pipeline_library_ext ? " VK_KHR_pipeline_library" : "",
             library_group_handles_ext
                ? " VK_EXT_pipeline_library_group_handles"
                : "",
             rt_invocation_reorder_ext
                ? " VK_EXT_ray_tracing_invocation_reorder"
                : "",
             opacity_micromap_ext ? " VK_EXT_opacity_micromap" : "",
             viewport_layer_ext ? " VK_EXT_shader_viewport_index_layer" : "",
             enabled_features_line);
   /* 变换反馈的空槽缓冲：绑定时没有绑定的槽要一个有效的句柄（Vulkan 的
    * vkCmdBindTransformFeedbackBuffersEXT 要求每个句柄有效）。无法创建时设备不可
    * 用：拆掉刚建好的逻辑设备并回那一步的 VkResult，原因已由建的入口写出。 */
   if (enabled.transform_feedback) {
      result = panvk_d3d12_xfb_null_buffer_create(
         panvk_device_from_handle(handle));
      if (result != VK_SUCCESS) {
         panvk_DestroyDevice(handle, NULL);
         return result;
      }
   }

   *out_device = panvk_device_from_handle(handle);
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_logical_device_destroy(struct panvk_device *device)
{
   if (device == NULL)
      return;

   /* 空槽缓冲在逻辑设备之前拆：它是这块设备上建的对象。 */
   panvk_d3d12_xfb_null_buffer_destroy(device);
   panvk_DestroyDevice(panvk_device_to_handle(device), NULL);
}

/* 设备级全零顶点缓冲：首成员是 struct panvk_buffer，因此经 panvk_buffer_to_handle
 * 交出的 VkBuffer 在 CmdBindVertexBuffers2 中可按普通缓冲读取设备地址与大小；底层
 * 存储由私有 BO 持有，销毁时一并释放。失败原因按种类只写第一次。 */
struct panvk_d3d12_zero_vertex_buffer {
   struct panvk_buffer buf;
   struct panvk_priv_bo *bo;
};

static uint32_t d3d12_zero_vb_logs[3];

VkResult
panvk_d3d12_internal_zero_vertex_buffer_create(struct panvk_device *device,
                                               VkBuffer *out_buffer)
{
   const VkBufferCreateInfo buffer_info = {
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = PANVK_D3D12_ZERO_VERTEX_BUFFER_SIZE,
      .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
   };
   struct panvk_d3d12_zero_vertex_buffer *zbuf;
   struct panvk_priv_bo *bo = NULL;
   VkResult result;

   if (device == NULL || out_buffer == NULL) {
      if (p_atomic_inc_return(&d3d12_zero_vb_logs[0]) == 1)
         mesa_loge("panvk_d3d12: zero vertex buffer create rejected: logical "
                   "device is %s, out_buffer is %s, size %u",
                   device == NULL ? "NULL" : "valid",
                   out_buffer == NULL ? "NULL" : "valid",
                   (unsigned)PANVK_D3D12_ZERO_VERTEX_BUFFER_SIZE);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   *out_buffer = VK_NULL_HANDLE;

   zbuf = vk_buffer_create(&device->vk, &buffer_info, NULL, sizeof(*zbuf));
   if (zbuf == NULL) {
      if (p_atomic_inc_return(&d3d12_zero_vb_logs[1]) == 1)
         mesa_loge("panvk_d3d12: zero vertex buffer create failed: logical "
                   "device %p, size %u: allocating the buffer object failed "
                   "(VkResult %d)",
                   (void *)device,
                   (unsigned)PANVK_D3D12_ZERO_VERTEX_BUFFER_SIZE,
                   (int)VK_ERROR_OUT_OF_HOST_MEMORY);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }

   result = panvk_priv_bo_create_labeled(
      device, PANVK_D3D12_ZERO_VERTEX_BUFFER_SIZE,
      panvk_device_adjust_internal_bo_flags(device, PAN_KMOD_BO_FLAG_WB_MMAP),
      VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, "D3D12 zero vertex buffer", &bo);
   if (result != VK_SUCCESS || bo == NULL || bo->addr.dev == 0 ||
       bo->addr.host == NULL) {
      if (result == VK_SUCCESS)
         result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      if (p_atomic_inc_return(&d3d12_zero_vb_logs[2]) == 1)
         mesa_loge("panvk_d3d12: zero vertex buffer create failed: logical "
                   "device %p, size %u: allocating the backing BO failed "
                   "(VkResult %d)",
                   (void *)device,
                   (unsigned)PANVK_D3D12_ZERO_VERTEX_BUFFER_SIZE, (int)result);
      panvk_priv_bo_unref(bo);
      vk_buffer_destroy(&device->vk, NULL, &zbuf->buf.vk);
      return result;
   }

   memset(bo->addr.host, 0, PANVK_D3D12_ZERO_VERTEX_BUFFER_SIZE);
   panvk_priv_bo_flush(bo, 0, PANVK_D3D12_ZERO_VERTEX_BUFFER_SIZE);

   zbuf->bo = bo;
   zbuf->buf.vk.device_address = bo->addr.dev;
   *out_buffer = panvk_buffer_to_handle(&zbuf->buf);
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_zero_vertex_buffer_destroy(struct panvk_device *device,
                                                VkBuffer buffer)
{
   if (device == NULL || buffer == VK_NULL_HANDLE)
      return;

   VK_FROM_HANDLE(panvk_buffer, pbuf, buffer);
   struct panvk_d3d12_zero_vertex_buffer *zbuf =
      container_of(pbuf, struct panvk_d3d12_zero_vertex_buffer, buf);

   panvk_priv_bo_unref(zbuf->bo);
   vk_buffer_destroy(&device->vk, NULL, &zbuf->buf.vk);
}

/* 预留失败与裁剪的原因各写第一次，之后只计数：多建几次设备时日志不被同样的行占
 * 满。0 = 设备为空，1 = 裁剪后在地址堆里不空闲，2 = 裁掉了一部分，3 = 裁后为空或
 * 裁后起点为 0，4 = 预留范围表扩不出内存，5 = 数据窗口径下首窗那一段丢弃，6 =
 * 数据窗开不了、那一段丢弃，7 = 数据窗里那一段在数据堆里不空闲，8 = 数据窗顶部
 * 隔离段（PANVK_AS_DATA_WINDOW_GUARD）那一截裁掉或整段落在其中而丢弃。读不到地址
 * 堆区间的原因由 d3d12_address_range_logs 单独计数。计数走原子加：运行时可能从
 * 多个线程建删设备，两次判断同时读到 0 会把同一原因写两遍。 */
static uint32_t d3d12_reserve_logs[9];
static uint32_t d3d12_address_range_logs;

/* 读逻辑设备的地址堆区间（起点与长度）。建堆前判定堆放不放得下（D12-MEM-GVA）。
 * 地址堆在逻辑设备建成之后不变，读取不加锁。 */
bool
panvk_d3d12_internal_address_range(struct panvk_device *device,
                                   uint64_t *out_start, uint64_t *out_size)
{
   if (device == NULL || out_start == NULL || out_size == NULL ||
       device->as.size == 0) {
      if (p_atomic_inc_return(&d3d12_address_range_logs) == 1)
         mesa_loge("panvk_d3d12: cannot read the GPU address heap: device is "
                   "%s, out_start is %s, out_size is %s, the heap size is "
                   "0x%016" PRIx64,
                   device == NULL ? "NULL" : "valid",
                   out_start == NULL ? "NULL" : "valid",
                   out_size == NULL ? "NULL" : "valid",
                   device != NULL ? device->as.size : 0);
      return false;
   }

   *out_start = device->as.start;
   *out_size = device->as.size;
   return true;
}

/* 两个地址堆此刻的统计（D12-MEM-GVA）。统计在 as.lock 下一次取齐
 * （panvk_as_stats）；能不能再扩数据窗另读一次（panvk_as_data_can_grow），两次之间
 * 数据堆可能刚记下 unsupported，只影响这一次的 data_window_size。返回假的判法与
 * panvk_d3d12_internal_address_range 相同，但不写原因：前端在每次建堆时都调它，
 * 返回假就按首窗口径处理。 */
bool
panvk_d3d12_internal_address_stats(struct panvk_device *device,
                                   bool with_largest_free,
                                   struct panvk_d3d12_address_stats *out)
{
   struct panvk_va_stats va;

   if (device == NULL || out == NULL || device->as.size == 0)
      return false;

   const bool can_grow = panvk_as_data_can_grow(device);

   panvk_as_stats(device, with_largest_free, &va);
   out->as_start = va.start;
   out->as_size = va.size;
   out->as_used = va.used;
   out->as_peak = va.peak;
   out->as_largest_free = va.largest_free;
   out->data_windows = va.data_windows;
   out->data_window_max = PANVK_AS_DATA_WINDOW_MAX;
   out->data_size = va.data_size;
   out->data_used = va.data_used;
   out->data_peak = va.data_peak;
   out->data_largest_free = va.data_largest_free;
   /* 一个数据窗能放下的字节数：整窗减顶部隔开相邻窗的那一段
    * （PANVK_AS_DATA_WINDOW_GUARD）。前端按它判一块应用堆放不放得进一个数据窗；
    * 隔离段在窗顶、空洞从 4 GiB 对齐的窗起点起，不超过 4 GiB 的对齐都从窗起点
    * 起算，所以这个判定与实际取址一致，与对齐无关 */
   out->data_window_size = can_grow ? PANVK_AS_DATA_WINDOW_USABLE : 0;
   return true;
}

/* 预留范围表先扩出一条的位子：表只在建设备时增长（运行时在同一次建设备调用里
 * 逐条交下范围，此时设备还没有交给运行时），因此扩容不加 as.lock。扩不出内存
 * 时写一行原因并返回假，不占地址，堆都不动。 */
static bool
panvk_d3d12_reserve_table_grow(struct panvk_device *device, uint64_t start,
                               uint64_t end)
{
   if (device->as.replay.count < device->as.replay.capacity)
      return true;

   const uint32_t capacity = MAX2(device->as.replay.capacity * 2, 4u);
   void *ranges =
      vk_realloc(&device->vk.alloc, device->as.replay.ranges,
                 (size_t)capacity * sizeof(*device->as.replay.ranges), 8,
                 VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);

   if (ranges == NULL) {
      if (p_atomic_inc_return(&d3d12_reserve_logs[4]) == 1)
         mesa_loge("panvk_d3d12: cannot reserve GPU address range "
                   "StartAddress=0x%016" PRIx64 " SizeInBytes=0x%016" PRIx64
                   ": no host memory to grow the reserved range table from "
                   "capacity %u to %u, the range stays unreserved",
                   start, end - start, device->as.replay.capacity, capacity);
      return false;
   }

   device->as.replay.ranges = ranges;
   device->as.replay.capacity = capacity;
   return true;
}

/* kmod 开窗失败码的名字（原因行用）。 */
static const char *
panvk_d3d12_add_window_error_name(int ret)
{
   switch (ret) {
   case PAN_KMOD_VM_ADD_WINDOW_UNSUPPORTED:
      return "unsupported (fallback single window or no reserve entry)";
   case PAN_KMOD_VM_ADD_WINDOW_EXHAUSTED:
      return "exhausted (the shared window table or this device's data "
             "windows are full)";
   case PAN_KMOD_VM_ADD_WINDOW_BUSY:
      return "busy (another device, VA pool or driver holds the window)";
   default:
      return "failed (misaligned, outside [4 GiB, 512 GiB) or the device "
             "is removed)";
   }
}

/* 数据窗口径的预留：请求按 4 GiB 窗切段，逐段处理（见 panvk_d3d12.h 的说明）。
 * 与首窗相交的一段裁到首窗地址堆、从首窗挪进预留池；别的窗按地址开数据窗、从
 * 数据堆挪进预留池（顶部隔开相邻窗的那一段不在数据堆里，裁掉）；开不了窗的段与
 * 裁后为空的段写一行原因后丢弃。只有占不住与表扩不出内存返回假。 */
static bool
panvk_d3d12_address_reserve_windows(struct panvk_device *device,
                                    uint64_t address, uint64_t size)
{
   const uint64_t window = PANVK_AS_DATA_WINDOW_SIZE;
   const uint64_t first_window = device->as.start & ~(window - 1);
   uint64_t end;

   /* 回绕与长度 0 按没有交集处理：整条丢弃，回真（与首窗口径下前端先裁掉、不让
    * 建设备失败一致） */
   if (size == 0 || size > ~(uint64_t)0 - address || address == 0) {
      if (p_atomic_inc_return(&d3d12_reserve_logs[3]) == 1)
         mesa_loge("panvk_d3d12: GPU address range StartAddress=0x%016" PRIx64
                   " SizeInBytes=0x%016" PRIx64 " dropped: the start must be "
                   "non-zero, the size non-zero and the end must not wrap",
                   address, size);
      return true;
   }
   end = address + size;

   for (uint64_t seg = address; seg < end;) {
      const uint64_t ws = seg & ~(window - 1);
      const uint64_t we = ws + window;
      /* 窗顶回绕（地址空间最后一个 4 GiB）时终点取请求的终点 */
      const uint64_t seg_end = we > ws && we < end ? we : end;
      uint64_t lo = seg, hi = seg_end;
      struct util_vma_heap *from;
      bool reserved;

      if (ws == first_window) {
         struct pan_va_range clipped;

         if (!pan_va_range_clip(seg, seg_end - seg, device->as.start,
                                device->as.size, &clipped) ||
             clipped.start == 0) {
            if (p_atomic_inc_return(&d3d12_reserve_logs[5]) == 1)
               mesa_loge("panvk_d3d12: GPU address range [0x%016" PRIx64
                         ", 0x%016" PRIx64 ") of StartAddress=0x%016" PRIx64
                         " SizeInBytes=0x%016" PRIx64 " dropped: it lies in "
                         "the bottom of the first 4 GiB window outside the "
                         "first-window GPU address heap 0x%016" PRIx64
                         " + 0x%016" PRIx64,
                         seg, seg_end, address, size, device->as.start,
                         device->as.size);
            seg = seg_end;
            continue;
         }
         if (clipped.start != seg || clipped.end != seg_end) {
            if (p_atomic_inc_return(&d3d12_reserve_logs[2]) == 1)
               mesa_loge("panvk_d3d12: GPU address range [0x%016" PRIx64
                         ", 0x%016" PRIx64 ") of StartAddress=0x%016" PRIx64
                         " SizeInBytes=0x%016" PRIx64 " clipped to 0x%016"
                         PRIx64 " + 0x%016" PRIx64 ": the first-window GPU "
                         "address heap is 0x%016" PRIx64 " + 0x%016" PRIx64
                         ", the part outside the heap is not reserved",
                         seg, seg_end, address, size, clipped.start,
                         clipped.end - clipped.start, device->as.start,
                         device->as.size);
         }
         lo = clipped.start;
         hi = clipped.end;
         from = &device->as.heap;
      } else {
         const int ret = panvk_as_add_data_window_at(device, ws);

         if (ret != 0) {
            if (p_atomic_inc_return(&d3d12_reserve_logs[6]) == 1)
               mesa_loge("panvk_d3d12: GPU address range [0x%016" PRIx64
                         ", 0x%016" PRIx64 ") of StartAddress=0x%016" PRIx64
                         " SizeInBytes=0x%016" PRIx64 " dropped: opening the "
                         "4 GiB data window at 0x%016" PRIx64 " at its "
                         "address failed (%d, %s); objects at these addresses "
                         "cannot be recreated on this device",
                         seg, seg_end, address, size, ws, ret,
                         panvk_d3d12_add_window_error_name(ret));
            seg = seg_end;
            continue;
         }
         /* 窗顶部隔开相邻窗的一段不在数据堆里，也不会分给任何对象：裁掉。括号
          * 不能省：地址空间最后一个 4 GiB 窗里 ws + window 会回绕，
          * ws + (window - GUARD) 不会 */
         {
            const uint64_t usable_end =
               ws + (window - PANVK_AS_DATA_WINDOW_GUARD);

            if (hi > usable_end) {
               hi = usable_end;
               if (p_atomic_inc_return(&d3d12_reserve_logs[8]) == 1)
                  mesa_loge("panvk_d3d12: GPU address range [0x%016" PRIx64
                            ", 0x%016" PRIx64 ") of StartAddress=0x%016" PRIx64
                            " SizeInBytes=0x%016" PRIx64 " %s: the top "
                            "0x%" PRIx64 " bytes from 0x%016" PRIx64 " of the "
                            "data window at 0x%016" PRIx64 " separate it from "
                            "the next window and are never handed out, that "
                            "part is not reserved",
                            seg, seg_end, address, size,
                            lo >= hi ? "dropped" : "clipped at the top",
                            (uint64_t)PANVK_AS_DATA_WINDOW_GUARD, usable_end,
                            ws);
            }
         }
         if (lo >= hi) {
            seg = seg_end;
            continue;
         }
         from = &device->as.data_heap;
      }

      if (!panvk_d3d12_reserve_table_grow(device, lo, hi))
         return false;

      /* 占住这一段并挪进预留池：所在的堆里不空闲时整个失败，堆与表都不变。 */
      simple_mtx_lock(&device->as.lock);
      reserved = panvk_va_replay_reserve(from, &device->as.pool,
                                         &device->as.replay, lo, hi);
      simple_mtx_unlock(&device->as.lock);
      if (!reserved) {
         if (p_atomic_inc_return(&d3d12_reserve_logs[from == &device->as.heap
                                                        ? 1
                                                        : 7]) == 1)
            mesa_loge("panvk_d3d12: cannot reserve GPU address range "
                      "StartAddress=0x%016" PRIx64 " SizeInBytes=0x%016" PRIx64
                      ": the range is not free in the %s, the range stays "
                      "unreserved",
                      lo, hi - lo,
                      from == &device->as.heap ? "first-window GPU address heap"
                                               : "data heap");
         return false;
      }
      seg = seg_end;
   }
   return true;
}

bool
panvk_d3d12_internal_address_reserve(struct panvk_device *device,
                                     uint64_t address, uint64_t size)
{
   struct pan_va_range clipped;
   bool reserved;

   if (device == NULL) {
      if (p_atomic_inc_return(&d3d12_reserve_logs[0]) == 1)
         mesa_loge("panvk_d3d12: cannot reserve GPU address range "
                   "StartAddress=0x%016" PRIx64 " SizeInBytes=0x%016" PRIx64
                   ": the internal logical device is NULL, the range stays "
                   "unreserved",
                   address, size);
      return false;
   }

   /* 能扩数据窗时（整窗模式且有预留入口）按 4 GiB 窗切段：首窗外的段按地址开
    * 数据窗，应用堆的地址在数据窗里，回放要在同一地址上重建。不能扩窗时（退路
    * 单窗、没有预留入口、AUTO_VA）照旧只按首窗地址堆裁剪。 */
   if (panvk_as_data_can_grow(device))
      return panvk_d3d12_address_reserve_windows(device, address, size);

   /* 先按地址堆裁剪再预留：运行时可能按整窗要求预留，而地址堆只占整窗的一段。
    * panvk_va_replay_reserve 与 util_vma_heap_alloc_addr 相同，要求地址非 0、大小
    * 非 0，且不许回绕；后者的断言允许 offset + size 恰好为 0（即一直用到 64 位地址
    * 空间的顶端），本函数比它严格，回绕一律按没有交集处理。运行时的取值不受本驱动
    * 控制，先判再调。 */
   if (!pan_va_range_clip(address, size, device->as.start, device->as.size,
                          &clipped) ||
       clipped.start == 0) {
      if (p_atomic_inc_return(&d3d12_reserve_logs[3]) == 1)
         mesa_loge("panvk_d3d12: cannot reserve GPU address range "
                   "StartAddress=0x%016" PRIx64 " SizeInBytes=0x%016" PRIx64
                   ": the device's GPU address heap is 0x%016" PRIx64
                   " + 0x%016" PRIx64 ", the range has no usable part inside "
                   "it (the clipped range must be non-empty, its start must be "
                   "non-zero, and the end must not wrap), the range stays "
                   "unreserved",
                   address, size, device->as.start, device->as.size);
      return false;
   }

   /* 裁掉的部分写一行：预留在地址堆之外的部分不做，地址分配器仍可分配它们。 */
   if (clipped.start != address || clipped.end != address + size) {
      if (p_atomic_inc_return(&d3d12_reserve_logs[2]) == 1)
         mesa_loge("panvk_d3d12: GPU address range StartAddress=0x%016" PRIx64
                   " SizeInBytes=0x%016" PRIx64 " clipped to 0x%016" PRIx64
                   " + 0x%016" PRIx64 ": the device's GPU address heap is "
                   "0x%016" PRIx64 " + 0x%016" PRIx64 ", the part outside the "
                   "heap is not reserved",
                   address, size, clipped.start, clipped.end - clipped.start,
                   device->as.start, device->as.size);
   }

   if (!panvk_d3d12_reserve_table_grow(device, clipped.start, clipped.end))
      return false;

   /* 占住这一段并挪进预留池：主地址堆里不空闲时整个失败，两个堆与表都不变。 */
   simple_mtx_lock(&device->as.lock);
   reserved = panvk_va_replay_reserve(&device->as.heap, &device->as.pool,
                                      &device->as.replay, clipped.start,
                                      clipped.end);
   simple_mtx_unlock(&device->as.lock);
   if (!reserved && p_atomic_inc_return(&d3d12_reserve_logs[1]) == 1) {
      mesa_loge("panvk_d3d12: cannot reserve GPU address range "
                "StartAddress=0x%016" PRIx64 " SizeInBytes=0x%016" PRIx64
                ": the device's GPU address heap is 0x%016" PRIx64
                " + 0x%016" PRIx64 " and the range is not free in it, the "
                "range stays unreserved",
                clipped.start, clipped.end - clipped.start, device->as.start,
                device->as.size);
   }
   return reserved;
}

/* GPU 参数（GPU 号与变体号、计算核心掩码、L2 切片数、地址位数）：D3D12 前端建成
 * 设备之后写一行日志用。五项里 GPU 号、变体号、L2 切片数与地址位数由内核经
 * DEV_QUERY 报，计算核心掩码取物理设备的 compute_core_mask；各字段的取法与单位
 * 写在结构的声明处（panvk_d3d12.h），那里是两侧共用的唯一定义。
 *
 * 物理设备或它的 kmod 设备不在时返回假并写一行原因：调用方只把这一行日志换成
 * 一行说明，设备本身照旧可用。 */
bool
panvk_d3d12_internal_gpu_info(struct panvk_physical_device *device,
                              struct panvk_d3d12_gpu_info *out_info)
{
   const struct pan_kmod_dev_props *props;

   if (device == NULL || out_info == NULL || device->kmod.dev == NULL) {
      mesa_loge("panvk_d3d12: GPU parameters: physical device is %s, out_info "
                "is %s, kmod device is %s",
                device == NULL ? "NULL" : "valid",
                out_info == NULL ? "NULL" : "valid",
                (device != NULL && device->kmod.dev != NULL) ? "valid" : "NULL");
      return false;
   }

   props = &device->kmod.dev->props;
   *out_info = (struct panvk_d3d12_gpu_info){
      .gpu_id = props->gpu_id,
      .variant = props->gpu_variant,
      .core_mask = device->compute_core_mask,
      .l2_slices = pan_query_l2_slices(props),
      .address_bits = MMU_FEATURES_VA_BITS(props->mmu_features),
   };
   return true;
}

#endif /* PAN_WDDM */

/* kmod 设备是否已被标成移除。只读标志，不进内核、不发 Escape：未置位时问内核
 * （pan_kmod_dev_query_removed / pan_wddm_kmod_dev_probe_removed）会发一次 Escape，
 * 而本入口在提交与拆队列的路径上被调用。不调 vk_device_set_lost：它第一次读到丢失
 * 时遍历 device->vk.queues，那条路径不经 D3D12 的建拆锁（panvk_d3d12_queue.c 建拆
 * 锁上方注释的最后一段）。 */
bool
panvk_d3d12_internal_device_lost(struct panvk_device *device)
{
#ifdef PAN_WDDM
   if (device == NULL)
      return false;

   return pan_wddm_kmod_dev_is_removed(device->kmod.dev);
#else
   (void)device;
   return false;
#endif
}

/* 逻辑设备的 kmod 设备与进程 VM（声明与用途见 panvk_d3d12.h）。两项在逻辑设备
 * 建成之后不变，只读，不加锁。 */
void
panvk_d3d12_internal_device_kmod(struct panvk_device *device,
                                 struct pan_kmod_dev **out_dev,
                                 struct pan_kmod_vm **out_vm)
{
   if (out_dev != NULL)
      *out_dev = device != NULL ? device->kmod.dev : NULL;
   if (out_vm != NULL)
      *out_vm = device != NULL ? device->kmod.vm : NULL;
}

/* 启用特性表里的 vertexPipelineStoresAndAtomics（声明与用途见 panvk_d3d12.h）：
 * 与图形编译入口填 vertex_stores_and_atomics 读的是同一份表。 */
bool
panvk_d3d12_internal_vertex_stores_and_atomics(struct panvk_device *device)
{
   if (device == NULL)
      return false;
   return device->vk.enabled_features.vertexPipelineStoresAndAtomics;
}

/* 内部 BO 的建立与放掉（声明与用途见 panvk_d3d12.h）：转给 panvk_priv_bo 的分配，
 * flags 先按设备调整，与 PanVK 内部分配同一口径。分配失败的原因由
 * panvk_priv_bo_create_labeled 写；这里只写参数不合法一种。 */
VkResult
panvk_d3d12_internal_priv_bo_create(struct panvk_device *device, uint64_t size,
                                    uint32_t flags,
                                    VkSystemAllocationScope scope,
                                    const char *label, void **out_bo,
                                    void **out_host, uint64_t *out_gpu_va)
{
   struct panvk_priv_bo *bo = NULL;
   VkResult result;

   if (out_bo != NULL)
      *out_bo = NULL;
   if (out_host != NULL)
      *out_host = NULL;
   if (out_gpu_va != NULL)
      *out_gpu_va = 0;
   if (device == NULL || out_bo == NULL || size == 0) {
      mesa_loge("panvk_d3d12: internal BO create rejected: device is %p, out_bo "
                "is %p, size %llu; a device, an output and a non-zero size are "
                "required (VK_ERROR_INITIALIZATION_FAILED)",
                (void *)device, (void *)out_bo, (unsigned long long)size);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   result = panvk_priv_bo_create_labeled(
      device, size, panvk_device_adjust_bo_flags(device, flags), scope, label,
      &bo);
   if (result != VK_SUCCESS)
      return result;

   *out_bo = bo;
   if (out_host != NULL)
      *out_host = bo->addr.host;
   if (out_gpu_va != NULL)
      *out_gpu_va = bo->addr.dev;
   return VK_SUCCESS;
}

void
panvk_d3d12_internal_priv_bo_unref(void *bo)
{
   if (bo != NULL)
      panvk_priv_bo_unref(bo);
}

/* 图形能力：前十三项取逻辑设备的启用特性表（建设备时按名单与物理设备的报告取的
 * 交集，扩展没报告时已收成假），smooth_lines 恒为假；顶点输入的四项取物理设备的
 * 属性。几何与多视口的五项：两项取启用特性表，max_viewports 在 multiViewport
 * 启用时取物理设备的 maxViewports、否则为 1（没有多视口时视口个数上限是 1，
 * Vulkan 的规范下限）。多视图四项：multiview 取启用特性表，max_multiview_view_count
 * 在它启用时取物理设备的 maxMultiviewViewCount、否则为 0，两项多视图着色器特性是
 * 物理设备的报告值（不启用，编译入口按它们拒绝带视图掩码的几何段与细分段）。
 * 末三项是细分：启用取启用特性表，两个上限在启用时取
 * 物理设备的 maxTessellationPatchSize 与 maxTessellationGenerationLevel、未启用
 * 时为 0。末十一项是变换反馈：两项取启用特性表，其余九项取物理设备报告的
 * VkPhysicalDeviceTransformFeedbackPropertiesEXT；transformFeedback 未启用时十一项
 * 全为 0（属性只在扩展被报告时有意义）。原因只写第一次。 */
static uint32_t d3d12_gfx_caps_logs;

bool
panvk_d3d12_internal_gfx_caps(struct panvk_device *device,
                              struct panvk_d3d12_gfx_caps *out)
{
   if (device == NULL || out == NULL) {
      if (p_atomic_inc_return(&d3d12_gfx_caps_logs) == 1)
         mesa_loge("panvk_d3d12: graphics capabilities: device is %s, out is "
                   "%s",
                   device == NULL ? "NULL" : "valid",
                   out == NULL ? "NULL" : "valid");
      return false;
   }

   const struct vk_features *f = &device->vk.enabled_features;
   const struct vk_features *reported = &device->vk.physical->supported_features;
   const struct vk_properties *props = &device->vk.physical->properties;

   *out = (struct panvk_d3d12_gfx_caps){
      .fill_mode_non_solid = f->fillModeNonSolid,
      .depth_clamp = f->depthClamp,
      .depth_clip_enable = f->depthClipEnable,
      .logic_op = f->logicOp,
      .independent_blend = f->independentBlend,
      .dual_src_blend = f->dualSrcBlend,
      .rectangular_lines = f->rectangularLines,
      .bresenham_lines = f->bresenhamLines,
      .smooth_lines = false,
      .wide_lines = f->wideLines,
      .vertex_attribute_divisor = f->vertexAttributeInstanceRateDivisor,
      .vertex_attribute_zero_divisor = f->vertexAttributeInstanceRateZeroDivisor,
      .maintenance8 = f->maintenance8,
      .fragment_shader_barycentric = f->fragmentShaderBarycentric,
      .max_vertex_input_bindings = props->maxVertexInputBindings,
      .max_vertex_input_attributes = props->maxVertexInputAttributes,
      .max_vertex_input_binding_stride = props->maxVertexInputBindingStride,
      .max_vertex_attrib_divisor = props->maxVertexAttribDivisor,
      .multi_viewport = f->multiViewport,
      .geometry_shader = f->geometryShader,
      .max_viewports = f->multiViewport ? props->maxViewports : 1,
      .shader_output_viewport_index = f->shaderOutputViewportIndex,
      .shader_output_layer = f->shaderOutputLayer,
      .multiview = f->multiview,
      .max_multiview_view_count =
         f->multiview ? props->maxMultiviewViewCount : 0,
      .multiview_geometry_shader = reported->multiviewGeometryShader,
      .multiview_tessellation_shader = reported->multiviewTessellationShader,
      .tessellation_shader = f->tessellationShader,
      .max_tess_patch_size =
         f->tessellationShader ? props->maxTessellationPatchSize : 0,
      .max_tess_generation_level =
         f->tessellationShader ? props->maxTessellationGenerationLevel : 0,
      /* 变换反馈：未启用时十一项全为 0，前端据全 0 判流输出不可用。 */
      .transform_feedback = f->transformFeedback,
      .geometry_streams = f->transformFeedback && f->geometryStreams,
      .xfb_queries = f->transformFeedback && props->transformFeedbackQueries,
      .xfb_rasterization_stream_select =
         f->transformFeedback &&
         props->transformFeedbackRasterizationStreamSelect,
      .xfb_streams_lines_triangles =
         f->transformFeedback && props->transformFeedbackStreamsLinesTriangles,
      .max_xfb_streams =
         f->transformFeedback ? props->maxTransformFeedbackStreams : 0,
      .max_xfb_buffers =
         f->transformFeedback ? props->maxTransformFeedbackBuffers : 0,
      .max_xfb_buffer_size =
         f->transformFeedback ? props->maxTransformFeedbackBufferSize : 0,
      .max_xfb_stream_data_size =
         f->transformFeedback ? props->maxTransformFeedbackStreamDataSize : 0,
      .max_xfb_buffer_data_size =
         f->transformFeedback ? props->maxTransformFeedbackBufferDataSize : 0,
      .max_xfb_buffer_data_stride =
         f->transformFeedback ? props->maxTransformFeedbackBufferDataStride : 0,
   };
   return true;
}

/* 头里自己定义的阶段位与子组操作位必须与 Vulkan 的位相等：前端按这些常量判阶段与
 * 操作，翻译库与 PanVK 的编译路径按 Vulkan 的位判，两者不等就会挑错写法。 */
static_assert(PANVK_D3D12_SHADER_STAGE_VERTEX_BIT ==
                 (uint32_t)VK_SHADER_STAGE_VERTEX_BIT,
              "vertex stage bit matches Vulkan");
static_assert(PANVK_D3D12_SHADER_STAGE_TESSELLATION_CONTROL_BIT ==
                 (uint32_t)VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
              "tessellation control stage bit matches Vulkan");
static_assert(PANVK_D3D12_SHADER_STAGE_TESSELLATION_EVALUATION_BIT ==
                 (uint32_t)VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
              "tessellation evaluation stage bit matches Vulkan");
static_assert(PANVK_D3D12_SHADER_STAGE_GEOMETRY_BIT ==
                 (uint32_t)VK_SHADER_STAGE_GEOMETRY_BIT,
              "geometry stage bit matches Vulkan");
static_assert(PANVK_D3D12_SHADER_STAGE_FRAGMENT_BIT ==
                 (uint32_t)VK_SHADER_STAGE_FRAGMENT_BIT,
              "fragment stage bit matches Vulkan");
static_assert(PANVK_D3D12_SHADER_STAGE_COMPUTE_BIT ==
                 (uint32_t)VK_SHADER_STAGE_COMPUTE_BIT,
              "compute stage bit matches Vulkan");
static_assert(PANVK_D3D12_SHADER_STAGE_TASK_BIT ==
                 (uint32_t)VK_SHADER_STAGE_TASK_BIT_EXT,
              "task stage bit matches Vulkan");
static_assert(PANVK_D3D12_SHADER_STAGE_MESH_BIT ==
                 (uint32_t)VK_SHADER_STAGE_MESH_BIT_EXT,
              "mesh stage bit matches Vulkan");
static_assert(PANVK_D3D12_SUBGROUP_FEATURE_BASIC_BIT ==
                 (uint32_t)VK_SUBGROUP_FEATURE_BASIC_BIT,
              "basic subgroup operation bit matches Vulkan");
static_assert(PANVK_D3D12_SUBGROUP_FEATURE_VOTE_BIT ==
                 (uint32_t)VK_SUBGROUP_FEATURE_VOTE_BIT,
              "vote subgroup operation bit matches Vulkan");
static_assert(PANVK_D3D12_SUBGROUP_FEATURE_ARITHMETIC_BIT ==
                 (uint32_t)VK_SUBGROUP_FEATURE_ARITHMETIC_BIT,
              "arithmetic subgroup operation bit matches Vulkan");
static_assert(PANVK_D3D12_SUBGROUP_FEATURE_BALLOT_BIT ==
                 (uint32_t)VK_SUBGROUP_FEATURE_BALLOT_BIT,
              "ballot subgroup operation bit matches Vulkan");
static_assert(PANVK_D3D12_SUBGROUP_FEATURE_SHUFFLE_BIT ==
                 (uint32_t)VK_SUBGROUP_FEATURE_SHUFFLE_BIT,
              "shuffle subgroup operation bit matches Vulkan");
static_assert(PANVK_D3D12_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT ==
                 (uint32_t)VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT,
              "relative shuffle subgroup operation bit matches Vulkan");
static_assert(PANVK_D3D12_SUBGROUP_FEATURE_CLUSTERED_BIT ==
                 (uint32_t)VK_SUBGROUP_FEATURE_CLUSTERED_BIT,
              "clustered subgroup operation bit matches Vulkan");
static_assert(PANVK_D3D12_SUBGROUP_FEATURE_QUAD_BIT ==
                 (uint32_t)VK_SUBGROUP_FEATURE_QUAD_BIT,
              "quad subgroup operation bit matches Vulkan");
static_assert(PANVK_D3D12_SUBGROUP_FEATURE_ROTATE_BIT ==
                 (uint32_t)VK_SUBGROUP_FEATURE_ROTATE_BIT,
              "rotate subgroup operation bit matches Vulkan");
static_assert(PANVK_D3D12_SUBGROUP_FEATURE_ROTATE_CLUSTERED_BIT ==
                 (uint32_t)VK_SUBGROUP_FEATURE_ROTATE_CLUSTERED_BIT,
              "clustered rotate subgroup operation bit matches Vulkan");

/* 着色器能力：十七项特性取逻辑设备的启用特性表（建设备时按名单与物理设备的报告取
 * 的交集，扩展没报告时已收成假）；其后的计算导数、图像 64 位原子、最大重汇合、
 * 四元组控制、可写多重采样存储图像、着色器绘制参数、maintenance8、maintenance9
 * 与重心坐标（fragment_shader_barycentric）同样取启用值（图像 64 位原子在第 9 代起
 * 由 PanVK 报告，随 VK_EXT_shader_image_atomic_int64 启用；重心坐标随
 * VK_KHR_fragment_shader_barycentric 启用）。long_vector 取启用的 longVector（随
 * VK_EXT_shader_long_vector 启用）；max_vector_components 在它启用时取物理设备的
 * maxVectorComponents，未启用时取 4（SPIR-V 不打开长向量时向量最多 4 个分量；
 * 物理设备不报该扩展时这项属性没有意义）。两项采样数掩码与子组、反正规化的属性
 * 取物理设备的属性表。原因只写第一次。 */
static uint32_t d3d12_shader_caps_logs;

bool
panvk_d3d12_internal_shader_caps(struct panvk_device *device,
                                 struct panvk_d3d12_shader_caps *out)
{
   if (device == NULL || out == NULL) {
      if (p_atomic_inc_return(&d3d12_shader_caps_logs) == 1)
         mesa_loge("panvk_d3d12: shader capabilities: device is %s, out is %s",
                   device == NULL ? "NULL" : "valid",
                   out == NULL ? "NULL" : "valid");
      return false;
   }

   const struct vk_features *f = &device->vk.enabled_features;
   const struct vk_properties *props = &device->vk.physical->properties;

   *out = (struct panvk_d3d12_shader_caps){
      .shader_int64 = f->shaderInt64,
      .shader_int16 = f->shaderInt16,
      .shader_float16 = f->shaderFloat16,
      .shader_int8 = f->shaderInt8,
      .storage_buffer_16bit_access = f->storageBuffer16BitAccess,
      .uniform_and_storage_buffer_16bit_access =
         f->uniformAndStorageBuffer16BitAccess,
      .storage_buffer_8bit_access = f->storageBuffer8BitAccess,
      .uniform_and_storage_buffer_8bit_access =
         f->uniformAndStorageBuffer8BitAccess,
      .shader_buffer_int64_atomics = f->shaderBufferInt64Atomics,
      .shader_shared_int64_atomics = f->shaderSharedInt64Atomics,
      .scalar_block_layout = f->scalarBlockLayout,
      .uniform_buffer_standard_layout = f->uniformBufferStandardLayout,
      .shader_subgroup_extended_types = f->shaderSubgroupExtendedTypes,
      .subgroup_size_control = f->subgroupSizeControl,
      .compute_full_subgroups = f->computeFullSubgroups,
      .shader_integer_dot_product = f->shaderIntegerDotProduct,
      .shader_demote_to_helper_invocation = f->shaderDemoteToHelperInvocation,
      .compute_derivative_group_linear = f->computeDerivativeGroupLinear,
      .compute_derivative_group_quads = f->computeDerivativeGroupQuads,
      .shader_image_int64_atomics = f->shaderImageInt64Atomics,
      .shader_maximal_reconvergence = f->shaderMaximalReconvergence,
      .shader_quad_control = f->shaderQuadControl,
      .shader_storage_image_multisample = f->shaderStorageImageMultisample,
      .shader_draw_parameters = f->shaderDrawParameters,
      .maintenance8 = f->maintenance8,
      .maintenance9 = f->maintenance9,
      .fragment_shader_barycentric = f->fragmentShaderBarycentric,
      .long_vector = f->longVector,
      .max_vector_components =
         f->longVector ? props->maxVectorComponents : 4u,
      .storage_image_sample_counts =
         (uint32_t)props->storageImageSampleCounts,
      .sampled_image_color_sample_counts =
         (uint32_t)props->sampledImageColorSampleCounts,
      .min_subgroup_size = props->minSubgroupSize,
      .max_subgroup_size = props->maxSubgroupSize,
      .required_subgroup_size_in_compute =
         (props->requiredSubgroupSizeStages &
          VK_SHADER_STAGE_COMPUTE_BIT) != 0,
      .subgroup_supported_stages = props->subgroupSupportedStages,
      .subgroup_supported_operations = props->subgroupSupportedOperations,
      .denorm_behavior_independence =
         (uint32_t)props->denormBehaviorIndependence,
      .shader_denorm_preserve_float32 = props->shaderDenormPreserveFloat32,
      .shader_denorm_flush_to_zero_float32 =
         props->shaderDenormFlushToZeroFloat32,
   };
   return true;
}
