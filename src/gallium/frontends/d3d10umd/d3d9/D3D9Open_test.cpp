/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Open_test.cpp --
 *    D3D9Open.h 纯逻辑的 PC 单测——接口版本档与 D3D9 入口
 *    两道门的判定组合。三组输入：
 *      1. 接口版本从 0x11000 到 0x2003 每一档都输入一遍（档位值取 shared/
 *         d3dukmdt.h 在区间内有定义的全部 33 个值；反汇编数到运行时
 *         试其中 17 档。
 *         接口档的开发板实收值未验证）。
 *      2. 进程名单的放行与拒绝：判定用 D3D10/11 同一份 EvaluateDeny（
 *         是拒绝名单，缺省放行；名单语法与次序的完整覆盖在 UmdPolicy_test.cpp
 *         第 2～10 节，这里只按 D3D9 入口的用法组合）。放行组传入 d3d9probe.exe
 *         不设名单、设旧 RK_UMD_ALLOW（放行条目被忽略）；拒绝组传入拒绝名单点名、
 *         `*`、旧名单 `!*` 与总开关。
 *      3. 档外的版本：比最低档老、比最高档新、0（结构体清零后的值）。
 *      4. 接口档关闭开关与 DriverVersion：开关取值逐个输入（恰好
 *         "1" 才开），DriverVersionFor 按开关两态 × 编译档两态组合。
 *    拒绝时不建设备是调用方的次序性质：OpenAdapter 先判定后分配适配器
 *    （D3D9Adapter.cpp），判定本身在本头文件。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同 UmdPolicy_test.cpp）。
 * 文档：D9-LOAD-OPEN
 */

#include "D3D9Open.h"
#include "UmdPolicy.h"

#include <stdio.h>
#include <string.h>

using namespace d3d10umd_d9open;

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

int
main(void)
{
   /* 1. 运行时会试的每一档（高到低）：shared/d3dukmdt.h 在
    *    [0x2003, 0x11000] 内有定义的 33 个值逐档输入一遍（0x5002 一值两名
    *    只列一次；_WIN7 与 _WDDM3_2_1 两端是 D3D9Adapter.cpp 的
    *    static_assert 对齐，这里不引 WDK 头）。 */
   {
      static const unsigned ladder[] = {
         0x11000u, /* D3D_UMD_INTERFACE_VERSION_WDDM3_2_1   */
         0x10000u, /* D3D_UMD_INTERFACE_VERSION_WDDM3_1_1   */
         0x0f000u, /* D3D_UMD_INTERFACE_VERSION_WDDM3_0_1   */
         0x0e000u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_9_1   */
         0x0d000u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_8_1   */
         0x0c001u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_7_2   */
         0x0c000u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_7_1   */
         0x0b003u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_6_4   */
         0x0b002u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_6_3   */
         0x0b001u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_6_2   */
         0x0b000u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_6_1   */
         0x0a002u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_5_3   */
         0x0a001u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_5_2   */
         0x0a000u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_5_1   */
         0x09001u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_4_2   */
         0x09000u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_4_1   */
         0x08001u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_3_2   */
         0x08000u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_3_1   */
         0x07001u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_2_2   */
         0x07000u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_2_1   */
         0x06003u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_1_4   */
         0x06002u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_1_3   */
         0x06001u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_1_2   */
         0x06000u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_1_1   */
         0x05002u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_0     */
         0x05001u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_0_M1_3 */
         0x05000u, /* D3D_UMD_INTERFACE_VERSION_WDDM2_0_M1  */
         0x04002u, /* D3D_UMD_INTERFACE_VERSION_WDDM1_3     */
         0x03004u, /* D3D_UMD_INTERFACE_VERSION_WIN8        */
         0x03003u, /* D3D_UMD_INTERFACE_VERSION_WIN8_RC     */
         0x03002u, /* D3D_UMD_INTERFACE_VERSION_WIN8_CP     */
         0x03001u, /* D3D_UMD_INTERFACE_VERSION_WIN8_M3     */
         0x02003u, /* D3D_UMD_INTERFACE_VERSION_WIN7        */
      };
      for (unsigned i = 0; i < sizeof(ladder) / sizeof(ladder[0]); ++i) {
         CHECK(AcceptsVersion(ladder[i]));
         /* 放行的进程 + 区间内的档 = 打开成立；第一档（0x11000）就该成立，
          * 运行时不用真的走完整个阶梯。 */
         CHECK(DecideOpen(true, ladder[i]).ok);
         CHECK(DecideOpen(true, ladder[i]).reject == OPEN_OK);
      }
      /* 两端恰好在档内：区间比较的边界。 */
      CHECK(AcceptsVersion(0x2003u));
      CHECK(AcceptsVersion(0x11000u));
   }

   /* 2. 档外的版本拒绝：比最低档老（VISTA 档 0x000C）、0（清零后的值）、
    *    比最高档新、边界外一格、全 1。运行时收到 E_FAIL 换低一档再试；
    *    已在最低档还拒时整个打开失败。 */
   {
      static const unsigned outside[] = {
         0x00000u, /* 结构体清零后的值 */
         0x0000cu, /* D3D_UMD_INTERFACE_VERSION_VISTA：比 WIN7 老，WIN7 档
                    * 之后的结构（如 D3DDDIARG_CREATEDEVICE.CommandBuffer）
                    * 老运行时给不了 */
         0x02002u, /* 边界外一格（低） */
         0x11001u, /* 边界外一格（高） */
         0x12000u, /* 假想的更新档：拒了运行时换 0x11000 再试 */
         0xffffffffu,
      };
      for (unsigned i = 0; i < sizeof(outside) / sizeof(outside[0]); ++i) {
         CHECK(!AcceptsVersion(outside[i]));
         CHECK(DecideOpen(true, outside[i]).reject == OPEN_REJECT_VERSION);
      }
   }

   /* 3. 拒绝名单的放行与拒绝（真实名单判定 EvaluateDeny + 两道门的组合），
    *    版本取运行时试的最高档。放行组：什么名单都没有（缺省放行）；回归 V16
    *    在 cmd 行设的 RK_UMD_ALLOW=d3d9probe.exe 是旧允许名单的放行条目，被忽略，照旧
    *    放行；拒绝名单里只有别的进程。拒绝组：拒绝名单点名、`*`、旧名单的
    *    `!*`、总开关，任何一种都到不了版本门。 */
   {
      using namespace d3d10umd_policy;
      DenyResult r;

      r = EvaluateDeny("d3d9probe.exe", NULL, NULL, NULL, NULL, false);
      CHECK(r.accept && r.reason == DENY_OK_DEFAULT && r.source == DENY_SRC_NONE);
      CHECK(DecideOpen(r.accept, 0x11000u).ok);
      CHECK(DecideOpen(r.accept, 0x11000u).reject == OPEN_OK);

      r = EvaluateDeny("d3d9probe.exe", NULL, NULL, "d3d9probe.exe", NULL, false);
      CHECK(r.accept && r.reason == DENY_OK_DEFAULT);
      CHECK(DecideOpen(r.accept, 0x11000u).ok);

      r = EvaluateDeny("d3d9probe.exe", "notepad.exe", NULL, NULL, NULL, false);
      CHECK(r.accept);
      CHECK(DecideOpen(r.accept, 0x11000u).ok);

      r = EvaluateDeny("d3d9probe.exe", "d3d9probe.exe", NULL, NULL, NULL, false);
      CHECK(!r.accept && r.reason == DENY_BY_NAME && r.source == DENY_SRC_ENV);
      CHECK(!DecideOpen(r.accept, 0x11000u).ok);
      CHECK(DecideOpen(r.accept, 0x11000u).reject == OPEN_REJECT_PROCESS);

      r = EvaluateDeny("d3d9probe.exe", NULL, "*", NULL, NULL, false);
      CHECK(!r.accept && r.reason == DENY_ALL && r.source == DENY_SRC_FILE);
      CHECK(DecideOpen(r.accept, 0x11000u).reject == OPEN_REJECT_PROCESS);

      r = EvaluateDeny("d3d9probe.exe", NULL, NULL, "!*", NULL, false);
      CHECK(!r.accept && r.reason == DENY_ALL && r.source == DENY_SRC_LEGACY_ENV);
      CHECK(DecideOpen(r.accept, 0x11000u).reject == OPEN_REJECT_PROCESS);

      r = EvaluateDeny("d3d9probe.exe", NULL, NULL, NULL, NULL, true);
      CHECK(!r.accept && r.reason == DENY_KILL_SWITCH);
      CHECK(DecideOpen(r.accept, 0x11000u).reject == OPEN_REJECT_PROCESS);
   }

   /* 4. 拒绝原因的日志词（调用方 REJECT 行写的就是它）。 */
   CHECK(strcmp(OpenRejectName(OPEN_OK), "ok") == 0);
   CHECK(strcmp(OpenRejectName(OPEN_REJECT_PROCESS), "process not allowed") == 0);
   CHECK(strcmp(OpenRejectName(OPEN_REJECT_VERSION), "version out of range") == 0);

   /* 5. 接口档关闭开关与 DriverVersion。开关取值照 D3D10/11 前端
    *    测试开关的口径（RK_UMD_FL11：字符串恰好 "1"）；DriverVersion 出参
    *    决定运行时对后续 DDI 用的结构布局。开发板实测运行时恒收 0x2003，
    *    开关两态的实收未验证。 */
   {
      /* 环境变量取值：恰为 "1" 才开；"0"、空串、"true"、" 1"、"11"、
       * NULL（未设 / 超长）都不算。 */
      CHECK(Win7SwitchOn("1"));
      CHECK(!Win7SwitchOn("0"));
      CHECK(!Win7SwitchOn(""));
      CHECK(!Win7SwitchOn("true"));
      CHECK(!Win7SwitchOn(" 1"));
      CHECK(!Win7SwitchOn("11"));
      CHECK(!Win7SwitchOn("1 "));
      CHECK(!Win7SwitchOn(NULL));

      /* DriverVersion：开关开退回 Win7 档（0x2003），不设报编译档
       * （0x4002 = WDDM1_3）。按 Win7 档编译（旧档验证口径，
       * compiled_version = 0x2003）时没有可退的新档，开关两态都恒 0x2003。 */
      CHECK(DriverVersionFor(true, VERSION_COMPILED) == 0x2003u);
      CHECK(DriverVersionFor(false, VERSION_COMPILED) == 0x4002u);
      CHECK(DriverVersionFor(true, 0x2003u) == 0x2003u);
      CHECK(DriverVersionFor(false, 0x2003u) == 0x2003u);
      /* 编译档写成低于下限的值（防御：不该发生）也落回 Win7 档。 */
      CHECK(DriverVersionFor(false, 0u) == 0x2003u);
      /* 写死值自查（对 SDK 宏的 static_assert 在 D3D9Adapter.cpp）。 */
      CHECK(VERSION_MIN == 0x2003u);
      CHECK(VERSION_COMPILED == 0x4002u);
      CHECK(VERSION_MAX == 0x11000u);
   }

   if (g_failures) {
      fprintf(stderr, "D3D9Open_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("D3D9Open_test: all passed\n");
   return 0;
}
