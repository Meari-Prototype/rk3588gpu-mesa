/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 扩展特性表四个函数的实现（模块文档 rk3588gpu-win/docs/d3d12/loading/ddi-tables/）。
 *
 * 四个函数（pfnGetSupportedExtendedFeatures、pfnGetSupportedExtendedFeatureVersions、
 * pfnEnableExtendedFeature、pfnSetExtendedFeatureCallbacks）只在 d3d12_ext_features.c
 * 实现一次，逐行查一张按特性号升序的登记表，不按特性写分支。登记表的每行记：特
 * 性号、可报的版本表、"本设备报不报"的判定函数、启用函数（收到的版本核在版本表
 * 里之后调）与回调表的表类型、收回调表的函数。真实登记表现有三行：
 * - VIDEO（特性 2，版本表 [44, 30]）："报不报"取设备的三类判定
 *   （d3d12_video_caps.c），缺省三类都不报；没有回调表。
 * - 着色器缓存（D3D12DDI_FEATURE_0021_SHADERCACHING，特性 4，版本表 [1, 3]）：
 *   恒报；启用置设备对象的 shader_cache_enabled；回调表是表类型 10
 *   （D3D12DDI_SHADERCACHE_CALLBACKS_0021 或启用 3 时的
 *   D3D12DDI_SHADERCACHE_CALLBACKS_0118），按值存进设备对象的对应一项。
 * - 渲染通道（D3D12DDI_FEATURE_0043_RENDER_PASS，特性 10，版本 0053_0 = 2）：
 *   "报不报"与 1006 的 RenderPassTier 取同一个判定（d3d12_caps.c 的
 *   d3d12_caps_render_pass_supported）；没有回调表。
 * 缺省两个查询报 [4, 10]；VIDEO 报出时报 [2, 4, 10]。特性不在登记表里、本设备
 * 不报或版本不在版本表里时，启用返回 E_INVALIDARG；回调表登记按表类型找行，找不
 * 到返回 E_INVALIDARG。扩展特性表由填表路径的 d3d12_ext_features_install 装上。
 *
 * 启用成功的版本记在设备对象上（struct d3d12_device 的 ext_feature_version 字段，
 * 下标按特性号）：扩展特性按设备启用，后续包按它判断该特性的表是否可用。
 *
 * 本接口只给驱动内部使用，是 C 接口。
 *
 * 文档：D12-LOAD-DDI
 */

#ifndef D3D12_EXT_FEATURES_H
#define D3D12_EXT_FEATURES_H

#include "d3d12_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 登记表的一行。行按特性号升序排列。没有回调表的特性 callback_table_type 填 0、
 * set_callbacks 填空；supported 填空按"本设备报"处理（恒报的特性用）。三个函数
 * 指针都按 APIENTRY 写，与装进 DDI 表的函数同一写法。set_callbacks 的返回值原样
 * 交回 pfnSetExtendedFeatureCallbacks 的调用方：表为空或大小不对由它判定并写
 * 原因。 */
struct d3d12_ext_feature_row {
   D3D12DDI_FEATURE_0020 feature; /* 特性号 */
   const UINT32 *versions;        /* 可报的版本表 */
   UINT32 version_count;          /* 版本个数 */
   int (APIENTRY *supported)(D3D12DDI_HDEVICE hDevice);
   HRESULT (APIENTRY *enable)(D3D12DDI_HDEVICE hDevice, UINT32 feature_version);
   D3D12DDI_TABLE_TYPE callback_table_type;
   HRESULT (APIENTRY *set_callbacks)(D3D12DDI_HDEVICE hDevice,
                                     const void *pTable, SIZE_T table_size);
};

/* 把四个真函数装进扩展特性表（d3d12_ddi_tables.c 在填桩之后调用）。表不得为空。 */
void
d3d12_ext_features_install(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 *table);

/* 只装两个查询的真函数（d3d12_ddi_stubs_extended_features_0096 在填桩之后调用：
 * 两个查询有确定答复，开关与回调两项保持桩，填表入口再经
 * d3d12_ext_features_install 把四个函数都装上）。表不得为空。 */
void
d3d12_ext_features_install_queries(D3D12DDI_EXTENDED_FEATURES_FUNCS_0096 *table);

/* 以下一项只供单测（模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md），驱动
 * 代码不使用：设了之后四个函数改查这份登记表（行按特性号升序，共 count 行），
 * 传空恢复真实登记表。只存指针，测试是单线程的，不加锁。 */
void
d3d12_ext_features_set_rows_for_test(const struct d3d12_ext_feature_row *rows,
                                     unsigned count);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_EXT_FEATURES_H */
