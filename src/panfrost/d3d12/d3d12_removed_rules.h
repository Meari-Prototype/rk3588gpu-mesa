/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备移除的判定与报码的纯函数（模块文档 rk3588gpu-win/docs/d3d12/integration/device-removed/）。
 *
 * 五个移除码的判定、码到名字的映射、后端提交结果到 pfnSetErrorCb 要报的码的折算、
 * 拆队列结果是否说明设备已移除，以及"只置位一次、只报一次"的认领，都不做系统调用、
 * 不读模块状态，只用参数算出结果，全收在本头文件（header-only，static inline）。
 * 设备的移除标志与计数在 d3d12_device.h 的 struct d3d12_device；本头文件只做判定，
 * 调用方按判定结果置位与写日志。
 *
 * 五个码：D3DDDIERR_DEVICEREMOVED（WDK 的 um/d3dumddi.h 第 4717、4723 行：
 * `MAKE_D3DDDIHRESULT(2160)` 展开为 `MAKE_HRESULT(1, _FACD3DDDI, 2160)`，`_FACD3DDDI` = `0x876`
 * 在第 4716 行；数值为 `0x88760870`）与 DXGI 的 DXGI_ERROR_DEVICE_REMOVED、
 * DXGI_ERROR_DEVICE_HUNG、DXGI_ERROR_DEVICE_RESET、DXGI_ERROR_DRIVER_INTERNAL_ERROR
 * （SDK 的 shared/winerror.h 第 59387、59396、59406、59444 行）。后四个的说明都写明
 * GPU 或驱动无法继续，例如 DXGI_ERROR_DEVICE_HUNG 的说明是 "The GPU will not respond
 * to more commands"。
 *
 * 不收 DXGI_ERROR_WAIT_TIMEOUT（SDK 的 shared/winerror.h）：它表示一次等待
 * 在时限内没有完成，此时命令流仍可能前进，不算移除。只有拆队列的后端折算单独判它：
 * 拆队列最多等 10 秒，超时说明队列已不再完成（d3d12_removed_destroy_marks）。
 *
 * 易错点：_FACD3DDDI 是 0x876，占满 facility 的第 11 位，MAKE_HRESULT 不截断 facility。
 * 按 11 位截断会得出 0x80760870，与真正的 D3DDDIERR_DEVICEREMOVED（0x88760870）不同。
 * 判定与取名都按完整的 32 位值比较，不拆字段；把 NTSTATUS 当 HRESULT 传入同样不会被
 * 认成移除码。
 *
 * 只依赖 D3D12 DDI 头：经 d3d12_adapter.h 一并引入 windows.h（InterlockedCompareExchange）、
 * NTSTATUS 与四个 const 守卫。不含 PanVK 与 kmod 的头文件，x64 档在电脑上单测。
 *
 * 文档：D12-INTG-RMVD
 */

#ifndef D3D12_REMOVED_RULES_H
#define D3D12_REMOVED_RULES_H

#include "d3d12_adapter.h"

#include <stdbool.h>

/* 这个 HRESULT 是不是"设备已移除"一类。五个码回真，其余回假。
 * 调用方据此置设备的移除标志（前端直调的核心层回调、后端提交失败、后端
 * device_lost 查询、拆队列）。 */
static inline bool
d3d12_removed_hr_means_removed(HRESULT hr)
{
   switch ((unsigned long)hr) {
   case (unsigned long)D3DDDIERR_DEVICEREMOVED:
   case (unsigned long)DXGI_ERROR_DEVICE_REMOVED:
   case (unsigned long)DXGI_ERROR_DEVICE_HUNG:
   case (unsigned long)DXGI_ERROR_DEVICE_RESET:
   case (unsigned long)DXGI_ERROR_DRIVER_INTERNAL_ERROR:
      return true;
   default:
      return false;
   }
}

/* 五个移除码的日志名，与宏名相同；其余（含 S_OK、E_FAIL 与 NTSTATUS 值）返回 NULL。
 * 置位行与拆设备汇总行的括号里用它；不在表里时调用方写 "other"。 */
static inline const char *
d3d12_removed_hr_name(HRESULT hr)
{
   switch ((unsigned long)hr) {
   case (unsigned long)D3DDDIERR_DEVICEREMOVED:
      return "D3DDDIERR_DEVICEREMOVED";
   case (unsigned long)DXGI_ERROR_DEVICE_REMOVED:
      return "DXGI_ERROR_DEVICE_REMOVED";
   case (unsigned long)DXGI_ERROR_DEVICE_HUNG:
      return "DXGI_ERROR_DEVICE_HUNG";
   case (unsigned long)DXGI_ERROR_DEVICE_RESET:
      return "DXGI_ERROR_DEVICE_RESET";
   case (unsigned long)DXGI_ERROR_DRIVER_INTERNAL_ERROR:
      return "DXGI_ERROR_DRIVER_INTERNAL_ERROR";
   default:
      return NULL;
   }
}

/* 后端提交的结果换成 pfnExecuteCommandLists 要经 pfnSetErrorCb 报的码，并给出是否
 * 置设备的移除标志。pfnExecuteCommandLists 属于可能内存不足的一类，只允许报
 * E_OUTOFMEMORY 与 D3DDDIERR_DEVICEREMOVED 两种，其余码会被运行时判为驱动的关键
 * 错误（rk3588gpu-win/docs/d3d12/integration/device-removed/platform.md"驱动可以报什么"）。
 *   - 成功返回 S_OK（不报），*out_mark 写假；
 *   - E_OUTOFMEMORY 回它自己，*out_mark 写假：内存不足与设备无关；
 *   - 其余失败（含 DXGI_ERROR_WAIT_TIMEOUT 与后端自己的 E_FAIL）回
 *     D3DDDIERR_DEVICEREMOVED，*out_mark 写真。
 * out_mark 可以为空：只取要报的码、不置位时传空。 */
static inline HRESULT
d3d12_removed_submit_report(HRESULT backend_hr, bool *out_mark)
{
   if (SUCCEEDED(backend_hr)) {
      if (out_mark != NULL)
         *out_mark = false;
      return S_OK;
   }

   if (backend_hr == E_OUTOFMEMORY) {
      if (out_mark != NULL)
         *out_mark = false;
      return E_OUTOFMEMORY;
   }

   if (out_mark != NULL)
      *out_mark = true;
   return D3DDDIERR_DEVICEREMOVED;
}

/* 后端拆队列的结果是否说明设备已移除。DXGI_ERROR_DEVICE_REMOVED 回真；
 * DXGI_ERROR_WAIT_TIMEOUT 回真，因为拆队列等的是最后一个提交点、上限 10 秒，
 * 等不到说明队列已不再完成（design.md"拆队列"）；其余回假。这里的 DXGI 码来自
 * 后端表，不是 pfnSetErrorCb 的报码，所以不按五个移除码判。 */
static inline bool
d3d12_removed_destroy_marks(HRESULT destroy_hr)
{
   return destroy_hr == DXGI_ERROR_DEVICE_REMOVED ||
          destroy_hr == DXGI_ERROR_WAIT_TIMEOUT;
}

/* 认领一次"只做一次"的动作：同一个标志上只有第一个调用者回真，其余回假。
 * 用于置设备的移除标志与经 pfnSetErrorCb 报一次移除码；两个线程同时失败时
 * 只有一个置位成功，也只有一个认领成功。flag 为空时回假。 */
static inline bool
d3d12_removed_claim(volatile LONG *flag)
{
   if (flag == NULL)
      return false;
   return InterlockedCompareExchange(flag, 1, 0) == 0;
}

#endif /* D3D12_REMOVED_RULES_H */
