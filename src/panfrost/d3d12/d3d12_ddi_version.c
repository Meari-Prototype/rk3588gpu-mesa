/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 版本档表的实现（模块文档 rk3588gpu-win/docs/d3d12/loading/versions/）。
 *
 * 协商、建设备时的核对与填表时的期望大小都只经本文件的表取版本。表有 0118、
 * 0117、0116、0115、0114、0113、0112、0111、0110 九档（WDK 10.0.28000 的头里
 * 0110 对应的核心表是 0109 版，0111、0112 与 0113 依次对应 0111、0112、0113
 * 版，0114、0115 与 0113 共用 0113 版核心表，0116、0117 与 0118 共用 0116 版；
 * 0110～0113 各档的命令列表表都是 0108 版，0114 及以后各档是 0114 版 —— 39 个
 * 应用句柄入口；0110 与 0111 档的核心层回调是 0062 版，0112～0115 档是 0112
 * 版，0116 及以后各档是 0116 版）。加档时在表里加一行，按构建号从新到旧排。
 *
 * 开关 RK_D3D12_DDI_MAX 只在这里解析：合法取值把报告的上限压到那一档；未设
 * 时按最高档，非法取值按不设处理并写一行原因（取值原文与接受的范围）。
 *
 * 文档：D12-LOAD-VER
 */

#include "d3d12_ddi_version.h"

#include "d3d12_adapter.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "d3d12_log.h"

/* 版本档表：一档一行，按构建号从新到旧。core_size 与 command_list_size 取
 * 该档结构在头文件里的大小（x64 与 arm64：0110 档是 992、600，0111～0113
 * 档是 1000、1000、1024 与 600，0114 档的核心表仍是 1024、命令列表表换成
 * 0114 版仍是 600，0115 档与 0114 档同表，0116～0118 档的核心表换成 0116 版
 * 仍是 1024；x86 是一半），让单测的 992、1000、1024 与 32 位构建都不靠手抄。
 * callbacks 是核心层回调的版本号：0110、0111 档 62，0112～0115 档 112，
 * 0116～0118 档 116。 */
static const struct d3d12_ddi_build_row d3d12_ddi_builds[] = {
   { D3D12DDI_BUILD_VERSION_0118, D3D12DDI_SUPPORTED_0118,
     sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0116),
     sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114), 116u },
   { D3D12DDI_BUILD_VERSION_0117, D3D12DDI_SUPPORTED_0117,
     sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0116),
     sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114), 116u },
   { D3D12DDI_BUILD_VERSION_0116, D3D12DDI_SUPPORTED_0116,
     sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0116),
     sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114), 116u },
   { D3D12DDI_BUILD_VERSION_0115, D3D12DDI_SUPPORTED_0115,
     sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0113),
     sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114), 112u },
   { D3D12DDI_BUILD_VERSION_0114, D3D12DDI_SUPPORTED_0114,
     sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0113),
     sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0114), 112u },
   { D3D12DDI_BUILD_VERSION_0113, D3D12DDI_SUPPORTED_0113,
     sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0113),
     sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108), 112u },
   { D3D12DDI_BUILD_VERSION_0112, D3D12DDI_SUPPORTED_0112,
     sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0112),
     sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108), 112u },
   { D3D12DDI_BUILD_VERSION_0111, D3D12DDI_SUPPORTED_0111,
     sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0111),
     sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108), 62u },
   { D3D12_DDI_BUILD_LOWEST, D3D12DDI_SUPPORTED_0110,
     sizeof(D3D12DDI_DEVICE_FUNCS_CORE_0109),
     sizeof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108), 62u },
};

/* 只供单测的开关取值（d3d12_ddi_version_set_test_env）：非空时代替环境变量，
 * 只存指针。 */
static const char *d3d12_ddi_version_test_env;

const struct d3d12_ddi_build_row *
d3d12_ddi_version_find(UINT interface_version, UINT version)
{
   const UINT64 supported = ((UINT64)interface_version << 32) | version;
   unsigned i;

   for (i = 0; i < sizeof(d3d12_ddi_builds) / sizeof(d3d12_ddi_builds[0]);
        i++) {
      if (d3d12_ddi_builds[i].supported == supported)
         return &d3d12_ddi_builds[i];
   }
   return NULL;
}

const struct d3d12_ddi_build_row *
d3d12_ddi_version_row(UINT build)
{
   unsigned i;

   for (i = 0; i < sizeof(d3d12_ddi_builds) / sizeof(d3d12_ddi_builds[0]);
        i++) {
      if (d3d12_ddi_builds[i].build == build)
         return &d3d12_ddi_builds[i];
   }
   return NULL;
}

unsigned
d3d12_ddi_version_reported(UINT max_build, UINT64 *out, unsigned capacity)
{
   unsigned count = 0;
   unsigned i;

   for (i = 0; i < sizeof(d3d12_ddi_builds) / sizeof(d3d12_ddi_builds[0]);
        i++) {
      if (d3d12_ddi_builds[i].build > max_build)
         continue;
      if (out != NULL && count < capacity)
         out[count] = d3d12_ddi_builds[i].supported;
      count++;
   }
   return count;
}

/* 开关取值的十进制构建号：全是数字、长度不超过 4、取值在最低档到最高档
 * 之间才算合法。合法时写 *build 并返回 1。 */
static int
d3d12_ddi_version_parse_build(const char *text, UINT *build)
{
   unsigned long value = 0;
   size_t i;
   size_t len;

   if (text == NULL)
      return 0;
   len = strlen(text);
   if (len == 0 || len > 4)
      return 0;
   for (i = 0; i < len; i++) {
      if (text[i] < '0' || text[i] > '9')
         return 0;
      value = value * 10 + (unsigned long)(text[i] - '0');
   }
   if (value < D3D12_DDI_BUILD_LOWEST || value > D3D12_DDI_BUILD_HIGHEST)
      return 0;
   *build = (UINT)value;
   return 1;
}

/* 取值长于缓冲上限时的原因行：对象是开关名，取值只写前 32 个字符加省略号，
 * 结果按不设处理。同一原因只写第一次。 */
static void
d3d12_ddi_version_log_overlong(const char *text, size_t buf_size)
{
   D3D12_LOG_ONCE("switch value too long",
                  "pfnGetSupportedVersions: switch RK_D3D12_DDI_MAX=\"%.32s...\": "
                  "value is longer than %u characters, not a build in %u..%u, "
                  "report all versions",
                  text, (unsigned)(buf_size - 1),
                  (unsigned)D3D12_DDI_BUILD_LOWEST,
                  (unsigned)D3D12_DDI_BUILD_HIGHEST);
}

/* 读开关的原文：设了单测钩子时取钩子的串，否则读环境变量。未设返回 NULL；
 * 设成空串时返回空串（空串按非法取值处理，写原因行）；取值长于缓冲上限时
 * 写一行原因并返回 NULL（按不设处理）。 */
static const char *
d3d12_ddi_version_env_text(char *buf, size_t buf_size)
{
   DWORD n;

   if (d3d12_ddi_version_test_env != NULL) {
      if (strlen(d3d12_ddi_version_test_env) >= buf_size) {
         d3d12_ddi_version_log_overlong(d3d12_ddi_version_test_env, buf_size);
         return NULL;
      }
      return d3d12_ddi_version_test_env;
   }
   SetLastError(ERROR_SUCCESS);
   n = GetEnvironmentVariableA("RK_D3D12_DDI_MAX", buf, (DWORD)buf_size);
   if (n == 0) {
      /* 未设与设成空串都返回 0 字节：后者置的最后一个错误是 0。 */
      return GetLastError() == ERROR_SUCCESS ? "" : NULL;
   }
   if (n >= buf_size) {
      /* 环境变量接口在缓冲不够时不填缓冲：再读一次整串，只为取原因行里的
       * 前 32 个字符。分配失败时原因行照写，取值位置只剩省略号。 */
      char *full = malloc((size_t)n + 1);
      const char *text = "";

      if (full != NULL) {
         DWORD m = GetEnvironmentVariableA("RK_D3D12_DDI_MAX", full,
                                          (DWORD)(n + 1));

         if (m > 0 && m <= n) {
            full[m] = '\0';
            text = full;
         }
      }
      d3d12_ddi_version_log_overlong(text, buf_size);
      free(full);
      return NULL;
   }
   return buf;
}

UINT
d3d12_ddi_version_max_from_env(int *source_forced)
{
   char buf[64];
   const char *text = d3d12_ddi_version_env_text(buf, sizeof(buf));
   UINT build = 0;

   if (source_forced != NULL)
      *source_forced = 0;
   if (text == NULL) {
      if (source_forced != NULL)
         *source_forced = 0;
      return D3D12_DDI_BUILD_HIGHEST;
   }
   if (d3d12_ddi_version_parse_build(text, &build)) {
      if (source_forced != NULL)
         *source_forced = 1;
      return build;
   }
   {
      /* 原因按取值原文分开登记：同一非法值只写一行，换一个值再写一行。 */
      char key[96];

      snprintf(key, sizeof(key), "switch value \"%s\"", text);
      D3D12_LOG_ONCE(key,
                     "pfnGetSupportedVersions: switch RK_D3D12_DDI_MAX=\"%s\": "
                     "value is not a build in %u..%u, report all versions",
                     text, (unsigned)D3D12_DDI_BUILD_LOWEST,
                     (unsigned)D3D12_DDI_BUILD_HIGHEST);
   }
   return D3D12_DDI_BUILD_HIGHEST;
}

void
d3d12_ddi_version_set_test_env(const char *value)
{
   d3d12_ddi_version_test_env = value;
}
