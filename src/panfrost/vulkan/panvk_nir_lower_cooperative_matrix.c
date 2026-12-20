/*
 * Copyright © 2023 Bas Nieuwenhuizen
 * Copyright © 2024 Collabora, Ltd.
 * Copyright © 2026 Google LLC.
 * SPDX-License-Identifier: MIT
 */
// 文档：VK-CMD-CMAT

/* 由上游 mesa-main 的 panvk_nir_lower_cooperative_matrix.c 移植。
 *
 * 与上游的差异只有三处接口适配，逻辑逐段相同：
 *   - 本树的 nir_lower_cooperative_matrix_flexible_dimensions 收三个分块粒度参数，
 *     不收上游新版的 struct nir_lower_coopmat_args；
 *   - 本树的 cmat_* 内部指令没有 fp_math_ctrl 一项，上游那几处设置本降低不写；
 *   - 其余辅助函数（nir_pad_vector_imm_int、带步长的 nir_build_deref_cast、
 *     nir_replicate、nir_vector_extract/insert 等）本树已有，无需就地展开。
 */

#include "panvk_nir.h"
#include "nir_builder.h"
#include "util/hash_table.h"

/* MMUL 在 4×4 的线程网格上工作：每个线程持一个 32 位寄存器，沿 K 打包一个 fp32、
 * 两个 fp16（v2f16）或四个 int8（v4s8/v4u8）。 */
#define PANVK_CMAT_HW_DIM 4

struct lower_cmat_ctx {
   struct hash_table *type_mapping;
   unsigned subgroup_size;
   /* fp16 乘加的操作数沿列每线程打包两个（length >= 2）。没有 fp16 乘加的着色器
    * 保持每线程一个元素的自然布局，使 fp16 与 fp32 在逐元素运算（例如 cmat_convert）
    * 上仍然兼容。把 fp16 乘加与 fp16<->fp32 的 cmat_convert 混在同一个着色器里需要
    * 两种布局同时存在，但上报的 fp16 配置没有与 fp32 配置在形状与用途上重合的，
    * 因此合法着色器不会包含这种转换。 */
   bool fp16_packed;
};

/* 每个线程持有的矩阵元素个数（SPIR-V cmat 的 length）。 */
static unsigned
get_cmat_length(struct glsl_cmat_description desc,
                const struct lower_cmat_ctx *ctx)
{
   unsigned length = (desc.rows * desc.cols) / ctx->subgroup_size;

   /* fp16 乘加的操作数（A/B）沿列每线程打包两个，所以 4×4 的分块（16 个线程各
    * 一个元素）还需要一个每线程两个元素、铺在 8 个线程上的向量。累加器不打包，
    * 每线程一个元素：MMUL 的累加器在硬件上就是每线程一个 32 位寄存器，fp16 的
    * 累加矩阵在降低里扩到 f32 参与乘加、算完收敛回 f16（见 cmat_muladd 一处），
    * 所以长度与元素类型都不变。 */
   if (ctx->fp16_packed && desc.element_type == GLSL_TYPE_FLOAT16 &&
       desc.use != GLSL_CMAT_USE_ACCUMULATOR)
      length = MAX2(length, 2);

   return length;
}

static const struct glsl_type *
remap_matrix_type(struct lower_cmat_ctx *ctx, const struct glsl_type *orig)
{
   struct hash_entry *entry = _mesa_hash_table_search(ctx->type_mapping, orig);
   if (entry)
      return entry->data;

   const struct glsl_type *new_type = orig;
   const struct glsl_type *leaf = glsl_without_array(orig);

   if (glsl_type_is_cmat(leaf)) {
      struct glsl_cmat_description desc = *glsl_get_cmat_description(leaf);
      new_type = glsl_type_wrap_in_arrays(
         glsl_vector_type(desc.element_type, get_cmat_length(desc, ctx)), orig);
   }

   _mesa_hash_table_insert(ctx->type_mapping, orig, (void *)new_type);
   return new_type;
}

/* 就地重映射一个类型字段，返回是否改变。 */
static bool
remap_type_in_place(struct lower_cmat_ctx *ctx, const struct glsl_type **type)
{
   const struct glsl_type *new_type = remap_matrix_type(ctx, *type);
   if (new_type == *type)
      return false;

   *type = new_type;
   return true;
}

static struct glsl_cmat_description
cmat_src_desc(nir_src src)
{
   return *glsl_get_cmat_description(nir_src_as_deref(src)->type);
}

static nir_def *
load_cmat_src(nir_builder *b, nir_src src, const struct lower_cmat_ctx *ctx)
{
   nir_deref_instr *deref = nir_src_as_deref(src);
   struct glsl_cmat_description desc = *glsl_get_cmat_description(deref->type);

   return nir_build_load_deref(b, get_cmat_length(desc, ctx),
                               glsl_base_type_bit_size(desc.element_type),
                               &deref->def, 0);
}

static void
store_cmat_src(nir_builder *b, nir_src dst, nir_def *val)
{
   nir_store_deref(b, nir_src_as_deref(dst), val, ~0);
}

/* 每个线程持 `length` 个矩阵元素。4×4 的分块是一个元素（缓冲的指针目标可以是
 * 向量，按多分量读）。更宽的分块把多出的元素沿 K 铺开（A 沿列、B 沿行），步长为
 * PANVK_CMAT_HW_DIM：每个线程的分量 s 构成分块的 K 切片 s，已经是 MMUL 的操作数
 * 布局；形状相同的分块在不同元素类型之间保持逐元素兼容，供 cmat_convert 使用。 */
static bool
lower_cmat_load_store(nir_builder *b, nir_intrinsic_instr *intr,
                      const struct lower_cmat_ctx *ctx)
{
   const bool is_load = intr->intrinsic == nir_intrinsic_cmat_load;
   const struct glsl_cmat_description desc = cmat_src_desc(intr->src[!is_load]);
   const bool row_major = nir_intrinsic_matrix_layout(intr) == GLSL_MATRIX_LAYOUT_ROW_MAJOR;
   const unsigned length = get_cmat_length(desc, ctx);
   nir_deref_instr *deref = nir_src_as_deref(intr->src[is_load]);

   /* 缓冲的指针目标的字节数。指针目标不必是矩阵的元素类型：fp16 的协作矩阵可以
    * 从一个 32 位整数类型的目标读（两个半精度打包成一个字，ncnn 的 *_cm.comp
    * 一族把 A、B、C 的缓冲声明成 uvec2 数组）。行距以指针目标为单位，下面两条
    * 路径都按"目标的字节数"换算。 */
   const unsigned elem_size_B = glsl_base_type_bit_size(desc.element_type) / 8;
   const unsigned ptr_size_B = glsl_get_bit_size(deref->type) / 8 *
                               glsl_get_vector_elements(deref->type);

   nir_def *lane = nir_load_subgroup_invocation(b);

   if (length == 1) {
      const unsigned ptr_stride = ptr_size_B;
      deref = nir_build_deref_cast(b, &deref->def, deref->modes, deref->type,
                                   ptr_stride);
      const unsigned idx_bits = deref->def.bit_size;

      nir_def *col = nir_umod_imm(b, lane, desc.cols);
      nir_def *row = nir_udiv_imm(b, lane, desc.cols);
      if (row_major) {
         nir_def *tmp = col;
         col = row;
         row = tmp;
      }
      nir_def *stride = nir_u2uN(b, intr->src[2].ssa, idx_bits);
      col = nir_imul(b, nir_u2uN(b, col, idx_bits), stride);
      row = nir_u2uN(b, row, idx_bits);

      nir_deref_instr *e = nir_build_deref_ptr_as_array(b, deref, col);
      e = nir_build_deref_cast(b, &e->def, deref->modes,
                               glsl_scalar_type(desc.element_type),
                               elem_size_B);
      e = nir_build_deref_ptr_as_array(b, e, row);

      if (is_load)
         store_cmat_src(b, intr->src[0], nir_load_deref(b, e));
      else
         nir_store_deref(b, e,
                         load_cmat_src(b, intr->src[!is_load], ctx),
                         ~0);

      nir_instr_remove(&intr->instr);
      return true;
   }

   const bool pack_rows = desc.use == GLSL_CMAT_USE_B;
   const struct glsl_type *elem_type = glsl_scalar_type(desc.element_type);
   deref = nir_build_deref_cast(b, &deref->def, deref->modes, elem_type,
                                elem_size_B);

   const unsigned idx_bits = deref->def.bit_size;
   /* 行距以指针目标为单位，换算成我们寻址的标量元素：目标的字节数除以元素的
    * 字节数（uvec2 目标是 4 个 fp16、uint 目标是 2 个；标量的 fp16 目标是 1 个）。
    * 取目标的向量分量数只对"分量就是矩阵元素类型"的目标成立，fp16 从 32 位整数
    * 目标读时差两倍。目标比元素还窄时按一个元素算。 */
   const unsigned stride_scale = MAX2(ptr_size_B / elem_size_B, 1);
   nir_def *stride =
      nir_imul_imm(b, nir_u2uN(b, intr->src[2].ssa, idx_bits), stride_scale);

   nir_def *g0 = nir_udiv_imm(b, lane, PANVK_CMAT_HW_DIM);
   nir_def *g1 = nir_umod_imm(b, lane, PANVK_CMAT_HW_DIM);

   /* fp16 乘加的操作数是 4×4 的分块，每线程两个相邻的列：元素 (R,C) 落在
    * 线程 4R + C/2、半字 C&1。16 个线程里用到 8 个。把 g1 按掩码取，未用到的
    * 线程地址仍落在界内。 */
   const bool fp16_operand =
      ctx->fp16_packed && desc.element_type == GLSL_TYPE_FLOAT16;

   nir_def *elems[NIR_MAX_VEC_COMPONENTS];
   if (!is_load) {
      nir_def *src = load_cmat_src(b, intr->src[!is_load], ctx);
      for (unsigned p = 0; p < length; p++)
         elems[p] = nir_channel(b, src, p);
   }

   for (unsigned p = 0; p < length; p++) {
      nir_def *row, *col;
      if (fp16_operand) {
         nir_def *cg = nir_iand_imm(b, g1, (desc.cols / 2) - 1);
         row = g0;
         col = nir_iadd_imm(b, nir_imul_imm(b, cg, 2), p);
      } else {
         nir_def *base = pack_rows ? g0 : g1;
         nir_def *off = nir_iadd_imm(b, base, p * PANVK_CMAT_HW_DIM);
         row = pack_rows ? off : g0;
         col = pack_rows ? g1 : off;
      }

      nir_def *outer = row_major ? row : col;
      nir_def *inner = row_major ? col : row;
      nir_def *idx =
         nir_iadd(b, nir_imul(b, nir_u2uN(b, outer, idx_bits), stride),
                  nir_u2uN(b, inner, idx_bits));

      nir_deref_instr *e = nir_build_deref_ptr_as_array(b, deref, idx);

      if (is_load)
         elems[p] = nir_load_deref(b, e);
      else
         nir_store_deref(b, e, elems[p], ~0);
   }

   if (is_load)
      store_cmat_src(b, intr->src[0], nir_vec(b, elems, length));

   nir_instr_remove(&intr->instr);
   return true;
}

static bool
lower_cmat_instr(nir_builder *b, nir_instr *instr, struct lower_cmat_ctx *ctx)
{
   /* 重映射解引用的类型。按逆序处理，下面的内部指令读描述时仍看到带 cmat 类型的
    * 解引用。 */
   if (instr->type == nir_instr_type_deref) {
      nir_deref_instr *deref = nir_instr_as_deref(instr);
      return remap_type_in_place(ctx, &deref->type);
   }

   if (instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
   b->cursor = nir_before_instr(instr);

   switch (intr->intrinsic) {
   case nir_intrinsic_cmat_construct: {
      nir_def *r = nir_replicate(
         b, intr->src[1].ssa,
         get_cmat_length(cmat_src_desc(intr->src[0]), ctx));
      store_cmat_src(b, intr->src[0], r);
      nir_instr_remove(instr);
      return true;
   }

   case nir_intrinsic_cmat_length: {
      const unsigned length = get_cmat_length(nir_intrinsic_cmat_desc(intr), ctx);
      nir_def_replace(&intr->def, nir_imm_int(b, length));
      return true;
   }

   case nir_intrinsic_cmat_extract: {
      nir_def *mat = load_cmat_src(b, intr->src[0], ctx);
      nir_def *elem = nir_vector_extract(b, mat, intr->src[1].ssa);
      nir_def_replace(&intr->def, elem);
      return true;
   }

   case nir_intrinsic_cmat_insert: {
      nir_def *mat = load_cmat_src(b, intr->src[2], ctx);
      nir_def *r = nir_vector_insert(b, mat, intr->src[1].ssa, intr->src[3].ssa);
      store_cmat_src(b, intr->src[0], r);
      nir_instr_remove(instr);
      return true;
   }

   case nir_intrinsic_cmat_copy: {
      nir_build_copy_deref(b, intr->src[0].ssa, intr->src[1].ssa);
      nir_instr_remove(instr);
      return true;
   }

   case nir_intrinsic_cmat_load:
   case nir_intrinsic_cmat_store:
      return lower_cmat_load_store(b, intr, ctx);

   case nir_intrinsic_cmat_muladd: {
      struct glsl_cmat_description a_desc = cmat_src_desc(intr->src[1]);
      unsigned bits = glsl_base_type_bit_size(a_desc.element_type);

      nir_def *a = load_cmat_src(b, intr->src[1], ctx);
      nir_def *b_mat = load_cmat_src(b, intr->src[2], ctx);
      nir_def *acc = load_cmat_src(b, intr->src[3], ctx);

      /* MMUL 的累加器是每线程一个 fp32 寄存器：v11 的 bi_mmul_v2f16_to 与 v10
       * 模拟（panvk_nir_lower_cmat_emul.c）里的 ffma 都按 32 位取 C、出 D。累加
       * 矩阵是 fp16 时先扩到 f32 参与乘加，算完再收敛回 f16 存回原变量，降低之后
       * 的 store 才与变量的位宽一致。fp16 的两个操作数相乘在 f32 里精确（最多 22
       * 位有效位），这一步不丢精度；目的位宽保持 32 位、不取 16 位（模拟里 16 位
       * 会退化成 fp16 累加、每个 K 舍入一次），只多两条转换指令。 */
      const bool acc_f16 =
         cmat_src_desc(intr->src[3]).element_type == GLSL_TYPE_FLOAT16;
      if (acc_f16)
         acc = nir_build_alu1(b, nir_op_f2f32, acc);

      /* 乘法的符号取 MulAdd 操作数上的，不取声明的元素类型：
       * matrixmuladd_cross 声明的符号与乘法相反。 */
      nir_alu_type type;
      if (bits == 8) {
         const bool a_signed = nir_intrinsic_cmat_signed_mask(intr) & NIR_CMAT_A_SIGNED;
         type = a_signed ? nir_type_int8 : nir_type_uint8;
      } else {
         type = nir_type_float | bits;
      }

      if (bits == 32 && a->num_components > 1) {
         /* 分块比 4×4×4 的 fp32 MMUL 宽。每个线程的分量 s 在操作数布局里是
          * K 切片 s，所以在累加器上每个切片串一次 MMUL。 */
         for (unsigned s = 0; s < a->num_components; s++) {
            acc = nir_cmat_muladd_pan(b, nir_channel(b, a, s),
                                      nir_channel(b, b_mat, s), acc,
                                      .src_type = type);
         }
      } else {
         /* 每个线程的元素向量打包进一个 32 位的 MMUL 操作数寄存器（fp16 沿列
          * 打包两个、int8 沿 K 打包四个、fp32 本来就是 32 位）。比 4×4×16 的
          * MMUL 窄的 int8 分块把没用的字节补零，v4s8/v4u8 的点积忽略它们。
          * 累加器 C 与结果 D 在 MMUL 里是 32 位的 fp32/int32。 */
         if (bits == 8 && a->num_components < 4) {
            a = nir_pad_vector_imm_int(b, a, 0, 4);
            b_mat = nir_pad_vector_imm_int(b, b_mat, 0, 4);
         }
         acc = nir_cmat_muladd_pan(b, nir_pack_bits(b, a, 32),
                                   nir_pack_bits(b, b_mat, 32), acc,
                                   .src_type = type);
      }

      /* 结果矩阵是 fp16 时收敛回 f16：MMUL 的 D 是 32 位的 fp32。 */
      if (cmat_src_desc(intr->src[0]).element_type == GLSL_TYPE_FLOAT16)
         acc = nir_build_alu1(b, nir_op_f2f16, acc);

      store_cmat_src(b, intr->src[0], acc);
      nir_instr_remove(instr);
      return true;
   }

   /* 三种运算只有第二个操作数不同：一元没有，二元再读一个矩阵，标量直接取一个
    * 标量值。 */
   case nir_intrinsic_cmat_unary_op:
   case nir_intrinsic_cmat_binary_op:
   case nir_intrinsic_cmat_scalar_op: {
      nir_def *a = load_cmat_src(b, intr->src[1], ctx);

      nir_def *r;
      if (intr->intrinsic == nir_intrinsic_cmat_unary_op) {
         r = nir_build_alu1(b, nir_intrinsic_alu_op(intr), a);
      } else {
         nir_def *y = intr->intrinsic == nir_intrinsic_cmat_binary_op
                         ? load_cmat_src(b, intr->src[2], ctx)
                         : intr->src[2].ssa;
         r = nir_build_alu2(b, nir_intrinsic_alu_op(intr), a, y);
      }

      store_cmat_src(b, intr->src[0], r);
      nir_instr_remove(instr);
      return true;
   }

   case nir_intrinsic_cmat_bitcast: {
      store_cmat_src(b, intr->src[0],
                     load_cmat_src(b, intr->src[1], ctx));
      nir_instr_remove(instr);
      return true;
   }

   case nir_intrinsic_cmat_convert: {
      struct glsl_cmat_description dst = cmat_src_desc(intr->src[0]);
      struct glsl_cmat_description src = cmat_src_desc(intr->src[1]);
      nir_def *ret = load_cmat_src(b, intr->src[1], ctx);

      if (dst.element_type != src.element_type) {
         nir_op op = nir_type_conversion_op(
            nir_get_nir_type_for_glsl_base_type(src.element_type),
            nir_get_nir_type_for_glsl_base_type(dst.element_type),
            nir_rounding_mode_undef);
         ret = nir_build_alu1(b, op, ret);
      }

      store_cmat_src(b, intr->src[0], ret);
      nir_instr_remove(instr);
      return true;
   }

   default:
      return false;
   }
}

static bool
lower_cmat_impl(nir_function_impl *impl, struct lower_cmat_ctx *ctx)
{
   bool progress = false;

   nir_foreach_function_temp_variable(var, impl) {
      if (remap_type_in_place(ctx, &var->type))
         progress = true;
   }

   nir_builder b = nir_builder_create(impl);
   nir_foreach_block_reverse_safe(block, impl) {
      nir_foreach_instr_reverse_safe(instr, block) {
         if (lower_cmat_instr(&b, instr, ctx))
            progress = true;
      }
   }

   return nir_progress(progress, impl, nir_metadata_control_flow);
}

struct cmat_muladd_info {
   bool any_8bit;
   bool any_fp16;
};

static struct cmat_muladd_info
gather_cmat_muladd_info(nir_shader *nir)
{
   struct cmat_muladd_info info = { false, false };

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type != nir_instr_type_intrinsic)
               continue;

            nir_intrinsic_instr *intr = nir_instr_as_intrinsic(instr);
            if (intr->intrinsic != nir_intrinsic_cmat_muladd)
               continue;

            struct glsl_cmat_description a = cmat_src_desc(intr->src[1]);
            if (glsl_base_type_bit_size(a.element_type) == 8)
               info.any_8bit = true;
            if (a.element_type == GLSL_TYPE_FLOAT16)
               info.any_fp16 = true;
         }
      }
   }

   return info;
}

static bool
cmat_k_dim_divisible(const struct glsl_type *type, unsigned k)
{
   type = glsl_without_array(type);
   if (!glsl_type_is_cmat(type))
      return true;

   const struct glsl_cmat_description *desc = glsl_get_cmat_description(type);
   switch (desc->use) {
   case GLSL_CMAT_USE_A:
      return desc->cols % k == 0;
   case GLSL_CMAT_USE_B:
      return desc->rows % k == 0;
   default:
      return true;
   }
}

static bool
shader_cmat_k_dims_divisible(nir_shader *nir, unsigned k)
{
   nir_foreach_variable_with_modes(var, nir, nir_var_shader_temp) {
      if (!cmat_k_dim_divisible(var->type, k))
         return false;
   }

   nir_foreach_function_impl(impl, nir) {
      nir_foreach_function_temp_variable(var, impl) {
         if (!cmat_k_dim_divisible(var->type, k))
            return false;
      }
   }

   return true;
}

/* int8 的 MMUL 沿 K 收缩 16 个元素（v4s8/v4u8 的点积），fp32 与 fp16 的收缩 4 个。
 * 所有矩阵按同一个粒度切分，使 cmat_convert 的两侧总是切成同样的分块。着色器做
 * 8 位整数的乘法、且每个矩阵的 K 维都允许这种切分时用 K = 16：fp32 乘加这时对分块
 * 的每个 K 切片各发一次 MMUL，K = 4 的 int8 乘加把操作数补零。fp16 乘加的操作数
 * 布局只覆盖 4×4 分块，所以 fp16 乘加保持 K = 4。 */
static unsigned
panvk_cmat_k_gran(nir_shader *nir, struct cmat_muladd_info muladd)
{
   const unsigned k_wide = 4 * PANVK_CMAT_HW_DIM;

   if (muladd.any_8bit && !muladd.any_fp16 &&
       shader_cmat_k_dims_divisible(nir, k_wide))
      return k_wide;

   return PANVK_CMAT_HW_DIM;
}

bool
panvk_nir_lower_cooperative_matrix(nir_shader *nir, unsigned subgroup_size)
{
   if (nir->info.stage != MESA_SHADER_COMPUTE ||
       !nir->info.cs.has_cooperative_matrix)
      return false;

   struct cmat_muladd_info muladd = gather_cmat_muladd_info(nir);
   bool progress = nir_lower_cooperative_matrix_flexible_dimensions(
      nir, PANVK_CMAT_HW_DIM, PANVK_CMAT_HW_DIM,
      panvk_cmat_k_gran(nir, muladd));

   if (progress) {
      NIR_PASS(_, nir, nir_opt_deref);
      NIR_PASS(_, nir, nir_opt_dce);
      NIR_PASS(_, nir, nir_remove_dead_variables, nir_var_function_temp | nir_var_shader_temp, NULL);
   }

   struct lower_cmat_ctx ctx = {
      .type_mapping = _mesa_pointer_hash_table_create(NULL),
      .subgroup_size = subgroup_size,
      .fp16_packed = muladd.any_fp16,
   };

   nir_foreach_variable_with_modes(var, nir, nir_var_shader_temp) {
      if (remap_type_in_place(&ctx, &var->type))
         progress = true;
   }

   nir_foreach_function_impl(impl, nir) {
      if (lower_cmat_impl(impl, &ctx))
         progress = true;
   }

   _mesa_hash_table_destroy(ctx.type_mapping, NULL);
   return progress;
}
