/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 版本档表的对外接口（模块文档 rk3588gpu-win/docs/d3d12/loading/versions/）。
 *
 * 一档一行：构建号、64 位版本值、核心表与命令列表表的结构大小、核心层回调
 * 的版本。协商（pfnGetSupportedVersions）、建设备时的核对（d3d12_device.c）
 * 与填表时的期望大小（d3d12_ddi_tables.c）都只经这张表取版本，不散落
 * `== D3D12DDI_SUPPORTED_0110` 一类比较。
 *
 * 表在 d3d12_ddi_version.c：版本档表有 0118、0117、0116、0115、0114、0113、
 * 0112、0111、0110 九档。加档时在表里为新档加一行，并在转换函数里加一个 case
 * （同型项逐项赋值、换型项装本档的入口、新增项装新函数）。表按构建号从新到旧
 * 排，报告时按表次序写出。
 *
 * 开关 RK_D3D12_DDI_MAX（环境变量，十进制构建号如 0110 或 110）把报告的上限
 * 压到给定的档；低于最低档、高于最高档、不是数或长于 63 个字符时按不设处理
 * 并写一行原因。
 *
 * 文档：D12-LOAD-VER
 */

#ifndef D3D12_DDI_VERSION_H
#define D3D12_DDI_VERSION_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 版本表里最低与最高的一档（构建号）。D3D12_DDI_BUILD_HIGHEST 也是本驱动
 * 报告的 DDI 构建号的下限判据（D12-SM6 的"不低于 0118"按它判）。 */
#define D3D12_DDI_BUILD_LOWEST 110u
#define D3D12_DDI_BUILD_HIGHEST 118u

/* 版本档表的一行。supported 是 64 位版本值（高 32 位接口号、低 32 位构建号
 * 左移 16 位）；core_size 与 command_list_size 是该档运行时给的两张表的
 * 结构大小；callbacks 是核心层回调的版本号（62 即
 * D3D12DDI_CORELAYER_DEVICECALLBACKS_0062，112 即 _0112，116 即 _0116）。 */
struct d3d12_ddi_build_row {
   UINT build;
   UINT64 supported;
   SIZE_T core_size;
   SIZE_T command_list_size;
   unsigned callbacks;
};

/* 按建设备时运行时给的 Interface 与 Version（64 位版本值的两半）查表：在表
 * 里时返回那一行，不在时返回 NULL。调用方不再比较固定的常量。 */
const struct d3d12_ddi_build_row *
d3d12_ddi_version_find(UINT interface_version, UINT version);

/* 按构建号查表：在表里时返回那一行，不在时返回 NULL。填表按适配器上记下的
 * 档取期望大小，没有记下时取最低档。 */
const struct d3d12_ddi_build_row *
d3d12_ddi_version_row(UINT build);

/* 报告哪些档：把构建号不大于 max_build 的行按表次序（新的在前）写出，最多
 * 写 capacity 个值，返回应报告的个数（不随 capacity 变，调用方据此判两次
 * 调用约定里的长度够不够）。out 为空时只回个数。 */
unsigned
d3d12_ddi_version_reported(UINT max_build, UINT64 *out, unsigned capacity);

/* 开关 RK_D3D12_DDI_MAX 的生效上限：未设、不是数、低于最低档、高于最高档或
 * 长于 63 个字符时返回 D3D12_DDI_BUILD_HIGHEST 并写一行原因；合法时返回给定
 * 值。
 * source_forced 非空时写 1（开关生效）或 0（按不设处理）。 */
UINT
d3d12_ddi_version_max_from_env(int *source_forced);

/* 只供单测：把开关的取值固定为 value（可写非法值），NULL 恢复读真实环境
 * 变量。只存指针，用例的串要活到恢复为止。 */
void
d3d12_ddi_version_set_test_env(const char *value);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_DDI_VERSION_H */
