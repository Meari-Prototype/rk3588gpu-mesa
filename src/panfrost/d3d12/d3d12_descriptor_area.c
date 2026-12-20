/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * descriptors 区的按区填表（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * 装描述符堆的六项、两个描述符拷贝入口、CBV、SRV、UAV、采样器，以及渲染目标
 * 视图与深度模板视图两项。
 *
 * 文档：D12-LOAD-DDI
 */

#include "d3d12_ddi_areas.h"
#include "d3d12_buffer_view.h"
#include "d3d12_descriptor_copy.h"
#include "d3d12_descriptor_heap.h"
#include "d3d12_sampler.h"
#include "d3d12_texture_view.h"

void
d3d12_ddi_area_descriptors(const struct d3d12_ddi_tables *tables)
{
   if (tables == NULL || tables->device_core == NULL)
      return;
   tables->device_core->pfnCalcPrivateDescriptorHeapSize =
      d3d12_descriptor_heap_calc_private_size;
   tables->device_core->pfnCreateDescriptorHeap =
      d3d12_descriptor_heap_create;
   tables->device_core->pfnDestroyDescriptorHeap =
      d3d12_descriptor_heap_destroy;
   tables->device_core->pfnGetDescriptorSizeInBytes =
      d3d12_descriptor_heap_size_in_bytes;
   tables->device_core->pfnGetCPUDescriptorHandleForHeapStart =
      d3d12_descriptor_heap_cpu_start;
   tables->device_core->pfnGetGPUDescriptorHandleForHeapStart =
      d3d12_descriptor_heap_gpu_start;
   tables->device_core->pfnCopyDescriptors = d3d12_descriptor_copy;
   tables->device_core->pfnCopyDescriptorsSimple =
      d3d12_descriptor_copy_simple;
   tables->device_core->pfnCreateConstantBufferView =
      d3d12_constant_buffer_view_create;
   tables->device_core->pfnCreateShaderResourceView =
      d3d12_shader_resource_view_create;
   tables->device_core->pfnCreateUnorderedAccessView =
      d3d12_unordered_access_view_create;
   tables->device_core->pfnCreateSampler = d3d12_sampler_create;
   tables->device_core->pfnCreateRenderTargetView =
      d3d12_render_target_view_create;
   tables->device_core->pfnCreateDepthStencilView =
      d3d12_depth_stencil_view_create;
}
