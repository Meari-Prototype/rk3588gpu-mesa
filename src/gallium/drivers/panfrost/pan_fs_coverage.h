/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 强制采样数大于 1 且绑了渲染目标时，片元着色器写渲染目标用的覆盖掩码。
 *
 * 帧缓冲描述符这时 `sample_count` 为 1、`sample_pattern` 为 N 采样图样（`pan_desc.c`
 * 的强制采样数大于 1 一档）：光栅化按 N 个采样点算覆盖，渲染目标却只有一个采样。
 * 硬件写单采样目标时只看覆盖掩码的第 0 号采样位，第 0 号采样没有被覆盖的像素即使
 * 别的采样被覆盖也不写入。D3D 的要求是任一采样被覆盖就写这个像素。
 *
 * 判定是纯函数：强制采样数大于 1 且至少绑了一个颜色渲染目标。
 * 为真时编译的片元变体把送进 BLEND / ZS_EMIT 的覆盖掩码替换为"非零则全 1"，第 0 号
 * 采样位因此一定置上；片元着色器读 `SV_Coverage` 用的是另一个寄存器（`r61`），
 * 读到的值不变。为假时编译的变体与没有这套机制时逐条相同。
 */
// 文档：D11-F111-TIR

#ifndef PAN_FS_COVERAGE_H
#define PAN_FS_COVERAGE_H

#include <stdbool.h>
#include <stdint.h>

/* 输入：
 *  - force_samples：光栅状态上记的强制采样数（`panfrost_context::rasterizer_force_samples`，
 *    0 表示不强制；入口只收 0、1、4、8、16）；
 *  - color_attachment_bound：这次绘制绑了颜色渲染目标没有（`panfrost_context::fb_rt_mask`
 *    非零）。只绑可读写资源、不绑渲染目标时帧缓冲的采样数是 1，片元着色器写的是
 *    可读写资源，不经过渲染目标的覆盖掩码，不需要加宽。
 *
 * 只有"大于 1 且有颜色渲染目标"返回真；其余组合返回假，命令流逐条不变。 */
static inline bool
pan_fs_force_any_sample_coverage(unsigned force_samples,
                                 bool color_attachment_bound)
{
   return force_samples > 1 && color_attachment_bound;
}

/* 绘制描述符（DCD_FLAGS_1）的 sample_mask，即应用的 SampleMask 进命令流的取法。
 *  - 不强制采样数（force_samples 为 0）：多重采样光栅状态取 SampleMask，否则全 1
 *    （上游的写法）。
 *  - 强制采样数下 SampleMask 只与输出（渲染目标）的采样有关：有输出采样在
 *    SampleMask 里时才调用像素着色器 [参考:
 *    D3D11.3 功能规范
 *    "Shader invocation happens for a candidate pixel if any of the output sample
 *    locations is in the SampleMask Rasterizer State."]；
 *    - 取值 1：渲染目标可以是任意采样数，光栅化用单采样图样，覆盖按渲染目标的采样
 *      逐位给出，SampleMask 逐位作用在输出采样上 [推断：本机没有 Mali 在
 *      force_samples 为 1、渲染目标多采样时覆盖位与采样对应关系的文档，按
 *      pan_desc.c 的取法与 D3D 的语义推出，开发板判据核对 4 倍目标、SampleMask
 *      0x1 时只写 0 号采样]；
 *    - 取值大于 1：渲染目标只能是单采样（同一节 1226 行），唯一的输出采样是 0 号，
 *      0 号位在 SampleMask 里时整个光栅化图样都参与，否则不调用；
 *  - 只绑 UAV（没有颜色渲染目标）时 SampleMask 不影响光栅化（同一文件 1271 行
 *    "The SampleMask Rasterizer State does not affect rasterization behavior at all
 *    here."），取全 1。 */
static inline uint16_t
pan_fs_dcd_sample_mask(bool multisample, unsigned force_samples,
                       bool color_attachment_bound, uint16_t sample_mask)
{
   if (force_samples == 0)
      return multisample ? sample_mask : 0xFFFF;

   if (!color_attachment_bound)
      return 0xFFFF;

   if (force_samples == 1)
      return sample_mask;

   return (sample_mask & 1) ? 0xFFFF : 0;
}

#endif /* PAN_FS_COVERAGE_H */
