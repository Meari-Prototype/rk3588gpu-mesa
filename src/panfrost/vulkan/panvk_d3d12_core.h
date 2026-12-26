/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/* 文档：D12-PVK-API
 *
 * 内部接口头 panvk_d3d12.h 里 PanVK 核心也要用的两块，单独成头：
 *
 *   块                         文档号          核心里的使用方
 *   间接执行的补丁表与描述     D12-X12-ISTAT   csf/panvk_istat.h（经 csf/panvk_cmd_buffer.h
 *                                              进 PanVK 核心）
 *   强制采样数的纯函数         D12-LOAD-FL111  csf/panvk_vX_cmd_draw.c
 *
 * 规则：本头被 PanVK 核心（csf/、各架构文件）传递包含，每个架构各编一份，Linux 来宾
 * 档也编。这里只放核心真正用到的类型、宏与纯内联函数，只用标准 C 类型与
 * vulkan_core.h，不加 #ifdef _WIN32、不依赖 PAN_ARCH；入口原型与别的节一律留在
 * panvk_d3d12.h，核心不包含那个头。
 *
 * panvk_d3d12.h 在最前面包含本头：D3D12 前端与 panvk_d3d12_*.c 照旧只包含
 * panvk_d3d12.h。两份内部接口单测（D12-PVK-API (C)/(C++)）除标准头外只包含
 * panvk_d3d12.h，因此也核对本头能单独包含、C 与 C++ 都能编译。
 */

#ifndef PANVK_D3D12_CORE_H
#define PANVK_D3D12_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* VkBuffer（补丁描述里的全零顶点缓冲）。仅取类型，与 panvk_d3d12.h 同一组标准头。 */
#include "vulkan/vulkan_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ==========================================================================
 * 间接执行的补丁表（D12-X12-ISTAT，文档 rk3588gpu-win/docs/d3d12/cmd-12x/indirect-state/）
 * ========================================================================== */

/* 一次间接执行要改的状态参数：前端按命令签名解出每一项，逐条命令交给
 * panvk_d3d12.h 的 panvk_d3d12_internal_cmd_draw_indirect_state（绘制一节）或
 * panvk_d3d12_internal_cmd_dispatch_indirect_state（命令一节）。
 *
 * kind 取下面四个宏之一：
 * - PUSH32：一条根常量，写到推常量的双字号 dst；
 * - INCR：递增常量，写命令序号 i 到推常量的双字号 dst（src_offset 不用）；
 * - VB：一个顶点缓冲视图，落到槽号 dst；
 * - IB：一个索引缓冲视图，dst 不用（一个签名最多一个）。
 * src_offset 是这一项的参数在一条命令里的字节偏移（参数缓冲的紧凑排布）。reserved
 * 写 0。布局由 D3D12 前端（d3d12_device.h）另写一份，两份相同由编译期断言核对。 */
#define PANVK_D3D12_ISTAT_PUSH32 1u
#define PANVK_D3D12_ISTAT_INCR 2u
#define PANVK_D3D12_ISTAT_VB 3u
#define PANVK_D3D12_ISTAT_IB 4u

struct panvk_d3d12_istat_op {
   uint32_t kind;
   uint32_t src_offset;
   uint32_t dst;
   uint32_t reserved;
};

/* 一次间接执行的补丁表与空视图的参数。ops 按一条命令里的参数次序排列，由前端在
 * 录制期间持有（本头只按指针读它）。后几项给顶点缓冲与索引缓冲的补丁用：
 * restart16 与 restart32 是这个签名改索引缓冲时两遍的图元重启开关；zero_vb 与
 * zero_vb_size 是设备级全零顶点缓冲（空视图）；zero_formats 按属性位置号给出
 * 未绑定槽换用的取零格式（VkFormat 的原值）。 */
#define PANVK_D3D12_ISTAT_MAX_OPS 128u

/* zero_formats 的项数：与顶点属性位置号的个数相同（D3D12 与 Vulkan 的顶点输入
 * 都是 32 项），与 panvk_d3d12.h 图形一节的 PANVK_D3D12_GFX_VERTEX_ATTRIBUTE_COUNT
 * 同值；本头不包含 panvk_d3d12.h，按同一个数写出。 */
#define PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT 32u

struct panvk_d3d12_istat_desc {
   uint32_t op_count;
   const struct panvk_d3d12_istat_op *ops;
   bool restart16;
   bool restart32;
   VkBuffer zero_vb;
   uint64_t zero_vb_size;
   uint32_t zero_formats[PANVK_D3D12_ISTAT_ZERO_FORMAT_COUNT];
};

/* ==========================================================================
 * 强制采样数的纯函数（D12-LOAD-FL111，文档
 * rk3588gpu-win/docs/d3d12/loading/feature-level-11-1/）
 * ========================================================================== */

/* 强制采样数填进三处描述符的取法。三者是纯函数，定义在本头里；两份内部接口单测
 * 只包含 panvk_d3d12.h，经它包含本头逐值核对。名字不带 internal_ 前缀，它们不是
 * 入口。
 *
 * 三档的语义见 src/panfrost/lib/pan_desc.c 的 force_samples 一段，与 gallium 一侧
 * 的 pan_job.c、pan_cmdstream.c 相同（那一侧已上板）。取值为 0 时三者都按
 * 默认的取法，描述符与命令流因此与没有强制采样数时逐字节相同。 */

/* 入口收下的值：0、1、4、8、16 原样，其余按 0（不强制）。功能规范 3.5.6.1 节的
 * 合法值只有这五个；2 一类取值若按 4 光栅化，覆盖位数与应用设的值不同，因此不按
 * 最接近的值收。 */
static inline uint32_t
panvk_d3d12_forced_samples_record(uint32_t forced_sample_count)
{
   switch (forced_sample_count) {
   case 0:
   case 1:
   case 4:
   case 8:
   case 16:
      return forced_sample_count;
   default:
      return 0;
   }
}

/* 写进 pan_fb_info::force_samples 的值：0 按目标采样数，1 按单采样图样光栅化，
 * 大于 1 只存一个采样、按 N 采样图样光栅化。取值 1 配单采样目标时只有一个采样，
 * 与不强制等价，归 0（与 pan_job.c 的归一相同，dwm 一类调用方的命令流不变）。 */
static inline unsigned
panvk_d3d12_forced_samples_descriptor(uint32_t forced_sample_count,
                                      uint32_t nr_samples)
{
   if (forced_sample_count == 1 && nr_samples <= 1)
      return 0;
   return forced_sample_count;
}

/* 采样位置表的图样要用几个采样。表必须与帧缓冲描述符的 sample_pattern 是同一种
 * 图样：描述符取强制采样数时表仍按目标采样数取，光栅化就按另一张表上的点测
 * 覆盖。描述符取值大于 1 用强制采样数，等于 1 用单采样，0 用目标采样数
 * [参考: src/gallium/drivers/panfrost/pan_cmdstream.c 的
 * panfrost_fb_position_samples]。 */
static inline unsigned
panvk_d3d12_forced_samples_positions(unsigned descriptor_force_samples,
                                     uint32_t nr_samples)
{
   if (descriptor_force_samples > 1)
      return descriptor_force_samples;
   if (descriptor_force_samples == 1)
      return 1;
   return nr_samples > 1 ? nr_samples : 1;
}

/* 绘制描述符（DCD_FLAGS_0）的 multisample_enable：目标多采样或者带强制采样数时
 * 为 1。带强制采样数而目标是单采样时覆盖仍要按图样逐点算，关掉这一位硬件不按
 * 图样算覆盖。 */
static inline bool
panvk_d3d12_forced_samples_multisample_enable(bool multisample,
                                              unsigned descriptor_force_samples)
{
   return multisample || descriptor_force_samples > 0;
}

/* 绘制描述符（DCD_FLAGS_1）的 sample_mask，即应用的 SampleMask 进命令流的取法，
 * 规则与 gallium 的 pan_fs_dcd_sample_mask 相同 [参考:
 * src/gallium/drivers/panfrost/pan_fs_coverage.h]：
 * - 不带强制采样数：多重采样取 SampleMask，否则全 1（默认写法）；
 * - 带强制采样数且没有颜色渲染目标：SampleMask 不影响光栅化，取全 1；
 * - 取值 1：渲染目标可以是任意采样数，光栅化用单采样图样，SampleMask 逐位作用
 *   在输出采样上；
 * - 取值大于 1：渲染目标只能是单采样，唯一的输出采样是 0 号，0 号位在
 *   SampleMask 里时整个光栅化图样都参与。
 * multisample_enable 是上面那个函数的返回值：D3D11 一侧这两个取法用的是同一个
 * 值。 */
static inline uint16_t
panvk_d3d12_forced_samples_sample_mask(bool multisample_enable,
                                       unsigned descriptor_force_samples,
                                       bool color_attachment_bound,
                                       uint16_t sample_mask)
{
   if (descriptor_force_samples == 0)
      return multisample_enable ? sample_mask : 0xFFFF;

   if (!color_attachment_bound)
      return 0xFFFF;

   if (descriptor_force_samples == 1)
      return sample_mask;

   return (sample_mask & 1) ? 0xFFFF : 0;
}

#ifdef __cplusplus
}
#endif

#endif /* PANVK_D3D12_CORE_H */
