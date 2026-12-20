/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 呈现区的按区填表（模块文档 rk3588gpu-win/docs/d3d12/present/dxgi-ddi/ 与
 * rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * 呈现区负责 DXGI 表、设备核心表的 pfnGetPresentPrivateDriverDataSize 与命令列表
 * 表的 pfnBlt、pfnPresent。本文件在 DXGI 1.4 表上装十九项：纯回答的三项（伽马
 * 能力、自定义呈现时长的核对、驻留集修剪），三项资源管理（显示模式、资源优先
 * 级、资源驻留），两个让出与收回入口（pfnOfferResources、pfnReclaimResources），
 * 三个多平面叠加入口（能力查询、组能力、颜色空间核对），以及八个 D3D12 不经过
 * 的入口（写原因回不支持）；1.6.1 表二十项，第 9 槽换成 pfnOfferResources1，收回
 * 多一项 pfnReclaimResources1。设备核心表的私有数据大小与命令列表表的 pfnPresent
 * 也已装上（d3d12_present.c）；命令列表表的 pfnBlt 同样由呈现区装上。
 *
 * DXGI 表按运行时给的表大小只填其中一版：168 字节是 1.4，176 字节是 1.6.1（本驱动
 * 报 0110，见填表入口的 design.md"表大小"）。两版同名且原型相同的项共用一个实现；
 * pfnPresent1 与 1.6.1 表槽 20 的 pfnPresentMultiplaneOverlay1 收的类型不同，各有
 * 一个实现；槽 14 的 pfnPresentMultiplaneOverlay 两版表收同一结构，共用一个实现。
 * 1.5 的指针填表时不设，本区也就不用判它。
 *
 * 十一个区的调用次序见 d3d12_ddi_areas.h；video 区在本区之后调用，本区不依赖
 * 前面各区的结果。
 *
 * 文档：D12-PRES-DXGI
 */

#include "d3d12_ddi_areas.h"

#include "d3d12_dxgi.h"
#include "d3d12_present.h"

void
d3d12_ddi_area_present(const struct d3d12_ddi_tables *tables)
{
   if (tables->device_core != NULL) {
      /* 私有数据大小：内核的翻页呈现不读，返回 0。 */
      tables->device_core->pfnGetPresentPrivateDriverDataSize =
         d3d12_present_private_data_size;
   }
   if (tables->command_list != NULL) {
      /* 翻页呈现：入参是命令列表与命令队列，出参是分配与上下文。 */
      tables->command_list->pfnPresent = d3d12_present_present;
      /* 命令列表 Blt：三条路录进命令缓冲，拒绝经错误回调报运行时。 */
      tables->command_list->pfnBlt = d3d12_present_blt;
   }
   if (tables->dxgi_1_4 != NULL) {
      tables->dxgi_1_4->pfnGetGammaCaps = d3d12_dxgi_get_gamma_caps;
      tables->dxgi_1_4->pfnCheckPresentDurationSupport =
         d3d12_dxgi_check_present_duration_support;
      tables->dxgi_1_4->pfnTrimResidencySet = d3d12_dxgi_trim_residency_set;
      tables->dxgi_1_4->pfnSetDisplayMode = d3d12_dxgi_set_display_mode;
      tables->dxgi_1_4->pfnSetResourcePriority =
         d3d12_dxgi_set_resource_priority;
      tables->dxgi_1_4->pfnQueryResourceResidency =
         d3d12_dxgi_query_resource_residency;
      tables->dxgi_1_4->pfnOfferResources = d3d12_dxgi_offer_resources;
      tables->dxgi_1_4->pfnReclaimResources = d3d12_dxgi_reclaim_resources;
      /* 多平面能力三项：能力查询问内核，组能力用同一次内核查询回答组 0，
       * 颜色空间核对回不支持。叠加呈现仍在不经过的八项里回"不支持"。 */
      tables->dxgi_1_4->pfnGetMultiplaneOverlayCaps =
         d3d12_dxgi_get_multiplane_overlay_caps;
      tables->dxgi_1_4->pfnGetMultiplaneOverlayGroupCaps =
         d3d12_dxgi_get_multiplane_overlay_group_caps;
      tables->dxgi_1_4->pfnCheckMultiplaneOverlayColorSpaceSupport =
         d3d12_dxgi_check_multiplane_overlay_color_space_support;
      /* D3D12 不经过的八项：写原因回"不支持"。1.4 表上 pfnPresent1 与
       * pfnPresentMultiplaneOverlay(1) 收的结构与 1.6.1 的不同，各写一个。 */
      tables->dxgi_1_4->pfnPresent = d3d12_dxgi_present;
      tables->dxgi_1_4->pfnRotateResourceIdentities =
         d3d12_dxgi_rotate_resource_identities;
      tables->dxgi_1_4->pfnBlt = d3d12_dxgi_blt;
      tables->dxgi_1_4->pfnResolveSharedResource =
         d3d12_dxgi_resolve_shared_resource;
      tables->dxgi_1_4->pfnBlt1 = d3d12_dxgi_blt1;
      tables->dxgi_1_4->pfnPresentMultiplaneOverlay =
         d3d12_dxgi_present_multiplane_overlay;
      tables->dxgi_1_4->pfnPresent1 = d3d12_dxgi_present1;
      tables->dxgi_1_4->pfnPresentMultiplaneOverlay1 =
         d3d12_dxgi_present_multiplane_overlay1;
   }
   if (tables->dxgi_1_6_1 != NULL) {
      tables->dxgi_1_6_1->pfnGetGammaCaps = d3d12_dxgi_get_gamma_caps;
      tables->dxgi_1_6_1->pfnCheckPresentDurationSupport =
         d3d12_dxgi_check_present_duration_support;
      tables->dxgi_1_6_1->pfnTrimResidencySet = d3d12_dxgi_trim_residency_set;
      tables->dxgi_1_6_1->pfnSetDisplayMode = d3d12_dxgi_set_display_mode;
      tables->dxgi_1_6_1->pfnSetResourcePriority =
         d3d12_dxgi_set_resource_priority;
      tables->dxgi_1_6_1->pfnQueryResourceResidency =
         d3d12_dxgi_query_resource_residency;
      /* 槽 9 在 1.6.1 是 pfnOfferResources1（多一个 Flags），收回另多一项
       * pfnReclaimResources1（结果按 D3DDDI_RECLAIM_RESULT 写）。 */
      tables->dxgi_1_6_1->pfnOfferResources1 = d3d12_dxgi_offer_resources1;
      tables->dxgi_1_6_1->pfnReclaimResources = d3d12_dxgi_reclaim_resources;
      tables->dxgi_1_6_1->pfnReclaimResources1 = d3d12_dxgi_reclaim_resources1;
      /* 多平面能力三项，与 1.4 表同一批实现。 */
      tables->dxgi_1_6_1->pfnGetMultiplaneOverlayCaps =
         d3d12_dxgi_get_multiplane_overlay_caps;
      tables->dxgi_1_6_1->pfnGetMultiplaneOverlayGroupCaps =
         d3d12_dxgi_get_multiplane_overlay_group_caps;
      tables->dxgi_1_6_1->pfnCheckMultiplaneOverlayColorSpaceSupport =
         d3d12_dxgi_check_multiplane_overlay_color_space_support;
      /* D3D12 不经过的八项，1.6.1 表各自的版本。槽 14 在两版表上都收旧结构，与
       * 1.4 共用一个实现；槽 16 与 20 在 1.6.1 收带旋转提示的结构。 */
      tables->dxgi_1_6_1->pfnPresent = d3d12_dxgi_present;
      tables->dxgi_1_6_1->pfnRotateResourceIdentities =
         d3d12_dxgi_rotate_resource_identities;
      tables->dxgi_1_6_1->pfnBlt = d3d12_dxgi_blt;
      tables->dxgi_1_6_1->pfnResolveSharedResource =
         d3d12_dxgi_resolve_shared_resource;
      tables->dxgi_1_6_1->pfnBlt1 = d3d12_dxgi_blt1;
      tables->dxgi_1_6_1->pfnPresentMultiplaneOverlay =
         d3d12_dxgi_present_multiplane_overlay;
      tables->dxgi_1_6_1->pfnPresent1 = d3d12_dxgi_present1_1_6_1;
      tables->dxgi_1_6_1->pfnPresentMultiplaneOverlay1 =
         d3d12_dxgi_present_multiplane_overlay1_1_6_1;
   }
}
