/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * GammaCaps_test.cpp --
 *    `GammaCaps.h`（DXGI Gamma 能力的纯逻辑）的 PC 单测。
 *
 *    1. `_GetGammaCaps` 报 DXGI_1 斜坡的能力：支持缩放与偏移、换算范围
 *       0.0～1.0、控制点数 1025 [SDK: shared/dxgitype.h 的 DXGI_GAMMA_CONTROL_CAPABILITIES]。
 *    2. 位置表首点 0.0、末点 1.0、逐点严格递增，第 i 点是 i/1024。
 *    3. 位置表的容量按 SDK 结构 `DXGI_GAMMA_CONTROL_CAPABILITIES` 的
 *       `ControlPointPositions` 项数给一遍（`sizeof` 相除，同 `DxgiFns.cpp`）；
 *       少一项时一项都不写。
 *
 *    这里的结构是驱动写给系统的输出，系统不往里送值，因此没有开发板取值可传入；
 *    唯一的外部约束是 SDK 数组的 1025 项容量，用例 3 按它原样核对。Windows 下
 *    直接取 SDK 结构的数组；非 Windows 没有该头，按 1025 项字面量建数组。
 *
 *    构建：src/gallium/frontends/d3d10umd/hosttest/meson.build（仅 x64 host）。
 * 文档：DSP-CLR-RAMP
 */

#include "GammaCaps.h"

#include <stdio.h>

#if defined(_WIN32)
#  if !defined(WIN32_LEAN_AND_MEAN)
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <dxgitype.h>
#endif

static int g_failures;

#define CHECK(cond) \
   do { \
      if (!(cond)) { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
         ++g_failures; \
      } \
   } while (0)

/* 能力字段：与 DXGI_GAMMA_CONTROL_CAPABILITIES 的前四项逐项核对。 */
static void
test_caps_values(void)
{
   CHECK(d3d10umd_gamma::NUM_CONTROL_POINTS == 1025);
   CHECK(d3d10umd_gamma::POSITION_INTERVALS == 1024);

   const d3d10umd_gamma::Caps caps = d3d10umd_gamma::GetCaps();

   CHECK(caps.scale_and_offset_supported);
   CHECK(caps.min_converted_value == 0.0f);
   CHECK(caps.max_converted_value == 1.0f);
   CHECK(caps.num_control_points == 1025);
   CHECK(caps.min_converted_value < caps.max_converted_value);
}

/* 位置表：容量与 SDK 的 ControlPointPositions[1025] 一致。 */
static void
test_positions(void)
{
#if defined(_WIN32)
   DXGI_GAMMA_CONTROL_CAPABILITIES caps;
   float *positions = caps.ControlPointPositions;
   const unsigned capacity =
      (unsigned)(sizeof(caps.ControlPointPositions) /
                 sizeof(caps.ControlPointPositions[0]));
#else
   float positions[1025];
   const unsigned capacity =
      (unsigned)(sizeof(positions) / sizeof(positions[0]));
#endif

   CHECK(capacity == d3d10umd_gamma::NUM_CONTROL_POINTS);

   for (unsigned i = 0; i < capacity; ++i)
      positions[i] = -1.0f;

   const unsigned n = d3d10umd_gamma::FillControlPointPositions(positions, capacity);

   CHECK(n == d3d10umd_gamma::NUM_CONTROL_POINTS);
   CHECK(positions[0] == 0.0f);
   CHECK(positions[capacity - 1] == 1.0f);
   CHECK(positions[0] == d3d10umd_gamma::MIN_CONVERTED_VALUE);
   CHECK(positions[capacity - 1] == d3d10umd_gamma::MAX_CONVERTED_VALUE);

   /* 逐点是 i/1024；0.25、0.5、0.75 处的值在 float 里精确。 */
   for (unsigned i = 0; i < capacity; ++i) {
      CHECK(positions[i] == (float)i / 1024.0f);
      CHECK(positions[i] == d3d10umd_gamma::ControlPointPosition(i));
   }
   CHECK(positions[256] == 0.25f);
   CHECK(positions[512] == 0.5f);
   CHECK(positions[768] == 0.75f);

   /* 严格单调递增，没有相邻两点相等或倒退。 */
   for (unsigned i = 1; i < capacity; ++i)
      CHECK(positions[i - 1] < positions[i]);
}

/* 容量不够时一项也不写；空指针同样。 */
static void
test_capacity(void)
{
   float small[d3d10umd_gamma::NUM_CONTROL_POINTS - 1];
   const unsigned capacity =
      (unsigned)(sizeof(small) / sizeof(small[0]));

   for (unsigned i = 0; i < capacity; ++i)
      small[i] = -1.0f;

   CHECK(d3d10umd_gamma::FillControlPointPositions(small, capacity) == 0);
   for (unsigned i = 0; i < capacity; ++i)
      CHECK(small[i] == -1.0f);

   CHECK(d3d10umd_gamma::FillControlPointPositions(nullptr, d3d10umd_gamma::NUM_CONTROL_POINTS) == 0);
}

int
main(void)
{
   test_caps_values();
   test_positions();
   test_capacity();

   if (g_failures) {
      fprintf(stderr, "d3d10umd_gamma_caps: %d failure(s)\n", g_failures);
      return 1;
   }
   printf("d3d10umd_gamma_caps: all passed\n");
   return 0;
}
