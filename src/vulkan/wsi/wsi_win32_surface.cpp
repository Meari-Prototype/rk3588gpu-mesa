/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-WSI-SWAP

/* rk3588gpu-win：从 wsi_common_win32.cpp 拆出来的表面与交换链小件：查询时的硬件
 * 路线预判（wsi_win32_hw_expected）、软件路线的两条日志、DComp 目标的绑定与解绑、
 * 逐帧换模式（wsi_win32_set_present_mode），以及
 * vkGetPhysicalDeviceSurfacePresentModes2EXT、vkGetDeviceGroupSurfacePresentModes2EXT
 * 两个入口。
 *
 * 由 wsi_common_win32.cpp 的表面查询、建链、链的销毁与呈现调用；格式查询
 * （wsi_win32_hdr.cpp）与全屏独占的能力判定（wsi_win32_fse.cpp）也调硬件路线预判。
 * 跨文件的声明在 wsi_common_win32_private.h。 */

#include "wsi_common_win32_private.h"

/* 查询格式时预期能不能走硬件呈现路线：设备级建立做过时取选路结果，否则按预判
 * （只看会话号、LUID、导入回调）。查询不建 D3D11 设备，预判用的三样现取，
 * 不写进 wsi。 */
bool
wsi_win32_hw_expected(struct wsi_win32 *wsi)
{
   if (wsi->present_inited)
      return wsi->d3d11.route.path == WSI_WIN32_PRESENT_D3D11;

   LUID luid = { 0 };
   const bool luid_valid = wsi_win32_device_luid(wsi->physical_device, &luid);
   const int32_t session_id = wsi_win32_session_id();
   const bool can_import = wsi->wsi->win32.import_image_memory_d3d11 != NULL;

   return wsi_win32_precheck_present_route(wsi->wsi->sw, session_id, luid_valid,
                                           can_import).reason ==
          WSI_WIN32_REASON_NONE;
}

/* 软件路线的链上请求了 FIFO_LATEST_READY：按 FIFO 呈现。呈现模式表只在硬件
 * 路线可用时报告这一项；建链时硬件路线失败而退回软件路线时，表已经报过它。
 * 同一个进程里按这个原因计次：第一次写完整原因，第 10 次与 100 的倍数次再写
 * 一行带次数，其余次数只计数。 */
void
wsi_win32_log_latest_ready_software(struct wsi_win32_swapchain *chain)
{
   static uint32_t count;

   const uint32_t n = p_atomic_inc_return(&count);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: swapchain %p: FIFO_LATEST_READY requested but the swapchain "
           "uses the software route (the hardware route is not available), "
           "presenting as FIFO (this reason %u times)\n",
           (const void *)chain, (unsigned)n);
}

/* 把交换链绑到窗口：DComp 目标 + 视觉对象。第一次建链时提交一次；之后换链等
 * 新链第一次呈现后再换内容，避免窗口闪白（与 dozen 路径的做法相同）。 */
int32_t
wsi_win32_surface_bind_dcomp(wsi_win32_surface *surface, struct wsi_win32 *wsi,
                             struct wsi_win32_swapchain *chain,
                             IUnknown *content)
{
   HRESULT hr;

   if (!surface->target) {
      hr = wsi->dxgi.dcomp->CreateTargetForHwnd(surface->base.hwnd, false,
                                                &surface->target);
      if (FAILED(hr))
         return (int32_t)hr;
   }

   if (!surface->visual) {
      hr = wsi->dxgi.dcomp->CreateVisual(&surface->visual);
      if (FAILED(hr))
         return (int32_t)hr;

      hr = surface->target->SetRoot(surface->visual);
      if (FAILED(hr))
         return (int32_t)hr;

      hr = surface->visual->SetContent(content);
      if (FAILED(hr))
         return (int32_t)hr;

      hr = wsi->dxgi.dcomp->Commit();
      if (FAILED(hr))
         return (int32_t)hr;

      surface->current_swapchain = chain;
   }

   return S_OK;
}

/* 解除窗口的 DComp 绑定，退回软件路径前必须调：软件路径只 GetDC 加 StretchBlt
 * 画窗口，视觉树还挂着交换链内容时 dwm 合成的仍是那张画面。目标与视觉一起放掉
 * 并置空，下一次硬件路径或 dozen 的 DXGI 路径绑定时由 bind_dcomp 重建。 */
void
wsi_win32_surface_unbind_dcomp(wsi_win32_surface *surface,
                               struct wsi_win32 *wsi)
{
   if (surface->visual) {
      surface->visual->SetContent(NULL);
      wsi->dxgi.dcomp->Commit();
      surface->visual->Release();
      surface->visual = NULL;
   }

   if (surface->target) {
      surface->target->Release();
      surface->target = NULL;
   }

   surface->current_swapchain = NULL;
}

/* 逐帧换模式（VkSwapchainPresentModeInfoKHR）：公共层在
 * MESA_VK_WSI_PRESENT_MODE 未设时对每一帧调它。链上的模式与按模式缓存的值一起
 * 换，呈现时不再自己按模式推 DXGI 的节奏。撕裂能力建链后不能改，换模式不动它。 */
void
wsi_win32_set_present_mode(struct wsi_swapchain *drv_chain,
                           VkPresentModeKHR present_mode)
{
   struct wsi_win32_swapchain *chain =
      (struct wsi_win32_swapchain *)drv_chain;

   /* 软件路线不按 FIFO_LATEST_READY 呈现（这一项只在硬件路线报出）；应用逐帧
    * 换到它时按 FIFO，与建链时退回软件路线的处理相同。 */
   VkPresentModeKHR mode = present_mode;
   if (chain->dxgi11 == NULL && chain->dxgi == NULL &&
       mode == VK_PRESENT_MODE_FIFO_LATEST_READY_KHR) {
      wsi_win32_log_latest_ready_software(chain);
      mode = VK_PRESENT_MODE_FIFO_KHR;
   }

   chain->present = wsi_win32_present_state_switch_mode(chain->present,
                                                        mode);
   chain->base.present_mode = chain->present.present_mode;
}

/* 软件路线的 StretchBlt 失败：写明窗口、窗口 DC、会话号、GDI 的错误码、链的尺寸
 * 与返回给应用的结果。丢帧与表面丢失分开计数，写法与选路日志相同（第 1、10 次
 * 与 100 的倍数次）：会话 0 里每一帧都会丢弃。字符串用英文，经 ssh 传回的中文
 * 会乱码。 */
void
wsi_win32_log_sw_blit_fail(const struct wsi_win32_swapchain *chain,
                           DWORD gdi_error, bool window_exists,
                           const struct wsi_win32_sw_present *present)
{
   static uint32_t counts[2];

   const uint32_t n =
      p_atomic_inc_return(&counts[present->frame_dropped ? 0 : 1]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: present: StretchBlt to the window DC failed: hwnd %p "
           "(exists %d), window DC %p, session %d, GetLastError %lu, "
           "swapchain %ux%u; %s (this reason %u times)\n",
           (void *)chain->wnd, (int)window_exists, (void *)chain->chain_dc,
           chain->wsi->d3d11.session_id, (unsigned long)gdi_error,
           chain->extent.width, chain->extent.height,
           present->frame_dropped ?
              "this session cannot present, the frame is dropped and "
              "vkQueuePresentKHR returns VK_SUCCESS" :
              "vkQueuePresentKHR returns VK_ERROR_SURFACE_LOST_KHR and the "
              "swapchain stays in that state",
           (unsigned)n);
}

/* vkGetPhysicalDeviceSurfacePresentModes2EXT：与 get_present_modes 返回同一组。
 * 输入结构里的 surface 决定平台，其余字段不参与。 */
VKAPI_ATTR VkResult VKAPI_CALL
wsi_GetPhysicalDeviceSurfacePresentModes2EXT(
   VkPhysicalDevice physicalDevice,
   const VkPhysicalDeviceSurfaceInfo2KHR *pSurfaceInfo,
   uint32_t *pPresentModeCount, VkPresentModeKHR *pPresentModes)
{
   VK_FROM_HANDLE(vk_physical_device, device, physicalDevice);
   ICD_FROM_HANDLE(VkIcdSurfaceBase, surface, pSurfaceInfo->surface);
   struct wsi_device *wsi_device = device->wsi_device;
   struct wsi_interface *iface = wsi_device->wsi[surface->platform];

   return iface->get_present_modes(surface, wsi_device, pPresentModeCount,
                                   pPresentModes);
}

/* vkGetDeviceGroupSurfacePresentModes2EXT：只返回 LOCAL，与
 * wsi_GetDeviceGroupSurfacePresentModesKHR 相同。 */
VKAPI_ATTR VkResult VKAPI_CALL
wsi_GetDeviceGroupSurfacePresentModes2EXT(
   VkDevice device,
   const VkPhysicalDeviceSurfaceInfo2KHR *pSurfaceInfo,
   VkDeviceGroupPresentModeFlagsKHR *pModes)
{
   (void)device;
   (void)pSurfaceInfo;

   *pModes = VK_DEVICE_GROUP_PRESENT_MODE_LOCAL_BIT_KHR;
   return VK_SUCCESS;
}
