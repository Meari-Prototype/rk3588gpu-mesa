/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 开关与放行（模块文档 rk3588gpu-win/docs/d3d12/loading/policy/）：判定逻辑、
 * 放行门与日志。
 *
 * 判定次序（README"判定次序"表）：D3D 用户态驱动的总开关 → D3D12 关闭开关 →
 * 驱动内建拒绝名单表 → 拒绝名单（`*` 或本进程名）→ 放行。名单的语法、来源的
 * 先后与来源串不在这里重写：经 win32_umd_common 的纯逻辑头（UmdDeny.h、
 * UmdSwitch.h，命名空间 d3d10umd_policy，只包含、不修改）的 ScanList /
 * EvaluateDeny / DenySourceName
 * 判定，C 前端与 D3D 用户态驱动共用同一份逻辑。本文件只管：
 * - 取输入（进程名、RK_D3D12、三处关闭文件、旧打开文件、总开关三处、名单
 *   四路与驱动内建名单表）；
 * - 把已读出的输入交给纯判定 d3d12_policy_decide（header 里有声明，单测直接
 *   传入全部组合）；
 * - 按 rk3588gpu-win/docs/d3d12/loading/policy/reference.md 的行格式记日志。
 * 每次 OpenAdapter12 重新读取，进程内不缓存结果（README"判定次序"注）。日志
 * 经 d3d12_log.h 的 D3D12_LOG_ONCE：每个原因（来源）只写第一次，之后计数。
 *
 * 文档：D12-LOAD-POL
 */

#include "d3d12_policy.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "d3d12_log.h"

/* 拒绝名单的判定与总开关的固定路径（UmdDeny.h）、开关读数的小判定（UmdSwitch.h）：
 * win32_umd_common 的纯逻辑头（header-only，不引 windows.h；只包含、不修改）。 */
#include "panfrost/win32_umd_common/UmdDeny.h"
#include "panfrost/win32_umd_common/UmdSwitch.h"

/* 本 DLL 自身的模块基址：名单与总开关文件在"加载的那份 DLL 同目录"（reference
 * .md"开关"表注），写法同 d3d10umd 的 X3Smoke.cpp。 */
extern "C" IMAGE_DOS_HEADER __ImageBase;

/* 只供单测的输入钩子（d3d12_policy.h）：设了之后放行门不读系统。 */
static const struct d3d12_policy_input *d3d12_policy_test_in;

/* 驱动内建拒绝名单表：一行一项，语法与 UmdDeny.h 的名单条目相同（进程名
 * 不区分大小写，容忍带路径写法；`*` 拒绝一切；`;#` 之后写原因）。事实第 5 条
 * 没有取到需要拒绝的进程，初始内容为空。加一项只需在下面加一行；命中时
 * REFUSE 行的来源串写 "table"。本表排在关闭开关之后、共享的四路名单之前。 */
static const char d3d12_policy_deny_table[] =
   "";

/* 旧打开文件存在时的一行说明：D3D12 已缺省打开，不再需要这个文件。只写第一次。 */
static void
d3d12_policy_note_legacy_on(unsigned long on_attrs)
{
   if (d3d10umd_policy::SwitchAttrsEnabled(on_attrs)) {
      D3D12_LOG_ONCE("legacy d3d12 on file",
                     "policy: %s is no longer needed: D3D12 is on by default",
                     D3D12_POLICY_ON_FILE_PATH);
   }
}

/* 关闭文件的属性是否算"文件在场"：存在、不是目录，且属性值不是 0。0 不是
 * GetFileAttributesA 对现存文件的返回值（现存的普通文件至少带 0x80），这里按
 * 不在场算，使只写了前九项的位置初始化（新增的三项为 0）仍表示"没有关闭
 * 文件"。 */
static bool
d3d12_policy_off_file_present(unsigned long attrs)
{
   return attrs != D3D12_POLICY_FILEATTR_INVALID && attrs != 0 &&
          !(attrs & D3D12_POLICY_FILEATTR_DIRECTORY);
}

void
d3d12_policy_decide(const struct d3d12_policy_input *in,
                    struct d3d12_policy_result *out)
{
   const char *base = in->process ? in->process : "";
   d3d10umd_policy::ListScan tab = { false, false, false, false, 0, 0 };
   d3d10umd_policy::DenyResult dr;

   out->detail = NULL;

   /* 1. D3D 用户态驱动的总开关：三处来源已由调用方读完，where 是触发的那一处
    * （恢复用的开关必须对所有用户态驱动生效，排在 D3D12 关闭开关之前）。 */
   if (in->kill_on) {
      out->verdict = D3D12_POLICY_REFUSE_SWITCH;
      out->detail = in->kill_where ? in->kill_where : "";
      return;
   }

   /* 2. D3D12 关闭开关：环境变量恰好 "0"，或两处关闭文件之一存在且不是目录；
    * 次序 env → 固定路径 → DLL 同目录，第一个命中的写进原因串。关闭开关都没有
    * 时 D3D12 缺省打开，其它取值（含 "1"）与旧打开文件不改变结果。 */
   if (d3d10umd_policy::EnvFlagIsZero(in->rk_d3d12)) {
      out->verdict = D3D12_POLICY_REFUSE_D3D12_OFF;
      out->detail = "env RK_D3D12=0";
      return;
   }
   if (d3d12_policy_off_file_present(in->off_file_attrs)) {
      out->verdict = D3D12_POLICY_REFUSE_D3D12_OFF;
      out->detail = "file " D3D12_POLICY_OFF_FILE_PATH;
      return;
   }
   if (d3d12_policy_off_file_present(in->off_dll_attrs)) {
      out->verdict = D3D12_POLICY_REFUSE_D3D12_OFF;
      out->detail = D3D12_POLICY_OFF_DLL_LABEL;
      return;
   }

   /* 3. 驱动内建名单表：排在共享四路名单之前。任一有效条目命中（`*`、名字，
    * 带不带 `!` 都算）即拒绝，来源串写 "table"。表为空时不影响结论。 */
   d3d10umd_policy::ScanList(base, in->deny_table, &tab);
   if (tab.deny_all || tab.wildcard || tab.deny_name || tab.allow_name) {
      out->verdict = D3D12_POLICY_REFUSE_DENYLIST;
      out->detail = "table";
      return;
   }

   /* 4. 共享拒绝名单：四路原文按 env → file → legacy-env → legacy-file 交给
    * UmdDeny.h 的 EvaluateDeny（总开关已在上一步判过，这里传 false）。 */
   dr = d3d10umd_policy::EvaluateDeny(base, in->deny_env, in->deny_file,
                                      in->legacy_env, in->legacy_file, false);
   if (!dr.accept) {
      out->verdict = D3D12_POLICY_REFUSE_DENYLIST;
      out->detail = d3d10umd_policy::DenySourceName(dr.source);
      return;
   }

   /* 5. 都没命中：放行，原因串固定为缺省打开。 */
   out->verdict = D3D12_POLICY_ACCEPT;
   out->detail = "d3d12 on: default";
}

/* 读 DLL 同目录的 fname 全文到 buf（NUL 结尾，最多 size-1 字节；经
 * NormalizeFileText 规整掉 UTF-8 BOM / UTF-16LE），path 回完整路径。返回
 * false = 打不开（buf 为空串；gle 非 NULL 时返回 GetLastError，供 not found
 * 行）。写法同 X3Smoke.cpp 的 x3_read_dll_file。 */
static bool
d3d12_policy_read_dll_file(const char *fname, char *buf, size_t size,
                           char *path, size_t path_size, unsigned long *gle)
{
   HANDLE f;
   char *s;
   DWORD got = 0;

   buf[0] = '\0';
   /* path 先放文件名本身（仅用于日志），取到模块路径再拼成完整路径。 */
   snprintf(path, path_size, "%s", fname);
   if (gle != NULL)
      *gle = 0;
   if (!GetModuleFileNameA((HMODULE)&__ImageBase, path, (DWORD)path_size)) {
      if (gle != NULL)
         *gle = GetLastError();
      return false;
   }
   s = strrchr(path, '\\');
   if (s == NULL || (size_t)(s + 1 - path) + strlen(fname) >= path_size)
      return false;
   memcpy(s + 1, fname, strlen(fname) + 1);
   f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                   NULL, OPEN_EXISTING, 0, NULL);
   if (f == INVALID_HANDLE_VALUE) {
      if (gle != NULL)
         *gle = GetLastError();
      return false;
   }
   ReadFile(f, buf, (DWORD)(size - 1), &got, NULL); /* 失败时 got 保持 0 */
   CloseHandle(f);
   d3d10umd_policy::NormalizeFileText(buf, got);
   return true;
}

/* 总开关的三处来源（环境变量 → 固定路径 → DLL 同目录，前面的赢），where 回
 * 触发的那一项。写法同 X3Smoke.cpp 的 x3_kill_switch；固定路径与文件名用
 * UmdDeny.h 的宏，与 D3D 用户态驱动同一处定义。 */
static int
d3d12_policy_kill_read(char *where, size_t where_size)
{
   char v[8];
   char path[MAX_PATH + 32];
   char *s;
   DWORD n = GetEnvironmentVariableA("RK_UMD_OFF", v, sizeof v);

   if (n > 0 && n < sizeof v && d3d10umd_policy::EnvFlagIsOne(v)) {
      snprintf(where, where_size, "env RK_UMD_OFF=1");
      return 1;
   }
   if (d3d10umd_policy::SwitchAttrsEnabled(
          GetFileAttributesA(D3D10UMD_OFF_SWITCH_PATH))) {
      snprintf(where, where_size, "file %s", D3D10UMD_OFF_SWITCH_PATH);
      return 1;
   }
   if (GetModuleFileNameA((HMODULE)&__ImageBase, path, sizeof path) &&
       (s = strrchr(path, '\\')) != NULL) {
      memcpy(s + 1, D3D10UMD_OFF_SWITCH_NAME, sizeof D3D10UMD_OFF_SWITCH_NAME);
      if (d3d10umd_policy::SwitchAttrsEnabled(GetFileAttributesA(path))) {
         snprintf(where, where_size, "file %s", path);
         return 1;
      }
   }
   return 0;
}

/* 按判定结论写一行（reference.md"日志行"表）。放行一种、关闭开关命中一处写
 * 明细、拒绝名单五种来源各一个调用点（各自的字符串常量 key）：每种原因只写
 * 第一次，之后计数（d3d12_log.h 的 D3D12_LOG_ONCE，计数以"调用点 + 原因"为
 * 键）。 */
static void
d3d12_policy_log_result(const char *proc, const struct d3d12_policy_result *r)
{
   switch (r->verdict) {
   case D3D12_POLICY_ACCEPT:
      D3D12_LOG_ONCE("accept default",
                     "OpenAdapter12: ACCEPT process %s (d3d12 on: default)",
                     proc);
      break;
   case D3D12_POLICY_REFUSE_SWITCH:
      D3D12_LOG_ONCE("refuse switch",
                     "OpenAdapter12: REFUSE process %s (deny: switch, %s)",
                     proc, r->detail);
      break;
   case D3D12_POLICY_REFUSE_D3D12_OFF:
      D3D12_LOG_ONCE("refuse d3d12 off",
                     "OpenAdapter12: REFUSE process %s (d3d12 off: %s)", proc,
                     r->detail);
      break;
   case D3D12_POLICY_REFUSE_DENYLIST:
      if (r->detail != NULL && strcmp(r->detail, "table") == 0)
         D3D12_LOG_ONCE("refuse deny table",
                        "OpenAdapter12: REFUSE process %s (deny: table)", proc);
      else if (r->detail != NULL && strcmp(r->detail, "file") == 0)
         D3D12_LOG_ONCE("refuse deny file",
                        "OpenAdapter12: REFUSE process %s (deny: file)", proc);
      else if (r->detail != NULL && strcmp(r->detail, "legacy-env") == 0)
         D3D12_LOG_ONCE("refuse deny legacy-env",
                        "OpenAdapter12: REFUSE process %s (deny: legacy-env)",
                        proc);
      else if (r->detail != NULL && strcmp(r->detail, "legacy-file") == 0)
         D3D12_LOG_ONCE("refuse deny legacy-file",
                        "OpenAdapter12: REFUSE process %s (deny: legacy-file)",
                        proc);
      else
         D3D12_LOG_ONCE("refuse deny env",
                        "OpenAdapter12: REFUSE process %s (deny: env)", proc);
      break;
   }
}

/* DLL 同目录的 fname 的属性原样（GetFileAttributesA 的返回值）；拼不出路径时
 * 按不存在（D3D12_POLICY_FILEATTR_INVALID）算。 */
static unsigned long
d3d12_policy_dll_file_attrs(const char *fname)
{
   char path[MAX_PATH + 32];
   char *s;

   if (!GetModuleFileNameA((HMODULE)&__ImageBase, path, (DWORD)sizeof path))
      return D3D12_POLICY_FILEATTR_INVALID;
   s = strrchr(path, '\\');
   if (s == NULL || (size_t)(s + 1 - path) + strlen(fname) >= sizeof path)
      return D3D12_POLICY_FILEATTR_INVALID;
   memcpy(s + 1, fname, strlen(fname) + 1);
   return GetFileAttributesA(path);
}

int
d3d12_policy_gate(void)
{
   char proc[MAX_PATH];
   char rk_d3d12[16];
   char deny_env[2048];      /* RK_UMD_DENY；超长或未设按没有算 */
   char legacy_env[2048];    /* RK_UMD_ALLOW（旧名单） */
   char deny_file[8192];     /* rk_umd_deny.txt 原文，文件最多读 8191 字节 */
   char legacy_file[8192];   /* rk_umd_allow.txt 原文（旧名单） */
   char list_path[MAX_PATH + 32];
   char legacy_path[MAX_PATH + 32];
   char kill_where[MAX_PATH + 48];
   const char *base;
   const char *rk_env = NULL;
   const char *deny_env_p = NULL;
   const char *legacy_env_p = NULL;
   const char *deny_file_p = NULL;
   const char *legacy_file_p = NULL;
   unsigned long file_gle = 0;
   unsigned long proc_error = 0;
   int file_found, legacy_found, kill;
   DWORD n;
   struct d3d12_policy_input in;
   struct d3d12_policy_result r;

   /* 单测钩子：不读系统，直接判定与记日志（名单文件行随之不写，见 header）。
    * 旧打开文件的说明行仍按输入里的属性写，单测据此核这一行。 */
   if (d3d12_policy_test_in != NULL) {
      in = *d3d12_policy_test_in;
      d3d12_policy_note_legacy_on(in.on_file_attrs);
      d3d12_policy_decide(&in, &r);
      d3d12_policy_log_result(in.process ? in.process : "", &r);
      return r.verdict == D3D12_POLICY_ACCEPT;
   }

   /* 本进程名：拒绝名单按 basename 比名字（取法与日志 open 行的 exe= 同一个
    * 函数），取不到按拒绝处理并写出原因。 */
   if (!d3d12_process_basename(proc, sizeof proc, &proc_error)) {
      D3D12_LOG_ONCE("refuse process name",
                     "OpenAdapter12: REFUSE process <GetModuleFileName failed "
                     "gle=%lu> (cannot read the process name: refuse)",
                     proc_error);
      return 0;
   }
   base = proc;

   /* 环境变量四路：未设（n == 0）或超长（n >= 缓冲，读不全）按没有算。 */
   n = GetEnvironmentVariableA("RK_D3D12", rk_d3d12, sizeof rk_d3d12);
   if (n > 0 && n < sizeof rk_d3d12)
      rk_env = rk_d3d12;
   n = GetEnvironmentVariableA("RK_UMD_DENY", deny_env, sizeof deny_env);
   if (n > 0 && n < sizeof deny_env)
      deny_env_p = deny_env;
   n = GetEnvironmentVariableA("RK_UMD_ALLOW", legacy_env, sizeof legacy_env);
   if (n > 0 && n < sizeof legacy_env)
      legacy_env_p = legacy_env;

   /* 名单文件两路（DLL 同目录）与总开关三处。旧名单文件打不开不另记行：
    * reference.md 的日志行表只报拒绝名单文件一处。 */
   file_found = d3d12_policy_read_dll_file("rk_umd_deny.txt", deny_file,
                                           sizeof deny_file, list_path,
                                           sizeof list_path, &file_gle);
   legacy_found = d3d12_policy_read_dll_file("rk_umd_allow.txt", legacy_file,
                                             sizeof legacy_file, legacy_path,
                                             sizeof legacy_path, NULL);
   if (file_found)
      deny_file_p = deny_file;
   if (legacy_found)
      legacy_file_p = legacy_file;

   /* 名单文件每个进程只报一次第一次读的结果：条目数不含注释与空条目
    * （UmdDeny.h 的 ScanList），打不开时带回错误码（2 = 找不到文件）。 */
   if (file_found) {
      d3d10umd_policy::ListScan sc = { false, false, false, false, 0, 0 };
      d3d10umd_policy::ScanList(base, deny_file, &sc);
      D3D12_LOG_ONCE("denylist file", "denylist file %s: %u entries",
                     list_path, (unsigned)sc.items);
   } else {
      D3D12_LOG_ONCE("denylist file",
                     "denylist file %s: not found (gle=%lu)", list_path,
                     file_gle);
   }

   kill = d3d12_policy_kill_read(kill_where, sizeof kill_where);

   in.process = base;
   in.rk_d3d12 = rk_env;
   in.on_file_attrs = GetFileAttributesA(D3D12_POLICY_ON_FILE_PATH);
   in.kill_on = kill;
   in.kill_where = kill_where;
   in.deny_env = deny_env_p;
   in.deny_file = deny_file_p;
   in.legacy_env = legacy_env_p;
   in.legacy_file = legacy_file_p;
   in.off_file_attrs = GetFileAttributesA(D3D12_POLICY_OFF_FILE_PATH);
   in.off_dll_attrs =
      d3d12_policy_dll_file_attrs(D3D12_POLICY_OFF_FILE_NAME);
   in.deny_table = d3d12_policy_deny_table;
   d3d12_policy_note_legacy_on(in.on_file_attrs);
   d3d12_policy_decide(&in, &r);
   d3d12_policy_log_result(base, &r);
   return r.verdict == D3D12_POLICY_ACCEPT;
}

void
d3d12_policy_set_test_input(const struct d3d12_policy_input *in)
{
   d3d12_policy_test_in = in;
}
