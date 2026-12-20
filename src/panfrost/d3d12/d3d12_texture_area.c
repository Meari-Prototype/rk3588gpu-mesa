/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * textures 区的按区填表（模块文档 rk3588gpu-win/docs/d3d12/textures/formats/ 与
 * rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * 本区装设备核心表的四个入口：两个格式入口 pfnCheckFormatSupport 与
 * pfnCheckMultisampleQualityLevels（参数判定、后端调用、位换算与族内交集在
 * d3d12_format_support.c），有确定答复的查询 pfnGetMipPacking，以及采样器反馈
 * 的无序访问视图 pfnCreateSamplerFeedbackUnorderedAccessView（入口与描述的填法在
 * d3d12_texture_view.c）。资源入口在 memory 区。
 *
 * pfnGetMipPacking 的原型是 VOID (D3D12DDI_HDEVICE, D3D12DDI_HRESOURCE,
 * _Out_ UINT* pNumPackedMips, _Out_ UINT* pNumTilesForPackedMips)
 * [SDK: um/d3d12umddi.h]，问平铺（保留）资源的打包 mip 级数与每切片
 * 所占的块数 [SDK: direct3d12/ns-d3d12-d3d12_packed_mip_info.md]。保留资源的两
 * 个数取自 d3d12_reserved.c 建出的块号空间；缓冲没有打包级，两个输出写 0。非保留
 * 资源按不支持回答：两个输出写 0，并写一行原因（同一原因只写第一次），行里带
 * 资源的 Width、Height、MipLevels 与 Layout。返回类型是 VOID，两个输出总是写。
 *
 * 填表先由 d3d12_ddi_stubs_* 填满桩，再按 d3d12_ddi_areas.h 列出的次序调用各区；
 * 本区在内存区之后。
 *
 * 文档：D12-TEX-FMT、D12-LOAD-DDI
 */

#include "d3d12_ddi_areas.h"

#include <stdio.h>

#include "d3d12_format_support.h"
#include "d3d12_log.h"
#include "d3d12_resource.h"
#include "d3d12_reserved.h"
#include "d3d12_texture_view.h"

static VOID APIENTRY
d3d12_texture_get_mip_packing(D3D12DDI_HDEVICE hDevice,
                              D3D12DDI_HRESOURCE hTiledResource,
                              UINT *pNumPackedMips,
                              UINT *pNumTilesForPackedMips)
{
   const struct d3d12_resource *resource =
      (const struct d3d12_resource *)hTiledResource.pDrvPrivate;
   const D3D12DDIARG_CREATERESOURCE_0109 *desc =
      (resource != NULL && d3d12_resource_is_created(resource))
         ? d3d12_resource_desc(resource)
         : NULL;
   uint32_t packed_mips = 0u;
   uint32_t packed_tiles = 0u;
   char desc_text[128];

   if (pNumPackedMips != NULL)
      *pNumPackedMips = 0;
   if (pNumTilesForPackedMips != NULL)
      *pNumTilesForPackedMips = 0;

   /* 保留资源：两个数取自建出的块号空间；缓冲没有打包级，如实返回 0。 */
   if (d3d12_reserved_mip_packing(resource, &packed_mips, &packed_tiles)) {
      if (pNumPackedMips != NULL)
         *pNumPackedMips = packed_mips;
      if (pNumTilesForPackedMips != NULL)
         *pNumTilesForPackedMips = packed_tiles;
      d3d12_log_first("pfnGetMipPacking", "reserved",
                      "pfnGetMipPacking: resource %p: reserved resource, "
                      "NumPackedMips=%u NumTilesForPackedMips=%u (per slice)",
                      hTiledResource.pDrvPrivate, packed_mips, packed_tiles);
      return;
   }

   if (desc != NULL) {
      snprintf(desc_text, sizeof(desc_text),
               "Width=%llu Height=%u MipLevels=%u Layout=%u",
               (unsigned long long)desc->Width, (unsigned)desc->Height,
               (unsigned)desc->MipLevels, (unsigned)desc->Layout);
   } else {
      snprintf(desc_text, sizeof(desc_text), "unknown");
   }

   /* 首次写入关键行，后续在详细开关打开时写入详细行，关闭时仅计数。原因写在
    * 行尾：这个资源不是保留资源，平铺的打包信息只对保留资源有意义。 */
   d3d12_log_first("pfnGetMipPacking", "not tiled",
                   "pfnGetMipPacking: device %p resource %p (%s): tiled "
                   "resources are not supported, wrote NumPackedMips=0 "
                   "NumTilesForPackedMips=0; this resource is not a reserved "
                   "resource",
                   hDevice.pDrvPrivate, hTiledResource.pDrvPrivate, desc_text);
}

void
d3d12_ddi_area_textures(const struct d3d12_ddi_tables *tables)
{
   if (!tables->device_core)
      return;
   tables->device_core->pfnCheckFormatSupport = d3d12_format_check_support;
   tables->device_core->pfnCheckMultisampleQualityLevels =
      d3d12_format_check_multisample_quality_levels;
   tables->device_core->pfnGetMipPacking = d3d12_texture_get_mip_packing;
   tables->device_core->pfnCreateSamplerFeedbackUnorderedAccessView =
      d3d12_sampler_feedback_unordered_access_view_create;
}
