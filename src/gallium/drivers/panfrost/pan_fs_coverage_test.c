/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 强制采样数大于 1 且绑了渲染目标时是否加宽覆盖掩码（pan_fs_coverage.h），主机单测。
 *
 * 输入取自开发板实测：
 *  - tir_cov：强制采样数 4、8、16，64×64 单采样 R32_UINT 目标，绑了 1 个渲染目标；
 *  - uavonly_fsc：同样的 4、8、16，不绑渲染目标（无附件帧缓冲，采样数取强制
 *    采样数）；
 *  - fsc1_msaa：强制采样数 1，4 倍多重采样目标；
 *  - 帧缓冲描述符日志的两种附件数：attachments=1（tir_cov）与 attachments=0
 *    （uavonly_fsc）。
 *
 * 另把 0～17 与 0xFFFFFFFF 逐个输入：只有大于 1 且绑了颜色渲染目标时返回真。
 * 文档：D11-F111-TIR
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "util/macros.h"

#include "pan_fs_coverage.h"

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

/* 开发板上出现过的组合，另加集合边界。 */
static void
test_board_inputs(void)
{
   static const struct {
      unsigned force_samples;
      bool color_attachment_bound;
      bool expected;
      const char *source;
   } cases[] = {
      /* tir_cov：单采样目标，绑 1 个渲染目标 */
      {4, true, true, "tir_cov fsc 4x"},
      {8, true, true, "tir_cov fsc 8x"},
      {16, true, true, "tir_cov fsc 16x"},
      /* uavonly_fsc：无附件帧缓冲，采样数取强制采样数 */
      {4, false, false, "uavonly_fsc fsc 4x"},
      {8, false, false, "uavonly_fsc fsc 8x"},
      {16, false, false, "uavonly_fsc fsc 16x"},
      /* fsc1_msaa：强制采样数 1 配 4 倍多重采样目标 */
      {1, true, false, "fsc1_msaa"},
      /* 不设强制采样数 */
      {0, true, false, "no forced sample count"},
      {0, false, false, "no forced sample count, no attachment"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      bool got = pan_fs_force_any_sample_coverage(cases[i].force_samples,
                                                  cases[i].color_attachment_bound);

      CHECK(got == cases[i].expected,
            "case %u (%s, force_samples=%u, color attachment %d): got %d, "
            "want %d",
            i, cases[i].source, cases[i].force_samples,
            cases[i].color_attachment_bound, got, cases[i].expected);
   }
}

static void
check_value(unsigned value)
{
   bool expected = value > 1;

   CHECK(pan_fs_force_any_sample_coverage(value, true) == expected,
         "force_samples=%u with a render target: got %d, want %d", value,
         pan_fs_force_any_sample_coverage(value, true), expected);

   CHECK(!pan_fs_force_any_sample_coverage(value, false),
         "force_samples=%u without a render target: want false", value);
}

/* 入口收的集合与集合外的取值逐个走一遍（入口不收的值在这里仍按原值输入）。 */
static void
test_value_boundaries(void)
{
   for (unsigned value = 0; value <= 17; value++)
      check_value(value);

   check_value(0xFFFFFFFFu);
}

/* 绘制描述符的 sample_mask（pan_fs_dcd_sample_mask）。开发板实测的三种形态
 * （tir_cov、uavonly_fsc、fsc1_msaa，见文件头）各配 SampleMask 0x1、0xE、0xFFFF；
 * 0x1 配 4 倍目标与强制采样数 1 是功能规范 3.5.6.2 的上板判据形态（只写 0 号采样）。 */
static void
test_dcd_sample_mask(void)
{
   static const struct {
      bool multisample;
      unsigned force_samples;
      bool color_attachment_bound;
      uint16_t sample_mask;
      uint16_t expected;
      const char *source;
   } cases[] = {
      /* 不强制：上游的写法 */
      {true, 0, true, 0x1, 0x1, "msaa state, no forced count"},
      {false, 0, true, 0x1, 0xFFFF, "single-sample state, no forced count"},
      /* fsc1_msaa：改前绑单采样变体（multisample 假），SampleMask 被丢成全 1 */
      {false, 1, true, 0x1, 0x1, "fsc1_msaa, SampleMask 0x1"},
      {true, 1, true, 0x1, 0x1, "fsc1_msaa msaa variant, SampleMask 0x1"},
      {false, 1, true, 0xE, 0xE, "fsc1_msaa, SampleMask 0xE"},
      {false, 1, true, 0xFFFF, 0xFFFF, "fsc1_msaa, SampleMask 0xFFFF"},
      /* tir_cov：单采样目标，只看 0 号位 */
      {false, 4, true, 0x1, 0xFFFF, "tir_cov 4x, SampleMask 0x1"},
      {false, 8, true, 0xE, 0x0, "tir_cov 8x, SampleMask without sample 0"},
      {false, 16, true, 0xFFFF, 0xFFFF, "tir_cov 16x, SampleMask 0xFFFF"},
      /* uavonly_fsc：SampleMask 不影响光栅化 */
      {false, 4, false, 0x0, 0xFFFF, "uavonly_fsc 4x, SampleMask 0"},
      {false, 16, false, 0xE, 0xFFFF, "uavonly_fsc 16x, SampleMask 0xE"},
      {false, 1, false, 0x0, 0xFFFF, "uav-only, forced count 1, SampleMask 0"},
   };

   for (unsigned i = 0; i < ARRAY_SIZE(cases); i++) {
      uint16_t got = pan_fs_dcd_sample_mask(
         cases[i].multisample, cases[i].force_samples,
         cases[i].color_attachment_bound, cases[i].sample_mask);

      CHECK(got == cases[i].expected,
            "dcd case %u (%s): got 0x%x, want 0x%x", i, cases[i].source, got,
            cases[i].expected);
   }
}

int
main(void)
{
   test_board_inputs();
   test_value_boundaries();
   test_dcd_sample_mask();

   if (failures) {
      printf("%d failures\n", failures);
      return 1;
   }

   printf("all checks passed\n");
   return 0;
}
