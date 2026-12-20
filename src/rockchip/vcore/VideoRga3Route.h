/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * VideoRga3Route.h -- 视频处理器的状态换成 RGA3 分流判定用的中立描述。
 *
 * 分流判定（vcore_rga3_route.h）只认与 D3D 无关的中立描述。本头把
 * VideoProcessorState.h 的类型换成那份描述的各个项：颜色空间换成库的
 * enum rga3_cs，四路输入状态的四项滤镜换成滤镜位，两侧颜色空间换成"要
 * GPU 换传输特性"与"两侧有效原色不同"两个标志，alpha 填充的判定结果换成
 * 模式、流号与"背景 alpha 为 1"。
 *
 * 只包含 VideoProcessorState.h 与 vcore_rga3_route.h；执行层与 D3D9 一侧
 * 都用这一份换算，不各写一份。
 */
// 文档：VID-D11V-RGA
#pragma once

#include <stdint.h>

#include "VideoProcessorState.h"
#include "vcore_rga3_route.h"

namespace d3d10umd_vidvp {

/* 一侧的颜色空间换成库的 enum rga3_cs；换不成时回 VCORE_RGA3_CS_NONE。
 * 矩阵与范围决定 YUV 一侧，RGB 一侧只看范围：
 *   - BT.601（vl 的 SMPTE170M）与 BT.709 的有限、全幅各一档；
 *   - BT.2020 的有限、全幅各一档；
 *   - RGB 的全幅、有限各一档。
 * 库不把 BT.709 全幅与 BT.2020 全幅当可用，这里照枚举换出来，由库的核对
 * 拒绝（原因 csc-mode）；表外的矩阵（BT.470BG）、未定的范围、无效的颜色
 * 空间都换不成。 */
static inline uint32_t
VcoreRga3CsOf(const VlColorSpace &cs)
{
   if (!cs.valid)
      return VCORE_RGA3_CS_NONE;

   if (cs.matrix == kVlMatrixRgb) {
      if (cs.range == kVlRangeFull)
         return RGA3_CS_RGB_FULL;
      if (cs.range == kVlRangeReduced)
         return RGA3_CS_RGB_LIMITED;
      return VCORE_RGA3_CS_NONE;
   }

   if (cs.range == kVlRangeReduced) {
      switch (cs.matrix) {
      case kVlMatrixSmpte170m: return RGA3_CS_601_LIMITED;
      case kVlMatrixBt709:     return RGA3_CS_709_LIMITED;
      case kVlMatrixBt2020Ncl: return RGA3_CS_2020_LIMITED;
      default:                 return VCORE_RGA3_CS_NONE;
      }
   }
   if (cs.range == kVlRangeFull) {
      switch (cs.matrix) {
      case kVlMatrixSmpte170m: return RGA3_CS_601_FULL;
      case kVlMatrixBt709:     return RGA3_CS_709_FULL;
      case kVlMatrixBt2020Ncl: return RGA3_CS_2020_FULL;
      default:                 return VCORE_RGA3_CS_NONE;
      }
   }
   return VCORE_RGA3_CS_NONE;
}

/* 一路输入里要 GPU 做的滤镜：亮度、对比度、色调、饱和度四项中，有启用且
 * 取值不是该滤镜范围的缺省值时置位。不报的四项与未启用的项不起作用。 */
static inline uint32_t
VcoreRga3FilterFlags(const StreamState &s)
{
   uint32_t flags = 0u;

   for (uint32_t i = 0; i < 4u; i++) {
      if (s.filters[i].enable &&
          s.filters[i].level != GetFilterRange(i).def)
         flags |= 1u << i;
   }
   return flags;
}

/* 两侧要不要由 GPU 换传输特性：两侧都由 2.0 版色彩空间给出（tone）且传输
 * 特性不同。一侧是 11.1 版时绘制只换算矩阵与范围，不做传输特性的换算，与
 * ToneConversionNeeded 同一口径。 */
static inline uint32_t
VcoreRga3TransferDiffers(const VlColorSpace &in, const VlColorSpace &out)
{
   return in.tone && out.tone && in.transfer != out.transfer ? 1u : 0u;
}

/* 两侧的有效原色是否不同：BT.601（SMPTE170M）与 BT.709 视为相同。同样
 * 只在两侧都是 2.0 版（tone）时需要 GPU 换算。 */
static inline uint32_t
VcoreRga3PrimariesDiffer(const VlColorSpace &in, const VlColorSpace &out)
{
   if (!in.tone || !out.tone)
      return 0u;
   return EffectivePrimaries(in.primaries) !=
                  EffectivePrimaries(out.primaries)
             ? 1u
             : 0u;
}

/* alpha 填充的判定结果换成中立的三个项。`background_alpha_one` 只在
 * BACKGROUND 模式上有意义：背景 alpha 为 1 时输出可以不透明，其余写法由
 * 分流判定拒绝。 */
static inline void
VcoreRga3AlphaOf(const AlphaPlan &plan, uint32_t *alpha_fill,
                 uint32_t *alpha_stream, uint32_t *background_alpha_one)
{
   *alpha_fill = plan.mode;
   *alpha_stream = plan.stream_index;
   *background_alpha_one =
      plan.mode == kAlphaFillBackground && !(plan.alpha >= 1.0f) ? 0u : 1u;
}

} /* namespace d3d10umd_vidvp */
