/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-LOAD-DDI
 */

/*
 * command_lists 区的实现（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/ 与
 * rk3588gpu-win/docs/d3d12/commands/）。
 *
 * 本文件实现 command_lists 一区的设备核心表项：命令池的
 * pfnCalcPrivateCommandPoolSize、pfnCreateCommandPool、pfnDestroyCommandPool 与
 * pfnResetCommandPool（下标 29～32），命令录制器的
 * pfnCalcPrivateCommandRecorderSize、pfnCreateCommandRecorder、
 * pfnDestroyCommandRecorder 与 pfnCommandRecorderSetCommandPoolAsTarget
 * （下标 92～95），命令列表的 pfnCalcPrivateCommandListSize、
 * pfnCreateCommandList 与 pfnDestroyCommandList（下标 36～38）；以及命令列表
 * 命令列表表的已实现项（共六十一项）：pfnCloseCommandList（下标 0）、
 * pfnResetCommandList（1）、pfnDrawInstanced（2）、pfnDrawIndexedInstanced（3）、
 * pfnDispatchMesh（67）、pfnDispatch（4）、两种 pfnClearUnorderedAccessView（5、6）、
 * pfnClearRenderTargetView（7）、pfnClearDepthStencilView（8）、
 * pfnDiscardResource（9）、
 * pfnCopyTextureRegion（10）、pfnResourceCopy
 * （11）、pfnCopyTiles（12）、
 * pfnCopyBufferRegion（13）、pfnResourceResolveSubresource（14）、
 * pfnExecuteBundle（15）、
 * pfnResourceResolveSubresourceRegion（54）、pfnResourceBarrier（17）、
 * pfnSetPredication（23，设与清谓词）、pfnIaSetTopology（24）、
 * pfnRsSetViewports（25）、pfnRsSetScissorRects（26）、pfnOmSetBlendFactor
 * （27）、pfnOmSetStencilRef（28）、pfnOMSetDepthBounds（52）、
 * pfnOmSetFrontAndBackStencilRef（70）、pfnRSSetDepthBias（71）、
 * pfnIASetIndexBufferStripCutValue（72）、pfnSetViewInstanceMask（57）、
 * pfnSetPipelineState（29）、pfnSetPipelineState1（63）与
 * pfnDispatchRays（64）（光线追踪的两项，实现在 d3d12_cmd_rays.c）、
 * pfnSetDescriptorHeaps（30）、pfnSetComputeRootSignature（31）、
 * pfnSetGraphicsRootSignature（32）、pfnSetComputeRootDescriptorTable（33）、
 * pfnSetGraphicsRootDescriptorTable（34）、pfnSetComputeRoot32BitConstant（35）、
 * pfnSetGraphicsRoot32BitConstant（36）、pfnSetComputeRoot32BitConstants（37）、
 * pfnSetGraphicsRoot32BitConstants（38）、pfnSetComputeRootConstantBufferView
 * （39）、pfnSetGraphicsRootConstantBufferView（40）、
 * pfnSetComputeRootShaderResourceView（41）、
 * pfnSetGraphicsRootShaderResourceView（42）、
 * pfnSetComputeRootUnorderedAccessView（43）、
 * pfnSetGraphicsRootUnorderedAccessView（44）、pfnSOSetTargets（47）、
 * pfnOMSetRenderTargets（48）、
 * pfnSetMarker（49）、
 * pfnClearRootArguments（50）、pfnAtomicCopyBufferRegion（51）、
 * pfnSetProtectedResourceSession（55）、pfnWriteBufferImmediate（56）、
 * 三个加速结构入口 pfnBuildRaytracingAccelerationStructure（60）、
 * pfnEmitRaytracingAccelerationStructurePostbuildInfo（61）与
 * pfnCopyRaytracingAccelerationStructure（62）与 pfnBarrier（68）。
 * 池与录制器对象、建拆与复位在 d3d12_cmd_pool.c；列表对象、
 * 复位、关闭、录制入口与计算根参数九项、
 * 图形根参数七项在 d3d12_cmd_list.c；设渲染目标与两种清除在 d3d12_cmd_rt.c；
 * 谓词在 d3d12_cmd_predicate.c；
 * 输入装配三项、动态状态八项与两类绘制在 d3d12_cmd_draw.c；派发在
 * d3d12_cmd_dispatch.c；纹理拷贝在 d3d12_cmd_tcopy.c；块拷贝在
 * d3d12_cmd_tile_copy.c；解析在
 * d3d12_cmd_resolve.c；缓冲拷贝与立即写入四项在 d3d12_cmd_copy.c；缓冲与全局
 * 屏障在 d3d12_cmd_barrier.c；增强屏障在 d3d12_cmd_ebar.c；缓冲
 * UAV 清除两项在 d3d12_cmd_clear.c；流输出的设目标在 d3d12_cmd_so.c；
 * 加速结构的三项入参记录在 d3d12_cmd_rtas.c；光线追踪的两个命令项在
 * d3d12_cmd_rays.c。命令列表
 * 表的查询三项（下标 20～22）在 d3d12_cmd_query.c，由本区一并填表。
 *
 * 0109 设备核心表的下标 29～32、36～38 与 92～95，0108 命令列表表的下标 0～15、
 * 17、23、24、25～28、29～44、45～48、49～51、54～57、60～64、67、68、70～72
 * （d3d12_ddi_members.h）由本区写入；本区不覆盖的项保持 d3d12_ddi_stubs_* 填的桩。
 * 一次填表只有一张表非空：两个分支各判各的。
 */

#include "d3d12_ddi_areas.h"

#include "d3d12_cmd_barrier.h"
#include "d3d12_cmd_bundle.h"
#include "d3d12_cmd_clear.h"
#include "d3d12_cmd_copy.h"
#include "d3d12_cmd_dispatch.h"
#include "d3d12_cmd_draw.h"
#include "d3d12_cmd_ebar.h"
#include "d3d12_cmd_list.h"
#include "d3d12_cmd_pool.h"
#include "d3d12_cmd_predicate.h"
#include "d3d12_cmd_rays.h"
#include "d3d12_cmd_resolve.h"
#include "d3d12_cmd_rt.h"
#include "d3d12_cmd_rtas.h"
#include "d3d12_cmd_so.h"
#include "d3d12_cmd_tcopy.h"
#include "d3d12_cmd_tile_copy.h"

void
d3d12_ddi_area_command_lists(const struct d3d12_ddi_tables *tables)
{
   if (tables->device_core != NULL) {
      tables->device_core->pfnCalcPrivateCommandPoolSize =
         d3d12_cmd_pool_calc_private_size;
      tables->device_core->pfnCreateCommandPool = d3d12_cmd_pool_create;
      tables->device_core->pfnDestroyCommandPool = d3d12_cmd_pool_destroy;
      tables->device_core->pfnResetCommandPool = d3d12_cmd_pool_reset;
      tables->device_core->pfnCalcPrivateCommandRecorderSize =
         d3d12_cmd_recorder_calc_private_size;
      tables->device_core->pfnCreateCommandRecorder = d3d12_cmd_recorder_create;
      tables->device_core->pfnDestroyCommandRecorder =
         d3d12_cmd_recorder_destroy;
      tables->device_core->pfnCommandRecorderSetCommandPoolAsTarget =
         d3d12_cmd_recorder_set_command_pool_as_target;
      tables->device_core->pfnCalcPrivateCommandListSize =
         d3d12_cmd_list_calc_private_size;
      tables->device_core->pfnCreateCommandList = d3d12_cmd_list_create;
      tables->device_core->pfnDestroyCommandList = d3d12_cmd_list_destroy;
   }
   if (tables->command_list != NULL) {
      tables->command_list->pfnCloseCommandList = d3d12_cmd_list_close;
      tables->command_list->pfnResetCommandList = d3d12_cmd_list_reset;
      tables->command_list->pfnDrawInstanced = d3d12_cmd_list_draw_instanced;
      tables->command_list->pfnDrawIndexedInstanced =
         d3d12_cmd_list_draw_indexed_instanced;
      tables->command_list->pfnDispatchMesh = d3d12_cmd_list_dispatch_mesh;
      tables->command_list->pfnDispatch = d3d12_cmd_list_dispatch;
      tables->command_list->pfnClearUnorderedAccessViewUint =
         d3d12_cmd_list_clear_unordered_access_view_uint;
      tables->command_list->pfnClearUnorderedAccessViewFloat =
         d3d12_cmd_list_clear_unordered_access_view_float;
      tables->command_list->pfnClearRenderTargetView =
         d3d12_cmd_list_clear_render_target_view;
      tables->command_list->pfnClearDepthStencilView =
         d3d12_cmd_list_clear_depth_stencil_view;
      tables->command_list->pfnDiscardResource =
         d3d12_cmd_list_discard_resource;
      tables->command_list->pfnCopyTextureRegion =
         d3d12_cmd_list_copy_texture_region;
      tables->command_list->pfnResourceResolveSubresource =
         d3d12_cmd_list_resolve_subresource;
      tables->command_list->pfnExecuteBundle = d3d12_cmd_bundle_execute;
      tables->command_list->pfnResourceResolveSubresourceRegion =
         d3d12_cmd_list_resolve_subresource_region;
      tables->command_list->pfnResourceCopy = d3d12_cmd_list_resource_copy;
      tables->command_list->pfnCopyTiles = d3d12_cmd_list_copy_tiles;
      tables->command_list->pfnCopyBufferRegion =
         d3d12_cmd_list_copy_buffer_region;
      tables->command_list->pfnResourceBarrier =
         d3d12_cmd_list_resource_barrier;
      tables->command_list->pfnSetPredication =
         d3d12_cmd_list_set_predication;
      tables->command_list->pfnIaSetTopology =
         d3d12_cmd_list_ia_set_topology;
      tables->command_list->pfnRsSetViewports =
         d3d12_cmd_list_rs_set_viewports;
      tables->command_list->pfnRsSetScissorRects =
         d3d12_cmd_list_rs_set_scissor_rects;
      tables->command_list->pfnOmSetBlendFactor =
         d3d12_cmd_list_om_set_blend_factor;
      tables->command_list->pfnOMSetDepthBounds =
         d3d12_cmd_list_om_set_depth_bounds;
      tables->command_list->pfnOmSetStencilRef =
         d3d12_cmd_list_om_set_stencil_ref;
      tables->command_list->pfnOmSetFrontAndBackStencilRef =
         d3d12_cmd_list_om_set_front_and_back_stencil_ref;
      tables->command_list->pfnRSSetDepthBias =
         d3d12_cmd_list_rs_set_depth_bias;
      tables->command_list->pfnIASetIndexBufferStripCutValue =
         d3d12_cmd_list_ia_set_index_buffer_strip_cut_value;
      tables->command_list->pfnSetViewInstanceMask =
         d3d12_cmd_list_set_view_instance_mask;
      tables->command_list->pfnIASetIndexBuffer =
         d3d12_cmd_list_ia_set_index_buffer;
      tables->command_list->pfnIASetVertexBuffers =
         d3d12_cmd_list_ia_set_vertex_buffers;
      tables->command_list->pfnSetPipelineState =
         d3d12_cmd_list_set_pipeline_state;
      tables->command_list->pfnSetDescriptorHeaps =
         d3d12_cmd_list_set_descriptor_heaps;
      tables->command_list->pfnSetComputeRootSignature =
         d3d12_cmd_list_set_compute_root_signature;
      tables->command_list->pfnSetGraphicsRootSignature =
         d3d12_cmd_list_set_graphics_root_signature;
      tables->command_list->pfnSetComputeRootDescriptorTable =
         d3d12_cmd_list_set_compute_root_descriptor_table;
      tables->command_list->pfnSetGraphicsRootDescriptorTable =
         d3d12_cmd_list_set_graphics_root_descriptor_table;
      tables->command_list->pfnSetComputeRoot32BitConstant =
         d3d12_cmd_list_set_compute_root_32bit_constant;
      tables->command_list->pfnSetGraphicsRoot32BitConstant =
         d3d12_cmd_list_set_graphics_root_32bit_constant;
      tables->command_list->pfnSetComputeRoot32BitConstants =
         d3d12_cmd_list_set_compute_root_32bit_constants;
      tables->command_list->pfnSetGraphicsRoot32BitConstants =
         d3d12_cmd_list_set_graphics_root_32bit_constants;
      tables->command_list->pfnSetComputeRootConstantBufferView =
         d3d12_cmd_list_set_compute_root_constant_buffer_view;
      tables->command_list->pfnSetGraphicsRootConstantBufferView =
         d3d12_cmd_list_set_graphics_root_constant_buffer_view;
      tables->command_list->pfnSetComputeRootShaderResourceView =
         d3d12_cmd_list_set_compute_root_shader_resource_view;
      tables->command_list->pfnSetGraphicsRootShaderResourceView =
         d3d12_cmd_list_set_graphics_root_shader_resource_view;
      tables->command_list->pfnSetComputeRootUnorderedAccessView =
         d3d12_cmd_list_set_compute_root_unordered_access_view;
      tables->command_list->pfnSetGraphicsRootUnorderedAccessView =
         d3d12_cmd_list_set_graphics_root_unordered_access_view;
      tables->command_list->pfnOMSetRenderTargets =
         d3d12_cmd_list_om_set_render_targets;
      tables->command_list->pfnSOSetTargets =
         d3d12_cmd_list_so_set_targets;
      tables->command_list->pfnSetMarker = d3d12_cmd_list_set_marker;
      tables->command_list->pfnSetProtectedResourceSession =
         d3d12_cmd_list_set_protected_resource_session;
      tables->command_list->pfnClearRootArguments =
         d3d12_cmd_list_clear_root_arguments;
      tables->command_list->pfnAtomicCopyBufferRegion =
         d3d12_cmd_list_atomic_copy_buffer_region;
      tables->command_list->pfnWriteBufferImmediate =
         d3d12_cmd_list_write_buffer_immediate;
      tables->command_list->pfnBuildRaytracingAccelerationStructure =
         d3d12_cmd_rtas_build;
      tables->command_list->pfnEmitRaytracingAccelerationStructurePostbuildInfo =
         d3d12_cmd_rtas_emit_postbuild_info;
      tables->command_list->pfnCopyRaytracingAccelerationStructure =
         d3d12_cmd_rtas_copy;
      tables->command_list->pfnBarrier = d3d12_cmd_list_barrier;
      tables->command_list->pfnSetPipelineState1 =
         d3d12_cmd_list_set_pipeline_state1;
      tables->command_list->pfnDispatchRays = d3d12_cmd_list_dispatch_rays;
   }
}
