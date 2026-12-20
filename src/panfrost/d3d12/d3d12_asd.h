/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 预编译着色器数据库的版本与能力（模块文档
 * rk3588gpu-win/docs/d3d12/cache/shader-cache/）。
 *
 * 三项取值由本文件给出，插件一侧（同一个构建里的编译器插件）与用户态驱动按同一
 * 组常量回答：
 *   - 适配器族：按 GPU 号的高 16 位产品号查表，0xa867 为 L"Mali-G610"。Mali 的
 *     二进制只由编译输入里的 GPU 号与变体号决定，同一产品号的芯片共用一份；
 *     族名不带驱动或开发板的名字。表里没有的产品号回答"没有这一族"。
 *   - ABI 版本：缓存值的头格式版本（d3d12_cache_rules.h 的
 *     D3D12_CACHE_FORMAT_VERSION），最小与最大相同。头的格式或 PanVK 序列化的
 *     约定一变旧值就读不回，正是 ABI 不兼容；两者绑在同一个常量上。
 *   - 编译器版本：构建时 meson 写出的驱动版本四段（d3d12_version.h，与版本资源
 *     的 @VER_MAJOR@～@VER_BUILD@ 同一组值）。插件与用户态驱动从同一棵源码树编出，
 *     取到的是同一组值。应用配置版本本驱动恒为 0（没有按应用的配置）。
 *
 * 本接口只给驱动内部使用，是 C 接口。
 *
 * 文档：D12-CACH-SHC
 */

#ifndef D3D12_ASD_H
#define D3D12_ASD_H

#include "d3d12_asd_ddi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 族名的长度（WCHAR 个数，含结尾的 0），与 D3D12DDI_SHADERCACHE_ABI_SUPPORT_DATA
 * 的 szAdapterFamily 相同。 */
#define D3D12_ASD_FAMILY_CHARS 128u

/* 按 GPU 号（内核报的 32 位原值，含 rev 位）查适配器族名：族的高 16 位是产品号。
 * 找到时写出静态字符串并返回真；没有这一族时返回假、不写 out_family。 */
bool
d3d12_asd_adapter_family(uint32_t gpu_id, const WCHAR **out_family);

/* 两个 ABI 版本：都取缓存值的头格式版本，最小等于最大。 */
uint64_t
d3d12_asd_abi_version(void);

/* 把四段版本号拼成 D3D12DDI_VERSION_NUMBER 的取值：第一段在最高的 16 位，第四段
 * 在最低的 16 位。 */
uint64_t
d3d12_asd_version_pack(uint32_t major, uint32_t minor, uint32_t patch,
                       uint32_t build);

/* 本构建的编译器版本（d3d12_version.h 的四段）。 */
uint64_t
d3d12_asd_compiler_version(void);

/* pfnShaderCacheGetCaps 的实现（表类型 30 的 D3D12DDI_SHADERCACHE_FUNCS_0118）：
 * 回答 D3D12DDICAPS_TYPE_SHADERCACHE_ABI_SUPPORT 一项。
 *   - DataSize 为 0118 版结构（288）时填族名、两个 64 位 ABI 版本、编译器版本与
 *     0 的应用配置版本；
 *   - DataSize 为 0114 版结构（264）时只填族名与两个 32 位 ABI 版本；
 *   - 其余 Type、DataSize、pData 写一行原因后返回 E_INVALIDARG；
 *   - 设备没有适配器硬件事实、产品号不在族名表里时写原因返回 E_FAIL。
 * 族名按 WCHAR 写满 128 个并补 0。 */
HRESULT APIENTRY
d3d12_asd_get_caps(D3D12DDI_HDEVICE hDevice,
                   const D3D12DDIARG_SHADERCACHE_GETCAPS *pArgs);

/* 把 pfnShaderCacheGetCaps 装进表类型 30 的函数表（填表入口在 d3d12_ddi_tables.c）。
 * 表不得为空。 */
void
d3d12_asd_install(D3D12DDI_SHADERCACHE_FUNCS_0118 *table);

#ifdef __cplusplus
}
#endif

#endif /* D3D12_ASD_H */
