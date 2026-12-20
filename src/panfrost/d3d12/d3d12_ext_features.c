/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 扩展特性表四个函数的实现（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * 四个函数只在本文实现一次，逐行查一张按特性号升序的登记表，不按特性写分支。
 * 答复规则：
 * - pfnGetSupportedExtendedFeatures：只列"报"且特性号不大于
 *   HighestAllowedFeatureNumber 的行（该参数的含义查不到原文，按名字推断：高于
 *   它的特性运行时不打算启用）；pFeatures 为空时只写个数；不为空而 *puFeatures
 *   小于个数时返回 E_INVALIDARG；否则写满、*puFeatures 置个数（两段式查询的通行
 *   写法，上板读回运行时的两次入参）。
 * - pfnGetSupportedExtendedFeatureVersions：登记表里没有或本设备不报的特性回
 *   S_OK、0 个；有的回它的版本表，两段式同上。
 * - pfnEnableExtendedFeature：特性不在登记表里、本设备不报、版本不在版本表里，
 *   返回 E_INVALIDARG；否则把版本记进设备对象、调该行的启用函数并把它的返回值
 *   交回调用方。
 * - pfnSetExtendedFeatureCallbacks：按表类型找行；找到把回调表交给该行的函数，
 *   并把它的返回值交回调用方；找不到返回 E_INVALIDARG。
 *
 * 真实登记表现有三行，按特性号升序：
 * - VIDEO（特性 2，版本表 [44, 30]）："报不报"取设备的三类判定
 *   （d3d12_video_caps.c），缺省三类都不报；VIDEO 报出（实验开关开或翻了常量）
 *   时运行时据此填五张视频表、按版本表里的一档调启用。没有回调表。
 * - 着色器缓存（D3D12DDI_FEATURE_0021_SHADERCACHING，特性 4，版本表
 *   [D3D12DDI_FEATURE_VERSION_SHADERCACHE_0021_0 = 1,
 *   D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0 = 3]）：恒报，不看设备状态或开
 *   关。启用置设备对象的 shader_cache_enabled，并记下版本；运行时随后经
 *   pfnSetExtendedFeatureCallbacks 交来表类型 10
 *   （D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS）的回调表，按版本存进
 *   shader_cache_callbacks（0021，两个回调）或 shader_cache_callbacks_0118
 *   （0118，三个回调），查缓存与存缓存的模块用它（模块文档
 *   rk3588gpu-win/docs/d3d12/cache/shader-cache/）。0114 版（2）不在表里。
 * - 渲染通道（D3D12DDI_FEATURE_0043_RENDER_PASS，特性 10，版本
 *   D3D12DDI_FEATURE_VERSION_RENDER_PASS_0053_0 = 2）："报不报"与 1006 的
 *   RenderPassTier 取同一个判定（d3d12_caps.c 的
 *   d3d12_caps_render_pass_supported，RK_D3D12_RPASS 为 "0" 时不报）；报出后运
 *   行时才要表类型 20 并交下应用的 BeginRenderPass/EndRenderPass。没有回调表。
 * 缺省两个查询报 [4, 10]；VIDEO 报出时报 [2, 4, 10]。开发板实测的调用次序：
 * 填完表类型 27 立即调 pfnGetSupportedExtendedFeatures，再查特性 4 的版本、
 * 启用特性 4 版本 1、交表类型 10 的回调表。
 *
 * 原型见 [SDK: um/d3d12umddi.h]；特性枚举见 [SDK: 同上]；
 * 着色器缓存一节与回调表见 [SDK: 同上]。
 *
 * 日志按"只写一次再计数"（D3D12_LOG_ONCE，原因键是用途），行文以 DDI 名开头。
 * 计数指针为空与"0 个"两种答复的串。
 *
 * 文档：D12-LOAD-DDI
 */

#include "d3d12_ext_features.h"

#include <string.h>

#include "d3d12_caps.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_video_caps.h"

/* VIDEO 特性（特性 2）可报的版本表，新的在前：D3D12DDI_FEATURE_VERSION_VIDEO_0113_0
 * （44）与 D3D12DDI_FEATURE_VERSION_VIDEO_0099_0（30）。44 含 0102、0103、0109
 * 各版的内容（五张视频表按它取新版结构），30 是起点报告的版本；不报 31～43
 * （查找表的布局在 42、43 改过，中间版的表结构写不出）。 */
static const UINT32 video_feature_versions[] = {
   D3D12DDI_FEATURE_VERSION_VIDEO_0113_0,
   D3D12DDI_FEATURE_VERSION_VIDEO_0099_0,
};

/* VIDEO 一行的启用函数：启用的版本已由 pfnEnableExtendedFeature 记进设备对象
 * （ext_feature_version[2]），这里写一行，并把它同时记进适配器对象：五张视频表
 * 在适配器一级的 pfnFillDDITable 里填，按这个版本取结构（44 时设备视频、处理
 * 列表、编码列表是新版）。设备没有适配器（单测的假设备）时适配器一项不记。 */
static HRESULT APIENTRY
video_feature_enable(D3D12DDI_HDEVICE hDevice, UINT32 feature_version)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;

   if (dev != NULL)
      d3d12_adapter_record_video_feature_version(dev->adapter, feature_version);
   D3D12_LOG_ONCE("video feature enabled",
                  "pfnEnableExtendedFeature: video feature (2) version %u "
                  "enabled on device %p, the video function tables answer "
                  "from now on",
                  feature_version, hDevice.pDrvPrivate);
   return S_OK;
}

/* 着色器缓存特性（特性 4）可报的版本表：0021 版（1，单个值）与 0118 版（3，两份
 * 值、ABI 能力表、未用回调）。不报 0114 版（2）：0118 的回调表与函数表取代了
 * 0114 的两张，0114 的 pfnShaderCacheGetDescCb 与
 * pfnShaderCacheSetApplicationInfo 本驱动不用，运行时在两版都认识时取驱动报出的
 * 最高版。次序照单测的期望由旧到新。 */
static const UINT32 shader_cache_feature_versions[] = {
   D3D12DDI_FEATURE_VERSION_SHADERCACHE_0021_0,
   D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0,
};

/* 渲染通道特性（特性 10）可报的版本表：D3D12DDI_FEATURE_VERSION_RENDER_PASS_0053_0
 * （2）。版本 2 对应表类型 20 的 0053 版，两个入口即 pfnBeginRenderPass 与
 * pfnEndRenderPass。 */
static const UINT32 render_pass_feature_versions[] = {
   D3D12DDI_FEATURE_VERSION_RENDER_PASS_0053_0,
};

/* 渲染通道一行的启用函数：运行时在报出特性 10 之后启用版本 2，随后才要表类型
 * 20 并交下应用的 BeginRenderPass/EndRenderPass。启用的版本已由
 * pfnEnableExtendedFeature 记进设备对象（ext_feature_version[10]），这里写一行。 */
static HRESULT APIENTRY
render_pass_feature_enable(D3D12DDI_HDEVICE hDevice, UINT32 feature_version)
{
   D3D12_LOG_ONCE("render pass feature enabled",
                  "pfnEnableExtendedFeature: render pass feature (10) version "
                  "%u enabled on device %p, pfnBeginRenderPass and "
                  "pfnEndRenderPass answer from now on",
                  feature_version, hDevice.pDrvPrivate);
   return S_OK;
}

/* 着色器缓存一行的启用函数：置设备对象的 shader_cache_enabled（查缓存与存缓存
 * 的模块只在它为真时调回调）。hDevice 的私有内存就是建设备时构造的设备对象
 * （d3d12_device.c 的 pfnCreateDevice），这里只取指针；为空时无处记，回
 * E_INVALIDARG 并写原因。 */
static HRESULT APIENTRY
shader_cache_feature_enable(D3D12DDI_HDEVICE hDevice, UINT32 feature_version)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;

   if (!dev) {
      D3D12_LOG_ONCE("shader cache null device",
                     "pfnEnableExtendedFeature: invalid argument: device %p "
                     "Feature=%u FeatureVersion=%u, return E_INVALIDARG "
                     "(0x80070057)",
                     hDevice.pDrvPrivate,
                     (unsigned)D3D12DDI_FEATURE_0021_SHADERCACHING,
                     feature_version);
      return E_INVALIDARG;
   }
   dev->shader_cache_enabled = true;
   D3D12_LOG_ONCE("shader cache feature enabled",
                  "pfnEnableExtendedFeature: shader caching feature (4) "
                  "version %u enabled on device %p, the shader cache "
                  "callbacks come next",
                  feature_version, (void *)dev);
   return S_OK;
}

/* 着色器缓存一行的收表函数：收表类型 10 的回调表，按启用时的版本收整张表：
 * - 启用 0118 版（3）时收 D3D12DDI_SHADERCACHE_CALLBACKS_0118（24 字节，三个
 *   回调），大小不是 24 时返回 E_INVALIDARG 并写原因；
 * - 启用 0021 版（1）或尚未启用时与起点相同：收
 *   D3D12DDI_SHADERCACHE_CALLBACKS_0021（不小于 16 字节，两个回调）。
 * 两种都按值存一份副本进设备对象（不保存 pTable）。设备句柄为空、表为空或大小
 * 装不下整张表时返回 E_INVALIDARG 并写原因，都不改设备上的副本。没有交来表时设备
 * 上的两项为零（建设备时清零），查缓存时按未命中处理。收表不启用缓存。 */
static HRESULT APIENTRY
shader_cache_set_callbacks(D3D12DDI_HDEVICE hDevice, const void *pTable,
                           SIZE_T TableSize)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   const int Table = (int)D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS;

   if (!dev) {
      D3D12_LOG_ONCE("shader cache null device",
                     "pfnSetExtendedFeatureCallbacks: invalid argument: device "
                     "%p Table=%d pTable=%p TableSize=%llu, return E_INVALIDARG "
                     "(0x80070057)",
                     hDevice.pDrvPrivate, Table, pTable,
                     (unsigned long long)TableSize);
      return E_INVALIDARG;
   }
   if (dev->ext_feature_version[(unsigned)D3D12DDI_FEATURE_0021_SHADERCACHING] >=
       D3D12DDI_FEATURE_VERSION_SHADERCACHE_0118_0) {
      if (!pTable || TableSize != sizeof(D3D12DDI_SHADERCACHE_CALLBACKS_0118)) {
         D3D12_LOG_ONCE("bad table 0118",
                        "pfnSetExtendedFeatureCallbacks: invalid argument: "
                        "device %p Table=%d pTable=%p TableSize=%llu "
                        "Expected=(%llu) (D3D12DDI_SHADERCACHE_CALLBACKS_0118, "
                        "exact), return E_INVALIDARG (0x80070057)",
                        (void *)dev, Table, pTable,
                        (unsigned long long)TableSize,
                        (unsigned long long)sizeof(
                           D3D12DDI_SHADERCACHE_CALLBACKS_0118));
         return E_INVALIDARG;
      }
      memcpy(&dev->shader_cache_callbacks_0118, pTable,
             sizeof(dev->shader_cache_callbacks_0118));
      D3D12_LOG_ONCE("callbacks stored 0118",
                     "pfnSetExtendedFeatureCallbacks: device %p stored "
                     "D3D12DDI_SHADERCACHE_CALLBACKS_0118: pfnShaderCacheGetValue"
                     "Cb=%s pfnShaderCacheStoreValueCb=%s "
                     "pfnShaderCacheUnusedValueCb=%s, Table=%d TableSize=%llu",
                     (void *)dev,
                     dev->shader_cache_callbacks_0118.pfnShaderCacheGetValueCb
                        ? "set"
                        : "NULL",
                     dev->shader_cache_callbacks_0118.pfnShaderCacheStoreValueCb
                        ? "set"
                        : "NULL",
                     dev->shader_cache_callbacks_0118.pfnShaderCacheUnusedValueCb
                        ? "set"
                        : "NULL",
                     Table, (unsigned long long)TableSize);
      return S_OK;
   }
   if (!pTable || TableSize < sizeof(D3D12DDI_SHADERCACHE_CALLBACKS_0021)) {
      D3D12_LOG_ONCE("bad table",
                     "pfnSetExtendedFeatureCallbacks: invalid argument: "
                     "device %p Table=%d pTable=%p TableSize=%llu "
                     "Expected>=(%llu) (D3D12DDI_SHADERCACHE_CALLBACKS_0021), "
                     "return E_INVALIDARG (0x80070057)",
                     (void *)dev, Table, pTable,
                     (unsigned long long)TableSize,
                     (unsigned long long)sizeof(
                        D3D12DDI_SHADERCACHE_CALLBACKS_0021));
      return E_INVALIDARG;
   }
   memcpy(&dev->shader_cache_callbacks, pTable,
          sizeof(dev->shader_cache_callbacks));
   D3D12_LOG_ONCE("callbacks stored",
                  "pfnSetExtendedFeatureCallbacks: device %p stored "
                  "D3D12DDI_SHADERCACHE_CALLBACKS_0021: pfnShaderCacheGetValue"
                  "Cb=%s pfnShaderCacheStoreValueCb=%s, Table=%d TableSize=%llu",
                  (void *)dev,
                  dev->shader_cache_callbacks.pfnShaderCacheGetValueCb ? "set"
                                                                       : "NULL",
                  dev->shader_cache_callbacks.pfnShaderCacheStoreValueCb
                     ? "set"
                     : "NULL",
                  Table, (unsigned long long)TableSize);
   return S_OK;
}

/* 真实登记表，行按特性号升序：
 * - VIDEO（特性 2，版本表 [44, 30]）："报不报"取设备的三类判定（d3d12_video_caps.c
 *   的 d3d12_video_caps_video_feature_supported）；没有回调表
 *   （callback_table_type 0、set_callbacks 空）。
 * - 着色器缓存（特性 4，版本表 [1, 3]）：supported 为空即恒报；回调表是表类型
 *   10，启用 3 时按 0118 版的 24 字节表收。
 * - 渲染通道（特性 10，版本 0053_0 = 2）："报不报"与 1006 的 RenderPassTier 取
 *   同一个判定（d3d12_caps_render_pass_supported：RK_D3D12_RPASS 为 "0" 时不报）；
 *   没有回调表。 */
static const struct d3d12_ext_feature_row ext_feature_rows[] = {
   { D3D12DDI_FEATURE_0020_VIDEO, video_feature_versions,
     (UINT32)(sizeof(video_feature_versions) /
              sizeof(video_feature_versions[0])),
     d3d12_video_caps_video_feature_supported, video_feature_enable,
     (D3D12DDI_TABLE_TYPE)0, NULL },
   { D3D12DDI_FEATURE_0021_SHADERCACHING, shader_cache_feature_versions,
     (UINT32)(sizeof(shader_cache_feature_versions) /
              sizeof(shader_cache_feature_versions[0])),
     NULL, shader_cache_feature_enable,
     D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS, shader_cache_set_callbacks },
   { D3D12DDI_FEATURE_0043_RENDER_PASS, render_pass_feature_versions,
     (UINT32)(sizeof(render_pass_feature_versions) /
              sizeof(render_pass_feature_versions[0])),
     d3d12_caps_render_pass_feature_supported, render_pass_feature_enable,
     (D3D12DDI_TABLE_TYPE)0, NULL },
};
static const unsigned ext_feature_row_count =
   sizeof(ext_feature_rows) / sizeof(ext_feature_rows[0]);

/* 单测设的登记表；非空时四个函数改查它（d3d12_ext_features_set_rows_for_test），
 * 为空用真实登记表。 */
static const struct d3d12_ext_feature_row *test_rows;
static unsigned test_row_count;

void
d3d12_ext_features_set_rows_for_test(const struct d3d12_ext_feature_row *rows,
                                     unsigned count)
{
   test_rows = rows;
   test_row_count = count;
}

/* 本次调用要查的登记表与个数。 */
static void
current_rows(const struct d3d12_ext_feature_row **rows, unsigned *count)
{
   if (test_rows) {
      *rows = test_rows;
      *count = test_row_count;
   } else {
      *rows = ext_feature_rows;
      *count = ext_feature_row_count;
   }
}

/* 行在本设备上报不报；supported 为空按报处理。 */
static int
row_supported(const struct d3d12_ext_feature_row *row, D3D12DDI_HDEVICE hDevice)
{
   return row->supported ? row->supported(hDevice) : 1;
}

/* 按特性号找行；登记表按特性号升序，行数以个位数计，线性查即可。 */
static const struct d3d12_ext_feature_row *
find_row(const struct d3d12_ext_feature_row *rows, unsigned count,
         D3D12DDI_FEATURE_0020 feature)
{
   unsigned i;

   for (i = 0; i < count; i++) {
      if ((unsigned long)rows[i].feature == (unsigned long)feature)
         return &rows[i];
   }
   return NULL;
}

/* ---- pfnGetSupportedExtendedFeatures --------------------------------------- */

static HRESULT APIENTRY
ddi_get_supported_extended_features(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_FEATURE_0020 HighestAllowedFeatureNumber,
   UINT32 *puFeatures, D3D12DDI_FEATURE_0020 *pFeatures)
{
   const struct d3d12_ext_feature_row *rows;
   D3D12DDI_FEATURE_0020 first = (D3D12DDI_FEATURE_0020)0;
   unsigned count, reported = 0, i, n;

   if (!puFeatures) {
      D3D12_LOG_ONCE("null count",
                     "pfnGetSupportedExtendedFeatures: invalid argument: "
                     "device %p puFeatures is NULL, return E_INVALIDARG "
                     "(0x80070057)",
                     hDevice.pDrvPrivate);
      return E_INVALIDARG;
   }
   current_rows(&rows, &count);
   for (i = 0; i < count; i++) {
      if (!row_supported(&rows[i], hDevice))
         continue;
      if ((unsigned long)rows[i].feature >
          (unsigned long)HighestAllowedFeatureNumber)
         continue;
      if (reported == 0)
         first = rows[i].feature;
      reported++;
   }
   if (reported == 0) {
      D3D12_LOG_ONCE("none",
                     "pfnGetSupportedExtendedFeatures: device %p "
                     "HighestAllowedFeatureNumber=%u *puFeatures in=%u: no "
                     "extended feature supported, *puFeatures=0",
                     hDevice.pDrvPrivate, (unsigned)HighestAllowedFeatureNumber,
                     (unsigned)*puFeatures);
      *puFeatures = 0;
      return S_OK;
   }
   if (!pFeatures) {
      /* 两段式的第一段：只写个数。 */
      D3D12_LOG_ONCE("report count",
                     "pfnGetSupportedExtendedFeatures: device %p "
                     "HighestAllowedFeatureNumber=%u *puFeatures in=%u: "
                     "report %u feature(s), first=%u (count only)",
                     hDevice.pDrvPrivate, (unsigned)HighestAllowedFeatureNumber,
                     (unsigned)*puFeatures, reported, (unsigned)first);
      *puFeatures = reported;
      return S_OK;
   }
   if (*puFeatures < reported) {
      D3D12_LOG_ONCE("small buffer",
                     "pfnGetSupportedExtendedFeatures: device %p "
                     "HighestAllowedFeatureNumber=%u *puFeatures=%u is "
                     "smaller than the %u supported feature(s), return "
                     "E_INVALIDARG (0x80070057)",
                     hDevice.pDrvPrivate, (unsigned)HighestAllowedFeatureNumber,
                     (unsigned)*puFeatures, reported);
      return E_INVALIDARG;
   }
   n = 0;
   for (i = 0; i < count; i++) {
      if (!row_supported(&rows[i], hDevice))
         continue;
      if ((unsigned long)rows[i].feature >
          (unsigned long)HighestAllowedFeatureNumber)
         continue;
      pFeatures[n++] = rows[i].feature;
   }
   *puFeatures = reported;
   D3D12_LOG_ONCE("report",
                  "pfnGetSupportedExtendedFeatures: device %p "
                  "HighestAllowedFeatureNumber=%u *puFeatures in=%u: wrote %u "
                  "feature(s), first=%u",
                  hDevice.pDrvPrivate, (unsigned)HighestAllowedFeatureNumber,
                  (unsigned)*puFeatures, reported, (unsigned)first);
   return S_OK;
}

/* ---- pfnGetSupportedExtendedFeatureVersions -------------------------------- */

static HRESULT APIENTRY
ddi_get_supported_extended_feature_versions(
   D3D12DDI_HDEVICE hDevice, D3D12DDI_FEATURE_0020 Feature,
   UINT32 *puFeatureVersions, UINT32 *pFeatureVersions)
{
   const struct d3d12_ext_feature_row *rows, *row;
   unsigned count;

   if (!puFeatureVersions) {
      D3D12_LOG_ONCE("null count",
                     "pfnGetSupportedExtendedFeatureVersions: invalid "
                     "argument: device %p Feature=%u puFeatureVersions is "
                     "NULL, return E_INVALIDARG (0x80070057)",
                     hDevice.pDrvPrivate, (unsigned)Feature);
      return E_INVALIDARG;
   }
   current_rows(&rows, &count);
   row = find_row(rows, count, Feature);
   if (!row || !row_supported(row, hDevice) || row->version_count == 0) {
      D3D12_LOG_ONCE("none",
                     "pfnGetSupportedExtendedFeatureVersions: device %p "
                     "Feature=%u: no extended feature supported, "
                     "*puFeatureVersions=0",
                     hDevice.pDrvPrivate, (unsigned)Feature);
      *puFeatureVersions = 0;
      return S_OK;
   }
   if (!pFeatureVersions) {
      /* 两段式的第一段：只写个数。 */
      D3D12_LOG_ONCE("report count",
                     "pfnGetSupportedExtendedFeatureVersions: device %p "
                     "Feature=%u: %u version(s), first=%u (count only)",
                     hDevice.pDrvPrivate, (unsigned)Feature,
                     (unsigned)row->version_count,
                     row->version_count ? (unsigned)row->versions[0] : 0u);
      *puFeatureVersions = row->version_count;
      return S_OK;
   }
   if (*puFeatureVersions < row->version_count) {
      D3D12_LOG_ONCE("small buffer",
                     "pfnGetSupportedExtendedFeatureVersions: device %p "
                     "Feature=%u *puFeatureVersions=%u is smaller than the %u "
                     "version(s), return E_INVALIDARG (0x80070057)",
                     hDevice.pDrvPrivate, (unsigned)Feature,
                     (unsigned)*puFeatureVersions, (unsigned)row->version_count);
      return E_INVALIDARG;
   }
   memcpy(pFeatureVersions, row->versions,
          row->version_count * sizeof(UINT32));
   *puFeatureVersions = row->version_count;
   D3D12_LOG_ONCE("report",
                  "pfnGetSupportedExtendedFeatureVersions: device %p "
                  "Feature=%u: wrote %u version(s), first=%u",
                  hDevice.pDrvPrivate, (unsigned)Feature,
                  (unsigned)row->version_count, (unsigned)row->versions[0]);
   return S_OK;
}

/* ---- pfnEnableExtendedFeature ---------------------------------------------- */

static HRESULT APIENTRY
ddi_enable_extended_feature(D3D12DDI_HDEVICE hDevice,
                            D3D12DDI_FEATURE_0020 Feature,
                            UINT32 FeatureVersion)
{
   const struct d3d12_ext_feature_row *rows, *row;
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   unsigned count, i;

   current_rows(&rows, &count);
   row = find_row(rows, count, Feature);
   if (!row) {
      D3D12_LOG_ONCE("not registered",
                     "pfnEnableExtendedFeature: device %p Feature=%u "
                     "Version=%u: feature is not registered, return "
                     "E_INVALIDARG (0x80070057)",
                     hDevice.pDrvPrivate, (unsigned)Feature, FeatureVersion);
      return E_INVALIDARG;
   }
   if (!row_supported(row, hDevice)) {
      D3D12_LOG_ONCE("not reported",
                     "pfnEnableExtendedFeature: device %p Feature=%u "
                     "Version=%u: feature is not reported by this device, "
                     "return E_INVALIDARG (0x80070057)",
                     hDevice.pDrvPrivate, (unsigned)Feature, FeatureVersion);
      return E_INVALIDARG;
   }
   for (i = 0; i < row->version_count; i++) {
      if (row->versions[i] == FeatureVersion)
         break;
   }
   if (i == row->version_count) {
      D3D12_LOG_ONCE("unknown version",
                     "pfnEnableExtendedFeature: device %p Feature=%u "
                     "Version=%u: version is not one of the supported "
                     "versions, return E_INVALIDARG (0x80070057)",
                     hDevice.pDrvPrivate, (unsigned)Feature, FeatureVersion);
      return E_INVALIDARG;
   }
   /* 启用的版本记在设备对象上：扩展特性按设备启用，后续包按它判断该特性的表
    * 是否可用。设备句柄为空（假运行时）或特性号在记录数组之外时不记。 */
   if (dev && (unsigned long)Feature < D3D12_EXT_FEATURE_VERSION_COUNT)
      dev->ext_feature_version[(unsigned long)Feature] = FeatureVersion;
   D3D12_LOG_ONCE("enabled",
                  "pfnEnableExtendedFeature: device %p Feature=%u Version=%u: "
                  "enabled",
                  hDevice.pDrvPrivate, (unsigned)Feature, FeatureVersion);
   if (row->enable)
      return row->enable(hDevice, FeatureVersion);
   return S_OK;
}

/* ---- pfnSetExtendedFeatureCallbacks ---------------------------------------- */

static HRESULT APIENTRY
ddi_set_extended_feature_callbacks(D3D12DDI_HDEVICE hDevice,
                                   D3D12DDI_TABLE_TYPE Table,
                                   const void *pTable, SIZE_T TableSize)
{
   const struct d3d12_ext_feature_row *rows;
   unsigned count, i;

   current_rows(&rows, &count);
   for (i = 0; i < count; i++) {
      if ((unsigned long)rows[i].callback_table_type == (unsigned long)Table &&
          rows[i].set_callbacks) {
         D3D12_LOG_ONCE("callbacks",
                        "pfnSetExtendedFeatureCallbacks: device %p Table=%d "
                        "TableSize=%llu: passed to feature %u",
                        hDevice.pDrvPrivate, (int)Table,
                        (unsigned long long)TableSize, (unsigned)rows[i].feature);
         return rows[i].set_callbacks(hDevice, pTable, TableSize);
      }
   }
   D3D12_LOG_ONCE("no row",
                  "pfnSetExtendedFeatureCallbacks: device %p Table=%d "
                  "TableSize=%llu pTable=%p: no feature registers this "
                  "callback table type, return E_INVALIDARG (0x80070057)",
                  hDevice.pDrvPrivate, (int)Table,
                  (unsigned long long)TableSize, pTable);
   return E_INVALIDARG;
}

/* ---- 装表 ------------------------------------------------------------------- */

void
d3d12_ext_features_install(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 *table)
{
   if (!table)
      return;
   table->pfnGetSupportedExtendedFeatures = ddi_get_supported_extended_features;
   table->pfnGetSupportedExtendedFeatureVersions =
      ddi_get_supported_extended_feature_versions;
   table->pfnEnableExtendedFeature = ddi_enable_extended_feature;
   table->pfnSetExtendedFeatureCallbacks = ddi_set_extended_feature_callbacks;
}

void
d3d12_ext_features_install_queries(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 *table)
{
   if (!table)
      return;
   table->pfnGetSupportedExtendedFeatures = ddi_get_supported_extended_features;
   table->pfnGetSupportedExtendedFeatureVersions =
      ddi_get_supported_extended_feature_versions;
}
