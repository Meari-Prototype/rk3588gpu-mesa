/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * UmdAdapter.h --
 *    d3d10umd 专有部分：D3D11 的 FL100 开关日志文本（RegSwitchLogText）与
 *    Adapter.cpp 的两个入口。共用的判定与解析（半虚拟化适配器判定、LUID 解析、
 *    适配器认领、适配器键注册表开关的读数与 D3DKMT 换算）在
 *    win32_umd_common/UmdAdapterRules.h，本头包含它，d3d10umd 的包含点不用改。
 */
#pragma once

#ifndef D3D10UMD_UMD_ADAPTER_H
#define D3D10UMD_UMD_ADAPTER_H

#include <stddef.h>
#include <stdio.h>

#include "AfbcPrimary.h"
#include "UmdCaps.h"
#include "../../../../panfrost/win32_umd_common/UmdAdapterRules.h"

namespace d3d10umd_policy {

/* 这一次读的日志文本（OpenAdapter 每次写一行）。开头固定 "reg switch
 * <值名>"，上板按它找这一行；没设时写原因，后面的判定回到旧文件来源。
 * 返回写进 buf 的长度（不含结尾 0）；buf 不够时按 snprintf 截断。 */
inline int
RegSwitchLogText(char *buf, size_t len, const RegSwitchRead &r)
{
   switch (r.why) {
   case REG_SWITCH_WHY_VALUE_ON:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      "=1 (adapter key, REG_DWORD): report the D3D10.0 DDI only");
   case REG_SWITCH_WHY_VALUE_OTHER:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      "=%u (adapter key, REG_DWORD): no fallback requested", r.dword);
   case REG_SWITCH_WHY_NO_CALLBACK:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not read (the runtime gave no pfnQueryAdapterInfoCb2, DDI "
                      "older than WDDM 2.4); the three file sources decide");
   case REG_SWITCH_WHY_CALL_FAILED:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not read (pfnQueryAdapterInfoCb2 returned 0x%08x); the "
                      "three file sources decide", r.hr);
   case REG_SWITCH_WHY_INVALID_HANDLE:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not read (pfnQueryAdapterInfoCb2 returned 0x88760873, "
                      "D3DDDIERR_INVALIDHANDLE: the D3D11 runtime's code for "
                      "STATUS_OBJECT_NAME_NOT_FOUND 0xC0000034, no such value in the "
                      "adapter key, and for STATUS_INVALID_HANDLE 0xC0000008, see its "
                      "QueryAdapterInfo journal entry); the three file sources "
                      "decide, read again after OpenAdapter returns");
   case REG_SWITCH_WHY_NO_VALUE_HANDLE:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not set (pfnQueryAdapterInfoCb2 returned 0x88760873, "
                      "D3DDDIERR_INVALIDHANDLE, again after OpenAdapter returned: "
                      "the D3D11 runtime's code for STATUS_OBJECT_NAME_NOT_FOUND "
                      "0xC0000034, no such value in the adapter key); the three file "
                      "sources decide");
   case REG_SWITCH_WHY_WRONG_QUERY:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not read (the query asked for another key or another query "
                      "type); the three file sources decide");
   case REG_SWITCH_WHY_NOT_FOUND:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not set (the adapter key has no such value, or the runtime "
                      "reports its type as not REG_DWORD); the three file sources "
                      "decide");
   case REG_SWITCH_WHY_NOT_DWORD:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not set (the value is not a 4-byte REG_DWORD: %u bytes); "
                      "the three file sources decide", r.size);
   case REG_SWITCH_WHY_STATUS:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not set (unexpected registry query status %u); the three "
                      "file sources decide", r.status);
   default:
      return snprintf(buf, len, "reg switch " D3D10UMD_FL100_REG_VALUE
                      ": not read yet; the three file sources decide");
   }
}

} /* namespace d3d10umd_policy */

/* ---- 半虚拟化适配器的识别（Adapter.cpp 定义） -----------------------------
 * 最近一次 OpenAdapter 查到的结果（PvAdapterState），按进程记一个值、互锁读写：
 * 半虚拟化是这个 Windows 实例的属性，一个进程里的适配器都来自同一台机器。
 * UmdPolicy_test.cpp 不引用这个入口。开关的适配器键来源（REG_DWORD）
 * 不在这里：读到的值存在适配器上（State.h 的 Adapter::fl100_registry），开关链
 *（X3Smoke.h）经参数收它。 */
unsigned d3d10umd_adapter_pv(void);

/* ---- 内核对 AFBC 扫描能力的报告（Adapter.cpp 定义） ------------------------
 * 最近一次 OpenAdapter 从 UMDRIVERPRIVATE 的 VERSION 应答读到的打包值：bit 40 =
 * qai_ok（应答认出是本驱动的 'QKGR' 应答），bit 39..32 = 应答头的 PayloadSize，
 * bit 31..0 = 硬件事实的 hw.flags。适配器私有的报告按进程记一份：一个进程里的
 * 适配器来自同一台机器；再次打开适配器时覆盖（重启 GPU 设备后 dwm 重开适配器，
 * 内核的答案跟着桌面窗口更新）。没人打开过适配器时全 0（qai_ok = 0，按内核没有
 * 报告处理）。读的人把整个值交 AfbcPrimaryWanted 拆（拆法在同一份：Resource.cpp）。
 * UmdPolicy_test.cpp 不引用这个入口。 */
unsigned long long d3d10umd_adapter_afbc_qai(void);

#endif /* D3D10UMD_UMD_ADAPTER_H */
