/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-GTS-MESH

#ifndef PANVK_NIR_MESH_PLAN_H
#define PANVK_NIR_MESH_PLAN_H

#include "compiler/nir/nir_builder.h"
#include "panvk_mesh_plan.h"

/* 组数与批计划的 NIR 生成：任务主段写记录头、准备内核写控制块都从这里生成，着色器
 * 与命令录制因此只有一份算式。
 *
 * 两个函数的判定与 panvk_mesh_plan.h 的 panvk_mesh_emit_count、
 * panvk_mesh_batch_plan 相同，单测逐值对照：把参数代成常数折叠之后，NIR 算出的值与
 * 纯函数的结果相同。控制块的偏移仍只从 panvk_mesh_plan.h 取，本文件只算这两个值。 */

/* 应用派发的三轴组数之积，判定与 panvk_mesh_emit_count 相同：任一维为 0、任一维
 * 超过 65535 或之积（按 64 位乘）超过 2^22 时为 0，否则为之积。 */
static inline nir_def *
panvk_nir_mesh_emit_count(nir_builder *b, nir_def *x, nir_def *y, nir_def *z)
{
   /* 任一维为 0 */
   nir_def *empty = nir_ieq_imm(b, nir_umin(b, nir_umin(b, x, y), z), 0);

   /* 任一维超过 65535 */
   nir_def *too_wide = nir_ior(
      b, nir_ior(b, nir_ugt_imm(b, x, PANVK_MESH_MAX_DIM),
                 nir_ugt_imm(b, y, PANVK_MESH_MAX_DIM)),
      nir_ugt_imm(b, z, PANVK_MESH_MAX_DIM));

   /* 之积超过 2^22：三个 32 位无符号数按 64 位乘，再比较。 */
   nir_def *product = nir_imul(
      b, nir_imul(b, nir_u2u64(b, x), nir_u2u64(b, y)), nir_u2u64(b, z));
   nir_def *too_many = nir_ugt_imm(b, product, PANVK_MESH_MAX_TOTAL);

   nir_def *invalid = nir_ior(b, empty, nir_ior(b, too_wide, too_many));

   return nir_bcsel(b, invalid, nir_imm_int(b, 0), nir_u2u32(b, product));
}

/* 批数与末批的组数，判定与 panvk_mesh_batch_plan 相同：总数为 0 或一批为 0 时两个
 * 都是 0。
 *
 * 一批是控制块的变量，不能用 _imm 形式的除数；一批为 0 时除法没有定义，除之前先换成
 * 1，结果随后被选成 0。 */
static inline void
panvk_nir_mesh_batch_plan(nir_builder *b, nir_def *total, nir_def *batch,
                          nir_def **n_out, nir_def **last_out)
{
   nir_def *zero = nir_imm_int(b, 0);
   nir_def *one = nir_imm_int(b, 1);

   /* 一批为 0 时除数换成 1：两个结果都要被选成 0，这一步的取值不影响结果。 */
   nir_def *divisor = nir_bcsel(b, nir_ine_imm(b, batch, 0), batch, one);

   nir_def *quotient = nir_udiv(b, total, divisor);
   nir_def *remainder = nir_umod(b, total, divisor);
   nir_def *count = nir_iadd(
      b, quotient, nir_bcsel(b, nir_ine_imm(b, remainder, 0), one, zero));

   /* 总数为 0 时批数是 0，末批按上式会算成一批的组数（total − (0 − 1) × batch），
    * 因此两个结果都按总数为 0 单独选成 0。 */
   nir_def *last =
      nir_isub(b, total, nir_imul(b, nir_isub(b, count, one), divisor));

   nir_def *none = nir_ior(b, nir_ieq_imm(b, total, 0), nir_ieq_imm(b, batch, 0));

   *n_out = nir_bcsel(b, none, zero, count);
   *last_out = nir_bcsel(b, none, zero, last);
}

/* payload 变量的元素大小与对齐。与 panvk_vX_shader.c 的 shared_type_info 同一套
 * 规则：每个元素是标量或向量，3 个分量的按 4 个算对齐。任务主段写、网格主段读，
 * 两段都按这一个函数排位置，偏移因此相同。 */
static inline void
panvk_mesh_payload_type_info(const struct glsl_type *type, unsigned *size,
                             unsigned *align)
{
   assert(glsl_type_is_vector_or_scalar(type));

   const uint32_t comp_size =
      glsl_type_is_boolean(type) ? 4 : glsl_get_bit_size(type) / 8;
   const unsigned length = glsl_get_vector_elements(type);

   *size = comp_size * length;
   *align = comp_size * (length == 3 ? 4 : length);
}

/* payload 显式化：变量降成显式类型与 32 位偏移访问（load_task_payload、
 * store_task_payload、task_payload_atomic*）。任务主段与网格主段的降低各在开头调
 * 一次：panvk_lower_nir 只显式化共享内存，payload 变量到主段降低时仍是变量访问。
 * 次序与 RADV 相同，nir_lower_task_shader 必须在这一步之后调用。
 *
 * 已经降过一遍的 payload 变量留在变量表里、不再有访问（nir_lower_explicit_io 不删
 * 变量）。先删掉它：再排一次位置会把载荷算成两倍大小。已经降过的 NIR 再过一遍
 * 因此不变。 */
static inline void
panvk_nir_lower_task_payload_to_explicit(nir_shader *nir)
{
   nir_opt_dce(nir);
   nir_remove_dead_variables(nir, nir_var_mem_task_payload, NULL);
   nir_lower_vars_to_explicit_types(nir, nir_var_mem_task_payload,
                                    panvk_mesh_payload_type_info);
   nir_lower_explicit_io(nir, nir_var_mem_task_payload,
                         nir_address_format_32bit_offset);
}

#endif /* PANVK_NIR_MESH_PLAN_H */
