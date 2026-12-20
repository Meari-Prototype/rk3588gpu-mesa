/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-SPV

/* 工作组内存（共享变量）的降低，供 panvk_preprocess_nir 与 panvk_lower_nir 共用。
 *
 * 光线查询的计算着色器在预处理时先降一次共享变量：那时 shared_size 才是应用已占
 * 的共享内存大小，光线查询的共享栈放在它后面、判得也准。panvk_lower_nir 之后对用
 * 工作组内存的阶段再做一次。两步降低都从当前的 shared_size 起给每个还在的共享变量
 * 重新排位置，变量降过之后仍然留在着色器里，第二次因此把 shared_size 再加一遍，
 * 而这一次的变量数目与类型与第一次相同。所以每一步之后都删掉已无引用的共享变量：
 * 第二次没有变量可排，shared_size 不变。显式布局（nir_assign_shared_var_locations）
 * 与普通布局（lower_vars_to_explicit）都是同一处行为。
 *
 * nir_lower_explicit_io 把每条共享变量的解引用换成显式的偏移访问并删掉解引用指令，
 * 之后 nir_remove_dead_variables 才认得出这些变量没有引用了。显式布局的接口类型
 * 变量在 nir_remove_dead_variables 里对"只有写"的引用是保守保留的，这也要求先删
 * 解引用指令再删变量，次序不能换。
 */

#include "panvk_nir_lower_shared.h"

#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"

void
panvk_shared_type_info(const struct glsl_type *type, unsigned *size,
                       unsigned *align)
{
   assert(glsl_type_is_vector_or_scalar(type));

   uint32_t comp_size =
      glsl_type_is_boolean(type) ? 4 : glsl_get_bit_size(type) / 8;
   unsigned length = glsl_get_vector_elements(type);
   *size = comp_size * length, *align = comp_size * (length == 3 ? 4 : length);
}

bool
panvk_lower_shared_memory(nir_shader *nir)
{
   bool progress = false;

   progress |= nir_lower_vars_to_explicit_types(nir, nir_var_mem_shared,
                                                panvk_shared_type_info);
   progress |= nir_lower_explicit_io(nir, nir_var_mem_shared,
                                    nir_address_format_32bit_offset);
   progress |= nir_remove_dead_variables(nir, nir_var_mem_shared, NULL);

   return progress;
}
