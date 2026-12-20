/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 编译器插件的能力表七项（模块文档 rk3588gpu-win/docs/d3d12/cache/compiler-plugin/）。
 *
 * 七项与正式头 D3D12DDI_COMPILER_CAPABILITIES_FUNCS 同序：
 *   - pfnGetCaps：按 ShaderCompilerPlugin.md 的类型走编译设备的能力回答，与用户态驱动的
 *     pfnGetCaps 是同一个回答函数（d3d12_caps_get），输入取离线传输的 GPU 号与
 *     核心掩码。类型不在名单里时返回 E_INVALIDARG（ShaderCompilerPlugin.md 以外的类型运行时不
 *     会问插件）。
 *   - pfnEnumerateAdapterFamilies：插件能编译的适配器族只有 Mali-G610 一族，族名
 *     按离线传输的 GPU 号查 d3d12_asd.c 的同一张表取得；下标越界回
 *     DXGI_ERROR_NOT_FOUND。
 *   - pfnEnumerateAdapterFamilyABIVersions：五条判定照 ShaderCompilerPlugin.md，只有缓存头的
 *     格式版本一个（d3d12_asd_abi_version），最新的在 [0]。
 *   - pfnGetEnumerateAdapterFamilyCompilerVersion 与 pfnGetApplicationProfileVersion：
 *     编译器版本与用户态驱动的 pfnShaderCacheGetCaps 回答同一个值；本驱动没有按应用
 *     的配置，应用配置版本恒为 0。
 *   - pfnCheckFormatSupport 与 pfnCheckMultisampleQualityLevels：走用户态驱动的两个
 *     同名入口（d3d12_format_support.c），设备是编译设备的前端设备对象。
 *
 * pTarget 收族下标与 ABI 版本，两者都不是本插件报出的值时写原因并返回 E_INVALIDARG
 * 。族下标单独一项的入口按"没有这一族"
 * 返回 DXGI_ERROR_NOT_FOUND，与枚举一致。
 *
 * 编译设备在这些入口第一次需要它时建（打开插件不建），插件对象销毁时拆。
 *
 * 文档：D12-CACH-PLUG
 */

#include "plugin/d3d12_plugin.h"

#include <string.h>

#include "d3d12_asd.h"
#include "d3d12_compile_device.h"
#include "d3d12_device.h"
#include "d3d12_format_support.h"

#include "lib/kmod/pan_wddm_offline.h"

/* 能力表回答的类型：ShaderCompilerPlugin.md 的名单，逐项与用户态驱动能力表里有的取值相同。
 * 名单之外的类型（包括本驱动不答的 OPTIONS 版本）返回 E_INVALIDARG。 */
static const D3D12DDICAPS_TYPE plugin_caps_types[] = {
   D3D12DDICAPS_TYPE_SHADER,
   D3D12DDICAPS_TYPE_D3D12_OPTIONS,
   D3D12DDICAPS_TYPE_OPTIONS_0090,
   D3D12DDICAPS_TYPE_OPTIONS_0091,
   D3D12DDICAPS_TYPE_OPTIONS_0093,
   D3D12DDICAPS_TYPE_OPTIONS_0098,
   D3D12DDICAPS_TYPE_OPTIONS_0101,
   D3D12DDICAPS_TYPE_OPTIONS_0102,
   D3D12DDICAPS_TYPE_OPTIONS_0109,
   D3D12DDICAPS_TYPE_OPTIONS_0110,
   D3D12DDICAPS_TYPE_OPTIONS_0118,
   D3D12DDICAPS_TYPE_SHADER_MODEL_6_8_OPTIONS_0110,
   D3D12DDICAPS_TYPE_0011_SHADER_MODELS,
   D3D12DDICAPS_TYPE_0081_3DPIPELINESUPPORT1,
};

/* 族的个数：本插件只编译 Mali-G610。 */
#define D3D12_PLUGIN_FAMILY_COUNT 1u

static bool
plugin_caps_type_allowed(D3D12DDICAPS_TYPE type)
{
   unsigned i;

   for (i = 0; i < sizeof(plugin_caps_types) / sizeof(plugin_caps_types[0]); i++) {
      if (plugin_caps_types[i] == type)
         return true;
   }
   return false;
}

/* 下标 0 的族名：按离线传输的 GPU 号查用户态驱动的同一张族名表。查不到（产品号不在
 * 表里）时返回 NULL，调用方按"没有这一族"回答。 */
static const WCHAR *
plugin_family_name(void)
{
   const struct pan_wddm_offline_props *props = pan_wddm_offline_props_g610();
   const WCHAR *family = NULL;

   if (props == NULL)
      return NULL;
   if (!d3d12_asd_adapter_family(props->gpu_id, &family))
      return NULL;
   return family;
}

/* 把族名写进定长区：区先由调用方清零，这里最多写 127 个字符，结尾留 0。 */
static void
plugin_write_family(D3D12DDI_COMPILER_ADAPTER_FAMILY *out, const WCHAR *family)
{
   size_t n = 0;

   while (family[n] != L'\0' &&
          n + 1 < sizeof(out->szAdapterFamily) / sizeof(WCHAR))
      n++;
   memcpy(out->szAdapterFamily, family, n * sizeof(WCHAR));
}

/* 族下标单独一项的入口：0 是 Mali-G610，其余没有这一族。 */
static HRESULT
plugin_family_by_index(UINT index, const char *entry)
{
   if (index >= D3D12_PLUGIN_FAMILY_COUNT || plugin_family_name() == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_FAMILY_INDEX,
         "%s: adapter family index %u: this plugin enumerates %u family "
         "(index 0, Mali-G610), return DXGI_ERROR_NOT_FOUND (0x887a0002)",
         entry, (unsigned)index, (unsigned)D3D12_PLUGIN_FAMILY_COUNT);
      return DXGI_ERROR_NOT_FOUND;
   }
   return S_OK;
}

/* pTarget 的核对：族下标与 ABI 版本都必须是本插件报出的值。 */
static bool
plugin_target_valid(const D3D12DDI_COMPILER_TARGET *pTarget, const char *entry)
{
   const uint64_t abi = d3d12_asd_abi_version();

   if (pTarget == NULL) {
      d3d12_plugin_log_reason(D3D12_PLUGIN_REASON_TARGET_NULL,
                              "%s: invalid argument: pTarget is NULL (adapter "
                              "family index %u and ABI version %llu are the only "
                              "target), return E_INVALIDARG (0x80070057)",
                              entry, 0u, (unsigned long long)abi);
      return false;
   }
   if (pTarget->AdapterFamilyIndex >= D3D12_PLUGIN_FAMILY_COUNT ||
       plugin_family_name() == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_TARGET_FAMILY,
         "%s: invalid argument: pTarget->AdapterFamilyIndex %u is not one of the "
         "%u famil%s this plugin enumerates (only index 0, Mali-G610), ABI "
         "version %llu, return E_INVALIDARG (0x80070057)",
         entry, (unsigned)pTarget->AdapterFamilyIndex,
         (unsigned)D3D12_PLUGIN_FAMILY_COUNT,
         D3D12_PLUGIN_FAMILY_COUNT == 1 ? "y" : "ies",
         (unsigned long long)pTarget->ABIVersion);
      return false;
   }
   if (pTarget->ABIVersion != abi) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_TARGET_ABI,
         "%s: invalid argument: pTarget names adapter family index %u ABI "
         "version %llu, this plugin supports only ABI version %llu (the header "
         "format version of the cache value), return E_INVALIDARG (0x80070057)",
         entry, (unsigned)pTarget->AdapterFamilyIndex,
         (unsigned long long)pTarget->ABIVersion, (unsigned long long)abi);
      return false;
   }
   return true;
}

/* 插件对象与编译设备：拿到前端设备对象与它的 D3D12DDI_HDEVICE。 */
static HRESULT
plugin_device(D3D12DDI_HCOMPILERDDI hCompilerDDI, const char *entry,
              struct d3d12_compile_device **out_cd, D3D12DDI_HDEVICE *out_h)
{
   struct d3d12_compile_device *cd = NULL;
   struct d3d12_plugin *p = d3d12_plugin_from_handle(hCompilerDDI, entry);
   HRESULT hr;

   if (p == NULL)
      return E_INVALIDARG;
   hr = d3d12_plugin_compile_device(p, &cd);
   if (FAILED(hr))
      return hr;
   *out_cd = cd;
   memset(out_h, 0, sizeof(*out_h));
   out_h->pDrvPrivate = d3d12_compile_device_device(cd);
   return S_OK;
}

static HRESULT APIENTRY
plugin_get_caps(D3D12DDI_HCOMPILERDDI hCompilerDDI,
                const D3D12DDI_COMPILER_TARGET *pTarget,
                const D3D12DDI_APPLICATION_DESC *pApplicationDesc,
                const D3D12DDIARG_GETCAPS *pCaps)
{
   struct d3d12_compile_device *cd = NULL;
   D3D12DDI_HDEVICE hdev;
   HRESULT hr;

   (void)pApplicationDesc;
   if (d3d12_plugin_from_handle(hCompilerDDI, "pfnGetCaps") == NULL)
      return E_INVALIDARG;
   if (!plugin_target_valid(pTarget, "pfnGetCaps"))
      return E_INVALIDARG;
   if (pCaps == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_CAPS_NULL,
         "pfnGetCaps: invalid argument: pTarget names adapter family index %u "
         "ABI version %llu, pCaps is NULL, return E_INVALIDARG (0x80070057)",
         (unsigned)pTarget->AdapterFamilyIndex,
         (unsigned long long)pTarget->ABIVersion);
      return E_INVALIDARG;
   }
   if (!plugin_caps_type_allowed(pCaps->Type)) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_CAPS_TYPE,
         "pfnGetCaps: invalid argument: caps type %d is not one of the types the "
         "compiler plugin answers (SHADER, D3D12_OPTIONS, OPTIONS_0090..0118, "
         "SHADER_MODEL_6_8_OPTIONS_0110, 0011_SHADER_MODELS, "
         "0081_3DPIPELINESUPPORT1), pData %p, DataSize %u, adapter family index "
         "%u, ABI version %llu, return E_INVALIDARG (0x80070057)",
         (int)pCaps->Type, pCaps->pData, (unsigned)pCaps->DataSize,
         (unsigned)pTarget->AdapterFamilyIndex,
         (unsigned long long)pTarget->ABIVersion);
      return E_INVALIDARG;
   }

   hr = plugin_device(hCompilerDDI, "pfnGetCaps", &cd, &hdev);
   if (FAILED(hr))
      return hr;
   hr = d3d12_compile_device_get_caps(cd, pCaps);
   d3d12_plugin_log_verbose("pfnGetCaps: caps type %d, DataSize %u, adapter "
                            "family index %u, ABI version %llu -> hr 0x%08lx",
                            (int)pCaps->Type, (unsigned)pCaps->DataSize,
                            (unsigned)pTarget->AdapterFamilyIndex,
                            (unsigned long long)pTarget->ABIVersion,
                            (unsigned long)hr);
   return hr;
}

static HRESULT APIENTRY
plugin_enumerate_adapter_families(D3D12DDI_HCOMPILERDDI hCompilerDDI,
                                  UINT AdapterFamilyIndex,
                                  D3D12DDI_COMPILER_ADAPTER_FAMILY *pAdapterFamily)
{
   const WCHAR *family;

   if (d3d12_plugin_from_handle(hCompilerDDI,
                                "pfnEnumerateAdapterFamilies") == NULL)
      return E_INVALIDARG;
   if (pAdapterFamily == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_FAMILY_NULL,
         "pfnEnumerateAdapterFamilies: invalid argument: adapter family index %u, "
         "pAdapterFamily is NULL, return E_INVALIDARG (0x80070057)",
         (unsigned)AdapterFamilyIndex);
      return E_INVALIDARG;
   }
   if (FAILED(plugin_family_by_index(AdapterFamilyIndex,
                                     "pfnEnumerateAdapterFamilies")))
      return DXGI_ERROR_NOT_FOUND;

   family = plugin_family_name();
   memset(pAdapterFamily, 0, sizeof(*pAdapterFamily));
   plugin_write_family(pAdapterFamily, family);
   d3d12_plugin_log_verbose("pfnEnumerateAdapterFamilies: index %u -> \"%ls\"",
                            (unsigned)AdapterFamilyIndex, family);
   return S_OK;
}

static HRESULT APIENTRY
plugin_enumerate_adapter_family_abi_versions(
   D3D12DDI_HCOMPILERDDI hCompilerDDI, UINT AdapterFamilyIndex,
   UINT *pNumABIVersions, UINT64 *pABIVersions)
{
   const uint64_t abi = d3d12_asd_abi_version();

   if (d3d12_plugin_from_handle(hCompilerDDI,
                                "pfnEnumerateAdapterFamilyABIVersions") == NULL)
      return E_INVALIDARG;
   if (pNumABIVersions == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_ABI_COUNT_NULL,
         "pfnEnumerateAdapterFamilyABIVersions: invalid argument: adapter family "
         "index %u, pNumABIVersions is NULL, pABIVersions %p, return E_INVALIDARG "
         "(0x80070057)",
         (unsigned)AdapterFamilyIndex, (void *)pABIVersions);
      return E_INVALIDARG;
   }
   /* 族不存在时计数写 0。 */
   if (FAILED(plugin_family_by_index(AdapterFamilyIndex,
                                     "pfnEnumerateAdapterFamilyABIVersions"))) {
      *pNumABIVersions = 0;
      return DXGI_ERROR_NOT_FOUND;
   }

   /* 只量大小：计数写 1 并返回 S_OK。 */
   if (pABIVersions == NULL) {
      *pNumABIVersions = 1;
      d3d12_plugin_log_verbose("pfnEnumerateAdapterFamilyABIVersions: adapter "
                               "family index %u: count query, 1 version (%llu)",
                               (unsigned)AdapterFamilyIndex,
                               (unsigned long long)abi);
      return S_OK;
   }
   /* 容量 0 而数组非空：放不下任何一个，返回 DXGI_ERROR_MORE_DATA，计数写 1
 * 。 */
   if (*pNumABIVersions == 0) {
      *pNumABIVersions = 1;
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_ABI_BUFFER_SMALL,
         "pfnEnumerateAdapterFamilyABIVersions: adapter family index %u: capacity "
         "0 with a non-null array %p, 1 ABI version (%llu) does not fit, return "
         "DXGI_ERROR_MORE_DATA (0x887a0003)",
         (unsigned)AdapterFamilyIndex, (void *)pABIVersions,
         (unsigned long long)abi);
      return DXGI_ERROR_MORE_DATA;
   }
   pABIVersions[0] = abi;
   if (*pNumABIVersions > 1) {
      *pNumABIVersions = 1;
      d3d12_plugin_log_verbose("pfnEnumerateAdapterFamilyABIVersions: adapter "
                               "family index %u: wrote 1 version %llu into a "
                               "larger buffer",
                               (unsigned)AdapterFamilyIndex,
                               (unsigned long long)abi);
      return S_OK;
   }
   d3d12_plugin_log_verbose("pfnEnumerateAdapterFamilyABIVersions: adapter family "
                            "index %u: wrote 1 version %llu",
                            (unsigned)AdapterFamilyIndex,
                            (unsigned long long)abi);
   return S_OK;
}

static HRESULT APIENTRY
plugin_enumerate_adapter_family_compiler_version(
   D3D12DDI_HCOMPILERDDI hCompilerDDI, UINT AdapterFamilyIndex,
   D3D12DDI_VERSION_NUMBER *pCompilerVersion)
{
   if (d3d12_plugin_from_handle(
          hCompilerDDI,
          "pfnGetEnumerateAdapterFamilyCompilerVersion") == NULL)
      return E_INVALIDARG;
   if (pCompilerVersion == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_VERSION_OUTPUT_NULL,
         "pfnGetEnumerateAdapterFamilyCompilerVersion: invalid argument: adapter "
         "family index %u, pCompilerVersion is NULL, return E_INVALIDARG "
         "(0x80070057)",
         (unsigned)AdapterFamilyIndex);
      return E_INVALIDARG;
   }
   if (FAILED(plugin_family_by_index(
                 AdapterFamilyIndex,
                 "pfnGetEnumerateAdapterFamilyCompilerVersion")))
      return DXGI_ERROR_NOT_FOUND;

   pCompilerVersion->Version = d3d12_asd_compiler_version();
   d3d12_plugin_log_verbose("pfnGetEnumerateAdapterFamilyCompilerVersion: adapter "
                            "family index %u -> compiler version 0x%016llx "
                            "(%u.%u.%u.%u)",
                            (unsigned)AdapterFamilyIndex,
                            (unsigned long long)pCompilerVersion->Version,
                            (unsigned)pCompilerVersion->VersionParts[3],
                            (unsigned)pCompilerVersion->VersionParts[2],
                            (unsigned)pCompilerVersion->VersionParts[1],
                            (unsigned)pCompilerVersion->VersionParts[0]);
   return S_OK;
}

static HRESULT APIENTRY
plugin_get_application_profile_version(
   D3D12DDI_HCOMPILERDDI hCompilerDDI,
   const D3D12DDI_COMPILER_TARGET *pTarget,
   const D3D12DDI_APPLICATION_DESC *pApplicationDesc,
   D3D12DDI_VERSION_NUMBER *pApplicationProfileVersion)
{
   if (d3d12_plugin_from_handle(hCompilerDDI,
                                "pfnGetApplicationProfileVersion") == NULL)
      return E_INVALIDARG;
   if (!plugin_target_valid(pTarget, "pfnGetApplicationProfileVersion"))
      return E_INVALIDARG;
   if (pApplicationProfileVersion == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_VERSION_OUTPUT_NULL,
         "pfnGetApplicationProfileVersion: invalid argument: adapter family index "
         "%u ABI version %llu, pApplicationProfileVersion is NULL, return "
         "E_INVALIDARG (0x80070057)",
         (unsigned)pTarget->AdapterFamilyIndex,
         (unsigned long long)pTarget->ABIVersion);
      return E_INVALIDARG;
   }
   /* 本驱动没有按应用的配置，任何应用描述都返回 0。 */
   pApplicationProfileVersion->Version = 0;
   d3d12_plugin_log_verbose("pfnGetApplicationProfileVersion: adapter family index "
                            "%u ABI version %llu, application \"%ls\" -> 0",
                            (unsigned)pTarget->AdapterFamilyIndex,
                            (unsigned long long)pTarget->ABIVersion,
                            pApplicationDesc != NULL &&
                                  pApplicationDesc->pName != NULL
                               ? pApplicationDesc->pName
                               : L"(none)");
   return S_OK;
}

static HRESULT APIENTRY
plugin_check_format_support(D3D12DDI_HCOMPILERDDI hCompilerDDI,
                            const D3D12DDI_COMPILER_TARGET *pTarget,
                            DXGI_FORMAT Format, UINT *pFormatSupport)
{
   struct d3d12_compile_device *cd = NULL;
   D3D12DDI_HDEVICE hdev;
   HRESULT hr;

   if (d3d12_plugin_from_handle(hCompilerDDI, "pfnCheckFormatSupport") == NULL)
      return E_INVALIDARG;
   if (!plugin_target_valid(pTarget, "pfnCheckFormatSupport"))
      return E_INVALIDARG;
   if (pFormatSupport == NULL) {
      d3d12_plugin_log_reason(
         D3D12_PLUGIN_REASON_FORMAT_OUTPUT_NULL,
         "pfnCheckFormatSupport: invalid argument: format %u, pFormatSupport is "
         "NULL, nothing written, return E_INVALIDARG (0x80070057)",
         (unsigned)Format);
      return E_INVALIDARG;
   }
   hr = plugin_device(hCompilerDDI, "pfnCheckFormatSupport", &cd, &hdev);
   if (FAILED(hr))
      return hr;
   d3d12_format_check_support(hdev, Format, pFormatSupport);
   return S_OK;
}

static BOOL APIENTRY
plugin_check_multisample_quality_levels(
   D3D12DDI_HCOMPILERDDI hCompilerDDI,
   const D3D12DDI_COMPILER_TARGET *pTarget, DXGI_FORMAT Format, UINT SampleCount,
   UINT QualityLevel)
{
   struct d3d12_compile_device *cd = NULL;
   D3D12DDI_HDEVICE hdev;
   UINT levels = 0;
   HRESULT hr;

   if (d3d12_plugin_from_handle(hCompilerDDI,
                                "pfnCheckMultisampleQualityLevels") == NULL)
      return FALSE;
   if (!plugin_target_valid(pTarget, "pfnCheckMultisampleQualityLevels"))
      return FALSE;
   hr = plugin_device(hCompilerDDI, "pfnCheckMultisampleQualityLevels", &cd,
                      &hdev);
   if (FAILED(hr))
      return FALSE;
   /* 用户态驱动的入口回质量档的个数，插件的入口回"这一档在不在里面"
 * 。 */
   d3d12_format_check_multisample_quality_levels(
      hdev, Format, SampleCount, D3D12DDI_MULTISAMPLE_QUALITY_LEVEL_FLAG_NONE,
      &levels);
   return QualityLevel < levels ? TRUE : FALSE;
}

void
d3d12_plugin_caps_install(D3D12DDI_COMPILER_CAPABILITIES_FUNCS *table)
{
   if (table == NULL)
      return;
   table->pfnGetCaps = plugin_get_caps;
   table->pfnEnumerateAdapterFamilies = plugin_enumerate_adapter_families;
   table->pfnEnumerateAdapterFamilyABIVersions =
      plugin_enumerate_adapter_family_abi_versions;
   table->pfnGetEnumerateAdapterFamilyCompilerVersion =
      plugin_enumerate_adapter_family_compiler_version;
   table->pfnGetApplicationProfileVersion = plugin_get_application_profile_version;
   table->pfnCheckFormatSupport = plugin_check_format_support;
   table->pfnCheckMultisampleQualityLevels =
      plugin_check_multisample_quality_levels;
}
