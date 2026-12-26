/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 * 文档：D12-CACH-PLUG
 */

/* 编译器插件的单测（meson test，只 x64 host）：插件入口、版本协商、取表、能力表
 * 与关闭，一半直接链接插件源文件，另一半 LoadLibrary 加载构建出的 DLL。前端不建
 * 真的适配器：能力回答与格式查询的对照基准是假 kmod 设备（tests/d3d12_fake_kmod.c，
 * 开发板实测参数）上的用户态驱动，与插件背后的编译设备（离线传输）逐字节对照。
 *
 * 覆盖：
 *   1. 打开插件：五项函数表填满。版本查询两步（先个数、再数组），两次个数都是 1，
 *      值是 D3D12DDI_COMPILER_SUPPORTED_0002；容量更大时只写一项、其余不动。
 *   2. 不选版本就取表：拒绝并写原因；选一个本插件没报过的版本：E_INVALIDARG 并写
 *      原因；选定之后取表类型 0（能力，七项）与 1（编译，九项）全部非空，表类型 2
 *      与大小差 8 字节的请求拒绝并写原因。
 *   3. 缓存回调表：正确大小收，表类型 1、大小差 8 字节、空指针、有空的函数指针各
 *      拒绝并写原因。
 *   4. 族枚举下标 0、1、0xFFFFFFFF：只有 0 回 L"Mali-G610"（整段 128 个 WCHAR，名
 *      之后补 0），另两个回 DXGI_ERROR_NOT_FOUND。
 *   5. ABI 版本枚举的五条判定（d3d12compilerddi.h 的 ABI 版本枚举）：空计数指针、族 1、只量大小、容量 0
 *      而数组非空、容量足够、容量过大。
 *   6. 编译器版本与用户态驱动的 pfnShaderCacheGetCaps 同一个值；应用配置版本 0
 *      （应用描述取 d3d12compilerddi.h 的样例）。
 *   7. 能力回答：d3d12compilerddi.h 的名单里的每种类型与 d3d12_caps_get 用假 kmod 设备参数
 *      回答的字节相同；名单外的类型（TEXTURE_LAYOUT）E_INVALIDARG 并写原因。
 *   8. 格式与多重采样：DXGI_FORMAT 0～132 每个值、R8G8B8A8_UNORM 与 D32_FLOAT 的
 *      1/2/4/8/16 采样（质量 0、1，另加采样数 0、3）与用户态驱动的同名入口逐值相同。
 *   9. 关闭插件：编译设备拆掉，离线传输未归还分配数 0、前端主机分配表为空。
 *  10. LoadLibrary 加载构建出的 rk3588gpu_d3d12plugin.dll，取 D3D12OpenCompilerDDI
 *      并重复协商与族枚举；DLL 自己写的 %TEMP%\d3d12plugin-<进程号>.log 出现。
 *  11. 插件日志的进程号复用：同名旧文件截断重写，插件重新装载时追加
 *      （case_log_pid_reuse）。
 *  12. 插件日志写满之后（单测上限 1024、余量 512）：上限说明行恰好一次、其后
 *      关键行丢弃；新原因的错误行走余量写出；运行中打开详细开关后关键行恢复
 *      写入，关掉后按原上限仍丢弃；余量用尽时写余量说明行（case_log_cap_recover）。
 *
 * 开关原文固定成空（d3d12_caps_set_test_switches），两台机器上的能力回答一致。
 * 日志走输出钩子，不写真实日志文件（DLL 那一条除外，见上）。
 *
 * 末行 d3d12_plugin_test: PASS (0 checks failed)，退出码 0 表示通过。
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "d3d12_arch.h"
#include "d3d12_asd.h"
#include "d3d12_cache_rules.h"
#include "d3d12_caps.h"
#include "d3d12_compile_device.h"
#include "d3d12_device.h"
#include "d3d12_dxil_corpus.h"
#include "d3d12_dxil_program.h"
#include "d3d12_format_support.h"
#include "d3d12_log.h"
#include "d3d12_log_rules.h"
#include "d3d12_root_signature.h"

#include "plugin/d3d12_plugin.h"

#include "d3d12_fake_compiler_rt.h"
#include "d3d12_fake_kmod.h"

#include "panvk_d3d12.h"

/* 后端表在 d3d12_device_panvk.c，正式头不给声明；单测照 d3d12_shader_cache_test.c
 * 的写法自己声明。 */
extern const struct d3d12_device_backend d3d12_device_backend_panvk;

static int failures;

#define TEST_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define CHECK(cond, what)                                                      \
   do {                                                                        \
      if (cond) {                                                              \
         printf("  ok   %s\n", what);                                          \
      } else {                                                                 \
         printf("  FAIL %s\n", what);                                          \
         failures++;                                                           \
      }                                                                        \
      fflush(stdout);                                                          \
   } while (0)

/* 状态里有 1 MiB 的假映射区，放静态区不放栈上。 */
static struct d3d12_fake_kmod fk;

/* 两路日志收集：用户态驱动一侧（能力与格式回答的行）与插件一侧（原因行）。 */
static char umd_log_buf[256 * 1024];
static size_t umd_log_len;
static char plugin_log_buf[128 * 1024];
static size_t plugin_log_len;

static void
log_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (umd_log_len + n + 1 <= sizeof(umd_log_buf)) {
      memcpy(umd_log_buf + umd_log_len, line, n + 1);
      umd_log_len += n;
   }
}

static void
plugin_log_collect(const char *line, void *user)
{
   size_t n = strlen(line);

   (void)user;
   if (plugin_log_len + n + 1 <= sizeof(plugin_log_buf)) {
      memcpy(plugin_log_buf + plugin_log_len, line, n + 1);
      plugin_log_len += n;
   }
}

/* 两路日志都从"第一次写日志"开始，用例各自断言自己的行。 */
static void
log_begin(void)
{
   d3d12_log_reset_for_test();
   d3d12_log_set_sink(log_collect, NULL);
   umd_log_buf[0] = '\0';
   umd_log_len = 0;
   d3d12_plugin_log_reset_for_test();
   d3d12_plugin_log_set_sink_for_test(plugin_log_collect, NULL);
   plugin_log_buf[0] = '\0';
   plugin_log_len = 0;
}

static bool
plugin_log_contains(const char *sub)
{
   return strstr(plugin_log_buf, sub) != NULL;
}

/* 插件一侧日志里子串出现的次数，断言"恰好一次"用。 */
static int
plugin_log_count(const char *sub)
{
   const char *p = plugin_log_buf;
   size_t n = strlen(sub);
   int c = 0;

   while ((p = strstr(p, sub)) != NULL) {
      c++;
      p += n;
   }
   return c;
}

/* ---- 对照基准：假 kmod 设备上的用户态一侧 -------------------------------- */

struct reference_device {
   struct d3d12_device dev;
   struct panvk_instance *instance;
   struct panvk_physical_device *physical_device;
   struct panvk_device *logical_device;
   uint32_t gpu_id;
   uint64_t shader_present;
};

static D3D12DDI_HDEVICE
device_handle(struct d3d12_device *dev)
{
   D3D12DDI_HDEVICE h;

   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = dev;
   return h;
}

/* 在假 kmod 设备上建一台用户态设备的内部一侧：内部实例、物理设备与逻辑设备由
 * panvk_d3d12_internal_* 建（与用户态驱动建设备同一条路），前端对象只填格式与
 * 能力回答要读的几项。格式查询不需要绑定布局，因此不建。 */
static bool
reference_build(struct reference_device *ref)
{
   struct pan_kmod_dev *preset;
   VkResult result;

   memset(ref, 0, sizeof(*ref));
   preset = d3d12_fake_kmod_build_dev(&fk, &fk.full_xport);
   if (preset == NULL)
      return false;
   ref->gpu_id = preset->props.gpu_id;
   ref->shader_present = preset->props.shader_present;

   result = panvk_d3d12_internal_instance_create(&ref->instance);
   if (result != VK_SUCCESS || ref->instance == NULL)
      return false;
   result = panvk_d3d12_internal_physical_device_create(
      ref->instance, preset, &ref->physical_device);
   if (result != VK_SUCCESS || ref->physical_device == NULL)
      return false;
   result = panvk_d3d12_internal_logical_device_create(ref->physical_device,
                                                       &ref->logical_device);
   if (result != VK_SUCCESS || ref->logical_device == NULL)
      return false;

   ref->dev.backend = &d3d12_device_backend_panvk;
   ref->dev.instance = ref->instance;
   ref->dev.physical_device = ref->physical_device;
   ref->dev.logical_device = ref->logical_device;
   return true;
}

static void
reference_destroy(struct reference_device *ref)
{
   if (ref->dev.backend == NULL)
      return;
   ref->dev.backend->logical_device_destroy(&ref->dev);
   ref->dev.backend->physical_device_destroy(&ref->dev);
   ref->dev.backend->instance_destroy(&ref->dev);
   ref->dev.backend = NULL;
}

/* ---- 用例：打开插件与版本协商 -------------------------------------------- */

static bool
all_non_null(const void *const *entries, unsigned count)
{
   unsigned i;

   for (i = 0; i < count; i++) {
      if (entries[i] == NULL)
         return false;
   }
   return true;
}

static void
case_open_and_versions(void)
{
   D3D12DDI_COMPILER_DDI_FUNCS funcs;
   D3D12DDI_COMPILER_FUNCS compiler;
   D3D12DDIARG_COMPILER_OPEN_DDI args;
   D3D12DDI_COMPILER_CAPABILITIES_FUNCS caps;
   const void *const *entries;
   UINT32 count;
   UINT64 versions[4];

   memset(&funcs, 0, sizeof(funcs));
   memset(&args, 0, sizeof(args));
   args.hRTCompilerDDI.handle = (void *)0x2468;
   args.pDDIFuncs = &funcs;

   printf("-- open, version negotiation and tables\n");
   log_begin();
   CHECK(D3D12OpenCompilerDDI(&args) == S_OK && args.hCompilerDDI.pDrvPrivate != NULL,
         "D3D12OpenCompilerDDI returns S_OK and a plugin object");
   entries = (const void *const *)&funcs;
   CHECK(all_non_null(entries, 5),
         "the five DDI functions are filled (destroy, versions, selected "
         "version, fill table, callback table)");
   CHECK(plugin_log_contains("0x000c000000020000"),
         "the open line names the reported plugin DDI version");

   count = 0;
   CHECK(funcs.pfnGetSupportedVersions(args.hCompilerDDI, &count, NULL) == S_OK &&
            count == 1,
         "the count-only query reports 1 version");
   count = 4;
   memset(versions, 0x5a, sizeof(versions));
   CHECK(funcs.pfnGetSupportedVersions(args.hCompilerDDI, &count, versions) ==
               S_OK &&
            count == 1 &&
            versions[0] == D3D12DDI_COMPILER_SUPPORTED_0002,
         "the array query writes D3D12DDI_COMPILER_SUPPORTED_0002");
   CHECK(versions[1] == 0x5a5a5a5a5a5a5a5aull,
         "only the first entry is written");

   /* 未选版本：两张表都拒绝。 */
   log_begin();
   memset(&caps, 0, sizeof(caps));
   CHECK(funcs.pfnFillDDITable(args.hCompilerDDI,
                               D3D12DDI_COMPILER_TABLE_TYPE_CAPABILITIES,
                               &caps, sizeof(caps)) == E_FAIL,
         "the capability table is refused before a version is selected");
   CHECK(plugin_log_contains("no plugin DDI version is selected"),
         "the refusal names the missing version selection");
   /* 换一段日志再试回调表：同一原因只写第一次，上一个拒绝已用过"version not
    * selected"这一条。 */
   log_begin();
   CHECK(funcs.pfnSetCallbackDDITable(
            args.hCompilerDDI, D3D12DDI_COMPILER_CALLBACK_TABLE_TYPE_CACHE,
            &caps, sizeof(D3D12DDI_COMPILER_CACHE_CALLBACKS)) == E_FAIL,
         "the callback table is refused before a version is selected");
   CHECK(plugin_log_contains("pfnSetCallbackDDITable: plugin object"),
         "the callback refusal names the entry point");

   /* 选一个没报过的版本。 */
   log_begin();
   CHECK(funcs.pfnSetSelectedVersion(args.hCompilerDDI, 0x000c000000030000ull,
                                     0x000c0002ull) == E_INVALIDARG,
         "selecting a version the plugin does not report fails");
   CHECK(plugin_log_contains("this plugin reports only 0x000c000000020000"),
         "the refusal names the reported version");

   log_begin();
   CHECK(funcs.pfnSetSelectedVersion(args.hCompilerDDI,
                                     D3D12DDI_COMPILER_SUPPORTED_0002,
                                     0x000c0002ull) == S_OK,
         "selecting D3D12DDI_COMPILER_SUPPORTED_0002 succeeds");

   /* 表类型 0 与 1 按大小精确相等收。 */
   memset(&caps, 0, sizeof(caps));
   CHECK(funcs.pfnFillDDITable(args.hCompilerDDI,
                               D3D12DDI_COMPILER_TABLE_TYPE_CAPABILITIES,
                               &caps, sizeof(caps)) == S_OK,
         "the capability table is filled");
   entries = (const void *const *)&caps;
   CHECK(all_non_null(entries, 7),
         "all seven capability functions are non-null");

   memset(&compiler, 0, sizeof(compiler));
   CHECK(funcs.pfnFillDDITable(args.hCompilerDDI,
                               D3D12DDI_COMPILER_TABLE_TYPE_COMPILER,
                               &compiler, sizeof(compiler)) == S_OK,
         "the compiler table is filled");
   entries = (const void *const *)&compiler;
   CHECK(all_non_null(entries, 9),
         "all nine compiler functions are non-null");

   log_begin();
   memset(&caps, 0, sizeof(caps));
   CHECK(funcs.pfnFillDDITable(args.hCompilerDDI,
                               (D3D12DDI_COMPILER_TABLE_TYPE)2, &caps,
                               sizeof(caps)) == E_INVALIDARG,
         "table type 2 is refused");
   CHECK(plugin_log_contains("table type 2 is not one of the two tables"),
         "the refusal names the table type");
   CHECK(funcs.pfnFillDDITable(args.hCompilerDDI,
                               D3D12DDI_COMPILER_TABLE_TYPE_CAPABILITIES,
                               &caps, sizeof(caps) - 8) == E_INVALIDARG,
         "a table 8 bytes short is refused");
   CHECK(plugin_log_contains("this table is 56 bytes"),
         "the refusal names the expected table size");
   CHECK(funcs.pfnFillDDITable(args.hCompilerDDI,
                               D3D12DDI_COMPILER_TABLE_TYPE_CAPABILITIES,
                               NULL, sizeof(caps)) == E_INVALIDARG,
         "a null table is refused");
   CHECK(plugin_log_contains("pTable is NULL"),
         "the refusal says the table pointer is null");

   /* 缓存回调表：正确大小收；类型、大小、空指针与空函数各拒绝。 */
   {
      D3D12DDI_COMPILER_CACHE_CALLBACKS callbacks;

      memset(&callbacks, 0, sizeof(callbacks));
      callbacks.pfnCompilerCacheFindValue = (PFND3D12DDI_COMPILER_CACHE_FIND_VALUE_CB)(void *)1;
      callbacks.pfnCompilerCacheStoreValue = (PFND3D12DDI_COMPILER_CACHE_STORE_VALUE_CB)(void *)2;
      callbacks.pfnCompilerCacheSetObjectValueKeys =
         (PFND3D12DDI_COMPILER_CACHE_SET_OBJECT_VALUE_KEYS_CB)(void *)3;
      log_begin();
      CHECK(funcs.pfnSetCallbackDDITable(
               args.hCompilerDDI,
               D3D12DDI_COMPILER_CALLBACK_TABLE_TYPE_CACHE, &callbacks,
               sizeof(callbacks)) == S_OK,
            "the cache callback table is stored");
      CHECK(plugin_log_contains("cache callback table stored"),
            "the stored line names the three callbacks");

      log_begin();
      CHECK(funcs.pfnSetCallbackDDITable(
               args.hCompilerDDI, (D3D12DDI_COMPILER_CALLBACK_TABLE_TYPE)1,
               &callbacks, sizeof(callbacks)) == E_INVALIDARG,
            "callback table type 1 is refused");
      CHECK(plugin_log_contains("is not the cache table (0)"),
            "the refusal names the expected callback table type");
      CHECK(funcs.pfnSetCallbackDDITable(
               args.hCompilerDDI,
               D3D12DDI_COMPILER_CALLBACK_TABLE_TYPE_CACHE, &callbacks,
               sizeof(callbacks) - 8) == E_INVALIDARG,
            "a callback table 8 bytes short is refused");
      CHECK(plugin_log_contains("this table is 24 bytes"),
            "the refusal names the expected callback table size");
      CHECK(funcs.pfnSetCallbackDDITable(
               args.hCompilerDDI,
               D3D12DDI_COMPILER_CALLBACK_TABLE_TYPE_CACHE, NULL,
               sizeof(callbacks)) == E_INVALIDARG,
            "a null callback table is refused");
      CHECK(plugin_log_contains("pTable is NULL"),
            "the refusal says the callback table pointer is null");
      log_begin();
      callbacks.pfnCompilerCacheFindValue = NULL;
      CHECK(funcs.pfnSetCallbackDDITable(
               args.hCompilerDDI,
               D3D12DDI_COMPILER_CALLBACK_TABLE_TYPE_CACHE, &callbacks,
               sizeof(callbacks)) == E_INVALIDARG,
            "a callback table with a null function is refused");
      CHECK(plugin_log_contains("find 0000000000000000"),
            "the refusal names the null find callback");
   }

   /* 这个插件对象从未建过编译设备，拆它是关闭路径的最短一条。 */
   log_begin();
   funcs.pfnDestroyCompilerDDI(args.hCompilerDDI);
   CHECK(plugin_log_contains("pfnDestroyCompilerDDI: plugin object"),
         "the plugin object closes");
}

/* ---- 用例：族、ABI 版本与两项版本 ---------------------------------------- */

static void
case_families_and_versions(struct d3d12_fake_compiler_rt *rt)
{
   const D3D12DDI_COMPILER_TARGET target = { 0, 0 };
   D3D12DDI_COMPILER_ADAPTER_FAMILY family;
   D3D12DDI_COMPILER_TARGET target_abi;
   D3D12DDI_APPLICATION_DESC app;
   D3D12DDI_VERSION_NUMBER version;
   UINT64 versions[4];
   UINT count;
   static const WCHAR family_name[] = L"Mali-G610";

   printf("-- adapter families, ABI versions, compiler and application "
          "profile versions\n");
   target_abi.AdapterFamilyIndex = 0;
   target_abi.ABIVersion = d3d12_asd_abi_version();
   memset(&app, 0, sizeof(app));
   app.pExeFilename = (PWSTR)L"Sample.exe";
   app.pName = (PWSTR)L"Sample Application Title";
   app.Version.Version = 1;
   app.pEngineName = (PWSTR)L"Sample Engine Name";
   app.EngineVersion.Version = 7;

   log_begin();
   memset(&family, 0x5a, sizeof(family));
   CHECK(rt->caps.pfnEnumerateAdapterFamilies(rt->hCompilerDDI, 0, &family) ==
               S_OK &&
            memcmp(family.szAdapterFamily, family_name,
                   sizeof(family_name)) == 0,
         "adapter family 0 is L\"Mali-G610\"");
   CHECK(family.szAdapterFamily[sizeof(family_name) / sizeof(WCHAR)] == 0,
         "the name is zero terminated");
   {
      unsigned i;
      bool tail_zero = true;

      for (i = sizeof(family_name) / sizeof(WCHAR);
           i < sizeof(family.szAdapterFamily) / sizeof(WCHAR); i++) {
         if (family.szAdapterFamily[i] != 0)
            tail_zero = false;
      }
      CHECK(tail_zero, "the rest of the 128 WCHARs is zero");
   }

   log_begin();
   memset(&family, 0x5a, sizeof(family));
   CHECK(rt->caps.pfnEnumerateAdapterFamilies(rt->hCompilerDDI, 1, &family) ==
            DXGI_ERROR_NOT_FOUND,
         "adapter family 1 is not found");
   CHECK(plugin_log_contains("adapter family index 1"),
         "the refusal names the family index");
   CHECK(plugin_log_contains("0x887a0002"),
         "the refusal names DXGI_ERROR_NOT_FOUND");
   CHECK(rt->caps.pfnEnumerateAdapterFamilies(rt->hCompilerDDI, 0xFFFFFFFFu,
                                              &family) ==
            DXGI_ERROR_NOT_FOUND,
         "adapter family 0xFFFFFFFF is not found");

   log_begin();
   CHECK(rt->caps.pfnEnumerateAdapterFamilies(rt->hCompilerDDI, 0, NULL) ==
            E_INVALIDARG,
         "a null family output is refused");
   CHECK(plugin_log_contains("pAdapterFamily is NULL"),
         "the refusal says the family output is null");

   /* ABI 版本枚举的五条判定。 */
   log_begin();
   CHECK(rt->caps.pfnEnumerateAdapterFamilyABIVersions(
            rt->hCompilerDDI, 0, NULL, versions) == E_INVALIDARG,
         "a null ABI count is refused");
   CHECK(plugin_log_contains("pNumABIVersions is NULL"),
         "the refusal says the ABI count is null");

   log_begin();
   count = 3;
   CHECK(rt->caps.pfnEnumerateAdapterFamilyABIVersions(rt->hCompilerDDI, 1,
                                                       &count, versions) ==
               DXGI_ERROR_NOT_FOUND &&
            count == 0,
         "adapter family 1 reports no ABI version and zero count");
   CHECK(plugin_log_contains("adapter family index 1"),
         "the ABI refusal names the family index");

   count = 0;
   CHECK(rt->caps.pfnEnumerateAdapterFamilyABIVersions(rt->hCompilerDDI, 0,
                                                       &count, NULL) == S_OK &&
            count == 1,
         "the size-only query reports 1 ABI version");

   count = 0;
   memset(versions, 0x5a, sizeof(versions));
   CHECK(rt->caps.pfnEnumerateAdapterFamilyABIVersions(rt->hCompilerDDI, 0,
                                                       &count, versions) ==
               DXGI_ERROR_MORE_DATA &&
            count == 1 && versions[0] == 0x5a5a5a5a5a5a5a5aull,
         "capacity 0 with an array reports DXGI_ERROR_MORE_DATA, count 1, and "
         "writes nothing");

   count = 1;
   memset(versions, 0x5a, sizeof(versions));
   CHECK(rt->caps.pfnEnumerateAdapterFamilyABIVersions(rt->hCompilerDDI, 0,
                                                       &count, versions) ==
               S_OK &&
            count == 1 && versions[0] == d3d12_asd_abi_version(),
         "the single-entry query returns the cache header format version");

   count = 4;
   memset(versions, 0x5a, sizeof(versions));
   CHECK(rt->caps.pfnEnumerateAdapterFamilyABIVersions(rt->hCompilerDDI, 0,
                                                       &count, versions) ==
               S_OK &&
            count == 1 && versions[0] == d3d12_asd_abi_version() &&
            versions[1] == 0x5a5a5a5a5a5a5a5aull,
         "a larger buffer gets one entry and keeps the rest untouched");

   /* 编译器版本与应用配置版本。 */
   log_begin();
   memset(&version, 0, sizeof(version));
   CHECK(rt->caps.pfnGetEnumerateAdapterFamilyCompilerVersion(
            rt->hCompilerDDI, 0, &version) == S_OK &&
            version.Version == d3d12_asd_compiler_version(),
         "the compiler version equals the cache capabilities answer");
   CHECK(rt->caps.pfnGetEnumerateAdapterFamilyCompilerVersion(
            rt->hCompilerDDI, 1, &version) == DXGI_ERROR_NOT_FOUND,
         "adapter family 1 has no compiler version");
   CHECK(rt->caps.pfnGetEnumerateAdapterFamilyCompilerVersion(
            rt->hCompilerDDI, 0, NULL) == E_INVALIDARG,
         "a null compiler version output is refused");
   CHECK(plugin_log_contains("pCompilerVersion is NULL"),
         "the refusal says the compiler version output is null");

   version.Version = 0xdeadbeef;
   CHECK(rt->caps.pfnGetApplicationProfileVersion(rt->hCompilerDDI, &target_abi,
                                                  &app, &version) == S_OK &&
            version.Version == 0,
         "the application profile version is 0 for the sample description");
   CHECK(rt->caps.pfnGetApplicationProfileVersion(rt->hCompilerDDI, &target_abi,
                                                  NULL, &version) == S_OK,
         "a null application description still answers 0");
   log_begin();
   CHECK(rt->caps.pfnGetApplicationProfileVersion(rt->hCompilerDDI, &target,
                                                  &app, &version) ==
            E_INVALIDARG,
         "an ABI version of 0 is refused");
   CHECK(plugin_log_contains("this plugin supports only ABI version"),
         "the refusal names the only ABI version");
   {
      D3D12DDI_COMPILER_TARGET bad_family = { 1,
                                              d3d12_asd_abi_version() };

      log_begin();
      CHECK(rt->caps.pfnGetApplicationProfileVersion(rt->hCompilerDDI,
                                                     &bad_family, &app,
                                                     &version) == E_INVALIDARG,
            "adapter family 1 is refused");
      CHECK(plugin_log_contains("AdapterFamilyIndex 1 is not one of the 1 famil"),
            "the refusal names the family index");
   }
   log_begin();
   CHECK(rt->caps.pfnGetApplicationProfileVersion(rt->hCompilerDDI, NULL, &app,
                                                  &version) == E_INVALIDARG,
         "a null target is refused");
   CHECK(plugin_log_contains("pTarget is NULL"),
         "the refusal says the target is null");
   CHECK(rt->caps.pfnGetApplicationProfileVersion(rt->hCompilerDDI, &target_abi,
                                                  &app, NULL) == E_INVALIDARG,
         "a null profile version output is refused");
}

/* ---- 用例：能力回答 ------------------------------------------------------ */

struct caps_case {
   const char *name;
   D3D12DDICAPS_TYPE type;
   size_t size;
};

static const struct caps_case caps_cases[] = {
   { "SHADER (0084)", D3D12DDICAPS_TYPE_SHADER,
     sizeof(D3D12DDI_SHADER_CAPS_0084) },
   { "D3D12_OPTIONS (0089)", D3D12DDICAPS_TYPE_D3D12_OPTIONS,
     sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089) },
   { "OPTIONS_0090", D3D12DDICAPS_TYPE_OPTIONS_0090,
     sizeof(D3D12DDI_OPTIONS_DATA_0090) },
   { "OPTIONS_0091", D3D12DDICAPS_TYPE_OPTIONS_0091,
     sizeof(D3D12DDI_OPTIONS_DATA_0091) },
   { "OPTIONS_0093", D3D12DDICAPS_TYPE_OPTIONS_0093,
     sizeof(D3D12DDI_OPTIONS_DATA_0093) },
   { "OPTIONS_0098", D3D12DDICAPS_TYPE_OPTIONS_0098,
     sizeof(D3D12DDI_OPTIONS_DATA_0098) },
   { "OPTIONS_0101", D3D12DDICAPS_TYPE_OPTIONS_0101,
     sizeof(D3D12DDI_OPTIONS_DATA_0101) },
   { "OPTIONS_0102", D3D12DDICAPS_TYPE_OPTIONS_0102,
     sizeof(D3D12DDI_OPTIONS_DATA_0102) },
   { "OPTIONS_0109", D3D12DDICAPS_TYPE_OPTIONS_0109,
     sizeof(D3D12DDI_OPTIONS_DATA_0109) },
   { "OPTIONS_0110", D3D12DDICAPS_TYPE_OPTIONS_0110,
     sizeof(D3D12DDI_OPTIONS_DATA_0110) },
   { "OPTIONS_0118", D3D12DDICAPS_TYPE_OPTIONS_0118,
     sizeof(D3D12DDI_OPTIONS_DATA_0118) },
   { "SHADER_MODEL_6_8_OPTIONS_0110",
     D3D12DDICAPS_TYPE_SHADER_MODEL_6_8_OPTIONS_0110,
     sizeof(D3D12DDI_SHADER_MODEL_6_8_OPTIONS_0110) },
   { "0011_SHADER_MODELS", D3D12DDICAPS_TYPE_0011_SHADER_MODELS,
     sizeof(D3D12DDI_D3D12_SHADER_MODELS_DATA_0011) },
   { "0081_3DPIPELINESUPPORT1", D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1,
     sizeof(D3D12DDI_3DPIPELINESUPPORT1_DATA_0081) },
};

static void
case_caps(struct d3d12_fake_compiler_rt *rt, struct reference_device *ref)
{
   struct d3d12_caps_switch_state sw;
   D3D12DDI_COMPILER_TARGET target;
   unsigned char buf_plugin[256];
   unsigned char buf_reference[256];
   unsigned i;

   printf("-- capability answers: %u types, plugin against the user-mode driver "
          "on the fake kmod device\n",
          (unsigned)TEST_ARRAY_SIZE(caps_cases));
   memset(&sw, 0, sizeof(sw));
   d3d12_caps_read_switches(&sw);
   sw.hw.valid = 1;
   sw.hw.gpu_id = ref->gpu_id;
   sw.hw.shader_present = ref->shader_present;
   target.AdapterFamilyIndex = 0;
   target.ABIVersion = d3d12_asd_abi_version();

   log_begin();
   for (i = 0; i < TEST_ARRAY_SIZE(caps_cases); i++) {
      const struct caps_case *c = &caps_cases[i];
      D3D12DDIARG_GETCAPS args;
      HRESULT hr_plugin, hr_reference;
      char what[160];

      if (c->size > sizeof(buf_plugin)) {
         CHECK(false, "a capability payload fits the test buffer");
         continue;
      }
      memset(buf_plugin, 0x5a, sizeof(buf_plugin));
      memset(buf_reference, 0x5a, sizeof(buf_reference));
      memset(&args, 0, sizeof(args));
      args.Type = c->type;
      args.pData = buf_plugin;
      args.DataSize = (UINT)c->size;

      /* 1012 的结构带两个指针：两次调用各有自己的计数与数组，按指针字段比较。 */
      if (c->type == D3D12DDICAPS_TYPE_0011_SHADER_MODELS) {
         D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *d;
         UINT count_p = 16, count_r = 16;
         D3D12DDI_SHADER_MODEL models_p[16], models_r[16];

         memset(models_p, 0, sizeof(models_p));
         memset(models_r, 0, sizeof(models_r));
         d = (D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *)buf_plugin;
         d->pNumShaderModelsSupported = &count_p;
         d->pShaderModelsSupported = models_p;
         d = (D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 *)buf_reference;
         d->pNumShaderModelsSupported = &count_r;
         d->pShaderModelsSupported = models_r;
         hr_plugin = rt->caps.pfnGetCaps(rt->hCompilerDDI, &target, NULL, &args);
         args.pData = buf_reference;
         hr_reference = d3d12_caps_get(&sw, &args);
         snprintf(what, sizeof(what),
                  "%s: same return code, count and models", c->name);
         CHECK(hr_plugin == hr_reference && hr_plugin == S_OK &&
                  count_p == count_r && count_p != 0 &&
                  memcmp(models_p, models_r,
                         count_p * sizeof(models_p[0])) == 0,
               what);
         continue;
      }

      hr_plugin = rt->caps.pfnGetCaps(rt->hCompilerDDI, &target, NULL, &args);
      args.pData = buf_reference;
      hr_reference = d3d12_caps_get(&sw, &args);
      snprintf(what, sizeof(what), "%s: same return code and bytes", c->name);
      CHECK(hr_plugin == hr_reference && hr_plugin == S_OK &&
               memcmp(buf_plugin, buf_reference, c->size) == 0,
            what);
   }

   /* 名单外的类型、空参数与非法目标。 */
   {
      D3D12DDIARG_GETCAPS args;
      unsigned char buf[256];

      memset(&args, 0, sizeof(args));
      memset(buf, 0, sizeof(buf));
      args.Type = D3D12DDICAPS_TYPE_TEXTURE_LAYOUT;
      args.pData = buf;
      args.DataSize = (UINT)sizeof(buf);
      log_begin();
      CHECK(rt->caps.pfnGetCaps(rt->hCompilerDDI, &target, NULL, &args) ==
               E_INVALIDARG,
            "TEXTURE_LAYOUT is refused by the plugin");
      CHECK(plugin_log_contains("caps type 1000"),
            "the refusal names the caps type");
      CHECK(rt->caps.pfnGetCaps(rt->hCompilerDDI, &target, NULL, NULL) ==
               E_INVALIDARG,
            "a null caps argument is refused");
      CHECK(plugin_log_contains("pCaps is NULL"),
            "the refusal says the caps argument is null");
   }
   {
      D3D12DDI_COMPILER_TARGET bad = { 1, 0 };
      D3D12DDIARG_GETCAPS args;

      memset(&args, 0, sizeof(args));
      args.Type = D3D12DDICAPS_TYPE_SHADER;
      log_begin();
      CHECK(rt->caps.pfnGetCaps(rt->hCompilerDDI, &bad, NULL, &args) ==
               E_INVALIDARG,
            "adapter family 1 is refused for caps");
      CHECK(plugin_log_contains("AdapterFamilyIndex 1 is not one of the 1 famil"),
            "the caps refusal names the family index");
      CHECK(rt->caps.pfnGetCaps(rt->hCompilerDDI, NULL, NULL, &args) ==
               E_INVALIDARG,
            "a null target is refused for caps");
   }
}

/* ---- 用例：格式与多重采样 ------------------------------------------------ */

static void
case_formats_and_multisample(struct d3d12_fake_compiler_rt *rt,
                             struct reference_device *ref)
{
   const UINT samples[] = { 1, 2, 4, 8, 16 };
   const UINT odd_samples[] = { 0, 3 };
   D3D12DDI_COMPILER_TARGET target;
   const DXGI_FORMAT formats[] = { DXGI_FORMAT_R8G8B8A8_UNORM,
                                   DXGI_FORMAT_D32_FLOAT };
   D3D12DDI_HDEVICE href = device_handle(&ref->dev);
   unsigned mismatches = 0;
   int first_mismatch = -1;
   UINT first_plugin = 0, first_reference = 0;
   unsigned f, s, q;

   target.AdapterFamilyIndex = 0;
   target.ABIVersion = d3d12_asd_abi_version();

   printf("-- format support for DXGI_FORMAT 0..132\n");
   log_begin();
   for (f = 0; f <= 132; f++) {
      UINT plugin_bits = 0xdeadbeefu;
      UINT reference_bits = 0xdeadbeefu;

      if (rt->caps.pfnCheckFormatSupport(rt->hCompilerDDI, &target,
                                         (DXGI_FORMAT)f,
                                         &plugin_bits) != S_OK)
         plugin_bits = 0xffffffffu;
      d3d12_format_check_support(href, (DXGI_FORMAT)f, &reference_bits);
      if (plugin_bits != reference_bits) {
         if (first_mismatch < 0) {
            first_mismatch = (int)f;
            first_plugin = plugin_bits;
            first_reference = reference_bits;
         }
         mismatches++;
      }
   }
   if (mismatches != 0) {
      printf("  first mismatch: format %d plugin 0x%x user-mode 0x%x\n",
             first_mismatch, (unsigned)first_plugin,
             (unsigned)first_reference);
   }
   CHECK(mismatches == 0,
         "every format 0..132 gets the same support bits as the user-mode "
         "driver");

   log_begin();
   CHECK(rt->caps.pfnCheckFormatSupport(rt->hCompilerDDI, &target,
                                        DXGI_FORMAT_R8G8B8A8_UNORM,
                                        NULL) == E_INVALIDARG,
         "a null format support output is refused");
   CHECK(plugin_log_contains("pFormatSupport is NULL"),
         "the refusal says the format support output is null");

   printf("-- multisample quality levels\n");
   log_begin();
   for (f = 0; f < TEST_ARRAY_SIZE(formats); f++) {
      for (s = 0; s < TEST_ARRAY_SIZE(samples); s++) {
         UINT levels = 0;
         char what[160];

         d3d12_format_check_multisample_quality_levels(
            href, formats[f], samples[s],
            D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
         for (q = 0; q <= 1; q++) {
            BOOL plugin_answer = rt->caps.pfnCheckMultisampleQualityLevels(
               rt->hCompilerDDI, &target, formats[f], samples[s], q);
            BOOL expected = q < levels ? TRUE : FALSE;

            snprintf(what, sizeof(what),
                     "format %u samples %u quality %u: %s (user-mode levels %u)",
                     (unsigned)formats[f], (unsigned)samples[s], (unsigned)q,
                     plugin_answer ? "supported" : "not supported",
                     (unsigned)levels);
            CHECK(plugin_answer == expected, what);
         }
      }
      for (s = 0; s < TEST_ARRAY_SIZE(odd_samples); s++) {
         UINT levels = 0;
         char what[160];

         d3d12_format_check_multisample_quality_levels(
            href, formats[f], odd_samples[s],
            D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE, &levels);
         snprintf(what, sizeof(what),
                  "format %u samples %u: not supported (user-mode levels %u)",
                  (unsigned)formats[f], (unsigned)odd_samples[s],
                  (unsigned)levels);
         CHECK(rt->caps.pfnCheckMultisampleQualityLevels(
                  rt->hCompilerDDI, &target, formats[f], odd_samples[s], 0) ==
                     (levels > 0 ? TRUE : FALSE) &&
                  levels == 0,
               what);
      }
   }
}

/* ---- 用例：关闭插件 ------------------------------------------------------ */

static void
case_close(struct d3d12_fake_compiler_rt *rt)
{
   uint32_t entries = 1;
   uint64_t bytes = 1;

   printf("-- close\n");
   log_begin();
   /* 同一原因两次：第一次写原因行，第二次只计数，关闭时写计数汇总。 */
   {
      D3D12DDI_COMPILER_ADAPTER_FAMILY family;

      memset(&family, 0, sizeof(family));
      CHECK(rt->caps.pfnEnumerateAdapterFamilies(rt->hCompilerDDI, 1, &family) ==
                  DXGI_ERROR_NOT_FOUND &&
               rt->caps.pfnEnumerateAdapterFamilies(rt->hCompilerDDI, 1,
                                                    &family) ==
                  DXGI_ERROR_NOT_FOUND,
            "adapter family 1 is refused twice");
      CHECK(plugin_log_contains("adapter family index 1"),
            "the first refusal is written");
   }
   d3d12_fake_compiler_rt_close(rt);
   CHECK(plugin_log_contains("summary plugin: reason family index: 2 "
                             "occurrence(s)"),
         "the close line counts the repeated reason");
   CHECK(plugin_log_contains("compile device"),
         "the close line names the compile device");
   CHECK(d3d12_compile_device_last_outstanding_for_test() == 0,
         "the offline transport has no allocation outstanding after the plugin "
         "closed");
   d3d12_compile_device_host_allocations_for_test(&entries, &bytes);
   CHECK(entries == 0 && bytes == 0,
         "the compile device host allocation table is empty");
}

/* ---- 用例：LoadLibrary 加载构建出的 DLL ----------------------------------- */

static void
module_directory(char *out, size_t out_size)
{
   char module[MAX_PATH];
   DWORD n = GetModuleFileNameA(NULL, module, MAX_PATH);
   size_t i, cut = 0;

   out[0] = '\0';
   if (n == 0 || n >= MAX_PATH)
      return;
   for (i = 0; i < n; i++) {
      if (module[i] == '\\' || module[i] == '/')
         cut = i + 1;
   }
   if (cut >= out_size)
      return;
   memcpy(out, module, cut);
   out[cut] = '\0';
}

static void
dll_path(char *out, size_t out_size)
{
   char dir[MAX_PATH];

   module_directory(dir, sizeof(dir));
   if (dir[0] == '\0') {
      out[0] = '\0';
      return;
   }
   snprintf(out, out_size, "%srk3588gpu_d3d12plugin.dll", dir);
}

/* 插件的日志文件路径，与 d3d12_plugin.c 同一算法：%TEMP%\d3d12plugin-<进程号>.log。 */
static void
plugin_log_path(char *out, size_t out_size)
{
   char dir[MAX_PATH];
   DWORD n = GetTempPathA(sizeof(dir), dir);

   out[0] = '\0';
   if (n == 0 || n >= sizeof(dir))
      return;
   snprintf(out, out_size, "%sd3d12plugin-%lu.log", dir,
            (unsigned long)GetCurrentProcessId());
}

static void
case_dll(void)
{
   struct d3d12_fake_compiler_rt rt;
   D3D12DDI_COMPILER_ADAPTER_FAMILY family;
   PFND3D12DDI_COMPILER_OPEN_DDI open;
   char path[MAX_PATH];
   char log_path[MAX_PATH];
   HMODULE lib;
   HRESULT hr;

   printf("-- the built DLL\n");
   dll_path(path, sizeof(path));
   if (path[0] == '\0' || GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) {
      printf("  skip %s is not next to the test executable; build target "
             "rk3588gpu_d3d12plugin to run this case\n",
             path[0] != '\0' ? path : "(unknown path)");
      return;
   }
   lib = LoadLibraryA(path);
   CHECK(lib != NULL, "rk3588gpu_d3d12plugin.dll loads");
   if (lib == NULL)
      return;
   open = (PFND3D12DDI_COMPILER_OPEN_DDI)(void *)GetProcAddress(
      lib, "D3D12OpenCompilerDDI");
   CHECK(open != NULL, "the DLL exports D3D12OpenCompilerDDI");

   if (open != NULL) {
      plugin_log_path(log_path, sizeof(log_path));
      if (log_path[0] != '\0')
         DeleteFileA(log_path);
      hr = d3d12_fake_compiler_rt_open(&rt, open, 0x000c0002ull);
      CHECK(hr == S_OK && rt.plugin_version == D3D12DDI_COMPILER_SUPPORTED_0002,
            "the DLL opens and negotiates D3D12DDI_COMPILER_SUPPORTED_0002");
      memset(&family, 0x5a, sizeof(family));
      CHECK(hr == S_OK &&
               rt.caps.pfnEnumerateAdapterFamilies(rt.hCompilerDDI, 0,
                                                   &family) == S_OK &&
               memcmp(family.szAdapterFamily, L"Mali-G610",
                      sizeof(L"Mali-G610")) == 0,
            "the DLL enumerates L\"Mali-G610\"");
      d3d12_fake_compiler_rt_close(&rt);
      if (log_path[0] != '\0') {
         CHECK(GetFileAttributesA(log_path) != INVALID_FILE_ATTRIBUTES,
               "the DLL writes its own log file d3d12plugin-<pid>.log in %TEMP%");
         DeleteFileA(log_path);
      }
   }
   FreeLibrary(lib);
}

/* ---- 用例：编译表 -------------------------------------------------------- */

/* 一个编译用例的输入：一份计算语料，或顶点加可选的像素语料。 */
struct plugin_case {
   const char *name;
   int cs;
   int vs;
   int ps;
   unsigned topology;
   unsigned render_targets;
};

static const struct plugin_case plugin_cases[] = {
   { "compute (cs_empty)", D3D12_DXIL_CORPUS_CS_EMPTY, -1, -1,
     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED, 0 },
   { "vertex and constant-color fragment", -1, D3D12_DXIL_CORPUS_GFX_VS_POSITION,
     D3D12_DXIL_CORPUS_GFX_PS_CONSTANT,
     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE, 1 },
   { "vertex only (point topology)", -1, D3D12_DXIL_CORPUS_GFX_VS_POSITION, -1,
     D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_POINT, 0 },
};

/* 一次编译交出的全部值：着色器描述、根签名与图形状态。 */
struct plugin_args {
   D3D12DDI_COMPILER_SHADER_DESC cs;
   D3D12DDI_COMPILER_SHADER_DESC vs;
   D3D12DDI_COMPILER_SHADER_DESC ps;
   D3D12DDI_BLEND_DESC blend;
   D3D12DDI_COMPILER_RASTERIZER_DESC raster;
   D3D12DDI_COMPILER_DEPTH_STENCIL_DESC depth;
   D3D12DDI_ROOT_SIGNATURE_0100 rs;
   D3D12DDIARG_CREATE_ROOT_SIGNATURE_0100 rsig;
   D3D12DDIARG_COMPILER_COMPILE_PIPELINE_STATE args;
};

static D3D12DDI_HCOMPILER h_compiler;
static _Alignas(16) unsigned char compiler_mem[256];

/* main 打开的插件对象；编译表的用例都经它取插件对象与三张表。 */
static struct d3d12_fake_compiler_rt rt;

/* 语料的着色器描述。语料没有实测的代码哈希（运行时总会交来 16 字节），传全 0；
 * cs_empty 用开发板实测的那一份（d3d12_shader_compile_test 的 board_hash）。 */
static void
plugin_fill_shader(D3D12DDI_COMPILER_SHADER_DESC *desc, int corpus)
{
   static const unsigned char board_hash[D3D12_DXIL_SHADER_HASH_BYTES] = {
      0x29, 0xa4, 0x31, 0x27, 0x07, 0xfb, 0x6d, 0x52,
      0x26, 0x02, 0x25, 0xae, 0x95, 0x00, 0x6a, 0xf0,
   };
   const struct d3d12_dxil_corpus_entry *e = &d3d12_dxil_corpus[corpus];

   memset(desc, 0, sizeof(*desc));
   desc->pShaderCode = (const UINT *)e->code;
   desc->Flags = D3D12DDI_CREATE_SHADER_FLAG_NONE;
   if (corpus == D3D12_DXIL_CORPUS_CS_EMPTY)
      memcpy(desc->ShaderCodeHash.Hash, board_hash,
             D3D12_DXIL_SHADER_HASH_BYTES);
}

static void
plugin_args_fill(const struct plugin_case *c, struct plugin_args *a)
{
   memset(a, 0, sizeof(*a));
   a->rsig.Version = D3D12_RSIG_VERSION_1_2;
   a->rsig.pRootSignature_1_2 = &a->rs;
   a->rsig.NodeMask = 1;
   a->args.pRootSignature = &a->rsig;
   a->args.SampleMask = 0xffffffff;
   a->args.IBStripCutValue = D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED;
   a->args.PrimitiveTopologyType =
      (D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE)c->topology;
   a->args.NumRenderTargets = c->render_targets;
   if (c->render_targets != 0)
      a->args.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
   a->args.DSVFormat = DXGI_FORMAT_UNKNOWN;
   a->args.SampleDesc.Count = 1;
   if (c->cs >= 0) {
      plugin_fill_shader(&a->cs, c->cs);
      a->args.pComputeShader = &a->cs;
      return;
   }
   plugin_fill_shader(&a->vs, c->vs);
   a->args.pVertexShader = &a->vs;
   if (c->ps >= 0) {
      plugin_fill_shader(&a->ps, c->ps);
      a->args.pPixelShader = &a->ps;
   }
   a->blend.AlphaToCoverageEnable = FALSE;
   a->depth.DepthEnable = TRUE;
   a->depth.DepthWriteMask = D3D12DDI_DEPTH_WRITE_MASK_ALL;
   a->depth.DepthFunc = D3D12DDI_COMPARISON_FUNC_LESS;
   a->depth.FrontFaceStencilReadMask = 0xff;
   a->depth.FrontFaceStencilWriteMask = 0xff;
   a->depth.FrontFace.StencilFailOp = D3D12DDI_STENCIL_OP_KEEP;
   a->depth.FrontFace.StencilDepthFailOp = D3D12DDI_STENCIL_OP_KEEP;
   a->depth.FrontFace.StencilPassOp = D3D12DDI_STENCIL_OP_KEEP;
   a->depth.FrontFace.StencilFunc = D3D12DDI_COMPARISON_FUNC_ALWAYS;
   a->depth.BackFace = a->depth.FrontFace;
   a->depth.BackFaceStencilReadMask = 0xff;
   a->depth.BackFaceStencilWriteMask = 0xff;
   a->raster.FillMode = D3D12DDI_FILL_MODE_SOLID;
   a->raster.CullMode = D3D12DDI_CULL_MODE_BACK;
   a->raster.DepthClipEnable = TRUE;
   a->args.pBlendState = &a->blend;
   a->args.pRasterizerState = &a->raster;
   a->args.pDepthStencilState = &a->depth;
}

/* 会话里记下的键数与第 index 个键。 */
static unsigned
plugin_session_key_count(void)
{
   const struct d3d12_fake_compiler_cache_key *k;
   unsigned n = 0;

   for (k = rt.object_keys; k != NULL; k = k->next)
      n++;
   return n;
}

static const struct d3d12_fake_compiler_cache_key *
plugin_session_key(unsigned index)
{
   const struct d3d12_fake_compiler_cache_key *k = rt.object_keys;

   while (k != NULL && index != 0) {
      k = k->next;
      index--;
   }
   return k;
}

/* 交一次编译，返回会话里的键数（编译失败时回 0）并交出三项计数。 */
static unsigned
plugin_compile(const struct plugin_args *a, unsigned flags,
               const char *what_name, unsigned *out_stores, unsigned *out_values,
               unsigned *out_keys)
{
   D3D12DDI_HRTCOMPILERCACHESESSION session;
   unsigned stores_before = rt.store_calls;
   unsigned values_before = rt.stored_values;
   unsigned keys_before = rt.set_keys_calls;
   HRESULT hr;

   memset(&session, 0, sizeof(session));
   session.handle = &rt;
   log_begin();
   hr = rt.compiler.pfnCompilePipelineState(h_compiler, session, flags, &a->args);
   CHECK(hr == S_OK, what_name);
   if (hr != S_OK)
      return 0;
   *out_stores = rt.store_calls - stores_before;
   *out_values = rt.stored_values - values_before;
   *out_keys = rt.set_keys_calls - keys_before;
   return plugin_session_key_count();
}

static void
case_compile(D3D12DDI_HCOMPILERDDI h_plugin)
{
   D3D12DDI_COMPILER_TARGET target;
   D3D12DDI_HRTCOMPILER h_rt;
   SIZE_T private_size;
   unsigned i;
   HRESULT hr;

   printf("-- compiler objects and the compile table\n");
   target.AdapterFamilyIndex = 0;
   target.ABIVersion = d3d12_asd_abi_version();
   private_size = rt.compiler.pfnCalcPrivateCompilerSize(h_plugin, &target, NULL);
   CHECK(private_size == sizeof(struct d3d12_plugin_compiler) &&
            private_size <= sizeof(compiler_mem),
         "pfnCalcPrivateCompilerSize returns the compiler object size");
   memset(&h_compiler, 0, sizeof(h_compiler));
   h_compiler.pDrvPrivate = compiler_mem;
   memset(&h_rt, 0, sizeof(h_rt));
   hr = rt.compiler.pfnCreateCompiler(h_plugin, &target, NULL, h_compiler, h_rt);
   CHECK(hr == S_OK, "pfnCreateCompiler builds one compile device on the offline "
                     "transport");

   for (i = 0; i < TEST_ARRAY_SIZE(plugin_cases); i++) {
      const struct plugin_case *c = &plugin_cases[i];
      struct plugin_args a;
      unsigned expected = c->cs >= 0 || c->ps < 0 ? 1u : 2u;
      unsigned stores, values, keys;
      unsigned n;
      char what[192];

      plugin_args_fill(c, &a);
      d3d12_fake_compiler_rt_reset_cache(&rt);
      n = plugin_compile(&a, D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE |
                               D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA,
                         "the pipeline state is compiled and its values stored",
                         &stores, &values, &keys);
      snprintf(what, sizeof(what), "%s: %u stage(s) report one key each", c->name,
               expected);
      CHECK(n == expected && keys == 1, what);
      snprintf(what, sizeof(what),
               "%s: each stage stores an object code and a metadata value",
               c->name);
      CHECK(stores == expected && values == 2 * expected, what);
      if (expected == 2) {
         const struct d3d12_fake_compiler_cache_key *k0 = plugin_session_key(0);
         const struct d3d12_fake_compiler_cache_key *k1 = plugin_session_key(1);

         CHECK(k0 != NULL && k1 != NULL &&
                  k0->key_size == D3D12_CACHE_KEY_BYTES &&
                  memcmp(k0->key, k1->key, D3D12_CACHE_KEY_BYTES) != 0,
               "the two stage keys differ and are one cache key long");
      }

      /* 同一管线状态再编一次：会话里已有值，不再存，仍交一次键。 */
      n = plugin_compile(&a, D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE |
                               D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA,
                         "the same pipeline state is compiled again", &stores,
                         &values, &keys);
      snprintf(what, sizeof(what),
               "%s: the second compile stores nothing and reports the keys once",
               c->name);
      CHECK(n == expected && stores == 0 && values == 0 && keys == 1, what);
   }

   /* 五种 ValueTypeFlags：本插件只存目标代码与元数据。NONE（0）没有要存的值
    * 类型，调试 PDB 与性能数据两位也没有可存的内容；这三种都只交键、不存值。 */
   {
      static const unsigned flag_values[] = {
         D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_NONE,
         D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE,
         D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA,
         D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_DEBUG_PDB,
         D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_PERFORMANCE_DATA,
      };
      static const char *const flag_names[] = { "NONE", "OBJECT_CODE",
                                                "METADATA", "DEBUG_PDB",
                                                "PERFORMANCE_DATA" };
      /* 每种取值要存的值个数：只有目标代码与元数据两位各存一份。 */
      static const unsigned flag_values_stored[] = { 0, 1, 1, 0, 0 };
      struct plugin_case c = { "cs_empty", D3D12_DXIL_CORPUS_CS_EMPTY, -1, -1,
                               D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED, 0 };
      struct plugin_args a;
      unsigned f;

      plugin_args_fill(&c, &a);
      for (f = 0; f < TEST_ARRAY_SIZE(flag_values); f++) {
         unsigned stores, values, keys;
         char what[160];

         d3d12_fake_compiler_rt_reset_cache(&rt);
         plugin_compile(&a, flag_values[f], "a compile with one value type "
                                            "succeeds", &stores, &values, &keys);
         snprintf(what, sizeof(what),
                  "%s: store callback called %u time(s) and one key reported",
                  flag_names[f], flag_values_stored[f] != 0 ? 1u : 0u);
         CHECK(stores == (flag_values_stored[f] != 0 ? 1u : 0u) &&
                  values == flag_values_stored[f] && keys == 1, what);
         if (flag_values[f] == D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_NONE) {
            CHECK(plugin_log_contains("value type flags 0x0 (stored bits 0x0)"),
                  "NONE writes a line saying that no value type bit is stored");
         } else if (flag_values_stored[f] == 0) {
            CHECK(plugin_log_contains("outside object code (0x1) and metadata "
                                      "(0x2)"),
                  "DEBUG_PDB and PERFORMANCE_DATA write one reason naming the "
                  "ignored bits");
         }
      }
   }

   /* 非法管线状态：结构化 SRV 的语料配空根签名。 */
   {
      struct plugin_case c = { "cs_table_structured with an empty root signature",
                               D3D12_DXIL_CORPUS_CS_TABLE_STRUCTURED, -1, -1,
                               D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED, 0 };
      struct plugin_args a;
      D3D12DDI_HRTCOMPILERCACHESESSION session;

      plugin_args_fill(&c, &a);
      memset(&session, 0, sizeof(session));
      session.handle = &rt;
      d3d12_fake_compiler_rt_reset_cache(&rt);
      log_begin();
      hr = rt.compiler.pfnCompilePipelineState(
         h_compiler, session,
         D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE |
            D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA,
         &a.args);
      CHECK(hr == E_INVALIDARG, "an invalid pipeline state returns E_INVALIDARG");
      CHECK(rt.store_calls == 0 && rt.set_keys_calls == 0,
            "an invalid pipeline state stores no value and reports no key");
      CHECK(plugin_log_contains("the pipeline state was not built"),
            "the refusal says the pipeline state was not built");
   }

   /* 状态对象五项。 */
   {
      D3D12DDIARG_CREATE_STATE_OBJECT_0054 so;
      D3D12DDIARG_ADD_TO_STATE_OBJECT_0072 add;
      D3D12DDI_HCOMPILERSTATEOBJECT h_state;
      D3D12DDI_HRTCOMPILERCACHESESSION session;

      memset(&so, 0, sizeof(so));
      memset(&add, 0, sizeof(add));
      memset(&h_state, 0, sizeof(h_state));
      memset(&session, 0, sizeof(session));
      session.handle = &rt;
      log_begin();
      CHECK(rt.compiler.pfnCalcPrivateStateObjectSize(h_compiler, &so) == 0,
            "pfnCalcPrivateStateObjectSize returns 0");
      CHECK(rt.compiler.pfnCompileCreateStateObject(
               h_compiler, session,
               D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE, &so,
               h_state) == E_NOTIMPL,
            "pfnCompileCreateStateObject returns E_NOTIMPL");
      CHECK(rt.compiler.pfnCalcPrivateAddToStateObjectSize(h_compiler, &add) == 0,
            "pfnCalcPrivateAddToStateObjectSize returns 0");
      CHECK(rt.compiler.pfnCompileAddToStateObject(
               h_compiler, session,
               D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE, &add,
               h_state) == E_NOTIMPL,
            "pfnCompileAddToStateObject returns E_NOTIMPL");
      rt.compiler.pfnDestroyStateObject(h_compiler, h_state);
      CHECK(plugin_log_contains("pfnCalcPrivateStateObjectSize") &&
               plugin_log_contains("pfnCompileCreateStateObject") &&
               plugin_log_contains("pfnCalcPrivateAddToStateObjectSize") &&
               plugin_log_contains("pfnCompileAddToStateObject"),
            "the four entries write one reason each");
   }

   /* 同一编译设备连续编两次同一管线状态：第二次之后不留下主机分配与离线分配。 */
   {
      struct plugin_case c = { "cs_empty", D3D12_DXIL_CORPUS_CS_EMPTY, -1, -1,
                               D3D12DDI_PRIMITIVE_TOPOLOGY_TYPE_UNDEFINED, 0 };
      struct plugin_args a;
      unsigned stores, values, keys;
      uint32_t entries = 1;
      uint64_t bytes = 1;

      plugin_args_fill(&c, &a);
      d3d12_fake_compiler_rt_reset_cache(&rt);
      plugin_compile(&a, D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE |
                            D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA,
                     "the first compile on the compile device succeeds",
                     &stores, &values, &keys);
      plugin_compile(&a, D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_OBJECT_CODE |
                            D3D12DDI_COMPILER_CACHE_VALUE_TYPE_FLAG_METADATA,
                     "the same pipeline state is compiled a second time on the "
                     "same compile device", &stores, &values, &keys);
      CHECK(stores == 0 && values == 0 && keys == 1,
            "the second compile on the same compile device stores nothing and "
            "reports the keys once");
      d3d12_compile_device_host_allocations_for_test(&entries, &bytes);
      CHECK(entries == 0 && bytes == 0,
            "two compiles on the same compile device leave the host allocation "
            "table empty");
      CHECK(d3d12_compile_device_last_outstanding_for_test() == 0,
            "two compiles on the same compile device leave no offline "
            "allocation outstanding");
   }

   log_begin();
   rt.compiler.pfnDestroyCompiler(h_plugin, h_compiler);
   CHECK(plugin_log_contains("tearing down its compile device"),
         "pfnDestroyCompiler tears the compile device down");
}

/* 没有设缓存回调表时建编译器对象失败：原因行写明表未设。 */
static void
case_cache_not_set(void)
{
   D3D12DDI_COMPILER_DDI_FUNCS funcs;
   D3D12DDI_COMPILER_FUNCS compiler;
   D3D12DDIARG_COMPILER_OPEN_DDI open_args;
   D3D12DDI_HCOMPILERDDI h_plugin;
   D3D12DDI_HCOMPILER h;
   D3D12DDI_HRTCOMPILER h_rt;
   D3D12DDI_COMPILER_TARGET target;
   UINT64 versions[2];
   UINT32 count = 2;
   HRESULT hr;

   printf("-- a compiler object without the cache callback table\n");
   memset(&funcs, 0, sizeof(funcs));
   memset(&open_args, 0, sizeof(open_args));
   open_args.hRTCompilerDDI.handle = (void *)0x1357;
   open_args.pDDIFuncs = &funcs;
   log_begin();
   hr = D3D12OpenCompilerDDI(&open_args);
   CHECK(hr == S_OK, "a second plugin object opens");
   if (hr != S_OK)
      return;
   h_plugin = open_args.hCompilerDDI;
   count = 2;
   CHECK(funcs.pfnGetSupportedVersions(h_plugin, &count, versions) == S_OK &&
            count == 1,
         "the second plugin reports one version");
   CHECK(funcs.pfnSetSelectedVersion(h_plugin, versions[0], 0x000c0002ull) == S_OK,
         "a version is selected on the second plugin");
   memset(&compiler, 0, sizeof(compiler));
   CHECK(funcs.pfnFillDDITable(h_plugin, D3D12DDI_COMPILER_TABLE_TYPE_COMPILER,
                               &compiler, sizeof(compiler)) == S_OK,
         "the compiler table is filled on the second plugin");

   target.AdapterFamilyIndex = 0;
   target.ABIVersion = d3d12_asd_abi_version();
   memset(&h, 0, sizeof(h));
   h.pDrvPrivate = compiler_mem;
   memset(&h_rt, 0, sizeof(h_rt));
   log_begin();
   hr = compiler.pfnCreateCompiler(h_plugin, &target, NULL, h, h_rt);
   CHECK(hr == E_FAIL, "creating a compiler object fails with E_FAIL");
   CHECK(plugin_log_contains("the cache callback table is not set"),
         "the reason names the missing cache callback table");
   compiler.pfnDestroyCompiler(h_plugin, h);
   funcs.pfnDestroyCompilerDDI(h_plugin);
}

/* ---- 用例：插件日志的进程号复用 ------------------------------------------- */

/* 读出整个文件（以 '\0' 结尾）。插件持有读写句柄、共享方式只放行读，这里按读
 * 打开并放行读写。返回字节数，打不开时为 0。 */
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

/* 新建（或覆盖）文件并写入 text，成功返回 true。 */
static bool
file_write_all(const char *path, const char *text)
{
   HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, NULL);
   DWORD put = 0;
   BOOL ok;

   if (h == INVALID_HANDLE_VALUE)
      return false;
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
static bool
first_line_has(const char *text, const char *sub)
{
   const char *nl = strchr(text, '\n');
   const char *p = strstr(text, sub);

   return p != NULL && (nl == NULL || p < nl);
}

/* 用例 12：插件日志写满之后（与 d3d12_log_test.c 的 case_cap、
 * case_cap_verbose_recover 同一口径）。log_begin 清掉两路日志之后设单测上限 1024、
 * 余量 512（reset 会清它们），用普通关键行写满：上限说明行恰好一次（原文核对），
 * 其后关键行丢弃；新原因的错误行走余量写出。运行中打开详细开关（环境变量，复核
 * 拨到已到期）：开关行写出、上限回到真实的 64 MiB，关键行恢复写入；关掉开关后
 * 开关行（走余量）写出、上限回到 1024，关键行仍丢弃，上限说明行全程只写一次。
 * 最后一个个新原因写下去直到余量用尽，余量说明行（1536 字节）恰好一次，其后的
 * 原因行与开关行同样丢弃（开关行在余量用尽之前测：用尽之后同一上限下它也丢）。
 * 以前写满即永久丢弃（ISS-D12-LOAD-LOG-T557）。 */
static void
case_log_cap_recover(void)
{
   size_t before;
   unsigned i;

   printf("case: plugin log cap, reserve and verbose switch recovery\n");
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);
   log_begin();
   d3d12_plugin_log_set_test_cap_for_test(1024, 512);
   for (i = 0; i < 40; i++)
      d3d12_plugin_log("plugin filler line to consume the cap budget, index=%u", i);
   CHECK(plugin_log_count(" K log cap reached (1024 bytes), further key and "
                          "verbose lines dropped\n") == 1,
         "the plugin log writes the cap note exactly once when a key line no "
         "longer fits under the 1024-byte test cap");
   before = plugin_log_len;
   d3d12_plugin_log("after cap, plugin key line must be dropped");
   CHECK(plugin_log_len == before &&
            !plugin_log_contains("plugin key line must be dropped"),
         "key lines after the cap note are dropped");

   d3d12_plugin_log_reason(D3D12_PLUGIN_REASON_COMPILE_FLAGS,
                           "after cap, plugin reason line is kept");
   CHECK(plugin_log_contains(" E after cap, plugin reason line is kept\n"),
         "a new reason after the cap is written as an E line from the reserve");

   SetEnvironmentVariableA("RK_D3D12_VERBOSE", "1");
   d3d12_plugin_log_expire_recheck_for_test();
   d3d12_plugin_log("after switch on, plugin key line is written");
   CHECK(plugin_log_count(" K verbose switch on (source env), cap=67108864\n") ==
            1,
         "turning the verbose switch on at run time writes the switch line "
         "with the 64 MiB cap");
   CHECK(plugin_log_contains(" K after switch on, plugin key line is written\n"),
         "key lines are written again after the cap is raised");

   SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);
   d3d12_plugin_log_expire_recheck_for_test();
   d3d12_plugin_log("after switch off, plugin key line must be dropped");
   CHECK(plugin_log_count(" K verbose switch off (source none), cap=1024\n") == 1,
         "turning the verbose switch off writes the switch line with the "
         "1024-byte test cap");
   CHECK(!plugin_log_contains("after switch off, plugin key line must be "
                              "dropped") &&
            plugin_log_count("log cap reached") == 1,
         "key lines are dropped again under the old cap and the cap note is "
         "not written a second time");

   for (i = 0; i < (unsigned)D3D12_PLUGIN_REASON_COUNT; i++) {
      if (i == (unsigned)D3D12_PLUGIN_REASON_COMPILE_FLAGS)
         continue;
      d3d12_plugin_log_reason((enum d3d12_plugin_reason)i,
                              "plugin reserve filler reason %u", i);
   }
   CHECK(plugin_log_count(" K log reserve reached (1536 bytes), further lines "
                          "dropped\n") == 1,
         "the reserve note (cap 1024 + reserve 512 = 1536 bytes) is written "
         "exactly once when the reason lines use up the reserve");
   CHECK(plugin_log_contains("plugin reserve filler reason") &&
            !plugin_log_contains("plugin reserve filler reason 40\n"),
         "reason lines are written until the reserve is used up and dropped "
         "after it");

   d3d12_plugin_log_set_test_cap_for_test(0, 0);
   d3d12_plugin_log_reset_for_test();
   SetEnvironmentVariableA("RK_D3D12_VERBOSE", NULL);
}

/* 用例 11：插件日志的进程号复用（与 d3d12_log_test.c 的 case_pid_reuse 同一口径）。
 * %TEMP%\d3d12plugin-<本进程号>.log 先写成同进程号旧进程留下的样子：旧版插件的
 * open 行（没有 start=）与几行原因行、汇总行（行格式照 d3d12_plugin.c）。摘掉输出
 * 钩子，经插件的日志入口真写这份文件：
 * - 本进程第一次写日志时截断：第一行是本进程的 open 行（带 start=），旧行一行不剩。
 * - 插件重新装载（d3d12_plugin_log_reset_for_test 关句柄、回到"还没写过日志"，与
 *   DLL 卸载后再装载同一状态）：第一行是本进程的 open 行，接在末尾写。
 * - 新版插件的旧进程（同一进程号、start 差 1）、第一行不是 open 行的文件都截断；
 *   空文件仍然从头写。
 * - 规则 d3d12_log_head_is_open_of 按插件的前缀：进程号与 start 都整段相同才算
 *   本进程；start 差 1、进程号前缀相同（65800、658）、没有 start=、用户态驱动的
 *   open 行（前缀不同）、空串与空指针都不算。 */
static void
case_log_pid_reuse(void)
{
   static const char probe_head[] =
      "10:02:11.512 t4120 K d3d12plugin log open pid=6580 "
      "start=133780000000000000 verbose=0 (source none) cap=1048576";
   static const char old_lines[] =
      "10:02:11.530 t4120 E pfnCompilePipelineState: pipeline state route "
      "rejected\n"
      "10:02:12.004 t4120 K summary plugin: reason pipeline state route: 3 "
      "occurrence(s)\n";
   static char old[4096];
   static char text[8192];
   unsigned long pid = (unsigned long)GetCurrentProcessId();
   unsigned long long start = d3d12_log_process_start();
   char path[MAX_PATH];
   char own[128];

   printf("-- the plugin log file when the process id is reused\n");
   plugin_log_path(path, sizeof(path));
   CHECK(path[0] != '\0', "the plugin log path is known (%TEMP%)");
   if (path[0] == '\0')
      return;
   CHECK(start != 0, "d3d12_log_process_start reads this process's creation time");
   snprintf(own, sizeof(own), " K " D3D12_PLUGIN_LOG_OPEN_PREFIX "%lu start=%llu ",
            pid, start);

   /* 旧版插件、同一进程号的旧进程：open 行没有 start=。 */
   d3d12_plugin_log_reset_for_test(); /* 关句柄、摘钩子：下面真写文件 */
   snprintf(old, sizeof(old),
            "10:02:11.512 t4120 K " D3D12_PLUGIN_LOG_OPEN_PREFIX
            "%lu verbose=0 (source none) cap=1048576\n%s",
            pid, old_lines);
   CHECK(file_write_all(path, old), "an older process's plugin log is in place");
   d3d12_plugin_log("pid reuse: first line of this process");
   file_read_all(path, text, sizeof(text));
   CHECK(first_line_has(text, own) &&
            strstr(text, "pipeline state route") == NULL &&
            text_count(text, " K pid reuse: first line of this process\n") == 1 &&
            text_count(text, "\n") == 2,
         "an older process's log (no start=) is truncated: this process's open "
         "line first, no old line left");

   /* 插件重新装载：同一进程，接在末尾写。 */
   d3d12_plugin_log_reset_for_test();
   d3d12_plugin_log("pid reuse: after reload");
   file_read_all(path, text, sizeof(text));
   CHECK(first_line_has(text, own) && text_count(text, own) == 2 &&
            text_count(text, " K pid reuse: first line of this process\n") == 1 &&
            text_count(text, " K pid reuse: after reload\n") == 1 &&
            text_count(text, "\n") == 4,
         "the plugin reloaded in the same process appends after its own lines");

   /* 新版插件的旧进程：同一进程号，open 行带 start=，但比本进程早 1。 */
   d3d12_plugin_log_reset_for_test();
   snprintf(old, sizeof(old),
            "10:02:11.512 t4120 K " D3D12_PLUGIN_LOG_OPEN_PREFIX
            "%lu start=%llu verbose=0 (source none) cap=1048576\n%s",
            pid, start - 1, old_lines);
   CHECK(file_write_all(path, old), "a newer plugin's older process log is in place");
   d3d12_plugin_log("pid reuse: after a newer plugin's process");
   file_read_all(path, text, sizeof(text));
   CHECK(first_line_has(text, own) &&
            strstr(text, "pipeline state route") == NULL &&
            text_count(text, "\n") == 2,
         "an older process's log with start one less is truncated");

   /* 第一行不是 open 行（日志以外的内容）：截断。 */
   d3d12_plugin_log_reset_for_test();
   CHECK(file_write_all(path, old_lines), "a log without an open line is in place");
   d3d12_plugin_log("pid reuse: after a file without an open line");
   file_read_all(path, text, sizeof(text));
   CHECK(first_line_has(text, own) &&
            strstr(text, "pipeline state route") == NULL &&
            text_count(text, "\n") == 2,
         "a file whose first line is not an open line is truncated");

   /* 空文件：从头写。 */
   d3d12_plugin_log_reset_for_test();
   CHECK(file_write_all(path, ""), "an empty log file is in place");
   d3d12_plugin_log("pid reuse: after an empty file");
   file_read_all(path, text, sizeof(text));
   CHECK(first_line_has(text, own) && text_count(text, "\n") == 2,
         "an empty file gets this process's open line first");

   /* 规则：只有进程号与 start 都整段相同才算本进程。 */
   CHECK(d3d12_log_head_is_open_of(probe_head, D3D12_PLUGIN_LOG_OPEN_PREFIX,
                                   6580ul, 133780000000000000ull) &&
            !d3d12_log_head_is_open_of(probe_head, D3D12_PLUGIN_LOG_OPEN_PREFIX,
                                       6580ul, 133780000000000001ull) &&
            !d3d12_log_head_is_open_of(probe_head, D3D12_PLUGIN_LOG_OPEN_PREFIX,
                                       65800ul, 133780000000000000ull) &&
            !d3d12_log_head_is_open_of(probe_head, D3D12_PLUGIN_LOG_OPEN_PREFIX,
                                       658ul, 133780000000000000ull),
         "the plugin rule: the same pid and start only, compared as whole numbers");
   CHECK(!d3d12_log_head_is_open_of(
            "10:02:11.512 t4120 K d3d12plugin log open pid=6580 verbose=0 "
            "(source none) cap=1048576",
            D3D12_PLUGIN_LOG_OPEN_PREFIX, 6580ul, 0ull) &&
            !d3d12_log_head_is_open_of(
               "13:32:27.349 t10648 K d3d12umd log open pid=6580 "
               "start=133780000000000000 exe=d3d12probe.exe verbose=1 "
               "cap=67108864",
               D3D12_PLUGIN_LOG_OPEN_PREFIX, 6580ul, 133780000000000000ull) &&
            !d3d12_log_head_is_open_of("", D3D12_PLUGIN_LOG_OPEN_PREFIX, 6580ul,
                                       0ull) &&
            !d3d12_log_head_is_open_of(NULL, D3D12_PLUGIN_LOG_OPEN_PREFIX,
                                       6580ul, 0ull) &&
            !d3d12_log_head_is_open_of(probe_head, NULL, 6580ul,
                                       133780000000000000ull) &&
            !d3d12_log_head_is_open_of(probe_head, "", 6580ul,
                                       133780000000000000ull),
         "the plugin rule: no start=, the user-mode driver's open line, an empty "
         "line and null pointers are not this process");

   d3d12_plugin_log_reset_for_test();
   CHECK(DeleteFileA(path), "the plugin log file is removed after the case");
}

/* ---- main ---------------------------------------------------------------- */

int
main(void)
{
   struct reference_device ref;
   struct d3d12_caps_switches empty_switches;
   bool reference_ok;
   HRESULT hr;

   memset(&empty_switches, 0, sizeof(empty_switches));
   memset(&ref, 0, sizeof(ref));
   d3d12_fake_kmod_init(&fk);
   fk.props = true;
   /* 开关原文固定成空：能力回答不读这台电脑的环境变量。 */
   d3d12_caps_set_test_switches(&empty_switches);

   printf("D12-CACH: compiler plugin entry, versions and capabilities\n");

   case_open_and_versions();

   /* 用假编译运行时打开第二个插件对象，后面的用例都走三张表。 */
   log_begin();
   hr = d3d12_fake_compiler_rt_open(&rt, D3D12OpenCompilerDDI, 0x000c0002ull);
   CHECK(hr == S_OK && rt.hCompilerDDI.pDrvPrivate != NULL,
         "the fake compiler runtime opens the plugin, negotiates, fills both "
         "tables and sets the cache callbacks");

   reference_ok = reference_build(&ref);
   CHECK(reference_ok, "the reference user-mode device builds on the fake kmod "
                       "device");

   if (hr == S_OK && reference_ok) {
      CHECK(ref.gpu_id == 0xa8670005u && ref.shader_present == 0x50005u,
            "the reference device reports the board GPU id and core mask");
      case_families_and_versions(&rt);
      case_caps(&rt, &ref);
      case_formats_and_multisample(&rt, &ref);
      case_compile(rt.hCompilerDDI);
   }

   case_close(&rt);
   case_cache_not_set();
   if (ref.dev.backend != NULL)
      reference_destroy(&ref);
   d3d12_caps_set_test_switches(NULL);

   /* 在 case_dll 之前：DLL 卸载时不关它的日志句柄（只放行读），之后本进程的
    * 同名文件再也开不出写句柄。 */
   case_log_cap_recover();
   case_log_pid_reuse();
   case_dll();

   printf("d3d12_plugin_test: %s (%d checks failed)\n",
          failures == 0 ? "PASS" : "FAIL", failures);
   return failures == 0 ? 0 : 1;
}
