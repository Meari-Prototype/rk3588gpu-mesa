/*
 * Copyright © 2026 Meari
 * SPDX-License-Identifier: MIT
 */
// 文档：CMP-AI-BENCH、UMC-CC-COMP、VK-DEV-MEM

/*
 * rk3588gpu-win：暂存区（scratch，落在 Valhall 的线程栈 TLS 里）的大小与对齐，
 * 即 nir_lower_vars_to_scratch 的 size/align 回调。只依赖 glsl_types，主机单测直接
 * 包含本文件。
 *
 * 为什么不能用 glsl_get_vec4_size_align_bytes：它给每个标量、向量元素 16 字节的对齐，
 * 于是数组的元素步长一律扩成 16 字节。对 16 字节的元素无所谓，对 4 字节与 8 字节的
 * 元素是 4 倍、2 倍的放大，而 TLS 是按「每线程栈 × 每核实例数 × 核号范围」整块分配的
 * （见 panvk_tls_layout.h），放大后的栈按 2 的幂进位，一块就可能是几个 GiB：
 *
 *   llama.cpp 的 mul_mat_vecq（IQ1_S／IQ1_M 的 MMQ 路径）把两张查表放进局部变量
 *   iq1s_grid_const[1024]（uint，自然 4 KiB）与 iq1s_grid_gpu_const[2048]（uint，
 *   自然 8 KiB）。按 16 字节步长排是 1024 × 16 + 2048 × 16 = 49152 字节，按 2 的
 *   幂进位成每线程 64 KiB 的栈，本板 19 个核号 × 每核 2048 个实例 = 0x98000000 字节，
 *   比 GPU VA 堆里最大的空洞还大，vkEndCommandBuffer 失败。
 *   按自然步长排是 12288 字节，进位成 16 KiB 的栈，整块 0x26000000 字节。
 *
 * 打包 TLS 的约束只有一条：一次访存不能跨 16 字节的行（pan_emit_tls 固定选 packed
 * 寻址，行里依次放各线程槽的这 16 字节）。元素步长取自然大小时仍然成立的理由：
 *   - 元素步长 1、2、4、8、16 字节都整除 16，元素地址相对数组起点按步长对齐；数组
 *     起点只按元素自身对齐（4 字节的元素就排在 4 的倍数上），宽度不超过步长的访存
 *     因此不会跨行，16 字节宽的访存（vec4、结构体成员）只出现在 16 字节对齐的元素/
 *     成员上，而这些类型的对齐本身就是 16，变量基址跟着它排；
 *   - 整块的拷贝由 nir_lower_var_copies 按元素/成员展开，宽度不超过元素宽度，同上；
 *   - 溢出槽：bifrost_compile.c 先把它要用的 nir->scratch_size 向上对齐到 16 字节，
 *     再交给 bi_ra.c 当溢出槽起点（bi_ra 不再重复对齐这一处，只在末尾对齐整段）。
 * 元素自然大小不能整除 16 的类型（vec3 的 12 字节、成员拼起来不是 2 的幂的结构体、
 * 这些的数组）不满足上面这条，仍按 16 字节步长排，与改动之前相同。结构体一律按 16
 * 字节排：成员各自可能有 12 字节这种步长，逐成员放宽的收益抵不上核对的工作量。
 *
 * 两个回调的分工（见 nir_lower_scratch.c）：
 *   - variable_size_align 只用来判「变量大于 256 字节才搬进暂存区」；
 *   - scratch_layout_size_align 决定变量基址（var->data.location = ALIGN_POT(
 *     shader->scratch_size, var_align)）与访存偏移（nir_build_deref_offset 对
 *     **元素类型**再调一次，算元素步长）。
 * 这两处必须用同一套口径，否则第 i 个元素的末端会越过变量自己的那段暂存区：
 * T490 的页错误（0x1fb000000 / 0x1fb000100 / 0x1fb000900）就是元素步长被抬到 16、
 * 而变量大小按自然步长算出来的。所以布局和偏移都用
 * pan_scratch_element_size_align_bytes（下面的自然口径），pan_scratch_size_align_bytes
 * 只保留「整变量按 16 字节排」的记录口径，供阈值与需要它的调用点用。
 */

#ifndef PAN_SCRATCH_LAYOUT_H
#define PAN_SCRATCH_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>

#include "compiler/glsl_types.h"
#include "util/u_math.h"

/* 打包 TLS 的行宽：一次访存不能跨过 16 字节的边界 */
#define PAN_SCRATCH_TLS_ROW 16u

/* 自然步长下的类型布局。数组的元素步长是元素自然大小按元素自然对齐取整；标量与
 * 向量的对齐等于自身大小，所以元素的地址都落在自身的倍数上。 */
static inline void
pan_scratch_type_size_align(const struct glsl_type *type, unsigned *size,
                            unsigned *align)
{
   if (type == NULL) {
      *size = 0;
      *align = 1;
      return;
   }

   if (glsl_type_is_array(type)) {
      unsigned esize, ealign;

      pan_scratch_type_size_align(glsl_get_array_element(type), &esize, &ealign);
      *size = ALIGN_POT(esize, ealign) * glsl_get_length(type);
      *align = ealign;
      return;
   }

   if (glsl_type_is_struct_or_ifc(type)) {
      /* 成员之间的间隙由 16 字节步长填平，见文件头 */
      glsl_get_vec4_size_align_bytes(type, size, align);
      return;
   }

   glsl_get_natural_size_align_bytes(type, size, align);

   /* 元素自身也要满足「步长整除 16」：1、2、4、8、16 字节的标量与向量直接可用；
    * vec3（12 字节）、分量数更多的向量与 64 位元素的向量按 16 字节排 */
   if (*size > PAN_SCRATCH_TLS_ROW ||
       (PAN_SCRATCH_TLS_ROW % MAX2(*size, 1u)) != 0) {
      *size = ALIGN_POT(MAX2(*size, 1u), PAN_SCRATCH_TLS_ROW);
      *align = PAN_SCRATCH_TLS_ROW;
   }
}

/* nir_lower_vars_to_scratch 的 scratch_layout_size_align 回调：变量布局与访存偏移
 * 都用这一套自然布局——元素步长、结构体成员偏移、变量大小因此彼此自洽，第 i 个元素
 * 的末端一定 ≤ 变量大小。变量基址只按类型自身对齐（数组按元素对齐，结构体与 vec4
 * 按 16）；数组起点的 16 字节行首由「宽度不超过元素步长的访存不跨行」与
 * bifrost_compile.c 对 scratch_size 的对齐共同保证，见文件头。 */
static inline void
pan_scratch_element_size_align_bytes(const struct glsl_type *type, unsigned *size,
                                     unsigned *align)
{
   pan_scratch_type_size_align(type, size, align);
}

/* nir_lower_vars_to_scratch 的 variable_size_align 回调（只判 256 字节的阈值），
 * 同时也是「整变量按 16 字节排」的记录口径：16 字节的整块拷贝与行首对齐的访存按
 * 这一档算。变量布局本身走上面那个自然回调，理由见文件头。0 大小的类型不抬升。 */
static inline void
pan_scratch_size_align_bytes(const struct glsl_type *type, unsigned *size,
                             unsigned *align)
{
   pan_scratch_element_size_align_bytes(type, size, align);

   if (*size)
      *align = MAX2(*align, PAN_SCRATCH_TLS_ROW);
}

/* 打包 TLS 的一次向量访存是否落在同一个 16 字节行内。
 *
 * align_mul / align_offset 是 NIR 访存的对齐约定（偏移 % align_mul ==
 * align_offset % align_mul，且 0 <= align_offset < align_mul）；total_bytes
 * 是合并后的访存宽度。低位对齐（align_mul < 16）时偏移在 16 字节行内的最大
 * 余数是 (align_offset % align_mul) + (16 - align_mul)，按最坏情况判；对齐不小
 * 于 16 时偏移在行内的位置由 align_offset % 16 唯一确定。4 字节对齐的 4 B 访存
 * 余数最多 12，一定放下；对齐不足 16 时把 4 B 合并成 8 B 会因可能跨行而保守
 * 拒绝，常量偏移（对齐通常给到 ≥ 16，行内位置已知）仍可合并。 */
static inline bool
pan_scratch_tls_vec_row_fits(unsigned align_mul, unsigned align_offset,
                             unsigned total_bytes)
{
   if (align_mul == 0)
      align_mul = 1;

   unsigned max_row_offset;

   if (align_mul >= PAN_SCRATCH_TLS_ROW)
      max_row_offset = align_offset % PAN_SCRATCH_TLS_ROW;
   else
      max_row_offset = (align_offset % align_mul) +
                       (PAN_SCRATCH_TLS_ROW - align_mul);

   return max_row_offset + total_bytes <= PAN_SCRATCH_TLS_ROW;
}

/* bifrost_compile.c 里交给 nir_opt_load_store_vectorize 的回调，导出给主机
 * 单测走真实的向量化 pass（数据是完整 gpu_id 的指针，回调内按 pan_arch 判
 * Valhall 打包 TLS；不能用 pan_arch 之后的值再传进去，那不是 gpu_id）。 */
struct nir_intrinsic_instr;
bool bi_mem_vectorize_cb(unsigned align_mul, unsigned align_offset,
                         unsigned bit_size, unsigned num_components,
                         int64_t hole_size,
                         struct nir_intrinsic_instr *low,
                         struct nir_intrinsic_instr *high, void *data);

#endif
