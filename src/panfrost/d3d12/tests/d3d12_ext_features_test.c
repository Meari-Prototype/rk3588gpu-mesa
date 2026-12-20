/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 扩展特性表四个函数的单测（meson test，套件 d3d12，名称按被测模块的文档号；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_ext_features.c。四个真函数经 d3d12_ext_features_install 装进
 * 一张表后逐个调用（分派读的是调用时的登记表，换表不必重装）：
 *   1. 真实登记表（三行：VIDEO、着色器缓存与渲染通道；本设备的假设备对象没有
 *      适配器，VIDEO 不报，着色器缓存与渲染通道恒报）：
 *      HighestAllowedFeatureNumber 取头文件枚举范围内的 0～13，pFeatures 为空与
 *      非空，都返回 S_OK；上限 0～3 报 0 个，4～9 报 1 个 [4]，10～13 报 2 个
 *      [4, 10]。
 *   2. 真实登记表：Versions(2) 返回 S_OK、0 个（VIDEO 行在登记表里但本设备不报）；
 *      Versions(4) 返回 S_OK、2 个 [SHADERCACHE_0021_0、SHADERCACHE_0118_0]；
 *      Versions(10) 返回 S_OK、1 个 [2]。
 *   3. 真实登记表：Enable(2, 30) 返回 E_INVALIDARG（VIDEO 行在登记表里但本设备不
 *      报），一行写特性号与版本；Enable(3, 1)（特性不在登记表里）返回
 *      E_INVALIDARG，一行写"not registered"；Enable(10, 1) 返回 E_INVALIDARG
 *      （版本不在版本表里），Enable(10, 2) 返回 S_OK 并记进设备对象；
 *      SetExtendedFeatureCallbacks(表类型 10, 空表) 交给着色器缓存一行，返回
 *      E_INVALIDARG。
 *   3b. 渲染通道开关（RK_D3D12_RPASS）：同一开关快照（单测钩子）下扩展特性 10 的
 *      报不报与 1006 的 RenderPassTier != 0 相同；开关未设与 "0" 各一遍；"0" 时
 *      启用返回 E_INVALIDARG，原因写"本设备不报"。
 *   4. 测试表两行（特性 2 版本 {44, 30} 报、特性 4 版本 {1} 本设备不报）：
 *      HighestAllowedFeatureNumber=1 报 0 个；=2 报 [2]；=13 报 [2]；pFeatures
 *      非空而 *puFeatures=0 返回 E_INVALIDARG。
 *   5. 测试表：Versions(2) 两段式——第一段回个数 2，第二段写 [44, 30]。
 *   6. 测试表：Enable(2, 44) 与 Enable(2, 30) 都返回 S_OK、设备对象记下该版本、
 *      该行的启用函数各被调一次；Enable(2, 37)（版本不在版本表里）与
 *      Enable(4, 1)（本设备不报）返回 E_INVALIDARG。
 *   7. 测试表：SetExtendedFeatureCallbacks(表类型 10, …) 返回 E_INVALIDARG，一行
 *      写表类型与大小。
 *   8. 计数指针为空：两个查询返回 E_INVALIDARG，日志串与起点相同。
 *   9. 着色器缓存一行（真实登记表）的全部答复：查询报特性 4 与它的唯一版本
 *      0021_0，上限低于 4 时报 0 个；Enable(4, 1) 返回 S_OK、置
 *      shader_cache_enabled、ext_feature_version[4] 记 1；表类型 10 的回调表按值
 *      存进设备对象；表为空或大小差 1 字节返回 E_INVALIDARG；其余特性号、版本与
 *      表类型（含 SDK 枚举里没有的取值）返回 E_INVALIDARG 并写原因。
 *
 * 输入说明：着色器缓存的调用次序与取值取自开发板实测：填完表类型 27 后立即调
 * pfnGetSupportedExtendedFeatures，不查特性 4 的版本表，直接调
 * pfnEnableExtendedFeature(Feature=4, Version=1)，随后交表类型 10 的整张回调表，
 * 不请求表类型 30。第 9 组按这组取值输入；其余调用的取值按头文件枚举输入。
 * HighestAllowedFeatureNumber 按头文件 D3D12DDI_FEATURE_0020 枚举的取值范围输入，
 * 特性号 2 与 4 用枚举的 D3D12DDI_FEATURE_0020_VIDEO 与
 * D3D12DDI_FEATURE_0021_SHADERCACHING，版本表与其余取值按分派的约定输入。
 * 真实登记表的 VIDEO 行"报不报"取设备的三类判定（d3d12_video_caps.c），假设备
 * 对象没有适配器时三类全假；VIDEO 报出的取值经 d3d12_video_caps_test.c 的假
 * gdi32 用例核对（它同时核对三个布尔与脚本的真值表）。日志走输出钩子
 * （d3d12_log_set_sink），不写日志文件。
 */
// 文档：D12-LOAD-DDI

#include "d3d12_ext_features.h"

#include "d3d12_caps.h"
#include "d3d12_device.h"
#include "d3d12_log.h"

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

/* 收集器：每行原样存进线性缓冲，含前缀与行尾换行（写法同 d3d12_ddi_tables_test.c）。 */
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
   sink_buf[0] = '\0';
   d3d12_log_reset_for_test();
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

/* 装好四个真函数的表与假设备对象（只核对启用版本的记录字段）。 */
static D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 ext;
static struct d3d12_device dev;

static D3D12DDI_HDEVICE
hdevice(void)
{
   D3D12DDI_HDEVICE h;

   h.pDrvPrivate = &dev;
   return h;
}

/* ---- 测试登记表：特性 2 报、特性 4 不报 ------------------------------------ */

static const UINT32 row_versions_2[] = {
   D3D12DDI_FEATURE_VERSION_VIDEO_0113_0,
   D3D12DDI_FEATURE_VERSION_VIDEO_0099_0,
};
static const UINT32 row_versions_4[] = { 1 };
static unsigned enable_calls;
static UINT32 enable_version_seen;

static int APIENTRY
row_2_supported(D3D12DDI_HDEVICE h)
{
   (void)h;
   return 1;
}

static int APIENTRY
row_4_supported(D3D12DDI_HDEVICE h)
{
   (void)h;
   return 0;
}

static HRESULT APIENTRY
row_enable(D3D12DDI_HDEVICE h, UINT32 feature_version)
{
   (void)h;
   enable_calls++;
   enable_version_seen = feature_version;
   return S_OK;
}

static const struct d3d12_ext_feature_row test_rows[] = {
   { D3D12DDI_FEATURE_0020_VIDEO, row_versions_2, 2, row_2_supported,
     row_enable, (D3D12DDI_TABLE_TYPE)0, NULL },
   { D3D12DDI_FEATURE_0021_SHADERCACHING, row_versions_4, 1, row_4_supported,
     row_enable, (D3D12DDI_TABLE_TYPE)0, NULL },
};

/* ---- 1. 真实登记表（VIDEO 本设备不报，着色器缓存与渲染通道恒报）：两个查询 --- */

static void
case_real_registry_queries(void)
{
   D3D12DDI_FEATURE_0020 buf[4];
   UINT32 features, versions;
   int h;

   sink_reset();
   for (h = 0; h <= 13; h++) {
      /* 两段式各一遍：上限低于 4 时两段都报 0 个；4～9 只报着色器缓存一个，
       * 10 及以上着色器缓存与渲染通道两个（缺省报 [4, 10]）。 */
      const UINT32 expect = h >= 10 ? 2u : h >= 4 ? 1u : 0u;

      features = 7;
      CHECK(ext.pfnGetSupportedExtendedFeatures(hdevice(),
                                                (D3D12DDI_FEATURE_0020)h,
                                                &features, NULL) == S_OK);
      CHECK(features == expect);
      features = 7;
      buf[0] = (D3D12DDI_FEATURE_0020)0;
      buf[1] = (D3D12DDI_FEATURE_0020)0;
      CHECK(ext.pfnGetSupportedExtendedFeatures(hdevice(),
                                                (D3D12DDI_FEATURE_0020)h,
                                                &features, buf) == S_OK);
      CHECK(features == expect);
      if (h >= 4)
         CHECK(buf[0] == D3D12DDI_FEATURE_0021_SHADERCACHING);
      if (h >= 10)
         CHECK(buf[1] == D3D12DDI_FEATURE_0043_RENDER_PASS);
   }
   /* 三种关键行各一行（键相同的只写第一次）："0 个"的串与起点相同。 */
   CHECK(sink_count("pfnGetSupportedExtendedFeatures: device ") == 3);
   CHECK(sink_contains("HighestAllowedFeatureNumber=0 *puFeatures in=7: no "
                       "extended feature supported, *puFeatures=0"));
   CHECK(sink_contains("HighestAllowedFeatureNumber=4 *puFeatures in=7: "
                       "report 1 feature(s), first=4 (count only)"));
   CHECK(sink_count("pfnGetSupportedExtendedFeatures: invalid argument: "
                    "device ") == 0);

   versions = 7;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdevice(), (D3D12DDI_FEATURE_0020)2, &versions, NULL) == S_OK);
   CHECK(versions == 0);
   versions = 7;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdevice(), (D3D12DDI_FEATURE_0020)4, &versions, NULL) == S_OK);
   CHECK(versions == 2);
   versions = 7;
   buf[0] = (D3D12DDI_FEATURE_0020)0;
   buf[1] = (D3D12DDI_FEATURE_0020)0;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdevice(), (D3D12DDI_FEATURE_0020)4, &versions,
            (UINT32 *)buf) == S_OK);
   CHECK(versions == 2);
   CHECK(((UINT32 *)buf)[0] == D3D12DDI_FEATURE_VERSION_SHADERCACHE_0021_0 &&
         ((UINT32 *)buf)[1] == D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0);
   versions = 7;
   buf[0] = (D3D12DDI_FEATURE_0020)0;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdevice(), (D3D12DDI_FEATURE_0020)2, &versions,
            (UINT32 *)buf) == S_OK);
   CHECK(versions == 0);
   /* 渲染通道（特性 10）唯一的版本是 0053_0 = 2。 */
   versions = 7;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdevice(), D3D12DDI_FEATURE_0043_RENDER_PASS, &versions, NULL) ==
         S_OK);
   CHECK(versions == 1);
   versions = 1;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdevice(), D3D12DDI_FEATURE_0043_RENDER_PASS, &versions,
            (UINT32 *)buf) == S_OK);
   CHECK(versions == 1);
   CHECK(((UINT32 *)buf)[0] == D3D12DDI_FEATURE_VERSION_RENDER_PASS_0053_0);
   CHECK(sink_count("pfnGetSupportedExtendedFeatureVersions: device ") == 3);
   CHECK(sink_contains("Feature=2: no extended feature supported, "
                       "*puFeatureVersions=0"));
   CHECK(sink_contains("Feature=4: 2 version(s), first=1 (count only)"));
}

/* ---- 2. 渲染通道开关与 1006 的判定一致 --------------------------------------- */

/* 同一开关快照（单测钩子）下，扩展特性 10 的报不报与 1006 的 RenderPassTier != 0
 * 相同；开关未设与 "0" 各一遍。开关 "0" 时还核对启用返回 E_INVALIDARG 的原因写
 * "本设备不报"。1006 的回答用 d3d12_caps_get 取，DataSize 取 0089 版（开发板
 * 实测的 124 字节）。 */
static void
case_render_pass_switch(void)
{
   static const struct d3d12_caps_switches rp_on = {
      NULL, NULL, NULL, NULL, NULL, NULL
   };
   static const struct d3d12_caps_switches rp_off = {
      NULL, NULL, NULL, NULL, NULL, "0"
   };
   const struct d3d12_caps_switches *const switches[] = { &rp_on, &rp_off };
   const UINT32 expect_count[] = { 2u, 1u };
   struct d3d12_caps_switch_state sw;
   D3D12DDI_FEATURE_0020 list[4];
   unsigned char buf[sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0089)];
   size_t i;

   for (i = 0; i < 2; i++) {
      D3D12DDIARG_GETCAPS caps;
      UINT32 count;
      int feature;
      int tier_nonzero;

      d3d12_caps_set_test_switches(switches[i]);
      d3d12_caps_read_switches(&sw);
      sink_reset();

      count = 4;
      CHECK(ext.pfnGetSupportedExtendedFeatures(
               hdevice(), (D3D12DDI_FEATURE_0020)13, &count, list) == S_OK);
      CHECK(count == expect_count[i]);
      feature = d3d12_caps_render_pass_feature_supported(hdevice());

      memset(&caps, 0, sizeof(caps));
      memset(buf, 0, sizeof(buf));
      caps.Type = D3D12DDICAPS_TYPE_D3D12_OPTIONS;
      caps.pData = buf;
      caps.DataSize = (UINT)sizeof(buf);
      CHECK(d3d12_caps_get(&sw, &caps) == S_OK);
      tier_nonzero =
         ((const D3D12DDI_D3D12_OPTIONS_DATA_0089 *)buf)->RenderPassTier != 0;
      CHECK((feature != 0) == tier_nonzero);
      CHECK((d3d12_caps_render_pass_supported(&sw) != 0) == tier_nonzero);
      if (i == 1) {
         CHECK(ext.pfnEnableExtendedFeature(
                  hdevice(), D3D12DDI_FEATURE_0043_RENDER_PASS,
                  D3D12DDI_FEATURE_VERSION_RENDER_PASS_0053_0) ==
               E_INVALIDARG);
         CHECK(sink_contains("Feature=10 Version=2: feature is not reported "
                             "by this device"));
      }
   }

   d3d12_caps_set_test_switches(NULL);
}

/* ---- 3. 真实登记表：Enable 与 SetExtendedFeatureCallbacks ------------------ */

static void
case_real_registry_enable(void)
{
   sink_reset();
   /* VIDEO（特性 2）在登记表里，但本设备的假设备对象没有适配器、三类全假：
    * E_INVALIDARG 的原因是"本设备不报"。 */
   CHECK(ext.pfnEnableExtendedFeature(hdevice(), (D3D12DDI_FEATURE_0020)2,
                                      30) == E_INVALIDARG);
   CHECK(sink_contains("pfnEnableExtendedFeature: device "));
   CHECK(sink_contains("Feature=2 Version=30"));
   CHECK(sink_contains("feature is not reported by this device"));
   /* 没报出的特性：设备对象不记版本。 */
   CHECK(dev.ext_feature_version[2] == 0);

   /* 特性 3 在登记表之外：原因写"没有登记"。 */
   CHECK(ext.pfnEnableExtendedFeature(hdevice(), (D3D12DDI_FEATURE_0020)3,
                                      1) == E_INVALIDARG);
   CHECK(sink_contains("Feature=3 Version=1"));
   CHECK(sink_contains("feature is not registered"));

   /* 渲染通道（特性 10）：只有版本 2（0053_0）；版本 1 返回 E_INVALIDARG，版本 2
    * 记进设备对象并写一行启用。 */
   CHECK(ext.pfnEnableExtendedFeature(hdevice(),
                                      D3D12DDI_FEATURE_0043_RENDER_PASS,
                                      1) == E_INVALIDARG);
   CHECK(sink_contains("Feature=10 Version=1: version is not one of the "
                       "supported versions"));
   CHECK(ext.pfnEnableExtendedFeature(
            hdevice(), D3D12DDI_FEATURE_0043_RENDER_PASS,
            D3D12DDI_FEATURE_VERSION_RENDER_PASS_0053_0) == S_OK);
   CHECK(dev.ext_feature_version[10] ==
         D3D12DDI_FEATURE_VERSION_RENDER_PASS_0053_0);
   CHECK(sink_contains("pfnEnableExtendedFeature: render pass feature (10) "
                       "version 2 enabled on device "));

   /* 表类型 10 由着色器缓存一行收：表为空，该行返回 E_INVALIDARG 并写原因，分派
    * 原样交回。 */
   CHECK(ext.pfnSetExtendedFeatureCallbacks(hdevice(),
                                            (D3D12DDI_TABLE_TYPE)10, NULL,
                                            64) == E_INVALIDARG);
   CHECK(sink_contains("pfnSetExtendedFeatureCallbacks: device "));
   CHECK(sink_contains("Table=10 TableSize=64"));
   CHECK(sink_contains("pfnSetExtendedFeatureCallbacks: invalid argument: "
                       "device "));
   CHECK(dev.shader_cache_callbacks.pfnShaderCacheGetValueCb == NULL);
}

/* ---- 8. 计数指针为空 -------------------------------------------------------- */

static void
case_null_count(void)
{
   sink_reset();
   CHECK(ext.pfnGetSupportedExtendedFeatures(hdevice(),
                                             (D3D12DDI_FEATURE_0020)2, NULL,
                                             NULL) == E_INVALIDARG);
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdevice(), (D3D12DDI_FEATURE_0020)2, NULL, NULL) == E_INVALIDARG);
   CHECK(sink_contains("puFeatures is NULL"));
   CHECK(sink_contains("puFeatureVersions is NULL"));
}

/* ---- 9. 着色器缓存一行：报告、启用与回调表 --------------------------------- */

/* 回调表的两个替身：回调本体不被调用，用例只核对设备里存的是同一对函数指针。
 * 原型与 D3D12DDI_SHADERCACHE_CALLBACKS_0021 的成员类型一致。 */
static HRESULT APIENTRY CALLBACK
test_shader_cache_get_value(D3D12DDI_HRTDEVICE hRTDevice,
                            D3D12DDI_HRTPIPELINESTATE hRTPSO,
                            const D3D12DDI_SHADERCACHE_HASH *pPrecomputedHash,
                            const void *pKey, SIZE_T KeyLen, void *pValue,
                            SIZE_T *pValueLen)
{
   (void)hRTDevice;
   (void)hRTPSO;
   (void)pPrecomputedHash;
   (void)pKey;
   (void)KeyLen;
   (void)pValue;
   (void)pValueLen;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
test_shader_cache_store_value(D3D12DDI_HRTDEVICE hRTDevice,
                              D3D12DDI_HRTPIPELINESTATE hRTPSO,
                              const D3D12DDI_SHADERCACHE_HASH *pPrecomputedHash,
                              const void *pKey, SIZE_T KeyLen,
                              const void *pValue, SIZE_T ValueLen)
{
   (void)hRTDevice;
   (void)hRTPSO;
   (void)pPrecomputedHash;
   (void)pKey;
   (void)KeyLen;
   (void)pValue;
   (void)ValueLen;
   return S_OK;
}

/* 0118 版三项回调的替身：只核设备里存的是同一组函数指针，回调本体不被调用。 */
static HRESULT APIENTRY CALLBACK
test_shader_cache_get_value_0118(
   D3D12DDI_HRTDEVICE hRTDevice, D3D12DDI_HANDLE_AND_TYPE hRTObject,
   const void *pKey, SIZE_T KeyLen, D3D12DDI_SHADER_CACHE_GET_VALUE_FLAGS Flags,
   D3D12DDI_SHADER_CACHE_VALUE *pObjectCode,
   D3D12DDI_SHADER_CACHE_VALUE *pCompilerMetadata,
   PFND3D12DDI_SHADERCACHEALLOCATIONFUNC pCallbackFunc, void *pContext)
{
   (void)hRTDevice;
   (void)hRTObject;
   (void)pKey;
   (void)KeyLen;
   (void)Flags;
   (void)pObjectCode;
   (void)pCompilerMetadata;
   (void)pCallbackFunc;
   (void)pContext;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
test_shader_cache_store_value_0118(
   D3D12DDI_HRTDEVICE hRTDevice, D3D12DDI_HANDLE_AND_TYPE hRTObject,
   const void *pKey, SIZE_T KeyLen,
   const D3D12DDI_SHADER_CACHE_VALUE *pObjectCode,
   const D3D12DDI_SHADER_CACHE_VALUE *pCompilerMetadata)
{
   (void)hRTDevice;
   (void)hRTObject;
   (void)pKey;
   (void)KeyLen;
   (void)pObjectCode;
   (void)pCompilerMetadata;
   return S_OK;
}

static HRESULT APIENTRY CALLBACK
test_shader_cache_unused_value_0118(
   D3D12DDI_HRTDEVICE hRTDevice, D3D12DDI_HANDLE_AND_TYPE hRTObject,
   const void *pKey, SIZE_T KeySize,
   D3D12DDI_SHADER_CACHE_UNUSED_VALUE_FLAGS Flags)
{
   (void)hRTDevice;
   (void)hRTObject;
   (void)pKey;
   (void)KeySize;
   (void)Flags;
   return S_OK;
}

/* 着色器缓存一行经真实登记表回答：查询报一个特性与它的唯一版本，启用只收这一
 * 个版本，表类型 10 的回调表按值存进设备对象。设备对象用两个
 * struct d3d12_device（照建设备的写法先清零），不建设备；其余特性号、版本与表
 * 类型按 SDK 头文件枚举里未定的取值也输入一遍。输入含开发板实测的调用：上限
 * 不低于 4、Enable(4, 1)、表类型 10 带整张表。 */
static void
case_shader_cache_row(void)
{
   const D3D12DDI_FEATURE_0020 sc = D3D12DDI_FEATURE_0021_SHADERCACHING;
   const UINT32 sc_version = D3D12DDI_FEATURE_VERSION_SHADERCACHE_0021_0;
   static struct d3d12_device sdev;
   static struct d3d12_device sdev_off;
   static struct d3d12_device sdev_118;
   D3D12DDI_HDEVICE hdev;
   D3D12DDI_HDEVICE hdev_off;
   D3D12DDI_HDEVICE hdev_118;
   D3D12DDI_FEATURE_0020 list[2];
   UINT32 versions[2];
   UINT32 count;
   D3D12DDI_SHADERCACHE_CALLBACKS_0021 callbacks;
   D3D12DDI_SHADERCACHE_CALLBACKS_0118 callbacks_118;

   memset(&sdev, 0, sizeof(sdev));
   memset(&sdev_off, 0, sizeof(sdev_off));
   memset(&sdev_118, 0, sizeof(sdev_118));
   hdev.pDrvPrivate = &sdev;
   hdev_off.pDrvPrivate = &sdev_off;
   hdev_118.pDrvPrivate = &sdev_118;

   sink_reset();

   /* 个数：上限等于着色器缓存时只报这一个；上限更高时着色器缓存与渲染通道
    * 各一个，共 2 个（[4, 10]）。上限取 13：0110 版头写作
    * D3D12DDI_FEATURE_0084_STATE_OBJECTS_EXPERIMENT，WDK 10.0.28000 的头删去了
    * 这个名称，这里按特性号直接用。 */
   count = 0;
   CHECK(ext.pfnGetSupportedExtendedFeatures(hdev, sc, &count, NULL) == S_OK);
   CHECK(count == 1);
   count = 0;
   CHECK(ext.pfnGetSupportedExtendedFeatures(
            hdev, (D3D12DDI_FEATURE_0020)13, &count,
            NULL) == S_OK);
   CHECK(count == 2);

   /* 上限低于着色器缓存时报 0 个（VIDEO=2、特性号 3；后者在 0110 版头写作
    * PASS_EXPERIMENT，28000 的头已删该名）。 */
   count = 7;
   CHECK(ext.pfnGetSupportedExtendedFeatures(
            hdev, D3D12DDI_FEATURE_0020_VIDEO, &count, NULL) == S_OK);
   CHECK(count == 0);
   count = 7;
   CHECK(ext.pfnGetSupportedExtendedFeatures(
            hdev, (D3D12DDI_FEATURE_0020)3, &count, NULL) ==
         S_OK);
   CHECK(count == 0);

   /* 列表：容量够时写一个，第二项不动。 */
   list[0] = D3D12DDI_FEATURE_0020_VIDEO;
   list[1] = D3D12DDI_FEATURE_0020_VIDEO;
   count = 2;
   CHECK(ext.pfnGetSupportedExtendedFeatures(hdev, sc, &count, list) == S_OK);
   CHECK(count == 1);
   CHECK(list[0] == sc);
   CHECK(list[1] == D3D12DDI_FEATURE_0020_VIDEO);

   /* 列表非空但容量为 0：无处写，返回 E_INVALIDARG 并写原因。 */
   count = 0;
   CHECK(ext.pfnGetSupportedExtendedFeatures(hdev, sc, &count, list) ==
         E_INVALIDARG);
   CHECK(sink_contains("*puFeatures=0 is smaller than the 1 supported "
                       "feature(s), return E_INVALIDARG"));

   /* 版本：着色器缓存两个版本 0021_0 与 0118_0（由旧到新）；别的特性号与枚举里
    * 没有的 0、1 都报 0 个版本、返回 S_OK。 */
   count = 0;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(hdev, sc, &count, NULL) ==
         S_OK);
   CHECK(count == 2);
   versions[0] = 0xFFFFFFFFu;
   versions[1] = 0xFFFFFFFFu;
   count = 2;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(hdev, sc, &count,
                                                    versions) == S_OK);
   CHECK(count == 2);
   CHECK(versions[0] == sc_version);
   CHECK(versions[1] == D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0);
   count = 3;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdev, D3D12DDI_FEATURE_0020_VIDEO, &count, NULL) == S_OK);
   CHECK(count == 0);
   count = 3;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdev, (D3D12DDI_FEATURE_0020)0, &count, NULL) == S_OK);
   CHECK(count == 0);
   count = 3;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdev, (D3D12DDI_FEATURE_0020)1, &count, NULL) == S_OK);
   CHECK(count == 0);

   /* 启用：只收着色器缓存与它的版本，同一次调用里置标志、记版本。别的特性号
    * 与版本按登记表的规则返回 E_INVALIDARG 并写原因，且不改设备上的标志。 */
   CHECK(sdev.shader_cache_enabled == false);
   CHECK(ext.pfnEnableExtendedFeature(hdev, sc, sc_version) == S_OK);
   CHECK(sdev.shader_cache_enabled == true);
   CHECK(sdev.ext_feature_version[4] == sc_version);
   CHECK(sink_contains("pfnEnableExtendedFeature: shader caching feature (4) "
                       "version 1 enabled on device "));
   CHECK(ext.pfnEnableExtendedFeature(
            hdev_off, D3D12DDI_FEATURE_0020_VIDEO, sc_version) ==
         E_INVALIDARG);
   CHECK(sdev_off.shader_cache_enabled == false);
   /* 0114 版（2）不在版本表里：拒绝并写原因（本设备第一次给出的未知版本，
    * 同一原因之后只计数）。 */
   CHECK(ext.pfnEnableExtendedFeature(hdev, sc, 2) == E_INVALIDARG);
   CHECK(sink_contains("Feature=4 Version=2: version is not one of the "
                       "supported versions"));
   CHECK(ext.pfnEnableExtendedFeature(hdev, sc, 0) == E_INVALIDARG);
   CHECK(ext.pfnEnableExtendedFeature(hdev, sc, sc_version + 1) ==
         E_INVALIDARG);
   CHECK(ext.pfnEnableExtendedFeature(hdev, (D3D12DDI_FEATURE_0020)0, 0) ==
         E_INVALIDARG);
   CHECK(sdev.shader_cache_enabled == true);
   CHECK(sdev.ext_feature_version[4] == sc_version);
   CHECK(sink_contains("Feature=2 Version=1: feature is not reported by this "
                       "device"));
   CHECK(sink_contains("Feature=4 Version=2: version is not one of the "
                       "supported versions"));
   CHECK(sink_contains("Feature=0 Version=0: feature is not registered"));
   CHECK(sink_contains("return E_INVALIDARG (0x80070057)"));

   /* 回调表：表类型 10 按值存一份副本，两项逐字段相同。 */
   memset(&callbacks, 0, sizeof(callbacks));
   callbacks.pfnShaderCacheGetValueCb = test_shader_cache_get_value;
   callbacks.pfnShaderCacheStoreValueCb = test_shader_cache_store_value;
   CHECK(sdev.shader_cache_callbacks.pfnShaderCacheGetValueCb == NULL);
   CHECK(sdev.shader_cache_callbacks.pfnShaderCacheStoreValueCb == NULL);
   CHECK(ext.pfnSetExtendedFeatureCallbacks(
            hdev, D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS, &callbacks,
            sizeof(callbacks)) == S_OK);
   CHECK(memcmp(&sdev.shader_cache_callbacks, &callbacks,
                sizeof(callbacks)) == 0);
   CHECK(sdev.shader_cache_callbacks.pfnShaderCacheGetValueCb ==
         test_shader_cache_get_value);
   CHECK(sdev.shader_cache_callbacks.pfnShaderCacheStoreValueCb ==
         test_shader_cache_store_value);
   CHECK(sink_contains(" stored D3D12DDI_SHADERCACHE_CALLBACKS_0021: "
                       "pfnShaderCacheGetValueCb=set "
                       "pfnShaderCacheStoreValueCb=set, Table=10 TableSize="));

   /* 收回调表不启用缓存：另一个设备存了表，标志仍为假。 */
   CHECK(ext.pfnSetExtendedFeatureCallbacks(
            hdev_off, D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS,
            &callbacks, sizeof(callbacks)) == S_OK);
   CHECK(sdev_off.shader_cache_enabled == false);

   /* 别的表类型找不到行（含枚举里没有的 5、18 与扩展特性表自身 27），返回
    * E_INVALIDARG 并写原因，不改副本。 */
   CHECK(ext.pfnSetExtendedFeatureCallbacks(
            hdev, D3D12DDI_TABLE_TYPE_0096_EXTENDED_FEATURES, &callbacks,
            sizeof(callbacks)) == E_INVALIDARG);
   CHECK(ext.pfnSetExtendedFeatureCallbacks(
            hdev, D3D12DDI_TABLE_TYPE_0020_DEVICE_VIDEO, &callbacks,
            sizeof(callbacks)) == E_INVALIDARG);
   CHECK(ext.pfnSetExtendedFeatureCallbacks(
            hdev, (D3D12DDI_TABLE_TYPE)5, &callbacks, sizeof(callbacks)) ==
         E_INVALIDARG);
   CHECK(ext.pfnSetExtendedFeatureCallbacks(
            hdev, (D3D12DDI_TABLE_TYPE)18, &callbacks, sizeof(callbacks)) ==
         E_INVALIDARG);
   CHECK(memcmp(&sdev.shader_cache_callbacks, &callbacks,
                sizeof(callbacks)) == 0);
   CHECK(sink_contains("Table=27 TableSize="));

   /* 表类型 10 但表为空、或大小装不下整张表：返回 E_INVALIDARG，不改副本。 */
   CHECK(ext.pfnSetExtendedFeatureCallbacks(
            hdev, D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS, NULL,
            sizeof(callbacks)) == E_INVALIDARG);
   CHECK(ext.pfnSetExtendedFeatureCallbacks(
            hdev, D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS, &callbacks,
            sizeof(callbacks) - 1) == E_INVALIDARG);
   CHECK(memcmp(&sdev.shader_cache_callbacks, &callbacks,
                sizeof(callbacks)) == 0);
   CHECK(sink_contains("pfnSetExtendedFeatureCallbacks: invalid argument: "
                       "device "));

   /* 0118 版（3）：启用后表类型 10 只收 24 字节的三项表；同一设备再交 16 字节的
    * 0021 表时按大小不符拒绝，已存的三项不变。 */
   memset(&callbacks_118, 0, sizeof(callbacks_118));
   callbacks_118.pfnShaderCacheGetValueCb = test_shader_cache_get_value_0118;
   callbacks_118.pfnShaderCacheStoreValueCb = test_shader_cache_store_value_0118;
   callbacks_118.pfnShaderCacheUnusedValueCb =
      test_shader_cache_unused_value_0118;
   CHECK(ext.pfnEnableExtendedFeature(
            hdev_118, sc, D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0) == S_OK);
   CHECK(sdev_118.shader_cache_enabled == true);
   CHECK(sdev_118.ext_feature_version[4] ==
         D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0);
   CHECK(ext.pfnSetExtendedFeatureCallbacks(
            hdev_118, D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS,
            &callbacks_118, sizeof(callbacks_118)) == S_OK);
   CHECK(memcmp(&sdev_118.shader_cache_callbacks_0118, &callbacks_118,
                sizeof(callbacks_118)) == 0);
   CHECK(sink_contains(" stored D3D12DDI_SHADERCACHE_CALLBACKS_0118: "
                       "pfnShaderCacheGetValueCb=set "
                       "pfnShaderCacheStoreValueCb=set "
                       "pfnShaderCacheUnusedValueCb=set, Table=10 "
                       "TableSize=24"));
   CHECK(ext.pfnSetExtendedFeatureCallbacks(
            hdev_118, D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS,
            &callbacks, sizeof(callbacks)) == E_INVALIDARG);
   CHECK(memcmp(&sdev_118.shader_cache_callbacks_0118, &callbacks_118,
                sizeof(callbacks_118)) == 0);
   CHECK(sink_contains("Expected=(24) "
                       "(D3D12DDI_SHADERCACHE_CALLBACKS_0118, exact)"));

   /* 同一原因只写第一次：第二种找不到行的表类型只计数，不再写行。 */
   CHECK(sink_count("no feature registers this callback table type") == 1);
}

/* ---- 4～7. 测试登记表（特性 2 报、特性 4 不报） ----------------------------- */

static void
case_test_registry(void)
{
   D3D12DDI_FEATURE_0020 fbuf[4];
   UINT32 vbuf[4];
   UINT32 features, versions;

   d3d12_ext_features_set_rows_for_test(test_rows,
                                        sizeof(test_rows) /
                                           sizeof(test_rows[0]));

   /* GetSupportedExtendedFeatures：只列"报"且不高于上限的行。 */
   sink_reset();
   features = 4;
   CHECK(ext.pfnGetSupportedExtendedFeatures(hdevice(),
                                             (D3D12DDI_FEATURE_0020)1,
                                             &features, fbuf) == S_OK);
   CHECK(features == 0);
   features = 4;
   CHECK(ext.pfnGetSupportedExtendedFeatures(hdevice(),
                                             (D3D12DDI_FEATURE_0020)2,
                                             &features, fbuf) == S_OK);
   CHECK(features == 1);
   CHECK(fbuf[0] == D3D12DDI_FEATURE_0020_VIDEO);
   features = 4;
   CHECK(ext.pfnGetSupportedExtendedFeatures(hdevice(),
                                             (D3D12DDI_FEATURE_0020)13,
                                             &features, fbuf) == S_OK);
   CHECK(features == 1);
   CHECK(fbuf[0] == D3D12DDI_FEATURE_0020_VIDEO);
   /* 容量 0 小于个数：返回 E_INVALIDARG 并写原因。 */
   features = 0;
   CHECK(ext.pfnGetSupportedExtendedFeatures(hdevice(),
                                             (D3D12DDI_FEATURE_0020)2,
                                             &features, fbuf) == E_INVALIDARG);
   CHECK(sink_contains("*puFeatures=0 is smaller than the 1 supported "
                       "feature(s)"));

   /* Versions(2) 两段式：先回个数 2，再写 [44, 30]。 */
   sink_reset();
   versions = 7;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdevice(), D3D12DDI_FEATURE_0020_VIDEO, &versions, NULL) == S_OK);
   CHECK(versions == 2);
   versions = 2;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdevice(), D3D12DDI_FEATURE_0020_VIDEO, &versions, vbuf) == S_OK);
   CHECK(versions == 2);
   CHECK(vbuf[0] == D3D12DDI_FEATURE_VERSION_VIDEO_0113_0);
   CHECK(vbuf[1] == D3D12DDI_FEATURE_VERSION_VIDEO_0099_0);
   /* 容量 1 小于个数：返回 E_INVALIDARG，不写数组。 */
   versions = 1;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdevice(), D3D12DDI_FEATURE_0020_VIDEO, &versions, vbuf) ==
         E_INVALIDARG);
   CHECK(sink_contains("*puFeatureVersions=1 is smaller than the 2 "
                       "version(s)"));
   /* 特性 4 在登记表里但本设备不报：S_OK、0 个。 */
   versions = 7;
   CHECK(ext.pfnGetSupportedExtendedFeatureVersions(
            hdevice(), D3D12DDI_FEATURE_0021_SHADERCACHING, &versions,
            NULL) == S_OK);
   CHECK(versions == 0);

   /* Enable：报出的特性与版本表里的每一版返回 S_OK，记进设备对象，启用函数被调
    * 一次；版本表外的版本与本设备不报的特性返回 E_INVALIDARG。 */
   sink_reset();
   enable_calls = 0;
   enable_version_seen = 0;
   dev.ext_feature_version[2] = 0;
   CHECK(ext.pfnEnableExtendedFeature(hdevice(), D3D12DDI_FEATURE_0020_VIDEO,
                                      D3D12DDI_FEATURE_VERSION_VIDEO_0113_0) ==
         S_OK);
   CHECK(enable_calls == 1);
   CHECK(enable_version_seen == D3D12DDI_FEATURE_VERSION_VIDEO_0113_0);
   CHECK(dev.ext_feature_version[2] ==
         D3D12DDI_FEATURE_VERSION_VIDEO_0113_0);
   CHECK(sink_contains("pfnEnableExtendedFeature: device "));
   CHECK(sink_contains("Feature=2 Version=44: enabled"));
   /* 启用的关键行按原因键只写第一次：重置日志之后启用的第二个版本才写出它
    * 的那一行。 */
   sink_reset();
   CHECK(ext.pfnEnableExtendedFeature(hdevice(), D3D12DDI_FEATURE_0020_VIDEO,
                                      D3D12DDI_FEATURE_VERSION_VIDEO_0099_0) ==
         S_OK);
   CHECK(enable_calls == 2);
   CHECK(enable_version_seen == D3D12DDI_FEATURE_VERSION_VIDEO_0099_0);
   CHECK(dev.ext_feature_version[2] ==
         D3D12DDI_FEATURE_VERSION_VIDEO_0099_0);
   CHECK(sink_contains("Feature=2 Version=30: enabled"));
   CHECK(ext.pfnEnableExtendedFeature(hdevice(), D3D12DDI_FEATURE_0020_VIDEO,
                                      37) == E_INVALIDARG);
   CHECK(sink_contains("Feature=2 Version=37"));
   CHECK(sink_contains("version is not one of the supported versions"));
   CHECK(ext.pfnEnableExtendedFeature(
            hdevice(), D3D12DDI_FEATURE_0021_SHADERCACHING, 1) == E_INVALIDARG);
   CHECK(sink_contains("Feature=4 Version=1"));
   CHECK(sink_contains("feature is not reported by this device"));
   CHECK(enable_calls == 2);
   CHECK(dev.ext_feature_version[4] == 0);

   /* SetExtendedFeatureCallbacks：没有行收表类型 10，写表类型与大小。 */
   sink_reset();
   CHECK(ext.pfnSetExtendedFeatureCallbacks(hdevice(),
                                            (D3D12DDI_TABLE_TYPE)10, NULL,
                                            64) == E_INVALIDARG);
   CHECK(sink_contains("Table=10 TableSize=64"));
   CHECK(sink_contains("no feature registers this callback table type"));

   d3d12_ext_features_set_rows_for_test(NULL, 0);
}

int
main(void)
{
   d3d12_log_set_sink(sink_collect, NULL);

   d3d12_ext_features_install(&ext);
   memset(&dev, 0, sizeof(dev));

   /* 真实登记表（VIDEO、着色器缓存与渲染通道三行）。 */
   case_real_registry_queries();
   case_render_pass_switch();
   case_real_registry_enable();
   case_null_count();
   case_shader_cache_row();

   /* 测试登记表两行，用完恢复真实登记表。 */
   case_test_registry();
   d3d12_ext_features_set_rows_for_test(NULL, 0);

   d3d12_log_set_sink(NULL, NULL);

   printf("d3d12_ext_features_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
