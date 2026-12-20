/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * GammaCaps.h --
 *    DXGI Gamma 能力的纯逻辑，即 `_GetGammaCaps` 报出去的那几个数。
 *
 *    不依赖 WDK、D3D10 头与 gallium：`DxgiFns.cpp` 把这里的结果抄进
 *    `DXGI_GAMMA_CONTROL_CAPABILITIES`，单测（`GammaCaps_test.cpp`）直接 #include
 *    本头核对点数、首末位置与单调性。写法同同目录的 `RotateIdentity.h`。
 *
 *    报的是 `DXGI_1` 斜坡的能力：曲线带 `Scale` 与 `Offset`，有 1025 个控制点，
 *    横坐标 i/1024 覆盖 [0, 1]。内核把 `DXGI_1` 换成 1024 项 10 位表：相邻两个
 *    控制点之间的一段对应表里的一项，所以 1025 个点正好是 1024 段的两端。
 *    [SDK: shared/dxgitype.h（`ControlPointPositions` 的容量就是 1025）]
 * 文档：DSP-CLR-RAMP
 */

#ifndef D3D10UMD_GAMMA_CAPS_H
#define D3D10UMD_GAMMA_CAPS_H

namespace d3d10umd_gamma {

/* 控制点数：`DXGI_1` 的曲线是 1025 个点，含 0 与 1 两个端点。 */
static const unsigned NUM_CONTROL_POINTS = 1025;

/* 位置的分母是区间数 1024，不是点数，末点才正好落在 1.0 上。 */
static const unsigned POSITION_INTERVALS = NUM_CONTROL_POINTS - 1;

/* `DXGI_1` 斜坡带 `Scale` 与 `Offset`，内核换算时先作用在输入上再查曲线，
 * 所以报支持。 */
static const bool SCALE_AND_OFFSET_SUPPORTED = true;

/* 换算后的取值范围 [0, 1]，对应 10 位表项的满量程。 */
static const float MIN_CONVERTED_VALUE = 0.0f;
static const float MAX_CONVERTED_VALUE = 1.0f;

/* 控制点 i 的横坐标：i / 1024。 */
inline float
ControlPointPosition(unsigned i)
{
   return (float)i / (float)POSITION_INTERVALS;
}

/* 能力里与点数、范围有关的四个字段。 */
struct Caps {
   bool scale_and_offset_supported;
   float min_converted_value;
   float max_converted_value;
   unsigned num_control_points;
};

inline Caps
GetCaps()
{
   Caps caps;

   caps.scale_and_offset_supported = SCALE_AND_OFFSET_SUPPORTED;
   caps.min_converted_value = MIN_CONVERTED_VALUE;
   caps.max_converted_value = MAX_CONVERTED_VALUE;
   caps.num_control_points = NUM_CONTROL_POINTS;

   return caps;
}

/* 填位置表，返回写入的点数。positions 至少要能放 NUM_CONTROL_POINTS 项；
 * 容量不够时一项也不写、返回 0——系统的数组固定 1025 项，这个检查挡住将来
 * 点数改大之后的越界写。 */
inline unsigned
FillControlPointPositions(float *positions, unsigned capacity)
{
   if (positions == nullptr || capacity < NUM_CONTROL_POINTS)
      return 0;

   for (unsigned i = 0; i < NUM_CONTROL_POINTS; ++i)
      positions[i] = ControlPointPosition(i);

   return NUM_CONTROL_POINTS;
}

} /* namespace d3d10umd_gamma */

#endif /* D3D10UMD_GAMMA_CAPS_H */
