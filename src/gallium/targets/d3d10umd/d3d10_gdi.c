/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 *
 **************************************************************************/


#include "util/u_debug.h"
#include "target-helpers/inline_debug_helper.h"
#include "llvmpipe/lp_public.h"
#include "softpipe/sp_public.h"
#include "sw/gdi/gdi_sw_winsys.h"

#include "winddk_compat.h"
#include <d3dkmthk.h>

#include "Debug.h"
#include "X3Smoke.h"

#ifdef D3D10UMD_HAVE_PANFROST
/* d3d10_panfrost.c：meson 只在 with_gallium_panfrost and with_panthor_win 时编 */
struct pipe_screen *d3d10_panfrost_create_device_screen(
   void *h_rt_adapter, const void *p_adapter_callbacks, void *h_rt_device,
   const void *p_kt_callbacks, bool open_disk_cache, void **cookie);
void d3d10_panfrost_destroy_device_screen(struct pipe_screen *screen,
                                          void *cookie);
#endif

static HDC
d3d10_gdi_acquire_hdc(void *winsys_drawable_handle) {
   D3DKMT_PRESENT *pPresentInfo = (D3DKMT_PRESENT *)winsys_drawable_handle;

   HWND hWnd = pPresentInfo->hWindow;
   return GetDC(hWnd);
}

static void
d3d10_gdi_release_hdc(void *winsys_drawable_handle, HDC hDC) {
   D3DKMT_PRESENT *pPresentInfo = (D3DKMT_PRESENT *)winsys_drawable_handle;

   HWND hWnd = pPresentInfo->hWindow;
   ReleaseDC(hWnd, hDC);
}

/* 软件屏：忽略运行时参数。 */
struct pipe_screen *
d3d10_create_screen(void)
{
   const char *default_driver;
   const char *driver;
   struct pipe_screen *screen = NULL;
   struct sw_winsys *winsys;

   winsys = gdi_create_sw_winsys(d3d10_gdi_acquire_hdc, d3d10_gdi_release_hdc);
   if(!winsys)
      goto no_winsys;

#ifdef GALLIUM_LLVMPIPE
   default_driver = "llvmpipe";
#else
   default_driver = "softpipe";
#endif

   driver = debug_get_option("GALLIUM_DRIVER", default_driver);

#ifdef GALLIUM_LLVMPIPE
   if (strcmp(driver, "llvmpipe") == 0) {
      screen = llvmpipe_create_screen( winsys );
   }
#else
   (void)driver;
#endif

   if (screen == NULL) {
      screen = softpipe_create_screen( winsys );
   }

   if (screen == NULL)
      goto no_screen;

   return debug_screen_wrap( screen );

no_screen:
   winsys->destroy(winsys);
no_winsys:
   return NULL;
}

/*
 * 每设备一屏（前端 CreateDevice 调；OpenAdapter 不建屏）。编入 panfrost
 * （D3D10UMD_HAVE_PANFROST）时缺省
 * panfrost；RK_D3D10_SW=1 切软件版（开发板对照）。panfrost 建屏失败不回落
 * 软件屏（要能看见 KMD 级失败），返回 NULL → CreateDevice 返回 E_FAIL。
 * cookie 非空 = panfrost 屏（收尾归 d3d10_panfrost_destroy_device_screen）；
 * 软件屏恒 NULL。
 * open_disk_cache：建 panfrost 屏时打开 mesa 的盘上着色器缓存（D3D9 传 true，
 * D3D10/11 用运行时的缓存，传 false）；软件屏不用它。
 */
struct pipe_screen *
d3d10_create_device_screen(void *h_rt_adapter, const void *p_adapter_callbacks,
                           void *h_rt_device, const void *p_kt_callbacks,
                           bool open_disk_cache, void **cookie)
{
   *cookie = NULL;
#ifdef D3D10UMD_HAVE_PANFROST
   /* 屏种类与预核、GetCaps 同一个判定（X3Smoke.h 的 d3d10umd_screen_kind；0 = 硬件
    * 屏）。pan10 仿真同样建软件屏，只是能力与格式问答按 panfrost v10 回答。 */
   {
      if (d3d10umd_screen_kind() == 0) {
         struct pipe_screen *screen = d3d10_panfrost_create_device_screen(
            h_rt_adapter, p_adapter_callbacks, h_rt_device, p_kt_callbacks,
            open_disk_cache, cookie);
         if (screen)
            return screen;
         DebugPrintf("%s: panfrost screen failed (RK_D3D10_SW=1 for the "
                     "software screen)\n", __func__);
         return NULL;
      }
   }
#endif
   (void)h_rt_adapter;
   (void)p_adapter_callbacks;
   (void)h_rt_device;
   (void)p_kt_callbacks;
   (void)open_disk_cache;
   return d3d10_create_screen();
}

void
d3d10_destroy_device_screen(struct pipe_screen *screen, void *cookie)
{
   if (cookie) {
#ifdef D3D10UMD_HAVE_PANFROST
      d3d10_panfrost_destroy_device_screen(screen, cookie);
#endif
      return;
   }
   screen->destroy(screen);
}

