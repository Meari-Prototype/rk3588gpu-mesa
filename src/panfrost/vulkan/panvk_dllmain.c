/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D12-PVK-LINK

/*
 * vulkan_panfrost.dll 的 DllMain（只在 Windows 上编进这个 DLL；D3D12 用户态驱动
 * 链接同一份 PanVK 静态库，但有自己的 DllMain，所以本文件不进静态库）。
 *
 * 装载时把本 DLL 私有 CRT 实例的错误输出改为标准错误：驱动里的 assert 失败时
 * 写一行到标准错误再快速失败并生成 WER 转储，不弹消息框挂住进程。CRT 来自共享的
 * ucrtbase.dll 时不改（进程级设置属于应用）。原因与判定见 util/u_win32_crt.h。
 *
 * 这里只调 CRT 的两个设置函数：不加载库、不取锁，在加载器锁下调用是安全的。
 */

#include <windows.h>

#include "util/u_win32_crt.h"
#ifdef PAN_WDDM
#include "kmod/pan_wddm_keylog.h"
#endif

BOOL WINAPI
DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
   (void)instance;

   if (reason == DLL_PROCESS_ATTACH)
      util_win32_crt_report_to_stderr();
#ifdef PAN_WDDM
   else if (reason == DLL_PROCESS_DETACH && reserved == NULL)
      pan_wddm_keylog_detach();
#else
   (void)reserved;
#endif

   return TRUE;
}
