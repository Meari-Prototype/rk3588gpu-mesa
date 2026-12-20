/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 假的状态对象编译运行时（模块文档
 * rk3588gpu-win/docs/d3d12/testing/unit-harness/ 与
 * rk3588gpu-win/docs/d3d12/cache/compiler-plugin/）。只给 meson 单测用，不进产品库。
 *
 * 它扮演微软的编译运行时一侧：用给定的函数指针打开插件、两步拿到版本表并选定
 * 一个版本、取能力表与编译表、设缓存回调表。缓存会话是一张内存里的键值表：键与值
 * 各按字节复制，查值按"键 + 值类型"找，存值覆盖同键同类型的旧值，设对象键记下
 * 最近一次交来的全部键。三个回调与记账供用例核对插件的调用。
 *
 * 打开一次插件对应一个 d3d12_fake_compiler_rt；拆插件用 close，缓存表可用 reset
 * 单独清空（表与句柄保留）。
 */
// 文档：D12-CACH-PLUG

#ifndef D3D12_FAKE_COMPILER_RT_H
#define D3D12_FAKE_COMPILER_RT_H

#include "plugin/d3d12_plugin_ddi.h"

#include <stdint.h>

/* 缓存会话里的一项：键、值类型与值各按字节复制，指针归本结构所有。 */
struct d3d12_fake_compiler_cache_value {
   void *key;
   UINT key_size;
   D3D12DDI_COMPILER_CACHE_VALUE_TYPE type;
   void *value;
   SIZE_T value_size;
   struct d3d12_fake_compiler_cache_value *next;
};

/* 设对象键的调用里记下的一个键（按字节复制）。 */
struct d3d12_fake_compiler_cache_key {
   void *key;
   UINT key_size;
   struct d3d12_fake_compiler_cache_key *next;
};

struct d3d12_fake_compiler_rt {
   /* 插件对象与三张表。 */
   D3D12DDI_HCOMPILERDDI hCompilerDDI;
   D3D12DDI_COMPILER_DDI_FUNCS funcs;
   D3D12DDI_COMPILER_CAPABILITIES_FUNCS caps;
   D3D12DDI_COMPILER_FUNCS compiler;
   D3D12DDI_COMPILER_CACHE_CALLBACKS callbacks;

   /* 协商的结果。 */
   UINT64 plugin_version;
   UINT64 usermode_version;

   /* 缓存会话：一张内存里的键值表。 */
   struct d3d12_fake_compiler_cache_value *values;
   /* 最近一次设对象键时交来的键，按交来的次序。 */
   struct d3d12_fake_compiler_cache_key *object_keys;

   /* 记账：三个回调各被调了几次、查到几次、存了几个值、设键几次与总键数。 */
   unsigned find_calls;
   unsigned find_misses;
   unsigned store_calls;
   unsigned stored_values;
   unsigned set_keys_calls;
   unsigned set_keys_total;
};

/* 打开插件并协商版本、取两张表、设缓存回调表。open 是插件的入口（直接链接的
 * D3D12OpenCompilerDDI，或 LoadLibrary 取的函数指针）；usermode_ddi_version 是
 * 运行时自己选定的用户态 DDI 版本，原样交给插件。失败时返回插件给出的返回码，
 * 已打开的对象由调用方用 close 拆。 */
HRESULT
d3d12_fake_compiler_rt_open(struct d3d12_fake_compiler_rt *rt,
                            PFND3D12DDI_COMPILER_OPEN_DDI open,
                            UINT64 usermode_ddi_version);

/* 拆插件对象并清空缓存表。句柄为空时什么也不做。 */
void
d3d12_fake_compiler_rt_close(struct d3d12_fake_compiler_rt *rt);

/* 清空缓存表与三个回调的记账，保留插件对象与三张表。 */
void
d3d12_fake_compiler_rt_reset_cache(struct d3d12_fake_compiler_rt *rt);

#endif /* D3D12_FAKE_COMPILER_RT_H */
