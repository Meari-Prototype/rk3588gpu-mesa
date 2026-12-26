/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 组故障之后对上下文的处置计划。csf_check_ctx_state_and_reinit（pan_csf.c）在
 * 组状态查询带回致命故障或超时之后按这里的次序决定"重建"还是"按设备丢失上报"，
 * x64 主机单测 pan_csf_lost_plan_test 逐行锁这个次序。
 *
 * 次序与各支的系统约定（依据见 rk3588gpu-win/docs/d3d-umd/gallium/device-lost/design.md 的
 * "组故障与设备置错"一节）：
 *   1. 组状态不带 TIMEDOUT 与 FATAL_FAULT：上下文还能用，不重建（无复位）。
 *      这一支最先判，设备状态的查询因此只在组真故障时发生。
 *   2. VM 不可用且设备已移除：新建的组同样活不成，按未知复位上报（按设备移除），
 *      不重建。这是既有行为。
 *   3. VM 可用而设备已被系统置成错误态：Windows 的页错误上报让系统把 D3DKMT
 *      设备置错，它的全部上下文都不再执行，重建出来的组也建不进去（开发板实测：
 *      重建里的 D3DKMTCreateContextVirtual 返回 0xC0000017）。因此不重建，按有罪
 *      或无罪上报（原因串 kernel-device-in-error），应用按设备丢失重建。
 *   4. 其余（组故障、设备完好）：重建上下文。组故障而设备没有被置错时重建的
 *      语义保留：那是 Linux panthor 与本驱动硬件调度路径共有的行为。
 *
 * 设备是否丢失取 pan_kmod_dev_query_removed 的返回值。wddm 后端在设备尚未被
 * 记成移除或置错时会为此发一次 Escape 查询（pan_wddm_kmod_util.c 的
 * pan_wddm_kmod_dev_probe_removed）；设备已被记成移除或置错时只读粘滞位，不发
 * 调用。这个查询发生在组故障之后的检查点，不在提交的热路径上。
 *
 * 与 Windows 头无关（panthor 的组状态位在 drm-uapi/panthor_drm.h），x64 主机
 * 单测在 linux 口径的编译选项下也能编。
 */
// 文档：D3D-GAL-LOST

#ifndef PAN_CSF_LOST_PLAN_H
#define PAN_CSF_LOST_PLAN_H

#include <stdbool.h>
#include <stdint.h>

#include "drm-uapi/panthor_drm.h"
#include "pipe/p_defines.h"

/* 判定的四种结论 */
enum pan_csf_lost_plan {
   /* 组状态不带故障位：上下文还能用，不重建（无复位） */
   PAN_CSF_LOST_PLAN_NONE = 0,
   /* 设备已移除：按未知复位上报（kernel-device-removed），不重建 */
   PAN_CSF_LOST_PLAN_REPORT_REMOVED,
   /* 设备已被系统置成错误态：按有罪或无罪上报（kernel-device-in-error），
    * 不重建 */
   PAN_CSF_LOST_PLAN_REPORT_ERROR,
   /* 组故障、设备完好：重建上下文 */
   PAN_CSF_LOST_PLAN_REINIT,
};

/* 判定次序。group_state 是组状态查询写回的 DRM_PANTHOR_GROUP_STATE_* 位；
 * vm_usable 是 pan_kmod_vm_query_state 是否回到可用；device_lost 是
 * pan_kmod_dev_query_removed 的返回值（已移除，或已被系统置成错误态）。 */
static inline enum pan_csf_lost_plan
pan_csf_lost_plan_judge(uint32_t group_state, bool vm_usable, bool device_lost)
{
   if (!(group_state & (DRM_PANTHOR_GROUP_STATE_TIMEDOUT |
                        DRM_PANTHOR_GROUP_STATE_FATAL_FAULT)))
      return PAN_CSF_LOST_PLAN_NONE;

   if (!vm_usable)
      return device_lost ? PAN_CSF_LOST_PLAN_REPORT_REMOVED
                         : PAN_CSF_LOST_PLAN_REINIT;

   if (device_lost)
      return PAN_CSF_LOST_PLAN_REPORT_ERROR;

   return PAN_CSF_LOST_PLAN_REINIT;
}

/* 结论对应的复位状态：读取即清的读取方（检查点）按它上报。NONE 回无复位；
 * 按移除上报回未知复位；置错与重建按组状态的无罪标记回有罪或无罪（INNOCENT
 * 只与 TIMEDOUT 同时出现，drm-uapi/panthor_drm.h）。 */
static inline enum pipe_reset_status
pan_csf_lost_plan_reset_status(enum pan_csf_lost_plan plan, uint32_t group_state)
{
   switch (plan) {
   case PAN_CSF_LOST_PLAN_NONE:
      return PIPE_NO_RESET;
   case PAN_CSF_LOST_PLAN_REPORT_REMOVED:
      return PIPE_UNKNOWN_CONTEXT_RESET;
   case PAN_CSF_LOST_PLAN_REPORT_ERROR:
   case PAN_CSF_LOST_PLAN_REINIT:
      return (group_state & DRM_PANTHOR_GROUP_STATE_INNOCENT)
                ? PIPE_INNOCENT_CONTEXT_RESET
                : PIPE_GUILTY_CONTEXT_RESET;
   }
   return PIPE_NO_RESET;
}

/* 结论对应的复位来源短串（写进 ctx->csf.reset_source，日志用）。NONE 没有来源，
 * 返回 NULL。 */
static inline const char *
pan_csf_lost_plan_source(enum pan_csf_lost_plan plan, uint32_t group_state)
{
   switch (plan) {
   case PAN_CSF_LOST_PLAN_NONE:
      return NULL;
   case PAN_CSF_LOST_PLAN_REPORT_REMOVED:
      return "kernel-device-removed";
   case PAN_CSF_LOST_PLAN_REPORT_ERROR:
      return "kernel-device-in-error";
   case PAN_CSF_LOST_PLAN_REINIT:
      return (group_state & DRM_PANTHOR_GROUP_STATE_TIMEDOUT)
                ? "kernel-group-timedout"
                : "kernel-group-fatal-fault";
   }
   return NULL;
}

#endif /* PAN_CSF_LOST_PLAN_H */
