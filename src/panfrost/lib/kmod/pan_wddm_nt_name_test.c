/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * Win32 命名对象名字换成对象管理器完整路径（pan_wddm_nt_name.h）的主机单测。
 *
 *   - 开发板上按名字导入失败那次的名字 "Local\vkinterop-9292"：会话 0（ssh 登录的
 *     进程所在的会话）换成 \BaseNamedObjects\Local\vkinterop-9292，会话 1 换成
 *     \Sessions\1\BaseNamedObjects\Local\vkinterop-9292；
 *   - "Global\" 前缀与不带前缀的名字同样只加目录前缀；
 *   - 会话号取 32 位最大值、名字取上限 260 个字符时一次装下；261 个字符拒绝；
 *   - NULL、空名字拒绝；输出缓冲正好装下（含结束符）时成功，少一个字符时拒绝。
 * 文档：UMC-KMOD-DEV
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_wddm_nt_name.h"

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

/* ASCII 字符串换成 UTF-16 码元（含结束符） */
static void
to_u16(const char *s, uint16_t *out, size_t cap)
{
   size_t i = 0;

   for (; s[i] != 0 && i + 1 < cap; i++)
      out[i] = (uint16_t)(unsigned char)s[i];
   out[i] = 0;
}

/* UTF-16 输出与 ASCII 期望逐码元比较（含结束符） */
static int
u16_eq(const uint16_t *got, const char *want)
{
   size_t i = 0;

   for (; want[i] != 0; i++) {
      if (got[i] != (uint16_t)(unsigned char)want[i])
         return 0;
   }
   return got[i] == 0;
}

static void
check_case(const char *name, uint32_t session, const char *want)
{
   uint16_t in[PAN_WDDM_NT_NAME_WIN32_MAX + 2];
   uint16_t out[PAN_WDDM_NT_NAME_CHARS];
   size_t len;

   to_u16(name, in, sizeof(in) / sizeof(in[0]));
   memset(out, 0xAB, sizeof(out));
   len = pan_wddm_nt_name_build(in, session, out, PAN_WDDM_NT_NAME_CHARS);
   CHECK(len == strlen(want), "name=%s session=%u len=%zu want=%zu", name,
         (unsigned)session, len, strlen(want));
   CHECK(len != 0 && u16_eq(out, want), "name=%s session=%u want=%s", name,
         (unsigned)session, want);
}

static void
test_board_name(void)
{
   check_case("Local\\vkinterop-9292", 0,
              "\\BaseNamedObjects\\Local\\vkinterop-9292");
   check_case("Local\\vkinterop-9292", 1,
              "\\Sessions\\1\\BaseNamedObjects\\Local\\vkinterop-9292");
}

static void
test_prefixes(void)
{
   check_case("Global\\shared-tex", 0, "\\BaseNamedObjects\\Global\\shared-tex");
   check_case("Global\\shared-tex", 2,
              "\\Sessions\\2\\BaseNamedObjects\\Global\\shared-tex");
   check_case("plain", 12, "\\Sessions\\12\\BaseNamedObjects\\plain");
   check_case("plain", 0, "\\BaseNamedObjects\\plain");
}

static void
test_limits(void)
{
   char name[PAN_WDDM_NT_NAME_WIN32_MAX + 2];
   char want[PAN_WDDM_NT_NAME_CHARS];
   uint16_t in[PAN_WDDM_NT_NAME_WIN32_MAX + 2];
   uint16_t out[PAN_WDDM_NT_NAME_CHARS];

   /* 名字上限 260 个字符、会话号 4294967295：38 + 260 = 298 个字符 */
   memset(name, 'n', PAN_WDDM_NT_NAME_WIN32_MAX);
   name[PAN_WDDM_NT_NAME_WIN32_MAX] = 0;
   snprintf(want, sizeof(want), "\\Sessions\\4294967295\\BaseNamedObjects\\%s",
            name);
   CHECK(strlen(want) == 298, "longest path is %zu characters", strlen(want));
   check_case(name, UINT32_MAX, want);

   /* 261 个字符：超过 Win32 的上限，拒绝 */
   name[PAN_WDDM_NT_NAME_WIN32_MAX] = 'n';
   name[PAN_WDDM_NT_NAME_WIN32_MAX + 1] = 0;
   to_u16(name, in, sizeof(in) / sizeof(in[0]));
   CHECK(pan_wddm_nt_name_build(in, 1, out, PAN_WDDM_NT_NAME_CHARS) == 0,
         "261-character name must be rejected");
}

static void
test_rejects(void)
{
   uint16_t empty[1] = { 0 };
   uint16_t in[32];
   uint16_t out[64];
   /* "\BaseNamedObjects\abc" 是 21 个字符，加结束符要 22 */
   const char *want = "\\BaseNamedObjects\\abc";

   CHECK(pan_wddm_nt_name_build(NULL, 0, out, 64) == 0, "NULL name");
   CHECK(pan_wddm_nt_name_build(empty, 0, out, 64) == 0, "empty name");

   to_u16("abc", in, 32);
   CHECK(pan_wddm_nt_name_build(in, 0, NULL, 64) == 0, "NULL out");
   CHECK(pan_wddm_nt_name_build(in, 0, out, 21) == 0,
         "21 characters cannot hold 21 + terminator");
   CHECK(pan_wddm_nt_name_build(in, 0, out, 22) == 21 && u16_eq(out, want),
         "22 characters hold the path exactly");
}

int
main(void)
{
   test_board_name();
   test_prefixes();
   test_limits();
   test_rejects();

   if (failures != 0) {
      printf("pan_wddm_nt_name_test: %d failure(s)\n", failures);
      return 1;
   }
   printf("pan_wddm_nt_name_test: all passed\n");
   return 0;
}
