/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * GPU 队列状态查询判定（panvk_group_state.h）的主机单测。
 *
 * 输入是 pan_wddm_kmod_group_get_state_nt 能返回的每一种值。返回值由 kmod 后端按
 * NTSTATUS 换算（lib/kmod/pan_wddm_kmod_submit.c 的 submit_nt_code）：
 *   - STATUS_DEVICE_REMOVED（0xC00002B6）与
 *     STATUS_GRAPHICS_GPU_EXCEPTION_ON_DEVICE（0xC01E0200）→ -ENODEV；
 *   - STATUS_ACCESS_DENIED（0xC0000022）→ -EACCES；
 *   - STATUS_NO_MEMORY（0xC0000017）、STATUS_INSUFFICIENT_RESOURCES
 *     （0xC000009A）、STATUS_GRAPHICS_NO_VIDEO_MEMORY（0xC01E0100）→ -ENOMEM；
 *   - 其余 NTSTATUS → -1，例如 STATUS_INVALID_PARAMETER（0xC000000D）。
 * 上面四类覆盖 submit_nt_code 的全部输出，本测对每一类各输入一次。
 * 状态取 drm-uapi/panthor_drm.h 的每个 DRM_PANTHOR_GROUP_STATE_* 位、0 与合法的
 * 组合（INNOCENT 只与 TIMEDOUT 同时出现）。
 *
 * 另核对 panvk_group_state_note_unknown：-ENOMEM 连续出现多次时只写一行日志，
 * 之后只计数。日志经 mesa 的文件 logger 写到 stderr（util/log.c），本测把
 * fd 2 换到临时文件后数行数。
 */
// 文档：VK-CMD-LOST

#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "panvk_group_state.h"

static int failures;

/* 日志抓取：把 fd 2 换到临时文件，结束时读回 */
static FILE *cap_file;
static int cap_saved_fd = -1;
static char cap_buf[8192];

static void
cap_begin(void)
{
   fflush(stderr);
   cap_saved_fd = _dup(_fileno(stderr));
   cap_file = tmpfile();
   if (cap_file == NULL || cap_saved_fd < 0) {
      fprintf(stdout, "log capture setup failed\n");
      exit(1);
   }
   _dup2(_fileno(cap_file), _fileno(stderr));
}

static const char *
cap_end(void)
{
   size_t n;

   fflush(stderr);
   _dup2(cap_saved_fd, _fileno(stderr));
   _close(cap_saved_fd);
   cap_saved_fd = -1;

   fseek(cap_file, 0, SEEK_SET);
   n = fread(cap_buf, 1, sizeof(cap_buf) - 1, cap_file);
   cap_buf[n] = 0;
   fclose(cap_file);
   cap_file = NULL;
   return cap_buf;
}

/* 子串 needle 在 hay 中出现的次数 */
static unsigned
count_of(const char *hay, const char *needle)
{
   unsigned n = 0;
   for (const char *p = strstr(hay, needle); p; p = strstr(p + 1, needle))
      n++;
   return n;
}

/* 按驱动 gpu_queue_check_status 的写法连续检查 times 次，每次查询都回 ret 与
 * nt：判定为状态未知时调 panvk_group_state_note_unknown。 */
static void
check_unknown_logged_once(int ret, uint32_t nt, unsigned times)
{
   uint32_t count = 0;
   char want[64];

   cap_begin();
   for (unsigned i = 0; i < times; i++) {
      if (panvk_group_state_judge(ret, 0) == PANVK_GROUP_STATE_UNKNOWN)
         panvk_group_state_note_unknown(&count, (void *)0x1000, 0x5, ret, nt);
   }
   const char *log = cap_end();

   snprintf(want, sizeof(want), "nt=0x%08x", nt);
   if (count != times || count_of(log, "group state query failed") != 1 ||
       count_of(log, want) != 1 || count_of(log, "hContext=0x5") != 1) {
      fprintf(stderr,
              "FAIL: ret=%d nt=0x%08x checked %u times: count=%u, log:\n%s\n",
              ret, nt, times, count, log);
      failures++;
   }
}

static void
check(int ret, uint32_t state, enum panvk_group_state_verdict want,
      const char *what)
{
   enum panvk_group_state_verdict got = panvk_group_state_judge(ret, state);
   if (got != want) {
      fprintf(stderr, "FAIL: %s: ret=%d state=0x%x -> %d, expected %d\n", what,
              ret, state, (int)got, (int)want);
      failures++;
   }
}

int
main(void)
{
   const uint32_t timedout = DRM_PANTHOR_GROUP_STATE_TIMEDOUT;
   const uint32_t fatal = DRM_PANTHOR_GROUP_STATE_FATAL_FAULT;
   const uint32_t innocent = DRM_PANTHOR_GROUP_STATE_INNOCENT;

   /* 查询成功 */
   check(0, 0, PANVK_GROUP_STATE_OK, "healthy group");
   check(0, timedout, PANVK_GROUP_STATE_LOST, "timed out");
   check(0, fatal, PANVK_GROUP_STATE_LOST, "fatal fault");
   check(0, timedout | fatal, PANVK_GROUP_STATE_LOST, "timed out + fault");
   check(0, timedout | innocent, PANVK_GROUP_STATE_LOST,
         "killed by another group's reset");

   /* 查询失败。失败时 state 不被写出，按调用方的初值 0 输入；另输入一个非 0
    * 值，确认判定不读它。 */
   const uint32_t states[] = {0, timedout | fatal};
   for (unsigned i = 0; i < 2; i++) {
      check(-ENODEV, states[i], PANVK_GROUP_STATE_LOST,
            "device removed or in the error state");
      check(-ENOMEM, states[i], PANVK_GROUP_STATE_UNKNOWN,
            "kernel driver out of memory");
      check(-EACCES, states[i], PANVK_GROUP_STATE_LOST, "access denied");
      check(-1, states[i], PANVK_GROUP_STATE_LOST,
            "rejected by the kernel driver or dxgkrnl");
   }

   /* -ENOMEM 连续出现：kmod 后端对它不写日志（pan_wddm_kmod_group_get_state_nt），
    * 驱动只在第一次写一行。三个内存不足的 NTSTATUS 各一组，其中
    * STATUS_INSUFFICIENT_RESOURCES（0xC000009A）为开发板实测的内层状态。 */
   check_unknown_logged_once(-ENOMEM, 0xC0000017u, 8);
   check_unknown_logged_once(-ENOMEM, 0xC000009Au, 8);
   check_unknown_logged_once(-ENOMEM, 0xC01E0100u, 8);

   if (failures == 0)
      printf("panvk_group_state: all checks passed\n");
   return failures ? 1 : 0;
}
