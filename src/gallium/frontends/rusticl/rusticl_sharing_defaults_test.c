/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * RUSTICL_FEATURES 三项 D3D 共享扩展的缺省值与开关，主机单测。
 *
 * 输入覆盖：不设环境变量（缺省）、原有的三项写法、项目新增的 =0 关闭写法、
 * 表外的名字与长度、Windows 与非 Windows 两种平台。缺省与开发板通过的范围一致：
 * 三项都有上板结论，缺省全报，环境变量作恢复手段（写 =0 关掉）。
 * 文档：CMP-FEAT-D3D11、CMP-FEAT-DX9
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "rusticl_sharing_defaults.h"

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

/* 三项全关的起点；缺省另测。 */
static struct rusticl_sharing_flags
none(void)
{
   struct rusticl_sharing_flags f = { false, false, false };
   return f;
}

static bool
apply(struct rusticl_sharing_flags *flags, bool windows, const char *item)
{
   return rusticl_sharing_flags_apply(item, item ? strlen(item) : 0, windows,
                                      flags);
}

static void
test_defaults(void)
{
   struct rusticl_sharing_flags win = rusticl_sharing_flags_default(true);
   CHECK(win.d3d9, "d3d9 is not reported by default on Windows");
   CHECK(win.d3d10, "d3d10 is not reported by default on Windows");
   CHECK(win.d3d11, "d3d11 is not reported by default on Windows");

   struct rusticl_sharing_flags other = rusticl_sharing_flags_default(false);
   CHECK(!other.d3d9 && !other.d3d10 && !other.d3d11,
         "a non-Windows host reports a sharing extension by default");
}

static void
test_legacy_spellings(void)
{
   struct rusticl_sharing_flags f = none();
   CHECK(apply(&f, true, "d3d11"), "d3d11 not recognised");
   CHECK(f.d3d11, "d3d11 not enabled");

   f = none();
   CHECK(apply(&f, true, "d3d10"), "d3d10 not recognised");
   CHECK(f.d3d10, "d3d10 not enabled");
   CHECK(!f.d3d11, "d3d10 changed d3d11");

   f = none();
   CHECK(apply(&f, true, "dx9"), "dx9 not recognised");
   CHECK(f.d3d9, "dx9 not enabled");

   /* 与 RUSTICL_FEATURES 里别的项同在一串时互不影响 */
   f = rusticl_sharing_flags_default(true);
   CHECK(!apply(&f, true, "fp64"), "fp64 claimed by the sharing header");
   CHECK(!apply(&f, true, "intel"), "intel claimed by the sharing header");
   CHECK(!apply(&f, true, "unknown"), "an unknown flag claimed");
   CHECK(f.d3d11, "an unknown flag changed d3d11");
}

static void
test_explicit_values(void)
{
   struct rusticl_sharing_flags f = none();
   CHECK(apply(&f, true, "d3d11=1"), "d3d11=1 not recognised");
   CHECK(f.d3d11, "d3d11=1 not enabled");

   /* 恢复手段：三项缺省报的项都用 =0 关掉，别的项不受影响 */
   f = rusticl_sharing_flags_default(true);
   CHECK(apply(&f, true, "d3d11=0"), "d3d11=0 not recognised");
   CHECK(!f.d3d11, "d3d11=0 did not turn d3d11 off");
   CHECK(f.d3d10 && f.d3d9, "d3d11=0 changed another sharing flag");

   f = rusticl_sharing_flags_default(true);
   CHECK(apply(&f, true, "d3d10=0"), "d3d10=0 not recognised");
   CHECK(!f.d3d10, "d3d10=0 left d3d10 on");
   CHECK(f.d3d11 && f.d3d9, "d3d10=0 changed another sharing flag");

   f = rusticl_sharing_flags_default(true);
   CHECK(apply(&f, true, "dx9=0"), "dx9=0 not recognised");
   CHECK(!f.d3d9, "dx9=0 left dx9 on");
   CHECK(f.d3d11 && f.d3d10, "dx9=0 changed another sharing flag");

   /* 写 =1 与不写相同：缺省的项照样开着 */
   f = rusticl_sharing_flags_default(true);
   CHECK(apply(&f, true, "d3d10=1"), "d3d10=1 not recognised");
   CHECK(f.d3d10, "d3d10=1 turned d3d10 off");
   f = rusticl_sharing_flags_default(true);
   CHECK(apply(&f, true, "dx9=1"), "dx9=1 not recognised");
   CHECK(f.d3d9, "dx9=1 turned dx9 off");

   /* 只有恰为 =0 才是关；=00、=1x、=1 与不写都按开 */
   f = none();
   CHECK(apply(&f, true, "d3d11=00"), "d3d11=00 not recognised");
   CHECK(f.d3d11, "d3d11=00 turned d3d11 off");
   f = none();
   CHECK(apply(&f, true, "d3d11=1x"), "d3d11=1x not recognised");
   CHECK(f.d3d11, "d3d11=1x turned d3d11 off");
}

static void
test_other_platform(void)
{
   /* 非 Windows 上三项都不打开，但仍认得名字，调用方据此写"只在 Windows 上可用" */
   struct rusticl_sharing_flags f = none();
   CHECK(apply(&f, false, "d3d11"), "d3d11 not recognised off-Windows");
   CHECK(!f.d3d11, "d3d11 enabled off-Windows");
   CHECK(apply(&f, false, "d3d10"), "d3d10 not recognised off-Windows");
   CHECK(!f.d3d10, "d3d10 enabled off-Windows");
   CHECK(apply(&f, false, "dx9"), "dx9 not recognised off-Windows");
   CHECK(!f.d3d9, "dx9 enabled off-Windows");
}

static void
test_unknown_and_short(void)
{
   struct rusticl_sharing_flags f = none();

   /* 前缀相同、长度不同的名字不算；空项也不算 */
   CHECK(!apply(&f, true, "d3d1"), "d3d1 claimed");
   CHECK(!apply(&f, true, "d3d111"), "d3d111 claimed");
   CHECK(!apply(&f, true, "dx"), "dx claimed");
   CHECK(!apply(&f, true, "D3D11"), "D3D11 claimed (names are case sensitive)");
   CHECK(!apply(&f, true, "d3d11 "), "trailing space claimed");
   CHECK(!apply(&f, true, ""), "an empty item claimed");
   CHECK(!rusticl_sharing_flags_apply(NULL, 0, true, &f), "a NULL item claimed");
   CHECK(!f.d3d9 && !f.d3d10 && !f.d3d11, "an unknown item changed a flag");
}

int
main(void)
{
   test_defaults();
   test_legacy_spellings();
   test_explicit_values();
   test_other_platform();
   test_unknown_and_short();

   if (failures) {
      printf("rusticl_sharing_defaults: %d failure(s)\n", failures);
      return 1;
   }
   printf("rusticl_sharing_defaults: all checks passed\n");
   return 0;
}
