/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 *
 * v10 上协作矩阵乘加的模拟。
 *
 * 上游的 panvk_nir_lower_cooperative_matrix 先把应用的矩阵按 4×4 分块，再把每条
 * OpCooperativeMatrixMulAddKHR 换成 cmat_muladd_pan，那是 MMUL 指令的内部形式。
 * MMUL 只在 v11 起有，所以 v10 上要在 NIR 一级把它降掉：
 *
 *   - 一个 4×4 的 MMUL 在 16 个线程里各算一个输出元素。输出线程 l 算
 *     D[r][c] = C[r][c] + Σ_k A[r][k] × B[k][c]，其中 r = l / 4、c = l % 4。
 *   - 操作数按 ℓ 分散在别的线程里，靠 nir_shuffle 取来。ℓ 与上游的读写布局一致：
 *     f32 一个元素占一个线程；f16 的 A 沿 K、B 沿 N 每线程打包两个半精度；8 位
 *     整数沿 K 每线程打包四个字节。
 *   - 结果写回本线程的累加器（C 与 D 在同一个位置）。
 *
 * f16 的乘积在 f32 里精确（两个半精度相乘最多 22 位有效位），所以累加按 f32
 * 舍入；8 位整数用 sdot_4x8_iadd 或 udot_4x8_uadd 一次点积四个 K 元素。
 *
 * 前提：子组大小为 16（pan_subgroup_size，v9 起），协作矩阵指令按规范在子组一致
 * 的控制流里执行，工作组大小不是 16 的倍数时末尾子组不满、结果未定义。
 */
// 文档：VK-CMD-CMAT

#include <assert.h>

#include "panvk_nir.h"
#include "compiler/nir/nir_builder.h"

/* MMUL 在 4×4 的线程网格上工作；每线程的 A、B 寄存器沿 K 打包。 */
#define PANVK_CMAT_HW_DIM 4

/* 取 A 的第 row 行、第 k 列的元素所在的线程。f32 沿 K 一个元素一个线程；f16
 * 沿 K 两个半精度一个线程，所以 k 折半。8 位整数的 k 是打包后的 4 字节组号，
 * 组内字节由点积自己处理，线程号与 f32 相同。 */
static nir_def *
cmat_a_lane(nir_builder *b, nir_def *row, unsigned k, bool packed_half)
{
   unsigned shift = packed_half ? 1 : 0;
   return nir_iadd_imm(b, nir_imul_imm(b, row, PANVK_CMAT_HW_DIM),
                       k >> shift);
}

/* 取 B 的第 k 行、第 col 列的元素所在的线程。f16 沿 N 两个半精度一个线程，
 * 所以列号折半；f32 与 8 位整数的线程号是 4k + col。 */
static nir_def *
cmat_b_lane(nir_builder *b, nir_def *col, unsigned k, bool packed_half)
{
   nir_def *col_half = packed_half ? nir_ushr_imm(b, col, 1) : col;
   return nir_iadd(b, nir_imm_int(b, k * PANVK_CMAT_HW_DIM), col_half);
}

/* f16 的 32 位寄存器沿 K 打包两个半精度，按 (k & 1) 取其中一个。 */
static nir_def *
cmat_unpack_half_k(nir_builder *b, nir_def *packed, unsigned k)
{
   return (k & 1) ? nir_unpack_half_2x16_split_y(b, packed)
                  : nir_unpack_half_2x16_split_x(b, packed);
}

/* f16 的 B 操作数沿 N 打包，列号在运行时才知道：奇数列右移 16 位、偶数列不移，
 * 再取低半。移位量必须是 (col & 1) × 16，即 0 或 16：NIR 的 ushr 只取移位量
 * 的低 5 位，后端的 RSHIFT_OR 只取它的最低字节，写成 (col & 1) << 16 时奇数列
 * 的移位量 0x10000 在两处都变成 0，奇数列会读到同一线程里偶数列的半字。 */
static nir_def *
cmat_unpack_half_col(nir_builder *b, nir_def *packed, nir_def *col)
{
   nir_def *shift = nir_imul_imm(b, nir_iand_imm(b, col, 1), 16);
   nir_def *half = nir_ushr(b, packed, shift);
   return nir_unpack_half_2x16_split_x(b, half);
}

static bool
lower_cmat_muladd_pan(nir_builder *b, nir_intrinsic_instr *intr)
{
   nir_def *a = intr->src[0].ssa;
   nir_def *b_mat = intr->src[1].ssa;
   nir_def *acc = intr->src[2].ssa;
   const nir_alu_type src_type = nir_intrinsic_src_type(intr);

   b->cursor = nir_before_instr(&intr->instr);

   nir_def *lane = nir_load_subgroup_invocation(b);
   nir_def *row = nir_udiv_imm(b, lane, PANVK_CMAT_HW_DIM);
   nir_def *col = nir_umod_imm(b, lane, PANVK_CMAT_HW_DIM);

   switch (src_type) {
   case nir_type_float32:
      /* 每个 k 一次乘加；A、B 都是每线程一个 32 位元素。 */
      for (unsigned k = 0; k < PANVK_CMAT_HW_DIM; k++) {
         nir_def *a_el = nir_shuffle(b, a, cmat_a_lane(b, row, k, false));
         nir_def *b_el = nir_shuffle(b, b_mat, cmat_b_lane(b, col, k, false));
         acc = nir_ffma(b, a_el, b_el, acc);
      }
      break;

   case nir_type_float16:
      /* A 沿 K、B 沿 N 各打包两个半精度，每线程一次取一个 K 元素。 */
      for (unsigned k = 0; k < PANVK_CMAT_HW_DIM; k++) {
         nir_def *a_packed = nir_shuffle(b, a, cmat_a_lane(b, row, k, true));
         nir_def *b_packed = nir_shuffle(b, b_mat, cmat_b_lane(b, col, k, true));
         nir_def *a_el = cmat_unpack_half_k(b, a_packed, k);
         nir_def *b_el = cmat_unpack_half_col(b, b_packed, col);
         acc = nir_ffma(b, a_el, b_el, acc);
      }
      break;

   case nir_type_int8:
      /* 每线程的 32 位寄存器是四个沿 K 的字节；一次点积覆盖四个 K 元素，四条
       * 点积加上 4 个线程列的洗牌共覆盖 K = 16。K = 4 的分块时上游把操作数
       * 补零到四个字节，点积同样只算到有值的那个字节。 */
      for (unsigned k = 0; k < PANVK_CMAT_HW_DIM; k++) {
         nir_def *a_el = nir_shuffle(b, a, cmat_a_lane(b, row, k, false));
         nir_def *b_el = nir_shuffle(b, b_mat, cmat_b_lane(b, col, k, false));
         acc = nir_sdot_4x8_iadd(b, a_el, b_el, acc);
      }
      break;

   case nir_type_uint8:
      for (unsigned k = 0; k < PANVK_CMAT_HW_DIM; k++) {
         nir_def *a_el = nir_shuffle(b, a, cmat_a_lane(b, row, k, false));
         nir_def *b_el = nir_shuffle(b, b_mat, cmat_b_lane(b, col, k, false));
         acc = nir_udot_4x8_uadd(b, a_el, b_el, acc);
      }
      break;

   default:
      /* bifrost_compile.c 只认这四种类型，走到这里说明上游降低给了别的类型。 */
      return false;
   }

   nir_def_replace(&intr->def, acc);
   return true;
}

static bool
lower_cmat_emul_intr(nir_builder *b, nir_intrinsic_instr *intr,
                     UNUSED void *data)
{
   if (intr->intrinsic != nir_intrinsic_cmat_muladd_pan)
      return false;

   return lower_cmat_muladd_pan(b, intr);
}

bool
panvk_nir_lower_cmat_emul(nir_shader *nir, unsigned arch, unsigned subgroup_size)
{
   /* v11 起有 MMUL，保留 cmat_muladd_pan，由 bifrost_compile 直接发出。 */
   if (arch >= 11)
      return false;

   if (nir->info.stage != MESA_SHADER_COMPUTE)
      return false;

   /* 线程号与 (行, 列) 的对应按 16 个线程的 4×4 网格写死。子组大小不是 16 时
    * 这套布局不成立；v9 起 pan_subgroup_size 恒为 16，这里只防御以后改开。 */
   assert(subgroup_size == 16);

   return nir_shader_intrinsics_pass(nir, lower_cmat_emul_intr,
                                     nir_metadata_control_flow, NULL);
}
