/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：UMC-KMOD-DEV、VK-DEV-W32X

/*
 * D3DKMTAcquireKeyedMutex2 与 D3DKMTReleaseKeyedMutex2 的返回状态归类（纯函数，
 * 不引 Windows 头）。
 *
 * 两个入口按 NTSTATUS 返回。值不小于 0 的状态是成功类
 * [SDK: shared/ntdef.h NT_SUCCESS]；文档只列出 STATUS_SUCCESS 与几个失败
 * 状态，并写明"might also return other NTSTATUS values"。
 *
 * 取得是一次内核等待，返回的成功类状态不全表示"已取得"[SDK: shared/ntstatus.h]：
 *
 *   STATUS_SUCCESS     0x00000000  已取得。
 *   0x00000080～0x000000BF         互斥已被遗弃：前一个持有方没有释放就退出
 *                                  （STATUS_ABANDONED、STATUS_ABANDONED_WAIT_0～
 *                                  STATUS_ABANDONED_WAIT_63）。调用方不算持有：
 *                                  交回的 FenceValue 不是同步对象的当前值，之后
 *                                  每一次取得都回这一段，键控互斥不再互斥。D3D11
 *                                  运行时在 AcquireSync 回 WAIT_ABANDONED 之后
 *                                  同样不等待、不发信号、不释放；DXGI 文档要求
 *                                  应用重建共享资源与键控互斥（"The shared
 *                                  surface and keyed mutex are no longer in a
 *                                  consistent state"，IDXGIKeyedMutex::AcquireSync
 *                                  返回值一节）。
 *   STATUS_TIMEOUT     0x00000102  超时，没有取得。
 *   STATUS_USER_APC    0x000000C0、STATUS_ALERTED 0x00000101、
 *   STATUS_PENDING     0x00000103  等待被打断或未完成，没有取得。
 *
 * 其余成功类非 0 状态按没有取得处理，调用方写出状态原值。
 *
 * 释放只把下表前两行视为已释放：
 *
 *   STATUS_SUCCESS     0x00000000  已释放。
 *   0x00000080～0x000000BF         已释放；这把互斥曾被持有方遗弃，调用方写一行
 *                                  警告，写出状态原值。头文件把这一段成功类状态
 *                                  留给"等待完成、互斥对象已被遗弃"
 *                                  [SDK: shared/ntstatus.h STATUS_ABANDONED、
 *                                  STATUS_ABANDONED_WAIT_0～
 *                                  STATUS_ABANDONED_WAIT_63]。
 *   STATUS_DEVICE_REMOVED          设备移除。
 *   其余状态                       没有释放，本进程仍持有。上面一段以外的成功类
 *                                  非 0 状态也在此列：STATUS_TIMEOUT、
 *                                  STATUS_USER_APC、STATUS_ALERTED 表示等待没有
 *                                  完成；STATUS_PENDING 的原文是"The operation
 *                                  that was requested is pending completion"
 *                                  [SDK: shared/ntstatus.h STATUS_PENDING]。
 *                                  它们都不说明释放已经完成。
 *
 * 开发板实测：持有方取得后不释放就退出时，下一个取得方的取得回 0x80、交回
 * FenceValue=0，同一取得方随后的释放也回 0x80。释放回 0x80 只报告这把互斥曾被
 * 遗弃，不表示释放没有完成；与 Win32 互斥对象 WAIT_ABANDONED 时调用方
 * 已取得所有权的约定一致 [推断]。
 *
 * 设备移除另列一类：调用方回设备丢失。
 *
 * 内核模块与 PanVK 的主机单测都引本头。本头另有导入时没有打开键控互斥的原因
 * （pan_wddm_keyed_mutex_skip）。
 */

#ifndef PAN_WDDM_KEYED_MUTEX_STATUS_H
#define PAN_WDDM_KEYED_MUTEX_STATUS_H

#include <stdint.h>

#define PAN_WDDM_KM_STATUS_SUCCESS        0x00000000u
#define PAN_WDDM_KM_STATUS_ABANDONED      0x00000080u
/* 遗弃一段的最后一个值（STATUS_ABANDONED_WAIT_63） */
#define PAN_WDDM_KM_STATUS_ABANDONED_LAST 0x000000BFu
#define PAN_WDDM_KM_STATUS_TIMEOUT        0x00000102u
#define PAN_WDDM_KM_STATUS_DEVICE_REMOVED 0xC00002B6u

enum pan_wddm_km_acquire_class {
   /* 已取得，FenceValue 有效 */
   PAN_WDDM_KM_ACQUIRED = 0,
   /* 互斥已被遗弃（0x80～0xBF）调用方不算持有，FenceValue 无效 */
   PAN_WDDM_KM_ACQUIRED_ABANDONED,
   PAN_WDDM_KM_TIMEOUT,
   PAN_WDDM_KM_DEVICE_REMOVED,
   /* 没有取得：失败类状态与上表以外的成功类状态 */
   PAN_WDDM_KM_FAILED,
};

/* nt 是 NTSTATUS 的位模式，按无符号传入，与 Windows 头无关 */
static inline enum pan_wddm_km_acquire_class
pan_wddm_keyed_mutex_acquire_class(uint32_t nt)
{
   if (nt >= PAN_WDDM_KM_STATUS_ABANDONED &&
       nt <= PAN_WDDM_KM_STATUS_ABANDONED_LAST)
      return PAN_WDDM_KM_ACQUIRED_ABANDONED;

   switch (nt) {
   case PAN_WDDM_KM_STATUS_SUCCESS:
      return PAN_WDDM_KM_ACQUIRED;
   case PAN_WDDM_KM_STATUS_TIMEOUT:
      return PAN_WDDM_KM_TIMEOUT;
   case PAN_WDDM_KM_STATUS_DEVICE_REMOVED:
      return PAN_WDDM_KM_DEVICE_REMOVED;
   default:
      return PAN_WDDM_KM_FAILED;
   }
}

enum pan_wddm_km_release_class {
   /* 已释放 */
   PAN_WDDM_KM_RELEASED = 0,
   /* 已释放；系统回的是遗弃一段的状态 0x80～0xBF（开发板实测 0x80） */
   PAN_WDDM_KM_RELEASED_ABANDONED,
   PAN_WDDM_KM_RELEASE_DEVICE_REMOVED,
   /* 没有释放：设备移除以外的失败类状态，与遗弃一段以外的成功类非 0 状态 */
   PAN_WDDM_KM_RELEASE_FAILED,
};

/* nt 是 NTSTATUS 的位模式，按无符号传入 */
static inline enum pan_wddm_km_release_class
pan_wddm_keyed_mutex_release_class(uint32_t nt)
{
   if (nt == PAN_WDDM_KM_STATUS_SUCCESS)
      return PAN_WDDM_KM_RELEASED;
   if (nt >= PAN_WDDM_KM_STATUS_ABANDONED &&
       nt <= PAN_WDDM_KM_STATUS_ABANDONED_LAST)
      return PAN_WDDM_KM_RELEASED_ABANDONED;
   if (nt == PAN_WDDM_KM_STATUS_DEVICE_REMOVED)
      return PAN_WDDM_KM_RELEASE_DEVICE_REMOVED;
   return PAN_WDDM_KM_RELEASE_FAILED;
}

/*
 * 按全局句柄（KMT）导入的资源带键控互斥、而导入时没有打开它的原因。两个全局
 * 句柄只能从运行时私有数据里取（pan_wddm_rt_priv.h），取不了时资源照样导入、
 * 不带键控互斥；之后带键控互斥的提交按这里记下的原因写拒绝行。按 NT 句柄导入
 * 时内核直接交回两个句柄，恒为 NONE。
 */
enum pan_wddm_keyed_mutex_skip {
   /* 打开了键控互斥，或资源本来就不带 */
   PAN_WDDM_KM_SKIP_NONE = 0,
   /* 系统 D3D12 运行时的版本不在运行时私有数据的版本表内，没有按它取句柄；
    * 或者是同族未核实的修订号（pan_wddm_rt_priv_runtime_class），按它取的两个
    * 句柄打开失败（含传输缺入口），降级为不带键控互斥 */
   PAN_WDDM_KM_SKIP_RUNTIME_UNVERIFIED,
   /* 运行时私有数据的块长度不合格，或标了键控互斥而句柄为 0 */
   PAN_WDDM_KM_SKIP_MALFORMED,
};

#endif /* PAN_WDDM_KEYED_MUTEX_STATUS_H */
