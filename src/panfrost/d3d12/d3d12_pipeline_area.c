/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * pipelines 区的按区填表（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/、
 * rk3588gpu-win/docs/d3d12/shaders/compute-pso/ 与
 * rk3588gpu-win/docs/d3d12/gfx-pipelines/state-objects/）。
 *
 * 本区负责设备核心表里着色器、管线状态、着色器注释、三种状态对象与输入布局的
 * 三十项。
 * 着色器对象的十四项实现位于 d3d12_shader.c：pfnCalcPrivateShaderSize、
 * pfnCreateVertexShader、pfnCreatePixelShader、pfnCreateGeometryShader、
 * pfnCreateComputeShader、pfnCalcPrivateTessellationShaderSize、
 * pfnCreateHullShader、pfnCreateDomainShader、pfnDestroyShader、带流输出的
 * pfnCalcPrivateGeometryShaderWithStreamOutput 与
 * pfnCreateGeometryShaderWithStreamOutput，以及网格与放大的
 * pfnCreateAmplificationShader、pfnCreateMeshShader 与
 * pfnCalcPrivateMeshShaderSize。
 * 计算管线状态的三项位于 d3d12_pipeline.c：
 * pfnCalcPrivatePipelineStateSize、pfnCreatePipelineState 与
 * pfnDestroyPipelineState。第 83 项的着色器注释
 * pfnRetrieveShaderComment 位于 d3d12_shader_comment.c（模块文档
 * rk3588gpu-win/docs/d3d12/integration/capture-replay/）。混合、深度模板与光栅化三组各三项位于
 * d3d12_state_objects.c：pfnCalcPrivateBlendStateSize、pfnCreateBlendState、
 * pfnDestroyBlendState；pfnCalcPrivateDepthStencilStateSize、
 * pfnCreateDepthStencilState、pfnDestroyDepthStencilState；
 * pfnCalcPrivateRasterizerStateSize、pfnCreateRasterizerState、
 * pfnDestroyRasterizerState。输入布局的三项位于 d3d12_element_layout.c：
 * pfnCalcPrivateElementLayoutSize、pfnCreateElementLayout 与
 * pfnDestroyElementLayout。
 * 管线库的六项（表内下标 85～90）位于 d3d12_pipeline_library.c：
 * pfnCalcPrivatePipelineLibrarySize、pfnCreatePipelineLibrary、
 * pfnDestroyPipelineLibrary、pfnAddPipelineStateToLibrary、
 * pfnCalcSerializedLibrarySize 与 pfnSerializeLibrary（模块文档
 * rk3588gpu-win/docs/d3d12/cache/pipeline-library/）。另装第 114 项的
 * pfnSetBackgroundProcessingMode（模块文档 rk3588gpu-win/docs/d3d12/loading/background/）。
 *
 * 光追状态对象的七项（表内下标 105～113）位于 d3d12_rt_state_object.c：
 * pfnCalcPrivateStateObjectSize、pfnCreateStateObject、pfnDestroyStateObject 与四个
 * 属性入口 pfnGetShaderIdentifier、pfnGetShaderStackSize、pfnGetPipelineStackSize、
 * pfnSetPipelineStackSize；两个命令列表项（pfnSetPipelineState1 与 pfnDispatchRays）
 * 由命令的一侧接手。追加的两项（表内下标 115、116）同在 d3d12_rt_state_object.c：
 * pfnCalcPrivateAddToStateObjectSize 与 pfnAddToStateObject。
 *
 * 其余各项保持通用桩（d3d12_ddi_stubs.cpp）。
 *
 * 文档：D12-LOAD-DDI
 */

#include "d3d12_ddi_areas.h"

#include "d3d12_background.h"
#include "d3d12_element_layout.h"
#include "d3d12_pipeline.h"
#include "d3d12_pipeline_library.h"
#include "d3d12_rt_state_object.h"
#include "d3d12_shader.h"
#include "d3d12_shader_comment.h"
#include "d3d12_state_objects.h"

void
d3d12_ddi_area_pipelines(const struct d3d12_ddi_tables *tables)
{
   if (!tables->device_core)
      return;
   tables->device_core->pfnCalcPrivateShaderSize =
      d3d12_shader_calc_private_size;
   tables->device_core->pfnCreateVertexShader = d3d12_shader_create_vertex;
   tables->device_core->pfnCreatePixelShader = d3d12_shader_create_pixel;
   tables->device_core->pfnCreateGeometryShader = d3d12_shader_create_geometry;
   tables->device_core->pfnCreateComputeShader = d3d12_shader_create_compute;
   /* 外壳与域的三个入口（表内下标 22、23、24，模块文档
    * rk3588gpu-win/docs/d3d12/gs-tess-so/tessellation/）：大小、建外壳与建域。对象与签名
    * 的布局见 d3d12_shader.h。 */
   tables->device_core->pfnCalcPrivateTessellationShaderSize =
      d3d12_shader_calc_private_tessellation_size;
   tables->device_core->pfnCreateHullShader = d3d12_shader_create_hull;
   tables->device_core->pfnCreateDomainShader = d3d12_shader_create_domain;
   /* 带流输出的几何着色器入口（表内下标 20、21，模块文档
    * rk3588gpu-win/docs/d3d12/gs-tess-so/stream-output/）：大小与建立。对象、签名与流输出段的
    * 布局见 d3d12_shader.h。 */
   tables->device_core->pfnCalcPrivateGeometryShaderWithStreamOutput =
      d3d12_shader_calc_private_stream_output_size;
   tables->device_core->pfnCreateGeometryShaderWithStreamOutput =
      d3d12_shader_create_stream_output;
   /* 网格与放大的三个入口（表内下标 118、119、120）：建放大、建网格与网格的
    * 大小。放大段没有专用的大小入口，私有内存由 pfnCalcPrivateShaderSize 算。 */
   tables->device_core->pfnCreateAmplificationShader =
      d3d12_shader_create_amplification;
   tables->device_core->pfnCreateMeshShader = d3d12_shader_create_mesh;
   tables->device_core->pfnCalcPrivateMeshShaderSize =
      d3d12_shader_calc_private_mesh_size;
   tables->device_core->pfnDestroyShader = d3d12_shader_destroy;
   tables->device_core->pfnCalcPrivatePipelineStateSize =
      d3d12_pipeline_calc_private_size;
   tables->device_core->pfnCreatePipelineState = d3d12_pipeline_create;
   tables->device_core->pfnDestroyPipelineState = d3d12_pipeline_destroy;
   /* 第 83 项的着色器注释（模块文档 rk3588gpu-win/docs/d3d12/integration/capture-replay/）：
    * 说明页只有参数名，两次调用约定与文本格式见 d3d12_shader_comment.h 与
    * d3d12_shader_comment.c。 */
   tables->device_core->pfnRetrieveShaderComment =
      d3d12_shader_comment_retrieve;
   tables->device_core->pfnCalcPrivateBlendStateSize =
      d3d12_blend_state_calc_private_size;
   tables->device_core->pfnCreateBlendState = d3d12_blend_state_create;
   tables->device_core->pfnDestroyBlendState = d3d12_blend_state_destroy;
   tables->device_core->pfnCalcPrivateDepthStencilStateSize =
      d3d12_depth_stencil_state_calc_private_size;
   tables->device_core->pfnCreateDepthStencilState =
      d3d12_depth_stencil_state_create;
   tables->device_core->pfnDestroyDepthStencilState =
      d3d12_depth_stencil_state_destroy;
   tables->device_core->pfnCalcPrivateRasterizerStateSize =
      d3d12_rasterizer_state_calc_private_size;
   tables->device_core->pfnCreateRasterizerState =
      d3d12_rasterizer_state_create;
   tables->device_core->pfnDestroyRasterizerState =
      d3d12_rasterizer_state_destroy;
   tables->device_core->pfnCalcPrivateElementLayoutSize =
      d3d12_element_layout_calc_private_size;
   tables->device_core->pfnCreateElementLayout =
      d3d12_element_layout_create;
   tables->device_core->pfnDestroyElementLayout =
      d3d12_element_layout_destroy;
   /* 管线库的六项（表内下标 85～90，模块文档
    * rk3588gpu-win/docs/d3d12/cache/pipeline-library/）：大小、建立、销毁、按下标存一条、
    * 序列化大小与序列化。库对象的条目与序列化格式见 d3d12_pipeline_library.h。 */
   tables->device_core->pfnCalcPrivatePipelineLibrarySize =
      d3d12_pipeline_library_calc_private_size;
   tables->device_core->pfnCreatePipelineLibrary =
      d3d12_pipeline_library_create;
   tables->device_core->pfnDestroyPipelineLibrary =
      d3d12_pipeline_library_destroy;
   tables->device_core->pfnAddPipelineStateToLibrary =
      d3d12_pipeline_library_add_pipeline_state;
   tables->device_core->pfnSetBackgroundProcessingMode = d3d12_bgp_set_mode;
   tables->device_core->pfnCalcSerializedLibrarySize =
      d3d12_pipeline_library_calc_serialized_size;
   tables->device_core->pfnSerializeLibrary = d3d12_pipeline_library_serialize;
   /* 光追状态对象的七项（表内下标 105～113，模块文档
    * rk3588gpu-win/docs/d3d12/advanced/raytracing/）：大小、建立与销毁，以及四个属性入口（取标识、
    * 取着色器栈大小、读与写管线栈大小）。对象、返回码与建成行见
    * d3d12_rt_state_object.h。 */
   tables->device_core->pfnCalcPrivateStateObjectSize =
      d3d12_rt_state_object_calc_private_size;
   tables->device_core->pfnCreateStateObject = d3d12_rt_state_object_create;
   tables->device_core->pfnDestroyStateObject = d3d12_rt_state_object_destroy;
   tables->device_core->pfnGetShaderIdentifier =
      d3d12_rt_state_object_get_shader_identifier;
   tables->device_core->pfnGetShaderStackSize =
      d3d12_rt_state_object_get_shader_stack_size;
   tables->device_core->pfnGetPipelineStackSize =
      d3d12_rt_state_object_get_pipeline_stack_size;
   tables->device_core->pfnSetPipelineStackSize =
      d3d12_rt_state_object_set_pipeline_stack_size;
   /* 追加的两项（表内下标 115、116，模块文档 rk3588gpu-win/docs/d3d12/advanced/raytracing/）：
    * 大小与追加。父对象与追加部分的判断、返回码与建成行见
    * d3d12_rt_state_object.h。 */
   tables->device_core->pfnCalcPrivateAddToStateObjectSize =
      d3d12_rt_state_object_calc_private_add_size;
   tables->device_core->pfnAddToStateObject = d3d12_rt_state_object_add;
}
