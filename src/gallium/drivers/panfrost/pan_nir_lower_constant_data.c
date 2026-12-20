/*
 * Copyright 2026 Meari
 * SPDX-License-Identifier: MIT
 */

/*
 * 着色器常量数据（nir_shader::constant_data）的降低与放置。
 *
 * 只写一次常量、之后按动态下标读的大数组（GLSL 的 const 数组；TGSI 按相对下标读的
 * 立即数，tgsi_to_nir 把全部立即数落成一个临时数组）不处理时会被
 * nir_lower_vars_to_scratch 放进线程栈：每个线程先把整张表写进栈，再按下标读回。
 * 这里照 mesa 的通用做法把它们挪进着色器常量数据，与 freedreno 的
 * ir3_nir_lower_load_constant 相同：
 *   1. 建状态时，在 pan_preprocess_nir 之前用 nir_opt_large_constants 把这类数组换成
 *      load_constant（panfrost_nir_move_large_constants）；
 *   2. pan_preprocess_nir 的常量折叠把常量下标的读折回立即数，剩下的动态下标读换成
 *      PAN_UBO_CONSTANT_DATA 上的 load_ubo（panfrost_nir_lower_load_constant）；
 *   3. 编译出二进制后把常量数据接在程序后面，位置记进 struct panfrost_constant_data
 *      （panfrost_place_constant_data），绘制时 panfrost_emit_const_buf 按这个 UBO 绑定。
 */
// 文档：D3D-GAL-PANF

#include <string.h>

#include "compiler/nir/nir_builder.h"
#include "util/u_dynarray.h"
#include "util/u_math.h"
#include "pan_compiler.h"
#include "pan_context.h"

/* 挪进常量数据的数组下限（字节，按 vec4 对齐计）。与 bifrost_preprocess_nir 交给
 * nir_lower_vars_to_scratch 的门限相同：更小的数组本来就留在寄存器里按 bcsel 选，
 * 不挪。 */
#define PAN_LARGE_CONSTANT_MIN_BYTES 256

/* 常量数据在二进制里的起点对齐：UBO 的地址按 16 字节对齐。 */
#define PAN_CONSTANT_DATA_ALIGN 16

bool
panfrost_nir_move_large_constants(nir_shader *nir)
{
   bool progress = false;

   /* nir_opt_large_constants 只看函数内的临时变量，也不接受 copy_deref。 */
   NIR_PASS(progress, nir, nir_lower_global_vars_to_local);
   NIR_PASS(progress, nir, nir_split_var_copies);
   NIR_PASS(progress, nir, nir_lower_var_copies);

   /* 按 vec4 排布，与 UBO 的读法一致，一次读不会跨两个 vec4。 */
   NIR_PASS(progress, nir, nir_opt_large_constants,
            glsl_get_vec4_size_align_bytes, PAN_LARGE_CONSTANT_MIN_BYTES);

   return progress;
}

static bool
lower_load_constant(nir_builder *b, nir_intrinsic_instr *intr,
                    UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_load_constant)
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   const unsigned base = nir_intrinsic_base(intr);
   nir_def *offset = nir_iadd_imm(b, intr->src[0].ssa, base);
   nir_def *val = nir_load_ubo(
      b, intr->def.num_components, intr->def.bit_size,
      nir_imm_int(b, PAN_UBO_CONSTANT_DATA), offset,
      .align_mul = nir_intrinsic_align_mul(intr),
      .align_offset = nir_intrinsic_align_offset(intr), .range_base = base,
      .range = nir_intrinsic_range(intr));

   nir_def_replace(&intr->def, val);
   return true;
}

bool
panfrost_nir_lower_load_constant(nir_shader *nir)
{
   if (!nir_shader_intrinsics_pass(nir, lower_load_constant,
                                   nir_metadata_control_flow, NULL))
      return false;

   /* UBO 个数含中间的空号：绘制时按个数分配描述符，空号填零。 */
   nir->info.num_ubos = MAX2(nir->info.num_ubos, PAN_UBO_CONSTANT_DATA + 1);
   return true;
}

void
panfrost_place_constant_data(const nir_shader *nir, bool has_sysvals,
                             const struct pan_shader_info *info,
                             struct util_dynarray *binary,
                             struct panfrost_constant_data *out)
{
   const unsigned ubo = PAN_UBO_CONSTANT_DATA + (has_sysvals ? 1 : 0);
   const unsigned size = nir->constant_data_size;

   out->offset = 0;
   out->size = 0;

   /* 没有常量数据、程序为空，或这份程序没有读常量数据（UBO 个数没有覆盖到这个
    * 编号）时不放。 */
   if (!size || !binary->size || ubo >= info->ubo_count)
      return;

   const unsigned offset = ALIGN_POT(binary->size, PAN_CONSTANT_DATA_ALIGN);
   const unsigned pad = offset - binary->size;
   uint8_t *dst = util_dynarray_grow_bytes(binary, pad + size, 1);

   if (!dst)
      return;

   memset(dst, 0, pad);
   memcpy(dst + pad, nir->constant_data, size);

   out->offset = offset;
   out->size = size;
}
