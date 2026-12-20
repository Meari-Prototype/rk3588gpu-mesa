/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 把"本工作组有几个子组"（nir_intrinsic_load_num_subgroups，OpenCL 的
 * get_num_sub_groups()）换成算式：工作组的线程数向上取整除以子组宽。
 *
 * 为什么放在驱动一侧、排在 Mali 编译器之前：编译器自己的降级只会按编译时已知的
 * 工作组大小算出常数，工作组大小可变时断言中止。OpenCL 内核不带
 * reqd_work_group_size 时工作组大小要到 clEnqueueNDRangeKernel 才知道
 * （info.workgroup_size_variable 为真），这类内核只能按运行时的值算。
 *
 *   - 工作组大小可变：读 nir_load_workgroup_size。这条读由
 *     panfrost_nir_lower_sysvals 换成系统值 PAN_SYSVAL_LOCAL_GROUP_SIZE，每次派发
 *     按当次的工作组大小上传。
 *   - 工作组大小固定：直接写成常数，与编译器按固定大小算的值相同。
 *
 * 两种情况都在这里换掉，编译器不再见到这条指令。子组号（load_subgroup_id）的
 * 降级留在编译器里：它本来就读 nir_load_workgroup_size，不依赖编译时的工作组大小。
 *
 * 写成头文件里的内联函数，是为了让驱动（pan_shader.c）与主机单测
 * （pan_nir_lower_num_subgroups_test.c）用同一份实现，单测不必链驱动。
 */
// 文档：CMP-RCL-PCAPS

#ifndef PAN_NIR_LOWER_NUM_SUBGROUPS_H
#define PAN_NIR_LOWER_NUM_SUBGROUPS_H

#include "compiler/nir/nir_builder.h"
#include "util/bitscan.h"
#include "util/macros.h"

static inline bool
pan_nir_lower_num_subgroups_instr(nir_builder *b, nir_intrinsic_instr *intr,
                                  void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_num_subgroups)
      return false;

   const unsigned subgroup_size = *(const unsigned *)data;
   const struct shader_info *info = &b->shader->info;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *val;
   if (info->workgroup_size_variable) {
      nir_def *size = nir_load_workgroup_size(b);
      nir_def *threads =
         nir_imul(b, nir_channel(b, size, 0),
                  nir_imul(b, nir_channel(b, size, 1), nir_channel(b, size, 2)));
      /* 子组宽是 2 的幂，nir_udiv_imm 生成右移而不是除法。 */
      val = nir_udiv_imm(b, nir_iadd_imm(b, threads, subgroup_size - 1),
                         subgroup_size);
   } else {
      const uint32_t threads = (uint32_t)info->workgroup_size[0] *
                               info->workgroup_size[1] * info->workgroup_size[2];
      val = nir_imm_int(b, DIV_ROUND_UP(threads, subgroup_size));
   }

   nir_def_replace(&intr->def, val);
   return true;
}

/*
 * subgroup_size 由调用方用 pan_subgroup_size(arch) 给，必须是 2 的幂且不为 0。
 * 只对计算阶段有意义；其他阶段没有这条指令，调用后什么也不变。
 */
static inline bool
pan_nir_lower_num_subgroups(nir_shader *s, unsigned subgroup_size)
{
   assert(subgroup_size != 0 && util_is_power_of_two_nonzero(subgroup_size));

   return nir_shader_intrinsics_pass(s, pan_nir_lower_num_subgroups_instr,
                                     nir_metadata_control_flow, &subgroup_size);
}

#endif /* PAN_NIR_LOWER_NUM_SUBGROUPS_H */
