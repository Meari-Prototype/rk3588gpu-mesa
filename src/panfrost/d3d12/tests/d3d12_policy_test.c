/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 开关与放行的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码：d3d12_policy.cpp（静态库 d3d12umd_fe，DLL 与本测试都链接它）里的
 * 纯判定 d3d12_policy_decide（输入"已读出的开关与名单原文"，输出结果）与放行
 * 门 d3d12_policy_gate 的日志一面。名单的语法本体在 win32_umd_common 的 UmdDeny.h，
 * D3D 用户态驱动有自己的单测（UmdPolicy_test.cpp），这里只验 D3D12 一面的判定
 * 次序与行格式。
 *
 * 用例与模块文档 docs/d3d12/loading/policy/ 的判定次序表、开关表、日志行表逐
 * 条对应：
 *   1. case_matrix_96：总开关 2 × RK_D3D12 六种取值 × 两处关闭文件 × 拒绝名单
 *      2 共 96 组，逐组核结论与原因串，并核四类结论的计数（期望值按 96 组开关组合逐组推得）。
 *   2. case_off_order：关闭开关的先后（env → 固定路径 → DLL 同目录）与属性
 *      取值（目录不算），以及 "1"、"00"、" 0"、"true" 与旧打开文件都不关闭。
 *   3. case_deny_table：驱动内建名单表——命中、与共享四路名单的先后、表为空
 *      不改变结论、带 `;#` 原因与大小写、`*` 条目。
 *   4. case_real_texts：开发板与驱动包实际出现的名单原文——包里缺省名单全文
 *      （tools\build.ps1 的 $denyText，ASCII + CRLF，只有注释头）、开发板旧恢复
 *      操作写的 `!*`（旧环境变量与旧文件两种）、set-allow.ps1 文档示例的
 *      "explorer.exe;SearchHost.exe"、带 `;#` 原因的 dwm.exe 条目。
 *   5. case_gate_lines：放行门经"只供单测"的输入钩子
 *      （d3d12_policy_set_test_input，不读这台电脑的真实开关）与日志输出钩子
 *      （d3d12_log_set_sink，不写真实日志文件）运行一遍，核对 reference.md
 *      "日志行"表的 ACCEPT / REFUSE 行逐字格式、每个原因只写第一次，以及旧
 *      打开文件存在时的一行说明。
 *
 * 输入说明：判定输入是已读出的开关取值与名单原文，没有系统或硬件传入的枚举
 * 结构；边界取值（空串、非 "0" 的串、属性位、0xFFFFFFFF）在各用例里逐个输入。
 * 放行门读真实环境变量与文件的一面（进程名、"denylist file …" 行、总开关的
 * 文件来源）不经钩子，电脑上单测不碰 C:\rock5t 与本目录，在开发板上验证。
 * 文档：D12-LOAD-POL
 */

#include "d3d12_log.h"
#include "d3d12_policy.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 组一份判定输入；没有的来源给 NULL，attrs 原样，内建名单表没有时给 NULL。
 * 返回填好的输入，各来源串由调用方持有。 */
static struct d3d12_policy_input
mk_input(const char *process, const char *rk_d3d12, unsigned long on_attrs,
         int kill_on, const char *kill_where, const char *deny_env,
         const char *deny_file, const char *legacy_env, const char *legacy_file,
         unsigned long off_attrs, unsigned long off_dll_attrs,
         const char *deny_table)
{
   struct d3d12_policy_input in;

   in.process = process;
   in.rk_d3d12 = rk_d3d12;
   in.on_file_attrs = on_attrs;
   in.kill_on = kill_on;
   in.kill_where = kill_where;
   in.deny_env = deny_env;
   in.deny_file = deny_file;
   in.legacy_env = legacy_env;
   in.legacy_file = legacy_file;
   in.off_file_attrs = off_attrs;
   in.off_dll_attrs = off_dll_attrs;
   in.deny_table = deny_table;
   return in;
}

/* 本进程名用探针的名字；文件不存在的属性值；普通文件（ARCHIVE）的属性。 */
#define PROC "probe.exe"
#define ATTRS_NONE D3D12_POLICY_FILEATTR_INVALID
#define ATTRS_FILE 0x20ul

#define OFF_FIX_DETAIL "file C:\\rock5t\\rk_d3d12_off.txt"
#define OFF_DLL_DETAIL "file <dll dir>\\rk_d3d12_off.txt"

/* 用例 1 的 RK_D3D12 六种取值：未设、恰好 "0"（关）、"1"、"00"、" 0"、"true"。
 * 只有恰好 "0" 是关闭开关，别的取值都不改变结果。 */
static const char *const rk_values[] = { NULL, "0", "1", "00", " 0", "true" };

/* 与期望值脚本 calc_expect.py 第 B 节同一份期望：输入已读出的开关与
 * 名单，回结论与原因串。deny 为真时名单输入 RK_UMD_DENY="*"（来源 env）。 */
static void
expect_row(int kill, int env_index, int off_fix, int off_dll, int deny,
           enum d3d12_policy_verdict *verdict, const char **detail)
{
   if (kill) {
      *verdict = D3D12_POLICY_REFUSE_SWITCH;
      *detail = "env RK_UMD_OFF=1";
      return;
   }
   if (rk_values[env_index] != NULL && strcmp(rk_values[env_index], "0") == 0) {
      *verdict = D3D12_POLICY_REFUSE_D3D12_OFF;
      *detail = "env RK_D3D12=0";
      return;
   }
   if (off_fix) {
      *verdict = D3D12_POLICY_REFUSE_D3D12_OFF;
      *detail = OFF_FIX_DETAIL;
      return;
   }
   if (off_dll) {
      *verdict = D3D12_POLICY_REFUSE_D3D12_OFF;
      *detail = OFF_DLL_DETAIL;
      return;
   }
   if (deny) {
      *verdict = D3D12_POLICY_REFUSE_DENYLIST;
      *detail = "env";
      return;
   }
   *verdict = D3D12_POLICY_ACCEPT;
   *detail = "d3d12 on: default";
}

/* 用例 1：96 组（总开关 2 × RK_D3D12 6 × 两处关闭文件 2 × 2 × 名单 2）。
 * 结论计数按 calc_expect.py 第 B 节：ACCEPT 5、REFUSE_DENYLIST 5、
 * REFUSE_D3D12_OFF 38、REFUSE_SWITCH 48。 */
static void
case_matrix_96(void)
{
   unsigned counts[4] = { 0, 0, 0, 0 };
   int kill, ei, fix, dll, deny;
   int rows = 0;

   for (kill = 0; kill < 2; kill++) {
      for (ei = 0; ei < (int)(sizeof(rk_values) / sizeof(rk_values[0])); ei++) {
         for (fix = 0; fix < 2; fix++) {
            for (dll = 0; dll < 2; dll++) {
               for (deny = 0; deny < 2; deny++) {
                  struct d3d12_policy_input in = mk_input(
                     PROC, rk_values[ei], ATTRS_NONE, kill,
                     "env RK_UMD_OFF=1", deny ? "*" : NULL, NULL, NULL, NULL,
                     fix ? ATTRS_FILE : ATTRS_NONE,
                     dll ? ATTRS_FILE : ATTRS_NONE, "");
                  enum d3d12_policy_verdict want_verdict;
                  const char *want_detail;
                  struct d3d12_policy_result r;

                  expect_row(kill, ei, fix, dll, deny, &want_verdict,
                             &want_detail);
                  d3d12_policy_decide(&in, &r);
                  CHECK(r.verdict == want_verdict);
                  CHECK(r.detail != NULL && strcmp(r.detail, want_detail) == 0);
                  counts[r.verdict]++;
                  rows++;
               }
            }
         }
      }
   }
   CHECK(rows == 96);
   CHECK(counts[D3D12_POLICY_ACCEPT] == 5);
   CHECK(counts[D3D12_POLICY_REFUSE_DENYLIST] == 5);
   CHECK(counts[D3D12_POLICY_REFUSE_D3D12_OFF] == 38);
   CHECK(counts[D3D12_POLICY_REFUSE_SWITCH] == 48);
}

/* 用例 2：关闭开关的先后与属性取值。环境变量先于两处文件，固定路径先于 DLL
 * 同目录；目录属性不算存在；"1"、"00"、" 0"、"true" 与旧打开文件都不关闭。 */
static void
case_off_order(void)
{
   struct d3d12_policy_input in;
   struct d3d12_policy_result r;

   /* 三处同时命中：环境变量先。 */
   in = mk_input(PROC, "0", ATTRS_FILE, 0, NULL, NULL, NULL, NULL, NULL,
                 ATTRS_FILE, ATTRS_FILE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_D3D12_OFF);
   CHECK(r.detail != NULL && strcmp(r.detail, "env RK_D3D12=0") == 0);

   /* 环境变量不是 "0"：固定路径先于 DLL 同目录。 */
   in = mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
                 ATTRS_FILE, ATTRS_FILE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_D3D12_OFF);
   CHECK(r.detail != NULL && strcmp(r.detail, OFF_FIX_DETAIL) == 0);

   /* 只有 DLL 同目录那一处。 */
   in = mk_input(PROC, "1", ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
                 ATTRS_NONE, ATTRS_FILE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_D3D12_OFF);
   CHECK(r.detail != NULL && strcmp(r.detail, OFF_DLL_DETAIL) == 0);

   /* 目录不算存在（两处各一遍）。 */
   in = mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
                 D3D12_POLICY_FILEATTR_DIRECTORY,
                 D3D12_POLICY_FILEATTR_DIRECTORY, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_ACCEPT);

   /* 环境变量的其它取值与旧打开文件都不改变结果。 */
   in = mk_input(PROC, "true", ATTRS_FILE, 0, NULL, NULL, NULL, NULL, NULL,
                 ATTRS_NONE, ATTRS_NONE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_ACCEPT);
   CHECK(r.detail != NULL && strcmp(r.detail, "d3d12 on: default") == 0);
}

/* 用例 3：驱动内建名单表。表排在关闭开关之后、共享四路名单之前；命中时来源串
 * 是 "table"；表为空、只有注释与别的进程名时不改变结论。 */
static void
case_deny_table(void)
{
   struct d3d12_policy_input in;
   struct d3d12_policy_result r;

   /* 表命中（本进程名）：放行改为拒绝，来源串 table。 */
   in = mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
                 ATTRS_NONE, ATTRS_NONE, "probe.exe");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_DENYLIST);
   CHECK(r.detail != NULL && strcmp(r.detail, "table") == 0);

   /* 表与共享四路名单同时命中：表先。 */
   in = mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, "*", "probe.exe", NULL, NULL,
                 ATTRS_NONE, ATTRS_NONE, "probe.exe");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_DENYLIST);
   CHECK(r.detail != NULL && strcmp(r.detail, "table") == 0);

   /* 关闭开关先于表：关闭文件在场时来源仍是那一处文件。 */
   in = mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
                 ATTRS_FILE, ATTRS_NONE, "probe.exe");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_D3D12_OFF);
   CHECK(r.detail != NULL && strcmp(r.detail, OFF_FIX_DETAIL) == 0);

   /* 表为空不改变结论；只有注释也不改变。 */
   in = mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
                 ATTRS_NONE, ATTRS_NONE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_ACCEPT);
   in = mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
                 ATTRS_NONE, ATTRS_NONE,
                 "# probe.exe is listed here as a comment only\r\n");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_ACCEPT);

   /* `;#` 之后的原因、带路径写法与大小写：都按同一个名字命中。 */
   in = mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
                 ATTRS_NONE, ATTRS_NONE,
                 "PROBE.EXE ;# reason and record\r\n");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_DENYLIST);
   CHECK(r.detail != NULL && strcmp(r.detail, "table") == 0);

   /* `*` 条目拒绝一切。 */
   in = mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
                 ATTRS_NONE, ATTRS_NONE, "*");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_DENYLIST);
   CHECK(r.detail != NULL && strcmp(r.detail, "table") == 0);

   /* 别的进程名不拦本进程。 */
   in = mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
                 ATTRS_NONE, ATTRS_NONE, "dwm.exe");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_ACCEPT);
}

/* 用例 4：开发板与驱动包实际出现的名单原文（"单测要使用真实输入"）。
 * 包里的缺省名单全文与 tools\build.ps1 生成 wddm\rk_umd_deny.txt 的 $denyText
 * 逐字相同（ASCII、CRLF、只有注释头，不拦任何进程）。正本在 tools\build.ps1 的
 * $denyText：改了那边就在这边逐字跟上，tools\test\test-tools.ps1 用 AST 取出两
 * 边的串逐字比对，不一致时报出两边的字符数。 */
static const char deny_file_default[] =
   "# rk_umd_deny.txt: processes refused by the D3D UMD (rk3588gpu_umd*.dll).\r\n"
   "# Every process is accepted by default. One name per line refuses it; a\r\n"
   "# single * line refuses every process (the recovery stop switch, as umd-off writes).\r\n"
   "# No process is known to need refusing now. The four shell processes listed on\r\n"
   "# 2026-10-27 were removed the same day after the driver fix.\r\n"
   "# Add each process found to break with this driver and not yet fixed as one\r\n"
   "# line, with the reason and the record after ';#' on the same line. Without the\r\n"
   "# ';' the # and the reason become part of the name and the entry matches nothing.\r\n"
   "# Generated by tools\\build.ps1 on every package build.\r\n";

static void
case_real_texts(void)
{
   struct d3d12_policy_input in;
   struct d3d12_policy_result r;

   /* 缺省名单全文：任何进程都放行（注释条目不计，`*` 出现在注释里也不拦）。 */
   in = mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, deny_file_default,
                 NULL, NULL, ATTRS_NONE, ATTRS_NONE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_ACCEPT);

   /* set-allow.ps1 文档示例的名单：点名的两个壳层进程被拒，别的进程放行。 */
   in = mk_input("explorer.exe", NULL, ATTRS_NONE, 0, NULL, NULL,
                 "explorer.exe;SearchHost.exe", NULL, NULL, ATTRS_NONE,
                 ATTRS_NONE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_DENYLIST);
   CHECK(r.detail != NULL && strcmp(r.detail, "file") == 0);

   in = mk_input("SearchHost.exe", NULL, ATTRS_NONE, 0, NULL, NULL,
                 "explorer.exe;SearchHost.exe", NULL, NULL, ATTRS_NONE,
                 ATTRS_NONE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_DENYLIST);

   in = mk_input("dwm.exe", NULL, ATTRS_NONE, 0, NULL, NULL,
                 "explorer.exe;SearchHost.exe", NULL, NULL, ATTRS_NONE,
                 ATTRS_NONE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_ACCEPT);

   /* 条目带原因的写法（"名字 ;# 原因与出处"）：名字到 ';' 为止，dwm.exe 被拒。 */
   in = mk_input("dwm.exe", NULL, ATTRS_NONE, 0, NULL, NULL,
                 "dwm.exe ;# dwm hangs on our adapter, see S13-100\r\n", NULL,
                 NULL, ATTRS_NONE, ATTRS_NONE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_DENYLIST);
   CHECK(r.detail != NULL && strcmp(r.detail, "file") == 0);

   /* 开发板旧恢复操作写的 RK_UMD_ALLOW=!*（旧环境变量）：`!*` 照拦。 */
   in = mk_input("dwm.exe", NULL, ATTRS_NONE, 0, NULL, NULL, NULL, "!*", NULL,
                 ATTRS_NONE, ATTRS_NONE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_DENYLIST);
   CHECK(r.detail != NULL && strcmp(r.detail, "legacy-env") == 0);

   /* 总开关开发板操作：ssh 上去建 rk_umd_off.txt（where 是文件路径那一种）。 */
   in = mk_input(PROC, NULL, ATTRS_NONE, 1, "file C:\\rock5t\\rk_umd_off.txt",
                 NULL, NULL, NULL, NULL, ATTRS_NONE, ATTRS_NONE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_SWITCH);
   CHECK(r.detail != NULL &&
         strcmp(r.detail, "file C:\\rock5t\\rk_umd_off.txt") == 0);

   /* 进程名取不到（空名）：名字拦不住它，`*` 仍拦。 */
   in = mk_input(NULL, NULL, ATTRS_NONE, 0, NULL, NULL, "probe.exe", NULL,
                 NULL, ATTRS_NONE, ATTRS_NONE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_ACCEPT);
   in = mk_input(NULL, NULL, ATTRS_NONE, 0, NULL, "*", NULL, NULL, NULL,
                 ATTRS_NONE, ATTRS_NONE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_DENYLIST);

   /* kill_on 开着而 where 没给：结论不变，细节串为空串（不写入崩溃）。 */
   in = mk_input(PROC, NULL, ATTRS_NONE, 1, NULL, NULL, NULL, NULL, NULL,
                 ATTRS_NONE, ATTRS_NONE, "");
   d3d12_policy_decide(&in, &r);
   CHECK(r.verdict == D3D12_POLICY_REFUSE_SWITCH);
   CHECK(r.detail != NULL && r.detail[0] == '\0');
}

/* 用例 5 的输出钩子：每行原样存进线性缓冲，含前缀与行尾换行。 */
static char sink_buf[16 * 1024];
static size_t sink_len;
static int sink_lines;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
   sink_lines++;
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   size_t n = strlen(sub);
   int c = 0;

   while ((p = strstr(p, sub)) != NULL) {
      c++;
      p += n;
   }
   return c;
}

/* 日志状态回到"第一次写"并装上输出钩子；放行门装上给定的输入。 */
static void
gate_begin(const struct d3d12_policy_input *in)
{
   d3d12_log_reset_for_test();
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);
   d3d12_log_set_sink(sink_collect, NULL);
   sink_len = 0;
   sink_lines = 0;
   d3d12_policy_set_test_input(in);
}

static void
gate_end(void)
{
   d3d12_policy_set_test_input(NULL);
   d3d12_log_set_sink(NULL, NULL);
   d3d12_log_reset_for_test();
}

/* 用例 5：放行门的日志行逐字对照 reference.md"日志行"表；每个原因只写第一次。
 * 输入钩子使放行门不读这台电脑的真实开关与名单，"denylist file …" 那一行随之
 * 不写（它是读文件一面的行）。 */
static void
case_gate_lines(void)
{
   struct d3d12_policy_input accept =
      mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
               ATTRS_NONE, ATTRS_NONE, "");
   struct d3d12_policy_input accept_legacy_on =
      mk_input(PROC, "1", ATTRS_FILE, 0, NULL, NULL, NULL, NULL, NULL,
               ATTRS_NONE, ATTRS_NONE, "");
   struct d3d12_policy_input off_env =
      mk_input(PROC, "0", ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
               ATTRS_NONE, ATTRS_NONE, "");
   struct d3d12_policy_input off_fix =
      mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
               ATTRS_FILE, ATTRS_NONE, "");
   struct d3d12_policy_input off_dll =
      mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
               ATTRS_NONE, ATTRS_FILE, "");
   struct d3d12_policy_input kill =
      mk_input(PROC, NULL, ATTRS_NONE, 1, "env RK_UMD_OFF=1", NULL, NULL,
               NULL, NULL, ATTRS_NONE, ATTRS_NONE, "");
   struct d3d12_policy_input deny_star =
      mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, "*", NULL, NULL, NULL,
               ATTRS_NONE, ATTRS_NONE, "");
   struct d3d12_policy_input deny_table =
      mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, NULL,
               ATTRS_NONE, ATTRS_NONE, "probe.exe");
   struct d3d12_policy_input deny_own =
      mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, "probe.exe", NULL, NULL,
               ATTRS_NONE, ATTRS_NONE, "");
   struct d3d12_policy_input deny_legacy_env =
      mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, "!probe.exe", NULL,
               ATTRS_NONE, ATTRS_NONE, "");
   struct d3d12_policy_input deny_legacy_file =
      mk_input(PROC, NULL, ATTRS_NONE, 0, NULL, NULL, NULL, NULL, "!*",
               ATTRS_NONE, ATTRS_NONE, "");

   /* 放行：缺省打开，第一次写整行，再调只计数。 */
   gate_begin(&accept);
   CHECK(d3d12_policy_gate() == 1);
   CHECK(sink_lines == 2); /* open 行 + ACCEPT 行 */
   CHECK(sink_count(" K OpenAdapter12: ACCEPT process probe.exe "
                    "(d3d12 on: default)\n") == 1);
   CHECK(d3d12_policy_gate() == 1);
   CHECK(sink_lines == 2); /* 第二次不再写 */
   gate_end();

   /* 旧打开文件存在：结论仍是放行，多一行说明，只写第一次。 */
   gate_begin(&accept_legacy_on);
   CHECK(d3d12_policy_gate() == 1);
   CHECK(sink_count(" K policy: C:\\rock5t\\rk_d3d12_on.txt is no longer "
                    "needed: D3D12 is on by default\n") == 1);
   CHECK(sink_count(" K OpenAdapter12: ACCEPT process probe.exe "
                    "(d3d12 on: default)\n") == 1);
   CHECK(d3d12_policy_gate() == 1);
   CHECK(sink_count("no longer needed") == 1);
   gate_end();

   /* 关闭开关三处各写自己的原因；同一进程同一来源只写第一次。 */
   gate_begin(&off_env);
   CHECK(d3d12_policy_gate() == 0);
   CHECK(sink_lines == 2);
   CHECK(sink_count(" K OpenAdapter12: REFUSE process probe.exe "
                    "(d3d12 off: env RK_D3D12=0)\n") == 1);
   CHECK(d3d12_policy_gate() == 0);
   CHECK(d3d12_policy_gate() == 0);
   CHECK(sink_lines == 2);
   gate_end();

   gate_begin(&off_fix);
   CHECK(d3d12_policy_gate() == 0);
   CHECK(sink_count(" K OpenAdapter12: REFUSE process probe.exe "
                    "(d3d12 off: " OFF_FIX_DETAIL ")\n") == 1);
   gate_end();

   gate_begin(&off_dll);
   CHECK(d3d12_policy_gate() == 0);
   CHECK(sink_count(" K OpenAdapter12: REFUSE process probe.exe "
                    "(d3d12 off: " OFF_DLL_DETAIL ")\n") == 1);
   gate_end();

   /* 总开关拦下：行里带触发的那一项。 */
   gate_begin(&kill);
   CHECK(d3d12_policy_gate() == 0);
   CHECK(sink_count(" K OpenAdapter12: REFUSE process probe.exe "
                    "(deny: switch, env RK_UMD_OFF=1)\n") == 1);
   gate_end();

   /* 名单拦下的来源各写自己的第一行；内建表写表。 */
   gate_begin(&deny_table);
   CHECK(d3d12_policy_gate() == 0);
   CHECK(sink_count(" K OpenAdapter12: REFUSE process probe.exe "
                    "(deny: table)\n") == 1);
   gate_end();

   gate_begin(&deny_star);
   CHECK(d3d12_policy_gate() == 0);
   CHECK(sink_count(" K OpenAdapter12: REFUSE process probe.exe "
                    "(deny: env)\n") == 1);
   gate_end();

   gate_begin(&deny_own);
   CHECK(d3d12_policy_gate() == 0);
   CHECK(sink_count(" K OpenAdapter12: REFUSE process probe.exe "
                    "(d3d12 on: default)") == 0);
   CHECK(sink_count(" K OpenAdapter12: REFUSE process probe.exe "
                    "(deny: file)\n") == 1);
   gate_end();

   gate_begin(&deny_legacy_env);
   CHECK(d3d12_policy_gate() == 0);
   CHECK(sink_count(" K OpenAdapter12: REFUSE process probe.exe "
                    "(deny: legacy-env)\n") == 1);
   gate_end();

   gate_begin(&deny_legacy_file);
   CHECK(d3d12_policy_gate() == 0);
   CHECK(sink_count(" K OpenAdapter12: REFUSE process probe.exe "
                    "(deny: legacy-file)\n") == 1);
   CHECK(sink_count("denylist file") == 0); /* 钩子路径不读文件，这行不写 */
   gate_end();
}

int
main(void)
{
   case_matrix_96();
   case_off_order();
   case_deny_table();
   case_real_texts();
   case_gate_lines();

   printf("d3d12_policy_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
