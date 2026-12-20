/*
 * Copyright © 2026 Igalia S.L.
 * SPDX-License-Identifier: MIT
 */
// 文档：CMP-RCL-BPORT、UMC-CC-SM6

/* Vulkan 的 R64 存储图像在 Mali 上没有原生格式，格式表把它别名成两路 32 位整数
 * （pan_format.c 的 RG32UI）。缓冲原子降低只改写原子，image_load/store 仍按 64 位
 * 单分量留下：指令选择按元素类型取寄存器格式时撞上未定义的类型，存储路径还按
 * 32 位写。本文件把 R64 的加载与存储降成按纹素地址的 64 位全局访问（8 字节对齐），
 * 与上游 mesa 的 pan_nir_lower_image_64bit.c 等价：一次对齐到 8 字节的访问在 Mali
 * 上拆成两路 32 位通道，两个通道落在别名的 RG32UI 图像上。
 *
 * 只用于第 9 代及以上：更早的架构不报 R64 的存储图像，也不报 64 位图像原子。
 * 分类放在 nir_lower_image_atomics_to_global 之前（上游的次序），原子本身仍由那一步
 * 降到 image_texel_address 加全局原子。 */

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "util/format/u_format.h"

#include "pan_nir.h"

static inline bool
is_r64_format(enum pipe_format format)
{
   return util_format_is_int64(util_format_description(format));
}

static bool
lower(nir_builder *b, nir_intrinsic_instr *intr, UNUSED void *data)
{
   bool is_store;

   switch (intr->intrinsic) {
   case nir_intrinsic_image_load:
      is_store = false;
      break;
   case nir_intrinsic_image_store:
      is_store = true;
      break;
   default:
      return false;
   }

   enum pipe_format format = nir_intrinsic_format(intr);
   if (!is_r64_format(format))
      return false;

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *addr = nir_image_texel_address(
      b, 64, intr->src[0].ssa, intr->src[1].ssa, intr->src[2].ssa,
      .image_dim = nir_intrinsic_image_dim(intr),
      .image_array = nir_intrinsic_image_array(intr), .format = format,
      .access = nir_intrinsic_access(intr));

   if (is_store) {
      nir_def *val = nir_channel(b, intr->src[3].ssa, 0);
      nir_store_global(b, val, addr, .align_mul = 8);
      nir_instr_remove(&intr->instr);
   } else {
      nir_def *x = nir_load_global(b, 1, 64, addr, .align_mul = 8);
      /* Vulkan 单分量整数图像读取返回 (X, 0, 0, 1)。 */
      nir_def *comps[4] = {x, nir_imm_int64(b, 0), nir_imm_int64(b, 0),
                           nir_imm_int64(b, 1)};
      nir_def_replace(&intr->def, nir_vec(b, comps, intr->def.num_components));
   }

   return true;
}

bool
pan_nir_lower_image_64bit(nir_shader *shader)
{
   if (shader->info.num_images == 0)
      return false;

   return nir_shader_intrinsics_pass(shader, lower,
                                     nir_metadata_control_flow, NULL);
}
