/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * PresentKitScreen_test.cpp --
 *    PresentKitScreen.h 纯逻辑的 PC 单测（认 panfrost 屏的厂商
 *    串比对）。输入全是各屏 get_device_vendor() 的原值：Mali 屏取自开发板日志，
 *    软件屏取自已编译的驱动源码。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host，同
 *    RotateIdentity_test.cpp，原因见那里的注释）。
 * 文档：D3D-PRES-BLT
 */

#include "PresentKitScreen.h"

#include <stdio.h>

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
   /* 1. panfrost 屏：开发板日志的原文是 `screen vendor Arm is not panfrost`
    *    （开发板实测），即这个屏报的是 "Arm"；panfrost_get_device_vendor
    *    也固定回它（src/gallium/drivers/panfrost/pan_screen.c）。这是开发板原值，
    *    判通过。 */
   CHECK(ScreenVendorIsPanfrost("Arm"));

   /* 2. 软件屏：llvmpipe 与 softpipe 的 get_device_vendor 都指向 get_vendor，
    *    两个驱动各自回的原文都是 "mesa"
    *    （src/gallium/drivers/llvmpipe/lp_screen.c 与
    *    src/gallium/drivers/softpipe/sp_screen.c）。软件档
    *    （RK_D3D10_SW=1）的屏就是这两个之一，判不通过，不建拷贝程序。 */
   CHECK(!ScreenVendorIsPanfrost("Mesa"));

   /* 3. 空指针：调用点没取到厂商串（屏是空指针、或屏没有这个函数），判不通过。 */
   CHECK(!ScreenVendorIsPanfrost(NULL));

   /* 4. 边界值：旧的错误比法用的驱动名 "panfrost" 不是厂商串，判不通过；
    *    比较区分大小写，"ARM" / "arm" 不是 panfrost 的原值，判不通过；
    *    空串与带空白的串不是任何驱动的原值，判不通过。 */
   CHECK(!ScreenVendorIsPanfrost("panfrost"));
   CHECK(!ScreenVendorIsPanfrost("ARM"));
   CHECK(!ScreenVendorIsPanfrost("arm"));
   CHECK(!ScreenVendorIsPanfrost(""));
   CHECK(!ScreenVendorIsPanfrost("Arm "));
   CHECK(!ScreenVendorIsPanfrost(" Arm"));

   /* 5. 交帧前对拷贝程序的处理（PresentKitStepFor）。上下文句柄取开发板实测的形态：
    *    运行时上下文 HANDLE 是指针大小的非零值，组重建后换成另一个值；这里用两个
    *    不同的非零值代表重建前后。 */
   {
      int ctx_a = 0, ctx_b = 0;
      const void *a = &ctx_a;
      const void *b = &ctx_b;

      CHECK(PresentKitStepFor(0, false, NULL, a) == PRESENT_KIT_STEP_BUILD);
      CHECK(PresentKitStepFor(1, false, a, a) == PRESENT_KIT_STEP_USE);
      CHECK(PresentKitStepFor(1, false, a, b) == PRESENT_KIT_STEP_REREGISTER);
      CHECK(PresentKitStepFor(1, false, NULL, a) == PRESENT_KIT_STEP_REREGISTER);
      /* 失败过（本设备或本进程）：不再建也不再登记 */
      CHECK(PresentKitStepFor(2, false, a, a) == PRESENT_KIT_STEP_NONE);
      CHECK(PresentKitStepFor(0, true, NULL, a) == PRESENT_KIT_STEP_NONE);
      CHECK(PresentKitStepFor(1, true, a, a) == PRESENT_KIT_STEP_NONE);
      /* 取不到交帧上下文（纯软件构建）：不用 */
      CHECK(PresentKitStepFor(0, false, NULL, NULL) == PRESENT_KIT_STEP_NONE);
      CHECK(PresentKitStepFor(1, false, a, NULL) == PRESENT_KIT_STEP_NONE);
      /* 未定义的状态值按"已建"处理，只看上下文 */
      CHECK(PresentKitStepFor(3, false, a, a) == PRESENT_KIT_STEP_USE);
   }

   if (g_failures) {
      fprintf(stderr, "PresentKitScreen_test: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("PresentKitScreen_test: OK\n");
   return 0;
}
