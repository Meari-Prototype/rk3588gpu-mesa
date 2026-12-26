/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-DEV-W32X

/*
 * D3D12 运行时（D3D12Core.dll）的文件版本。运行时私有数据的格式没有公开文档，
 * 按 pan_wddm_rt_priv.h 的版本表分三档写与读；本文件负责取版本。本模块另存本
 * 进程的比对结论（pan_wddm_rt_family_*，见文件末）：同族未核实修订号的系统运行时
 * 能不能导出运行时私有数据，看它。
 *
 * 三种取法：
 *
 *   - 系统运行时：GetSystemDirectoryW 下的 D3D12Core.dll（32 位进程经文件系统
 *     重定向读到 SysWOW64 的那一份），按数据文件映射（LoadLibraryExW 带
 *     LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE）后读它的版本资源，
 *     VerQueryValueW 取 VS_FIXEDFILEINFO [SDK: um/winver.h]。不用
 *     GetFileVersionInfoW：清单里没有声明支持 Windows 10 的进程用它读系统文件时
 *     主版本号交回 6.2（电脑上实测，见实现文件）。导出可共享分配的进程与按全局句柄
 *     导入的进程用它：写运行时私有数据的进程不知道打开方装载哪一份运行时，按与本
 *     进程位数相同的系统运行时核。
 *   - 另一种位数的系统运行时：64 位进程读 GetSystemWow64DirectoryW 下的那一份
 *     （SysWOW64，32 位进程装载它），32 位进程在 WOW64 下读 Windows 目录下
 *     Sysnative 的那一份（不经重定向的 System32，64 位进程装载它）系统没有 WOW64
 *     时（32 位系统，或未装 WOW64 的 64 位系统）读不到。只用于
 *     原因行：写运行时私有数据的进程不知道打开方的位数，两份的版本可能不同（开发板
 *     实测 System32 为 10.0.26100.9457、SysWOW64 为 10.0.26100.9278），原因行把
 *     两份都写出来。
 *   - 本进程装载的运行时：GetModuleHandleW(L"D3D12Core.dll") 的模块，路径取
 *     GetModuleFileNameW，版本从已映射的模块的版本资源读（FindResourceW、
 *     LoadResource，复制后交 VerQueryValueW），不读文件。D3D12 打开方写日志用。
 *
 * 缓存：读到版本，或得到不会随时间改变的结果（文件不存在、没有版本资源、版本
 * 资源的签名不对）时进程内缓存，之后的调用只读缓存；其余失败（例如内存不足、
 * 模块尚未装载、系统调用的瞬时失败）不缓存，下一次调用重读。
 *
 * 读文件的调用方不在持锁时、也不在每帧都走的路径上调用。
 */

#ifndef PAN_WDDM_RT_VERSION_H
#define PAN_WDDM_RT_VERSION_H

#include <stdbool.h>
#include <stdint.h>

#if defined(__cplusplus)
extern "C" {
#endif

enum pan_wddm_rt_version_source {
   PAN_WDDM_RT_VERSION_SYSTEM = 0, /* 与本进程位数相同的系统 D3D12Core.dll */
   PAN_WDDM_RT_VERSION_LOADED = 1, /* 本进程装载的 D3D12Core.dll */
   PAN_WDDM_RT_VERSION_SYSTEM_OTHER = 2, /* 另一种位数的系统 D3D12Core.dll */
   PAN_WDDM_RT_VERSION_SOURCE_COUNT = 3,
};

#define PAN_WDDM_RT_VERSION_PATH_BYTES 1024u

struct pan_wddm_rt_version {
   bool found;      /* 读到了 VS_FIXEDFILEINFO */
   uint32_t ms;     /* dwFileVersionMS */
   uint32_t ls;     /* dwFileVersionLS */
   /* found 为假时失败的那一步（Win32 函数名，英文，写进日志）与它的
    * GetLastError；模块没有装载时为 "GetModuleHandleW" */
   const char *failed_step;
   unsigned long error;
   /* 文件的完整路径（UTF-8）取不到时为空串 */
   char path[PAN_WDDM_RT_VERSION_PATH_BYTES];
};

/* 取一种运行时的版本（缓存规则见文件开头）。返回值不为空：缓存了的指向进程内
 * 缓存，之后不再改变；没有缓存的失败结果指向本线程的一份，只在本线程下一次
 * 调用之前有效。线程安全。 */
const struct pan_wddm_rt_version *
pan_wddm_rt_version_get(enum pan_wddm_rt_version_source source);

/* 单测用：v 不为空时之后的 pan_wddm_rt_version_get(source) 交回 v 的副本，不读
 * 文件；v 为空时恢复按文件读。驱动代码不调用。 */
void pan_wddm_rt_version_set_for_test(enum pan_wddm_rt_version_source source,
                                      const struct pan_wddm_rt_version *v);

/*
 * 本进程的比对结论。kmod 按 NT 句柄导入 D3D12 自建的共享对象时，拿描述块打包，
 * 与内核交回的运行时私有数据逐双字比（pan_wddm_rt_priv_compare）；第一次可比的
 * 比对定下结论，之后不变（先到先得、不翻转：一次"不同"即本进程不放行）。系统
 * 运行时是同族未核实的修订号时，导出只在结论为 EQUAL、且记下的 ms/ls 就是现在
 * 这一份系统运行时的版本时才写运行时私有数据；核实过的版本同样记结论，只写一行、
 * 不改变行为。
 *
 * 已知局限：被比对的 280 字节是创建那个对象的进程装载的运行时写的，导入方不知道
 * 是哪一份（可能是另一种位数的系统运行时，或应用带的 Agility 运行时）；结论里的
 * ms/ls 是本进程核的系统运行时，只用来防"本进程核的版本变了"。跨进程互通时创建
 * 方往往就是打开导出的那一方，这份证据对它反而更直接；同进程时创建方就是本进程
 * 装载的运行时。不要求本进程装载同一份 D3D12Core.dll：那会让只做 Vulkan、从
 * D3D12 进程拿 NT 句柄的进程永远拿不到结论。
 */
enum pan_wddm_rt_family_verdict {
   PAN_WDDM_RT_FAMILY_PENDING = 0, /* 还没有可比的 D3D12 自建对象 */
   PAN_WDDM_RT_FAMILY_EQUAL = 1,
   PAN_WDDM_RT_FAMILY_DIFFERENT = 2,
};

struct pan_wddm_rt_family_note {
   enum pan_wddm_rt_family_verdict verdict;
   uint32_t ms, ls;                /* 定结论时系统运行时的版本 */
   uint32_t compared;              /* 比了的双字个数 */
   uint32_t bad_off, mine, theirs; /* DIFFERENT 时第一个不同的双字 */
   char object[16];                /* "buffer" / "texture" */
};

/* 记下结论：note 为空或 PENDING、或已有结论时不改，回假（先到先得）。线程安全 */
bool pan_wddm_rt_family_record(const struct pan_wddm_rt_family_note *note);

/* 取结论的副本；PENDING 时其余字段为 0。线程安全 */
struct pan_wddm_rt_family_note pan_wddm_rt_family_get(void);

/* 单测用：清回 PENDING。驱动代码不调用 */
void pan_wddm_rt_family_reset_for_test(void);

#if defined(__cplusplus)
} /* extern "C" */
#endif

#endif /* PAN_WDDM_RT_VERSION_H */
