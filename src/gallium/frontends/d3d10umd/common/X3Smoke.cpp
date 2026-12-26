/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * X3Smoke.cpp -- D3D 用户态驱动里带系统调用的开关读取。文件名是沿用的旧名。
 *
 * 判定都是 UmdPolicy.h 与 FlLimitCheck.h 里的纯函数（有主机单测）；本文件只
 * 负责取输入（环境变量、固定路径 C:\rock5t 下的文件、DLL 同目录的文件、进程
 * 内记下的状态）、调判定、写日志。内容分三部分：
 *
 * 1) 放行门 d3d10umd_process_allowed()：每次 OpenAdapter 调用。缺省放行所有
 *    进程，只有拒绝名单（环境变量 RK_UMD_DENY、DLL 同目录的 rk_umd_deny.txt）
 *    里的进程与总开关（RK_UMD_OFF=1 或 rk_umd_off.txt）命中时拒绝。旧允许
 *    名单（RK_UMD_ALLOW、rk_umd_allow.txt）只认其中的拒绝条目 `!name` 与
 *    `!*`，放行条目被忽略并记一行说明。语法与判定次序见 UmdPolicy.h 文件头
 *    第一节。
 *
 * 2) 开关读取：只报 D3D10.0 的回退开关（d3d10umd_fl101_enabled）、D3D11.1
 *    接口开关（d3d10umd_d3d11_enabled）、功能等级测试开关与两个关闭开关
 *    （d3d10umd_fl11_enabled、d3d10umd_fllevel_cap）、接口档开关
 *    （d3d10umd_ddi_limit）、几何着色器模拟开关（d3d10umd_rk_gs_enabled），
 *    以及功能等级预核（d3d10umd_flcheck_precheck_highest）与整套核对结论的
 *    进程缓存（d3d10umd_flcheck_cached_passed、d3d10umd_flcheck_note_passed）。
 *
 * 3) 功能等级退路 d3d10umd_fl101_note_rejected()：运行时拒过一次 10.1 设备
 *    后，本进程此后打开适配器只报 D3D10.0 的 DDI。
 * 文档：D3D-LOAD-ALLOW
 */

#include "DriverIncludes.h"
#include "State.h"
#include "X3Smoke.h"
#include "UmdPolicy.h"
#include "FlLimitCheck.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_policy;

extern "C" IMAGE_DOS_HEADER __ImageBase;   /* 本 DLL 自己的 HMODULE */

/* 适配器键查询的挂钩（X3Smoke.h）。Adapter.cpp 在打开适配器时设置；开关链在环境
 * 变量之后、旧版本的固定路径文件之前读它。进程内同一时刻只有一个打开的适配器
 * （运行时先关再开），所以不需要锁。 */
static X3RegQueryFn g_reg_query;
static void *g_reg_adapter;
static const void *g_reg_callbacks;

void
d3d10umd_set_adapter_reg_query(X3RegQueryFn fn, void *h_adapter,
                               const void *callbacks)
{
   g_reg_query = fn;
   g_reg_adapter = h_adapter;
   g_reg_callbacks = callbacks;
}

bool
d3d10umd_adapter_key_on(const wchar_t *name)
{
   unsigned v = 0;

   if (g_reg_query == NULL)
      return false;
   return g_reg_query(g_reg_adapter, g_reg_callbacks, name, &v) != 0 && v == 1;
}

/* 放行门的系统侧。判定本身（名单语法、`*` / `!name` / `!*`、总开关
 * 的次序）在 UmdPolicy.h，是纯逻辑、有 PC 单测（UmdPolicy_test.cpp）；这里只管
 * 取六样输入——环境变量 RK_UMD_DENY、DLL 同目录的 rk_umd_deny.txt、旧允许名单的
 * 两处（环境变量 RK_UMD_ALLOW 与 DLL 同目录 rk_umd_allow.txt，dwm 来自
 * winlogon，设不了环境变量，靠文件）、总开关（环境变量 RK_UMD_OFF=1 /
 * C:\rock5t\rk_umd_off.txt / DLL 同目录 rk_umd_off.txt）——和记日志。 */

/* 读 DLL 同目录的 fname（不超过 31 个字符）全文到 buf（NUL 结尾，最多 size-1
 * 字节；规整掉 UTF-8 BOM / 把 UTF-16LE 窄化成 ASCII，见 NormalizeFileText），
 * path 回读的完整路径（找不到时是 fname 本身，仅用于日志）。返回 false =
 * 文件不存在或打不开（buf 为空串）。 */
static bool
x3_read_dll_file(const char *fname, char *buf, DWORD size, char *path, DWORD path_size)
{
   HANDLE f = INVALID_HANDLE_VALUE;
   DWORD got = 0;
   char *s;

   buf[0] = '\0';
   strncpy(path, fname, path_size - 1);
   path[path_size - 1] = '\0';
   if (GetModuleFileNameA((HMODULE)&__ImageBase, path, path_size) &&
       (s = strrchr(path, '\\')) != NULL &&
       (size_t)(s + 1 - path) + strlen(fname) < path_size) {
      memcpy(s + 1, fname, strlen(fname) + 1);
      f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                      OPEN_EXISTING, 0, NULL);
   }
   if (f == INVALID_HANDLE_VALUE) {
      return false;
   }
   ReadFile(f, buf, size - 1, &got, NULL);   /* 读失败时 got 保持 0 */
   CloseHandle(f);
   NormalizeFileText(buf, got);
   return true;
}

/* 总开关：环境变量 RK_UMD_OFF=1，或开关文件存在（固定路径 / DLL 同目录）。
 * why 回触发它的那一项（日志用）。 */
static bool
x3_kill_switch(char *why, size_t why_size)
{
   char v[8];
   char path[MAX_PATH + 32];
   char *s;
   DWORD n = GetEnvironmentVariableA("RK_UMD_OFF", v, sizeof v);

   if (n > 0 && n < sizeof v && strcmp(v, "1") == 0) {
      snprintf(why, why_size, "env RK_UMD_OFF=1");
      return true;
   }
   if (d3d10umd_adapter_key_on(L"RK_UMD_OFF")) {
      snprintf(why, why_size, "adapter key RK_UMD_OFF=1");
      return true;
   }
   if (SwitchAttrsEnabled(GetFileAttributesA(D3D10UMD_OFF_SWITCH_PATH))) {
      snprintf(why, why_size, "file %s", D3D10UMD_OFF_SWITCH_PATH);
      return true;
   }
   if (GetModuleFileNameA((HMODULE)&__ImageBase, path, MAX_PATH) &&
       (s = strrchr(path, '\\')) != NULL) {
      memcpy(s + 1, D3D10UMD_OFF_SWITCH_NAME, sizeof D3D10UMD_OFF_SWITCH_NAME);
      if (SwitchAttrsEnabled(GetFileAttributesA(path))) {
         snprintf(why, why_size, "file %s", path);
         return true;
      }
   }
   return false;
}

/* 只报 D3D10.0 的回退开关，次序同其它开关：
 * 环境变量 → 适配器键 → 旧固定路径 → DLL 同目录，前面的赢。适配器键的
 * REG_DWORD RK_UMD_FL100 用 d3d10umd_adapter_key_on 的挂钩直接查，排在环境变量
 * 之后、两处文件之前。why 回触发它的那一项（日志用）。registry 是打开适配器
 * 期间读到并记在适配器上的缓存值（打开期间查询常返回 0x88760873），前四处都没
 * 命中时再用它。 */
static bool
x3_fl100_switch(unsigned registry, char *why, size_t why_size)
{
   char v[8];
   char path[MAX_PATH + 32];
   char *s;
   DWORD n = GetEnvironmentVariableA("RK_UMD_FL100", v, sizeof v);

   if (n > 0 && n < sizeof v && strcmp(v, "1") == 0) {
      snprintf(why, why_size, "env RK_UMD_FL100=1");
      return true;
   }
   if (d3d10umd_adapter_key_on(L"RK_UMD_FL100")) {
      snprintf(why, why_size, "adapter key RK_UMD_FL100=1");
      return true;
   }
   if (SwitchAttrsEnabled(GetFileAttributesA(D3D10UMD_FL100_SWITCH_PATH))) {
      snprintf(why, why_size, "file %s", D3D10UMD_FL100_SWITCH_PATH);
      return true;
   }
   if (GetModuleFileNameA((HMODULE)&__ImageBase, path, MAX_PATH) &&
       (s = strrchr(path, '\\')) != NULL) {
      memcpy(s + 1, D3D10UMD_FL100_SWITCH_NAME, sizeof D3D10UMD_FL100_SWITCH_NAME);
      if (SwitchAttrsEnabled(GetFileAttributesA(path))) {
         snprintf(why, why_size, "file %s", path);
         return true;
      }
   }
   snprintf(why, why_size, "no RK_UMD_FL100=1, %s or %s next to the dll",
            D3D10UMD_FL100_SWITCH_PATH, D3D10UMD_FL100_SWITCH_NAME);
   if (registry == REG_SWITCH_ON) {
      snprintf(why, why_size, "registry adapter key " D3D10UMD_FL100_REG_VALUE "=1");
      return true;
   }
   return false;
}

/* 退路：本进程里运行时判过一次 10.1 设备失败，就不再报 10.1。
 * 只在进程内记（UMD 在放行进程里被钉住，静态变量一直在）；别的进程仍然先试 10.1。 */
static LONG fl101_rejected = 0;

void
d3d10umd_fl101_note_rejected(const char *why)
{
   if (InterlockedExchange(&fl101_rejected, 1) == 0) {
      DebugPrintf("fl101 fallback: %s -> report the D3D10.0 DDI only for the rest of this "
                  "process (next OpenAdapter)\n", why);
   }
}

/* 回退到 10.0 的实际状态：三处回退开关，或本进程里运行时拒过 10.1 设备。
 * fl101 与 D3D11.1 开关共用，两边的判法不会走样。 */
static bool
x3_fl100_effective(unsigned registry, char *why, size_t why_size)
{
   if (x3_fl100_switch(registry, why, why_size))
      return true;
   if (fl101_rejected) {
      snprintf(why, why_size, "runtime rejected an FL 10_1 device earlier in this process");
      return true;
   }
   return false;
}

bool
d3d10umd_fl101_enabled(unsigned fl100_registry, const char *entry)
{
   static LONG last = -1;      /* -1 = 还没判过；之后 0 / 1 = 上次的答案 */
   static unsigned log_cnt;
   char why[MAX_PATH + 96];
   const bool fl100 = x3_fl100_effective(fl100_registry, why, sizeof why);
   LONG now = fl100 ? 0 : 1;
   LONG prev = InterlockedExchange(&last, now);

   /* 前 3 次全打（之后按采样口径），答案变了必打——回退演练时一眼看到切换 */
   if (prev != now || d3d10umd_log_slot(&log_cnt)) {
      DebugPrintf("%s: fl101 switch: %s (%s)%s\n", entry,
                  fl100 ? "OFF -> report the D3D10.0 DDI only (FL 10_0)"
                        : "on -> report D3D10.0 + D3D10.1 DDI (FL 10_1)",
                  why, prev >= 0 && prev != now ? " [changed]" : "");
   }
   return !fl100;
}

/* D3D11.1 接口开关的判定。
 * 判定本身是纯逻辑（EvaluateD3D11Switch，进单测）；这里只取输入：回退到 10.0
 * 的状态、环境变量 RK_UMD_D3D11、两处关闭文件 rk_umd_d3d11_off.txt，以及两处
 * 旧的打开文件 rk_umd_d3d11.txt（只为日志注明它已不需要）。why 回缺省开或起
 * 作用的那一处（日志用）。 */
static D3D11SwitchSource
x3_d3d11_switch(unsigned fl100_registry, char *why, size_t why_size)
{
   char v[8];
   char path[MAX_PATH + 32];     /* DLL 同目录的关闭文件 */
   char legacy[MAX_PATH + 32];   /* DLL 同目录的旧打开文件 */
   char fwhy[MAX_PATH + 96];
   char *s;
   const char *env = NULL;
   bool fixed_off, dll_off = false, legacy_fixed, legacy_dll = false;
   const bool fl100 = x3_fl100_effective(fl100_registry, fwhy, sizeof fwhy);
   DWORD n = GetEnvironmentVariableA(D3D10UMD_D3D11_SWITCH_ENV, v, sizeof v);

   if (n > 0 && n < sizeof v)
      env = v;   /* 未设 / 超长 = 没有环境变量这一路；值是否恰好 "0" / "1" 由判定管 */
   const bool adapter_off = d3d10umd_adapter_key_on(L"RK_UMD_D3D11");
   fixed_off = SwitchAttrsEnabled(GetFileAttributesA(D3D10UMD_D3D11_OFF_SWITCH_PATH));
   legacy_fixed = SwitchAttrsEnabled(GetFileAttributesA(D3D10UMD_D3D11_LEGACY_ON_PATH));
   path[0] = legacy[0] = '\0';
   if (GetModuleFileNameA((HMODULE)&__ImageBase, path, MAX_PATH) &&
       (s = strrchr(path, '\\')) != NULL) {
      const size_t dir_len = (size_t)(s + 1 - path);

      memcpy(legacy, path, dir_len);
      memcpy(legacy + dir_len, D3D10UMD_D3D11_LEGACY_ON_NAME,
             sizeof D3D10UMD_D3D11_LEGACY_ON_NAME);
      memcpy(s + 1, D3D10UMD_D3D11_OFF_SWITCH_NAME, sizeof D3D10UMD_D3D11_OFF_SWITCH_NAME);
      dll_off = SwitchAttrsEnabled(GetFileAttributesA(path));
      legacy_dll = SwitchAttrsEnabled(GetFileAttributesA(legacy));
   }

   const D3D11SwitchSource src =
      EvaluateD3D11Switch(fl100, env, fixed_off, dll_off,
                          legacy_fixed || legacy_dll, adapter_off);
   switch (src) {
   case D3D11_SWITCH_OFF_FL100:
      snprintf(why, why_size, "D3D10.0 fallback wins: %s", fwhy);
      break;
   case D3D11_SWITCH_OFF_ENV:
      snprintf(why, why_size, "env " D3D10UMD_D3D11_SWITCH_ENV "=0");
      break;
   case D3D11_SWITCH_OFF_ADAPTER_KEY:
      snprintf(why, why_size, "adapter key RK_UMD_D3D11=1");
      break;
   case D3D11_SWITCH_OFF_FIXED_FILE:
      snprintf(why, why_size, "file %s", D3D10UMD_D3D11_OFF_SWITCH_PATH);
      break;
   case D3D11_SWITCH_OFF_DLL_FILE:
      snprintf(why, why_size, "file %s", path);
      break;
   case D3D11_SWITCH_ON_LEGACY:
      if (EnvFlagIsOne(env))
         snprintf(why, why_size, "default; env " D3D10UMD_D3D11_SWITCH_ENV "=1 is no longer needed");
      else
         snprintf(why, why_size, "default; file %s is no longer needed",
                  legacy_fixed ? D3D10UMD_D3D11_LEGACY_ON_PATH : legacy);
      break;
   default:
      snprintf(why, why_size, "default");
      break;
   }
   return src;
}

/* 本次要不要在 10.0/10.1 之外报 D3D11.1 DDI。GetSupportedVersions
 * 与 GetCaps 各自调用（每次现读，放或删关闭文件后重开适配器就生效，不用重启
 * 进程）。缺省开，开与关都写日志：要能从日志看出这次是缺省开还是
 * 哪一处关的。前 3 次全打（之后按采样口径），判定或来源变了必打（回退演练）。 */
bool
d3d10umd_d3d11_enabled(unsigned fl100_registry, const char *entry)
{
   static LONG last = -1;      /* -1 = 还没判过；之后是上次的 D3D11SwitchSource */
   static unsigned log_cnt;
   char why[MAX_PATH + 160];
   const D3D11SwitchSource src = x3_d3d11_switch(fl100_registry, why, sizeof why);
   const bool on = D3D11SwitchIsOn(src);
   LONG now = (LONG)src;
   LONG prev = InterlockedExchange(&last, now);

   if (prev != now || d3d10umd_log_slot(&log_cnt)) {
      DebugPrintf("%s: d3d11 switch: %s (%s)%s\n", entry,
                  on ? "on -> also report the D3D11.1 DDI, FL per the level line"
                     : "off -> no D3D11.1 DDI, D3D10.x only",
                  why, prev >= 0 && prev != now ? " [changed]" : "");
   }
   return on;
}

/* D11：功能等级测试开关 RK_UMD_FL11 的读取（UmdPolicy.h 文件头第二十
 * 节，判定是纯函数 Fl11SwitchIsOn、进单测）。这里只取输入：回退到 10.0 的状态
 *（x3_fl100_effective，与 D3D11.1 开关同口径，含进程内退路）、D3D11.1 接口开关
 * 的答案（x3_d3d11_switch 现读——不记它的日志，GetCaps 里那行有基线位置，由
 * d3d10umd_d3d11_enabled 自己打）与环境变量原文。缺省关；关的时候不写测试开关
 * 的行，缺省档由档位行与等级行给出；开着时前 3 次全打（之后按采样口径），从
 * 关变开的那一次也打。开关行报的档是 11_0 与 11_1 两档（GetCaps 130 类回
 * 0xF）；来源只有环境变量一路，行里写死 env RK_UMD_FL11=1。 */
bool
d3d10umd_fl11_enabled(unsigned fl100_registry, const char *entry)
{
   static LONG last = -1;      /* -1 = 还没判过；之后 0 / 1 = 上次的答案 */
   static unsigned log_cnt;
   char why[MAX_PATH + 96];
   char v[8];
   const bool fl100 = x3_fl100_effective(fl100_registry, why, sizeof why);
   const bool d3d11_on = D3D11SwitchIsOn(x3_d3d11_switch(fl100_registry, why, sizeof why));
   const DWORD n = GetEnvironmentVariableA(D3D10UMD_FL11_SWITCH_ENV, v, sizeof v);
   const char *env = (n > 0 && n < sizeof v) ? v : NULL;   /* 未设 / 超长 = 没有这一路 */
   const bool on = Fl11SwitchIsOn(fl100, d3d11_on, env);
   LONG now = on ? 1 : 0;
   LONG prev = InterlockedExchange(&last, now);

   if (on && (prev != now || d3d10umd_log_slot(&log_cnt))) {
      DebugPrintf("%s: fl11 switch: on -> report FL 11_0 and 11_1 in "
                  "3DPIPELINESUPPORT (env " D3D10UMD_FL11_SWITCH_ENV "=1)%s\n",
                  entry, prev >= 0 && prev != now ? " [changed]" : "");
   }
   return on;
}

/* D11-FL-REP：缺省改档的两个关闭开关。读六处输入：两个环境变量（RK_UMD_FL11、RK_UMD_FL111
 * 恰好 "0" 才算关）、C:\rock5t 下的两份关闭文件、DLL 同目录的两份关闭文件。
 * 输出关闭开关给的上限（1 = 10_1、2 = 11_0、3 = 11_1）与起作用的那一处
 * （FlLevelCapSource 的数值，日志用它）。GetCaps 的类型 129/130 每次现读；
 * CreateDevice 在本适配器第一个设备时读一次，记在适配器上（State.h 的
 * Adapter::fllevel_*）。 */
static bool
x3_dll_switch_file(const char *name)
{
   char path[MAX_PATH + 32];
   char *s;

   if (!GetModuleFileNameA((HMODULE)&__ImageBase, path, MAX_PATH) ||
       (s = strrchr(path, '\\')) == NULL ||
       (size_t)(s + 1 - path) + strlen(name) >= sizeof path) {
      return false;
   }
   memcpy(s + 1, name, strlen(name) + 1);
   return SwitchAttrsEnabled(GetFileAttributesA(path));
}

void
d3d10umd_fllevel_cap(unsigned *highest, unsigned *source)
{
   char v11[8];      /* RK_UMD_FL11 原文 */
   char v111[8];     /* RK_UMD_FL111 原文 */
   DWORD n;
   d3d10umd_policy::FlLevelSwitchInputs in = {};

   n = GetEnvironmentVariableA(D3D10UMD_FL11_SWITCH_ENV, v11, sizeof v11);
   in.fl11_env = (n > 0 && n < sizeof v11) ? v11 : NULL;
   in.fl11_fixed_file =
      SwitchAttrsEnabled(GetFileAttributesA(D3D10UMD_FL11_OFF_SWITCH_PATH));
   in.fl11_dll_file = x3_dll_switch_file(D3D10UMD_FL11_OFF_SWITCH_NAME);
   in.fl11_adapter_key = d3d10umd_adapter_key_on(L"RK_UMD_FL11");

   n = GetEnvironmentVariableA(D3D10UMD_FL111_SWITCH_ENV, v111, sizeof v111);
   in.fl111_env = (n > 0 && n < sizeof v111) ? v111 : NULL;
   in.fl111_fixed_file =
      SwitchAttrsEnabled(GetFileAttributesA(D3D10UMD_FL111_OFF_SWITCH_PATH));
   in.fl111_dll_file = x3_dll_switch_file(D3D10UMD_FL111_OFF_SWITCH_NAME);
   in.fl111_adapter_key = d3d10umd_adapter_key_on(L"RK_UMD_FL111");

   const d3d10umd_policy::FlLevelCap cap =
      d3d10umd_policy::FlLevelCapFor(in);
   *highest = cap.highest;
   *source = (unsigned)cap.source;
}

/* 日志用的来源串。测试开关开着且没有更低的关闭开关时写测试开关（它与关闭
 * 开关是两回事：前者给测试进程报 11_1，后者把上限压到 10_1 或 11_0）。 */
const char *
d3d10umd_fllevel_source_name(unsigned source, bool test_switch)
{
   if (test_switch &&
       source == (unsigned)d3d10umd_policy::FL_CAP_SOURCE_DEFAULT) {
      return "env " D3D10UMD_FL11_SWITCH_ENV "=1 (test switch)";
   }
   return d3d10umd_policy::FlLevelCapSourceName(
      (d3d10umd_policy::FlLevelCapSource)source);
}

/* D11-OPT：接口档开关 RK_UMD_DDI 的读取（UmdPolicy.h 文件头
 * 第二十一节，解析与判定是纯函数 DdiLimitFromEnv、EvaluateDdiLimit，进单测）。
 * 这里只取输入：环境变量原文、固定路径与 DLL 同目录的两处关闭文件（读法同
 * D3D11.1 接口的关闭开关），以及写日志。缺省 26 与选了其它档时前 3 次全打
 * （之后按采样口径），档位变化的那一次也打；设了不认得的值时按不设处理，
 * 并限频写一行原因（写明收到什么、期望哪些取值、最终用的档）。 */
DdiLimit
d3d10umd_ddi_limit(const char *entry)
{
   static LONG last = -1;      /* -1 = 还没判过；之后是上次的 DdiLimit */
   static unsigned log_cnt, bad_cnt;
   char v[32];                 /* 合法取值最长 3 个字符，留余量给不认识的值 */
   char path[MAX_PATH + 32];   /* DLL 同目录的关闭文件 */
   char why[MAX_PATH + 160];
   char *s;
   bool fixed_off, dll_off = false;
   v[0] = '\0';                /* 设成空串时返回 0，缓冲区可能不写 */
   /* 未设与设成空串都返回 0，靠 GetLastError 区分：未设没有这一路，空串留下
    * 原文，交给纯函数按"其它取值"判错（含空串按不设处理并写原因行）。 */
   SetLastError(ERROR_SUCCESS);
   const DWORD n = GetEnvironmentVariableA(D3D10UMD_DDI_SWITCH_ENV, v, sizeof v);
   const bool not_set = n == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND;
   const bool too_long = n > 0 && n >= sizeof v;
   const char *env = (not_set || too_long) ? NULL : v;  /* 超长 = 没有这一路 */

   const bool adapter_key = d3d10umd_adapter_key_on(L"RK_UMD_DDI111");
   fixed_off = SwitchAttrsEnabled(GetFileAttributesA(D3D10UMD_DDI_OFF_SWITCH_PATH));
   path[0] = '\0';
   if (GetModuleFileNameA((HMODULE)&__ImageBase, path, MAX_PATH) &&
       (s = strrchr(path, '\\')) != NULL) {
      memcpy(s + 1, D3D10UMD_DDI_OFF_SWITCH_NAME,
             sizeof D3D10UMD_DDI_OFF_SWITCH_NAME);
      dll_off = SwitchAttrsEnabled(GetFileAttributesA(path));
   }

   bool invalid;
   DdiSwitchSource source;
   const DdiLimit limit =
      EvaluateDdiLimit(env, fixed_off, dll_off, &invalid, &source, adapter_key);
   const bool bad = invalid || too_long;
   LONG now = (LONG)limit;
   LONG prev = InterlockedExchange(&last, now);

   if (bad) {
      if (d3d10umd_log_slot(&bad_cnt)) {
         if (too_long)
            DebugPrintf("%s: ddi switch: ignoring a value of %lu characters "
                        "(expected one of 111, 13, 20, 21, 22, 26; using %s) "
                        "#%u\n", entry, (unsigned long)n, DdiLimitName(limit),
                        bad_cnt);
         else
            DebugPrintf("%s: ddi switch: ignoring value \"%s\" (expected one "
                        "of 111, 13, 20, 21, 22, 26; using %s) #%u\n",
                        entry, env, DdiLimitName(limit), bad_cnt);
      }
   } else if (prev != now || d3d10umd_log_slot(&log_cnt)) {
      switch (source) {
      case DDI_SWITCH_ENV:
         snprintf(why, sizeof why, "env " D3D10UMD_DDI_SWITCH_ENV "=%s; the "
                  "ceiling applies only while the D3D11.1 interface switch is "
                  "on", env);
         break;
      case DDI_SWITCH_OFF_ADAPTER_KEY:
         snprintf(why, sizeof why, "adapter key RK_UMD_DDI111=1");
         break;
      case DDI_SWITCH_OFF_FIXED_FILE:
         snprintf(why, sizeof why, "file %s", D3D10UMD_DDI_OFF_SWITCH_PATH);
         break;
      case DDI_SWITCH_OFF_DLL_FILE:
         snprintf(why, sizeof why, "file %s", path);
         break;
      default:
         snprintf(why, sizeof why, "default; set " D3D10UMD_DDI_SWITCH_ENV
                  "=111, create %s or %s next to the dll to report 11.1 only",
                  D3D10UMD_DDI_OFF_SWITCH_PATH, D3D10UMD_DDI_OFF_SWITCH_NAME);
         break;
      }
      DebugPrintf("%s: ddi switch: on -> interface ceiling %s (%s)%s\n",
                  entry, DdiLimitName(limit), why,
                  prev >= 0 && prev != now ? " [changed]" : "");
   }
   return limit;
}

/* D11-FL-LIMIT（必需能力自查）：整套核对的结论缓存在本进程，原子量读写，
 * 之后的预核用它。初值 -1 = 本进程还没有核对过，预核按 11_1 处理（尚未发现
 * 哪个档不过）。两端的取值是 FlLimitCheck.h 的 Level。 */
static volatile LONG flcheck_cached_passed = -1;

unsigned
d3d10umd_flcheck_cached_passed(void)
{
   const LONG v = InterlockedCompareExchange(&flcheck_cached_passed, -1, -1);

   return v < 0 ? (unsigned)d3d10umd_flcheck::LEVEL_11_1 : (unsigned)v;
}

void
d3d10umd_flcheck_note_passed(unsigned level)
{
   InterlockedExchange(&flcheck_cached_passed, (LONG)level);
}

/* 几何着色器模拟的开关：缺省开，只有 RK_GS 恰为 "0" 时关（pan_screen.c 经
 * pan_tess_caps.h 的 pan_rk_gs_off 同判）。GetCaps 时还没有屏，预核与类型 152
 * 的应答都按这里推出屏能力。 */
bool
d3d10umd_rk_gs_enabled(void)
{
   char gs[8];
   const DWORD gs_n = GetEnvironmentVariableA("RK_GS", gs, sizeof gs);

   return !(gs_n > 0 && gs_n < sizeof gs && strcmp(gs, "0") == 0);
}

static_assert((unsigned)d3d10umd_policy::SCREEN_KIND_HARDWARE == 0u &&
                 (unsigned)d3d10umd_policy::SCREEN_KIND_SOFTWARE == 1u &&
                 (unsigned)d3d10umd_policy::SCREEN_KIND_PAN10_EMULATION == 2u,
              "X3Smoke.h documents the screen kind values for the C target");

/* 本 DLL 编没编进 panfrost（meson.build 的 D3D10UMD_HAVE_PANFROST，与 targets/d3d10umd
 * 给 DLL 链 driver_panfrost 的条件相同）。没编进时 d3d10_gdi.c 只建软件屏，屏种类按
 * ScreenKindFor 的 have_panfrost 恒为软件屏，能力也按软件屏回答。 */
#if defined(D3D10UMD_HAVE_PANFROST)
static const bool x3_have_panfrost = true;
#else
static const bool x3_have_panfrost = false;
#endif

extern "C" unsigned
d3d10umd_screen_kind(void)
{
   char sw[8], fake[16];
   const DWORD sw_n = GetEnvironmentVariableA("RK_D3D10_SW", sw, sizeof sw);
   const DWORD fake_n = GetEnvironmentVariableA("RK_D3D10_FAKE_SCREEN", fake, sizeof fake);
   const char *sw_env = sw_n > 0 && sw_n < sizeof sw ? sw : NULL;
   const char *fake_env = fake_n > 0 && fake_n < sizeof fake ? fake : NULL;
   const d3d10umd_policy::ScreenKind kind =
      d3d10umd_policy::ScreenKindFor(sw_env, fake_env, x3_have_panfrost);

   if (!x3_have_panfrost) {
      /* 降级改变了答案（环境变量本来会得出硬件屏或 v10 仿真）时每进程写一行原因 */
      static LONG downgrade_logged = 0;
      const d3d10umd_policy::ScreenKind wanted =
         d3d10umd_policy::ScreenKindFor(sw_env, fake_env, true);

      if (wanted != kind && InterlockedExchange(&downgrade_logged, 1) == 0) {
         DebugPrintf("screen kind: this DLL has no panfrost; %s -> software screen\n",
                     wanted == d3d10umd_policy::SCREEN_KIND_PAN10_EMULATION ?
                        "pan10 emulation" : "hardware");
      }
   }
   return (unsigned)kind;
}

/* 预核。打开适配器时调用，不建屏。各输入的读法与开关链同 UmdPolicy.h：回退开关
 * 与 D3D11.1 接口开关复用上面的读取，屏种类按 d3d10umd_screen_kind（pan10 仿真按
 * 硬件回答），几何着色器按 pan_screen.c 的读法。 */
unsigned
d3d10umd_flcheck_precheck_highest(unsigned fl100_registry)
{
   char why[MAX_PATH + 96];
   const bool fl100 = x3_fl100_effective(fl100_registry, why, sizeof why);
   const bool d3d11_on = D3D11SwitchIsOn(x3_d3d11_switch(fl100_registry, why, sizeof why));

   d3d10umd_flcheck::PrecheckInputs in;
   in.fl100 = fl100;
   in.d3d11_interface = d3d11_on;
   in.software_screen = !d3d10umd_policy::ScreenKindAnswersAsHardware(
      (d3d10umd_policy::ScreenKind)d3d10umd_screen_kind());
   in.gs_enabled = d3d10umd_rk_gs_enabled();
   in.cached_passed = d3d10umd_flcheck_cached_passed();
   return d3d10umd_flcheck::PrecheckHighest(in);
}

bool
d3d10umd_process_allowed(const char *entry)
{
   static LONG file_logged;
   static unsigned accept_log, reject_log;
   char path[MAX_PATH];
   char env[2048];           /* RK_UMD_DENY；超长 / 未设 = 没有环境变量条目 */
   char legacy_env[2048];    /* RK_UMD_ALLOW（旧名单，只认拒绝条目） */
   char file[8192];          /* rk_umd_deny.txt 原文 */
   char legacy_file[8192];   /* rk_umd_allow.txt 原文（旧名单） */
   char file_path[MAX_PATH + 32];
   char legacy_path[MAX_PATH + 32];
   char why[MAX_PATH + 48];
   const char *base;
   DWORD n;
   bool file_found, legacy_found, kill;
   DenyResult r;

   if (!GetModuleFileNameA(NULL, path, sizeof path)) {
      DebugPrintf("%s: REFUSE process <GetModuleFileName failed gle=%lu> "
                  "(cannot read the process name: refuse) #%u\n",
                  entry, (unsigned long)GetLastError(), reject_log);
      return false;
   }
   path[sizeof path - 1] = '\0';
   base = strrchr(path, '\\');
   base = base ? base + 1 : path;

   n = GetEnvironmentVariableA("RK_UMD_DENY", env, sizeof env);
   if (n == 0 || n >= sizeof env) {
      env[0] = '\0';
   }
   n = GetEnvironmentVariableA("RK_UMD_ALLOW", legacy_env, sizeof legacy_env);
   if (n == 0 || n >= sizeof legacy_env) {
      legacy_env[0] = '\0';
   }
   file_found = x3_read_dll_file("rk_umd_deny.txt", file, sizeof file, file_path,
                                 sizeof file_path);
   const DWORD file_gle = GetLastError();
   legacy_found = x3_read_dll_file("rk_umd_allow.txt", legacy_file,
                                   sizeof legacy_file, legacy_path,
                                   sizeof legacy_path);
   if (InterlockedExchange(&file_logged, 1) == 0) {   /* 本进程第一次读名单 */
      if (file_found) {
         ListScan sc = { false, false, false, false, 0, 0 };
         ScanList(base, file, &sc);
         DebugPrintf("denylist file %s: %lu entries\n", file_path, (unsigned long)sc.items);
      } else {
         DebugPrintf("denylist file %s: not found (gle=%lu)\n", file_path,
                     (unsigned long)file_gle);
      }
      /* 旧允许名单：只在它真的在（文件或环境变量条目）时报。放行条目被忽略，
       * 一行说明（缺省放行，名单里写放行条目不再有作用）。 */
      if (legacy_found || legacy_env[0]) {
         ListScan le = { false, false, false, false, 0, 0 };
         ListScan lf = { false, false, false, false, 0, 0 };
         ScanList(base, legacy_env, &le);
         ScanList(base, legacy_file, &lf);
         DebugPrintf("legacy allowlist present: env %lu entries, file %s %lu entries; "
                     "%lu allow entries ignored (S13-100: default is allow, "
                     "only `!name` and `!*` still refuse)\n",
                     (unsigned long)le.items, legacy_path, (unsigned long)lf.items,
                     (unsigned long)(le.allow_items + lf.allow_items));
      }
   }
   why[0] = '\0';
   kill = x3_kill_switch(why, sizeof why);

   r = EvaluateDeny(base, env, file, legacy_env, legacy_file, kill);
   if (r.accept) {
      if (d3d10umd_log_slot(&accept_log)) {
         DebugPrintf("%s: ACCEPT process %s (default) #%u\n", entry, base, accept_log);
      }
      /* abort 钩子只在放行的进程里装（进程级 CRT 状态），见 Debug.cpp。
       * 缺省放行后所有进程都等同旧的通配放行（任意桌面应用）。
       * 进程没有 stderr（壳层：Explorer / 开始菜单等，来自 winlogon 或
       * 计划任务，没有控制台）时恢复允许把 stderr 重定向进本日志——assert 的
       * 表达式 / 文件 / 行号经 _wassert 写 stderr，不重定向就只进得了无效句柄，
       * 中止钩子只能记栈、记不到原因（开发板 Explorer 的 abort 就是这么丢的文字）。
       * 日志上限管不到 CRT 的直写，风险是没控制台的进程往 stderr 刷诊断会撑大
       * 日志文件；这类进程本来就没有 stderr 读者，正常运行不写，可接受。进程
       * 自己有 stderr（经 ssh / 控制台的探针）照旧不动它。 */
      {
         HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
         const bool no_stderr =
            err == NULL || err == INVALID_HANDLE_VALUE ||
            GetFileType(err) == FILE_TYPE_UNKNOWN;
         d3d10umd_abort_hooks_ensure(no_stderr ? 1 : 0);
      }
      return true;
   }
   if (d3d10umd_log_slot(&reject_log)) {
      if (r.reason == DENY_KILL_SWITCH) {
         DebugPrintf("%s: REFUSE process %s (deny: %s, %s) #%u\n", entry, base,
                     DenySourceName(r.source), why, reject_log);
      } else {
         DebugPrintf("%s: REFUSE process %s (deny: %s) #%u\n", entry, base,
                     DenySourceName(r.source), reject_log);
      }
   }
   return false;
}
