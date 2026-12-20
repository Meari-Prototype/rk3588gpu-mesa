/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 图形管线状态的强制采样数与无附件采样数的取法（模块文档
 * rk3588gpu-win/docs/d3d12/loading/feature-level-11-1/）。
 *
 * 输入是建管线状态时已经定下的几项事实：光栅化描述的 ForcedSampleCount、采样描述
 * 的 Count、非空颜色渲染目标的个数、有没有深度模板附件、深度或模板测试开没开、片元
 * 段自己写不写覆盖。输出是一条计划（struct d3d12_fsc_plan）：交给后端的强制采样数、
 * 无附件渲染的光栅化采样数、片元段的覆盖掩码要不要加宽，以及规范未定义组合的说明。
 * 本头只比较数值：不读环境变量、不调 PanVK、不建设备、不写日志；单测直接 include
 * 本文件，逐组合核对。
 *
 * D3D12 的强制采样数与渲染目标的采样数无关（与目标无关的光栅化），Vulkan 没有对应
 * 字段：有附件的管线经后端私有接口把取值送进 Mali 帧缓冲描述符的三档（pan_desc.c 的
 * force_samples）与片元的覆盖掩码；没有任何附件（只绑可读写资源）时走 Vulkan 的无
 * 附件渲染，光栅化采样数必须等于管线定下的采样数，上限由
 * d3d12_fsc_no_attachment_sample_counts 给出。依据：D3D11 功能规范 3.5.6.2 与
 * 3.5.6.4（有渲染目标时强制采样数大于 1 要单采样目标；只绑可读写资源时光栅化采样数
 * 取强制采样数，0 与 1 相同），[参考: ext-src\d3d11-functional-spec\
 * D3D11_3_FunctionalSpec.htm:1219-1273]。
 *
 * 文档：D12-LOAD-FL111
 */

#ifndef D3D12_FSC_RULES_H
#define D3D12_FSC_RULES_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "d3d12_arch.h"

/* 说明串的上限。最长的一句写出强制采样数与 SampleDesc.Count，约 90 个字符。 */
#define D3D12_FSC_NOTE_MAX 128u

/* 一条图形管线状态的强制采样数计划。取值 0 的管线状态四个字段与没有这项时相同
 * （无附件采样数 0、不加宽、没有说明）。 */
struct d3d12_fsc_plan {
   /* 交给后端表的强制采样数（0、1、4、8、16）。0 表示不强制：取值不合法、无附件
    * 渲染、或强制采样数与多重采样目标同用的规范未定义组合都按 0。 */
   unsigned forced;
   /* 无附件渲染的光栅化采样数（1、4、8、16），只在这个管线状态没有非空颜色渲染
    * 目标也没有深度模板附件时非 0；有附件时为 0，光栅化采样数取 SampleDesc.Count。 */
   unsigned no_attachment_samples;
   /* 片元段的覆盖掩码要不要加宽到全部采样（写单采样渲染目标时硬件只看第 0 号
    * 采样位）。只在有附件、强制采样数大于 1、有颜色渲染目标且片元段不自己写覆盖
    * 时为真。 */
   bool widen;
   /* 规范未定义组合的说明；空串表示这条管线状态没有未定义组合。 */
   char note[D3D12_FSC_NOTE_MAX];
};

/* 无附件渲染可用的光栅化采样数掩码，按架构取值；每一位与 VkSampleCountFlags 相同
 * （本头不引 Vulkan 头）。
 *
 * 架构 10 是 0x1d：PanVK 在 G610 上报的 framebufferNoAttachmentsSampleCounts，只置
 * 1、4、8、16 四位，2 号位不置（PanVK 在 v10 上也不报 2 采样）。其余架构没有实测值，
 * 返回 0：调用方按格式能力的回答判（与本项接入之前相同），1082 的回答也按 0 报并写
 * 原因。8 与 16 两档能否用由开发板的实测决定，不用猜的值报给运行时。 */
static inline unsigned
d3d12_fsc_no_attachment_sample_counts(unsigned arch)
{
   switch (arch) {
   case D3D12_ARCH_V10:
      return 0x1du;
   default:
      return 0u;
   }
}

/* 按下面五条定下一条图形管线状态的计划。out 由本函数整份填好。次序与判据：
 *
 *   1. 取值：forced 不是 0、1、4、8、16 时按 0（光栅化状态的翻译已把不合法的取值
 *      退回 0 并写一行原因，这里不重复）。
 *   2. 没有颜色渲染目标也没有深度模板附件：无附件渲染，光栅化采样数取
 *      max(forced, sample_count)，0 与 1 按 1；forced 与 widen 为 0。
 *   3. 有附件、forced 大于 1 而 sample_count 也大于 1：规范未定义（大于 1 的强制
 *      采样数要求单采样渲染目标），forced 按 0，说明写出两个取值。
 *   4. 有附件、forced 大于 0 而绑了深度模板附件或开着深度、模板测试：规范未定义，
 *      照画，forced 照给，说明写出取值。照画时片元段仍按取值加宽（编译入口按取值
 *      大于 1 与颜色渲染目标个数决定加宽，计划与缓存键的一位必须与编出的二进制
 *      一致），所以这一条同样给 widen。
 *   5. 有附件、其余情况：forced 照给；forced 大于 1、有颜色渲染目标、片元段不自己
 *      写覆盖（SV_Coverage）时加宽覆盖掩码。
 *
 * 第 3 条与第 4 条同时成立时按第 3 条（先判多重采样目标）。rt_count 是非空颜色渲染
 * 目标的个数，空附件的槽不计。 */
static inline void
d3d12_fsc_decide(unsigned forced, unsigned sample_count, unsigned rt_count,
                 bool has_dsv, bool depth_or_stencil_enable,
                 bool ps_writes_coverage, struct d3d12_fsc_plan *out)
{
   unsigned samples;

   memset(out, 0, sizeof(*out));
   switch (forced) {
   case 0:
   case 1:
   case 4:
   case 8:
   case 16:
      break;
   default:
      forced = 0;
      break;
   }

   /* 无附件渲染：光栅化采样数取两个取值里大的那个，0 与 1 按 1。 */
   if (rt_count == 0 && !has_dsv) {
      samples = forced > sample_count ? forced : sample_count;
      out->no_attachment_samples = samples > 1 ? samples : 1;
      return;
   }

   /* 大于 1 的强制采样数配多重采样渲染目标：规范未定义，按 0 处理。 */
   if (forced > 1 && sample_count > 1) {
      snprintf(out->note, sizeof(out->note),
               "ForcedSampleCount=%u with SampleDesc.Count=%u is undefined, "
               "ForcedSampleCount ignored",
               forced, sample_count);
      return;
   }

   /* 强制采样数配深度模板：规范未定义，照画。深度测试在管线没有深度模板附件时
    * 也算这一条（D3D12 允许画到空的深度附件）。照画时片元段仍按取值加宽，加宽的
    * 规则与下一条相同：编译入口按取值大于 1 与颜色渲染目标个数决定加宽，缓存键的
    * 一位因此也要与编出的二进制一致。 */
   if (forced > 0 && (has_dsv || depth_or_stencil_enable)) {
      out->forced = forced;
      out->widen = forced > 1 && rt_count > 0 && !ps_writes_coverage;
      snprintf(out->note, sizeof(out->note),
               "ForcedSampleCount=%u with a depth-stencil view or depth/stencil "
               "test is undefined, drawing anyway",
               forced);
      return;
   }

   out->forced = forced;
   out->widen = forced > 1 && rt_count > 0 && !ps_writes_coverage;
}

#endif /* D3D12_FSC_RULES_H */
