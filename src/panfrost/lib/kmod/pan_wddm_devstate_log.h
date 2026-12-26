/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：D3D-GAL-LOST

/*
 * 设备被系统置成错误态时补读 D3DKMT 设备状态的日志拼行。
 *
 * pan_wddm_kmod_util.c 的 pan_wddm_kmod_note_nt 收到
 * STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE（0xC01E0200，系统已把这个 D3DKMT 设备
 * 置错、它的全部上下文都不再执行）时，经 D3DKMTGetDeviceState 按执行状态与页错误
 * 两类各查一次，把读数接在原有那行之后写出。这是设备丢失后系统一侧实际状态的
 * 读数（执行状态期望 D3DKMT_DEVICEEXECUTION_ERROR_DMAPAGEFAULT = 7），也是后续
 * 按"内核不再让系统置错设备"改造上报方式的依据。
 *
 * 两类查询的出参在 D3DKMT_GETDEVICESTATE 的一个联合里（SDK d3dkmthk.h 的
 * D3DKMT_GETDEVICESTATE），执行状态类用 ExecutionState，页错误类用
 * PageFaultState 的 PageFaultFlags（DXGK_PAGE_FAULT_FLAGS 位）、FaultErrorCode
 * （DXGK_FAULT_ERROR_CODE 的 32 位原值）与 FaultedVirtualAddress。本头只收整数，
 * 不含 Windows 类型，x64 主机单测 pan_wddm_devstate_log_test 直接传入开发板与 SDK
 * 枚举的原值。
 */

#ifndef PAN_WDDM_DEVSTATE_LOG_H
#define PAN_WDDM_DEVSTATE_LOG_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* 读数行的缓冲大小，单位字节。各字段取最长值时一行约 190 字节。 */
#define PAN_WDDM_DEVSTATE_LINE_MAX 256u

/* D3DKMT_DEVICEEXECUTION_STATE（SDK d3dkmthk.h）的短名。ACTIVE=1、RESET=2、
 * HUNG=3、STOPPED=4、ERROR_OUTOFMEMORY=5、ERROR_DMAFAULT=6、
 * ERROR_DMAPAGEFAULT=7；表外取值回 "unknown"。 */
static inline const char *
pan_wddm_devstate_exec_name(uint32_t state)
{
   switch (state) {
   case 1: return "ACTIVE";
   case 2: return "RESET";
   case 3: return "HUNG";
   case 4: return "STOPPED";
   case 5: return "ERROR_OUTOFMEMORY";
   case 6: return "ERROR_DMAFAULT";
   case 7: return "ERROR_DMAPAGEFAULT";
   default: return "unknown";
   }
}

/*
 * 把一次读数拼成一行（英文，不含换行与 "pan_wddm_kmod: " 前缀，调用方加），
 * 返回 snprintf 的返回值，缓冲不足时截断。两个 nt 是两类查询各自的返回码：
 * 非 0 表示那一类查询没有执行成功，出参不可信，照原值写出。
 */
static inline int
pan_wddm_devstate_log_line(char *buf, size_t size, uint32_t exec_nt,
                           uint32_t exec_state, uint32_t pf_nt,
                           uint32_t pf_flags, uint32_t pf_error_code,
                           uint64_t pf_va)
{
   /* 两个 nt 按大写十六进制（与 pan_wddm_kmod 各行的 NTSTATUS 同款）flags、
    * errorCode 与 va 按小写（与内核页错误行 "flags 0x1 va 10005d000" 同款） */
   return snprintf(buf, size,
                   "device state readout: GetDeviceState(EXECUTION) "
                   "nt=0x%08X state=%u (%s); GetDeviceState(PAGE_FAULT) "
                   "nt=0x%08X flags=0x%x errorCode=0x%x va=0x%llx",
                   exec_nt, exec_state, pan_wddm_devstate_exec_name(exec_state),
                   pf_nt, pf_flags, pf_error_code, (unsigned long long)pf_va);
}

#endif /* PAN_WDDM_DEVSTATE_LOG_H */
