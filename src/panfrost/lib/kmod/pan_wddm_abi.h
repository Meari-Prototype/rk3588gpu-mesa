/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VRT-LNX-DXG

/*
 * Linux 来宾的 WDDM 后端共用的 ABI 基础类型。
 *
 * 来宾里没有 Windows SDK 头，libdxcore.so 却按 Windows 的 64 位布局收
 * D3DKMT* 结构。本文件按 SDK 头的名字与宽度声明这些基础类型，供
 * pan_wddm_abi_dev.h、pan_wddm_abi_alloc.h、pan_wddm_abi_sync.h 使用。
 *
 * 只在 Linux 来宾档生效：Windows 档包含本文件不产生任何声明，类型仍由
 * windows.h 与 d3dkmthk.h 提供，两档不冲突。
 *
 * 宽度规则（x86_64 与 aarch64 都是 LP64，布局相同）
 *   ULONG、UINT、D3DKMT_HANDLE、NTSTATUS、BOOL 是 4 字节；
 *   HANDLE 与指针是 8 字节；ULONGLONG 是 8 字节；
 *   WCHAR 按 wchar_t，Linux 上是 4 字节（libdxcore 的字符串结构按 4 字节
 *   WCHAR 校验大小，见 rk3588gpu-win/docs/virtualization/linux-guest/wsl-probe/
 *   reference.md 的"结构布局"）。本批结构没有字符串字段；带字符串的三类
 *   查询结构只在探针里声明。
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * PAN_WDDM：WDDM kmod 后端正在编。Windows 档由本文件定义；Linux 来宾档由
 * 构建系统定义（meson 选项 panthor-linux-guest 打开后加 -DPAN_WDDM）。
 * 共用文件里凡与 WDDM 后端有关、原来写 _WIN32 的条件改用它；只按操作系统
 * 区分的条件（WSI 平台、DLL 导出、build-id）仍用 _WIN32。
 */
#if defined(_WIN32)
#  ifndef PAN_WDDM
#    define PAN_WDDM 1
#  endif
#endif

#if defined(PAN_WDDM) && !defined(_WIN32)

/* [SDK: shared/d3dukmdt.h]：D3DKMT_HANDLE 是 UINT */
typedef uint32_t D3DKMT_HANDLE;
typedef uint32_t ULONG;      /* [SDK: shared/minwindef.h] */
typedef uint32_t UINT;       /* [SDK: shared/minwindef.h] */
typedef int32_t BOOL;        /* [SDK: shared/minwindef.h] */
typedef int32_t LONG;
typedef int32_t NTSTATUS;    /* [SDK: shared/ntdef.h] */
typedef void *HANDLE;        /* [SDK: um/winnt.h]，指针宽 */
typedef uint64_t ULONGLONG;
typedef wchar_t WCHAR;       /* 见文件头注：Linux 上 4 字节 */

/* [SDK: um/winnt.h]（同为 shared/ntdef.h）
 * LowPart 与 HighPart 各 32 位，不能当 64 位整数按主机序读。 */
typedef struct {
   ULONG LowPart;
   LONG  HighPart;
} LUID;

_Static_assert(sizeof(void *) == 8,
               "ABI 按 Windows 64 位布局，指针必须是 8 字节");
_Static_assert(sizeof(ULONG) == 4, "ULONG must be 4 bytes");
_Static_assert(sizeof(UINT) == 4, "UINT must be 4 bytes");
_Static_assert(sizeof(BOOL) == 4, "BOOL must be 4 bytes");
_Static_assert(sizeof(NTSTATUS) == 4, "NTSTATUS must be 4 bytes");
_Static_assert(sizeof(D3DKMT_HANDLE) == 4, "D3DKMT_HANDLE must be 4 bytes");
_Static_assert(sizeof(HANDLE) == 8, "HANDLE must be 8 bytes");
_Static_assert(sizeof(ULONGLONG) == 8, "ULONGLONG must be 8 bytes");
_Static_assert(sizeof(WCHAR) == 4,
               "libdxcore takes 4-byte wchar_t in string structures");
_Static_assert(sizeof(LUID) == 8, "LUID must be 8 bytes");
_Static_assert(offsetof(LUID, LowPart) == 0, "LUID.LowPart offset");
_Static_assert(offsetof(LUID, HighPart) == 4, "LUID.HighPart offset");

#endif /* PAN_WDDM && !_WIN32 */
