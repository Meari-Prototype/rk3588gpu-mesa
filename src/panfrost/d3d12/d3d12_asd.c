/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 预编译着色器数据库的版本与能力（模块文档
 * rk3588gpu-win/docs/d3d12/cache/shader-cache/）。
 *
 * 三项版本取值的规则写在 d3d12_asd.h。族名表按 GPU 号的产品号（高 16 位）查，
 * 表里只有 Mali-G610：本驱动只认 RK3588 的 G610，别的产品号在上板取能力时写明
 * 产品号并返回 E_FAIL，不做猜测。
 *
 * pfnShaderCacheGetCaps 的两个结构大小取 DDI 的 0118 与 0114 两版（288 与 264
 * 字节，d3d12_asd_ddi.h 有断言）。运行时按自己认识的结构大小给 DataSize；本驱动
 * 两版都答，旧运行时（只认识 0114 版）也能读到族名与 32 位 ABI 范围。
 *
 * 文档：D12-CACH-SHC
 */

#include "d3d12_asd.h"

#include <string.h>

#include "d3d12_adapter.h"
#include "d3d12_cache_rules.h"
#include "d3d12_caps_rules.h"
#include "d3d12_device.h"
#include "d3d12_log.h"
#include "d3d12_version.h"

/* 头格式版本为 0 时"版本 0 保留"的约定被破坏，编译期挡住。 */
_Static_assert(D3D12_CACHE_FORMAT_VERSION != 0,
               "ABI version 0 is reserved and cannot be the header version");

/* 产品号到族名。产品号是 GPU 号的高 16 位；同一产品号的芯片共用一份编译结果，
 * 因此族名只写型号，不带驱动、开发板或架构修订号。 */
struct d3d12_asd_family_row {
   uint16_t product;
   const WCHAR *name;
};

static const struct d3d12_asd_family_row d3d12_asd_families[] = {
   { 0xa867u, L"Mali-G610" },
};

bool
d3d12_asd_adapter_family(uint32_t gpu_id, const WCHAR **out_family)
{
   const uint16_t product = (uint16_t)(gpu_id >> 16);
   unsigned i;

   if (out_family == NULL)
      return false;
   for (i = 0; i < sizeof(d3d12_asd_families) / sizeof(d3d12_asd_families[0]);
        i++) {
      if (d3d12_asd_families[i].product == product) {
         *out_family = d3d12_asd_families[i].name;
         return true;
      }
   }
   return false;
}

uint64_t
d3d12_asd_abi_version(void)
{
   return (uint64_t)D3D12_CACHE_FORMAT_VERSION;
}

uint64_t
d3d12_asd_version_pack(uint32_t major, uint32_t minor, uint32_t patch,
                       uint32_t build)
{
   return ((uint64_t)(major & 0xffffu) << 48) |
          ((uint64_t)(minor & 0xffffu) << 32) |
          ((uint64_t)(patch & 0xffffu) << 16) |
          (uint64_t)(build & 0xffffu);
}

uint64_t
d3d12_asd_compiler_version(void)
{
   return d3d12_asd_version_pack(D3D12_VERSION_MAJOR, D3D12_VERSION_MINOR,
                                 D3D12_VERSION_PATCH, D3D12_VERSION_BUILD);
}

/* 把族名写进定长区：整段先由调用方清零，这里最多写
 * D3D12_ASD_FAMILY_CHARS - 1 个字符，结尾留 0。 */
static void
d3d12_asd_write_family(WCHAR *dst, const WCHAR *family)
{
   size_t n = 0;

   while (family[n] != L'\0' && n + 1 < D3D12_ASD_FAMILY_CHARS)
      n++;
   memcpy(dst, family, n * sizeof(WCHAR));
}

HRESULT APIENTRY
d3d12_asd_get_caps(D3D12DDI_HDEVICE hDevice,
                   const D3D12DDIARG_SHADERCACHE_GETCAPS *pArgs)
{
   struct d3d12_device *dev = (struct d3d12_device *)hDevice.pDrvPrivate;
   struct d3d12_caps_adapter_hw hw;
   const WCHAR *family = NULL;

   if (dev == NULL) {
      D3D12_LOG_ONCE("pfnShaderCacheGetCaps null device",
                     "pfnShaderCacheGetCaps: invalid argument: device is NULL, "
                     "pArgs is %s, return E_INVALIDARG (0x80070057)",
                     pArgs == NULL ? "NULL" : "valid");
      return E_INVALIDARG;
   }
   if (pArgs == NULL) {
      D3D12_LOG_ONCE("pfnShaderCacheGetCaps null arguments",
                     "pfnShaderCacheGetCaps: invalid argument: device %p pArgs "
                     "is NULL, return E_INVALIDARG (0x80070057)",
                     (void *)dev);
      return E_INVALIDARG;
   }
   if (pArgs->Type != D3D12DDICAPS_TYPE_SHADERCACHE_ABI_SUPPORT) {
      D3D12_LOG_ONCE("pfnShaderCacheGetCaps unknown type",
                     "pfnShaderCacheGetCaps: invalid argument: device %p "
                     "Type=%d (only D3D12DDICAPS_TYPE_SHADERCACHE_ABI_SUPPORT "
                     "= 0 is answered), DataSize=%u, return E_INVALIDARG "
                     "(0x80070057)",
                     (void *)dev, (int)pArgs->Type, (unsigned)pArgs->DataSize);
      return E_INVALIDARG;
   }
   if (pArgs->DataSize !=
          (UINT)sizeof(D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118) &&
       pArgs->DataSize != (UINT)sizeof(D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA)) {
      D3D12_LOG_ONCE("pfnShaderCacheGetCaps bad size",
                     "pfnShaderCacheGetCaps: invalid argument: device %p "
                     "Type=%d DataSize=%u (expected %llu for the 0118 structure "
                     "or %llu for the 0114 structure), return E_INVALIDARG "
                     "(0x80070057)",
                     (void *)dev, (int)pArgs->Type, (unsigned)pArgs->DataSize,
                     (unsigned long long)sizeof(
                        D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118),
                     (unsigned long long)sizeof(
                        D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA));
      return E_INVALIDARG;
   }
   if (pArgs->pData == NULL) {
      D3D12_LOG_ONCE("pfnShaderCacheGetCaps null data",
                     "pfnShaderCacheGetCaps: invalid argument: device %p "
                     "Type=%d DataSize=%u pData is NULL, return E_INVALIDARG "
                     "(0x80070057)",
                     (void *)dev, (int)pArgs->Type, (unsigned)pArgs->DataSize);
      return E_INVALIDARG;
   }

   /* 适配器上的硬件事实：打开适配器时从内核的私有信息读一次，此后不变。设备
    * 没有适配器（单测的假设备）或硬件事实无效时回答工厂里没有这一族。 */
   if (!d3d12_adapter_hw(dev->adapter, &hw) || !hw.valid) {
      D3D12_LOG_ONCE("pfnShaderCacheGetCaps no hardware facts",
                     "pfnShaderCacheGetCaps: device %p has no adapter hardware "
                     "facts (adapter %p), DataSize=%u, return E_FAIL "
                     "(0x80004005): no adapter family and no ABI range is "
                     "reported",
                     (void *)dev, dev->adapter, (unsigned)pArgs->DataSize);
      return E_FAIL;
   }
   if (!d3d12_asd_adapter_family(hw.gpu_id, &family)) {
      D3D12_LOG_ONCE("pfnShaderCacheGetCaps unknown product",
                     "pfnShaderCacheGetCaps: device %p, gpu_id=0x%08x: product "
                     "0x%04x is not in the adapter family table (only 0xa867 "
                     "Mali-G610 is known), DataSize=%u, return E_FAIL "
                     "(0x80004005)",
                     (void *)dev, (unsigned)hw.gpu_id,
                     (unsigned)(hw.gpu_id >> 16), (unsigned)pArgs->DataSize);
      return E_FAIL;
   }

   memset(pArgs->pData, 0, pArgs->DataSize);
   if (pArgs->DataSize ==
       (UINT)sizeof(D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118)) {
      D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA_0118 *out = pArgs->pData;

      d3d12_asd_write_family(out->szAdapterFamily, family);
      out->MinimumABISupportVersion = d3d12_asd_abi_version();
      out->MaximumABISupportVersion = d3d12_asd_abi_version();
      out->CompilerVersion.Version = d3d12_asd_compiler_version();
      out->ApplicationProfileVersion.Version = 0;
      D3D12_LOG_ONCE("pfnShaderCacheGetCaps 0118",
                     "pfnShaderCacheGetCaps: device %p gpu_id=0x%08x: family "
                     "\"%ls\", ABI %llu..%llu, compiler version 0x%016llx, "
                     "application profile 0 (0118 structure, %u bytes)",
                     (void *)dev, (unsigned)hw.gpu_id, family,
                     (unsigned long long)out->MinimumABISupportVersion,
                     (unsigned long long)out->MaximumABISupportVersion,
                     (unsigned long long)out->CompilerVersion.Version,
                     (unsigned)pArgs->DataSize);
      return S_OK;
   }

   {
      D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA *out = pArgs->pData;

      d3d12_asd_write_family(out->szAdapterFamily, family);
      out->MinimumABISupportVersion = (UINT32)d3d12_asd_abi_version();
      out->MaximumABISupportVersion = (UINT32)d3d12_asd_abi_version();
      D3D12_LOG_ONCE("pfnShaderCacheGetCaps 0114",
                     "pfnShaderCacheGetCaps: device %p gpu_id=0x%08x: family "
                     "\"%ls\", ABI %u..%u (0114 structure, %u bytes; no compiler "
                     "version in this structure)",
                     (void *)dev, (unsigned)hw.gpu_id, family,
                     (unsigned)out->MinimumABISupportVersion,
                     (unsigned)out->MaximumABISupportVersion,
                     (unsigned)pArgs->DataSize);
   }
   return S_OK;
}

void
d3d12_asd_install(D3D12DDI_SHADERCACHE_FUNCS_0118 *table)
{
   if (table == NULL)
      return;
   table->pfnShaderCacheGetCaps = d3d12_asd_get_caps;
}
