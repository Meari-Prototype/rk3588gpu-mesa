/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 设备置错之后补读 D3DKMT 设备状态的日志拼行（pan_wddm_devstate_log.h）的主机
 * 单测。pan_wddm_kmod_util.c 的 pan_wddm_kmod_note_nt 在收到 0xC01E0200 的那一次调
 * pan_wddm_devstate_log_line 拼行后写出，测试核对行里每个字段的写法：
 *
 *   - 执行状态按 SDK 枚举（d3dkmthk.h 的 D3DKMT_DEVICEEXECUTION_STATE）的每个
 *     取值各一遍，短名与取值对得上，表外取值回 unknown；
 *   - 开发板实测的页错误读数（flags 0x1、va 0x10005d000，来自 cl-groupfault 那次
 *     故障的内核行 DMA_PAGE_FAULTED fence 109446 va 10005d000 flags 0x1）拼出的
 *     行含全部字段；执行状态期望 7（ERROR_DMAPAGEFAULT）。errorCode 的开发板读数
 *     没有单独的日志行，按 DXGK_GENERAL_ERROR_PAGE_FAULT = 0 输入；
 *   - 查询失败（nt 非 0）时 nt 照原值出现在行里；
 *   - 各字段取最长值时一行不被截断，小缓冲截断后仍是结尾 0 的完整 C 字符串。
 * 文档：D3D-GAL-LOST
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pan_wddm_devstate_log.h"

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

/* SDK d3dkmthk.h 的 D3DKMT_DEVICEEXECUTION_STATE：枚举的全部取值与短名 */
static const struct {
   uint32_t state;
   const char *name;
} exec_states[] = {
   { 1u, "ACTIVE" },
   { 2u, "RESET" },
   { 3u, "HUNG" },
   { 4u, "STOPPED" },
   { 5u, "ERROR_OUTOFMEMORY" },
   { 6u, "ERROR_DMAFAULT" },
   { 7u, "ERROR_DMAPAGEFAULT" },
};

static void
test_exec_names(void)
{
   char field[64];

   for (size_t i = 0; i < sizeof(exec_states) / sizeof(exec_states[0]); i++) {
      CHECK(strcmp(pan_wddm_devstate_exec_name(exec_states[i].state),
                   exec_states[i].name) == 0,
            "state %u should be named %s", exec_states[i].state,
            exec_states[i].name);
      /* 行里的写法：state=<数值> (<短名>) */
      snprintf(field, sizeof field, "state=%u (%s)", exec_states[i].state,
               exec_states[i].name);
      char line[PAN_WDDM_DEVSTATE_LINE_MAX];
      pan_wddm_devstate_log_line(line, sizeof line, 0u, exec_states[i].state,
                                 0u, 0u, 0u, 0u);
      CHECK(strstr(line, field) != NULL, "line should contain %s", field);
   }

   CHECK(strcmp(pan_wddm_devstate_exec_name(0u), "unknown") == 0,
         "state 0 is outside the enum");
   CHECK(strcmp(pan_wddm_devstate_exec_name(8u), "unknown") == 0,
         "state 8 is outside the enum");
}

static void
test_board_readout(void)
{
   char line[PAN_WDDM_DEVSTATE_LINE_MAX];
   const int n = pan_wddm_devstate_log_line(line, sizeof line,
                                            0u, 7u, 0u, 0x1u, 0u, 0x10005d000ull);

   CHECK(n > 0 && (unsigned)n < sizeof line, "the line fits the buffer (%d)", n);
   CHECK(strstr(line, "device state readout:") == line, "the line is a readout");
   CHECK(strstr(line, "GetDeviceState(EXECUTION) nt=0x00000000 "
                      "state=7 (ERROR_DMAPAGEFAULT)") != NULL,
         "execution readout: %s", line);
   CHECK(strstr(line, "GetDeviceState(PAGE_FAULT) nt=0x00000000 "
                      "flags=0x1 errorCode=0x0 va=0x10005d000") != NULL,
         "page fault readout: %s", line);
}

static void
test_failed_queries_and_truncation(void)
{
   char line[PAN_WDDM_DEVSTATE_LINE_MAX];
   /* 查询失败：nt 照原值写出（STATUS_INVALID_PARAMETER 之类），出参不可信 */
   pan_wddm_devstate_log_line(line, sizeof line, 0xC000000Du, 1u,
                              0xC0000001u, 0u, 0u, 0u);
   CHECK(strstr(line, "GetDeviceState(EXECUTION) nt=0xC000000D") != NULL,
         "failed execution query keeps its nt: %s", line);
   CHECK(strstr(line, "GetDeviceState(PAGE_FAULT) nt=0xC0000001") != NULL,
         "failed page fault query keeps its nt: %s", line);

   /* 各字段取最长值：两个 nt 全 F、状态名最长的 ERROR_OUTOFMEMORY、flags 与
      errorCode 全 F、va 全 F，一行仍在缓冲里 */
   const int n = pan_wddm_devstate_log_line(line, sizeof line, 0xFFFFFFFFu, 5u,
                                            0xFFFFFFFFu, 0xFFFFFFFFu,
                                            0xFFFFFFFFu, 0xFFFFFFFFFFFFFFFFull);
   CHECK(n > 0 && (unsigned)n < sizeof line,
         "the longest line fits the buffer (%d)", n);

   /* 小缓冲截断：结尾仍是 0，不越界 */
   char small[16];
   pan_wddm_devstate_log_line(small, sizeof small, 0u, 7u, 0u, 0x1u, 0u,
                              0x10005d000ull);
   CHECK(small[sizeof small - 1] == '\0' && strlen(small) == sizeof small - 1,
         "a small buffer is truncated but terminated");
}

int
main(void)
{
   test_exec_names();
   test_board_readout();
   test_failed_queries_and_truncation();

   if (failures) {
      printf("pan_wddm_devstate_log: %d failure(s)\n", failures);
      return 1;
   }
   printf("pan_wddm_devstate_log OK\n");
   return 0;
}
