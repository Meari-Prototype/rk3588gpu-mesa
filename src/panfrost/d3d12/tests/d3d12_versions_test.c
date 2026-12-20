/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 版本协商的单测（meson test，套件 d3d12，名称按被测模块的文档号；框架约定见
 * 模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测函数 pfnGetSupportedVersions 在 d3d12_adapter.c（经 OpenAdapter12 回填
 * 的 D3D12DDI_ADAPTERFUNCS 回调调用）。用例与模块文档 docs/d3d12/loading/versions/
 * README.md 的两次调用约定逐条对应：
 *   1. 数组为空（NULL）取个数：S_OK，*puEntries 回 9；
 *   2. 数组长度 0：HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER)，不写数组、
 *      个数不改；
 *   3. 数组长度 9：S_OK，写入 0x000C005000760000、0x000C005000750000、
 *      0x000C005000740000、0x000C005000730000、0x000C005000720000、
 *      0x000C005000710000、0x000C005000700000、0x000C0050006F0000、
 *      0x000C0050006E0000，*puEntries 回 9；
 *   4. 数组长度 10：S_OK，写入 9 个，*puEntries 回 9；
 *   5. puEntries 为空：E_INVALIDARG，写一行原因；
 *   6. 关键行（报告的版本值）只在第一次成功调用写一行，详细行只在详细开关
 *      打开时写（详细开关的行为在 d3d12_log_test.c 覆盖，这里不重复）；
 *   7. 开关取值长于 63 个字符：按不设处理，写一行原因（前 32 个字符与接受
 *      范围），同一原因只写一次。
 *
 * 输入说明：入参只有个数、数组指针与适配器句柄，没有枚举字段；报告值按模块
 * 文档 versions/README.md"报告的版本"断言为 0x000C005000760000、
 * 0x000C005000750000、0x000C005000740000、0x000C005000730000、
 * 0x000C005000720000、0x000C005000710000、0x000C005000700000、
 * 0x000C0050006F0000 与 0x000C0050006E0000（D3D12DDI_SUPPORTED_0118 到 _0110）。
 * 适配器经 d3d12_fake_rt 打开（私有信息应答用开发板实测值），放行门装
 * "只供单测"的输入钩子固定放行，日志全程走输出钩子，不写真实日志文件。
 * 文档：D12-LOAD-VER
 */

#include "d3d12_adapter.h"
#include "d3d12_ddi_version.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                          \
   do {                                                                      \
      if (!(cond)) {                                                         \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                  \
         fails++;                                                            \
      }                                                                      \
   } while (0)

/* 收集器：每行原样存进线性缓冲，含前缀与行尾换行（写法同 d3d12_log_test.c）。 */
static char sink_buf[64 * 1024];
static size_t sink_len;

static void
sink_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (sink_len + n + 1 <= sizeof(sink_buf)) {
      memcpy(sink_buf + sink_len, line, n + 1);
      sink_len += n;
   }
}

static void
sink_reset(void)
{
   sink_len = 0;
}

static int
sink_contains(const char *sub)
{
   return strstr(sink_buf, sub) != NULL;
}

static int
sink_count(const char *sub)
{
   const char *p = sink_buf;
   int n = 0;
   size_t len = strlen(sub);

   while ((p = strstr(p, sub)) != NULL) {
      n++;
      p += len;
   }
   return n;
}

/* 模拟运行时与打开参数留在文件作用域：驱动回填的函数表从 rt 复制出来用，
 * 适配器对象本身在堆上，不依赖 rt 的生命周期。 */
static struct d3d12_fake_rt test_rt;
static D3D12DDIARG_OPENADAPTER test_args;
static D3D12DDI_ADAPTERFUNCS funcs;

/* 打开一个适配器（开发板实测应答、放行门固定放行），回驱动句柄。 */
static D3D12DDI_HADAPTER
open_adapter(void)
{
   d3d12_fake_rt_init(&test_rt);
   if (d3d12_fake_rt_open(&test_rt, &test_args) != S_OK ||
       !test_args.hAdapter.pDrvPrivate) {
      fprintf(stderr, "FAIL: open adapter for the versions test\n");
      fails++;
      test_args.hAdapter.pDrvPrivate = NULL;
   }
   funcs = test_rt.funcs;
   return test_args.hAdapter;
}

/* 报告值（versions/README.md"报告的版本"表：构建号 118～110，接口号 R8）。 */
#define D3D12_REPORTED_0118 0x000C005000760000ull
#define D3D12_REPORTED_0117 0x000C005000750000ull
#define D3D12_REPORTED_0116 0x000C005000740000ull
#define D3D12_REPORTED_0115 0x000C005000730000ull
#define D3D12_REPORTED_0114 0x000C005000720000ull
#define D3D12_REPORTED_0113 0x000C005000710000ull
#define D3D12_REPORTED_0112 0x000C005000700000ull
#define D3D12_REPORTED_0111 0x000C0050006F0000ull
#define D3D12_REPORTED_0110 0x000C0050006E0000ull

/* 九档的版本值列表（新的在前），关键行与开关用例的期望都用它。 */
#define D3D12_REPORTED_ALL                                                    \
   "0x000c005000760000, 0x000c005000750000, 0x000c005000740000, "             \
   "0x000c005000730000, 0x000c005000720000, 0x000c005000710000, "             \
   "0x000c005000700000, 0x000c0050006f0000, 0x000c0050006e0000"

int
main(void)
{
   static const struct d3d12_policy_input accept_input = {
      "d3d12versionstest.exe", "1", D3D12_POLICY_FILEATTR_INVALID, 0, NULL,
      NULL, NULL, NULL, NULL,
   };
   D3D12DDI_HADAPTER hadapter;
   UINT32 entries;
   UINT64 versions[10];
   HRESULT hr;

   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);

   /* ---- 1. 数组为空取个数 ---- */

   d3d12_log_reset_for_test();
   sink_reset();
   hadapter = open_adapter();
   entries = 0x7fffffffu;
   versions[0] = 0;
   hr = funcs.pfnGetSupportedVersions(hadapter, &entries, NULL);
   CHECK(hr == S_OK);
   CHECK(entries == 9);
   CHECK(sink_contains("pfnGetSupportedVersions: supported 9 DDI versions "
                       "(max 118, source default): " D3D12_REPORTED_ALL));
   funcs.pfnCloseAdapter(hadapter);

   /* ---- 2. 数组长度 0：不够长，不写数组 ---- */

   d3d12_log_reset_for_test();
   sink_reset();
   hadapter = open_adapter();
   entries = 0;
   versions[0] = 0xdeadbeefull;
   hr = funcs.pfnGetSupportedVersions(hadapter, &entries, versions);
   CHECK(hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER));
   CHECK(entries == 0);
   CHECK(versions[0] == 0xdeadbeefull);
   /* 没有成功过就没有关键行。 */
   CHECK(sink_contains("pfnGetSupportedVersions: supported") == 0);
   funcs.pfnCloseAdapter(hadapter);

   /* ---- 3. 数组长度 9：恰好写入 ---- */

   d3d12_log_reset_for_test();
   sink_reset();
   hadapter = open_adapter();
   entries = 9;
   memset(versions, 0, sizeof(versions));
   hr = funcs.pfnGetSupportedVersions(hadapter, &entries, versions);
   CHECK(hr == S_OK);
   CHECK(entries == 9);
   CHECK(versions[0] == D3D12_REPORTED_0118);
   CHECK(versions[1] == D3D12_REPORTED_0117);
   CHECK(versions[2] == D3D12_REPORTED_0116);
   CHECK(versions[3] == D3D12_REPORTED_0115);
   CHECK(versions[4] == D3D12_REPORTED_0114);
   CHECK(versions[5] == D3D12_REPORTED_0113);
   CHECK(versions[6] == D3D12_REPORTED_0112);
   CHECK(versions[7] == D3D12_REPORTED_0111);
   CHECK(versions[8] == D3D12_REPORTED_0110);
   CHECK(versions[0] == D3D12DDI_SUPPORTED_0118);
   CHECK(versions[1] == D3D12DDI_SUPPORTED_0117);
   CHECK(versions[2] == D3D12DDI_SUPPORTED_0116);
   CHECK(versions[3] == D3D12DDI_SUPPORTED_0115);
   CHECK(versions[4] == D3D12DDI_SUPPORTED_0114);
   CHECK(versions[5] == D3D12DDI_SUPPORTED_0113);
   CHECK(versions[6] == D3D12DDI_SUPPORTED_0112);
   CHECK(versions[7] == D3D12DDI_SUPPORTED_0111);
   CHECK(versions[8] == D3D12DDI_SUPPORTED_0110);
   funcs.pfnCloseAdapter(hadapter);

   /* ---- 4. 数组长度 10：写 9 个，个数改回 9 ---- */

   d3d12_log_reset_for_test();
   sink_reset();
   hadapter = open_adapter();
   entries = 10;
   memset(versions, 0, sizeof(versions));
   hr = funcs.pfnGetSupportedVersions(hadapter, &entries, versions);
   CHECK(hr == S_OK);
   CHECK(entries == 9);
   CHECK(versions[0] == D3D12_REPORTED_0118);
   CHECK(versions[1] == D3D12_REPORTED_0117);
   CHECK(versions[2] == D3D12_REPORTED_0116);
   CHECK(versions[3] == D3D12_REPORTED_0115);
   CHECK(versions[4] == D3D12_REPORTED_0114);
   CHECK(versions[5] == D3D12_REPORTED_0113);
   CHECK(versions[6] == D3D12_REPORTED_0112);
   CHECK(versions[7] == D3D12_REPORTED_0111);
   CHECK(versions[8] == D3D12_REPORTED_0110);
   CHECK(versions[9] == 0);
   /* 关键行只写第一次：同一适配器的多次成功调用只有一行。 */
   entries = 10;
   CHECK(funcs.pfnGetSupportedVersions(hadapter, &entries, versions) == S_OK);
   CHECK(sink_count("pfnGetSupportedVersions: supported 9 DDI versions") == 1);
   funcs.pfnCloseAdapter(hadapter);

   /* ---- 5. puEntries 为空 ---- */

   d3d12_log_reset_for_test();
   sink_reset();
   hadapter = open_adapter();
   CHECK(funcs.pfnGetSupportedVersions(hadapter, NULL, versions) ==
         E_INVALIDARG);
   CHECK(sink_contains("pfnGetSupportedVersions: invalid argument: "
                       "puEntries is NULL"));
   funcs.pfnCloseAdapter(hadapter);

   /* ---- 6. 开关 RK_D3D12_DDI_MAX ---- */

   /* 0118、118 报 9 项，0114 报 5 项，0113 报 4 项，0112 报 3 项，0111 报 2
    * 项，0110 报 1 项，来源写开关名；0109（低于最低档）、0119（高于最高档）、
    * abc（不是数）与空串都按不设处理（报 9 项、来源 default），各写一行原因
    * （取值原文与接受范围）。 */
   {
      static const struct {
         const char *value;
         int forced;
         unsigned count;
         unsigned max;
         const char *versions;
      } cases[] = {
         { "0118", 1, 9, 118, D3D12_REPORTED_ALL },
         { "118", 1, 9, 118, D3D12_REPORTED_ALL },
         { "0114", 1, 5, 114,
           "0x000c005000720000, 0x000c005000710000, 0x000c005000700000, "
           "0x000c0050006f0000, 0x000c0050006e0000" },
         { "0113", 1, 4, 113,
           "0x000c005000710000, 0x000c005000700000, 0x000c0050006f0000, "
           "0x000c0050006e0000" },
         { "113", 1, 4, 113,
           "0x000c005000710000, 0x000c005000700000, 0x000c0050006f0000, "
           "0x000c0050006e0000" },
         { "0112", 1, 3, 112,
           "0x000c005000700000, 0x000c0050006f0000, 0x000c0050006e0000" },
         { "112", 1, 3, 112,
           "0x000c005000700000, 0x000c0050006f0000, 0x000c0050006e0000" },
         { "0111", 1, 2, 111,
           "0x000c0050006f0000, 0x000c0050006e0000" },
         { "111", 1, 2, 111,
           "0x000c0050006f0000, 0x000c0050006e0000" },
         { "0110", 1, 1, 110, "0x000c0050006e0000" },
         { "110", 1, 1, 110, "0x000c0050006e0000" },
         { "0109", 0, 9, 118, D3D12_REPORTED_ALL },
         { "0119", 0, 9, 118, D3D12_REPORTED_ALL },
         { "abc", 0, 9, 118, D3D12_REPORTED_ALL },
         { "", 0, 9, 118, D3D12_REPORTED_ALL },
      };
      size_t k;

      for (k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
         char expected[192];

         d3d12_log_reset_for_test();
         sink_reset();
         d3d12_ddi_version_set_test_env(cases[k].value);
         hadapter = open_adapter();
         entries = 0;
         CHECK(funcs.pfnGetSupportedVersions(hadapter, &entries, NULL) == S_OK);
         CHECK(entries == cases[k].count);
         snprintf(expected, sizeof(expected),
                  "supported %u DDI versions (max %u, source %s): %s",
                  cases[k].count, cases[k].max,
                  cases[k].forced ? "RK_D3D12_DDI_MAX" : "default",
                  cases[k].versions);
         CHECK(sink_contains(expected));
         if (cases[k].forced)
            CHECK(!sink_contains("switch RK_D3D12_DDI_MAX="));
         else
            CHECK(sink_contains("switch RK_D3D12_DDI_MAX=\""));
         funcs.pfnCloseAdapter(hadapter);
      }
      d3d12_ddi_version_set_test_env(NULL);
   }

   /* ---- 7. 开关取值长于 63 个字符 ---- */

   /* 与"不设"同路：仍报最高档、来源 default；另写一行原因（取值只写前 32
    * 个字符加省略号，含接受范围与结果），同一原因只写第一次。 */
   {
      static const char long_value[] =
         "0110011001100110011001100110011001100110011001100110011001100110"
         "0110011001";

      d3d12_log_reset_for_test();
      sink_reset();
      d3d12_ddi_version_set_test_env(long_value);
      hadapter = open_adapter();
      entries = 0;
      CHECK(funcs.pfnGetSupportedVersions(hadapter, &entries, NULL) == S_OK);
      CHECK(entries == 9);
      CHECK(sink_contains("supported 9 DDI versions (max 118, source default): "
                          D3D12_REPORTED_ALL));
      CHECK(sink_contains("switch RK_D3D12_DDI_MAX=\""
                          "01100110011001100110011001100110...\": value is "
                          "longer than 63 characters, not a build in 110..118"));
      CHECK(!sink_contains("value is not a build in"));
      CHECK(sink_count("value is longer than 63 characters") == 1);
      /* 同一取值再次调用：上限仍为最高档，原因行不再写。 */
      entries = 0;
      CHECK(funcs.pfnGetSupportedVersions(hadapter, &entries, NULL) == S_OK);
      CHECK(entries == 9);
      CHECK(sink_count("value is longer than 63 characters") == 1);
      funcs.pfnCloseAdapter(hadapter);
      d3d12_ddi_version_set_test_env(NULL);
   }

   d3d12_log_set_sink(NULL, NULL);
   d3d12_policy_set_test_input(NULL);

   printf("d3d12_versions_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
