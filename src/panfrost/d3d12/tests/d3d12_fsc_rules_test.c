/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 图形管线状态的强制采样数与无附件采样数的单测（meson test，套件 d3d12-load；
 * 框架约定见模块文档 rk3588gpu-win/docs/d3d12/testing/unit-harness/README.md）。
 *
 * 被测代码在 d3d12_fsc_rules.h 的纯函数里：不建设备、不调 Vulkan、不读环境变量、
 * 不写日志，只把输入填好再比计划。用例与模块文档
 * rk3588gpu-win/docs/d3d12/loading/feature-level-11-1/ 的检查表逐条对应：
 *   1. 判定次序：取值、无附件、多重采样目标、深度模板、其余，逐条给一组取值，
 *      核对命中的是哪一条、计划的四个字段与说明的原文。
 *   2. 全组合：forced 取 0、1、4、8、16、2、3、17、0xFFFFFFFF，sample_count 取
 *      1、4、16，rt_count 取 0、1、8，has_dsv 与深度测试各取 0、1，片元段写覆盖
 *      取 0、1，共 648 组：按规则另算一份期望，逐组核对四个字段与说明的有无。
 *   3. 开发板实测的建管线入参：探针的 fl_pso_* 各项原样输入（强制采样数、
 *      采样描述的 Count、一个颜色渲染目标或没有附件），核对计划。
 *   4. 无附件采样数掩码：架构 10 是 0x1d（1、4、8、16，不含 2），其余架构是 0。
 *
 * 第 3 组的取值来自开发板实测（RK_D3D12=1、
 * RK_D3D12_LEVEL=11_0，探针 d3d12probe -fl）。fl_pso_fsc_1、_1_msaa4、_4、_8 与
 * uavonly_1、_4、_8 建成（hr=0）；fl_pso_fsc_16 与 uavonly_16 在 11_0 上返回
 * 0x80070057（16 要 11_1），运行时在交给驱动之前拒绝；fl_pso_noout_4、_8、_16
 * 同样返回 0x80070057（运行时按 1082 报的 0x1 拒绝）。这些取值照样原样输入，
 * 核对的是规则算出的计划，不是运行时是否放行。
 */
// 文档：D12-LOAD-FL111

#include "d3d12_fsc_rules.h"

#include <stdio.h>
#include <string.h>

static int fails;

#define CHECK(cond)                                                           \
   do {                                                                       \
      if (!(cond)) {                                                          \
         fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond);                   \
         fails++;                                                             \
      }                                                                       \
   } while (0)

/* 辅助函数里的核对：行号由调用方给出，指向出错的用例。 */
#define CHECKF(line, cond)                                                    \
   do {                                                                       \
      if (!(cond)) {                                                          \
         fprintf(stderr, "FAIL %d: %s\n", (line), #cond);                     \
         fails++;                                                             \
      }                                                                       \
   } while (0)

/* 判定一次并核对计划。want_note 为真时要求有一句说明，为假时要求说明是空串；
 * 说明的原文由 case_order 单独比对。 */
static void
check_plan(int line, unsigned forced, unsigned sample_count, unsigned rt_count,
           bool has_dsv, bool depth_test, bool coverage, unsigned want_forced,
           unsigned want_no_attach, bool want_widen, bool want_note)
{
   struct d3d12_fsc_plan plan;

   d3d12_fsc_decide(forced, sample_count, rt_count, has_dsv, depth_test,
                    coverage, &plan);
   CHECKF(line, plan.forced == want_forced);
   CHECKF(line, plan.no_attachment_samples == want_no_attach);
   CHECKF(line, plan.widen == want_widen);
   CHECKF(line, (plan.note[0] != '\0') == want_note);
}

/* 判定一次并核对说明的原文（整句）。 */
static void
check_note(int line, unsigned forced, unsigned sample_count, unsigned rt_count,
           bool has_dsv, bool depth_test, const char *want_note)
{
   struct d3d12_fsc_plan plan;

   d3d12_fsc_decide(forced, sample_count, rt_count, has_dsv, depth_test, false,
                    &plan);
   if (strcmp(plan.note, want_note) != 0) {
      fprintf(stderr, "FAIL %d: note \"%s\" want \"%s\"\n", line, plan.note,
              want_note);
      fails++;
   }
}

/* 1. 判定次序：每一条给一组能落进去的取值。 */
static void
case_order(void)
{
   /* 取值不合法：按 0，不写说明（光栅化状态的翻译已经写过一行原因）。 */
   check_plan(__LINE__, 2, 1, 1, false, false, false, 0, 0, false, false);
   check_plan(__LINE__, 3, 1, 1, false, false, false, 0, 0, false, false);
   check_plan(__LINE__, 17, 1, 1, false, false, false, 0, 0, false, false);
   check_plan(__LINE__, 0xFFFFFFFFu, 1, 1, false, false, false, 0, 0, false,
              false);

   /* 无附件：光栅化采样数取 max(强制采样数, Count)，0 与 1 按 1，不强制、不加宽。 */
   check_plan(__LINE__, 0, 1, 0, false, false, false, 0, 1, false, false);
   check_plan(__LINE__, 1, 1, 0, false, false, false, 0, 1, false, false);
   check_plan(__LINE__, 4, 1, 0, false, false, false, 0, 4, false, false);
   check_plan(__LINE__, 16, 1, 0, false, false, false, 0, 16, false, false);
   check_plan(__LINE__, 0, 16, 0, false, false, false, 0, 16, false, false);
   check_plan(__LINE__, 4, 16, 0, false, false, false, 0, 16, false, false);
   /* 有深度模板附件而开着深度测试时按第 4 条，不是无附件一路（第 2 条要求既没有
    * 颜色渲染目标也没有深度模板附件）。 */
   check_plan(__LINE__, 4, 1, 0, true, true, false, 4, 0, false, true);

   /* 大于 1 的强制采样数配多重采样渲染目标：规范未定义，按 0，写出两个取值。 */
   check_plan(__LINE__, 4, 4, 1, false, false, false, 0, 0, false, true);
   check_plan(__LINE__, 16, 8, 8, false, false, false, 0, 0, false, true);
   /* 第 3 条先于第 4 条：同时配多重采样目标与深度模板时按第 3 条。 */
   check_plan(__LINE__, 4, 4, 1, true, true, false, 0, 0, false, true);
   check_note(__LINE__, 4, 4, 1, false, false,
              "ForcedSampleCount=4 with SampleDesc.Count=4 is undefined, "
              "ForcedSampleCount ignored");
   check_note(__LINE__, 16, 8, 8, false, false,
              "ForcedSampleCount=16 with SampleDesc.Count=8 is undefined, "
              "ForcedSampleCount ignored");

   /* 深度模板：正常绘制，说明写出取值。深度测试开着也算。 */
   check_plan(__LINE__, 8, 1, 1, true, false, false, 8, 0, true, true);
   check_plan(__LINE__, 1, 1, 1, false, true, false, 1, 0, false, true);
   check_note(__LINE__, 8, 1, 1, true, false,
              "ForcedSampleCount=8 with a depth-stencil view or depth/stencil "
              "test is undefined, drawing anyway");
   check_note(__LINE__, 1, 1, 1, false, true,
              "ForcedSampleCount=1 with a depth-stencil view or depth/stencil "
              "test is undefined, drawing anyway");

   /* 其余：有附件原样交出；大于 1、有颜色渲染目标、片元段不写覆盖时加宽。 */
   check_plan(__LINE__, 0, 1, 1, false, false, false, 0, 0, false, false);
   check_plan(__LINE__, 1, 1, 1, false, false, false, 1, 0, false, false);
   check_plan(__LINE__, 4, 1, 1, false, false, false, 4, 0, true, false);
   check_plan(__LINE__, 4, 1, 8, false, false, false, 4, 0, true, false);
   /* 片元段自己写覆盖（SV_Coverage）：不加宽。 */
   check_plan(__LINE__, 4, 1, 1, false, false, true, 4, 0, false, false);
   /* 强制采样数 1 配多重采样目标：交出 1，不加宽。 */
   check_plan(__LINE__, 1, 4, 1, false, false, false, 1, 0, false, false);
}

/* 取值不合法时按 0。 */
static unsigned
effective_forced(unsigned forced)
{
   switch (forced) {
   case 0:
   case 1:
   case 4:
   case 8:
   case 16:
      return forced;
   default:
      return 0u;
   }
}

/* 2. 六个输入的全组合：按规则另算一份期望，逐组核对。 */
static void
case_exhaustive(void)
{
   static const unsigned forced_values[] = { 0, 1, 4, 8, 16, 2, 3, 17,
                                             0xFFFFFFFFu };
   static const unsigned sample_values[] = { 1, 4, 16 };
   static const unsigned rt_values[] = { 0, 1, 8 };
   unsigned fi, si, ri, dsv, depth, cov;
   unsigned checked = 0;

   for (fi = 0; fi < sizeof(forced_values) / sizeof(forced_values[0]); fi++) {
      for (si = 0; si < sizeof(sample_values) / sizeof(sample_values[0]); si++) {
         for (ri = 0; ri < sizeof(rt_values) / sizeof(rt_values[0]); ri++) {
            for (dsv = 0; dsv < 2; dsv++) {
               for (depth = 0; depth < 2; depth++) {
                  for (cov = 0; cov < 2; cov++) {
                     const unsigned f = effective_forced(forced_values[fi]);
                     const unsigned rt = rt_values[ri];
                     const bool has_dsv = dsv != 0;
                     const bool depth_test = depth != 0;
                     const bool no_attach = rt == 0 && !has_dsv;
                     const bool ms_undefined =
                        !no_attach && f > 1 && sample_values[si] > 1;
                     const bool depth_undefined =
                        !no_attach && !ms_undefined && f > 0 &&
                        (has_dsv || depth_test);
                     unsigned samples, want_forced, want_no_attach;
                     bool want_widen;

                     if (no_attach) {
                        samples = f > sample_values[si] ? f : sample_values[si];
                        want_forced = 0;
                        want_no_attach = samples > 1 ? samples : 1;
                        want_widen = false;
                     } else if (ms_undefined) {
                        want_forced = 0;
                        want_no_attach = 0;
                        want_widen = false;
                     } else if (depth_undefined) {
                        want_forced = f;
                        want_no_attach = 0;
                        /* 正常绘制时片元段仍按取值加宽（与第 5 条同一规则）。 */
                        want_widen = f > 1 && rt > 0 && !cov;
                     } else {
                        want_forced = f;
                        want_no_attach = 0;
                        want_widen = f > 1 && rt > 0 && !cov;
                     }

                     check_plan(__LINE__, forced_values[fi], sample_values[si],
                                rt, has_dsv, depth_test, cov != 0, want_forced,
                                want_no_attach, want_widen,
                                ms_undefined || depth_undefined);
                     checked++;
                  }
               }
            }
         }
      }
   }
   CHECK(checked == 9u * 3u * 3u * 2u * 2u * 2u);
}

/* 3. 开发板实测的建管线入参：探针 fl_pso_* 各项原样输入。 */
static void
case_board_pipelines(void)
{
   /* 名字、强制采样数、SampleDesc.Count、非空颜色渲染目标个数、有没有深度模板
    * 附件、深度测试、片元段写覆盖、期望的四个字段（这些组合都没有未定义说明）。 */
   static const struct {
      const char *name;
      unsigned forced;
      unsigned sample_count;
      unsigned rt_count;
      bool has_dsv;
      bool depth_test;
      bool coverage;
      unsigned want_forced;
      unsigned want_no_attach;
      bool want_widen;
   } cases[] = {
      { "fl_pso_fsc_1", 1, 1, 1, false, false, false, 1, 0, false },
      { "fl_pso_fsc_1_msaa4", 1, 4, 1, false, false, false, 1, 0, false },
      { "fl_pso_fsc_4", 4, 1, 1, false, false, false, 4, 0, true },
      { "fl_pso_fsc_8", 8, 1, 1, false, false, false, 8, 0, true },
      { "fl_pso_fsc_16", 16, 1, 1, false, false, false, 16, 0, true },
      { "fl_pso_uavonly_1", 1, 1, 0, false, false, false, 0, 1, false },
      { "fl_pso_uavonly_4", 4, 1, 0, false, false, false, 0, 4, false },
      { "fl_pso_uavonly_8", 8, 1, 0, false, false, false, 0, 8, false },
      { "fl_pso_uavonly_16", 16, 1, 0, false, false, false, 0, 16, false },
      { "fl_pso_noout_4", 0, 4, 0, false, false, false, 0, 4, false },
      { "fl_pso_noout_8", 0, 8, 0, false, false, false, 0, 8, false },
      { "fl_pso_noout_16", 0, 16, 0, false, false, false, 0, 16, false },
   };
   unsigned i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
      struct d3d12_fsc_plan plan;

      d3d12_fsc_decide(cases[i].forced, cases[i].sample_count,
                       cases[i].rt_count, cases[i].has_dsv,
                       cases[i].depth_test, cases[i].coverage, &plan);
      if (plan.forced != cases[i].want_forced ||
          plan.no_attachment_samples != cases[i].want_no_attach ||
          plan.widen != cases[i].want_widen || plan.note[0] != '\0') {
         fprintf(stderr,
                 "FAIL: board pipeline state %s: forced=%u want %u, "
                 "no_attachment_samples=%u want %u, widen=%u want %u, "
                 "note=\"%s\"\n",
                 cases[i].name, plan.forced, cases[i].want_forced,
                 plan.no_attachment_samples, cases[i].want_no_attach,
                 (unsigned)plan.widen, (unsigned)cases[i].want_widen,
                 plan.note);
         fails++;
      }
   }
}

/* 4. 无附件采样数掩码：架构 10 是 0x1d，其余架构 0。 */
static void
case_no_attachment_counts(void)
{
   static const unsigned other_arch[] = { 0, 6, 7, 9, 11, 12, 13, 14,
                                          0xFFFFFFFFu };
   const unsigned mask = d3d12_fsc_no_attachment_sample_counts(D3D12_ARCH_V10);
   unsigned i;

   CHECK(mask == 0x1du);
   CHECK((mask & 0x1u) != 0);
   CHECK((mask & 0x4u) != 0);
   CHECK((mask & 0x8u) != 0);
   CHECK((mask & 0x10u) != 0);
   /* 2 采样不在这一组里：PanVK 在 v10 上不报 2 采样。 */
   CHECK((mask & 0x2u) == 0);
   for (i = 0; i < sizeof(other_arch) / sizeof(other_arch[0]); i++)
      CHECK(d3d12_fsc_no_attachment_sample_counts(other_arch[i]) == 0u);
}

int
main(void)
{
   case_order();
   case_exhaustive();
   case_board_pipelines();
   case_no_attachment_counts();

   printf("d3d12_fsc_rules_test: %s (%d checks failed)\n",
          fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
