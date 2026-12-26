/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-LOAD-LOG、D12-PVK-LINK
 */

/*
 * rk3588gpu_umd12.dll 的 DllMain（只编进这个 DLL，不进前端静态库，单测程序不带它）。
 *
 * 装载时把本 DLL 私有 CRT 实例的错误输出改为标准错误：前端与内部 PanVK 里的
 * assert 失败时写一行到标准错误再快速失败并生成 WER 转储，不弹消息框挂住进程。
 * CRT 来自共享的 ucrtbase.dll 时不改（进程级设置属于应用）。原因与判定见
 * util/u_win32_crt.h。
 *
 * 这里只调 CRT 的两个设置函数：不加载库、不取锁，在加载器锁下调用是安全的。
 *
 * 卸载时（FreeLibrary 引起的 DLL_PROCESS_DETACH，reserved 为 NULL）调
 * d3d12_log_detach 关掉日志文件句柄：运行时关掉一个进程里最后一个适配器后可能
 * 卸载本 DLL，再为下一个适配器装载；旧句柄不关，新实例打开同一个日志文件会因
 * 共享冲突失败。这是日志模块里唯一可以在 DllMain 调用的函数：不取锁、不开文件
 * （d3d12_log.h）。进程退出（reserved 不为 NULL）时不调用，句柄由系统回收。
 */

#include <windows.h>

#include "d3d12_log.h"
#include "kmod/pan_wddm_keylog.h"
#include "util/u_win32_crt.h"

BOOL WINAPI
DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
   (void)instance;

   if (reason == DLL_PROCESS_ATTACH)
      util_win32_crt_report_to_stderr();
   else if (reason == DLL_PROCESS_DETACH && reserved == NULL) {
      d3d12_log_detach();
      pan_wddm_keylog_detach();
   }

   return TRUE;
}
