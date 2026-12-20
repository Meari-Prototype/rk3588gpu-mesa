/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * D3D9Unfilled.h 的主机单测：三种填充模式下坐标环绕几何着色器看到的图元。
 *
 * 输入取 SDK 的全部取值：D3DPRIMITIVETYPE 的 1～6 与 D3DFILLMODE 的 1～3
 * [SDK: shared/d3d9types.h]；另输入 0 与枚举外的值各一个（运行时不会交来，规则对它们
 * 回 0 或按三角形以外处理）。
 * 文档：D9-DEV-STATE
 */
#include "D3D9Unfilled.h"

#include <stdio.h>

static int failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++failures; \
      } \
   } while (0)

int
main(void)
{
   using namespace d3d10umd_d9unfilled;

   static const unsigned fills[] = {FILL_POINT, FILL_WIREFRAME, FILL_SOLID};

   for (unsigned f = 0; f < sizeof(fills) / sizeof(fills[0]); ++f) {
      const unsigned fill = fills[f];

      /* 点与线不受填充模式影响 */
      CHECK(WrapPrimVertices(PRIM_POINTLIST, fill) == 1);
      CHECK(WrapPrimVertices(PRIM_LINELIST, fill) == 2);
      CHECK(WrapPrimVertices(PRIM_LINESTRIP, fill) == 2);

      /* 三角形：点填充只剩顶点，线框与实心都按三角形 */
      const unsigned tri = fill == FILL_POINT ? 1u : 3u;
      CHECK(WrapPrimVertices(PRIM_TRIANGLELIST, fill) == tri);
      CHECK(WrapPrimVertices(PRIM_TRIANGLESTRIP, fill) == tri);
      CHECK(WrapPrimVertices(PRIM_TRIANGLEFAN, fill) == tri);
   }

   /* 枚举外的拓扑 */
   CHECK(WrapPrimVertices(0, FILL_SOLID) == 0);
   CHECK(WrapPrimVertices(7, FILL_WIREFRAME) == 0);

   /* 枚举外的填充模式按非点填充处理（前端在设状态时已拒绝这类值，
    * D3D9StateConvert.h 的 FillModeValid） */
   CHECK(WrapPrimVertices(PRIM_TRIANGLELIST, 0) == 3);
   CHECK(WrapPrimVertices(PRIM_TRIANGLELIST, 4) == 3);

   if (failures) {
      fprintf(stderr, "D3D9Unfilled_test: %d failure(s)\n", failures);
      return 1;
   }
   puts("D3D9Unfilled_test: ok");
   return 0;
}
