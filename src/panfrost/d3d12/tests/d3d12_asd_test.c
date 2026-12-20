/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 预编译着色器数据库的版本与能力单测（meson test，套件 d3d12，名称按被测模块的
 * 文档号；框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码是 d3d12_asd.c 与 d3d12_asd.h（模块文档
 * rk3588gpu-win/docs/d3d12/cache/shader-cache/）。用例：
 *   1. 四段版本号的拼法：标准里的两例（1.93.1.0、4.3.0.0）与设计里的包版本一例
 *      （30.0.1125.1200 → 0x001E0000046504B0）。
 *   2. ABI 版本等于缓存头格式版本，编译器版本等于 d3d12_version.h 的四段。
 *   3. 族名表：开发板实测的 GPU 号 0xa8670005 返回 L"Mali-G610"；别的产品号
 *      （0x72120000，G52）返回"没有这一族"。
 *   4. pfnShaderCacheGetCaps：0118 与 0114 两版结构的大小、族名补 0、ABI 范围、
 *      编译器版本与应用配置版本；类型、大小、空数据指针与空参数各拒绝一次；
 *      产品号不在表里时返回 E_FAIL 并写产品号。
 *
 * 设备对象只放 adapter 一项（能力入口读适配器的硬件事实）；适配器经假运行时的
 * OpenAdapter12 打开，私有信息用开发板实测的应答。
 */
// 文档：D12-CACH-SHC

#include <stdio.h>
#include <string.h>

#include "d3d12_asd.h"
#include "d3d12_cache_rules.h"
#include "d3d12_device.h"
#include "d3d12_fake_rt.h"
#include "d3d12_log.h"
#include "d3d12_policy.h"
#include "d3d12_version.h"

static int failures;
static char sink_buf[16 * 1024];
static size_t sink_len;

/* 策略门：本程序在测试白名单里，OpenAdapter12 才放行。 */
static const struct d3d12_policy_input accept_input = {
   "d3d12asdtest.exe", "1", D3D12_POLICY_FILEATTR_INVALID,
   0,                  NULL, NULL,
   NULL,               NULL, NULL,
};

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static void
sink_collect(const char *line, void *context)
{
   size_t n = strlen(line);

   (void)context;
   if (sink_len + n + 2 >= sizeof(sink_buf))
      return;
   memcpy(sink_buf + sink_len, line, n);
   sink_len += n;
   sink_buf[sink_len++] = '\n';
   sink_buf[sink_len] = '\0';
}

static void
sink_reset(void)
{
   sink_len = 0;
   sink_buf[0] = '\0';
}

static int
sink_contains(const char *text)
{
   return strstr(sink_buf, text) != NULL;
}

/* 打开一个适配器：QAI 应答取开发板实测的一份，GPU 号可改。返回设备对象里要存的
 * 适配器指针，关闭时用 hAdapter。 */
static const void *
open_adapter(struct d3d12_fake_rt *rt, uint32_t gpu_id,
             D3D12DDI_HADAPTER *out_adapter)
{
   D3D12DDIARG_OPENADAPTER args;
   unsigned char buf[RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_BYTES];
   unsigned n;

   d3d12_fake_rt_init(rt);
   n = d3d12_fake_rt_build_qai_board(buf);
   memcpy(buf + RKG_QAI_PRIV_PAYLOAD_OFFSET + RKG_QAI_VERSION_HW_OFFSET +
             offsetof(struct rkgpu_adapter_hw, gpu_id),
          &gpu_id, sizeof(gpu_id));
   d3d12_fake_rt_set_qai(rt, S_OK, buf, n);
   if (d3d12_fake_rt_open(rt, &args) != S_OK)
      return NULL;
   *out_adapter = args.hAdapter;
   return args.hAdapter.pDrvPrivate;
}

static D3D12DDI_HDEVICE
hdevice_of(struct d3d12_device *dev)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = dev;
   return h;
}

/* 四段版本号的拼法、ABI 与编译器版本，以及按 GPU 号查族名；能力查询的用例在
 * 下面两组。 */

static void
case_version_pack(void)
{
   CHECK(d3d12_asd_version_pack(1, 93, 1, 0) == 0x0001005D00010000ull,
         "1.93.1.0 packs to 0x0001005D00010000");
   CHECK(d3d12_asd_version_pack(4, 3, 0, 0) == 0x0004000300000000ull,
         "4.3.0.0 packs to 0x0004000300000000");
   CHECK(d3d12_asd_version_pack(30, 0, 1125, 1200) == 0x001E0000046504B0ull,
         "30.0.1125.1200 packs to 0x001E0000046504B0");
   CHECK(d3d12_asd_abi_version() == (uint64_t)D3D12_CACHE_FORMAT_VERSION &&
          d3d12_asd_abi_version() != 0,
         "the ABI version is the cache header format version and is not 0");
   CHECK(d3d12_asd_compiler_version() ==
            d3d12_asd_version_pack(D3D12_VERSION_MAJOR, D3D12_VERSION_MINOR,
                                   D3D12_VERSION_PATCH, D3D12_VERSION_BUILD),
         "the compiler version is the four generated version parts");
}

static void
case_family(void)
{
   const WCHAR *family = NULL;

   CHECK(d3d12_asd_adapter_family(0xa8670005u, &family) &&
            family != NULL && wcscmp(family, L"Mali-G610") == 0,
         "0xa8670005 is the Mali-G610 family");
   CHECK(d3d12_asd_adapter_family(0xa8671234u, &family),
         "every 0xa867 product shares the family (revision bits do not matter)");
   CHECK(!d3d12_asd_adapter_family(0x72120000u, &family),
         "0x72120000 (G52) is not in the family table");
   CHECK(!d3d12_asd_adapter_family(0xa8670005u, NULL),
         "a missing out pointer asks for no family");
}

static void
case_get_caps_0118(void)
{
   struct d3d12_fake_rt rt;
   D3D12DDI_HADAPTER hadapter;
   struct d3d12_device dev;
   D3D12DDIARG_SHADERCACHE_GETCAPS args;
   D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118 data;
   const void *adapter = open_adapter(&rt, 0xa8670005u, &hadapter);
   unsigned i;
   int zero_tail = 1;

   CHECK(adapter != NULL, "the adapter opens for the caps cases");
   memset(&dev, 0, sizeof(dev));
   dev.adapter = adapter;
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDICAPS_TYPE_SHADERCACHE_ABI_SUPPORT;
   args.pData = &data;
   args.DataSize = (UINT)sizeof(data);
   memset(&data, 0xAA, sizeof(data));

   CHECK(d3d12_asd_get_caps(hdevice_of(&dev), &args) == S_OK,
         "the 0118 ABI support query succeeds");
   CHECK(wcscmp(data.szAdapterFamily, L"Mali-G610") == 0,
         "the family name is L\"Mali-G610\"");
   for (i = (unsigned)wcslen(L"Mali-G610") + 1; i < 128; i++)
      zero_tail = zero_tail && data.szAdapterFamily[i] == 0;
   CHECK(zero_tail, "the rest of the family field is zero");
   CHECK(data.MinimumABISupportVersion ==
            (uint64_t)D3D12_CACHE_FORMAT_VERSION &&
         data.MaximumABISupportVersion ==
            (uint64_t)D3D12_CACHE_FORMAT_VERSION,
         "both ABI versions are the cache header format version");
   CHECK(data.CompilerVersion.Version == d3d12_asd_compiler_version(),
         "the compiler version matches the built-in answer");
   CHECK(data.ApplicationProfileVersion.Version == 0,
         "the application profile version is 0");

   /* 0114 版结构：族名与两个 32 位 ABI 版本，没有编译器版本一项。 */
   {
      D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA data_0114;

      memset(&data_0114, 0xAA, sizeof(data_0114));
      args.pData = &data_0114;
      args.DataSize = (UINT)sizeof(data_0114);
      CHECK(d3d12_asd_get_caps(hdevice_of(&dev), &args) == S_OK,
            "the 0114 ABI support query succeeds");
      CHECK(wcscmp(data_0114.szAdapterFamily, L"Mali-G610") == 0,
            "the 0114 answer has the family name");
      CHECK(data_0114.MinimumABISupportVersion ==
               (UINT32)D3D12_CACHE_FORMAT_VERSION &&
            data_0114.MaximumABISupportVersion ==
               (UINT32)D3D12_CACHE_FORMAT_VERSION,
            "the 0114 answer has the 32-bit ABI range");
   }

   sink_reset();
   args.Type = (D3D12DDICAPS_TYPE_SHADERCACHE)1;
   args.pData = &data;
   args.DataSize = (UINT)sizeof(data);
   CHECK(d3d12_asd_get_caps(hdevice_of(&dev), &args) == E_INVALIDARG &&
            sink_contains("Type=1"),
         "an unknown caps type is rejected with its value");
   args.Type = D3D12DDICAPS_TYPE_SHADERCACHE_ABI_SUPPORT;
   args.DataSize = 100;
   CHECK(d3d12_asd_get_caps(hdevice_of(&dev), &args) == E_INVALIDARG &&
            sink_contains("DataSize=100"),
         "a wrong data size is rejected with its value");
   args.DataSize = (UINT)sizeof(data);
   args.pData = NULL;
   CHECK(d3d12_asd_get_caps(hdevice_of(&dev), &args) == E_INVALIDARG &&
            sink_contains("pData is NULL"),
         "a missing data pointer is rejected");
   CHECK(d3d12_asd_get_caps(hdevice_of(&dev), NULL) == E_INVALIDARG &&
            sink_contains("pArgs is NULL"),
         "a missing arguments pointer is rejected");
   CHECK(d3d12_asd_get_caps(hdevice_of(NULL), &args) == E_INVALIDARG &&
            sink_contains("device is NULL"),
         "a missing device is rejected");

   CHECK(rt.funcs.pfnCloseAdapter(hadapter) == S_OK,
         "the adapter closes after the caps cases");
   d3d12_fake_rt_cleanup(&rt);
}

static void
case_get_caps_unknown_product(void)
{
   struct d3d12_fake_rt rt;
   D3D12DDI_HADAPTER hadapter;
   struct d3d12_device dev;
   D3D12DDIARG_SHADERCACHE_GETCAPS args;
   D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118 data;
   const void *adapter = open_adapter(&rt, 0x72120000u, &hadapter);

   CHECK(adapter != NULL, "the adapter opens for the unknown product case");
   memset(&dev, 0, sizeof(dev));
   dev.adapter = adapter;
   memset(&args, 0, sizeof(args));
   args.Type = D3D12DDICAPS_TYPE_SHADERCACHE_ABI_SUPPORT;
   args.pData = &data;
   args.DataSize = (UINT)sizeof(data);
   sink_reset();
   CHECK(d3d12_asd_get_caps(hdevice_of(&dev), &args) == E_FAIL,
         "an unknown product number fails the caps query");
   CHECK(sink_contains("product 0x7212") && sink_contains("E_FAIL"),
         "the failure line names the product number and the return code");

   CHECK(rt.funcs.pfnCloseAdapter(hadapter) == S_OK,
         "the adapter closes after the unknown product case");
   d3d12_fake_rt_cleanup(&rt);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);
   d3d12_policy_set_test_input(&accept_input);

   case_version_pack();
   case_family();
   case_get_caps_0118();
   case_get_caps_unknown_product();

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_asd_test: %s (%d checks failed)\n",
          failures ? "FAIL" : "PASS", failures);
   return failures ? 1 : 0;
}
