/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D12 日志模块的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架
 * 约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码：d3d12_log.c（静态库 d3d12umd_fe，DLL 与本测试都链接它）与
 * d3d12_log_rules.h 的纯函数。除用例 9 外都经"只供单测"的输出钩子
 * （d3d12_log_set_sink）收集输出，不写真实日志文件；用例 9 经单测目录钩子
 * （d3d12_log_set_test_dir）写临时目录下的文件，用完删掉。大小上限用
 * d3d12_log_set_test_cap 调小（只在详细开关关闭时生效），余量用
 * d3d12_log_set_test_reserve 调小，避免真写 1 MiB 才触发。
 *
 * 用例与模块文档 rk3588gpu-win/docs/d3d12/loading/logging/ 的开关、上限与计数条目逐条对应：
 *   1. 同一调用点、同一原因连续 1,000 次只写 1 行，汇总行的次数是 1000
 *      （case_once_thousand）；
 *   2. 两个原因各写自己的第一行（case_once_two_reasons）；键与调用点名按内容
 *      比较、登记时复制：内容相同地址不同的两个键只写一行，100 个运行时拼出
 *      的不同键写 100 行（case_once_runtime_keys）；登记表没有上限：按开发板上
 *      格式支持答复行的键形状登记 3,000 个键之后，同一原因仍只写一行
 *      （case_once_many_keys）；登记表的内存分配失败时已登记的键仍然计数、
 *      新键每次写整行、说明行只写一次，表增长失败时原表仍可用
 *      （case_once_alloc_fail）；
 *   3. 达到上限时写一行说明，同一上限下其后的关键行、详细行与汇总行丢弃；
 *      错误行与"只写一次"的首行走余量照写，d3d12_log_first 的首行不走余量；
 *      余量用尽时再写一行说明，其后错误行也丢弃（case_cap）；写满之后运行中
 *      打开详细开关，开关行写出、关键行与详细行恢复写入，关掉开关后按原上限
 *      仍丢弃，上限说明行全程只写一次（case_cap_verbose_recover）；
 *   4. 详细开关关闭时详细行不写，打开时写出，作对照（case_verbose_switch）；
 *   5. 环境变量 RK_D3D12_VERBOSE 取 1、0、空串、true 四种值（case_env_values，
 *      经进程环境变量真实读写；仅"1"算开）。
 *   6. 汇总行一行装不下时拆成首行与续行，每条恰好出现一次、不截断；只登记不
 *      写行的计数返回累计次数（case_summary_split，条目取开发板上那一行汇总）；
 *   7. 旁路文件的路径：缺省目录、单测目录、缓冲不够（case_side_path）。
 *   8. 日志文件打不开时的说明行：本机 CreateFileA 在目录不存在时的真实错误码、
 *      拒绝访问的错误码、截断与空缓冲（case_open_fail_text）。
 *   9. 进程号复用：同名的旧文件截断重写，同一进程重新装载驱动时追加
 *      （case_pid_reuse，经单测目录钩子真写文件，不用输出钩子）。
 *  10. "前 N 条写关键行，之后计数"（d3d12_log_first_n）：开关关时同一键 20 次
 *      写 8 行关键行、第 16 次一行计数行、汇总 x20；开关开时其后 12 次是详细行；
 *      _wanted 形式的返回值与关键行标记，登记失败时照写关键行（case_first_n）。
 *   另有规则头的边界取值（case_rules：开关判定的全部取值、上限算式、余量的
 *   饱和加法、写满时"写、写说明、丢"的三分判定含上限抬高后重新写、"前 N 条"
 *   与计数行的判定、复核到期含回绕）与单行截断（case_truncate：整行不超过 D3D12_LOG_LINE_MAX，行末
 *   "..."）。写盘时机（case_flush_rule）：错误行逐行写盘、详细行不写盘、关键行
 *   按 250 ms 间隔合并，输入含开发板上 Dozen 连续建拆四台设备的时刻。
 *
 * 输入说明：本模块不接收系统或硬件传入的结构，没有枚举字段；开关与上限的边界
 * 取值（空串、非 1 的串、恰好写满、回绕）在各用例里逐个输入。详细开关的文件
 * 来源要读 C:\rock5t\tmp 下的真实文件，单测不改系统目录，只输入
 * GetFileAttributesA 的返回值验证 rules 头的判定；文件来源的端到端行为在开发板上验证。
 */
// 文档：D12-LOAD-LOG

#include "d3d12_log.h"
#include "d3d12_log_rules.h"
#include "panfrost/lib/kmod/pan_wddm_keylog.h"
#include "panfrost/win32_umd_common/UmdLogOpenText.h"

#include <limits.h>
#include <stdint.h>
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

/* 收集器：每行原样存进线性缓冲，含前缀与行尾换行。 */
static char sink_buf[256 * 1024];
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

static void
sink_clear(void)
{
   sink_len = 0;
   sink_lines = 0;
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

/* 子串出现的次数，断言"只写一次"用。 */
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

/* 删除进程里的详细开关环境变量，让用例从"无开关"开始。 */
static void
env_verbose_delete(void)
{
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);
}

/* 纯函数的边界取值：开关判定、上限算式、复核到期（含回绕）。 */
static void
case_rules(void)
{
   CHECK(d3d12_log_verbose_from_env("1") == 1);
   CHECK(d3d12_log_verbose_from_env("0") == 0);
   CHECK(d3d12_log_verbose_from_env("") == 0);
   CHECK(d3d12_log_verbose_from_env("true") == 0);
   CHECK(d3d12_log_verbose_from_env("11") == 0);
   CHECK(d3d12_log_verbose_from_env("1 ") == 0);
   CHECK(d3d12_log_verbose_from_env(NULL) == 0);

   CHECK(d3d12_log_verbose_from_file(D3D12_LOG_FILEATTR_INVALID) == 0);
   CHECK(d3d12_log_verbose_from_file(D3D12_LOG_FILEATTR_DIRECTORY) == 0);
   CHECK(d3d12_log_verbose_from_file(D3D12_LOG_FILEATTR_DIRECTORY | 0x20ul) == 0);
   CHECK(d3d12_log_verbose_from_file(0x20ul) == 1);
   CHECK(d3d12_log_verbose_from_file(0x1ul) == 1);

   CHECK(d3d12_log_cap_bytes(0) == 1048576);
   CHECK(d3d12_log_cap_bytes(1) == 67108864);

   CHECK(d3d12_log_line_fits(0, 10, 100));
   CHECK(d3d12_log_line_fits(90, 10, 100));  /* 恰好写满 */
   CHECK(!d3d12_log_line_fits(91, 10, 100)); /* 超 1 字节 */
   CHECK(!d3d12_log_line_fits(100, 1, 100)); /* 已达上限 */

   /* 余量：走余量的行可用上限加余量，加法饱和；不走余量的行只到上限。 */
   CHECK(D3D12_LOG_RESERVE_BYTES == 262144);
   CHECK(d3d12_log_line_limit(0, 1024, 512) == 1024);
   CHECK(d3d12_log_line_limit(1, 1024, 512) == 1536);
   CHECK(d3d12_log_line_limit(1, SIZE_MAX - 513, 512) == SIZE_MAX - 1);
   CHECK(d3d12_log_line_limit(1, SIZE_MAX - 512, 512) == SIZE_MAX);
   CHECK(d3d12_log_line_limit(1, SIZE_MAX - 10, 512) == SIZE_MAX); /* 饱和 */
   CHECK(d3d12_log_line_limit(1, SIZE_MAX, SIZE_MAX) == SIZE_MAX);
   CHECK(d3d12_log_line_limit(0, SIZE_MAX, 512) == SIZE_MAX);

   /* 三分判定：标记是写说明行时的上限值，0 表示没写过。 */
   CHECK(d3d12_log_cap_decide(0, 10, 100, 0) == D3D12_LOG_CAP_WRITE);
   CHECK(d3d12_log_cap_decide(90, 10, 100, 0) == D3D12_LOG_CAP_WRITE); /* 恰好写满 */
   CHECK(d3d12_log_cap_decide(91, 10, 100, 0) == D3D12_LOG_CAP_MARK);  /* 超 1 字节 */
   CHECK(d3d12_log_cap_decide(91, 10, 100, 100) == D3D12_LOG_CAP_DROP);
   /* 说明行是同一上限下的最后一行：短行放得下也丢。 */
   CHECK(d3d12_log_cap_decide(0, 10, 100, 100) == D3D12_LOG_CAP_DROP);
   /* 上限抬高（打开详细开关）后重新判定，恢复写入。 */
   CHECK(d3d12_log_cap_decide(91, 10, 200, 100) == D3D12_LOG_CAP_WRITE);
   /* 新上限也写满：再写一次说明。 */
   CHECK(d3d12_log_cap_decide(195, 10, 200, 100) == D3D12_LOG_CAP_MARK);
   /* 降回原上限、标记仍是那个值：丢弃，不再写说明。 */
   CHECK(d3d12_log_cap_decide(150, 10, 100, 100) == D3D12_LOG_CAP_DROP);
   /* 降回原上限、标记是后来的高上限：已超出原上限，写一次说明。 */
   CHECK(d3d12_log_cap_decide(150, 10, 100, 200) == D3D12_LOG_CAP_MARK);

   /* "前 N 条写关键行"与计数行：前 8 次（含登记失败的 0）写关键行；之后 2 的幂
    * 次写计数行。 */
   CHECK(D3D12_LOG_FIRST_N == 8u);
   CHECK(d3d12_log_first_n_key(0) == 1);
   CHECK(d3d12_log_first_n_key(1) == 1);
   CHECK(d3d12_log_first_n_key(8) == 1);
   CHECK(d3d12_log_first_n_key(9) == 0);
   CHECK(d3d12_log_first_n_key(15) == 0);
   CHECK(d3d12_log_first_n_key(16) == 0);
   CHECK(d3d12_log_first_n_key(17) == 0);
   CHECK(d3d12_log_first_n_key(32) == 0);
   CHECK(d3d12_log_first_n_key(ULONG_MAX) == 0);
   CHECK(d3d12_log_first_n_count_line(0) == 0);
   CHECK(d3d12_log_first_n_count_line(1) == 0);
   CHECK(d3d12_log_first_n_count_line(8) == 0); /* 2 的幂但在前 8 次里 */
   CHECK(d3d12_log_first_n_count_line(9) == 0);
   CHECK(d3d12_log_first_n_count_line(15) == 0);
   CHECK(d3d12_log_first_n_count_line(16) == 1);
   CHECK(d3d12_log_first_n_count_line(17) == 0);
   CHECK(d3d12_log_first_n_count_line(32) == 1);
   CHECK(d3d12_log_first_n_count_line(0x80000000ul) == 1);
   CHECK(d3d12_log_first_n_count_line(ULONG_MAX) == 0);

   CHECK(d3d12_log_recheck_due(5000, 0));
   CHECK(!d3d12_log_recheck_due(4999, 0));
   CHECK(d3d12_log_recheck_due(5984, 0xFFFFFFF0ul));  /* 恰跨回绕且到期 */
   CHECK(!d3d12_log_recheck_due(4000, 0xFFFFFFF0ul)); /* 跨回绕但未到期 */
}

/* 写盘时机（d3d12_log_flush_due）。逐行走一遍：判为写盘时记下时刻，与
 * d3d12_log_write 的状态更新相同；返回写盘次数。 */
static unsigned
flush_count(const char *levels, const unsigned long *ticks, unsigned n)
{
   unsigned long last = 0;
   int flushed = 0;
   unsigned count = 0;
   unsigned i;

   for (i = 0; i < n; i++) {
      if (d3d12_log_flush_due(levels[i], flushed, ticks[i], last)) {
         flushed = 1;
         last = ticks[i];
         count++;
      }
   }
   return count;
}

/* 关键行按 250 ms 间隔合并写盘，错误行逐行写盘，详细行不写盘。
 *
 * 开发板实测输入：VK-DEV-PROF:roadmap 的 vkprofile（arm64）里，Dozen 在本适配器上连续
 * 四台 D3D12 设备的建立与拆除时刻（秒）：53218.224372 / 53218.371528、
 * 53218.412570 / 53218.852997、53218.902573 / 53219.107916、53219.155285 /
 * 53219.301555。按毫秒取整作 GetTickCount 读数，每个时刻写一行关键行：逐行
 * 写盘时要写 8 次，按间隔合并只在第 1、4、6 行写盘，共 3 次。同一时刻序列
 * 平移到 32 位毫秒计数回绕之前，写盘次数不变。 */
static void
case_flush_rule(void)
{
   static const char keys[8] = { 'K', 'K', 'K', 'K', 'K', 'K', 'K', 'K' };
   static const unsigned long board_ms[8] = {
      53218224ul, 53218371ul, 53218412ul, 53218852ul,
      53218902ul, 53219107ul, 53219155ul, 53219301ul,
   };
   unsigned long wrapped[8];
   char mixed[8];
   unsigned i;

   /* 级别：错误行与本进程第一行关键行写盘，详细行在任何时刻都不写盘。 */
   CHECK(d3d12_log_flush_due('E', 1, 1000ul, 1000ul) == 1);
   CHECK(d3d12_log_flush_due('E', 0, 0ul, 0ul) == 1);
   CHECK(d3d12_log_flush_due('K', 0, 0ul, 0ul) == 1);
   CHECK(d3d12_log_flush_due('V', 0, 0ul, 0ul) == 0);
   CHECK(d3d12_log_flush_due('V', 1, 100000ul, 0ul) == 0);

   /* 间隔边界：差 249 ms 不写，恰满 250 ms 写；跨 32 位回绕按无符号差算。 */
   CHECK(D3D12_LOG_FLUSH_INTERVAL_MS == 250ul);
   CHECK(d3d12_log_flush_due('K', 1, 1249ul, 1000ul) == 0);
   CHECK(d3d12_log_flush_due('K', 1, 1250ul, 1000ul) == 1);
   CHECK(d3d12_log_flush_due('K', 1, 0x000000E9ul, 0xFFFFFFF0ul) == 0);
   CHECK(d3d12_log_flush_due('K', 1, 0x000000EBul, 0xFFFFFFF1ul) == 1);

   /* 开发板上四台设备的建拆时刻。 */
   CHECK(flush_count(keys, board_ms, 8) == 3);
   for (i = 0; i < 8; i++)
      wrapped[i] = board_ms[i] - board_ms[0] + 0xFFFFFF00ul;
   CHECK(flush_count(keys, wrapped, 8) == 3);

   /* 同一序列里第 2、3 行换成错误行：两行各自写盘，并把间隔的起点挪到第 3 行，
    * 第 4 行（距第 3 行 440 ms）仍然写盘，第 6 行距第 4 行 255 ms 也写盘。 */
   memcpy(mixed, keys, sizeof(mixed));
   mixed[1] = 'E';
   mixed[2] = 'E';
   CHECK(flush_count(mixed, board_ms, 8) == 5);
}

/* 用例 5：环境变量经本进程真实读写，四种取值只有"1"算开。 */
static void
case_env_values(void)
{
   d3d12_log_reset_for_test();
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   CHECK(d3d12_log_verbose_enabled() == 1);

   d3d12_log_reset_for_test();
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "0");
   CHECK(d3d12_log_verbose_enabled() == 0);

   d3d12_log_reset_for_test();
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "");
   CHECK(d3d12_log_verbose_enabled() == 0);

   d3d12_log_reset_for_test();
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "true");
   CHECK(d3d12_log_verbose_enabled() == 0);

   d3d12_log_reset_for_test();
   env_verbose_delete();
   CHECK(d3d12_log_verbose_enabled() == 0);
}

/* 用例 4：详细开关关闭时详细行不写；打开时写出，open 行带上开关与上限。 */
static void
case_verbose_switch(void)
{
   /* 关：详细行整行丢弃，关键行照写。 */
   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   CHECK(d3d12_log_verbose_enabled() == 0);
   d3d12_log_verbose("verbose line must not appear, value=%d", 7);
   d3d12_log("key line appears");
   CHECK(sink_lines == 2); /* open 行 + 关键行 */
   CHECK(sink_contains("key line appears"));
   CHECK(sink_count("verbose line must not appear") == 0);
   d3d12_log_set_sink(NULL, NULL);

   /* 开：详细行写出，open 行报告 verbose=1 与 64 MiB 上限。 */
   d3d12_log_reset_for_test();
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   CHECK(d3d12_log_verbose_enabled() == 1);
   d3d12_log_verbose("verbose line visible, value=%d", 7);
   CHECK(sink_lines == 2); /* open 行 + 详细行 */
   CHECK(sink_contains("verbose line visible, value=7"));
   CHECK(sink_contains(" V verbose line visible"));
   CHECK(sink_contains("verbose=1 cap=67108864"));
   d3d12_log_set_sink(NULL, NULL);
   env_verbose_delete();
}

/* 卸载入口 d3d12_log_detach：之后再写日志时模块从头开始，重写 open 行，"只写一次"的
 * 登记表清空。开发板实测（x86 的 d3d12probe -rtp，两个适配器）：第一个适配器的
 * 设备拆完后日志末行是 "CloseAdapter: adapter 032B98F0 released (last reference)"，
 * 探针为第二个适配器建设备时的装载表是 "loaded=VERSION.dll,rk3588gpu_umd12_x86.dll,
 * dxilconv.dll"（本 DLL 被卸载后重新装载），日志文件里第二个适配器一行都没有。 */
static void
case_detach(void)
{
   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   D3D12_LOG_ONCE("detach reason", "once line before detach");
   D3D12_LOG_ONCE("detach reason", "once line before detach");
   CHECK(sink_count("d3d12umd log open") == 1);
   CHECK(sink_count("once line before detach") == 1);

   d3d12_log_detach();
   /* 没有写过日志时再调一次也不出错。 */
   d3d12_log_detach();

   d3d12_log("after detach");
   D3D12_LOG_ONCE("detach reason", "once line before detach");
   CHECK(sink_count("d3d12umd log open") == 2);
   CHECK(sink_contains("after detach"));
   CHECK(sink_count("once line before detach") == 2);
   d3d12_log_set_sink(NULL, NULL);
}

/* 用例 1：同一调用点、同一原因连续 1,000 次只写 1 行，汇总行的次数是 1000。 */
static void
case_once_thousand(void)
{
   int i;

   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   for (i = 0; i < 1000; i++)
      D3D12_LOG_ONCE("same reason", "open adapter rejected: value=%d", i);
   CHECK(sink_lines == 2); /* open 行 + 第一次的整行 */
   CHECK(sink_contains("d3d12umd log open pid="));
   CHECK(sink_contains("exe="));
   CHECK(sink_contains("verbose=0 cap=1048576"));
   CHECK(sink_count("open adapter rejected") == 1);
   CHECK(sink_contains("value=0"));   /* 写的是第一次触发的取值 */
   CHECK(sink_count("value=1\n") == 0);

   sink_clear();
   d3d12_log_summary("UnitTest");
   CHECK(sink_lines == 1);
   CHECK(sink_contains(
      "summary UnitTest: case_once_thousand:same reason x1000"));
   d3d12_log_set_sink(NULL, NULL);
}

/* 用例 2：两个原因各写自己的第一行，汇总行各自列出。 */
static void
case_once_two_reasons(void)
{
   int i;

   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   for (i = 0; i < 2; i++) {
      D3D12_LOG_ONCE("reason alpha", "open adapter: reason alpha");
      D3D12_LOG_ONCE("reason beta", "open adapter: reason beta");
   }
   CHECK(sink_lines == 3); /* open 行 + 两个原因各一行 */
   CHECK(sink_count("reason alpha") == 1);
   CHECK(sink_count("reason beta") == 1);

   sink_clear();
   d3d12_log_summary("UnitTest");
   CHECK(sink_lines == 1);
   CHECK(sink_contains("case_once_two_reasons:reason alpha x2"));
   CHECK(sink_contains("case_once_two_reasons:reason beta x2"));
   d3d12_log_set_sink(NULL, NULL);
}

/* 用例 2b：键按内容比较，登记时复制。两个内容相同、地址不同的键（一个在栈上
 * 拼出、一个是另一块数组）各写一次，只写出一行，汇总计 x2；拼键的缓冲随后被
 * 改写，计数仍记在原内容上。100 个运行时拼出的不同键（同一块缓冲依次改写）
 * 各写一次，写出 100 行。调用点名同样可以是运行时的串：直接调用
 * d3d12_log_once，用两个内容相同的入口名缓冲各写一次，只写出一行。 */
static void
case_once_runtime_keys(void)
{
   char key_a[32];
   char key_b[32];
   char func_a[32];
   char func_b[32];
   char key[32];
   int i;

   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();

   snprintf(key_a, sizeof(key_a), "%u:%s", 1007u, "invalid");
   memcpy(key_b, key_a, sizeof(key_b));
   CHECK(key_a != key_b);
   D3D12_LOG_ONCE(key_a, "runtime key line A");
   D3D12_LOG_ONCE(key_b, "runtime key line B");
   CHECK(sink_count("runtime key line") == 1);
   CHECK(sink_contains("runtime key line A"));
   /* 调用方改写缓冲之后，登记表里的键仍是原内容。 */
   snprintf(key_a, sizeof(key_a), "overwritten");
   D3D12_LOG_ONCE(key_b, "runtime key line C");
   CHECK(sink_count("runtime key line") == 1);

   for (i = 0; i < 100; i++) {
      snprintf(key, sizeof(key), "format %d", i);
      D3D12_LOG_ONCE(key, "runtime key %d of 100", i);
   }
   CHECK(sink_count("of 100") == 100);
   CHECK(sink_contains("runtime key 0 of 100"));
   CHECK(sink_contains("runtime key 99 of 100"));

   snprintf(func_a, sizeof(func_a), "pfn%s", "CreateHeapAndResource");
   memcpy(func_b, func_a, sizeof(func_b));
   d3d12_log_once(func_a, "entry", "runtime entry line A");
   d3d12_log_once(func_b, "entry", "runtime entry line B");
   CHECK(sink_count("runtime entry line") == 1);

   sink_clear();
   d3d12_log_summary("UnitTest");
   CHECK(sink_contains("case_once_runtime_keys:1007:invalid x3"));
   CHECK(!sink_contains("overwritten"));
   CHECK(sink_contains("pfnCreateHeapAndResource:entry x2"));
   /* 100 个键各计 1 次，不进汇总。 */
   CHECK(!sink_contains("format 0 x"));
   d3d12_log_set_sink(NULL, NULL);
}

/* 用例 2c：d3d12_log_first 第一次写关键行，之后详细开关关闭时只计数、打开时
 * 写详细行；汇总行列出次数。键按内容比较，与 d3d12_log_once 共用登记表。 */
static void
case_first_then_verbose(void)
{
   char key[32];
   int i;

   /* 开关关：三次只写一行关键行，汇总 x3。 */
   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   for (i = 0; i < 3; i++) {
      snprintf(key, sizeof(key), "%s", "created");
      d3d12_log_first("pfnCreateFence", key, "fence %d created", i);
   }
   CHECK(sink_count(" created") == 1);
   CHECK(sink_contains(" K fence 0 created"));
   sink_clear();
   d3d12_log_summary("UnitTest");
   CHECK(sink_contains("pfnCreateFence:created x3"));
   d3d12_log_set_sink(NULL, NULL);

   /* 开关开：第一次关键行，其后两次是详细行。 */
   d3d12_log_reset_for_test();
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   for (i = 0; i < 3; i++)
      d3d12_log_first("pfnCreateFence", "created", "fence %d created", i);
   CHECK(sink_contains(" K fence 0 created"));
   CHECK(sink_contains(" V fence 1 created"));
   CHECK(sink_contains(" V fence 2 created"));
   d3d12_log_set_sink(NULL, NULL);
   env_verbose_delete();
}

/* 用例 2d：登记表随键数增长，没有固定上限。开发板上一个 d3d12probe 进程在建
 * 第一条细分管线之前，格式支持的答复行已登记了 2,038 个以上计数大于 1 的键
 * （pfnCheckMultisampleQualityLevels 每个格式、采样数与标志一个键，共 1,924
 * 个），此后同一原因的"不进缓存"行每建一条管线都写一行（开发板实测 64 行）。
 * 这里先按同样的键形状登记 3,000 个答复键，再对同一原因写两次：只写一行，
 * 汇总计 x2；最早登记的答复键第二次仍只计数。 */
static void
case_once_many_keys(void)
{
   char key[64];
   unsigned i;

   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   for (i = 0; i < 3000; i++) {
      snprintf(key, sizeof(key), "%u:%u:0", i / 5u, 1u << (i % 5u));
      d3d12_log_first("pfnCheckMultisampleQualityLevels", key,
                      "pfnCheckMultisampleQualityLevels: format %u samples %u "
                      "flags 0x0 -> 1",
                      i / 5u, 1u << (i % 5u));
   }
   /* open 行加每个键第一次的关键行（行数按钩子计，三千行超出收集缓冲）。 */
   CHECK(sink_lines == 3001);
   sink_clear();
   d3d12_log_first("pfnCheckMultisampleQualityLevels", "0:1:0",
                   "pfnCheckMultisampleQualityLevels: format 0 samples 1 "
                   "flags 0x0 -> 1");
   CHECK(sink_lines == 0);
   for (i = 0; i < 2; i++)
      d3d12_log_once("pfnCreatePipelineState",
                     "tessellation stages: no cache or library",
                     "pfnCreatePipelineState: graphics pipeline state %u: "
                     "tessellation stages present", i);
   CHECK(sink_count("tessellation stages present") == 1);
   CHECK(sink_lines == 1);
   sink_clear();
   d3d12_log_summary("UnitTest");
   CHECK(sink_count(
      "pfnCreatePipelineState:tessellation stages: no cache or library x2") ==
      1);
   CHECK(sink_count("pfnCheckMultisampleQualityLevels:0:1:0 x2") == 1);
   d3d12_log_set_sink(NULL, NULL);
}

/* 用例 2e：登记表的内存分配失败（单测钩子 d3d12_log_set_test_alloc_fail）。
 * 已登记的键不受影响，仍然只计数；没登记上的新键每次都写出整行、不计数（不同
 * 原因不会合并成一条），d3d12_log_count 返回 0；说明行只写一次，写出那个键与
 * 已登记的键数。分配恢复后新键仍然登记。 */
static void
case_once_alloc_fail(void)
{
   int i;

   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   D3D12_LOG_ONCE("registered before", "registered before the failure");
   d3d12_log_set_test_alloc_fail(1);
   for (i = 0; i < 3; i++) {
      D3D12_LOG_ONCE("registered before", "registered before the failure");
      D3D12_LOG_ONCE("new reason", "new reason line %d", i);
      D3D12_LOG_ONCE("other reason", "other reason line %d", i);
   }
   CHECK(d3d12_log_count("case_once_alloc_fail", "counted key") == 0);
   CHECK(sink_count("registered before the failure") == 1);
   CHECK(sink_count("new reason line ") == 3);
   CHECK(sink_count("other reason line ") == 3);
   CHECK(sink_count(" K log once registry: out of memory registering "
                    "case_once_alloc_fail:new reason with 1 keys registered; "
                    "lines with keys that are not registered are written every "
                    "time and not counted\n") == 1);
   CHECK(sink_count("log once registry: out of memory") == 1);

   d3d12_log_set_test_alloc_fail(0);
   sink_clear();
   D3D12_LOG_ONCE("after recovery", "after recovery line");
   D3D12_LOG_ONCE("after recovery", "after recovery line");
   CHECK(sink_count("after recovery line") == 1);
   CHECK(d3d12_log_count("case_once_alloc_fail", "counted key") == 1);
   sink_clear();
   d3d12_log_summary("UnitTest");
   CHECK(sink_contains("case_once_alloc_fail:registered before x4"));
   CHECK(sink_contains("case_once_alloc_fail:after recovery x2"));
   CHECK(!sink_contains("case_once_alloc_fail:new reason"));

   /* 增长时失败：登记满初始的 256 项，下一个新键要增长两张表，分配失败时原表
    * 保持可用（第一个与最后一个键仍只计数），恢复后增长成功。 */
   {
      char key[32];

      d3d12_log_reset_for_test();
      sink_clear();
      for (i = 0; i < 256; i++) {
         snprintf(key, sizeof(key), "grow %d", i);
         CHECK(d3d12_log_count("case_once_alloc_fail", key) == 1);
      }
      d3d12_log_set_test_alloc_fail(1);
      CHECK(d3d12_log_count("case_once_alloc_fail", "grow 256") == 0);
      CHECK(d3d12_log_count("case_once_alloc_fail", "grow 0") == 2);
      CHECK(d3d12_log_count("case_once_alloc_fail", "grow 255") == 2);
      CHECK(sink_count("out of memory registering case_once_alloc_fail:grow "
                       "256 with 256 keys registered") == 1);
      d3d12_log_set_test_alloc_fail(0);
      CHECK(d3d12_log_count("case_once_alloc_fail", "grow 256") == 1);
      CHECK(d3d12_log_count("case_once_alloc_fail", "grow 256") == 2);
      CHECK(d3d12_log_count("case_once_alloc_fail", "grow 0") == 3);
   }
   d3d12_log_set_sink(NULL, NULL);
}

/* 用例 3：达到上限时写一行说明，同一上限下其后的关键行、详细行与汇总行丢弃。
 * 填充用普通关键行（"只写一次"的计数行不会重复写，填不满上限）；先登记一个
 * 计数大于 1 的调用点，让"汇总行也丢弃"的断言有意义。写满之后错误行与
 * "只写一次"的首行走余量（单测余量 512 字节，在 reset 之后设）照写，
 * d3d12_log_first 的首行不走余量；继续写错误行直到余量用尽，写一行余量说明
 * （上限加余量 1536 字节），其后错误行与"只写一次"的首行也丢弃。以前写满即
 * 永久丢弃，错误行一行都留不下（ISS-D12-LOAD-LOG-T557）。 */
static void
case_cap(void)
{
   int i;
   int before;

   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_log_set_test_cap(1024);
   d3d12_log_set_test_reserve(512);
   sink_clear();
   D3D12_LOG_ONCE("cap counter", "counter first line, call=%d", 1);
   D3D12_LOG_ONCE("cap counter", "counter first line, call=%d", 2);
   for (i = 0; i < 40; i++)
      d3d12_log("filler line to consume the cap budget, index=%d", i);
   /* 放不下的第一行触发那一行说明；之前至少写过 open 行与若干填充行。 */
   CHECK(sink_lines >= 3);
   CHECK(sink_count("filler line") >= 1);
   /* 说明行也走常规前缀+行尾换行（与行格式一致），断言带上" K "与行尾换行。 */
   CHECK(sink_count(" K log cap reached (1024 bytes), further key and verbose "
                    "lines dropped\n") == 1);
   CHECK(sink_count("counter first line") == 1);

   /* 关键行与详细行丢弃。 */
   before = sink_lines;
   d3d12_log("after cap, key line must be dropped");
   d3d12_log_verbose("after cap, verbose line must be dropped");
   CHECK(sink_lines == before);

   /* 错误行走余量，照写。 */
   d3d12_log_error("after cap, error line is kept");
   CHECK(sink_count(" E after cap, error line is kept\n") == 1);
   CHECK(sink_lines == before + 1);

   /* "只写一次"的新原因：首行走余量写出一次，第二次只计数。 */
   D3D12_LOG_ONCE("cap once after", "after cap, once first line is kept");
   D3D12_LOG_ONCE("cap once after", "after cap, once first line is kept");
   CHECK(sink_count(" K after cap, once first line is kept\n") == 1);
   CHECK(sink_lines == before + 2);

   /* d3d12_log_first 的首行是常规行，不走余量。 */
   d3d12_log_first("case_cap", "first after",
                   "after cap, first line of d3d12_log_first is dropped");
   CHECK(sink_count("d3d12_log_first is dropped") == 0);
   CHECK(sink_lines == before + 2);

   /* 继续写错误行直到余量用尽：余量说明行恰好一次，其后错误行不再写。 */
   for (i = 0; i < 40; i++)
      d3d12_log_error("reserve filler error line, index=%d", i);
   CHECK(sink_count("reserve filler error line") >= 1);
   CHECK(sink_count("reserve filler error line") < 40);
   CHECK(sink_count(" K log reserve reached (1536 bytes), further lines "
                    "dropped\n") == 1);
   before = sink_lines;
   d3d12_log_error("after reserve, error line must be dropped");
   D3D12_LOG_ONCE("cap once after reserve",
                  "after reserve, once first line must be dropped");
   CHECK(sink_lines == before);
   CHECK(sink_count("log reserve reached") == 1);
   CHECK(sink_count("log cap reached") == 1);

   sink_clear();
   d3d12_log_summary("UnitTest"); /* 有可汇总的调用点，但仍被上限拦下 */
   CHECK(sink_lines == 0);
   d3d12_log_set_sink(NULL, NULL);
   d3d12_log_set_test_cap(0);
   d3d12_log_set_test_reserve(0);
}

/* 用例 3b：写满之后运行中打开详细开关（环境变量；单测上限只在开关关闭时生效，
 * 打开后是真实的 64 MiB），5 s 复核拨到已到期：开关行写出，其后的关键行与详细行
 * 恢复写入。再关掉开关：开关行（走余量）写出，上限回到 1024，关键行按原上限仍
 * 丢弃，上限说明行全程只写一次。以前写满之后打开开关也恢复不了。 */
static void
case_cap_verbose_recover(void)
{
   const char *on;
   const char *key;
   int i;
   int before;

   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_log_set_test_cap(1024);
   sink_clear();
   for (i = 0; i < 40; i++)
      d3d12_log("recover filler line to consume the cap budget, index=%d", i);
   CHECK(sink_count(" K log cap reached (1024 bytes)") == 1);
   before = sink_lines;
   d3d12_log("before switch on, key line must be dropped");
   d3d12_log_verbose("before switch on, verbose line must be dropped");
   CHECK(sink_lines == before);

   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   d3d12_log_expire_recheck_for_test();
   d3d12_log("after switch on, key line is written");
   d3d12_log_verbose("after switch on, verbose line is written");
   CHECK(sink_count(" K verbose switch on (source env), cap=67108864\n") == 1);
   CHECK(sink_count(" K after switch on, key line is written\n") == 1);
   CHECK(sink_count(" V after switch on, verbose line is written\n") == 1);
   on = strstr(sink_buf, "verbose switch on");
   key = strstr(sink_buf, "after switch on, key line");
   CHECK(on != NULL && key != NULL && on < key);

   env_verbose_delete();
   d3d12_log_expire_recheck_for_test();
   d3d12_log("after switch off, key line must be dropped");
   CHECK(sink_count(" K verbose switch off (source none), cap=1024\n") == 1);
   CHECK(sink_count("after switch off, key line must be dropped") == 0);
   CHECK(sink_count("log cap reached") == 1);

   d3d12_log_set_sink(NULL, NULL);
   d3d12_log_set_test_cap(0);
   env_verbose_delete();
}

/* 用例 10："前 N 条写关键行，之后计数"（d3d12_log_first_n）。开关关时同一键调
 * 20 次：前 8 次写关键行，第 16 次写一行计数行（原文核对），其余只计数，汇总
 * x20。开关开时前 8 次关键行、其后 12 次详细行，计数行同样在第 16 次、排在
 * 第 16 条详细行之前。_wanted 形式：前 8 次回 1 且是关键行；开关关时第 9 次回 0；
 * 运行中打开开关后回 1 且是详细行；登记失败（计数 0）时照写关键行。 */
static void
case_first_n(void)
{
   static const char count16[] =
      " K pfnCreateThing:thing x16 so far, only the first 8 are written as "
      "key lines (the verbose switch writes each one)\n";
   const char *v15;
   const char *c16;
   const char *v16;
   int key_line;
   int i;

   /* 开关关。 */
   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   for (i = 1; i <= 20; i++)
      d3d12_log_first_n("pfnCreateThing", "thing", "thing %d built", i);
   CHECK(sink_count(" K thing ") == 8);
   CHECK(sink_contains(" K thing 1 built\n"));
   CHECK(sink_contains(" K thing 8 built\n"));
   CHECK(sink_count("thing 9 built") == 0);
   CHECK(sink_count(" V ") == 0);
   CHECK(sink_count(" so far, only the first 8") == 1);
   CHECK(sink_count(count16) == 1);
   CHECK(sink_lines == 1 + 8 + 1); /* open 行 + 8 行关键行 + 1 行计数行 */
   sink_clear();
   d3d12_log_summary("UnitTest");
   CHECK(sink_contains("summary UnitTest: pfnCreateThing:thing x20"));
   d3d12_log_set_sink(NULL, NULL);

   /* 开关开。 */
   d3d12_log_reset_for_test();
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   for (i = 1; i <= 20; i++)
      d3d12_log_first_n("pfnCreateThing", "thing", "thing %d built", i);
   CHECK(sink_count(" K thing ") == 8);
   CHECK(sink_count(" V thing ") == 12);
   CHECK(sink_contains(" K thing 8 built\n"));
   CHECK(sink_contains(" V thing 9 built\n"));
   CHECK(sink_contains(" V thing 20 built\n"));
   CHECK(sink_count(count16) == 1);
   CHECK(sink_count(" so far, only the first 8") == 1);
   v15 = strstr(sink_buf, " V thing 15 built");
   c16 = strstr(sink_buf, "x16 so far");
   v16 = strstr(sink_buf, " V thing 16 built");
   CHECK(v15 != NULL && c16 != NULL && v16 != NULL && v15 < c16 && c16 < v16);
   d3d12_log_set_sink(NULL, NULL);
   env_verbose_delete();

   /* _wanted 形式。 */
   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   for (i = 1; i <= 8; i++) {
      key_line = -1;
      CHECK(d3d12_log_first_n_wanted("pfnCreateGroup", "group", &key_line) == 1);
      CHECK(key_line == 1);
   }
   key_line = -1;
   CHECK(d3d12_log_first_n_wanted("pfnCreateGroup", "group", &key_line) == 0);
   CHECK(key_line == 0);
   for (i = 10; i <= 16; i++)
      CHECK(d3d12_log_first_n_wanted("pfnCreateGroup", "group", &key_line) == 0);
   CHECK(sink_count(" K pfnCreateGroup:group x16 so far, only the first 8 are "
                    "written as key lines") == 1);
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   d3d12_log_expire_recheck_for_test();
   key_line = -1;
   CHECK(d3d12_log_first_n_wanted("pfnCreateGroup", "group", &key_line) == 1);
   CHECK(key_line == 0);
   CHECK(sink_count("verbose switch on (source env)") == 1);
   env_verbose_delete();
   d3d12_log_expire_recheck_for_test();
   /* 登记失败：没有计数，照写关键行。 */
   d3d12_log_set_test_alloc_fail(1);
   key_line = -1;
   CHECK(d3d12_log_first_n_wanted("pfnCreateGroup", "not registered",
                                  &key_line) == 1);
   CHECK(key_line == 1);
   d3d12_log_set_test_alloc_fail(0);
   d3d12_log_set_sink(NULL, NULL);
}

/* 汇总行拆行与只登记的计数。条目取开发板上那一行汇总的实际内容
 * （开发板实测）：那一行
 * 列到第 28 条 d3d12_caps_get:1059 时装不下，留下半条 "x" 并丢掉其后的条目。这里
 * 输入那 28 条（次数照抄，1059 补全为 x4），再加 1082 与六个着色器、管线状态的
 * 桩各 x4，共 35 条：每条恰好出现一次、不截断，拆成首行与续行，每行不超过
 * D3D12_LOG_LINE_MAX。 */
static void
case_summary_split(void)
{
   static const struct {
      const char *func;
      const char *key;
      unsigned long count;
   } board[] = {
      { "d3d12_policy_gate", "denylist file", 4 },
      { "d3d12_policy_log_result", "accept env", 4 },
      { "d3d12_caps_get", "1074:answer", 4 },
      { "pfnGetSupportedVersions", "supported versions", 8 },
      { "d3d12_caps_get", "1006:answer", 4 },
      { "d3d12_caps_get", "1077:answer", 4 },
      { "d3d12_caps_get", "1078:answer", 4 },
      { "d3d12_caps_get", "1079:answer", 4 },
      { "d3d12_caps_get", "1080:answer", 4 },
      { "d3d12_caps_get", "1081:answer", 4 },
      { "d3d12_caps_get", "1013:answer", 4 },
      { "d3d12_caps_get", "1087:answer", 4 },
      { "d3d12_caps_get", "1088:answer", 4 },
      { "d3d12_caps_get", "1004:answer", 4 },
      { "d3d12_caps_get", "1012:answer", 8 },
      { "d3d12_ddi_tables_get_optional", "return 0 tables", 4 },
      { "d3d12_ddi_tables_fill", "0:filled", 4 },
      { "d3d12_ddi_tables_fill", "1:filled", 4 },
      { "d3d12_ddi_tables_fill", "2:filled", 4 },
      { "d3d12_ddi_tables_fill", "27:filled", 4 },
      { "ddi_stub_log_no_feature", "pfnGetSupportedExtendedFeatures", 4 },
      { "d3d12_caps_get", "1005:answer", 4 },
      { "d3d12_caps_get", "1062:answer", 4 },
      { "d3d12_caps_get", "1067:answer", 4 },
      { "ddi_stub_log_node_map", "pfnQueryNodeMap", 4 },
      { "d3d12_caps_get", "1002:answer", 4 },
      { "d3d12_caps_get", "1003:answer", 4 },
      { "d3d12_caps_get", "1059:answer", 4 },
      { "d3d12_caps_get", "1082:answer", 4 },
      { "ddi_trace", "pfnCalcPrivateShaderSize", 4 },
      { "ddi_trace", "pfnCreateComputeShader", 4 },
      { "ddi_trace", "pfnCalcPrivatePipelineStateSize", 4 },
      { "ddi_trace", "pfnCreatePipelineState", 4 },
      { "ddi_trace", "pfnDestroyShader", 4 },
      { "ddi_trace", "pfnDestroyPipelineState", 4 },
   };
   char entry[128];
   const char *line;
   size_t i;
   unsigned long c;
   int summary_lines = 0;

   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();

   /* 只登记不写行：返回含本次的累计次数，open 行照写。 */
   for (i = 0; i < sizeof(board) / sizeof(board[0]); i++) {
      for (c = 1; c <= board[i].count; c++)
         CHECK(d3d12_log_count(board[i].func, board[i].key) == c);
   }
   CHECK(sink_lines == 1);
   CHECK(sink_contains("d3d12umd log open pid="));

   sink_clear();
   d3d12_log_summary("CloseAdapter");
   for (i = 0; i < sizeof(board) / sizeof(board[0]); i++) {
      snprintf(entry, sizeof(entry), " %s:%s x%lu", board[i].func,
               board[i].key, board[i].count);
      CHECK(sink_count(entry) == 1);
      if (sink_count(entry) != 1)
         fprintf(stderr, "summary entry missing or repeated:%s\n", entry);
   }
   CHECK(sink_count(" K summary CloseAdapter: ") == 1);
   CHECK(sink_count(" K summary CloseAdapter (continued): ") >= 1);
   CHECK(sink_count("...") == 0);
   CHECK(sink_count(" x\n") == 0);
   /* 每行不超过整行上限；汇总行数与收集到的行数一致。 */
   for (line = sink_buf; *line != '\0';) {
      const char *nl = strchr(line, '\n');
      size_t len = nl ? (size_t)(nl - line) + 1 : strlen(line);
      const char *hit = strstr(line, " K summary CloseAdapter");

      CHECK(len <= D3D12_LOG_LINE_MAX);
      if (hit != NULL && hit < line + len)
         summary_lines++;
      line += len;
   }
   CHECK(summary_lines == sink_lines);
   CHECK(sink_lines >= 2);
   d3d12_log_set_sink(NULL, NULL);
}

/* 旁路文件的路径：缺省在日志目录，单测钩子换目录；缓冲不够时返回 0、置空串。 */
static void
case_side_path(void)
{
   char path[260];
   char want[260];
   unsigned long pid = (unsigned long)GetCurrentProcessId();

   snprintf(want, sizeof(want), "C:\\rock5t\\tmp\\d3d12umd-%lu-cs1.hex", pid);
   CHECK(d3d12_log_side_path(path, sizeof(path), "cs1.hex") == strlen(want));
   CHECK(strcmp(path, want) == 0);

   d3d12_log_set_test_side_dir("D:\\unit");
   snprintf(want, sizeof(want), "D:\\unit\\d3d12umd-%lu-cs1.hex", pid);
   CHECK(d3d12_log_side_path(path, sizeof(path), "cs1.hex") == strlen(want));
   CHECK(strcmp(path, want) == 0);
   d3d12_log_set_test_side_dir(NULL);

   CHECK(d3d12_log_side_path(path, 12, "cs1.hex") == 0);
   CHECK(path[0] == '\0');
}

/* 日志文件打不开时的说明行（win32_umd_common/UmdLogOpenText.h，两个前端共用）：
 * - 错误码取自本机 CreateFileA 的真实返回：目录不存在时的 GetLastError（3，
 *   ERROR_PATH_NOT_FOUND），与日志模块打开 C:\rock5t\tmp 下文件时的调用形式相同；
 * - 另输入 5（ERROR_ACCESS_DENIED，沙箱进程没有写权限时的取值 [推断]）；
 * - 缓冲装不下时截断，仍以换行结尾；缓冲为空或过短时返回 0。 */
static void
case_open_fail_text(void)
{
   const char *dir_missing = "C:\\rock5t-unit-no-such-dir\\d3d12umd-1.log";
   char text[D3D12_LOG_LINE_MAX + 1];
   char want[D3D12_LOG_LINE_MAX + 1];
   char small[40];
   unsigned long error;
   HANDLE h;
   size_t n;

   h = CreateFileA(dir_missing, FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
                   OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
   error = (unsigned long)GetLastError();
   CHECK(h == INVALID_HANDLE_VALUE);
   if (h != INVALID_HANDLE_VALUE)
      CloseHandle(h);
   CHECK(error == ERROR_PATH_NOT_FOUND);

   n = umd_log_open_fail_text(text, sizeof(text), "d3d12umd", dir_missing,
                              error, D3D12_LOG_OPEN_FAIL_FALLBACK);
   snprintf(want, sizeof(want),
            "d3d12umd: cannot open the log file %s (CreateFileA failed, "
            "GetLastError=3); key and error lines go to OutputDebugStringA "
            "only, verbose lines are dropped\n",
            dir_missing);
   CHECK(n == strlen(want));
   CHECK(strcmp(text, want) == 0);

   n = umd_log_open_fail_text(text, sizeof(text), "d3d12umd",
                              "C:\\rock5t\\tmp\\d3d12umd-7824.log",
                              ERROR_ACCESS_DENIED,
                              D3D12_LOG_OPEN_FAIL_FALLBACK);
   CHECK(n == strlen(text));
   CHECK(strstr(text, "C:\\rock5t\\tmp\\d3d12umd-7824.log") != NULL);
   CHECK(strstr(text, "GetLastError=5);") != NULL);

   n = umd_log_open_fail_text(small, sizeof(small), "d3d12umd", dir_missing,
                              error, D3D12_LOG_OPEN_FAIL_FALLBACK);
   CHECK(n == sizeof(small) - 1);
   CHECK(strlen(small) == sizeof(small) - 1);
   CHECK(small[sizeof(small) - 2] == '\n');

   CHECK(umd_log_open_fail_text(NULL, 10, "d3d12umd", dir_missing, error,
                                "") == 0);
   CHECK(umd_log_open_fail_text(small, 1, "d3d12umd", dir_missing, error,
                                "") == 0);
}

/* 读出整个文件（以 '\0' 结尾）。日志模块持有写句柄、共享方式只放行读，这里按
 * 读打开并放行读写。返回字节数，打不开时为 0。 */
static size_t
file_read_all(const char *path, char *buf, size_t size)
{
   HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
   DWORD got = 0;

   buf[0] = '\0';
   if (h == INVALID_HANDLE_VALUE)
      return 0;
   if (!ReadFile(h, buf, (DWORD)(size - 1), &got, NULL))
      got = 0;
   CloseHandle(h);
   buf[got] = '\0';
   return got;
}

/* 新建（或覆盖）文件并写入 text，成功返回 1。 */
static int
file_write_all(const char *path, const char *text)
{
   HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, NULL);
   DWORD put = 0;
   BOOL ok;

   if (h == INVALID_HANDLE_VALUE)
      return 0;
   ok = WriteFile(h, text, (DWORD)strlen(text), &put, NULL);
   CloseHandle(h);
   return ok && put == strlen(text);
}

/* 子串在 text 里出现的次数。 */
static int
text_count(const char *text, const char *sub)
{
   size_t n = strlen(sub);
   int c = 0;

   while ((text = strstr(text, sub)) != NULL) {
      c++;
      text += n;
   }
   return c;
}

/* 子串出现在 text 的第一行里。 */
static int
first_line_has(const char *text, const char *sub)
{
   const char *nl = strchr(text, '\n');
   const char *p = strstr(text, sub);

   return p != NULL && (nl == NULL || p < nl);
}

/* 用例 9：进程号复用。开发板实测：-dbt -coldcache 的探针是 pid 6580，取回的
 * 日志开头是前一天同为 pid 6580 的 glbench.exe 写的一段：open 行没有 start=，
 * 8 台设备各一行 misses=0 的汇总，判据把它们当成本次读数。这里把那两行的进程号换成本
 * 测试进程的（文件名按本进程取），汇总行重复到超过单测上限，经单测目录钩子真写
 * 文件：
 * - 本进程第一次写日志时截断旧文件：第一行是本进程的 open 行（带 start=），旧行
 *   一行不剩；上限从 0 起算，不写上限说明行（以前追加时只写得下这一行）。
 * - 驱动 DLL 卸载后重新装载（d3d12_log_detach）：第一行是本进程的 open 行，接在
 *   末尾写，前一段保留。
 * - 新版驱动的旧进程（同一进程号、start 差 1）留下的文件同样截断。
 * - 规则头 d3d12_log_head_is_self 的边界：进程号前缀相同（6580 与 65800、658）、
 *   start 差 1、没有 start=、空串与空指针都不算本进程。 */
static void
case_pid_reuse(void)
{
   static const char board_summary[] =
      "15:21:44.211 t3724 K shader cache summary: device 00000204C01C2BE0 "
      "lookups=2 hits=2 misses=0 stores=0 lookup failures=0 store failures=0 "
      "disabled=0 deferred stores=0 pair mismatches=0\n";
   static const char probe_head[] =
      "13:32:27.349 t10648 K d3d12umd log open pid=6580 "
      "start=133780000000000000 exe=d3d12probe.exe verbose=1 cap=67108864";
   static char old[8192];
   static char text[16384];
   unsigned long pid = (unsigned long)GetCurrentProcessId();
   unsigned long long start = 0;
   FILETIME created, exited, kernel, user;
   char dir[MAX_PATH];
   char path[MAX_PATH];
   char own[128];
   size_t n;

   if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
      start = ((unsigned long long)created.dwHighDateTime << 32) |
              created.dwLowDateTime;
   n = GetTempPathA(sizeof(dir), dir);
   CHECK(n > 0 && n < sizeof(dir) - 32);
   snprintf(dir + n, sizeof(dir) - n, "d3d12_log_test-%lu", pid);
   CreateDirectoryA(dir, NULL); /* 上一次失败留下时已在 */
   snprintf(path, sizeof(path), "%s\\d3d12umd-%lu.log", dir, pid);
   snprintf(own, sizeof(own), " K d3d12umd log open pid=%lu start=%llu exe=",
            pid, start);

   /* 旧进程的一段：open 行 + 汇总行，写到 3 KiB 以上（单测上限 2 KiB）。 */
   n = (size_t)snprintf(old, sizeof(old),
                        "15:21:43.353 t3724 K d3d12umd log open pid=%lu "
                        "exe=glbench.exe verbose=0 cap=1048576\n",
                        pid);
   while (n < 3072)
      n += (size_t)snprintf(old + n, sizeof(old) - n, "%s", board_summary);
   CHECK(file_write_all(path, old));

   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(NULL, NULL);
   d3d12_log_set_test_cap(2048);
   d3d12_log_set_test_dir(dir);

   d3d12_log("pid reuse: first line of this process");
   file_read_all(path, text, sizeof(text));
   CHECK(first_line_has(text, own));
   CHECK(strstr(text, "glbench.exe") == NULL);
   CHECK(strstr(text, "misses=0") == NULL);
   CHECK(strstr(text, "log cap reached") == NULL);
   CHECK(text_count(text, " K pid reuse: first line of this process\n") == 1);
   CHECK(text_count(text, "\n") == 2);

   /* 驱动 DLL 卸载后重新装载：同一进程，接在末尾写。 */
   d3d12_log_detach();
   d3d12_log("pid reuse: after reload");
   file_read_all(path, text, sizeof(text));
   CHECK(first_line_has(text, own));
   CHECK(text_count(text, own) == 2);
   CHECK(text_count(text, " K pid reuse: first line of this process\n") == 1);
   CHECK(text_count(text, " K pid reuse: after reload\n") == 1);
   CHECK(text_count(text, "\n") == 4);

   /* 新版驱动的旧进程：同一进程号，open 行带 start=，但比本进程早 1。 */
   d3d12_log_reset_for_test(); /* 关句柄 */
   snprintf(old, sizeof(old),
            "15:21:43.353 t3724 K d3d12umd log open pid=%lu start=%llu "
            "exe=glbench.exe verbose=0 cap=1048576\n%s",
            pid, start - 1, board_summary);
   CHECK(file_write_all(path, old));
   d3d12_log("pid reuse: after a newer driver's process");
   file_read_all(path, text, sizeof(text));
   CHECK(first_line_has(text, own));
   CHECK(strstr(text, "glbench.exe") == NULL);
   CHECK(text_count(text, "\n") == 2);

   /* 规则头：只有进程号与 start 都整段相同才算本进程。 */
   CHECK(d3d12_log_head_is_self(probe_head, 6580ul, 133780000000000000ull));
   CHECK(!d3d12_log_head_is_self(probe_head, 6580ul, 133780000000000001ull));
   CHECK(!d3d12_log_head_is_self(probe_head, 65800ul, 133780000000000000ull));
   CHECK(!d3d12_log_head_is_self(probe_head, 658ul, 133780000000000000ull));
   CHECK(d3d12_log_head_is_self("d3d12umd log open pid=7 start=5", 7ul, 5ull));
   CHECK(!d3d12_log_head_is_self("d3d12umd log open pid=7 start=55", 7ul, 5ull));
   CHECK(!d3d12_log_head_is_self(
      "15:21:43.353 t3724 K d3d12umd log open pid=6580 exe=glbench.exe "
      "verbose=0 cap=1048576",
      6580ul, 0ull));
   CHECK(!d3d12_log_head_is_self("", 6580ul, 0ull));
   CHECK(!d3d12_log_head_is_self(NULL, 6580ul, 0ull));

   d3d12_log_reset_for_test();
   d3d12_log_set_test_dir(NULL);
   CHECK(DeleteFileA(path));
   CHECK(RemoveDirectoryA(dir));
}

/* 关键级独立通道（pan_wddm_keylog.h，UMC-KMOD.T564）与主日志的联合用例：
 * 主日志 cap=1024 写满（log cap reached）后普通关键行全被丢，关键通道的
 * heap-create 首行仍写出，且主日志之后的行继续被丢。 */
static char klog_buf[64 * 1024];
static size_t klog_len;

static void
klog_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (klog_len + n + 1 <= sizeof(klog_buf)) {
      memcpy(klog_buf + klog_len, line, n + 1);
      klog_len += n;
   }
}

static void
klog_clear(void)
{
   klog_buf[0] = '\0';
   klog_len = 0;
}

static void
case_keylog_after_cap(void)
{
   struct pan_wddm_keylog_heap_create_info e = {
      .dev = (const void *)(uintptr_t)0x11,
      .heap = (const void *)(uintptr_t)0x22,
      .h_rt_resource = (const void *)(uintptr_t)0x55,
      .size = 0x3d10000,
      .address = 0x7ff000000000ull,
      .pool = 0,
      .cpu_page = 0,
      .flags = 0x1,
      .h_allocation = 0x1234,
      .create_at = 0,
      .heap_name = "data",
      .owned = 1,
      .runtime_residency = 1,
   };
   int lines_before;

   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   d3d12_log_set_test_cap(1024);
   d3d12_log_set_test_reserve(256);

   pan_wddm_keylog_reset_for_test();
   pan_wddm_keylog_set_sink(klog_collect, NULL);
   klog_clear();
   pan_wddm_keylog_set_test_now(100000, 12 * 3600);

   for (int i = 0; i < 60; i++)
      d3d12_log("keylog union filler %d: payload payload payload payload", i);
   CHECK(sink_contains("log cap reached (1024 bytes)"));

   lines_before = sink_lines;
   d3d12_log("keylog union after cap: dropped by the main log");
   CHECK(sink_lines == lines_before);
   CHECK(!sink_contains("keylog union after cap"));

   pan_wddm_keylog_heap_create(&e);
   CHECK(strstr(klog_buf, "heap-create first:") != NULL);
   CHECK(strstr(klog_buf, "size=64028672(0x3d10000)") != NULL);
   CHECK(!sink_contains("heap-create"));

   lines_before = sink_lines;
   d3d12_log("keylog union second after cap: still dropped");
   CHECK(sink_lines == lines_before);
   CHECK(!sink_contains("keylog union second after cap"));

   /* 把关键通道的 summary 写进 klog 收集器，收尾干净。 */
   pan_wddm_keylog_summary("union", 0);
   CHECK(strstr(klog_buf, "keylog summary heap-create: n=1") != NULL);

   pan_wddm_keylog_set_sink(NULL, NULL);
   pan_wddm_keylog_reset_for_test();
   d3d12_log_set_sink(NULL, NULL);
   d3d12_log_reset_for_test();
   env_verbose_delete();
}

/* 单行截断：整行不超过 D3D12_LOG_LINE_MAX，行末写"..."。 */
static void
case_truncate(void)
{
   char big[3000];
   const char *second;
   const char *last;
   size_t len;

   memset(big, 'x', sizeof(big) - 1);
   big[sizeof(big) - 1] = '\0';
   d3d12_log_reset_for_test();
   env_verbose_delete();
   d3d12_log_set_sink(sink_collect, NULL);
   sink_clear();
   d3d12_log("long body: %s", big);
   CHECK(sink_lines == 2); /* open 行 + 截断行 */
   second = strchr(sink_buf, '\n');
   CHECK(second != NULL);
   second++;
   last = strrchr(sink_buf, '\n');
   CHECK(last != NULL && last > second);
   len = (size_t)(last - second);
   CHECK(len > 900);                    /* 确实截断了，不是原样写出 */
   CHECK(len <= D3D12_LOG_LINE_MAX);    /* 整行（含前缀）不超上限 */
   CHECK(last[-3] == '.' && last[-2] == '.' && last[-1] == '.');
   d3d12_log_set_sink(NULL, NULL);
}

int
main(void)
{
   case_rules();
   case_flush_rule();
   case_env_values();
   case_verbose_switch();
   case_once_thousand();
   case_once_two_reasons();
   case_once_runtime_keys();
   case_first_then_verbose();
   case_once_many_keys();
   case_once_alloc_fail();
   case_cap();
   case_cap_verbose_recover();
   case_first_n();
   case_keylog_after_cap();
   case_truncate();
   case_summary_split();
   case_side_path();
   case_open_fail_text();
   case_detach();
   case_pid_reuse();

   /* 收尾：摘掉钩子、清状态、删掉本进程设的开关变量。 */
   d3d12_log_set_sink(NULL, NULL);
   d3d12_log_reset_for_test();
   env_verbose_delete();

   printf("d3d12_log_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
