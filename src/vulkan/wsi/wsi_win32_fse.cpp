/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-WSI-FSE

/* rk3588gpu-win：从 wsi_common_win32.cpp 拆出来的全屏独占部分：找输出、能力判定、
 * 全屏独占的日志、退休窗口链、建独占用的窗口交换链
 * （wsi_win32_create_window_swapchain），以及 vkAcquireFullScreenExclusiveModeEXT、
 * vkReleaseFullScreenExclusiveModeEXT 两个入口。
 *
 * 由 wsi_common_win32.cpp 的表面能力查询、建链分派与链的销毁调用；每帧呈现前的
 * 独占判定在 wsi_win32_d3d11.cpp，它调这里的日志。跨文件的声明在
 * wsi_common_win32_private.h。
 *
 * 画面：独占链用 CreateSwapChainForHwnd 建在应用自己的窗口上。WSI 不建窗口、
 * 不自己画内容，屏上画面由应用决定，见 docs/testing/display-safety.md。 */

#include "wsi_common_win32_private.h"

/* 在本适配器的输出里找 DXGI_OUTPUT_DESC::Monitor 等于 monitor 的那个。用格式查询
 * 用的 DXGI 工厂（IsCurrent 为假时由它重建），按物理设备报的 LUID 找适配器。
 * 找到时 out_output 非空就交一份引用给调用方，out_rect 非空就写该输出的桌面
 * 矩形（口径与 GetWindowRect、wsi_win32_fse_rect 相同）。找不到或任一步失败都
 * 返回 false，调用方按“显示器不属于本适配器”处理。 */
bool
wsi_win32_fse_output_find(struct wsi_win32 *wsi, HMONITOR monitor,
                          IDXGIOutput **out_output,
                          struct wsi_win32_fse_rect *out_rect)
{
   if (monitor == NULL)
      return false;

   LUID luid = { 0 };
   if (!wsi_win32_device_luid(wsi->physical_device, &luid))
      return false;

   bool found = false;
   IDXGIFactory1 *factory = NULL;

   mtx_lock(&wsi->color_mutex);
   if (SUCCEEDED(wsi_win32_color_factory_get(wsi, &factory))) {
      for (UINT a = 0;; a++) {
         IDXGIAdapter1 *adapter = NULL;

         if (factory->EnumAdapters1(a, &adapter) != S_OK)
            break;

         DXGI_ADAPTER_DESC1 adapter_desc;
         if (FAILED(adapter->GetDesc1(&adapter_desc))) {
            adapter->Release();
            break;
         }

         if (memcmp(&adapter_desc.AdapterLuid, &luid, sizeof(luid)) != 0) {
            adapter->Release();
            continue;
         }

         for (UINT o = 0;; o++) {
            IDXGIOutput *output = NULL;

            if (adapter->EnumOutputs(o, &output) != S_OK)
               break;

            DXGI_OUTPUT_DESC desc;
            if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor) {
               found = true;
               if (out_rect != NULL) {
                  out_rect->left = desc.DesktopCoordinates.left;
                  out_rect->top = desc.DesktopCoordinates.top;
                  out_rect->right = desc.DesktopCoordinates.right;
                  out_rect->bottom = desc.DesktopCoordinates.bottom;
               }
               if (out_output != NULL)
                  *out_output = output;
               else
                  output->Release();
               break;
            }

            output->Release();
         }

         adapter->Release();
         break;
      }
   }
   mtx_unlock(&wsi->color_mutex);

   return found;
}

/* 全屏独占此刻能不能用：四项交给 wsi_win32_fse_supported。显示器取 pNext 链上的
 * VkSurfaceFullScreenExclusiveWin32InfoEXT::hmonitor，没有时取窗口所在的显示器
 * （缺那个结构是应用的用法错误，驱动不崩溃）。硬件路线不可用、不在用户会话或
 * 找不到显示器时不再枚举输出。 */
bool
wsi_win32_fse_supported_for(struct wsi_win32 *wsi, HWND hwnd,
                            const VkSurfaceFullScreenExclusiveWin32InfoEXT *win32_info)
{
   const bool hw_ok = wsi_win32_hw_expected(wsi);
   const bool session_ok = wsi_win32_session_id() > 0;
   HMONITOR monitor = win32_info != NULL ? win32_info->hmonitor : NULL;

   if (monitor == NULL)
      monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);

   if (!hw_ok || !session_ok || monitor == NULL)
      return false;

   return wsi_win32_fse_supported(hw_ok, session_ok, true,
                                  wsi_win32_fse_output_find(wsi, monitor, NULL,
                                                            NULL));
}

static const char *const wsi_win32_fse_what[WSI_WIN32_FSE_NOTE_COUNT] = {
   "the swapchain is a window swapchain for exclusive full-screen",
   "the swapchain is a composition swapchain",
   "no monitor: the Win32Info is missing and the window has none",
   "the hardware present route is not available",
   "the monitor has no DXGI output on this adapter",
   "the image extent differs from the monitor rectangle",
   "building the window swapchain failed",
   "the window already has a window swapchain and oldSwapchain is "
   "VK_NULL_HANDLE",
   "oldSwapchain is not the window swapchain of this surface",
   "the swapchain is not an application controlled window swapchain",
   "the swapchain is retired or has no DXGI swapchain",
   "the window of the swapchain is gone",
   "the swapchain device is lost",
   "the swapchain already holds exclusive full-screen",
   "the monitor has no DXGI output on this adapter",
   "acquire full-screen exclusive mode",
   "acquire full-screen exclusive mode",
   "the acquire failed and the rollback to windowed succeeded",
   "the acquire failed and the rollback to windowed failed",
   "the swapchain is not an application controlled window swapchain",
   "the swapchain is retired or has no DXGI swapchain",
   "the swapchain does not hold exclusive full-screen",
   "SetFullscreenState(FALSE) failed, the swapchain is still treated as "
   "full-screen",
   "SetFullscreenState(FALSE) succeeded but ResizeBuffers failed, the "
   "swapchain is windowed",
   "release full-screen exclusive mode",
   "the swapchain does not hold exclusive full-screen",
   "present lost full-screen exclusive mode before Present1",
   "present lost full-screen exclusive mode after Present1",
   "take over the window swapchain of the old swapchain",
   "GetFullscreenState failed, treating the swapchain as still full-screen",
   "GetFullscreenState failed at destroy, treating the swapchain as possibly "
   "full-screen",
   "SetFullscreenState(FALSE) failed at destroy, the swapchain may still be "
   "full-screen",
};

static uint32_t wsi_win32_fse_counts[WSI_WIN32_FSE_NOTE_COUNT];

/* 这一次出现要不要写一行。返回值是要写的那一行的次数，0 表示不写。 */
static uint32_t
wsi_win32_fse_mark(enum wsi_win32_fse_note note)
{
   if ((unsigned)note >= WSI_WIN32_FSE_NOTE_COUNT)
      return 0;

   const uint32_t n = p_atomic_inc_return(&wsi_win32_fse_counts[note]);
   return n == 1 || n == 10 || (n % 100) == 0 ? n : 0;
}

/* 窗口是否在前台、有无键盘焦点。前台用 GetForegroundWindow 比窗口句柄；键盘焦点
 * 按窗口所在线程的 GUITHREADINFO::hwndFocus 取（GetFocus 只对调用线程自己的消息
 * 队列有效，跨线程取不到）。取不到时写 unknown，不让日志本身失败。 */
static void
wsi_win32_fse_focus_words(HWND hwnd, const char **foreground, const char **focus)
{
   GUITHREADINFO info;

   *foreground = "unknown";
   *focus = "unknown";

   if (hwnd == NULL || !IsWindow(hwnd))
      return;

   *foreground = GetForegroundWindow() == hwnd ? "yes" : "no";

   memset(&info, 0, sizeof(info));
   info.cbSize = sizeof(info);
   const DWORD tid = GetWindowThreadProcessId(hwnd, NULL);
   if (tid != 0 && GetGUIThreadInfo(tid, &info))
      *focus = info.hwndFocus == hwnd ? "yes" : "no";
}

static void
wsi_win32_log_fse_line(enum wsi_win32_fse_note note,
                       const struct wsi_win32_swapchain *chain,
                       const char *step, int32_t hr, const char *detail,
                       VkResult result, uint32_t n)
{
   const bool has_detail = detail != NULL && detail[0] != '\0';

   fprintf(stderr,
           "wsi: swapchain %p full screen exclusive: %s, step %s, hwnd %p, "
           "monitor %p, HRESULT 0x%08x, VkResult %d%s%s "
           "(this reason %u times)\n",
           (const void *)chain, wsi_win32_fse_what[note],
           step != NULL ? step : "no step",
           (void *)(chain != NULL ?
                       (chain->wnd != NULL ? chain->wnd :
                        (chain->surface != NULL ? chain->surface->base.hwnd :
                         NULL)) : NULL),
           (void *)(chain != NULL ? chain->fse_monitor : NULL),
           (uint32_t)hr, (int)result,
           has_detail ? ", " : "", has_detail ? detail : "",
           (unsigned)n);
}

void
wsi_win32_log_fse(enum wsi_win32_fse_note note,
                  const struct wsi_win32_swapchain *chain, const char *step,
                  int32_t hr, const char *detail, VkResult result)
{
   const uint32_t n = wsi_win32_fse_mark(note);

   if (n != 0)
      wsi_win32_log_fse_line(note, chain, step, hr, detail, result, n);
}

/* 取得与放掉的日志：补上两步的返回码与窗口是否前台、有无键盘焦点。没有键盘焦点
 * 或窗口被遮挡时 SetFullscreenState 返回 NOT_CURRENTLY_AVAILABLE，靠这两项才能
 * 判出是哪个条件。steps_run 为假表示还没走到这两步，返回码写 not called。 */
static void
wsi_win32_log_fse_steps(enum wsi_win32_fse_note note,
                        const struct wsi_win32_swapchain *chain,
                        const char *step, const char *extra, bool steps_run,
                        int32_t hr_set, int32_t hr_resize, VkResult result)
{
   char detail[320];
   const char *foreground;
   const char *focus;

   const uint32_t n = wsi_win32_fse_mark(note);
   if (n == 0)
      return;

   wsi_win32_fse_focus_words(wsi_win32_chain_hwnd(chain), &foreground, &focus);

   char steps[224];
   if (steps_run)
      snprintf(steps, sizeof steps,
               "SetFullscreenState 0x%08x, ResizeBuffers 0x%08x",
               (uint32_t)hr_set, (uint32_t)hr_resize);
   else
      snprintf(steps, sizeof steps,
               "SetFullscreenState not called, ResizeBuffers not called");

   snprintf(detail, sizeof detail, "%s, foreground %s, keyboard focus %s%s%s",
            steps, foreground, focus,
            extra != NULL && extra[0] != '\0' ? ", " : "",
            extra != NULL && extra[0] != '\0' ? extra : "");

   wsi_win32_log_fse_line(note, chain, step, hr_set, detail, result, n);
}

/* 让一条窗口链退休：退出独占、放掉 DXGI 交换链，再在自己的即时上下文上
 * ClearState 加 Flush（翻转模型链释放之后必须强制销毁，否则下一次在同一
 * 窗口上建链会失败）。释放放在上下文清除之前，Flush 把延迟销毁推完。被接管的
 * 链没有这两样，按空跳过；退休之后它的取图像与呈现按 OUT_OF_DATE 返回。 */
void
wsi_win32_fse_retire_window_chain(struct wsi_win32_swapchain *chain)
{
   if (chain == NULL || chain->fse_retired)
      return;

   IDXGISwapChain3 *dxgi;

   mtx_lock(&chain->fse_mutex);
   mtx_lock(&chain->present_progress_mutex);
   dxgi = chain->dxgi11;
   chain->dxgi11 = NULL;
   chain->fse_acquired = false;
   chain->fse_retired = true;
   if (chain->status == VK_SUCCESS)
      chain->status = VK_ERROR_OUT_OF_DATE_KHR;
   mtx_unlock(&chain->present_progress_mutex);

   if (dxgi != NULL) {
      /* 全屏状态下不得释放交换链：先退出全屏，再放掉 DXGI 对象 */
      dxgi->SetFullscreenState(FALSE, NULL);
      dxgi->Release();

      /* 翻转模型链释放之后必须强制销毁，否则下一次在同一窗口上建链会失败。
       * 释放在前、Flush 在后，把延迟销毁推完。 */
      if (chain->ctx != NULL && chain->ctx->context != NULL) {
         chain->ctx->context->ClearState();
         chain->ctx->context->Flush();
      }
   }

   mtx_unlock(&chain->fse_mutex);
}

/* 建应用控制的独占链：窗口交换链（CreateSwapChainForHwnd）。
 *
 * 这条链换用自己的一份 D3D11 设备与即时上下文：全屏切换与 ResizeBuffers 会等
 * 窗口的消息线程，不能与设备级共用那份即时上下文（共用时其它链的拷贝会
 * 跟着停）。私有上下文打开 ID3D11Multithread::SetMultithreadProtected，锁在
 * D3D11 运行时内部；取不到这个接口或设置失败时建链失败（停止条件）。
 *
 * 新建链、接管旧链两种。接管时 DXGI 交换链与私有的即时上下文从旧链移过来，
 * 旧链状态记 OUT_OF_DATE；随后 ResizeBuffers 成新链的尺寸、格式与缓冲数。其余
 * 情况按 FLIP_DISCARD、RENDER_TARGET_OUTPUT、STRETCH、缓冲数
 * MAX2(minImageCount, 2)、Flags 0、没有全屏描述建链。
 *
 * 之后按格式表设置色彩空间（与合成链同一做法），再用交换链 GetParent 取的工厂
 * 调 MakeWindowAssociation(NO_WINDOW_CHANGES | NO_ALT_ENTER)：独占只由 Vulkan
 * 入口控制，DXGI 自己响应 Alt+Enter 会绕过它。任一步失败返回那一步的 HRESULT，
 * 调用方不退回软件路线。 */
int32_t
wsi_win32_create_window_swapchain(
   struct wsi_win32 *wsi, const VkSwapchainCreateInfoKHR *create_info,
   struct wsi_win32_swapchain *chain, struct wsi_win32_swapchain *old,
   bool takeover, const char **failed_step)
{
   const struct wsi_win32_color_entry *entries = wsi_win32_color_table(NULL);
   const DXGI_FORMAT format = chain->color_row >= 0 ?
      (DXGI_FORMAT)entries[chain->color_row].dxgi_format :
      DXGI_FORMAT_B8G8R8A8_UNORM;
   const uint32_t buffers = MAX2(create_info->minImageCount, 2);

   chain->fse_buffer_count = buffers;
   chain->fse_format = (int32_t)format;

   if (!takeover) {
      /* 私有上下文：同一适配器上另建一个 D3D11 设备 */
      LUID luid = { 0 };
      IDXGIAdapter1 *adapter = NULL;

      if (wsi->dxgi.factory == NULL ||
          !wsi_win32_device_luid(wsi->physical_device, &luid)) {
         *failed_step = "looking up the DXGI adapter for the private context";
         return (int32_t)DXGI_ERROR_NOT_FOUND;
      }

      HRESULT hr = wsi_win32_find_adapter(wsi->dxgi.factory, &luid, &adapter);
      if (FAILED(hr)) {
         *failed_step = "finding the DXGI adapter by LUID";
         return (int32_t)hr;
      }

      bool is_warp = false;
      hr = wsi_win32_ctx_create(wsi, adapter, NULL, &chain->ctx, &is_warp);
      adapter->Release();
      if (FAILED(hr)) {
         *failed_step = "creating the private D3D11 device";
         chain->ctx = NULL;
         return (int32_t)hr;
      }

      if (is_warp) {
         wsi_win32_ctx_unref(chain->ctx);
         chain->ctx = NULL;
         *failed_step = "the private D3D11 device is WARP";
         return (int32_t)E_FAIL;
      }

      ID3D11Multithread *multithread = NULL;
      hr = chain->ctx->device->QueryInterface(IID_PPV_ARGS(&multithread));
      if (SUCCEEDED(hr) && multithread == NULL)
         hr = E_POINTER;
      if (SUCCEEDED(hr))
         hr = multithread->SetMultithreadProtected(TRUE);
      if (multithread != NULL)
         multithread->Release();

      if (FAILED(hr)) {
         wsi_win32_ctx_unref(chain->ctx);
         chain->ctx = NULL;
         *failed_step = "ID3D11Multithread::SetMultithreadProtected";
         return (int32_t)hr;
      }

      chain->ctx->protected_mt = true;
   }

   if (takeover) {
      /* 旧链的状态与 DXGI 对象一起在它自己的两把锁里改：呈现线程可能在取帧
       * 统计，等待线程可能正在判定。 */
      mtx_lock(&old->fse_mutex);
      mtx_lock(&old->present_progress_mutex);
      chain->dxgi11 = old->dxgi11;
      old->dxgi11 = NULL;
      chain->ctx = old->ctx;
      old->ctx = NULL;
      chain->fse_acquired = true;
      old->fse_acquired = false;
      old->fse_retired = true;
      old->status = VK_ERROR_OUT_OF_DATE_KHR;
      mtx_unlock(&old->present_progress_mutex);
      mtx_unlock(&old->fse_mutex);

      HRESULT hr = chain->dxgi11->ResizeBuffers(
         buffers, create_info->imageExtent.width,
         create_info->imageExtent.height, format, 0);
      if (FAILED(hr)) {
         *failed_step = "ResizeBuffers on the taken over window swapchain";
         return (int32_t)hr;
      }

      wsi_win32_log_fse(WSI_WIN32_FSE_NOTE_TAKEOVER, chain,
                        "the old window swapchain moved its DXGI swapchain and "
                        "context", (int32_t)S_OK,
                        "the new swapchain holds the exclusive full-screen of the "
                        "old one", VK_SUCCESS);
   } else {
      const DXGI_SWAP_CHAIN_DESC1 desc = {
         create_info->imageExtent.width,
         create_info->imageExtent.height,
         format,
         FALSE,                             /* Stereo */
         { 1, 0 },                          /* SampleDesc */
         DXGI_USAGE_RENDER_TARGET_OUTPUT,   /* 每帧 CopyResource 进后备缓冲 */
         /* flip 模型至少要 2 个缓冲；Vulkan 侧的图像数不必与它相同 */
         buffers,
         DXGI_SCALING_STRETCH,
         DXGI_SWAP_EFFECT_FLIP_DISCARD,
         /* 窗口交换链的 AlphaMode 必须是 UNSPECIFIED（合成链才按 compositeAlpha
          * 映射）；独占时由系统控制显示，不经 dwm 合成 */
         DXGI_ALPHA_MODE_UNSPECIFIED,
         0,
      };

      IDXGISwapChain1 *swapchain1 = NULL;
      HRESULT hr = wsi->dxgi.factory->CreateSwapChainForHwnd(
         (IUnknown *)chain->ctx->device, wsi_win32_chain_hwnd(chain),
         &desc, NULL, NULL, &swapchain1);
      if (FAILED(hr)) {
         *failed_step = "CreateSwapChainForHwnd";
         return (int32_t)hr;
      }

      hr = swapchain1->QueryInterface(IID_PPV_ARGS(&chain->dxgi11));
      swapchain1->Release();
      if (FAILED(hr) || chain->dxgi11 == NULL) {
         if (SUCCEEDED(hr))
            hr = E_POINTER;
         *failed_step = "QueryInterface for IDXGISwapChain3";
         return (int32_t)hr;
      }

      chain->fse_acquired = false;
   }

   if (chain->color_row >= 0 && wsi_win32_color_needs_set(chain->color_row)) {
      const DXGI_COLOR_SPACE_TYPE colorspace =
         (DXGI_COLOR_SPACE_TYPE)entries[chain->color_row].dxgi_colorspace;

      /* 支持位只记录，不作建链成败的依据（与合成链同一做法） */
      UINT support = 0;
      HRESULT support_hr = chain->dxgi11->CheckColorSpaceSupport(colorspace,
                                                                 &support);
      if (FAILED(support_hr) ||
          (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) == 0)
         wsi_win32_log_colorspace_support(chain->color_row, support_hr, support);

      HRESULT hr = chain->dxgi11->SetColorSpace1(colorspace);
      if (FAILED(hr)) {
         *failed_step = "SetColorSpace1";
         return (int32_t)hr;
      }
   }

   /* 工厂取自交换链的 GetParent：MakeWindowAssociation 必须在与目标
    * HWND 那条交换链关联的工厂上调用 */
   IDXGIFactory *parent_factory = NULL;
   HRESULT hr = chain->dxgi11->GetParent(IID_PPV_ARGS(&parent_factory));
   if (FAILED(hr) || parent_factory == NULL) {
      if (SUCCEEDED(hr))
         hr = E_POINTER;
      *failed_step = "GetParent on the window swapchain";
      return (int32_t)hr;
   }

   hr = parent_factory->MakeWindowAssociation(
      wsi_win32_chain_hwnd(chain),
      DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
   parent_factory->Release();
   if (FAILED(hr)) {
      *failed_step = "MakeWindowAssociation";
      return (int32_t)hr;
   }

   /* 独占链按 DXGI 帧统计完成呈现等待（没有帧延迟等待对象），由 DXGI 限速 */
   chain->pwait_source = WSI_WIN32_PWAIT_SOURCE_FRAME_STATS;
   return (int32_t)S_OK;
}

/* vkAcquireFullScreenExclusiveModeEXT：取得应用控制的独占全屏。
 *
 * 只对 APPLICATION_CONTROLLED 建出来的窗口链有效。取得只持这条链自己的
 * fse_mutex，不持任何跨链的锁：SetFullscreenState 与 ResizeBuffers 都要等窗口
 * 的消息线程，持锁会拖住别的链。切换之前先在这个链的私有上下文上 ClearState，
 * 后备缓冲的直接与间接引用由每帧 Present1 之后放掉，这里没有持着的引用。
 *
 * SetFullscreenState(TRUE, output) 成功之后才 ResizeBuffers（
 * MODE_CHANGE_IN_PROGRESS 还没做完切换，这时不能呈现）。SetFullscreenState(TRUE)
 * 返回 S_OK 或这个成功类状态码时立刻把 fse_acquired 置真，不依赖后面的
 * ResizeBuffers：DXGI 已经进入或正在进入全屏，标志要与实际状态一致（全屏
 * 状态下不得释放交换链）。整体结果不是 VK_SUCCESS 时回滚一次
 * SetFullscreenState(FALSE, NULL)：回滚成功才清标志，回滚失败保留为真，让放掉
 * 与销毁还能再退出一次全屏。结果由 wsi_win32_fse_acquire_result 定：设备移除类
 * 失败时链状态记 VK_ERROR_DEVICE_LOST（这个入口的错误码里没有 DEVICE_LOST）。 */
VKAPI_ATTR VkResult VKAPI_CALL
wsi_AcquireFullScreenExclusiveModeEXT(VkDevice device, VkSwapchainKHR swapchain)
{
   VK_FROM_HANDLE(wsi_swapchain, base, swapchain);
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *)base;

   (void)device;

   enum wsi_win32_fse_note note = WSI_WIN32_FSE_NOTE_ACQUIRE_FAIL;
   const char *step = NULL;
   char detail[192];
   bool steps_run = false;
   bool rollback = false;
   bool acquired_now = false;
   bool set_fullscreen;
   struct wsi_win32_fse_acquire acquired;
   HRESULT hr_rollback = S_OK;
   VkResult result = VK_SUCCESS;
   HRESULT hr_set = S_OK;
   HRESULT hr_resize = S_OK;
   IDXGIOutput *output = NULL;

   detail[0] = '\0';

   if (chain->fse_kind != WSI_WIN32_FSE_CHAIN_WINDOW) {
      wsi_win32_log_fse_steps(
         WSI_WIN32_FSE_NOTE_ACQUIRE_NOT_WINDOW, chain,
         "the swapchain is not an application controlled window swapchain",
         NULL, false, S_OK, S_OK, VK_ERROR_INITIALIZATION_FAILED);
      return VK_ERROR_INITIALIZATION_FAILED;
   }

   mtx_lock(&chain->fse_mutex);

   if (chain->dxgi11 == NULL || chain->fse_retired) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      note = WSI_WIN32_FSE_NOTE_ACQUIRE_RETIRED;
      step = "the swapchain is retired or has no DXGI swapchain";
      snprintf(detail, sizeof detail,
               "dxgi11 %p, fse_retired %s, fse_acquired %s",
               (void *)chain->dxgi11, chain->fse_retired ? "true" : "false",
               chain->fse_acquired ? "true" : "false");
      goto out;
   }

   if (!IsWindow(wsi_win32_chain_hwnd(chain))) {
      result = VK_ERROR_SURFACE_LOST_KHR;
      note = WSI_WIN32_FSE_NOTE_ACQUIRE_WINDOW_GONE;
      step = "the window of the swapchain is gone";
      snprintf(detail, sizeof detail, "window %p is not a window any more",
               (void *)wsi_win32_chain_hwnd(chain));
      goto out;
   }

   if (chain->status == VK_ERROR_DEVICE_LOST) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      note = WSI_WIN32_FSE_NOTE_ACQUIRE_DEVICE_LOST;
      step = "the swapchain device is lost";
      snprintf(detail, sizeof detail, "the chain status is VK_ERROR_DEVICE_LOST");
      goto out;
   }

   if (chain->fse_acquired) {
      /* 规范把重复取得列为有效用法错误；保持现状并按成功返回，不切换两次 */
      note = WSI_WIN32_FSE_NOTE_ACQUIRE_ALREADY;
      step = "the swapchain already holds exclusive full-screen";
      snprintf(detail, sizeof detail, "fse_acquired is true");
      goto out;
   }

   if (!wsi_win32_fse_output_find(chain->wsi, chain->fse_monitor, &output,
                                  NULL)) {
      result = VK_ERROR_INITIALIZATION_FAILED;
      note = WSI_WIN32_FSE_NOTE_ACQUIRE_NO_OUTPUT;
      step = "the monitor has no DXGI output on this adapter";
      snprintf(detail, sizeof detail, "monitor %p has no output of this adapter",
               (void *)chain->fse_monitor);
      goto out;
   }

   /* 切换之前先清掉即时上下文里的状态，保证后备缓冲没有直接被引用的地方。
    * wsi_win32_d3d11.cpp 每帧 Present1 之后立刻放掉后备缓冲的引用，这里没有持着的引用，否则
    * ResizeBuffers 会返回 DXGI_ERROR_INVALID_CALL 并在调试层报
    * ResizeBuffers_UnreleasedReferences。 */
   if (chain->ctx != NULL && chain->ctx->context != NULL)
      chain->ctx->context->ClearState();

   steps_run = true;
   hr_set = (HRESULT)chain->dxgi11->SetFullscreenState(TRUE, output);
   output->Release();

   /* DXGI 已进入全屏或正在进入（成功类状态码）时立刻记下，不等 ResizeBuffers：
    * 后面的步骤失败也必须在销毁与放掉时能退出全屏。 */
   set_fullscreen = (int32_t)hr_set == WSI_WIN32_FSE_S_OK ||
                    (int32_t)hr_set == DXGI_STATUS_MODE_CHANGE_IN_PROGRESS;
   if (set_fullscreen)
      chain->fse_acquired = true;

   if (hr_set == S_OK) {
      hr_resize = (HRESULT)chain->dxgi11->ResizeBuffers(
         chain->fse_buffer_count, chain->extent.width, chain->extent.height,
         (DXGI_FORMAT)chain->fse_format, 0);
   }

   acquired = wsi_win32_fse_acquire_result((int32_t)hr_set, (int32_t)hr_resize);

   result = acquired.result;
   if (acquired.device_lost)
      chain->status = VK_ERROR_DEVICE_LOST;
   note = result == VK_SUCCESS ? WSI_WIN32_FSE_NOTE_ACQUIRE_OK :
      WSI_WIN32_FSE_NOTE_ACQUIRE_FAIL;

   /* 整体失败而 DXGI 已经进入或正在进入全屏：回滚一次，不留在“DXGI 全屏而标志
    * 为真”的状态。回滚成功才清标志；回滚失败保留为真，让放掉与销毁还能再退一次
    * 全屏。 */
   if (result != VK_SUCCESS && set_fullscreen) {
      hr_rollback = (HRESULT)chain->dxgi11->SetFullscreenState(FALSE, NULL);
      if (hr_rollback == S_OK)
         chain->fse_acquired = false;
      rollback = true;
   }

   step = "SetFullscreenState(TRUE) followed by ResizeBuffers";

   /* 第一步没有返回 S_OK 时 ResizeBuffers 没有调，别让 0x00000000 看成 S_OK */
   if (hr_set != S_OK)
      snprintf(detail, sizeof detail,
               "ResizeBuffers was not called because SetFullscreenState did not "
               "return S_OK");

out:
   acquired_now = chain->fse_acquired;

   mtx_unlock(&chain->fse_mutex);

   wsi_win32_log_fse_steps(note, chain, step,
                           detail[0] != '\0' ? detail : NULL, steps_run,
                           (int32_t)hr_set, (int32_t)hr_resize, result);

   if (rollback) {
      char rb[160];

      /* 回滚的那一行与取得的那一行分开写：回滚本身的成功与失败是两种原因 */
      snprintf(rb, sizeof rb,
               "rollback SetFullscreenState(FALSE) 0x%08x, fse_acquired %s",
               (uint32_t)hr_rollback, acquired_now ? "true" : "false");

      wsi_win32_log_fse_steps(
         hr_rollback == S_OK ? WSI_WIN32_FSE_NOTE_ACQUIRE_ROLLBACK_OK :
            WSI_WIN32_FSE_NOTE_ACQUIRE_ROLLBACK_FAIL,
         chain, "roll back to windowed after the acquire failed", rb, true,
         (int32_t)hr_set, (int32_t)hr_resize, result);
   }

   return result;
}

/* vkReleaseFullScreenExclusiveModeEXT：放掉独占全屏。先退出全屏再 ResizeBuffers，
 * 同样只持这条链自己的 fse_mutex，切换之前先 ClearState。只有
 * SetFullscreenState(FALSE, NULL) 返回 S_OK 才清 fse_acquired；失败时保留为真并
 * 写一行：窗口最小化、被遮挡或别的程序在前台时 DXGI 返回 NOT_CURRENTLY_AVAILABLE，
 * 这时全屏并没有退出，标志要与实际状态一致，销毁还能再退一次。窗口已经不在了按
 * VK_ERROR_SURFACE_LOST_KHR 返回；其余失败只写日志并返回 VK_SUCCESS（规范给这个
 * 入口列的错误码里没有 INITIALIZATION_FAILED，见 wsi_common_win32_fse.h）。 */
VKAPI_ATTR VkResult VKAPI_CALL
wsi_ReleaseFullScreenExclusiveModeEXT(VkDevice device, VkSwapchainKHR swapchain)
{
   VK_FROM_HANDLE(wsi_swapchain, base, swapchain);
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *)base;

   (void)device;

   enum wsi_win32_fse_note note = WSI_WIN32_FSE_NOTE_RELEASE_DONE;
   const char *step = NULL;
   char detail[192];
   bool steps_run = false;
   HRESULT hr_set = S_OK;
   HRESULT hr_resize = S_OK;
   bool window_exists;
   VkResult result = VK_SUCCESS;

   detail[0] = '\0';

   if (chain->fse_kind != WSI_WIN32_FSE_CHAIN_WINDOW) {
      wsi_win32_log_fse_steps(
         WSI_WIN32_FSE_NOTE_RELEASE_NOT_WINDOW, chain,
         "the swapchain is not an application controlled window swapchain",
         NULL, false, S_OK, S_OK, VK_SUCCESS);
      return VK_SUCCESS;
   }

   mtx_lock(&chain->fse_mutex);

   window_exists = IsWindow(wsi_win32_chain_hwnd(chain)) != 0;

   if (chain->dxgi11 == NULL || chain->fse_retired) {
      result = window_exists ? VK_SUCCESS : VK_ERROR_SURFACE_LOST_KHR;
      note = WSI_WIN32_FSE_NOTE_RELEASE_RETIRED;
      step = "the swapchain is retired or has no DXGI swapchain";
      snprintf(detail, sizeof detail, "dxgi11 %p, window %p", (void *)chain->dxgi11,
               (void *)wsi_win32_chain_hwnd(chain));
      goto out;
   }

   if (!chain->fse_acquired) {
      note = WSI_WIN32_FSE_NOTE_RELEASE_NOT_ACQUIRED;
      step = "the swapchain does not hold exclusive full-screen";
      snprintf(detail, sizeof detail, "fse_acquired is false");
      goto out;
   }

   if (chain->ctx != NULL && chain->ctx->context != NULL)
      chain->ctx->context->ClearState();

   steps_run = true;
   hr_set = (HRESULT)chain->dxgi11->SetFullscreenState(FALSE, NULL);
   hr_resize = (HRESULT)chain->dxgi11->ResizeBuffers(
      chain->fse_buffer_count, chain->extent.width, chain->extent.height,
      (DXGI_FORMAT)chain->fse_format, 0);

   if (hr_set == S_OK) {
      chain->fse_acquired = false;

      if (hr_resize == S_OK) {
         note = WSI_WIN32_FSE_NOTE_RELEASE_DONE;
         step = "SetFullscreenState(FALSE) followed by ResizeBuffers";
      } else {
         /* 已经退出全屏（前提满足），只是后备缓冲没换成窗口尺寸 */
         note = WSI_WIN32_FSE_NOTE_RELEASE_RESIZE_FAIL_CLEARED;
         step = "SetFullscreenState(FALSE) succeeded but ResizeBuffers failed";
         snprintf(detail, sizeof detail,
                  "the swapchain is windowed, ResizeBuffers will be retried on the "
                  "next acquire");
      }
   } else {
      /* 没有退出全屏：保留标志，让销毁与下一次放掉还能再退一次 */
      note = WSI_WIN32_FSE_NOTE_RELEASE_SET_FAIL_KEPT;
      step = "SetFullscreenState(FALSE) failed";
      snprintf(detail, sizeof detail,
               "the exclusive full-screen is kept, fse_acquired stays true");
   }

   if (wsi_win32_fse_hr_is_device_lost((int32_t)hr_set))
      chain->status = VK_ERROR_DEVICE_LOST;

   result = wsi_win32_fse_release_result((int32_t)hr_set, window_exists);

out:
   mtx_unlock(&chain->fse_mutex);

   wsi_win32_log_fse_steps(note, chain, step,
                           detail[0] != '\0' ? detail : NULL, steps_run,
                           (int32_t)hr_set, (int32_t)hr_resize, result);

   return result;
}
