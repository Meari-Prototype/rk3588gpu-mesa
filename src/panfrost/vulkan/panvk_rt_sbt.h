/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 文档：D12-ADV-RT、VK-CMD-RAYQ
 */

#ifndef PANVK_RT_SBT_H
#define PANVK_RT_SBT_H

#include <stdint.h>

/* nir_builder.h 的一处缩进在 clang 下报 -Wmisleading-indentation（上游的写法，与本
 * 文件无关），在包含处关掉；本头文件的使用者因此不必各自处理。 */
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmisleading-indentation"
#include "nir/nir_builder.h"
#pragma clang diagnostic pop

/* 着色器表（shader binding table，SBT）的下标与记录地址。
 *
 * 一条命中记录的下标是实例结点里的 24 位实例记录偏移、trace_ray 操作数里的 4 位
 * sbtRecordOffset 与几何号乘 4 位 sbtRecordStride 三项之和；未命中记录的下标是
 * missIndex 的低 16 位；记录地址是表的基址加步长乘下标（[参考:
 * ext-src/vulkan-docs/chapters/raytracing.adoc:790-812]）。
 * RADV 的同一算式见 mesa:src/amd/vulkan/nir/radv_nir_rt_stage_monolithic.c 第
 * 316～322 行，lavapipe 见 mesa:src/gallium/frontends/lavapipe
 * /lvp_ray_tracing_pipeline.c 第 734～736 行（掩码）与第 224～240 行（表项地址）。
 *
 * 每条记录的前 32 字节是组句柄，其后是应用数据（shaderRecordEXT）；记录指针指
 * 应用数据的起点，即记录地址加 32（panvk_rt_groups.h 的
 * PANVK_RT_GROUP_HANDLE_SIZE）。
 *
 * 同一组算式在这里写成两份：C 版本 panvk_rt_* 给驱动与单测用，NIR 版本
 * panvk_nir_rt_* 给光追管线的 NIR 生成用。两份逐项对应，改动时一起改；单测
 * tests/panvk_rt_sbt_test.c 按期望值核对 C 版本，NIR 版本照 C 版本写。取低 24、16、
 * 4 位一律用与（nir_iand_imm），不用位域指令：bifrost 不设 has_bfe，ubfe 一类的
 * 指令进后端即触发 UNREACHABLE。
 */

/* C 版本：命中记录的下标。inst_off 是实例结点 sbt_offset_and_flags 的低 24 位
 * （bvh/pan_bvh.h 的 pan_bvh_instance_node），即应用的
 * instanceShaderBindingTableRecordOffset；sbt_offset 与 sbt_stride 是 trace_ray
 * 指令的操作数，只取低 4 位；geom 是命中几何的下标，不截位。
 *
 * NIR 版本见本文件下面的 panvk_nir_rt_hit_index，两份是同一个算式。 */
static inline uint32_t
panvk_rt_hit_index(uint32_t inst_off, uint32_t sbt_offset, uint32_t sbt_stride,
                   uint32_t geom)
{
   return (inst_off & 0xffffffu) + (sbt_offset & 0xfu) +
          geom * (sbt_stride & 0xfu);
}

/* C 版本：未命中记录的下标，只取低 16 位。
 *
 * NIR 版本见本文件下面的 panvk_nir_rt_miss_index。 */
static inline uint32_t
panvk_rt_miss_index(uint32_t miss)
{
   return miss & 0xffffu;
}

/* C 版本：记录地址，基址加步长乘下标，64 位。步长在表里是 64 位，但高 32 位用
 * 不到：一条记录的地址由 32 位的下标乘步长再加基址得出，高 32 位只有超出一个
 * 64 位地址空间时才起作用。
 *
 * NIR 版本见本文件下面的 panvk_nir_rt_record_addr；那一份的 stride 是 32 位，
 * 因为 NIR 里读步长只读低 32 位（panvk_nir_rt_load_sbt_entry）。 */
static inline uint64_t
panvk_rt_record_addr(uint64_t base, uint64_t stride, uint32_t index)
{
   return base + stride * index;
}

/* NIR 版本：命中记录的下标，与 C 版本 panvk_rt_hit_index 逐项对应。 */
static inline nir_def *
panvk_nir_rt_hit_index(nir_builder *b, nir_def *inst_off, nir_def *sbt_offset,
                       nir_def *sbt_stride, nir_def *geom)
{
   nir_def *index = nir_iand_imm(b, inst_off, 0xffffffu);

   index = nir_iadd(b, index, nir_iand_imm(b, sbt_offset, 0xfu));

   return nir_iadd(b, index,
                   nir_imul(b, geom, nir_iand_imm(b, sbt_stride, 0xfu)));
}

/* NIR 版本：未命中记录的下标，与 C 版本 panvk_rt_miss_index 逐项对应。 */
static inline nir_def *
panvk_nir_rt_miss_index(nir_builder *b, nir_def *miss)
{
   return nir_iand_imm(b, miss, 0xffffu);
}

/* NIR 版本：记录地址，与 C 版本 panvk_rt_record_addr 逐项对应。base 是 64 位，
 * stride 与 index 是 32 位：下标乘步长在 32 位里算完再扩成 64 位加上基址，与
 * lavapipe 第 233 行相同。 */
static inline nir_def *
panvk_nir_rt_record_addr(nir_builder *b, nir_def *base, nir_def *stride,
                         nir_def *index)
{
   return nir_iadd(b, base, nir_u2u64(b, nir_imul(b, index, stride)));
}

#endif /* PANVK_RT_SBT_H */
