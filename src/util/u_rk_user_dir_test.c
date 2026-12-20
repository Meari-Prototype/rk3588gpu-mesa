/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 用户态驱动日志目录的拼接，主机单测。
 *
 * 拼接（rk_user_join_path）是纯函数，输入用系统临时目录的两种真实写法（带结尾的
 * 分隔符、不带；反斜杠与正斜杠）、空目录名、空文件名、刚好放满与放不下的缓冲。
 * rk_user_log_dir 走一次系统接口：Windows 上应得到"临时目录\RK3588"，非 Windows
 * 上回 false。取目录失败不算错，调用方按"日志不开"处理。
 * 文档：UMC
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "util/u_rk_user_dir.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static void
test_join(void)
{
   char buf[64];

   memset(buf, 0x7f, sizeof buf);
   CHECK(rk_user_join_path(buf, sizeof buf, "C:\\Temp\\", "rk.log"),
         "a trailing backslash was rejected");
   CHECK(strcmp(buf, "C:\\Temp\\rk.log") == 0, "got '%s'", buf);

   CHECK(rk_user_join_path(buf, sizeof buf, "C:\\Temp", "rk.log"),
         "a directory without a trailing backslash was rejected");
   CHECK(strcmp(buf, "C:\\Temp\\rk.log") == 0, "got '%s'", buf);

   CHECK(rk_user_join_path(buf, sizeof buf, "C:/Temp/", "rk.log"),
         "a forward slash was rejected");
   CHECK(strcmp(buf, "C:/Temp\\rk.log") == 0, "got '%s'", buf);

   /* 空叶子与空目录都回 false，缓冲原样不动 */
   memset(buf, 0x5a, sizeof buf);
   CHECK(!rk_user_join_path(buf, sizeof buf, "C:\\Temp", ""),
         "an empty leaf was accepted");
   CHECK(!rk_user_join_path(buf, sizeof buf, "", "rk.log"),
         "an empty directory was accepted");
   CHECK(!rk_user_join_path(buf, sizeof buf, "\\\\", "rk.log"),
         "a directory of separators only was accepted");
   CHECK(buf[0] == 0x5a, "the buffer was written on a rejected join");

   /* 缓冲：刚好放得下（含结尾 NUL）与差一个字节。"C:\Temp\abcdefghij" 连同结尾
    * NUL 是 19 字节 */
   CHECK(!rk_user_join_path(buf, 0, "C:\\Temp", "rk.log"),
         "a zero size was accepted");
   CHECK(rk_user_join_path(buf, 19, "C:\\Temp", "abcdefghij"),
         "an exactly fitting buffer was rejected");
   CHECK(strcmp(buf, "C:\\Temp\\abcdefghij") == 0, "got '%s'", buf);
   CHECK(!rk_user_join_path(buf, 18, "C:\\Temp", "abcdefghij"),
         "a buffer one byte short was accepted");

   CHECK(!rk_user_join_path(NULL, 64, "C:\\Temp", "rk.log"),
         "a NULL buffer was accepted");
   CHECK(!rk_user_join_path(buf, sizeof buf, NULL, "rk.log"),
         "a NULL directory was accepted");
   CHECK(!rk_user_join_path(buf, sizeof buf, "C:\\Temp", NULL),
         "a NULL leaf was accepted");
}

static void
test_system_dir(void)
{
   char dir[512];
   char path[512];

#ifdef _WIN32
   CHECK(rk_user_log_dir(dir, sizeof dir), "the system temp directory was not returned");
   CHECK(strlen(dir) > 7 && strcmp(dir + strlen(dir) - 7, "\\RK3588") == 0,
         "the log directory does not end in \\RK3588: '%s'", dir);
   CHECK(dir[0] != '\0' && dir[strlen(dir) - 1] != '\\',
         "the log directory ends with a separator: '%s'", dir);

   CHECK(rk_user_log_path(path, sizeof path, "d3d10umd-1234.log"),
         "a log path was not built");
   CHECK(strlen(path) >= 18 && strcmp(path + strlen(path) - 18, "\\d3d10umd-1234.log") == 0,
         "the log path leaf is wrong: '%s'", path);

   CHECK(!rk_user_log_path(path, sizeof path, ""), "an empty leaf was accepted");
#else
   /* 非 Windows 档不取目录，调用方按"日志不开"处理 */
   CHECK(!rk_user_log_dir(dir, sizeof dir), "a log directory was returned off Windows");
   CHECK(!rk_user_log_path(path, sizeof path, "rk.log"),
         "a log path was built off Windows");
#endif
}

int
main(void)
{
   test_join();
   test_system_dir();

   if (failures) {
      printf("u_rk_user_dir: %d failure(s)\n", failures);
      return 1;
   }
   printf("u_rk_user_dir: all checks passed\n");
   return 0;
}
