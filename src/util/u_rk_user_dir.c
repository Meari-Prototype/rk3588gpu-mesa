/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC

#include "util/u_rk_user_dir.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

/* 去掉结尾的分隔符之后的目录长度。'/' 与 '\\' 都算分隔符：调用方传进来的可能是
 * 系统临时目录的两种写法之一。 */
static size_t
rk_user_dir_body_len(const char *dir)
{
   size_t len = strlen(dir);

   while (len > 0 && (dir[len - 1] == '\\' || dir[len - 1] == '/'))
      len--;
   return len;
}

bool
rk_user_join_path(char *buf, size_t size, const char *dir, const char *leaf)
{
   size_t dir_len;
   size_t leaf_len;

   if (buf == NULL || size == 0 || dir == NULL || leaf == NULL)
      return false;

   dir_len = rk_user_dir_body_len(dir);
   leaf_len = strlen(leaf);
   if (dir_len == 0 || leaf_len == 0 || dir_len + 1 + leaf_len + 1 > size)
      return false;

   memcpy(buf, dir, dir_len);
   buf[dir_len] = '\\';
   memcpy(buf + dir_len + 1, leaf, leaf_len + 1);
   return true;
}

#ifdef _WIN32

bool
rk_user_log_dir(char *buf, size_t size)
{
   wchar_t temp[MAX_PATH + 1];
   char narrow[2 * MAX_PATH];
   DWORD got;
   int len;

   if (buf == NULL || size == 0)
      return false;

   /* GetTempPathW 的返回值含结尾的分隔符；缓冲给 MAX_PATH + 1，按文档用返回长度
    * 判是否放得下 */
   got = GetTempPathW(MAX_PATH + 1, temp);
   if (got == 0 || got >= MAX_PATH + 1)
      return false;

   /* 用 ANSI 代码页转窄字符：日志的打开方都用 ANSI 的 fopen / CreateFileA，路径要按
    * 同一个代码页写才打得开 */
   len = WideCharToMultiByte(CP_ACP, 0, temp, -1, narrow, sizeof narrow, NULL, NULL);
   if (len <= 0)
      return false;

   return rk_user_join_path(buf, size, narrow, "RK3588");
}

bool
rk_user_log_path(char *buf, size_t size, const char *leaf)
{
   char dir[MAX_PATH];

   if (leaf == NULL || leaf[0] == '\0')
      return false;
   if (!rk_user_log_dir(dir, sizeof dir))
      return false;
   return rk_user_join_path(buf, size, dir, leaf);
}

#else

bool
rk_user_log_dir(char *buf, size_t size)
{
   (void)buf;
   (void)size;
   return false;
}

bool
rk_user_log_path(char *buf, size_t size, const char *leaf)
{
   (void)buf;
   (void)size;
   (void)leaf;
   return false;
}

#endif
