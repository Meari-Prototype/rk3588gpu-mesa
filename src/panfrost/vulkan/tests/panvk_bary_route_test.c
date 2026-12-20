/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 重心坐标与按顶点输入的绘制选路（panvk_bary_route.h）的离线单测：按四个标志的
 * 组合核对返回值。标志取自绘制一侧的真实取值：片元段读不读这两类输入取自片元
 * 着色器上存的两项，应用几何着色器与细分取自绑定的着色器，多边形模式取自动态
 * 状态（非 FILL 时规范说重心坐标未定义）。
 */
// 文档：VK-CMD-GFX

#include <stdio.h>

#include "panvk_bary_route.h"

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

int
main(void)
{
   /* 用例 1：片元段不读这两类输入，其余组合任意（应用几何着色器、细分、多边形
    * 模式）。这次绘制与没有这项能力时相同。 */
   for (unsigned bits = 0; bits < 8; bits++) {
      const bool app_gs = (bits & 1) != 0;
      const bool tess = (bits & 2) != 0;
      const bool non_fill = (bits & 4) != 0;

      CHECK(panvk_bary_route(false, app_gs, tess, non_fill) == PANVK_BARY_NONE,
            "route(false, app_gs=%d, tess=%d, polygon_mode_non_fill=%d) is not "
            "NONE", app_gs, tess, non_fill);
   }

   /* 用例 2：片元段读，无几何、无细分：绑内部直通几何着色器。 */
   CHECK(panvk_bary_route(true, false, false, false) ==
            PANVK_BARY_PASSTHROUGH,
         "route(reads, no app GS, no tess) is not PASSTHROUGH");

   /* 用例 3：片元段读，有应用几何着色器（有无细分）：用它的 rast（编译时已带两
    * 项选项），绘制时不换绑。 */
   CHECK(panvk_bary_route(true, true, false, false) == PANVK_BARY_APP_GS,
         "route(reads, app GS, no tess) is not APP_GS");
   CHECK(panvk_bary_route(true, true, true, false) == PANVK_BARY_APP_GS,
         "route(reads, app GS, tess) is not APP_GS");

   /* 用例 4：片元段读，有细分、无几何：细分链之后绑内部直通几何着色器。 */
   CHECK(panvk_bary_route(true, false, true, false) == PANVK_BARY_TES,
         "route(reads, no app GS, tess) is not TES");

   /* 用例 5：片元段读，多边形模式不是 FILL：规范说重心坐标未定义，照多边形模式
    * 原有的走法，本函数只把这一情形报出来。四种组合都返回 POLYGON_MODE。 */
   for (unsigned bits = 0; bits < 4; bits++) {
      const bool app_gs = (bits & 1) != 0;
      const bool tess = (bits & 2) != 0;

      CHECK(panvk_bary_route(true, app_gs, tess, true) ==
               PANVK_BARY_POLYGON_MODE,
            "route(reads, app_gs=%d, tess=%d, polygon_mode_non_fill) is not "
            "POLYGON_MODE", app_gs, tess);
   }

   printf("RESULT %s (%d failure(s))\n", failures ? "fail" : "pass", failures);

   return failures ? 1 : 0;
}
