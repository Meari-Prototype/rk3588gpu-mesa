/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 组故障之后的处置计划（pan_csf_lost_plan.h）的主机单测。
 *
 * csf_check_ctx_state_and_reinit（pan_csf.c）在组真故障时按 pan_csf_lost_plan_judge
 * 的次序决定重建还是按设备丢失上报；pan_csf_lost_plan_reset_status 与
 * pan_csf_lost_plan_source 给出随结论上报的复位状态与来源短串。测试逐行锁判定次序：
 *
 *   - 开发板实测：
 *     组致命故障（组状态带 FATAL_FAULT）、VM 可用、设备已被系统置成错误态
 *     （submit_command 回 0xC01E0200，重建里的 D3DKMTCreateContextVirtual 回
 *     0xC0000017）→ 按设备置错上报、不重建。改动前的写法在这一行上走重建。
 *   - 组故障而设备完好（Linux panthor 与硬件调度路径共有的语义）→ 重建。
 *   - VM 不可用且设备已移除 → 按设备移除上报（改动前已有的一支）。
 *   - 组状态 0 → 不重建：设备状态查询因此不在组没故障时发生。
 *
 * 状态位取 drm-uapi/panthor_drm.h 的 DRM_PANTHOR_GROUP_STATE_*；INNOCENT 只与
 * TIMEDOUT 同时出现（panthor_drm.h 对该位的说明），测试按这个约束组行。
 * 文档：D3D-GAL-LOST
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_csf_lost_plan.h"

static int failures;

#define CHECK(cond, ...)                                                       \
   do {                                                                        \
      if (!(cond)) {                                                           \
         printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
         printf(__VA_ARGS__);                                                  \
         printf("\n");                                                         \
         failures++;                                                           \
      }                                                                        \
   } while (0)

static void
test_judge(void)
{
   const uint32_t fatal = DRM_PANTHOR_GROUP_STATE_FATAL_FAULT;
   const uint32_t timedout = DRM_PANTHOR_GROUP_STATE_TIMEDOUT;
   const uint32_t innocent = DRM_PANTHOR_GROUP_STATE_INNOCENT;

   /* 开发板实测的组故障：FATAL_FAULT、VM 可用、设备已被置错 → 按设备置错上报、
    * 不重建 */
   CHECK(pan_csf_lost_plan_judge(fatal, true, true) ==
            PAN_CSF_LOST_PLAN_REPORT_ERROR,
         "fatal fault with the device in error should report the error state");
   /* 组故障、设备完好：重建（TIMEDOUT 与致命故障各一行） */
   CHECK(pan_csf_lost_plan_judge(fatal, true, false) ==
            PAN_CSF_LOST_PLAN_REINIT,
         "fatal fault on a healthy device should reinit");
   CHECK(pan_csf_lost_plan_judge(timedout, true, false) ==
            PAN_CSF_LOST_PLAN_REINIT,
         "timeout on a healthy device should reinit");
   /* 设备被置错时重建同样让位：置错在 VM 可用的一支里先于重建 */
   CHECK(pan_csf_lost_plan_judge(timedout, true, true) ==
            PAN_CSF_LOST_PLAN_REPORT_ERROR,
         "timeout with the device in error should report the error state");
   /* VM 不可用：设备已移除按移除上报；设备完好仍重建（重建里另有对 VM 不可用
    * 的日志与断言，pan_csf.c） */
   CHECK(pan_csf_lost_plan_judge(fatal, false, true) ==
            PAN_CSF_LOST_PLAN_REPORT_REMOVED,
         "removed device with an unusable VM should report removal");
   CHECK(pan_csf_lost_plan_judge(timedout | innocent, false, true) ==
            PAN_CSF_LOST_PLAN_REPORT_REMOVED,
         "removed device wins over the group state bits");
   CHECK(pan_csf_lost_plan_judge(fatal, false, false) ==
            PAN_CSF_LOST_PLAN_REINIT,
         "unusable VM on a healthy device falls through to reinit");
   /* 组状态 0：最先判，不重建，设备状态不问 */
   CHECK(pan_csf_lost_plan_judge(0, true, false) == PAN_CSF_LOST_PLAN_NONE,
         "no fault bits should not reinit");
   CHECK(pan_csf_lost_plan_judge(0, false, true) == PAN_CSF_LOST_PLAN_NONE,
         "no fault bits wins over a lost device");
}

static void
test_status_and_source(void)
{
   const uint32_t fatal = DRM_PANTHOR_GROUP_STATE_FATAL_FAULT;
   const uint32_t timedout = DRM_PANTHOR_GROUP_STATE_TIMEDOUT;
   const uint32_t innocent = DRM_PANTHOR_GROUP_STATE_INNOCENT;

   CHECK(pan_csf_lost_plan_reset_status(PAN_CSF_LOST_PLAN_NONE, 0) ==
            PIPE_NO_RESET,
         "NONE maps to no reset");
   CHECK(pan_csf_lost_plan_source(PAN_CSF_LOST_PLAN_NONE, 0) == NULL,
         "NONE has no source");

   CHECK(pan_csf_lost_plan_reset_status(PAN_CSF_LOST_PLAN_REPORT_REMOVED,
                                        fatal) == PIPE_UNKNOWN_CONTEXT_RESET,
         "REMOVED maps to unknown reset");
   CHECK(pan_csf_lost_plan_source(PAN_CSF_LOST_PLAN_REPORT_REMOVED,
                                  fatal) != NULL &&
            strcmp(pan_csf_lost_plan_source(PAN_CSF_LOST_PLAN_REPORT_REMOVED,
                                            fatal),
                   "kernel-device-removed") == 0,
         "REMOVED source is kernel-device-removed");

   /* 开发板实测的一行按有罪上报（组状态带 FATAL_FAULT，不带 INNOCENT） */
   CHECK(pan_csf_lost_plan_reset_status(PAN_CSF_LOST_PLAN_REPORT_ERROR,
                                        fatal) == PIPE_GUILTY_CONTEXT_RESET,
         "device-in-error without INNOCENT is guilty");
   CHECK(strcmp(pan_csf_lost_plan_source(PAN_CSF_LOST_PLAN_REPORT_ERROR, fatal),
                "kernel-device-in-error") == 0,
         "device-in-error source is kernel-device-in-error");
   CHECK(pan_csf_lost_plan_reset_status(
            PAN_CSF_LOST_PLAN_REPORT_ERROR, timedout | innocent) ==
            PIPE_INNOCENT_CONTEXT_RESET,
         "device-in-error with INNOCENT is innocent");

   CHECK(pan_csf_lost_plan_reset_status(PAN_CSF_LOST_PLAN_REINIT, fatal) ==
            PIPE_GUILTY_CONTEXT_RESET,
         "reinit after a fatal fault is guilty");
   CHECK(strcmp(pan_csf_lost_plan_source(PAN_CSF_LOST_PLAN_REINIT, fatal),
                "kernel-group-fatal-fault") == 0,
         "reinit source names the fatal fault");
   CHECK(strcmp(pan_csf_lost_plan_source(PAN_CSF_LOST_PLAN_REINIT, timedout),
                "kernel-group-timedout") == 0,
         "reinit source names the timeout");
   CHECK(pan_csf_lost_plan_reset_status(PAN_CSF_LOST_PLAN_REINIT,
                                        timedout | innocent) ==
            PIPE_INNOCENT_CONTEXT_RESET,
         "reinit with INNOCENT is innocent");
}

int
main(void)
{
   test_judge();
   test_status_and_source();

   if (failures) {
      printf("pan_csf_lost_plan: %d failure(s)\n", failures);
      return 1;
   }
   printf("pan_csf_lost_plan OK\n");
   return 0;
}
