/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-WSI-HDR

/* rk3588gpu-win：从 wsi_common_win32.cpp 拆出来的 HDR 与色彩部分：显示器 HDR 状态
 * 判不出的原因与 HDR 开关日志、格式与色彩空间的日志、格式查询用的 DXGI 工厂、
 * 显示器是否处在 HDR、格式表的行（wsi_win32_surface_format_rows）、HDR10 元数据
 * 的转交（wsi_win32_set_hdr_metadata、wsi_win32_apply_hdr_metadata）。
 *
 * 由 wsi_common_win32.cpp 的格式查询与建链分派调用；合成链与独占链设置色彩空间
 * 时调这里的日志（wsi_win32_d3d11.cpp、wsi_win32_fse.cpp），每帧呈现时调元数据的
 * 转交（wsi_win32_d3d11.cpp），找输出时用格式查询的工厂（wsi_win32_fse.cpp）。
 * 跨文件的声明在 wsi_common_win32_private.h。 */

#include "wsi_common_win32_private.h"

/* 格式表在 wsi_common_win32_color.h 里用整数写 DXGI 的格式与色彩空间，那个头不
 * 引 Windows 头。这里的断言把那几个数值与 SDK 常量绑在一起：SDK 改了数值时在
 * 编译期失败，而不是把错的值交给 DXGI。 */
static_assert(DXGI_FORMAT_B8G8R8A8_UNORM == 87,
              "the color table writes 87 for B8G8R8A8_UNORM");
static_assert(DXGI_FORMAT_R10G10B10A2_UNORM == 24,
              "the color table writes 24 for R10G10B10A2_UNORM");
static_assert(DXGI_FORMAT_R16G16B16A16_FLOAT == 10,
              "the color table writes 10 for R16G16B16A16_FLOAT");
static_assert(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 == 0,
              "the color table writes 0 for RGB_FULL_G22_NONE_P709");
static_assert(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709 == 1,
              "the color table writes 1 for RGB_FULL_G10_NONE_P709");
static_assert(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 == 12,
              "the color table writes 12 for RGB_FULL_G2084_NONE_P2020");
/* 显示器名按 uint16_t 存进去重表：WCHAR 必须是 16 位，长度与 DeviceName 相同 */
static_assert(sizeof(WCHAR) == sizeof(uint16_t),
              "the output name is stored as uint16_t");
static_assert(sizeof(((DXGI_OUTPUT_DESC1 *)0)->DeviceName) ==
                 WSI_WIN32_OUTPUT_NAME_LEN * sizeof(uint16_t),
              "WSI_WIN32_OUTPUT_NAME_LEN matches DXGI_OUTPUT_DESC1.DeviceName");

/* 本地的元数据结构照 DXGI_HDR_METADATA_HDR10 的字段排列，换算函数只填本地结构，
 * 交给 DXGI 之前逐字段抄过去。逐项核对偏移，SDK 改了排列时编译期失败。 */
static_assert(sizeof(struct wsi_win32_hdr10_metadata) ==
              sizeof(DXGI_HDR_METADATA_HDR10),
              "the local HDR10 metadata must have the SDK size");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, red_primary) ==
              offsetof(DXGI_HDR_METADATA_HDR10, RedPrimary),
              "the local HDR10 red primary must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, green_primary) ==
              offsetof(DXGI_HDR_METADATA_HDR10, GreenPrimary),
              "the local HDR10 green primary must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, blue_primary) ==
              offsetof(DXGI_HDR_METADATA_HDR10, BluePrimary),
              "the local HDR10 blue primary must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, white_point) ==
              offsetof(DXGI_HDR_METADATA_HDR10, WhitePoint),
              "the local HDR10 white point must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, max_mastering_luminance) ==
              offsetof(DXGI_HDR_METADATA_HDR10, MaxMasteringLuminance),
              "the local HDR10 max mastering luminance must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, min_mastering_luminance) ==
              offsetof(DXGI_HDR_METADATA_HDR10, MinMasteringLuminance),
              "the local HDR10 min mastering luminance must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata, max_content_light_level) ==
              offsetof(DXGI_HDR_METADATA_HDR10, MaxContentLightLevel),
              "the local HDR10 max content light level must be at the SDK offset");
static_assert(offsetof(struct wsi_win32_hdr10_metadata,
                       max_frame_average_light_level) ==
              offsetof(DXGI_HDR_METADATA_HDR10, MaxFrameAverageLightLevel),
              "the local HDR10 max frame average light level must be at the SDK "
              "offset");

/* 显示器 HDR 状态判不出的原因。每种只写第一次，之后计数，与选路日志同一个
 * 写法。字符串用英文：经 ssh 传回的中文会乱码。 */
enum wsi_win32_hdr_note {
   WSI_WIN32_HDR_NOTE_FACTORY = 0,
   WSI_WIN32_HDR_NOTE_ADAPTER,
   WSI_WIN32_HDR_NOTE_OUTPUT,
   WSI_WIN32_HDR_NOTE_OUTPUT_DESC,
   WSI_WIN32_HDR_NOTE_WINDOW_RECT,
   WSI_WIN32_HDR_NOTE_MEMORY,
   WSI_WIN32_HDR_NOTE_NO_OUTPUT,
   WSI_WIN32_HDR_NOTE_OUTPUT6,
   WSI_WIN32_HDR_NOTE_DESC1,
   WSI_WIN32_HDR_NOTE_COUNT,
};

static const char *
wsi_win32_hdr_note_name(enum wsi_win32_hdr_note note)
{
   switch (note) {
   case WSI_WIN32_HDR_NOTE_FACTORY:
      return "creating the DXGI factory for display queries failed";
   case WSI_WIN32_HDR_NOTE_ADAPTER:
      return "enumerating DXGI adapters failed";
   case WSI_WIN32_HDR_NOTE_OUTPUT:
      return "enumerating the outputs of a DXGI adapter failed";
   case WSI_WIN32_HDR_NOTE_OUTPUT_DESC:
      return "DXGIOutput::GetDesc failed";
   case WSI_WIN32_HDR_NOTE_WINDOW_RECT:
      return "GetWindowRect failed";
   case WSI_WIN32_HDR_NOTE_MEMORY:
      return "running out of memory while collecting DXGI outputs";
   case WSI_WIN32_HDR_NOTE_NO_OUTPUT:
      return "no DXGI output overlaps the window";
   case WSI_WIN32_HDR_NOTE_OUTPUT6:
      return "QueryInterface(IDXGIOutput6) on the output failed";
   case WSI_WIN32_HDR_NOTE_DESC1:
      return "IDXGIOutput6::GetDesc1 failed";
   default:
      return "unknown";
   }
}

static void
wsi_win32_log_hdr_note(enum wsi_win32_hdr_note note, HRESULT hr)
{
   static uint32_t counts[WSI_WIN32_HDR_NOTE_COUNT];

   if (note >= WSI_WIN32_HDR_NOTE_COUNT)
      return;

   const uint32_t n = p_atomic_inc_return(&counts[note]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: surface formats: %s, result 0x%08x; treating the display as "
           "SDR (this reason %u times)\n",
           wsi_win32_hdr_note_name(note), (uint32_t)hr, (unsigned)n);
}

/* 第一次报出 HDR10 与 scRGB 时写一行：显示器名、ColorSpace、BitsPerColor。
 * 上板判读"打开 HDR 后格式表没有新增"时先看这一行在不在、窗口在哪块屏。 */
static void
wsi_win32_log_hdr_on(const DXGI_OUTPUT_DESC1 *desc)
{
   static uint32_t count;

   if (p_atomic_inc_return(&count) != 1)
      return;

   fprintf(stderr,
           "wsi: surface formats: output \"%ls\" has HDR on: ColorSpace %u, "
           "BitsPerColor %u; reporting the HDR10 and scRGB formats\n",
           desc->DeviceName, (unsigned)desc->ColorSpace,
           (unsigned)desc->BitsPerColor);
}

/* 判为 SDR、因此不报 HDR10 与 scRGB 时写一行：所选显示器的名字、ColorSpace、
 * BitsPerColor、窗口与它的交叠面积，以及两者的桌面矩形。上板时据此区分“窗口
 * 不在 HDR 显示器上”与“WSI 读到的色彩空间不是 HDR”。同一组“显示器名、
 * ColorSpace、BitsPerColor”只写第一次；调用方持 color_mutex。 */
static void
wsi_win32_log_hdr_off(struct wsi_win32 *wsi, const DXGI_OUTPUT_DESC1 *desc,
                      const struct wsi_win32_rect *window,
                      const struct wsi_win32_rect *output)
{
   const struct wsi_win32_output_key key = wsi_win32_output_key_make(
      (const uint16_t *)desc->DeviceName, (uint32_t)desc->ColorSpace,
      (uint32_t)desc->BitsPerColor);

   if (!wsi_win32_output_note_should_log(&wsi->sdr_notes, &key))
      return;

   fprintf(stderr,
           "wsi: surface formats: output \"%ls\" is SDR: ColorSpace %u, "
           "BitsPerColor %u, window overlap %lld pixels (window "
           "(%d,%d)-(%d,%d), output (%d,%d)-(%d,%d)); not reporting the "
           "HDR10 and scRGB formats\n",
           desc->DeviceName, (unsigned)desc->ColorSpace,
           (unsigned)desc->BitsPerColor,
           (long long)wsi_win32_rect_intersection(window, output),
           (int)window->left, (int)window->top, (int)window->right,
           (int)window->bottom, (int)output->left, (int)output->top,
           (int)output->right, (int)output->bottom);
}

/* 建链时被拒的三种情形各写一行：格式与色彩空间不在表里、硬件路线失败而这一行
 * 不能走软件路线、选路本身就是软件而这一行不能走软件路线。写明对象（交换链的
 * 格式与色彩空间）、字段与取值；同一原因只写第一次，之后计数。字符串用英文：
 * 经 ssh 传回的中文会乱码。 */
void
wsi_win32_log_color_unknown(const VkSwapchainCreateInfoKHR *create_info)
{
   static uint32_t count;

   const uint32_t n = p_atomic_inc_return(&count);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: swapchain: imageFormat %u with imageColorSpace %u is not a "
           "pair the Win32 backend reports (see "
           "vkGetPhysicalDeviceSurfaceFormatsKHR); vkCreateSwapchainKHR "
           "returns VK_ERROR_INITIALIZATION_FAILED (this reason %u times)\n",
           (unsigned)create_info->imageFormat,
           (unsigned)create_info->imageColorSpace, (unsigned)n);
}

void
wsi_win32_log_color_hw_failed(const VkSwapchainCreateInfoKHR *create_info,
                              const char *step, int32_t step_result)
{
   static uint32_t count;

   const uint32_t n = p_atomic_inc_return(&count);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: swapchain: imageFormat %u with imageColorSpace %u: the "
           "hardware present path failed at %s, result 0x%08x; the software "
           "present path copies rows of 32-bit 8-bit-channel pixels, so this "
           "format would show wrong colors; vkCreateSwapchainKHR returns "
           "VK_ERROR_INITIALIZATION_FAILED (this reason %u times)\n",
           (unsigned)create_info->imageFormat,
           (unsigned)create_info->imageColorSpace, step, (uint32_t)step_result,
           (unsigned)n);
}

void
wsi_win32_log_color_sw_reject(const VkSwapchainCreateInfoKHR *create_info,
                              const struct wsi_win32_present_route *route,
                              int32_t session_id)
{
   static uint32_t count;

   const uint32_t n = p_atomic_inc_return(&count);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: swapchain: imageFormat %u with imageColorSpace %u: the "
           "selected present path is software (reason: %s, session %d) and "
           "the software path copies rows of 32-bit 8-bit-channel pixels, so "
           "this format would show wrong colors; vkCreateSwapchainKHR returns "
           "VK_ERROR_INITIALIZATION_FAILED (this reason %u times)\n",
           (unsigned)create_info->imageFormat,
           (unsigned)create_info->imageColorSpace,
           wsi_win32_present_reason_name(route->reason), session_id,
           (unsigned)n);
}

/* CheckColorSpaceSupport 的结果只作记录（微软文档写明没有报告支持的色彩空间仍
 * 可能设置成功并显示，且支持位按窗口所在的输出判定，合成交换链没有所在的输出），
 * 随后仍然调 SetColorSpace1。调用失败与 PRESENT 位为 0 各写一行，同一原因只写
 * 第一次。 */
void
wsi_win32_log_colorspace_support(int32_t row, HRESULT hr, uint32_t support)
{
   static uint32_t counts[2];

   const bool call_failed = FAILED(hr);
   const uint32_t n = p_atomic_inc_return(&counts[call_failed ? 0 : 1]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   const struct wsi_win32_color_entry *entry =
      &wsi_win32_color_table(NULL)[row];

   fprintf(stderr,
           "wsi: swapchain: CheckColorSpaceSupport for DXGI color space %u "
           "(row %d, imageFormat %u, imageColorSpace %u): %s, result 0x%08x, "
           "support 0x%x; calling SetColorSpace1 anyway (this reason %u "
           "times)\n",
           entry->dxgi_colorspace, (int)row, (unsigned)entry->vk_format,
           (unsigned)entry->vk_colorspace,
           call_failed ? "the call failed" : "the PRESENT bit is not set",
           (uint32_t)hr, (unsigned)support, (unsigned)n);
}

/* 取格式查询用的工厂，调用方须持 color_mutex。IsCurrent 为假时放掉重建。 */
HRESULT
wsi_win32_color_factory_get(struct wsi_win32 *wsi, IDXGIFactory1 **out)
{
   if (wsi->color_factory != NULL && !wsi->color_factory->IsCurrent()) {
      wsi->color_factory->Release();
      wsi->color_factory = NULL;
   }

   if (wsi->color_factory == NULL) {
      IDXGIFactory4 *factory = wsi_win32_shim_dxgi_get_factory(false);
      if (factory == NULL)
         return E_FAIL;

      HRESULT hr = factory->QueryInterface(IID_PPV_ARGS(&wsi->color_factory));
      factory->Release();
      if (FAILED(hr))
         return hr;
   }

   *out = wsi->color_factory;
   return S_OK;
}

/* 窗口所在显示器现在是否开着 HDR。
 *
 * 遍历全部适配器的全部输出，取桌面矩形，按与窗口矩形交叠面积最大的一个选显示
 * 器（不用交换链的 GetContainingOutput：工厂过时后它给的是旧输出），再取
 * IDXGIOutput6::GetDesc1。ColorSpace 为 G2084_NONE_P2020 表示 HDR 打开。
 *
 * 任一步失败当作 SDR：SDR 显示器上把 HDR 格式报给应用会让画面偏暗，少报比多报
 * 安全。失败写一行原因，同一原因只写第一次。读到的色彩空间不是 HDR 时也写一行
 * （显示器名、读数与交叠面积），同一组取值只写第一次。
 *
 * 工厂与枚举都在 color_mutex 内，避免另一个线程重建工厂时这里正在用它。 */
static bool
wsi_win32_output_is_hdr(struct wsi_win32 *wsi, HWND hwnd)
{
   bool hdr = false;
   IDXGIFactory1 *factory = NULL;
   IDXGIOutput6 *output6 = NULL;
   RECT win_rect;
   struct wsi_win32_rect window = { 0, 0, 0, 0 };
   struct wsi_win32_rect *output_rects = NULL;
   IDXGIOutput **outputs = NULL;
   uint32_t output_count = 0;
   uint32_t output_cap = 0;
   int32_t best = -1;
   DXGI_OUTPUT_DESC1 desc1;
   HRESULT hr = S_OK;

   mtx_lock(&wsi->color_mutex);

   hr = wsi_win32_color_factory_get(wsi, &factory);
   if (FAILED(hr)) {
      wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_FACTORY, hr);
      goto out;
   }

   if (!GetWindowRect(hwnd, &win_rect)) {
      wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_WINDOW_RECT,
                             HRESULT_FROM_WIN32(GetLastError()));
      goto out;
   }

   window.left = win_rect.left;
   window.top = win_rect.top;
   window.right = win_rect.right;
   window.bottom = win_rect.bottom;

   for (UINT a = 0;; a++) {
      IDXGIAdapter1 *adapter = NULL;

      hr = factory->EnumAdapters1(a, &adapter);
      if (hr == DXGI_ERROR_NOT_FOUND)
         break;
      if (FAILED(hr)) {
         wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_ADAPTER, hr);
         goto out;
      }

      for (UINT o = 0;; o++) {
         IDXGIOutput *output = NULL;
         DXGI_OUTPUT_DESC desc;

         hr = adapter->EnumOutputs(o, &output);
         if (hr == DXGI_ERROR_NOT_FOUND)
            break;
         if (FAILED(hr)) {
            wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_OUTPUT, hr);
            adapter->Release();
            goto out;
         }

         hr = output->GetDesc(&desc);
         if (FAILED(hr)) {
            wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_OUTPUT_DESC, hr);
            output->Release();
            adapter->Release();
            goto out;
         }

         if (output_count == output_cap) {
            const uint32_t new_cap = output_cap == 0 ? 8 : output_cap * 2;
            struct wsi_win32_rect *new_rects = (struct wsi_win32_rect *)
               realloc(output_rects, new_cap * sizeof(*new_rects));

            if (new_rects == NULL) {
               wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_MEMORY, 0);
               output->Release();
               adapter->Release();
               goto out;
            }
            output_rects = new_rects;

            IDXGIOutput **new_outputs = (IDXGIOutput **)
               realloc(outputs, new_cap * sizeof(*new_outputs));

            if (new_outputs == NULL) {
               wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_MEMORY, 0);
               output->Release();
               adapter->Release();
               goto out;
            }
            outputs = new_outputs;
            output_cap = new_cap;
         }

         output_rects[output_count].left = desc.DesktopCoordinates.left;
         output_rects[output_count].top = desc.DesktopCoordinates.top;
         output_rects[output_count].right = desc.DesktopCoordinates.right;
         output_rects[output_count].bottom = desc.DesktopCoordinates.bottom;
         outputs[output_count] = output;
         output_count++;
      }

      adapter->Release();
   }

   best = wsi_win32_color_pick_output(window, output_rects, output_count);
   if (best < 0) {
      wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_NO_OUTPUT, 0);
      goto out;
   }

   hr = outputs[best]->QueryInterface(IID_PPV_ARGS(&output6));
   if (FAILED(hr)) {
      wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_OUTPUT6, hr);
      goto out;
   }

   hr = output6->GetDesc1(&desc1);
   if (FAILED(hr)) {
      wsi_win32_log_hdr_note(WSI_WIN32_HDR_NOTE_DESC1, hr);
      goto out;
   }

   hdr = wsi_win32_color_output_is_hdr((uint32_t)desc1.ColorSpace);
   if (hdr)
      wsi_win32_log_hdr_on(&desc1);
   else
      wsi_win32_log_hdr_off(wsi, &desc1, &window, &output_rects[best]);

out:
   if (output6 != NULL)
      output6->Release();
   for (uint32_t i = 0; i < output_count; i++)
      outputs[i]->Release();
   free(output_rects);
   free(outputs);
   mtx_unlock(&wsi->color_mutex);

   return hdr;
}

/* 按格式表列出该表面此刻要报的行号，返回个数。force_bgra8_unorm_first 只把前
 * 两行 8 位 SDR 格式换次序，其余行的次序不变。 */
uint32_t
wsi_win32_surface_format_rows(struct wsi_win32 *wsi, HWND hwnd, int32_t *rows)
{
   VK_FROM_HANDLE(vk_physical_device, pdevice, wsi->physical_device);
   const bool hw = wsi_win32_hw_expected(wsi);
   const bool has_colorspace_ext =
      pdevice->instance->enabled_extensions.EXT_swapchain_colorspace;
   /* HDR 行要前面三样都成立；不成立时连显示器都不查，避免为一次格式查询枚举
    * 全部输出。 */
   const bool hdr = hw && has_colorspace_ext && wsi_win32_output_is_hdr(wsi, hwnd);

   const uint32_t count = wsi_win32_color_filter(hw, has_colorspace_ext, hdr,
                                                 rows, WSI_WIN32_COLOR_ROWS);

   if (wsi->wsi->force_bgra8_unorm_first && count >= 2) {
      rows[0] = 1;
      rows[1] = 0;
   }

   return count;
}

/* HDR 元数据没有交给 DXGI 的两类原因各写一行：这一行不是 HDR10（存而不交）、
 * 建链时没有查格式表（dozen 的 DXGI 路线）。两类各有一个计数，同一原因只写第
 * 一次，之后计数；字符串用英文。 */
static void
wsi_win32_log_hdr_metadata_row(const struct wsi_win32_swapchain *chain)
{
   static uint32_t counts[2];

   const bool table_row = chain->color_row >= 0;
   const uint32_t n = p_atomic_inc_return(&counts[table_row ? 0 : 1]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   if (table_row) {
      const struct wsi_win32_color_entry *entry =
         &wsi_win32_color_table(NULL)[chain->color_row];

      fprintf(stderr,
              "wsi: present: HDR metadata for swapchain %p is stored but not "
              "sent to DXGI: color row %d (imageFormat %u, imageColorSpace "
              "%u) is not the HDR10 row; only A2B10G10R10 with "
              "HDR10_ST2084_EXT forwards metadata (this reason %u times)\n",
              (const void *)chain, (int)chain->color_row,
              (unsigned)entry->vk_format, (unsigned)entry->vk_colorspace,
              (unsigned)n);
   } else {
      fprintf(stderr,
              "wsi: present: HDR metadata for swapchain %p is stored but not "
              "sent to DXGI: the swapchain was built without the Win32 format "
              "table (the D3D12 queue route) (this reason %u times)\n",
              (const void *)chain, (unsigned)n);
   }
}

/* 取不到 IDXGISwapChain4 与 SetHDRMetaData 失败各写一行，两类各有一个计数。 */
enum wsi_win32_hdr_metadata_fail {
   WSI_WIN32_HDR_METADATA_FAIL_QUERY = 0,
   WSI_WIN32_HDR_METADATA_FAIL_SET,
   WSI_WIN32_HDR_METADATA_FAIL_COUNT,
};

static void
wsi_win32_log_hdr_metadata_fail(enum wsi_win32_hdr_metadata_fail fail,
                                const struct wsi_win32_swapchain *chain,
                                HRESULT hr)
{
   static uint32_t counts[WSI_WIN32_HDR_METADATA_FAIL_COUNT];
   static const char *const step[WSI_WIN32_HDR_METADATA_FAIL_COUNT] = {
      "QueryInterface(IDXGISwapChain4)",
      "SetHDRMetaData",
   };

   if (fail >= WSI_WIN32_HDR_METADATA_FAIL_COUNT)
      return;

   const uint32_t n = p_atomic_inc_return(&counts[fail]);
   if (n != 1 && n != 10 && (n % 100) != 0)
      return;

   fprintf(stderr,
           "wsi: present: HDR metadata for swapchain %p was not set: %s, "
           "result 0x%08x; the frame is presented without it (this reason %u "
           "times)\n",
           (const void *)chain, step[fail], (uint32_t)hr, (unsigned)n);
}

/* vkSetHdrMetadataEXT 的链级回调：只存副本并置脏。换算与转交在
 * wsi_win32_queue_present_d3d11 里做（规范：元数据在下一次 vkQueuePresentKHR
 * 时生效）。外部同步按规范由应用负责，这里不加锁。 */
void
wsi_win32_set_hdr_metadata(struct wsi_swapchain *drv_chain,
                           const VkHdrMetadataEXT *metadata)
{
   struct wsi_win32_swapchain *chain = (struct wsi_win32_swapchain *)drv_chain;

   chain->hdr_metadata = *metadata;
   chain->hdr_metadata_dirty = true;
}

/* 把这一份元数据交给 DXGI：只在 HDR10 那一行转交，其余行存而不交（DXGI 的
 * HDR10 元数据只对 ST2084 有意义，wsi_common_display.c 也只在 ST2084 时填）。
 * 取不到 IDXGISwapChain4 或调用失败时写一行，不影响这一帧的呈现；调用方事先
 * 已清掉 dirty，失败不重试。调用方持即时上下文的锁。 */
void
wsi_win32_apply_hdr_metadata(struct wsi_win32_swapchain *chain)
{
   if (chain->color_row < 0 ||
       !wsi_win32_color_metadata_ok(chain->color_row)) {
      wsi_win32_log_hdr_metadata_row(chain);
      return;
   }

   IDXGISwapChain4 *swapchain4 = NULL;
   HRESULT hr = chain->dxgi11->QueryInterface(IID_PPV_ARGS(&swapchain4));
   if (FAILED(hr) || swapchain4 == NULL) {
      wsi_win32_log_hdr_metadata_fail(WSI_WIN32_HDR_METADATA_FAIL_QUERY, chain,
                                      hr);
      return;
   }

   const struct wsi_win32_hdr10_metadata local =
      wsi_win32_hdr10_metadata(&chain->hdr_metadata);
   DXGI_HDR_METADATA_HDR10 dxgi_metadata = {};

   dxgi_metadata.RedPrimary[0] = local.red_primary[0];
   dxgi_metadata.RedPrimary[1] = local.red_primary[1];
   dxgi_metadata.GreenPrimary[0] = local.green_primary[0];
   dxgi_metadata.GreenPrimary[1] = local.green_primary[1];
   dxgi_metadata.BluePrimary[0] = local.blue_primary[0];
   dxgi_metadata.BluePrimary[1] = local.blue_primary[1];
   dxgi_metadata.WhitePoint[0] = local.white_point[0];
   dxgi_metadata.WhitePoint[1] = local.white_point[1];
   dxgi_metadata.MaxMasteringLuminance = local.max_mastering_luminance;
   dxgi_metadata.MinMasteringLuminance = local.min_mastering_luminance;
   dxgi_metadata.MaxContentLightLevel = local.max_content_light_level;
   dxgi_metadata.MaxFrameAverageLightLevel = local.max_frame_average_light_level;

   hr = swapchain4->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10,
                                   sizeof(dxgi_metadata), &dxgi_metadata);
   if (FAILED(hr))
      wsi_win32_log_hdr_metadata_fail(WSI_WIN32_HDR_METADATA_FAIL_SET, chain, hr);

   swapchain4->Release();
}
