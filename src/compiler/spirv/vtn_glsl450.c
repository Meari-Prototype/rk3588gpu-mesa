/*
 * Copyright © 2015 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS
 * IN THE SOFTWARE.
 */

#include <math.h>

#include "nir/nir_builtin_builder.h"

#include "vtn_private.h"
#include "GLSL.std.450.h"

#ifndef M_PIf
#define M_PIf   ((float) M_PI)
#endif
#ifndef M_PI_2f
#define M_PI_2f ((float) M_PI_2)
#endif
#ifndef M_PI_4f
#define M_PI_4f ((float) M_PI_4)
#endif

static nir_def *build_det(nir_builder *b, nir_def **col, unsigned cols);

/* Computes the determinate of the submatrix given by taking src and
 * removing the specified row and column.
 */
static nir_def *
build_mat_subdet(struct nir_builder *b, struct nir_def **src,
                 unsigned size, unsigned row, unsigned col)
{
   assert(row < size && col < size);
   if (size == 2) {
      return nir_channel(b, src[1 - col], 1 - row);
   } else {
      /* Swizzle to get all but the specified row */
      unsigned swiz[NIR_MAX_VEC_COMPONENTS] = {0};
      for (unsigned j = 0; j < 3; j++)
         swiz[j] = j + (j >= row);

      /* Grab all but the specified column */
      nir_def *subcol[3];
      for (unsigned j = 0; j < size; j++) {
         if (j != col) {
            subcol[j - (j > col)] = nir_swizzle(b, src[j], swiz, size - 1);
         }
      }

      return build_det(b, subcol, size - 1);
   }
}

static nir_def *
build_det(nir_builder *b, nir_def **col, unsigned size)
{
   assert(size <= 4);
   nir_def *subdet[4];
   for (unsigned i = 0; i < size; i++)
      subdet[i] = build_mat_subdet(b, col, size, i, 0);

   nir_def *prod = nir_fmul(b, col[0], nir_vec(b, subdet, size));

   nir_def *result = NULL;
   for (unsigned i = 0; i < size; i += 2) {
      nir_def *term;
      if (i + 1 < size) {
         term = nir_fsub(b, nir_channel(b, prod, i),
                            nir_channel(b, prod, i + 1));
      } else {
         term = nir_channel(b, prod, i);
      }

      result = result ? nir_fadd(b, result, term) : term;
   }

   return result;
}

static nir_def *
build_mat_det(struct vtn_builder *b, struct vtn_ssa_value *src)
{
   unsigned size = vtn_type_get_matrix_columns(src->type);

   nir_def *cols[4];
   for (unsigned i = 0; i < size; i++)
      cols[i] = src->elems[i]->def;

   return build_det(&b->nb, cols, size);
}

static struct vtn_ssa_value *
matrix_inverse(struct vtn_builder *b, struct vtn_ssa_value *src)
{
   nir_def *adj_col[4];
   unsigned size = vtn_type_get_matrix_columns(src->type);

   nir_def *cols[4];
   for (unsigned i = 0; i < size; i++)
      cols[i] = src->elems[i]->def;

   /* Build up an adjugate matrix */
   for (unsigned c = 0; c < size; c++) {
      nir_def *elem[4];
      for (unsigned r = 0; r < size; r++) {
         elem[r] = build_mat_subdet(&b->nb, cols, size, c, r);

         if ((r + c) % 2)
            elem[r] = nir_fneg(&b->nb, elem[r]);
      }

      adj_col[c] = nir_vec(&b->nb, elem, size);
   }

   nir_def *det_inv = nir_frcp(&b->nb, build_det(&b->nb, cols, size));

   struct vtn_ssa_value *val = vtn_create_ssa_value(b, src->type);
   for (unsigned i = 0; i < size; i++)
      val->elems[i]->def = nir_fmul(&b->nb, adj_col[i], det_inv);

   return val;
}

/**
 * Approximate asin(x) by the piecewise formula:
 * for |x| < 0.5, asin~(x) = x * (1 + x²(pS0 + x²(pS1 + x²*pS2)) / (1 + x²*qS1))
 * for |x| ≥ 0.5, asin~(x) = sign(x) * (π/2 - sqrt(1 - |x|) * (π/2 + |x|(π/4 - 1 + |x|(p0 + |x|p1))))
 *
 * The latter is correct to first order at x=0 and x=±1 regardless of the p
 * coefficients but can be made second-order correct at both ends by selecting
 * the fit coefficients appropriately.  Different p coefficients can be used
 * in the asin and acos implementation to minimize some relative error metric
 * in each case.
 */
static nir_def *
build_asin(nir_builder *b, nir_def *x, float p0, float p1, bool piecewise)
{
   if (x->bit_size == 16) {
      /* The polynomial approximation isn't precise enough to meet half-float
       * precision requirements. Alternatively, we could implement this using
       * the formula:
       *
       * asin(x) = atan2(x, sqrt(1 - x*x))
       *
       * But that is very expensive, so instead we just do the polynomial
       * approximation in 32-bit math and then we convert the result back to
       * 16-bit.
       */
      nir_def *result =
         nir_f2f16(b, build_asin(b, nir_f2f32(b, x), p0, p1, piecewise));

      return result;
   }
   nir_def *one = nir_imm_floatN_t(b, 1.0f, x->bit_size);
   nir_def *half = nir_imm_floatN_t(b, 0.5f, x->bit_size);
   nir_def *abs_x = nir_fabs(b, x);

   nir_def *p0_plus_xp1 = nir_ffma_imm12(b, abs_x, p1, p0);

   nir_def *expr_tail =
      nir_ffma_imm2(b, abs_x,
                       nir_ffma_imm2(b, abs_x, p0_plus_xp1, M_PI_4f - 1.0f),
                       M_PI_2f);

   nir_def *result0 = nir_fmul(b, nir_fsign(b, x),
                      nir_a_minus_bc(b, nir_imm_floatN_t(b, M_PI_2f, x->bit_size),
                                        nir_fsqrt(b, nir_fsub(b, one, abs_x)),
                                        expr_tail));
   if (piecewise) {
      /* approximation for |x| < 0.5 */
      const float pS0 =  1.6666586697e-01f;
      const float pS1 = -4.2743422091e-02f;
      const float pS2 = -8.6563630030e-03f;
      const float qS1 = -7.0662963390e-01f;

      nir_def *x2 = nir_fmul(b, x, x);
      nir_def *p = nir_fmul(b,
                                x2,
                                nir_ffma_imm2(b, x2,
                                                 nir_ffma_imm12(b, x2, pS2, pS1),
                                                 pS0));

      nir_def *q = nir_ffma_imm1(b, x2, qS1, one);
      nir_def *result1 = nir_ffma(b, x, nir_fdiv(b, p, q), x);
      return nir_bcsel(b, nir_flt(b, abs_x, half), result1, result0);
   } else {
      return result0;
   }
}

static nir_op
vtn_nir_alu_op_for_spirv_glsl_opcode(struct vtn_builder *b,
                                     enum GLSLstd450 opcode,
                                     unsigned execution_mode,
                                     bool *exact)
{
   *exact = false;
   switch (opcode) {
   case GLSLstd450Round:         return nir_op_fround_even;
   case GLSLstd450RoundEven:     return nir_op_fround_even;
   case GLSLstd450Trunc:         return nir_op_ftrunc;
   case GLSLstd450FAbs:          return nir_op_fabs;
   case GLSLstd450SAbs:          return nir_op_iabs;
   case GLSLstd450FSign:         return nir_op_fsign;
   case GLSLstd450SSign:         return nir_op_isign;
   case GLSLstd450Floor:         return nir_op_ffloor;
   case GLSLstd450Ceil:          return nir_op_fceil;
   case GLSLstd450Fract:         return nir_op_ffract;
   case GLSLstd450Sin:           return nir_op_fsin;
   case GLSLstd450Cos:           return nir_op_fcos;
   case GLSLstd450Pow:           return nir_op_fpow;
   case GLSLstd450Exp2:          return nir_op_fexp2;
   case GLSLstd450Log2:          return nir_op_flog2;
   case GLSLstd450Sqrt:          return nir_op_fsqrt;
   case GLSLstd450InverseSqrt:   return nir_op_frsq;
   case GLSLstd450NMin:          *exact = true; return nir_op_fmin;
   case GLSLstd450FMin:          return nir_op_fmin;
   case GLSLstd450UMin:          return nir_op_umin;
   case GLSLstd450SMin:          return nir_op_imin;
   case GLSLstd450NMax:          *exact = true; return nir_op_fmax;
   case GLSLstd450FMax:          return nir_op_fmax;
   case GLSLstd450UMax:          return nir_op_umax;
   case GLSLstd450SMax:          return nir_op_imax;
   case GLSLstd450FMix:          return nir_op_flrp;
   case GLSLstd450Fma:           return nir_op_ffma;
   case GLSLstd450FindILsb:      return nir_op_find_lsb;
   case GLSLstd450FindSMsb:      return nir_op_ifind_msb;
   case GLSLstd450FindUMsb:      return nir_op_ufind_msb;

   /* Packing/Unpacking functions */
   case GLSLstd450PackSnorm4x8:     return nir_op_pack_snorm_4x8;
   case GLSLstd450PackUnorm4x8:     return nir_op_pack_unorm_4x8;
   case GLSLstd450PackSnorm2x16:    return nir_op_pack_snorm_2x16;
   case GLSLstd450PackUnorm2x16:    return nir_op_pack_unorm_2x16;
   case GLSLstd450PackHalf2x16:     return nir_op_pack_half_2x16;
   case GLSLstd450PackDouble2x32:   return nir_op_pack_64_2x32;
   case GLSLstd450UnpackSnorm4x8:   return nir_op_unpack_snorm_4x8;
   case GLSLstd450UnpackUnorm4x8:   return nir_op_unpack_unorm_4x8;
   case GLSLstd450UnpackSnorm2x16:  return nir_op_unpack_snorm_2x16;
   case GLSLstd450UnpackUnorm2x16:  return nir_op_unpack_unorm_2x16;
   case GLSLstd450UnpackHalf2x16:   return nir_op_unpack_half_2x16;
   case GLSLstd450UnpackDouble2x32: return nir_op_unpack_64_2x32;

   default:
      vtn_fail("No NIR equivalent");
   }
}

static void
vtn_glsl450_store_component(struct vtn_builder *b,
                            struct vtn_pointer *ptr,
                            nir_def *idx,
                            nir_def *value)
{
   nir_deref_instr *deref = vtn_pointer_to_deref(b, ptr);
   idx = nir_u2uN(&b->nb, idx, deref->def.bit_size);
   nir_deref_instr *elem = nir_build_deref_array(&b->nb, deref, idx);

   nir_store_deref_with_access(&b->nb, elem, value, 0x1,
                               ptr->access | ptr->type->pointed->access);
}

static nir_def *
vtn_glsl450_convert_frexp_exp(struct vtn_builder *b, nir_def *exp,
                              const struct vtn_type *type)
{
   return nir_i2iN(&b->nb, exp,
                   glsl_get_bit_size(glsl_get_scalar_type(type->type)));
}

static void
vtn_glsl450_modf_parts(struct vtn_builder *b, nir_def *src,
                       nir_def **frac_out, nir_def **whole_out)
{
   nir_def *inf = nir_imm_floatN_t(&b->nb, INFINITY, src->bit_size);
   nir_def *sign_bit =
      nir_imm_intN_t(&b->nb, (uint64_t)1 << (src->bit_size - 1),
                     src->bit_size);
   nir_def *signed_zero = nir_iand(&b->nb, src, sign_bit);
   nir_def *abs = nir_fabs(&b->nb, src);

   /* NaN input should produce a NaN results, and ±Inf input should provide
    * ±0 result.  The fmul(sign(x), ffract(x)) calculation will already
    * produce the expected NaN.  To get ±0, directly compare for equality
    * with Inf instead of using fisfinite (which is false for NaN).
    */
   *frac_out = nir_bcsel(&b->nb,
                         nir_ieq(&b->nb, abs, inf),
                         signed_zero,
                         nir_ior(&b->nb, signed_zero,
                                 nir_ffract(&b->nb, abs)));
   *whole_out = nir_ior(&b->nb, signed_zero, nir_ffloor(&b->nb, abs));
}

#define NIR_IMM_FP(n, v) (nir_imm_floatN_t(n, v, src[0]->bit_size))

static void
handle_glsl450_alu(struct vtn_builder *b, enum GLSLstd450 entrypoint,
                   const uint32_t *w, unsigned count)
{
   struct nir_builder *nb = &b->nb;
   const struct glsl_type *dest_type = vtn_get_type(b, w[1])->type;
   struct vtn_value *dest_val = vtn_untyped_value(b, w[2]);
   struct vtn_handler_ctx h = {0};

   bool mediump_16bit;
   switch (entrypoint) {
   case GLSLstd450PackSnorm4x8:
   case GLSLstd450PackUnorm4x8:
   case GLSLstd450PackSnorm2x16:
   case GLSLstd450PackUnorm2x16:
   case GLSLstd450PackHalf2x16:
   case GLSLstd450PackDouble2x32:
   case GLSLstd450UnpackSnorm4x8:
   case GLSLstd450UnpackUnorm4x8:
   case GLSLstd450UnpackSnorm2x16:
   case GLSLstd450UnpackUnorm2x16:
   case GLSLstd450UnpackHalf2x16:
   case GLSLstd450UnpackDouble2x32:
      /* Asking for relaxed precision snorm 4x8 pack results (for example)
       * doesn't even make sense.  The NIR opcodes have a fixed output size, so
       * no trying to reduce precision.
       */
      mediump_16bit = false;
      break;

   case GLSLstd450Frexp:
   case GLSLstd450FrexpStruct:
   case GLSLstd450Modf:
   case GLSLstd450ModfStruct:
      /* Not sure how to detect the ->elems[i] destinations on these in vtn_upconvert_value(). */
      mediump_16bit = false;
      break;

   default:
      mediump_16bit = b->options->mediump_16bit_alu &&
                      vtn_has_decoration(b, dest_val, SpvDecorationRelaxedPrecision);
      break;
   }

   unsigned num_inputs = count - 5;
   /* Modf 与 Frexp 的第二个操作数是存放第二个结果的指针，不是值，不交给
    * vtn_handler_ctx；它在下面的分支里单独写回。
    */
   if (entrypoint == GLSLstd450Modf || entrypoint == GLSLstd450Frexp)
      num_inputs = 1;
   vtn_handler_prepare(b, &h, w[1], w[2], &w[5], num_inputs);
   h.mediump_16bit = mediump_16bit;
   vtn_handler_start(b, &h);

   nir_def *src[3] = { NULL, };
   vtn_fail_if(num_inputs > ARRAY_SIZE(src),
               "GLSL.std.450 instructions can have at most %zu operands",
               ARRAY_SIZE(src));
   for (unsigned i = 0; i < num_inputs; i++)
      src[i] = h.srcs[i]->def;

   struct vtn_ssa_value *dest = h.dest;
   nir_def *def = NULL;

   if (b->exact || vtn_has_decoration(b, dest_val, SpvDecorationNoContraction))
      b->nb.fp_math_ctrl |= nir_fp_exact;
   switch (entrypoint) {
   case GLSLstd450Radians:
      def = nir_radians(nb, src[0]);
      break;
   case GLSLstd450Degrees:
      def = nir_degrees(nb, src[0]);
      break;
   case GLSLstd450Tan:
      def = nir_ftan(nb, src[0]);
      break;

   case GLSLstd450Modf:
   case GLSLstd450Frexp: {
      nir_def *secondary;

      if (entrypoint == GLSLstd450Modf) {
         vtn_glsl450_modf_parts(b, src[0], &def, &secondary);
      } else {
         def = nir_frexp_sig(nb, src[0]);
         secondary = nir_frexp_exp(nb, src[0]);
      }

      struct vtn_pointer *i_ptr = vtn_value(b, w[6], vtn_value_type_pointer)->pointer;
      if (entrypoint == GLSLstd450Frexp) {
         secondary = vtn_glsl450_convert_frexp_exp(b, secondary,
                                                   i_ptr->type->pointed);
      }

      if (h.lv.length > 0) {
         vtn_fail_if(i_ptr->type->pointed->base_type != vtn_base_type_long_vector ||
                     i_ptr->type->pointed->length != h.lv.length,
                     "The pointer operand of Modf/Frexp must point to the "
                     "same type as the first operand");
         vtn_glsl450_store_component(b, i_ptr, h.lv.idx, secondary);
      } else {
         struct vtn_ssa_value *out = vtn_create_ssa_value(b, i_ptr->type->pointed);
         out->def = secondary;
         vtn_variable_store(b, out, i_ptr, 0);
      }
      break;
   }

   case GLSLstd450ModfStruct: {
      nir_def *frac, *whole;
      vtn_assert(glsl_type_is_struct_or_ifc(dest_type));

      vtn_glsl450_modf_parts(b, src[0], &frac, &whole);

      if (dest->elems[0]->type->base_type == vtn_base_type_long_vector)
         nir_store_array_var(&b->nb, dest->elems[0]->var, h.lv.idx, frac, 1);
      else
         dest->elems[0]->def = frac;

      if (dest->elems[1]->type->base_type == vtn_base_type_long_vector)
         nir_store_array_var(&b->nb, dest->elems[1]->var, h.lv.idx, whole, 1);
      else
         dest->elems[1]->def = whole;
      break;
   }

   case GLSLstd450Step: {
      /* The SPIR-V Extended Instructions for GLSL spec says:
       *
       *    Result is 0.0 if x < edge; otherwise result is 1.0.
       *
       * Here src[1] is x, and src[0] is edge.  The direct implementation is
       *
       *    bcsel(src[1] < src[0], 0.0, 1.0)
       *
       * This is effectively b2f(!(src1 < src0)).  Previously this was
       * implemented using sge(src1, src0), but that produces incorrect
       * results for NaN.  Instead, we use the identity b2f(!x) = 1 - b2f(x).
       */
      const unsigned save_math_ctrl = nb->fp_math_ctrl;
      nb->fp_math_ctrl |= nir_fp_exact;

      nir_def *cmp = nir_slt(nb, src[1], src[0]);

      nb->fp_math_ctrl = save_math_ctrl;
      def = nir_fsub_imm(nb, 1.0f, cmp);
      break;
   }

   case GLSLstd450Exp:
      def = nir_fexp(nb, src[0]);
      break;

   case GLSLstd450Log:
      def = nir_flog(nb, src[0]);
      break;

   case GLSLstd450FClamp:
      def = nir_fclamp(nb, src[0], src[1], src[2]);
      break;
   case GLSLstd450NClamp: {
      const unsigned save_math_ctrl = nb->fp_math_ctrl;
      nb->fp_math_ctrl |= nir_fp_exact;

      def = nir_fclamp(nb, src[0], src[1], src[2]);

      nb->fp_math_ctrl = save_math_ctrl;
      break;
   }
   case GLSLstd450UClamp:
      def = nir_uclamp(nb, src[0], src[1], src[2]);
      break;
   case GLSLstd450SClamp:
      def = nir_iclamp(nb, src[0], src[1], src[2]);
      break;

   case GLSLstd450SmoothStep: {
      def = nir_smoothstep(nb, src[0], src[1], src[2]);
      break;
   }

   case GLSLstd450Sinh:
      /* 0.5 * (e^x - e^(-x)) */
      def =
         nir_fmul_imm(nb, nir_fsub(nb, nir_fexp(nb, src[0]),
                                       nir_fexp(nb, nir_fneg(nb, src[0]))),
                          0.5f);
      break;

   case GLSLstd450Cosh:
      /* 0.5 * (e^x + e^(-x)) */
      def =
         nir_fmul_imm(nb, nir_fadd(nb, nir_fexp(nb, src[0]),
                                       nir_fexp(nb, nir_fneg(nb, src[0]))),
                          0.5f);
      break;

   case GLSLstd450Tanh: {
      /* tanh(x) := (e^x - e^(-x)) / (e^x + e^(-x))
       *
       * We clamp x to [-10, +10] to avoid precision problems.  When x > 10,
       * e^x dominates the sum, e^(-x) is lost and tanh(x) is 1.0 for 32 bit
       * floating point.
       *
       * For 16-bit precision this we clamp x to [-4.2, +4.2].
       */
      const uint32_t bit_size = src[0]->bit_size;
      const double clamped_x = bit_size > 16 ? 10.0 : 4.2;
      nir_def *x = nir_fclamp(nb, src[0],
                                  nir_imm_floatN_t(nb, -clamped_x, bit_size),
                                  nir_imm_floatN_t(nb, clamped_x, bit_size));

      /* The clamping will filter out NaN values causing an incorrect result.
       * The comparison is carefully structured to get NaN result for NaN and
       * get -0 for -0.
       *
       *    result = abs(s) > 0.0 ? ... : s;
       */
      const unsigned save_math_ctrl = nb->fp_math_ctrl;

      nb->fp_math_ctrl |= nir_fp_exact;
      nir_def *is_regular = nir_flt(nb,
                                        nir_imm_floatN_t(nb, 0, bit_size),
                                        nir_fabs(nb, src[0]));

      /* The extra 1.0*s ensures that subnormal inputs are flushed to zero
       * when that is selected by the shader.
       */
      nir_def *flushed = nir_fmul(nb,
                                      src[0],
                                      nir_imm_floatN_t(nb, 1.0, bit_size));
      nb->fp_math_ctrl = save_math_ctrl;

      def = nir_bcsel(nb,
                      is_regular,
                      nir_fdiv(nb, nir_fsub(nb, nir_fexp(nb, x),
                                            nir_fexp(nb, nir_fneg(nb, x))),
                               nir_fadd(nb, nir_fexp(nb, x),
                                        nir_fexp(nb, nir_fneg(nb, x)))),
                      flushed);
      break;
   }

   case GLSLstd450Asinh:
      def = nir_fmul(nb, nir_fsign(nb, src[0]),
         nir_flog(nb, nir_fadd(nb, nir_fabs(nb, src[0]),
                      nir_fsqrt(nb, nir_ffma_imm2(nb, src[0], src[0], 1.0f)))));
      break;
   case GLSLstd450Acosh:
      def = nir_flog(nb, nir_fadd(nb, src[0],
         nir_fsqrt(nb, nir_ffma_imm2(nb, src[0], src[0], -1.0f))));
      break;
   case GLSLstd450Atanh: {
      def =
         nir_fmul_imm(nb, nir_flog(nb, nir_fdiv(nb, nir_fadd_imm(nb, src[0], 1.0),
                                       nir_fsub_imm(nb, 1.0, src[0]))),
                          0.5f);
      break;
   }

   case GLSLstd450Asin:
      def = build_asin(nb, src[0], 0.086566724, -0.03102955, true);
      break;

   case GLSLstd450Acos:
      def =
         nir_fsub_imm(nb, M_PI_2f,
                          build_asin(nb, src[0], 0.08132463, -0.02363318, false));
      break;

   case GLSLstd450Atan:
      def = nir_atan(nb, src[0]);
      break;

   case GLSLstd450Atan2:
      def = nir_atan2(nb, src[0], src[1]);
      break;

   case GLSLstd450Ldexp: {
      nir_def *exp = src[1];

      if (exp->bit_size == 64) {
         exp = nir_iclamp(nb, exp, nir_imm_intN_t(nb, INT32_MIN, 64),
                                   nir_imm_intN_t(nb, INT32_MAX, 64));
      }

      def = nir_ldexp(nb, src[0], nir_i2i32(nb, exp));
      break;
   }

   case GLSLstd450FrexpStruct: {
      vtn_assert(glsl_type_is_struct_or_ifc(dest_type));

      nir_def *sig = nir_frexp_sig(nb, src[0]);
      nir_def *exp = nir_frexp_exp(nb, src[0]);
      exp = vtn_glsl450_convert_frexp_exp(b, exp, dest->elems[1]->type);

      if (dest->elems[0]->type->base_type == vtn_base_type_long_vector)
         nir_store_array_var(&b->nb, dest->elems[0]->var, h.lv.idx, sig, 1);
      else
         dest->elems[0]->def = sig;

      if (dest->elems[1]->type->base_type == vtn_base_type_long_vector)
         nir_store_array_var(&b->nb, dest->elems[1]->var, h.lv.idx, exp, 1);
      else
         dest->elems[1]->def = exp;
      break;
   }

   default: {
      unsigned execution_mode =
         b->shader->info.float_controls_execution_mode;
      bool exact;
      nir_op op = vtn_nir_alu_op_for_spirv_glsl_opcode(b, entrypoint, execution_mode, &exact);
      /* don't override explicit decoration */
      if (exact)
         b->nb.fp_math_ctrl |= nir_fp_exact;
      def = nir_build_alu(&b->nb, op, src[0], src[1], src[2], NULL);
      break;
   }
   }
   b->nb.fp_math_ctrl = b->exact ? nir_fp_exact : nir_fp_fast_math;

   /* ModfStruct 与 FrexpStruct 的结果是结构，已在分支里写进 dest->elems；
    * def 与 elems 同在一个 union 里，不能再写 def。
    */
   if (!glsl_type_is_struct_or_ifc(dest_type))
      h.dest->def = def;
   vtn_push_ssa_value(b, w[2], vtn_handler_finish_value(b, &h));
}

static void
handle_glsl450_interpolation(struct vtn_builder *b, enum GLSLstd450 opcode,
                             const uint32_t *w, unsigned count)
{
   nir_intrinsic_op op;
   switch (opcode) {
   case GLSLstd450InterpolateAtCentroid:
      op = nir_intrinsic_interp_deref_at_centroid;
      break;
   case GLSLstd450InterpolateAtSample:
      op = nir_intrinsic_interp_deref_at_sample;
      break;
   case GLSLstd450InterpolateAtOffset:
      op = nir_intrinsic_interp_deref_at_offset;
      break;
   default:
      vtn_fail("Invalid opcode");
   }

   nir_intrinsic_instr *intrin = nir_intrinsic_instr_create(b->nb.shader, op);

   struct vtn_pointer *ptr =
      vtn_value(b, w[5], vtn_value_type_pointer)->pointer;
   nir_deref_instr *deref = vtn_pointer_to_deref(b, ptr);

   /* If the value we are interpolating has an index into a vector then
    * interpolate the vector and index the result of that instead. This is
    * necessary because the index will get generated as a series of nir_bcsel
    * instructions so it would no longer be an input variable.
    */
   const bool vec_array_deref = deref->deref_type == nir_deref_type_array &&
      glsl_type_is_vector(nir_deref_instr_parent(deref)->type);

   nir_deref_instr *vec_deref = NULL;
   if (vec_array_deref) {
      vec_deref = deref;
      deref = nir_deref_instr_parent(deref);
   }
   intrin->src[0] = nir_src_for_ssa(&deref->def);

   switch (opcode) {
   case GLSLstd450InterpolateAtCentroid:
      break;
   case GLSLstd450InterpolateAtSample:
   case GLSLstd450InterpolateAtOffset:
      intrin->src[1] = nir_src_for_ssa(vtn_get_nir_ssa(b, w[6]));
      break;
   default:
      vtn_fail("Invalid opcode");
   }

   intrin->num_components = glsl_get_vector_elements(deref->type);
   nir_def_init(&intrin->instr, &intrin->def,
                glsl_get_vector_elements(deref->type),
                glsl_get_bit_size(deref->type));

   nir_builder_instr_insert(&b->nb, &intrin->instr);

   nir_def *def = &intrin->def;
   if (vec_array_deref)
      def = nir_vector_extract(&b->nb, def, vec_deref->arr.index.ssa);

   vtn_push_nir_ssa(b, w[2], def);
}

static nir_def *
build_glsl450_dot(struct vtn_builder *b,
                  struct vtn_ssa_value *src0,
                  struct vtn_ssa_value *src1,
                  bool mediump_16bit)
{
   struct vtn_ssa_value *srcs[2] = { src0, src1 };
   const unsigned num_srcs = src1 ? 2 : 1;

   if (src0->type->base_type != vtn_base_type_long_vector) {
      if (mediump_16bit)
         vtn_downconvert_ssa_sources(b, srcs, num_srcs);

      return nir_fdot(&b->nb, srcs[0]->def,
                      src1 ? srcs[1]->def : srcs[0]->def);
   }

   struct vtn_reduction_ctx r = {0};
   r.mediump_16bit = mediump_16bit;
   vtn_reduction_prepare(b, &r, srcs, num_srcs);
   vtn_reduction_load_first(b, &r);

   nir_def *x = r.srcs[0]->def;
   nir_def *y = src1 ? r.srcs[1]->def : x;
   nir_def *initial = nir_fmul(&b->nb, x, y);

   const struct glsl_type *src_type = glsl_get_scalar_type(src0->type->type);
   const struct glsl_type *acc_type = mediump_16bit ?
      glsl_float16_type(src_type) : src_type;
   vtn_reduction_start(b, &r, acc_type, initial,
                       "long_vector_glsl450_dot_acc");

   x = r.srcs[0]->def;
   y = src1 ? r.srcs[1]->def : x;
   vtn_reduction_update(b, &r,
                        nir_ffma(&b->nb, x, y,
                                 vtn_reduction_accumulator(b, &r)));

   return vtn_reduction_finish(b, &r);
}

static nir_def *
build_glsl450_dot_op(nir_builder *nb, enum GLSLstd450 opcode,
                     nir_def *src[3], nir_def *dot)
{
   switch (opcode) {
   case GLSLstd450Normalize:
      return nir_fdiv(nb, src[0], nir_fsqrt(nb, dot));

   case GLSLstd450FaceForward:
      return nir_bcsel(nb, nir_flt(nb, dot, NIR_IMM_FP(nb, 0.0)),
                       src[0], nir_fneg(nb, src[0]));

   case GLSLstd450Reflect:
      /* I - 2 * dot(N, I) * N */
      return nir_a_minus_bc(nb, src[0],
                                src[1],
                                nir_fmul(nb, dot,
                                             NIR_IMM_FP(nb, 2.0)));

   case GLSLstd450Refract: {
      nir_def *I = src[0];
      nir_def *N = src[1];
      nir_def *eta = src[2];
      nir_def *n_dot_i = dot;
      nir_def *one = NIR_IMM_FP(nb, 1.0);
      nir_def *zero = NIR_IMM_FP(nb, 0.0);
      /* According to the SPIR-V and GLSL specs, eta is always a float
       * regardless of the type of the other operands. However in practice it
       * seems that if you try to pass it a float then glslang will just
       * promote it to a double and generate invalid SPIR-V. In order to
       * support a hypothetical fixed version of glslang we’ll promote eta to
       * double if the other operands are double also.
       */
      if (I->bit_size != eta->bit_size) {
         eta = nir_type_convert(nb, eta, nir_type_float,
                                nir_type_float | I->bit_size,
                                nir_rounding_mode_undef);
      }
      /* k = 1.0 - eta * eta * (1.0 - dot(N, I) * dot(N, I)) */
      nir_def *k =
         nir_a_minus_bc(nb, one, eta,
                            nir_fmul(nb, eta, nir_a_minus_bc(nb, one, n_dot_i, n_dot_i)));
      nir_def *result =
         nir_a_minus_bc(nb, nir_fmul(nb, eta, I),
                            nir_ffma(nb, eta, n_dot_i, nir_fsqrt(nb, k)),
                            N);
      /* XXX: bcsel, or if statement? */
      return nir_bcsel(nb, nir_flt(nb, k, zero), zero, result);
   }

   default:
      UNREACHABLE("invalid dot vector opcode");
   }
}

static void
handle_glsl450_vector_ops(struct vtn_builder *b, enum GLSLstd450 opcode,
                          const uint32_t *w, unsigned count)
{
   struct nir_builder *nb = &b->nb;
   unsigned num_inputs = count - 5;
   struct vtn_handler_ctx h = {0};

   vtn_handler_prepare(b, &h, w[1], w[2], &w[5], num_inputs);

   const bool mediump_16bit =
      b->options->mediump_16bit_alu &&
      vtn_has_decoration(b, h.dest_val, SpvDecorationRelaxedPrecision);
   h.mediump_16bit = mediump_16bit;

   if (b->exact || vtn_has_decoration(b, h.dest_val, SpvDecorationNoContraction))
      b->nb.fp_math_ctrl |= nir_fp_exact;
   switch (opcode) {
   case GLSLstd450Cross:
      vtn_fail_if(h.lv.length > 0,
                  "Long-vector GLSL450 Cross is not supported");
      vtn_handler_start(b, &h);
      h.dest->def = nir_cross3(nb, h.srcs[0]->def, h.srcs[1]->def);
      break;

   case GLSLstd450Length:
   case GLSLstd450Distance: {
      if (h.lv.length == 0) {
         vtn_handler_start(b, &h);
         h.dest->def = opcode == GLSLstd450Length ?
            nir_fast_length(nb, h.srcs[0]->def) :
            nir_fast_distance(nb, h.srcs[0]->def, h.srcs[1]->def);
         break;
      }

      struct vtn_reduction_ctx r = {0};
      r.mediump_16bit = mediump_16bit;
      vtn_reduction_prepare(b, &r, h.srcs, num_inputs);
      vtn_reduction_load_first(b, &r);

      nir_def *x = r.srcs[0]->def;
      if (opcode == GLSLstd450Distance)
         x = nir_fsub(nb, r.srcs[0]->def, r.srcs[1]->def);
      nir_def *initial = nir_fmul(nb, x, x);

      const struct glsl_type *src_type =
         glsl_get_scalar_type(h.srcs[0]->type->type);
      const struct glsl_type *acc_type = r.mediump_16bit ?
         glsl_float16_type(src_type) : src_type;
      vtn_reduction_start(b, &r, acc_type, initial,
                          "long_vector_glsl450_acc");

      x = r.srcs[0]->def;
      if (opcode == GLSLstd450Distance)
         x = nir_fsub(nb, r.srcs[0]->def, r.srcs[1]->def);

      vtn_reduction_update(b, &r,
                           nir_ffma(nb, x, x,
                                    vtn_reduction_accumulator(b, &r)));

      nir_def *def = nir_fsqrt(nb, vtn_reduction_finish(b, &r));
      b->nb.fp_math_ctrl = b->exact ? nir_fp_exact : nir_fp_fast_math;
      vtn_push_ssa_value(b, w[2],
                         vtn_reduction_result(b, &r, h.dest_type, def));
      return;
   }

   case GLSLstd450Normalize:
   case GLSLstd450FaceForward:
   case GLSLstd450Reflect:
   case GLSLstd450Refract: {
      unsigned dot_src0, dot_src1;
      switch (opcode) {
      case GLSLstd450Normalize:
         dot_src0 = 0;
         dot_src1 = UINT_MAX;
         break;
      case GLSLstd450FaceForward:
         dot_src0 = 2;
         dot_src1 = 1;
         break;
      case GLSLstd450Reflect:
         dot_src0 = 0;
         dot_src1 = 1;
         break;
      case GLSLstd450Refract:
         dot_src0 = 1;
         dot_src1 = 0;
         break;
      default:
         UNREACHABLE("invalid vector opcode");
      }

      nir_def *dot =
         build_glsl450_dot(b, h.srcs[dot_src0],
                           dot_src1 == UINT_MAX ? NULL : h.srcs[dot_src1],
                           mediump_16bit);

      vtn_handler_start(b, &h);

      nir_def *src[3] = { NULL, };
      for (unsigned i = 0; i < num_inputs; i++)
         src[i] = h.srcs[i]->def;

      h.dest->def = build_glsl450_dot_op(nb, opcode, src, dot);
      break;
   }

   default:
      UNREACHABLE("invalid vector opcode");
   }
   b->nb.fp_math_ctrl = b->exact ? nir_fp_exact : nir_fp_fast_math;

   vtn_push_ssa_value(b, w[2], vtn_handler_finish_value(b, &h));
}

bool
vtn_handle_glsl450_instruction(struct vtn_builder *b, SpvOp ext_opcode,
                               const uint32_t *w, unsigned count)
{
   vtn_handle_fp_fast_math(b, vtn_untyped_value(b, w[2]));
   switch ((enum GLSLstd450)ext_opcode) {
   case GLSLstd450Determinant: {
      vtn_push_nir_ssa(b, w[2], build_mat_det(b, vtn_ssa_value(b, w[5])));
      break;
   }

   case GLSLstd450MatrixInverse: {
      vtn_push_ssa_value(b, w[2], matrix_inverse(b, vtn_ssa_value(b, w[5])));
      break;
   }

   case GLSLstd450InterpolateAtCentroid:
   case GLSLstd450InterpolateAtSample:
   case GLSLstd450InterpolateAtOffset:
      handle_glsl450_interpolation(b, (enum GLSLstd450)ext_opcode, w, count);
      break;

   case GLSLstd450Length:
   case GLSLstd450Distance:
   case GLSLstd450Normalize:
   case GLSLstd450Cross:
   case GLSLstd450FaceForward:
   case GLSLstd450Reflect:
   case GLSLstd450Refract:
      handle_glsl450_vector_ops(b, (enum GLSLstd450)ext_opcode, w, count);
      break;

   default:
      handle_glsl450_alu(b, (enum GLSLstd450)ext_opcode, w, count);
   }

   return true;
}
