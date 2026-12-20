/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * 有副作用的顶点阶段：顶点着色器或域着色器写存储缓冲、做原子或写图像时，v10 的
 * 硬件顶点着色会为无效索引投机执行，副作用因此会多运行。做法是把这个着色器运行成
 * 计算：绘制时绑一个不带流输出的内部直通几何着色器，派发链的第一步是软件变体
 * （见 rk3588gpu-win/docs/vulkan/gs-tess-so/README.md 的派发链）。域着色器用同一套判断与选路：
 * 它的硬件变体也是 IDVS 的顶点着色器，软件变体由细分链之后的几何链第一步派发。
 *
 * 编译时多编一份软件变体，绘制时为副作用绑直通几何着色器。两处用同一个判断，只
 * 看两个布尔值，驱动与离线单测共用（单测见 tests/panvk_vs_sidefx_test.c）：要绑的
 * 绘制，软件变体一定编了。单视图与多视图渲染、写不写位置都是这一个判断；多视图
 * 渲染里绑了几何着色器的绘制每个视图发一遍（见 panvk_view_index.h），副作用因此
 * 按视图、按顶点各执行一次。
 *
 * 判断挂在"应用打开了 vertexPipelineStoresAndAtomics"上：能力没报时应用打不开它，
 * 写内存的顶点阶段不多编变体、绘制也不改路，二进制与命令流与加这套机制之前相同。
 *
 * 同一条路还接第二种情形：顶点或域着色器用了结果取决于通道组成的子组运算。硬件
 * 顶点着色有两个问题使这类运算的结果没有保证：投机执行的无效索引也占通道；IDVS
 * 把同一份程序拆成位置段与 varying 段两次执行，两次的通道组成可以不同。运行成计算
 * 时一个通道对应一个真实的顶点，结果按计算着色器的子组规则确定。这一种挂在"物理
 * 设备报告的 subgroupSupportedStages 含该阶段"上：阶段位只在几何链可用时含顶点与
 * 域阶段，阶段位不含时着色器仍然按硬件顶点着色编，驱动写一行原因。
 *
 * 两种情形取"或"（panvk_vs_compute_route_needed），编译时决定多编软件变体，
 * 绘制时决定绑直通几何着色器。
 */
// 文档：VK-GTS-VSSE

#ifndef PANVK_VS_SIDEFX_H
#define PANVK_VS_SIDEFX_H

#include <stdbool.h>

#include "compiler/nir/nir.h"

/* 编译时：这个顶点（或域）着色器要不要多编一份软件变体。绘制时：这次绘制要不要
 * 为副作用绑不带流输出的直通几何着色器，让这个阶段走计算（流输出与邻接拓扑的
 * 直通几何着色器另算，见 panvk_tess.h 的 panvk_vs_passthrough_needed）。
 *
 * vertex_stores_and_atomics 是应用是否打开 vertexPipelineStoresAndAtomics，
 * writes_memory 是 NIR 的 nir_shader_info::writes_memory（存储缓冲写、原子、图像
 * 写，以及"结果没用到的原子"都置这一位）。
 */
static inline bool
panvk_vs_sidefx_sw_variant_needed(bool vertex_stores_and_atomics,
                                  bool writes_memory)
{
   return vertex_stores_and_atomics && writes_memory;
}

/* 这条 intrinsic 的结果是否取决于通道组成：
 *   - 带 NIR_INTRINSIC_SUBGROUP 语义的指令（ballot、read_invocation、
 *     read_first_invocation、elect、vote_*、shuffle*、reduce、inclusive_scan、
 *     exclusive_scan、quad_* 等，定义见 nir_intrinsics.py）；
 *   - 读通道号、子组掩码、子组号与子组个数的系统值。它们不带上述语义，但
 *     WaveGetLaneIndex 一类的值同样随通道组成变化。
 * load_subgroup_size 是常量（pan_subgroup_size），与通道组成无关，不算。
 */
static inline bool
panvk_intrinsic_is_lane_dependent(const nir_intrinsic_instr *intr)
{
   if (nir_intrinsic_has_semantic(intr, NIR_INTRINSIC_SUBGROUP))
      return true;

   switch (intr->intrinsic) {
   case nir_intrinsic_load_subgroup_invocation:
   case nir_intrinsic_load_subgroup_eq_mask:
   case nir_intrinsic_load_subgroup_ge_mask:
   case nir_intrinsic_load_subgroup_gt_mask:
   case nir_intrinsic_load_subgroup_le_mask:
   case nir_intrinsic_load_subgroup_lt_mask:
   case nir_intrinsic_load_subgroup_id:
   case nir_intrinsic_load_num_subgroups:
      return true;
   default:
      return false;
   }
}

/* 系统值还没降成 intrinsic 时（nir_lower_system_values 之前），同一组系统值以
 * 系统值变量的 load_deref 出现。 */
static inline bool
panvk_system_value_is_lane_dependent(int location)
{
   switch (location) {
   case SYSTEM_VALUE_SUBGROUP_INVOCATION:
   case SYSTEM_VALUE_SUBGROUP_EQ_MASK:
   case SYSTEM_VALUE_SUBGROUP_GE_MASK:
   case SYSTEM_VALUE_SUBGROUP_GT_MASK:
   case SYSTEM_VALUE_SUBGROUP_LE_MASK:
   case SYSTEM_VALUE_SUBGROUP_LT_MASK:
   case SYSTEM_VALUE_SUBGROUP_ID:
   case SYSTEM_VALUE_NUM_SUBGROUPS:
      return true;
   default:
      return false;
   }
}

/* 着色器是否用了结果取决于通道组成的子组运算。要对降低前的 NIR 调用：后端的
 * 子组降低（bifrost 的 bi_lower_subgroups 等）之后，这些运算已换成后端的形状，
 * 这里认不出来。驱动在收集 writes_memory 的同一处调用。 */
static inline bool
panvk_nir_uses_lane_dependent_subgroup_ops(nir_shader *nir)
{
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            const nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);

            if (panvk_intrinsic_is_lane_dependent(intr))
               return true;

            if (intr->intrinsic == nir_intrinsic_load_deref) {
               const nir_variable *var =
                  nir_deref_instr_get_variable(nir_src_as_deref(intr->src[0]));

               if (var != NULL && var->data.mode == nir_var_system_value &&
                   panvk_system_value_is_lane_dependent(var->data.location))
                  return true;
            }
         }
      }
   }

   return false;
}

/* 编译时：这个顶点（或域）着色器要不要为子组运算多编一份软件变体。绘制时：这次
 * 绘制要不要为子组运算绑不带流输出的直通几何着色器。
 *
 * stage_supports_subgroups 是物理设备报告的 subgroupSupportedStages 是否含这个
 * 阶段（顶点着色器看 VERTEX，域着色器看 TESSELLATION_EVALUATION），
 * uses_lane_ops 是 panvk_nir_uses_lane_dependent_subgroup_ops 的结果。
 */
static inline bool
panvk_vs_lane_ops_sw_variant_needed(bool stage_supports_subgroups,
                                    bool uses_lane_ops)
{
   return stage_supports_subgroups && uses_lane_ops;
}

/* 顶点（或域）着色器要不要运行成计算：副作用与子组运算两种情形取"或"。编译时决定
 * 多编软件变体，绘制时决定绑直通几何着色器，两处都只调本函数，各参数的取法相同。
 * 写内存一种情形的行为与只有 panvk_vs_sidefx_sw_variant_needed 时相同。 */
static inline bool
panvk_vs_compute_route_needed(bool vertex_stores_and_atomics,
                              bool writes_memory,
                              bool stage_supports_subgroups,
                              bool uses_lane_ops)
{
   return panvk_vs_sidefx_sw_variant_needed(vertex_stores_and_atomics,
                                            writes_memory) ||
          panvk_vs_lane_ops_sw_variant_needed(stage_supports_subgroups,
                                              uses_lane_ops);
}

#endif /* PANVK_VS_SIDEFX_H */
